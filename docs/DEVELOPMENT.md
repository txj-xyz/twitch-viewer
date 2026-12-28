# Development notes

## How it works

- **Stream URLs:** these come from Twitch's public web-player GraphQL endpoint (playback access token → usher HLS playlist), the same way streamlink does it. Live status also comes from GraphQL, with the official Helix API as a fallback once you're signed in.
- **Chat:** plain IRC over TLS to `irc.chat.twitch.tv:6697`, on its own thread. One connection joins every open stream's channel.
- **Polls and predictions:** pushed over the anonymous WebSocket twitch.tv uses (`src/events.cpp`, `polls.<id>` and `predictions-channel-v1.<id>`). Open predictions, rewards and cheermotes come from GraphQL when a channel opens. Twitch won't list running polls anonymously, so a poll that was already open appears with its next vote. None of this is a documented API.
- **Voting, betting, redeeming, cheering:** Twitch has no viewer API for these, so the app opens the channel's chat popout in the browser. It never sends the user's token to undocumented endpoints.
- **Video:** each stream is its own libmpv player, rendered into an OpenGL texture, with its own slot in the ad-filter proxy (`src/hls_proxy.cpp`). One stream's ad break never stalls the others.
- **Ad-filter proxy:** it prints one `[adblock] ...` line to stderr per ad break and whenever the backup changes. The line says what every backup source returned (clean, has ads, or an error).
- **Emotes:** these come from `7tv.io/v3`, `api.betterttv.net/3/cached` and `api.frankerfacez.com/v1`. When a name exists in several sets, channel emotes beat global ones, and 7TV beats BTTV beats FFZ.
- **Images:** WebP via libwebp, PNG/GIF/JPEG via stb_image. They download on a small thread pool and upload to GL textures on the UI thread.
- **Redrawing:** the window only redraws on input, a new video frame, a new chat message or an animated emote.

## Testing hooks

These environment variables let you test without a live channel. Set `TV_CONFIG_DIR` to a scratch folder when you use them: on exit the app saves its open streams, so a test run would replace your real session.

| Variable | Effect |
|---|---|
| `TV_DEBUG_MEDIA=/path/a.mp4,/path/b.mp4` | Play local files (or URLs), one view each |
| `TV_DEBUG_NAMES=alpha,beta` | Names for those test views, in order (screenshots) |
| `TV_DEBUG_FOCUS=0` | Focus the view at that index after loading |
| `TV_DEBUG_HLS=http://.../media.m3u8` | Play a media playlist through the ad-filter proxy |
| `TV_DEBUG_HLS_BACKUP=http://.../media.m3u8` | With `TV_DEBUG_HLS`: the backup playlist to use during ad breaks |
| `TV_DEBUG_HLS_BACKUP_NAME=360p30` | Quality name shown for that backup |
| `TV_DEBUG_IRC=/path/lines.txt` | Replay raw IRC lines (tags included) into the focused stream's chat |
| `TV_DEBUG_EVENTS=/path/votes.jsonl` | Replay poll/prediction push messages (one JSON object per line) into the focused stream's chat |
| `TV_DEBUG_CHAT=1` | Inject sample chat lines (emotes, emoji, links, CJK) once 7TV loads |
| `TV_DEBUG_BADGES=/path/badges.json` | Twitch badges from a file (`[{"set_id","version","title","url"}]`) |
| `TV_DEBUG_TYPE="hi Feels"` | Put text in the chat box |
| `TV_DEBUG_KEYS=5:Down,6:Enter` | Press keys at those times (`Enter`, `Tab`, `Up`, `Down`, `Escape`) |
| `TV_DEBUG_MOUSE=x,y` `TV_DEBUG_CLICK_AT=t` | Hold the mouse at a point, click once at `t` seconds |
| `TV_DEBUG_DRAG=t,x1,y1,x2,y2` | Drag with the left button at `t` seconds |
| `TV_DEBUG_SETTINGS=2` | Open the settings window on that tab (0 = General) |
| `TV_DEBUG_WINDOWS=1` | Open the sign-in and settings windows and pin the video controls |
| `TV_CONFIG_DIR=/path` | Keep `config.json` in that folder instead of the normal one. Use this for test runs, not `XDG_CONFIG_HOME`, which the browser opened for sign-in would also pick up |
| `TV_DEBUG_SIGNIN=1` | Start "Sign in with Twitch" right away (pair with a fake `xdg-open` on `PATH` to catch the URL) |
| `TV_DEBUG_DUMP=/path/shot%d.ppm` `TV_DEBUG_DUMP_AFTER=6,12` | Save the window at each time, then quit |

## Releases

1. Bump `project(twitch-viewer VERSION x.y.z)` in `CMakeLists.txt`.
2. Add a `## x.y.z` section to `CHANGELOG.md`; it becomes the release notes.
3. Push a `vx.y.z` tag. The **Release** workflow builds the AppImage (`packaging/appimage/build-appimage.sh`, on Ubuntu 24.04) and the Arch package (`packaging/arch/PKGBUILD`, in an Arch container), smoke-tests both, then publishes them with checksums.

You can also start the Release workflow by hand ("Run workflow") to build the files as artifacts without publishing.
