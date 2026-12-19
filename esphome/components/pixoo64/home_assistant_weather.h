#pragma once

#include "esphome/core/defines.h"
#ifdef USE_PIXOO64_HA_WEATHER

#include "esphome/components/api/api_server.h"
#include "esphome/components/number/number.h"
#include "esphome/components/text/text.h"
#include "esphome/components/time/real_time_clock.h"
#include "home_assistant_weather_parser.h"
#include "refresh_policy.h"
#include "snapshot_buffer.h"
#include "weather_router.h"

namespace esphome::pixoo64::adapters {

class HomeAssistantWeatherSource final : public Component, public WeatherProvider {
 public:
  void set_api_server(api::APIServer *server) { api_ = server; }
  void set_entity(text::Text *entity) { entity_ = entity; }
  void set_clock(time::RealTimeClock *clock) { clock_ = clock; }
  void set_latitude(number::Number *n) { latitude_ = n; }
  void set_longitude(number::Number *n) { longitude_ = n; }
  void set_refresh_interval(number::Number *n) { interval_ = n; }
  float get_setup_priority() const override { return setup_priority::AFTER_WIFI - 1; }
  void setup() override;
  void loop() override;
  void SetActive(bool active) override;
  void RequestRefresh() override { demand_.store(true); }
  pixoo::WeatherSnapshot ReadSnapshot() const override { return result_.Get(); }

 private:
  void Reset_();
  void CancelForecasts_();
  void RequestState_(api::APIConnection &client);
  void FinishState_(uint32_t now);
  void RequestForecast_(api::APIConnection &client, bool hourly);
  uint32_t IntervalMs_() const;

  api::APIServer *api_{nullptr};
  text::Text *entity_{nullptr};
  time::RealTimeClock *clock_{nullptr};
  number::Number *latitude_{nullptr}, *longitude_{nullptr}, *interval_{nullptr};
  std::atomic<bool> demand_{false};
  async::SnapshotBuffer<pixoo::WeatherSnapshot> result_;
  pixoo::WeatherSnapshot current_{};
  pixoo::WeatherRefreshPolicy refresh_;
  ha_weather::Observation observation_{};
  // ESPHome retains the const char* for matching one-shot state replies.
  char entity_id_[129]{};
  bool registered_{false};
  bool active_{false};
  bool connected_{false};
  bool waiting_{false};
  uint32_t started_{0};
  uint32_t generation_{0};
  uint32_t next_call_{0x80000000u};
  uint32_t hourly_call_{0}, daily_call_{0};
};

}  // namespace esphome::pixoo64::adapters
#endif
