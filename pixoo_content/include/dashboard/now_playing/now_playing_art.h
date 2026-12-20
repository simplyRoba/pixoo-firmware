#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>

namespace pixoo::now_playing {

constexpr size_t kArtworkWidth = 64;
constexpr size_t kArtworkHeight = 64;
constexpr size_t kArtworkPixelCount = kArtworkWidth * kArtworkHeight;
constexpr size_t kArtworkRgb565Bytes =
    kArtworkPixelCount * sizeof(uint16_t);

uint16_t Rgb565(uint8_t red, uint8_t green, uint8_t blue);

// Generates the same full-frame dark record motif for an identity on every
// call. The destination is caller-owned and the function allocates no memory.
bool GenerateArtworkPlaceholder(uint64_t identity, uint16_t *destination,
                                size_t destination_count);

class PlaceholderJob {
 public:
  // Render task only. The destination must hold kArtworkPixelCount pixels
  // and is left unchanged on a miss.
  bool TryCopy(uint64_t key, uint16_t *destination);

  // Main task only. Generates at most two rows per call.
  void Step();

 private:
  uint16_t pixels_[kArtworkPixelCount];
  uint64_t key_ = 0;
  size_t next_row_ = 0;
  // True hands the job to the main task; false hands it to the render task.
  std::atomic<bool> working_{false};
};

}  // namespace pixoo::now_playing
