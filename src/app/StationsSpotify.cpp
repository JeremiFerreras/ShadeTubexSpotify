// Station browsing, station generation and live-stream playback are excluded from Spotify Desktop.
#include "app/Shell.h"
#include "app/Stations.h"

namespace st::app {

void drawStationArt(gfx::Canvas&, const std::vector<catalog::Image>&, const gfx::Rect&, float, Priority) {}
void showStationMenu(const catalog::Track&, gfx::Point) {}
const std::vector<HeardTitle>& heardTitles() {
    static const std::vector<HeardTitle> empty;
    return empty;
}
float drawLiveBadge(gfx::Canvas&, gfx::Point, bool) { return 0.f; }

namespace stations {

const std::vector<Station>& all() {
    static const std::vector<Station> empty;
    return empty;
}
const Station* find(const std::string&) { return nullptr; }
std::string save(Station) { return {}; }
void remove(const std::string&) {}
void subscribe(Lifetime::Ref, std::function<void()>) {}
bool isStationContext(const std::string&) { return false; }
void start(const std::string&) {}
void queueLow(bool) {}
void openBuilder(const std::string&, std::optional<Seed>) {}
void confirmRemove(const std::string&) {}
bool canSeed(const catalog::Track&) { return false; }
Seed seedOf(const catalog::Track&) { return {}; }
std::vector<PaletteCommand> paletteCommands() { return {}; }
void buildSection(ui::Column*) {}

} // namespace stations
} // namespace st::app
