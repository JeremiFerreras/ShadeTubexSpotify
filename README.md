# ShadeTube — Spotify Desktop companion

ShadeTube is a native desktop companion for the **official Spotify Desktop app**. Spotify remains responsible for account playback, audio decoding, output, playback restrictions and advertisements. ShadeTube does not stream or download music from video platforms or third-party audio hosts.

> **Development status:** experimental. The Spotify Desktop transport and catalog integration are being audited. Do not treat the current branch as a stable public release. See [the Spotify-only status ledger](docs/SPOTIFY_ONLY_STATUS.md) for exact implementation and test status.

## Intended scope

- Open a Spotify track in the official Spotify Desktop client using its `spotify:track:` URI.
- Read the active Spotify media session through Windows System Media Transport Controls.
- Send play, pause, previous, next, seek, shuffle and repeat commands to that session.
- Mirror now-playing metadata and maintain a ShadeTube queue around Spotify track items.
- Keep the app's branding separate from album artwork.

The application does not replace Spotify's decoder or fetch its audio stream. Spotify Desktop must be installed and signed in. A missing or unsupported Spotify URI fails closed; ShadeTube must not fall back to a different streaming source.

## Not part of the Spotify-only target

The Spotify Desktop output does not support local-file playback, downloads, third-party audio streams, Cast outputs, SponsorBlock, music-video playback, stream-quality selection, audio DSP, crossfade or AutoMix. These must not be presented as active Spotify controls. The Windows process-specific visualizer is restored for experimental local testing; it captures only Spotify's process tree and requires Windows 10 build 20348 or later. It is not approved for public release without the required Spotify policy review.

ShadeTube does not remove Spotify advertisements or bypass account restrictions. Windows Playback settings link to the official SpotX guide as an optional, user-operated external patch. ShadeTube never downloads, runs or applies SpotX automatically. Spotify ads and playback entitlements otherwise remain controlled by Spotify and the user's plan.

## Build and development

Windows CI configuration is in [`.github/workflows/windows.yml`](.github/workflows/windows.yml). The current source branch is undergoing cleanup and requires a passing Windows build before it can be considered usable.

For the implementation ledger, test boundaries, platform limitations and the remaining release gates, read [`docs/SPOTIFY_ONLY_STATUS.md`](docs/SPOTIFY_ONLY_STATUS.md).

## Platform and policy notice

Spotify's Developer Mode has account and endpoint restrictions. Its Developer Policy also restricts applications that replicate Spotify's core experience, synchronize recordings with visual media, or integrate Spotify content with streams from other services. Public distribution of this companion therefore requires a policy review and any written approval Spotify requires. The app must migrate away from undocumented web-player endpoints before it can claim a supported public API integration.

Official references:
- [Spotify Developer Policy](https://developer.spotify.com/policy)
- [Spotify Developer Access and Platform Security](https://developer.spotify.com/blog/2026-02-06-update-on-developer-access-and-platform-security)
- [Spotify Web API February 2026 migration guide](https://developer.spotify.com/documentation/web-api/tutorials/february-2026-migration-guide)

ShadeTube is an independent project and is not affiliated with or endorsed by Spotify.
