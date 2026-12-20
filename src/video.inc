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
struct VideoPath {
    SwsContext *convert = nullptr;
    AVFrame *source = av_frame_alloc();
    ~VideoPath() {
        sws_freeContext(convert);
        av_frame_free(&source);
    }
    void init(Screen &sc, Codec &v, int fps) {
        int requested = choice(engines, get(L"Video", L"Encoder"));
        int kind = choice(formats, get(L"Video", L"Codec"));
        auto preset = get(L"Video", L"Preset", L"P2");
        int speed = preset.size() == 2 ? clamp(int(preset[1] - '0'), 1, 7) : 2;
        auto ratio = sc.w == sc.h && _wcsicmp(get(L"Capture", L"AspectRatioMode").c_str(), L"Native")
                         ? AVRational{16, 9}
                         : AVRational{1, 1};
        source->width = sc.w;
        source->height = sc.h;
        source->format = AV_PIX_FMT_BGRA;
        long last = -1;
        for (int engine = 1; engine <= 3; engine++) {
            if (requested && requested != engine)
                continue;
            bool same =
                !testing && ((engine == 1 && sc.vendor == 0x10de) || (engine == 2 && sc.vendor == 0x1002));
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
                    c->sample_aspect_ratio = ratio;
                    c->pix_fmt = direct ? AV_PIX_FMT_D3D11 : engine == 3 ? AV_PIX_FMT_NV12 : AV_PIX_FMT_BGRA;
                    c->time_base = {1, fps};
                    c->framerate = {fps, 1};
                    c->gop_size = fps;
                    c->max_b_frames = 0;
                    c->bit_rate = num(L"Video", L"BitrateKbps", 25000, 15000, 50000) * 1000;
                    c->rc_max_rate = c->bit_rate;
                    c->rc_buffer_size = int(c->bit_rate);
                    if (direct) {
                        AVBufferRef *device = av_hwdevice_ctx_alloc(AV_HWDEVICE_TYPE_D3D11VA);
                        if (!device)
                            throw -2L;
                        c->hw_device_ctx = device;
                        auto hw = (AVD3D11VADeviceContext *)((AVHWDeviceContext *)device->data)->hwctx;
                        sc.d->AddRef();
                        hw->device = sc.d.p;
                        check(av_hwdevice_ctx_init(device));
                        c->hw_frames_ctx = av_hwframe_ctx_alloc(device);
                        if (!c->hw_frames_ctx)
                            throw -2L;
                        auto framesCtx = (AVHWFramesContext *)c->hw_frames_ctx->data;
                        framesCtx->width = sc.w;
                        framesCtx->height = sc.h;
                        framesCtx->format = AV_PIX_FMT_D3D11;
                        framesCtx->sw_format = AV_PIX_FMT_BGRA;
                        if (engine == 2) {
                            sc.initVP();
                            framesCtx->sw_format = AV_PIX_FMT_NV12;
                            ((AVD3D11VAFramesContext *)framesCtx->hwctx)->BindFlags =
                                D3D11_BIND_RENDER_TARGET;
                        }
                        check(av_hwframe_ctx_init(c->hw_frames_ctx));
                    }
                    if (engine == 1) {
                        check(av_opt_set(c->priv_data, "preset", ("p" + to_string(speed)).c_str(), 0));
                        check(av_opt_set(c->priv_data, "rc", "cbr", 0));
                        check(av_opt_set(c->priv_data, "tune", "ll", 0));
                        check(av_opt_set(c->priv_data, "delay", "0", 0));
                    } else if (engine == 2) {
                        av_opt_set(c->priv_data, "quality",
                                   speed == 1   ? "speed"
                                   : speed <= 3 ? "balanced"
                                                : "quality",
                                   0);
                        av_opt_set(c->priv_data, "rc", "cbr", 0);
                    } else {
                        check(av_hwdevice_ctx_create(&c->hw_device_ctx, AV_HWDEVICE_TYPE_QSV, "hw", nullptr,
                                                     0));
                        av_opt_set(c->priv_data, "preset",
                                   speed == 1   ? "veryfast"
                                   : speed <= 3 ? "faster"
                                                : "medium",
                                   0);
                        av_opt_set_int(c->priv_data, "async_depth", 1, 0);
                    }
                    check(avcodec_open2(c, nullptr, nullptr));
                    v.f->width = sc.w;
                    v.f->height = sc.h;
                    v.f->format = c->pix_fmt;
                    if (engine == 3) {
                        convert = sws_getContext(sc.w, sc.h, AV_PIX_FMT_BGRA, sc.w, sc.h, AV_PIX_FMT_NV12,
                                                 SWS_POINT, nullptr, nullptr, nullptr);
                        if (!convert)
                            throw -3L;
                        check(av_frame_get_buffer(v.f, 32));
                    }
                    sc.gpu = direct ? c->hw_frames_ctx : nullptr;
                    gpuRoute = direct;
                    backend = engine;
                    codecId = kind;
                    return;
                } catch (long r) {
                    last = r;
                    avcodec_free_context(&v.c);
                    av_frame_unref(v.f);
                }
        }
        throw last;
    }
    void prepare(AVFrame *dst) {
        if (!convert)
            return;
        check(av_frame_make_writable(dst));
        check(
            sws_scale(convert, source->data, source->linesize, 0, source->height, dst->data, dst->linesize));
    }
};
