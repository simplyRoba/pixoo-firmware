#pragma once

#include <cmath>
#include <cstdlib>
#include <cstring>
#include <optional>
#include <string_view>

#include "esphome/components/json/json_util.h"
#include "sky_astronomy.h"
#include "weather_data.h"

namespace esphome::pixoo64::adapters::ha_weather {

inline bool ValidEntity(std::string_view entity) {
  constexpr std::string_view prefix = "weather.";
  return entity.size() > prefix.size() && entity.size() <= 128 &&
         entity.substr(0, prefix.size()) == prefix &&
         entity.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_", prefix.size()) ==
             std::string_view::npos;
}

inline pixoo::WeatherCondition Condition(std::string_view name) {
  using C = pixoo::WeatherCondition;
  if (name == "sunny" || name == "clear-night") return C::SUNNY;
  if (name == "partlycloudy" || name == "windy-variant") return C::PARTLYCLOUDY;
  if (name == "cloudy") return C::CLOUDY;
  if (name == "fog") return C::FOG;
  if (name == "rainy") return C::RAINY;
  if (name == "pouring") return C::POURING;
  if (name == "snowy" || name == "snowy-rainy") return C::SNOWY;
  if (name == "hail") return C::HAIL_THUNDERSTORM;
  if (name == "lightning" || name == "lightning-rainy") return C::THUNDERSTORM;
  return C::UNKNOWN;
}

inline bool Night(std::string_view name, int64_t epoch, const pixoo::WeatherData &data) {
  if (name == "clear-night") return true;
  if (name == "sunny" || !data.has_location || epoch <= 0) return false;
  const auto sky = pixoo::ComputeSkyState(epoch, data.latitude, data.longitude);
  return sky.valid && !sky.is_daytime;
}

inline std::optional<float> Number(std::string_view text) {
  if (text.empty() || text.size() >= 32) return {};
  char field[32]{};
  std::memcpy(field, text.data(), text.size());
  char *end = nullptr;
  const float value = std::strtof(field, &end);
  if (end != field + text.size() || !std::isfinite(value)) return {};
  return value;
}

enum class Unit { Unknown, Celsius, Fahrenheit };
inline bool Celsius(Unit unit, std::optional<float> input, float &out) {
  if (!input || unit == Unit::Unknown) return false;
  const float value = unit == Unit::Fahrenheit ? (*input - 32) / 1.8f : *input;
  if (!std::isfinite(value) || value < -150 || value > 150) return false;
  out = value;
  return true;
}

// One-shot native API responses arrive separately. Missing attributes have no
// reply, so each sweep starts empty and ends with supported_features.
enum class Field { State, Temperature, Apparent, Humidity, Unit, Features };
constexpr const char *kAttributes[] = {nullptr,    "temperature",      "apparent_temperature",
                                       "humidity", "temperature_unit", "supported_features"};
struct Observation {
  bool available{false};
  pixoo::WeatherCondition condition{pixoo::WeatherCondition::UNKNOWN};
  bool clear_night{false};
  Unit unit{Unit::Unknown};
  std::optional<float> temperature, apparent, humidity;
  unsigned features{0};

  void Set(Field field, std::string_view value) {
    switch (field) {
      case Field::State:
        available =
            !value.empty() && value != "None" && value != "unknown" && value != "unavailable";
        condition = Condition(value);
        clear_night = value == "clear-night";
        break;
      case Field::Temperature:
        temperature = Number(value);
        break;
      case Field::Apparent:
        apparent = Number(value);
        break;
      case Field::Humidity:
        humidity = Number(value);
        break;
      case Field::Unit:
        unit = value == "°C" ? Unit::Celsius : value == "°F" ? Unit::Fahrenheit : Unit::Unknown;
        break;
      case Field::Features: {
        const float bits = Number(value).value_or(0);
        features = bits >= 0 && bits <= 65535 ? static_cast<unsigned>(bits) : 0;
        break;
      }
    }
  }

  void Apply(pixoo::WeatherData &data) const {
    data.valid = available;
    data.condition = condition;
    data.is_night = clear_night || (condition != pixoo::WeatherCondition::SUNNY &&
                                    Night({}, data.observed_epoch, data));
    data.has_temperature = Celsius(unit, temperature, data.temperature);
    data.has_feels_like = Celsius(unit, apparent, data.feels_like);
    data.has_humidity = humidity && *humidity >= 0 && *humidity <= 100;
    if (data.has_humidity) data.humidity = *humidity;
  }
};

// Reduce API frame size before sending it to the device. Home Assistant wraps
// each rendered list in {"response": ...}. Daily intervals use its local date.
constexpr const char *kHourlyTemplate = R"({% set ns = namespace(rows=[]) %}
{% for h in (response.values() | first).forecast[:12] %}
{% set ns.rows = ns.rows + [[as_timestamp(h.datetime, 0) | int, h.get('temperature'), h.get('condition'), h.get('apparent_temperature'), h.get('humidity')]] %}
{% endfor %}{{ ns.rows }})";
constexpr const char *kDailyTemplate = R"({% set ns = namespace(rows=[]) %}
{% for d in (response.values() | first).forecast[:2] %}
{% set start = as_local(as_datetime(d.datetime)).replace(hour=0, minute=0, second=0, microsecond=0) %}
{% set ns.rows = ns.rows + [[as_timestamp(start) | int, d.get('temperature'), d.get('templow'), as_timestamp(start + timedelta(days=1)) | int]] %}
{% endfor %}{{ ns.rows }})";

inline void ParseForecast(JsonObjectConst root, bool hourly, Unit unit, pixoo::WeatherData &data) {
  int count = 0;
  int64_t previous = 0;
  for (JsonArrayConst row : root["response"].as<JsonArrayConst>()) {
    if (count >= (hourly ? pixoo::kMaxHourSamples : pixoo::kMaxDaySamples)) break;
    const int64_t epoch = row[0] | int64_t{0};
    if (epoch <= previous || epoch > 253402300799LL) continue;
    auto temp = [&](int i, float &out) {
      return row[i].is<float>() && Celsius(unit, row[i].as<float>(), out);
    };
    if (hourly) {
      pixoo::WeatherHourData hour{};
      if (!temp(1, hour.temperature)) continue;
      hour.epoch = epoch;
      hour.valid = true;
      const char *condition = row[2] | "";
      hour.condition = Condition(condition);
      hour.is_night = Night(condition, epoch, data);
      hour.has_feels_like = temp(3, hour.feels_like);
      hour.humidity = row[4] | -1.0f;
      hour.has_humidity = hour.humidity >= 0 && hour.humidity <= 100;
      data.hours[count++] = hour;
    } else {
      pixoo::WeatherDayData day{};
      day.epoch = epoch;
      day.end_epoch = row[3] | int64_t{0};
      if (day.end_epoch <= epoch || day.end_epoch - epoch > 26 * 3600) continue;
      day.has_high = temp(1, day.high);
      day.has_low = temp(2, day.low);
      if (day.has_high || day.has_low) data.days[count++] = day;
    }
    previous = epoch;
  }
  if (count == 0) return;
  if (hourly) {
    data.hour_count = count;
  } else {
    while (count < pixoo::kMaxDaySamples) data.days[count++] = {};
  }
}

}  // namespace esphome::pixoo64::adapters::ha_weather
