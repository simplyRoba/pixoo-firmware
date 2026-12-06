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
  int64_t latest_epoch = data.observed_epoch;
  const int count = std::min(data.hour_count, kMaxHourSamples);
  for (int i = 0; i < count; ++i) {
    const auto &hour = data.hours[i];
    if (!hour.valid || hour.epoch <= 0)
      continue;
    latest_epoch = std::max(latest_epoch, hour.epoch);
    if (covers(hour.epoch, *now_epoch, kWeatherHourSeconds))
      now.current = hour;
  }
  if (!now.current.valid) {
    now.coverage = latest_epoch > 0 && *now_epoch >= latest_epoch &&
                           *now_epoch - latest_epoch >= kWeatherHourSeconds
                       ? WeatherCoverage::kStale
                       : WeatherCoverage::kUncovered;
    return now;
  }

  now.coverage = WeatherCoverage::kCurrent;
  now.use_observation = covers(now.current.epoch, data.observed_epoch,
                               kWeatherHourSeconds);
  int column = 0;
  for (int i = 0; i < count && column < kForecastHours; ++i) {
    const auto &hour = data.hours[i];
    if (hour.valid && hour.epoch > *now_epoch &&
        hour.epoch - now.current.epoch <= kForecastHours * kWeatherHourSeconds)
      now.columns[column++] = hour;
  }
  for (const auto &day : data.days) {
    if (covers(day.epoch, *now_epoch, kWeatherDaySeconds)) {
      now.day = day;
      break;
    }
  }
  return now;
}

}  // namespace pixoo
