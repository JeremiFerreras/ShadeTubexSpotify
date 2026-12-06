// Spotify Desktop does not activate Podcastler playback extras. The core episode model is kept only for shared data types.
#include "app/PodcastExtras.h"
#include "app/Podcasts.h"
#include "app/PodcastUi.h"

namespace st::app {

void showEpisodeMenu(const catalog::Track&, gfx::Point) {}
void openEpisodeShow(const catalog::Track&) {}
void paintEpisodeNotes(gfx::Canvas&, const gfx::Rect&, const catalog::Track&) {}
int podcastNewEpisodeCount() { return 0; }
void devPlayEpisode(const std::string&) {}

namespace podcast {

const std::vector<Chapter>& currentChapters() {
    static const std::vector<Chapter> empty;
    return empty;
}
std::vector<float> chapterMarks(int64_t) { return {}; }
int currentChapterIndex() { return -1; }
void seekToChapter(int) {}
bool skipChapter(int) { return false; }
uint64_t extrasRevision() { return 0; }
void subscribeExtras(std::weak_ptr<const void>, std::function<void()>) {}
std::vector<TranscriptLink> transcriptLinks(const std::string&) { return {}; }
std::optional<lyrics::Lyrics> fetchTranscript(const std::vector<TranscriptLink>&) { return std::nullopt; }
audio::SpeechDsp speechForEpisode(const std::string&) { return {}; }
void applySpeechSettings() {}
std::wstring formatSavedTime(int64_t) { return {}; }
void initPodcastExtras() {}

} // namespace podcast
} // namespace st::app
