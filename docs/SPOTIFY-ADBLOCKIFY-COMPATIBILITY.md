# Spotify Desktop and adblockify compatibility

ShadeTube controls the official Spotify Desktop process through Windows GSMTC. It does not host Spotify's JavaScript runtime.

The upstream [adblockify extension](https://github.com/rxri/spicetify-extensions/tree/main/adblock) is a Spicetify extension, not a standalone library. It expects the injected `Spicetify` object, Spotify's Webpack/Rspack chunk loader, internal `Platform.AdManagers`, and private ads/product-state clients. It must execute inside the Spotify client after Spicetify has patched that client; copying its JavaScript into ShadeTube or running it in ShadeTube's own process cannot reach the Spotify session.

The current upstream source also changes more than ad presentation: it sets the local `catalogue`, `product`, and `type` values to `premium`, submits a synthetic negative playtime value, changes ad-slot endpoints and timers, disables internal ad managers, and enables a Premium mini-player remote-config flag. These are private implementation details and can change without notice. A client update can break the extension or interfere with playback.

For those reasons ShadeTube does **not** silently install Spicetify, patch Spotify's installation, or embed the extension into the player. The safe boundary is a separate, user-installed Spicetify extension with its own compatibility checks and rollback. The upstream project is MIT-licensed; any future vendoring must retain its copyright/license notice.

This is a compatibility decision, not a claim that the extension cannot work in a Spicetify-patched Spotify installation. It has not been validated against ShadeTube's hidden-playback workflow, and ShadeTube does not promise ad-free playback on a free Spotify account.
