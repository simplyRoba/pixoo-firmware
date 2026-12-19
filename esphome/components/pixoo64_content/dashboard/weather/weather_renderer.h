#pragma once

#include <cstdint>
#include <string>

#include "esphome/components/display/display.h"
#include "esphome/components/font/font.h"
#include "sky_astronomy.h"
#include "weather_icon.h"

namespace esphome::pixoo64::weather {

using pixoo::kForecastHours;

// One column of the hourly forecast strip.
struct WeatherHour {
  bool valid{false};
  std::string label;  // e.g. "15" or "15:30"
  WeatherCondition condition{WeatherCondition::UNKNOWN};
  bool is_night{false};
  float temperature{0.0f};
};

// Everything the weather dashboard draws, as plain data. Data gathering lives in
// the WeatherModel; this struct is what the renderer consumes, so it can be fed
// sample data by the host render test.
struct WeatherViewModel {
  pixoo::WeatherNotice notice{pixoo::WeatherNotice::kNone};
  WeatherCondition condition{WeatherCondition::UNKNOWN};
  bool is_night{false};

  bool has_temperature{false};
  float temperature{0.0f};

  bool has_feels_like{false};
  float feels_like{0.0f};

  bool has_high{false};
  float high{0.0f};
  bool has_low{false};
  float low{0.0f};

  bool has_humidity{false};
  float humidity{0.0f};

  uint8_t local_month{0};  // 1–12 in the panel timezone, 0 without a clock
  std::string time_text;  // "14:05"; empty hides the clock
  std::string date_text;  // "Mon 21"; empty hides the date
  const char *coverage_label{nullptr};  // null when weather covers the clock

  WeatherHour hours[kForecastHours];

  // Derived sun/moon state for the sun-arc presentation. Invalid when there is
  // no clock or no location; a face that needs it checks sky.valid.
  pixoo::SkyState sky;
};

// Fonts the layout uses, by role.
struct WeatherFonts {
  font::Font *small{nullptr};  // 3x5 tiny (labels, stats, forecast)
  font::Font *big{nullptr};    // 16px (hero temperature)
};

// Draw a non-current coverage label wherever a face has space for it.
void DrawWeatherCoverage(display::Display &display, const WeatherViewModel &view,
                         const WeatherFonts &fonts, int top);

// Render `view` onto `display` using `fonts`. Pure function: no sensor access.
// `anim` places the hero icon in its loop; the default is every loop at rest.
void RenderWeather(display::Display &display, const WeatherViewModel &view,
                   const WeatherFonts &fonts, const IconAnimation &anim = {});

}  // namespace esphome::pixoo64::weather
