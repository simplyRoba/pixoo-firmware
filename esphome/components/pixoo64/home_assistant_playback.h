#pragma once

#include <initializer_list>
#include <string_view>

#include "playback_session.h"

namespace esphome::pixoo64::adapters {

inline bool IsHomeAssistantClient(std::string_view name) {
  return name == "Home Assistant" || name.compare(0, 15, "Home Assistant ") == 0;
}

inline void OnPlaybackClientConnected(pixoo::now_playing::PlaybackSession &session,
                                      std::string_view name) {
  if (IsHomeAssistantClient(name))
    session.OnTransportRestart();
}

template<typename Api>
auto FindHomeAssistantClient(Api *api) -> decltype(&**api->active_clients().begin()) {
  if (api != nullptr) {
    for (const auto &client : api->active_clients()) {
      if (client->is_authenticated() && !client->is_marked_for_removal() &&
          IsHomeAssistantClient(client->get_name()))
        return &*client;
    }
  }
  return nullptr;
}

inline const char *PlaybackAttribute(pixoo::now_playing::PlaybackField field) {
  using Field = pixoo::now_playing::PlaybackField;
  switch (field) {
    case Field::kBegin: return "friendly_name";
    case Field::kRoot: return nullptr;
    case Field::kContentId: return "media_content_id";
    case Field::kTitle: return "media_title";
    case Field::kArtist: return "media_artist";
    case Field::kDuration: return "media_duration";
    case Field::kPosition: return "media_position";
    case Field::kPositionUpdatedAt: return "media_position_updated_at";
    case Field::kEntityPicture: return "entity_picture";
    case Field::kEnd: return "supported_features";
  }
  return nullptr;
}

template<typename Value, typename Api>
void RegisterPlaybackSubscriptions(Api &api, const char *entity,
                                   pixoo::now_playing::PlaybackSession &session) {
  using Field = pixoo::now_playing::PlaybackField;
  // HA replays values in registration order. One-shot markers bracket the
  // ongoing state and attribute subscriptions without adding live traffic.
  for (const Field field : {Field::kBegin, Field::kRoot, Field::kContentId, Field::kTitle,
                            Field::kArtist, Field::kDuration, Field::kPosition,
                            Field::kPositionUpdatedAt, Field::kEntityPicture, Field::kEnd}) {
    const auto callback = [&session, field](Value value) {
      const auto bytes = value.empty() ? std::string_view{} :
          std::string_view(value.c_str(), value.size());
      session.OnField(field, bytes);
    };
    if (field == Field::kBegin || field == Field::kEnd)
      api.get_home_assistant_state(entity, PlaybackAttribute(field), callback);
    else
      api.subscribe_home_assistant_state(entity, PlaybackAttribute(field), callback);
  }
}

template<typename Request, typename Value, typename Api, typename OnSendFailure>
void RequestPlaybackFields(Api *api, const char *entity,
                           const pixoo::now_playing::PlaybackField *fields, size_t count,
                           OnSendFailure on_send_failure) {
  if (auto *client = FindHomeAssistantClient(api)) {
    Request request;
    request.entity_id = Value(entity);
    request.once = true;
    for (size_t i = 0; i < count; ++i) {
      const char *attribute = PlaybackAttribute(fields[i]);
      request.attribute = Value(attribute);
      if (!client->send_message(request))
        on_send_failure(attribute);
    }
  }
}

}  // namespace esphome::pixoo64::adapters
