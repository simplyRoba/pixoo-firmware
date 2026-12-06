#pragma once

#include <optional>

#include "render_worker_bridge.h"

namespace esphome::pixoo64 {

// Main-task projection of the worker's light state into the ESPHome entity.
class LightEntitySync {
 public:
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

  // Run outside the remote-values listener: LightCall saves after notifying it.
  template<typename Publish>
  void Reconcile(const WorkerState &state, bool worker_stopped, Publish publish) {
    if (!repair_pending_) return;
    if (!worker_stopped &&
        ((repair_sequence_ != 0 && WorkerSequenceBefore(state.processed_sequence, repair_sequence_)) ||
         (drained_revision_ && WorkerSequenceBefore(state.light_revision, *drained_revision_))))
      return;

    const uint32_t input_revision = input_revision_;
    // ESPHome saves its remote values, so save the manual setting first, then
    // publish a different solar level without saving it.
    publish(state.configured_light, true);
    if (input_revision_ != input_revision) return;
    if (state.effective_light.on != state.configured_light.on ||
        state.effective_light.brightness != state.configured_light.brightness) {
      publish(state.effective_light, false);
      if (input_revision_ != input_revision) return;
    }
    restored_revision_ = state.light_revision;
    drained_revision_.reset();
    pending_light_.reset();
    repair_pending_ = false;
  }

 private:
  std::optional<uint32_t> pending_light_;
  std::optional<uint32_t> drained_revision_;
  std::optional<uint32_t> restored_revision_;
  uint32_t repair_sequence_{0};
  uint32_t input_revision_{0};
  bool repair_pending_{false};
};

}  // namespace esphome::pixoo64
