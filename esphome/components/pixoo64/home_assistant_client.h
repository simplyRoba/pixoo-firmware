#pragma once

#include <string_view>

namespace esphome::pixoo64::adapters {

inline bool IsHomeAssistantClient(std::string_view name) {
  return name == "Home Assistant" || name.compare(0, 15, "Home Assistant ") == 0;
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

}  // namespace esphome::pixoo64::adapters
