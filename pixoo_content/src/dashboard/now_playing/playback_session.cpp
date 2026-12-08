#include "playback_session.h"

#include <cmath>
#include <cstdlib>
#include <cstring>

namespace pixoo::now_playing {
namespace {
constexpr uint32_t kInitialConnectedGraceMs = 5000;
constexpr uint32_t kInitialSnapshotQuietMs = NowPlayingMetadataPolicy::kQuietWindowMs;
constexpr uint32_t kInitialSnapshotMaxDelayMs = 5000;
constexpr int64_t kTimestampOldLimitSeconds = 7 * 24 * 60 * 60;

constexpr uint8_t FieldBit(PlaybackField field) {
  return 1u << static_cast<uint8_t>(field);
}

bool ParseFiniteDecimal(std::string_view value, double *output) {
  if (output == nullptr || value.empty() || value.size() >= 64)
    return false;
  size_t offset = 0;
  bool has_digit = false;
  while (offset < value.size() && value[offset] >= '0' &&
         value[offset] <= '9') {
    has_digit = true;
    ++offset;
  }
  if (offset < value.size() && value[offset] == '.') {
    ++offset;
    while (offset < value.size() && value[offset] >= '0' &&
           value[offset] <= '9') {
      has_digit = true;
      ++offset;
    }
  }
  if (!has_digit)
    return false;
  if (offset < value.size() && (value[offset] == 'e' || value[offset] == 'E')) {
    ++offset;
    if (offset < value.size() && (value[offset] == '+' || value[offset] == '-'))
      ++offset;
    const size_t exponent_start = offset;
    while (offset < value.size() && value[offset] >= '0' &&
           value[offset] <= '9')
      ++offset;
    if (offset == exponent_start)
      return false;
  }
  if (offset != value.size())
    return false;
  char buffer[64];
  std::memcpy(buffer, value.data(), value.size());
  buffer[value.size()] = '\0';
  char *end = nullptr;
  const double parsed = std::strtod(buffer, &end);
  if (end != buffer + value.size() || !std::isfinite(parsed) || parsed < 0.0)
    return false;
  *output = parsed;
  return true;
}

bool IsLeapYear(int year) {
  return (year % 4 == 0 && year % 100 != 0) || year % 400 == 0;
}

bool ParseDigits(const char *value, size_t offset, size_t count, int *result) {
  int parsed = 0;
  for (size_t i = 0; i < count; ++i) {
    const char c = value[offset + i];
    if (c < '0' || c > '9')
      return false;
    parsed = parsed * 10 + c - '0';
  }
  *result = parsed;
  return true;
}

int64_t DaysFromCivil(int year, unsigned month, unsigned day) {
  year -= month <= 2;
  const int era = (year >= 0 ? year : year - 399) / 400;
  const unsigned yoe = static_cast<unsigned>(year - era * 400);
  const unsigned doy = (153 * (month + (month > 2 ? -3 : 9)) + 2) / 5 + day - 1;
  const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  return era * 146097 + static_cast<int>(doe) - 719468;
}

bool ParseHaUtcTimestampMs(std::string_view value, int64_t *epoch_ms) {
  if (epoch_ms == nullptr || value.size() < 20 || value.size() >= 64)
    return false;
  const char *buffer = value.data();
  int year, month, day, hour, minute, second;
  if (!ParseDigits(buffer, 0, 4, &year) || buffer[4] != '-' ||
      !ParseDigits(buffer, 5, 2, &month) || buffer[7] != '-' ||
      !ParseDigits(buffer, 8, 2, &day) || (buffer[10] != 'T' && buffer[10] != ' ') ||
      !ParseDigits(buffer, 11, 2, &hour) || buffer[13] != ':' ||
      !ParseDigits(buffer, 14, 2, &minute) || buffer[16] != ':' ||
      !ParseDigits(buffer, 17, 2, &second))
    return false;
  static constexpr unsigned kDays[] = {31, 28, 31, 30, 31, 30,
                                       31, 31, 30, 31, 30, 31};
  if (year < 1970 || month < 1 || month > 12 || day < 1 ||
      day > static_cast<int>(kDays[month - 1] +
                             (month == 2 && IsLeapYear(year))) ||
      hour > 23 || minute > 59 || second > 59)
    return false;
  size_t offset = 19;
  int milliseconds = 0;
  if (offset < value.size() && buffer[offset] == '.') {
    const size_t first_fraction = ++offset;
    size_t fraction_digits = 0;
    while (offset < value.size() && buffer[offset] >= '0' &&
           buffer[offset] <= '9') {
      if (fraction_digits < 3)
        milliseconds = milliseconds * 10 + buffer[offset] - '0';
      ++fraction_digits;
      ++offset;
    }
    if (offset == first_fraction)
      return false;
    while (fraction_digits < 3) {
      milliseconds *= 10;
      ++fraction_digits;
    }
  }
  if (offset >= value.size())
    return false;
  if (buffer[offset] == 'Z') {
    if (++offset != value.size())
      return false;
  } else if (buffer[offset] == '+' || buffer[offset] == '-') {
    if (offset + 6 != value.size() || buffer[offset + 1] != '0' ||
        buffer[offset + 2] != '0' || buffer[offset + 3] != ':' ||
        buffer[offset + 4] != '0' || buffer[offset + 5] != '0')
      return false;
  } else {
    return false;
  }
  *epoch_ms = (DaysFromCivil(year, static_cast<unsigned>(month),
                             static_cast<unsigned>(day)) *
                   86400 +
               hour * 3600 + minute * 60 + second) *
                  1000 +
              milliseconds;
  return true;
}
}  // namespace

void PlaybackSession::Start(bool configured, uint32_t revision, bool connected, uint32_t now_ms) {
  transport_connected_ = connected;
  setup_complete_ = true;
  Reset(configured, revision, now_ms);
}

void PlaybackSession::Reset(bool configured, uint32_t revision, uint32_t now_ms) {
  configured_ = configured;
  MarkUnsettled_();
  ResetInitialSnapshot_();
  ports_.ClearArtwork();
  ClearPositionTracking_();
  content_id_observed_ = false;
  has_explicit_content_id_ = false;
  last_content_id_size_ = 0;
  last_content_id_[0] = '\0';
  position_context_allowed_ = configured_ && transport_connected_;
  connected_grace_active_ = configured_ && transport_connected_;
  connected_since_ms_ = now_ms;
  NowPlayingData data;
  policy_.Reset(configured_, revision, transport_connected_, now_ms, &data);
  Publish_(data);
  UpdateSettled_();
}

void PlaybackSession::ResetInitialSnapshot_() {
  initial_snapshot_started_ = false;
  initial_snapshot_complete_ = false;
  initial_root_seen_ = false;
  initial_root_state_ = PlaybackState::kUnknown;
  initial_fields_seen_ = 0;
  initial_root_received_ms_ = 0;
  initial_last_update_ms_ = 0;
}

void PlaybackSession::BeginInitialSnapshot_() {
  if (!configured_)
    return;
  const uint32_t now_ms = ports_.NowMs();
  SetTransportConnected_(true, now_ms);
  if (initial_snapshot_started_ || initial_snapshot_complete_)
    return;
  initial_snapshot_started_ = true;
  initial_last_update_ms_ = now_ms;
}

void PlaybackSession::MarkInitialField_(PlaybackField field) {
  BeginInitialSnapshot_();
  if (initial_snapshot_started_ && !initial_snapshot_complete_) {
    initial_fields_seen_ |= FieldBit(field);
    initial_last_update_ms_ = ports_.NowMs();
  }
}

void PlaybackSession::CompleteInitialSnapshot_() {
  // The replay marker settles metadata, not artwork. Only a picture callback
  // can distinguish a supplied empty value from an omitted attribute.
  if (!configured_ || !initial_snapshot_started_ || !initial_root_seen_)
    return;
  OnRootState_(initial_root_state_, ports_.NowMs());
  if (!(initial_fields_seen_ & FieldBit(PlaybackField::kContentId)))
    OnContentId_({});
  if (!(initial_fields_seen_ & FieldBit(PlaybackField::kTitle)))
    OnTitle_({});
  if (!(initial_fields_seen_ & FieldBit(PlaybackField::kArtist)))
    OnArtist_({});
  if (!(initial_fields_seen_ & FieldBit(PlaybackField::kDuration)))
    OnDuration_({});
  if (!(initial_fields_seen_ & FieldBit(PlaybackField::kPosition)))
    OnPosition_({});
  if (!(initial_fields_seen_ & FieldBit(PlaybackField::kPositionUpdatedAt)))
    OnPositionUpdatedAt_({});
  if (!(initial_fields_seen_ & FieldBit(PlaybackField::kEntityPicture)))
    ports_.ClearArtwork();
  NowPlayingData data;
  if (policy_.ForcePublish(ports_.NowMs(), &data)) {
    raw_position_pending_content_id_ = false;
    Publish_(data);
  }
  initial_snapshot_complete_ = true;
  initial_snapshot_started_ = false;
  UpdateSettled_();
}

void PlaybackSession::OnTransportRestart() {
  SetTransportConnected_(false, ports_.NowMs());
}

void PlaybackSession::SetTransportConnected_(bool connected, uint32_t now_ms) {
  if (connected == transport_connected_)
    return;
  MarkUnsettled_();
  transport_connected_ = connected;
  NowPlayingData data;
  if (policy_.SetTransportConnected(connected, now_ms, &data))
    Publish_(data);
  if (connected) {
    position_context_allowed_ = configured_;
    ports_.ResetArtworkRetry();
  } else {
    position_context_allowed_ = false;
    ClearPositionTracking_();
    ResetInitialSnapshot_();
  }
  connected_grace_active_ = configured_ && connected;
  connected_since_ms_ = now_ms;
  UpdateSettled_();
}

void PlaybackSession::Poll(bool connected, uint32_t now_ms) {
  SetTransportConnected_(connected, now_ms);
  if (initial_snapshot_started_ && initial_root_seen_ &&
      (now_ms - initial_last_update_ms_ >= kInitialSnapshotQuietMs ||
       now_ms - initial_root_received_ms_ >= kInitialSnapshotMaxDelayMs))
    CompleteInitialSnapshot_();
  if (connected_grace_active_ && now_ms - connected_since_ms_ >= kInitialConnectedGraceMs) {
    connected_grace_active_ = false;
    NowPlayingData data;
    if (policy_.MarkNoEntityData(now_ms, &data))
      Publish_(data);
  }
  NowPlayingData data;
  if (policy_.PublishIfDue(now_ms, &data)) {
    raw_position_pending_content_id_ = false;
    const bool live_track_change = initial_snapshot_complete_ &&
        data.media_generation != snapshot_.data.media_generation &&
        IsActivePlaybackState(data.playback_state);
    Publish_(data);
    if (live_track_change)
      RequestMissingTrackFields_(data);
  }
}

void PlaybackSession::FinishPoll() {
  UpdateSettled_();
}

void PlaybackSession::RequestMissingTrackFields_(const NowPlayingData &data) {
  // HA sends only changed attributes after the initial sweep. A one-shot
  // read uses the existing callbacks without registering another subscription.
  PlaybackField fields[4];
  size_t count = 0;
  if (!data.artwork_known) fields[count++] = PlaybackField::kEntityPicture;
  if (!data.has_duration) fields[count++] = PlaybackField::kDuration;
  if (!data.has_position && (!data.has_duration || data.duration_ms != 0)) {
    fields[count++] = PlaybackField::kPosition;
    fields[count++] = PlaybackField::kPositionUpdatedAt;
  }
  if (count != 0)
    ports_.RequestFields(fields, count);
}

void PlaybackSession::Publish_(const NowPlayingData &data) {
  snapshot_.data = data;
  ports_.PublishSnapshot(snapshot_);
}

bool PlaybackSession::Settled_(const NowPlayingMetadataPolicy &policy) const {
  return !configured_ || (transport_connected_ && initial_snapshot_complete_ &&
                          !policy.HasPendingPublication());
}

void PlaybackSession::UpdateSettled_() {
  const bool settled = setup_complete_ && Settled_(policy_);
  if (settled != snapshot_.settled) {
    snapshot_.settled = settled;
    ports_.PublishSnapshot(snapshot_);
  }
}

void PlaybackSession::MarkUnsettled_() {
  if (snapshot_.settled) {
    snapshot_.settled = false;
    ports_.PublishSnapshot(snapshot_);
  }
}

PlaybackSession::ArtworkCompletion::ArtworkCompletion(const NowPlayingMetadataPolicy &policy,
    uint64_t identity, uint32_t revision, bool succeeded, uint32_t now_ms)
    : policy_(policy), changed_(policy_.CompleteArtwork(identity, revision, succeeded, now_ms, &data_)) {}

PlaybackSession::ArtworkCompletion PlaybackSession::PrepareArtworkCompletion(
    uint64_t identity, uint32_t revision, bool succeeded, uint32_t now_ms) const {
  return ArtworkCompletion(policy_, identity, revision, succeeded, now_ms);
}

void PlaybackSession::PublishArtworkCompletion(const ArtworkCompletion &completion, bool refresh_settled) {
  if (refresh_settled)
    snapshot_.settled = Settled_(completion.policy_);
  Publish_(completion.data_);
}

void PlaybackSession::CommitArtworkCompletion(const ArtworkCompletion &completion) {
  policy_ = completion.policy_;
}

void PlaybackSession::BeginArtworkRetry(uint64_t identity, uint32_t revision, uint32_t now_ms) {
  NowPlayingData data;
  if (policy_.BeginArtworkRetry(identity, revision, now_ms, &data))
    Publish_(data);
}

void PlaybackSession::OnField(PlaybackField field, std::string_view value) {
  if (field <= PlaybackField::kEntityPicture)
    MarkInitialField_(field);
  switch (field) {
    case PlaybackField::kBegin: BeginInitialSnapshot_(); break;
    case PlaybackField::kEnd: CompleteInitialSnapshot_(); break;
    case PlaybackField::kRoot: OnSubscriptionRoot_(value); break;
    case PlaybackField::kContentId: OnContentId_(value); break;
    case PlaybackField::kTitle: OnTitle_(value); break;
    case PlaybackField::kArtist: OnArtist_(value); break;
    case PlaybackField::kDuration: OnDuration_(value); break;
    case PlaybackField::kPosition: OnPosition_(value); break;
    case PlaybackField::kPositionUpdatedAt: OnPositionUpdatedAt_(value); break;
    case PlaybackField::kEntityPicture: OnEntityPicture_(value); break;
  }
}

void PlaybackSession::OnSubscriptionRoot_(std::string_view value) {
  BeginInitialSnapshot_();
  if (initial_snapshot_started_) {
    const uint32_t now_ms = ports_.NowMs();
    initial_root_state_ = ParsePlaybackState(value.data(), value.size());
    if (!initial_root_seen_)
      initial_root_received_ms_ = now_ms;
    initial_root_seen_ = true;
    initial_last_update_ms_ = now_ms;
    return;
  }
  OnRootState_(ParsePlaybackState(value.data(), value.size()), ports_.NowMs());
}

void PlaybackSession::OnRootState_(PlaybackState state, uint32_t now_ms) {
  MarkUnsettled_();
  NowPlayingData data;
  if (policy_.OnPlaybackState(state, now_ms, &data))
    Publish_(data);
  if (IsActivePlaybackState(state)) {
    position_context_allowed_ = configured_ && transport_connected_;
  } else {
    position_context_allowed_ = false;
    ClearPositionTracking_();
  }
  if (IsInactivePlaybackState(state))
    ports_.ClearArtwork();
  connected_grace_active_ = false;
}

void PlaybackSession::OnContentId_(std::string_view value) {
  MarkUnsettled_();
  if (value.size() > NowPlayingMetadataPolicy::kMaxContentIdBytes)
    return;
  const uint32_t now_ms = ports_.NowMs();
  if (position_context_allowed_ && ObserveContentId_(value.data(), value.size())) {
    const bool restage_raw = raw_position_pending_content_id_ && has_last_position_;
    const double raw_seconds = last_position_seconds_;
    const uint32_t raw_receipt_ms = last_position_received_ms_;
    ClearPositionTracking_();
    if (restage_raw) {
      last_position_seconds_ = raw_seconds;
      last_position_received_ms_ = raw_receipt_ms;
      has_last_position_ = true;
      StagePosition_(raw_seconds, raw_receipt_ms);
    }
  }
  raw_position_pending_content_id_ = false;
  policy_.OnContentId(value.data(), value.size(), now_ms);
}

void PlaybackSession::OnTitle_(std::string_view value) {
  MarkUnsettled_();
  policy_.OnTitle(value.data(), value.size(), ports_.NowMs());
}

void PlaybackSession::OnArtist_(std::string_view value) {
  MarkUnsettled_();
  policy_.OnArtist(value.data(), value.size(), ports_.NowMs());
}

void PlaybackSession::OnDuration_(std::string_view value) {
  MarkUnsettled_();
  if (value.empty()) {
    policy_.OnDuration(false, 0.0, ports_.NowMs());
    return;
  }
  double seconds = 0.0;
  if (ParseFiniteDecimal(value, &seconds))
    policy_.OnDuration(true, seconds, ports_.NowMs());
}

void PlaybackSession::ClearPositionTracking_() {
  last_position_seconds_ = 0.0;
  last_position_received_ms_ = 0;
  position_timestamp_ms_utc_ = 0;
  has_last_position_ = false;
  has_position_timestamp_ = false;
  raw_position_pending_content_id_ = false;
}

bool PlaybackSession::ObserveContentId_(const char *value, size_t size) {
  const bool has_explicit = size != 0;
  const bool changed = content_id_observed_ &&
      (has_explicit != has_explicit_content_id_ ||
       (has_explicit && (size != last_content_id_size_ ||
                         std::memcmp(value, last_content_id_, size) != 0)));
  content_id_observed_ = true;
  has_explicit_content_id_ = has_explicit;
  last_content_id_size_ = static_cast<uint16_t>(size);
  if (has_explicit)
    std::memcpy(last_content_id_, value, size);
  last_content_id_[size] = '\0';
  return changed;
}

void PlaybackSession::StagePosition_(double seconds, uint32_t receipt_ms) {
  uint32_t sample_age_ms = 0;
  if (has_position_timestamp_) {
    const auto now = ports_.UtcSeconds();
    if (now) {
      const int64_t elapsed_ms = *now * 1000 - position_timestamp_ms_utc_;
      if (elapsed_ms > 0 && elapsed_ms <= kTimestampOldLimitSeconds * 1000)
        sample_age_ms = static_cast<uint32_t>(elapsed_ms);
    }
  }
  policy_.OnPosition(true, seconds, receipt_ms, sample_age_ms);
}

void PlaybackSession::OnPosition_(std::string_view value) {
  MarkUnsettled_();
  const uint32_t receipt_ms = ports_.NowMs();
  if (!position_context_allowed_)
    return;
  if (value.empty()) {
    ClearPositionTracking_();
    policy_.OnPosition(false, 0.0, receipt_ms);
    return;
  }
  double seconds = 0.0;
  if (!ParseFiniteDecimal(value, &seconds))
    return;
  last_position_seconds_ = seconds;
  last_position_received_ms_ = receipt_ms;
  has_last_position_ = true;
  raw_position_pending_content_id_ = true;
  StagePosition_(seconds, receipt_ms);
}

void PlaybackSession::OnPositionUpdatedAt_(std::string_view value) {
  MarkUnsettled_();
  if (!position_context_allowed_) {
    ClearPositionTracking_();
    return;
  }
  int64_t timestamp_ms = 0;
  has_position_timestamp_ = ParseHaUtcTimestampMs(value, &timestamp_ms);
  position_timestamp_ms_utc_ = has_position_timestamp_ ? timestamp_ms : 0;
  if (has_last_position_)
    StagePosition_(last_position_seconds_, ports_.NowMs());
}

void PlaybackSession::OnEntityPicture_(std::string_view value) {
  MarkUnsettled_();
  const uint32_t now_ms = ports_.NowMs();
  const auto identity = ports_.SelectArtwork(value);
  policy_.OnArtworkIdentity(identity.has_value(), identity.value_or(0), now_ms);
}

}  // namespace pixoo::now_playing
