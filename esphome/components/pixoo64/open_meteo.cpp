#include "open_meteo.h"

#include <atomic>

#include "esp_heap_caps.h"

#include "async_worker.h"
#include "esphome/components/network/util.h"
#include "esphome/components/number/number.h"
#include "esphome/core/hal.h"
#include "esphome/core/log.h"
#include "http_body_reader.h"
#include "http_request_gate.h"
#include "open_meteo_parser.h"
#include "open_meteo_url.h"
#include "refresh_policy.h"
#include "snapshot_buffer.h"
#include "weather_fetch_policy.h"

using esphome::network::is_connected;

namespace esphome::pixoo64::adapters {

namespace {
const char *const TAG = "pixoo64.open_meteo";
} // namespace

// Background worker state is kept out of the header so FreeRTOS does not leak
// into the host render-test build. The worker only reads a request snapshot and
// reports one completion; refresh policy and visible snapshots are main-task
// state.
struct OpenMeteoSource::Impl {
  struct Request {
    uint32_t generation{0};
    float latitude{0.0f};
    float longitude{0.0f};
  };
  struct Completion {
    Request request;
    pixoo::WeatherData data;
    bool succeeded{false};
  };
  struct TaggedWeatherData {
    pixoo::WeatherData data;
    uint32_t generation{0};
    bool available{false};
  };

  // Keep HTTPS on core 0 with artwork downloads, away from the render task.
  explicit Impl(std::function<void()> job)
      : worker(std::move(job), 12288, 0, 0, true, "pixoo_weather") {}
  async::AsyncWorker worker;
  pixoo::WeatherRefreshPolicy refresh;
  async::SnapshotBuffer<TaggedWeatherData> result;
  async::SnapshotBuffer<Completion> completion;
  // A release-store publishes the worker's completion buffer to the main
  // task. Only one request can be active, so the buffer cannot be overwritten
  // before the main task consumes it.
  std::atomic<bool> completion_ready{false};
  std::atomic<bool> refresh_demand{false};
  // The main task snapshots persisted entity values before waking the worker.
  std::atomic<uint32_t> request_generation{0};
  std::atomic<float> request_latitude{0.0f};
  std::atomic<float> request_longitude{0.0f};
  // Updated by the main task whenever a location invalidates a request.
  std::atomic<uint32_t> location_generation{0};
};

OpenMeteoSource::OpenMeteoSource() {
  this->impl_ = new Impl([this]() { this->FetchJob_(); });
}

OpenMeteoSource::~OpenMeteoSource() {
  if (this->impl_ != nullptr) {
    this->impl_->worker.Stop();
    delete this->impl_;
    this->impl_ = nullptr;
  }
}

void OpenMeteoSource::setup() {
  if (!this->impl_->result.Initialize() || !this->impl_->completion.Initialize()) {
    ESP_LOGE(TAG, "failed to allocate weather snapshots in PSRAM");
    this->impl_->worker.RequestStop();
    this->mark_failed();
    return;
  }
}

void OpenMeteoSource::on_shutdown() {
  if (this->impl_ != nullptr)
    this->impl_->worker.RequestStop();
}

bool OpenMeteoSource::teardown() {
  return this->impl_ == nullptr || this->impl_->worker.IsStopped();
}

void OpenMeteoSource::SetActive(bool active) {
  this->active_ = active;
  this->impl_->refresh_demand.store(false);
  if (!active) {
    this->impl_->refresh.Invalidate();
    this->impl_->location_generation.store(this->impl_->refresh.location_generation());
    this->impl_->result.Clear();
  }
}

pixoo::WeatherSnapshot OpenMeteoSource::ReadSnapshot() const {
  if (this->impl_ == nullptr || this->impl_->worker.StopRequested())
    return {};
  Impl::TaggedWeatherData snapshot{};
  if (!this->impl_->result.Read(&snapshot) || !snapshot.available ||
      snapshot.generation != this->impl_->location_generation.load(std::memory_order_acquire) ||
      this->impl_->worker.StopRequested())
    return {};
  return {snapshot.data, true};
}

void OpenMeteoSource::ObserveLocation_(float latitude, float longitude) {
  if (!this->location_observed_) {
    this->location_observed_ = true;
  } else if (latitude != this->observed_latitude_ ||
             longitude != this->observed_longitude_) {
    this->impl_->refresh.Invalidate();
    this->impl_->location_generation.store(
        this->impl_->refresh.location_generation(), std::memory_order_release);
    this->impl_->result.Publish({{}, this->impl_->refresh.location_generation(), false});
  }
  this->impl_->location_generation.store(
      this->impl_->refresh.location_generation(), std::memory_order_release);
  this->observed_latitude_ = latitude;
  this->observed_longitude_ = longitude;
}

void OpenMeteoSource::FetchJob_() {
  if (this->impl_->worker.StopRequested())
    return;

  Impl::Request request;
  request.generation =
      this->impl_->request_generation.load(std::memory_order_acquire);
  request.latitude =
      this->impl_->request_latitude.load(std::memory_order_acquire);
  request.longitude =
      this->impl_->request_longitude.load(std::memory_order_acquire);
  if (this->impl_->worker.StopRequested())
    return;

  Impl::Completion completion;
  completion.request = request;
  completion.succeeded = this->fetch_(&completion.data, request.latitude,
                                      request.longitude, request.generation);
  if (this->impl_->worker.StopRequested())
    return;
  // Stop may race this final checkpoint. The handoff remains in generated
  // static-lifetime state, and loop() refuses to consume it after a
  // stop request.
  this->impl_->completion.Publish(completion);
  this->impl_->completion_ready.store(true, std::memory_order_release);
}

void OpenMeteoSource::ConsumeCompletion_(uint32_t now) {
  if (this->impl_->worker.StopRequested() ||
      !this->impl_->completion_ready.exchange(false, std::memory_order_acq_rel))
    return;

  const Impl::Completion completion = this->impl_->completion.Get();
  if (this->impl_->worker.StopRequested())
    return;
  if (this->impl_->refresh.Complete(completion.request.generation,
                                    completion.succeeded, now) !=
      pixoo::WeatherRefreshPolicy::Completion::kSuccess)
    return;

  // Publish the accepted data and availability as one coherent snapshot.
  this->impl_->result.Publish({completion.data, completion.request.generation, true});
}

uint32_t OpenMeteoSource::refresh_interval_ms_() const {
  if (this->refresh_interval_ == nullptr)
    return 1800000; // 30 min
  const float minutes = this->refresh_interval_->state;
  if (!(minutes > 0.0f))
    return 1800000;
  return (uint32_t)(minutes * 60000.0f);
}

// Signals demand to refresh stale data. Network, in-flight, and retry policy
// gate background work; this call returns without blocking the render loop.
void OpenMeteoSource::RequestRefresh() {
  if (this->impl_ != nullptr)
    this->impl_->refresh_demand.store(true, std::memory_order_release);
}

void OpenMeteoSource::loop() {
  if (this->impl_ == nullptr || this->impl_->worker.StopRequested())
    return;

  const bool demand = this->impl_->refresh_demand.exchange(false, std::memory_order_acq_rel);
  const uint32_t now = millis();
  const float latitude =
      this->latitude_ != nullptr ? this->latitude_->state : 0.0f;
  const float longitude =
      this->longitude_ != nullptr ? this->longitude_->state : 0.0f;
  this->ObserveLocation_(latitude, longitude);
  if (this->impl_->worker.StopRequested())
    return;
  this->ConsumeCompletion_(now);
  if (!this->active_ || !demand || !is_connected())
    return;

  uint32_t generation;
  if (!this->impl_->refresh.BeginRequest(now, this->refresh_interval_ms_(),
                                         &generation))
    return;
  this->impl_->request_generation.store(generation, std::memory_order_release);
  this->impl_->request_latitude.store(latitude, std::memory_order_release);
  this->impl_->request_longitude.store(longitude, std::memory_order_release);
  // Start lazily: a display using another provider needs no HTTP worker stack.
  if (this->impl_->worker.Start() && this->impl_->worker.Wake())
    return;
  ESP_LOGE(TAG, "failed to start weather worker");
  this->impl_->refresh.Complete(generation, false, now);
}

bool OpenMeteoSource::fetch_(pixoo::WeatherData *out, float latitude,
                             float longitude, uint32_t generation) {
  if (this->http_ == nullptr || this->http_gate_ == nullptr ||
      this->impl_->worker.StopRequested())
    return false;

  const auto cancelled = [this, generation]() {
    return this->impl_->worker.StopRequested() ||
           this->impl_->location_generation.load(std::memory_order_acquire) !=
               generation;
  };
  const http_body::ReadOptions options{weather::kMaxResponseBytes, 512,
                                       MALLOC_CAP_8BIT};
  const auto body = http_body::GetBounded(
      this->http_, this->http_gate_,
      pixoo::BuildOpenMeteoForecastUrl(latitude, longitude), options,
      cancelled);
  if (!body.succeeded()) {
    if (body.status != http_body::ReadStatus::kCancelled) {
      ESP_LOGW(TAG, "weather response failed (%s, status %d, %zu bytes)",
               http_body::ReadStatusName(body.status), body.http_status,
               body.received_bytes);
    }
    return false;
  }

  if (cancelled())
    return false;

  pixoo::WeatherData data{};
  data.has_location = true;
  data.latitude = latitude;
  data.longitude = longitude;
  const bool ok = json::parse_json(
      body.body.data(), body.received_bytes, [&data](JsonObject root) {
        return ParseOpenMeteoWeather(root, data);
      });

  if (!ok || !data.valid) {
    ESP_LOGW(TAG, "parse failed");
    return false;
  }
  if (cancelled())
    return false;
  ESP_LOGD(TAG, "weather updated: %.1f C", data.temperature);
  *out = data;
  return true;
}

} // namespace esphome::pixoo64::adapters
