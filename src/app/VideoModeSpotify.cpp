// YouTube video playback/overlay is not part of the Spotify Desktop product.
#include "app/VideoMode.h"

namespace st::app::videomode {

bool on() { return false; }
void setOn(bool, bool) {}
void toggle(bool) {}
bool offered() { return false; }
bool enabled() { return false; }
void openWindow() {}
void closeWindow() {}
void toggleWindow() {}
bool windowOpen() { return false; }
void attach(VideoView*) {}
void detach(VideoView*) {}
void paint(gfx::Canvas&, const gfx::Rect&, const VideoView&) {}
bool showing() { return false; }
bool hasPicture() { return false; }
void sync() {}
void showMenu(ui::Window*, gfx::Point) {}
bool showsOfficial() { return false; }

} // namespace st::app::videomode
