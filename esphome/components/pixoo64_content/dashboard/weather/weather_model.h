#pragma once

#include <cstdio>
#include <optional>
#include <string>

#include "esphome/components/pixoo64_content/input_snapshot.h"
#include "esphome/components/time/real_time_clock.h"
#include "sky_astronomy.h"
#include "weather_renderer.h"
#include "weather_source.h"

namespace esphome::pixoo64::weather {

using pixoo::kForecastHours;
using pixoo::WeatherSource;

// Gathers weather values from the WeatherSource port plus the clock and
// produces a WeatherViewModel for the renderer. Optional fields carry a
// presence flag; a missing one is not shown.
class WeatherModel {
 public:
  void set_source(WeatherSource *source) {
    this->source_ = source;
    this->sky_cache_valid_ = false;
  }

  void RequestRefresh() {
    if (this->source_ != nullptr)
      this->source_->RequestRefresh();
  }

  void set_time(time::RealTimeClock *t) {
    this->time_ = t;
    this->sky_cache_valid_ = false;
  }
  // Pin the clock to a fixed UTC epoch; when set it takes precedence over the
  // RTC, making the clock, date, and forecast labels deterministic.
  void set_fixed_time(time_t epoch) {
    this->fixed_epoch_ = epoch;
    this->has_fixed_time_ = true;
    this->CaptureTime();
  }

  void CaptureTime() {
    ClockInput input{};
#ifdef USE_TIME_TIMEZONE
    input.timezone = time::get_global_tz();
#endif
    if (this->has_fixed_time_)
      input.now = ESPTime::from_epoch_local(this->fixed_epoch_);
    else if (this->time_ != nullptr)
      input.now = this->time_->now();
    this->time_snapshot_.Publish(input);
  }

  bool has_source() const { return this->source_ != nullptr; }

  bool available() const {
    return this->source_ != nullptr && this->source_->ReadSnapshot().HasPresentation();
  }

  void BuildView(std::optional<WeatherViewModel> &view) const {
    view.reset();
    if (this->source_ == nullptr)
      return;
    const auto snapshot = this->source_->ReadSnapshot();
    if (!snapshot.HasPresentation())
      return;

    auto &v = view.emplace();
    v.notice = snapshot.notice;
    if (v.notice != pixoo::WeatherNotice::kNone)
      return;
    const auto clock = this->time_snapshot_.Get();
    const auto &now = clock.now;
    const bool have_time = now.is_valid();
    const auto &d = snapshot.data;
    this->fill_from_data_(v, d, clock, have_time);
    if (have_time && d.has_location)
      v.sky = this->sky_state_(now.timestamp, d.latitude, d.longitude);
    this->fill_time_(v, now, have_time);
  }

 protected:
  struct ClockInput {
    ESPTime now{};
#ifdef USE_TIME_TIMEZONE
    time::ParsedTimezone timezone{};
#endif

    bool LocalTime(time_t epoch, struct tm &out) const {
#ifdef USE_TIME_TIMEZONE
      return time::epoch_to_local_tm(epoch, this->timezone, &out);
#else
      return ::gmtime_r(&epoch, &out) != nullptr;
#endif
    }
  };

  void fill_from_data_(WeatherViewModel &v, const pixoo::WeatherData &d,
                       const ClockInput &clock, bool have_time) const {
    v.condition = d.condition;
    v.is_night = d.is_night;
    v.has_temperature = d.has_temperature;
    v.temperature = d.temperature;
    v.has_feels_like = d.has_feels_like;
    v.feels_like = d.feels_like;
    v.has_humidity = d.has_humidity;
    v.humidity = d.humidity;
    const auto sel = pixoo::SelectWeatherNow(
        d, have_time ? std::optional<int64_t>(clock.now.timestamp) : std::nullopt);
    switch (sel.coverage) {
      case pixoo::WeatherCoverage::kNoClock: v.coverage_label = "NO CLOCK"; break;
      case pixoo::WeatherCoverage::kStale: v.coverage_label = "STALE"; break;
      case pixoo::WeatherCoverage::kUncovered: v.coverage_label = "NO COVERAGE"; break;
      case pixoo::WeatherCoverage::kCurrent: break;
    }
    v.has_high = sel.day.has_high;
    v.high = sel.day.high;
    v.has_low = sel.day.has_low;
    v.low = sel.day.low;
    if (sel.coverage == pixoo::WeatherCoverage::kCurrent && !sel.use_observation) {
      v.condition = sel.current.condition;
      v.is_night = sel.current.is_night;
      v.has_temperature = true;
      v.temperature = sel.current.temperature;
      v.has_feels_like = sel.current.has_feels_like;
      v.feels_like = sel.current.feels_like;
      v.has_humidity = sel.current.has_humidity;
      v.humidity = sel.current.humidity;
    }
    for (int i = 0; i < kForecastHours; i++) {
      const pixoo::WeatherHourData &h = sel.columns[i];
      struct tm local{};
      if (!h.valid || !clock.LocalTime(h.epoch, local))
        continue;
      v.hours[i].valid = true;
      v.hours[i].condition = h.condition;
      v.hours[i].is_night = h.is_night;
      v.hours[i].temperature = h.temperature;
      if (local.tm_min == 0) {
        v.hours[i].label = std::to_string(local.tm_hour == 0 ? 24 : local.tm_hour);
      } else {
        char label[6];
        if (std::strftime(label, sizeof(label), "%H:%M", &local) != 0)
          v.hours[i].label = label;
      }
    }
  }

  const pixoo::SkyState &sky_state_(time_t epoch, float latitude,
                                     float longitude) const {
    if (!this->sky_cache_valid_ || this->sky_cache_epoch_ != epoch ||
        this->sky_cache_latitude_ != latitude ||
        this->sky_cache_longitude_ != longitude) {
      this->sky_cache_ =
          pixoo::ComputeSkyState(epoch, latitude, longitude);
      this->sky_cache_epoch_ = epoch;
      this->sky_cache_latitude_ = latitude;
      this->sky_cache_longitude_ = longitude;
      this->sky_cache_valid_ = true;
    }
    return this->sky_cache_;
  }

  void fill_time_(WeatherViewModel &v, ESPTime now, bool have_time) const {
    if (have_time) {
      v.local_month = now.month;
      char buf[24];
      now.strftime(buf, sizeof(buf), "%H:%M");
      v.time_text = buf;
      now.strftime(buf, sizeof(buf), "%a %d");
      v.date_text = buf;
    }
  }

  content::InputSnapshot<ClockInput> time_snapshot_;
  WeatherSource *source_{nullptr};
  time::RealTimeClock *time_{nullptr};
  time_t fixed_epoch_{0};
  bool has_fixed_time_{false};

  // Frames within the same UTC second at the same location share astronomy.
  mutable bool sky_cache_valid_{false};
  mutable time_t sky_cache_epoch_{0};
  mutable float sky_cache_latitude_{0.0f};
  mutable float sky_cache_longitude_{0.0f};
  mutable pixoo::SkyState sky_cache_{};
};

}  // namespace esphome::pixoo64::weather
