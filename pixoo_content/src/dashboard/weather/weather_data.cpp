#include "weather_data.h"

#include <algorithm>
#include <cmath>

namespace pixoo {

int DisplayDegrees(float celsius) {
  if (!std::isfinite(celsius))
    return 0;
  const int degrees = static_cast<int>(std::round(celsius));
  return degrees == 0 ? 0 : degrees;
}

WeatherNow SelectWeatherNow(const WeatherData &data,
                            std::optional<int64_t> now_epoch) {
  WeatherNow now;
  if (!now_epoch)
    return now;

  const auto covers = [](int64_t start, int64_t instant, int seconds) {
    return start > 0 && instant >= start && instant - start < seconds;
  };
  const int64_t instant = *now_epoch;
  const bool has_observation_window = data.observation_valid_until != 0;
  const bool observation_expired = has_observation_window &&
                                   instant >= data.observation_valid_until;
  const bool observation_current = has_observation_window && !observation_expired &&
                                   data.observed_epoch > 0 && instant >= data.observed_epoch;
  int64_t latest_epoch = data.observed_epoch;
  const int count = std::min(data.hour_count, kMaxHourSamples);
  for (int i = 0; i < count; ++i) {
    const auto &hour = data.hours[i];
    if (!hour.valid || hour.epoch <= 0)
      continue;
    latest_epoch = std::max(latest_epoch, hour.epoch);
    if (covers(hour.epoch, instant, kWeatherHourSeconds))
      now.current = hour;
  }
  if (!observation_current && !now.current.valid) {
    const bool series_expired = latest_epoch > 0 && instant >= latest_epoch &&
                                instant - latest_epoch >= kWeatherHourSeconds;
    now.coverage = observation_expired || series_expired ? WeatherCoverage::kStale
                                                        : WeatherCoverage::kUncovered;
    return now;
  }

  now.coverage = WeatherCoverage::kCurrent;
  now.use_observation = has_observation_window
                            ? observation_current
                            : covers(now.current.epoch, data.observed_epoch, kWeatherHourSeconds);
  const int64_t column_anchor = observation_current ? instant : now.current.epoch;
  int column = 0;
  for (int i = 0; i < count && column < kForecastHours; ++i) {
    const auto &hour = data.hours[i];
    if (hour.valid && hour.epoch > instant &&
        hour.epoch - column_anchor <= kForecastHours * kWeatherHourSeconds)
      now.columns[column++] = hour;
  }
  for (const auto &day : data.days) {
    if (day.epoch > 0 && instant >= day.epoch &&
        (day.end_epoch ? instant < day.end_epoch : instant - day.epoch < kWeatherDaySeconds)) {
      now.day = day;
      break;
    }
  }
  return now;
}

}  // namespace pixoo
