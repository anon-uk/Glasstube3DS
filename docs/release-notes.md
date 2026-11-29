## Glasstube 0.1.0

First Glasstube release: a fork of [OpenTube](https://github.com/krsvc/OpenTube) v0.16.2, which is a fork of [FourthTube](https://github.com/erievs/FourthTube).

### Install with FBI
Open **Remote Install > Scan QR Code** in FBI and scan this code (also attached as `install-qr.png`), or download `Glasstube.cia` and install it from the SD card.

![Scan in FBI to install Glasstube](https://raw.githubusercontent.com/anon-uk/Glasstube3DS/v0.1.0/docs/images/install-qr.png)

Glasstube installs as its own title (`000400000BF7A300`) next to FourthTube and OpenTube. On first start it copies an existing OpenTube data folder (`/3ds/opentube/`) once into `/3ds/Glasstube/`. The OpenTube folder is only read, never changed.

### Changes since OpenTube 0.16.2
- **720p on New 3DS (experimental):** uses the hardware decoder. Frames wider than 1024 px are split across two textures. The New 3DS hardware decoder is reported to reach about 20 fps at 720p, so 720p may not keep a full 30 fps. 480p is the recommended quality.
- **Faster video upload:** frames are copied into GPU textures one 8x8 tile at a time, instead of through a function call every two pixels.
- **Zero-copy hardware decoding:** decoded frames are written straight into the playback queue when memory allows, which removes a full-frame copy per frame.
- **Core 3 for frame upload on New 3DS:** keeps core 0 free for the interface and network.
- **Audio on its own thread:** AAC decoding, tempo/equalizer and resampling run on a separate thread (core 3 on New 3DS, core 0 on Old 3DS). The decode thread now only feeds the video decoder.
- **Picture fixes:** the decoder's padding columns are no longer stretched into the picture. The top row of the video is correct (the old code repeated row 1).
- **Stability:** the hardware decoder's input buffer is reused and checked (no unchecked allocation per frame). Corrupt NAL lengths are rejected. If memory is short, playback starts with fewer queued frames instead of failing.
- **Material 3 Expressive themes:** M3 Dark (the new default) and M3 Light, with rounder shapes. The OpenTube themes are still available.
- New icon and banner. The updater checks this repository's releases.

Not yet tested on real hardware. Please report problems with your console model and the video ID.
