// Spotify Desktop intentionally has no local audio downloads or background download sync.
#include "app/DownloadSync.h"

#include "core/I18n.h"
#include "ui/Popups.h"

namespace st::app::sync {

Target likedTarget() { return {}; }
bool isSynced(const std::string&) { return false; }
void enable(const Target&) {}
void confirmDisable(const std::string&) {}
void syncNow(const std::string&) {}
void retryFailed(const std::string&) {}
Status status(const std::string&) { return {}; }
std::wstring waitReason() { return {}; }
int64_t syncedBytes() { return 0; }
const std::vector<Rule>& rules() {
    static const std::vector<Rule> empty;
    return empty;
}
void subscribe(Lifetime::Ref, std::function<void()>) {}
ui::MenuItem menuItem(const Target&) {
    ui::MenuItem item;
    item.label = tr(L"Offline sync is unavailable in the Spotify Desktop version");
    item.icon = "download";
    item.enabled = false;
    item.tooltip = item.label;
    return item;
}
bool isWanted(const std::string&) { return false; }
bool isExcludedAnywhere(const std::string&) { return false; }
void excludeTracks(const std::vector<catalog::Track>&) {}
void includeTracks(const std::vector<std::string>&) {}
void deleteDownloads(const std::vector<catalog::Track>&) {}
std::vector<ui::MenuItem> trackMenuItems(const std::vector<catalog::Track>&) { return {}; }

SyncButton::SyncButton() : ui::Button(ui::ButtonKind::IconOutline, L"", "download") {
    setVisible(false);
    setEnabled(false);
}
void SyncButton::setTarget(Target) {}
void SyncButton::paint(gfx::Canvas&) {}
std::wstring SyncButton::tooltip() const { return {}; }
void SyncButton::refresh() {}
void buildSyncSection(ui::Column*) {}

} // namespace st::app::sync
