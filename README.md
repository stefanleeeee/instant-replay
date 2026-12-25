# Instant Replay

[Русская версия](README.ru.md) · [Build notices](THIRD_PARTY.md)

A portable Windows 11 x64 tray recorder. Keep the last few minutes of a display in RAM and save a clip without stopping capture. No account, game injection or background recording service. A supported hardware encoder is required.

![English settings with the light theme](docs/settings-en.png)

## Use

Extract the complete portable ZIP into a writable folder. Run **InstantReplay.exe** and click its tray icon. On first launch recording and the microphone are off. Recording covers the whole display, including notifications and private windows.

| Default | Action |
|---|---|
| Ctrl+Alt+F9 | Start replay or stop and clear the unsaved buffer |
| Ctrl+Alt+F10 | Save the available replay to `%USERPROFILE%\Videos\Replays` |
| Ctrl+Alt+F8 | Toggle microphone capture for this session |

Select **Настройки → Язык → English → Сохранить** to switch languages. To rebind a shortcut, focus its box and press a modified letter, number or function key. Saving settings during capture requires confirmation and clears the buffer. The tray shows idle (grey), capturing (green) or error (red). Hover for buffer usage. Diagnostics can export a local report without names or paths.

## Recording

- DXGI Desktop Duplication, D3D11 and WASAPI. Default 120 s at 60 FPS, 25 Mbps. Actual length is limited by available history, keyframes and the memory cap. The RAM estimate covers compressed data. Saves can hold older packets until the writer finishes.
- Auto tries NVENC, AMF then Intel Quick Sync. Codec selection is explicit. H.264 is the compatibility default. HEVC and AV1 require matching hardware and drivers. No software video encoder fallback. Performance, Balanced and Quality use 15, 25 and 40 Mbps. Custom permits 15–50 Mbps.
- Matching adapters can use a D3D11 texture path. AMD, and Quick Sync on an Intel display adapter, use GPU colour conversion. Cross-adapter capture may pass through system memory. Quick Sync falls back to CPU colour conversion to NV12 at the original size when the display is on another adapter. No guarantee of zero-copy or specific game FPS.
- MP4 or MKV with AAC stereo. Select a mix, separate system and mic, all three, or `mix` / `app-1` / `other` / `mic-1`. For the last mode, enable system sound and choose the program in the settings or in the tray menu: the list shows running programs with a window, and any other `.exe` name can be typed in the settings. Uses [Windows process loopback](https://learn.microsoft.com/en-us/windows/win32/api/audioclientactivationparams/ns-audioclientactivationparams-audioclient_process_loopback_params). The target and its child processes are isolated. The five-track option isolates two programs. It records `mix`, `app-1`, `app-2`, `other` and `mic-1`; In both modes `other` collects every program with an audio session on the default playback endpoint. The first moments of a program that has just been started may be missing there. Protected streams, system sounds without a process ID and apps on other outputs may be absent from that track. Multiple independent instances may require a different target. A missing target leaves the app track silent. Programs can be changed and `other` switched off while recording, without clearing the buffer. With `other` off its track is silent and the other programs are not captured, which saves CPU time; `mix` still has everything. Mute `mix` when editing individual tracks. Application tracks carry the program name as their title. The names are described in [AUDIO-CONTRACT.md](AUDIO-CONTRACT.md).
- The mouse pointer is recorded whenever it is visible on the captured display.
- **Stretch games to the full screen** keeps the video at the size of the screen when a game changes the resolution, for example to 1080×1080, and stretches the picture to fill it. When off, the video follows the resolution of the game. Resolution changes briefly interrupt capture. Mixed-resolution H.264 clips use in-band parameter sets. Some editors expect constant dimensions. Save before switching displays if required by your editor. HEVC and AV1 playback depends on your player.
- Optional sign-in startup creates a per-user shortcut. Disable before moving the folder. Capture on launch is a separate option.
- Diagnostics show how the capture loop spent the last second (milliseconds per stage) and estimated bus traffic. Set `Profile=true` under `[Diagnostics]` in `config.ini` and restart to also sample GPU engine load (this process and all processes) and, on NVIDIA, device-wide PCIe throughput. Each second appends a row to `InstantReplay-profile.csv` next to the EXE. The file restarts at 32 MiB. `ForceSystemMemory=true` under `[Capture]` always uses the system-memory route, for comparison.

## Build locally

The code map is in [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md), planned work in [docs/TODO.md](docs/TODO.md).

Windows x64 with PowerShell 7, CMake 3.22+, curl and tar. Run from the repository root.

```powershell
./tools/bootstrap.ps1
./build_release.ps1
./tools/check-release.ps1
```

Bootstrap downloads hash-pinned LLVM-MinGW, Ninja and shared FFmpeg development files into ignored project folders. Archived third-party builds can expire. Verify any replacement archive and update hashes and license notices together. Close the running copy before rebuilding. The portable ZIP gets factory settings. The local installation retains its INI.

Use `./build_release.ps1 Debug` for a debug build. Run `InstantReplay.exe --segment-test` from a disposable working directory with a supported GPU to generate a short synthetic clip under `test`. No private display or microphone content is used by this test.

## Releases

CMake defines the product version. GitHub Actions checks Windows builds on pull requests, main and manual dispatch. A matching version tag such as `v1.0.0` prepares a **draft** with ZIP and SHA-256. Review hardware support and corresponding third-party source availability before publishing. No telemetry or automatic updates.

MIT for original project code and icons. See [third-party notices](THIRD_PARTY.md) for library licenses.

