## Glasstube 0.3.4

A fork of [OpenTube](https://github.com/krsvc/OpenTube) v0.16.2, which is a fork of [FourthTube](https://github.com/erievs/FourthTube).

### Install with FBI
Open **Remote Install > Scan QR Code** in FBI and scan this code (also attached as `install-qr.png`), or download `Glasstube.cia` and install it from the SD card.

![Scan in FBI to install Glasstube](https://raw.githubusercontent.com/anon-uk/Glasstube3DS/v0.3.4/docs/images/install-qr.png)

Glasstube installs as its own title (`000400000BF7A300`) next to FourthTube and OpenTube. On first start it copies an existing OpenTube data folder (`/3ds/opentube/`) once into `/3ds/Glasstube/`. The OpenTube folder is only read, never changed.

### 0.3.4

- **Streaming:** Playback fills its buffer ahead of the current position. Seeking can still cancel an obsolete request. An incomplete first response is retried before playback starts, and audio can keep downloading while video waits to retry.
- **Sign-in:** Fixed a hang in the shared login request handler. Access tokens now refresh as they near expiry.
- **Captions:** Signed-in playback reads caption tracks from the video response. Captions also support older timed-text responses and lines without word timings.
- **Memory and interface:** Audio-only streams use a smaller cache. Idle sheets redraw on input or animation, and lists update thumbnail priorities when the visible range changes.

If you already have the CIA installed, check **Settings > Update**. Homebrew Launcher users can replace `Glasstube.3dsx` manually.

### 0.3.3
Brings back the 0.3.0 changes (reverted in 0.3.1), now with the audio fix from 0.3.2:
- **Audio:** the decoder reported its buffer size in total bytes instead of bytes per channel, so stereo sound was half garbage. This was the audio breakage in 0.2.2 and 0.3.0.
- **Startup:** instead of a full "Connecting to Wi-Fi" screen, a small Material 3 Expressive loading indicator spins in the top-left corner of the top screen while Wi-Fi connects. Press B to skip the wait.

### From 0.3.0 (included again)
Fixes from a full code audit.

**Crashes, leaks and races**
- Every network request leaked its header list; it is now freed.
- FFmpeg's worker threads were created detached but joined afterwards, a use-after-free. They are now joinable. `pthread_once` could also run its setup twice.
- A failed livestream fragment leaked its demuxer, and a lock was released without being held.
- Thumbnail lookups and the session-list registry are now locked; a freed OAuth session list is no longer touched at exit.
- Smaller fixes:
  - an out-of-memory texture path no longer crashes
  - an out-of-bounds read in the on-screen log is fixed
  - CPU-limit removal is guarded
  - the previous touch Y position used the X value
  - the stream-info error check tested the wrong value

**Audio**
- 48 kHz audio played about 8.8% too fast and mono was fed as stereo. The filter now outputs at the stream's own rate and layout.
- Audio buffers are flushed from the CPU cache before the DSP reads them. Their timestamps are set before queueing, and buffers are reused instead of reallocated each time.
- The last 1 to 2 seconds of a video are no longer cut off at the end (autoplay, loop).

**Network, loading and seeking**
- An in-flight download is dropped when you seek away from it.
- Seeking can step back up to 10 s to find a keyframe (was 3 s), and the video thread no longer holds a seek up for up to 100 ms.
- Video pages load faster:
  - visitor data is cached for 30 minutes instead of fetched before every video
  - request templates no longer compile regular expressions (about 24 per video load)
- When signed in, a video with no playable stream now retries with the other client, as unplayable videos already did.
- Searches with quotes or backslashes work, and unknown result types no longer fail the whole search.

**Security**
- Sign-in traffic (token requests and requests carrying your login) now verifies Google's certificate against bundled Google Trust Services roots.
- The saved login file uses a fresh random encryption IV each time it is saved. Older files still load.

**Interface**
- Startup no longer shows up to 22 s of black screen while Wi-Fi connects (see the loading indicator above).
- Thumbnails appear as soon as they load, including in Downloads.
- The theme picker is a 3 x 2 grid, so names are no longer cut off.

**Memory and build**
- Old 3DS video textures use 1.5 MiB instead of 6 MiB.
- The unused file explorer thread is no longer started.
- Watch history keeps video lengths.
- CI runs the host tests with AddressSanitizer and UBSan before building, and the binary checks always run.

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
