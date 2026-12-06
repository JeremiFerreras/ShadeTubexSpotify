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
| Spotify-only track routing | Remote output bypasses YouTube matching, stream resolution and prefetch for supported Spotify URIs | Routing code and offline contract test exist; live end-to-end test still required | Keep |
| Window hiding | Dedicated worker hides Spotify top-level windows independently of potentially blocking GSMTC calls | Implemented in the working branch; requires real Windows test | Keep |
| Lyrics clock | GSMTC timeline sample age is anchored to a steady clock; stop/position snapshot is synchronized | Code ported from PR #8; CI and real playback test still required | Keep provisionally; policy review required for synchronized display |
| Stable app branding | App, taskbar and tray icons use the product logo color rather than album art | Code ported from PR #7 | Keep |
| Spotify process-loopback visualizer | PR #9 uses process-filtered WASAPI loopback, not the system-wide render mix | Code exists; no final build/runtime validation; Microsoft documents a Windows 10 build 20348+ requirement for the API | Retire from Spotify mode unless Spotify gives written policy approval |
| Catalog, library, playlists, artist and album pages | Existing `SpotifyApi` uses internal web-player Pathfinder and `spclient` endpoints plus an `sp_dc`-based session | Works only while undocumented web-player internals continue to accept the requests; this is not the supported public Web API | Replace with official OAuth/Web API where supported; otherwise remove |
| MusicBrainz-to-Spotify mapping | A direct curated MusicBrainz recording-to-Spotify relationship can supply a Spotify track URI | Code exists; only unique direct relationships are accepted; live account playback still required | Keep only as a resolver, not as an alternate music catalogue |
| YouTube Music catalogue and resolver | `ytmusic`, `YtmHistory` and `resolveYtmTrack` remain in the current source tree | Not compatible with the Spotify-only product boundary | Remove |
| YouTube audio, match selection and backup sources | `src/youtube`, `YoutubeExplode`, `MatchService`, Piped/Invidious and SoundCloud fallback remain in the wider app | Not part of Spotify Desktop playback and incompatible with the requested product boundary | Remove from the Spotify-only target |
| Downloads and SponsorBlock | Current downloads are based on resolved YouTube streams and SponsorBlock segments | Not a Spotify Desktop download capability | Remove; do not replace with Spotify audio ripping |
| Music video / Video Mode | Current video mode obtains YouTube video streams and synchronizes them with the playing track | Not a Spotify Desktop capability; synchronization also conflicts with the published Spotify Developer Policy | Remove |
| Equalizer, loudness normalization, crossfade and AutoMix | These run inside ShadeTube's own audio engine; Spotify Desktop owns its separate decoder/output | They do not process Spotify Desktop audio | Remove/disable from Spotify mode |
| Playback speed and headphone DSP | Existing DSP settings target ShadeTube's audio engine | Not applied to Spotify Desktop output | Remove/disable from Spotify mode |
| Local-file playback | Local files use ShadeTube's own audio engine | Not playable through the current Spotify-only remote output | Remove from Spotify-only playback; retain file management only if it has a non-playback purpose |
| Podcast episodes | The current output rejects `spotify:episode:` and requires `spotify:track:` | Not implemented for Spotify Desktop | Remove for now; only restore after URI, GSMTC and queue tests |
| Internet radio / live streams | Uses direct stream or radio sources outside Spotify Desktop | Not supported by the current Spotify-only output | Remove from this target |
| Cast to devices | Cast output requires a separate stream source | Incompatible with the Spotify-only output path | Remove from this target |
| Ad removal | Spotify Desktop remains responsible for the user's plan and ad playback | ShadeTube cannot safely or reliably remove Spotify ads | Remove all ad-free claims and client patching |
| Listen-together, presence and external scrobbling | These share or derive playback information with external services | Requires a separate Spotify-policy and privacy review | Disable until approved |

## Current verification limits

- The existing `spotify_output_test` is an offline contract test using a fake remote output. It verifies queue/control routing and that a Spotify remote output does not request a YouTube stream. It does **not** start Spotify, authenticate an account, open GSMTC or verify real playback.
- Windows CI has not yet produced a passing run for the latest Spotify-only branch snapshot.
- No build has been run on the user's PC from this branch.
- No real-client test has verified opening, pausing, seeking, resuming, skipping, natural end, app restart or Spotify update behavior.
- The process-loopback visualizer is not accepted as a supported feature merely because source code exists. It has not passed final CI/runtime validation and must not be shipped unless the policy issue is resolved.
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

1. Remove YouTube Music, its history integration and cross-catalog YouTube Music resolver.
2. Remove YouTube stream matching, backup sources, downloads, SponsorBlock and video mode from the Windows Spotify-only target.
3. Remove or disable all audio-engine DSP and external playback modes that cannot affect Spotify Desktop.
4. Update the UI, settings, translations, README, privacy statement, installation copy and development guide so they describe only real Spotify Desktop behavior.
5. Replace private Spotify web-player requests with official OAuth and supported Web API calls. Remove catalogue features that have no supported endpoint or require policy approval.
6. Run Windows CI, existing offline tests and targeted regression tests. Then test a signed-in Spotify Desktop client on Windows 10/11.
7. Reconcile the remaining features with Spotify's written policy before preparing a public release.

**Release rule:** Nothing is called "working" until the relevant automated test passes and, for Spotify Desktop behavior, the feature has also been exercised against the real client.