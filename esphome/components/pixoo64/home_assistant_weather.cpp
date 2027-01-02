#include "home_assistant_weather.h"

#ifdef USE_PIXOO64_HA_WEATHER
#include "esphome/components/api/homeassistant_service.h"
#include "esphome/core/hal.h"
#include "esphome/core/log.h"
#include "home_assistant_client.h"

namespace esphome::pixoo64::adapters {
namespace {
constexpr const char *TAG = "pixoo64.ha_weather";
constexpr uint32_t kStateTimeoutMs = 3000;
constexpr uint32_t kForecastTimeoutMs = 15000;
constexpr unsigned kDaily = 1, kHourly = 2;  // HA WeatherEntityFeature bits
}  // namespace

void HomeAssistantWeatherSource::setup() {
  if (!result_.Initialize()) {
    ESP_LOGE(TAG, "Could not allocate weather snapshot");
    mark_failed();
    return;
  }
  entity_->add_on_state_callback([this](const std::string &) { Reset_(); });
  latitude_->add_on_state_callback([this](float) { Reset_(); });
  longitude_->add_on_state_callback([this](float) { Reset_(); });
  interval_->add_on_state_callback([this](float) {
    if (!waiting_) refresh_.Invalidate();
  });
}

uint32_t HomeAssistantWeatherSource::IntervalMs_() const {
  const float minutes = interval_->state;
  return static_cast<uint32_t>((minutes >= 5 && minutes <= 240 ? minutes : 30) * 60000);
}

void HomeAssistantWeatherSource::SetActive(bool active) {
  active_ = active;
  Reset_();
}

void HomeAssistantWeatherSource::Reset_() {
  demand_.store(false);
  waiting_ = false;
  // Registered one-shots retain this buffer across API reconnects. Never
  // advertise an entity that has been cleared or deselected.
  entity_id_[0] = '\0';
  if (registered_) api_->update_state_subscription_entity_id(entity_id_);
  CancelForecasts_();
  refresh_ = {};
  current_ = {};
  if (active_ && !ha_weather::ValidEntity(entity_->state))
    current_.notice = pixoo::WeatherNotice::kSetEntity;
  result_.Publish(current_);
}

void HomeAssistantWeatherSource::CancelForecasts_() {
  // ESPHome removes a pending callback only when its call ID is completed.
  for (auto *slot : {&hourly_call_, &daily_call_}) {
    if (*slot == 0) continue;
    const auto id = *slot;
    *slot = 0;
    api_->handle_action_response(id, false, StringRef(), nullptr, 0);
  }
}

void HomeAssistantWeatherSource::loop() {
  if (!active_ || current_.notice == pixoo::WeatherNotice::kSetEntity) return;
  const bool demand = demand_.exchange(false);
  const uint32_t now = millis();
  auto *client = FindHomeAssistantClient(api_);
  if (connected_ != (client != nullptr)) {
    connected_ = client != nullptr;
    waiting_ = false;
    CancelForecasts_();
    refresh_ = {};
  }
  if (!client) return;
  if (waiting_ && now - started_ >= kStateTimeoutMs) FinishState_(now);
  if ((hourly_call_ || daily_call_) && now - started_ >= kForecastTimeoutMs) CancelForecasts_();
  if (!demand || waiting_ || !ha_weather::ValidEntity(entity_->state)) return;
  // A state received before time sync cannot establish an observation window.
  if (current_.available && !current_.data.observed_epoch && clock_->utcnow().is_valid() &&
      refresh_.HasCurrentData())
    refresh_.Invalidate();
  if (!refresh_.BeginRequest(now, IntervalMs_(), &generation_)) return;
  CancelForecasts_();
  started_ = now;
  RequestState_(*client);
}

void HomeAssistantWeatherSource::RequestState_(api::APIConnection &client) {
  observation_ = {};
  waiting_ = true;
  if (entity_->state != entity_id_) {
    std::memcpy(entity_id_, entity_->state.c_str(), entity_->state.size() + 1);
    if (registered_) api_->update_state_subscription_entity_id(entity_id_);
  }
  // Register each matching callback once, not once per refresh or entity edit.
  // Explicit one-shot reads work even when HA is already connected.
  api::SubscribeHomeAssistantStateResponse request;
  request.entity_id = StringRef(entity_id_);
  request.once = true;
  size_t index = 0;
  for (const char *attribute : ha_weather::kAttributes) {
    const auto field = static_cast<ha_weather::Field>(index++);
    if (!registered_) {
      api_->get_home_assistant_state(entity_id_, attribute, [this, field](StringRef value) {
        if (!waiting_) return;
        // Reconnects also replay the registered fields. Only a root state can
        // begin a sweep; trailing attributes from an earlier read are ignored.
        if (field == ha_weather::Field::State)
          observation_ = {};
        else if (!observation_.available)
          return;
        observation_.Set(field, {value.c_str(), value.size()});
        if (field == ha_weather::Field::Features) FinishState_(millis());
      });
    }
    request.attribute = StringRef(attribute ? attribute : "");
    if (waiting_ && !client.send_message(request)) {
      waiting_ = false;
      refresh_.Complete(generation_, false, millis());
      ESP_LOGW(TAG, "State request dropped");
    }
  }
  registered_ = true;
}

void HomeAssistantWeatherSource::FinishState_(uint32_t now) {
  waiting_ = false;
  const auto status = refresh_.Complete(generation_, observation_.available, now);
  if (status != pixoo::WeatherRefreshPolicy::Completion::kSuccess) {
    if (status == pixoo::WeatherRefreshPolicy::Completion::kFailure && !current_.available) {
      current_.notice = pixoo::WeatherNotice::kNoEntityData;
      result_.Publish(current_);
    }
    return;
  }
  auto &data = current_.data;
  // Preserve forecasts during a refresh or an action failure. Selection
  // filters expired rows; configuration changes clear the entire snapshot.
  if (!(observation_.features & kHourly)) data.hour_count = 0;
  if (!(observation_.features & kDaily)) {
    for (auto &day : data.days) day = {};
  }
  data.latitude = latitude_->state;
  data.longitude = longitude_->state;
  data.has_location = std::isfinite(data.latitude) && std::isfinite(data.longitude);
  const auto time = clock_->utcnow();
  data.observed_epoch = time.is_valid() ? time.timestamp : 0;
  data.observation_valid_until =
      data.observed_epoch > 0 ? data.observed_epoch + IntervalMs_() / 1000 + kStateTimeoutMs / 1000
                              : 0;
  observation_.Apply(data);
  current_.available = true;
  current_.notice = pixoo::WeatherNotice::kNone;
  result_.Publish(current_);
  if (auto *client = FindHomeAssistantClient(api_)) {
    if (observation_.features & kHourly) RequestForecast_(*client, true);
    if (observation_.features & kDaily) RequestForecast_(*client, false);
  }
}

void HomeAssistantWeatherSource::RequestForecast_(api::APIConnection &client, bool hourly) {
  api::HomeassistantActionRequest request;
  request.service = ProgmemStringRef(StringRef("weather.get_forecasts"));
  request.data.init(2);
  auto &entity = request.data.emplace_back();
  entity.key = ProgmemStringRef(StringRef("entity_id"));
  entity.value = ProgmemStringRef(StringRef(entity_id_));
  auto &type = request.data.emplace_back();
  type.key = ProgmemStringRef(StringRef("type"));
  type.value = ProgmemStringRef(StringRef(hourly ? "hourly" : "daily"));
  request.wants_response = true;
  request.response_template =
      StringRef(hourly ? ha_weather::kHourlyTemplate : ha_weather::kDailyTemplate);
  const uint32_t id = request.call_id = api_->next_action_response_call_id();
  const bool sent = client.send_homeassistant_action(request);
  (hourly ? hourly_call_ : daily_call_) = id;
  api_->register_action_response_callback(
      id, sent, [this, hourly, id](const api::ActionResponse &response) {
        auto &slot = hourly ? hourly_call_ : daily_call_;
        if (slot != id) return;
        slot = 0;
        if (!response.is_success()) {
          ESP_LOGW(TAG, "%s forecast unavailable", hourly ? "Hourly" : "Daily");
          return;
        }
        ha_weather::ParseForecast(response.get_json(), hourly, observation_.unit, current_.data);
        result_.Publish(current_);
      });
}

}  // namespace esphome::pixoo64::adapters
#endif
