#include "home_assistant_media_source.h"

#ifdef USE_PIXOO64_NOW_PLAYING

#include <atomic>
#include <cstring>
#include <functional>
#include <limits>
#include <utility>

#include "esp_heap_caps.h"

#include "async_worker.h"
#include "esphome/components/api/api_server.h"
#include "esphome/components/http_request/http_request.h"
#include "esphome/components/time/real_time_clock.h"
#include "esphome/core/application.h"
#include "esphome/core/hal.h"
#include "esphome/core/log.h"
#include "home_assistant_playback.h"
#include "http_body_reader.h"
#include "http_request_gate.h"
#include "snapshot_buffer.h"

namespace esphome::pixoo64::adapters {
namespace {
const char *const TAG = "pixoo64.now_playing";
constexpr uint64_t kArtworkIdentityDomain = 0x415254574f524b55ull; // ARTWORKU
constexpr size_t kArtworkReadChunkBytes = 512;
constexpr uint32_t kArtworkBodyCapabilities = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;

uint16_t *AllocateArtworkSlot() {
  // Source slots are copied only when an artwork revision changes. They are
  // deliberately PSRAM-only; consuming internal render memory as a fallback is
  // worse than degrading to the procedural artwork path.
  return static_cast<uint16_t *>(heap_caps_malloc(
      artwork::kArtworkRgb565Bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
}

struct ArtworkCancellationContext {
  const async::AsyncWorker *worker{nullptr};
  const std::atomic<bool> *eligible{nullptr};
  const std::atomic<uint32_t> *generation{nullptr};
  uint32_t expected_generation{0};
};

bool ArtworkCancelled(void *opaque) {
  auto *context = static_cast<ArtworkCancellationContext *>(opaque);
  return context == nullptr || context->worker == nullptr ||
         context->eligible == nullptr || context->generation == nullptr ||
         context->worker->StopRequested() ||
         !context->eligible->load(std::memory_order_acquire) ||
         context->generation->load(std::memory_order_acquire) !=
             context->expected_generation;
}

// Current ESPHome transport logs its input URL on non-2xx status. Production
// enables per-tag runtime levels and keeps this transport tag disabled so a
// signed artwork query cannot reach UART or native-API logs. Project-owned
// warnings contain only status and byte counts.

} // namespace

struct HomeAssistantMediaSource::Impl {
  struct Request {
    char url[now_playing_config::kMaxResolvedArtworkUrlBytes + 1]{};
    uint16_t url_size{0};
    uint64_t identity{0};
    uint32_t revision{0};
    uint32_t generation{0};
    uint32_t cancellation_generation{0};
  };
  struct Completion {
    Request request{};
    bool succeeded{false};
  };

  explicit Impl(std::function<void()> fetch_job,
                std::function<void()> decode_job)
      : fetch_worker(std::move(fetch_job), 12288, 0, 0, false,
                     "pixoo_art_http"),
        decode_worker(std::move(decode_job), 12288, 0, 1, false,
                      "pixoo_art_dec") {}

  void ReclaimHandoff() {
    http_body::HeapBuffer body;
    taskENTER_CRITICAL(&this->artwork_mux);
    body.Swap(this->handoff_encoded);
    this->handoff_encoded_size = 0;
    taskEXIT_CRITICAL(&this->artwork_mux);
  }

  void PublishCompletion(const Completion &result) {
    if (this->fetch_worker.StopRequested() ||
        this->decode_worker.StopRequested())
      return;
    this->completion.Publish(result);
    this->attempt.Complete();
  }

  async::AsyncWorker fetch_worker;
  async::AsyncWorker decode_worker;
  async::SnapshotBuffer<Request> request;
  async::SnapshotBuffer<Completion> completion;
  artwork::AttemptLifecycle attempt;

  std::atomic<bool> eligible{false};
  std::atomic<uint32_t> generation{1};
  bool requested_visible{false};
  bool visibility_dirty{false};
  bool hide_pending{false};
  Request handoff_request{};
  http_body::HeapBuffer handoff_encoded;
  size_t handoff_encoded_size{0};
  mutable portMUX_TYPE artwork_mux = portMUX_INITIALIZER_UNLOCKED;
  uint16_t *slots[artwork::kArtworkSlotCount]{nullptr, nullptr};
  uint32_t reader_pins[artwork::kArtworkSlotCount]{0, 0};
  int8_t published_slot{-1};
  int8_t writing_slot{-1};
  uint64_t published_identity{0};
  uint64_t writing_identity{0};
  // Only the decode worker accesses this cache, which belongs to published_slot.
  http_body::HeapBuffer published_encoded;
  uint32_t published_revision{0};
  uint32_t writing_revision{0};
  uint32_t writing_generation{0};
};

HomeAssistantMediaSource::HomeAssistantMediaSource() {
  this->impl_ = new Impl([this]() { this->FetchArtworkJob_(); },
                         [this]() { this->DecodeArtworkJob_(); });
}

HomeAssistantMediaSource::~HomeAssistantMediaSource() {
  if (this->impl_ != nullptr) {
    this->impl_->fetch_worker.RequestStop();
    this->impl_->decode_worker.RequestStop();
    this->impl_->fetch_worker.Stop();
    this->impl_->decode_worker.Stop();
    if (this->impl_->slots[0] != nullptr)
      heap_caps_free(this->impl_->slots[0]);
    if (this->impl_->slots[1] != nullptr)
      heap_caps_free(this->impl_->slots[1]);
    delete this->impl_;
    this->impl_ = nullptr;
  }
}

void HomeAssistantMediaSource::setup() {
  if (this->api_server_ == nullptr) {
    ESP_LOGE(TAG, "API server is required");
    this->mark_failed();
    return;
  }
  if (!this->impl_->request.Initialize() || !this->impl_->completion.Initialize() ||
      !this->snapshot_.Initialize()) {
    ESP_LOGE(TAG, "failed to allocate media snapshots in PSRAM");
    this->impl_->fetch_worker.RequestStop();
    this->impl_->decode_worker.RequestStop();
    this->mark_failed();
    return;
  }
  this->snapshot_.Publish(this->session_.CurrentSnapshot());
  if (global_preferences != nullptr) {
    this->preference_ =
        global_preferences->make_preference<now_playing_config::ConfigRecord>(
            now_playing_config::kPreferenceKey, true);
    now_playing_config::ConfigRecord loaded{};
    if (this->preference_.load(&loaded) &&
        now_playing_config::ValidateConfigRecord(loaded)) {
      this->record_ = loaded;
      this->configured_ = true;
      this->config_revision_ = loaded.revision;
    }
  }
  const bool connected = FindHomeAssistantClient(this->api_server_) != nullptr;
  this->session_.Start(this->configured_, this->config_revision_, connected, millis());
  if (this->configured_)
    this->RegisterSubscriptions_();
  if (this->impl_ != nullptr && this->configured_) {
    this->impl_->slots[0] = AllocateArtworkSlot();
    this->impl_->slots[1] = AllocateArtworkSlot();
    if (this->impl_->slots[0] == nullptr || this->impl_->slots[1] == nullptr) {
      if (this->impl_->slots[0] != nullptr)
        heap_caps_free(this->impl_->slots[0]);
      if (this->impl_->slots[1] != nullptr)
        heap_caps_free(this->impl_->slots[1]);
      this->impl_->slots[0] = nullptr;
      this->impl_->slots[1] = nullptr;
      ESP_LOGW(TAG,
               "PSRAM artwork allocation failed; metadata remains available");
    } else if (!this->impl_->fetch_worker.Start() ||
               !this->impl_->decode_worker.Start()) {
      this->impl_->fetch_worker.RequestStop();
      this->impl_->decode_worker.RequestStop();
      this->impl_->fetch_worker.Stop();
      this->impl_->decode_worker.Stop();
      heap_caps_free(this->impl_->slots[0]);
      heap_caps_free(this->impl_->slots[1]);
      this->impl_->slots[0] = nullptr;
      this->impl_->slots[1] = nullptr;
      ESP_LOGE(TAG, "failed to start PSRAM artwork workers");
    } else {
      ESP_LOGCONFIG(TAG,
                    "Artwork HTTP task: task=pixoo_art_http core=0 priority=0 "
                    "stack=12288 bytes in PSRAM");
      ESP_LOGCONFIG(TAG,
                    "Artwork decode task: task=pixoo_art_dec core=1 priority=0 "
                    "stack=12288 bytes in PSRAM");
    }
  }
}

void HomeAssistantMediaSource::on_shutdown() {
  if (this->impl_ != nullptr) {
    this->impl_->fetch_worker.RequestStop();
    this->impl_->decode_worker.RequestStop();
  }
}

bool HomeAssistantMediaSource::teardown() {
  if (this->impl_ == nullptr)
    return true;
  if (!this->impl_->fetch_worker.IsStopped() ||
      !this->impl_->decode_worker.IsStopped())
    return false;
  this->impl_->ReclaimHandoff();
  return true;
}

void HomeAssistantMediaSource::ClearArtwork() {
  std::memset(this->desired_artwork_url_, 0,
              sizeof(this->desired_artwork_url_));
  this->desired_artwork_url_size_ = 0;
  this->desired_artwork_identity_ = 0;
  const uint32_t old_generation = this->artwork_fetch_policy_.generation();
  this->artwork_fetch_policy_.SetDesired(0);
  if (this->impl_ != nullptr) {
    taskENTER_CRITICAL(&this->impl_->artwork_mux);
    if (old_generation != this->artwork_fetch_policy_.generation())
      this->impl_->generation.fetch_add(1, std::memory_order_acq_rel);
    taskEXIT_CRITICAL(&this->impl_->artwork_mux);
  }
}

void HomeAssistantMediaSource::RegisterSubscriptions_() {
  if (this->subscriptions_registered_ || !this->configured_)
    return;
  RegisterPlaybackSubscriptions<StringRef>(*this->api_server_, this->record_.entity_id,
                                           this->session_);
  this->subscriptions_registered_ = true;
}

void HomeAssistantMediaSource::OnApiClientConnected(
    const std::string &client_info) {
  OnPlaybackClientConnected(this->session_, client_info);
}

void HomeAssistantMediaSource::RequestFields(
    const pixoo::now_playing::PlaybackField *fields, size_t count) {
  RequestPlaybackFields<api::SubscribeHomeAssistantStateResponse, StringRef>(
      this->api_server_, this->record_.entity_id, fields, count,
      [](const char *attribute) { ESP_LOGW(TAG, "Could not request %s", attribute); });
}

uint32_t HomeAssistantMediaSource::NowMs() const {
  return millis();
}

std::optional<int64_t> HomeAssistantMediaSource::UtcSeconds() const {
  if (this->clock_ != nullptr) {
    const ESPTime now = this->clock_->utcnow();
    if (now.is_valid())
      return now.timestamp;
  }
  return std::nullopt;
}

void HomeAssistantMediaSource::ResetArtworkRetry() {
  this->artwork_fetch_policy_.ResetRetry();
}

void HomeAssistantMediaSource::loop() {
  const uint32_t now_ms = millis();
  this->session_.Poll(FindHomeAssistantClient(this->api_server_) != nullptr, now_ms);
  this->ConsumeArtworkVisibility_();
  this->ObserveArtworkCompletion_(now_ms);
  this->ScheduleArtwork_(now_ms);
  this->session_.FinishPoll();
}

void HomeAssistantMediaSource::PublishSnapshot(
    const pixoo::now_playing::NowPlayingSnapshot &snapshot) {
  this->snapshot_.Publish(snapshot);
}

pixoo::now_playing::NowPlayingSnapshot HomeAssistantMediaSource::ReadSnapshot() const {
  return this->snapshot_.Get();
}

pixoo::now_playing::NowPlayingData HomeAssistantMediaSource::Data() const {
  return this->ReadSnapshot().data;
}

bool HomeAssistantMediaSource::SnapshotSettled() const {
  return this->ReadSnapshot().settled;
}

void HomeAssistantMediaSource::SetArtworkEligible(bool eligible, uint32_t) {
  if (this->impl_ == nullptr)
    return;
  taskENTER_CRITICAL(&this->impl_->artwork_mux);
  if (this->impl_->requested_visible != eligible) {
    this->impl_->requested_visible = eligible;
    this->impl_->visibility_dirty = true;
    if (!eligible) {
      this->impl_->hide_pending = true;
      this->impl_->eligible.store(false, std::memory_order_release);
      this->impl_->generation.fetch_add(1, std::memory_order_acq_rel);
    }
  }
  taskEXIT_CRITICAL(&this->impl_->artwork_mux);
}

void HomeAssistantMediaSource::ConsumeArtworkVisibility_() {
  if (this->impl_ == nullptr)
    return;
  bool dirty, hidden, visible;
  taskENTER_CRITICAL(&this->impl_->artwork_mux);
  dirty = this->impl_->visibility_dirty;
  hidden = this->impl_->hide_pending;
  visible = this->impl_->requested_visible;
  if (dirty) {
    this->impl_->eligible.store(visible, std::memory_order_release);
    this->impl_->hide_pending = false;
    this->impl_->visibility_dirty = false;
  }
  taskEXIT_CRITICAL(&this->impl_->artwork_mux);
  if (dirty) {
    if (hidden)
      this->artwork_fetch_policy_.SetVisible(false);
    this->artwork_fetch_policy_.SetVisible(visible);
  }
}

bool HomeAssistantMediaSource::CopyArtwork(uint64_t expected_identity,
                                           uint32_t expected_revision,
                                           uint16_t *destination,
                                           size_t destination_count) const {
  if (this->impl_ == nullptr || destination == nullptr ||
      destination_count < artwork::kArtworkPixelCount)
    return false;

  int8_t pinned_slot = -1;
  const uint16_t *source = nullptr;
  taskENTER_CRITICAL(&this->impl_->artwork_mux);
  const int8_t published = this->impl_->published_slot;
  if (published >= 0 &&
      published < static_cast<int8_t>(artwork::kArtworkSlotCount) &&
      this->impl_->slots[published] != nullptr &&
      this->impl_->published_identity == expected_identity &&
      this->impl_->published_revision == expected_revision &&
      this->impl_->reader_pins[published] !=
          std::numeric_limits<uint32_t>::max()) {
    ++this->impl_->reader_pins[published];
    pinned_slot = published;
    source = this->impl_->slots[published];
  }
  taskEXIT_CRITICAL(&this->impl_->artwork_mux);
  if (source == nullptr)
    return false;

  std::memcpy(destination, source, artwork::kArtworkRgb565Bytes);

  taskENTER_CRITICAL(&this->impl_->artwork_mux);
  if (pinned_slot >= 0 &&
      pinned_slot < static_cast<int8_t>(artwork::kArtworkSlotCount) &&
      this->impl_->reader_pins[pinned_slot] != 0)
    --this->impl_->reader_pins[pinned_slot];
  taskEXIT_CRITICAL(&this->impl_->artwork_mux);
  return true;
}

void HomeAssistantMediaSource::ObserveArtworkCompletion_(uint32_t now_ms) {
  if (this->impl_ == nullptr || !this->impl_->attempt.CompletionReady())
    return;
  this->ApplyArtworkCompletion_(now_ms);
  this->impl_->attempt.CompletionConsumed();
}

void HomeAssistantMediaSource::ApplyArtworkCompletion_(uint32_t now_ms) {
  const Impl::Completion completion = this->impl_->completion.Get();
  this->ConsumeArtworkVisibility_();
  if (!this->artwork_fetch_policy_.Accepts(completion.request.generation,
                                           completion.request.identity))
    return;

  const auto candidate = this->session_.PrepareArtworkCompletion(
      completion.request.identity, completion.request.revision,
      completion.succeeded, now_ms);
  const bool changed = candidate.changed();
  this->ConsumeArtworkVisibility_();
  taskENTER_CRITICAL(&this->impl_->artwork_mux);
  const bool current = this->impl_->eligible.load(std::memory_order_acquire) &&
      this->impl_->generation.load(std::memory_order_acquire) ==
          completion.request.cancellation_generation;
  if (current && changed)
    this->session_.PublishArtworkCompletion(candidate, true);
  taskEXIT_CRITICAL(&this->impl_->artwork_mux);
  if (!current)
    return;
  if (changed) {
    this->session_.CommitArtworkCompletion(candidate);
    if (completion.succeeded)
      this->artwork_fetch_policy_.Succeeded();
    else
      this->artwork_fetch_policy_.Failed(now_ms);
  } else if (!completion.succeeded) {
    this->artwork_fetch_policy_.Failed(now_ms);
  }
}

void HomeAssistantMediaSource::ScheduleArtwork_(uint32_t now_ms) {
  if (this->impl_ == nullptr || !this->impl_->attempt.IsIdle() ||
      this->impl_->fetch_worker.StopRequested() ||
      this->impl_->decode_worker.StopRequested() ||
      this->desired_artwork_url_size_ == 0 || this->http_ == nullptr ||
      this->http_gate_ == nullptr)
    return;
  auto data = this->Data();
  if (!data.has_artwork_identity ||
      data.artwork_identity != this->desired_artwork_identity_)
    return;

  bool complete = false;
  bool slots_available = false;
  taskENTER_CRITICAL(&this->impl_->artwork_mux);
  slots_available =
      this->impl_->slots[0] != nullptr && this->impl_->slots[1] != nullptr;
  complete = this->impl_->published_slot >= 0 &&
             this->impl_->published_identity == data.artwork_identity &&
             this->impl_->published_revision == data.artwork_revision;
  taskEXIT_CRITICAL(&this->impl_->artwork_mux);

  // A complete slot can outlive a hide/show boundary even if its completion
  // handoff was discarded while hidden. Reattach it without another fetch.
  if (complete) {
    if (data.artwork_availability ==
        pixoo::now_playing::ArtworkAvailability::kPending) {
      uint32_t generation;
      taskENTER_CRITICAL(&this->impl_->artwork_mux);
      generation = this->impl_->generation.load(std::memory_order_acquire);
      const bool eligible = this->impl_->eligible.load(std::memory_order_acquire);
      taskEXIT_CRITICAL(&this->impl_->artwork_mux);
      if (!eligible)
        return;
      const auto candidate = this->session_.PrepareArtworkCompletion(
          data.artwork_identity, data.artwork_revision, true, now_ms);
      const bool changed = candidate.changed();
      taskENTER_CRITICAL(&this->impl_->artwork_mux);
      const bool current = this->impl_->eligible.load(std::memory_order_acquire) &&
          this->impl_->generation.load(std::memory_order_acquire) == generation;
      if (changed && current)
        this->session_.PublishArtworkCompletion(candidate, false);
      taskEXIT_CRITICAL(&this->impl_->artwork_mux);
      if (changed && current) {
        this->session_.CommitArtworkCompletion(candidate);
        this->artwork_fetch_policy_.Succeeded();
      }
    }
    return;
  }

  if (!slots_available) {
    if (data.artwork_availability ==
        pixoo::now_playing::ArtworkAvailability::kPending) {
      uint32_t generation;
      taskENTER_CRITICAL(&this->impl_->artwork_mux);
      generation = this->impl_->generation.load(std::memory_order_acquire);
      const bool eligible = this->impl_->eligible.load(std::memory_order_acquire);
      taskEXIT_CRITICAL(&this->impl_->artwork_mux);
      if (!eligible)
        return;
      const auto candidate = this->session_.PrepareArtworkCompletion(
          data.artwork_identity, data.artwork_revision, false, now_ms);
      const bool changed = candidate.changed();
      taskENTER_CRITICAL(&this->impl_->artwork_mux);
      const bool current = this->impl_->eligible.load(std::memory_order_acquire) &&
          this->impl_->generation.load(std::memory_order_acquire) == generation;
      if (current && changed)
        this->session_.PublishArtworkCompletion(candidate, false);
      taskEXIT_CRITICAL(&this->impl_->artwork_mux);
      if (current) {
        if (changed)
          this->session_.CommitArtworkCompletion(candidate);
        // Slot allocation cannot recover without reboot.
        this->artwork_fetch_policy_.Succeeded();
      }
    }
    return;
  }

  if (!this->artwork_fetch_policy_.ShouldStart(now_ms, false, false))
    return;

  Impl::Request request{};
  request.url_size = this->desired_artwork_url_size_;
  std::memcpy(request.url, this->desired_artwork_url_, request.url_size + 1);
  request.identity = data.artwork_identity;
  request.revision = data.artwork_revision;
  request.generation = this->artwork_fetch_policy_.generation();
  taskENTER_CRITICAL(&this->impl_->artwork_mux);
  const bool eligible = this->impl_->eligible.load(std::memory_order_acquire);
  request.cancellation_generation = this->impl_->generation.load(std::memory_order_acquire);
  taskEXIT_CRITICAL(&this->impl_->artwork_mux);
  if (!eligible || !this->impl_->attempt.TryStart())
    return;

  // Only an admitted retry reopens the failed revision as pending.
  if (data.artwork_availability ==
      pixoo::now_playing::ArtworkAvailability::kFailed)
    this->session_.BeginArtworkRetry(request.identity, request.revision, now_ms);
  this->impl_->request.Publish(request);
  if (this->impl_->fetch_worker.Wake())
    return;

  ESP_LOGW(TAG, "artwork HTTP task unavailable");
  this->impl_->PublishCompletion({request, false});
}

void HomeAssistantMediaSource::FetchArtworkJob_() {
  if (this->impl_ == nullptr || this->impl_->fetch_worker.StopRequested())
    return;
  const Impl::Request request = this->impl_->request.Get();
  size_t encoded_size = 0;
  auto encoded = this->FetchArtwork_(request.url, request.url_size,
                                      request.cancellation_generation,
                                      encoded_size);
  ArtworkCancellationContext cancellation{
      &this->impl_->fetch_worker, &this->impl_->eligible,
      &this->impl_->generation, request.cancellation_generation};

  bool handed_off = false;
  if (encoded) {
    taskENTER_CRITICAL(&this->impl_->artwork_mux);
    if (!ArtworkCancelled(&cancellation) && !this->impl_->handoff_encoded) {
      this->impl_->handoff_request = request;
      this->impl_->handoff_encoded.Swap(encoded);
      this->impl_->handoff_encoded_size = encoded_size;
      handed_off = true;
    }
    taskEXIT_CRITICAL(&this->impl_->artwork_mux);
  }
  if (handed_off) {
    if (this->impl_->decode_worker.Wake())
      return;
    // No other attempt can submit a handoff before completion is consumed.
    this->impl_->ReclaimHandoff();
  }
  encoded.Reset();
  this->impl_->PublishCompletion({request, false});
}

void HomeAssistantMediaSource::DecodeArtworkJob_() {
  if (this->impl_ == nullptr)
    return;
  Impl::Request request{};
  http_body::HeapBuffer encoded;
  size_t encoded_size = 0;
  taskENTER_CRITICAL(&this->impl_->artwork_mux);
  if (this->impl_->handoff_encoded) {
    request = this->impl_->handoff_request;
    encoded.Swap(this->impl_->handoff_encoded);
    encoded_size = std::exchange(this->impl_->handoff_encoded_size, 0);
  }
  taskEXIT_CRITICAL(&this->impl_->artwork_mux);
  if (!encoded)
    return;

  ArtworkCancellationContext cancellation{
      &this->impl_->decode_worker, &this->impl_->eligible,
      &this->impl_->generation, request.cancellation_generation};
  const auto current = [&cancellation]() {
    return !ArtworkCancelled(&cancellation);
  };

  Impl::Completion completion{};
  completion.request = request;
  bool reused = false;
  int8_t target_slot = -1;
  uint16_t *target = nullptr;
  // Only the decode worker publishes slots and replaces their encoded cache.
  // Compare the bounded PSRAM bodies outside the cross-core publication lock.
  const auto &cached = this->impl_->published_encoded;
  const bool body_matches = current() && artwork::EncodedBodiesEqual(
      encoded.data(), encoded_size, cached.data(), cached.capacity());
  if (current()) {
    taskENTER_CRITICAL(&this->impl_->artwork_mux);
    if (body_matches && current()) {
      // Readers may continue using this slot: its pixels do not change.
      this->impl_->published_identity = request.identity;
      this->impl_->published_revision = request.revision;
      completion.succeeded = true;
      reused = true;
    } else if (current() && this->impl_->writing_slot < 0) {
      target_slot = artwork::SelectWritableSlot(this->impl_->published_slot,
                                                this->impl_->reader_pins);
      if (target_slot >= 0 &&
          target_slot < static_cast<int8_t>(artwork::kArtworkSlotCount) &&
          this->impl_->slots[target_slot] != nullptr) {
        target = this->impl_->slots[target_slot];
        this->impl_->writing_slot = target_slot;
        this->impl_->writing_identity = request.identity;
        this->impl_->writing_revision = request.revision;
        this->impl_->writing_generation = request.generation;
      } else {
        target_slot = -1;
      }
    }
    taskEXIT_CRITICAL(&this->impl_->artwork_mux);
  }

  artwork::DecodeStatus decode_status = artwork::DecodeStatus::kDecodeFailed;
  if (target != nullptr && current()) {
    decode_status = artwork::DecodeArtwork(
        encoded.data(), encoded_size, target, artwork::kArtworkPixelCount,
        nullptr, ArtworkCancelled, &cancellation);
  }

  // Shrink only newly decoded, still-current bodies. An empty cache does not
  // prevent publishing the pixels; publication rechecks cancellation below.
  http_body::HeapBuffer cache;
  if (decode_status == artwork::DecodeStatus::kSuccess && current()) {
    cache = std::move(encoded).TakeExact(encoded_size, [](void *data, size_t size) {
      return heap_caps_realloc(data, size, kArtworkBodyCapabilities);
    });
  }

  if (!reused) {
    taskENTER_CRITICAL(&this->impl_->artwork_mux);
    const bool owns_target =
        target_slot >= 0 &&
        target_slot < static_cast<int8_t>(artwork::kArtworkSlotCount) &&
        this->impl_->writing_slot == target_slot &&
        this->impl_->writing_identity == request.identity &&
        this->impl_->writing_revision == request.revision &&
        this->impl_->writing_generation == request.generation &&
        target == this->impl_->slots[target_slot];
    if (decode_status == artwork::DecodeStatus::kSuccess && owns_target &&
        current() && target_slot != this->impl_->published_slot &&
        this->impl_->reader_pins[target_slot] == 0) {
      this->impl_->published_slot = target_slot;
      this->impl_->published_identity = request.identity;
      this->impl_->published_revision = request.revision;
      this->impl_->published_encoded.Swap(cache);
      completion.succeeded = true;
    }
    if (owns_target) {
      this->impl_->writing_slot = -1;
      this->impl_->writing_identity = 0;
      this->impl_->writing_revision = 0;
      this->impl_->writing_generation = 0;
    }
    taskEXIT_CRITICAL(&this->impl_->artwork_mux);
  }

  encoded.Reset();
  cache.Reset();

  if (current() && target != nullptr &&
      decode_status != artwork::DecodeStatus::kSuccess &&
      decode_status != artwork::DecodeStatus::kCancelled) {
    ESP_LOGW(TAG, "artwork decode failed (status %u)",
             static_cast<unsigned>(decode_status));
  }
  if (reused)
    ESP_LOGD(TAG, "artwork reused");
  else if (completion.succeeded)
    ESP_LOGD(TAG, "artwork updated");
  this->impl_->PublishCompletion(completion);
}

http_body::HeapBuffer HomeAssistantMediaSource::FetchArtwork_(
    const char *url, size_t url_size, uint32_t generation, size_t &encoded_size) {
  encoded_size = 0;
  if (this->impl_ == nullptr || url == nullptr || url_size == 0 ||
      this->http_ == nullptr || this->http_gate_ == nullptr)
    return {};
  const auto cancelled = [this, generation]() {
    return this->impl_->fetch_worker.StopRequested() ||
           !this->impl_->eligible.load(std::memory_order_acquire) ||
           this->impl_->generation.load(std::memory_order_acquire) !=
               generation;
  };

  const http_body::ReadOptions options{artwork::kMaxEncodedBytes,
                                       kArtworkReadChunkBytes,
                                       kArtworkBodyCapabilities};
  auto body =
      http_body::GetBounded(this->http_, this->http_gate_,
                            std::string(url, url_size), options, cancelled);
  if (!body.succeeded()) {
    if (body.status != http_body::ReadStatus::kCancelled) {
      ESP_LOGW(TAG, "artwork body request failed (%s, status %d, %zu bytes)",
               http_body::ReadStatusName(body.status), body.http_status,
               body.received_bytes);
    }
    return {};
  }

  if (cancelled())
    return {};
  const artwork::ImageMagic candidate_magic =
      artwork::ClassifyMagic(body.body.data(), body.received_bytes);
  if (candidate_magic != artwork::ImageMagic::kPng &&
      candidate_magic != artwork::ImageMagic::kJpeg) {
    ESP_LOGW(TAG, "artwork body has unsupported magic (%zu bytes)",
             body.received_bytes);
    return {};
  }
  encoded_size = body.received_bytes;
  ESP_LOGD(TAG, "artwork fetched: %zu bytes", encoded_size);
  return std::move(body.body);
}

std::optional<uint64_t> HomeAssistantMediaSource::SelectArtwork(std::string_view reference) {
  std::string resolved;
  if (reference.empty() || !now_playing_config::ResolveArtworkUrl(
                               this->record_.home_assistant_url,
                               this->record_.home_assistant_url_size, reference.data(),
                               reference.size(), &resolved)) {
    this->ClearArtwork();
    return std::nullopt;
  }
  // Identity follows the exact resolved request URL. Equivalent relative and
  // absolute spellings therefore reuse one decoded image, while any signed
  // path/query change still invalidates it.
  const uint64_t identity = pixoo::now_playing::HashNowPlayingBytes(
      kArtworkIdentityDomain, resolved.data(), resolved.size());
  const bool changed = this->desired_artwork_url_size_ != resolved.size() ||
                       std::memcmp(this->desired_artwork_url_, resolved.data(),
                                   resolved.size()) != 0;
  this->desired_artwork_url_size_ = static_cast<uint16_t>(resolved.size());
  std::memcpy(this->desired_artwork_url_, resolved.data(), resolved.size());
  this->desired_artwork_url_[resolved.size()] = '\0';
  this->desired_artwork_identity_ = identity;
  if (changed) {
    this->artwork_fetch_policy_.SetDesired(identity, true);
    if (this->impl_ != nullptr) {
      taskENTER_CRITICAL(&this->impl_->artwork_mux);
      this->impl_->generation.fetch_add(1, std::memory_order_acq_rel);
      taskEXIT_CRITICAL(&this->impl_->artwork_mux);
    }
  }
  return identity;
}

bool HomeAssistantMediaSource::SaveAndSync_(
    const now_playing_config::ConfigRecord &record) {
  return global_preferences != nullptr && this->preference_.save(&record) &&
         global_preferences->sync();
}

bool HomeAssistantMediaSource::PersistAtomically_(
    const now_playing_config::ConfigRecord &next) {
  const now_playing_config::ConfigRecord previous = this->record_;
  if (this->SaveAndSync_(next))
    return true;
  // ESPHome preferences stage writes before sync(). Restore the last committed
  // logical value so a later successful global sync cannot commit a rejected
  // configuration. If rollback itself fails, rebooting remains unsafe and the
  // current process keeps its prior configuration.
  if (!this->SaveAndSync_(previous))
    ESP_LOGE(TAG, "configuration rollback failed");
  return false;
}

bool HomeAssistantMediaSource::Configure(
    const std::string &entity_id, const std::string &home_assistant_url) {
  const uint32_t next_revision = this->config_revision_ + 1;
  if (next_revision == 0) {
    ESP_LOGW(TAG, "configuration revision exhausted");
    return false;
  }
  now_playing_config::ConfigRecord next{};
  if (!now_playing_config::MakeConfigRecord(
          entity_id.data(), entity_id.size(), home_assistant_url.data(),
          home_assistant_url.size(), next_revision, &next)) {
    ESP_LOGW(TAG, "configuration validation failed");
    return false;
  }
  if (this->configured_ &&
      next.entity_id_size == this->record_.entity_id_size &&
      next.home_assistant_url_size == this->record_.home_assistant_url_size &&
      std::memcmp(next.entity_id, this->record_.entity_id,
                  next.entity_id_size) == 0 &&
      std::memcmp(next.home_assistant_url, this->record_.home_assistant_url,
                  next.home_assistant_url_size) == 0)
    return false;
  if (!this->PersistAtomically_(next)) {
    ESP_LOGW(TAG, "configuration persistence failed");
    return false;
  }
  this->record_ = next;
  this->configured_ = true;
  this->config_revision_ = next.revision;
  this->session_.Reset(this->configured_, this->config_revision_, millis());
  this->defer("now_playing_reboot", []() { App.safe_reboot(); });
  return true;
}

bool HomeAssistantMediaSource::Clear() {
  if (!this->configured_)
    return false;
  const now_playing_config::ConfigRecord empty{};
  if (!this->PersistAtomically_(empty)) {
    ESP_LOGW(TAG, "configuration persistence failed");
    return false;
  }
  this->record_ = {};
  this->configured_ = false;
  ++this->config_revision_;
  if (this->config_revision_ == 0)
    this->config_revision_ = 1;
  this->session_.Reset(this->configured_, this->config_revision_, millis());
  this->defer("now_playing_reboot", []() { App.safe_reboot(); });
  return true;
}

} // namespace esphome::pixoo64::adapters

#endif  // USE_PIXOO64_NOW_PLAYING
