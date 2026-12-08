#pragma once

#include <array>
#include <memory>
#include <optional>
#include <string>

#include "esphome/components/binary_sensor/binary_sensor.h"
#include "esphome/components/button/button.h"
#include "esphome/components/text_sensor/text_sensor.h"
#include "esphome/components/light/light_state.h"
#include "esphome/components/number/number.h"
#include "esphome/components/select/select.h"
#include "esphome/components/sensor/sensor.h"
#include "esphome/components/sun/sun.h"
#include "esphome/components/switch/switch.h"
#include "esphome/core/application.h"
#include "esphome/core/automation.h"
#include "esphome/core/component.h"
#include "esphome/core/preferences.h"
#include "action_requests.h"
#include "firmware_app.h"
#include "light_entity_sync.h"
#include "light_state_publication_guard.h"
#include "render_worker.h"

namespace esphome::pixoo64 {

class Pixoo64Panel;

namespace adapters {
class MicrophoneAdapter;
class RtttlSoundPlayer;
}

class TimingButton final : public button::Button {
 protected:
  void press_action() override {}
};

class FirmwareAppComponent final : public PollingComponent,
                                   public light::LightRemoteValuesListener,
                                   public light::LightTargetStateReachedListener {
 public:
  ~FirmwareAppComponent();
  void setup() override;
  void update() override;
  void dump_config() override;
  void on_safe_shutdown() override;
  void on_shutdown() override;
  void on_powerdown() override;
  bool teardown() override;
  float get_setup_priority() const override {
    return setup_priority::DATA - 2.0f;
  }

  void set_panel(Pixoo64Panel *panel) { this->panel_ = panel; }
  void set_renderer(pixoo::RenderPort *renderer) { this->renderer_ = renderer; }
  void set_sound_player(adapters::RtttlSoundPlayer *sound_player) {
    this->sound_player_ = sound_player;
  }
  void set_microphone(adapters::MicrophoneAdapter *microphone) {
    this->microphone_ = microphone;
  }
  void set_light(light::LightState *light) { this->light_ = light; }
  void set_dashboard_select(select::Select *dashboard_select) {
    this->dashboard_select_ = dashboard_select;
  }
  void set_solar_brightness_switch(switch_::Switch *solar_brightness_switch) {
    this->solar_brightness_switch_ = solar_brightness_switch;
  }
  void set_solar_day_brightness(number::Number *solar_day_brightness) {
    this->solar_day_brightness_ = solar_day_brightness;
  }
  void set_solar_night_brightness(number::Number *solar_night_brightness) {
    this->solar_night_brightness_ = solar_night_brightness;
  }
  void set_solar_latitude(number::Number *solar_latitude) {
    this->solar_latitude_ = solar_latitude;
  }
  void set_solar_longitude(number::Number *solar_longitude) {
    this->solar_longitude_ = solar_longitude;
  }
  void set_solar_sun(sun::Sun *solar_sun) { this->solar_sun_ = solar_sun; }
  void set_frame_metrics_window_ms(uint32_t window_ms) {
    this->frame_metrics_window_ms_ = window_ms;
  }
  void set_frame_average_sensor(sensor::Sensor *sensor) {
    this->frame_average_sensor_ = sensor;
  }
  void set_frame_max_sensor(sensor::Sensor *sensor) {
    this->frame_max_sensor_ = sensor;
  }
  void set_rendered_fps_sensor(sensor::Sensor *sensor) {
    this->rendered_fps_sensor_ = sensor;
  }
  void set_sent_fps_sensor(sensor::Sensor *sensor) { this->sent_fps_sensor_ = sensor; }
  void set_late_frames_sensor(sensor::Sensor *sensor) { this->late_frames_sensor_ = sensor; }
  void set_busy_drops_sensor(sensor::Sensor *sensor) { this->busy_drops_sensor_ = sensor; }
  void SelectDashboard(const std::string &dashboard_id);
  void on_light_remote_values_update() override;
  void on_light_target_state_reached() override;
  void SetSolarBrightnessEnabled(bool enabled);
  void SolarBrightnessLevelsChanged();
  void SolarLocationChanged();
  void PowerButtonPressed();
  void PowerButtonReleased();
  void BrightnessButtonPressed();
  void BrightnessButtonReleased();
  void ShowNotification(const std::string &text, const std::string &title,
                        const std::string &severity, int32_t duration_seconds,
                        const std::string &sound, uint32_t call_id = 0);
  void ShowReaction(const std::string &reaction, uint32_t call_id = 0);
  void ClearOverlayQueue();
  void BeginFirmwareUpdate();
  void EndFirmwareUpdate();
  void StopwatchStart();
  void QueueTimerStart(int32_t duration_seconds, uint32_t call_id = 0);
  ActionRequests &action_requests() { return action_requests_; }
  void TimingPause();
  void TimingResume();
  void TimingStop();
  void TimingMinimize();
  void TimingShow();
  void set_timer_duration(number::Number *value) { timer_duration_ = value; }
  void set_timing_mode(text_sensor::TextSensor *value) { timing_mode_ = value; }
  void set_timing_state(text_sensor::TextSensor *value) { timing_state_ = value; }
  void set_timing_visible(binary_sensor::BinarySensor *value) { timing_visible_ = value; }
  void set_stopwatch_elapsed(sensor::Sensor *value) { stopwatch_elapsed_ = value; }
  void set_timer_remaining(sensor::Sensor *value) { timer_remaining_ = value; }
  void set_timing_button(uint8_t index, button::Button *value) { timing_buttons_[index] = value; }
  void RequestReboot();

  void PublishSolarBrightnessEnabled(bool enabled);
  void Reboot();
  void FactoryReset();

 protected:
  void PublishTiming_(uint32_t now_ms, bool force = false);
  number::Number *timer_duration_{nullptr};
  text_sensor::TextSensor *timing_mode_{nullptr};
  text_sensor::TextSensor *timing_state_{nullptr};
  binary_sensor::BinarySensor *timing_visible_{nullptr};
  sensor::Sensor *stopwatch_elapsed_{nullptr};
  sensor::Sensor *timer_remaining_{nullptr};
  std::array<button::Button *, 7> timing_buttons_{};
  pixoo::TimingSnapshot published_timing_{};
  uint32_t timing_published_ms_{0};
  bool timing_published_{false};
  static bool ParseSound_(const std::string &name, pixoo::Sound *sound);
  pixoo::LightState ReadLight_() const;
  void PublishLight_(pixoo::LightState state, bool cancel_flash = false);
  void PersistLight_(pixoo::LightState configured);
  pixoo::SolarBrightnessConfig ReadSolarBrightness_() const;
  void RefreshSolarElevation_(uint32_t now_ms, bool force);
  bool Submit_(WorkerCommand command, uint32_t *sequence = nullptr);
  ActionResult SubmitWithResult_(WorkerCommand &&command, uint32_t *sequence = nullptr);
  void DrainOutputs_(bool allow_reboot = true);
  bool ReportPanelFault_();
  void StopWorker_();
  void PublishFrameMetrics_();

  Pixoo64Panel *panel_{nullptr};
  pixoo::RenderPort *renderer_{nullptr};
  adapters::RtttlSoundPlayer *sound_player_{nullptr};
  adapters::MicrophoneAdapter *microphone_{nullptr};
  light::LightState *light_{nullptr};
  select::Select *dashboard_select_{nullptr};
  switch_::Switch *solar_brightness_switch_{nullptr};
  number::Number *solar_day_brightness_{nullptr};
  number::Number *solar_night_brightness_{nullptr};
  number::Number *solar_latitude_{nullptr};
  number::Number *solar_longitude_{nullptr};
  sun::Sun *solar_sun_{nullptr};
  pixoo::LightStatePublicationGuard light_publication_guard_;
  bool solar_refresh_requested_{false};
  bool publishing_solar_{false};
  sensor::Sensor *frame_average_sensor_{nullptr};
  sensor::Sensor *frame_max_sensor_{nullptr};
  sensor::Sensor *rendered_fps_sensor_{nullptr};
  sensor::Sensor *sent_fps_sensor_{nullptr};
  sensor::Sensor *late_frames_sensor_{nullptr};
  sensor::Sensor *busy_drops_sensor_{nullptr};
  uint32_t frame_metrics_window_ms_{0};
  ActionRequests action_requests_;
  std::unique_ptr<RenderWorker> worker_;
  WorkerState worker_state_{};
  LightEntitySync light_sync_;
  ESPPreferenceObject light_preference_;
  uint32_t sequence_{0};
  uint32_t last_admitted_sequence_{0};
  uint32_t latest_solar_sequence_{0};
  uint32_t pending_elevation_sequence_{0};
  uint32_t metrics_generation_{0};
  bool pending_solar_{false};
  bool repair_solar_mode_{false};
  std::optional<uint32_t> retry_solar_levels_after_;
  bool pending_elevation_{false};
  bool pending_reboot_{false};
  bool pending_factory_reset_{false};
  bool factory_reset_{false};
  bool persist_on_stop_{false};
  bool panel_fault_reported_{false};
  uint32_t firmware_update_ticket_{0};
  bool firmware_update_active_{false};
  bool stopping_{false};
  bool started_{false};
};

template<typename... Ts>
class ShowNotificationAction : public Action<Ts...> {
 public:
  explicit ShowNotificationAction(FirmwareAppComponent *parent) : parent_(parent) {}

  TEMPLATABLE_VALUE(std::string, text)
  TEMPLATABLE_VALUE(std::string, title)
  TEMPLATABLE_VALUE(std::string, severity)
  TEMPLATABLE_VALUE(int32_t, duration)
  TEMPLATABLE_VALUE(std::string, sound)

  void play(const Ts &...x) override {
    this->parent_->ShowNotification(this->text_.value(x...),
                                    this->title_.value(x...),
                                    this->severity_.value(x...),
                                    this->duration_.value(x...),
                                    this->sound_.value(x...));
  }

 protected:
  FirmwareAppComponent *parent_;
};

template<typename... Ts>
class ShowReactionAction : public Action<Ts...> {
 public:
  explicit ShowReactionAction(FirmwareAppComponent *parent) : parent_(parent) {}

  TEMPLATABLE_VALUE(std::string, reaction)

  void play(const Ts &...x) override {
    this->parent_->ShowReaction(this->reaction_.value(x...));
  }

 protected:
  FirmwareAppComponent *parent_;
};

#define PIXOO_TIMING_ACTION(Name) \
  template<typename... Ts> class Name##Action : public Action<Ts...> { \
   public: \
    explicit Name##Action(FirmwareAppComponent *parent) : parent_(parent) {} \
    void play(const Ts &...x) override { (void) sizeof...(x); parent_->Name(); } \
   protected: FirmwareAppComponent *parent_; \
  };
PIXOO_TIMING_ACTION(StopwatchStart)
PIXOO_TIMING_ACTION(TimingPause)
PIXOO_TIMING_ACTION(TimingResume)
PIXOO_TIMING_ACTION(TimingStop)
PIXOO_TIMING_ACTION(TimingMinimize)
PIXOO_TIMING_ACTION(TimingShow)
#undef PIXOO_TIMING_ACTION

template<typename... Ts>
class TimerStartAction : public Action<Ts...> {
 public:
  explicit TimerStartAction(FirmwareAppComponent *parent) : parent_(parent) {}
  TEMPLATABLE_VALUE(int32_t, duration_seconds)
  void play(const Ts &...x) override {
    this->parent_->QueueTimerStart(this->duration_seconds_.value(x...));
  }
 protected:
  FirmwareAppComponent *parent_;
};

template<typename... Ts>
class RebootAction : public Action<Ts...> {
 public:
  explicit RebootAction(FirmwareAppComponent *parent) : parent_(parent) {}

  void play(const Ts &...x) override {
    (void) sizeof...(x);
    this->parent_->RequestReboot();
  }

 protected:
  FirmwareAppComponent *parent_;
};

template<typename... Ts>
class BeginFirmwareUpdateAction : public Action<Ts...> {
 public:
  explicit BeginFirmwareUpdateAction(FirmwareAppComponent *parent)
      : parent_(parent) {}

  void play(const Ts &...x) override {
    (void) sizeof...(x);
    this->parent_->BeginFirmwareUpdate();
  }

 protected:
  FirmwareAppComponent *parent_;
};

template<typename... Ts>
class ClearOverlayQueueAction : public Action<Ts...> {
 public:
  explicit ClearOverlayQueueAction(FirmwareAppComponent *parent) : parent_(parent) {}

  void play(const Ts &...x) override {
    (void) sizeof...(x);
    this->parent_->ClearOverlayQueue();
  }

 protected:
  FirmwareAppComponent *parent_;
};

}  // namespace esphome::pixoo64
