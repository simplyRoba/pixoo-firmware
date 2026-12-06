#pragma once

#include <optional>

#include "render_worker_bridge.h"

namespace esphome::pixoo64 {

// Main-task projection of the worker's light state into the ESPHome entity.
class LightEntitySync {
 public:
  void Restore(pixoo::LightState light) {
    entity_light_ = light;
    saved_light_ = light;
  }

  // The listener sees merged values. Compare with the last entity level,
  // including our own publications, not with the worker's effective level.
  bool ObserveLight(pixoo::LightState light) {
    const bool changed = light.brightness != entity_light_.brightness;
    entity_light_ = light;
    return changed;
  }

  template<typename Save>
  void PersistConfigured(pixoo::LightState light, Save save) {
    if (light.on == saved_light_.on && light.brightness == saved_light_.brightness) return;
    if (save(light)) saved_light_ = light;
  }

  void TargetReached(bool transitioning, bool called) {
    // ESPHome invokes the target listener before publishing an instant or flash
    // call; only the flash has a transformer at that point. A regular transition
    // invokes it at completion, after the transformer is released.
    flash_call_ = transitioning && called;
  }

  template<typename Restore>
  std::optional<bool> ObserveRemote(pixoo::LightState light, bool called, Restore restore) {
    if (!called) return std::nullopt;
    if (flash_call_) {
      flash_call_ = false;
      // Cancel before another call can inherit the temporary state. This is the
      // initial call's publication, not a callback from transformer teardown.
      restore(entity_light_);
      return std::nullopt;
    }
    return ObserveLight(light);
  }

  void Accepted(uint32_t sequence) {
    pending_light_ = sequence;
    if (repair_pending_) repair_sequence_ = sequence;
    ++input_revision_;
  }

  void Rejected(uint32_t last_admitted_sequence) {
    repair_pending_ = true;
    repair_sequence_ = last_admitted_sequence;
    ++input_revision_;
  }

  bool ShouldPublish(const WorkerOutput &output) {
    if (restored_revision_ && !WorkerSequenceBefore(*restored_revision_, output.light_revision))
      return false;
    restored_revision_.reset();
    if (repair_pending_) {
      // An output can arrive before the snapshot for the command that emitted it.
      drained_revision_ = output.light_revision;
      return false;
    }
    if (pending_light_ && WorkerSequenceBefore(output.sequence, *pending_light_))
      return false;
    pending_light_.reset();
    return true;
  }

  template<typename Publish>
  void Reconcile(const WorkerState &state, bool worker_stopped, Publish publish) {
    // A command can be admitted to the FIFO but discarded by a latched fault.
    if (state.panel_fault && pending_light_ && !repair_pending_)
      Rejected(*pending_light_);
    if (!repair_pending_) return;
    if (!worker_stopped &&
        ((repair_sequence_ != 0 && WorkerSequenceBefore(state.processed_sequence, repair_sequence_)) ||
         (drained_revision_ && WorkerSequenceBefore(state.light_revision, *drained_revision_))))
      return;

    const uint32_t input_revision = input_revision_;
    publish(state.effective_light);
    if (input_revision_ != input_revision) return;
    restored_revision_ = state.light_revision;
    drained_revision_.reset();
    pending_light_.reset();
    repair_pending_ = false;
  }

 private:
  pixoo::LightState saved_light_{};
  pixoo::LightState entity_light_{};
  std::optional<uint32_t> pending_light_;
  std::optional<uint32_t> drained_revision_;
  std::optional<uint32_t> restored_revision_;
  uint32_t repair_sequence_{0};
  uint32_t input_revision_{0};
  bool repair_pending_{false};
  bool flash_call_{false};
};

}  // namespace esphome::pixoo64
