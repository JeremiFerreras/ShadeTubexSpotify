# Spotify Desktop migration — superseded

The earlier migration plan included YouTube Music catalog mapping and legacy stream infrastructure. That design has been retired from the Spotify-only branch and must not be followed.

The current implementation record is maintained in [`SPOTIFY_ONLY_STATUS.md`](SPOTIFY_ONLY_STATUS.md). It documents:
- What the Spotify Desktop remote output currently implements.
- Which legacy YouTube modules have been removed and which are still present.
- Which settings/features have been hidden or marked for removal because they cannot act on Spotify Desktop audio.
- Windows CI and real-client verification status.
- Spotify Developer Policy and public-release gates.

Do not reintroduce YouTube/third-party stream fallback, audio downloading, or cross-catalog playback matching. Every playable catalog item must resolve to a supported Spotify URI; otherwise playback fails closed.

## Experimental Windows playback UI

The full visualizer is compiled on Windows instead of the previous no-op Spotify stub. Its four modes consume a process-filtered WASAPI loopback tap of Spotify Desktop; the capture callback is initialized through WRL `MakeAndInitialize` and uses the free-threaded marshaler. Capture starts only while the visualizer is open and GSMTC confirms Spotify is playing. No system-mix fallback is used. Windows process loopback requires Windows 10 build 20348 or later.

The Spotify position clock uses one lock-protected snapshot for track tag, base position, duration, sample timestamp and playing rate. The GSMTC `LastUpdatedTime` age is compensated before anchoring the extrapolated position, so the seek bar and synchronized lyrics do not combine values from separate polling passes. This needs real Spotify-client testing after CI; the visualizer remains experimental and is not approved for public distribution without the necessary policy clearance.

Windows Playback settings expose only a link to the official SpotX instructions. SpotX remains an external user-operated Spotify client patch; ShadeTube does not download or execute its installer.
