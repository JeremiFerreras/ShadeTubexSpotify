# Spotify-only migration ledger

**Snapshot:** 2026-12-06  
**Working branch:** `spotify-only-product-cleanup`  
**Target:** Windows Spotify Desktop output  
**Status:** migration in progress; not release-ready

This document separates code that exists from behavior that has been verified against a real Spotify Desktop installation. A compiled binary or an offline fake-output test is not proof of live Spotify playback.

## Product boundary

The intended Windows experience is ShadeTube as a companion/controller for the official Spotify Desktop client. Spotify must own the audio decoder, playback, account session, ads and output device. ShadeTube must not resolve, capture, download, proxy or substitute Spotify music through YouTube, YouTube Music, Piped, Invidious, SoundCloud or another music-streaming service.

The current Spotify output accepts **Spotify track URIs only** (`spotify:track:<22-character-id>`). Other catalog IDs are not accepted by the desktop output unless a future, separately tested mapping returns one unique Spotify track URI.

## Implementation ledger

| Area | Repository evidence | Actual status | Decision |
|---|---|---|---|
| Launch a Spotify track | `SpotifyDesktopOutput::open()` validates a Spotify track URI and opens it through the Spotify URI handler | Implemented in code; live-client behavior still needs Windows verification | Keep |
| Detect Spotify playback | GSMTC session enumeration, Spotify app ID filtering and track metadata confirmation | Implemented in code; requires signed-in-client test | Keep |
| Play / pause / next / previous / seek | GSMTC commands routed by the remote output | Implemented in code; actual command acceptance needs Windows verification | Keep |
| Volume | Spotify audio-session volume is changed through Windows audio-session APIs | Implemented in code; device/session edge cases need testing | Keep |
| Shuffle / repeat | GSMTC shuffle and repeat controls are used | Implemented in code; actual Spotify account/client behavior needs testing | Keep |
| Queue and natural track advance | The ShadeTube player maintains a queue and detects track changes/end from GSMTC | Offline contract test uses a fake output; live Spotify end-of-track/autoplay behavior is not yet proven | Keep, validate |
| Spotify-only track routing | The remote Spotify path accepts a valid Spotify track URI and bypasses stream resolution/prefetch for that item; the app still constructs the legacy MatchService/AudioCache and links the legacy YouTube modules | Routing exists, but the Windows binary is not yet free of the legacy dependencies; live end-to-end test still required | Keep the remote path; remove the dead dependencies |
| Window hiding | Dedicated worker hides Spotify top-level windows independently of potentially blocking GSMTC calls | Implemented in the working branch; requires real Windows test | Keep |
| Lyrics clock | GSMTC timeline sample age is anchored to a steady clock; stop/position snapshot is synchronized | Code ported from PR #8; CI and real playback test still required | Keep provisionally; policy review required for synchronized display |
| Stable app branding | App, taskbar and tray icons use the product logo color rather than album art | Code ported from PR #7 | Keep |
| Spotify process-loopback visualizer | Windows now compiles the full visualizer; Spotify process tree is captured through process-filtered WASAPI loopback, not the system-wide render mix | COM callback initialization fixed; offline Player waveform contract added; Windows CI and real-client runtime test still required; Windows 10 build 20348+ | Enable for experimental local testing only; do not ship without Spotify policy approval |
| Catalog, library, playlists, artist and album pages | Existing `SpotifyApi` uses internal web-player Pathfinder and `spclient` endpoints plus an `sp_dc`-based session | Works only while undocumented web-player internals continue to accept the requests; this is not the supported public Web API | Replace with official OAuth/Web API where supported; otherwise remove |
| MusicBrainz-to-Spotify mapping | A direct curated MusicBrainz recording-to-Spotify relationship can supply a Spotify track URI | Code exists; only unique direct relationships are accepted; live account playback still required | Keep only as a resolver, not as an alternate music catalogue |
| YouTube Music catalogue and resolver | `src/ytmusic`, its fixtures, `YtmHistory`, settings wiring and the Spotify-side YTM resolver have been deleted from this branch | Removed from the active source/build tree; a few legacy video-mode fixtures still identify old music-video test cases | Keep removed; delete remaining video-mode fixtures with Video Mode |
| YouTube audio, match selection and backup sources | `src/youtube`, `YoutubeExplode`, `MatchService`, Piped/Invidious and SoundCloud fallback remain in the wider app | Not part of Spotify Desktop playback and incompatible with the requested product boundary | Remove from the Spotify-only target |
| Downloads and SponsorBlock | Download/local-file settings are now hidden from the Windows Spotify settings page; underlying DownloadManager, AudioCache and SponsorBlock code still exists | Not a Spotify Desktop capability and still linked into the old player/app architecture | Remove from the Windows target with the remaining player dependency cleanup; never replace with Spotify audio ripping |
| Music video / Video Mode | The old VideoMode, OfficialVideo and video-stream modules remain in the source and Windows build | Not a Spotify Desktop capability; synchronization also conflicts with the published Spotify Developer Policy | Remove from the Windows target, its player-bar controls and tests |
| Equalizer, loudness normalization, crossfade and AutoMix | These run inside ShadeTube's own audio engine; Spotify Desktop owns its separate decoder/output | They do not process Spotify Desktop audio | Remove/disable from Spotify mode |
| Playback speed and headphone DSP | Existing DSP settings target ShadeTube's audio engine | Not applied to Spotify Desktop output | Remove/disable from Spotify mode |
| Local-file playback | Local files use ShadeTube's own audio engine | Not playable through the current Spotify-only remote output | Remove from Spotify-only playback; retain file management only if it has a non-playback purpose |
| Podcast episodes | The current output rejects `spotify:episode:` and requires `spotify:track:` | Not implemented for Spotify Desktop | Remove for now; only restore after URI, GSMTC and queue tests |
| Internet radio / live streams | Uses direct stream or radio sources outside Spotify Desktop | Not supported by the current Spotify-only output | Remove from this target |
| Cast to devices | Cast output requires a separate stream source | Incompatible with the Spotify-only output path | Remove from this target |
| Ad removal | Spotify Desktop remains responsible for the user's plan and ad playback | No built-in ad removal; Windows settings link to the official SpotX guide as a manual, external option | Keep the hand-off only; never bundle, download or execute the patcher |
| Listen-together, presence and external scrobbling | These share or derive playback information with external services | Requires a separate Spotify-policy and privacy review | Disable until approved |

## Current verification limits

- The existing `spotify_output_test` is an offline contract test using a fake remote output. It verifies queue/control routing and that a Spotify remote output does not request a YouTube stream. It does **not** start Spotify, authenticate an account, open GSMTC or verify real playback.
- The latest checked CI run for the previous snapshot failed in `main.cpp` argument parsing and the Spotify URI resolver's missing return path. Those two compile errors were corrected on the branch; a newer Windows CI run is in progress, so the fixed snapshot is not yet verified.
- No build has been run on the user's PC from this branch.
- No real-client test has verified opening, pausing, seeking, resuming, skipping, natural end, app restart or Spotify update behavior.
- The process-loopback visualizer now has its real Windows UI source selected by CMake and its COM activation callback initialized correctly. The offline fake-output test covers Player waveform forwarding, not live process capture. A Windows build and a real Spotify Desktop session test are still required; do not ship the visualizer without resolving the Spotify policy issue.
- The sparse MSIX identity currently uses a developer certificate. That is suitable for controlled testing only; a production release requires a trusted publisher certificate and matching identity.

## Spotify platform and policy gates

1. **Developer Mode limits:** Spotify's published February 2026 guidance requires the app owner to have Premium and limits Development Mode to one client ID and five authorized users. Spotify also says Development Mode is intended for personal, non-commercial experimentation, not as a foundation for a scalable product.
2. **API support:** The current catalogue implementation uses internal web-player endpoints (`api-partner.spotify.com/pathfinder` and `spclient.wg.spotify.com`), not the supported public Web API. These endpoints can change without notice. Migration to official OAuth and supported endpoints is a release blocker; unsupported catalogue features must be removed instead of silently relying on private web-player behavior.
3. **Core UX permission:** Spotify's Developer Policy says an app must not mimic, replicate or replace a core Spotify user experience without prior written permission. ShadeTube currently includes a full library/catalog/player experience; distribution therefore requires a policy review and, if applicable, written approval.
4. **Other services and visual synchronization:** Spotify's policy also prohibits integrating Spotify with streams/content from another service and synchronizing sound recordings with visual media. The old YouTube audio/video path must go. The synchronized visualizer and other audio-synchronized visual features are not approved for release without written policy confirmation.
5. **No stream ripping:** Spotify policy and terms do not permit making permanent copies of Spotify content. No Spotify audio downloader or ad-removal patch will be added.

Official references:
- [Spotify Developer Policy](https://developer.spotify.com/policy)
- [Spotify Developer Access and Platform Security update (6 February 2026)](https://developer.spotify.com/blog/2026-02-06-update-on-developer-access-and-platform-security)
- [February 2026 Web API migration guide](https://developer.spotify.com/documentation/web-api/tutorials/february-2026-migration-guide)
- [February 2026 Web API changelog](https://developer.spotify.com/documentation/web-api/references/changes/february-2026)
- [Windows Application Loopback sample](https://learn.microsoft.com/en-us/samples/microsoft/windows-classic-samples/applicationloopbackaudio-sample/)

## Work sequence

1. Complete the compile cleanup and keep the Windows CI run green.
2. Remove downloads, local-file playback, SponsorBlock and video mode from the Windows product, then remove the now-unused YouTube/streaming dependencies from Player, App, CMake and tests.
3. Validate the experimental Spotify process-loopback visualizer on Windows; keep it out of public releases unless Spotify provides written policy clearance.
4. Remove the audio-engine DSP settings (EQ, loudness normalization, crossfade, AutoMix and speed controls) from the Spotify Desktop UI because they do not affect Spotify's separate output.
5. Replace private Spotify web-player requests with official OAuth and supported Web API calls. Remove catalog features that have no supported endpoint.
6. Extend the Spotify Desktop output to native Spotify episode URIs only after URI validation, GSMTC metadata matching, seek and queue regression tests pass.
7. Run Windows CI and offline tests, then test a signed-in Spotify Desktop client on Windows 10/11.
8. Obtain Spotify policy approval before any public release that could be regarded as a replacement for Spotify's core experience.

**Release rule:** Nothing is called "working" until the relevant automated test passes and, for Spotify Desktop behavior, the feature has also been exercised against the real client.