#pragma once

#include <cstddef>
#include <cstdint>

namespace esphome::pixoo64::adapters::http_body {

// Owns a capability-qualified heap allocation until moved or swapped.
class HeapBuffer {
public:
  HeapBuffer() = default;
  ~HeapBuffer();
  HeapBuffer(const HeapBuffer &) = delete;
  HeapBuffer &operator=(const HeapBuffer &) = delete;
  HeapBuffer(HeapBuffer &&other) noexcept;
  HeapBuffer &operator=(HeapBuffer &&other) noexcept;

  static HeapBuffer Allocate(size_t size, uint32_t capabilities);
  uint8_t *data() const { return this->data_; }
  size_t capacity() const { return this->capacity_; }
  explicit operator bool() const { return this->data_ != nullptr; }
  void Reset();
  // Only Swap is safe for exchanging nonempty owners under a lock.
  void Swap(HeapBuffer &other) noexcept;

  // Consumes the transfer allocation. The optional cache never retains spare
  // capacity. The callback has realloc semantics: on failure the old block
  // still belongs to this buffer.
  template <typename Reallocate>
  HeapBuffer TakeExact(size_t size, Reallocate reallocate) && {
    HeapBuffer exact;
    if (*this && size != 0 && size <= this->capacity_) {
      if (size == this->capacity_) {
        exact.Swap(*this);
      } else if (auto *shrunk = reallocate(this->data_, size)) {
        this->data_ = static_cast<uint8_t *>(shrunk);
        this->capacity_ = size;
        exact.Swap(*this);
      }
    }
    this->Reset();
    return exact;
  }

private:
  HeapBuffer(uint8_t *data, size_t capacity)
      : data_(data), capacity_(data != nullptr ? capacity : 0) {}

  uint8_t *data_{nullptr};
  size_t capacity_{0};
};

} // namespace esphome::pixoo64::adapters::http_body
