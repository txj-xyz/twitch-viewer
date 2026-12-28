# Changelog

## Unreleased

- **Polls and predictions** show above the chat with live results, a countdown and the winner. **Vote on Twitch** and **Predict on Twitch** open the channel's chat in your browser to take part, since Twitch doesn't let other apps vote or bet. You can turn the cards off in Settings → Chat.
- **Rewards** button next to the chat box: the channel's Channel Points rewards with prices, and a shortcut to cheer with Bits. Redeeming and cheering happen on twitch.tv.
- Cheers in chat are drawn as animated cheermotes, including the channel's own, and messages sent with a Channel Points reward say which one.

## 0.3.0

One-click sign-in.

- **Simpler sign-in:** click **Sign in with Twitch**, approve the app in your browser, done. You no longer need to register your own Twitch app or type a code at twitch.tv/activate. Pasting an access token is gone too.
- If you're already signed in, nothing changes until your current login runs out.

## 0.2.0

Windows and macOS support.

- **Windows 10/11:** an installer (per-user, no administrator rights, Start menu entry and uninstaller) and a portable zip. Settings are kept in `%APPDATA%\twitch-viewer`, and the UI starts at your display scaling.
- **macOS 15+:** disk images for Apple Silicon and Intel Macs, with everything the app needs inside. Settings are kept in `~/Library/Application Support/twitch-viewer`.
- Hardware decoding choices for each system (D3D11 on Windows, VideoToolbox on macOS, VA-API/NVDEC on Linux).
- The Windows and macOS builds use the system's trusted certificates, its fonts, and its default browser for links and sign-in.
- Linux is unchanged: AppImage and Arch package as before.

The macOS app is new and has only been checked to bundle and start on GitHub's build machines, which have no GPU to open a window with. If something doesn't work on your Mac, please [open an issue](https://github.com/txj-xyz/twitch-viewer/issues).

## 0.1.0

First public release.

- Native Linux Twitch player: libmpv video with hardware decoding and a quality picker, chat side by side, no browser.
- Ad blocking: stitched ads are removed and the stream continues on an ad-free backup stream (often at a lower quality) while the ad plays.
- Chat with Twitch, 7TV, BetterTTV and FrankerFaceZ emotes (animated and zero-width), Twitch and 7TV badges, Twemoji, replies, mentions and an emote picker.
- Watch up to 9 streams at once in Grid, Main + side, Main + bottom, Single or Free layouts, with resizable tiles.
- Audio mixer: hear only the focused stream or all of them, with a volume and mute per stream.
- Favorites with live status, and followed live channels after signing in.
- Downloads: AppImage (any recent distro) and an Arch Linux package.
