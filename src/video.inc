atomic_int backend, codecId;
atomic_bool gpuRoute;
const wchar_t *engines[] = {L"Auto", L"NVENC", L"AMF", L"QSV"};
const wchar_t *formats[] = {L"H264", L"HEVC", L"AV1"};
template <size_t N> int choice(const wchar_t *const (&names)[N], wstring value) {
    for (int i = 0; i < int(N); i++)
        if (!_wcsicmp(names[i], value.c_str()))
            return i;
    return 0;
}
struct BufferRef {
    AVBufferRef *p = nullptr;
    ~BufferRef() { av_buffer_unref(&p); }
};
// Frames the encoder may hold before returning a packet. With 0 the capture thread waited for
// every frame to finish encoding (2-8 ms on NVENC); a few frames of output delay cost nothing
// in a replay buffer. AMF already queues up to 16 by default.
constexpr int Pipeline = 3;
constexpr int PoolSize = Pipeline + 9;
// Reuses large frame buffers for frames handed to the encoder thread.
struct FramePool {
    AVBufferPool *pool = nullptr;
    int format = -1, width = 0, height = 0;
    ~FramePool() { av_buffer_pool_uninit(&pool); } // Outstanding buffers keep it alive.
    AVFrame *get(AVPixelFormat fmt, int w, int h) {
        if (!pool || fmt != format || w != width || h != height) {
            av_buffer_pool_uninit(&pool);
            int size = av_image_get_buffer_size(fmt, w, h, 64);
            check(size);
            pool = av_buffer_pool_init(size, nullptr);
            if (!pool)
                throw long(AVERROR(ENOMEM));
            format = fmt;
            width = w;
            height = h;
        }
        AVFrame *f = av_frame_alloc();
        if (!f)
            throw long(AVERROR(ENOMEM));
        f->format = fmt;
        f->width = w;
        f->height = h;
        f->buf[0] = av_buffer_pool_get(pool);
        long r = f->buf[0] ? av_image_fill_arrays(f->data, f->linesize, f->buf[0]->data, fmt, w, h, 64)
                           : AVERROR(ENOMEM);
        if (r < 0) {
            av_frame_free(&f);
            throw r;
        }
        return f;
    }
};
struct VideoPath {
    SwsContext *convert = nullptr;
    AVFrame *source = av_frame_alloc(); // Filled by Screen::read.
    bool hardware = false;              // source is a D3D11 frame from the encoder's pool
    FramePool pool;
    // Quick Sync on the capture adapter: the video processor writes NV12 into d3dFrames,
    // which are mapped without a copy into qsvFrames, a QSV pool derived from them.
    AVBufferRef *d3dFrames = nullptr, *qsvFrames = nullptr;
    ~VideoPath() {
        sws_freeContext(convert);
        av_frame_free(&source);
        reset();
    }
    void reset() {
        av_buffer_unref(&qsvFrames);
        av_buffer_unref(&d3dFrames);
    }
    void init(Screen &sc, Codec &v, int fps) {
        int requested = choice(engines, get(L"Video", L"Encoder"));
        int kind = choice(formats, get(L"Video", L"Codec"));
        auto preset = get(L"Video", L"Preset", L"P2");
        int speed = preset.size() == 2 ? clamp(int(preset[1] - '0'), 1, 7) : 2;
        source->width = sc.w;
        source->height = sc.h;
        source->format = AV_PIX_FMT_BGRA;
        // Debug switch: always take the system-memory route, e.g. to profile it on a single-GPU machine.
        bool forceRam = yes(L"Capture", L"ForceSystemMemory");
        long last = -1;
        for (int engine = 1; engine <= 3; engine++) {
            if (requested && requested != engine)
                continue;
            bool same = !testing && !forceRam &&
                        ((engine == 1 && sc.vendor == 0x10de) || (engine == 2 && sc.vendor == 0x1002) ||
                         (engine == 3 && sc.vendor == 0x8086));
            for (int direct = same; direct >= 0; --direct)
                try {
                    string name = string(kind == 1   ? "hevc"
                                         : kind == 2 ? "av1"
                                                     : "h264") +
                                  (engine == 1   ? "_nvenc"
                                   : engine == 2 ? "_amf"
                                                 : "_qsv");
                    v.init(name.c_str());
                    auto c = v.c;
                    c->width = sc.w;
                    c->height = sc.h;
                    c->sample_aspect_ratio = {1, 1};
                    c->pix_fmt = direct    ? (engine == 3 ? AV_PIX_FMT_QSV : AV_PIX_FMT_D3D11)
                                 : engine == 3 ? AV_PIX_FMT_NV12
                                               : AV_PIX_FMT_BGRA;
                    c->time_base = {1, fps};
                    c->framerate = {fps, 1};
                    c->gop_size = fps;
                    c->max_b_frames = 0;
                    c->bit_rate = num(L"Video", L"BitrateKbps", 25000, 15000, 50000) * 1000;
                    c->rc_max_rate = c->bit_rate;
                    c->rc_buffer_size = int(c->bit_rate);
                    if (direct) {
                        BufferRef device, frames;
                        device.p = av_hwdevice_ctx_alloc(AV_HWDEVICE_TYPE_D3D11VA);
                        if (!device.p)
                            throw -2L;
                        auto hw = (AVD3D11VADeviceContext *)((AVHWDeviceContext *)device.p->data)->hwctx;
                        sc.d->AddRef();
                        hw->device = sc.d.p;
                        check(av_hwdevice_ctx_init(device.p));
                        frames.p = av_hwframe_ctx_alloc(device.p);
                        if (!frames.p)
                            throw -2L;
                        auto framesCtx = (AVHWFramesContext *)frames.p->data;
                        framesCtx->width = sc.w;
                        framesCtx->height = sc.h;
                        framesCtx->format = AV_PIX_FMT_D3D11;
                        framesCtx->sw_format = AV_PIX_FMT_BGRA;
                        if (engine >= 2) {
                            sc.initVP();
                            framesCtx->sw_format = AV_PIX_FMT_NV12;
                            ((AVD3D11VAFramesContext *)framesCtx->hwctx)->BindFlags =
                                D3D11_BIND_RENDER_TARGET;
                        } else if (sc.stretched()) {
                            sc.initVP();
                            ((AVD3D11VAFramesContext *)framesCtx->hwctx)->BindFlags =
                                D3D11_BIND_RENDER_TARGET;
                        }
                        // A QSV pool derived from D3D11 frames needs a fixed pool: the frame being
                        // captured, frames queued in the encoder (Pipeline) and their mappings.
                        if (engine == 3)
                            framesCtx->initial_pool_size = PoolSize;
                        check(av_hwframe_ctx_init(frames.p));
                        if (engine == 3) {
                            // Derivation reads every pool texture, so allocate the whole pool first.
                            AVFrame *held[PoolSize]{};
                            long failed = 0;
                            for (auto &f : held) {
                                if (failed)
                                    break;
                                f = av_frame_alloc();
                                failed = !f ? AVERROR(ENOMEM) : min(0, av_hwframe_get_buffer(frames.p, f, 0));
                            }
                            for (auto &f : held)
                                av_frame_free(&f);
                            check(failed);
                            check(av_hwdevice_ctx_create_derived(&c->hw_device_ctx, AV_HWDEVICE_TYPE_QSV,
                                                                 device.p, 0));
                            check(av_hwframe_ctx_create_derived(&c->hw_frames_ctx, AV_PIX_FMT_QSV,
                                                                c->hw_device_ctx, frames.p, 0));
                            d3dFrames = av_buffer_ref(frames.p);
                            qsvFrames = av_buffer_ref(c->hw_frames_ctx);
                            if (!d3dFrames || !qsvFrames)
                                throw -2L;
                        } else {
                            c->hw_device_ctx = device.p;
                            c->hw_frames_ctx = frames.p;
                            device.p = frames.p = nullptr;
                        }
                    }
                    if (engine == 1) {
                        check(av_opt_set(c->priv_data, "preset", ("p" + to_string(speed)).c_str(), 0));
                        check(av_opt_set(c->priv_data, "rc", "cbr", 0));
                        check(av_opt_set(c->priv_data, "tune", "ll", 0));
                        check(av_opt_set_int(c->priv_data, "delay", Pipeline, 0));
                    } else if (engine == 2) {
                        av_opt_set(c->priv_data, "quality",
                                   speed == 1   ? "speed"
                                   : speed <= 3 ? "balanced"
                                                : "quality",
                                   0);
                        av_opt_set(c->priv_data, "rc", "cbr", 0);
                    } else {
                        if (!direct)
                            check(av_hwdevice_ctx_create(&c->hw_device_ctx, AV_HWDEVICE_TYPE_QSV, "hw",
                                                         nullptr, 0));
                        av_opt_set(c->priv_data, "preset",
                                   speed == 1   ? "veryfast"
                                   : speed <= 3 ? "faster"
                                                : "medium",
                                   0);
                        av_opt_set_int(c->priv_data, "async_depth", Pipeline, 0);
                    }
                    check(avcodec_open2(c, nullptr, nullptr));
                    v.f->width = sc.w;
                    v.f->height = sc.h;
                    v.f->format = c->pix_fmt;
                    if (engine == 3 && !direct) {
                        convert = sws_getContext(sc.w, sc.h, AV_PIX_FMT_BGRA, sc.w, sc.h, AV_PIX_FMT_NV12,
                                                 SWS_POINT, nullptr, nullptr, nullptr);
                        if (!convert)
                            throw -3L;
                    }
                    sc.gpu = !direct ? nullptr : d3dFrames ? d3dFrames : c->hw_frames_ctx;
                    hardware = direct;
                    gpuRoute = direct;
                    backend = engine;
                    codecId = kind;
                    return;
                } catch (long r) {
                    last = r;
                    reset();
                    avcodec_free_context(&v.c);
                    av_frame_unref(v.f);
                }
        }
        throw last;
    }
    // A new frame for the encoder holding its own references, so the capture thread can
    // overwrite or unmap the source at once. The caller owns the result.
    AVFrame *produce() {
        if (hardware && !d3dFrames) {
            AVFrame *f = av_frame_clone(source); // A reference to the pool texture.
            if (!f)
                throw long(AVERROR(ENOMEM));
            return f;
        }
        if (d3dFrames) {
            AVFrame *f = av_frame_alloc();
            if (!f)
                throw long(AVERROR(ENOMEM));
            f->format = AV_PIX_FMT_QSV;
            f->hw_frames_ctx = av_buffer_ref(qsvFrames);
            long r = f->hw_frames_ctx ? av_hwframe_map(f, source, 0) : AVERROR(ENOMEM);
            if (r < 0) {
                av_frame_free(&f);
                throw r;
            }
            return f;
        }
        // System memory: the source points into a mapped staging texture (or the synthetic
        // test image), which is reused on the next call.
        AVFrame *f = pool.get(convert ? AV_PIX_FMT_NV12 : AV_PIX_FMT_BGRA, source->width, source->height);
        if (convert) {
            if (sws_scale(convert, source->data, source->linesize, 0, source->height, f->data, f->linesize) <= 0) {
                av_frame_free(&f);
                throw -3L;
            }
        } else
            av_image_copy(f->data, f->linesize, (const uint8_t **)source->data, source->linesize, AV_PIX_FMT_BGRA,
                          source->width, source->height);
        return f;
    }
};
// Runs avcodec_send_frame and avcodec_receive_packet for video on its own thread, so neither
// waiting for the hardware nor the encoder's upload of system-memory frames holds up capture.
struct VideoEncoder {
    static constexpr size_t Depth = 2; // frames waiting for the encoder
    AVCodecContext *c;
    mutex lock;
    condition_variable wake, space;
    deque<AVFrame *> frames;
    deque<Packet> packets;
    bool stop = false;
    long error = 0;
    thread worker; // Last member: starts after the others exist.
    explicit VideoEncoder(AVCodecContext *context) : c(context) { worker = thread([this] { run(); }); }
    ~VideoEncoder() {
        finish();
        for (auto f : frames)
            av_frame_free(&f);
    }
    // Only at segment end. Consume queued frames before sending the codec EOF.
    void finish() {
        if (!worker.joinable())
            return;
        {
            lock_guard l(lock);
            stop = true;
        }
        wake.notify_all();
        worker.join();
    }
    // Takes ownership of f. Blocks while the queue is full; throws the encoder's error.
    void push(AVFrame *f) {
        unique_lock l(lock);
        space.wait(l, [&] { return error || frames.size() < Depth; });
        if (error) {
            av_frame_free(&f);
            throw error;
        }
        frames.push_back(f);
        l.unlock();
        wake.notify_one();
    }
    // Moves finished packets to out; throws the encoder's error.
    void drain(deque<Packet> &out) {
        lock_guard l(lock);
        if (error)
            throw error;
        for (auto &p : packets)
            out.push_back(std::move(p));
        packets.clear();
    }
    void run() {
        DWORD task = 0;
        HANDLE mmcss = AvSetMmThreadCharacteristicsW(L"Capture", &task);
        for (;;) {
            AVFrame *f;
            {
                unique_lock l(lock);
                wake.wait(l, [&] { return stop || !frames.empty(); });
                f = frames.empty() ? nullptr : frames.front();
                if (f)
                    frames.pop_front();
            }
            const bool flushing = !f;
            space.notify_one();
            auto begin = us();
            long failed = 0;
            vector<Packet> done;
            try {
                check(avcodec_send_frame(c, f));
                for (;;) {
                    Packet p(av_packet_alloc(), [](auto *p) { av_packet_free(&p); });
                    if (!p)
                        throw long(AVERROR(ENOMEM));
                    int r = avcodec_receive_packet(c, p.get());
                    if (r == AVERROR(EAGAIN) || (flushing && r == AVERROR_EOF))
                        break;
                    check(r);
                    done.push_back(std::move(p));
                }
            } catch (long r) {
                failed = r;
            }
            av_frame_free(&f);
            prof.encoder(us() - begin);
            {
                lock_guard l(lock);
                for (auto &p : done)
                    packets.push_back(std::move(p));
                error = failed;
            }
            if (failed || flushing) {
                space.notify_all();
                break;
            }
        }
        if (mmcss)
            AvRevertMmThreadCharacteristics(mmcss);
    }
};
