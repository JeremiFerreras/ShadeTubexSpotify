# Spotify Desktop migration — superseded

The earlier migration plan included YouTube Music catalog mapping and legacy stream infrastructure. That design has been retired from the Spotify-only branch and must not be followed.

The current implementation record is maintained in [`SPOTIFY_ONLY_STATUS.md`](SPOTIFY_ONLY_STATUS.md). It documents:
- What the Spotify Desktop remote output currently implements.
- Which legacy YouTube modules have been removed and which are still present.
- Which settings/features have been hidden or marked for removal because they cannot act on Spotify Desktop audio.
- Windows CI and real-client verification status.
- Spotify Developer Policy and public-release gates.

Do not reintroduce YouTube/third-party stream fallback, audio downloading, or cross-catalog playback matching. Every playable catalog item must resolve to a supported Spotify URI; otherwise playback fails closed.
