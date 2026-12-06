// The Spotify Desktop product does not browse or play Internet Radio stations.
#include "app/InternetRadio.h"

namespace st::app::radio {

bool saysFlac(const Station&) { return false; }
bool playable(const Station&) { return false; }
std::vector<Station> filterPlayable(std::vector<Station>) { return {}; }
std::string codecBadge(const Station&) { return {}; }
std::string streamUrl(const Station&) { return {}; }
std::string mimeType(const Station&) { return {}; }

std::vector<Station> parseStations(std::string_view) { return {}; }
std::vector<Tag> parseTags(std::string_view) { return {}; }
std::vector<Country> parseCountries(std::string_view) { return {}; }
std::vector<std::string> parseServers(std::string_view) { return {}; }
nlohmann::json toJson(const Station&) { return nlohmann::json::object(); }
Station stationFromJson(const nlohmann::json&) { return {}; }

bool isStationId(std::string_view id) { return id.size() > kIdPrefix.size() && id.starts_with(kIdPrefix); }
std::string uuidOf(std::string_view id) { return isStationId(id) ? std::string(id.substr(kIdPrefix.size())) : std::string(); }
catalog::Track toTrack(const Station&) { return {}; }
std::vector<catalog::Track> toTracks(const std::vector<Station>&) { return {}; }
std::wstring subtitle(const Station&) { return {}; }
std::wstring countryName(const std::string&, const std::string&) { return {}; }
std::wstring genreLabel(std::string_view) { return {}; }
bool isGenre(std::string_view) { return false; }
const std::vector<std::string>& featuredGenres() {
    static const std::vector<std::string> empty;
    return empty;
}
std::string searchPath(const Query&) { return {}; }

Store& store() {
    static Store empty;
    return empty;
}
void Store::load(const std::filesystem::path& file) { file_ = file; }
bool Store::save() { return false; }
void Store::saveIfDirty() {}
bool Store::isFavorite(const std::string&) const { return false; }
void Store::setFavorite(const Station&, bool) {}
void Store::recordPlayed(const Station&) {}
void Store::removeRecent(const std::string&) {}
void Store::rememberQueue(const std::vector<Station>&, size_t) {}
void Store::remember(const std::vector<Station>&) {}
const Station* Store::find(const std::string&) const { return nullptr; }
void Store::refresh(const std::vector<Station>&) {}
void Store::setCountry(std::string) {}
void Store::subscribe(std::weak_ptr<const void>, std::function<void()>) {}

} // namespace st::app::radio
