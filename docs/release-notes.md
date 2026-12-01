## Glasstube 0.3.2

A fork of [OpenTube](https://github.com/krsvc/OpenTube) v0.16.2, which is a fork of [FourthTube](https://github.com/erievs/FourthTube).

### Install with FBI
Open **Remote Install > Scan QR Code** in FBI and scan this code (also attached as `install-qr.png`), or download `Glasstube.cia` and install it from the SD card.

![Scan in FBI to install Glasstube](https://raw.githubusercontent.com/anon-uk/Glasstube3DS/v0.3.2/docs/images/install-qr.png)

Glasstube installs as its own title (`000400000BF7A300`) next to FourthTube and OpenTube. On first start it copies an existing OpenTube data folder (`/3ds/opentube/`) once into `/3ds/Glasstube/`. The OpenTube folder is only read, never changed.

### Fixed in 0.3.2
- **Broken audio since 0.2.2:** the audio decoder reported its buffer size in total bytes, but the speaker code expects bytes per channel. For stereo it read past the end of each buffer and played every chunk as half sound, half garbage. This is the only code change from 0.3.1.

### 0.3.1: back to 0.2.2
0.3.0 had problems on real hardware, so all of its changes are reverted. **0.3.1 is the same code as 0.2.2**; only the version number is higher, so the in-app updater offers it to anyone on 0.3.0. If you are on 0.2.2, you don't need to update.

### Fixed in 0.2.2
- **Random playback stops, reloads, and cache-eviction crashes:** reading a block evicted between the availability check and the read now waits for re-download instead of hitting an abort or reporting a false EOF; transient HTTP errors (`408`/`425`/`429`/`5xx`) and size mismatches now retry with backoff; periodic demuxer reinits retry instead of failing playback on the first hiccup; Old 3DS range requests are capped to 512 KiB.
- **FFmpeg & MVD decoder stability:** audio decoding now drains the codec and `atempo`/EQ filter graph completely per packet, handles `EAGAIN` and corrupt packets cleanly, and checks allocation/resample errors; software video retains packets on `EAGAIN`; MVD validates SPS/PPS extradata bounds before allocating the input buffer and skips empty packets.
- **Threading, GPU frame presenter, and texture upload:** the 3-slot frame presenter now keeps the GPU's active slot reserved across seeks/resets until the next vsync; audio worker fixes a livestream timestamp race, uses atomic generation tracking, and avoids hanging on HOME suspend while paused; RGB565 tiled texture upload now copies partial trailing tiles for non-multiple-of-8 widths.

### Fixed in 0.2.1
- **Crash in the system video decoder (`mvd` process) during playback on New 3DS.** 0.1.0 and 0.2.0 had the hardware decoder write into many frame buffers high in linear memory and reuse one input buffer. Both changes are reverted to OpenTube's proven setup: one decoder output buffer copied into the queue, and an input buffer allocated per packet. The added checks stay (a failed input allocation is reported instead of crashing, and corrupt NAL lengths are rejected).

### Changes since 0.1.0
- **Smoother video:** frames are uploaded up to 45 ms early into three texture slots, and each one is shown at the vsync that matches the audio clock. Before, a 30 fps frame stayed on screen for an uneven 1 to 3 vsyncs, which looked like judder, and fast frame bursts could overwrite a texture the GPU was still drawing. No frames are skipped.
- **Faster streaming:** up to 1 MiB (4 blocks) per range request instead of 256 KiB, so far fewer round trips. Network errors are retried 3 times with backoff (0.3, 0.6 and 1.2 s) instead of once immediately, so a short Wi-Fi drop no longer stops playback.
- **Faster video page loads:** captions and dislike counts are now requested in parallel with the page instead of one after the other.
- **Smoother menus on New 3DS:** thumbnail decoding and page loading run on core 2 instead of sharing core 0 with the interface.
- 720p is removed. 480p is the highest quality.

### Since OpenTube 0.16.2 (from 0.1.0)
- Faster GPU upload of video frames.
- Audio decoding on its own thread. Frame upload and audio run on core 3 of the New 3DS.
- Material 3 Expressive themes: M3 Dark (default) and M3 Light.
- Hardware decoder input checked and reused. Playback starts with fewer queued frames when memory is short, instead of failing.

Not yet tested on real hardware. Please report problems with your console model and the video ID.
