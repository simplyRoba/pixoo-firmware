#pragma once

#include <cstdint>
#include <string>
#include <utility>

#include "esphome/components/display/display.h"

namespace pixoo {
class EqualizerLevelsSink;
}  // namespace pixoo

namespace esphome::pixoo64::dashboard {

class Dashboard {
 public:
  virtual ~Dashboard() = default;
  void set_id(std::string id) { this->id_ = std::move(id); }
  const std::string &id() const { return this->id_; }
  void set_label(std::string label) { this->label_ = std::move(label); }
  const std::string &label() const { return this->label_; }
  void set_frame_interval_ms(uint32_t interval_ms) {
    this->frame_interval_ms_ = interval_ms;
  }
  uint32_t frame_interval_ms() const { return this->frame_interval_ms_; }
  virtual void CaptureInputs() {}
  virtual bool available() const = 0;
  virtual bool requires_microphone() const { return false; }
  // Non-null for a dashboard that consumes microphone spectrum levels, letting
  // the renderer fan captured levels out to every such dashboard.
  virtual pixoo::EqualizerLevelsSink *levels_sink() { return nullptr; }
  virtual void Render(display::Display &display) const = 0;
  virtual void Prepare(uint32_t now_ms) { (void) now_ms; }
  virtual void CancelPreparation(uint32_t now_ms) { (void) now_ms; }
  // Unavailable indicates a known blocker, not just data still in flight.
  enum class PreparationState { kPreparing, kReady, kUnavailable, kShowLoaderNow };
  virtual PreparationState GetPreparationState() const {
    return this->available() ? PreparationState::kReady
                             : PreparationState::kUnavailable;
  }
  bool ReadyToShow() const { return this->GetPreparationState() == PreparationState::kReady; }
  // Called at the base-frame handoff, before the outgoing dashboard is hidden.
  // kReady commits via OnShow in this frame. kPreparing allows the outgoing
  // frame to remain during the grace period; kShowLoaderNow skips that grace.
  virtual PreparationState PrepareToShow(uint32_t now_ms) {
    (void) now_ms;
    return this->GetPreparationState();
  }
  virtual bool HasPresentation() const { return this->available(); }
  // Called on the visible dashboard each render tick, before Render(). Lets a
  // dashboard signal demand for data (e.g. request a weather refresh) and
  // advance animation state to `now_ms`; Render() is const.
  virtual void Tick(uint32_t now_ms) { (void) now_ms; }
  // Presentation entry and exit, independent of temporary full-screen cover.
  virtual void OnShow(uint32_t now_ms) { (void) now_ms; }
  virtual void OnHide(uint32_t now_ms) { (void) now_ms; }
  // Visibility-only work may stop without discarding the retained presentation.
  virtual void SetVisibleServices(bool enabled, uint32_t now_ms) {
    (void) enabled;
    (void) now_ms;
  }
  // Idempotently release inactive rendering scratch, preserving presentation
  // state. Render() may recreate it without another OnShow().
  virtual void ReleaseRenderResources() {}

 protected:
  std::string id_;
  std::string label_{"Dashboard"};
  uint32_t frame_interval_ms_{33};
};

}  // namespace esphome::pixoo64::dashboard
