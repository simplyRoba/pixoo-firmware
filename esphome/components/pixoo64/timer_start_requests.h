#pragma once

#include <array>
#include <utility>

#include "render_worker_bridge.h"

namespace esphome::pixoo64 {

// Main-task call IDs; only the result of an admitted command is shared with the worker.
class TimerStartRequests {
 public:
  template<class Submit> void Queue(int32_t seconds, uint32_t call_id, Submit submit) {
    Slot *slot = nullptr;
    if (call_id != 0) {
      slot = Find_(0);
      if (!slot) return;  // An untracked call reads as unavailable.
      slot->call_id = call_id;
      slot->result.store(TimerStartResult::kPending);
    }
    if (pixoo::TimerDurationMsFromSeconds(seconds) == 0) {
      if (slot) slot->result.store(TimerStartResult::kInvalidDuration);
      return;
    }
    WorkerCommand command;
    command.kind = WorkerCommandKind::kTimerStart;
    command.integer = seconds;
    if (slot) command.timer_start_result = &slot->result;
    if (!submit(std::move(command)) && slot) slot->result.store(TimerStartResult::kUnavailable);
  }

  bool Pending(uint32_t call_id) { return Result_(call_id) == TimerStartResult::kPending; }
  bool Started(uint32_t call_id) { return Result_(call_id) == TimerStartResult::kStarted; }

  const char *Error(uint32_t call_id) {
    switch (Result_(call_id)) {
      case TimerStartResult::kStarted: return "";
      case TimerStartResult::kInvalidDuration: return "Duration must be between 1 and 5999 seconds";
      case TimerStartResult::kRejected: return "Timer did not start: panel fault";
      default: return "Timer start unavailable";
    }
  }

  void Release(uint32_t call_id) {
    auto *slot = Find_(call_id);
    if (slot && slot->result.load() != TimerStartResult::kPending) slot->call_id = 0;
  }

 private:
  struct Slot {
    uint32_t call_id{0};
    std::atomic<TimerStartResult> result{TimerStartResult::kUnavailable};
  };
  Slot *Find_(uint32_t call_id) {
    for (auto &slot : slots_) if (slot.call_id == call_id) return &slot;
    return nullptr;
  }
  TimerStartResult Result_(uint32_t call_id) {
    auto *slot = call_id ? Find_(call_id) : nullptr;
    return slot ? slot->result.load() : TimerStartResult::kUnavailable;
  }
  std::array<Slot, kWorkerCommandCapacity> slots_{};
};

}  // namespace esphome::pixoo64
