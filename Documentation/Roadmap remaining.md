# Roadmap: what is left after 0.3.0

> **Note (0.3.1):** 0.3.0 had problems on real hardware and was reverted. 0.3.1 is the 0.2.2 code again, so the items
> this file describes as done in 0.3.0 are **not** in the current code. They can be re-applied one at a time from the
> 0.3.0 commits (`git log v0.2.2..v0.3.0`), each tested on hardware before the next.

Status of the "System & App Improvement Roadmap" audit (written against v0.2.2). Everything in Phase 1 is fixed in
0.3.0 except one deliberately skipped item (`mvd_first`, see "Needs hardware testing first"). This file lists what is
**not** done and how to do each item. Paths are repository-relative.

None of 0.3.0 has been tested on real hardware yet. Test on both an Old and a New 3DS before building on top of it.

## Do not redo (audit claims that were checked and are wrong)

| Claim | Why no change |
| --- | --- |
| Use-after-pop on `video_mvd_tmp_frames` | `output_buffer<T>` keeps one spare slot, so the decoder can only reach a popped slot after the converter pops the next frame. 0.3.0 adds the missing memory barriers (`source/network_decoder/network_decoder.hpp`). |
| Add `-Wl,--gc-sections` | devkitARM's `3dsx.specs` already passes `--gc-sections`. |
| `reinit_stream()` drops the keyframe | `read_packet()` keeps the keyframe it read (`tmp_packet`). The `test_packet` read from the new demuxer is the duplicate copy and must be consumed. |
| 1024x512 video textures on New 3DS | 480p portrait video is 480x854 and would be cropped. New 3DS stays 1024x1024; Old 3DS uses 512x512 since 0.3.0. |

## Needs hardware testing first

These could crash the system or corrupt playback if wrong. Do each one in its own release and test it on a console.

1. **`mvd_first` timestamp offset** (`NetworkDecoder::mvd_decode`, `source/network_decoder/network_decoder.cpp`).
   On the first packet the frame is discarded, but its PTS stays in `buffered_pts_list`. Before changing anything,
   log the first 10 PTS values the converter receives against the packet PTS values, on a New 3DS.
   - If the discarded frame was this packet's frame: remove the smallest entry from `buffered_pts_list` (under
     `buffered_pts_list_lock`) when the first frame is discarded.
   - If it was a stale frame from the previous video (as the code comment says): leave it as it is.
2. **Reuse one MVD input buffer.** This was tried in 0.1.0 and the `mvd` system process crashed (svcBreak) in 0.2.0,
   together with zero-copy output. If retried, change only the input buffer. Keep it below the MVD work buffer in
   linear memory: allocate it once, right after `mvdstdInit`.
3. **Y2R straight into textures (software decode path).** In `Util_converter_y2r_yuv420p_to_bgr565`
   (`source/network_decoder/converter.cpp`), use `block_alignment = BLOCK_8_BY_8` and receive into the texture of a
   free `present::image[slot]`, row by tile row:
   - `Y2RU_SetReceiving(dst, size, transfer_unit = width * 8 * 2, transfer_gap = (tex_w - width) * 8 * 2)`
   - wait on `Y2RU_GetTransferEndEvent` instead of polling with `usleep(1000)`
   - then `C3D_TexFlush`

   This removes the `malloc`/`free`, the CPU tiling (`tile565`) and the polling. Width must be a multiple of 8. Check
   the picture is not upside down: compare against `tile565`'s output (see `tests/host/test_tile565.cpp`).
4. **Smaller thread stacks** (`DEF_STACKSIZE`, 64 KiB). Lower one thread at a time to 16 KiB: `misc_tasks`,
   `Menu_worker`, `audio_worker`, external font loader. For each, fill the stack with a known pattern at start and
   log the high-water mark after an hour of use. Keep at least 2x headroom.
5. **Late-frame dropping.** Not wanted for now (the owner asked for no frame skipping). If revisited, make it a
   setting that is off by default.

## Phase 2: memory and playback

1. **Bypass the audio filter graph when it is neutral** (`NetworkDecoder::decode_audio_packet`, `network_decoder.cpp`).
   When volume, tempo and pitch are 1.0 and every EQ band is 1.0 (`filter.*_request`), skip
   `filter.push_audio_frame`/`pull_audio_frame` and `swr_convert` straight from the decoded frame. Reuse one output
   buffer (a member `std::vector<u8>`) instead of `realloc` per packet. Rebuild the graph only when a filter value
   changes.
2. **Anchor audio PTS to the decoded frame.** `NetworkDecoderFilterData::pull_audio_frame` computes
   `initial_timestamp + received_frame_num / output_sample_rate * tempo`, so a skipped corrupt packet or a
   livestream gap shifts A/V sync for good.
   - When the input frame has a PTS, re-anchor: store `frame->pts * time_base` and the sample count at that point.
   - Keep the counting only for frames without a PTS.

## Phase 3: network and API

1. **Cap the audio stream cache separately** (`source/network_decoder/network_downloader.cpp`). Add
   `NetworkStream::max_cache_blocks`, set to 8 blocks (2 MiB) for audio-only streams and to `MAX_CACHE_BLOCKS` for
   others, and use it in `set_data()` and in the forward-window computation in `downloader_thread()`.
2. **Pre-size response buffers** (`source/network_decoder/network_io.cpp`).
   - In `curl_receive_headers_callback_func`, parse `Content-Length` and call `res->data.reserve(len)` (cap it at
     4 MiB).
   - Range responses are at most 1 MiB, so this avoids the vector doubling.
3. **Skip the duplicate captions request when signed in** (`youtube_load_video_page`,
   `source/youtube_parser/video.cpp`). When `use_android_vr`, the player response (`results[1]`) already has
   `captions`.
   - Parse `captions.playerCaptionsTracklistRenderer` from it (move the body of `parse_captions` into a function that
     takes an `RJson`).
   - Add `make_captions_request` to the batch only when not authenticated.
4. **OAuth expiry and retry on 401** (`source/oauth/oauth.cpp`).
   - Store `expires_in` from the token response as an absolute `osGetTime()` deadline, and save it in the token file.
   - Add `ensure_fresh_token()`: refresh when less than 5 minutes are left. Call it before authenticated requests in
     `video.cpp`, `search.cpp` and `home.cpp`.
   - On HTTP 401, refresh once and retry the request once.
   - Remove the unconditional refresh on every Home visit.
5. **Guard number parsing.** There are 4 `stoi`/`stoll`/`stof` calls in `source/youtube_parser/*.cpp`; `grep -n "sto[ilf]"`
   finds them. Exceptions are off (`-fno-exceptions`), so a bad string aborts the app. Use `strtol`/`strtoll`/`strtof`
   with an end-pointer check and a default.
6. **Captions without `<s>` tags** (`video.cpp`, the timed-text parser near the `"<p "` loop). When a `<p>` has no
   `<s ...>` children, use the text between `<p ...>` and `</p>` (entity-decoded) as one segment. Also accept the
   older `<text start= dur=>` format.

## Phase 4: interface

1. **Cache text measurement on hot paths.** `modern::ellipsize()` and `modern::wrap()` measure text quadratically and
   run every frame in:
   - `shell::nav_draw`, `shell::status_bar` and `draw_hero` (`source/ui/shell.cpp`)
   - `video_draw_playing_bar` (`source/scenes/video_player.cpp`)
   - `Tab2View` (`source/ui/views/tab2.hpp`)
   - `ThemePickerView` (`source/ui/views/theme_picker.hpp`)

   Add a small cache keyed by (text, max width, font size) that holds the ellipsized string. Clear it when the
   language or theme changes. A 64-entry map is enough.
2. **Thumbnail priorities only on change.** `VerticalListView::update_()` (`source/ui/views/vertical_list.cpp`)
   rebuilds `std::set`s and calls `dynamic_cast` every frame. Recompute only when the scroll offset or the item list
   changed (keep the last offset and an item-count/version number). In `video_player.cpp`, skip the comment thumbnail
   culling while the Comments sheet is closed.
3. **No 60 FPS redraw on static dialogs.** Find where `CONFIRM_EXIT`, the You sheet and delete confirmations set
   `var_need_refresh = true` unconditionally (`grep -n "var_need_refresh = true" source/ui/shell.cpp
   source/scenes/*.cpp`). Set it only on input, animation or state changes.
4. **D-pad and Circle-Pad navigation.**
   - Add key repeat to `cue::update()` (`source/ui/views/cue.hpp`): first repeat after 400 ms, then every 80 ms.
   - Keep the cue on screen while scrolling with the Circle-Pad by syncing with `cue_owner`.
   - In `VideoPlayer_draw`, stop Left/Right and A from reaching seek/pause while a sheet is open: check the sheet state
     before the playback key handling.
   - Add cue navigation to Settings (`setting_menu.cpp`), About (`about.cpp`) and the player sheets, and Circle-Pad
     scrolling to the You sheet (`shell.cpp`).
5. **One toast, modern spinner, Search retry.**
   - Toasts: `shell::toast()` (`source/ui/shell.hpp`) is the target. Move the other toast implementations in
     `overlay.cpp`, `search.cpp`, `setting_menu.cpp`, `downloads.cpp` and `liked_videos.cpp` onto it.
   - Spinner and scrollbar: replace the square-dot spinner and the scrollbar in `ScrollView`
     (`source/ui/views/scroll.cpp`) with `modern::ring` and `modern::pill`.
   - Search: show a spinner while loading, and a Retry pill on error that re-queues the search task
     (`source/scenes/search.cpp`).

## Phase 5: storage, updater, architecture, tests

1. **Downloads** (`source/downloads/`).
   - **Resume:** when a `.part` file exists, open it for append and request `Range: bytes=<size>-` instead of
     truncating (`download_transfer.cpp`). Verify the final size against the expected length.
   - **Backoff:** retry a chunk after 1, 2, 4 and 8 s.
   - **Error race:** make `PosixFs::err` `thread_local` (it is shared between threads).
   - **Small files:** use the 64 KiB `setvbuf` (`download_store.cpp:342`) only for media files, not `meta.txt`.
   - **Thumbnails:** prune `ThumbCache` files whose item no longer exists, at startup.
   - **Queue:** a FIFO of up to 5 pending downloads in `download_manager.cpp`.
   - **Atomic saves:** `AtomicFileIO::save()` should `fsync` the temp file before `rename`. Use it for `settings.txt`
     (`source/data_io/settings.cpp`) and the OAuth token file (`oauth.cpp::save_tokens`).
2. **Updater** (`source/updater/update_core.cpp`, `update_app.cpp`, `update_net.cpp`).
   - **Hash passes:** the CIA is hashed while it downloads, then twice more around the install. Keep the hash computed
     while streaming, and one verification pass right before the install, which must stay. Drop the other two. Keep
     every check that runs before the install starts.
   - **Connections:** reuse one `CURL *` for the metadata, SHA256SUMS and CIA requests.
   - **Install writes:** write the install in 256 KiB chunks without `FS_WRITE_FLUSH` on each one, and flush once at
     the end.
   - Run `tests/host` for the updater after the change. Add a suite if none exists (see 4).
3. **Split `source/scenes/video_player.cpp`** (more than 4,400 lines).
   - Move code into these files under `source/scenes/video_player/`:
     - `playback_threads.cpp`: the decode thread, convert thread and audio worker
     - `player_ui.cpp`: the deck and the sheets
     - `player_state.hpp`: the shared globals
   - Then add a `Scene` interface (`init`, `suspend`, `resume`, `exit`, `draw`) in `source/scene_switcher.hpp` and
     replace the per-scene switch statements in `scene_switcher.cpp`.
   - Do it as pure moves first (no behaviour change), in separate commits.
4. **More host tests** (`tests/host/`, run in the `host-tests` job of `.github/workflows/build.yml`). Add suites for:
   - `source/updater/update_core.cpp`: tag parsing, the asset checks, SHA256SUMS parsing and the CIA header checks
   - `source/downloads/download_transfer.cpp` and `download_manager.cpp`
   - `source/network_decoder/playback_diag.cpp`: `decide_next_packet`
   - `source/system/heap_split.hpp`: the `split()` arithmetic
   - `source/util/activity_gate.hpp`
   - `source/youtube_parser`: saved JSON fixtures for the video, search and home responses

   Build each with `-fsanitize=address,undefined` like the existing ones.

## Known test environment note

`tests/host/run_data_root.sh` reports 6 failures (`root_unlistable`, `subdir_unlistable`) when run as root, because
root ignores the permission denial those cases rely on. They pass on the GitHub runner, which is not root.
