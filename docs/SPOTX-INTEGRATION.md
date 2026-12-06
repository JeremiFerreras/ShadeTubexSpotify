# SpotX and ShadeTube compatibility

ShadeTube uses the official Spotify Desktop process as its audio decoder and controls it through Windows GSMTC. SpotX is a separate Windows patcher for that same desktop client; it is not a ShadeTube plugin, audio DSP, or a library that can be linked into the app.

## What SpotX does

The official [SpotX project](https://github.com/SpotX-Official/SpotX) describes itself as a patcher for Spotify Desktop on Windows. Its documented features include blocking banner, video, and audio ads in the client, with additional optional changes to Spotify's UI and updater behavior.

The upstream repository's default branch was last updated at commit [18823547](https://github.com/SpotX-Official/SpotX/commit/18823547e4e82d1c1971693973ad481e0895caf5) on December 5, 2026. The latest GitHub release is older than the current default-branch code, so use the official README and current installer instructions rather than assuming the latest release tag is current.

## Compatibility requirements

- SpotX supports the **official Spotify Desktop installer** on Windows.
- The upstream README explicitly says the **Microsoft Store Spotify app is not suitable**.
- ShadeTube's current Spotify backend also relies on the Spotify desktop process exposing a Windows media session.
- SpotX modifies Spotify's installed client files. A Spotify update may replace those files or require SpotX to be applied again.

## Safe installation approach

1. Install the normal Spotify Desktop version from Spotify's official desktop download page. Do not let an installer silently remove or replace a Microsoft Store installation; make that choice manually.
2. Read the current instructions in the [official SpotX README](https://github.com/SpotX-Official/SpotX#installation--update).
3. For the usual new-theme installation, SpotX documents this PowerShell command:

   ```powershell
   iex "& { $(iwr -useb 'https://raw.githubusercontent.com/SpotX-Official/SpotX/refs/heads/main/run.ps1') } -new_theme"
   ```

   Downloading and reviewing the script from the official repository before running it is preferable to blindly executing a remote command.
4. Keep the installer interactive. Do not add full-install switches such as `-confirm_uninstall_ms_spoti`, `-confirm_spoti_recomended_over`, or `-confirm_spoti_recomended_uninstall` unless you deliberately want Spotify to be removed or replaced.
5. Do not enable `-block_update_on` by default. Blocking client updates can leave Spotify outdated; only choose it knowingly.
6. Use SpotX's official `Uninstall.bat` or its documented reinstall procedure to roll back the patch.

ShadeTube now exposes **Settings → Playback → SpotX — Spotify ad blocking** on Windows. Its button opens the official installation/update guide. This is intentionally a hand-off, not an in-app patcher: ShadeTube does **not** download or execute SpotX, alter Spotify files, or change Spotify's update policy. The user reviews and runs the official installer manually and can use SpotX's documented uninstall path to roll back.

## ShadeTube visualizer

The existing four visualizer modes (spectrum bars, ring, waveform and aurora) can now read Spotify Desktop's rendered audio through Windows process-loopback capture. The capture identifies the active Spotify audio-session process and targets its Spotify parent process tree, including renderer children. It does not capture the system mix or other applications' audio.

Capture starts only while the ShadeTube visualizer is open and Spotify Desktop playback is confirmed active. It stops when the visualizer closes, playback pauses, the session is lost, or the app shuts down. Captured samples stay in memory and are not written to disk or transmitted. The Windows process-loopback API requires Windows 10 build 20348 or later; on earlier builds or when activation fails, Spotify playback continues without live visualizer samples.

## Audio quality boundary

SpotX is an ad/client patcher, not a higher-bitrate codec or an audio-quality upgrade. It does not turn a free account into a Premium subscription or grant Premium-only stream quality.

In Spotify Desktop mode, Spotify decodes and renders the audio directly. ShadeTube controls playback and the Windows per-app volume, but its local equalizer, loudness normalisation, crossfeed, crossfade, output-device selection, and WASAPI exclusive-mode settings do not process Spotify Desktop's audio. Those settings remain saved for ShadeTube's built-in output and become active again when that output is selected.

For Spotify stream quality, use the quality options available in Spotify's own account/client settings. SpotX does not change the account's subscription entitlement.
