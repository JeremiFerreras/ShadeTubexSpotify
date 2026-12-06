// Spotify Desktop delegates audio to the Spotify client and does not expose a safe preview stream.
#include "app/Preview.h"

namespace st::app::preview {

Mode currentMode() { return Mode::Off; }

std::optional<Target> collectionTarget(const Route&, const std::wstring&, const std::vector<catalog::Image>&) {
    return std::nullopt;
}
std::optional<Target> contextTarget(const std::string&, const std::wstring&, const std::vector<catalog::Image>&) {
    return std::nullopt;
}
std::optional<ui::MenuItem> menuItem(const std::vector<catalog::Track>&, gfx::Point) {
    return std::nullopt;
}
bool handleEscape() { return false; }

} // namespace st::app::preview
