// External-device casting is not part of the Spotify Desktop product.
#include "app/Casting.h"

#include "core/I18n.h"
#include "ui/Popups.h"

namespace st::app {

void initCast() {}

namespace cast {

Link link() { return Link::Off; }
bool active() { return false; }
std::wstring deviceName() { return {}; }
std::string deviceIcon() { return "cast"; }
std::wstring pillLabel() { return {}; }
std::wstring tooltip() { return tr(L"Cast is unavailable in the Spotify Desktop version"); }
void showPicker(ui::Window*, gfx::Point) {
    toast(tr(L"Cast is unavailable in the Spotify Desktop version"), true);
}
void scan() {}
void playHere() {}
void subscribe(Lifetime::Ref, std::function<void()>) {}
std::vector<PaletteCommand> paletteCommands() { return {}; }

} // namespace cast
} // namespace st::app
