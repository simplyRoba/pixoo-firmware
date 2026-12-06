#pragma once

#include <array>
#include <atomic>
#include <mutex>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "blend_canvas.h"
#include "dashboard/clock/clock_dashboard.h"
#include "dashboard/dashboard.h"
#include "dashboard/ddp_dashboard.h"
#include "dashboard/equalizer/equalizer_dashboard.h"
#include "dashboard/now_playing/now_playing_dashboard.h"
#include "timing/timing_view.h"
#include "esphome/components/display/display.h"
#include "firmware_app.h"
#include "notification/notification_renderer.h"
#include "pixoo_framebuffer.h"
#include "reaction/reaction_renderer.h"
#include "dashboard/weather/weather_dashboard.h"

namespace esphome::pixoo64::content {

using dashboard::Dashboard;

class ContentController : public display::Display,
                         public pixoo::RenderPort,
                         public pixoo::EqualizerLevelsSink,
                         public BlendCanvas {
 public:
  void add_dashboard(Dashboard *dashboard);
  void set_default_dashboard(std::string id);
  std::vector<std::string> dashboard_ids() const;

  void set_notification_font(font::Font *font) {
    this->notification_renderer_.set_font(font);
    this->timing_banner_font_ = font;
  }
  void set_firmware_update_title_font(font::Font *font) {
    this->firmware_update_title_font_ = font;
  }
  void set_firmware_update_detail_font(font::Font *font) {
    this->firmware_update_detail_font_ = font;
  }
  void set_loading_fonts(font::Font *title, font::Font *label) {
    this->loading_title_font_ = title;
    this->loading_label_font_ = label;
  }
  void setup() override;
  float get_setup_priority() const override { return setup_priority::DATA + 1.0f; }
  void loop() override;
  void update() override;
  display::DisplayType get_display_type() override {
    return display::DISPLAY_TYPE_COLOR;
  }
  void fill(Color color) override;
  void draw_pixel_at(int x, int y, Color color) override;
  void BlendPixel(int x, int y, Color color, float alpha) override;
  void BlendSpan(int x, int y, int length, Color color, float alpha) override;
  void WriteGrayscaleSpan(int x, int y, int length,
                          const uint8_t *gray) override;

  void CaptureInputs(const std::string &requested_id) override;
  bool ResolveDashboard(const std::string &requested_id,
                        pixoo::DashboardSelection *selection) override;
  // Fans captured spectrum levels out to every equalizer dashboard, so each
  // face stays live regardless of which one is currently selected.
  void SetLevels(const float levels[pixoo::kBands]) override;
  pixoo::FrameView RenderBootAnimation(uint32_t elapsed_ms) override;
  pixoo::FrameView RenderFirmwareUpdate() override;
  uint32_t NotificationMinVisibleMs(
      const pixoo::Notification &notification) override;
  void HideBaseContent(uint32_t now_ms) override;
  void ReleaseOverlayResources() override;
  bool RenderContent(uint32_t now_ms, const std::string &dashboard_id,
                     const pixoo::TimingSnapshot &timing,
                     const pixoo::Overlay *overlay,
                     uint32_t overlay_visible_elapsed_ms, bool base_visible,
                     bool base_frozen, bool render_base, bool render_overlay,
                     pixoo::FrameView *frame) override;

 protected:
  int get_width_internal() override { return pixoo::kWidth; }
  int get_height_internal() override { return pixoo::kHeight; }

  Dashboard *find_(const std::string &id) const;
  void SetVisibleServices_(bool enabled, uint32_t now_ms);
  void HideVisible_(uint32_t now_ms);
  void BeginPreparation_(Dashboard *dashboard, uint32_t now_ms);
  void CancelPending_(uint32_t now_ms);
  void DrawLoading_(uint32_t elapsed_ms, const char *label);
  void DrawBootWordmark(uint32_t elapsed_ms);
  static int cos_deg_(int degrees);
  bool CaptureReactionBackground_();
  bool EnsureReactionBackground_();
  void ReleaseReactionBackground_();
  bool EnsureNotificationBackground_();
  void RestoreNotificationBackground_();
  void ReleaseNotificationBackground_();
  void DrainLevels_();

  std::vector<Dashboard *> dashboards_;
  // Catalog objects have application lifetime; only these handoffs cross tasks.
  std::atomic<Dashboard *> capture_requested_{nullptr};
  std::atomic<Dashboard *> capture_visible_{nullptr};
  Dashboard *visible_{nullptr};
  Dashboard *pending_{nullptr};
  uint32_t pending_started_ms_{0};
  bool loading_frame_drawn_{false};
  bool visible_services_enabled_{false};
  TimingView timing_view_;
  font::Font *timing_banner_font_{nullptr};
  bool timing_banner_drawn_{false};
  std::string default_dashboard_id_;
  struct ReactionBackgroundDeleter {
    void operator()(pixoo::Framebuffer *framebuffer) const;
  };

  struct NotificationBackgroundDeleter {
    void operator()(uint8_t *pixels) const;
  };

  struct FrameBufferDeleter {
    void operator()(pixoo::Framebuffer *framebuffer) const;
  };

  std::unique_ptr<pixoo::Framebuffer, FrameBufferDeleter> framebuffer_;
  std::unique_ptr<pixoo::Framebuffer, ReactionBackgroundDeleter>
      reaction_background_;
  std::unique_ptr<uint8_t, NotificationBackgroundDeleter> notification_background_;
  uint8_t notification_background_height_{0};
  bool notification_background_allocation_attempted_{false};
  bool notification_fallback_active_{false};
  NotificationRenderer notification_renderer_;
  ReactionRenderer reaction_renderer_;
  const pixoo::Overlay *reaction_overlay_{nullptr};
  uint32_t last_reaction_elapsed_ms_{0};
  bool reaction_background_allocation_attempted_{false};
  bool reaction_snapshot_active_{false};
  font::Font *firmware_update_title_font_{nullptr};
  font::Font *firmware_update_detail_font_{nullptr};
  font::Font *loading_title_font_{nullptr};
  font::Font *loading_label_font_{nullptr};

 private:
  static constexpr size_t kLevelQueueSize = 32;
  struct LevelStorage {
    std::array<std::array<float, pixoo::kBands>, kLevelQueueSize> queue;
    std::array<float, pixoo::kBands> latest;
  };
  struct LevelStorageDeleter {
    void operator()(LevelStorage *storage) const;
  };
  std::mutex levels_mutex_;
  std::unique_ptr<LevelStorage, LevelStorageDeleter> levels_storage_;
  bool levels_allocation_attempted_{false};
  size_t levels_head_{0};
  size_t levels_count_{0};
  uint32_t levels_overflow_count_{0};
};

}  // namespace esphome::pixoo64::content
