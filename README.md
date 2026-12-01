# Glasstube

![Glasstube banner](resource/glasstube/banner.png)

Watch YouTube on your Nintendo 3DS or 2DS without opening the browser.

Glasstube is a fork of [OpenTube](https://github.com/krsvc/OpenTube), which is a fork of [FourthTube](https://github.com/erievs/FourthTube) (itself a continuation of ThirdTube). It keeps OpenTube's interface, offline downloads and diagnostics, and focuses on New 3DS playback and a Material 3 Expressive look.

**[Download CIA](https://github.com/anon-uk/Glasstube3DS/releases/latest/download/Glasstube.cia)** · [All downloads](https://github.com/anon-uk/Glasstube3DS/releases/latest)

## What's different from OpenTube?

- Smoother video: frames are queued ahead and shown on the vsync that matches the audio clock.
- Faster streaming (1 MiB range requests, retries with backoff) and faster video page loads (captions and dislikes requested in parallel).
- Faster video frame upload to the GPU, and frame upload on core 3 of the New 3DS. Thumbnails and page loading use core 2.
- Audio is decoded on its own thread, so the video decode thread only feeds the video decoder.
- Material 3 Expressive themes (M3 Dark is the default, M3 Light) with rounder shapes. OpenTube's four themes are still there.
- Installs as its own title next to OpenTube and FourthTube. On first start it copies your OpenTube data (`/3ds/opentube/`) once to `/3ds/Glasstube/`.
- The top screen uses the 800 px wide mode on every model except the original 2DS. This was already on in FourthTube.

If something breaks, [open an issue](https://github.com/anon-uk/Glasstube3DS/issues) with your console model, app version and what happened.

## Install

You'll need a 3DS or 2DS running [Luma3DS](https://github.com/LumaTeam/Luma3DS), with DSP firmware dumped. You can [dump it from the Rosalina menu](https://3ds.hacks.guide/finalizing-setup.html) or use [DSP1](https://github.com/zoogie/DSP1).

### With FBI

Open **Remote Install > Scan QR Code** in FBI and scan this code to download and install the latest CIA:

![Scan in FBI to install Glasstube](docs/images/install-qr.png)

### From your SD card

1. Download `Glasstube.cia` from the [latest release](https://github.com/anon-uk/Glasstube3DS/releases/latest).
2. Copy it to your SD card and install it with FBI.
3. Launch Glasstube from the HOME Menu.

The release also includes `SHA256SUMS` if you want to verify your download, and `Glasstube.3dsx` for the Homebrew Launcher. The 3DSX version needs manual updates.

## Before you start

- **Old 3DS / 2DS:** start with 144p. In one test video, 144p played smoothly while 240p stuttered. Performance varies by video.
- You'll still see the green FourthTube animation when the app launches; the boot animation is unchanged.
- Glasstube has not been tested on real hardware yet.
- YouTube can change its internal APIs and break playback. This isn't an official YouTube or Nintendo app.

## Controls

In the video player:

- `A`: play / pause.
- D-pad left / right: back / forward 10 seconds.
- `ZL` / `ZR`: back / forward 5 seconds.
- `X` + `B`: stop playback.
- `B`: go back or close a sheet.
- `Y`: return to the full player while browsing.
- `START`: open the menu.

Tap **?** in the player's tab bar for the controls list. You can also close sheets by dragging their top edge down.

<details>
<summary>Testing, updates and saved data</summary>

### Testing so far

Version 0.16.1 was checked on real hardware and accepted for normal use. Its earlier build also passed login, video, audio, seeking and exit checks; the release differed only in compile-time file paths. That wasn't a full regression test. [v0.16.1 build details](Documentation/v0.16.1/README.md).

Version 0.16.2 passed the focused data-folder, startup and comment-icon host tests, plus the binary/package checks. Its migration, HOME/suspend behavior and corrected icons still need confirmation on a real console. [v0.16.2 build details](Documentation/v0.16.2/README.md).

### Updates

Open **Settings > Update** to check for a newer release. The updater checks the CIA's checksum, title ID and version before asking you to install it. Updating between public releases hasn't been tested yet, so manual installation is the fallback.

### Saved data

Glasstube keeps settings, history, subscriptions, local likes, your login, downloads and update staging in `sd:/3ds/Glasstube/`. On first start it copies an existing OpenTube folder (`sd:/3ds/opentube/`) there once, with a progress screen, and leaves the OpenTube folder unchanged. Uninstalling the app doesn't remove its data. See [Data folder move](Documentation/Data%20root%20migration.md) for how the copy works.

The app keeps small diagnostic logs on the SD card and doesn't upload them. If you sign into YouTube, its login tokens are also stored on the SD card.

Title ID: `000400000BF7A300`. It sits alongside FourthTube (`000400000BF74D00`) and OpenTube (`000400000BF74E00`).

</details>

## Roadmap

What is still missing, and how to do each item: [Roadmap remaining](Documentation/Roadmap%20remaining.md).

## Build it yourself

With devkitARM installed, run `make` to build `Glasstube.3dsx` and `Glasstube.cia`. See the [build instructions](Documentation/Build%20Instructions.md). They cover building the app and rebuilding FFmpeg from the included source, then relinking the app.

## Credits

Glasstube builds on [OpenTube](https://github.com/krsvc/OpenTube) by krsvc, [FourthTube](https://github.com/erievs/FourthTube), [ThirdTube](https://github.com/windows-server-2003/ThirdTube) and [Video player for 3DS](https://github.com/Core-2-Extreme/Video_player_for_3DS). Thanks to their authors and contributors for the work this fork is based on. See [ATTRIBUTION.md](ATTRIBUTION.md) for the full credits.

Glasstube is independent of those projects and isn't endorsed by YouTube, Google or Nintendo.

## License

You can use, modify and share Glasstube under the GNU General Public License, version 3 or any later version. See [LICENSE](LICENSE) for the full terms. This beta comes with no warranty.

## Third-party licenses

- [FFmpeg](library/FFmpeg/FFmpeg): LGPL 2.1 or later. The modified source is included here, along with [instructions to rebuild it and relink the app](Documentation/Build%20Instructions.md).
- [RapidJSON](library/rapidjson/license.txt): MIT.
- [libctru](licenses/libctru-2.7.0-README.md), [citro2d](licenses/citro2d-1.7.0-LICENSE) and [citro3d](licenses/citro3d-1.7.1-LICENSE): zlib license.
- [libcurl](licenses/curl-7.82.0-COPYING): curl license.
- [Brotli](licenses/brotli-1.0.9-LICENSE) and [nghttp2](licenses/nghttp2-1.64.0-COPYING): MIT.
- [stb_image](library/stb_image/LICENSE): MIT or public domain.
- [Mbed TLS](licenses/mbedtls-2.28.8-LICENSE): Apache 2.0 or GPL 2.0 or later.
- [zlib](licenses/zlib-1.3.1-LICENSE): zlib license.

The SDK and compiler runtime notices, full copyright texts and source details are in [NOTICE.md](NOTICE.md) and [licenses/](licenses/).
