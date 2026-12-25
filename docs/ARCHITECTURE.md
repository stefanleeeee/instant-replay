# Architecture

A map of the code for people who want to change it. User-facing behaviour is in [README.md](../README.md). Planned work is in [TODO.md](TODO.md).

## At a glance

Instant Replay is one Win32 executable. It keeps the last N seconds of the screen and sound in RAM as **compressed packets** and writes an MP4 or MKV file on demand.

```
DXGI Desktop Duplication ──► colour conversion ──► hardware encoder ──► packets ┐
     (Screen)                 (GPU or CPU)          NVENC / AMF / QSV          │
                                                                               ├─► History (RAM) ──► writer thread ──► .mp4/.mkv
WASAPI loopback / mic / per-process loopback ──► rings ──► mixer ──► AAC ──────┘
     (audio thread)                                (capture thread)
```

## Source layout

The program is a **single translation unit**. `src/main.cpp` includes the `.inc` files at fixed points. Each one uses what is declared above it, so **the include order matters**.

| File | Contents |
|---|---|
| `src/main.cpp` | Globals, INI helpers (`get`, `num`, `yes`), `check()`, `Com<T>`, `us()`. `Screen` (capture), `Ring`/`Input`/`Feed` (audio sources), `AudioCapture` (chooses what they record), `Codec`, `Job` (muxing a clip), `History` (the RAM buffer), `record()` (capture loop), `worker()` (restart loop), the tray window procedure, `wWinMain` and the test modes. |
| `src/profile.inc` | Capture-loop profiler core: `Stage`, `LoopStats`, `Profiler prof`, `Span`. Included right after `us()`. |
| `src/process_audio.inc` | Process tree lookup (`processTree`) and per-process loopback activation (`processClient`, `ActivateAudioInterfaceAsync`). The interfaces are declared by hand because older MinGW headers lack them. |
| `src/sessions.inc` | `AppSessions`: the `other` track for four and five tracks and the second application. Groups audio sessions, silent ones included, by process tree; `SessionWatch` reports new ones. |
| `src/cursor.inc` | `Cursor`: draws the mouse pointer on the captured image with a small shader, for all three shape types Windows delivers. |
| `src/video.inc` | `VideoPath`: picks an encoder, opens it and sets up the frame route (D3D11, QSV mapping or CPU `swscale`). Encoder names `engines[]`, `formats[]`. Pipeline depth `Pipeline`. |
| `src/sampler.inc` | Optional profiler thread (`[Diagnostics] Profile=true`): PDH GPU engine load, NVML PCIe throughput, CSV output, the diagnostics summary. |
| `src/ui.inc` | Language (`tr`), hotkeys, startup shortcut, settings helpers, `vramMB`, `sampleStats`, the diagnostics dialog. |
| `src/settings.inc` | The settings dialog procedure. Reads and writes `config.ini`. |
| `src/labels.inc` | English captions for dialog controls, by control ID. The dialog itself (`settings.rc`) is in Russian. |
| `src/settings.rc`, `src/*.ico`, `src/version.rc.in` | Dialog template, tray icons (1 recording, 2 idle, 3 error), version resource filled by CMake. |
| `config.ini` | Factory settings. Shipped in the ZIP and compared by `tools/check-release.ps1`. |

## Threads

| Thread | Started by | Job |
|---|---|---|
| UI (main) | `wWinMain` | Tray icon, hotkeys, settings and diagnostics dialogs. COM STA. Timer 43 refreshes stats every second. |
| Capture | `toggle()` → `worker()` | `record()`: frame pacing, capture, conversion, audio mixing and AAC, `History`. Restarts `record()` after errors. MMCSS task "Capture", COM MTA. |
| Video encoder | `VideoEncoder` in `record()` | `avcodec_send_frame` and `receive_packet` for video, from a queue of 2 frames. Errors are rethrown on the capture thread. MMCSS task "Capture". |
| Audio finder | `AudioCapture::start` in `record()` | Finds the selected applications and the other programs every 2 s and when Windows reports a new session. Sets the target of every `Feed`. Not started in test modes. |
| Audio feeds | `Feed::start`, one per source | Opens one WASAPI client and polls it every 5 ms into its `Ring`. MMCSS task "Audio". |
| Writer | `wWinMain` | Takes snapshots from `jobs` and muxes them into files (`Job::write`). At most 3 saves are queued. |
| Profiler sampler | `startProfiler()` | Only with `Profile=true`. Once a second: PDH, NVML, CSV row. |

Shared state is mostly global atomics at the top of `main.cpp`: `live`, `mic`, `saves`, `pending`, `frames`, `drops`, `sound`, `boost`, `err`, and `aw`/`ah` (the capture size). The capture thread talks to the UI with `PostMessage`:

| Message | Meaning |
|---|---|
| `WM_APP + 1` | Tray icon callback |
| `WM_APP + 2` | Save finished (`wParam` = success) |
| `WM_APP + 3` | Capture failed three times in a row |
| `WM_APP + 4` | Error cleared, refresh the tooltip |
| `WM_APP + 5` | Sent from outside: `[Audio] Application` or `RecordOther` was edited, read them again |

Hotkeys 1–3 and tray menu items share `WM_COMMAND` IDs: 1 save, 2 start/stop, 3 microphone, 4 settings, 5 record `other`, 6 diagnostics, 7 exit, 8 open folder.

## The capture loop (`record`)

Every iteration:

1. **Pacing.** Sleep until the tick for the configured FPS. Late ticks are encoded back to back, so timestamps stay contiguous and the file has a constant frame rate. Editors such as Kdenlive treat even one missing frame as variable frame rate. Only a stall longer than a quarter of a second skips ticks; those are counted in `drops`, and the profiler counts catch-up frames as `late`.
2. **Capture.** `Screen::read` calls `AcquireNextFrame(0)`. With no new image the previous frame is encoded again, so output stays at a constant frame rate. A new image is copied into `Screen::image` and released at once, then `Cursor` draws the pointer there: Windows delivers it apart from the image. The pixels below the pointer are kept, because it can move without a new image. A pointer hidden by a game is not drawn.
   With `AspectRatioMode=Auto` the video has the size from `fullScreenSize`; when the display mode differs, `Screen::process` stretches the frame on the display adapter, on every route. See [CUSTOM-RESOLUTION.md](CUSTOM-RESOLUTION.md).
3. **Route** (chosen once in `VideoPath::init`):
   - **D3D11.** The display adapter matches the encoder (NVIDIA + NVENC, AMD + AMF, Intel + QSV). The frame is copied, or converted to NV12 by `ID3D11VideoProcessor` (AMF, QSV), into the encoder's pool without leaving the GPU. For QSV, the D3D11 pool is mapped into a derived QSV pool (`av_hwframe_map`).
   - **System memory.** Any other case, or `[Capture] ForceSystemMemory=true`. The frame is copied into one of three staging textures and mapped one call later, so `Map` does not wait for the GPU. NVENC and AMF receive BGRA; QSV receives NV12 from `swscale`.
4. **Hand-off.** `VideoPath::produce` makes a frame that owns its data: a reference to the pool texture (D3D11), a QSV mapping, or a copy from the mapped staging texture into a pooled buffer (`FramePool`, after `swscale` for QSV). `VideoEncoder::push` queues it; the capture thread blocks only when 2 frames are already waiting. The encoder thread encodes. NVENC and QSV hold `Pipeline` (3) frames; AMF holds up to 16 by default. The D3D11 device is multithread-protected because both threads use the immediate context.
5. **Audio.** Runs `AudioDelay` (0.2 s) behind the video, when every source has delivered. For every 1024 samples due, read the block for that moment from each `Ring`, mix the tracks (1, 2, 3, 4 or 5 tracks; see `record`) and encode AAC. Audio packets wait in `audioPending`.
6. **Collect.** Finished video packets are moved into `History`. A clip starts on the first video keyframe; the GOP is one second. Audio packets never go in before the video has reached their time, so `trim` does not discard audio that belongs after a keyframe. A save waits for the sound of the requested frame and leaves out the later frames.
7. **Buffer.** `History::trim` drops whole GOPs older than the duration or above the memory cap. `History::save` copies the packet lists (reference-counted) and queues a job for the writer.

`History` holds a list of clips (`Job`). A new clip starts after every restart, for example on a resolution change. The writer joins clips into one file. For H.264 in MP4 with several clips, it uses `avc3` and in-band parameter sets.

## Audio timing

- `Ring` holds sound by position: QPC time in 1/48000 s, from the time stamps of `GetBuffer`. All tracks are read for the same moment, so an underrun leaves silence in place and does not move the rest.
- Process loopback labels a sound 12-26 ms later than endpoint loopback; `ProcessLag` removes the middle of it. The rest, up to about 5 ms in tests, depends on when the client was opened.
- `Input::place` joins packets. Beyond 2 ms of difference (clock drift) it stretches a packet by one sample; beyond 5 ms it treats the difference as lost sound.
- Process loopback drops 10 ms blocks when it is not read in time, hence one thread per source.
- "Everything except a process" loopback is not used: Windows interrupts it for up to 60 ms whenever any program starts or stops playing.

## Errors and logging

- `check(hr)` throws the HRESULT as `long`. Most failures in `record()` end up in `worker()`. It saves what is buffered, logs, and retries after 0.2 s, or after 2 s once three attempts have failed. After three failures the tray shows an error.
- `thread_local const char *stage` names the current step. `eventLog` appends it to `InstantReplay.log` next to the EXE. The log restarts at 256 KiB.
- The diagnostics dialog shows the route, encoder, FPS, CPU, RAM, VRAM, drops, buffer, audio sources, scheduling boosts and the profiler summary. It can export a report without names or paths.

## Profiler

- **Always on, cheap.** `Span` timers around each stage of the loop (`handoff` is time waiting for room in the encoder queue); encoder thread time per frame; bytes moved GPU→RAM, RAM→GPU and inside VRAM, and encoded bytes; capture thread CPU time. Published once a second as `prof.last`.
- **`[Diagnostics] Profile=true`** (needs a restart). Adds PDH `GPU Engine` load per engine type (this process and all processes), NVML PCIe throughput on NVIDIA, and one CSV row per second in `InstantReplay-profile.csv`.
- Byte counts are what the program asks for, not bus measurements. NVML gives real PCIe numbers for the whole device. Each NVML value is a 20 ms sample, so it is noisy.

## Settings

`config.ini` next to the EXE. It is read with `GetPrivateProfileString` when needed, so most changes apply on the next capture start. `AudioChoice` (`[Audio] Application`, `RecordOther`) applies at once: the UI increases `audioVersion`, the audio finder retargets the feeds and `record` notes the new track titles in the clip. Saving the dialog restarts capture only if another capture setting changed. The settings dialog writes only the keys it shows. Debug-only keys:

| Key | Effect |
|---|---|
| `[Capture] ForceSystemMemory` | Always use the system-memory route |
| `[Diagnostics] Profile` | Start the profiler sampler and the CSV |

Write INI files without a BOM. With a BOM the first section is not found.

## Build and test

- `tools/bootstrap.ps1` downloads hash-pinned LLVM-MinGW, Ninja and shared FFmpeg into `build/` and `third_party/`.
- `build_release.ps1 [Release|Debug]` configures, builds, installs into `build/package<Mode>` and, for Release, refreshes `dist/InstantReplay` and the ZIP. Close a running copy from `dist` first.
- For a quick compile only: `cmake --build build/Release` with `build/llvm*/bin` and `build` on `PATH`.
- `tools/check-release.ps1` checks the ZIP contents, the factory `config.ini` and the SHA-256.
- CI (`.github/workflows/windows.yml`) runs the same three scripts on pull requests and `main`. Version tags create a draft release.

Test modes (run from a disposable folder with the DLLs and `config.ini`):

| Argument | What it does |
|---|---|
| `--segment-test` | Short synthetic capture with simulated mode changes. Writes a clip to `test/` |
| `--test` | 121 s synthetic capture, saves at 3 s, 4 s and the end |
| `--cycle-test` | Starts and stops capture three times |
| `--gpu-test` | Opens the D3D11 encoder route and encodes 40 frames, plain and stretched, and checks the stretched pixels and the pointer (exit 3 if the route is not available, 5 if the stretched pixels are wrong, 6-11 for the pointer) |
| `--display-test` | Opens the selected display three times |
| `--audio-test` | Captures this process's own loopback while playing `tone.wav` |
| `--probe` | Checks a real screen pixel and system audio (shows a small white window and beeps) |
| `--settings-test`, `--preview-en`, `--preview-ru` | Settings dialog checks and screenshots |
| `--hotkey-test` | Starts the tray app in test mode and exits after 5 s |

Synthetic modes (`testing`) skip the audio thread and real capture. Changes to WASAPI or DXGI need a run of the real app.

## Conventions

- C++20, Win32 and COM without frameworks. `Com<T>` is the minimal COM pointer. FFmpeg objects are freed explicitly or with small RAII holders.
- Code, comments and commit messages are in English. The UI has Russian and English strings through `tr(ru, en)` and `labels.inc`.
- Keep the capture thread free of blocking calls: no waits on devices, file I/O or process snapshots.
