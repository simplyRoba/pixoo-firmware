#pragma once

#include "esphome/components/json/json_util.h"
#include "weather_data.h"
#include "wmo.h"

namespace esphome::pixoo64::adapters {

inline bool ParseOpenMeteoWeather(JsonObjectConst root, pixoo::WeatherData &data) {
  const JsonObjectConst current = root["current"];
  if (!current["time"].is<int64_t>() || current["time"].as<int64_t>() <= 0 ||
      !current["temperature_2m"].is<float>())
    return false;

  data.observed_epoch = current["time"].as<int64_t>();
  data.condition = pixoo::WmoToCondition(current["weather_code"] | -1);
  data.is_night = (current["is_day"] | 1) == 0;
  data.has_temperature = true;
  data.temperature = current["temperature_2m"];
  data.has_feels_like = current["apparent_temperature"].is<float>();
  data.feels_like = current["apparent_temperature"] | 0.0f;
  data.has_humidity = current["relative_humidity_2m"].is<float>();
  data.humidity = current["relative_humidity_2m"] | 0.0f;

  const auto daily = root["daily"];
  for (int i = 0; i < pixoo::kMaxDaySamples; ++i) {
    const auto time = daily["time"][i];
    if (!time.is<int64_t>() || time.as<int64_t>() <= 0)
      continue;
    auto &day = data.days[i];
    day.epoch = time.as<int64_t>();
    const auto high = daily["temperature_2m_max"][i];
    const auto low = daily["temperature_2m_min"][i];
    day.has_high = high.is<float>();
    day.high = high | 0.0f;
    day.has_low = low.is<float>();
    day.low = low | 0.0f;
  }

  const auto hourly = root["hourly"];
  const JsonArrayConst times = hourly["time"];
  int64_t previous_epoch = 0;
  for (size_t i = 0; i < times.size() && i < pixoo::kMaxHourSamples; ++i) {
    const auto time = times[i];
    const auto temp = hourly["temperature_2m"][i];
    if (!time.is<int64_t>() || !temp.is<float>())
      continue;
    const int64_t epoch = time.as<int64_t>();
    if (epoch <= previous_epoch)
      continue;
    previous_epoch = epoch;
    auto &hour = data.hours[data.hour_count++];
    hour.valid = true;
    hour.epoch = epoch;
    hour.temperature = temp;
    const auto feels = hourly["apparent_temperature"][i];
    const auto humidity = hourly["relative_humidity_2m"][i];
    hour.has_feels_like = feels.is<float>();
    hour.feels_like = feels | 0.0f;
    hour.has_humidity = humidity.is<float>();
    hour.humidity = humidity | 0.0f;
    hour.is_night = (hourly["is_day"][i] | 1) == 0;
    hour.condition = pixoo::WmoToCondition(hourly["weather_code"][i] | -1);
  }

  data.valid = true;
  return true;
}

}  // namespace esphome::pixoo64::adapters
