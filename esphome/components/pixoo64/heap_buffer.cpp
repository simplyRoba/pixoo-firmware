#include "heap_buffer.h"

#include <utility>

#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
#else
#include <cstdlib>
#endif

namespace esphome::pixoo64::adapters::http_body {

HeapBuffer::~HeapBuffer() { this->Reset(); }

HeapBuffer::HeapBuffer(HeapBuffer &&other) noexcept { this->Swap(other); }

HeapBuffer &HeapBuffer::operator=(HeapBuffer &&other) noexcept {
  if (this != &other) {
    this->Reset();
    this->Swap(other);
  }
  return *this;
}

HeapBuffer HeapBuffer::Allocate(size_t size, uint32_t capabilities) {
  if (size == 0)
    return {};
#ifdef ESP_PLATFORM
  auto *data = heap_caps_malloc(size, capabilities);
#else
  (void) capabilities;
  auto *data = std::malloc(size);
#endif
  return HeapBuffer(static_cast<uint8_t *>(data), size);
}

void HeapBuffer::Reset() {
  if (this->data_ != nullptr) {
#ifdef ESP_PLATFORM
    heap_caps_free(this->data_);
#else
    std::free(this->data_);
#endif
  }
  this->data_ = nullptr;
  this->capacity_ = 0;
}

void HeapBuffer::Swap(HeapBuffer &other) noexcept {
  std::swap(this->data_, other.data_);
  std::swap(this->capacity_, other.capacity_);
}

} // namespace esphome::pixoo64::adapters::http_body
