#pragma once

#include <cstdint>
#include <optional>

namespace pixoo {

// Weather condition set, covering every state the Open-Meteo WMO weather codes
// produce. UNKNOWN is the fallback for an unrecognised input. Day and night are
// not conditions: they travel alongside as an is_night flag, so any condition
// has both variants.
enum class WeatherCondition {
  UNKNOWN,
  SUNNY,
  PARTLYCLOUDY,
  CLOUDY,
  FOG,
  DRIZZLE,
  FREEZING_DRIZZLE,
  RAINY,
  POURING,
  FREEZING_RAIN,
  SNOWY,
  SNOW_GRAINS,
  THUNDERSTORM,
  HAIL_THUNDERSTORM,
};

// Three columns: at 64px wide this gives ~21px per column, enough for a
// divider line plus a two-digit negative temperature with its degree mark.
constexpr int kForecastHours = 3;

// A temperature as whole degrees for display. Halves round away from zero, so
// a reading is never pulled toward an adjacent value by the parity of its
// neighbour, and a value between -0.5 and 0 resolves to 0 rather than a signed
// zero that would print as "-0".
int DisplayDegrees(float celsius);

constexpr int kWeatherHourSeconds = 3600;
constexpr int kWeatherDaySeconds = 24 * kWeatherHourSeconds;
constexpr int kMaxDaySamples = 2;

// Raw hourly samples buffered from a fetch. Wide enough that the wall clock,
// advancing between fetches (up to the max refresh interval), always still has
// the current hour plus kForecastHours ahead available to select.
constexpr int kMaxHourSamples = 12;

// One hourly sample (used both for the raw series and the selected columns).
struct WeatherHourData {
  bool valid{false};
  WeatherCondition condition{WeatherCondition::UNKNOWN};
  bool is_night{false};
  int64_t epoch{0};  // UTC epoch seconds at the start of this sample's hour
  float temperature{0.0f};
  bool has_feels_like{false};
  float feels_like{0.0f};
  bool has_humidity{false};
  float humidity{0.0f};
};

struct WeatherDayData {
  int64_t epoch{0};  // start of the source's daily aggregation
  bool has_high{false};
  float high{0.0f};
  bool has_low{false};
  float low{0.0f};
  int64_t end_epoch{0};  // exclusive; zero denotes a fixed 24-hour interval
};

// Plain weather data, independent of any data source (Open-Meteo fetch, Home
// Assistant, or a test). Optional fields carry a presence flag; a false flag
// means the value is unknown and should not be shown.
struct WeatherData {
  bool valid{false};  // set once a source has populated current conditions
  int64_t observed_epoch{0};  // UTC epoch seconds of the current readings
  int64_t observation_valid_until{0};  // exclusive UTC epoch seconds; 0 uses hourly coverage
  // Location the snapshot was fetched for; has_location gates any use of it
  // (e.g. deriving sun/moon state). The source owns location, so it travels
  // with the data rather than being read separately downstream.
  bool has_location{false};
  float latitude{0.0f};
  float longitude{0.0f};
  WeatherCondition condition{WeatherCondition::UNKNOWN};
  bool is_night{false};
  bool has_temperature{false};
  float temperature{0.0f};
  bool has_feels_like{false};
  float feels_like{0.0f};
  bool has_humidity{false};
  float humidity{0.0f};
  WeatherDayData days[kMaxDaySamples];
  // Raw hourly series starting at (or near) the fetch hour; hour_count entries.
  WeatherHourData hours[kMaxHourSamples];
  int hour_count{0};
};

enum class WeatherNotice { kNone, kSetEntity, kNoEntityData };
enum class WeatherCoverage { kCurrent, kNoClock, kStale, kUncovered };

// A row covers one elapsed hour starting at its timestamp. The observation
// takes precedence during its explicit window, or during its own row if no
// window is set. Otherwise the covering forecast supplies current conditions.
// Columns are only derived from covered time.
struct WeatherNow {
  WeatherCoverage coverage{WeatherCoverage::kNoClock};
  bool use_observation{false};
  WeatherHourData current;
  WeatherHourData columns[kForecastHours];
  WeatherDayData day;
};

WeatherNow SelectWeatherNow(const WeatherData &data,
                            std::optional<int64_t> now_epoch);

}  // namespace pixoo
