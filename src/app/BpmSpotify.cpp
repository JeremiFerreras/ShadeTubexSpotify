// Spotify Desktop Windows build: tempo/key analysis based on decoded local or fetched audio is not available.
// The remote Spotify output intentionally does not expose Spotify audio samples to this feature.
#include "app/Bpm.h"

namespace st::app::bpm {

namespace {
const std::shared_ptr<const Store>& emptyStore() {
    static const auto store = std::make_shared<const Store>();
    return store;
}
} // namespace

void init() {}

float of(const catalog::Track&) { return 0.f; }
float of(const catalog::Track&, const std::wstring&) { return 0.f; }

Music music(const catalog::Track&) { return {}; }
Music music(const catalog::Track&, const std::wstring&) { return {}; }

bool camelot() { return true; }
std::wstring keyText(int) { return {}; }

std::shared_ptr<const Store> snapshot() { return emptyStore(); }
uint64_t revision() { return 0; }
bool loaded() { return true; }

void subscribe(Lifetime::Ref, std::function<void()>) {}
void notifyChanged() {}

void noteTag(const std::vector<std::string>&, const std::wstring&, int, uint64_t) {}
void noteKey(const std::vector<std::string>&, int) {}
void noteRewrite(const std::vector<std::string>&, uint64_t) {}

Status status() { return {}; }
void buildSettingsRows(ui::Column*, std::function<void()>) {}

std::vector<bool> onThisPc(const std::vector<catalog::Track>& tracks) {
    return std::vector<bool>(tracks.size(), false);
}

bool fetchable(const catalog::Track&) { return false; }
void analyseNow(const std::vector<catalog::Track>&, bool) {}
void cancelNow() {}
NowProgress nowProgress() { return {}; }

} // namespace st::app::bpm
