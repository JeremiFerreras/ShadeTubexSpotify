// Spotify Shows discovery/import is not enabled in Spotify Desktop; retain only the metadata registration hook.
#include "app/PodcastsSpotify.h"

namespace st::app::spotifyshows {

void remember(const catalog::PodcastShow&) {}

} // namespace st::app::spotifyshows
