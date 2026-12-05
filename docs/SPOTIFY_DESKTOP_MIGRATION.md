# Spotify Desktop migration plan

## Product decision

ShadeTube is the only music interface the user should need. The official Spotify Desktop application is the playback engine: it is installed as a separate, official application, remains responsible for decoding and output, and is controlled by ShadeTube in the background.

The installer must not redistribute modified Spotify binaries. When Spotify is absent, the ShadeTube setup will obtain the official installer from Spotify, verify the downloaded installer (including its publisher signature), request the required install consent, and install it as a separate application.

## Windows API packaging prerequisite

The first GSMTC bridge is a prototype, not yet validated in the current installer model.

Microsoft lists the `globalMediaControl` app capability as required for the `Windows.Media.Control.GlobalSystemMediaTransportControlsSessionManager` APIs. ShadeTube currently installs as an unpackaged Win32 application with a traditional EXE manifest, so access must not be assumed to work merely because the API exists on Windows 10.

The chosen technical path is a **sparse MSIX / package identity with external location**:
- Keep the existing `ShadeTubeSetup.exe` and its current installation directory.
- Ship a small, signed identity package that grants package identity to the installed Win32 executable.
- Declare `uap7:Capability Name="globalMediaControl"` and the Win32 `runFullTrust` / `unvirtualizedResources` capabilities.
- Register the identity package against the actual ShadeTube installation directory during install/update; unregister it during uninstall.
- Verify that the identity-package publisher matches the signing certificate and that update/uninstall/repair preserve a consistent package identity.

**Developer groundwork now exists on this branch:** CMake can embed the matching `msix` identity metadata in the EXE manifest when `ST_ENABLE_SPARSE_PACKAGE_IDENTITY=ON`. The developer script `tools/windows/sparse-package-dev.ps1` builds, self-signs and registers a local-only identity package. It uses a self-signed certificate trusted only in the current user's `TrustedPeople` store; it is not a release signing solution and must never be bundled as a production trust anchor. The default build remains unpackaged.

To test locally, configure the same package name and publisher in both the app build and the developer script, then rebuild before registering the identity package:

```powershell
cmake -S . -B build/Release -DST_ENABLE_SPARSE_PACKAGE_IDENTITY=ON -DST_SPARSE_PACKAGE_NAME=ShadeTube.Identity -DST_SPARSE_PACKAGE_PUBLISHER="CN=ShadeTube Developer Testing"
build.bat Release
powershell -ExecutionPolicy Bypass -File tools/windows/sparse-package-dev.ps1 -AppDirectory build/Release/bin
```

For CI or a package-validation-only pass that should not register the identity on the current Windows account, append `-PackageOnly`. Use `-Action Uninstall` to remove the developer package registration, its test assets and the helper-managed development certificate. The developer script refuses Windows builds earlier than 19041.

To register the identity on an installed developer build, pass the exact folder selected by ShadeTube setup:

```powershell
powershell -ExecutionPolicy Bypass -File tools/windows/sparse-package-dev.ps1 -AppDirectory "$env:LOCALAPPDATA\Programs\ShadeTube"
```

The script creates a local self-signed certificate and adds its public part to the current user's `TrustedPeople` certificate store. This is an explicit development trust decision for a local test only; do not use it for a public release. Close ShadeTube before registering, then start it again so Windows assigns the package identity to the new process. Remove the test registration with:

```powershell
powershell -ExecutionPolicy Bypass -File tools/windows/sparse-package-dev.ps1 -Action Uninstall -AppDirectory "$env:LOCALAPPDATA\Programs\ShadeTube"
```

The actual ShadeTube installer does **not** register a package yet: production integration remains blocked on selecting a real publisher identity and obtaining a trusted signing certificate.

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
3. The interactive ShadeTube setup downloads Spotify's official Windows installer only when Spotify Desktop is missing, verifies Authenticode and the Spotify AB publisher, then runs Spotify's own installer UI. Existing Spotify installations are left in place. Silent `/S` mode does not start an interactive third-party installer; Spotify must already be installed.
4. Keep ShadeTube's WebView2 library authentication and make first-run authentication clear.
5. Retire YouTube playback paths only after all Spotify playback cases and regressions are verified. Keep unrelated YouTube link/catalog features separate until their dependencies are understood.
6. Evaluate process-loopback capture for visualizers and accurately label which DSP features are unavailable on external playback.

## Deferred requirement: ad interruptions

The requested reference is https://github.com/rxri/spicetify-extensions/tree/main/adblock.

This remains a tracked, deferred requirement and is not part of the initial playback bridge. Before any integration, review current compatibility, maintenance state, Spotify's current terms and distribution constraints. Do not bundle third-party Spotify modifications or silently patch Spotify's internal client. A compliant ad-free experience may require a Spotify plan that includes ad-free playback.

## Implementation status

This branch currently contains the Windows-only experimental Spotify output and the interactive official Spotify Desktop installer flow. The Player passes Spotify track URIs to Spotify Desktop and does not resolve or prefetch YouTube audio for that output. Only `spotify:track:` entries are playable through this backend; MusicBrainz, YouTube Music, local files, radio and podcast entries are not converted into Spotify tracks.

The installer checks for an existing desktop executable, otherwise downloads Spotify's official Windows installer, validates its Authenticode chain and the Spotify AB publisher, then launches Spotify's installer UI. It does not remove Spotify when ShadeTube is uninstalled. The ShadeTube Spotify WebView2 session remains separate from the Spotify Desktop sign-in.

The sparse-package developer path is not production installer integration. The actual `ShadeTubeSetup.exe` does not yet register the GSMTC identity package. A production publisher identity/certificate and installer registration/unregistration work are still required before the output can be considered ready for general users. The current workflow builds the application, installer and setup test target; it validates the sparse package format and runs the install-engine and silent-setup sandbox tests. It cannot prove Spotify playback/session control on a real Windows 10 machine or register the development identity package on the user's PC.

The user's requested Spicetify adblock reference remains deferred and has not been integrated. Spotify Desktop may still play ads according to the user's Spotify account and plan. Cast-to-device connections are rejected while this Windows Spotify-only output is active, preventing a cast output from replacing Spotify and re-enabling YouTube stream resolution. ShadeTube's internal WASAPI DSP (EQ, crossfade, AutoMix and its spectrum tap) does not process Spotify Desktop's separate audio stream.

## First implementation acceptance checks

- Spotify Desktop can be detected by Windows media session app ID.
- Only spotify:track: IDs are accepted by this external output.
- The player can request a track URI and receive confirmed media metadata from the Spotify session.
- Play, pause, next, previous, seek and process volume are routed to Spotify Desktop.
- A Spotify-backed track does not call the YouTube resolver or prefetch path.
- Missing Spotify, unavailable GSMTC, unsupported track IDs and timeouts result in explicit errors rather than silent fallback to YouTube.
- Main branch remains untouched while this work is developed on Spotify-+-Shade-tube-+-no-ads.

### Official Spotify Desktop setup

The Windows installer downloads the direct executable exposed by Spotify's official Windows download page: https://download.scdn.co/SpotifySetup.exe. The file is checked with Windows Authenticode trust verification and its signing certificate must identify "Spotify AB" before it is launched. The installed Spotify.exe is checked against the same publisher before setup continues. No undocumented silent arguments are passed; Spotify's own installer may display its own UI. An existing Spotify Desktop installation is not replaced or removed. ShadeTube uninstall never uninstalls Spotify.

The downloader creates its staging directory before writing the installer and follows only HTTPS redirects to public hosts; the final binary still has to pass the Spotify AB signature check. The setup's /S mode remains genuinely silent: when Spotify is absent, it fails with an explicit message instead of unexpectedly opening Spotify's interactive installer. Developer setup tests set SHADETUBE_SETUP_SANDBOX; this explicitly suppresses all external Spotify installation side effects in the isolated test sandbox.
