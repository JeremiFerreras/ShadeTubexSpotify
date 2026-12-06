// Windows Spotify Desktop playlist transfer: standard-format export without the legacy local-audio / YouTube stack.
// Playlist import is intentionally unavailable here; it depends on local-file readers and/or non-Spotify matching.
#include "app/PlaylistTransfer.h"

#include "app/AppContext.h"
#include "app/PlaylistIO.h"
#include "app/Source.h"
#include "app/SystemOpen.h"
#include "core/Async.h"
#include "core/I18n.h"
#include "core/Log.h"
#include "core/Utf.h"
#include "spotify/SpotifyApi.h"
#include "ui/Popups.h"
#include "ui/Window.h"

#include <algorithm>
#include <chrono>
#include <cwchar>
#include <fstream>
#include <memory>
#include <stdexcept>
#include <thread>

#include <knownfolders.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <wrl/client.h>

namespace st::app::transfer {
namespace {
using catalog::Track;
using Microsoft::WRL::ComPtr;
namespace fs = std::filesystem;
namespace pio = playlistio;

Lifetime g_life;

std::wstring safeFileName(const std::string& name) {
    std::wstring result = toWide(name);
    for (auto& ch : result)
        if (ch < 32 || wcschr(L"<>:\"/\\|?*", ch)) ch = L'_';
    while (!result.empty() && (result.back() == L' ' || result.back() == L'.')) result.pop_back();
    if (result.empty()) result = tr(L"Çalma listesi");
    if (result.size() > 120) result.resize(120);
    return result;
}

bool askSaveFile(const std::string& name, fs::path& file, pio::Format& format) {
    static UINT lastType = 1;
    ComPtr<IFileSaveDialog> dialog;
    if (FAILED(CoCreateInstance(CLSID_FileSaveDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog)))) return false;

    const std::wstring m3u = tr(L"M3U8 çalma listesi (VLC, foobar2000, Winamp…)"),
                       csv = tr(L"CSV tablosu (Excel)"), xspf = tr(L"XSPF çalma listesi"),
                       json = tr(L"ShadeTube listesi (JSON)");
    const COMDLG_FILTERSPEC types[] = {
        {m3u.c_str(), L"*.m3u8"}, {csv.c_str(), L"*.csv"},
        {xspf.c_str(), L"*.xspf"}, {json.c_str(), L"*.json"}
    };
    if (FAILED(dialog->SetFileTypes(4, types)) ||
        FAILED(dialog->SetFileTypeIndex(lastType)) ||
        FAILED(dialog->SetDefaultExtension(L"m3u8")) ||
        FAILED(dialog->SetFileName(safeFileName(name).c_str())) ||
        FAILED(dialog->SetTitle(tr(L"Çalma listesini dışa aktar"))) ||
        FAILED(dialog->SetOkButtonLabel(tr(L"Dışa aktar")))) return false;

    DWORD options = 0;
    if (FAILED(dialog->GetOptions(&options)) ||
        FAILED(dialog->SetOptions(options | FOS_OVERWRITEPROMPT | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST))) return false;

    ComPtr<IShellItem> music;
    if (SUCCEEDED(SHGetKnownFolderItem(FOLDERID_Music, KF_FLAG_DEFAULT, nullptr, IID_PPV_ARGS(&music))))
        dialog->SetDefaultFolder(music.Get());
    if (dialog->Show(ctx().window ? ctx().window->hwnd() : nullptr) != S_OK) return false;

    UINT type = 1;
    if (FAILED(dialog->GetFileTypeIndex(&type))) return false;
    ComPtr<IShellItem> item;
    PWSTR path = nullptr;
    if (FAILED(dialog->GetResult(&item)) || FAILED(item->GetDisplayName(SIGDN_FILESYSPATH, &path)) || !path) return false;
    file = path;
    CoTaskMemFree(path);

    static constexpr pio::Format formats[] = {pio::Format::M3U, pio::Format::CSV, pio::Format::XSPF, pio::Format::JSON};
    type = std::clamp<UINT>(type, 1, 4);
    format = formats[type - 1];
    if (const auto fromExtension = pio::formatFromPath(file)) format = *fromExtension;
    else file += toWide(pio::extension(format));
    lastType = type;
    return true;
}

void showFileToast(const std::wstring& message, const fs::path& file) {
    ui::Toasts::show(ctx().window, message, ui::ToastKind::Success, tr(L"Dosyayı göster"),
                     [file] { sysopen::reveal(file.wstring()); });
}

void saveRows(const std::string& name, std::vector<Track> tracks) {
    if (tracks.empty()) {
        toast(tr(L"Dışa aktarılacak şarkı yok"), true);
        return;
    }
    auto rows = std::make_shared<std::vector<pio::Row>>();
    rows->reserve(tracks.size());
    for (auto& track : tracks) rows->push_back({std::move(track), {}, {}});

    Dispatcher::post([name, rows] {
        fs::path file;
        pio::Format format = pio::Format::M3U;
        if (!askSaveFile(name, file, format)) return;
        async(Priority::High, g_life.ref(),
              [name, rows, file, format] {
                  const std::string contents = pio::write(format, name, *rows);
                  std::ofstream output(file, std::ios::binary | std::ios::trunc);
                  output.write(contents.data(), static_cast<std::streamsize>(contents.size()));
                  if (!output) throw std::runtime_error("playlist export write failed");
                  return rows->size();
              },
              [file](Result<size_t> result) {
                  if (!result) {
                      ST_LOG_WARN("transfer", "playlist export failed: {}", result.errorMessage());
                      toast(tr(L"Liste dışa aktarılamadı"), true);
                      return;
                  }
                  ST_LOG_INFO("transfer", "exported {} track(s) to {}", *result, toUtf8(file.wstring()));
                  showFileToast(i18n::plural(L"{} şarkı dışa aktarıldı", static_cast<long long>(*result)), file);
              });
    });
}

std::vector<Track> fetchSpotifyTracks(spotify::Api* api, const std::string& uri, const spotify::CT& ct) {
    if (!api) throw std::runtime_error("Spotify session is required");
    std::vector<Track> tracks;
    int offset = 0;
    for (int page = 0; page < 200; ++page) {
        ct.throwIfCancellationRequested();
        auto result = api->playlistTracks(uri, offset, 100, ct);
        const int next = result.nextOffset >= 0 ? result.nextOffset : offset + static_cast<int>(result.items.size());
        for (auto& track : result.items) tracks.push_back(std::move(track));
        if (next <= offset || next >= result.total) break;
        offset = next;
        std::this_thread::sleep_for(std::chrono::milliseconds(250));
    }
    return tracks;
}

void importUnavailable() {
    toast(tr(L"Çalma listelerini içe aktarmak bu Spotify Desktop sürümünde kullanılamaz."), true);
}
} // namespace

void exportList(What what, const std::string& id, const std::string& name) {
    spotify::Api* api = source::activeApi();
    switch (what) {
    case What::Queue: {
        std::vector<Track> tracks;
        if (auto* player = ctx().player) {
            const auto& items = player->items();
            for (const int index : player->order())
                if (index >= 0 && index < static_cast<int>(items.size()))
                    tracks.push_back(items[static_cast<size_t>(index)]);
        }
        return saveRows(name.empty() ? toUtf8(tr(L"Çalma sırası")) : name, std::move(tracks));
    }
    case What::Liked:
        if (id != spotify::Api::kLikedSongsUri || !api)
            return saveRows(name.empty() ? toUtf8(tr(L"Beğenilen Şarkılar")) : name, ctx().library.liked());
        break;
    case What::Playlist:
        if (!source::isSpotifyId(id)) {
            const auto* localTracks = ctx().library.playlistTracks(id);
            return saveRows(name, localTracks ? *localTracks : std::vector<Track>{});
        }
        if (!api) {
            toast(tr(L"Conecta Spotify para exportar esta lista."), true);
            return;
        }
        break;
    case What::Album:
        if (source::isSpotifyId(id) && !api) {
            toast(tr(L"Conecta Spotify para exportar este álbum."), true);
            return;
        }
        break;
    }

    toast(tr(L"Preparando la lista…"));
    const std::string safeName = name.empty() ? toUtf8(tr(L"Çalma listesi")) : name;
    async(Priority::High, g_life.ref(),
          [api, id, what] {
              if (what == What::Album) {
                  auto album = source::album(api, id);
                  for (auto& track : album.tracks)
                      if (track.album.name.empty()) track.album = {album.id, album.name, album.images};
                  return album.tracks;
              }
              const std::string uri = what == What::Liked ? std::string(spotify::Api::kLikedSongsUri) : id;
              return fetchSpotifyTracks(api, uri, spotify::CT{});
          },
          [safeName](Result<std::vector<Track>> result) {
              if (!result) {
                  ST_LOG_WARN("transfer", "Spotify list could not be fetched: {}", result.errorMessage());
                  toast(tr(L"No se pudo obtener la lista."), true);
                  return;
              }
              saveRows(safeName, std::move(*result));
          });
}

ui::MenuItem exportMenuItem(What what, const std::string& id, const std::string& name) {
    return {tr(L"Dışa aktar…"), "share", L"", [what, id, name] { exportList(what, id, name); }};
}

void exportTracks(const std::string& name, std::vector<Track> tracks) { saveRows(name, std::move(tracks)); }

void importFromFile() { importUnavailable(); }
void importFile(const std::wstring&) { importUnavailable(); }
bool isPlaylistFile(const std::wstring&) { return false; }
void importFromLink(links::Service) { importUnavailable(); }
void importYouTubePlaylist(const std::string&) { importUnavailable(); }
void importYtmPlaylist(const std::string&) { importUnavailable(); }
void openServiceLink(const links::Link&) { importUnavailable(); }
std::vector<ui::MenuItem> importMenuItems() { return {}; }
void showImportMenu(gfx::Point) { importUnavailable(); }

} // namespace st::app::transfer
