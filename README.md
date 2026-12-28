<div align="center">

<img src="packaging/twitch-viewer.svg" width="96" alt="Twitch Viewer icon">

# Twitch Viewer

**A fast, native Twitch player for Windows, macOS and Linux.** Video and chat side by side, several streams at once, and ads handled for you, with no browser needed.

[![CI](https://github.com/txj-xyz/twitch-viewer/actions/workflows/ci.yml/badge.svg)](https://github.com/txj-xyz/twitch-viewer/actions/workflows/ci.yml)
[![Release](https://github.com/txj-xyz/twitch-viewer/actions/workflows/release.yml/badge.svg)](https://github.com/txj-xyz/twitch-viewer/releases/latest)
![Platforms: Windows, macOS, Linux](https://img.shields.io/badge/platforms-Windows%20%7C%20macOS%20%7C%20Linux-9146FF)
![License: MIT](https://img.shields.io/badge/license-MIT-blue)

[**Download**](https://github.com/txj-xyz/twitch-viewer/releases/latest) · [Features](#features) · [Install](#install) · [Ad blocking](#ad-blocking) · [Build from source](#build-from-source)

<img src="docs/screenshots/main.png" alt="Twitch Viewer playing a stream with chat beside it" width="900">

</div>

## Features

**Watching**
- Smooth playback through [mpv](https://mpv.io), with hardware decoding (NVDEC, VA-API) and a quality picker.
- **Ad blocking.** Ads are cut out of the stream, and while one plays you keep watching an ad-free copy of the stream, sometimes at a lower quality. [How it works.](#ad-blocking)
- **Up to 9 streams at once** in Grid, Main + side, Main + bottom, Single or Free layouts. Drag the lines between tiles to resize them, and drag a tile onto another to swap them.
- **Audio mixer.** Hear only the focused stream, or all of them with a volume each.

**Chat**
- Emotes from Twitch, **7TV**, **BetterTTV** and **FrankerFaceZ**, animated and zero-width ones included.
- Twitch badges (moderator, VIP, subscriber months, ...) and 7TV badges, plus emoji drawn as Twemoji.
- Replies, mentions, highlights, first-time chatter markers, sub notices, timeouts and deleted messages.
- **Emote picker:** start typing and matching emotes appear above the chat box.
- **Polls and predictions** appear above the chat with live results and a countdown. **Rewards** lists the channel's Channel Points rewards. Cheers show as animated cheermotes.
- One chat tab per open stream.

**Everything else**
- Favorites with live status, viewer count, game and title, and your followed channels that are live once you sign in.
- Your open streams, layout and volumes come back next time.
- Light on resources. The window only redraws when something changes.

<table>
  <tr>
    <td><img src="docs/screenshots/multistream-audio.png" alt="Four streams in a grid with the audio mixer open"></td>
    <td><img src="docs/screenshots/ad-blocking.png" alt="An ad being blocked while a backup stream plays"></td>
  </tr>
  <tr>
    <td align="center"><sub>Four streams in a grid, with the audio mixer</sub></td>
    <td align="center"><sub>An ad break covered by an ad-free backup stream</sub></td>
  </tr>
</table>

## Install

Grab the latest files from the [**Releases page**](https://github.com/txj-xyz/twitch-viewer/releases/latest).

| System | Download |
|---|---|
| Windows 10/11 | `…-windows-x64-setup.exe` (installer) or `…-windows-x64.zip` (portable) |
| macOS 15+ | `…-macos-arm64.dmg` (Apple Silicon, M1 and newer) or `…-macos-x86_64.dmg` (Intel) |
| Linux | `…-x86_64.AppImage` (any recent distro) or `…-x86_64.pkg.tar.zst` (Arch) |

### Windows

Run the installer. It installs for your user only (no administrator rights needed) and adds Twitch Viewer to the Start menu; uninstall it from **Settings → Apps**. The zip is the same program without an installer: unzip it anywhere and run `twitch-viewer.exe`, keeping the `.dll` files next to it.

The program isn't signed with a paid code-signing certificate, so Windows SmartScreen warns about it the first time: click **More info → Run anyway**.

### macOS

Open the `.dmg` and drag **Twitch Viewer** to **Applications**. The app isn't notarized by Apple, so the first launch is blocked: open **System Settings → Privacy & Security**, scroll down and click **Open Anyway** (or run `xattr -dr com.apple.quarantine "/Applications/Twitch Viewer.app"` once).

### Linux: AppImage (any recent distro)

One file with everything inside. It needs glibc 2.39 or newer: Ubuntu 24.04, Fedora 40, Debian 13, Arch and newer.

```sh
chmod +x twitch-viewer-*-x86_64.AppImage
./twitch-viewer-*-x86_64.AppImage
```

If it complains about FUSE, install `libfuse2` (Ubuntu: `sudo apt install libfuse2t64`) or run it with `--appimage-extract-and-run`. To get a menu entry, use an AppImage manager such as [Gear Lever](https://flathub.org/apps/it.mijorus.gearlever) or [AppImageLauncher](https://github.com/TheAssassin/AppImageLauncher).

### Linux: Arch, CachyOS, Manjaro, EndeavourOS

```sh
sudo pacman -U twitch-viewer-*-x86_64.pkg.tar.zst
```

This uses your system's mpv and GLFW, and adds **Twitch Viewer** to your app menu. Remove it with `sudo pacman -R twitch-viewer`.

### From source

See [Build from source](#build-from-source).

## Getting started

1. Type a channel name in the box at the top of the sidebar and press **Watch**. You can also run `twitch-viewer <channel>`.
2. **Ctrl+click** a channel, or use **+ Add stream**, to watch another one alongside.
3. Click **Favorite** to keep a channel in the sidebar with its live status.

You don't need an account to watch or to read chat. **Signing in** lets you send messages and shows the channels you follow that are live: click **Sign in**, then **Sign in with Twitch**. Twitch opens in your browser; click **Authorize** and you're signed in. To switch accounts, sign out and sign in again; Twitch shows which account you're approving.

The browser hands the sign-in back to the app at `http://localhost:17563`, so that port must be free while you sign in. Twitch doesn't renew these sign-ins, so once in a while the app asks you to sign in again.

<details>
<summary>Using your own Twitch Client ID</summary>

Register an app at <https://dev.twitch.tv/console/apps> with the OAuth Redirect URL `http://localhost:17563` and **Client Type: Public**, then add `"oauth_client_id": "<your Client ID>"` to `config.json` (see [Privacy](#privacy) for where it is) and sign in again. To build that ID in, configure with `cmake -DTV_TWITCH_CLIENT_ID=<your Client ID>`.
</details>

## Controls

| | |
|---|---|
| Double-click video, `F`, `F11` | Fullscreen (`Esc` to leave) |
| Mouse wheel over a stream | That stream's volume |
| `M` / `Space` / `C` | Mute / pause the focused stream, show or hide chat |
| `1`-`9` | Focus stream 1-9 |
| Ctrl+click or middle-click a channel | Open it as another stream |
| Drag a stream onto another | Swap them |
| Drag the line between streams | Resize tiles (double-click a line to reset) |
| Right-click a stream | Volume, mute, move to main tile, reload, favorite, close |
| **Audio** in the toolbar | Volume per stream, mute, solo, hear one or all |
| Click a name in chat | Mention them |
| Right-click a chat message | Copy or reply |
| **Vote on Twitch** / **Predict on Twitch** | Open the channel's chat on twitch.tv to take part |
| **Rewards** next to the chat box | Channel Points rewards and Bits |
| Typing in the chat box | Emote picker: `Tab`/`Enter` to complete, `Up`/`Down` to choose |

Every setting is in **Settings** (sidebar), split into General, Video, Chat, Emotes & badges, Streams, Account and Shortcuts.

## Ad blocking

Ad blocking is on by default (**Settings → Video → Block ads**). Twitch puts ads directly into the video stream, so the app passes the stream's playlist through a tiny local server on `127.0.0.1` before mpv sees it:

1. **Ads are removed.** Segments that Twitch marks as ads are taken out of the playlist.
2. **The stream keeps playing.** During an ad, the app asks Twitch for the same stream again through other player types (`site`, `embed`, `popout`, `autoplay`, ...). Each request is a new viewer session, and those often have no ad. The best-quality ad-free one is spliced in, lined up by timestamp so nothing repeats or skips. If only a 360p one is clean, you get 360p until the ad ends.
3. **If every option has an ad,** the last frame stays up until the stream comes back.

A purple badge on the video shows when an ad is being blocked and which quality is playing. Video data still comes straight from Twitch; only the small playlist file goes through the local server. The approach follows the [TTV AB](https://github.com/GosuDRM/TTV-AB) browser extension.

> Ad blocking depends on how Twitch serves ads, and Twitch changes that from time to time. If you want to support a streamer, turn it off in Settings.

## Build from source

Dependencies:

| System | Command |
|---|---|
| Arch | `sudo pacman -S --needed base-devel cmake glfw mpv curl libwebp openssl freetype2 fontconfig` |
| Fedora | `sudo dnf install gcc-c++ cmake glfw-devel mpv-libs-devel libcurl-devel libwebp-devel openssl-devel freetype-devel fontconfig-devel` (mpv from RPM Fusion) |
| Debian / Ubuntu | `sudo apt install build-essential cmake pkg-config libmpv-dev libcurl4-openssl-dev libwebp-dev libssl-dev libfreetype-dev libfontconfig-dev` plus **GLFW 3.4** (24.04 ships 3.3; build it from [source](https://www.glfw.org/)) |
| macOS | `brew install cmake pkgconf glfw mpv webp freetype openssl@3`, then use `packaging/macos/build-macos.sh` (it sets up pkg-config for Homebrew and makes the `.app` and `.dmg`) |
| Windows | In an [MSYS2](https://www.msys2.org/) **UCRT64** shell: `pacman -S --needed git mingw-w64-ucrt-x86_64-{gcc,cmake,ninja,pkgconf,glfw,mpv,curl,libwebp,openssl,freetype}`, then `packaging/windows/build-windows.sh` makes a folder with the program and its DLLs |

```sh
git clone --recursive https://github.com/txj-xyz/twitch-viewer.git
cd twitch-viewer
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
./build/twitch-viewer
```

On Arch, `./install.sh` does all of this and installs the result as a pacman package (`./install.sh --uninstall` removes it). On other distros it installs under `/usr/local`, once the dependencies above are in place. nlohmann/json and stb_image are included in `third_party/`; Dear ImGui is a git submodule (hence `--recursive`; in an existing clone run `git submodule update --init`).

Making a release: bump the version in `CMakeLists.txt`, add a section to `CHANGELOG.md`, then push a tag such as `v0.2.0`. GitHub Actions builds the Windows installer and zip, both macOS disk images, the AppImage and the Arch package, and publishes the release. Testing hooks for development are listed in [docs/DEVELOPMENT.md](docs/DEVELOPMENT.md).

## Privacy

- Settings, favorites and your login token live in `config.json` in your settings folder, readable only by you: `%APPDATA%\twitch-viewer` on Windows, `~/Library/Application Support/twitch-viewer` on macOS, `~/.config/twitch-viewer` on Linux. The **Open config folder** button at the bottom of Settings opens it. Nothing is sent anywhere else.
- The app talks to Twitch (video, chat, channel info, polls and predictions) and to 7TV, BetterTTV and FrankerFaceZ for emotes and badges. Emoji images come from the jsDelivr CDN.

## FAQ

**Why do voting, predicting, redeeming and cheering open my browser?** Twitch has no way for other apps to do these for a viewer. The app shows what's going on, and the buttons open that channel's chat on twitch.tv, where you're signed in and can take part. Your points balance is shown there too. A poll that was already running when you opened a channel appears with its next vote.

**Why is the video a few seconds behind the browser?** The app uses normal HLS rather than the browser's low-latency mode. Press **Reload** to jump back to live.

**Hardware decoding isn't used.** Check **Settings → Video → Hardware decoding**. `auto-safe` picks D3D11 on Windows, VideoToolbox on macOS and VA-API/NVDEC on Linux. In the AppImage, VA-API uses your system's drivers when it can find them. The Arch package always uses your system's mpv.

**Everything is tiny on Windows.** The first start matches your display scaling (125%, 150%, ...). Change it any time with **Settings → General → UI scale**.

**Why is the Windows download so big?** It carries mpv and FFmpeg with all their codecs, so nothing else needs to be installed.

## Credits

Built with [Dear ImGui](https://github.com/ocornut/imgui), [mpv](https://mpv.io), [GLFW](https://www.glfw.org), [libcurl](https://curl.se) and [nlohmann/json](https://github.com/nlohmann/json). See [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md) for licenses. The screenshots use the Blender Foundation's open movies *Sintel* and *Big Buck Bunny* (CC BY 3.0); the channel names and chat in them are made up.

## License

[MIT](LICENSE). Twitch Viewer is an independent project and is not affiliated with or endorsed by Twitch Interactive, Inc. "Twitch" is a trademark of Twitch Interactive, Inc.
