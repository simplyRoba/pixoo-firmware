#pragma once

namespace esphome::pixoo64 {

// Call after the worker has paused or stopped, so no new play can follow the drain.
template<typename DrainOutputs, typename SoundAdapter>
bool ServiceOtaSound(DrainOutputs drain_outputs, SoundAdapter *sound) {
  drain_outputs();
  return sound == nullptr || sound->StopAndService();
}

}  // namespace esphome::pixoo64
