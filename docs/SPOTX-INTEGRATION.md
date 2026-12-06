# SpotX and ShadeTube compatibility

ShadeTube uses the official Spotify Desktop process as its audio decoder and controls it through Windows GSMTC. SpotX is a separate Windows patcher for that same desktop client; it is not a ShadeTube plugin, audio DSP, or a library that can be linked into the app.

## What SpotX does

The official [SpotX project](https://github.com/SpotX-Official/SpotX) describes itself as a patcher for Spotify Desktop on Windows. Its documented features include blocking banner, video and audio ads in the client, with additional optional changes to Spotify's UI and updater behavior.

## Compatibility requirements

- SpotX supports the **official Spotify Desktop installer** on Windows.
- The Microsoft Store Spotify app is not supported by SpotX.
- ShadeTube's Spotify backend relies on the Spotify desktop process exposing a Windows media session.
- Spotify updates may replace patched files or require SpotX to be applied again.

## Safe installation approach

1. Install the normal Spotify Desktop version from Spotify's official desktop download page.
2. Read the current instructions in the [official SpotX README](https://github.com/SpotX-Official/SpotX#installation--update).
3. Review the install script and its options before running it. Do not blindly execute a remote script.
4. Keep installation interactive; do not confirm removal or replacement of an existing Spotify installation unless that is intentional.
5. Avoid disabling Spotify updates by default. Blocking updates can leave the client outdated.
6. Use SpotX's documented uninstall or reinstall procedure to roll back the patch.

ShadeTube exposes **Settings → Playback → SpotX — Spotify reklam engelleme** on Windows. This is deliberately a hand-off to the upstream instructions, not an in-app patcher: ShadeTube does not download or execute SpotX, alter Spotify files, or change Spotify's update policy. Installation and rollback remain under the user's control.

## ShadeTube visualizer

The Windows build contains the full four-mode visualizer (spectrum bars, ring, waveform and aurora). It reads Spotify Desktop's rendered audio through process-filtered Windows loopback capture, targeting Spotify's process tree rather than the system audio mix. Capture starts only while the visualizer is open and Spotify playback is confirmed active. It stops when playback pauses, the session is lost, the visualizer closes or ShadeTube shuts down.

The Windows process-loopback API requires Windows 10 build 20348 or later. Captured samples stay in memory; they are not written to disk or transmitted. The visualizer is experimental and requires real Windows/Spotify validation. Spotify policy review is still required before public distribution of synchronized audio visuals.

## Audio quality boundary

SpotX is an ad/client patcher, not a higher-bitrate codec or an audio-quality upgrade. It does not grant Premium stream quality.

In Spotify Desktop mode, Spotify decodes and renders the audio directly. ShadeTube controls playback and Windows per-app volume, but its local equalizer, loudness normalisation, crossfeed, crossfade, output-device selection and WASAPI exclusive-mode settings do not process Spotify Desktop's audio. Those settings remain saved for ShadeTube's built-in output and become active again when that output is selected.

For Spotify stream quality, use the quality options available in Spotify's own account/client settings. SpotX does not change the account's subscription entitlement.
