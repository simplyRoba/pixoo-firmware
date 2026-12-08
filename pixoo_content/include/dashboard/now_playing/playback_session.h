#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>

#include "metadata_policy.h"
#include "now_playing_source.h"

namespace pixoo::now_playing {

// The first seven fields also index the initial sweep's received-field mask.
enum class PlaybackField : uint8_t {
  kContentId, kTitle, kArtist, kDuration, kPosition, kPositionUpdatedAt,
  kEntityPicture, kBegin, kRoot, kEnd,
};

// All calls, including playback and artwork results, run on the producer task.
// A snapshot sink must synchronize publication with readers on other tasks.
class PlaybackSession {
 public:
  class Ports {
   public:
    virtual uint32_t NowMs() const = 0;
    virtual std::optional<int64_t> UtcSeconds() const = 0;
    virtual void PublishSnapshot(const NowPlayingSnapshot &snapshot) = 0;
    // Resolves and selects the desired artwork, or clears it and returns nullopt.
    virtual std::optional<uint64_t> SelectArtwork(std::string_view reference) = 0;
    virtual void ClearArtwork() = 0;
    virtual void ResetArtworkRetry() = 0;
    // The ordered field list is borrowed only for this call.
    virtual void RequestFields(const PlaybackField *fields, size_t count) = 0;

   protected:
    ~Ports() = default;
  };

  explicit PlaybackSession(Ports &ports) : ports_(ports) {}
  PlaybackSession(const PlaybackSession &) = delete;
  PlaybackSession &operator=(const PlaybackSession &) = delete;

  void Start(bool configured, uint32_t revision, bool connected, uint32_t now_ms);
  void Reset(bool configured, uint32_t revision, uint32_t now_ms);
  void OnTransportRestart();
  void OnField(PlaybackField field, std::string_view value);
  void Poll(bool connected, uint32_t now_ms);
  // Called after the adapter services artwork for this poll.
  void FinishPoll();
  const NowPlayingSnapshot &CurrentSnapshot() const { return snapshot_; }

  class ArtworkCompletion {
   public:
    bool changed() const { return changed_; }

   private:
    friend class PlaybackSession;
    ArtworkCompletion(const NowPlayingMetadataPolicy &policy, uint64_t identity,
                      uint32_t revision, bool succeeded, uint32_t now_ms);
    NowPlayingMetadataPolicy policy_;
    NowPlayingData data_{};
    bool changed_;
  };

  // Prepare outside the adapter's artwork lock. Publish only under its current
  // eligibility/generation gate, then commit the policy outside the lock. No
  // session events may intervene between these steps.
  ArtworkCompletion PrepareArtworkCompletion(uint64_t identity, uint32_t revision,
                                             bool succeeded, uint32_t now_ms) const;
  void PublishArtworkCompletion(const ArtworkCompletion &completion, bool refresh_settled);
  void CommitArtworkCompletion(const ArtworkCompletion &completion);
  void BeginArtworkRetry(uint64_t identity, uint32_t revision, uint32_t now_ms);

 private:
  void SetTransportConnected_(bool connected, uint32_t now_ms);
  void BeginInitialSnapshot_();
  void ResetInitialSnapshot_();
  void CompleteInitialSnapshot_();
  void MarkInitialField_(PlaybackField field);
  void OnSubscriptionRoot_(std::string_view value);
  void OnRootState_(PlaybackState state, uint32_t now_ms);
  void OnContentId_(std::string_view value);
  void OnTitle_(std::string_view value);
  void OnArtist_(std::string_view value);
  void OnDuration_(std::string_view value);
  void OnPosition_(std::string_view value);
  void OnPositionUpdatedAt_(std::string_view value);
  void OnEntityPicture_(std::string_view value);
  void StagePosition_(double seconds, uint32_t receipt_ms);
  void ClearPositionTracking_();
  bool ObserveContentId_(const char *value, size_t size);
  void RequestMissingTrackFields_(const NowPlayingData &data);
  void Publish_(const NowPlayingData &data);
  bool Settled_(const NowPlayingMetadataPolicy &policy) const;
  void UpdateSettled_();
  void MarkUnsettled_();

  Ports &ports_;
  NowPlayingMetadataPolicy policy_{};
  NowPlayingSnapshot snapshot_{};
  double last_position_seconds_{0.0};
  int64_t position_timestamp_ms_utc_{0};
  char last_content_id_[NowPlayingMetadataPolicy::kMaxContentIdBytes + 1]{};
  uint32_t last_position_received_ms_{0};
  uint32_t initial_root_received_ms_{0};
  uint32_t initial_last_update_ms_{0};
  uint32_t connected_since_ms_{0};
  uint16_t last_content_id_size_{0};
  PlaybackState initial_root_state_{PlaybackState::kUnknown};
  uint8_t initial_fields_seen_{0};
  bool setup_complete_{false};
  bool configured_{false};
  bool transport_connected_{false};
  bool connected_grace_active_{false};
  bool initial_snapshot_started_{false};
  bool initial_snapshot_complete_{false};
  bool initial_root_seen_{false};
  bool has_last_position_{false};
  bool has_position_timestamp_{false};
  bool content_id_observed_{false};
  bool has_explicit_content_id_{false};
  bool raw_position_pending_content_id_{false};
  bool position_context_allowed_{false};
};

}  // namespace pixoo::now_playing
