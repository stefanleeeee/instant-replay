# TODO

Planned and pending work. The code map is in [ARCHITECTURE.md](ARCHITECTURE.md). Tick an item off in the same commit that completes it.

## Verification of `dev`

Items that have been built but not run on the hardware they target.

- [ ] Quick Sync D3D11 route on an Intel display adapter: diagnostics should show `DXGI → D3D11 → QSV`. If capture keeps failing in `av_hwframe_get_buffer`, the fixed pool (`PoolSize` in `video.inc`) is too small.
- [ ] Encoder thread: `handoff_ms` should stay near zero and `encode` time move to `encoder_busy_ms`. Check A/V sync in saved clips on every encoder.
- [ ] Encoder pipelining (`Pipeline = 3`): compare `encode_ms` and `encode_max_ms` in the profile CSV with the previous run (125–470 ms/s on the NVENC D3D11 route).
- [ ] AMF on the D3D11 and system-memory routes after the latest changes.
- [ ] Hybrid laptop (AMD iGPU + NVIDIA dGPU): AMF on the iGPU against NVENC through system memory, with the profiler on.
- [ ] Catch-up pacing: new clips should show `avg_frame_rate` equal to `r_frame_rate` in `ffprobe` and import into Kdenlive without the variable frame rate prompt. Check `late_frames` in the profile CSV.
- [ ] 4K at 60 FPS on the system-memory route: the BGRA upload took about 8 ms per frame at 2560×1080 and may not fit a frame interval at 4K.

## Performance

- [x] **Encoder on its own thread.** Capture and encoding overlap; the BGRA upload on the system-memory route runs on the encoder thread.
- [ ] **Skip the staging copy on the system-memory route.** `produce` copies the mapped staging texture into a pooled buffer (estimated at about 1 ms at 2560×1080; see `convert_ms`) so the mapping can be released. Handing the mapping itself to the encoder thread would need more staging textures and Unmap from that thread.
- [ ] **Cache video processor output views** per pool texture and slice. `Screen::transfer` creates one per frame on the AMF and QSV routes.
- [ ] **High-resolution waitable timer** (`CREATE_WAITABLE_TIMER_HIGH_RESOLUTION`) instead of `sleep_for` with `timeBeginPeriod(1)`.
- [ ] **Faster upload on the system-memory route:** upload into a D3D11 texture on the encoder's adapter, or share a cross-adapter texture, instead of FFmpeg copying BGRA in `send_frame`.
- [ ] Event-driven WASAPI capture (`AUDCLNT_STREAMFLAGS_EVENTCALLBACK`) instead of polling every 5 ms.

## Profiler

- [ ] **AMD and Intel support.** Split PDH GPU engine load per adapter (instance names carry `luid_…`). Today the maximum over all adapters is taken, which mixes iGPU and dGPU. Load vendor telemetry dynamically, as with NVML: AMD ADLX, Intel Level Zero or IGCL.
- [ ] Name the capture adapter and the encode adapter in the CSV and the diagnostics.
- [ ] GPU timestamp queries (`D3D11_QUERY_TIMESTAMP`) around the copy and video processor work, to get GPU milliseconds per frame rather than engine percentages.
- [ ] Average several NVML samples per second; one 20 ms sample is noisy.

## Robustness and features

- [ ] Five tracks: `mix` runs 30-40 ms ahead of `app-N` and `other`, and the offset jumps while recording (measured 2026-12-24). The endpoint loopback and the process loopbacks have different delays, and every `Ring` starts empty, so an underrun inserts 0.7-10 ms of silence and moves that track for good. Place samples by the QPC position from `GetBuffer`, or start each ring with a cushion.
- [ ] Five tracks: when an application starts to play, its sound is in `mix` at once but reaches `app-N` and `other` about 1 s later (up to 2 s, the refresh period). With `mix` muted in an editor that sound is lost. Session notifications instead of polling would shorten this.
- [ ] Clock drift between audio devices and the frame clock. The rings cap latency at about 0.5 s, but over long sessions audio can slowly lead or lag the video.
- [ ] Profiler and debug keys (`Profile`, `ForceSystemMemory`) apply only after a restart. Optionally re-read them when settings are saved.
- [ ] Before a release from `dev`: bump the version in `CMakeLists.txt`, run `build_release.ps1` and `tools/check-release.ps1`, and update both READMEs.
