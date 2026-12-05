# Spotify Desktop migration plan

## Product decision

ShadeTube is the only music interface the user should need. The official Spotify Desktop application is the playback engine: it is installed as a separate, official application, remains responsible for decoding and output, and is controlled by ShadeTube in the background.

The installer must not redistribute modified Spotify binaries. When Spotify is absent, the ShadeTube setup will obtain the official installer from Spotify, verify the downloaded installer (including its publisher signature), request the required install consent, and install it as a separate application.

## Windows API packaging prerequisite

The first GSMTC bridge is a prototype, not yet validated in the current installer model.

Microsoft lists the `globalMediaControl` app capability as required for the `Windows.Media.Control.GlobalSystemMediaTransportControlsSessionManager` APIs. ShadeTube currently installs as an unpackaged Win32 application with a traditional EXE manifest, so access must not be assumed to work merely because the API exists on Windows 10.

The preferred path to investigate is a **sparse MSIX / package identity with external location**:
- Keep the existing `ShadeTubeSetup.exe` and its current installation directory.
- Ship a small, signed identity package that grants package identity to the installed Win32 executable.
- Declare the required global media control capability in the package manifest, alongside the Win32 full-trust configuration required by the sparse-package model.
- Register the identity package against the actual ShadeTube installation directory during install/update; unregister it during uninstall.
- Verify that the identity-package publisher matches the signing certificate and that update/uninstall/repair preserve a consistent package identity.

Microsoft documents package identity with external location starting on Windows 10, version 2004 (build 19041). The GSMTC API itself dates to Windows 10, version 1809, but that does **not** remove the package-capability requirement. Windows 10 builds earlier than 19041 need a separately validated fallback; do not claim GSMTC support on them.

No signing certificate or publisher identity has been selected for the product yet. Do not create a production-signed package or embed a private signing key in the repository. A local self-signed certificate is only suitable for controlled developer testing.

## Authentication

Two authentications are intentionally retained:

1. Spotify Desktop: the user signs into the official Spotify client using Spotify's supported sign-in methods.
2. ShadeTube: its existing WebView2 Spotify sign-in remains responsible for the user's library, playlists, search and other catalog metadata.

The second verification is not a duplicate of desktop playback authentication. It supplies ShadeTube's own catalog session.

## Playback architecture

- ShadeTube keeps its queue, catalog metadata, library and interface.
- Spotify Desktop receives Spotify track URIs and owns audio decoding and playback.
- Windows Global System Media Transport Controls (GSMTC) is used to discover the Spotify session, read media/timeline state and send playback commands.
- Spotify-backed tracks must not invoke YoutubeExplode, MatchService, YouTube stream resolution or the YouTube audio cache.
- The player must not prefetch or resolve a YouTube stream when Spotify Desktop is the active output.
- Spotify's independent queue is not treated as ShadeTube's queue. ShadeTube advances its queue when the current Spotify track finishes.
- Audio processing that only works inside ShadeTube's WASAPI engine (EQ, crossfade, AutoMix and the engine spectrum tap) must not be represented as active for Spotify's external process. A separate process-loopback visualizer can be evaluated later.

## Work order

1. Spotify Desktop output and GSMTC session detection/control.
2. Verify opening Spotify track URIs, play/pause/next/previous/seek, media metadata and track-end detection on Windows 10.
3. Integrate the official Spotify installer into ShadeTubeSetup.exe, including detection, signed-installer verification, install progress and repair handling.
4. Keep ShadeTube's WebView2 library authentication and make first-run authentication clear.
5. Retire YouTube playback paths only after all Spotify playback cases and regressions are verified. Keep unrelated YouTube link/catalog features separate until their dependencies are understood.
6. Evaluate process-loopback capture for visualizers and accurately label which DSP features are unavailable on external playback.

## Deferred requirement: ad interruptions

The requested reference is https://github.com/rxri/spicetify-extensions/tree/main/adblock.

This remains a tracked, deferred requirement and is not part of the initial playback bridge. Before any integration, review current compatibility, maintenance state, Spotify's current terms and distribution constraints. Do not bundle third-party Spotify modifications or silently patch Spotify's internal client. A compliant ad-free experience may require a Spotify plan that includes ad-free playback.

## First implementation acceptance checks

- Spotify Desktop can be detected by Windows media session app ID.
- Only spotify:track: IDs are accepted by this external output.
- The player can request a track URI and receive confirmed media metadata from the Spotify session.
- Play, pause, next, previous, seek and process volume are routed to Spotify Desktop.
- A Spotify-backed track does not call the YouTube resolver or prefetch path.
- Missing Spotify, unavailable GSMTC, unsupported track IDs and timeouts result in explicit errors rather than silent fallback to YouTube.
- Main branch remains untouched while this work is developed on Spotify-+-Shade-tube-+-no-ads.
