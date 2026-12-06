#include "app/Source.h"

#include "app/AppContext.h"
#include "app/Social.h"
#include "core/I18n.h"
#include "core/Utf.h"
#include "musicbrainz/MusicBrainz.h"
#include "spotify/Session.h"

#include <nlohmann/json.hpp>

#include <filesystem>
#include <fstream>
#include <optional>

namespace st::app::source {

bool isSpotifyId(const std::string& id) { return id.rfind("spotify:", 0) == 0; }

bool loggedIn() { return ctx().session && ctx().session->loggedIn(); }

spotify::Api* activeApi() { return loggedIn() ? &ctx().session->api() : nullptr; }

Catalog active() {
    return loggedIn() ? Catalog::Spotify : Catalog::MusicBrainz;
}

std::wstring catalogName() {
    return loggedIn() ? L"Spotify" : L"MusicBrainz";
}

std::wstring sourceLabel() {
    if (auto* s = ctx().session; s && s->loggedIn()) {
        std::wstring name = toWide(s->profile().name.empty() ? s->profile().username : s->profile().name);
        return name.empty() ? L"SPOTIFY" : L"SPOTIFY · " + toUpperTr(name);
    }
    // Upper-cased before the brand goes in: Turkish casing would turn "MusicBrainz" into "MUSİCBRAİNZ".
    return toUpperTr(tr(L"Açık katalog · MUSICBRAINZ"));
}

// Dev (SHADETUBE_SPOTIFY_DEMO, app/Social.h): search.json in that folder (a raw searchV2 answer, `data` or not) and
// search_users.json (a searchUsers answer) answer every search while logged out, so the Spotify kinds (playlists,
// podcasts, profiles) can be looked at without a session. Worker thread; nothing cached.
static std::optional<catalog::SearchResults> demoSearch() {
    const auto dir = socialDemoDir();
    if (dir.empty() || !std::filesystem::exists(dir / "search.json")) return std::nullopt;
    auto read = [](const std::filesystem::path& p) {
        std::ifstream f(p, std::ios::binary);
        nlohmann::json j = nlohmann::json::parse(f, nullptr, false);
        return j.is_object() && j.contains("data") ? j["data"] : j;
    };
    const nlohmann::json s = read(dir / "search.json");
    catalog::SearchResults r = spotify::Api::parseSearch(s.is_object() && s.contains("searchV2") ? s["searchV2"] : s);
    if (std::filesystem::exists(dir / "search_users.json"))
        r.profiles = spotify::Api::parseSearchBatch(spotify::SearchKind::Profiles, read(dir / "search_users.json")).results.profiles;
    return r;
}

catalog::SearchResults search(spotify::Api* api, const std::string& query, int limit, const CT& ct) {
    if (api) return api->search(query, limit, ct);
    if (auto demo = demoSearch()) return *demo;
    return mb::search(query, limit, ct);
}

catalog::SearchResults quickSearch(spotify::Api* api, const std::string& query, int limit, const CT& ct) {
    return search(api, query, limit, ct);
}

catalog::Album album(spotify::Api* api, const std::string& id, const CT& ct) {
    if (api && isSpotifyId(id)) return api->album(id, ct);
    return mb::album(id, ct);
}

catalog::ArtistPage artistPage(spotify::Api* api, const std::string& id, const CT& ct) {
    if (api && isSpotifyId(id)) return api->artistPage(id, ct);
    return mb::artistPage(id, ct);
}

std::wstring webLink(const std::string& kind, const std::string& id, const std::string& albumPlaylist) {
    if (isSpotifyId(id)) return L"https://open.spotify.com/" + toWide(kind) + L"/" + toWide(id.substr(id.rfind(':') + 1));
    if (id.empty() || id.find(':') != std::string::npos) return {};
    const char* mbKind = kind == "album" ? "release-group" : kind == "track" ? "recording" : kind.c_str();
    return L"https://musicbrainz.org/" + toWide(mbKind) + L"/" + toWide(id);
}

std::wstring copyLinkLabel(const std::string& id) {
    if (isSpotifyId(id)) return tr(L"Spotify bağlantısını kopyala");
    return tr(L"MusicBrainz bağlantısını kopyala");
}

std::vector<catalog::Album> artistReleases(spotify::Api* api, const std::string& artistId, catalog::ReleaseGroup group,
                                           const CT& ct) {
    if (api && isSpotifyId(artistId)) return api->artistReleases(artistId, group, 300, ct);
    return {};   // MusicBrainz' artistPage lists every release group already
}

} // namespace st::app::source
