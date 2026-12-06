#pragma once
// The catalog "source" seam. Authenticated users see Spotify metadata; while logged out, MusicBrainz is used only
// as an open metadata index. Every playable item must resolve to a Spotify track URI before playback.
#include "catalog/Models.h"

#include <YoutubeExplode/Common/Cancellation.hpp>

#include <string>

namespace st::spotify {
class Api;
}

namespace st::app::source {

using CT = YoutubeExplode::CancellationToken;

enum class Catalog { Spotify, MusicBrainz };

// UI-thread helpers.
bool loggedIn();               // a Spotify session is active
spotify::Api* activeApi();     // the logged-in Api, or nullptr; capture this before dispatching to a worker
Catalog active();              // Spotify while logged in, otherwise MusicBrainz metadata
std::wstring sourceLabel();    // titlebar tag: "SPOTIFY · <name>" or "AÇIK KATALOG · MUSICBRAINZ"
std::wstring catalogName();    // "Spotify" or "MusicBrainz"

// Worker-thread dispatchers. `api` is captured by the page; nullptr means use MusicBrainz metadata.
catalog::SearchResults search(spotify::Api* api, const std::string& query, int limit, const CT& ct = {});
// Search as you type (the command palette).
catalog::SearchResults quickSearch(spotify::Api* api, const std::string& query, int limit, const CT& ct = {});
catalog::Album album(spotify::Api* api, const std::string& id, const CT& ct = {});
catalog::ArtistPage artistPage(spotify::Api* api, const std::string& id, const CT& ct = {});
// The whole of one part of an artist's discography when artistPage gave only its first releases (its *Total > 0);
// empty for a source whose lists are already complete.
std::vector<catalog::Album> artistReleases(spotify::Api* api, const std::string& artistId, catalog::ReleaseGroup group,
                                           const CT& ct = {});

// True if this id belongs to Spotify (a "spotify:" URI) rather than an open catalog.
bool isSpotifyId(const std::string& id);
// The web link of an album / artist / playlist id ("" when it has none: local lists) and its "copy" menu label.
std::wstring webLink(const std::string& kind, const std::string& id, const std::string& albumPlaylist = {});
std::wstring copyLinkLabel(const std::string& id);

} // namespace st::app::source
