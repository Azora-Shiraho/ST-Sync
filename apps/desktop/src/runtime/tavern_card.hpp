#pragma once

#include <QString>

namespace stsync::desktop {

// Matches the card metadata specifications accepted by the pinned Tavern host.
bool is_supported_tavern_character_card_png(const QString& path);

}  // namespace stsync::desktop
