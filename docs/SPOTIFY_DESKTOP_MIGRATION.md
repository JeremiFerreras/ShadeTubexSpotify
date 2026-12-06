# Spotify Desktop migration plan

## Product decision

For this Windows-only integration PR, CI runs on Windows. Linux/macOS PR builds are scoped to pull requests targeting `main`; their main-branch and release workflows are retained, but they are not run for this integration branch.

ShadeTube is the only music interface the user should need. The official Spotify Desktop application is the playback engine: it is installed as a separate, official application, remains responsible for decoding and output, and is controlled by ShadeTube in the background.

The installer must not redistribute modified Spotify binaries. When Spotify is absent, the ShadeTube setup will obtain the official installer from Spotify, verify the downloaded installer (including its publisher signature), request the required install consent, and install it as a separate application.

## Windows API packaging prerequisite

The GSMTC bridge requires the Windows `globalMediaControl` app capability. ShadeTube remains a traditional Win32 application, so the capability is supplied through a sparse MSIX package identity with external location rather than by replacing the existing EXE installer.

The chosen technical path is a **sparse MSIX / package identity with external location**:
- Keep the existing `ShadeTubeSetup.exe` and its current installation directory.
- Ship a small, signed identity package that grants package identity to the installed Win32 executable.
- Declare `uap7:Capability Name="globalMediaControl"` and the Win32 `runFullTrust` / `unvirtualizedResources` capabilities.
- Register the identity package against the actual ShadeTube installation directory during install/update; unregister it during uninstall.
- Verify that the identity-package publisher matches the signing certificate and that update/uninstall/repair preserve a consistent package identity.

**The branch now wires this lifecycle into the installer for Windows builds; the sparse-identity option is ON by default and CMake rejects OFF.** CMake embeds matching `msix` identity metadata in the EXE manifest, builds the sparse package, and includes the package, its public certificate, external logos and registration helper in the ShadeTube setup payload. The shared installer copies those files and registers the package against the selected install directory; uninstall removes the package and only certificates tracked as added by ShadeTube. `SetupEngine` rejects Windows builds earlier than 19041 before modifying the installation. On Windows, `ST_ENABLE_SPARSE_PACKAGE_IDENTITY=ON` is now mandatory at CMake configuration time. This is deliberate: the Windows app selects Spotify Desktop as its audio output, so an unpackaged build could compile but would lack the GSMTC capability required to control that output. CMake now stops with an explicit configuration error rather than producing an apparently valid but unusable Windows build.

The current generated package uses a self-signed developer certificate. It is suitable only for controlled developer/CI testing, not public distribution. Do not ship this CI identity as a production trust anchor; a release requires a real publisher identity and a trusted signing certificate whose subject matches the package publisher.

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

The branch's `ShadeTubeSetup.exe` registers the sparse package in the supported Windows configuration (`ST_ENABLE_SPARSE_PACKAGE_IDENTITY=ON`, the default), and the shared uninstall path unregisters it. The current package is developer-signed; production distribution remains blocked on choosing the publisher identity and obtaining a trusted release-signing certificate.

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
- Audio processing that only works inside ShadeTube's WASAPI engine (EQ, crossfade, AutoMix) must not be represented as active for Spotify's external process.
- The four existing visualizer modes consume a process-loopback tap of the Spotify process tree on supported Windows builds; they do not capture unrelated system audio.
- SpotX is an optional, user-operated patch for the official Spotify Desktop installation. ShadeTube only links to the official instructions and never downloads or executes the patcher.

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

## Phase 4 foundation: cross-catalog identity

The data model now keeps three identities separate:

- `Track::id` remains the source/catalog identity (MusicBrainz MBID, `yt:<videoId>`, Spotify URI, or local/import id).
- `Track::isrcs` preserves recording ISRCs when MusicBrainz provides them. These are evidence for matching, not proof that two releases are identical.
- `Track::spotifyUri` stores an optional `spotify:track:` playback identity without overwriting the source id. Spotify-native catalog results populate it directly; MusicBrainz results preserve their ISRCs for a future resolver.

The fields are persisted in library/session track JSON. Older files without them continue to load.

The resolver is deliberately fail-closed. MusicBrainz recording MBIDs use a direct curated recording-to-Spotify URL relationship and accept exactly one distinct valid Spotify track. Pinned YouTube Music songs (`yt:<videoId>`) use ShadeTube's own authenticated Spotify catalog session: the title, full ordered credited-artist list and duration must match (duration tolerance: 1.5 seconds), and edition markers in the track/album names must agree. Only one matching Spotify URI from a complete search page is accepted; if the page has more results, metadata is missing, or two candidates survive, the resolver returns no match. It does not use popularity ranking, loose title similarity or YouTube audio as a fallback.

ISRCs remain preserved as matching evidence, but Spotify's current search parser does not expose a comparable ISRC field, so the YTM resolver does not claim an ISRC match. Local files, podcasts, episodes, radio/live streams and unsupported catalog rows remain unsupported by Spotify Desktop. The resolved URI is attached separately to the queue item while the original catalog ID is retained.

## Implementation status

### Five-phase delivery ledger

The five phases below group the documented work order into reviewable delivery stages. A phase is not considered
fully accepted merely because its code is present; Windows client behavior and release requirements are tracked
separately from repository-level implementation.

| Phase | Scope | Repository status | What is still required |
|---|---|---|---|
| 1. Spotify Desktop output and GSMTC | URI launch, session discovery, metadata confirmation, media controls, volume and sparse package identity | Implemented in the branch; identity/GSMTC smoke-check code is present | A real Windows 10/11 test with Spotify installed and signed in must verify session attachment and controls. CI enumeration alone does not prove playback. |
| 2. Player routing and isolation | ShadeTube queue integration, Spotify-only routing, no YouTube audio fallback or prefetch, stale callback handling | Implemented for tracks that already contain a valid `spotify:track:` URI; an offline fake-output contract test is added in the validation branch | The offline test checks queue/control routing, natural advance, fail-closed behavior, no stream prefetch and stale errors; live Spotify transport behavior still requires a signed-in client. |
| 3. Official Spotify installation and setup lifecycle | Official installer download and Spotify AB signature verification, first-run install, sparse identity registration/unregistration | Implementation and sandbox setup tests are present | The sandbox deliberately suppresses external Spotify installation. A real first-run install/repair/update/uninstall test and a successful identity-aware Windows CI run are still required. |
| 4. Cross-catalog identity | Separate source id, Spotify playback URI and ISRC persistence; MusicBrainz and YouTube Music to Spotify mapping | Direct MusicBrainz MBID links and strict YouTube Music metadata matching are implemented; only one complete-page, exact metadata candidate is accepted | Live Windows playback must still confirm URI launch, version matching and queue persistence; logged-out/ambiguous/incomplete searches fail closed. |
| 5. Ad interruptions and release readiness | Requested adblockify evaluation, production package signing, final playback validation and DSP boundary | Not complete; adblockify is not installed or bundled, and the package uses a developer certificate | Validate the extension against the exact Spotify Desktop version before considering an opt-in integration; obtain a trusted release certificate; complete real-client playback and document unsupported external-audio DSP. |

**Current acceptance boundary:** Spotify catalog items with a valid `spotify:track:` URI play directly. MusicBrainz recording MBIDs map only through a single curated Spotify URL relationship; pinned YouTube Music songs map only when exact title/artist metadata, duration and edition checks yield one unique result from a complete Spotify search page. Local files, podcasts, radio and live streams are not automatically converted. This does not establish an ad-free Spotify client.

**Resolver safety note:** ListenBrainz Labs' MBID resolver uses a normalized metadata match rather than a direct curated relationship; its results may be absent or reflect remaster / artist-credit drift. ShadeTube therefore does not auto-play that fallback. The current resolver uses direct MusicBrainz Spotify URL relationships only.

**adblockify compatibility note:** the upstream extension's own adblock source was last changed in a commit advertising Spotify 1.3.0 support
([source commit](https://github.com/rxri/spicetify-extensions/commit/5da6cf1bb723f9efd0177f5fa4f4673b9e0c0936)).
Spicetify CLI 2.46.7 separately lists Windows Spotify compatibility through 1.3.9
([release notes](https://github.com/spicetify/cli/releases/tag/v2.46.7)); that broader CLI range is not proof that this
particular extension works on every version in that range. The installed Spotify version must be checked before
integration. The extension modifies Spotify's internal web client and remains optional/deferred; ShadeTube must not
silently patch or redistribute it.


This branch currently contains the Windows-only experimental Spotify output and the interactive official Spotify Desktop installer flow. The Player passes Spotify track URIs to Spotify Desktop and does not resolve or prefetch YouTube audio for that output. MusicBrainz recording MBIDs map through one curated MusicBrainz Spotify URL relationship; pinned YouTube Music tracks may map through the strict, unique Spotify metadata resolver. Local files, radio and podcast entries are not automatically converted.

The installer checks for an existing desktop executable, otherwise downloads Spotify's official Windows installer, validates its Authenticode chain and the Spotify AB publisher, then launches Spotify's installer UI. It does not remove Spotify when ShadeTube is uninstalled. The ShadeTube Spotify WebView2 session remains separate from the Spotify Desktop sign-in.

The installer lifecycle is now connected for identity-enabled builds: setup copies the MSIX, public developer certificate, logos and helper, then registers the package after copying; uninstall unregisters it and cleans only the helper-managed per-user trust entries. CI builds this identity-enabled configuration, attempts real package registration on its Windows runner, checks that ShadeTube receives package identity and can enumerate GSMTC sessions, runs install-engine and silent-setup sandbox tests, and uploads the two executables after success. This still does not prove Spotify playback/session control with an actual signed-in Spotify Desktop client. The generated identity is developer-signed and is not suitable for a public release.

The earlier Spicetify adblock reference remains deferred and has not been integrated. The optional SpotX hand-off described in [SPOTX-INTEGRATION.md](SPOTX-INTEGRATION.md) is the supported Windows route to patch the official Spotify client; it remains a separate, manual user action. Without applying such a patch, Spotify Desktop may still play ads according to the user's account and plan. Cast-to-device connections are rejected while this Windows Spotify-only output is active, preventing a cast output from replacing Spotify and re-enabling YouTube stream resolution. ShadeTube's internal WASAPI DSP (EQ, crossfade, AutoMix and its spectrum tap) does not process Spotify Desktop's separate audio stream.

## First implementation acceptance checks

- Spotify Desktop can be detected by Windows media session app ID.
- Only spotify:track: IDs are accepted by this external output.
- The player can request a track URI and receive confirmed media metadata from the Spotify session.
- Play, pause, next, previous, seek and process volume are routed to Spotify Desktop.
- A Spotify-backed track does not call the YouTube resolver or prefetch path.
- Missing Spotify, unavailable GSMTC, unsupported track IDs and timeouts result in explicit errors rather than silent fallback to YouTube.
- `main` remains untouched; development and CI validation run on `work/official-spotify-installer-hardening` against `Spotify-+-Shade-tube-+-no-ads`.

### Official Spotify Desktop setup

The Windows installer downloads the direct executable exposed by Spotify's official Windows download page: https://download.scdn.co/SpotifySetup.exe. The file is checked with Windows Authenticode trust verification and its signing certificate must identify "Spotify AB" before it is launched. The installed Spotify.exe is checked against the same publisher before setup continues. No undocumented silent arguments are passed; Spotify's own installer may display its own UI. An existing Spotify Desktop installation is not replaced or removed. ShadeTube uninstall never uninstalls Spotify.

The downloader creates its staging directory before writing the installer and follows only HTTPS redirects to public hosts; the final binary still has to pass the Spotify AB signature check. The setup's /S mode remains genuinely silent: when Spotify is absent, it fails with an explicit message instead of unexpectedly opening Spotify's interactive installer. Developer setup tests set SHADETUBE_SETUP_SANDBOX; this explicitly suppresses all external Spotify installation side effects in the isolated test sandbox.


## Follow-up integration: SpotX and Spotify visualizer

The Windows Playback settings card now links to the official SpotX installation/update guide. ShadeTube does not vendor the patcher, execute a remote PowerShell command, or automatically modify the Spotify installation. The official desktop installer is required; the Microsoft Store package is not supported by SpotX. The link and rollback notes are maintained in [SPOTX-INTEGRATION.md](SPOTX-INTEGRATION.md).

The existing visualizer was already implemented with four display modes, but its input was restricted to the local WASAPI engine. A new Windows-only process-loopback capture worker now taps the Spotify process tree and forwards its samples through the existing Player waveform API. The capture is process-scoped, does not capture other applications, and is disabled automatically when there is no active ShadeTube Spotify playback request. Process-loopback requires Windows 10 build 20348 or later; on older supported builds Spotify playback continues, but the Spotify visualizer cannot show live samples. Automated Windows build/CI and real-client playback validation remain required before this work is considered fully accepted.
