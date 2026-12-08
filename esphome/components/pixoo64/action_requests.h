#pragma once

#include <array>
#include <new>
#include <utility>

#include "render_worker_bridge.h"

namespace esphome::pixoo64 {

// Only the atomic result crosses tasks. The main task retains each slot until
// the worker has finished with it and the API automation has read the result.
class ActionRequests {
 public:
  template<class Prepare, class Submit>
  ActionResult Queue(uint32_t call_id, WorkerCommandKind kind, Prepare prepare, Submit submit) {
    Slot *slot = nullptr;
    if (call_id != 0) {
      slot = Find_(0);
      if (!slot) return ActionResult::kNoReplySlot;
      slot->call_id = call_id;
      slot->result.store(ActionResult::kPending);
    }
    WorkerCommand command;
    command.kind = kind;
    if (slot) command.reply = &slot->result;
    auto result = prepare(command);
    if (result == ActionResult::kPending) result = submit(std::move(command));
    if (slot && result != ActionResult::kPending) slot->result.store(result);
    return result;
  }

  template<class Submit>
  void QueueTimer(int32_t seconds, uint32_t call_id, Submit submit) {
    Queue(call_id, WorkerCommandKind::kTimerStart, [seconds](WorkerCommand &command) {
      if (pixoo::TimerDurationMsFromSeconds(seconds) == 0) return ActionResult::kInvalidDuration;
      command.integer = seconds;
      return ActionResult::kPending;
    }, submit);
  }

  bool Pending(uint32_t call_id) { return Result_(call_id) == ActionResult::kPending; }
  bool Accepted(uint32_t call_id) { return Result_(call_id) == ActionResult::kAccepted; }
  const char *Error(uint32_t call_id) { return ErrorFor(Result_(call_id)); }

  const char *TimerError(uint32_t call_id) {
    switch (Result_(call_id)) {
      case ActionResult::kAccepted: return "";
      case ActionResult::kInvalidDuration: return ErrorFor(ActionResult::kInvalidDuration);
      case ActionResult::kPanelFault: return "Timer did not start: panel fault";
      default: return "Timer start unavailable";
    }
  }

  static const char *ErrorFor(ActionResult result) {
    switch (result) {
      case ActionResult::kAccepted: return "";
      case ActionResult::kPanelFault: return "Panel fault";
      case ActionResult::kInvalidDuration: return "Duration must be between 1 and 5999 seconds";
      case ActionResult::kNoReplySlot: return "Too many pending action responses";
      case ActionResult::kWorkerQueueFull: return "Render worker command queue is full";
      case ActionResult::kDiscarded: return "Render worker stopped before applying the command";
      case ActionResult::kOverlayQueueFull: return "Overlay queue is full";
      case ActionResult::kTimerFinished: return "Dismiss the finished timer before queuing overlays";
      case ActionResult::kTextTooLong: return "Notification text or title is too long";
      case ActionResult::kInvalidReaction: return "Unknown reaction";
      case ActionResult::kAllocationFailed: return "Could not allocate notification storage";
      default: return "Render worker unavailable";
    }
  }

  void Release(uint32_t call_id) {
    auto *slot = call_id ? Find_(call_id) : nullptr;
    if (slot && slot->result.load() != ActionResult::kPending) slot->call_id = 0;
  }

 private:
  struct Slot {
    uint32_t call_id{0};
    std::atomic<ActionResult> result{ActionResult::kUnavailable};
  };
  Slot *Find_(uint32_t call_id) {
    for (auto &slot : slots_) if (slot.call_id == call_id) return &slot;
    return nullptr;
  }
  ActionResult Result_(uint32_t call_id) {
    auto *slot = call_id ? Find_(call_id) : nullptr;
    return slot ? slot->result.load() : ActionResult::kNoReplySlot;
  }
  std::array<Slot, kWorkerCommandCapacity> slots_{};
};

template<class Allocate>
ActionResult PrepareNotification(WorkerCommand &command, const std::string &text,
                                 const std::string &title, const std::string &severity,
                                 int32_t duration_seconds, const pixoo::Sound *sound, Allocate allocate) {
  if (text.size() > pixoo::kMaximumNotificationTextBytes || title.size() > pixoo::kMaximumNotificationTextBytes)
    return ActionResult::kTextTooLong;
  void *memory = allocate(sizeof(pixoo::NotificationRequest));
  if (!memory) return ActionResult::kAllocationFailed;
  command.notification.reset(new (memory) pixoo::NotificationRequest{
      {text, pixoo::ParseSeverity(severity), title},
      pixoo::NotificationDurationMsFromSeconds(duration_seconds),
      sound != nullptr, sound ? *sound : pixoo::Sound::kChirp});
  return ActionResult::kPending;
}

inline ActionResult PrepareReaction(WorkerCommand &command, const std::string &name) {
  command.reaction = pixoo::ParseReaction(name);
  return name == pixoo::ReactionName(command.reaction) ? ActionResult::kPending : ActionResult::kInvalidReaction;
}

}  // namespace esphome::pixoo64
