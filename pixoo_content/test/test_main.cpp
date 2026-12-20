#include <unity.h>

#include <array>
#include <cmath>
#include <cstring>
#include <ctime>
#include <limits>
#include <type_traits>
#include <vector>

#include "analog_clock.h"
#include "binary_clock.h"
#include "digital_clock.h"
#include "open_meteo_url.h"
#include "refresh_policy.h"
#include "sky_astronomy.h"
#include "split_flap.h"
#include "shadow_clock.h"
#include "weather_data.h"
#include "weather_effects.h"
#include "wmo.h"
#include "equalizer_processor.h"
#include "spectrum.h"
#include "metadata_policy.h"
#include "now_playing_art.h"
#include "now_playing_data.h"
#include "now_playing_text.h"
#include "now_playing_timing.h"

using namespace pixoo;

void RunDdpTests();
void RunNowPlayingPresentationTests();

void setUp() {}
void tearDown() {}

constexpr int64_t kWeatherMidnight = 1616371200;  // 2021-03-22 00:00 UTC
constexpr int kHour = kWeatherHourSeconds;

static WeatherData make_series(int64_t start, int count) {
  WeatherData d{};
  d.observed_epoch = start + 900;
  d.hour_count = count;
  for (int i = 0; i < count; i++) {
    d.hours[i].valid = true;
    d.hours[i].epoch = start + i * kHour;
    d.hours[i].temperature = 10.0f + i;
  }
  return d;
}

static void test_display_degrees_rounds_to_nearest_without_signed_zero() {
  // A reading is never carried up to the next degree.
  TEST_ASSERT_EQUAL_INT(31, DisplayDegrees(31.1f));
  TEST_ASSERT_EQUAL_INT(31, DisplayDegrees(31.4f));
  TEST_ASSERT_EQUAL_INT(31, DisplayDegrees(30.6f));
  TEST_ASSERT_EQUAL_INT(-3, DisplayDegrees(-3.2f));

  // Halves go away from zero, so neighbouring values cannot land on the same
  // degree the way round-half-to-even would.
  TEST_ASSERT_EQUAL_INT(32, DisplayDegrees(31.5f));
  TEST_ASSERT_EQUAL_INT(33, DisplayDegrees(32.5f));
  TEST_ASSERT_EQUAL_INT(-4, DisplayDegrees(-3.5f));
  TEST_ASSERT_EQUAL_INT(-3, DisplayDegrees(-2.5f));

  // Just below zero resolves to plain zero rather than a signed zero.
  TEST_ASSERT_EQUAL_INT(0, DisplayDegrees(-0.4f));
  TEST_ASSERT_EQUAL_INT(0, DisplayDegrees(-0.0f));
  TEST_ASSERT_EQUAL_INT(0, DisplayDegrees(0.4f));
  TEST_ASSERT_EQUAL_INT(-1, DisplayDegrees(-0.5f));
}

static void test_select_now_matches_current_hour() {
  // Hourly rows can start at :15 UTC for a location with a fractional offset.
  const auto start = kWeatherMidnight + 13 * kHour + 900;
  const auto d = make_series(start, 8);
  const auto n = SelectWeatherNow(d, start + 2 * kHour + 3599);
  TEST_ASSERT_TRUE(n.coverage == WeatherCoverage::kCurrent);
  TEST_ASSERT_FALSE(n.use_observation);
  TEST_ASSERT_EQUAL_INT64(start + 2 * kHour, n.current.epoch);
  TEST_ASSERT_EQUAL_FLOAT(12.0f, n.current.temperature);
  for (int i = 0; i < kForecastHours; ++i)
    TEST_ASSERT_EQUAL_INT64(start + (3 + i) * kHour, n.columns[i].epoch);
}

static void test_select_now_wraps_past_midnight() {
  auto d = make_series(kWeatherMidnight + 22 * kHour, 6);
  const auto tomorrow = kWeatherMidnight + kWeatherDaySeconds;
  d.days[0] = {kWeatherMidnight, true, 10.0f};
  d.days[1] = {tomorrow, true, 20.0f};
  const auto n = SelectWeatherNow(d, tomorrow - 1);
  TEST_ASSERT_TRUE(n.coverage == WeatherCoverage::kCurrent);
  TEST_ASSERT_EQUAL_INT64(tomorrow, n.columns[0].epoch);
  TEST_ASSERT_EQUAL_FLOAT(10.0f, n.day.high);
  const auto later = SelectWeatherNow(d, tomorrow);
  TEST_ASSERT_EQUAL_INT64(tomorrow, later.current.epoch);
  TEST_ASSERT_EQUAL_FLOAT(20.0f, later.day.high);
}

static void test_select_now_flags_the_observation_hour() {
  auto d = make_series(kWeatherMidnight, 8);
  d.observed_epoch += kHour;  // response can start before its current sample
  const auto n = SelectWeatherNow(d, kWeatherMidnight + 2 * kHour - 1);
  TEST_ASSERT_TRUE(n.use_observation);
  TEST_ASSERT_EQUAL_INT64(kWeatherMidnight + 2 * kHour, n.columns[0].epoch);
  TEST_ASSERT_FALSE(SelectWeatherNow(d, kWeatherMidnight + 2 * kHour).use_observation);
}

static void test_select_now_does_not_invent_coverage_without_clock() {
  const auto n = SelectWeatherNow(make_series(kWeatherMidnight, 8), std::nullopt);
  TEST_ASSERT_TRUE(n.coverage == WeatherCoverage::kNoClock);
  TEST_ASSERT_FALSE(n.current.valid);
  for (const auto &column : n.columns)
    TEST_ASSERT_FALSE(column.valid);
}

static void test_select_now_explicit_observation_without_hourly_rows() {
  WeatherData d{};
  d.observed_epoch = kWeatherMidnight + 900;
  d.observation_valid_until = d.observed_epoch + 600;
  d.days[0] = {kWeatherMidnight, true, 10.0f};

  const auto no_clock = SelectWeatherNow(d, std::nullopt);
  TEST_ASSERT_TRUE(no_clock.coverage == WeatherCoverage::kNoClock);
  TEST_ASSERT_FALSE(no_clock.use_observation);
  TEST_ASSERT_FALSE(no_clock.day.has_high);
  TEST_ASSERT_TRUE(SelectWeatherNow(d, d.observed_epoch - 1).coverage ==
                   WeatherCoverage::kUncovered);
  for (const auto instant : {d.observed_epoch, d.observation_valid_until - 1}) {
    const auto n = SelectWeatherNow(d, instant);
    TEST_ASSERT_TRUE(n.coverage == WeatherCoverage::kCurrent);
    TEST_ASSERT_TRUE(n.use_observation);
    TEST_ASSERT_FALSE(n.current.valid);
    TEST_ASSERT_EQUAL_FLOAT(10.0f, n.day.high);
    for (const auto &column : n.columns)
      TEST_ASSERT_FALSE(column.valid);
  }
  const auto expired = SelectWeatherNow(d, d.observation_valid_until);
  TEST_ASSERT_TRUE(expired.coverage == WeatherCoverage::kStale);
  TEST_ASSERT_FALSE(expired.use_observation);
  TEST_ASSERT_FALSE(expired.day.has_high);

  d.observed_epoch = 0;
  TEST_ASSERT_TRUE(SelectWeatherNow(d, kWeatherMidnight).coverage ==
                   WeatherCoverage::kUncovered);
}

static void test_select_now_explicit_observation_with_future_only_forecast() {
  auto d = make_series(kWeatherMidnight + kHour, 4);
  d.observed_epoch = kWeatherMidnight;
  d.observation_valid_until = d.observed_epoch + 1800;
  d.hours[1].valid = false;
  d.hours[3].epoch = kWeatherMidnight + 3 * kHour + 1;

  const auto n = SelectWeatherNow(d, kWeatherMidnight);
  TEST_ASSERT_TRUE(n.coverage == WeatherCoverage::kCurrent);
  TEST_ASSERT_TRUE(n.use_observation);
  TEST_ASSERT_FALSE(n.current.valid);
  TEST_ASSERT_EQUAL_INT64(kWeatherMidnight + kHour, n.columns[0].epoch);
  TEST_ASSERT_EQUAL_INT64(kWeatherMidnight + 3 * kHour, n.columns[1].epoch);
  TEST_ASSERT_FALSE(n.columns[2].valid);
  TEST_ASSERT_FALSE(n.day.has_high);

  const auto expired = SelectWeatherNow(d, d.observation_valid_until);
  TEST_ASSERT_TRUE(expired.coverage == WeatherCoverage::kStale);
  TEST_ASSERT_FALSE(expired.use_observation);
  TEST_ASSERT_FALSE(expired.columns[0].valid);
}

static void test_select_now_explicit_observation_yields_to_covering_forecast() {
  auto d = make_series(kWeatherMidnight, 4);
  d.observation_valid_until = d.observed_epoch + 600;
  d.hours[3].epoch += 60;

  const auto before = SelectWeatherNow(d, d.observed_epoch - 1);
  TEST_ASSERT_TRUE(before.coverage == WeatherCoverage::kCurrent);
  TEST_ASSERT_FALSE(before.use_observation);

  const auto n = SelectWeatherNow(d, d.observed_epoch);
  TEST_ASSERT_TRUE(n.coverage == WeatherCoverage::kCurrent);
  TEST_ASSERT_TRUE(n.use_observation);
  TEST_ASSERT_EQUAL_INT64(d.hours[3].epoch, n.columns[2].epoch);

  const auto expired = SelectWeatherNow(d, d.observation_valid_until);
  TEST_ASSERT_TRUE(expired.coverage == WeatherCoverage::kCurrent);
  TEST_ASSERT_FALSE(expired.use_observation);
  TEST_ASSERT_EQUAL_INT64(kWeatherMidnight, expired.current.epoch);
  TEST_ASSERT_EQUAL_FLOAT(10.0f, expired.current.temperature);

  d.observation_valid_until += kHour;
  const auto next_hour = SelectWeatherNow(d, kWeatherMidnight + kHour);
  TEST_ASSERT_TRUE(next_hour.coverage == WeatherCoverage::kCurrent);
  TEST_ASSERT_TRUE(next_hour.use_observation);
}

static void test_select_now_hour_absent_from_series() {
  auto d = make_series(kWeatherMidnight, 8);
  d.hours[1].valid = false;
  const int64_t uncovered[] = {kWeatherMidnight - 1, kWeatherMidnight + kHour};
  for (const auto instant : uncovered) {
    const auto n = SelectWeatherNow(d, instant);
    TEST_ASSERT_TRUE(n.coverage == WeatherCoverage::kUncovered);
    TEST_ASSERT_FALSE(n.current.valid);
    TEST_ASSERT_FALSE(n.columns[0].valid);
  }
  // Keep the remaining upcoming rows, not a row beyond the three-hour horizon.
  const auto now = SelectWeatherNow(d, kWeatherMidnight);
  TEST_ASSERT_EQUAL_INT64(kWeatherMidnight + 2 * kHour, now.columns[0].epoch);
  TEST_ASSERT_EQUAL_INT64(kWeatherMidnight + 3 * kHour, now.columns[1].epoch);
  TEST_ASSERT_FALSE(now.columns[2].valid);
}

static void test_select_now_truncates_at_series_end() {
  const auto d = make_series(kWeatherMidnight, 4);
  const auto n = SelectWeatherNow(d, kWeatherMidnight + 2 * kHour);
  TEST_ASSERT_TRUE(n.coverage == WeatherCoverage::kCurrent);
  TEST_ASSERT_TRUE(n.columns[0].valid);
  TEST_ASSERT_FALSE(n.columns[1].valid);
  TEST_ASSERT_FALSE(n.columns[2].valid);
}

static void test_select_now_rejects_expired_coverage_even_at_matching_hour() {
  auto d = make_series(kWeatherMidnight, 4);
  d.days[0] = {kWeatherMidnight, true, 10.0f};
  const int64_t offsets[] = {4 * kHour, kWeatherDaySeconds, 3 * kWeatherDaySeconds};
  for (const auto offset : offsets) {
    const auto n = SelectWeatherNow(d, kWeatherMidnight + offset);
    TEST_ASSERT_TRUE(n.coverage == WeatherCoverage::kStale);
    TEST_ASSERT_FALSE(n.use_observation);
    TEST_ASSERT_FALSE(n.current.valid);
    TEST_ASSERT_FALSE(n.day.has_high);
    for (const auto &column : n.columns)
      TEST_ASSERT_FALSE(column.valid);
  }
}

static void test_open_meteo_url_includes_complete_forecast_query() {
  const std::string url = BuildOpenMeteoForecastUrl(52.5200f, 13.4050f);
  TEST_ASSERT_EQUAL_STRING(
      "https://api.open-meteo.com/v1/forecast?latitude=52.5200&longitude=13.4050"
      "&current=temperature_2m,relative_humidity_2m,apparent_temperature,"
      "weather_code,is_day"
      "&hourly=temperature_2m,weather_code,apparent_temperature,"
      "relative_humidity_2m,is_day"
      "&daily=temperature_2m_max,temperature_2m_min"
      "&forecast_days=2&forecast_hours=12&timezone=auto&timeformat=unixtime",
      url.c_str());
}

static void test_open_meteo_url_handles_widest_coordinates() {
  const std::string url = BuildOpenMeteoForecastUrl(-90.0f, -180.0f);
  TEST_ASSERT_NOT_NULL(strstr(url.c_str(), "latitude=-90.0000&longitude=-180.0000"));
  TEST_ASSERT_NOT_NULL(strstr(url.c_str(), "&forecast_hours=12&timezone=auto&timeformat=unixtime"));
}

static void test_refresh_policy_requests_initially() {
  WeatherRefreshPolicy policy;
  uint32_t generation = 99;
  TEST_ASSERT_TRUE(policy.BeginRequest(0, 60000, &generation));
  TEST_ASSERT_EQUAL_UINT32(0, generation);
  TEST_ASSERT_FALSE(policy.BeginRequest(0, 60000, nullptr));
}

static void test_refresh_policy_keeps_success_fresh_until_stale() {
  WeatherRefreshPolicy policy;
  uint32_t generation;
  TEST_ASSERT_TRUE(policy.BeginRequest(100, 60000, &generation));
  TEST_ASSERT_TRUE(policy.Complete(generation, true, 100) ==
                   WeatherRefreshPolicy::Completion::kSuccess);
  TEST_ASSERT_TRUE(policy.HasCurrentData());
  TEST_ASSERT_FALSE(policy.BeginRequest(60099, 60000, nullptr));
  TEST_ASSERT_TRUE(policy.BeginRequest(60100, 60000, nullptr));
}

static void test_refresh_policy_refreshes_when_success_becomes_stale() {
  WeatherRefreshPolicy policy;
  uint32_t generation;
  TEST_ASSERT_TRUE(policy.BeginRequest(0, 100, &generation));
  TEST_ASSERT_TRUE(policy.Complete(generation, true, 0) ==
                   WeatherRefreshPolicy::Completion::kSuccess);
  TEST_ASSERT_TRUE(policy.BeginRequest(100, 100, &generation));
  TEST_ASSERT_TRUE(policy.Complete(generation, true, 100) ==
                   WeatherRefreshPolicy::Completion::kSuccess);
  TEST_ASSERT_FALSE(policy.BeginRequest(101, 100, nullptr));
}

static void test_refresh_policy_preserves_same_location_data_after_failure() {
  WeatherRefreshPolicy policy;
  uint32_t generation;
  TEST_ASSERT_TRUE(policy.BeginRequest(0, 100, &generation));
  TEST_ASSERT_TRUE(policy.Complete(generation, true, 0) ==
                   WeatherRefreshPolicy::Completion::kSuccess);
  TEST_ASSERT_TRUE(policy.BeginRequest(100, 100, &generation));
  TEST_ASSERT_TRUE(policy.Complete(generation, false, 100) ==
                   WeatherRefreshPolicy::Completion::kFailure);
  TEST_ASSERT_TRUE(policy.HasCurrentData());
}

static void test_refresh_policy_retries_failure_after_backoff() {
  WeatherRefreshPolicy policy;
  uint32_t generation;
  TEST_ASSERT_TRUE(policy.BeginRequest(10, 60000, &generation));
  TEST_ASSERT_TRUE(policy.Complete(generation, false, 10) ==
                   WeatherRefreshPolicy::Completion::kFailure);
  TEST_ASSERT_FALSE(policy.BeginRequest(30009, 60000, nullptr));
  TEST_ASSERT_TRUE(policy.BeginRequest(30010, 60000, nullptr));
}

static void test_refresh_policy_forced_invalidation_hides_old_data() {
  WeatherRefreshPolicy policy;
  uint32_t old_generation;
  TEST_ASSERT_TRUE(policy.BeginRequest(0, 60000, &old_generation));
  TEST_ASSERT_TRUE(policy.Complete(old_generation, true, 0) ==
                   WeatherRefreshPolicy::Completion::kSuccess);
  TEST_ASSERT_TRUE(policy.HasCurrentData());
  policy.Invalidate();
  TEST_ASSERT_FALSE(policy.HasCurrentData());
  uint32_t generation;
  TEST_ASSERT_TRUE(policy.BeginRequest(1, 60000, &generation));
  TEST_ASSERT_EQUAL_UINT32(old_generation + 1, generation);
  TEST_ASSERT_TRUE(policy.Complete(generation, false, 1) ==
                   WeatherRefreshPolicy::Completion::kFailure);
  TEST_ASSERT_FALSE(policy.HasCurrentData());
}

static void test_refresh_policy_rejects_old_inflight_completion() {
  WeatherRefreshPolicy policy;
  uint32_t old_generation;
  TEST_ASSERT_TRUE(policy.BeginRequest(0, 60000, &old_generation));
  policy.Invalidate();
  TEST_ASSERT_TRUE(policy.Complete(old_generation, true, 1) ==
                   WeatherRefreshPolicy::Completion::kIgnored);
  TEST_ASSERT_FALSE(policy.HasCurrentData());
  uint32_t generation;
  TEST_ASSERT_TRUE(policy.BeginRequest(1, 60000, &generation));
  TEST_ASSERT_EQUAL_UINT32(old_generation + 1, generation);
}

static void test_refresh_policy_handles_millis_wraparound() {
  WeatherRefreshPolicy policy;
  uint32_t generation;
  TEST_ASSERT_TRUE(policy.BeginRequest(0xfffffff0U, 64, &generation));
  TEST_ASSERT_TRUE(policy.Complete(generation, true, 0xfffffff0U) ==
                   WeatherRefreshPolicy::Completion::kSuccess);
  TEST_ASSERT_FALSE(policy.BeginRequest(0x00000020U, 64, nullptr));
  TEST_ASSERT_TRUE(policy.BeginRequest(0x00000030U, 64, nullptr));
}

static void test_wmo_clear_maps_without_time_of_day() {
  TEST_ASSERT_TRUE(WmoToCondition(0) == WeatherCondition::SUNNY);
  TEST_ASSERT_TRUE(WmoToCondition(1) == WeatherCondition::SUNNY);
}

static void test_wmo_maps_each_group() {
  TEST_ASSERT_TRUE(WmoToCondition(2) == WeatherCondition::PARTLYCLOUDY);
  TEST_ASSERT_TRUE(WmoToCondition(3) == WeatherCondition::CLOUDY);
  TEST_ASSERT_TRUE(WmoToCondition(45) == WeatherCondition::FOG);
  TEST_ASSERT_TRUE(WmoToCondition(48) == WeatherCondition::FOG);
  TEST_ASSERT_TRUE(WmoToCondition(51) == WeatherCondition::DRIZZLE);
  TEST_ASSERT_TRUE(WmoToCondition(55) == WeatherCondition::DRIZZLE);
  TEST_ASSERT_TRUE(WmoToCondition(56) ==
                   WeatherCondition::FREEZING_DRIZZLE);
  TEST_ASSERT_TRUE(WmoToCondition(61) == WeatherCondition::RAINY);
  TEST_ASSERT_TRUE(WmoToCondition(80) == WeatherCondition::RAINY);
  TEST_ASSERT_TRUE(WmoToCondition(65) == WeatherCondition::POURING);
  TEST_ASSERT_TRUE(WmoToCondition(82) == WeatherCondition::POURING);
  TEST_ASSERT_TRUE(WmoToCondition(66) == WeatherCondition::FREEZING_RAIN);
  TEST_ASSERT_TRUE(WmoToCondition(71) == WeatherCondition::SNOWY);
  TEST_ASSERT_TRUE(WmoToCondition(86) == WeatherCondition::SNOWY);
  TEST_ASSERT_TRUE(WmoToCondition(77) == WeatherCondition::SNOW_GRAINS);
  TEST_ASSERT_TRUE(WmoToCondition(95) == WeatherCondition::THUNDERSTORM);
  TEST_ASSERT_TRUE(WmoToCondition(96) ==
                   WeatherCondition::HAIL_THUNDERSTORM);
  TEST_ASSERT_TRUE(WmoToCondition(99) ==
                   WeatherCondition::HAIL_THUNDERSTORM);
}

static void test_wmo_unknown_code_falls_back() {
  TEST_ASSERT_TRUE(WmoToCondition(4) == WeatherCondition::UNKNOWN);
  TEST_ASSERT_TRUE(WmoToCondition(-1) == WeatherCondition::UNKNOWN);
  TEST_ASSERT_TRUE(WmoToCondition(100) == WeatherCondition::UNKNOWN);
}

static void test_weather_effect_maps_every_condition() {
  struct Expected {
    WeatherCondition condition;
    CloudCover clouds;
    PrecipitationKind precipitation;
    PrecipitationIntensity intensity;
    bool fog;
    bool freezing;
    bool storm;
  };
  constexpr Expected kExpected[] = {
      {WeatherCondition::UNKNOWN, CloudCover::NONE, PrecipitationKind::NONE,
       PrecipitationIntensity::NONE, false, false, false},
      {WeatherCondition::SUNNY, CloudCover::NONE, PrecipitationKind::NONE,
       PrecipitationIntensity::NONE, false, false, false},
      {WeatherCondition::PARTLYCLOUDY, CloudCover::PARTLY_CLOUDY,
       PrecipitationKind::NONE, PrecipitationIntensity::NONE, false, false,
       false},
      {WeatherCondition::CLOUDY, CloudCover::CLOUDY, PrecipitationKind::NONE,
       PrecipitationIntensity::NONE, false, false, false},
      {WeatherCondition::FOG, CloudCover::NONE, PrecipitationKind::NONE,
       PrecipitationIntensity::NONE, true, false, false},
      {WeatherCondition::DRIZZLE, CloudCover::OVERCAST,
       PrecipitationKind::DRIZZLE, PrecipitationIntensity::SPARSE, false,
       false, false},
      {WeatherCondition::FREEZING_DRIZZLE, CloudCover::OVERCAST,
       PrecipitationKind::DRIZZLE, PrecipitationIntensity::SPARSE, false, true,
       false},
      {WeatherCondition::RAINY, CloudCover::OVERCAST, PrecipitationKind::RAIN,
       PrecipitationIntensity::MEDIUM, false, false, false},
      {WeatherCondition::POURING, CloudCover::OVERCAST,
       PrecipitationKind::RAIN, PrecipitationIntensity::HEAVY, false, false,
       false},
      {WeatherCondition::FREEZING_RAIN, CloudCover::OVERCAST,
       PrecipitationKind::RAIN, PrecipitationIntensity::MEDIUM, false, true,
       false},
      {WeatherCondition::SNOWY, CloudCover::OVERCAST, PrecipitationKind::SNOW,
       PrecipitationIntensity::MEDIUM, false, false, false},
      {WeatherCondition::SNOW_GRAINS, CloudCover::OVERCAST,
       PrecipitationKind::SNOW_GRAINS, PrecipitationIntensity::MEDIUM, false,
       false, false},
      {WeatherCondition::THUNDERSTORM, CloudCover::OVERCAST,
       PrecipitationKind::RAIN, PrecipitationIntensity::HEAVY, false, false,
       true},
      {WeatherCondition::HAIL_THUNDERSTORM, CloudCover::OVERCAST,
       PrecipitationKind::HAIL, PrecipitationIntensity::HEAVY, false, false,
       true},
  };
  for (const Expected &expected : kExpected) {
    const WeatherEffect actual = WeatherEffectFor(expected.condition);
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(expected.clouds),
                            static_cast<uint8_t>(actual.clouds));
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(expected.precipitation),
                            static_cast<uint8_t>(actual.precipitation));
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(expected.intensity),
                            static_cast<uint8_t>(actual.intensity));
    TEST_ASSERT_EQUAL(expected.fog, actual.fog);
    TEST_ASSERT_EQUAL(expected.freezing, actual.freezing);
    TEST_ASSERT_EQUAL(expected.storm, actual.storm);
  }
}

static void test_weather_transition_first_condition_is_settled() {
  WeatherTransitionState transition;
  transition.Update(WeatherCondition::SUNNY, 100u);

  TEST_ASSERT_TRUE(transition.initialized());
  TEST_ASSERT_FALSE(transition.transitioning());
  TEST_ASSERT_EQUAL_FLOAT(1.0f, transition.blend());
  TEST_ASSERT_TRUE(transition.outgoing_condition() == WeatherCondition::SUNNY);
  TEST_ASSERT_TRUE(transition.incoming_condition() == WeatherCondition::SUNNY);
  TEST_ASSERT_EQUAL_UINT8(
      static_cast<uint8_t>(transition.outgoing_effect().precipitation),
      static_cast<uint8_t>(PrecipitationKind::NONE));
  TEST_ASSERT_EQUAL_UINT8(
      static_cast<uint8_t>(transition.incoming_effect().precipitation),
      static_cast<uint8_t>(PrecipitationKind::NONE));
}

static void test_weather_transition_blends_and_settles() {
  WeatherTransitionState transition;
  transition.Update(WeatherCondition::SUNNY, 0u);
  transition.Update(WeatherCondition::RAINY, 100u);
  const uint64_t duration_ms = transition.duration_ms();

  TEST_ASSERT_TRUE(transition.transitioning());
  TEST_ASSERT_EQUAL_FLOAT(0.0f, transition.blend());
  TEST_ASSERT_TRUE(transition.outgoing_condition() == WeatherCondition::SUNNY);
  TEST_ASSERT_TRUE(transition.incoming_condition() == WeatherCondition::RAINY);
  TEST_ASSERT_EQUAL_UINT8(
      static_cast<uint8_t>(transition.outgoing_effect().precipitation),
      static_cast<uint8_t>(PrecipitationKind::NONE));
  TEST_ASSERT_EQUAL_UINT8(
      static_cast<uint8_t>(transition.incoming_effect().precipitation),
      static_cast<uint8_t>(PrecipitationKind::RAIN));

  transition.Update(WeatherCondition::RAINY, 100u + duration_ms / 2u);
  TEST_ASSERT_TRUE(transition.transitioning());
  TEST_ASSERT_FLOAT_WITHIN(0.0001f, 0.5f, transition.blend());

  transition.Update(WeatherCondition::RAINY, 100u + duration_ms);
  TEST_ASSERT_FALSE(transition.transitioning());
  TEST_ASSERT_EQUAL_FLOAT(1.0f, transition.blend());
  TEST_ASSERT_TRUE(transition.outgoing_condition() == WeatherCondition::RAINY);
  TEST_ASSERT_TRUE(transition.incoming_condition() == WeatherCondition::RAINY);

  transition.Update(WeatherCondition::RAINY, 100u + duration_ms + 500u);
  TEST_ASSERT_FALSE(transition.transitioning());
  TEST_ASSERT_EQUAL_FLOAT(1.0f, transition.blend());
}

static void test_weather_transition_defers_retarget_without_jump() {
  WeatherTransitionState transition;
  transition.Update(WeatherCondition::SUNNY, 0u);
  transition.Update(WeatherCondition::RAINY, 100u);
  const uint64_t duration_ms = transition.duration_ms();
  transition.Update(WeatherCondition::SNOWY, 100u + duration_ms / 2u);

  // A new target does not replace the active sunny-to-rain blend.
  TEST_ASSERT_TRUE(transition.transitioning());
  TEST_ASSERT_FLOAT_WITHIN(0.0001f, 0.5f, transition.blend());
  TEST_ASSERT_TRUE(transition.outgoing_condition() == WeatherCondition::SUNNY);
  TEST_ASSERT_TRUE(transition.incoming_condition() == WeatherCondition::RAINY);

  // The transition endpoint and the next transition's blend-zero frame are
  // both rain, so observing snow cannot create a rendered jump.
  transition.Update(WeatherCondition::SNOWY, 100u + duration_ms);
  TEST_ASSERT_TRUE(transition.transitioning());
  TEST_ASSERT_EQUAL_FLOAT(0.0f, transition.blend());
  TEST_ASSERT_TRUE(transition.outgoing_condition() == WeatherCondition::RAINY);
  TEST_ASSERT_TRUE(transition.incoming_condition() == WeatherCondition::SNOWY);
  TEST_ASSERT_EQUAL_UINT8(
      static_cast<uint8_t>(transition.outgoing_effect().precipitation),
      static_cast<uint8_t>(PrecipitationKind::RAIN));
  TEST_ASSERT_EQUAL_UINT8(
      static_cast<uint8_t>(transition.incoming_effect().precipitation),
      static_cast<uint8_t>(PrecipitationKind::SNOW));
}

static void test_weather_transition_uses_latest_deferred_condition() {
  WeatherTransitionState transition;
  transition.Update(WeatherCondition::SUNNY, 0u);
  transition.Update(WeatherCondition::RAINY, 100u);
  const uint64_t first_ms = transition.duration_ms();
  transition.Update(WeatherCondition::SNOWY, 100u + first_ms / 2u);
  transition.Update(WeatherCondition::CLOUDY, 100u + first_ms * 3u / 4u);

  // Cloudy supersedes snowy while sunny-to-rain finishes unchanged.
  TEST_ASSERT_TRUE(transition.transitioning());
  TEST_ASSERT_FLOAT_WITHIN(0.0001f, 0.75f, transition.blend());
  TEST_ASSERT_TRUE(transition.outgoing_condition() == WeatherCondition::SUNNY);
  TEST_ASSERT_TRUE(transition.incoming_condition() == WeatherCondition::RAINY);

  transition.Update(WeatherCondition::CLOUDY, 100u + first_ms);
  TEST_ASSERT_TRUE(transition.transitioning());
  TEST_ASSERT_EQUAL_FLOAT(0.0f, transition.blend());
  TEST_ASSERT_TRUE(transition.outgoing_condition() == WeatherCondition::RAINY);
  TEST_ASSERT_TRUE(transition.incoming_condition() == WeatherCondition::CLOUDY);

  const uint64_t second_ms = transition.duration_ms();
  transition.Update(WeatherCondition::CLOUDY, 100u + first_ms + second_ms);
  TEST_ASSERT_FALSE(transition.transitioning());
  TEST_ASSERT_EQUAL_FLOAT(1.0f, transition.blend());
  TEST_ASSERT_TRUE(transition.outgoing_condition() == WeatherCondition::CLOUDY);
  TEST_ASSERT_TRUE(transition.incoming_condition() == WeatherCondition::CLOUDY);

  // Repeating the settled condition is stable and starts no new handoff.
  transition.Update(WeatherCondition::CLOUDY,
                    100u + first_ms + second_ms + 500u);
  TEST_ASSERT_FALSE(transition.transitioning());
  TEST_ASSERT_EQUAL_FLOAT(1.0f, transition.blend());
}

static void test_weather_transition_duration_scales_with_changed_traits() {
  // One differing trait is the shortest handoff; every trait differing is the
  // longest, and durations never leave the declared bounds.
  TEST_ASSERT_EQUAL_UINT64(
      kWeatherTransitionMinDurationMs,
      WeatherTransitionDurationMs(WeatherCondition::SUNNY,
                                  WeatherCondition::PARTLYCLOUDY));
  TEST_ASSERT_EQUAL_UINT64(
      kWeatherTransitionMinDurationMs,
      WeatherTransitionDurationMs(WeatherCondition::RAINY,
                                  WeatherCondition::POURING));

  // Only the falling kind differs between rain and snow, so it stays brief.
  TEST_ASSERT_EQUAL_UINT64(
      kWeatherTransitionMinDurationMs,
      WeatherTransitionDurationMs(WeatherCondition::RAINY,
                                  WeatherCondition::SNOWY));

  const uint64_t rain_to_storm = WeatherTransitionDurationMs(
      WeatherCondition::RAINY, WeatherCondition::THUNDERSTORM);
  const uint64_t sunny_to_hail = WeatherTransitionDurationMs(
      WeatherCondition::SUNNY, WeatherCondition::HAIL_THUNDERSTORM);
  TEST_ASSERT_TRUE(rain_to_storm > kWeatherTransitionMinDurationMs);
  TEST_ASSERT_TRUE(sunny_to_hail > rain_to_storm);
  TEST_ASSERT_TRUE(sunny_to_hail <= kWeatherTransitionMaxDurationMs);

  // Direction does not change how long a handoff takes.
  TEST_ASSERT_EQUAL_UINT64(
      sunny_to_hail,
      WeatherTransitionDurationMs(WeatherCondition::HAIL_THUNDERSTORM,
                                  WeatherCondition::SUNNY));

  for (uint8_t from = 0; from <= static_cast<uint8_t>(
                                    WeatherCondition::HAIL_THUNDERSTORM);
       from++) {
    for (uint8_t to = 0;
         to <= static_cast<uint8_t>(WeatherCondition::HAIL_THUNDERSTORM);
         to++) {
      const uint64_t duration_ms = WeatherTransitionDurationMs(
          static_cast<WeatherCondition>(from),
          static_cast<WeatherCondition>(to));
      TEST_ASSERT_TRUE(duration_ms >= kWeatherTransitionMinDurationMs);
      TEST_ASSERT_TRUE(duration_ms <= kWeatherTransitionMaxDurationMs);
    }
  }
}

static void test_weather_mix_moves_graded_traits_continuously() {
  const WeatherEffect sunny = WeatherEffectFor(WeatherCondition::SUNNY);
  const WeatherEffect overcast = WeatherEffectFor(WeatherCondition::CLOUDY);
  const WeatherEffect fog = WeatherEffectFor(WeatherCondition::FOG);

  // Cover, fog, freezing, and storm are single moving quantities, so a scene
  // never holds two states of the same trait at once.
  TEST_ASSERT_EQUAL_FLOAT(0.0f, MixWeatherEffects(sunny, overcast, 0.0f)
                                    .cloud_cover);
  TEST_ASSERT_EQUAL_FLOAT(CloudCoverLevel(CloudCover::CLOUDY),
                          MixWeatherEffects(sunny, overcast, 1.0f).cloud_cover);
  const float midpoint =
      MixWeatherEffects(sunny, overcast, 0.5f).cloud_cover;
  TEST_ASSERT_TRUE(midpoint > 0.0f &&
                   midpoint < CloudCoverLevel(CloudCover::CLOUDY));

  TEST_ASSERT_EQUAL_FLOAT(0.0f, MixWeatherEffects(sunny, fog, 0.0f).fog);
  TEST_ASSERT_EQUAL_FLOAT(1.0f, MixWeatherEffects(sunny, fog, 1.0f).fog);
  TEST_ASSERT_FLOAT_WITHIN(0.0001f, 0.5f,
                           MixWeatherEffects(sunny, fog, 0.5f).fog);

  // The curve eases at both ends, so a handoff neither starts nor stops with a
  // visible jump.
  TEST_ASSERT_TRUE(MixWeatherEffects(sunny, fog, 0.05f).fog < 0.05f);
  TEST_ASSERT_TRUE(MixWeatherEffects(sunny, fog, 0.95f).fog > 0.95f);

  // A monotone quantity never reverses on its way across.
  float previous = 0.0f;
  for (int step = 0; step <= 100; step++) {
    const float value =
        MixWeatherEffects(sunny, overcast, step / 100.0f).cloud_cover;
    TEST_ASSERT_TRUE(value >= previous - 0.0001f);
    previous = value;
  }
}

static void test_weather_mix_hands_over_precipitation_by_field() {
  const WeatherEffect rainy = WeatherEffectFor(WeatherCondition::RAINY);
  const WeatherEffect pouring = WeatherEffectFor(WeatherCondition::POURING);
  const WeatherEffect snowy = WeatherEffectFor(WeatherCondition::SNOWY);
  const WeatherEffect sunny = WeatherEffectFor(WeatherCondition::SUNNY);

  // An unchanged field is one continuous set of particles.
  const WeatherEffectMix steady = MixWeatherEffects(rainy, rainy, 0.5f);
  TEST_ASSERT_EQUAL_UINT8(1u, steady.precipitation_count);
  TEST_ASSERT_EQUAL_FLOAT(1.0f, steady.precipitation[0].weight);

  // Different kinds cannot share particles, so each field holds its own share
  // and the two shares always account for exactly one field's worth.
  const WeatherEffectMix swap = MixWeatherEffects(rainy, snowy, 0.5f);
  TEST_ASSERT_EQUAL_UINT8(2u, swap.precipitation_count);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(PrecipitationKind::RAIN),
                          static_cast<uint8_t>(swap.precipitation[0].kind));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(PrecipitationKind::SNOW),
                          static_cast<uint8_t>(swap.precipitation[1].kind));
  TEST_ASSERT_FLOAT_WITHIN(
      0.0001f, 1.0f,
      swap.precipitation[0].weight + swap.precipitation[1].weight);

  // A cadence change is also a separate field, so no drop changes speed.
  const WeatherEffectMix faster = MixWeatherEffects(rainy, pouring, 0.5f);
  TEST_ASSERT_EQUAL_UINT8(2u, faster.precipitation_count);
  TEST_ASSERT_FLOAT_WITHIN(
      0.0001f, 1.0f,
      faster.precipitation[0].weight + faster.precipitation[1].weight);

  // The endpoints carry only the condition that owns them.
  const WeatherEffectMix start = MixWeatherEffects(sunny, rainy, 0.0f);
  TEST_ASSERT_EQUAL_UINT8(0u, start.precipitation_count);
  const WeatherEffectMix end = MixWeatherEffects(sunny, rainy, 1.0f);
  TEST_ASSERT_EQUAL_UINT8(1u, end.precipitation_count);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(PrecipitationKind::RAIN),
                          static_cast<uint8_t>(end.precipitation[0].kind));
  TEST_ASSERT_EQUAL_FLOAT(1.0f, end.precipitation[0].weight);

  // A settled condition resolves to the plain condition it maps to.
  const WeatherEffectMix settled = MixWeatherEffects(snowy, snowy, 1.0f);
  TEST_ASSERT_EQUAL_UINT8(1u, settled.precipitation_count);
  TEST_ASSERT_EQUAL_FLOAT(0.0f, settled.fog);
  TEST_ASSERT_EQUAL_FLOAT(0.0f, settled.storm);
  TEST_ASSERT_EQUAL_FLOAT(CloudCoverLevel(CloudCover::OVERCAST),
                          settled.cloud_cover);
}

static void test_weather_animation_clock_resume_rebases_without_catch_up() {
  WeatherAnimationClock clock;
  clock.Resume(100u);
  TEST_ASSERT_EQUAL_UINT64(0u, clock.elapsed_ms());
  clock.Tick(150u);
  TEST_ASSERT_EQUAL_UINT64(50u, clock.elapsed_ms());

  clock.Resume(10000u);
  TEST_ASSERT_EQUAL_UINT64(50u, clock.elapsed_ms());
  clock.Tick(10025u);
  TEST_ASSERT_EQUAL_UINT64(75u, clock.elapsed_ms());

  clock.Resume(20000u);
  TEST_ASSERT_EQUAL_UINT64(75u, clock.elapsed_ms());
  clock.Tick(20040u);
  TEST_ASSERT_EQUAL_UINT64(115u, clock.elapsed_ms());
}

static void test_weather_animation_clock_survives_millis_wraparound() {
  WeatherAnimationClock clock;
  clock.Reset(0xfffffff0u);
  clock.Tick(0x00000010u);
  TEST_ASSERT_EQUAL_UINT64(32u, clock.elapsed_ms());
  clock.Resume(0xfffffff0u);
  clock.Tick(0x00000010u);
  TEST_ASSERT_EQUAL_UINT64(64u, clock.elapsed_ms());
  TEST_ASSERT_EQUAL_UINT32(32u, ElapsedMillis(0x00000010u, 0xfffffff0u));
}

static void test_weather_animation_phase_and_hash_are_deterministic() {
  const uint32_t hash = WeatherHash(0x12345678u);
  TEST_ASSERT_EQUAL_UINT32(hash, WeatherHash(0x12345678u));
  TEST_ASSERT_NOT_EQUAL(hash, WeatherHash(0x12345679u));
  TEST_ASSERT_EQUAL_UINT32(AnimationPhase(123456u, 3072u, 19u),
                            AnimationPhase(123456u, 3072u, 19u));
  TEST_ASSERT_LESS_THAN(3072u, AnimationPhase(123456u, 3072u, 19u));
  TEST_ASSERT_EQUAL_UINT32(0u, AnimationPhase(123456u, 0u, 19u));
}

static void test_fog_density_is_bounded_smooth_and_horizontally_seamless() {
  constexpr uint32_t kWidth = 64u;
  // Bounded, deterministic, and defined everywhere the renderer samples.
  for (uint64_t t = 0; t < 90000u; t += 4321u) {
    for (int y = 0; y < 64; y += 7) {
      for (int x = 0; x < 64; x += 5) {
        const float v = FogDensityAt(x, y, t, kWidth);
        TEST_ASSERT_TRUE(v >= 0.0f && v <= 1.0f);
        TEST_ASSERT_EQUAL_FLOAT(v, FogDensityAt(x, y, t, kWidth));
      }
    }
  }

  // Seamless across the horizontal repeat: sampling one full width apart lands
  // on the same point of the field, so a drifting bank never shows a join.
  for (uint64_t t = 0; t < 90000u; t += 7919u) {
    for (int y = 0; y < 64; y += 9) {
      for (int x = 0; x < 64; x += 6) {
        TEST_ASSERT_FLOAT_WITHIN(
            0.0005f, FogDensityAt(x, y, t, kWidth),
            FogDensityAt(x + static_cast<int>(kWidth), y, t, kWidth));
      }
    }
  }

  // Smooth, not per-pixel noise: neighbouring samples stay close together, so
  // the field reads as a continuous medium rather than static.
  float worst_step = 0.0f;
  for (int y = 20; y < 64; y++) {
    for (int x = 0; x < 64; x++) {
      const float here = FogDensityAt(x, y, 5000u, kWidth);
      const float right = FogDensityAt(x + 1, y, 5000u, kWidth);
      const float below = FogDensityAt(x, y + 1, 5000u, kWidth);
      const float step = std::fabs(right - here) > std::fabs(below - here)
                             ? std::fabs(right - here)
                             : std::fabs(below - here);
      if (step > worst_step)
        worst_step = step;
    }
  }
  TEST_ASSERT_TRUE(worst_step < 0.15f);

  // A degenerate repeat width is inert rather than undefined.
  TEST_ASSERT_EQUAL_FLOAT(0.0f, FogDensityAt(3.0f, 4.0f, 1234u, 0u));
}

static void test_lightning_schedule_is_irregular_bounded_and_deterministic() {
  const LightningState first = LightningAt(true, 0u);
  TEST_ASSERT_TRUE(first.intensity != 0u);
  TEST_ASSERT_EQUAL_UINT32(0u, first.event_index);

  // Cover all 16 maximum-length slots and the first event of the next cycle.
  constexpr uint64_t kScheduleSpanMs =
      static_cast<uint64_t>(kLightningMaxIntervalMs) * 16u +
      kLightningDurationMs + 1u;
  bool was_active = false;
  uint64_t previous_start_ms = 0;
  uint32_t event_count = 0;
  uint32_t active_duration_ms = 0;
  uint8_t peak_intensity = 0;
  for (uint64_t elapsed_ms = 0; elapsed_ms < kScheduleSpanMs; elapsed_ms++) {
    const LightningState state = LightningAt(true, elapsed_ms);
    const LightningState repeat = LightningAt(true, elapsed_ms);
    TEST_ASSERT_EQUAL_UINT8(state.intensity, repeat.intensity);
    TEST_ASSERT_EQUAL_UINT32(state.bolt_seed, repeat.bolt_seed);
    TEST_ASSERT_EQUAL_UINT32(state.event_index, repeat.event_index);
    TEST_ASSERT_TRUE(state.intensity <= kLightningMaxIntensity);

    const bool active = state.intensity != 0u;
    if (active && !was_active) {
      TEST_ASSERT_EQUAL_UINT32(event_count, state.event_index);
      if (event_count != 0u) {
        const uint64_t interval_ms = elapsed_ms - previous_start_ms;
        TEST_ASSERT_TRUE(interval_ms >= kLightningMinIntervalMs);
        TEST_ASSERT_TRUE(interval_ms <= kLightningMaxIntervalMs);
      }
      previous_start_ms = elapsed_ms;
      event_count++;
      active_duration_ms = 0;
      peak_intensity = 0;
    }
    if (active) {
      active_duration_ms++;
      if (state.intensity > peak_intensity)
        peak_intensity = state.intensity;
    }
    if (!active && was_active) {
      TEST_ASSERT_EQUAL_UINT32(kLightningDurationMs, active_duration_ms);
      TEST_ASSERT_EQUAL_UINT8(kLightningMaxIntensity, peak_intensity);
    }
    was_active = active;
  }
  TEST_ASSERT_TRUE(event_count >= 17u);
}

static void test_lightning_is_gated_by_storm_trait_and_survives_millis_wrap() {
  constexpr uint64_t kActiveElapsedMs = 12047u;
  for (uint8_t condition = static_cast<uint8_t>(WeatherCondition::UNKNOWN);
       condition <= static_cast<uint8_t>(WeatherCondition::HAIL_THUNDERSTORM);
       condition++) {
    const WeatherEffect effect =
        WeatherEffectFor(static_cast<WeatherCondition>(condition));
    const LightningState state = LightningAt(effect.storm, kActiveElapsedMs);
    if (effect.storm) {
      TEST_ASSERT_TRUE(state.intensity != 0u);
    } else {
      TEST_ASSERT_EQUAL_UINT8(0u, state.intensity);
      for (uint64_t elapsed_ms = 0; elapsed_ms < 30000u;
           elapsed_ms += 137u)
        TEST_ASSERT_EQUAL_UINT8(
            0u, LightningAt(effect.storm, elapsed_ms).intensity);
    }
  }

  WeatherAnimationClock clock;
  clock.Reset(0xfffff000u);
  clock.Tick(static_cast<uint32_t>(0xfffff000u + kActiveElapsedMs));
  TEST_ASSERT_EQUAL_UINT64(kActiveElapsedMs, clock.elapsed_ms());
  const LightningState direct = LightningAt(true, kActiveElapsedMs);
  const LightningState wrapped = LightningAt(true, clock.elapsed_ms());
  TEST_ASSERT_EQUAL_UINT8(direct.intensity, wrapped.intensity);
  TEST_ASSERT_EQUAL_UINT32(direct.bolt_seed, wrapped.bolt_seed);
  TEST_ASSERT_EQUAL_UINT32(direct.event_index, wrapped.event_index);
}

static void test_weather_particle_kinematics_cover_precipitation_intensity() {
  const PrecipitationKinematics drizzle = PrecipitationKinematicsFor(
      PrecipitationKind::DRIZZLE, PrecipitationIntensity::SPARSE);
  const PrecipitationKinematics rain = PrecipitationKinematicsFor(
      PrecipitationKind::RAIN, PrecipitationIntensity::MEDIUM);
  const PrecipitationKinematics heavy_rain = PrecipitationKinematicsFor(
      PrecipitationKind::RAIN, PrecipitationIntensity::HEAVY);
  const PrecipitationKinematics snow = PrecipitationKinematicsFor(
      PrecipitationKind::SNOW, PrecipitationIntensity::MEDIUM);
  const PrecipitationKinematics grains = PrecipitationKinematicsFor(
      PrecipitationKind::SNOW_GRAINS, PrecipitationIntensity::MEDIUM);
  const PrecipitationKinematics hail = PrecipitationKinematicsFor(
      PrecipitationKind::HAIL, PrecipitationIntensity::HEAVY);
  TEST_ASSERT_EQUAL_UINT32(6144u, drizzle.fall_period_ms);
  TEST_ASSERT_EQUAL_INT8(1, drizzle.drift_px);
  TEST_ASSERT_EQUAL_UINT32(3072u, rain.fall_period_ms);
  TEST_ASSERT_EQUAL_INT8(3, rain.drift_px);
  TEST_ASSERT_EQUAL_UINT32(2048u, heavy_rain.fall_period_ms);
  TEST_ASSERT_EQUAL_INT8(3, heavy_rain.drift_px);
  TEST_ASSERT_TRUE(drizzle.fall_period_ms > rain.fall_period_ms);
  TEST_ASSERT_TRUE(rain.fall_period_ms > heavy_rain.fall_period_ms);
  TEST_ASSERT_EQUAL_UINT32(11200u, snow.fall_period_ms);
  TEST_ASSERT_EQUAL_INT8(3, snow.drift_px);
  TEST_ASSERT_EQUAL_UINT32(3200u, grains.fall_period_ms);
  TEST_ASSERT_EQUAL_INT8(1, grains.drift_px);
  TEST_ASSERT_EQUAL_UINT32(1400u, hail.fall_period_ms);
  TEST_ASSERT_EQUAL_INT8(1, hail.drift_px);
  TEST_ASSERT_TRUE(snow.fall_period_ms > grains.fall_period_ms);
  TEST_ASSERT_TRUE(grains.fall_period_ms > hail.fall_period_ms);

  // Only rain resolves a cadence per intensity; the others ignore it.
  for (const PrecipitationKind kind :
       {PrecipitationKind::DRIZZLE, PrecipitationKind::SNOW,
        PrecipitationKind::SNOW_GRAINS, PrecipitationKind::HAIL}) {
    const PrecipitationKinematics sparse =
        PrecipitationKinematicsFor(kind, PrecipitationIntensity::SPARSE);
    const PrecipitationKinematics heavy =
        PrecipitationKinematicsFor(kind, PrecipitationIntensity::HEAVY);
    TEST_ASSERT_EQUAL_UINT32(sparse.fall_period_ms, heavy.fall_period_ms);
    TEST_ASSERT_EQUAL_INT8(sparse.drift_px, heavy.drift_px);
  }
  TEST_ASSERT_EQUAL_UINT32(
      600u, AnimationPhase(2000u, hail.fall_period_ms, 0u));
}

// Equalizer DSP: spectrum analysis and EqualizerProcessor windowing/levels.
static void fill_sine(float *buf, int n, float freq_bin, float amp,
                      float offset = 0.0f) {
  for (int i = 0; i < n; i++) {
    buf[i] = offset + amp * std::sin(2.0f * static_cast<float>(M_PI) *
                                      freq_bin * i / n);
  }
}

static int max_band(const SpectrumBands &s) {
  int idx = 0;
  for (int b = 1; b < kBands; b++)
    if (s.magnitude[b] > s.magnitude[idx]) idx = b;
  return idx;
}


static void test_low_tone_hits_low_band() {
  float buf[kFftSize];
  fill_sine(buf, kFftSize, 4, 1000.0f);  // 4 cycles/window = low
  const SpectrumBands s = AnalyzeWindow(buf);
  TEST_ASSERT_TRUE(s.valid);
  TEST_ASSERT_LESS_THAN(kBands / 2, max_band(s));
}

static void test_high_tone_hits_high_band() {
  float buf[kFftSize];
  // 90 cycles/window is near the top of the folded range (kBandTopBin = 96).
  fill_sine(buf, kFftSize, 90, 1000.0f);
  const SpectrumBands s = AnalyzeWindow(buf);
  TEST_ASSERT_TRUE(s.valid);
  TEST_ASSERT_GREATER_OR_EQUAL(kBands / 2, max_band(s));
}

// Distinct low vs high tones land in different bands.
static void test_low_and_high_differ() {
  float lo[kFftSize], hi[kFftSize];
  fill_sine(lo, kFftSize, 3, 1000.0f);
  fill_sine(hi, kFftSize, 180, 1000.0f);
  const SpectrumBands sl = AnalyzeWindow(lo);
  const SpectrumBands sh = AnalyzeWindow(hi);
  TEST_ASSERT_LESS_THAN(max_band(sh), max_band(sl));
}

// A pure tone of amplitude A reads ~A magnitude in its band (norm check).
static void test_magnitude_tracks_amplitude() {
  float buf[kFftSize];
  fill_sine(buf, kFftSize, 20, 1000.0f);
  const SpectrumBands s = AnalyzeWindow(buf);
  TEST_ASSERT_FLOAT_WITHIN(150.0f, 1000.0f, s.magnitude[max_band(s)]);
}

// Silence (constant DC) yields ~zero magnitude: DC removed, no AC energy.
static void test_silence_is_zero() {
  float buf[kFftSize];
  for (int i = 0; i < kFftSize; i++) buf[i] = 500.0f;  // constant offset
  const SpectrumBands s = AnalyzeWindow(buf);
  TEST_ASSERT_TRUE(s.valid);
  for (int b = 0; b < kBands; b++)
    TEST_ASSERT_FLOAT_WITHIN(1.0f, 0.0f, s.magnitude[b]);
}

// DC offset does not change the result: same tone with a large offset matches.
static void test_dc_offset_removed() {
  float a[kFftSize], b[kFftSize];
  fill_sine(a, kFftSize, 20, 1000.0f, 0.0f);
  fill_sine(b, kFftSize, 20, 1000.0f, 100000.0f);
  const SpectrumBands sa = AnalyzeWindow(a);
  const SpectrumBands sb = AnalyzeWindow(b);
  TEST_ASSERT_EQUAL(max_band(sa), max_band(sb));
  for (int i = 0; i < kBands; i++)
    TEST_ASSERT_FLOAT_WITHIN(5.0f, sa.magnitude[i], sb.magnitude[i]);
}

// Every band gets at least one bin: no band can be permanently dead. Verified by
// sweeping a tone across all bands and asserting each lights up as the max.
static void test_no_dead_bands() {
  bool lit[kBands] = {false};
  for (int bin = 1; bin < kBins; bin++) {
    float buf[kFftSize];
    fill_sine(buf, kFftSize, static_cast<float>(bin), 1000.0f);
    lit[max_band(AnalyzeWindow(buf))] = true;
  }
  for (int b = 0; b < kBands; b++) TEST_ASSERT_TRUE(lit[b]);
}

// BandForBin is monotonic non-decreasing and spans the range.
static void test_band_mapping_monotonic() {
  int prev = 0;
  for (int bin = 1; bin < kBins; bin++) {
    int b = BandForBin(bin);
    TEST_ASSERT_GREATER_OR_EQUAL(prev, b);
    TEST_ASSERT_LESS_THAN(kBands, b);
    prev = b;
  }
  TEST_ASSERT_EQUAL(kBands - 1, BandForBin(kBins - 1));
}

// --- equalizer processor ---

// Feeds a tone as 32-bit I2S words across several partial chunks; Poll yields
// one result per full window and nothing before the window is complete.
static void test_processor_windows_and_polls() {
  EqualizerProcessor proc;
  int32_t chunk[128];
  float levels[kBands];
  // First 3 chunks (384 < 512) complete no window.
  for (int c = 0; c < 3; c++) {
    for (int i = 0; i < 128; i++) {
      const int n = c * 128 + i;
      const float v = 4000.0f * std::sin(2.0f * (float) M_PI * 20 * n / kFftSize);
      chunk[i] = static_cast<int32_t>(v) << 8;  // 24-bit sample in high bits
    }
    proc.AddSamples(chunk, 128);
    TEST_ASSERT_FALSE(proc.Poll(levels));
  }
  // 4th chunk completes the 512-sample window.
  for (int i = 0; i < 128; i++) {
    const int n = 384 + i;
    const float v = 4000.0f * std::sin(2.0f * (float) M_PI * 20 * n / kFftSize);
    chunk[i] = static_cast<int32_t>(v) << 8;
  }
  proc.AddSamples(chunk, 128);
  TEST_ASSERT_TRUE(proc.Poll(levels));
  TEST_ASSERT_FALSE(proc.Poll(levels));  // consumed
  bool any = false;
  for (int b = 0; b < kBands; b++) {
    TEST_ASSERT_TRUE(levels[b] >= 0.0f && levels[b] <= 1.0f);
    if (levels[b] > 0.0f) any = true;
  }
  TEST_ASSERT_TRUE(any);
}

static void test_processor_borrowed_capture_and_unavailable() {
  EqualizerProcessor::CaptureStorage storage{};
  EqualizerProcessor deferred(nullptr), borrowed(&storage);
  TEST_ASSERT_FALSE(deferred.ready());
  TEST_ASSERT_TRUE(borrowed.ready());
  deferred.SetCaptureStorage(&storage);
  TEST_ASSERT_TRUE(deferred.ready());
  EqualizerProcessor proc, reference;
  TEST_ASSERT_TRUE(proc.ready());
  proc.SetCaptureStorage(nullptr);
  TEST_ASSERT_FALSE(proc.ready());
  int32_t words[kFftSize];
  for (int n = 0; n < kFftSize; n++)
    words[n] = static_cast<int32_t>(4000.0f * 256.0f *
        std::sin(2.0f * (float) M_PI * 20 * n / kFftSize));
  float actual[kBands], expected[kBands];
  proc.AddSamples(words, kFftSize);
  proc.AddSampleBytes(reinterpret_cast<const uint8_t *>(words), sizeof(words));
  TEST_ASSERT_FALSE(proc.Poll(actual));
  proc.SetCaptureStorage(&storage);
  TEST_ASSERT_TRUE(proc.ready());
  proc.AddSamples(words, kFftSize / 2);
  proc.AddSampleBytes(reinterpret_cast<const uint8_t *>(words + kFftSize / 2), sizeof(words) / 2);
  for (int n = 0; n < kFftSize; n++)
    TEST_ASSERT_EQUAL_FLOAT(static_cast<float>(words[n] >> 8), storage.windows[0][n]);
  reference.AddSamples(words, kFftSize);
  TEST_ASSERT_TRUE(proc.Poll(actual));
  TEST_ASSERT_TRUE(reference.Poll(expected));
  for (int b = 0; b < kBands; b++)
    TEST_ASSERT_FLOAT_WITHIN(1e-5f, expected[b], actual[b]);
  proc.AddSamples(words, kFftSize / 2);
  proc.SetCaptureStorage(nullptr);
  proc.SetCaptureStorage(&storage);
  proc.AddSamples(words, kFftSize / 2);
  TEST_ASSERT_FALSE(proc.Poll(actual));
  proc.AddSamples(words + kFftSize / 2, kFftSize / 2);
  TEST_ASSERT_TRUE(proc.Poll(actual));
}

// When capture keeps up with Poll, all queued spectra contribute to the average.
static void test_processor_averages_windows_between_polls() {
  auto fill_words = [](int32_t out[kFftSize], float bin) {
    for (int n = 0; n < kFftSize; n++) {
      const float v =
          4000.0f * std::sin(2.0f * (float) M_PI * bin * n / kFftSize);
      out[n] = static_cast<int32_t>(v) << 8;
    }
  };

  int32_t low[kFftSize], high[kFftSize];
  fill_words(low, 4.0f);
  fill_words(high, 90.0f);

  // Find which band each tone drives, using separate processors.
  EqualizerProcessor only_low, only_high;
  float lo[kBands], hi[kBands];
  only_low.AddSamples(low, kFftSize);
  TEST_ASSERT_TRUE(only_low.Poll(lo));
  only_high.AddSamples(high, kFftSize);
  TEST_ASSERT_TRUE(only_high.Poll(hi));
  int lo_band = 0, hi_band = 0;
  for (int b = 1; b < kBands; b++) {
    if (lo[b] > lo[lo_band]) lo_band = b;
    if (hi[b] > hi[hi_band]) hi_band = b;
  }
  TEST_ASSERT_NOT_EQUAL(lo_band, hi_band);

  // Feed both windows before a single Poll. No audio is dropped while Poll
  // waits, so both the low and the high tone contribute: both their bands light
  // up, and a second Poll finds nothing left to consume.
  EqualizerProcessor both;
  float mixed[kBands];
  both.AddSamples(low, kFftSize);
  both.AddSamples(high, kFftSize);
  TEST_ASSERT_TRUE(both.Poll(mixed));
  TEST_ASSERT_FALSE(both.Poll(mixed));  // both windows consumed, none dropped
  TEST_ASSERT_TRUE(mixed[lo_band] > 0.0f);
  TEST_ASSERT_TRUE(mixed[hi_band] > 0.0f);
}

namespace pixoo {
struct EqualizerProcessorTestAccess {
  static bool Poll(EqualizerProcessor &processor, float levels[kBands],
                   EqualizerProcessor::WindowAnalyzer analyze, void *context) {
    return processor.Poll_(levels, analyze, context);
  }
};
}  // namespace pixoo

static void test_processor_delayed_reader_keeps_windows_immutable() {
  EqualizerProcessor::CaptureStorage storage{};
  EqualizerProcessor proc(&storage), reference;
  int32_t first[kFftSize];
  int32_t burst[3 * kFftSize]{};
  int32_t silence[kFftSize]{};
  for (int n = 0; n < kFftSize; ++n) {
    first[n] = static_cast<int32_t>(15000.0f * 256.0f * std::sin(2.0 * M_PI * 4 * n / kFftSize));
    burst[n] = burst[kFftSize + n] = static_cast<int32_t>(
        4000.0f * 256.0f * std::sin(2.0 * M_PI * 90 * n / kFftSize));
  }
  for (int i = 0; i < 2; ++i) {
    proc.AddSamples(first, kFftSize);
    reference.AddSamples(first, kFftSize);
  }
  struct Delay {
    EqualizerProcessor &proc;
    const int32_t *first;
    const int32_t *burst;
    const int32_t *silence;
    int calls = 0;
  } delay{proc, first, burst, silence};
  auto analyze = [](const float *window, void *context) -> SpectrumBands {
    auto &d = *static_cast<Delay *>(context);
    // Interleave capture with analysis without depending on thread scheduling.
    // Two new windows fit; the third and the following partial batch must drop.
    if (d.calls++ == 0)
      d.proc.AddSamples(d.burst, 3 * kFftSize);
    else
      d.proc.AddSamples(d.silence, kFftSize / 2);
    for (int n = 0; n < kFftSize; ++n)
      TEST_ASSERT_EQUAL_FLOAT(static_cast<float>(d.first[n] >> 8), window[n]);
    return AnalyzeWindow(window);
  };
  float actual[kBands], expected[kBands];
  TEST_ASSERT_TRUE(EqualizerProcessorTestAccess::Poll(proc, actual, analyze, &delay));
  TEST_ASSERT_EQUAL_INT(2, delay.calls);
  TEST_ASSERT_TRUE(reference.Poll(expected));
  for (int b = 0; b < kBands; ++b)
    TEST_ASSERT_FLOAT_WITHIN(1e-5f, expected[b], actual[b]);

  // Once Poll releases its slots, capture resumes from the next batch without
  // a partial dropped window. The fourth queued window waits for the next Poll.
  proc.AddSamples(silence, kFftSize);
  proc.AddSamples(silence, kFftSize);
  reference.AddSamples(burst, 2 * kFftSize);
  reference.AddSamples(silence, kFftSize);
  TEST_ASSERT_TRUE(proc.Poll(actual));
  TEST_ASSERT_TRUE(reference.Poll(expected));
  for (int b = 0; b < kBands; ++b)
    TEST_ASSERT_FLOAT_WITHIN(1e-5f, expected[b], actual[b]);
  TEST_ASSERT_TRUE(proc.Poll(actual));
  for (int b = 0; b < kBands; ++b) TEST_ASSERT_EQUAL_FLOAT(0.0f, actual[b]);
  TEST_ASSERT_FALSE(proc.Poll(actual));
}

// Byte input may start at any address. It decodes the same complete words as
// aligned typed input and ignores trailing incomplete bytes.
static void test_processor_accepts_misaligned_sample_bytes() {
  int32_t words[kFftSize];
  for (int n = 0; n < kFftSize; n++) {
    const float v =
        4000.0f * std::sin(2.0f * (float) M_PI * 20 * n / kFftSize);
    words[n] = static_cast<int32_t>(v * 256.0f);
  }

  EqualizerProcessor aligned;
  EqualizerProcessor misaligned;
  aligned.AddSamples(words, kFftSize);

  std::vector<uint8_t> bytes(sizeof(words) + 4);
  std::memcpy(bytes.data() + 1, words, sizeof(words));
  const size_t partial_bytes = (kFftSize - 1) * sizeof(int32_t) + 3;
  misaligned.AddSampleBytes(bytes.data() + 1, partial_bytes);

  float expected[kBands], actual[kBands];
  TEST_ASSERT_TRUE(aligned.Poll(expected));
  TEST_ASSERT_FALSE(misaligned.Poll(actual));
  misaligned.AddSampleBytes(
      bytes.data() + 1 + (kFftSize - 1) * sizeof(int32_t), sizeof(int32_t));
  TEST_ASSERT_TRUE(misaligned.Poll(actual));
  for (int b = 0; b < kBands; b++)
    TEST_ASSERT_FLOAT_WITHIN(1e-5f, expected[b], actual[b]);
}

// The per-band floor zeroes bars below the room noise: a tone quieter than the
// calibrated floor yields all-zero levels even at the most sensitive preset.
static void test_processor_noise_gate() {
  EqualizerProcessor proc;
  int32_t s[kFftSize];
  for (int n = 0; n < kFftSize; n++) {
    const float v = 100.0f * std::sin(2.0f * (float) M_PI * 20 * n / kFftSize);
    s[n] = static_cast<int32_t>(v) << 8;  // magnitude ~100, below every floor
  }
  proc.AddSamples(s, kFftSize);
  float levels[kBands];
  TEST_ASSERT_TRUE(proc.Poll(levels));
  for (int b = 0; b < kBands; b++) TEST_ASSERT_EQUAL_FLOAT(0.0f, levels[b]);
}

// A single loud transient (a clap) does not move the auto-scale: the mapping is
// built from a percentile over a long window, so one outlier lands in the
// discarded tail and the level of a steady tone is essentially unchanged after
// the spike -- unlike a peak-follower, which the spike would send off scale.
static void test_processor_transient_does_not_move_scale() {
  EqualizerProcessor proc;
  auto feed = [&](float amp, float out[kBands]) {
    int32_t s[kFftSize];
    for (int n = 0; n < kFftSize; n++) {
      const float v = amp * std::sin(2.0f * (float) M_PI * 4 * n / kFftSize);
      s[n] = static_cast<int32_t>(v) << 8;
    }
    proc.AddSamples(s, kFftSize);
    TEST_ASSERT_TRUE(proc.Poll(out));
  };
  // Build a varied history (alternating quiet and loud) so the percentiles have
  // real spread, then record the loud tone's steady level.
  float out[kBands];
  for (int i = 0; i < 300; i++) feed(i % 2 ? 60000.0f : 9000.0f, out);
  float before[kBands];
  feed(60000.0f, before);
  // Inject one very loud transient, then measure the loud tone again.
  feed(250000.0f, out);
  float after[kBands];
  feed(60000.0f, after);
  int band = 0;
  for (int b = 1; b < kBands; b++)
    if (before[b] > before[band]) band = b;
  TEST_ASSERT_FLOAT_WITHIN(0.1f, before[band], after[band]);
}


static void test_analog_hands_point_at_the_time() {
  clock::AnalogClockModel m;
  m.Update(3, 0, 0, 0);
  clock::HandAngles a = m.Angles();
  TEST_ASSERT_FLOAT_WITHIN(0.001f, 90.0f, a.hour);
  TEST_ASSERT_FLOAT_WITHIN(0.001f, 0.0f, a.minute);
  TEST_ASSERT_FLOAT_WITHIN(0.001f, 0.0f, a.second);

  // The hour hand creeps with the minutes: half past nine sits between 9 and 10.
  m.Update(21, 30, 45, 1000);
  a = m.Angles();
  TEST_ASSERT_FLOAT_WITHIN(0.001f, 285.0f, a.hour);
  TEST_ASSERT_FLOAT_WITHIN(0.001f, 180.0f, a.minute);
  TEST_ASSERT_FLOAT_WITHIN(0.001f, 270.0f, a.second);
}

static void test_analog_hands_wrap_out_of_range_fields() {
  clock::AnalogClockModel m;
  m.Update(25, 61, 60, 0);
  const clock::HandAngles a = m.Angles();
  TEST_ASSERT_FLOAT_WITHIN(0.001f, 30.5f, a.hour);
  TEST_ASSERT_FLOAT_WITHIN(0.001f, 6.0f, a.minute);
  TEST_ASSERT_FLOAT_WITHIN(0.001f, 0.0f, a.second);
}

static void test_analog_second_hand_ticks_not_sweeps() {
  clock::AnalogClockModel m;
  m.Update(0, 0, 10, 0);
  // Past the rebound the hand rests on its step for the remainder of the second.
  m.Update(0, 0, 10, 400);
  TEST_ASSERT_FLOAT_WITHIN(0.001f, 60.0f, m.Angles().second);
  m.Update(0, 0, 10, 900);
  TEST_ASSERT_FLOAT_WITHIN(0.001f, 60.0f, m.Angles().second);
  m.Update(0, 0, 11, 1000);
  TEST_ASSERT_FLOAT_WITHIN(clock::AnalogClockModel::kReboundDeg, 66.0f,
                           m.Angles().second);
}

static void test_analog_second_hand_rebounds_onto_its_step() {
  clock::AnalogClockModel m;
  m.Update(0, 0, 1, 0);
  const float step = 6.0f;
  m.Update(0, 0, 1, clock::AnalogClockModel::kReboundMs / 6);
  const float overshoot = m.Angles().second;
  TEST_ASSERT_TRUE(overshoot > step);
  TEST_ASSERT_TRUE(overshoot <= step + clock::AnalogClockModel::kReboundDeg);
  m.Update(0, 0, 1, 2 * clock::AnalogClockModel::kReboundMs / 3);
  TEST_ASSERT_TRUE(m.Angles().second < step);
  m.Update(0, 0, 1, clock::AnalogClockModel::kReboundMs);
  TEST_ASSERT_FLOAT_WITHIN(0.001f, step, m.Angles().second);
}

static void test_analog_second_hand_rebounds_below_zero_at_the_minute() {
  clock::AnalogClockModel m;
  m.Update(0, 0, 0, 0);
  // Short of the step at 12 o'clock is a negative angle.
  m.Update(0, 0, 0, 61);
  TEST_ASSERT_TRUE(m.Angles().second < 0.0f);
  TEST_ASSERT_TRUE(m.Angles().second > -clock::AnalogClockModel::kReboundDeg);
  m.Update(0, 0, 0, clock::AnalogClockModel::kReboundMs);
  TEST_ASSERT_FLOAT_WITHIN(0.001f, 0.0f, m.Angles().second);
}

static void test_analog_wind_starts_every_hand_at_twelve() {
  clock::AnalogClockModel m;
  m.StartWind(0);
  m.Update(9, 41, 20, 0);
  const clock::HandAngles a = m.Angles();
  TEST_ASSERT_FLOAT_WITHIN(0.001f, 0.0f, a.hour);
  TEST_ASSERT_FLOAT_WITHIN(0.001f, 0.0f, a.minute);
  TEST_ASSERT_FLOAT_WITHIN(0.001f, 0.0f, a.second);
  TEST_ASSERT_TRUE(m.winding());
}

static void test_analog_wind_keeps_the_hands_geared() {
  clock::AnalogClockModel m;
  m.StartWind(0);
  const uint32_t hands_ms = clock::AnalogClockModel::HandsWindMs(9, 41);
  // Through the whole first phase the minute hand is exactly twelve turns of
  // the hour hand, which is the ratio the gear train would hold.
  for (uint32_t now = 0; now <= hands_ms; now += 33) {
    m.Update(9, 41, 20, now);
    const clock::HandAngles a = m.Angles();
    const float geared = std::fmod(a.hour * 12.0f, 360.0f);
    TEST_ASSERT_FLOAT_WITHIN(0.01f, geared, a.minute);
  }
}

static void test_analog_wind_runs_every_hand_at_once() {
  clock::AnalogClockModel m;
  m.StartWind(0);
  // 09:41 is a long way round for the geared hands and a short way for the
  // second hand, so all three are travelling at the same time early on.
  const uint32_t second_ms = clock::AnalogClockModel::SecondWindMs(20);
  const uint32_t hands_ms = clock::AnalogClockModel::HandsWindMs(9, 41);
  TEST_ASSERT_TRUE(second_ms < hands_ms);
  m.Update(9, 41, 20, second_ms / 2);
  const clock::HandAngles a = m.Angles();
  TEST_ASSERT_TRUE(a.hour > 0.0f);
  TEST_ASSERT_TRUE(a.minute > 0.0f);
  TEST_ASSERT_TRUE(a.second > 0.0f);
}

static void test_analog_wind_ticks_the_second_hand_once_it_lands() {
  clock::AnalogClockModel m;
  m.StartWind(0);
  const uint32_t second_ms = clock::AnalogClockModel::SecondWindMs(20);
  const uint32_t hands_ms = clock::AnalogClockModel::HandsWindMs(9, 41);
  // It travels forward, without overshooting, onto the second it lands in.
  float previous = 0.0f;
  bool moved_partway = false;
  for (uint32_t now = 0; now < second_ms; now += 33) {
    m.Update(9, 41, 20 + static_cast<int>(now / 1000), now);
    const float angle = m.Angles().second;
    TEST_ASSERT_TRUE(angle >= previous);
    if (angle > 1.0f && angle < 125.0f)
      moved_partway = true;
    previous = angle;
  }
  TEST_ASSERT_TRUE(moved_partway);

  // Landing mid-wind, it steps with the clock while the geared hands run on.
  const int landed_second = 20 + static_cast<int>(second_ms / 1000);
  m.Update(9, 41, landed_second, second_ms);
  TEST_ASSERT_TRUE(m.winding());
  TEST_ASSERT_FLOAT_WITHIN(0.001f, landed_second * 6.0f, m.Angles().second);
  m.Update(9, 41, landed_second + 1, second_ms + 1000);
  TEST_ASSERT_FLOAT_WITHIN(clock::AnalogClockModel::kReboundDeg,
                           (landed_second + 1) * 6.0f, m.Angles().second);
  TEST_ASSERT_TRUE(m.Angles().hour < 290.5f);
  TEST_ASSERT_TRUE(m.winding());
  // The wind is over once the geared hands arrive.
  m.Update(9, 41, 24, hands_ms);
  TEST_ASSERT_FALSE(m.winding());
}

static void test_analog_wind_lets_the_second_hand_land_after_the_geared_hands() {
  // 13:25 is a short way round for the geared hands and :45 a long way for the
  // second hand, so the geared hands land first.
  const uint32_t hands_ms = clock::AnalogClockModel::HandsWindMs(13, 25);
  const uint32_t second_ms = clock::AnalogClockModel::SecondWindMs(45);
  TEST_ASSERT_TRUE(hands_ms < second_ms);
  clock::AnalogClockModel m;
  m.StartWind(0);
  float previous = 0.0f;
  for (uint32_t now = 0; now < second_ms; now += 33) {
    m.Update(13, 25, 45 + static_cast<int>(now / 1000), now);
    const float angle = m.Angles().second;
    // The second hand keeps travelling at wind speed, never cut short.
    TEST_ASSERT_TRUE(angle >= previous);
    TEST_ASSERT_TRUE(angle - previous <=
                     clock::AnalogClockModel::kWindSecondDegPerSec * 0.034f);
    previous = angle;
    if (now >= hands_ms) {
      TEST_ASSERT_TRUE(m.winding());
      TEST_ASSERT_FLOAT_WITHIN(0.001f, 1 * 30.0f + 25 * 0.5f, m.Angles().hour);
      TEST_ASSERT_FLOAT_WITHIN(0.001f, 25 * 6.0f, m.Angles().minute);
    }
  }
  const int landed = (45 + static_cast<int>(second_ms / 1000)) % 60;
  m.Update(13, 25, landed, second_ms);
  TEST_ASSERT_FALSE(m.winding());
  TEST_ASSERT_FLOAT_WITHIN(0.001f, landed * 6.0f, m.Angles().second);
}

static void test_analog_wind_lands_the_second_hand_on_a_live_second() {
  // The clock runs on while the hand travels, so it is aimed at the second
  // that will be showing when it arrives, taking another turn if need be.
  const uint32_t ms = clock::AnalogClockModel::SecondWindMs(59);
  TEST_ASSERT_TRUE(ms > 1000);
  const int landed = (59 + static_cast<int>(ms / 1000)) % 60;
  clock::AnalogClockModel m;
  m.StartWind(0);
  m.Update(11, 59, 59, 0);
  m.Update(11, 59, landed, ms);
  TEST_ASSERT_FLOAT_WITHIN(0.001f, landed * 6.0f, m.Angles().second);
}

static void test_analog_wind_runs_forward_onto_the_time() {
  clock::AnalogClockModel m;
  m.StartWind(0);
  const uint32_t hands_ms = clock::AnalogClockModel::HandsWindMs(9, 41);
  // The hour hand only ever advances, and never past its target.
  float previous = 0.0f;
  for (uint32_t now = 0; now < hands_ms; now += 33) {
    m.Update(9, 41, 20, now);
    TEST_ASSERT_TRUE(m.Angles().hour >= previous);
    TEST_ASSERT_TRUE(m.Angles().hour <= 290.5f);
    previous = m.Angles().hour;
  }
  m.Update(9, 41, 20, clock::AnalogClockModel::WindMs(9, 41, 20));
  TEST_ASSERT_FLOAT_WITHIN(0.001f, 290.5f, m.Angles().hour);
  TEST_ASSERT_FLOAT_WITHIN(0.001f, 246.0f, m.Angles().minute);
}

static void test_analog_wind_decelerates_onto_the_time() {
  clock::AnalogClockModel m;
  m.StartWind(0);
  const uint32_t hands_ms = clock::AnalogClockModel::HandsWindMs(9, 41);
  // The last stretch of the geared phase is slower than the cruise before it.
  m.Update(9, 41, 20, hands_ms - clock::AnalogClockModel::kWindSettleMs - 100);
  const float a0 = m.Angles().hour;
  m.Update(9, 41, 20, hands_ms - clock::AnalogClockModel::kWindSettleMs - 50);
  const float cruise_step = m.Angles().hour - a0;
  m.Update(9, 41, 20, hands_ms - 50);
  const float b0 = m.Angles().hour;
  m.Update(9, 41, 20, hands_ms);
  TEST_ASSERT_TRUE(m.Angles().hour - b0 < cruise_step);
}

static void test_analog_wind_is_shorter_for_a_nearer_time() {
  // Each phase covers real distance, so a time just past 12 takes far less
  // than one just short of it.
  TEST_ASSERT_TRUE(clock::AnalogClockModel::WindMs(12, 5, 10) <
                   clock::AnalogClockModel::WindMs(11, 55, 45));
  TEST_ASSERT_EQUAL(clock::AnalogClockModel::WindMs(11, 59, 59),
                    clock::AnalogClockModel::WindMs());
  // Even the longest wind stays within a few seconds.
  TEST_ASSERT_TRUE(clock::AnalogClockModel::WindMs() < 7000);
  // Noon exactly is already home: nothing to wind.
  TEST_ASSERT_EQUAL(0, clock::AnalogClockModel::WindMs(12, 0, 0));
}

static void test_analog_wind_ignores_time_moving_on_midway() {
  clock::AnalogClockModel m;
  m.StartWind(0);
  const uint32_t wind_ms = clock::AnalogClockModel::WindMs(9, 41, 59);
  m.Update(9, 41, 59, 0);
  // The minute rolls over while the hands are still travelling.
  m.Update(9, 42, 0, wind_ms / 2);
  m.Update(9, 42, 1, wind_ms);
  TEST_ASSERT_FALSE(m.winding());
  // The wind lands on the time it was aimed at, then the movement shows the
  // real one from the next update.
  TEST_ASSERT_FLOAT_WITHIN(0.001f, 291.0f, m.Angles().hour);
  TEST_ASSERT_FLOAT_WITHIN(0.001f, 252.0f, m.Angles().minute);
}

static void test_analog_wind_survives_millis_wraparound() {
  clock::AnalogClockModel m;
  const uint32_t before = 0xFFFFFFFFu - 100;
  m.StartWind(before);
  m.Update(9, 41, 20, before + 100);
  TEST_ASSERT_TRUE(m.winding());
  TEST_ASSERT_TRUE(m.Angles().hour > 0.0f);
  TEST_ASSERT_TRUE(m.Angles().hour < 290.5f);
  m.Update(9, 41, 20, before + clock::AnalogClockModel::WindMs(9, 41, 20));
  TEST_ASSERT_FALSE(m.winding());
  TEST_ASSERT_FLOAT_WITHIN(0.001f, 290.5f, m.Angles().hour);
  TEST_ASSERT_FLOAT_WITHIN(0.001f, 120.0f, m.Angles().second);
}

static void test_analog_parks_every_hand_at_twelve() {
  clock::AnalogClockModel m;
  m.Update(9, 41, 20, 0);
  m.Park();
  const clock::HandAngles a = m.Angles();
  TEST_ASSERT_FLOAT_WITHIN(0.001f, 0.0f, a.hour);
  TEST_ASSERT_FLOAT_WITHIN(0.001f, 0.0f, a.minute);
  TEST_ASSERT_FLOAT_WITHIN(0.001f, 0.0f, a.second);
  // Parked hands hold still: no rebound runs while there is nothing to show.
  m.Park();
  TEST_ASSERT_FLOAT_WITHIN(0.001f, 0.0f, m.Angles().second);
}

static void test_analog_parked_hands_step_on_the_next_time() {
  clock::AnalogClockModel m;
  m.Park();
  // Coming out of a park at the same second the movement last showed still
  // restarts the rebound, so the hand is seen to arrive.
  m.Update(0, 0, 0, 500);
  m.Update(0, 0, 0, 500 + clock::AnalogClockModel::kReboundMs / 6);
  TEST_ASSERT_TRUE(m.Angles().second > 0.0f);
}

static void test_analog_second_hand_survives_millis_wraparound() {
  clock::AnalogClockModel m;
  const uint32_t before = 0xFFFFFFFFu - 20;
  m.Update(0, 0, 5, before);
  m.Update(0, 0, 6, before + 20);
  // 40ms after the step, still within the rebound.
  m.Update(0, 0, 6, before + 60);
  TEST_ASSERT_TRUE(m.Angles().second > 36.0f);
  m.Update(0, 0, 6, before + 20 + clock::AnalogClockModel::kReboundMs);
  TEST_ASSERT_FLOAT_WITHIN(0.001f, 36.0f, m.Angles().second);
}

static void test_digital_digits_split_24_hour_time() {
  int d[clock::kDigitalDigitCount];
  clock::DigitalClockDigits(14, 5, d);
  TEST_ASSERT_EQUAL(1, d[0]);
  TEST_ASSERT_EQUAL(4, d[1]);
  TEST_ASSERT_EQUAL(0, d[2]);
  TEST_ASSERT_EQUAL(5, d[3]);
}

static void test_digital_digits_reject_out_of_range_fields() {
  int d[clock::kDigitalDigitCount];
  clock::DigitalClockDigits(24, -1, d);
  for (int digit : d)
    TEST_ASSERT_EQUAL(-1, digit);
}

static void test_digital_segment_masks_match_decimal_digits() {
  const uint8_t expected[] = {
      0x3f, 0x06, 0x5b, 0x4f, 0x66, 0x6d, 0x7d, 0x07, 0x7f, 0x6f};
  for (int digit = 0; digit < 10; ++digit)
    TEST_ASSERT_EQUAL_HEX8(expected[digit], clock::DigitalSegmentsFor(digit));
  TEST_ASSERT_EQUAL_HEX8(0, clock::DigitalSegmentsFor(-1));
  TEST_ASSERT_EQUAL_HEX8(0, clock::DigitalSegmentsFor(10));
}

static float digital_forward(float from, float to) {
  float distance = to - from;
  if (distance < 0.0f)
    distance += 1.0f;
  return distance;
}

static void test_digital_direct_update_is_settled() {
  clock::DigitalClockModel m;
  m.Update(14, 5, 38, 123);
  const int expected[] = {1, 4, 0, 5};
  TEST_ASSERT_TRUE(m.HasTime());
  TEST_ASSERT_FLOAT_WITHIN(0.00001f, 1.0f, m.TimeLevel());
  TEST_ASSERT_FLOAT_WITHIN(0.00001f, 38.0f / 60, m.PerimeterPhase());
  for (int i = 0; i < m.kDigits; ++i) {
    TEST_ASSERT_EQUAL(expected[i], m.Digit(i));
    TEST_ASSERT_EQUAL(expected[i], m.PreviousDigit(i));
    TEST_ASSERT_FLOAT_WITHIN(0.00001f, 1.0f, m.DigitMix(i));
  }
}

static void test_digital_entry_fades_all_glyphs_together() {
  clock::DigitalClockModel m;
  m.StartLoad(100);
  m.Update(23, 59, 10, 100);
  TEST_ASSERT_FLOAT_WITHIN(0.00001f, 0.0f, m.TimeLevel());
  for (uint32_t elapsed = 0; elapsed <= 700; elapsed += 50) {
    m.Update(23, 59, 10, 100 + elapsed);
    const float t = elapsed / 700.0f;
    TEST_ASSERT_FLOAT_WITHIN(0.00001f, t * t * (3 - 2 * t), m.TimeLevel());
    for (int i = 0; i < m.kDigits; ++i) {
      TEST_ASSERT_EQUAL(m.Digit(i), m.PreviousDigit(i));
      TEST_ASSERT_FLOAT_WITHIN(0.00001f, 1.0f, m.DigitMix(i));
    }
  }
  m.Update(23, 59, 11, 1100);
  TEST_ASSERT_FLOAT_WITHIN(0.00001f, 1.0f, m.TimeLevel());
}

static void test_digital_entry_uses_supplied_start_time() {
  clock::DigitalClockModel m;
  m.StartLoad(100);
  m.Update(12, 34, 10, 450);
  TEST_ASSERT_FLOAT_WITHIN(0.00001f, 0.5f, m.TimeLevel());
  m.StartLoad(1000);
  m.Update(12, 34, 10, 5000);
  TEST_ASSERT_FLOAT_WITHIN(0.00001f, 1.0f, m.TimeLevel());
  TEST_ASSERT_FLOAT_WITHIN(0.00001f, 10.0f / 60, m.PerimeterPhase());
}

static void test_digital_digit_crossfades_are_simultaneous() {
  clock::DigitalClockModel m;
  m.Update(12, 59, 59, 0);
  m.Update(13, 0, 0, 1000);
  const int old_digits[] = {1, 2, 5, 9};
  const int new_digits[] = {1, 3, 0, 0};
  for (int i = 0; i < m.kDigits; ++i) {
    TEST_ASSERT_EQUAL(old_digits[i], m.PreviousDigit(i));
    TEST_ASSERT_EQUAL(new_digits[i], m.Digit(i));
    TEST_ASSERT_FLOAT_WITHIN(0.00001f, i == 0 ? 1.0f : 0.0f, m.DigitMix(i));
  }
  m.Update(13, 0, 0, 1090);
  for (int i = 1; i < m.kDigits; ++i)
    TEST_ASSERT_FLOAT_WITHIN(0.00001f, 0.5f, m.DigitMix(i));
  m.Update(13, 0, 0, 1180);
  for (int i = 0; i < m.kDigits; ++i)
    TEST_ASSERT_FLOAT_WITHIN(0.00001f, 1.0f, m.DigitMix(i));
  TEST_ASSERT_FLOAT_WITHIN(0.00001f, 1.0f, m.TimeLevel());
}

static void test_digital_digit_retarget_samples_current_mix() {
  clock::DigitalClockModel m;
  m.Update(12, 34, 0, 0);
  m.Update(12, 35, 0, 100);
  // Reverse before the original transition has been advanced by another frame.
  m.Update(12, 34, 0, 145);
  TEST_ASSERT_EQUAL(4, m.Digit(3));
  TEST_ASSERT_EQUAL(5, m.PreviousDigit(3));
  TEST_ASSERT_FLOAT_WITHIN(0.00001f, 0.84375f, m.DigitMix(3));
  m.Update(12, 34, 0, 325);
  TEST_ASSERT_FLOAT_WITHIN(0.00001f, 1.0f, m.DigitMix(3));
  m.Update(12, 35, 0, 400);
  m.Update(12, 36, 0, 445);
  TEST_ASSERT_EQUAL(4, m.PreviousDigit(3));
  TEST_ASSERT_EQUAL(6, m.Digit(3));
  TEST_ASSERT_FLOAT_WITHIN(0.00001f, 0.0f, m.DigitMix(3));
  m.Update(12, 37, 0, 580);
  TEST_ASSERT_EQUAL(6, m.PreviousDigit(3));
  TEST_ASSERT_EQUAL(7, m.Digit(3));
}

static void test_digital_intro_completes_one_clockwise_lap() {
  clock::DigitalClockModel m;
  m.StartLoad(0);
  m.Update(12, 0, 10, 0);
  float previous = m.PerimeterPhase();
  float travel = 0;
  for (uint32_t t = 20; t <= m.LoadMs(); t += 20) {
    m.Update(12, 0, 10, t);
    const float phase = m.PerimeterPhase();
    TEST_ASSERT_TRUE(phase >= 0 && phase < 1);
    const float step = digital_forward(previous, phase);
    TEST_ASSERT_TRUE(step < 0.025f);
    travel += step;
    previous = phase;
  }
  TEST_ASSERT_FLOAT_WITHIN(0.00001f, 1.0f, travel);
  TEST_ASSERT_FLOAT_WITHIN(0.00001f, 10.0f / 60, previous);
}

static void test_digital_live_seconds_move_clockwise_across_wrap() {
  clock::DigitalClockModel m;
  m.Update(23, 59, 59, 0);
  const float start = m.PerimeterPhase();
  m.Update(0, 0, 0, 1000);
  TEST_ASSERT_FLOAT_WITHIN(0.00001f, start, m.PerimeterPhase());
  m.Update(0, 0, 0, 1120);
  TEST_ASSERT_FLOAT_WITHIN(0.00001f, 0.5f / 60,
                           digital_forward(start, m.PerimeterPhase()));
  m.Update(0, 0, 1, 1240);
  TEST_ASSERT_FLOAT_WITHIN(0.00001f, 0.0f, m.PerimeterPhase());
  m.Update(0, 0, 1, 1480);
  TEST_ASSERT_FLOAT_WITHIN(0.00001f, 1.0f / 60, m.PerimeterPhase());
}

static void test_digital_handoff_is_continuous_with_live_seconds() {
  for (int scenario = 0; scenario < 4; ++scenario) {
    const int first_second = scenario % 2 == 0 ? 10 : 59;
    const uint32_t offset = scenario < 2 ? 500 : 400;
    clock::DigitalClockModel entry;
    clock::DigitalClockModel live;
    entry.StartLoad(0);
    // Civil seconds change during or exactly at handoff. Both models receive
    // the same regular clock samples, including the 59 -> 0 boundary.
    for (uint32_t t = 0; t <= 1700; ++t) {
      const int second = (first_second + (t + offset) / 1000) % 60;
      entry.Update(12, 0, second, t);
      live.Update(12, 0, second, t);
      if (t >= 1599 && t <= 1601) {
        const float distance = std::fabs(entry.PerimeterPhase() - live.PerimeterPhase());
        TEST_ASSERT_TRUE(distance < 0.00001f || distance > 0.99999f);
        for (int tick = 0; tick < 60; ++tick)
          TEST_ASSERT_FLOAT_WITHIN(t == 1599 ? 0.0002f : 0.00001f,
                                   live.TrackLevel(tick / 60.0f),
                                   entry.TrackLevel(tick / 60.0f));
      }
    }
    TEST_ASSERT_FLOAT_WITHIN(0.00001f, live.PerimeterPhase(), entry.PerimeterPhase());
  }
}

static void test_digital_delayed_ticks_and_seconds_retarget() {
  clock::DigitalClockModel m;
  m.Update(12, 0, 58, 0);
  m.Update(12, 0, 59, 1000);
  // Retarget mid-flight: the first half-step must be sampled first.
  m.Update(12, 1, 0, 1120);
  TEST_ASSERT_FLOAT_WITHIN(0.00001f, 58.5f / 60, m.PerimeterPhase());
  m.Update(12, 1, 0, 1360);
  TEST_ASSERT_FLOAT_WITHIN(0.00001f, 0.0f, m.PerimeterPhase());
  m.Update(12, 1, 4, 5000);
  TEST_ASSERT_FLOAT_WITHIN(0.00001f, 0.0f, m.PerimeterPhase());
  m.Update(12, 1, 4, 9000);
  TEST_ASSERT_FLOAT_WITHIN(0.00001f, 4.0f / 60, m.PerimeterPhase());
  // A large backwards correction takes the short route.
  m.Update(12, 0, 58, 9100);
  m.Update(12, 0, 58, 9220);
  TEST_ASSERT_FLOAT_WITHIN(0.00001f, 1.0f / 60, m.PerimeterPhase());
}

static void test_digital_track_has_full_lap_fade_and_rounded_head() {
  clock::DigitalClockModel m;
  for (int second = 0; second < 60; ++second) {
    m.StartLoad(0);
    for (uint32_t t : {0u, 400u, 800u, m.LoadMs()}) {
      m.Update(12, 0, second, t);
      const float head = m.PerimeterPhase();
      TEST_ASSERT_FLOAT_WITHIN(0.00001f, 1.0f, m.TrackLevel(head));
      float previous = 1.0f;
      for (int step = 1; step <= 98; ++step) {
        const float age = step / 100.0f;
        const float level = m.TrackLevel(head - age);
        TEST_ASSERT_FLOAT_WITHIN(0.00001f, 0.35f + 0.65f * (1.0f - age / 0.988f), level);
        TEST_ASSERT_TRUE(level < previous);
        previous = level;
      }
      TEST_ASSERT_TRUE(m.TrackLevel(head - 0.75f) > 0.5f);
      TEST_ASSERT_FLOAT_WITHIN(0.00001f, 0.675f, m.TrackLevel(head + 0.006f));
      TEST_ASSERT_FLOAT_WITHIN(0.00001f, 0.35f, m.TrackLevel(head + 0.012f));
      TEST_ASSERT_FLOAT_WITHIN(0.00001f, m.TrackLevel(head - 0.75f),
                               m.TrackLevel(head - 0.75f + 1.0f));
    }
  }
  m.StartLoad(2000);
  // Every mark stays visible during entry, handoff, and live seconds.
  for (uint32_t elapsed = 0; elapsed <= 3000; elapsed += 20) {
    m.Update(12, 0, 30 + elapsed / 1000, 2000 + elapsed);
    for (int tick = 0; tick < 60; ++tick) {
      const float level = m.TrackLevel(tick / 60.0f);
      TEST_ASSERT_TRUE(level >= 0.35f && level <= 1.0f);
    }
  }
}

static void test_digital_full_lap_fade_is_continuous_at_the_head() {
  for (int second = 0; second < 60; ++second) {
    clock::DigitalClockModel m;
    m.Update(12, 0, second, 0);
    const int next = (second + 1) % 60;
    m.Update(12, 0, next, 1000);
    float previous[60];
    for (int tick = 0; tick < 60; ++tick)
      previous[tick] = m.TrackLevel(tick / 60.0f);
    for (uint32_t t = 1001; t <= 1240; ++t) {
      m.Update(12, 0, next, t);
      for (int tick = 0; tick < 60; ++tick) {
        const float level = m.TrackLevel(tick / 60.0f);
        TEST_ASSERT_TRUE(std::fabs(level - previous[tick]) < 0.01f);
        previous[tick] = level;
      }
    }
  }
}

static void test_digital_clear_invalid_getters_and_reentry() {
  clock::DigitalClockModel m;
  for (int pass = 0; pass < 5; ++pass) {
    TEST_ASSERT_FALSE(m.HasTime());
    TEST_ASSERT_FLOAT_WITHIN(0.00001f, 0.0f, m.TimeLevel());
    for (int i = -1; i <= m.kDigits; ++i) {
      TEST_ASSERT_EQUAL(-1, m.Digit(i));
      TEST_ASSERT_EQUAL(-1, m.PreviousDigit(i));
    }
    TEST_ASSERT_FLOAT_WITHIN(0.00001f, 0.0f, m.DigitMix(-1));
    TEST_ASSERT_FLOAT_WITHIN(0.00001f, 0.0f, m.DigitMix(m.kDigits));
    for (int tick = 0; tick < 60; ++tick)
      TEST_ASSERT_FLOAT_WITHIN(0.00001f, 0.35f, m.TrackLevel(tick / 60.0f));
    m.StartLoad(1000);
    m.Update(12, 34, 10, 1000);
    TEST_ASSERT_FLOAT_WITHIN(0.00001f, 0.0f, m.TimeLevel());
    m.Update(12, 34, 10, 1350);
    TEST_ASSERT_FLOAT_WITHIN(0.00001f, 0.5f, m.TimeLevel());
    if (pass == 0) m.Clear();
    if (pass == 1) m.Update(24, 34, 10, 1400);
    if (pass == 2) m.Update(12, -1, 10, 1400);
    if (pass == 3) m.Update(12, 34, 60, 1400);
    if (pass == 4) m.StartLoad(1400);
  }
  TEST_ASSERT_FALSE(m.HasTime());
  m.Update(1, 2, 3, 1750);
  TEST_ASSERT_FLOAT_WITHIN(0.00001f, 0.5f, m.TimeLevel());
}

static void test_digital_survives_millis_wraparound() {
  clock::DigitalClockModel wrapped;
  clock::DigitalClockModel plain;
  const uint32_t before = 0xFFFFFFFFu - 1100;
  wrapped.StartLoad(before);
  plain.StartLoad(0);
  for (uint32_t t = 0; t <= 2500; t += 10) {
    const int second = (59 + t / 1000) % 60;
    const int minute = t < 1000 ? 59 : 0;
    wrapped.Update(12, minute, second, before + t);
    plain.Update(12, minute, second, t);
    TEST_ASSERT_FLOAT_WITHIN(0.00001f, plain.TimeLevel(), wrapped.TimeLevel());
    TEST_ASSERT_FLOAT_WITHIN(0.00001f, plain.PerimeterPhase(), wrapped.PerimeterPhase());
    TEST_ASSERT_FLOAT_WITHIN(0.00001f, plain.DigitMix(3), wrapped.DigitMix(3));
    TEST_ASSERT_EQUAL(plain.Digit(3), wrapped.Digit(3));
  }
}

static void test_binary_digits_split_the_time_per_column() {
  int d[clock::BinaryClockModel::kColumns];
  clock::BinaryClockModel::Digits(14, 5, 38, d);
  TEST_ASSERT_EQUAL(1, d[0]);
  TEST_ASSERT_EQUAL(4, d[1]);
  TEST_ASSERT_EQUAL(0, d[2]);
  TEST_ASSERT_EQUAL(5, d[3]);
  TEST_ASSERT_EQUAL(3, d[4]);
  TEST_ASSERT_EQUAL(8, d[5]);
}

static void test_binary_digits_wrap_out_of_range_fields() {
  int d[clock::BinaryClockModel::kColumns];
  clock::BinaryClockModel::Digits(25, 61, -1, d);
  TEST_ASSERT_EQUAL(0, d[0]);
  TEST_ASSERT_EQUAL(1, d[1]);
  TEST_ASSERT_EQUAL(0, d[2]);
  TEST_ASSERT_EQUAL(1, d[3]);
  TEST_ASSERT_EQUAL(5, d[4]);
  TEST_ASSERT_EQUAL(9, d[5]);
}

static void test_binary_rows_read_eight_to_one() {
  TEST_ASSERT_EQUAL(8, clock::BinaryClockModel::RowBit(0));
  TEST_ASSERT_EQUAL(4, clock::BinaryClockModel::RowBit(1));
  TEST_ASSERT_EQUAL(2, clock::BinaryClockModel::RowBit(2));
  TEST_ASSERT_EQUAL(1, clock::BinaryClockModel::RowBit(3));
  TEST_ASSERT_EQUAL(0, clock::BinaryClockModel::RowBit(4));
}

// Level of every dot once the time has been showing long enough for all
// transitions to end.
static void settle_binary(clock::BinaryClockModel &m, int hour, int minute,
                          int second, uint32_t now_ms) {
  m.Update(hour, minute, second, now_ms);
  m.Update(hour, minute, second, now_ms + clock::BinaryClockModel::LoadMs() +
                                    clock::BinaryClockModel::kGlowMs);
}

static void test_binary_settles_on_the_bits_of_each_digit() {
  clock::BinaryClockModel m;
  settle_binary(m, 14, 5, 38, 0);
  int d[clock::BinaryClockModel::kColumns];
  clock::BinaryClockModel::Digits(14, 5, 38, d);
  for (int c = 0; c < clock::BinaryClockModel::kColumns; c++) {
    for (int r = 0; r < clock::BinaryClockModel::kRows; r++) {
      const bool lit = (d[c] & clock::BinaryClockModel::RowBit(r)) != 0;
      TEST_ASSERT_FLOAT_WITHIN(0.001f, lit ? 1.0f : 0.0f, m.Level(c, r));
    }
  }
}

static void test_binary_dot_pops_past_its_rest_level_and_settles() {
  clock::BinaryClockModel m;
  settle_binary(m, 0, 0, 0, 0);
  const uint32_t base = 10000;
  // Second ones 0 -> 1 lights the 1 bit of the rightmost column.
  m.Update(0, 0, 1, base);
  const uint32_t peak_ms = static_cast<uint32_t>(
      clock::BinaryClockModel::kPopMs * clock::BinaryClockModel::kPopPeak);
  m.Update(0, 0, 1, base + peak_ms);
  const float peak = m.Level(5, 3);
  TEST_ASSERT_TRUE(peak > 1.0f);
  TEST_ASSERT_TRUE(peak <= 1.0f + clock::BinaryClockModel::kPopOvershoot);
  m.Update(0, 0, 1, base + clock::BinaryClockModel::kPopMs);
  TEST_ASSERT_FLOAT_WITHIN(0.001f, 1.0f, m.Level(5, 3));
}

static void test_binary_dot_fades_out_rather_than_snapping() {
  clock::BinaryClockModel m;
  settle_binary(m, 0, 0, 1, 0);
  const uint32_t base = 10000;
  m.Update(0, 0, 2, base);
  m.Update(0, 0, 2, base + clock::BinaryClockModel::kGlowMs / 2);
  const float half = m.Level(5, 3);
  TEST_ASSERT_TRUE(half > 0.0f);
  TEST_ASSERT_TRUE(half < 1.0f);
  m.Update(0, 0, 2, base + clock::BinaryClockModel::kGlowMs);
  TEST_ASSERT_FLOAT_WITHIN(0.001f, 0.0f, m.Level(5, 3));
}

static void test_binary_carry_travels_right_to_left() {
  clock::BinaryClockModel m;
  settle_binary(m, 0, 0, 59, 0);
  const uint32_t base = 10000;
  // 00:00:59 -> 00:01:00 puts out the 8 bit of the seconds ones (column 5) and
  // the 4 bit of the seconds tens (column 4), and lights the 1 bit of the
  // minutes ones (column 3).
  m.Update(0, 1, 0, base);
  // The rightmost column that changed moves first; the ones left of it are
  // still waiting for their beat.
  m.Update(0, 1, 0, base + 5);
  TEST_ASSERT_TRUE(m.Level(5, 0) < 1.0f);
  TEST_ASSERT_FLOAT_WITHIN(0.001f, 1.0f, m.Level(4, 1));
  TEST_ASSERT_FLOAT_WITHIN(0.001f, 0.0f, m.Level(3, 3));
  m.Update(0, 1, 0, base + clock::BinaryClockModel::kRippleMs + 5);
  TEST_ASSERT_TRUE(m.Level(4, 1) < 1.0f);
  TEST_ASSERT_FLOAT_WITHIN(0.001f, 0.0f, m.Level(3, 3));
  m.Update(0, 1, 0, base + 2 * clock::BinaryClockModel::kRippleMs + 5);
  TEST_ASSERT_TRUE(m.Level(3, 3) > 0.0f);
}

static void test_binary_carry_leaves_unchanged_higher_columns_alone() {
  clock::BinaryClockModel m;
  settle_binary(m, 14, 5, 38, 0);
  const uint32_t base = 10000;
  m.Update(14, 5, 39, base);
  m.Update(14, 5, 39, base + 5);
  // Only the seconds ones digit changed, so the hour columns never move.
  TEST_ASSERT_FLOAT_WITHIN(0.001f, 1.0f, m.Level(0, 3));
  TEST_ASSERT_FLOAT_WITHIN(0.001f, 1.0f, m.Level(1, 1));
  TEST_ASSERT_TRUE(m.Level(5, 3) > 0.0f);
}

static void test_binary_load_sweeps_the_columns_left_to_right() {
  clock::BinaryClockModel m;
  m.StartLoad(0);
  m.Update(23, 59, 59, 5);
  // Column 0 is on the sweep's first beat; the ones right of it are pending.
  TEST_ASSERT_TRUE(m.Level(0, 2) > 0.0f);
  TEST_ASSERT_FLOAT_WITHIN(0.001f, 0.0f, m.Level(1, 3));
  TEST_ASSERT_FLOAT_WITHIN(0.001f, 0.0f, m.Level(5, 3));
  m.Update(23, 59, 59, clock::BinaryClockModel::kLoadStaggerMs + 5);
  TEST_ASSERT_TRUE(m.Level(1, 3) > 0.0f);
  TEST_ASSERT_FLOAT_WITHIN(0.001f, 0.0f, m.Level(5, 3));
  m.Update(23, 59, 59, clock::BinaryClockModel::LoadMs());
  TEST_ASSERT_FLOAT_WITHIN(0.001f, 1.0f, m.Level(5, 3));
  TEST_ASSERT_FLOAT_WITHIN(0.001f, 1.0f, m.Level(0, 2));
}

static void test_binary_cleared_dots_light_on_the_next_time() {
  clock::BinaryClockModel m;
  settle_binary(m, 14, 5, 38, 0);
  m.Clear();
  for (int c = 0; c < clock::BinaryClockModel::kColumns; c++) {
    for (int r = 0; r < clock::BinaryClockModel::kRows; r++)
      TEST_ASSERT_FLOAT_WITHIN(0.001f, 0.0f, m.Level(c, r));
  }
  settle_binary(m, 14, 5, 38, 20000);
  TEST_ASSERT_FLOAT_WITHIN(0.001f, 1.0f, m.Level(1, 1));
}

static void test_binary_survives_millis_wraparound() {
  clock::BinaryClockModel m;
  const uint32_t before = 0xFFFFFFFFu - 20;
  settle_binary(m, 0, 0, 0, before - 1000);
  m.Update(0, 0, 1, before);
  m.Update(0, 0, 1, before + 20);
  TEST_ASSERT_TRUE(m.Level(5, 3) > 0.0f);
  m.Update(0, 0, 1, before + clock::BinaryClockModel::kPopMs);
  TEST_ASSERT_FLOAT_WITHIN(0.001f, 1.0f, m.Level(5, 3));
}

static void update_at(clock::SplitFlapModel &m, int hour, int minute,
                      uint32_t now_ms) {
  int d[clock::kFlapCount];
  clock::FlapDigits(hour, minute, d);
  m.Update(d, now_ms);
}

static void test_flap_digits_split_hour_and_minute() {
  int d[clock::kFlapCount];
  clock::FlapDigits(9, 5, d);
  TEST_ASSERT_EQUAL(0, d[0]);
  TEST_ASSERT_EQUAL(9, d[1]);
  TEST_ASSERT_EQUAL(0, d[2]);
  TEST_ASSERT_EQUAL(5, d[3]);
  clock::FlapDigits(23, 59, d);
  TEST_ASSERT_EQUAL(2, d[0]);
  TEST_ASSERT_EQUAL(3, d[1]);
  TEST_ASSERT_EQUAL(5, d[2]);
  TEST_ASSERT_EQUAL(9, d[3]);
}

static void test_flap_digits_reject_out_of_range() {
  int d[clock::kFlapCount];
  clock::FlapDigits(24, 60, d);
  for (int i = 0; i < clock::kFlapCount; i++)
    TEST_ASSERT_EQUAL(-1, d[i]);
}

static void settle(clock::SplitFlapModel &m, int hour, int minute,
                   uint32_t now_ms) {
  update_at(m, hour, minute, now_ms);
  update_at(m, hour, minute, now_ms + 30 * clock::SplitFlapModel::kStepMs);
}

static void test_split_flap_starts_from_zero() {
  clock::SplitFlapModel m;
  update_at(m, 4, 30, 0);
  // Columns start showing 0: 04:30 leaves the two zero columns still.
  TEST_ASSERT_FALSE(m.View(0).flipping);
  TEST_ASSERT_FALSE(m.View(3).flipping);
  TEST_ASSERT_TRUE(m.View(1).flipping);
}

static void test_split_flap_settles_on_target() {
  clock::SplitFlapModel m;
  settle(m, 12, 34, 0);
  const int want[clock::kFlapCount] = {1, 2, 3, 4};
  for (int i = 0; i < clock::kFlapCount; i++) {
    TEST_ASSERT_FALSE(m.View(i).flipping);
    TEST_ASSERT_EQUAL(0.0f, m.View(i).phase);
    TEST_ASSERT_EQUAL(want[i], m.View(i).to);
    TEST_ASSERT_EQUAL(want[i], m.View(i).from);
  }
}

static void test_split_flap_riffles_through_intermediate_digits() {
  clock::SplitFlapModel m;
  // Minute ones is the only column that moves, so it starts immediately.
  const uint32_t base = 0;
  update_at(m, 0, 9, 0);
  for (int step = 0; step < 9; step++) {
    // Flaps get quicker as the run goes on, so each one starts where the
    // previous ended rather than at a fixed cadence.
    const uint32_t mid = base + clock::SplitFlapModel::RunMs(step) +
                         clock::SplitFlapModel::StepMs(step) / 2;
    update_at(m, 0, 9, mid);
    const clock::FlapView v = m.View(3);
    TEST_ASSERT_TRUE(v.flipping);
    TEST_ASSERT_EQUAL(step, v.from);
    TEST_ASSERT_EQUAL(step + 1, v.to);
  }
  update_at(m, 0, 9, base + clock::SplitFlapModel::RunMs(9));
  TEST_ASSERT_FALSE(m.View(3).flipping);
  TEST_ASSERT_EQUAL(9, m.View(3).to);
}

static void test_split_flap_retargets_an_active_run() {
  clock::SplitFlapModel m;
  const uint32_t halfway = clock::SplitFlapModel::kStepMs / 2;
  update_at(m, 0, 9, 0);
  update_at(m, 0, 9, halfway);
  update_at(m, 0, 2, halfway);

  update_at(m, 0, 2, clock::SplitFlapModel::RunMs(2));
  TEST_ASSERT_FALSE(m.View(3).flipping);
  TEST_ASSERT_EQUAL(2, m.View(3).to);
}

static void test_split_flap_retarget_to_shown_finishes_a_revolution() {
  clock::SplitFlapModel m;
  const uint32_t halfway = clock::SplitFlapModel::kStepMs / 2;
  update_at(m, 0, 1, 0);
  update_at(m, 0, 1, halfway);
  update_at(m, 0, 0, halfway);

  update_at(m, 0, 0, clock::SplitFlapModel::kStepMs);
  TEST_ASSERT_TRUE(m.View(3).flipping);
  update_at(m, 0, 0, clock::SplitFlapModel::RunMs(10));
  TEST_ASSERT_FALSE(m.View(3).flipping);
  TEST_ASSERT_EQUAL(0, m.View(3).to);
}

static void test_split_flap_cancels_a_pending_run_to_the_shown_digit() {
  clock::SplitFlapModel m;
  update_at(m, 11, 11, 0);
  update_at(m, 10, 11, clock::SplitFlapModel::kStaggerMs / 2);
  update_at(m, 10, 11, clock::SplitFlapModel::kStepMs);

  TEST_ASSERT_FALSE(m.View(1).flipping);
  TEST_ASSERT_EQUAL(0, m.View(1).to);
}

static void test_split_flap_wraps_nine_to_zero() {
  clock::SplitFlapModel m;
  const uint32_t settled = 30 * clock::SplitFlapModel::kStepMs;
  settle(m, 0, 9, 0);
  // 9 -> 0 is one flap through the wrap, not nine flaps backwards.
  update_at(m, 0, 0, settled);
  update_at(m, 0, 0, settled + clock::SplitFlapModel::kStepMs / 2);
  const clock::FlapView v = m.View(3);
  TEST_ASSERT_TRUE(v.flipping);
  TEST_ASSERT_EQUAL(9, v.from);
  TEST_ASSERT_EQUAL(0, v.to);
  update_at(m, 0, 0, settled + clock::SplitFlapModel::kStepMs);
  TEST_ASSERT_FALSE(m.View(3).flipping);
  TEST_ASSERT_EQUAL(0, m.View(3).to);
}

static void test_split_flap_staggers_columns_that_start_together() {
  clock::SplitFlapModel m;
  // 11:11 starts all four columns; each waits one beat more than the last, in
  // start order, so the first one to move is not delayed.
  update_at(m, 11, 11, 0);
  TEST_ASSERT_TRUE(m.View(0).flipping);
  TEST_ASSERT_FALSE(m.View(1).flipping);
  update_at(m, 11, 11, clock::SplitFlapModel::kStaggerMs);
  TEST_ASSERT_TRUE(m.View(1).flipping);
  TEST_ASSERT_FALSE(m.View(2).flipping);
  update_at(m, 11, 11, 3 * clock::SplitFlapModel::kStaggerMs);
  TEST_ASSERT_TRUE(m.View(3).flipping);
}

static void test_split_flap_phase_advances_within_a_flap() {
  clock::SplitFlapModel m;
  update_at(m, 0, 1, 0);
  const uint32_t base = 0;
  update_at(m, 0, 1, base + clock::SplitFlapModel::kStepMs / 4);
  const float early = m.View(3).phase;
  update_at(m, 0, 1, base + 3 * clock::SplitFlapModel::kStepMs / 4);
  const float late = m.View(3).phase;
  TEST_ASSERT_TRUE(early > 0.0f && early < 1.0f);
  TEST_ASSERT_TRUE(late > early && late < 1.0f);
}

static void test_split_flap_survives_millis_wraparound() {
  clock::SplitFlapModel m;
  const uint32_t near_end = 0xFFFFFFFFu - clock::SplitFlapModel::kStepMs / 2;
  update_at(m, 0, 1, near_end);
  // The tick clock wraps mid-riffle; the column still lands on its target.
  update_at(m, 0, 1, near_end + 30 * clock::SplitFlapModel::kStepMs);
  TEST_ASSERT_FALSE(m.View(3).flipping);
  TEST_ASSERT_EQUAL(1, m.View(3).to);
}

static void test_split_flap_ignores_invalid_digits() {
  clock::SplitFlapModel m;
  const uint32_t settled = 30 * clock::SplitFlapModel::kStepMs;
  settle(m, 7, 7, 0);
  update_at(m, -1, -1, settled);
  TEST_ASSERT_EQUAL(7, m.View(1).to);
  TEST_ASSERT_EQUAL(7, m.View(3).to);
  TEST_ASSERT_FALSE(m.View(3).flipping);
}

static void test_split_flap_idles_even_while_the_clock_keeps_ticking() {
  // The minute digit changes more often than the idle interval, so a content
  // change must not postpone the idle re-seek or it would never run.
  clock::SplitFlapModel m;
  long idle_flaps = 0;
  int shown[2] = {m.View(0).to, m.View(1).to};
  for (uint32_t t = 0; t < 6 * clock::SplitFlapModel::kIdleMaxMs; t += 33) {
    const int minute = static_cast<int>(t / 60000u) % 60;
    update_at(m, 7, minute, t);
    // The hour stays 07, so any flap either hour column makes is an idle
    // re-seek rather than a content change.
    for (int i = 0; i < 2; i++) {
      if (m.View(i).to != shown[i]) {
        idle_flaps++;
        shown[i] = m.View(i).to;
      }
    }
  }
  // Six idle windows elapse, so several re-seeks of ten flaps each are due.
  // Deferring the idle on every content change would leave only a handful.
  TEST_ASSERT_TRUE(idle_flaps > 20);
}

static void test_split_flap_ramp_shortens_flaps_toward_the_cap() {
  // A run starts slow, only ever accelerates, and settles at the cap.
  TEST_ASSERT_EQUAL(clock::SplitFlapModel::kStepMs,
                    clock::SplitFlapModel::StepMs(0));
  for (int i = 1; i < clock::SplitFlapModel::kDigits; i++) {
    TEST_ASSERT_TRUE(clock::SplitFlapModel::StepMs(i) <=
                     clock::SplitFlapModel::StepMs(i - 1));
    TEST_ASSERT_TRUE(clock::SplitFlapModel::StepMs(i) >=
                     clock::SplitFlapModel::kFastStepMs);
  }
  TEST_ASSERT_EQUAL(clock::SplitFlapModel::kFastStepMs,
                    clock::SplitFlapModel::StepMs(clock::SplitFlapModel::kDigits));
}

static void test_split_flap_spin_runs_a_full_revolution_per_column() {
  clock::SplitFlapModel m;
  settle(m, 12, 34, 0);
  const uint32_t spin_at = 30 * clock::SplitFlapModel::kStepMs;
  m.SpinAll(spin_at);

  // Every column leaves its digit and comes back to it a revolution later.
  update_at(m, 12, 34, spin_at + clock::SplitFlapModel::kStepMs / 2);
  TEST_ASSERT_TRUE(m.View(0).flipping);
  TEST_ASSERT_EQUAL(1, m.View(0).from);
  TEST_ASSERT_EQUAL(2, m.View(0).to);

  const uint32_t revolution =
      clock::SplitFlapModel::RunMs(2 * clock::SplitFlapModel::kDigits);
  update_at(m, 12, 34, spin_at + 3 * clock::SplitFlapModel::kStaggerMs +
                           revolution);
  const int want[clock::kFlapCount] = {1, 2, 3, 4};
  for (int i = 0; i < clock::kFlapCount; i++) {
    TEST_ASSERT_FALSE(m.View(i).flipping);
    TEST_ASSERT_EQUAL(want[i], m.View(i).to);
  }
}

static void test_split_flap_idles_all_columns_when_quiet() {
  clock::SplitFlapModel m;
  settle(m, 12, 34, 0);

  // No idle spin before the minimum quiet interval.
  uint32_t now = clock::SplitFlapModel::kIdleMinMs - 1;
  update_at(m, 12, 34, now);
  for (int i = 0; i < clock::kFlapCount; i++)
    TEST_ASSERT_FALSE(m.View(i).flipping);

  // Once the random idle deadline arrives, the stagger starts at the left.
  bool seen = false;
  for (now = clock::SplitFlapModel::kIdleMinMs;
       now <= clock::SplitFlapModel::kIdleMaxMs && !seen;
       now += clock::SplitFlapModel::kStepMs / 2) {
    update_at(m, 12, 34, now);
    seen = m.View(0).flipping;
  }
  TEST_ASSERT_TRUE(seen);

  // After the stagger, all four columns are moving through a full revolution.
  update_at(m, 12, 34, now + 3 * clock::SplitFlapModel::kStaggerMs);
  for (int i = 0; i < clock::kFlapCount; i++)
    TEST_ASSERT_TRUE(m.View(i).flipping);

  // Every column lands back on the same displayed time.
  const uint32_t revolution =
      clock::SplitFlapModel::RunMs(2 * clock::SplitFlapModel::kDigits);
  update_at(m, 12, 34, now + revolution);
  const int want[clock::kFlapCount] = {1, 2, 3, 4};
  for (int i = 0; i < clock::kFlapCount; i++) {
    TEST_ASSERT_FALSE(m.View(i).flipping);
    TEST_ASSERT_EQUAL(want[i], m.View(i).to);
  }
}

// UTC epoch for a given calendar date at noon UTC, so a day's sun window is
// unambiguous. Days from 1970-01-01 via a plain civil-to-days algorithm.
static std::time_t UtcNoon(int y, int m, int d) {
  int yy = y - (m <= 2);
  const int era = (yy >= 0 ? yy : yy - 399) / 400;
  const unsigned yoe = static_cast<unsigned>(yy - era * 400);
  const unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
  const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  const long days = static_cast<long>(era) * 146097 + static_cast<long>(doe) -
                    719468;
  return static_cast<std::time_t>(days * 86400 + 12 * 3600);
}

constexpr float kBerlinCityCenterLatitude = 52.5200f;
constexpr float kBerlinCityCenterLongitude = 13.4050f;

static pixoo::SkyState ComputeBerlinCityCenterSkyState(std::time_t epoch) {
  return pixoo::ComputeSkyState(epoch, kBerlinCityCenterLatitude,
                                kBerlinCityCenterLongitude);
}

void test_sky_invalid_inputs_are_rejected() {
  TEST_ASSERT_FALSE(ComputeBerlinCityCenterSkyState(0).valid);
  TEST_ASSERT_FALSE(pixoo::ComputeSkyState(UtcNoon(2024, 6, 21), 91.0f,
                                           kBerlinCityCenterLongitude)
                        .valid);
  TEST_ASSERT_FALSE(
      pixoo::ComputeSkyState(UtcNoon(2024, 6, 21), 50.0f, 200.0f).valid);
  TEST_ASSERT_FALSE(pixoo::ComputeSkyState(UtcNoon(2024, 6, 21), NAN,
                                           kBerlinCityCenterLongitude)
                        .valid);
}

void test_sky_moon_position_matches_jpl_reference() {
  // JPL Horizons DE441 airless apparent target-centre coordinates. The compact
  // model intentionally omits several ephemeris corrections; half a degree is
  // below one display pixel.
  const struct {
    std::time_t epoch;
    float latitude;
    float longitude;
    float azimuth;
    float altitude;
  } references[] = {
      {UtcNoon(2024, 4, 8) + 6 * 3600, 37.7749f, -122.4194f,
       127.202498855f, 47.356823275f},
      {UtcNoon(2025, 1, 13) + 8 * 3600, 51.4779f, 0.0f, 94.231961971f,
       36.774226877f},
      {UtcNoon(2026, 6, 1), -33.8688f, 151.2093f, 91.965144381f,
       53.733605875f},
      {UtcNoon(2024, 4, 8) + 12 * 3600, 37.7749f, -122.4194f,
       254.584193050f, 32.915397592f},
      {UtcNoon(2024, 4, 8) + 14 * 3600 + 55 * 60, 37.7749f, -122.4194f,
       282.198859083f, 0.203260216f},
  };
  for (const auto &reference : references) {
    const pixoo::SkyState sky = pixoo::ComputeSkyState(
        reference.epoch, reference.latitude, reference.longitude);
    TEST_ASSERT_TRUE(sky.valid);
    TEST_ASSERT_TRUE(sky.moon_above_horizon);
    TEST_ASSERT_FLOAT_WITHIN(0.5f, reference.azimuth,
                             sky.moon_azimuth_degrees);
    TEST_ASSERT_FLOAT_WITHIN(0.5f, reference.altitude,
                             sky.moon_altitude_degrees);
  }
}

void test_sky_moon_position_is_finite_and_bounded() {
  const std::time_t base = UtcNoon(2024, 4, 8) + 6 * 3600;
  const float locations[][2] = {
      {37.7749f, -122.4194f},
      {kBerlinCityCenterLatitude, kBerlinCityCenterLongitude},
      {0.0f, 180.0f},
      {90.0f, 0.0f},
      {-90.0f, 0.0f},
  };
  for (const auto &location : locations) {
    const pixoo::SkyState sky =
        pixoo::ComputeSkyState(base, location[0], location[1]);
    TEST_ASSERT_TRUE(sky.valid);
    TEST_ASSERT_TRUE(std::isfinite(sky.moon_altitude_degrees));
    TEST_ASSERT_TRUE(std::isfinite(sky.moon_azimuth_degrees));
    TEST_ASSERT_TRUE(std::isfinite(sky.moon_arc_fraction));
    TEST_ASSERT_TRUE(sky.moon_altitude_degrees >= -90.0f &&
                     sky.moon_altitude_degrees <= 90.0f);
    TEST_ASSERT_TRUE(sky.moon_azimuth_degrees >= 0.0f &&
                     sky.moon_azimuth_degrees < 360.0f);
    TEST_ASSERT_TRUE(sky.moon_arc_fraction >= 0.0f &&
                     sky.moon_arc_fraction <= 1.0f);
    TEST_ASSERT_EQUAL(sky.moon_altitude_degrees > 0.0f,
                      sky.moon_above_horizon);
  }
}

void test_sky_moon_horizon_location_and_arc_progression() {
  const std::time_t epoch = UtcNoon(2024, 4, 8) + 6 * 3600;
  const pixoo::SkyState san_francisco =
      pixoo::ComputeSkyState(epoch, 37.7749f, -122.4194f);
  const pixoo::SkyState berlin = ComputeBerlinCityCenterSkyState(epoch);
  TEST_ASSERT_TRUE(san_francisco.moon_above_horizon);
  TEST_ASSERT_TRUE(std::fabs(san_francisco.moon_azimuth_degrees -
                            berlin.moon_azimuth_degrees) > 10.0f);
  TEST_ASSERT_TRUE(std::fabs(san_francisco.moon_altitude_degrees -
                            berlin.moon_altitude_degrees) > 10.0f);

  const pixoo::SkyState below =
      pixoo::ComputeSkyState(epoch - 12 * 3600, 37.7749f, -122.4194f);
  TEST_ASSERT_FALSE(below.moon_above_horizon);
  TEST_ASSERT_TRUE(below.moon_altitude_degrees < 0.0f);

  const pixoo::SkyState rising =
      pixoo::ComputeSkyState(epoch - 3 * 3600, 37.7749f, -122.4194f);
  const pixoo::SkyState near_transit =
      pixoo::ComputeSkyState(epoch + 3 * 3600, 37.7749f, -122.4194f);
  const pixoo::SkyState setting =
      pixoo::ComputeSkyState(epoch + 6 * 3600, 37.7749f, -122.4194f);
  TEST_ASSERT_TRUE(rising.moon_above_horizon &&
                   near_transit.moon_above_horizon &&
                   setting.moon_above_horizon);
  TEST_ASSERT_TRUE(rising.moon_arc_fraction < near_transit.moon_arc_fraction);
  TEST_ASSERT_TRUE(near_transit.moon_arc_fraction <
                   setting.moon_arc_fraction);
  TEST_ASSERT_FLOAT_WITHIN(0.1f, 0.5f, near_transit.moon_arc_fraction);
}

void test_sky_moon_phase_matches_known_lunations() {
  // New moon 2024-01-11 ~11:57 UTC and full moon 2024-01-25 ~18:54 UTC.
  const pixoo::SkyState newm =
      ComputeBerlinCityCenterSkyState(UtcNoon(2024, 1, 11));
  const pixoo::SkyState full =
      ComputeBerlinCityCenterSkyState(UtcNoon(2024, 1, 25));
  TEST_ASSERT_TRUE(newm.valid && full.valid);
  TEST_ASSERT_TRUE(newm.moon_illumination < 0.05f);
  TEST_ASSERT_TRUE(full.moon_illumination > 0.95f);
  // Waxing between new and full, waning after full.
  TEST_ASSERT_TRUE(
      ComputeBerlinCityCenterSkyState(UtcNoon(2024, 1, 18)).moon_waxing);
  TEST_ASSERT_FALSE(
      ComputeBerlinCityCenterSkyState(UtcNoon(2024, 2, 1)).moon_waxing);
}

void test_sky_sun_window_matches_reference_times() {
  // Berlin solstice: sunrise ~02:4x UTC, sunset ~19:3x UTC. Noon is daytime
  // near the middle of the arc; deep night is before sunrise.
  const pixoo::SkyState noon =
      ComputeBerlinCityCenterSkyState(UtcNoon(2024, 6, 21));
  TEST_ASSERT_TRUE(noon.valid && noon.has_arc);
  TEST_ASSERT_TRUE(noon.is_daytime);
  TEST_ASSERT_TRUE(noon.day_fraction > 0.4f && noon.day_fraction < 0.6f);

  // 01:00 UTC on the same day is before sunrise -> night, fraction pinned to 0.
  const std::time_t before_sunrise = UtcNoon(2024, 6, 21) - 11 * 3600;
  const pixoo::SkyState night =
      ComputeBerlinCityCenterSkyState(before_sunrise);
  TEST_ASSERT_TRUE(night.valid);
  TEST_ASSERT_FALSE(night.is_daytime);
  TEST_ASSERT_EQUAL_FLOAT(0.0f, night.day_fraction);
}

void test_sky_solar_day_selection_follows_longitude() {
  // At 00:00 UTC the date line is near local solar noon. +180 and -180 are
  // the same meridian and must select the same sunrise/sunset window.
  const std::time_t utc_midnight = UtcNoon(2024, 6, 21) - 12 * 3600;
  const pixoo::SkyState east =
      pixoo::ComputeSkyState(utc_midnight, 0.0f, 180.0f);
  const pixoo::SkyState west =
      pixoo::ComputeSkyState(utc_midnight, 0.0f, -180.0f);
  TEST_ASSERT_TRUE(east.valid && west.valid);
  TEST_ASSERT_TRUE(east.is_daytime && west.is_daytime);
  TEST_ASSERT_FLOAT_WITHIN(0.001f, east.day_fraction, west.day_fraction);
  TEST_ASSERT_FLOAT_WITHIN(0.001f, east.dayness, west.dayness);

  // A western longitude whose local solar time is afternoon must not select
  // the following day's sunrise window.
  const pixoo::SkyState western_afternoon =
      pixoo::ComputeSkyState(utc_midnight, 0.0f, -150.0f);
  TEST_ASSERT_TRUE(western_afternoon.is_daytime);
  TEST_ASSERT_TRUE(western_afternoon.day_fraction > 0.5f);
  TEST_ASSERT_EQUAL_FLOAT(1.0f, western_afternoon.dayness);
}

void test_sky_day_fraction_rises_from_sunrise_to_sunset() {
  const std::time_t base = UtcNoon(2024, 6, 21);
  const pixoo::SkyState morning =
      ComputeBerlinCityCenterSkyState(base - 8 * 3600);  // ~04:00 UTC
  const pixoo::SkyState afternoon =
      ComputeBerlinCityCenterSkyState(base + 6 * 3600);  // ~18:00 UTC
  TEST_ASSERT_TRUE(morning.is_daytime && afternoon.is_daytime);
  TEST_ASSERT_TRUE(morning.day_fraction < 0.5f);
  TEST_ASSERT_TRUE(afternoon.day_fraction > 0.5f);
  TEST_ASSERT_TRUE(afternoon.day_fraction > morning.day_fraction);
}

void test_sky_dayness_ramps_across_twilight() {
  const std::time_t base = UtcNoon(2024, 6, 21);
  // Deep day and deep night sit at the extremes.
  TEST_ASSERT_EQUAL_FLOAT(1.0f, ComputeBerlinCityCenterSkyState(base).dayness);
  const pixoo::SkyState midnight =
      ComputeBerlinCityCenterSkyState(base - 12 * 3600);
  TEST_ASSERT_TRUE(midnight.dayness < 0.01f);
  // Sunrise this Berlin day is ~02:43 UTC; at that moment dayness sits near
  // the middle of its ramp rather than pinned to 0 or 1.
  const std::time_t sunrise = base - 9 * 3600 - 17 * 60;
  const pixoo::SkyState dawn = ComputeBerlinCityCenterSkyState(sunrise);
  TEST_ASSERT_TRUE(dawn.dayness > 0.2f && dawn.dayness < 0.8f);
}

void test_sky_polar_day_and_night_have_no_arc() {
  // Far north at solstice: sun never sets (polar day).
  const pixoo::SkyState polar_day =
      pixoo::ComputeSkyState(UtcNoon(2024, 6, 21), 78.0f, 15.0f);
  TEST_ASSERT_TRUE(polar_day.valid);
  TEST_ASSERT_FALSE(polar_day.has_arc);
  TEST_ASSERT_TRUE(polar_day.is_daytime);
  // Far north at winter solstice: sun never rises (polar night).
  const pixoo::SkyState polar_night =
      pixoo::ComputeSkyState(UtcNoon(2024, 12, 21), 78.0f, 15.0f);
  TEST_ASSERT_TRUE(polar_night.valid);
  TEST_ASSERT_FALSE(polar_night.has_arc);
  TEST_ASSERT_FALSE(polar_night.is_daytime);
}

namespace np = pixoo::now_playing;

static void test_now_playing_playback_states_and_seconds() {
  struct Entry { const char *name; np::PlaybackState state; } entries[] = {
      {"unknown", np::PlaybackState::kUnknown}, {"playing", np::PlaybackState::kPlaying},
      {"paused", np::PlaybackState::kPaused}, {"buffering", np::PlaybackState::kBuffering},
      {"idle", np::PlaybackState::kIdle}, {"on", np::PlaybackState::kOn},
      {"off", np::PlaybackState::kOff}, {"standby", np::PlaybackState::kStandby},
      {"unavailable", np::PlaybackState::kUnavailable},
  };
  for (const auto &entry : entries)
    TEST_ASSERT_EQUAL(static_cast<int>(entry.state), static_cast<int>(np::ParsePlaybackState(entry.name, std::strlen(entry.name))));
  TEST_ASSERT_TRUE(np::IsActivePlaybackState(np::PlaybackState::kPlaying));
  TEST_ASSERT_TRUE(np::IsInactivePlaybackState(np::PlaybackState::kStandby));
  uint32_t ms = 0;
  TEST_ASSERT_TRUE(np::SecondsToMilliseconds(1.25, &ms)); TEST_ASSERT_EQUAL_UINT32(1250, ms);
  TEST_ASSERT_FALSE(np::SecondsToMilliseconds(-1, &ms));
  TEST_ASSERT_FALSE(np::SecondsToMilliseconds(std::numeric_limits<double>::infinity(), &ms));
  TEST_ASSERT_TRUE(np::SecondsToMilliseconds(1e30, &ms)); TEST_ASSERT_EQUAL_UINT32(UINT32_MAX, ms);
}

static void test_now_playing_progress_interpolation_and_wrap() {
  np::NowPlayingData data{};
  data.source_state = np::NowPlayingSourceState::kReady; data.playback_state = np::PlaybackState::kPlaying;
  data.has_duration = data.has_position = true; data.duration_ms = 10000; data.position_ms = 1000; data.publication_time_ms = 100;
  TEST_ASSERT_EQUAL_UINT32(1500, np::EstimateProgress(data, 600).position_ms);
  data.position_ms = 9900; TEST_ASSERT_EQUAL_UINT32(10000, np::EstimateProgress(data, 600).position_ms);
  data.playback_state = np::PlaybackState::kPaused; TEST_ASSERT_EQUAL_UINT32(9900, np::EstimateProgress(data, 600).position_ms);
  data.playback_state = np::PlaybackState::kBuffering; TEST_ASSERT_EQUAL_UINT32(9900, np::EstimateProgress(data, 600).position_ms);
  data.source_state = np::NowPlayingSourceState::kStale; data.playback_state = np::PlaybackState::kPlaying;
  TEST_ASSERT_EQUAL_UINT32(9900, np::EstimateProgress(data, 600).position_ms);
  data.source_state = np::NowPlayingSourceState::kReady; data.position_ms = 1000; data.publication_time_ms = UINT32_MAX - 20;
  TEST_ASSERT_EQUAL_UINT32(1050, np::EstimateProgress(data, 29).position_ms);
}

static np::NowPlayingData publish_track(np::NowPlayingMetadataPolicy *policy, const char *id, const char *title, uint32_t now) {
  np::NowPlayingData out{};
  policy->OnTitle(title, std::strlen(title), now);
  policy->OnArtist("Artist", 6, now + 1);
  policy->OnContentId(id, std::strlen(id), now + 2);
  policy->OnDuration(true, 10, now + 3); policy->OnPosition(true, 2, now + 4);
  policy->OnPlaybackState(np::PlaybackState::kPlaying, now + 5);
  TEST_ASSERT_TRUE(policy->ForcePublish(now + 5, &out)); return out;
}

static void test_now_playing_policy_generations_and_deadlines() {
  np::NowPlayingMetadataPolicy policy; np::NowPlayingData out{};
  policy.Reset(true, 7, true, 0, &out);
  // Attributes before the ID are part of the new generation.
  out = publish_track(&policy, "first", "First", 10);
  TEST_ASSERT_EQUAL_STRING("First", out.title.bytes); TEST_ASSERT_EQUAL_UINT32(1, out.media_generation);
  const uint64_t first_id = out.media_identity;
  // Position-only changes retain title/artist and the explicit generation.
  policy.OnPosition(true, 4, 100); TEST_ASSERT_TRUE(policy.PublishIfDue(220, &out));
  TEST_ASSERT_EQUAL_STRING("First", out.title.bytes); TEST_ASSERT_EQUAL_UINT64(first_id, out.media_identity);
  policy.OnContentId("second", 6, 300); policy.OnPlaybackState(np::PlaybackState::kPlaying, 301);
  TEST_ASSERT_TRUE(policy.ForcePublish(301, &out)); TEST_ASSERT_EQUAL_UINT32(2, out.media_generation);
  TEST_ASSERT_EQUAL_STRING("First", out.title.bytes); TEST_ASSERT_FALSE(out.has_duration);
  // Quiet window and hard burst deadline use unsigned time.
  policy.OnTitle("later", 5, 1000); TEST_ASSERT_FALSE(policy.PublishIfDue(1119, &out));
  TEST_ASSERT_TRUE(policy.PublishIfDue(1120, &out));
  policy.OnPosition(true, 1, 2000); policy.OnPosition(true, 1, 2100); policy.OnPosition(true, 1, 2200);
  policy.OnPosition(true, 1, 2300); policy.OnPosition(true, 1, 2400);
  TEST_ASSERT_TRUE(policy.PublishIfDue(2500, &out));
}

static void test_now_playing_policy_distinguishes_unknown_and_absent_artwork() {
  np::NowPlayingMetadataPolicy policy;
  np::NowPlayingData out{};
  policy.Reset(true, 1, true, 0, &out);
  out = publish_track(&policy, "first", "First", 10);
  TEST_ASSERT_FALSE(out.artwork_known);
  TEST_ASSERT_FALSE(out.has_artwork_identity);

  policy.OnArtworkIdentity(false, 0, 20);
  TEST_ASSERT_TRUE(policy.HasPendingPublication());
  TEST_ASSERT_TRUE(policy.ForcePublish(20, &out));
  TEST_ASSERT_FALSE(policy.HasPendingPublication());
  TEST_ASSERT_TRUE(out.artwork_known);
  TEST_ASSERT_FALSE(out.has_artwork_identity);

  policy.OnContentId("second", 6, 30);
  policy.OnPlaybackState(np::PlaybackState::kPlaying, 31);
  TEST_ASSERT_TRUE(policy.ForcePublish(31, &out));
  TEST_ASSERT_FALSE(out.artwork_known);

  policy.OnArtworkIdentity(true, 11, 40);
  TEST_ASSERT_TRUE(policy.HasPendingPublication());
  TEST_ASSERT_TRUE(policy.ForcePublish(40, &out));
  TEST_ASSERT_FALSE(policy.HasPendingPublication());
  TEST_ASSERT_TRUE(out.artwork_known);
  TEST_ASSERT_TRUE(out.has_artwork_identity);
  TEST_ASSERT_EQUAL(static_cast<int>(np::ArtworkAvailability::kPending),
                    static_cast<int>(out.artwork_availability));
}

static void test_now_playing_artwork_completion_does_not_confirm_next_track() {
  for (const bool success : {false, true}) {
    np::NowPlayingMetadataPolicy policy;
    np::NowPlayingData out{};
    policy.Reset(true, 1, true, 0);
    policy.OnArtworkIdentity(true, 11, 1);
    out = publish_track(&policy, "a", "First", 1);
    const uint32_t revision = out.artwork_revision;
    out = publish_track(&policy, "b", "Second", 20);
    policy.OnPlaybackState(np::PlaybackState::kPaused, 27);
    TEST_ASSERT_TRUE(policy.CompleteArtwork(11, revision, success, 30, &out));
    TEST_ASSERT_TRUE(policy.ForcePublish(31, &out));
    TEST_ASSERT_EQUAL_UINT32(2003, out.position_ms);
    TEST_ASSERT_FALSE(out.artwork_known);
    TEST_ASSERT_FALSE(out.has_artwork_identity);
    TEST_ASSERT_TRUE(out.artwork_availability == np::ArtworkAvailability::kNone);

    policy.OnArtworkIdentity(true, 11, 40);
    TEST_ASSERT_TRUE(policy.ForcePublish(40, &out));
    TEST_ASSERT_TRUE(out.artwork_known && out.has_artwork_identity);
    TEST_ASSERT_EQUAL_UINT32(revision, out.artwork_revision);
    TEST_ASSERT_TRUE(out.artwork_availability == (success ? np::ArtworkAvailability::kReady
                                                         : np::ArtworkAvailability::kFailed));

    policy.OnArtworkIdentity(true, 22, 50);
    TEST_ASSERT_TRUE(policy.ForcePublish(50, &out));
    TEST_ASSERT_NOT_EQUAL(revision, out.artwork_revision);
    TEST_ASSERT_TRUE(out.artwork_availability == np::ArtworkAvailability::kPending);
    TEST_ASSERT_FALSE(policy.CompleteArtwork(11, revision, success, 60));
  }
}

static void test_now_playing_policy_retains_unchanged_text_across_tracks() {
  np::NowPlayingMetadataPolicy policy;
  np::NowPlayingData out{};
  policy.Reset(true, 1, true, 0, &out);
  out = publish_track(&policy, "first", "First", 1);

  policy.OnContentId("second", 6, 20);
  policy.OnTitle("Second", 6, 21);
  policy.OnPlaybackState(np::PlaybackState::kPlaying, 22);
  TEST_ASSERT_TRUE(policy.ForcePublish(22, &out));
  TEST_ASSERT_EQUAL_STRING("Second", out.title.bytes);
  TEST_ASSERT_EQUAL_STRING("Artist", out.artist.bytes);

  policy.OnContentId("third", 5, 30);
  policy.OnArtist("Different", 9, 31);
  policy.OnPlaybackState(np::PlaybackState::kPlaying, 32);
  TEST_ASSERT_TRUE(policy.ForcePublish(32, &out));
  TEST_ASSERT_EQUAL_STRING("Second", out.title.bytes);
  TEST_ASSERT_EQUAL_STRING("Different", out.artist.bytes);

  policy.OnContentId("fourth", 6, 40);
  policy.OnTitle("", 0, 41);
  policy.OnArtist("", 0, 42);
  policy.OnPlaybackState(np::PlaybackState::kPlaying, 43);
  TEST_ASSERT_TRUE(policy.ForcePublish(43, &out));
  TEST_ASSERT_EQUAL_UINT16(0, out.title.size);
  TEST_ASSERT_EQUAL_UINT16(0, out.artist.size);
}

static void test_now_playing_policy_anchors_callbacks_before_publication() {
  np::NowPlayingMetadataPolicy policy;
  np::NowPlayingData out{};
  policy.Reset(true, 1, true, 0, &out);
  policy.OnDuration(true, 20, 0);
  policy.OnPosition(true, 1, 0);
  policy.OnPlaybackState(np::PlaybackState::kPlaying, 0);
  TEST_ASSERT_TRUE(policy.ForcePublish(0, &out));

  policy.OnPosition(true, 5, 100);
  TEST_ASSERT_TRUE(policy.PublishIfDue(220, &out));
  TEST_ASSERT_EQUAL_UINT32(5120, out.position_ms);
  TEST_ASSERT_EQUAL_UINT32(5220, np::EstimateProgress(out, 320).position_ms);

  policy.OnPlaybackState(np::PlaybackState::kPaused, 400);
  TEST_ASSERT_TRUE(policy.PublishIfDue(520, &out));
  TEST_ASSERT_EQUAL_UINT32(5300, out.position_ms);
  TEST_ASSERT_EQUAL_UINT32(5300, np::EstimateProgress(out, 620).position_ms);

  policy.OnPlaybackState(np::PlaybackState::kPlaying, 700);
  TEST_ASSERT_TRUE(policy.PublishIfDue(820, &out));
  TEST_ASSERT_EQUAL_UINT32(5420, out.position_ms);
}

static void test_now_playing_artwork_publications_preserve_progress() {
  np::NowPlayingMetadataPolicy policy;
  np::NowPlayingData out{};
  policy.Reset(true, 1, true, 0, &out);
  policy.OnDuration(true, 20, 0);
  policy.OnPosition(true, 1, 0);
  policy.OnArtworkIdentity(true, 11, 0);
  policy.OnPlaybackState(np::PlaybackState::kPlaying, 0);
  TEST_ASSERT_TRUE(policy.ForcePublish(0, &out));
  const uint32_t artwork_revision = out.artwork_revision;

  TEST_ASSERT_TRUE(
      policy.CompleteArtwork(11, artwork_revision, false, 1000, &out));
  TEST_ASSERT_EQUAL_UINT32(2000, out.position_ms);
  TEST_ASSERT_TRUE(
      policy.BeginArtworkRetry(11, artwork_revision, 1500, &out));
  TEST_ASSERT_EQUAL_UINT32(2500, out.position_ms);
  TEST_ASSERT_TRUE(
      policy.CompleteArtwork(11, artwork_revision, true, 2000, &out));
  TEST_ASSERT_EQUAL_UINT32(3000, out.position_ms);
  TEST_ASSERT_EQUAL_UINT32(3100, np::EstimateProgress(out, 2100).position_ms);
}

static void test_now_playing_policy_reconnect_requires_fresh_root_state() {
  np::NowPlayingMetadataPolicy policy;
  np::NowPlayingData out{};
  policy.Reset(true, 1, true, 0, &out);
  out = publish_track(&policy, "id", "Good", 1);
  TEST_ASSERT_TRUE(policy.SetTransportConnected(false, 20, &out));
  TEST_ASSERT_EQUAL(static_cast<int>(np::NowPlayingSourceState::kStale),
                    static_cast<int>(out.source_state));
  TEST_ASSERT_FALSE(policy.SetTransportConnected(true, 21, &out));

  policy.OnTitle("Premature", 9, 22);
  TEST_ASSERT_FALSE(policy.PublishIfDue(142, &out));
  TEST_ASSERT_EQUAL(static_cast<int>(np::NowPlayingSourceState::kStale),
                    static_cast<int>(policy.Data().source_state));
  policy.OnPlaybackState(np::PlaybackState::kPlaying, 143);
  TEST_ASSERT_TRUE(policy.ForcePublish(143, &out));
  TEST_ASSERT_EQUAL(static_cast<int>(np::NowPlayingSourceState::kReady),
                    static_cast<int>(out.source_state));
  TEST_ASSERT_EQUAL_STRING("Premature", out.title.bytes);
}

static void test_now_playing_policy_fallback_inactive_transport_and_artwork() {
  np::NowPlayingMetadataPolicy policy; np::NowPlayingData out{};
  policy.Reset(true, 1, true, 0, &out);
  policy.OnTitle("No ID", 5, 1); policy.OnArtworkIdentity(true, 11, 2);
  policy.OnPlaybackState(np::PlaybackState::kPlaying, 3); TEST_ASSERT_TRUE(policy.ForcePublish(3, &out));
  const uint64_t fallback = out.media_identity; const uint32_t art_revision = out.artwork_revision;
  TEST_ASSERT_EQUAL(static_cast<int>(np::ArtworkAvailability::kPending), static_cast<int>(out.artwork_availability));
  TEST_ASSERT_FALSE(policy.CompleteArtwork(12, art_revision, true, 4, &out));
  TEST_ASSERT_TRUE(policy.CompleteArtwork(11, art_revision, false, 4, &out));
  TEST_ASSERT_EQUAL(static_cast<int>(np::ArtworkAvailability::kFailed),
                    static_cast<int>(out.artwork_availability));
  TEST_ASSERT_FALSE(policy.BeginArtworkRetry(12, art_revision, 5, &out));
  TEST_ASSERT_TRUE(policy.BeginArtworkRetry(11, art_revision, 5, &out));
  TEST_ASSERT_EQUAL(static_cast<int>(np::ArtworkAvailability::kPending),
                    static_cast<int>(out.artwork_availability));
  TEST_ASSERT_TRUE(policy.CompleteArtwork(11, art_revision, true, 6, &out));
  TEST_ASSERT_EQUAL(static_cast<int>(np::ArtworkAvailability::kReady), static_cast<int>(out.artwork_availability));
  policy.OnArtworkIdentity(true, 11, 10); TEST_ASSERT_TRUE(policy.ForcePublish(10, &out));
  TEST_ASSERT_EQUAL_UINT32(art_revision, out.artwork_revision);  // unchanged art is reused
  policy.OnTitle("Changed", 7, 20); TEST_ASSERT_TRUE(policy.ForcePublish(20, &out));
  TEST_ASSERT_TRUE(out.media_identity != fallback);
  TEST_ASSERT_TRUE(policy.OnPlaybackState(np::PlaybackState::kIdle, 30, &out));
  TEST_ASSERT_EQUAL_UINT16(0, out.title.size); TEST_ASSERT_FALSE(out.has_artwork_identity);
  policy.Reset(true, 2, true, 40, &out); TEST_ASSERT_TRUE(policy.MarkNoEntityData(41, &out));
  TEST_ASSERT_EQUAL(static_cast<int>(np::NowPlayingSourceState::kNoEntityData), static_cast<int>(out.source_state));
  TEST_ASSERT_TRUE(policy.SetTransportConnected(false, 42, &out));
  TEST_ASSERT_EQUAL(static_cast<int>(np::NowPlayingSourceState::kOffline), static_cast<int>(out.source_state));
  policy.Reset(true, 3, true, 50, &out); out = publish_track(&policy, "id", "Good", 51);
  TEST_ASSERT_TRUE(policy.SetTransportConnected(false, 60, &out));
  TEST_ASSERT_EQUAL(static_cast<int>(np::NowPlayingSourceState::kStale), static_cast<int>(out.source_state));
}

static void stage_now_playing_attribute(np::NowPlayingMetadataPolicy *policy,
                                        int attribute, uint32_t now) {
  switch (attribute) {
    case 0: policy->OnContentId("staged-id", 9, now); break;
    case 1: policy->OnTitle("Staged", 6, now); break;
    case 2: policy->OnArtist("Staged artist", 13, now); break;
    case 3: policy->OnDuration(true, 42, now); break;
    case 4: policy->OnPosition(true, 7, now); break;
    case 5: policy->OnArtworkIdentity(true, 42, now); break;
  }
}

static void test_now_playing_policy_drops_attributes_after_nonactive_roots() {
  const np::PlaybackState roots[] = {
      np::PlaybackState::kIdle, np::PlaybackState::kOn,
      np::PlaybackState::kOff, np::PlaybackState::kStandby,
      np::PlaybackState::kUnknown, np::PlaybackState::kUnavailable,
  };
  for (const np::PlaybackState root : roots) {
    for (int attribute = 0; attribute != 6; ++attribute) {
      np::NowPlayingMetadataPolicy policy;
      np::NowPlayingData out{};
      policy.Reset(true, 1, true, 0, &out);
      // Initial attributes may be staged, but a nonactive root discards them.
      stage_now_playing_attribute(&policy, attribute, 1);
      TEST_ASSERT_TRUE(policy.OnPlaybackState(root, 2, &out));
      if (np::IsInactivePlaybackState(root)) {
        TEST_ASSERT_EQUAL(static_cast<int>(np::NowPlayingSourceState::kReady),
                          static_cast<int>(out.source_state));
      } else {
        TEST_ASSERT_EQUAL(static_cast<int>(np::NowPlayingSourceState::kOffline),
                          static_cast<int>(out.source_state));
      }
      TEST_ASSERT_EQUAL_UINT16(0, out.title.size);
      TEST_ASSERT_FALSE(out.has_duration);
      TEST_ASSERT_FALSE(out.has_position);
      TEST_ASSERT_FALSE(out.has_artwork_identity);

      // Attributes after that root are dropped too and cannot publish alone.
      stage_now_playing_attribute(&policy, attribute, 3);
      TEST_ASSERT_FALSE(policy.ForcePublish(3, &out));
      policy.OnPlaybackState(np::PlaybackState::kPlaying, 4);
      TEST_ASSERT_TRUE(policy.ForcePublish(4, &out));
      TEST_ASSERT_EQUAL_UINT16(0, out.title.size);
      TEST_ASSERT_FALSE(out.has_duration);
      TEST_ASSERT_FALSE(out.has_position);
      TEST_ASSERT_FALSE(out.has_artwork_identity);
    }
  }
}

static void test_now_playing_policy_offline_roots_keep_last_good_stale() {
  for (const np::PlaybackState root : {np::PlaybackState::kUnknown,
                                      np::PlaybackState::kUnavailable}) {
    np::NowPlayingMetadataPolicy policy;
    np::NowPlayingData out{};
    policy.Reset(true, 1, true, 0, &out);
    out = publish_track(&policy, "good", "Good", 1);
    TEST_ASSERT_TRUE(policy.OnPlaybackState(root, 20, &out));
    TEST_ASSERT_EQUAL(static_cast<int>(np::NowPlayingSourceState::kStale),
                      static_cast<int>(out.source_state));
    TEST_ASSERT_EQUAL_STRING("Good", out.title.bytes);
  }
}

static void test_now_playing_policy_reconnect_stages_all_attributes_before_root() {
  np::NowPlayingMetadataPolicy policy;
  np::NowPlayingData out{};
  policy.Reset(true, 1, true, 0, &out);
  out = publish_track(&policy, "old", "Old", 1);
  TEST_ASSERT_TRUE(policy.SetTransportConnected(false, 20, &out));
  TEST_ASSERT_FALSE(policy.SetTransportConnected(true, 21, &out));
  for (int attribute = 0; attribute != 6; ++attribute)
    stage_now_playing_attribute(&policy, attribute, 22 + attribute);
  TEST_ASSERT_FALSE(policy.PublishIfDue(200, &out));
  policy.OnPlaybackState(np::PlaybackState::kPlaying, 201);
  TEST_ASSERT_TRUE(policy.ForcePublish(201, &out));
  TEST_ASSERT_EQUAL_STRING("Staged", out.title.bytes);
  TEST_ASSERT_EQUAL_STRING("Staged artist", out.artist.bytes);
  TEST_ASSERT_TRUE(out.has_duration);
  TEST_ASSERT_EQUAL_UINT32(42000, out.duration_ms);
  TEST_ASSERT_TRUE(out.has_position);
  TEST_ASSERT_EQUAL_UINT32(7000, out.position_ms);
  TEST_ASSERT_TRUE(out.has_artwork_identity);
  TEST_ASSERT_EQUAL_UINT64(42, out.artwork_identity);
  TEST_ASSERT_EQUAL_UINT64(np::ExplicitMediaIdentity("staged-id", 9),
                           out.media_identity);
}

static void test_now_playing_policy_fallback_identity_matches_published_fields() {
  np::NowPlayingMetadataPolicy policy;
  np::NowPlayingData out{};
  policy.Reset(true, 1, true, 0, &out);
  policy.OnTitle("First", 5, 1);
  policy.OnArtist("Artist", 6, 2);
  policy.OnDuration(true, 30, 3);
  policy.OnPosition(true, 1, 4);
  policy.OnArtworkIdentity(true, 77, 5);
  policy.OnPlaybackState(np::PlaybackState::kPlaying, 6);
  TEST_ASSERT_TRUE(policy.ForcePublish(6, &out));
  const uint32_t first_generation = out.media_generation;
  const uint64_t first_identity = out.media_identity;
  TEST_ASSERT_EQUAL_UINT64(
      np::FallbackMediaIdentity(out.title, out.artist, out.has_duration,
                                out.duration_ms, out.has_artwork_identity,
                                out.artwork_identity),
      out.media_identity);

  policy.OnPosition(true, 2, 20);
  TEST_ASSERT_TRUE(policy.ForcePublish(20, &out));
  TEST_ASSERT_EQUAL_UINT32(first_generation, out.media_generation);
  TEST_ASSERT_EQUAL_UINT64(first_identity, out.media_identity);
  TEST_ASSERT_EQUAL_STRING("First", out.title.bytes);
  TEST_ASSERT_EQUAL_STRING("Artist", out.artist.bytes);
  TEST_ASSERT_TRUE(out.has_artwork_identity);
  TEST_ASSERT_EQUAL_UINT64(77, out.artwork_identity);

  policy.OnTitle("Second", 6, 30);
  TEST_ASSERT_TRUE(policy.ForcePublish(30, &out));
  TEST_ASSERT_EQUAL_UINT32(first_generation + 1, out.media_generation);
  TEST_ASSERT_EQUAL_STRING("Second", out.title.bytes);
  TEST_ASSERT_EQUAL_STRING("Artist", out.artist.bytes);
  TEST_ASSERT_FALSE(out.has_duration);
  TEST_ASSERT_FALSE(out.has_artwork_identity);
  TEST_ASSERT_EQUAL_UINT64(
      np::FallbackMediaIdentity(out.title, out.artist, out.has_duration,
                                out.duration_ms, out.has_artwork_identity,
                                out.artwork_identity),
      out.media_identity);

  const uint32_t second_generation = out.media_generation;
  const uint64_t second_identity = out.media_identity;
  policy.OnPosition(true, 3, 40);
  TEST_ASSERT_TRUE(policy.ForcePublish(40, &out));
  TEST_ASSERT_EQUAL_UINT32(second_generation, out.media_generation);
  TEST_ASSERT_EQUAL_UINT64(second_identity, out.media_identity);
  TEST_ASSERT_EQUAL_STRING("Second", out.title.bytes);
  TEST_ASSERT_EQUAL_STRING("Artist", out.artist.bytes);
  TEST_ASSERT_FALSE(out.has_artwork_identity);
}

static void test_now_playing_policy_replays_position_and_state_in_order() {
  struct OrderedEvents {
    np::PlaybackState initial;
    bool position_first;
    np::PlaybackState state;
    uint32_t expected_position_ms;
  } cases[] = {
      {np::PlaybackState::kPlaying, true, np::PlaybackState::kPaused, 7100},
      {np::PlaybackState::kPlaying, false, np::PlaybackState::kPaused, 5000},
      {np::PlaybackState::kPaused, true, np::PlaybackState::kPlaying, 5120},
      {np::PlaybackState::kPaused, false, np::PlaybackState::kPlaying, 7120},
  };
  for (const OrderedEvents &events : cases) {
    np::NowPlayingMetadataPolicy policy;
    np::NowPlayingData out{};
    policy.Reset(true, 1, true, 0, &out);
    policy.OnDuration(true, 20, 0);
    policy.OnPosition(true, 1, 0);
    policy.OnPlaybackState(events.initial, 0);
    TEST_ASSERT_TRUE(policy.ForcePublish(0, &out));
    if (events.position_first) {
      policy.OnPosition(true, 5, 100, 2000);
      policy.OnPlaybackState(events.state, 200);
    } else {
      policy.OnPlaybackState(events.state, 100);
      policy.OnPosition(true, 5, 200, 2000);
    }
    TEST_ASSERT_TRUE(policy.ForcePublish(320, &out));
    TEST_ASSERT_EQUAL_UINT32(events.expected_position_ms, out.position_ms);
  }

  // The same order remains chronological when the millisecond clock wraps.
  np::NowPlayingMetadataPolicy policy;
  np::NowPlayingData out{};
  const uint32_t start = UINT32_MAX - 100;
  policy.Reset(true, 1, true, start, &out);
  policy.OnDuration(true, 20, start);
  policy.OnPosition(true, 1, start);
  policy.OnPlaybackState(np::PlaybackState::kPlaying, start);
  TEST_ASSERT_TRUE(policy.ForcePublish(start, &out));
  policy.OnPosition(true, 5, UINT32_MAX - 50);
  policy.OnPlaybackState(np::PlaybackState::kPaused, 10);
  TEST_ASSERT_TRUE(policy.ForcePublish(30, &out));
  TEST_ASSERT_EQUAL_UINT32(5061, out.position_ms);
}

static void test_now_playing_text_sanitize_and_bounds() {
  np::BoundedText text{};
  auto result = np::SanitizeNowPlayingText("caf\xc3\xa9 \xf0\x9f\x98\x80\xc3", 11, &text);
  TEST_ASSERT_EQUAL_STRING("caf\xc3\xa9 ??", text.bytes); // unsupported emoji and trailing malformed byte become ?
  TEST_ASSERT_TRUE(result.replaced); TEST_ASSERT_TRUE(np::IsPixelOperatorGlyph(0x20ac));
  char long_text[194]; for (int i = 0; i < 191; ++i) long_text[i] = 'a'; long_text[191] = static_cast<char>(0xc3); long_text[192] = static_cast<char>(0xa9); long_text[193] = '\0';
  result = np::SanitizeNowPlayingText(long_text, 193, &text);
  TEST_ASSERT_EQUAL_UINT16(191, text.size); TEST_ASSERT_TRUE(result.truncated); TEST_ASSERT_EQUAL_CHAR('\0', text.bytes[191]);
}

static void test_now_playing_marquee_transition_and_layout() {
  np::MarqueeTiming marquee;
  TEST_ASSERT_EQUAL(0, marquee.Offset(1, 20, 30, 0, 100, 10, 5));
  TEST_ASSERT_EQUAL(0, marquee.Offset(2, 40, 30, 0, 100, 10, 5));
  TEST_ASSERT_EQUAL(0, marquee.Offset(2, 40, 30, 99, 100, 10, 5));
  TEST_ASSERT_EQUAL(1, marquee.Offset(2, 40, 30, 110, 100, 10, 5));
  TEST_ASSERT_EQUAL_UINT32(
      0, marquee.CompletedCycles(2, 40, 30, 549, 100, 10, 5));
  TEST_ASSERT_EQUAL(0, marquee.Offset(2, 40, 30, 550, 100, 10, 5));
  TEST_ASSERT_EQUAL_UINT32(
      1, marquee.CompletedCycles(2, 40, 30, 550, 100, 10, 5));
  TEST_ASSERT_EQUAL_UINT32(
      2, marquee.CompletedCycles(2, 40, 30, 1000, 100, 10, 5));
  TEST_ASSERT_EQUAL(0, marquee.Offset(3, 40, 30, UINT32_MAX - 5, 0, 10, 5));
  TEST_ASSERT_EQUAL(2, marquee.Offset(3, 40, 30, 14, 0, 10, 5));
  TEST_ASSERT_EQUAL_UINT32(
      0, marquee.CompletedCycles(3, 40, 30, 14, 0, 10, 5));
  marquee.Delay(10);
  TEST_ASSERT_EQUAL(2, marquee.Offset(3, 40, 30, 24, 0, 10, 5));
  np::MarqueeTiming long_marquee;
  TEST_ASSERT_EQUAL(0, long_marquee.Offset(4, 160, 60, 0, 900, 80, 12));
  TEST_ASSERT_EQUAL_UINT32(
      1, long_marquee.CompletedCycles(4, 160, 60, 28419, 900, 80, 12));
  TEST_ASSERT_EQUAL_UINT32(
      2, long_marquee.CompletedCycles(4, 160, 60, 28420, 900, 80, 12));
  np::TransitionTimeline transition; transition.Start(UINT32_MAX - 10, 20);
  TEST_ASSERT_EQUAL_UINT8(140, transition.Linear(0)); TEST_ASSERT_FALSE(transition.Complete(0));
  TEST_ASSERT_TRUE(transition.Smooth(0) > 100); TEST_ASSERT_TRUE(transition.Complete(10));
  transition.Start(100, 700); transition.Delay(500);
  TEST_ASSERT_EQUAL_UINT8(0, transition.Linear(600));
  TEST_ASSERT_FALSE(transition.Complete(600));
  transition.Start(0, 0); TEST_ASSERT_EQUAL_UINT8(255, transition.Linear(0)); TEST_ASSERT_TRUE(transition.Complete(0));
  static_assert(std::is_trivially_copyable<np::BoundedText>::value, "snapshot text must copy plainly");
  static_assert(std::is_trivially_copyable<np::NowPlayingData>::value, "snapshot must copy plainly");
  static_assert(sizeof(np::NowPlayingData) <= 512, "snapshot must remain bounded");
}

static void test_now_playing_placeholder_is_deterministic() {
  std::array<uint16_t, pixoo::now_playing::kArtworkPixelCount> first{};
  std::array<uint16_t, pixoo::now_playing::kArtworkPixelCount> second{};
  std::array<uint16_t, pixoo::now_playing::kArtworkPixelCount> other{};
  TEST_ASSERT_TRUE(pixoo::now_playing::GenerateArtworkPlaceholder(
      0x123456789abcdef0ull, first.data(), first.size()));
  TEST_ASSERT_TRUE(pixoo::now_playing::GenerateArtworkPlaceholder(
      0x123456789abcdef0ull, second.data(), second.size()));
  TEST_ASSERT_TRUE(pixoo::now_playing::GenerateArtworkPlaceholder(
      0x123456789abcdef1ull, other.data(), other.size()));
  TEST_ASSERT_EQUAL_MEMORY(first.data(), second.data(),
                           pixoo::now_playing::kArtworkRgb565Bytes);
  TEST_ASSERT_NOT_EQUAL(0, std::memcmp(
                               first.data(), other.data(),
                               pixoo::now_playing::kArtworkRgb565Bytes));
  TEST_ASSERT_FALSE(pixoo::now_playing::GenerateArtworkPlaceholder(
      1, first.data(), 4095));
}

static void test_now_playing_placeholder_job_copies_only_complete_artwork() {
  np::PlaceholderJob job;
  std::array<uint16_t, np::kArtworkPixelCount> pixels, expected;
  pixels.fill(0xffff);
  expected = pixels;

  job.Step();
  TEST_ASSERT_FALSE(job.TryCopy(0, pixels.data()));
  TEST_ASSERT_EQUAL_MEMORY(expected.data(), pixels.data(), np::kArtworkRgb565Bytes);
  for (size_t step = 1; step < np::kArtworkHeight / 2; ++step) {
    job.Step();
    TEST_ASSERT_FALSE(job.TryCopy(0, pixels.data()));
    TEST_ASSERT_EQUAL_MEMORY(expected.data(), pixels.data(), np::kArtworkRgb565Bytes);
  }
  job.Step();
  TEST_ASSERT_TRUE(np::GenerateArtworkPlaceholder(0, expected.data(), expected.size()));
  TEST_ASSERT_TRUE(job.TryCopy(0, pixels.data()));
  TEST_ASSERT_EQUAL_MEMORY(expected.data(), pixels.data(), np::kArtworkRgb565Bytes);

  job.Step();
  pixels.fill(0xffff);
  TEST_ASSERT_TRUE(job.TryCopy(0, pixels.data()));
  TEST_ASSERT_EQUAL_MEMORY(expected.data(), pixels.data(), np::kArtworkRgb565Bytes);
}

static void test_now_playing_placeholder_job_supersedes_only_when_idle() {
  constexpr uint64_t kFirst = 0x123456789abcdef0ull;
  constexpr uint64_t kNext = 0x123456789abcdef1ull;
  np::PlaceholderJob job;
  std::array<uint16_t, np::kArtworkPixelCount> pixels{}, expected;

  TEST_ASSERT_FALSE(job.TryCopy(kFirst, pixels.data()));
  job.Step();
  TEST_ASSERT_FALSE(job.TryCopy(kNext, pixels.data()));
  for (size_t step = 1; step < np::kArtworkHeight / 2; ++step)
    job.Step();
  TEST_ASSERT_TRUE(np::GenerateArtworkPlaceholder(kFirst, expected.data(), expected.size()));
  TEST_ASSERT_TRUE(job.TryCopy(kFirst, pixels.data()));
  TEST_ASSERT_EQUAL_MEMORY(expected.data(), pixels.data(), np::kArtworkRgb565Bytes);

  TEST_ASSERT_FALSE(job.TryCopy(kNext, pixels.data()));
  TEST_ASSERT_FALSE(job.TryCopy(kFirst, pixels.data()));
  TEST_ASSERT_EQUAL_MEMORY(expected.data(), pixels.data(), np::kArtworkRgb565Bytes);
  for (size_t step = 0; step < np::kArtworkHeight / 2; ++step)
    job.Step();
  TEST_ASSERT_TRUE(np::GenerateArtworkPlaceholder(kNext, expected.data(), expected.size()));
  TEST_ASSERT_TRUE(job.TryCopy(kNext, pixels.data()));
  TEST_ASSERT_EQUAL_MEMORY(expected.data(), pixels.data(), np::kArtworkRgb565Bytes);
}

static void assert_shadow_angles(const clock::ShadowClockModel &model,
                                 float hour, float minute, float second) {
  const auto angles = model.Angles();
  TEST_ASSERT_FLOAT_WITHIN(0.0001f, hour, angles.hour);
  TEST_ASSERT_FLOAT_WITHIN(0.0001f, minute, angles.minute);
  TEST_ASSERT_FLOAT_WITHIN(0.0001f, second, angles.second);
  TEST_ASSERT_TRUE(angles.hour >= 0.0f && angles.hour < 360.0f);
  TEST_ASSERT_TRUE(angles.minute >= 0.0f && angles.minute < 360.0f);
  TEST_ASSERT_TRUE(angles.second >= 0.0f && angles.second < 360.0f);
}

static void assert_shadow_levels(const clock::ShadowClockModel &model,
                                 float hour, float minute, float second) {
  const auto levels = model.Levels();
  TEST_ASSERT_FLOAT_WITHIN(0.00001f, hour, levels.hour);
  TEST_ASSERT_FLOAT_WITHIN(0.00001f, minute, levels.minute);
  TEST_ASSERT_FLOAT_WITHIN(0.00001f, second, levels.second);
  TEST_ASSERT_EQUAL_FLOAT(std::max(hour, std::max(minute, second)), model.Level());
}

static void test_shadow_direct_update_and_fractional_hands() {
  clock::ShadowClockModel model;
  TEST_ASSERT_FALSE(model.HasTime());
  TEST_ASSERT_EQUAL_FLOAT(0.0f, model.Level());
  assert_shadow_angles(model, 0.0f, 0.0f, 0.0f);
  model.Update(10, 9, 30, 100);
  TEST_ASSERT_TRUE(model.HasTime());
  assert_shadow_levels(model, 1.0f, 1.0f, 1.0f);
  assert_shadow_angles(model, 304.75f, 57.0f, 180.0f);
  model.Update(10, 9, 30, 350);
  assert_shadow_angles(model, 304.752083f, 57.025f, 181.5f);
  model.Update(10, 9, 30, 850);
  assert_shadow_angles(model, 304.75625f, 57.075f, 184.5f);
  // Every part of the hour fraction includes seconds, not just minutes.
  model.Update(1, 30, 30, 900);
  assert_shadow_angles(model, 45.25f, 183.0f, 180.0f);
  model.Update(1, 30, 30, 1400);
  assert_shadow_angles(model, 45.254167f, 183.05f, 183.0f);
}

static void test_shadow_repeated_timestamp_and_delayed_ticks_freeze() {
  clock::ShadowClockModel model;
  model.Update(10, 9, 30, 100);
  model.Update(10, 9, 30, 100);
  assert_shadow_angles(model, 304.75f, 57.0f, 180.0f);
  model.Update(10, 9, 30, 1100);
  assert_shadow_angles(model, 304.758333f, 57.1f, 186.0f);
  model.Update(10, 9, 30, 5000);
  assert_shadow_angles(model, 304.758333f, 57.1f, 186.0f);
  model.Update(10, 9, 35, 6000);
  assert_shadow_angles(model, 304.791667f, 57.5f, 210.0f);
  model.Update(10, 9, 35, 6250);
  assert_shadow_angles(model, 304.79375f, 57.525f, 211.5f);
}

static void test_shadow_rollovers_are_normalized_and_continuous() {
  for (const int hour : {11, 23}) {
    clock::ShadowClockModel model;
    model.Update(hour, 59, 59, 0);
    assert_shadow_angles(model, 359.991667f, 359.9f, 354.0f);
    model.Update(hour, 59, 59, 500);
    assert_shadow_angles(model, 359.995833f, 359.95f, 357.0f);
    const auto before = model.Angles();
    model.Update(hour, 59, 59, 1000);
    assert_shadow_angles(model, 0.0f, 0.0f, 0.0f);
    model.Update((hour + 1) % 24, 0, 0, 1000);
    assert_shadow_angles(model, 0.0f, 0.0f, 0.0f);
    // Compare forward distance around the dial, not signed wrapped angles.
    TEST_ASSERT_FLOAT_WITHIN(0.0001f, 3.0f,
                            model.Angles().second + 360.0f - before.second);
    model.Update((hour + 1) % 24, 0, 0, 1250);
    assert_shadow_angles(model, 0.002083f, 0.025f, 1.5f);
  }
}

static void test_shadow_clock_corrections_reset_full_timestamp_anchor() {
  clock::ShadowClockModel model;
  model.Update(10, 9, 30, 100);
  model.Update(10, 9, 30, 600);
  model.Update(11, 9, 30, 700);
  assert_shadow_angles(model, 334.75f, 57.0f, 180.0f);
  model.Update(11, 8, 30, 800);
  assert_shadow_angles(model, 334.25f, 51.0f, 180.0f);
  model.Update(11, 8, 29, 900);
  assert_shadow_angles(model, 334.241667f, 50.9f, 174.0f);
  model.Update(11, 8, 29, 1150);
  assert_shadow_angles(model, 334.24375f, 50.925f, 175.5f);
}

static void test_shadow_independent_ignition_time_live() {
  clock::ShadowClockModel model;
  model.StartLoad(100);
  TEST_ASSERT_FALSE(model.HasTime());
  assert_shadow_levels(model, 0.0f, 0.0f, 0.0f);
  model.Update(10, 9, 30, 100);
  assert_shadow_angles(model, 304.75f, 57.0f, 180.0f);
  assert_shadow_levels(model, 0.0f, 0.0f, 0.0f);
  model.Update(10, 9, 30, 380);
  TEST_ASSERT_EQUAL_FLOAT(0.78f, model.Levels().hour);
  TEST_ASSERT_TRUE(model.Levels().minute < model.Levels().hour);
  model.Update(10, 9, 31, 440);
  TEST_ASSERT_EQUAL_FLOAT(0.10f, model.Levels().hour);
  assert_shadow_angles(model, 304.758333f, 57.1f, 186.0f);
  model.Update(10, 9, 31, 665);
  TEST_ASSERT_EQUAL_FLOAT(0.0f, model.Levels().second);
  assert_shadow_angles(model, 304.760208f, 57.1225f, 187.35f);
  model.Update(10, 9, 31, 1450);
  assert_shadow_levels(model, 1.0f, 1.0f, 0.5f);
  model.Update(10, 9, 31, 1600);
  assert_shadow_levels(model, 1.0f, 1.0f, 1.0f);
  model.Update(10, 9, 32, 4000);
  assert_shadow_levels(model, 1.0f, 1.0f, 1.0f);
}

static void test_shadow_entry_delay_clear_and_reentry() {
  clock::ShadowClockModel model;
  model.StartLoad(100);
  model.Update(10, 9, 30, 380);
  TEST_ASSERT_EQUAL_FLOAT(0.78f, model.Levels().hour);
  TEST_ASSERT_EQUAL_FLOAT(0.0f, model.Levels().second);
  // Entry delay advances ignition, but the first observation anchors the hands.
  assert_shadow_angles(model, 304.75f, 57.0f, 180.0f);
  model.Clear();
  TEST_ASSERT_FALSE(model.HasTime());
  assert_shadow_levels(model, 0.0f, 0.0f, 0.0f);
  assert_shadow_angles(model, 0.0f, 0.0f, 0.0f);
  model.Update(10, 9, 30, 600);
  assert_shadow_levels(model, 1.0f, 1.0f, 1.0f);
  assert_shadow_angles(model, 304.75f, 57.0f, 180.0f);
  model.StartLoad(1000);
  TEST_ASSERT_FALSE(model.HasTime());
  assert_shadow_angles(model, 0.0f, 0.0f, 0.0f);
  model.Update(10, 9, 30, 1000);
  assert_shadow_levels(model, 0.0f, 0.0f, 0.0f);
  model.Update(10, 9, 30, 1350);
  TEST_ASSERT_EQUAL_FLOAT(0.74f, model.Levels().minute);
  TEST_ASSERT_EQUAL_FLOAT(0.0f, model.Levels().second);
  model.StartLoad(2000);
  TEST_ASSERT_FALSE(model.HasTime());
  assert_shadow_levels(model, 0.0f, 0.0f, 0.0f);
  assert_shadow_angles(model, 0.0f, 0.0f, 0.0f);
  model.Update(10, 9, 30, 5000);
  assert_shadow_levels(model, 1.0f, 1.0f, 1.0f);
  assert_shadow_angles(model, 304.75f, 57.0f, 180.0f);
}

static void test_shadow_invalid_fields_clear_and_recover() {
  const int invalid[][3] = {
      {-1, 0, 0}, {24, 0, 0}, {0, -1, 0},
      {0, 60, 0}, {0, 0, -1}, {0, 0, 60}};
  for (const auto &fields : invalid) {
    clock::ShadowClockModel model;
    model.StartLoad(0);
    model.Update(10, 9, 30, 450);
    model.Update(fields[0], fields[1], fields[2], 500);
    TEST_ASSERT_FALSE(model.HasTime());
    assert_shadow_levels(model, 0.0f, 0.0f, 0.0f);
    assert_shadow_angles(model, 0.0f, 0.0f, 0.0f);
    model.Update(10, 9, 30, 600);
    TEST_ASSERT_TRUE(model.HasTime());
    assert_shadow_levels(model, 1.0f, 1.0f, 1.0f);
    assert_shadow_angles(model, 304.75f, 57.0f, 180.0f);
  }
}

static void test_shadow_ignition_keyframes() {
  const uint32_t hour_ms[] = {0, 120, 230, 280, 340, 500, 650, 700,
                              840, 930, 1050, 1500};
  const float hour_level[] = {0, .06f, .12f, .78f, .10f, .90f, .94f, .20f,
                              1, .70f, 1, 1};
  const uint32_t minute_ms[] = {0, 170, 280, 350, 420, 600, 740, 810,
                                950, 1030, 1150, 1500};
  const float minute_level[] = {0, .04f, .10f, .74f, .12f, .94f, .96f, .26f,
                                1, .78f, 1, 1};
  clock::ShadowClockModel model;
  model.StartLoad(0);
  TEST_ASSERT_EQUAL_UINT32(1500, clock::ShadowClockModel::kLoadMs);
  for (unsigned i = 0; i < 12; ++i) {
    model.Update(10, 9, 30, hour_ms[i]);
    TEST_ASSERT_FLOAT_WITHIN(0.00001f, hour_level[i], model.Levels().hour);
  }
  model.StartLoad(0);
  for (unsigned i = 0; i < 12; ++i) {
    model.Update(10, 9, 30, minute_ms[i]);
    TEST_ASSERT_FLOAT_WITHIN(0.00001f, minute_level[i], model.Levels().minute);
  }
}

static void test_shadow_ignition_sweep() {
  clock::ShadowClockModel model, wrapped;
  const uint32_t start = UINT32_MAX - 300;
  model.StartLoad(0);
  wrapped.StartLoad(start);
  clock::ShadowHandLevels previous{};
  int directions[2] = {0, 0};
  unsigned peaks[2] = {0, 0}, dips[2] = {0, 0};
  uint32_t last_dip[2] = {0, 0}, last_interval[2] = {UINT32_MAX, UINT32_MAX};
  float last_dip_level[2] = {0.0f, 0.0f};
  const uint32_t expected_dips[2][3] = {
      {340, 700, 930}, {420, 810, 1030}};
  unsigned differences = 0;
  for (uint32_t ms = 0; ms <= clock::ShadowClockModel::kLoadMs; ++ms) {
    model.Update(10, 9, 30, ms);
    wrapped.Update(10, 9, 30, start + ms);
    const auto levels = model.Levels();
    assert_shadow_levels(wrapped, levels.hour, levels.minute, levels.second);
    const auto angles = model.Angles();
    assert_shadow_angles(wrapped, angles.hour, angles.minute, angles.second);
    const float values[] = {levels.hour, levels.minute, levels.second};
    const float before[] = {previous.hour, previous.minute, previous.second};
    for (unsigned i = 0; i < 3; ++i) {
      TEST_ASSERT_TRUE(std::isfinite(values[i]));
      TEST_ASSERT_TRUE(values[i] >= 0.0f && values[i] <= 1.0f);
      TEST_ASSERT_TRUE(std::fabs(values[i] - before[i]) < 0.025f);
      if (i < 2 && ms > 0) {
        TEST_ASSERT_TRUE(values[i] > 0.0f);
        const int direction = (values[i] > before[i]) - (values[i] < before[i]);
        if (direction != 0) {
          if (directions[i] > 0 && direction < 0) ++peaks[i];
          if (directions[i] < 0 && direction > 0) {
            TEST_ASSERT_TRUE(dips[i] < 3);
            const uint32_t dip_ms = ms - 1;
            TEST_ASSERT_EQUAL_UINT32(expected_dips[i][dips[i]], dip_ms);
            if (dips[i] > 0) {
              const uint32_t interval = dip_ms - last_dip[i];
              TEST_ASSERT_TRUE(interval < last_interval[i]);
              TEST_ASSERT_TRUE(before[i] > last_dip_level[i]);
              last_interval[i] = interval;
            }
            if (dips[i] == 2) TEST_ASSERT_TRUE(before[i] >= 0.70f);
            last_dip[i] = dip_ms;
            last_dip_level[i] = before[i];
            ++dips[i];
          }
          directions[i] = direction;
        }
      }
    }
    if (levels.hour != levels.minute) ++differences;
    TEST_ASSERT_EQUAL_FLOAT(std::max(levels.hour, std::max(levels.minute, levels.second)),
                            model.Level());
    TEST_ASSERT_TRUE(levels.second >= previous.second);
    if (ms <= clock::ShadowClockModel::kLoadMs - 300) {
      TEST_ASSERT_EQUAL_FLOAT(0.0f, levels.second);
    } else {
      const float t = static_cast<float>(ms - (clock::ShadowClockModel::kLoadMs - 300)) / 300.0f;
      TEST_ASSERT_FLOAT_WITHIN(0.00001f, t * t * (3.0f - 2.0f * t), levels.second);
    }
    previous = levels;
  }
  for (unsigned i = 0; i < 2; ++i) {
    TEST_ASSERT_EQUAL_UINT(3, peaks[i]);
    TEST_ASSERT_EQUAL_UINT(3, dips[i]);
  }
  TEST_ASSERT_TRUE(differences > 1000);
  assert_shadow_levels(model, 1.0f, 1.0f, 1.0f);
  model.Update(10, 9, 31, clock::ShadowClockModel::kLoadMs + 1);
  assert_shadow_levels(model, 1.0f, 1.0f, 1.0f);
  model.Update(10, 9, 32, 5000);
  assert_shadow_levels(model, 1.0f, 1.0f, 1.0f);
}

static void test_shadow_timers_survive_millis_wraparound() {
  clock::ShadowClockModel model;
  const uint32_t start = UINT32_MAX - 300;
  model.StartLoad(start);
  model.Update(10, 9, 30, start);
  model.Update(10, 9, 30, start + 500);
  TEST_ASSERT_EQUAL_FLOAT(0.90f, model.Levels().hour);
  TEST_ASSERT_EQUAL_FLOAT(0.0f, model.Levels().second);
  assert_shadow_angles(model, 304.754167f, 57.05f, 183.0f);
  model.Update(10, 9, 30, start + 810);
  TEST_ASSERT_EQUAL_FLOAT(0.26f, model.Levels().minute);
  TEST_ASSERT_EQUAL_FLOAT(0.0f, model.Levels().second);
  assert_shadow_angles(model, 304.75675f, 57.081f, 184.86f);
  model.Update(10, 9, 30, start + 5000);
  assert_shadow_angles(model, 304.758333f, 57.1f, 186.0f);
  model.Update(10, 9, 31, start + 5100);
  assert_shadow_angles(model, 304.758333f, 57.1f, 186.0f);
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_shadow_direct_update_and_fractional_hands);
  RUN_TEST(test_shadow_repeated_timestamp_and_delayed_ticks_freeze);
  RUN_TEST(test_shadow_rollovers_are_normalized_and_continuous);
  RUN_TEST(test_shadow_clock_corrections_reset_full_timestamp_anchor);
  RUN_TEST(test_shadow_independent_ignition_time_live);
  RUN_TEST(test_shadow_ignition_sweep);
  RUN_TEST(test_shadow_ignition_keyframes);
  RUN_TEST(test_shadow_entry_delay_clear_and_reentry);
  RUN_TEST(test_shadow_invalid_fields_clear_and_recover);
  RUN_TEST(test_shadow_timers_survive_millis_wraparound);
  RUN_TEST(test_analog_hands_point_at_the_time);
  RUN_TEST(test_analog_hands_wrap_out_of_range_fields);
  RUN_TEST(test_analog_second_hand_ticks_not_sweeps);
  RUN_TEST(test_analog_second_hand_rebounds_onto_its_step);
  RUN_TEST(test_analog_second_hand_rebounds_below_zero_at_the_minute);
  RUN_TEST(test_analog_wind_starts_every_hand_at_twelve);
  RUN_TEST(test_analog_wind_keeps_the_hands_geared);
  RUN_TEST(test_analog_wind_runs_every_hand_at_once);
  RUN_TEST(test_analog_wind_ticks_the_second_hand_once_it_lands);
  RUN_TEST(test_analog_wind_lets_the_second_hand_land_after_the_geared_hands);
  RUN_TEST(test_analog_wind_lands_the_second_hand_on_a_live_second);
  RUN_TEST(test_analog_wind_runs_forward_onto_the_time);
  RUN_TEST(test_analog_wind_decelerates_onto_the_time);
  RUN_TEST(test_analog_wind_is_shorter_for_a_nearer_time);
  RUN_TEST(test_analog_wind_ignores_time_moving_on_midway);
  RUN_TEST(test_analog_wind_survives_millis_wraparound);
  RUN_TEST(test_analog_parks_every_hand_at_twelve);
  RUN_TEST(test_analog_parked_hands_step_on_the_next_time);
  RUN_TEST(test_analog_second_hand_survives_millis_wraparound);
  RUN_TEST(test_digital_digits_split_24_hour_time);
  RUN_TEST(test_digital_digits_reject_out_of_range_fields);
  RUN_TEST(test_digital_segment_masks_match_decimal_digits);
  RUN_TEST(test_digital_direct_update_is_settled);
  RUN_TEST(test_digital_entry_fades_all_glyphs_together);
  RUN_TEST(test_digital_entry_uses_supplied_start_time);
  RUN_TEST(test_digital_digit_crossfades_are_simultaneous);
  RUN_TEST(test_digital_digit_retarget_samples_current_mix);
  RUN_TEST(test_digital_intro_completes_one_clockwise_lap);
  RUN_TEST(test_digital_live_seconds_move_clockwise_across_wrap);
  RUN_TEST(test_digital_handoff_is_continuous_with_live_seconds);
  RUN_TEST(test_digital_delayed_ticks_and_seconds_retarget);
  RUN_TEST(test_digital_track_has_full_lap_fade_and_rounded_head);
  RUN_TEST(test_digital_full_lap_fade_is_continuous_at_the_head);
  RUN_TEST(test_digital_clear_invalid_getters_and_reentry);
  RUN_TEST(test_digital_survives_millis_wraparound);
  RUN_TEST(test_binary_digits_split_the_time_per_column);
  RUN_TEST(test_binary_digits_wrap_out_of_range_fields);
  RUN_TEST(test_binary_rows_read_eight_to_one);
  RUN_TEST(test_binary_settles_on_the_bits_of_each_digit);
  RUN_TEST(test_binary_dot_pops_past_its_rest_level_and_settles);
  RUN_TEST(test_binary_dot_fades_out_rather_than_snapping);
  RUN_TEST(test_binary_carry_travels_right_to_left);
  RUN_TEST(test_binary_carry_leaves_unchanged_higher_columns_alone);
  RUN_TEST(test_binary_load_sweeps_the_columns_left_to_right);
  RUN_TEST(test_binary_cleared_dots_light_on_the_next_time);
  RUN_TEST(test_binary_survives_millis_wraparound);
  RUN_TEST(test_flap_digits_split_hour_and_minute);
  RUN_TEST(test_flap_digits_reject_out_of_range);
  RUN_TEST(test_split_flap_starts_from_zero);
  RUN_TEST(test_split_flap_settles_on_target);
  RUN_TEST(test_split_flap_riffles_through_intermediate_digits);
  RUN_TEST(test_split_flap_retargets_an_active_run);
  RUN_TEST(test_split_flap_retarget_to_shown_finishes_a_revolution);
  RUN_TEST(test_split_flap_cancels_a_pending_run_to_the_shown_digit);
  RUN_TEST(test_split_flap_wraps_nine_to_zero);
  RUN_TEST(test_split_flap_staggers_columns_that_start_together);
  RUN_TEST(test_split_flap_phase_advances_within_a_flap);
  RUN_TEST(test_split_flap_survives_millis_wraparound);
  RUN_TEST(test_split_flap_ignores_invalid_digits);
  RUN_TEST(test_split_flap_idles_even_while_the_clock_keeps_ticking);
  RUN_TEST(test_split_flap_ramp_shortens_flaps_toward_the_cap);
  RUN_TEST(test_split_flap_spin_runs_a_full_revolution_per_column);
  RUN_TEST(test_split_flap_idles_all_columns_when_quiet);
  RUN_TEST(test_low_tone_hits_low_band);
  RUN_TEST(test_high_tone_hits_high_band);
  RUN_TEST(test_low_and_high_differ);
  RUN_TEST(test_magnitude_tracks_amplitude);
  RUN_TEST(test_silence_is_zero);
  RUN_TEST(test_dc_offset_removed);
  RUN_TEST(test_no_dead_bands);
  RUN_TEST(test_band_mapping_monotonic);
  RUN_TEST(test_processor_windows_and_polls);
  RUN_TEST(test_processor_borrowed_capture_and_unavailable);
  RUN_TEST(test_processor_averages_windows_between_polls);
  RUN_TEST(test_processor_delayed_reader_keeps_windows_immutable);
  RUN_TEST(test_processor_accepts_misaligned_sample_bytes);
  RUN_TEST(test_processor_noise_gate);
  RUN_TEST(test_processor_transient_does_not_move_scale);
  RUN_TEST(test_open_meteo_url_includes_complete_forecast_query);
  RUN_TEST(test_open_meteo_url_handles_widest_coordinates);
  RUN_TEST(test_refresh_policy_requests_initially);
  RUN_TEST(test_refresh_policy_keeps_success_fresh_until_stale);
  RUN_TEST(test_refresh_policy_refreshes_when_success_becomes_stale);
  RUN_TEST(test_refresh_policy_preserves_same_location_data_after_failure);
  RUN_TEST(test_refresh_policy_retries_failure_after_backoff);
  RUN_TEST(test_refresh_policy_forced_invalidation_hides_old_data);
  RUN_TEST(test_refresh_policy_rejects_old_inflight_completion);
  RUN_TEST(test_refresh_policy_handles_millis_wraparound);
  RUN_TEST(test_wmo_clear_maps_without_time_of_day);
  RUN_TEST(test_wmo_maps_each_group);
  RUN_TEST(test_wmo_unknown_code_falls_back);
  RUN_TEST(test_weather_effect_maps_every_condition);
  RUN_TEST(test_weather_transition_first_condition_is_settled);
  RUN_TEST(test_weather_transition_blends_and_settles);
  RUN_TEST(test_weather_transition_defers_retarget_without_jump);
  RUN_TEST(test_weather_transition_uses_latest_deferred_condition);
  RUN_TEST(test_weather_transition_duration_scales_with_changed_traits);
  RUN_TEST(test_weather_mix_moves_graded_traits_continuously);
  RUN_TEST(test_weather_mix_hands_over_precipitation_by_field);
  RUN_TEST(test_weather_animation_clock_resume_rebases_without_catch_up);
  RUN_TEST(test_weather_animation_clock_survives_millis_wraparound);
  RUN_TEST(test_weather_animation_phase_and_hash_are_deterministic);
  RUN_TEST(test_fog_density_is_bounded_smooth_and_horizontally_seamless);
  RUN_TEST(test_lightning_schedule_is_irregular_bounded_and_deterministic);
  RUN_TEST(test_lightning_is_gated_by_storm_trait_and_survives_millis_wrap);
  RUN_TEST(test_weather_particle_kinematics_cover_precipitation_intensity);
  RUN_TEST(test_display_degrees_rounds_to_nearest_without_signed_zero);
  RUN_TEST(test_select_now_matches_current_hour);
  RUN_TEST(test_select_now_flags_the_observation_hour);
  RUN_TEST(test_select_now_wraps_past_midnight);
  RUN_TEST(test_select_now_does_not_invent_coverage_without_clock);
  RUN_TEST(test_select_now_explicit_observation_without_hourly_rows);
  RUN_TEST(test_select_now_explicit_observation_with_future_only_forecast);
  RUN_TEST(test_select_now_explicit_observation_yields_to_covering_forecast);
  RUN_TEST(test_select_now_hour_absent_from_series);
  RUN_TEST(test_select_now_truncates_at_series_end);
  RUN_TEST(test_select_now_rejects_expired_coverage_even_at_matching_hour);
  RUN_TEST(test_sky_invalid_inputs_are_rejected);
  RUN_TEST(test_sky_moon_position_matches_jpl_reference);
  RUN_TEST(test_sky_moon_position_is_finite_and_bounded);
  RUN_TEST(test_sky_moon_horizon_location_and_arc_progression);
  RUN_TEST(test_sky_moon_phase_matches_known_lunations);
  RUN_TEST(test_sky_sun_window_matches_reference_times);
  RUN_TEST(test_sky_solar_day_selection_follows_longitude);
  RUN_TEST(test_sky_day_fraction_rises_from_sunrise_to_sunset);
  RUN_TEST(test_sky_dayness_ramps_across_twilight);
  RUN_TEST(test_sky_polar_day_and_night_have_no_arc);
  RUN_TEST(test_now_playing_playback_states_and_seconds);
  RUN_TEST(test_now_playing_progress_interpolation_and_wrap);
  RUN_TEST(test_now_playing_policy_generations_and_deadlines);
  RUN_TEST(test_now_playing_policy_distinguishes_unknown_and_absent_artwork);
  RUN_TEST(test_now_playing_artwork_completion_does_not_confirm_next_track);
  RUN_TEST(test_now_playing_policy_retains_unchanged_text_across_tracks);
  RUN_TEST(test_now_playing_policy_anchors_callbacks_before_publication);
  RUN_TEST(test_now_playing_artwork_publications_preserve_progress);
  RUN_TEST(test_now_playing_policy_reconnect_requires_fresh_root_state);
  RUN_TEST(test_now_playing_policy_fallback_inactive_transport_and_artwork);
  RUN_TEST(test_now_playing_policy_drops_attributes_after_nonactive_roots);
  RUN_TEST(test_now_playing_policy_offline_roots_keep_last_good_stale);
  RUN_TEST(test_now_playing_policy_reconnect_stages_all_attributes_before_root);
  RUN_TEST(test_now_playing_policy_fallback_identity_matches_published_fields);
  RUN_TEST(test_now_playing_policy_replays_position_and_state_in_order);
  RUN_TEST(test_now_playing_text_sanitize_and_bounds);
  RUN_TEST(test_now_playing_marquee_transition_and_layout);
  RUN_TEST(test_now_playing_placeholder_is_deterministic);
  RUN_TEST(test_now_playing_placeholder_job_copies_only_complete_artwork);
  RUN_TEST(test_now_playing_placeholder_job_supersedes_only_when_idle);
  RunDdpTests();
  RunNowPlayingPresentationTests();
  return UNITY_END();
}
