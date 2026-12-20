#include "render_test_display.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <functional>
#include <map>
#include <limits>
#include <numeric>
#include <optional>
#include <utility>
#include <cerrno>
#include <fcntl.h>
#include <unistd.h>

#include "dashboard/ddp_dashboard.h"
#include "dashboard/now_playing/now_playing_dashboard.h"
#include "dashboard/clock/shadow_face.h"
#include "dashboard/weather/weather_dashboard.h"
#include "dashboard/weather/weather_icon.h"
#include "dashboard/weather/weather_model.h"
#include "esphome/components/pixoo64_content/blend_canvas.h"
#include "esphome/core/wake.h"
#ifdef USE_JSON
#include "home_assistant_weather_parser.h"
#include "open_meteo_parser.h"
#include "weather_router.h"
#endif
#include "light_entity_sync_test.h"
#include "metadata_policy.h"
#include "png.h"
#include "pixoo_frame.h"
#include "pixoo_output.h"

#ifdef USE_PIXOO64_NOW_PLAYING
#include "now_playing_adapter_test.h"
#endif

namespace esphome::pixoo64_render_test {
namespace {

// Run the main-task slices between render ticks without advancing the fixture clock.
void FinishPlaceholder(pixoo64::dashboard::NowPlayingDashboard &dashboard) {
  for (size_t i = 0; i < pixoo::now_playing::kArtworkHeight / 2; ++i)
    dashboard.CaptureInputs();
}

std::vector<uint8_t> ReadFile(const std::string &path) {
  std::ifstream in(path, std::ios::binary);
  return std::vector<uint8_t>((std::istreambuf_iterator<char>(in)),
                              std::istreambuf_iterator<char>());
}

bool WriteFile(const std::string &path, const std::vector<uint8_t> &data) {
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  out.write(reinterpret_cast<const char *>(data.data()), data.size());
  return out.good();
}

bool CheckBlendSpans() {
  class Probe : public pixoo64::content::ContentController {
   public:
    auto &pixels() { return this->framebuffer_->payload(); }
  };
  Probe reference;
  Probe spans;
  reference.setup();
  spans.setup();
  float alphas[21] = {
      0.0f, 1.0f, 0.74f, 0.5f, std::nextafter(0.5f, 0.0f),
      std::nextafter(0.5f, 1.0f), std::nextafter(1.0f, 0.0f),
      // At under=255, unrestricted multiplication gives 163 instead of 164.
      0.356862754f, std::nextafter(0.0f, 1.0f)};
  for (int row = 0; row < 12; ++row) {
    const float t = static_cast<float>(row + 1) / 12;
    const float smooth = t * t * (3.0f - 2.0f * t);
    alphas[row + 9] = 0.74f * (1.0f - smooth);
  }
  const Color colors[] = {Color(0, 0, 0), Color(255, 127, 13),
                          Color(29, 233, 255)};
  struct Span { int x; int y; int length; };
  const Span ranges[] = {
      {0, 7, 64}, {-5, 7, 17}, {59, 7, 17}, {0, 7, 0}, {0, 7, -1},
      {-70, 7, 3}, {64, 7, 3}, {0, -1, 64}, {0, 64, 64},
      {std::numeric_limits<int>::max() - 1, 7, 4},
      {std::numeric_limits<int>::min(), 7, 2}, {8, 7, 21}};
  size_t cases = 0;
  size_t mismatches = 0;
  for (bool clipped : {false, true}) {
    if (clipped) {
      reference.start_clipping(10, 7, 40, 8);
      spans.start_clipping(10, 7, 40, 8);
    }
    for (float alpha : alphas) {
      for (Color color : colors) {
        for (int batch = 0; batch < 4; ++batch) {
          for (const Span &span : ranges) {
            reference.fill(Color(31, 61, 91));
            spans.fill(Color(31, 61, 91));
            for (int x = 0; x < 64; ++x) {
              const int v = x + batch * 64;
              const Color under(v, 255 - v, (v + 97) % 256);
              reference.draw_pixel_at(x, 7, under);
              spans.draw_pixel_at(x, 7, under);
            }
            const int64_t end = static_cast<int64_t>(span.x) + span.length;
            for (int64_t x = span.x;
                 x < end && x <= std::numeric_limits<int>::max(); ++x)
              reference.BlendPixel(static_cast<int>(x), span.y, color, alpha);
            spans.BlendSpan(span.x, span.y, span.length, color, alpha);
            ++cases;
            if (reference.pixels() != spans.pixels())
              ++mismatches;
          }
        }
      }
    }
    if (clipped) {
      reference.end_clipping();
      spans.end_clipping();
    }
  }
  std::printf("render test: %s blend spans (%zu cases, %zu mismatches)\n",
              mismatches == 0 ? "ok" : "FAILED", cases, mismatches);
  return mismatches == 0;
}

bool CheckGrayscaleSpans() {
  class ProbeController : public pixoo64::content::ContentController {
   public:
    const auto &pixels() const { return this->framebuffer_->payload(); }
  };
  class DefaultCanvas : public pixoo64::content::BlendCanvas {
   public:
    int calls{0};
    int origin{0};
    int row{0};
    const uint8_t *source{nullptr};
    bool correct{true};
    void BlendPixel(int x, int y, Color color, float alpha) override {
      const uint8_t value = source[calls];
      correct &= x == origin + calls && y == row && alpha == 1.0f &&
                 color.r == value && color.g == value && color.b == value &&
                 color.w == 0;
      ++calls;
    }
  };
  ProbeController reference;
  ProbeController spans;
  reference.setup();
  spans.setup();
  uint8_t source[256];
  size_t cases = 0;
  size_t mismatches = 0;
  const auto compare = [&]() {
    ++cases;
    if (reference.pixels() != spans.pixels())
      ++mismatches;
  };
  struct Span { int x, y, length; };
  const Span ranges[] = {
      {0, 7, 64}, {-5, 7, 64}, {59, 7, 64}, {8, 7, 21},
      {0, 7, 0}, {0, 7, -1}, {-70, 7, 3}, {64, 7, 3},
      {0, -1, 64}, {0, 64, 64},
      {std::numeric_limits<int>::max() - 1, 7, 4},
      {std::numeric_limits<int>::min(), 7, 2},
      {std::numeric_limits<int>::min(), 7, std::numeric_limits<int>::max()}};
  for (bool clipped : {false, true}) {
    if (clipped) {
      reference.start_clipping(10, 7, 40, 8);
      spans.start_clipping(10, 7, 40, 8);
    }
    for (int batch = 0; batch < 4; ++batch) {
      for (int i = 0; i < 256; ++i)
        source[i] = static_cast<uint8_t>(i + batch * 64);
      for (const auto &span : ranges) {
        reference.fill(Color(31, 61, 91));
        spans.fill(Color(31, 61, 91));
        const int64_t end = static_cast<int64_t>(span.x) + span.length;
        for (int x = 0; x < 64; ++x) {
          if (span.length > 0 && x >= span.x && x < end &&
              span.y >= 0 && span.y < 64) {
            const uint8_t value = source[static_cast<int64_t>(x) - span.x];
            reference.BlendPixel(x, span.y, Color(value, value, value), 1.0f);
          }
        }
        spans.WriteGrayscaleSpan(span.x, span.y, span.length, source);
        compare();
      }
      spans.WriteGrayscaleSpan(0, 7, 64, nullptr);
      compare();
    }
    reference.fill(Color(31, 61, 91));
    spans.fill(Color(31, 61, 91));
    reference.fill(Color(0, 0, 0));
    for (int y = 0; y < 64; ++y) {
      for (int x = 0; x < 64; ++x) {
        source[x] = static_cast<uint8_t>(y * 64 + x);
        if (source[x] != 0)
          reference.BlendPixel(x, y, Color(source[x], source[x], source[x]), 1.0f);
      }
      spans.WriteGrayscaleSpan(0, y, 64, source);
    }
    compare();
    if (clipped) {
      reference.end_clipping();
      spans.end_clipping();
    }
  }
  for (int i = 0; i < 256; ++i)
    source[i] = static_cast<uint8_t>(i);
  DefaultCanvas generic;
  generic.source = source;
  generic.origin = -5;
  generic.row = 11;
  generic.WriteGrayscaleSpan(-5, 11, 256, source);
  ++cases;
  mismatches += !generic.correct || generic.calls != 256;
  generic.calls = 0;
  generic.origin = std::numeric_limits<int>::max() - 1;
  generic.WriteGrayscaleSpan(generic.origin, 11, 4, source);
  ++cases;
  mismatches += !generic.correct || generic.calls != 2;
  generic.calls = 0;
  generic.WriteGrayscaleSpan(0, 0, 64, nullptr);
  generic.WriteGrayscaleSpan(0, 0, 0, source);
  generic.WriteGrayscaleSpan(0, 0, -1, source);
  ++cases;
  mismatches += generic.calls != 0;
  std::printf("render test: %s grayscale spans (%zu cases, %zu mismatches)\n",
              mismatches == 0 ? "ok" : "FAILED", cases, mismatches);
  return mismatches == 0;
}

// Probe only the foreground over black: the light field must not bridge gaps.
bool CheckShadowSecondContinuity() {
  constexpr float kRadians = 3.14159265358979323846f / 180.0f;
  std::vector<uint8_t> raw(pixoo::kFramePayloadBytes);
  std::vector<uint8_t> scaled(raw.size());
  std::vector<uint8_t> wire(pixoo::kFullFrameWireBytes);
  int along[pixoo::kPixelCount];
  pixoo::FrameOutput output;
  if (!output.ConfigureCapacity(raw.size())) {
    std::printf("render test: FAILED shadow second output capacity\n");
    return false;
  }

  for (int along = -4 * 256; along <= -128; along += 32) {
    for (int across = -256; across <= 256; across += 32) {
      if (pixoo64::clockface::detail::ShadowSecondCoverage(along, across) != 0) {
        std::printf("render test: FAILED shadow second luminous counterweight\n");
        return false;
      }
    }
  }

  auto connected = [](const std::vector<uint8_t> &rgb, int threshold,
                      float degrees, int brightness) {
    bool visited[pixoo::kPixelCount]{};
    int queue[pixoo::kPixelCount];
    int total = 0, first = -1;
    for (int p = 0; p < pixoo::kPixelCount; ++p) {
      if (rgb[p * 3] >= threshold) {
        ++total;
        first = p;
      }
    }
    int head = 0, tail = 0;
    if (first >= 0) {
      queue[tail++] = first;
      visited[first] = true;
    }
    while (head < tail) {
      const int p = queue[head++];
      const int x = p % 64, y = p / 64;
      const int neighbors[] = {x > 0 ? p - 1 : -1,
                               x < 63 ? p + 1 : -1,
                               y > 0 ? p - 64 : -1,
                               y < 63 ? p + 64 : -1};
      for (int next : neighbors) {
        if (next >= 0 && !visited[next] && rgb[next * 3] >= threshold) {
          visited[next] = true;
          queue[tail++] = next;
        }
      }
    }
    if (total == 0 || tail != total) {
      std::printf("render test: FAILED shadow second angle=%.2f brightness=%d%% "
                  "4-connectivity threshold=%d (reached %d/%d pixels)\n",
                  degrees, brightness, threshold, tail, total);
      return false;
    }
    return true;
  };

  for (int step = 0; step < 1440; ++step) {
    const float degrees = step * 0.25f;
    const int dx = static_cast<int>(std::lround(std::sin(degrees * kRadians) * 32768));
    const int dy = static_cast<int>(std::lround(-std::cos(degrees * kRadians) * 32768));
    for (int y = 0; y < 64; ++y) {
      int a = -63 * dx + (2 * y - 63) * dy;
      int s = 63 * dy + (2 * y - 63) * dx;
      for (int x = 0; x < 64; ++x) {
        const int p = y * 64 + x;
        // Match the shader's Q16-to-Q8 division, including truncation at zero.
        along[p] = a / 256;
        const int coverage = pixoo64::clockface::detail::ShadowSecondCoverage(
            along[p], s / 256);
        const uint8_t gray = static_cast<uint8_t>(
            (coverage * pixoo64::clockface::detail::kShadowSecondInk + 127) / 255);
        raw[p * 3] = raw[p * 3 + 1] = raw[p * 3 + 2] = gray;
        a += 2 * dx;
        s -= 2 * dy;
      }
    }
    if (!connected(raw, 32, degrees, 100))
      return false;
    for (int brightness : {20, 25}) {
      if (!output.Prepare(raw.data(), raw.size(), brightness / 100.0f, 0, 0,
                          scaled.data(), scaled.size(), true) ||
          pixoo::EncodeFullFrameTo(scaled.data(), scaled.size(), wire.data(),
                                   wire.size()) != wire.size() ||
          !std::equal(scaled.begin(), scaled.end(), wire.begin() + 4)) {
        std::printf("render test: FAILED shadow second angle=%.2f brightness=%d%% "
                    "RGB888 output/encoding\n", degrees, brightness);
        return false;
      }
      if (!connected(scaled, 8, degrees, brightness))
        return false;
      bool body_bins[28]{};
      for (int p = 0; p < pixoo::kPixelCount; ++p) {
        if (along[p] >= 0 && along[p] < 28 * 256 && scaled[p * 3] >= 8)
          body_bins[along[p] / 256] = true;
      }
      for (int bin = 0; bin < 28; ++bin) {
        if (!body_bins[bin]) {
          std::printf("render test: FAILED shadow second angle=%.2f brightness=%d%% "
                      "empty body bin=%d at threshold=8\n", degrees, brightness, bin);
          return false;
        }
      }
    }
  }
  std::printf("render test: ok shadow second foreground continuity "
              "(1440 angles, raw/20%%/25%%, 4-connected)\n");
  return true;
}

bool CheckWeatherSnapshot(font::Font *font) {
  class Source final : public pixoo::WeatherSource {
   public:
    void RequestRefresh() override {}
    bool HasData() const override { ++legacy_reads; return true; }
    pixoo::WeatherData Data() const override { ++legacy_reads; return {}; }
    pixoo::WeatherSnapshot ReadSnapshot() const override {
      ++snapshot_reads;
      pixoo::WeatherSnapshot snapshot{};
      snapshot.available = available;
      snapshot.notice = notice;
      snapshot.data.has_temperature = true;
      snapshot.data.temperature = temperature;
      return snapshot;
    }
    mutable unsigned snapshot_reads{0};
    mutable unsigned legacy_reads{0};
    bool available{true};
    pixoo::WeatherNotice notice{pixoo::WeatherNotice::kNone};
    float temperature{23};
  } source;
  pixoo64::weather::WeatherModel model;
  model.set_source(&source);
  std::optional<pixoo64::weather::WeatherViewModel> view;
  model.BuildView(view);
  bool valid = source.snapshot_reads == 1 && source.legacy_reads == 0 && view &&
               view->has_temperature && view->temperature == 23 &&
               view->coverage_label != nullptr &&
               std::strcmp(view->coverage_label, "NO CLOCK") == 0 &&
               !view->hours[0].valid && !view->sky.valid && view->time_text.empty();
  source.available = false;
  model.BuildView(view);
  valid &= source.snapshot_reads == 2 && source.legacy_reads == 0 && !view;
  std::printf("render test: %s coherent weather snapshot\n",
              valid ? "ok" : "FAILED");

  using namespace pixoo64::dashboard;
  using weather::WeatherViewModel;
  WeatherDashboard dashboard;
  class Face final : public weather::WeatherFace {
   public:
    Face(Source &source, WeatherDashboard &dashboard)
        : source(source), dashboard(dashboard) {}
    void Tick(const WeatherViewModel &view, uint32_t) override {
      ++ticks;
      tick_temperature = view.temperature;
      tick_time = view.time_text;
      // Publish new inputs after the animation has consumed this frame's view.
      source.temperature += 10;
      dashboard.set_fixed_time(1636258500 + ticks * 3600);
      if (ticks == 2)
        source.available = false;
    }
    void Render(display::Display &display, const WeatherViewModel &view,
                const weather::WeatherFonts &) const override {
      ++draws;
      coherent &= view.has_temperature && view.temperature == tick_temperature &&
                  !view.time_text.empty() && view.time_text == tick_time;
      display.fill(Color(45, 80, 110));
    }
    Source &source;
    WeatherDashboard &dashboard;
    std::string tick_time;
    float tick_temperature{0};
    unsigned ticks{0};
    mutable unsigned draws{0};
    mutable bool coherent{true};
  } face(source, dashboard);
  dashboard.set_source(&source);
  dashboard.set_fixed_time(1636258500);
  dashboard.set_font_small(font);
  dashboard.set_font_big(font);
  dashboard.set_face(&face);
  dashboard.set_id("weather");
  pixoo64::content::ContentController controller;
  controller.setup();
  controller.add_dashboard(&dashboard);
  controller.set_default_dashboard(dashboard.id());
  pixoo::FrameView frame;
  const auto render = [&](uint32_t now_ms) {
    const auto reads = source.snapshot_reads;
    return controller.RenderContent(now_ms, dashboard.id(), {}, nullptr, 0,
                                    true, false, true, false, &frame) &&
           frame.valid() && source.snapshot_reads == reads + 1;
  };
  bool frame_valid = render(0) && !dashboard.HasPresentation() &&
                     face.ticks == 0 && face.draws == 0;
  std::vector<uint8_t> loading;
  if (frame.valid())
    loading.assign(frame.data, frame.data + frame.size);
  frame_valid &= std::any_of(loading.begin(), loading.end(), [](uint8_t v) { return v != 0; });
  source.available = true;
  frame_valid &= render(50) && dashboard.HasPresentation() && face.ticks == 1 &&
                 face.draws == 1 && face.tick_temperature == 23 && face.coherent;
  const auto first_time = face.tick_time;
  frame_valid &= render(100) && dashboard.HasPresentation() && face.ticks == 2 &&
                 face.draws == 2 && face.tick_temperature == 33 && face.coherent &&
                 face.tick_time != first_time;
  // The invalidated snapshot cannot animate or draw on the next frame.
  frame_valid &= render(150) && !dashboard.HasPresentation() && face.ticks == 2 &&
                 face.draws == 2 && loading.size() == frame.size &&
                 std::equal(loading.begin(), loading.end(), frame.data);
  source.available = true;
  frame_valid &= render(200) && dashboard.HasPresentation() && face.ticks == 3 &&
                 face.draws == 3 && face.tick_temperature == 43 && face.coherent &&
                 source.legacy_reads == 0;
  // Clearing an entity must replace the visible weather, not keep animating
  // the old conditions or enter indefinite loading. Entry uses the same notice.
  source.available = false;
  source.notice = pixoo::WeatherNotice::kSetEntity;
  frame_valid &= render(250) && dashboard.HasPresentation() && face.ticks == 3 &&
                 face.draws == 3 && !std::equal(loading.begin(), loading.end(), frame.data) &&
                 std::any_of(frame.data, frame.data + frame.size, [](uint8_t v) { return v != 0; });
  std::vector<uint8_t> setup(frame.data, frame.data + frame.size);
  controller.HideBaseContent(251);
  frame_valid &= !dashboard.HasPresentation() && render(300) && dashboard.HasPresentation() &&
                 std::equal(setup.begin(), setup.end(), frame.data);
  source.notice = pixoo::WeatherNotice::kNone;
  frame_valid &= render(350) && !dashboard.HasPresentation();
  source.notice = pixoo::WeatherNotice::kNoEntityData;
  frame_valid &= render(400) && dashboard.HasPresentation() && face.draws == 3 &&
                 !std::equal(setup.begin(), setup.end(), frame.data);
  source.notice = pixoo::WeatherNotice::kNone;
  source.available = true;
  frame_valid &= render(450) && dashboard.HasPresentation() && face.draws == 4 && face.coherent;
  controller.HideBaseContent(451);
  frame_valid &= !dashboard.HasPresentation();
  std::printf("render test: %s weather frame view across source and clock changes\n",
              frame_valid ? "ok" : "FAILED");
  return valid && frame_valid;
}

#if defined(USE_JSON) && defined(USE_TIME_TIMEZONE)
bool CheckWeatherProviders() {
  namespace ha = pixoo64::adapters::ha_weather;
  class Provider final : public pixoo64::adapters::WeatherProvider {
   public:
    void SetActive(bool active) override { if (!active) snapshot = {}; }
    void RequestRefresh() override { ++requests; }
    pixoo::WeatherSnapshot ReadSnapshot() const override { return snapshot; }
    pixoo::WeatherSnapshot snapshot{};
    int requests{0};
  } meteo, assistant;
  select::Select provider;
  provider.traits.set_options({"Open-Meteo", "Home Assistant"});
  provider.publish_state("Open-Meteo");
  pixoo64::adapters::WeatherRouter router;
  router.set_provider(&provider);
  router.add_source(&meteo);
  router.add_source(&assistant);
  router.setup();
  router.RequestRefresh();
  meteo.snapshot.available = true;
  bool valid = router.HasData() && meteo.requests == 1 && assistant.requests == 0;
  provider.publish_state("Home Assistant");
  router.RequestRefresh();
  valid &= !router.HasData() && meteo.requests == 1 && assistant.requests == 1;
  valid &= ha::ValidEntity("weather.forecast_home") && !ha::ValidEntity("") &&
           !ha::ValidEntity("sensor.weather") &&
           !ha::ValidEntity("weather.") && !ha::ValidEntity("weather.foo,weather.bar");
  ha::Observation state;
  state.Set(ha::Field::State, "unavailable");
  valid &= !state.available;
  state.Set(ha::Field::State, "clear-night");
  state.Set(ha::Field::Temperature, "32");
  state.Set(ha::Field::Apparent, "None");
  state.Set(ha::Field::Humidity, "101");
  state.Set(ha::Field::Unit, "°F");
  state.Set(ha::Field::Features, "3");
  auto &data = assistant.snapshot.data;
  data.observed_epoch = 1636258500;
  data.observation_valid_until = 1636260300;
  state.Apply(data);
  assistant.snapshot.available = data.valid;
  pixoo64::weather::WeatherModel model;
  model.set_source(&router);
  model.set_fixed_time(data.observed_epoch);
  std::optional<pixoo64::weather::WeatherViewModel> view;
  model.BuildView(view);
  valid &= state.features == 3 && view && view->coverage_label == nullptr &&
           view->condition == pixoo::WeatherCondition::SUNNY && view->is_night &&
           view->has_temperature && view->temperature == 0 && !view->has_feels_like &&
           !view->has_humidity && !view->has_high && !view->hours[0].valid;
  const auto forecast = [&](bool hourly, const char *payload) {
    return json::parse_json(reinterpret_cast<const uint8_t *>(payload), std::strlen(payload),
                            [&](JsonObject root) {
      ha::ParseForecast(root, hourly, state.unit, data);
      return true;
    });
  };
  valid &= forecast(true, R"({"response":[[1636261200,50,"rainy",41,97],
                          [1636261200,99],[1636264800,null],[1636268400,68,"cloudy"]]})");
  valid &= forecast(false, R"({"response":[[1636257600,68,32,1636347600]]})");
  model.BuildView(view);
  valid &= data.hour_count == 2 && view && view->has_high && view->high == 20 &&
           view->has_low && view->low == 0 && view->hours[0].temperature == 10 &&
           view->hours[0].condition == pixoo::WeatherCondition::RAINY &&
           view->hours[1].temperature == 20 && !view->hours[2].valid;
  model.set_fixed_time(1636261200);
  model.BuildView(view);
  valid &= view && view->temperature == 10 && view->has_feels_like && view->feels_like == 5 &&
           view->has_humidity && view->humidity == 97;
  data.observation_valid_until = 1636347601;
  valid &= pixoo::SelectWeatherNow(data, 1636347599).day.has_high &&
           !pixoo::SelectWeatherNow(data, 1636347600).day.has_high;
  provider.publish_state("Open-Meteo");
  valid &= !router.HasData() && !assistant.HasData();
  std::printf("render test: %s weather provider switches and Home Assistant data\n",
              valid ? "ok" : "FAILED");
  return valid;
}

bool CheckWeatherTimestamps() {
  class Source final : public pixoo::WeatherSource {
   public:
    void RequestRefresh() override {}
    bool HasData() const override { return true; }
    pixoo::WeatherData Data() const override { return data; }
    pixoo::WeatherData data;
  } source;
  const auto parse = [](const char *payload, pixoo::WeatherData &data) {
    data = {};
    return json::parse_json(reinterpret_cast<const uint8_t *>(payload),
                            std::strlen(payload), [&data](JsonObject root) {
      return pixoo64::adapters::ParseOpenMeteoWeather(root, data);
    });
  };
  pixoo::WeatherData bad_data;
  bool valid = !parse(R"({"current":{"time":"2021-11-07T04:15","temperature_2m":99}})",
                      bad_data);
  // 04:00, 05:00 and 06:00 UTC are midnight, 01:00 EDT and 01:00 EST.
  constexpr time_t fall = 1636257600;
  valid &= parse(R"({"utc_offset_seconds":-14400,
    "current":{"time":1636258500,"temperature_2m":23},
    "hourly":{"time":[1636257600,1636261200,1636264800,1636268400,
                      "2021-11-07T03:00",null,1636279200,1636279200,1636282800],
      "temperature_2m":[10,11,12,13,14,15,16,17,null],
      "apparent_temperature":[9,10,null,12]},
    "daily":{"time":[1636257600,1636344000],"temperature_2m_max":[30,31]}})",
                 source.data);
  valid &= source.data.observed_epoch == fall + 900 && source.data.hour_count == 5 &&
           source.data.hours[4].epoch == 1636279200 && source.data.hours[4].temperature == 16;

  const auto saved_tz = time::get_global_tz();
  const time::ParsedTimezone eastern{
      18000, 14400,
      {7200, 0, time::DSTRuleType::MONTH_WEEK_DAY, 3, 2, 0},
      {7200, 0, time::DSTRuleType::MONTH_WEEK_DAY, 11, 1, 0},
  };
  time::set_global_tz(eastern);
  pixoo64::weather::WeatherModel model;
  model.set_source(&source);
  model.set_fixed_time(fall + 900);
  std::optional<pixoo64::weather::WeatherViewModel> view;
  model.BuildView(view);
  valid &= view && view->coverage_label == nullptr && view->temperature == 23 &&
           view->time_text == "00:15" && view->has_high && view->high == 30 &&
           view->hours[0].label == "1" && view->hours[0].temperature == 11 &&
           view->hours[1].label == "1" && view->hours[1].temperature == 12 &&
           view->hours[2].label == "2";
  model.set_fixed_time(fall + 7200 + 900);
  model.BuildView(view);
  valid &= view && view->time_text == "01:15" && view->temperature == 12 &&
           !view->has_feels_like && !view->has_humidity;

  // A panel timezone change only relabels the same selected row and columns.
  time::set_global_tz({-19800});
  model.CaptureTime();
  model.BuildView(view);
  valid &= view && view->time_text == "11:45" && view->temperature == 12 &&
           view->hours[0].label == "12:30" && view->hours[0].temperature == 13;

  // The repeated wall-clock hour on later days cannot select this snapshot.
  for (const int days : {1, 3}) {
    model.set_fixed_time(fall + 7200 + 900 + days * pixoo::kWeatherDaySeconds);
    model.BuildView(view);
    valid &= view && view->coverage_label != nullptr && std::strcmp(view->coverage_label, "STALE") == 0 &&
             view->temperature == 23 && !view->hours[0].valid && !view->has_high;
  }

  // 05:00 UTC is midnight in New York before spring-forward.
  constexpr time_t spring = 1615698000;
  const int64_t shift = spring - fall;
  source.data.observed_epoch += shift;
  for (int i = 0; i < source.data.hour_count; ++i)
    source.data.hours[i].epoch += shift;
  time::set_global_tz(eastern);
  model.set_fixed_time(spring + 900);
  model.BuildView(view);
  valid &= view && view->temperature == 23 && view->hours[0].label == "1" &&
           view->hours[1].label == "3" && view->hours[2].label == "4";
  // December follows local midnight in New York, even with stale weather.
  constexpr time_t december = 1638334800;  // 2021-12-01 05:00 UTC
  constexpr time_t january = 1641013200;   // 2022-01-01 05:00 UTC
  for (const time_t midnight : {december, january}) {
    model.set_fixed_time(midnight - 1);
    model.BuildView(view);
    valid &= view && view->local_month == (midnight == december ? 11 : 12);
    model.set_fixed_time(midnight);
    model.BuildView(view);
    valid &= view && view->local_month == (midnight == december ? 12 : 1);
  }
  time::set_global_tz(saved_tz);
  std::printf("render test: %s provider timestamps, timezone/DST and stale coverage\n",
              valid ? "ok" : "FAILED");
  return valid;
}
#endif

bool CheckInputCapture() {
  class CaptureDashboard final : public pixoo64::dashboard::Dashboard {
   public:
    void CaptureInputs() override { ++captures; }
    bool available() const override { return true; }
    void Render(display::Display &display) const override {
      display.fill(Color(0, 0, 0));
    }
    unsigned captures{0};
  } first, second, hidden;
  first.set_id("first");
  second.set_id("second");
  hidden.set_id("hidden");
  pixoo64::content::ContentController controller;
  controller.setup();
  controller.add_dashboard(&first);
  controller.add_dashboard(&second);
  controller.add_dashboard(&hidden);
  controller.set_default_dashboard("first");
  controller.CaptureInputs("second");
  bool valid = first.captures == 0 && second.captures == 1;
  pixoo::DashboardSelection selection;
  valid &= controller.ResolveDashboard("first", &selection);
  controller.loop();
  valid &= first.captures == 1 && second.captures == 1;
  pixoo::FrameView frame;
  valid &= controller.RenderContent(0, "first", {}, nullptr, 0, true,
                                    false, true, false, &frame) && frame.valid();
  valid &= controller.ResolveDashboard("second", &selection);
  controller.loop();
  valid &= first.captures == 2 && second.captures == 2;
  controller.HideBaseContent(1);
  controller.loop();
  valid &= first.captures == 2 && second.captures == 3;
  controller.CaptureInputs("missing");
  valid &= first.captures == 3 && second.captures == 3 && hidden.captures == 0;
  std::printf("render test: %s requested/visible input capture\n",
              valid ? "ok" : "FAILED");
  return valid;
}

}  // namespace

void RenderTestDisplay::setup() {
  this->set_timeout(100, [this]() {
    const bool update = std::getenv("PIXOO_UPDATE_SNAPSHOTS") != nullptr;
    int failures = CheckBlendSpans() ? 0 : 1;
    failures += CheckGrayscaleSpans() ? 0 : 1;
    failures += CheckInputCapture() ? 0 : 1;
    failures += CheckWeatherSnapshot(this->notification_font_) ? 0 : 1;
#if defined(USE_JSON) && defined(USE_TIME_TIMEZONE)
    failures += CheckWeatherProviders() ? 0 : 1;
    failures += CheckWeatherTimestamps() ? 0 : 1;
#endif
    std::map<std::string, std::vector<uint8_t>> now_playing_frames;
    auto check = [&](const std::string &id) {
      if (id.rfind("now_playing_", 0) == 0)
        now_playing_frames[id] = this->framebuffer_;
      const std::vector<uint8_t> png =
          EncodePng(this->framebuffer_.data(), 64, 64);
      const std::string path = this->output_dir_ + "/" + id + ".png";
      if (update) {
        if (!WriteFile(path, png)) {
          std::printf("render test: FAILED to write %s\n", path.c_str());
          ++failures;
        } else {
          std::printf("render test: wrote %s\n", path.c_str());
        }
        return;
      }
      if (ReadFile(path) != png) {
        std::printf("render test: MISMATCH %s\n", path.c_str());
        ++failures;
      } else {
        std::printf("render test: ok %s\n", path.c_str());
      }
    };

    if (this->animation_only_) {
      for (const AnimationFrame &frame : this->animation_frames_) {
        if (!this->run_animation_frame_(frame)) {
          std::printf("render test: FAILED to render %s at %ums\n",
                      frame.dashboard_id.c_str(), frame.now_ms);
          ++failures;
        } else if (!frame.snapshot_id.empty()) {
          check(frame.snapshot_id);
        }
      }
      std::exit(failures == 0 ? 0 : 1);
    }

    // Feed a strong, varied synthetic spectrum through the renderer sink, which
    // fans it out to every equalizer face. Two rising updates followed by a
    // falling update put the dashboard smoothing in a deterministic state while
    // exercising substantial bass, midrange, and treble displacement.
    if (this->equalizer_ != nullptr) {
      const float hi[pixoo::kBands] = {
          0.70f, 0.82f, 0.62f, 0.90f, 0.74f, 1.00f, 0.68f, 0.88f,
          0.76f, 0.94f, 0.66f, 0.84f, 0.58f, 0.78f, 0.50f, 0.70f,
      };
      float lo[pixoo::kBands];
      for (int b = 0; b < pixoo::kBands; b++)
        lo[b] = hi[b] * 0.35f;
      this->content_controller_->SetLevels(hi);
      this->content_controller_->SetLevels(hi);
      this->content_controller_->SetLevels(lo);
    }

    const auto &dashboard_ids = this->content_controller_->dashboard_ids();
    const bool has_cloud_motion_fixture =
        std::find(dashboard_ids.begin(), dashboard_ids.end(),
                  "weather_landscape_cloud_subpixel") != dashboard_ids.end() &&
        std::find(dashboard_ids.begin(), dashboard_ids.end(),
                  "weather_landscape_cloud_baseline") != dashboard_ids.end();

    // Compare partly cloudy frames to matching cloud-free frames so the sun's
    // pulse cannot satisfy the fractional-motion assertion. The cloud band
    // advances less than one whole pixel across both intervals.
    auto capture_cloud_scene = [&](uint32_t now_ms, const char *dashboard,
                                   std::vector<uint8_t> *frame) {
      if (!this->render_frame_(now_ms, dashboard, nullptr, 0, true))
        return false;
      *frame = this->framebuffer_;
      return true;
    };
    std::vector<uint8_t> cloud_start;
    std::vector<uint8_t> cloud_next;
    std::vector<uint8_t> cloud_prewrap;
    std::vector<uint8_t> cloud_wrap;
    std::vector<uint8_t> clear_start;
    std::vector<uint8_t> clear_next;
    std::vector<uint8_t> clear_prewrap;
    std::vector<uint8_t> clear_wrap;
    const bool cloud_frames_valid =
        !has_cloud_motion_fixture ||
        (capture_cloud_scene(0, "weather_landscape_cloud_subpixel",
                             &cloud_start) &&
         capture_cloud_scene(33, "weather_landscape_cloud_subpixel",
                             &cloud_next) &&
         capture_cloud_scene(32760, "weather_landscape_cloud_subpixel",
                             &cloud_prewrap) &&
         capture_cloud_scene(32776, "weather_landscape_cloud_subpixel",
                             &cloud_wrap) &&
         capture_cloud_scene(0, "weather_landscape_cloud_baseline",
                             &clear_start) &&
         capture_cloud_scene(33, "weather_landscape_cloud_baseline",
                             &clear_next) &&
         capture_cloud_scene(32760, "weather_landscape_cloud_baseline",
                             &clear_prewrap) &&
         capture_cloud_scene(32776, "weather_landscape_cloud_baseline",
                             &clear_wrap));
    bool subpixel_changed = false;
    int wrap_delta = 0;
    if (has_cloud_motion_fixture && cloud_frames_valid) {
      constexpr size_t kCloudBandStart = 4u * 64u * 3u;
      constexpr size_t kCloudBandEnd = 24u * 64u * 3u;
      for (size_t i = kCloudBandStart; i < kCloudBandEnd; i++) {
        const int start_residual =
            static_cast<int>(cloud_start[i]) - clear_start[i];
        const int next_residual =
            static_cast<int>(cloud_next[i]) - clear_next[i];
        subpixel_changed |= start_residual != next_residual;
        const int prewrap_residual =
            static_cast<int>(cloud_prewrap[i]) - clear_prewrap[i];
        const int wrap_residual =
            static_cast<int>(cloud_wrap[i]) - clear_wrap[i];
        wrap_delta =
            std::max(wrap_delta, std::abs(prewrap_residual - wrap_residual));
      }
    }
    if (has_cloud_motion_fixture &&
        (!cloud_frames_valid || !subpixel_changed || wrap_delta > 8)) {
      std::printf("render test: FAILED cloud subpixel motion\n");
      ++failures;
    }

    // The forecast hero icon animates inside a box the layout reserves for it,
    // between the clock above and the statistics below. A loop that reaches
    // outside that box draws over text, and a fixed-time snapshot only catches
    // that at the instant it was taken. The box is the icon's centre plus its
    // half-extent, as the forecast layout places it.
    constexpr int kHeroLeft = 14 - 10;
    constexpr int kHeroRight = 14 + 10;
    constexpr int kHeroTop = 18 - 10;
    constexpr int kHeroBottom = 18 + 10;
    // The icon is drawn on its own, over a blank frame, so what is lit is
    // exactly what it drew: no text is present to be mistaken for it, and an
    // overlap that is there at every instant is caught as readily as one that
    // appears part-way through a loop. The layout's own centre, size, and
    // fixed_time are irrelevant here; only the icon's reach is under test.
    {
      const pixoo::WeatherCondition conditions[] = {
          pixoo::WeatherCondition::SUNNY,
          pixoo::WeatherCondition::PARTLYCLOUDY,
          pixoo::WeatherCondition::CLOUDY,
          pixoo::WeatherCondition::FOG,
          pixoo::WeatherCondition::DRIZZLE,
          pixoo::WeatherCondition::FREEZING_DRIZZLE,
          pixoo::WeatherCondition::RAINY,
          pixoo::WeatherCondition::POURING,
          pixoo::WeatherCondition::FREEZING_RAIN,
          pixoo::WeatherCondition::SNOWY,
          pixoo::WeatherCondition::SNOW_GRAINS,
          pixoo::WeatherCondition::THUNDERSTORM,
          pixoo::WeatherCondition::HAIL_THUNDERSTORM,
          pixoo::WeatherCondition::UNKNOWN,
      };
      // The icon composites through the active blend canvas, so the probe
      // supplies its own and records every pixel either path touches.
      struct ProbeCanvas final : pixoo64::content::BlendCanvas {
        bool touched[pixoo::kHeight][pixoo::kWidth]{};
        void BlendPixel(int x, int y, Color, float alpha) override {
          if (alpha <= 0.0f || x < 0 || x >= pixoo::kWidth || y < 0 ||
              y >= pixoo::kHeight)
            return;
          this->touched[y][x] = true;
        }
      };
      for (pixoo::WeatherCondition condition : conditions) {
        for (int night = 0; night <= 1; night++) {
          bool escaped = false;
          for (uint32_t t = 0; t <= 7000 && !escaped; t += 97) {
            ProbeCanvas probe;
            pixoo64::content::PushActiveBlendCanvas(*this, probe);
            std::fill(this->framebuffer_.begin(), this->framebuffer_.end(), 0u);
            pixoo64::weather::IconAnimation anim{t, 1.0f};
            pixoo64::weather::DrawWeatherIconHero(*this, condition, night != 0,
                                                  14, 18, 10, anim);
            pixoo64::content::PopActiveBlendCanvas();
            for (int y = 0; y < pixoo::kHeight && !escaped; y++) {
              for (int x = 0; x < pixoo::kWidth; x++) {
                if (y >= kHeroTop && y <= kHeroBottom && x >= kHeroLeft &&
                    x <= kHeroRight)
                  continue;
                const size_t i =
                    (static_cast<size_t>(y) * pixoo::kWidth + x) * 3u;
                const bool drawn =
                    probe.touched[y][x] || this->framebuffer_[i] != 0u ||
                    this->framebuffer_[i + 1] != 0u ||
                    this->framebuffer_[i + 2] != 0u;
                if (!drawn)
                  continue;
                std::printf(
                    "render test: FAILED hero icon %d night=%d left its box "
                    "at %ums (%d,%d)\n",
                    static_cast<int>(condition), night, t, x, y);
                ++failures;
                escaped = true;
                break;
              }
            }
          }
        }
      }

      // A mini icon must sit on its own column: whole-pixel and
      // coverage-shaded parts address the grid differently, so a part placed
      // on the wrong one of the two lands half a pixel off the rest and the
      // icon leans. Weight is compared rather than a mirror image, because
      // several subjects are deliberately one-sided (a sun beside a cloud, a
      // bolt with a streak opposite it) while still having to balance.
      constexpr int kMiniCx = 31;
      constexpr int kMiniCy = 51;
      struct MiniCase {
        pixoo::WeatherCondition condition;
        bool night;
        // Columns the subject is intentionally offset by, in whole pixels.
        int allowed_lean;
      };
      const MiniCase mini_cases[] = {
          {pixoo::WeatherCondition::SUNNY, false, 0},
          {pixoo::WeatherCondition::SUNNY, true, 3},
          {pixoo::WeatherCondition::PARTLYCLOUDY, false, 4},
          {pixoo::WeatherCondition::PARTLYCLOUDY, true, 4},
          {pixoo::WeatherCondition::CLOUDY, false, 1},
          {pixoo::WeatherCondition::FOG, false, 0},
          {pixoo::WeatherCondition::DRIZZLE, false, 1},
          {pixoo::WeatherCondition::FREEZING_DRIZZLE, false, 1},
          {pixoo::WeatherCondition::RAINY, false, 1},
          {pixoo::WeatherCondition::POURING, false, 1},
          {pixoo::WeatherCondition::FREEZING_RAIN, false, 1},
          {pixoo::WeatherCondition::SNOWY, false, 0},
          {pixoo::WeatherCondition::SNOW_GRAINS, false, 1},
          {pixoo::WeatherCondition::THUNDERSTORM, false, 2},
          {pixoo::WeatherCondition::HAIL_THUNDERSTORM, false, 2},
          {pixoo::WeatherCondition::UNKNOWN, false, 1},
      };
      for (const MiniCase &mini : mini_cases) {
        std::fill(this->framebuffer_.begin(), this->framebuffer_.end(), 0u);
        pixoo64::weather::DrawWeatherIconMini(*this, mini.condition, mini.night,
                                              kMiniCx, kMiniCy, 4);
        // Centre of mass of the lit pixels, weighted by brightness.
        long weight = 0;
        long moment = 0;
        for (int y = kMiniCy - 8; y <= kMiniCy + 7; y++) {
          for (int x = kMiniCx - 9; x <= kMiniCx + 9; x++) {
            const size_t i = (static_cast<size_t>(y) * pixoo::kWidth + x) * 3u;
            const long lit = this->framebuffer_[i] + this->framebuffer_[i + 1] +
                             this->framebuffer_[i + 2];
            weight += lit;
            moment += lit * (x - kMiniCx);
          }
        }
        if (weight == 0)
          continue;
        // Tenths of a pixel, so a half-pixel lean is unambiguous.
        const long lean = (moment * 10) / weight;
        if (std::labs(lean) > mini.allowed_lean * 10L) {
          std::printf(
              "render test: FAILED mini icon %d night=%d leans %ld.%ld px off "
              "centre (allowed %d)\n",
              static_cast<int>(mini.condition), mini.night ? 1 : 0, lean / 10,
              std::labs(lean) % 10, mini.allowed_lean);
          ++failures;
        }
      }
    }

    {
      if (!CheckShadowSecondContinuity())
        ++failures;
    }

    {
      pixoo64::clockface::ShadowFace face;
      const pixoo64::clockface::ClockTime valid{10, 9, 30, true};
      const pixoo64::clockface::ClockTime invalid{};
      auto shadow_state = [&](const pixoo64::clockface::ClockTime &time,
                              uint32_t now_ms, int min_peak, int max_peak) {
        face.Tick(time, now_ms);
        face.Render(*this);
        const int peak = *std::max_element(this->framebuffer_.begin(),
                                           this->framebuffer_.end());
        bool grayscale = true;
        for (size_t i = 0; i < this->framebuffer_.size(); i += 3) {
          grayscale &= this->framebuffer_[i] == this->framebuffer_[i + 1] &&
                       this->framebuffer_[i] == this->framebuffer_[i + 2];
        }
        if (peak < min_peak || peak > max_peak || !grayscale) {
          std::printf("render test: FAILED shadow clock lifecycle at %ums\n", now_ms);
          ++failures;
        }
      };
      face.OnShow(5000);
      shadow_state(invalid, 5000, 0, 0);
      shadow_state(valid, 6000, 0, 0);
      shadow_state(valid, 6450, 1, 255);
      shadow_state(valid, 6900, 129, 255);
      shadow_state(invalid, 7000, 0, 0);
      shadow_state(valid, 8000, 0, 0);
      shadow_state(valid, 8900, 129, 255);
      // Separated hands illuminate the upper field and cast finite shadows.
      int lit_upper = 0;
      for (int y = 0; y < 32; ++y) {
        for (int x = 0; x < 64; ++x)
          lit_upper += this->framebuffer_[(y * 64 + x) * 3] >= 16;
      }
      if (lit_upper < 1024) {
        std::printf("render test: FAILED shadow clock light field\n");
        ++failures;
      }
      face.OnShow(9000);
      shadow_state(valid, 9000, 0, 0);
      shadow_state(valid, 9900, 129, 255);
      const auto before_release = this->framebuffer_;
      face.ReleaseRenderResources();
      face.ReleaseRenderResources();
      face.Render(*this);
      if (this->framebuffer_ != before_release) {
        std::printf("render test: FAILED shadow resource release changed presentation\n");
        ++failures;
      }
      auto gray_at = [&](int x, int y) {
        return this->framebuffer_[(y * 64 + x) * 3];
      };
      {
        pixoo64::clockface::ShadowFace ignition;
        ignition.OnShow(0);
        ignition.Tick(valid, 0);
        ignition.Tick(valid, 280);
        ignition.Render(*this);
        if (gray_at(23, 26) < 128 || gray_at(44, 23) > 64) {
          std::printf("render test: FAILED independent shadow hour ignition\n");
          ++failures;
        }
        ignition.Tick(valid, 340);
        ignition.Render(*this);
        if (gray_at(23, 26) > 64 || gray_at(44, 23) < 128) {
          std::printf("render test: FAILED independent shadow minute ignition\n");
          ++failures;
        }
        auto seconds_peak = [&]() {
          int peak = 0;
          for (int y = 46; y <= 58; ++y)
            for (int x = 25; x <= 33; ++x)
              peak = std::max(peak, static_cast<int>(gray_at(x, y)));
          return peak;
        };
        ignition.Tick(valid, 900);
        ignition.Render(*this);
        const int before_seconds = seconds_peak();
        ignition.Tick(valid, 1500);
        ignition.Render(*this);
        if (before_seconds != 0 || seconds_peak() < 64) {
          std::printf("render test: FAILED shadow seconds ignition handoff\n");
          ++failures;
        }
        face.Render(*this);
      }
      // At 10:09:30 the right and bottom markers receive no light.
      const int cardinal_points[][4] = {
          {31, 2, 1, 48}, {60, 31, 0, 0}, {31, 60, 0, 0}, {2, 31, 1, 24}};
      for (const auto &point : cardinal_points) {
        for (int dy = 0; dy < 2; ++dy) {
          for (int dx = 0; dx < 2; ++dx) {
            const int value = gray_at(point[0] + dx, point[1] + dy);
            if (value < point[2] || value > point[3]) {
              std::printf("render test: FAILED shadow clock cardinal point at (%d,%d)\n",
                          point[0] + dx, point[1] + dy);
              ++failures;
            }
          }
        }
      }
      shadow_state({0, 0, 0, true}, 10000, 129, 255);
      shadow_state({11, 0, 0, true}, 10500, 129, 255);
      check("clock_shadow_eleven");
      constexpr double kElevenRadians = 330.0 * 3.14159265358979323846 / 180.0;
      for (int along = 4; along <= 14; ++along) {
        const int x = static_cast<int>(std::lround(31.5 + along * std::sin(kElevenRadians)));
        const int y = static_cast<int>(std::lround(31.5 - along * std::cos(kElevenRadians)));
        if (gray_at(x, y) < 128) {
          std::printf("render test: FAILED shadow clock hour hand on its axis at 11:00 (%d,%d)\n", x, y);
          ++failures;
        }
      }
      shadow_state({3, 15, 0, true}, 11000, 129, 255);
      check("clock_shadow_overlap_exact");
      if (gray_at(46, 26) < 16 || gray_at(46, 39) < 16) {
        std::printf("render test: FAILED overlapping shadow clock emission\n");
        ++failures;
      }
      shadow_state({23, 59, 59, true}, 12000, 129, 255);
      shadow_state({23, 59, 59, true}, 12999, 129, 255);
      const auto before_midnight = this->framebuffer_;
      shadow_state({0, 0, 0, true}, 13000, 129, 255);
      check("clock_shadow_midnight_exact");
      if (gray_at(31, 32) != 0 || gray_at(32, 32) != 0 ||
          gray_at(31, 31) < 64 || gray_at(32, 31) < 64) {
        std::printf("render test: FAILED shadow clock rear glint/seconds attachment\n");
        ++failures;
      }
      for (int y = 6; y <= 29; ++y) {
        if (gray_at(31, y) < 128 || gray_at(32, y) < 128) {
          std::printf("render test: FAILED shadow clock continuous centred minute hand at y=%d\n", y);
          ++failures;
        }
      }
      int midnight_delta = 0;
      for (size_t i = 0; i < before_midnight.size(); ++i) {
        midnight_delta = std::max(midnight_delta,
            std::abs(static_cast<int>(this->framebuffer_[i]) - before_midnight[i]));
      }
      if (midnight_delta > 2) {
        std::printf("render test: FAILED shadow clock midnight continuity\n");
        ++failures;
      }
      const auto midnight_frame = this->framebuffer_;
      shadow_state({12, 0, 0, true}, 14000, 129, 255);
      if (this->framebuffer_ != midnight_frame) {
        std::printf("render test: FAILED shadow clock 12-hour periodicity\n");
        ++failures;
      }
      shadow_state({10, 9, 30, true}, 18000, 129, 255);
      if (gray_at(31, 0) > 70 || gray_at(32, 0) > 70 ||
          gray_at(31, 1) > 48 || gray_at(32, 1) > 48) {
        std::printf("render test: FAILED shadow clock cardinal-point light blocking\n");
        ++failures;
      }
      for (int y = 28; y <= 29; ++y) {
        if (gray_at(31, y) < 200 || gray_at(32, y) < 200) {
          std::printf("render test: FAILED shadow clock rear seconds-body occlusion at y=%d\n", y);
          ++failures;
        }
      }
      if (gray_at(31, 31) < 128 || gray_at(32, 31) < 128) {
        std::printf("render test: FAILED shadow clock shared hand junction\n");
        ++failures;
      }
      // Crossing the minute emitter changes the illuminated background,
      // away from the moving white line itself.
      shadow_state({10, 9, 8, true}, 19000, 129, 255);
      if (gray_at(45, 0) < 50 || gray_at(45, 0) > 90) {
        std::printf("render test: FAILED partial shadow-clock seconds transmission\n");
        ++failures;
      }
      const auto before_second = this->framebuffer_;
      shadow_state({10, 9, 9, true}, 20000, 129, 255);
      // Mask both seconds-line positions and the hour/minute hand edges.
      // The remaining background must change substantially: moving an overlaid
      // seconds line alone cannot satisfy this light-occlusion assertion.
      auto near_line = [](int x, int y, double degrees, double band) {
        constexpr double kRadians = 3.14159265358979323846 / 180.0;
        const double angle = degrees * kRadians;
        return std::abs((x - 31.5) * std::cos(angle) +
                        (y - 31.5) * std::sin(angle)) <= band;
      };
      int changed_background = 0;
      for (int y = 0; y < 64; ++y) {
        for (int x = 0; x < 64; ++x) {
          if (near_line(x, y, 8 * 6.0, 1.5) ||
              near_line(x, y, 9 * 6.0, 1.5) ||
              near_line(x, y, 304.5 + 8 / 120.0, 3.5) ||
              near_line(x, y, 304.5 + 9 / 120.0, 3.5) ||
              near_line(x, y, 54.0 + 8 / 10.0, 3.5) ||
              near_line(x, y, 54.0 + 9 / 10.0, 3.5))
            continue;
          const size_t i = (y * 64 + x) * 3;
          changed_background +=
              std::abs(static_cast<int>(this->framebuffer_[i]) -
                       before_second[i]) >= 16;
        }
      }
      if (changed_background < 128) {
        std::printf("render test: FAILED shadow clock seconds occlusion "
                    "(%d background pixels changed)\n", changed_background);
        ++failures;
      }
      shadow_state({7, 38, 10, true}, 21000, 129, 255);
      shadow_state({7, 38, 10, true}, 21908, 129, 255);
      auto alignment_frame = this->framebuffer_;
      for (uint32_t now_ms = 21909; now_ms <= 21910; ++now_ms) {
        shadow_state({7, 38, 10, true}, now_ms, 129, 255);
        if (now_ms == 21909)
          check("clock_shadow_aligned_exact");
        int delta = 0;
        for (size_t i = 0; i < alignment_frame.size(); ++i)
          delta = std::max(delta, std::abs(
              static_cast<int>(this->framebuffer_[i]) - alignment_frame[i]));
        if (delta > 3) {
          std::printf("render test: FAILED shadow clock alignment continuity at %ums "
                      "(max delta %d)\n", now_ms, delta);
          ++failures;
        }
        alignment_frame = this->framebuffer_;
      }
      // Angled tip light must leave a contact shadow beside the visible marker.
      shadow_state({5, 57, 30, true}, 23000, 129, 255);
      if (gray_at(32, 1) != 0 || gray_at(31, 1) < 16) {
        std::printf("render test: FAILED shadow clock marker contact from the left\n");
        ++failures;
      }
      shadow_state({5, 3, 30, true}, 24000, 129, 255);
      if (gray_at(31, 1) != 0 || gray_at(32, 1) < 16) {
        std::printf("render test: FAILED shadow clock marker contact from the right\n");
        ++failures;
      }
    }

    for (const std::string &id : dashboard_ids) {
      if (this->has_animation_frames_(id))
        continue;
      if (!this->render_frame_(0, id, nullptr, 0, true)) {
        std::printf("render test: FAILED to render %s\n", id.c_str());
        ++failures;
      } else {
        check(id);
      }
    }

    for (const AnimationFrame &frame : this->animation_frames_) {
      if (!this->run_animation_frame_(frame)) {
        std::printf("render test: FAILED to render %s at %ums\n",
                    frame.dashboard_id.c_str(), frame.now_ms);
        ++failures;
      } else if (!frame.snapshot_id.empty()) {
        check(frame.snapshot_id);
      }
    }

    const char *now_playing_snapshots[] = {
        "now_playing_playing_artwork",
        "now_playing_showcase",
        "now_playing_paused",
        "now_playing_buffering",
        "now_playing_track_change_midpoint",
        "now_playing_title_marquee_scrolled",
        "now_playing_text_only_fade_in",
        "now_playing_artist_marquee_scrolled",
        "now_playing_revision_crossfade_midpoint",
        "now_playing_idle",
        "now_playing_waiting_start",
        "now_playing_waiting_animated",
        "now_playing_unconfigured",
        "now_playing_no_entity_data",
        "now_playing_offline",
        "now_playing_missing_art",
        "now_playing_stale",
        "now_playing_failed_art",
        "now_playing_unsupported_fallback",
    };
    bool now_playing_valid = true;
    for (const char *name : now_playing_snapshots) {
      const auto found = now_playing_frames.find(name);
      now_playing_valid &=
          found != now_playing_frames.end() &&
          !std::all_of(found->second.begin(), found->second.end(),
                       [](uint8_t value) { return value == 0; });
    }
    const auto frames_differ = [&](const char *left, const char *right) {
      const auto a = now_playing_frames.find(left);
      const auto b = now_playing_frames.find(right);
      return a != now_playing_frames.end() && b != now_playing_frames.end() &&
             a->second != b->second;
    };
    now_playing_valid &= frames_differ("now_playing_waiting_start",
                                       "now_playing_waiting_animated");
    if (!now_playing_valid) {
      std::printf("render test: FAILED now-playing visual coverage\n");
      ++failures;
    }

    constexpr char notification_base[] = "weather_forecast_sunny";
    const bool forecast_valid =
        this->render_frame_(0, notification_base, nullptr, 0, true);
    const auto clean_forecast = this->framebuffer_;
    const auto render_notification = [&](const pixoo::Notification &note,
                                         uint32_t elapsed_ms) {
      if (!forecast_valid ||
          !this->render_frame_(0, notification_base, &note, elapsed_ms, true))
        return false;
      const auto backdrop_bytes = 64 * 3 *
          pixoo64::content::NotificationRenderer::BackdropHeight(note);
      const auto base_tail = clean_forecast.begin() + backdrop_bytes;
      const auto actual_tail = this->framebuffer_.begin() + backdrop_bytes;
      return std::any_of(base_tail, clean_forecast.end(),
                         [](uint8_t value) { return value != 0; }) &&
             std::equal(base_tail, clean_forecast.end(), actual_tail) &&
             !std::equal(this->framebuffer_.begin(), actual_tail,
                         clean_forecast.begin());
    };

    const struct {
      const char *id;
      const char *text;
      pixoo::Severity severity;
    } notes[] = {
        {"notify_info", "Info", pixoo::Severity::kInfo},
        {"notify_success", "Saved", pixoo::Severity::kSuccess},
        {"notify_warning", "Door open", pixoo::Severity::kWarning},
        {"notify_error", "Offline", pixoo::Severity::kError},
    };
    for (const auto &n : notes) {
      const pixoo::Notification notification{n.text, n.severity};
      if (!render_notification(notification, 0)) {
        std::printf("render test: FAILED to render %s\n", n.id);
        ++failures;
      } else {
        check(n.id);
      }
    }

    // The normal analog face enters through its wind-in before the banner is
    // captured, rather than being drawn directly in its settled state.
    const pixoo::Notification analog_warning{"Door open",
                                              pixoo::Severity::kWarning};
    if (!this->render_frame_(0, "clock_analog", nullptr, 0, true) ||
        !this->render_frame_(1760, "clock_analog", &analog_warning, 0, true)) {
      std::printf("render test: FAILED settled analog warning\n");
      ++failures;
    } else {
      check("notify_warning_analog");
    }

    auto render_reaction = [&](pixoo::Reaction reaction, uint32_t elapsed_ms,
                               bool reset_base) {
      if (reset_base &&
          !this->render_frame_(0, "clock_binary", nullptr, 0, true))
        return false;
      pixoo::Overlay overlay;
      overlay.tag = pixoo::OverlayTag::kReaction;
      overlay.reaction = reaction;
      pixoo::FrameView frame;
      if (!this->content_controller_->RenderContent(
              elapsed_ms, "clock_binary", {}, &overlay, elapsed_ms, true, true, false,
              true, &frame) ||
          !frame.valid() || frame.size != this->framebuffer_.size())
        return false;
      std::memcpy(this->framebuffer_.data(), frame.data, frame.size);
      return true;
    };

    // At elapsed zero the artwork is transparent, exposing the exact frozen,
    // blurred, darkened base used by every later frame.
    if (!this->render_frame_(0, "clock_binary", nullptr, 0, true)) {
      std::printf("render test: FAILED reaction background base\n");
      ++failures;
    } else {
      const std::vector<uint8_t> clean_base = this->framebuffer_;
      if (!render_reaction(pixoo::Reaction::kLaughing, 0, false) ||
          this->framebuffer_ == clean_base) {
        std::printf("render test: FAILED reaction blur/darken capture\n");
        ++failures;
      } else {
        const uint64_t clean_sum =
            std::accumulate(clean_base.begin(), clean_base.end(), uint64_t{0});
        const uint64_t reaction_sum = std::accumulate(
            this->framebuffer_.begin(), this->framebuffer_.end(), uint64_t{0});
        if (reaction_sum >= clean_sum) {
          std::printf("render test: FAILED reaction background darkening\n");
          ++failures;
        } else {
          check("reaction_background");
        }
      }
    }

    const pixoo::Reaction reactions[] = {
        pixoo::Reaction::kLaughing,   pixoo::Reaction::kLove,
        pixoo::Reaction::kCrying,     pixoo::Reaction::kAngry,
        pixoo::Reaction::kPoop,       pixoo::Reaction::kApprove,
        pixoo::Reaction::kDisapprove, pixoo::Reaction::kCelebrate,
        pixoo::Reaction::kThinking,   pixoo::Reaction::kSurprised,
        pixoo::Reaction::kFire,       pixoo::Reaction::kEyes,
    };
    for (pixoo::Reaction reaction : reactions) {
      const uint32_t duration = pixoo::ReactionVisibleDurationMs(reaction);
      // Reset and enter at zero so the controller captures a clean base, then
      // inspect two non-integer transformed points in the designed motion.
      bool valid = render_reaction(reaction, 0, true);
      const uint32_t early = duration * 7 / 20;
      valid = valid && render_reaction(reaction, early, false);
      if (!valid) {
        std::printf("render test: FAILED reaction %s early\n",
                    pixoo::ReactionName(reaction));
        ++failures;
      } else {
        check(std::string("reaction_") + pixoo::ReactionName(reaction) +
              "_early");
      }
      const uint32_t late = duration * 13 / 20;
      if (!render_reaction(reaction, late, false)) {
        std::printf("render test: FAILED reaction %s late\n",
                    pixoo::ReactionName(reaction));
        ++failures;
      } else {
        check(std::string("reaction_") + pixoo::ReactionName(reaction) +
              "_late");
      }
    }

    // A reaction captures this recognizable weather dashboard once, then
    // renders from its frozen, blurred, darkened background at a nonzero point.
    bool weather_reaction_valid =
        this->render_frame_(2048, "weather_landscape_day", nullptr, 0, true);
    const std::vector<uint8_t> clean_weather = this->framebuffer_;
    pixoo::Overlay weather_reaction{};
    weather_reaction.tag = pixoo::OverlayTag::kReaction;
    weather_reaction.reaction = pixoo::Reaction::kCelebrate;
    pixoo::FrameView weather_reaction_frame;
    weather_reaction_valid =
        weather_reaction_valid && this->content_controller_->RenderContent(
                                      2048, "weather_landscape_day", {},
                                      &weather_reaction, 0, true, true, false,
                                      true, &weather_reaction_frame) &&
        weather_reaction_frame.valid() &&
        weather_reaction_frame.size == this->framebuffer_.size();
    std::vector<uint8_t> dark_weather;
    if (weather_reaction_valid) {
      dark_weather.assign(weather_reaction_frame.data,
                          weather_reaction_frame.data + weather_reaction_frame.size);
      const uint64_t clean_sum =
          std::accumulate(clean_weather.begin(), clean_weather.end(), uint64_t{0});
      const uint64_t dark_sum =
          std::accumulate(dark_weather.begin(), dark_weather.end(), uint64_t{0});
      weather_reaction_valid &= dark_weather != clean_weather && dark_sum < clean_sum;
    }
    const uint32_t weather_reaction_elapsed =
        pixoo::ReactionVisibleDurationMs(weather_reaction.reaction) * 7 / 20;
    weather_reaction_valid =
        weather_reaction_valid && this->content_controller_->RenderContent(
                                      2048, "weather_landscape_day", {},
                                      &weather_reaction,
                                      weather_reaction_elapsed, true, true,
                                      false, true, &weather_reaction_frame) &&
        weather_reaction_frame.valid() &&
        weather_reaction_frame.size == this->framebuffer_.size();
    if (!weather_reaction_valid) {
      std::printf("render test: FAILED celebration weather reaction\n");
      ++failures;
    } else {
      std::memcpy(this->framebuffer_.data(), weather_reaction_frame.data,
                  weather_reaction_frame.size);
      if (this->framebuffer_ == dark_weather) {
        std::printf("render test: FAILED celebration reaction artwork\n");
        ++failures;
      } else {
        check("reaction_celebrate_weather");
      }
    }

    // Replacing transformed fullscreen art must leave no pixels from its
    // predecessor. Compare a promoted reaction against the same reaction drawn
    // from a clean base.
    std::vector<uint8_t> fresh_love;
    bool replacement_clean =
        render_reaction(pixoo::Reaction::kLove, 0, true) &&
        render_reaction(pixoo::Reaction::kLove, 700, false);
    if (replacement_clean)
      fresh_love = this->framebuffer_;
    replacement_clean =
        replacement_clean &&
        render_reaction(pixoo::Reaction::kAngry, 0, true) &&
        render_reaction(pixoo::Reaction::kAngry, 700, false) &&
        render_reaction(pixoo::Reaction::kLove, 0, true) &&
        render_reaction(pixoo::Reaction::kLove, 700, false) &&
        this->framebuffer_ == fresh_love;
    if (!replacement_clean) {
      std::printf("render test: FAILED reaction replacement cleanup\n");
      ++failures;
    }

    const pixoo::Notification replacement{"Saved", pixoo::Severity::kSuccess};
    const pixoo::Notification preceding{"Offline", pixoo::Severity::kError};
    pixoo::Overlay replacement_overlay;
    replacement_overlay.tag = pixoo::OverlayTag::kNotification;
    replacement_overlay.notification = replacement;
    bool replacement_valid =
        this->render_frame_(0, "clock_binary", &replacement, 0, true);
    std::vector<uint8_t> expected_replacement;
    if (replacement_valid)
      expected_replacement = this->framebuffer_;
    replacement_valid =
        replacement_valid && render_notification(preceding, 0);
    pixoo::FrameView base_refresh_frame;
    replacement_valid =
        replacement_valid &&
        this->content_controller_->RenderContent(
            16, "clock_binary", {}, &replacement_overlay, 16, true, false, true,
            false, &base_refresh_frame) &&
        base_refresh_frame.valid();
    pixoo::FrameView replacement_frame;
    replacement_valid =
        replacement_valid &&
        this->content_controller_->RenderContent(
            33, "clock_binary", {}, &replacement_overlay, 33, true, false,
            false, true, &replacement_frame) &&
        replacement_frame.valid() &&
        replacement_frame.size == this->framebuffer_.size() &&
        std::equal(replacement_frame.data,
                   replacement_frame.data + replacement_frame.size,
                   expected_replacement.begin());
    if (!replacement_valid) {
      std::printf("render test: FAILED notification-only replacement\n");
      ++failures;
    }

    // Exercise composition through the configured controller and real font,
    // including independent base/overlay deadlines on a changing dashboard.
    struct NotificationDashboard final : pixoo64::dashboard::Dashboard {
      bool available() const override { return true; }
      void Tick(uint32_t now_ms) override {
        ++ticks;
        color = Color(160 + now_ms % 32, 120 + now_ms % 48,
                      200 + now_ms % 40);
      }
      void Render(display::Display &display) const override {
        ++renders;
        display.fill(color);
      }
      Color color;
      int ticks{0};
      mutable int renders{0};
    } notification_dashboard;
    notification_dashboard.set_id("__notification_composition");
    this->content_controller_->add_dashboard(&notification_dashboard);
    auto composition = [&](const pixoo::Overlay *overlay, uint32_t elapsed,
                           bool render_base, bool render_overlay,
                           bool visible = true, uint32_t now_ms = 100) {
      pixoo::FrameView frame;
      if (!this->content_controller_->RenderContent(
              now_ms, notification_dashboard.id(), {}, overlay, elapsed,
              visible, overlay != nullptr &&
                           overlay->tag == pixoo::OverlayTag::kReaction,
              render_base, render_overlay, &frame) ||
          !frame.valid() || frame.size != this->framebuffer_.size())
        return false;
      this->framebuffer_.assign(frame.data, frame.data + frame.size);
      return true;
    };
    auto composition_check = [&](bool valid, const char *name) {
      std::printf("render test: %s notification composition %s\n",
                  valid ? "ok" : "FAILED", name);
      failures += !valid;
    };
    pixoo::Overlay long_banner;
    long_banner.tag = pixoo::OverlayTag::kNotification;
    long_banner.notification = {"A long message that will not fit",
                                pixoo::Severity::kWarning,
                                "A long title that will not fit"};
    pixoo::Overlay short_banner;
    short_banner.tag = pixoo::OverlayTag::kNotification;
    short_banner.notification = {"Saved", pixoo::Severity::kSuccess};
    const int fade_height = pixoo64::content::NotificationRenderer::kFadeHeight;
    const size_t titled_backdrop_bytes =
        pixoo64::content::NotificationRenderer::BackdropHeight(long_banner.notification) * 64 * 3;
    const size_t short_backdrop_bytes =
        pixoo64::content::NotificationRenderer::BackdropHeight(short_banner.notification) * 64 * 3;
    bool composition_valid = composition(nullptr, 0, true, false);
    const auto clean_notification_base = this->framebuffer_;
    composition_valid &= composition(&long_banner, 0, false, true);
    const auto first_banner = this->framebuffer_;
    bool alpha_valid = composition_valid;
    // x=0 excludes all text; y>0 excludes the severity accent.
    for (int y = 1; y < 64; ++y) {
      float alpha = 0.74f;
      if (y >= 20) {
        const float t = std::min(1.0f, static_cast<float>(y - 19) / fade_height);
        alpha *= 1.0f - t * t * (3.0f - 2.0f * t);
      }
      for (int c = 0; c < 3; ++c) {
        const int p = y * 64 * 3 + c;
        const int expected = std::lround(clean_notification_base[p] * (1 - alpha));
        alpha_valid &= std::abs(int(first_banner[p]) - expected) <= 1;
        if (y >= 20)
          alpha_valid &= first_banner[p] >= first_banner[p - 64 * 3];
      }
    }
    alpha_valid &= first_banner[0] == 255 && first_banner[1] == 170 &&
                   first_banner[2] == 0 && first_banner[64 * 3] > 0 &&
                   std::equal(first_banner.begin() + titled_backdrop_bytes,
                              first_banner.end(),
                              clean_notification_base.begin() + titled_backdrop_bytes);
    composition_check(alpha_valid, "74% black, smooth lower fade, top accent");

    bool trails_valid = composition_valid;
    for (uint32_t elapsed : {0u, 1500u, 2500u}) {
      const int overlay_ticks = notification_dashboard.ticks;
      const int overlay_renders = notification_dashboard.renders;
      trails_valid &= composition(&long_banner, elapsed, false, true);
      const auto repeated = this->framebuffer_;
      trails_valid &= notification_dashboard.ticks == overlay_ticks &&
                      notification_dashboard.renders == overlay_renders;
      // A fresh base at the same elapsed time is the pixel-exact oracle.
      trails_valid &= composition(&long_banner, elapsed, true, true) &&
                      this->framebuffer_ == repeated;
      trails_valid &= notification_dashboard.ticks == overlay_ticks + 1 &&
                      notification_dashboard.renders == overlay_renders + 1;
    }
    composition_check(trails_valid, "overlay-only scrolling has no trails or redraw");

    bool shrink_valid = composition(&short_banner, 0, false, true);
    const auto shrunk = this->framebuffer_;
    shrink_valid &= std::equal(shrunk.begin() + short_backdrop_bytes, shrunk.end(),
                               clean_notification_base.begin() + short_backdrop_bytes);
    shrink_valid &= composition(&short_banner, 0, true, true) &&
                    this->framebuffer_ == shrunk;
    composition_check(shrink_valid, "titled-to-untitled restores old band");

    bool grow_valid = composition(&long_banner, 1500, false, true);
    const auto grown = this->framebuffer_;
    grow_valid &= composition(&long_banner, 1500, true, true) &&
                  this->framebuffer_ == grown;
    grow_valid &= composition(&long_banner, 1500, false, true) &&
                  this->framebuffer_ == grown;
    composition_check(grow_valid, "untitled-to-titled preserves the expanded band");

    const int before_live_ticks = notification_dashboard.ticks;
    const int before_live_renders = notification_dashboard.renders;
    bool live_valid = composition(&short_banner, 1500, true, false, true, 131);
    const auto live_base = this->framebuffer_;
    live_valid &= live_base != clean_notification_base &&
                  notification_dashboard.ticks == before_live_ticks + 1 &&
                  notification_dashboard.renders == before_live_renders + 1;
    live_valid &= composition(&short_banner, 1500, false, true, true, 131);
    const auto live_banner = this->framebuffer_;
    live_valid &= notification_dashboard.ticks == before_live_ticks + 1 &&
                  notification_dashboard.renders == before_live_renders + 1 &&
                  live_banner != live_base &&
                  std::equal(live_banner.begin() + short_backdrop_bytes, live_banner.end(),
                             live_base.begin() + short_backdrop_bytes);
    live_valid &= composition(&short_banner, 1500, true, true, true, 131) &&
                  this->framebuffer_ == live_banner;
    const int removal_renders = notification_dashboard.renders;
    live_valid &= composition(nullptr, 0, false, false, true, 131) &&
                  this->framebuffer_ == live_base &&
                  notification_dashboard.renders == removal_renders;
    composition_check(live_valid, "live base-only refresh and overlay removal");

    pixoo::Overlay composition_reaction;
    composition_reaction.tag = pixoo::OverlayTag::kReaction;
    composition_reaction.reaction = pixoo::Reaction::kLove;
    bool transition_valid = composition(&short_banner, 0, true, true) &&
        composition(&composition_reaction, 0, true, true) &&
        composition(&composition_reaction, 700, false, true) &&
        composition(&long_banner, 1500, true, true);
    const auto after_reaction = this->framebuffer_;
    transition_valid &= composition(nullptr, 0, true, false) &&
                        composition(&long_banner, 1500, false, true) &&
                        this->framebuffer_ == after_reaction;
    composition_check(transition_valid, "notification/reaction/notification cleanup");

    // Simulate a memoized allocation failure, not a global allocator failure.
    struct NotificationAccess : pixoo64::content::ContentController {
      static auto Backing() { return &NotificationAccess::notification_background_; }
      static auto Height() { return &NotificationAccess::notification_background_height_; }
      static auto Attempt() { return &NotificationAccess::notification_background_allocation_attempted_; }
      static auto Fallback() { return &NotificationAccess::notification_fallback_active_; }
    };
    auto &actual = *this->content_controller_;
    auto resources_clear = [&]() {
      return !(actual.*NotificationAccess::Backing()) &&
             actual.*NotificationAccess::Height() == 0 &&
             !(actual.*NotificationAccess::Attempt()) &&
             !(actual.*NotificationAccess::Fallback());
    };
    bool fallback_valid = composition(nullptr, 0, true, false);
    actual.ReleaseOverlayResources();
    fallback_valid &= resources_clear();
    actual.*NotificationAccess::Attempt() = true;
    auto unavailable = [&]() {
      return !(actual.*NotificationAccess::Backing()) &&
             actual.*NotificationAccess::Height() == 0 &&
             actual.*NotificationAccess::Attempt() &&
             actual.*NotificationAccess::Fallback();
    };
    auto forced_base = [&](const pixoo::Overlay *overlay, uint32_t elapsed) {
      const int ticks = notification_dashboard.ticks;
      const int renders = notification_dashboard.renders;
      const bool valid = composition(overlay, elapsed, false, true);
      return valid && notification_dashboard.ticks == ticks + 1 &&
             notification_dashboard.renders == renders + 1;
    };
    for (uint32_t elapsed : {0u, 1500u, 2500u}) {
      fallback_valid &= forced_base(&long_banner, elapsed) && unavailable();
      const auto opaque = this->framebuffer_;
      const size_t padding = (64 + 1) * 3;
      fallback_valid &= opaque[padding] == 0 && opaque[padding + 1] == 0 &&
                        opaque[padding + 2] == 0;
      // A repeated scrolling frame must match one drawn over a fresh base.
      fallback_valid &= composition(&long_banner, elapsed, true, true) &&
                        this->framebuffer_ == opaque && unavailable();
      fallback_valid &= forced_base(&long_banner, elapsed) &&
                        this->framebuffer_ == opaque && unavailable();
    }
    fallback_valid &= forced_base(&short_banner, 0) && unavailable();
    fallback_valid &= std::equal(this->framebuffer_.begin() + 12 * 64 * 3,
                                 this->framebuffer_.end(),
                                 clean_notification_base.begin() + 12 * 64 * 3);
    fallback_valid &= forced_base(nullptr, 0) &&
                      this->framebuffer_ == clean_notification_base &&
                      resources_clear();
    actual.ReleaseOverlayResources();
    fallback_valid &= resources_clear();
    const int recovered_ticks = notification_dashboard.ticks;
    const int recovered_renders = notification_dashboard.renders;
    fallback_valid &= composition(&long_banner, 0, false, true) &&
                      this->framebuffer_ == first_banner;
    const auto *backing = (actual.*NotificationAccess::Backing()).get();
    fallback_valid &= backing != nullptr &&
                      actual.*NotificationAccess::Height() > 0 &&
                      actual.*NotificationAccess::Attempt() &&
                      !(actual.*NotificationAccess::Fallback());
    fallback_valid &= composition(&long_banner, 0, false, true) &&
                      this->framebuffer_ == first_banner &&
                      (actual.*NotificationAccess::Backing()).get() == backing &&
                      notification_dashboard.ticks == recovered_ticks &&
                      notification_dashboard.renders == recovered_renders;
    fallback_valid &= composition(nullptr, 0, false, false) &&
                      this->framebuffer_ == clean_notification_base &&
                      resources_clear();
    fallback_valid &= composition(&long_banner, 0, false, true) &&
                      (actual.*NotificationAccess::Backing()) != nullptr;
    actual.ReleaseOverlayResources();
    fallback_valid &= resources_clear();
    actual.ReleaseOverlayResources();
    fallback_valid &= resources_clear();
    composition_check(fallback_valid, "backing unavailable: opaque fallback and cleanup");

    bool hidden_valid = composition(&long_banner, 1500, false, true, false) &&
        composition(&short_banner, 0, false, true, false);
    const auto hidden_banner = this->framebuffer_;
    hidden_valid &= std::all_of(hidden_banner.begin() + 12 * 64 * 3,
                               hidden_banner.end(),
                               [](uint8_t value) { return value == 0; });
    hidden_valid &= composition(&short_banner, 0, false, true, false) &&
                    this->framebuffer_ == hidden_banner;
    composition_check(hidden_valid, "hidden base clears every overlay-only frame");
    this->content_controller_->HideBaseContent(132);

    const pixoo::Notification titled{
        "Message", pixoo::Severity::kSuccess, "Status"};
    if (!render_notification(titled, 0)) {
      std::printf("render test: FAILED to render notify_title\n");
      ++failures;
    } else {
      check("notify_title");
    }

    const pixoo::Notification scrolling{
        "A long message that will not fit", pixoo::Severity::kInfo};
    if (!render_notification(scrolling, 1500)) {
      std::printf("render test: FAILED to render notify_scroll\n");
      ++failures;
    } else {
      check("notify_scroll");
    }

    const pixoo::Notification titled_scrolling{
        "Message", pixoo::Severity::kInfo,
        "A long title that will not fit"};
    const pixoo::Notification title_only{
        "", pixoo::Severity::kInfo, titled_scrolling.title};
    const pixoo::Notification message_only{
        titled_scrolling.text, pixoo::Severity::kInfo};
    const uint32_t titled_scroll_pass =
        this->content_controller_->NotificationMinVisibleMs(titled_scrolling);
    const uint32_t title_scroll_pass =
        this->content_controller_->NotificationMinVisibleMs(title_only);
    const uint32_t message_scroll_pass =
        this->content_controller_->NotificationMinVisibleMs(message_only);
    if (titled_scroll_pass != title_scroll_pass ||
        titled_scroll_pass <= message_scroll_pass) {
      std::printf("render test: FAILED notification scroll duration\n");
      ++failures;
    }
    if (!render_notification(titled_scrolling, 1500)) {
      std::printf("render test: FAILED to render notify_title_scroll\n");
      ++failures;
    } else {
      check("notify_title_scroll");
    }

    const pixoo::FrameView boot = this->content_controller_->RenderBootAnimation(0);
    const auto pixel_is_black = [](const uint8_t *data, int x, int y) {
      const size_t offset = static_cast<size_t>((y * 64 + x) * 3);
      return data[offset] == 0 && data[offset + 1] == 0 &&
             data[offset + 2] == 0;
    };
    bool boot_valid = boot.valid() && boot.size == this->framebuffer_.size();
    if (boot_valid) {
      std::memcpy(this->framebuffer_.data(), boot.data, boot.size);
      for (int coordinate = 0; coordinate < 64; ++coordinate) {
        boot_valid &= !pixel_is_black(boot.data, coordinate, 0);
        boot_valid &= !pixel_is_black(boot.data, coordinate, 63);
        boot_valid &= !pixel_is_black(boot.data, 0, coordinate);
        boot_valid &= !pixel_is_black(boot.data, 63, coordinate);
      }
      // Dark core at panel center stays unlit before the wordmark fades in.
      boot_valid &= pixel_is_black(boot.data, 32, 32);
      const pixoo::FrameView moved =
          this->content_controller_->RenderBootAnimation(330);
      boot_valid &= moved.valid() && moved.size == this->framebuffer_.size() &&
                    !std::equal(moved.data, moved.data + moved.size,
                                this->framebuffer_.begin());
    }
    if (!boot_valid) {
      std::printf("render test: FAILED to render boot animation\n");
      ++failures;
    }

    const pixoo::FrameView firmware_update =
        this->content_controller_->RenderFirmwareUpdate();
    if (!firmware_update.valid() ||
        firmware_update.size != this->framebuffer_.size()) {
      std::printf("render test: FAILED to render firmware update\n");
      ++failures;
    } else {
      std::memcpy(this->framebuffer_.data(), firmware_update.data,
                  firmware_update.size);
      check("firmware_update");
    }

    const pixoo::Notification off_panel{"Off-panel", pixoo::Severity::kInfo};
    const auto off_panel_tail = this->framebuffer_.begin() + 64 * 3 *
        pixoo64::content::NotificationRenderer::Height(off_panel);
    if (!render_notification(off_panel, 0) ||
        !this->render_frame_(0, notification_base, &off_panel, 0, false) ||
        !std::any_of(this->framebuffer_.begin(), off_panel_tail,
                     [](uint8_t value) { return value != 0; }) ||
        !std::all_of(off_panel_tail, this->framebuffer_.end(),
                     [](uint8_t value) { return value == 0; })) {
      std::printf("render test: FAILED to render black notification base\n");
      ++failures;
    }

    {
      struct ResourceFace final : pixoo64::clockface::WatchFace {
        int releases{0};
        void Tick(const pixoo64::clockface::ClockTime &, uint32_t) override {}
        void Render(display::Display &) const override {}
        void ReleaseRenderResources() override { ++releases; }
      } face;
      pixoo64::dashboard::ClockDashboard clock;
      clock.set_face(&face);
      pixoo64::dashboard::Dashboard &dashboard = clock;
      dashboard.ReleaseRenderResources();
      if (face.releases != 1) {
        std::printf("render test: FAILED clock render-resource forwarding\n");
        ++failures;
      }
    }

    // Visibility hooks are a lifecycle contract rather than a pixel snapshot.
    // Exercise replacement, repeated hidden frames, and explicit clearing with
    // the same deterministic tick passed to RenderContent().
    struct LifecycleDashboard final : pixoo64::dashboard::Dashboard {
      bool available() const override { return true; }
      void Render(display::Display &) const override {}
      void OnShow(uint32_t now_ms) override {
        ++show_count;
        last_show_ms = now_ms;
      }
      void OnHide(uint32_t now_ms) override {
        ++hide_count;
        last_hide_ms = now_ms;
      }
      void ReleaseRenderResources() override { ++release_count; }
      int show_count{0};
      int hide_count{0};
      int release_count{0};
      uint32_t last_show_ms{0};
      uint32_t last_hide_ms{0};
    } first, second;
    first.set_id("__lifecycle_first");
    second.set_id("__lifecycle_second");
    this->content_controller_->HideBaseContent(999);
    this->content_controller_->add_dashboard(&first);
    this->content_controller_->add_dashboard(&second);
    const auto render_lifecycle = [this](uint32_t now_ms, const char *id,
                                         bool base_visible) {
      pixoo::FrameView frame;
      return this->content_controller_->RenderContent(
          now_ms, id, {}, nullptr, 0, base_visible, false, true, false,
          &frame);
    };
    bool lifecycle_valid =
        render_lifecycle(1000, "__lifecycle_first", true) &&
        render_lifecycle(1001, "__lifecycle_first", true) &&
        first.show_count == 1 && first.hide_count == 0 && first.release_count == 0 &&
        render_lifecycle(1002, "__lifecycle_second", true) &&
        first.hide_count == 1 && first.last_hide_ms == 1002 && first.release_count == 1 &&
        second.show_count == 1 && second.last_show_ms == 1002 &&
        render_lifecycle(1003, "__lifecycle_second", false) &&
        render_lifecycle(1004, "__lifecycle_second", false) &&
        second.hide_count == 1 && second.last_hide_ms == 1003 && second.release_count == 1 &&
        render_lifecycle(1005, "__lifecycle_first", true) &&
        first.show_count == 2 && first.last_show_ms == 1005;
    this->content_controller_->HideBaseContent(1006);
    this->content_controller_->HideBaseContent(1007);
    lifecycle_valid &= first.hide_count == 2 && first.last_hide_ms == 1006 &&
                       first.release_count == 2;
    if (!lifecycle_valid) {
      std::printf("render test: FAILED dashboard visibility lifecycle\n");
      ++failures;
    }

    uint32_t ddp_clock_ms = 2000;
    struct TestDdpDashboard final : pixoo64::dashboard::DdpDashboard {
      explicit TestDdpDashboard(uint32_t &clock_ms) : clock_ms_(clock_ms) {}
      uint32_t now() const { return this->clock_ms_; }
      uint32_t advance(uint32_t elapsed_ms = 1) {
        return this->clock_ms_ += elapsed_ms;
      }
      void SetVisibleServices(bool enabled, uint32_t now_ms) override {
        this->clock_ms_ = std::max(this->clock_ms_, now_ms);
        DdpDashboard::SetVisibleServices(enabled, this->clock_ms_);
      }
      void Hide() {
        this->SetVisibleServices(false, this->advance());
        this->OnHide(this->now());
      }
      void loop() override { this->Service_(this->clock_ms_); }
      void on_shutdown() override { DdpDashboard::on_shutdown(); }
      void Render(display::Display &display) const override {
        ++this->render_calls;
        DdpDashboard::Render(display);
      }
      mutable size_t render_calls{0};
      int fd() const { return this->listener_ ? this->listener_->get_fd() : -1; }
      void close_listener() {
        if (this->listener_ != nullptr)
          this->listener_->close();
      }
     private:
      uint32_t &clock_ms_;
    } ddp(ddp_clock_ms);
    ddp.set_id("__ddp");
    bool ddp_valid = ddp.available() && ddp.ReadyToShow() &&
                     ddp.HasPresentation() && !ddp.active() &&
                     !ddp.requires_microphone() && ddp.frame_interval_ms() == 33;
    ddp.Prepare(ddp.now());
    ddp.Prepare(ddp.advance());
    ddp_valid &= !ddp.active() && ddp.ReadyToShow();
    ddp.CancelPreparation(ddp.advance());
    ddp_valid &= !ddp.active();
    ddp.SetVisibleServices(true, ddp.advance());
    ddp_valid &= ddp.active();
    ddp.Hide();
    ddp_valid &= !ddp.active() && ddp.HasPresentation();

    // Clear a colored display through the dashboard's ordinary drawing path.
    std::fill(this->framebuffer_.begin(), this->framebuffer_.end(), 255);
    ddp.Render(*this);
    ddp_valid &= std::all_of(this->framebuffer_.begin(),
                            this->framebuffer_.end(),
                            [](uint8_t value) { return value == 0; });
    this->content_controller_->add_dashboard(&ddp);
    pixoo::DashboardSelection ddp_selection;
    ddp_valid &= this->content_controller_->ResolveDashboard("__ddp", &ddp_selection) &&
                 ddp_selection.frame_interval_ms == 33;
    ddp_valid &= this->render_frame_(ddp.advance(), "__ddp", nullptr, 0, true) &&
                 ddp.active() &&
                 std::all_of(this->framebuffer_.begin(),
                             this->framebuffer_.end(),
                             [](uint8_t value) { return value == 0; });
    ddp_valid &= this->render_frame_(ddp.advance(), "__ddp", nullptr, 0, true) && ddp.active();
    ddp_valid &= render_lifecycle(ddp.advance(), "__lifecycle_first", true) && !ddp.active();
    ddp_valid &= render_lifecycle(ddp.advance(), "__ddp", true) && ddp.active();
    ddp.loop();
    ddp_valid &= ddp.fd() >= 0 && (::fcntl(ddp.fd(), F_GETFL) & O_NONBLOCK) != 0;
    const int sender = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (ddp.fd() >= 0 && sender >= 0) {
      sockaddr_in destination{};
      destination.sin_family = AF_INET;
      destination.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
      destination.sin_port = htons(4048);
      const auto send_packet = [&](const uint8_t *data, size_t size) {
        const bool sent = ::sendto(sender, data, size, 0,
                                   reinterpret_cast<sockaddr *>(&destination), sizeof(destination)) ==
                          static_cast<ssize_t>(size);
        // Host loopback delivery may finish on another thread after sendto returns.
        ::usleep(1000);
        return sent;
      };
      const auto packet = [](size_t offset, const uint8_t *data, size_t size, bool push) {
        std::vector<uint8_t> result(10 + size);
        result[0] = push ? 0x41 : 0x40;
        result[1] = 7;  // LedFX uses the same sequence across a frame's chunks.
        result[2] = 0x0B;
        result[3] = 1;
        result[4] = offset >> 24;
        result[5] = offset >> 16;
        result[6] = offset >> 8;
        result[7] = offset;
        result[8] = size >> 8;
        result[9] = size;
        if (size) std::memcpy(result.data() + 10, data, size);
        return result;
      };
      const auto send_ddp = [&](const std::vector<uint8_t> &data) {
        ddp_valid &= send_packet(data.data(), data.size());
      };
      const auto drain = [&]() {
        // A slow host may hit the time budget before the packet cap.
        for (int i = 0; i < 8; ++i) ddp.loop();
      };
      const auto render_ddp = [&]() {
        ddp_valid &= this->render_frame_(ddp.advance(), "__ddp", nullptr, 0, true);
      };
      std::vector<uint8_t> expected(pixoo::ddp::kFrameBytes);
      for (size_t i = 0; i < expected.size(); ++i) expected[i] = (i * 17 + i / 192) & 255;
      for (size_t offset = 0; offset < expected.size(); offset += 1440) {
        const size_t size = std::min(size_t(1440), expected.size() - offset);
        send_ddp(packet(offset, expected.data() + offset, size, false));
        drain();
      }
      render_ddp();
      ddp_valid &= std::all_of(this->framebuffer_.begin(), this->framebuffer_.end(),
                              [](uint8_t value) { return value == 0; });
      send_ddp(packet(0, nullptr, 0, true));
      drain();
      ddp.SetVisibleServices(true, ddp.advance());  // Repeated enable retains the frame.
      render_ddp();
      ddp_valid &= this->framebuffer_ == expected;
      render_ddp();
      ddp_valid &= this->framebuffer_ == expected;

      // Interleave MAIN work with a worker drawing a pinned frame.
      struct CallbackDisplay final : display::Display {
        CallbackDisplay(RenderTestDisplay &target, std::function<void()> callback)
            : target(target), callback(std::move(callback)) {}
        display::DisplayType get_display_type() override { return display::DISPLAY_TYPE_COLOR; }
        void update() override {}
        void draw_pixel_at(int x, int y, Color color) override {
          this->target.draw_pixel_at(x, y, color);
          if (++this->pixels == 16) this->callback();
        }
        int get_width_internal() override { return 64; }
        int get_height_internal() override { return 64; }
        RenderTestDisplay &target;
        std::function<void()> callback;
        size_t pixels{0};
      };
      const auto publish_frame = [&](const std::vector<uint8_t> &frame) {
        for (size_t offset = 0; offset < frame.size(); offset += 1440) {
          const size_t size = std::min(size_t(1440), frame.size() - offset);
          send_ddp(packet(offset, frame.data() + offset, size, offset + size == frame.size()));
          drain();
        }
      };
      std::vector<uint8_t> old_frame(expected.size()), new_frame(expected.size());
      for (size_t i = 0; i < old_frame.size(); i += 3) {
        old_frame[i] = 11; old_frame[i + 1] = 22; old_frame[i + 2] = 33;
        new_frame[i] = 44; new_frame[i + 1] = 55; new_frame[i + 2] = 66;
      }
      publish_frame(old_frame);
      bool published_during_render = false;
      CallbackDisplay publish_display(*this, [&]() {
        published_during_render = true;
        publish_frame(new_frame);
      });
      ddp.Render(publish_display);
      const bool publish_immutable = published_during_render && this->framebuffer_ == old_frame;
      ddp.Render(*this);
      const bool publish_visible = this->framebuffer_ == new_frame;
      if (!publish_immutable || !publish_visible)
        std::printf("render test: FAILED DDP publish during render\n");
      ddp_valid &= publish_immutable && publish_visible;

      bool shutdown_during_render = false;
      CallbackDisplay shutdown_display(*this, [&]() {
        shutdown_during_render = true;
        ddp.on_shutdown();
      });
      ddp.Render(shutdown_display);
      const bool shutdown_immutable = shutdown_during_render && this->framebuffer_ == new_frame &&
                                      !ddp.active() && ddp.fd() == -1;
      if (!shutdown_immutable)
        std::printf("render test: FAILED DDP shutdown during render\n");
      ddp_valid &= shutdown_immutable;
      ddp.SetVisibleServices(true, ddp.advance());
      ddp.loop();
      publish_frame(expected);
      render_ddp();
      ddp_valid &= this->framebuffer_ == expected;

      // Zero-length and truncated oversized UDP datagrams must not stop the drain
      // or publish bytes from an otherwise valid-looking header.
      ddp_valid &= send_packet(nullptr, 0);
      auto oversized = packet(0, expected.data(), 1440, true);
      oversized.resize(4096, 255);
      std::fill(oversized.begin() + 10, oversized.end(), 255);
      send_ddp(oversized);
      drain();
      render_ddp();
      ddp_valid &= this->framebuffer_ == expected && ddp.fd() >= 0;
      const uint8_t first_rgb[] = {12, 34, 56};
      const uint8_t latest_rgb[] = {78, 90, 123};
      send_ddp(packet(0, first_rgb, 3, true));
      send_ddp(packet(0, latest_rgb, 3, true));
      drain();
      std::copy_n(latest_rgb, 3, expected.begin());
      render_ddp();
      ddp_valid &= this->framebuffer_ == expected;

      // At most 32 attempts: 33 small packets fit ordinary host UDP queues. Peek
      // proves an early stop without depending on host speed or ready() state.
      const auto marker = packet(0, latest_rgb, 3, true);
      for (int i = 0; i < 33; ++i) send_ddp(marker);
      wake_request_take();
      ddp.loop();
      ddp_valid &= wake_request_take();
      uint8_t peek;
      ddp_valid &= ddp.fd() >= 0 && ::recv(ddp.fd(), &peek, 1, MSG_PEEK) == 1;
      drain();
      ddp_valid &= ::recv(ddp.fd(), &peek, 1, MSG_PEEK) == -1 &&
                   (errno == EAGAIN || errno == EWOULDBLOCK);
      wake_request_take();
      ddp.loop();
      ddp_valid &= !wake_request_take();  // An empty queue does not rearm service.

      const pixoo::Notification ddp_note{"Streaming", pixoo::Severity::kInfo};
      send_ddp(packet(3, first_rgb, 3, true));
      drain();
      std::copy_n(first_rgb, 3, expected.begin() + 3);
      ddp_valid &= this->render_frame_(ddp.advance(), "__ddp", &ddp_note, 0, true);
      const size_t banner_bytes =
          64 * pixoo64::content::NotificationRenderer::BackdropHeight(ddp_note) * 3;
      ddp_valid &= std::equal(expected.begin() + banner_bytes, expected.end(),
                              this->framebuffer_.begin() + banner_bytes);
      pixoo::Overlay ddp_reaction;
      ddp_reaction.tag = pixoo::OverlayTag::kReaction;
      ddp_reaction.reaction = pixoo::Reaction::kLaughing;
      render_ddp();  // Reaction entry must capture clean DDP, not the banner.
      ddp_valid &= this->framebuffer_ == expected;
      pixoo::FrameView frozen;
      ddp_valid &= this->content_controller_->RenderContent(
          ddp.advance(), "__ddp", {}, &ddp_reaction, 0, true, true, true, true, &frozen);
      const bool control_rendered = this->content_controller_->RenderContent(
          ddp.advance(), "__ddp", {}, &ddp_reaction, 250, true, true, false, true, &frozen);
      std::vector<uint8_t> frozen_copy;
      if (control_rendered && frozen.data != nullptr &&
          frozen.size == pixoo::ddp::kFrameBytes) {
        frozen_copy.assign(frozen.data, frozen.data + frozen.size);
      } else {
        std::printf("render test: FAILED DDP reaction control frame invalid\n");
        ddp_valid = false;
      }
      const size_t before_frozen_render_calls = ddp.render_calls;
      send_ddp(packet(6, latest_rgb, 3, true));
      drain();  // No dashboard Tick during a reaction; Component::loop still runs.
      std::copy_n(latest_rgb, 3, expected.begin() + 6);
      const bool updated_rendered = this->content_controller_->RenderContent(
          ddp.advance(), "__ddp", {}, &ddp_reaction, 250, true, true, false, true, &frozen);
      ddp_valid &= updated_rendered && frozen.data != nullptr &&
                   frozen.size == pixoo::ddp::kFrameBytes &&
                   frozen_copy.size() == frozen.size &&
                   std::equal(frozen_copy.begin(), frozen_copy.end(), frozen.data);
      ddp_valid &= ddp.render_calls == before_frozen_render_calls;
      render_ddp();
      ddp_valid &= this->framebuffer_ == expected &&
                   ddp.render_calls == before_frozen_render_calls + 1;

      TestDdpDashboard competing(ddp_clock_ms);
      competing.SetVisibleServices(true, ddp.advance());
      competing.loop();
      ddp_valid &= competing.active() && competing.fd() == -1 &&
                   competing.status_has_warning() && !competing.is_failed();
      competing.loop();
      ddp_valid &= competing.fd() == -1;
      competing.on_shutdown();

      // Cancel a published but unread frame across rapid hide/re-entry.
      send_ddp(packet(0, first_rgb, 3, true));
      drain();
      ddp.Hide();
      ddp.SetVisibleServices(true, ddp.advance());
      ddp.Render(*this);
      ddp_valid &= std::all_of(this->framebuffer_.begin(), this->framebuffer_.end(),
                              [](uint8_t value) { return value == 0; });
      ddp.loop();
      send_ddp(packet(0, nullptr, 0, true));
      drain();
      ddp.Render(*this);
      ddp_valid &= std::all_of(this->framebuffer_.begin(), this->framebuffer_.end(),
                              [](uint8_t value) { return value == 0; });

      // Drop both unpublished assembly bytes and queued input on hide/re-entry.
      send_ddp(packet(0, first_rgb, 3, false));
      drain();
      send_ddp(packet(9, latest_rgb, 3, true));
      this->content_controller_->HideBaseContent(ddp.advance());
      wake_request_take();
      ddp.loop();
      ddp_valid &= !wake_request_take();
      ddp_valid &= !ddp.active() && ddp.fd() == -1 && ddp.ReadyToShow();
      send_ddp(packet(12, latest_rgb, 3, true));  // Hidden port has no listener.
      render_ddp();
      ddp_valid &= ddp.fd() == -1;
      ddp.loop();
      drain();
      render_ddp();
      ddp_valid &= std::all_of(this->framebuffer_.begin(), this->framebuffer_.end(),
                              [](uint8_t value) { return value == 0; });
      send_ddp(packet(0, nullptr, 0, true));
      drain();
      render_ddp();
      ddp_valid &= std::all_of(this->framebuffer_.begin(), this->framebuffer_.end(),
                              [](uint8_t value) { return value == 0; });
      send_ddp(packet(0, latest_rgb, 3, true));
      drain();
      ddp.close_listener();  // Force a runtime receive error without test hooks in production.
      wake_request_take();
      ddp.loop();
      ddp_valid &= !wake_request_take();
      const uint32_t failed_at_ms = ddp.now();
      ddp_valid &= ddp.active() && ddp.fd() == -1 &&
                   ddp.status_has_warning() && !ddp.is_failed();
      ddp.loop();
      ddp_valid &= ddp.fd() == -1;
      render_ddp();
      ddp_valid &= std::equal(latest_rgb, latest_rgb + 3, this->framebuffer_.begin());
      const auto retained_frame = this->framebuffer_;
      ddp.advance(999 - (ddp.now() - failed_at_ms));
      ddp.loop();
      ddp_valid &= ddp.fd() == -1 && ddp.status_has_warning();
      ddp.advance(1);
      ddp.loop();
      const bool reopened = ddp.fd() >= 0 && !ddp.status_has_warning();
      if (!reopened)
        std::printf("render test: FAILED DDP listener did not recover after 1s\n");
      ddp_valid &= reopened;
      render_ddp();
      ddp_valid &= this->framebuffer_ == retained_frame;
      send_ddp(packet(0, first_rgb, 3, true));
      drain();
      render_ddp();
      auto recovered_frame = retained_frame;
      std::copy_n(first_rgb, 3, recovered_frame.begin());
      ddp_valid &= this->framebuffer_ == recovered_frame;
      this->content_controller_->HideBaseContent(ddp.advance());
      ddp.on_shutdown();
      ddp.loop();
      ddp_valid &= !ddp.active() && ddp.fd() == -1 && !ddp.status_has_warning();

      // Exercise the real application policy with the real renderer and UDP
      // receiver. The panel copies borrowed frames before the renderer reuses them.
      struct RecordingPanel final : pixoo::PanelPort {
        explicit RecordingPanel(TestDdpDashboard &dashboard) : ddp(dashboard) {}
        TestDdpDashboard &ddp;
        bool powered{false};
        bool initialize_ok{true};
        bool valid_frames{true};
        bool expect_hidden{false};
        bool hidden_at_present{false};
        bool forced{false};
        float brightness{0};
        size_t brightness_calls{0};
        size_t presents{0};
        std::vector<uint8_t> pixels;
        void SetPower(bool on) override { powered = on; }
        bool Initialize() override { return powered && initialize_ok; }
        void SetBrightness(float value) override {
          brightness = value;
          ++brightness_calls;
        }
        bool Present(pixoo::FrameView frame, bool force) override {
          ++presents;
          forced = force;
          if (expect_hidden) hidden_at_present = !ddp.active();
          if (frame.data == nullptr || frame.size != pixoo::ddp::kFrameBytes) {
            valid_frames = false;
            return false;
          }
          pixels.assign(frame.data, frame.data + frame.size);
          return true;
        }
      } panel(ddp);
      bool app_valid = true;
      const auto check_app = [&](bool condition, const char *what) {
        if (!condition) {
          std::printf("render test: FAILED DDP application %s\n", what);
          app_valid = false;
        }
      };
      pixoo::FirmwareAppConfig config;
      config.cold_init_delay_ms = 0;
      config.repower_delay_ms = 0;
      config.boot_animation_ms = 0;
      // Observe update ordering without substituting any rendering behavior.
      struct ObservedRenderer final : pixoo::RenderPort {
        ObservedRenderer(pixoo::RenderPort &renderer, TestDdpDashboard &dashboard)
            : real(renderer), ddp(dashboard) {}
        pixoo::RenderPort &real;
        TestDdpDashboard &ddp;
        bool hidden_before_update{false};
        bool ResolveDashboard(const std::string &id,
                              pixoo::DashboardSelection *selection) override {
          return real.ResolveDashboard(id, selection);
        }
        pixoo::FrameView RenderBootAnimation(uint32_t elapsed) override {
          return real.RenderBootAnimation(elapsed);
        }
        pixoo::FrameView RenderFirmwareUpdate() override {
          hidden_before_update = !ddp.active();
          return real.RenderFirmwareUpdate();
        }
        uint32_t NotificationMinVisibleMs(const pixoo::Notification &note) override {
          return real.NotificationMinVisibleMs(note);
        }
        void HideBaseContent(uint32_t now) override { real.HideBaseContent(now); }
        void ReleaseOverlayResources() override { real.ReleaseOverlayResources(); }
        bool RenderContent(uint32_t now, const std::string &id,
                           const pixoo::TimingSnapshot &timing,
                           const pixoo::Overlay *overlay,
                           uint32_t elapsed, bool visible, bool frozen, bool base,
                           bool composite, pixoo::FrameView *frame) override {
          return real.RenderContent(now, id, timing, overlay, elapsed,
                                    visible, frozen, base, composite, frame);
        }
      } renderer(*this->content_controller_, ddp);
      pixoo::FirmwareApp app(panel, renderer, nullptr, nullptr, nullptr, config);
      const auto tick = [&](uint32_t elapsed_ms = 0) {
        app.Tick(ddp.advance(elapsed_ms));
      };
      const auto black_panel = [&]() {
        return panel.pixels.size() == pixoo::ddp::kFrameBytes &&
               std::all_of(panel.pixels.begin(), panel.pixels.end(),
                           [](uint8_t value) { return value == 0; });
      };
      check_app(app.Start(ddp.advance(), {true, 1.0f}, "__ddp"), "startup");
      check_app(!ddp.active() && ddp.fd() == -1 && panel.presents == 0,
                "does not receive before initialization");
      tick();  // Initialize; zero-duration boot still has its own lifecycle tick.
      check_app(app.phase() == pixoo::FirmwareApp::Phase::kBootAnimation &&
                    !ddp.active(), "boot hides receiver");
      tick();
      check_app(app.phase() == pixoo::FirmwareApp::Phase::kRunning &&
                    ddp.active() && black_panel(), "running enters black");
      ddp.loop();
      const bool app_listener_ready = ddp.fd() >= 0;
      check_app(app_listener_ready, "UDP setup (check port 4048 occupancy)");
      if (app_listener_ready) {
        std::vector<uint8_t> app_expected(pixoo::ddp::kFrameBytes, 0);
        const size_t tail = app_expected.size() - 3;
        const auto push_tail = [&](const uint8_t *rgb) {
          const auto datagram = packet(tail, rgb, 3, true);
          check_app(send_packet(datagram.data(), datagram.size()), "UDP send");
          drain();
          std::copy_n(rgb, 3, app_expected.begin() + tail);
        };
        const auto tail_matches = [&]() {
          return panel.pixels.size() == app_expected.size() &&
                 std::equal(app_expected.begin() + tail, app_expected.end(),
                            panel.pixels.begin() + tail);
        };
        size_t count = panel.presents;
        const size_t before_receive_render_calls = ddp.render_calls;
        push_tail(first_rgb);
        check_app(panel.presents == count && black_panel() &&
                      ddp.render_calls == before_receive_render_calls,
                  "receive does not render or present");
        tick(32);
        check_app(panel.presents == count, "33ms cadence waits");
        tick(1);
        check_app(panel.presents == ++count && panel.pixels == app_expected,
                  "33ms cadence presents published image");
        push_tail(first_rgb);
        push_tail(latest_rgb);
        push_tail(first_rgb);
        push_tail(latest_rgb);
        check_app(panel.presents == count, "rapid PUSH does not present");
        tick(99);  // Three deadlines passed; exactly one latest frame is due.
        check_app(panel.presents == ++count && panel.pixels == app_expected,
                  "missed deadlines present latest once");
        tick();
        tick(32);
        check_app(panel.presents == count, "no queued presentation burst");
        tick(1);
        check_app(panel.presents == ++count && panel.pixels == app_expected,
                  "cadence resumes after missed deadlines");

        const size_t light_calls = panel.brightness_calls;
        app.SetUserLight({true, 0.25f}, ddp.now());
        tick();
        check_app(panel.brightness == 0.25f && panel.brightness_calls > light_calls &&
                      panel.pixels == app_expected, "brightness port leaves payload raw");

        pixoo::NotificationRequest note;
        note.notification = pixoo::Notification{"Live", pixoo::Severity::kInfo};
        note.requested_duration_ms = 100;
        const uint32_t note_duration = std::max(
            note.requested_duration_ms,
            this->content_controller_->NotificationMinVisibleMs(note.notification));
        check_app(app.Notify(note, ddp.now()), "enqueue notification");
        tick();
        check_app(app.notification_visible() && ddp.active() && tail_matches(),
                  "notification keeps base live");
        push_tail(first_rgb);
        tick(33);
        check_app(tail_matches(), "notification refreshes incoming pixels");
        check_app(app.React(pixoo::Reaction::kLaughing, ddp.now()) &&
                      app.Notify(note, ddp.now()), "enqueue reaction then notification");
        tick(note_duration - 33);
        check_app(app.overlay_visible() && app.current_overlay() != nullptr &&
                      app.current_overlay()->tag == pixoo::OverlayTag::kReaction &&
                      ddp.active() && ddp.fd() >= 0, "reaction keeps listener open");
        const size_t frozen_render_calls = ddp.render_calls;
        count = panel.presents;
        push_tail(first_rgb);
        push_tail(latest_rgb);
        check_app(panel.presents == count && ddp.render_calls == frozen_render_calls,
                  "frozen reception does not render or present");
        tick(33);
        check_app(ddp.render_calls == frozen_render_calls,
                  "reaction does not render base");
        // No further UDP drain: the resumed pixels must have arrived while frozen.
        tick(pixoo::ReactionVisibleDurationMs(pixoo::Reaction::kLaughing) - 33);
        check_app(app.notification_visible() && tail_matches() &&
                      ddp.render_calls == frozen_render_calls + 1,
                  "reaction to notification resumes latest received image");
        tick(note_duration);
        check_app(app.overlay_queue_size() == 0 && panel.pixels == app_expected,
                  "notification to base has no stale queue");

        const auto hidden_black = [&]() {
          ddp.Render(*this);
          return std::all_of(this->framebuffer_.begin(), this->framebuffer_.end(),
                             [](uint8_t value) { return value == 0; });
        };
        const auto queue_tail = [&]() {
          const auto datagram = packet(tail, first_rgb, 3, true);
          check_app(send_packet(datagram.data(), datagram.size()), "queued UDP send");
        };
        app.StopwatchStart(ddp.now());
        tick();
        check_app(ddp.active() && ddp.fd() >= 0 && tail_matches(),
                  "timing banner keeps reception and dashboard pixels");
        queue_tail();
        drain();  // Publish a frame that the dashboard has not drawn yet.
        queue_tail();  // Leave another datagram queued in the socket.
        app.TimingShow(ddp.now());
        tick();
        ddp.loop();
        check_app(!ddp.active() && ddp.fd() == -1 && panel.pixels != app_expected,
                  "full-screen stopwatch closes listener and replaces base");
        queue_tail();
        app.TimingMinimize(ddp.now());
        tick();
        check_app(ddp.active() && tail_matches(),
                  "minimizing resumes with the last drawn image");
        ddp.loop();
        drain();
        app.TimingStop(ddp.now());
        tick();
        check_app(ddp.fd() >= 0 && panel.pixels == app_expected,
                  "resume drops queued and unread frames from before cover");

        app.StopwatchStart(ddp.now());
        app.TimingShow(ddp.now());
        tick();
        ddp.loop();
        app.SelectDashboard("__lifecycle_first");
        tick();
        check_app(!ddp.active() && ddp.fd() == -1 && !hidden_black(),
                  "selection under cover retains DDP frame without reopening listener");
        app.TimingStop(ddp.now());
        tick();
        ddp.loop();
        check_app(!ddp.active() && ddp.fd() == -1 && hidden_black(),
                  "ready replacement on uncover clears DDP without restarting it");
        app.SelectDashboard("__ddp");
        tick();
        ddp.loop();
        push_tail(latest_rgb);
        tick(33);

        queue_tail();
        app.SelectDashboard("__lifecycle_first");
        tick();
        check_app(!ddp.active() && hidden_black(), "switch away hides and clears published image");
        ddp.loop();
        check_app(ddp.fd() == -1 && hidden_black(), "switch away main service closes listener without publishing queued image");
        app.SelectDashboard("__ddp");
        tick();
        check_app(ddp.active() && black_panel() && ddp.fd() == -1,
                  "reentry resets black before receiver loop");
        ddp.loop();
        check_app(ddp.fd() >= 0, "reentry opens listener");
        push_tail(latest_rgb);
        tick(33);
        check_app(tail_matches(), "reentry receives live pixels");

        queue_tail();
        app.SetUserLight({false, 0.25f}, ddp.now());
        count = panel.presents;
        check_app(app.phase() == pixoo::FirmwareApp::Phase::kOff && !panel.powered &&
                      !ddp.active() && hidden_black(), "off hides and clears published image");
        ddp.loop();
        check_app(ddp.fd() == -1 && hidden_black(), "off main service closes listener without publishing queued image");
        tick(33);
        check_app(panel.presents == count, "off suppresses presentation");
        check_app(app.Notify(note, ddp.now()), "off notification wake");
        tick();
        tick();
        ddp.loop();
        check_app(app.notification_visible() && panel.powered && !ddp.active() &&
                      ddp.fd() == -1, "temporary wake never opens base receiver");
        app.ClearOverlayQueue(ddp.now());
        check_app(app.phase() == pixoo::FirmwareApp::Phase::kOff && !panel.powered,
                  "temporary wake restores off");
        app.SelectDashboard("__lifecycle_first");
        app.SelectDashboard("__ddp");
        tick();
        ddp.loop();
        check_app(!ddp.active() && ddp.fd() == -1, "off selection stays hidden");
        panel.initialize_ok = false;
        app.SetUserLight({true, 0.25f}, ddp.now());
        tick();
        check_app(panel.powered && app.phase() == pixoo::FirmwareApp::Phase::kWaitingInit &&
                      !ddp.active(), "selection waits for powered initialization");
        panel.initialize_ok = true;
        tick();
        check_app(app.phase() == pixoo::FirmwareApp::Phase::kRunning && !ddp.active(),
                  "selection waits for running render");
        tick();
        check_app(ddp.active() && black_panel(), "off selection enters reset black");
        ddp.loop();
        check_app(ddp.fd() >= 0, "repower listener opens");
        push_tail(latest_rgb);
        tick(33);

        queue_tail();
        panel.expect_hidden = true;
        count = panel.presents;
        check_app(app.BeginFirmwareUpdate(ddp.now()) && panel.presents == count + 1 &&
                      panel.forced && panel.hidden_at_present && renderer.hidden_before_update &&
                      hidden_black(),
                  "update hides receiver before rendering and force-presents");
        ddp.loop();
        check_app(ddp.fd() == -1 && hidden_black(),
                  "update main service closes listener without publishing queued image");
        const auto update_frame = this->content_controller_->RenderFirmwareUpdate();
        check_app(update_frame.data != nullptr && update_frame.size == panel.pixels.size() &&
                      std::equal(panel.pixels.begin(), panel.pixels.end(), update_frame.data) &&
                      panel.presents == count + 1,
                  "application presents the real update frame");
        check_app(app.phase() == pixoo::FirmwareApp::Phase::kRunning,
                  "update preserves existing lifecycle phase");
        panel.expect_hidden = false;
        app.ResumeFirmwareUpdate(ddp.now());
        tick();
        check_app(ddp.active() && black_panel(), "post-update tick rebuilds base");
      }
      check_app(panel.valid_frames, "valid synchronous frame copies");
      app.SetUserLight({false, 0.25f}, ddp.now());
      this->content_controller_->HideBaseContent(ddp.advance());
      if (!app_valid) ++failures;
      else std::printf("render test: ok DDP application lifecycle and scheduling\n");
    } else {
      std::printf("render test: FAILED DDP UDP setup (listener=%d, sender=%d); "
                  "check whether port 4048 is occupied\n", ddp.fd(), sender);
      ddp_valid = false;
    }
    ddp.on_shutdown();
    this->content_controller_->HideBaseContent(ddp.advance());
    if (sender >= 0) ::close(sender);
    if (!ddp_valid) {
      std::printf("render test: FAILED DDP readiness, lifecycle, or UDP rendering\n");
      ++failures;
    } else {
      std::printf("render test: ok DDP readiness, lifecycle, and UDP rendering\n");
    }

    bool now_playing_lifecycle_valid = this->now_playing_source_ != nullptr &&
        this->now_playing_dashboard_ != nullptr;
    if (now_playing_lifecycle_valid) {
      auto &source = *this->now_playing_source_;
      auto &dashboard = *this->now_playing_dashboard_;
      const auto shows = source.eligible_true_count();
      const auto hides = source.eligible_false_count();
      pixoo64::content::ContentController controller;
      controller.add_dashboard(&dashboard);
      controller.setup();
      const auto render = [&](uint32_t now, const pixoo::TimingSnapshot &timing) {
        pixoo::FrameView frame;
        return controller.RenderContent(now, dashboard.id(), timing, nullptr, 0,
            true, false, true, false, &frame) && frame.valid();
      };
      pixoo::TimingSnapshot timing{pixoo::TimingKind::kTimer,
          pixoo::TimingPhase::kRunning, 1000, 1000, true};
      using PreparationState = pixoo64::dashboard::Dashboard::PreparationState;
      StaticNowPlayingSource::SetCurrentRenderTime(17800);  // Disconnected.
      now_playing_lifecycle_valid &=
          dashboard.GetPreparationState() == PreparationState::kShowLoaderNow;
      StaticNowPlayingSource::SetCurrentRenderTime(14500);  // Waiting for metadata.
      now_playing_lifecycle_valid &=
          dashboard.GetPreparationState() == PreparationState::kShowLoaderNow && render(1, timing) &&
          source.eligible_true_count() == shows + 1;
      timing.minimized = false;
      now_playing_lifecycle_valid &= render(2, timing) &&
          source.eligible_false_count() == hides + 1;
      StaticNowPlayingSource::SetCurrentRenderTime(0);  // Ready with artwork.
      now_playing_lifecycle_valid &= render(3, timing) &&
          source.eligible_true_count() == shows + 1;
      const auto copies = source.copy_count();
      timing.minimized = true;
      now_playing_lifecycle_valid &= render(4, timing) &&
          source.eligible_true_count() == shows + 2 && source.copy_count() == copies + 1;
      timing.minimized = false;
      now_playing_lifecycle_valid &= render(5, timing) && render(6, timing) &&
          source.eligible_true_count() == shows + 2 &&
          source.eligible_false_count() == hides + 2 && source.last_eligibility_ms() == 5;
      timing.minimized = true;
      now_playing_lifecycle_valid &= render(7, timing) &&
          source.eligible_true_count() == shows + 3 && source.last_eligibility_ms() == 7 &&
          source.copy_count() == copies + 1;
      controller.HideBaseContent(8);
      now_playing_lifecycle_valid &= source.eligible_false_count() == hides + 3;
    }
    if (!now_playing_lifecycle_valid) {
      std::printf("render test: FAILED now-playing source lifecycle\n");
      ++failures;
    }

    // "I Love you" occupies exactly the reported 60px width only when the
    // first glyph's separate 2px x offset is omitted. Its full advance is 62px,
    // so it must move to expose the clipped final column.
    bool marquee_boundary_valid = this->now_playing_dashboard_ != nullptr &&
        this->render_frame_(50000, "now_playing", nullptr, 0, true);
    if (marquee_boundary_valid) {
      FinishPlaceholder(*this->now_playing_dashboard_);
      marquee_boundary_valid = this->render_frame_(50000, "now_playing", nullptr, 0, true);
    }
    std::vector<uint8_t> marquee_boundary_start;
    if (marquee_boundary_valid)
      marquee_boundary_start = this->framebuffer_;
    marquee_boundary_valid =
        marquee_boundary_valid &&
        this->render_frame_(50980, "now_playing", nullptr, 0, true);
    if (marquee_boundary_valid) {
      constexpr size_t kTitleStart = 45u * 64u * 3u;
      constexpr size_t kTitleEnd = 53u * 64u * 3u;
      marquee_boundary_valid =
          !std::equal(marquee_boundary_start.begin() + kTitleStart,
                      marquee_boundary_start.begin() + kTitleEnd,
                      this->framebuffer_.begin() + kTitleStart);
    }
    if (!marquee_boundary_valid) {
      std::printf("render test: FAILED now-playing marquee width boundary\n");
      ++failures;
    }
    this->content_controller_->HideBaseContent(50981);

    struct GateDashboard final : pixoo64::dashboard::Dashboard {
      explicit GateDashboard(Color color) : color(color) {}
      bool available() const override { return true; }
      void Prepare(uint32_t) override { ++prepare_count; }
      void CancelPreparation(uint32_t) override { ++cancel_count; }
      PreparationState GetPreparationState() const override {
        if (unavailable)
          return PreparationState::kUnavailable;
        return ready ? PreparationState::kReady : PreparationState::kPreparing;
      }
      bool HasPresentation() const override { return has_presentation; }
      bool requires_microphone() const override { return uses_microphone; }
      void SetVisibleServices(bool enabled, uint32_t) override { services = enabled; }
      void OnShow(uint32_t) override { ++show_count; }
      void OnHide(uint32_t) override { ++hide_count; }
      void Tick(uint32_t) override {
        ++tick_count;
        if (invalidate_on_tick)
          has_presentation = false;
      }
      void Render(display::Display &display) const override {
        display.fill(color);
      }
      Color color;
      bool ready{true};
      bool has_presentation{true};
      bool invalidate_on_tick{false};
      bool unavailable{false};
      bool uses_microphone{false};
      bool services{false};
      int prepare_count{0};
      int cancel_count{0};
      int show_count{0};
      int hide_count{0};
      int tick_count{0};
    } outgoing(Color(18, 42, 96)), waiting(Color(31, 112, 68)),
        pending_replacement(Color(88, 36, 116)), cold(Color(72, 72, 72));
    outgoing.set_id("__prepare_outgoing");
    waiting.set_id("__prepare_waiting");
    pending_replacement.set_id("__prepare_replacement");
    cold.set_id("__prepare_cold");
    waiting.set_label("Forecast");
    cold.set_label("Forecast");
    pending_replacement.set_label("Landscape");
    waiting.ready = false;
    pending_replacement.ready = false;
    cold.ready = false;
    this->content_controller_->add_dashboard(&outgoing);
    this->content_controller_->add_dashboard(&waiting);
    this->content_controller_->add_dashboard(&pending_replacement);
    this->content_controller_->add_dashboard(&cold);
    const auto render_preparation = [this](uint32_t now_ms, const char *id) {
      StaticWeatherSource::SetCurrentRenderTime(now_ms);
      StaticNowPlayingSource::SetCurrentRenderTime(now_ms);
      pixoo::FrameView frame;
      const bool rendered = this->content_controller_->RenderContent(
          now_ms, id, {}, nullptr, 0, true, false, true, false, &frame);
      if (!rendered || !frame.valid() || frame.size != this->framebuffer_.size())
        return false;
      std::memcpy(this->framebuffer_.data(), frame.data, frame.size);
      return true;
    };
    const auto is_solid = [this](Color color) {
      for (size_t i = 0; i < this->framebuffer_.size(); i += 3) {
        if (this->framebuffer_[i] != color.r ||
            this->framebuffer_[i + 1] != color.g ||
            this->framebuffer_[i + 2] != color.b)
          return false;
      }
      return true;
    };
    constexpr int kLoadEdgeDepth = 5;
    constexpr int kLoadTitleY = 20;
    constexpr int kLoadLabelY = 37;
    constexpr int kLoadTextEndY = 47;
    const auto is_global_loading = [this](const std::vector<uint8_t> &pixels) {
      if (pixels.size() != this->framebuffer_.size())
        return false;
      std::array<int, kLoadEdgeDepth> edge_peaks{};
      bool title = false, label = false;
      for (int y = 0; y < pixoo::kHeight; ++y) {
        for (int x = 0; x < pixoo::kWidth; ++x) {
          const size_t i = (y * pixoo::kWidth + x) * 3;
          const int peak = std::max({pixels[i], pixels[i + 1], pixels[i + 2]});
          if (peak == 0)
            continue;
          const int depth = std::min({x, y, pixoo::kWidth - 1 - x, pixoo::kHeight - 1 - y});
          if (depth < kLoadEdgeDepth) {
            edge_peaks[depth] = std::max(edge_peaks[depth], peak);
          } else if (x >= 8 && x < 56 && y >= kLoadTitleY && y < kLoadTextEndY) {
            (y < kLoadLabelY ? title : label) = true;
          } else {
            return false;
          }
        }
      }
      return edge_peaks.front() >= 190 && edge_peaks.front() <= 199 &&
             edge_peaks.back() > 0 && title && label;
    };
    const auto same_loading_text = [](const std::vector<uint8_t> &a,
                                      const std::vector<uint8_t> &b,
                                      int top, int end) {
      if (a.size() != pixoo::kFramePayloadBytes || a.size() != b.size())
        return false;
      for (int y = top; y < end; ++y) {
        const size_t offset = (y * pixoo::kWidth + kLoadEdgeDepth) * 3;
        if (std::memcmp(a.data() + offset, b.data() + offset,
                        (pixoo::kWidth - 2 * kLoadEdgeDepth) * 3) != 0)
          return false;
      }
      return true;
    };
    this->content_controller_->HideBaseContent(2000);
    bool preparation_valid =
        render_preparation(2001, "__prepare_outgoing") &&
        is_solid(outgoing.color) &&
        render_preparation(2002, "__prepare_waiting") &&
        is_solid(outgoing.color) && outgoing.hide_count == 0 &&
        waiting.prepare_count == 1 && waiting.show_count == 0;
    waiting.ready = true;
    preparation_valid &= render_preparation(2003, "__prepare_waiting") &&
                         is_solid(waiting.color) && outgoing.hide_count == 1 &&
                         waiting.show_count == 1;
    preparation_valid &= render_preparation(2004, "__prepare_replacement") &&
                         is_solid(waiting.color) &&
                         pending_replacement.prepare_count == 1;
    preparation_valid &= render_preparation(2005, "__prepare_cold") &&
                         pending_replacement.cancel_count == 1 &&
                         cold.prepare_count == 1;
    this->content_controller_->HideBaseContent(2006);
    preparation_valid &= cold.cancel_count == 1;
    preparation_valid &= render_preparation(2007, "__prepare_cold") &&
                         is_global_loading(this->framebuffer_);
    const std::vector<uint8_t> first_loading_frame = this->framebuffer_;
    preparation_valid &= render_preparation(2073, "__prepare_cold") &&
                         is_global_loading(this->framebuffer_) &&
                         same_loading_text(first_loading_frame, this->framebuffer_,
                                           kLoadTitleY, kLoadTextEndY) &&
                         this->framebuffer_ != first_loading_frame;

    this->content_controller_->HideBaseContent(2080);
    outgoing.has_presentation = true;
    outgoing.invalidate_on_tick = false;
    waiting.ready = false;
    preparation_valid &= render_preparation(2081, "__prepare_outgoing");
    outgoing.invalidate_on_tick = true;
    const int waiting_cancel_before_loss = waiting.cancel_count;
    preparation_valid &=
        render_preparation(2082, "__prepare_waiting") &&
        waiting.cancel_count == waiting_cancel_before_loss &&
        waiting.show_count == 1 && this->framebuffer_ == first_loading_frame;
    waiting.ready = true;
    preparation_valid &= render_preparation(2083, "__prepare_waiting") &&
                         is_solid(waiting.color) && waiting.show_count == 2;

    this->content_controller_->HideBaseContent(2090);
    outgoing.has_presentation = true;
    outgoing.invalidate_on_tick = false;
    waiting.ready = false;
    pending_replacement.ready = false;
    preparation_valid &=
        render_preparation(2091, "__prepare_outgoing") &&
        render_preparation(2092, "__prepare_waiting");
    const int waiting_cancel_before_reaction = waiting.cancel_count;
    const int replacement_prepare_before_reaction =
        pending_replacement.prepare_count;
    const int outgoing_hide_before_reaction = outgoing.hide_count;
    pixoo::Overlay reaction_overlay{};
    reaction_overlay.tag = pixoo::OverlayTag::kReaction;
    pixoo::FrameView reaction_frame;
    preparation_valid &= this->content_controller_->RenderContent(
        2093, "__prepare_replacement", {}, &reaction_overlay, 0, true,
        true, false, false, &reaction_frame);
    preparation_valid &=
        waiting.cancel_count == waiting_cancel_before_reaction + 1 &&
        pending_replacement.prepare_count ==
            replacement_prepare_before_reaction + 1 &&
        outgoing.hide_count == outgoing_hide_before_reaction;
    const auto frozen_reaction = [&](uint32_t now_ms) {
      return this->content_controller_->RenderContent(now_ms, pending_replacement.id(), {},
          &reaction_overlay, 250, true, true, false, true, &reaction_frame) &&
          reaction_frame.valid();
    };
    if (frozen_reaction(2094)) {
      const std::vector<uint8_t> frozen_pixels(reaction_frame.data,
                                               reaction_frame.data + reaction_frame.size);
      preparation_valid &= frozen_reaction(5093) &&
          std::equal(frozen_pixels.begin(), frozen_pixels.end(), reaction_frame.data) &&
          outgoing.hide_count == outgoing_hide_before_reaction;
    } else {
      preparation_valid = false;
    }
    preparation_valid &= render_preparation(5094, pending_replacement.id().c_str()) &&
                         outgoing.hide_count == outgoing_hide_before_reaction + 1;
    this->content_controller_->HideBaseContent(5095);
    if (!preparation_valid) {
      std::printf("render test: FAILED generic dashboard preparation\n");
      ++failures;
    }

    if (this->now_playing_source_ != nullptr && this->now_playing_dashboard_ != nullptr) {
      using namespace pixoo::now_playing;
      struct HandoffSource final : NowPlayingSource {
        NowPlayingData Data() const override { return current; }
        NowPlayingSnapshot ReadSnapshot() const override {
          ++reads;
          const NowPlayingSnapshot snapshot{current, settled};
          if (replace_after_read) {
            current = replacement;
            replace_after_read = false;
            if (evict_before_copy)
              slot_revision = replacement.artwork_revision;
          }
          return snapshot;
        }
        void SetArtworkEligible(bool eligible, uint32_t) override {
          eligibility.push_back(eligible);
        }
        bool CopyArtwork(uint64_t identity, uint32_t revision, uint16_t *pixels,
                         size_t count) const override {
          ++copies;
          if (identity != current.artwork_identity || revision != slot_revision ||
              count != kNowPlayingArtworkPixelCount)
            return false;
          std::fill_n(pixels, count, revision == 1 ? 0xf800 : 0x001f);
          // The renderer owns the pixels after the synchronous copy; the source
          // can recycle the slot as soon as the copy returns.
          slot_revision = 0;
          return true;
        }
        mutable NowPlayingData current{};
        NowPlayingData replacement{};
        mutable bool replace_after_read{false};
        bool evict_before_copy{false};
        bool settled{true};
        mutable uint32_t slot_revision{0};
        mutable int reads{0};
        mutable int copies{0};
        std::vector<bool> eligibility;
      } source;
      auto &dashboard = *this->now_playing_dashboard_;
      const auto make_track = [](const char *title, uint32_t revision) {
        NowPlayingData data{};
        data.source_state = NowPlayingSourceState::kReady;
        data.playback_state = PlaybackState::kPlaying;
        data.media_identity = revision;
        data.title.size = std::strlen(title);
        std::memcpy(data.title.bytes, title, data.title.size);
        data.artwork_known = true;
        data.has_artwork_identity = true;
        data.artwork_identity = 1;  // A reused identity still requires the correct revision.
        data.artwork_availability = ArtworkAvailability::kReady;
        data.artwork_revision = revision;
        return data;
      };
      const auto a = make_track("FIRST", 1);
      const auto b = make_track("SECOND", 2);
      source.replacement = b;
      source.replacement.artwork_availability = ArtworkAvailability::kPending;
      source.current = a;
      source.slot_revision = 1;
      dashboard.set_source(&source);
      const auto render_music = [&](uint32_t now) {
        return render_preparation(now, dashboard.id().c_str());
      };
      bool valid = render_music(10);
      const auto first_pair = this->framebuffer_;
      valid &= first_pair[0] == 255 && first_pair[1] == 0 && first_pair[2] == 0;
      this->content_controller_->HideBaseContent(11);
      source.current = a;
      source.slot_revision = 1;
      source.replace_after_read = true;
      const int before_reads = source.reads;
      const int before_copies = source.copies;
      valid &= render_preparation(20, outgoing.id().c_str()) &&
               render_music(21) && this->framebuffer_ == first_pair &&
               source.reads == before_reads + 1 && source.copies == before_copies + 1 &&
               source.slot_revision == 0 && !outgoing.services &&
               source.eligibility == std::vector<bool>{true, false, true};
      valid &= render_music(22) && this->framebuffer_ == first_pair &&
               source.reads == before_reads + 2 && source.copies == before_copies + 1;

      const auto pending = source.replacement;
      auto unknown = pending;
      unknown.artwork_known = false;
      unknown.has_artwork_identity = false;
      unknown.artwork_identity = 0;
      unknown.artwork_availability = ArtworkAvailability::kNone;
      // Once visible, retain the previous cover and text through each unresolved sample.
      source.current = unknown;
      valid &= render_music(23) && this->framebuffer_ == first_pair &&
               render_music(625) && this->framebuffer_ == first_pair;
      source.current = pending;
      valid &= render_music(626) && this->framebuffer_ == first_pair;
      source.current = b;  // Nominally ready, but the slot was recycled.
      valid &= render_music(627) && this->framebuffer_ == first_pair &&
               render_music(1327) && this->framebuffer_ == first_pair;
      source.slot_revision = 2;
      valid &= render_music(1328) && this->framebuffer_ == first_pair && render_music(2028);
      const auto second_pair = this->framebuffer_;
      this->content_controller_->HideBaseContent(2029);
      source.slot_revision = 2;
      valid &= render_music(2030) && this->framebuffer_ == second_pair &&
               second_pair[0] == 0 && second_pair[1] == 0 && second_pair[2] == 255;
      this->content_controller_->HideBaseContent(2031);

      // Compare all pixels against the shared Loading renderer for the same
      // label and elapsed preparation time, including the animated edge.
      cold.set_label(dashboard.label());
      valid &= render_preparation(2100, cold.id().c_str());
      const auto named_loading_start = this->framebuffer_;
      valid &= render_preparation(2166, cold.id().c_str());
      const auto named_loading_later = this->framebuffer_;
      valid &= is_global_loading(named_loading_start) && is_global_loading(named_loading_later) &&
               same_loading_text(first_loading_frame, named_loading_start, kLoadTitleY, kLoadLabelY) &&
               !same_loading_text(first_loading_frame, named_loading_start, kLoadLabelY, kLoadTextEndY) &&
               named_loading_start != named_loading_later;
      this->content_controller_->HideBaseContent(2167);
      cold.set_label("Forecast");

      // Model replay completion by a marker (warm) or quiet timer (cold).
      for (const bool with_end : {true, false}) {
        const uint32_t start = with_end ? 5201 : 6201;
        NowPlayingMetadataPolicy policy;
        const uint32_t replay_at = start - 60;
        policy.Reset(true, 1, true, replay_at, &source.current);
        policy.OnPlaybackState(PlaybackState::kPlaying, replay_at, nullptr);
        policy.OnTitle("SECOND", 6, replay_at);
        source.settled = with_end;
        if (with_end) {
          valid &= policy.ForcePublish(start - 1, &source.current) &&
                   render_preparation(start - 1, outgoing.id().c_str()) && outgoing.services;
        }
        const int copies = source.copies;
        valid &= render_music(start) && this->framebuffer_ == named_loading_start && !outgoing.services;
        if (!with_end) {
          source.settled = true;
          valid &= policy.PublishIfDue(replay_at + NowPlayingMetadataPolicy::kQuietWindowMs,
                                       &source.current);
        }
        valid &= !source.current.artwork_known && render_music(start + 66) &&
                 this->framebuffer_ == named_loading_later && source.copies == copies;
        policy.OnArtworkIdentity(true, b.artwork_identity, start + 67);
        const uint32_t settled_at = start + 67 + NowPlayingMetadataPolicy::kQuietWindowMs;
        valid &= policy.PublishIfDue(settled_at, &source.current) &&
                 source.current.artwork_availability == ArtworkAvailability::kPending &&
                 render_music(settled_at) && is_global_loading(this->framebuffer_) &&
                 source.copies == copies;
        valid &= policy.CompleteArtwork(source.current.artwork_identity, source.current.artwork_revision,
                                        true, settled_at + 1, &source.current);
        source.slot_revision = source.current.artwork_revision;
        valid &= render_music(settled_at + 1) && !is_global_loading(this->framebuffer_) &&
                 this->framebuffer_[0] == (source.current.artwork_revision == 1 ? 255 : 0) &&
                 this->framebuffer_[2] == (source.current.artwork_revision == 1 ? 0 : 255) &&
                 source.copies == copies + 1;
        this->content_controller_->HideBaseContent(settled_at + 2);
      }

      source.current = a;
      source.slot_revision = 1;
      source.replace_after_read = true;
      source.evict_before_copy = true;
      const int outgoing_hides = outgoing.hide_count;
      const int stale_copies = source.copies;
      valid &= render_preparation(8400, outgoing.id().c_str()) && outgoing.services &&
               render_music(8401) && this->framebuffer_ == named_loading_start && !outgoing.services &&
               outgoing.hide_count == outgoing_hides + 1 && source.copies == stale_copies + 1;
      source.current = a;
      valid &= render_music(8467) && this->framebuffer_ == named_loading_later &&
               outgoing.hide_count == outgoing_hides + 1 && source.copies == stale_copies + 2;
      source.current = b;
      valid &= render_music(8468) && this->framebuffer_ == second_pair && source.copies == stale_copies + 3;
      this->content_controller_->HideBaseContent(8469);

      for (const auto state : {NowPlayingSourceState::kReady, NowPlayingSourceState::kUnconfigured}) {
        source.current = {};
        source.current.source_state = state;
        source.current.playback_state = PlaybackState::kIdle;
        valid &= render_music(8500) && is_global_loading(this->framebuffer_);
        FinishPlaceholder(dashboard);
        valid &= render_music(8500) && !is_global_loading(this->framebuffer_);
        const auto status = this->framebuffer_;
        source.current = unknown;
        valid &= render_music(8501) && this->framebuffer_ == named_loading_start &&
                 this->framebuffer_ != status;
        source.current = pending;
        valid &= render_music(8567) && this->framebuffer_ == named_loading_later;
        source.current = b;
        source.slot_revision = 2;
        valid &= render_music(8568) && this->framebuffer_ == second_pair;
        this->content_controller_->HideBaseContent(8569);
      }

      NowPlayingMetadataPolicy no_cover;
      no_cover.Reset(true, 1, true, 8600, &source.current);
      no_cover.OnPlaybackState(PlaybackState::kPlaying, 8600, nullptr);
      no_cover.OnTitle("SECOND", 6, 8600);
      no_cover.OnArtworkIdentity(false, 0, 8600);  // Explicit empty picture callback.
      const int no_cover_copies = source.copies;
      valid &= no_cover.ForcePublish(8600, &source.current) && source.current.artwork_known &&
               !source.current.has_artwork_identity && render_music(8600) &&
               is_global_loading(this->framebuffer_);
      FinishPlaceholder(dashboard);
      valid &= render_music(8600) && !is_global_loading(this->framebuffer_) && this->framebuffer_ != second_pair &&
               source.copies == no_cover_copies;
      this->content_controller_->HideBaseContent(8601);
      dashboard.set_source(this->now_playing_source_);
      if (!valid) {
        std::printf("render test: FAILED now-playing first title/cover handoff\n");
        ++failures;
      } else {
        std::printf("render test: ok now-playing first title/cover handoff\n");
      }
    }

    // Exercise the real application and renderer across a millis wrap.
    {
      struct HandoffPanel final : pixoo::PanelPort {
        void SetPower(bool) override {}
        bool Initialize() override { return true; }
        void SetBrightness(float) override {}
        bool Present(pixoo::FrameView frame, bool) override {
          pixels.assign(frame.data, frame.data + frame.size);
          return true;
        }
        std::vector<uint8_t> pixels;
      } panel;
      {
        pixoo::FirmwareApp boot_app(panel, *this->content_controller_, nullptr,
                                    nullptr, nullptr, pixoo::FirmwareAppConfig{0, 0, 40});
        bool boot_loading_valid = boot_app.Start(0, {true, 1.0f}, cold.id());
        boot_app.Tick(0);
        boot_app.Tick(1);
        boot_loading_valid &= panel.pixels.size() == first_loading_frame.size() &&
                              !is_global_loading(panel.pixels);
        boot_app.Tick(40);
        boot_loading_valid &= panel.pixels == first_loading_frame;
        this->content_controller_->HideBaseContent(41);
        if (!boot_loading_valid) {
          std::printf("render test: FAILED loading after startup animation\n");
          ++failures;
        }
      }
      struct HandoffMicrophone final : pixoo::MicrophonePort {
        void SetEnabled(bool enabled) override { calls.push_back(enabled); }
        std::vector<bool> calls;
      } microphone;
      outgoing.uses_microphone = true;
      waiting.set_frame_interval_ms(1);
      pixoo::FirmwareApp app(panel, *this->content_controller_, nullptr,
                             &microphone, nullptr, pixoo::FirmwareAppConfig{0, 0, 0});
      constexpr uint32_t start = UINT32_MAX - 1000;
      bool handoff_valid = app.Start(start - 2, {true, 1.0f}, outgoing.id());
      app.Tick(start - 2);
      app.Tick(start - 1);
      const auto outgoing_pixels = panel.pixels;
      const int outgoing_hides = outgoing.hide_count;
      const int waiting_cancels = waiting.cancel_count;
      const int waiting_shows = waiting.show_count;
      handoff_valid &= outgoing.services && outgoing_pixels.size() == this->framebuffer_.size() &&
                       microphone.calls == std::vector<bool>{true};
      app.SelectDashboard(waiting.id());
      app.Tick(start);
      app.Tick(start + 2999u);
      handoff_valid &= microphone.calls == std::vector<bool>{true, false} &&
                       outgoing.services && outgoing.hide_count == outgoing_hides &&
                       panel.pixels == outgoing_pixels && waiting.show_count == waiting_shows;
      app.Tick(start + 3000u);
      const auto waiting_pixels = panel.pixels;
      const int prepare_at_deadline = waiting.prepare_count;
      handoff_valid &= !outgoing.services && outgoing.hide_count == outgoing_hides + 1 &&
                       !waiting.services && waiting.cancel_count == waiting_cancels &&
                       is_global_loading(panel.pixels) &&
                       same_loading_text(first_loading_frame, panel.pixels,
                                         kLoadTitleY, kLoadTextEndY);
      app.Tick(start + 4500u);
      handoff_valid &= outgoing.hide_count == outgoing_hides + 1 &&
                       waiting.prepare_count == prepare_at_deadline + 1 &&
                       waiting.cancel_count == waiting_cancels && is_global_loading(panel.pixels) &&
                       same_loading_text(waiting_pixels, panel.pixels, kLoadTitleY, kLoadTextEndY) &&
                       panel.pixels != waiting_pixels;
      waiting.ready = true;
      app.Tick(start + 4501u);
      this->framebuffer_ = panel.pixels;
      handoff_valid &= is_solid(waiting.color) && waiting.services &&
                       waiting.show_count == waiting_shows + 1 &&
                       microphone.calls == std::vector<bool>{true, false};

      // A reported blocker exits immediately; the visible label names the new request.
      pending_replacement.unavailable = true;
      app.SelectDashboard(pending_replacement.id());
      app.Tick(start + 4502u);
      handoff_valid &= !waiting.services && !pending_replacement.services &&
                       is_global_loading(panel.pixels) &&
                       same_loading_text(waiting_pixels, panel.pixels, kLoadTitleY, kLoadLabelY) &&
                       !same_loading_text(waiting_pixels, panel.pixels, kLoadLabelY, kLoadTextEndY);
      pending_replacement.unavailable = false;
      this->content_controller_->HideBaseContent(start + 4503u);

      // Full-screen timing cancels preparation rather than aging the old attempt.
      waiting.ready = false;
      handoff_valid &= render_preparation(5000, outgoing.id().c_str()) &&
                       render_preparation(5001, waiting.id().c_str()) &&
                       is_solid(outgoing.color);
      const int cover_cancels = waiting.cancel_count;
      const int cover_hides = outgoing.hide_count;
      pixoo::TimingSnapshot cover{pixoo::TimingKind::kStopwatch,
                                  pixoo::TimingPhase::kRunning, 1000, 0};
      pixoo::FrameView frame;
      handoff_valid &= this->content_controller_->RenderContent(5010, waiting.id(), cover,
          nullptr, 0, true, false, true, false, &frame);
      handoff_valid &= waiting.cancel_count == cover_cancels + 1 && !outgoing.services &&
                       outgoing.hide_count == cover_hides;
      handoff_valid &= render_preparation(9000, waiting.id().c_str()) &&
                       is_solid(outgoing.color) && outgoing.services &&
                       outgoing.hide_count == cover_hides;
      handoff_valid &= render_preparation(12000, waiting.id().c_str()) &&
                       outgoing.hide_count == cover_hides + 1;
      this->content_controller_->HideBaseContent(12001);
      if (!handoff_valid) {
        std::printf("render test: FAILED bounded dashboard handoff and recovery\n");
        ++failures;
      } else {
        std::printf("render test: ok bounded dashboard handoff and recovery\n");
      }
    }

    outgoing.ready = true;
    const uint32_t weather_requests_before =
        this->weather_source_ != nullptr ? this->weather_source_->request_count()
                                         : 0;
    pixoo::FrameView hidden_weather_frame;
    this->content_controller_->RenderContent(
        0, "weather_landscape_loading", {}, nullptr, 0, false, false, true,
        false, &hidden_weather_frame);
    bool weather_preparation_valid =
        this->weather_source_ != nullptr &&
        this->weather_source_->request_count() == weather_requests_before;
    this->content_controller_->HideBaseContent(2100);
    weather_preparation_valid &=
        render_preparation(0, "__prepare_outgoing") &&
        render_preparation(0, "weather_landscape_loading") &&
        this->weather_source_->request_count() > weather_requests_before &&
        is_solid(outgoing.color) &&
        render_preparation(100, "weather_landscape_loading") &&
        !is_solid(outgoing.color) && !is_global_loading(this->framebuffer_);
    if (!weather_preparation_valid) {
      std::printf("render test: FAILED weather dashboard preparation\n");
      ++failures;
    }

    this->content_controller_->HideBaseContent(30301);
    bool gradient_valid = this->now_playing_source_ != nullptr &&
        this->render_frame_(0, "now_playing", nullptr, 0, true);
    if (gradient_valid) {
      const auto data = this->now_playing_source_->Data();
      uint16_t artwork[pixoo::now_playing::kArtworkPixelCount];
      gradient_valid = this->now_playing_source_->CopyArtwork(
          data.artwork_identity, data.artwork_revision, artwork,
          pixoo::now_playing::kArtworkPixelCount);
      // The left edge avoids text and status marks; rows 38–44 are bare cover.
      // Row 39 is undimmed, then each row loses eight brightness levels.
      for (int y = 0; gradient_valid && y < 63; ++y) {
        const int level = y <= 39 ? 255 : 255 - (y - 39) * 8;
        const int width = y >= 38 && y <= 44 ? 64 : 1;
        for (int x = 0; x < width; ++x) {
          const size_t pixel = y * 64 + x;
          const uint16_t rgb565 = artwork[pixel];
          const int channels[] = {((rgb565 >> 11) & 31) * 255 / 31,
                                  ((rgb565 >> 5) & 63) * 255 / 63,
                                  (rgb565 & 31) * 255 / 31};
          for (int channel = 0; channel < 3; ++channel)
            gradient_valid &= this->framebuffer_[pixel * 3 + channel] ==
                              (channels[channel] * level + 127) / 255;
        }
      }
    }
    if (!gradient_valid) {
      std::printf("render test: FAILED now-playing cover darkening onset/ramp\n");
      ++failures;
    } else {
      std::printf("render test: ok now-playing cover darkening onset/ramp\n");
    }
    this->content_controller_->HideBaseContent(1);

    std::printf(
        "render test: now-playing object=%zu bytes buffers=%zu bytes "
        "source=%zu bytes\n",
        sizeof(pixoo64::dashboard::NowPlayingDashboard),
        2u * pixoo::now_playing::kArtworkRgb565Bytes,
        sizeof(StaticNowPlayingSource));

    {
      struct CoveredDashboard final : pixoo64::dashboard::Dashboard {
        int shows{0}, hides{0}, prepares{0}, ticks{0}, cancels{0}, releases{0};
        int enables{0}, disables{0};
        void SetVisibleServices(bool enabled, uint32_t) override {
          ++(enabled ? enables : disables);
        }
        mutable int allocations{0};
        mutable bool resources{false};
        uint32_t last_tick{0};
        bool ready{true};
        bool available() const override { return true; }
        PreparationState GetPreparationState() const override {
          return ready ? PreparationState::kReady : PreparationState::kPreparing;
        }
        void Prepare(uint32_t) override { ++prepares; }
        void CancelPreparation(uint32_t) override { ++cancels; }
        void Tick(uint32_t now) override { ++ticks; last_tick = now; }
        void OnShow(uint32_t) override { ++shows; }
        void OnHide(uint32_t) override { ++hides; }
        void ReleaseRenderResources() override {
          if (resources) {
            resources = false;
            ++releases;
          }
        }
        void Render(display::Display &display) const override {
          if (!resources) {
            resources = true;
            ++allocations;
          }
          display.fill(Color(0, 40, 90));
        }
      } base;
      base.set_id("base");
      pixoo64::content::ContentController controller;
      controller.add_dashboard(&base);
      controller.set_default_dashboard("base");
      controller.setup();
      pixoo::FrameView frame;
      const auto render = [&](uint32_t now, pixoo::TimingSnapshot timing,
                              const pixoo::Overlay *overlay = nullptr,
                              uint32_t elapsed = 0, bool draw_base = true) {
        return controller.RenderContent(now, "base", timing, overlay, elapsed,
            true, overlay != nullptr && overlay->tag == pixoo::OverlayTag::kReaction,
            draw_base, overlay != nullptr, &frame) && frame.valid();
      };
      const auto pixels = [&]() {
        return std::vector<uint8_t>(frame.data, frame.data + frame.size);
      };
      bool valid = render(1, {}) && base.resources && base.allocations == 1 &&
                   base.releases == 0;
      const auto clean_base = pixels();
      pixoo::TimingSnapshot timing{pixoo::TimingKind::kStopwatch,
          pixoo::TimingPhase::kRunning, 123450, 0};
      valid &= render(2, timing);
      const auto clean_timing = pixels();
      timing.phase = pixoo::TimingPhase::kPaused;
      valid &= render(3, timing) && pixels() != clean_timing;
      timing.kind = pixoo::TimingKind::kTimer;
      timing.phase = pixoo::TimingPhase::kRunning;
      valid &= render(4, timing);
      const auto running_timer = pixels();
      timing.phase = pixoo::TimingPhase::kFinished;
      valid &= render(5, timing) && pixels() != running_timer;
      pixoo::Overlay notification{};
      notification.tag = pixoo::OverlayTag::kNotification;
      notification.notification.text = "TIMING";
      valid &= render(6, timing);
      const auto clean_finished = pixels();
      valid &= render(7, timing, &notification);
      controller.filled_rectangle(0, 0, 64, 20, Color(90, 20, 180));
      pixoo::Overlay reaction{};
      reaction.tag = pixoo::OverlayTag::kReaction;
      reaction.reaction = pixoo::Reaction::kCelebrate;
      valid &= render(8, timing, &reaction, 0);
      valid &= render(9, timing, &reaction, 250, false);
      const auto reaction_pixels = pixels();
      controller.ReleaseOverlayResources();
      valid &= render(10, timing);
      valid &= pixels() == clean_finished;
      valid &= render(11, timing, &reaction, 0);
      valid &= render(12, timing, &reaction, 250, false);
      valid &= pixels() == reaction_pixels;
      valid &= base.shows == 1 && base.hides == 0 &&
               base.prepares == 1 && base.ticks == 1 &&
               !base.resources && base.allocations == 1 && base.releases == 1 &&
               base.enables == 1 && base.disables == 1;
      timing.phase = pixoo::TimingPhase::kIdle;
      valid &= render(1000, timing) && pixels() == clean_base;
      valid &= base.shows == 1 && base.hides == 0 &&
               base.prepares == 1 && base.ticks == 2 && base.last_tick == 1000 &&
               base.resources && base.allocations == 2 && base.releases == 1 &&
               base.enables == 2 && base.disables == 1;
      valid &= render(1001, timing, &notification, 1, false) && base.resources &&
               base.allocations == 2 && base.releases == 1 && base.ticks == 2;
      valid &= render(1002, timing, &reaction, 0) && !base.resources &&
               base.allocations == 2 && base.releases == 2 && base.ticks == 3;
      valid &= render(1003, timing, &reaction, 250, false) && !base.resources &&
               base.allocations == 2 && base.releases == 2 && base.ticks == 3;
      controller.ReleaseOverlayResources();
      valid &= render(1004, timing) && pixels() == clean_base && base.resources &&
               base.allocations == 3 && base.releases == 2 && base.shows == 1 &&
               base.hides == 0 && base.prepares == 1 && base.ticks == 4;
      controller.HideBaseContent(1005);
      controller.HideBaseContent(1006);
      valid &= base.hides == 1 && !base.resources && base.releases == 3;

      CoveredDashboard pending;
      pending.ready = false;
      pending.set_id("pending");
      pixoo64::content::ContentController preparing;
      preparing.add_dashboard(&pending);
      preparing.set_default_dashboard("pending");
      preparing.setup();
      valid &= preparing.RenderContent(2000, "pending", {}, nullptr, 0,
          true, false, true, false, &frame);
      timing.phase = pixoo::TimingPhase::kPaused;
      valid &= preparing.RenderContent(2010, "pending", timing, nullptr, 0,
          true, false, true, false, &frame);
      pending.ready = true;
      valid &= preparing.RenderContent(2020, "pending", timing, nullptr, 0,
          true, false, true, false, &frame);
      valid &= pending.prepares == 1 && pending.cancels == 1 &&
               pending.shows == 0 && pending.hides == 0 && pending.ticks == 0;
      timing.phase = pixoo::TimingPhase::kIdle;
      valid &= preparing.RenderContent(2030, "pending", timing, nullptr, 0,
          true, false, true, false, &frame);
      valid &= pending.prepares == 2 && pending.cancels == 1 &&
               pending.shows == 1 && pending.hides == 0 && pending.ticks == 1;
      // A minimized session follows the ordinary dashboard path, including
      // resource reacquisition and selection changes beneath overlays.
      timing.minimized = true;
      timing.phase = pixoo::TimingPhase::kPaused;
      valid &= render(3000, timing) && pixels() == clean_base && base.resources;
      const int ticks_before_show = base.ticks;
      timing.minimized = false;
      valid &= render(3010, timing) && pixels() != clean_base && !base.resources &&
               base.ticks == ticks_before_show;
      timing.minimized = true;
      valid &= render(3020, timing, &notification) && base.resources &&
               base.ticks == ticks_before_show + 1;
      controller.ReleaseOverlayResources();
      valid &= render(3030, timing) && pixels() == clean_base;
      valid &= render(3040, timing, &reaction, 0) && !base.resources;
      valid &= render(3050, timing, &reaction, 250, false);
      controller.ReleaseOverlayResources();
      valid &= render(3060, timing) && pixels() == clean_base && base.resources;
      pending.ready = false;
      preparing.HideBaseContent(3100);
      valid &= preparing.RenderContent(3110, "pending", timing, nullptr, 0,
          true, false, true, false, &frame);
      const int prepares_before = pending.prepares;
      timing.minimized = false;
      valid &= preparing.RenderContent(3120, "pending", timing, nullptr, 0,
          true, false, true, false, &frame);
      valid &= pending.prepares == prepares_before;
      timing.minimized = true;
      pending.ready = true;
      valid &= preparing.RenderContent(3130, "pending", timing, nullptr, 0,
          true, false, true, false, &frame);
      valid &= pending.prepares == prepares_before + 1 && pending.shows == 2;
      CoveredDashboard abandoned, latest;
      abandoned.set_id("abandoned");
      abandoned.ready = false;
      latest.set_id("latest");
      latest.ready = false;
      preparing.add_dashboard(&abandoned);
      preparing.add_dashboard(&latest);
      const auto select = [&](uint32_t now, const char *id) {
        return preparing.RenderContent(now, id, timing, nullptr, 0,
            true, false, true, false, &frame) && frame.valid();
      };
      valid &= select(3140, "abandoned") && abandoned.prepares == 1;
      const int previous_ticks = pending.ticks;
      const int previous_enables = pending.enables;
      timing.minimized = false;
      valid &= select(3150, "latest") && select(3160, "latest") &&
               abandoned.cancels == 1 && abandoned.shows == 0 &&
               latest.prepares == 0 && pending.ticks == previous_ticks;
      timing.minimized = true;
      valid &= select(3170, "latest") && latest.prepares == 1 && latest.shows == 0 &&
               pending.ticks == previous_ticks + 1 && pending.enables == previous_enables + 1;
      latest.ready = true;
      valid &= select(3180, "latest") && latest.shows == 1 && latest.enables == 1 &&
               abandoned.prepares == 1 && abandoned.cancels == 1;
      preparing.HideBaseContent(3190);
      if (!valid) {
        std::printf("render test: FAILED timing cover, phases, or clean reaction restore\n");
        ++failures;
      }
    }

    {
      struct LiveBase final : pixoo64::dashboard::Dashboard {
        int ticks{0}, releases{0};
        bool available() const override { return true; }
        void Tick(uint32_t) override { ++ticks; }
        void ReleaseRenderResources() override { ++releases; }
        void Render(display::Display &display) const override {
          display.fill(Color(100, 120, 140));
        }
      } base;
      base.set_id("base");
      pixoo64::content::ContentController controller;
      controller.add_dashboard(&base);
      controller.set_default_dashboard("base");
      controller.set_notification_font(this->notification_font_);
      controller.setup();
      pixoo::FrameView frame;
      pixoo::TimingSnapshot timing{pixoo::TimingKind::kTimer,
          pixoo::TimingPhase::kRunning, 271001, 300000, true};
      const auto render = [&](const pixoo::Overlay *overlay = nullptr,
                              bool draw_base = true, uint32_t elapsed = 0) {
        return controller.RenderContent(1000, "base", timing, overlay, elapsed,
            true, overlay != nullptr && overlay->tag == pixoo::OverlayTag::kReaction,
            draw_base, overlay != nullptr, &frame) && frame.valid();
      };
      const auto pixels = [&]() {
        return std::vector<uint8_t>(frame.data, frame.data + frame.size);
      };
      const auto pixel = [&](int x, int y, Color c) {
        const size_t i = (y * 64 + x) * 3;
        return frame.data[i] == c.r && frame.data[i + 1] == c.g &&
               frame.data[i + 2] == c.b;
      };
      const auto icon_matches = [&](int left, int width,
                                    const char *mask, Color ink) {
        for (int y = 0; y < 9; ++y)
          for (int x = 0; x < width; ++x)
            if (!pixel(left + x, 2 + y, mask[y * width + x] == '#'
                           ? ink : Color(26, 31, 36)))
              return false;
        return true;
      };
      const auto label_matches = [&](const char *label, Color ink) {
        const auto actual = pixels();
        controller.filled_rectangle(22, 2, 34, 9, Color(26, 31, 36));
        controller.print(22, 2, this->notification_font_, ink,
                         display::TextAlign::TOP_LEFT, label);
        return pixels() == actual;
      };
      bool valid = this->notification_font_ != nullptr && render();
      const auto timer = pixels();
      valid &= pixel(0, 0, Color(255, 170, 0)) &&
               pixel(4, 2, Color(255, 170, 0)) &&
               pixel(0, 1, Color(26, 31, 36)) &&
               pixel(0, 12, Color(27, 32, 38)) &&
               pixel(0, 23, Color(100, 120, 140)) &&
               pixel(0, 24, Color(100, 120, 140)) &&
               icon_matches(4, 7,
                   "#######" ".#...#." ".#...#." "..#.#.." "...#..."
                   "..#.#.." ".#.#.#." ".#####." "#######",
                   Color(255, 170, 0));
      timing.value_ms = 272000;
      valid &= render() && pixels() == timer;
      timing.value_ms = 271999;
      valid &= render() && pixels() == timer;
      valid &= render(nullptr, false) && pixels() == timer;
      valid &= label_matches("04:32", Color(235, 238, 245));
      timing.value_ms = 271000;
      valid &= render() && pixels() != timer &&
               label_matches("04:31", Color(235, 238, 245));
      timing.kind = pixoo::TimingKind::kStopwatch;
      timing.value_ms = 754001;
      valid &= render();
      const auto stopwatch = pixels();
      valid &= pixel(0, 0, Color(0, 153, 255)) &&
               icon_matches(3, 9,
                   "...###..." "....#..#." "..#####.." ".#.....#."
                   "#...#...#" "#...##..#" "#.......#" ".#.....#."
                   "..#####..", Color(0, 153, 255));
      timing.value_ms = 754999;
      valid &= render() && pixels() == stopwatch;
      timing.value_ms = 754000;
      valid &= render() && pixels() == stopwatch &&
               label_matches("12:34", Color(235, 238, 245));
      timing.value_ms = 755000;
      valid &= render() && pixels() != stopwatch &&
               label_matches("12:35", Color(235, 238, 245));
      timing.value_ms = 754999;
      timing.phase = pixoo::TimingPhase::kPaused;
      valid &= render() && pixel(6, 2, Color(0, 107, 179)) &&
               pixel(0, 0, Color(0, 153, 255)) &&
               pixel(58, 4, Color(235, 238, 245)) &&
               pixel(62, 8, Color(235, 238, 245));
      const auto paused = pixels();
      valid &= label_matches("12:34", Color(190, 194, 203));
      valid &= render() && pixels() == paused && base.releases == 0;
      for (int y = 4; y <= 8; ++y)
        for (int x = 58; x <= 62; ++x)
          valid &= pixel(x, y, x == 60 ? Color(26, 31, 36)
                                      : Color(235, 238, 245));
      timing.kind = pixoo::TimingKind::kTimer;
      timing.value_ms = 271001;
      valid &= render() && pixel(0, 0, Color(255, 170, 0)) &&
               pixel(4, 2, Color(179, 119, 0)) &&
               label_matches("04:32", Color(190, 194, 203));
      timing.kind = pixoo::TimingKind::kStopwatch;
      timing.value_ms = 754999;
      valid &= render() && pixels() == paused;
      const int live_ticks = base.ticks;
      valid &= render(nullptr, false) && pixels() == paused && base.ticks == live_ticks;
      pixoo::Overlay notification{};
      notification.tag = pixoo::OverlayTag::kNotification;
      notification.notification.text = "TEST";
      notification.notification.severity = pixoo::Severity::kWarning;
      valid &= render(&notification, false);
      const auto note = pixels();
      valid &= base.ticks == live_ticks + 1;
      valid &= render(&notification, false) && pixels() == note;
      controller.ReleaseOverlayResources();
      timing.phase = pixoo::TimingPhase::kIdle;
      valid &= render(&notification);
      valid &= pixels() == note;
      controller.ReleaseOverlayResources();
      timing.phase = pixoo::TimingPhase::kPaused;
      valid &= render() && pixels() == paused;
      pixoo::Overlay reaction{};
      reaction.tag = pixoo::OverlayTag::kReaction;
      reaction.reaction = pixoo::Reaction::kCelebrate;
      valid &= render(&reaction, false);
      valid &= render(&reaction, false, 250);
      const auto reaction_frame = pixels();
      valid &= base.releases > 0;
      controller.ReleaseOverlayResources();
      timing.phase = pixoo::TimingPhase::kIdle;
      valid &= render(&reaction, true);
      valid &= render(&reaction, false, 250) && pixels() == reaction_frame;
      controller.ReleaseOverlayResources();
      timing.phase = pixoo::TimingPhase::kPaused;
      valid &= render() && pixels() == paused;
      timing.minimized = false;
      valid &= render();
      const auto full = pixels();
      controller.set_notification_font(nullptr);
      valid &= render() && pixels() == full;
      if (!valid) {
        std::printf("render test: FAILED timing banner pixels, live base, or overlay precedence\n");
        ++failures;
      } else {
        std::printf("render test: ok timing banner pixels, live base, and overlay precedence\n");
      }
    }

#ifdef USE_PIXOO64_NOW_PLAYING
    failures += RunNowPlayingAdapterTests();
#endif
    failures += RunLightEntitySyncTest();

    std::exit(failures == 0 ? 0 : 1);
  });
}

bool RenderTestDisplay::render_frame_(
    uint32_t now_ms, const std::string &dashboard_id,
    const pixoo::Notification *notification,
    uint32_t notification_visible_elapsed_ms, bool base_visible,
    pixoo::TimingSnapshot timing) {
  if (this->content_controller_ == nullptr)
    return false;
  StaticWeatherSource::SetCurrentRenderTime(now_ms);
  StaticNowPlayingSource::SetCurrentRenderTime(now_ms);
  this->content_controller_->CaptureInputs(dashboard_id);
  pixoo::Overlay overlay;
  const pixoo::Overlay *overlay_ptr = nullptr;
  if (notification != nullptr) {
    overlay.tag = pixoo::OverlayTag::kNotification;
    overlay.notification = *notification;
    overlay_ptr = &overlay;
  }
  pixoo::FrameView frame;
  if (!this->content_controller_->RenderContent(
          now_ms, dashboard_id, timing, overlay_ptr,
          notification_visible_elapsed_ms, base_visible, false, true,
          notification != nullptr, &frame) ||
      !frame.valid() || frame.size != this->framebuffer_.size())
    return false;
  std::memcpy(this->framebuffer_.data(), frame.data, frame.size);
  return true;
}

void RenderTestDisplay::set_content_controller(
    pixoo64::content::ContentController *controller) {
  this->content_controller_ = controller;
}

void RenderTestDisplay::set_output_dir(std::string dir) {
  this->output_dir_ = std::move(dir);
}

void RenderTestDisplay::add_animation_frame(std::string dashboard_id,
                                            uint32_t now_ms,
                                            std::string snapshot_id,
                                            bool base_visible,
                                            pixoo::TimingSnapshot timing,
                                            bool advance_only) {
  this->animation_frames_.push_back(AnimationFrame{
      std::move(dashboard_id), now_ms, std::move(snapshot_id), base_visible,
      timing, advance_only});
}

bool RenderTestDisplay::run_animation_frame_(const AnimationFrame &frame) {
  if (frame.advance_only) {
    if (frame.dashboard_id != "now_playing" ||
        this->now_playing_dashboard_ == nullptr || !frame.snapshot_id.empty())
      return false;
    StaticNowPlayingSource::SetCurrentRenderTime(frame.now_ms);
    this->now_playing_dashboard_->Tick(frame.now_ms);
    FinishPlaceholder(*this->now_playing_dashboard_);
    this->now_playing_dashboard_->Tick(frame.now_ms);
    return true;
  }
  return this->render_frame_(frame.now_ms, frame.dashboard_id, nullptr, 0,
                             frame.base_visible, frame.timing);
}

bool RenderTestDisplay::has_animation_frames_(
    const std::string &dashboard_id) const {
  for (const AnimationFrame &frame : this->animation_frames_) {
    if (!frame.timing.minimized && !frame.dashboard_id.empty() &&
        frame.dashboard_id == dashboard_id)
      return true;
  }
  return false;
}

void RenderTestDisplay::draw_pixel_at(int x, int y, Color color) {
  if (x < 0 || x >= 64 || y < 0 || y >= 64)
    return;
  if (!this->clip(x, y))
    return;
  const size_t index = static_cast<size_t>((y * 64 + x) * 3);
  this->framebuffer_[index] = color.r;
  this->framebuffer_[index + 1] = color.g;
  this->framebuffer_[index + 2] = color.b;
}

}  // namespace esphome::pixoo64_render_test
