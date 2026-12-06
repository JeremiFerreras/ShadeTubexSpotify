// No app-side audio visualizer in the Spotify Desktop build.
#include "app/Visualizer.h"

namespace st::app {

void Visualizer::toggle() {}
bool Visualizer::isOpen() { return false; }
void Visualizer::trackChanged() {}
Visualizer::Mode Visualizer::savedMode() { return Mode::Bars; }
const char* Visualizer::modeId(Mode) { return "bars"; }

} // namespace st::app
