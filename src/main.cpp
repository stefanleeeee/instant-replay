#include <windows.h>
#include <d3d11.h>
#include <d3d10.h>
#include <d3dcompiler.h>
#include <dxgi1_2.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <shellapi.h>
#include <avrt.h>
#include <atomic>
#include <thread>
#include <mutex>
#include <condition_variable>
#include <deque>
#include <vector>
#include <filesystem>
#include <algorithm>
#include <memory>
#include <cmath>
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/hwcontext_d3d11va.h>
#include <libswscale/swscale.h>
#include <libavutil/imgutils.h>
#include <libavformat/avformat.h>
#include <libavutil/opt.h>
}
using namespace std;
namespace fs = std::filesystem;
wstring ini;
HWND win;
atomic_bool live, stopAll, mic, testing;
atomic_int saves, pending;
atomic_ulong drops, mb, frames;
atomic_int aw, ah, sound;        // Captured size, sound sources in use
atomic_int vw, vh, displayVendor; // Size of the video, PCI vendor of the GPU the display is on
// Scheduling boosts in effect: 1 = MMCSS on the capture thread, 2 = raised GPU thread priority.
atomic_int boost;
wstring get(const wchar_t *s, const wchar_t *k, const wchar_t *d = L"") {
    wchar_t b[2048];
    GetPrivateProfileStringW(s, k, d, b, 2048, ini.c_str());
    return b;
}
int num(const wchar_t *s, const wchar_t *k, int d, int lo, int hi) {
    int v = _wtoi(get(s, k, to_wstring(d).c_str()).c_str());
    return v < lo || v > hi ? d : v;
}
bool yes(const wchar_t *s, const wchar_t *k, bool d = false) {
    return !_wcsicmp(get(s, k, d ? L"true" : L"false").c_str(), L"true");
}
#include <source_location>
void check(long r, source_location loc = source_location::current()) {
    if (r < 0) {
        fprintf(stderr, "Error 0x%08lx at line %u\n", r, loc.line());
        throw r;
    }
}
template <class T> struct Com {
    T *p = nullptr;
    ~Com() { reset(); }
    void reset() {
        if (p)
            p->Release();
        p = nullptr;
    }
    T *operator->() { return p; }
};
int64_t us() {
    static const int64_t f = [] {
        LARGE_INTEGER v;
        QueryPerformanceFrequency(&v);
        return v.QuadPart;
    }();
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return t.QuadPart / f * 1000000 + t.QuadPart % f * 1000000 / f;
}
thread_local const char *stage = "start"; // Current step, for the log
#include "profile.inc"
#include "cursor.inc"
// Size of the picture the player sees on this display. DXGI only knows the current mode, which a
// fullscreen game may have changed: the image is stretched later, on its way to the panel.
// Uses the resolution set in Windows, which a game does not touch, or the panel's own one if
// the shapes differ. The result is the same before, during and after the game.
SIZE fullScreenSize(const wchar_t *device, SIZE current) {
    DEVMODEW desktop{};
    desktop.dmSize = sizeof(desktop);
    if (!EnumDisplaySettingsW(device, ENUM_REGISTRY_SETTINGS, &desktop) || !desktop.dmPelsWidth ||
        !desktop.dmPelsHeight || desktop.dmDisplayOrientation != DMDO_DEFAULT)
        return current;
    SIZE result{LONG(desktop.dmPelsWidth), LONG(desktop.dmPelsHeight)};
    UINT32 paths = 0, modes = 0;
    if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &paths, &modes))
        return result;
    vector<DISPLAYCONFIG_PATH_INFO> path(paths);
    vector<DISPLAYCONFIG_MODE_INFO> mode(modes);
    if (QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &paths, path.data(), &modes, mode.data(), nullptr))
        return result;
    for (UINT32 i = 0; i < paths; i++) {
        DISPLAYCONFIG_SOURCE_DEVICE_NAME source{};
        source.header = {DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME, sizeof(source),
                         path[i].sourceInfo.adapterId, path[i].sourceInfo.id};
        DISPLAYCONFIG_TARGET_PREFERRED_MODE panel{};
        panel.header = {DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_PREFERRED_MODE, sizeof(panel),
                        path[i].targetInfo.adapterId, path[i].targetInfo.id};
        if (DisplayConfigGetDeviceInfo(&source.header) || _wcsicmp(source.viewGdiDeviceName, device) ||
            DisplayConfigGetDeviceInfo(&panel.header) || !panel.width || !panel.height)
            continue;
        double shape = double(result.cx) * panel.height / (double(result.cy) * panel.width);
        if (fabs(shape - 1) > .02)
            result = {LONG(panel.width), LONG(panel.height)};
        break;
    }
    return result;
}
struct Screen {
    Com<ID3D11Device> d;
    Com<ID3D11DeviceContext> c;
    Com<IDXGIOutputDuplication> dup;
    Com<ID3D11Texture2D> image; // The captured picture with the pointer drawn on it
    Cursor cursor;
    Com<ID3D11VideoProcessorInputView> vpView;
    Com<ID3D11VideoDevice> videoDevice;
    Com<ID3D11VideoContext> videoContext;
    Com<ID3D11VideoProcessorEnumerator> enumVP;
    Com<ID3D11VideoProcessor> processor;
    void initImage() {
        if (image.p)
            return;
        D3D11_TEXTURE2D_DESC td{};
        td.Width = sw;
        td.Height = sh;
        td.MipLevels = td.ArraySize = td.SampleDesc.Count = 1;
        td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        check(d->CreateTexture2D(&td, nullptr, &image.p));
        cursor.init(d.p, image.p);
    }
    void initVP() {
        if (processor.p)
            return;
        initImage();
        check(d->QueryInterface(IID_PPV_ARGS(&videoDevice.p)));
        check(c->QueryInterface(IID_PPV_ARGS(&videoContext.p)));
        D3D11_VIDEO_PROCESSOR_CONTENT_DESC desc{};
        desc.InputFrameFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE;
        desc.InputWidth = sw;
        desc.InputHeight = sh;
        desc.OutputWidth = w;
        desc.OutputHeight = h;
        desc.InputFrameRate = desc.OutputFrameRate = {60, 1};
        desc.Usage = D3D11_VIDEO_USAGE_PLAYBACK_NORMAL;
        check(videoDevice->CreateVideoProcessorEnumerator(&desc, &enumVP.p));
        check(videoDevice->CreateVideoProcessor(enumVP.p, 0, &processor.p));
        videoContext->VideoProcessorSetStreamAutoProcessingMode(processor.p, 0, FALSE);
        D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC in{};
        in.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D;
        check(videoDevice->CreateVideoProcessorInputView(image.p, enumVP.p, &in, &vpView.p));
    }
    void transfer(AVFrame *f) {
        auto dest = (ID3D11Texture2D *)f->data[0];
        auto slice = UINT((uintptr_t)f->data[1]);
        if (!processor.p) {
            c->CopySubresourceRegion(dest, slice, 0, 0, 0, image.p, 0, nullptr);
            return;
        }
        process(dest, slice);
    }
    // Converts the colour format and stretches the frame on the GPU that owns the display.
    void process(ID3D11Texture2D *dest, UINT slice) {
        D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC out{};
        D3D11_TEXTURE2D_DESC td;
        dest->GetDesc(&td);
        if (td.ArraySize > 1) {
            out.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2DARRAY;
            out.Texture2DArray.FirstArraySlice = slice;
            out.Texture2DArray.ArraySize = 1;
        } else
            out.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D;
        Com<ID3D11VideoProcessorOutputView> ov;
        check(videoDevice->CreateVideoProcessorOutputView(dest, enumVP.p, &out, &ov.p));
        D3D11_VIDEO_PROCESSOR_STREAM stream{};
        stream.Enable = TRUE;
        stream.pInputSurface = vpView.p;
        check(videoContext->VideoProcessorBlt(processor.p, ov.p, 0, 1, &stream));
    }
    AVBufferRef *gpu = nullptr;
    UINT vendor = 0;
    int w = 1080, h = 1080;   // Size of the video.
    int sw = 1080, sh = 1080; // Size of the captured image, different when it is stretched.
    bool stretched() const { return w != sw || h != sh; }
    bool mapped = false; // A frame has been delivered.
    void init() {
        if (testing)
            return;
        Com<IDXGIFactory1> f;
        check(CreateDXGIFactory1(IID_PPV_ARGS(&f.p)));
        auto selected = get(L"Capture", L"Display", L"Primary");
        for (UINT i = 0;; i++) {
            Com<IDXGIAdapter1> a;
            check(f->EnumAdapters1(i, &a.p));
            for (UINT j = 0;; j++) {
                Com<IDXGIOutput> o;
                if (FAILED(a->EnumOutputs(j, &o.p)))
                    break;
                DXGI_OUTPUT_DESC od{};
                o->GetDesc(&od);
                if (!od.AttachedToDesktop)
                    continue;
                if (selected == L"Primary" ? (od.DesktopCoordinates.left || od.DesktopCoordinates.top)
                                           : selected != od.DeviceName)
                    continue;
                DXGI_ADAPTER_DESC1 adapter{};
                a->GetDesc1(&adapter);
                vendor = adapter.VendorId;
                Com<IDXGIOutput1> out;
                check(o->QueryInterface(IID_PPV_ARGS(&out.p)));
                check(D3D11CreateDevice(a.p, D3D_DRIVER_TYPE_UNKNOWN, nullptr,
                                        D3D11_CREATE_DEVICE_VIDEO_SUPPORT, nullptr, 0, D3D11_SDK_VERSION,
                                        &d.p, nullptr, &c.p));
                check(out->DuplicateOutput(d.p, &dup.p));
                // The capture and encoder threads both use the immediate context.
                Com<ID3D10Multithread> guard;
                if (SUCCEEDED(d->QueryInterface(IID_PPV_ARGS(&guard.p))))
                    guard->SetMultithreadProtected(TRUE);
                // Lets duplication and conversion work compete with a game's rendering. Best effort:
                // drivers may ignore or refuse it, and capture works the same without it.
                Com<IDXGIDevice> dxgi;
                if (SUCCEEDED(d->QueryInterface(IID_PPV_ARGS(&dxgi.p))) && SUCCEEDED(dxgi->SetGPUThreadPriority(7)))
                    boost |= 2;
                else
                    boost &= ~2;
                DXGI_OUTDUPL_DESC dd{};
                dup->GetDesc(&dd);
                w = sw = dd.ModeDesc.Width;
                h = sh = dd.ModeDesc.Height;
                displayVendor = vendor;
                if (_wcsicmp(get(L"Capture", L"AspectRatioMode").c_str(), L"Native")) {
                    auto full = fullScreenSize(od.DeviceName, {w, h});
                    w = full.cx;
                    h = full.cy;
                }
                return;
            }
        }
    }
    // System-memory path: copies rotate through three staging textures and each copy is mapped
    // on a later call, so Map seldom stalls on the GPU. Frames are delayed by one capture interval.
    Com<ID3D11Texture2D> staging[3], full; // full: the stretched image before it is copied
    int shown = -1, pending = -1;
    void ensureStaging() {
        if (staging[0].p)
            return;
        D3D11_TEXTURE2D_DESC td{};
        td.Width = w;
        td.Height = h;
        td.MipLevels = td.ArraySize = td.SampleDesc.Count = 1;
        td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        if (stretched()) {
            initVP();
            td.BindFlags = D3D11_BIND_RENDER_TARGET;
            check(d->CreateTexture2D(&td, nullptr, &full.p));
            td.BindFlags = 0;
        }
        td.Usage = D3D11_USAGE_STAGING;
        td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        for (auto &t : staging)
            check(d->CreateTexture2D(&td, nullptr, &t.p));
    }
    void present(AVFrame *v, int i) {
        if (shown >= 0)
            c->Unmap(staging[shown].p, 0);
        shown = -1;
        D3D11_MAPPED_SUBRESOURCE m{};
        {
            Span span(MapWait); // Time the CPU waits for the GPU copy to finish.
            check(c->Map(staging[i].p, 0, D3D11_MAP_READ, 0, &m));
        }
        shown = i;
        mapped = true;
        v->data[0] = (uint8_t *)m.pData;
        v->linesize[0] = m.RowPitch;
    }
    void release() {
        Span span(Acquire);
        check(dup->ReleaseFrame());
    }
    void presentPending(AVFrame *v) {
        if (pending < 0)
            return;
        present(v, pending);
        pending = -1;
    }
    ~Screen() {
        if (shown >= 0)
            c->Unmap(staging[shown].p, 0);
    }
    bool read(AVFrame *v, int tick) {
        if (testing) {
            if (!v->data[0]) {
                check(av_frame_get_buffer(v, 32));
                for (int y = 0; y < h; y++)
                    for (int x = 0; x < w; x++)
                        ((unsigned *)(v->data[0] + y * v->linesize[0]))[x] = (x / 135 + 8) * 0x101621;
            }
            memset(v->data[0] + (tick % h) * v->linesize[0], tick / h % 2 ? 80 : 240, w * 4);
            return true;
        }
        Com<IDXGIResource> r;
        DXGI_OUTDUPL_FRAME_INFO info{};
        HRESULT hr;
        {
            Span span(Acquire); // ReleaseFrame and the texture query are added to it below.
            hr = dup->AcquireNextFrame(0, &info, &r.p);
        }
        if (hr == DXGI_ERROR_WAIT_TIMEOUT) {
            presentPending(v);
            return mapped;
        }
        check(hr);
        initImage();
        const bool fresh = !mapped || info.LastPresentTime.QuadPart;
        // The pointer can also move or change alone, without a new image.
        const bool pointer = info.LastMouseUpdateTime.QuadPart || info.PointerShapeBufferSize;
        const bool wasDrawn = cursor.drawn.right > 0;
        size_t frameBytes = size_t(w) * h * 4, sourceBytes = size_t(sw) * sh * 4;
        if (fresh) {
            Com<ID3D11Texture2D> src;
            {
                Span span(Acquire);
                check(r->QueryInterface(IID_PPV_ARGS(&src.p)));
            }
            // Copying between textures of different sizes does nothing and reports no error.
            D3D11_TEXTURE2D_DESC actual;
            src->GetDesc(&actual);
            if (int(actual.Width) != sw || int(actual.Height) != sh) {
                stage = "DXGI-size";
                throw long(DXGI_ERROR_INVALID_CALL);
            }
            prof.live.fresh++;
            prof.live.onDevice += sourceBytes;
            Span span(Copy);
            c->CopyResource(image.p, src.p);
            cursor.drawn = {};
        } else if (pointer)
            cursor.restore(c.p, image.p);
        if (pointer)
            cursor.update(d.p, dup.p, info);
        release();
        if (fresh || pointer)
            cursor.draw(c.p, image.p, sw, sh);
        if (fresh || (pointer && (wasDrawn || cursor.drawn.right > 0))) {
            if (gpu) {
                {
                    Span span(Copy);
                    av_frame_unref(v);
                    check(av_hwframe_get_buffer(gpu, v, 0));
                    transfer(v);
                }
                prof.live.onDevice += frameBytes;
                mapped = true;
                return true;
            }
            ensureStaging();
            int next = 0;
            while (next == shown || next == pending)
                next++;
            {
                Span span(Copy);
                if (full.p)
                    process(full.p, 0);
                c->CopyResource(staging[next].p, full.p ? full.p : image.p);
            }
            prof.live.toHost += frameBytes;
            if (full.p)
                prof.live.onDevice += frameBytes;
            if (!mapped) {
                present(v, next); // First frame: nothing older to show, so wait for this copy.
                return true;
            }
            presentPending(v);
            pending = next;
        } else
            presentPending(v);
        return true;
    }
};
#include "process_audio.inc"
// Interleaved stereo samples handed from the audio thread to the capture thread.
// When full, the oldest samples are dropped so playback stays close to real time.
wstring trimmed(const wstring &text) {
    auto first = text.find_first_not_of(L" \t");
    return first == wstring::npos ? L"" : text.substr(first, text.find_last_not_of(L" \t") - first + 1);
}
// What the separate tracks record. Can change while recording: the UI writes config.ini and
// increases the version, the threads read it again.
struct AudioChoice {
    wstring first, second;
    bool other = true;
    static AudioChoice read() {
        AudioChoice c;
        auto names = get(L"Audio", L"Application");
        auto split = names.find(L';');
        c.first = trimmed(names.substr(0, split));
        if (split != wstring::npos)
            c.second = trimmed(names.substr(split + 1));
        c.other = yes(L"Audio", L"RecordOther", true);
        return c;
    }
};
atomic_int audioVersion;
// Audio is placed by its time: position = QPC time in 1/48000 s. Every source has its own delivery
// delay, so the mixer reads this far behind the clock, when all of them have arrived.
constexpr int64_t AudioDelay = 48000 / 5;
// Process loopback labels the same sound 12-26 ms later than endpoint loopback (measured on Windows 11).
constexpr int64_t ProcessLag = 48000 * 16 / 1000;
// Stereo sound of one source on the common time line.
struct Ring {
    mutex lock;
    vector<float> data;
    int64_t begin = 0, end = 0; // Positions held; never more than the capacity.
    explicit Ring(size_t frames = 48000) : data(2 * frames) {}
    void write(int64_t at, const float *src, int64_t n, float gain) {
        lock_guard l(lock);
        int64_t cap = data.size() / 2;
        if (at >= end + cap || at + n + cap <= end)
            begin = end = at; // First sound, or a long pause.
        for (; end < at; end++)
            data[2 * (end % cap)] = data[2 * (end % cap) + 1] = 0;
        for (int64_t i = 0; i < n; i++)
            if (at + i >= end - cap)
                for (int j = 0; j < 2; j++)
                    data[2 * ((at + i) % cap) + j] = src ? src[2 * i + j] * gain : 0.f;
        end = max(end, at + n);
        begin = max(begin, end - cap);
    }
    // Missing sound is silence.
    void read(int64_t at, float *dst, int64_t n) {
        lock_guard l(lock);
        int64_t cap = data.size() / 2;
        for (int64_t i = 0; i < n; i++, at++)
            for (int j = 0; j < 2; j++)
                dst[2 * i + j] = at >= begin && at < end ? data[2 * (at % cap) + j] : 0.f;
    }
    // Loudest sample held; forgets the contents. For tests.
    float peak() {
        lock_guard l(lock);
        float top = 0;
        int64_t cap = data.size() / 2;
        for (; begin < end; begin++)
            for (int j = 0; j < 2; j++)
                top = max(top, abs(data[2 * (begin % cap) + j]));
        return top;
    }
};
struct Input {
    Com<IAudioClient> a;
    Com<IAudioCaptureClient> cap;
    // Created before the audio thread starts and never reassigned while it runs.
    shared_ptr<Ring> ring = make_shared<Ring>();
    int64_t next = 0;
    int64_t position = -1; // Where the next packet continues, -1 after opening.
    float gain = 1;
    vector<float> stretched;
    void reserve(size_t capacity) { ring = make_shared<Ring>(capacity); }
    // The ring keeps the sound that has not been mixed yet.
    void close() {
        cap.reset();
        a.reset();
        position = -1;
    }
    // Packets continue each other. Time stamps jitter and device clocks drift, so beyond 2 ms a packet is
    // stretched or shortened by one sample, which is not audible. A large difference is sound that
    // Windows dropped.
    void place(const float *src, int64_t n, int64_t stamp) {
        auto off = stamp - position;
        if (position < 0 || abs(off) > 240)
            position = stamp;
        else if (abs(off) > 96 && n > 2) {
            auto m = off > 0 ? n + 1 : n - 1;
            stretched.assign(2 * m, 0.f);
            for (int64_t i = 0; src && i < m; i++) {
                double at = double(i) * (n - 1) / (m - 1);
                auto k = min<int64_t>(int64_t(at), n - 2);
                float part = float(at - k);
                for (int j = 0; j < 2; j++)
                    stretched[2 * i + j] = src[2 * k + j] * (1 - part) + src[2 * k + 2 + j] * part;
            }
            ring->write(position, stretched.data(), m, gain);
            position += m;
            return;
        }
        ring->write(position, src, n, gain);
        position += n;
    }
    void open(bool m, DWORD pid, bool exclude) {
        if (pid)
            processClient(&a.p, pid, exclude);
        else {
            Com<IMMDeviceEnumerator> e;
            Com<IMMDevice> d;
            check(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&e.p)));
            auto id = get(L"Audio", m ? L"MicrophoneDevice" : L"SystemDevice", L"Default");
            if (id == L"Default")
                check(e->GetDefaultAudioEndpoint(m ? eCapture : eRender, eConsole, &d.p));
            else
                check(e->GetDevice(id.c_str(), &d.p));
            check(d->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, (void **)&a.p));
        }
        WAVEFORMATEX fmt{3, 2, 48000, 384000, 8, 32, 0};
        check(a->Initialize(AUDCLNT_SHAREMODE_SHARED,
                            AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | (m ? 0 : AUDCLNT_STREAMFLAGS_LOOPBACK),
                            2000000, 0, &fmt, nullptr));
        check(a->GetService(IID_PPV_ARGS(&cap.p)));
        check(a->Start());
        gain = num(L"Audio", m ? L"MicVolume" : L"SystemVolume", 100, 0, 200) / 100.f;
    }
    void poll(bool enabled, bool m, int64_t now, DWORD pid = 0, bool exclude = false) {
        if (!enabled) {
            if (a.p)
                close();
            return;
        }
        try {
            if (!cap.p) {
                if (now < next)
                    return;
                open(m, pid, exclude);
            }
            for (;;) {
                BYTE *b;
                UINT32 n;
                DWORD flags;
                UINT64 qpc = 0; // In 100 ns.
                auto hr = cap->GetBuffer(&b, &n, &flags, nullptr, &qpc);
                if (hr == AUDCLNT_S_BUFFER_EMPTY)
                    break;
                check(hr);
                int64_t stamp = int64_t(qpc) * 3 / 625 - (pid ? ProcessLag : 0);
                if (flags & AUDCLNT_BUFFERFLAGS_TIMESTAMP_ERROR)
                    stamp = position >= 0 ? position : us() * 6 / 125 - n;
                place(flags & AUDCLNT_BUFFERFLAGS_SILENT ? nullptr : (float *)b, n, stamp);
                check(cap->ReleaseBuffer(n));
            }
        } catch (long) {
            close();
            next = now + 2000000;
        }
    }
};
// An input with its own thread. Process loopback drops sound when it is not read for about 20 ms, while
// opening a client or listing processes can take 0.1 s, so sources must not wait for each other.
struct Feed {
    Input input;
    atomic<uint64_t> target{0}; // Process, or 0 for the device; bit 32: on.
    atomic_bool stop{false}, open{false};
    bool microphone = false;
    thread reader;
    void start(size_t capacity, bool mic = false) {
        input.reserve(capacity);
        microphone = mic;
        reader = thread([this] { run(); });
    }
    void set(bool on, DWORD pid = 0) { target = on ? pid | 1ull << 32 : 0; }
    void finish() {
        stop = true;
        if (reader.joinable())
            reader.join();
    }
    ~Feed() { finish(); }
    void run() {
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        DWORD task = 0;
        HANDLE mmcss = AvSetMmThreadCharacteristicsW(L"Audio", &task);
        uint64_t current = 0;
        while (!stop) {
            auto wanted = target.load();
            if (wanted != current) {
                input.close();
                input.next = 0;
                current = wanted;
            }
            input.poll(current >> 32 & 1, microphone, us(), DWORD(current));
            open = input.cap.p != nullptr;
            Sleep(open ? 5 : 15);
        }
        // Release COM objects on the thread that created them, before leaving the apartment.
        input.close();
        if (mmcss)
            AvRevertMmThreadCharacteristics(mmcss);
        CoUninitialize();
    }
};
#include "sessions.inc"
// Decides what every feed records: finds the selected applications and the other programs.
struct AudioCapture {
    Feed sys, m, app;
    AppSessions sessions;
    int tracks = 1;
    bool systemOn = true;
    atomic_bool stop{false};
    thread finder;
    void start(int count, bool system, size_t capacity) {
        tracks = count;
        systemOn = system;
        sys.start(capacity);
        m.start(capacity, true);
        app.start(capacity);
        sessions.start(capacity);
        finder = thread([this] { run(); });
    }
    ~AudioCapture() {
        stop = true;
        if (finder.joinable())
            finder.join();
        sound = 0;
    }
    void run() {
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        int64_t refresh = 0;
        int version = audioVersion;
        auto choice = AudioChoice::read();
        while (!stop) {
            auto now = us();
            bool created = sessions.changed();
            if (int latest = audioVersion; latest != version) {
                version = latest;
                choice = AudioChoice::read();
                refresh = 0;
            }
            if (now >= refresh || created) {
                DWORD pid = tracks >= 4 && systemOn ? processTree(choice.first) : 0;
                sys.set(systemOn);
                app.set(pid, pid);
                // Not "everything except the application": Windows interrupts that kind of capture for
                // up to 60 ms whenever any program starts or stops playing.
                if (tracks >= 4 && systemOn)
                    sessions.refresh(pid, tracks == 5 ? processTree(choice.second) : 0, choice.other, now);
                // A new session may be listed a little later.
                refresh = now + (created ? 100000 : 2000000);
            }
            m.set(mic);
            sound = (sys.open ? 1 : 0) + (m.open ? 2 : 0) + (app.open ? 4 : 0);
            Sleep(10);
        }
        sessions.clear();
        CoUninitialize();
    }
};
using Packet = shared_ptr<AVPacket>;
using Params = shared_ptr<AVCodecParameters>;
struct Codec {
    AVCodecContext *c = nullptr;
    AVFrame *f = av_frame_alloc();
    ~Codec() {
        avcodec_free_context(&c);
        av_frame_free(&f);
    }
    void init(const char *name) {
        auto enc = avcodec_find_encoder_by_name(name);
        if (!enc)
            throw -1L;
        c = avcodec_alloc_context3(enc);
        c->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
    }
    Params params() {
        Params p(avcodec_parameters_alloc(), [](auto *p) { avcodec_parameters_free(&p); });
        check(avcodec_parameters_from_context(p.get(), c));
        return p;
    }
};
#include "video.inc"
#include "sampler.inc"
// Title of an application track: the executable name without ".exe".
string appTitle(wstring name) {
    if (name.size() > 4 && !_wcsicmp(name.c_str() + name.size() - 4, L".exe"))
        name.resize(name.size() - 4);
    auto text = fs::path(name).u8string();
    return {text.begin(), text.end()};
}
// Role (handler_name) and title of audio track `index`, counted from 1. See AUDIO-CONTRACT.md:
// players find tracks by the exact role, so change the contract before the names.
pair<string, string> trackName(int tracks, int index, const vector<string> &apps) {
    if (index == 1 && tracks != 2)
        return {"mix", "mix"};
    if (index == tracks)
        return {"mic-1", "mic-1"};
    if (index == tracks - 1)
        return {"other", "other"};
    size_t n = index - 1; // Applications follow the mix.
    auto role = "app-" + to_string(n);
    return {role, n <= apps.size() && !apps[n - 1].empty() ? apps[n - 1] : role};
}
struct Job {
    Params video, audio;
    deque<Packet> packets;
    fs::path dir;
    int fps;
    int tracks;
    bool mkv;
    int64_t start;
    // Titles of the app-N tracks, each from a position in samples: the applications can be changed
    // while recording.
    vector<pair<int64_t, vector<string>>> apps;
    // Titles for a file: every application heard on the track in these clips, "Discord, cs2".
    static vector<string> titles(const deque<Job> &chunks) {
        vector<string> result(2);
        vector<vector<string>> seen(2);
        for (auto &clip : chunks) {
            int64_t from = clip.packets.front()->pts, to = from;
            for (auto &p : clip.packets)
                if (!p->stream_index)
                    to = max(to, p->pts + 1);
            for (size_t i = 0; i < clip.apps.size(); i++) {
                if (clip.apps[i].first * clip.fps >= to * 48000 ||
                    (i + 1 < clip.apps.size() && clip.apps[i + 1].first * clip.fps <= from * 48000))
                    continue;
                for (size_t n = 0; n < 2; n++) {
                    auto &name = clip.apps[i].second[n];
                    if (name.empty() || find(seen[n].begin(), seen[n].end(), name) != seen[n].end())
                        continue;
                    seen[n].push_back(name);
                    result[n] += (result[n].empty() ? "" : ", ") + name;
                }
            }
        }
        return result;
    }
    void write(const deque<Job> &chunks) {

        fs::create_directories(dir);
        SYSTEMTIME t;
        GetLocalTime(&t);
        wchar_t name[120];
        swprintf_s(name, L"Replay_%04d-%02d-%02d_%02d-%02d-%02d", t.wYear, t.wMonth, t.wDay, t.wHour,
                   t.wMinute, t.wSecond);
        fs::path path, tmp;
        for (int i = 0;; i++) {
            path = dir / (wstring(name) + (i ? L"_" + to_wstring(i) : L"") + (mkv ? L".mkv" : L".mp4"));
            tmp = path;
            tmp += L".part";
            if (!fs::exists(path) && !fs::exists(tmp))
                break;
        }
        const auto names = titles(chunks);
        AVFormatContext *o = nullptr;
        check(avformat_alloc_output_context2(&o, nullptr, mkv ? "matroska" : "mp4", nullptr));
        try {
            for (int index = 0; index <= tracks; index++) {
                auto p = index ? audio : video;
                auto s = avformat_new_stream(o, nullptr);
                check(avcodec_parameters_copy(s->codecpar, p.get()));
                if (index) {
                    auto [role, title] = trackName(tracks, index, names);
                    av_dict_set(&s->metadata, "title", title.c_str(), 0);
                    av_dict_set(&s->metadata, "handler_name", role.c_str(), 0);
                    s->disposition = index == 1 ? AV_DISPOSITION_DEFAULT : 0;
                }
                s->time_base = {1, s->index ? 48000 : fps};
                if (!index && !mkv && chunks.size() > 1 && video->codec_id == AV_CODEC_ID_H264)
                    s->codecpar->codec_tag = MKTAG('a', 'v', 'c', '3');
                if (!s->index) {
                    bool mixed = any_of(chunks.begin(), chunks.end(), [&](const Job &other) {
                        return other.video->width != video->width || other.video->height != video->height;
                    });
                    s->sample_aspect_ratio = s->codecpar->sample_aspect_ratio =
                        mixed ? AVRational{0, 1} : p->sample_aspect_ratio;
                    s->avg_frame_rate = {fps, 1};
                }
            }
            check(avio_open(&o->pb, (const char *)tmp.u8string().c_str(), AVIO_FLAG_WRITE));
            check(avformat_write_header(o, nullptr));
            int64_t offset = 0;
            for (auto &clip : chunks) {
                auto base = clip.packets.front()->pts;
                int64_t length = 0;
                for (auto &p : clip.packets) {
                    AVPacket pkt{};
                    if (&clip != this && p == clip.packets.front() && clip.video->extradata_size > 0) {
                        int n = clip.video->extradata_size;
                        check(av_new_packet(&pkt, n + p->size));
                        memcpy(pkt.data, clip.video->extradata, n);
                        memcpy(pkt.data + n, p->data, p->size);
                        check(av_packet_copy_props(&pkt, p.get()));
                    } else
                        check(av_packet_ref(&pkt, p.get()));
                    int i = pkt.stream_index;
                    AVRational tb{1, i ? 48000 : fps};
                    if (!i)
                        length = max<int64_t>(length, pkt.pts - base + 1);
                    pkt.pts = pkt.dts = pkt.pts - av_rescale_q(base, {1, fps}, tb);
                    if (pkt.pts < 0) {
                        av_packet_unref(&pkt);
                        continue;
                    }
                    pkt.pts += av_rescale_q(offset, {1, fps}, tb);
                    pkt.dts = pkt.pts;
                    if (!i && !pkt.duration)
                        pkt.duration = 1;
                    av_packet_rescale_ts(&pkt, tb, o->streams[i]->time_base);
                    check(av_interleaved_write_frame(o, &pkt));
                }
                offset += length;
            }
            check(av_write_trailer(o));
            check(avio_closep(&o->pb));
            check(MoveFileW(tmp.c_str(), path.c_str()) ? 0 : -1);
        } catch (...) {
            avio_closep(&o->pb);
            avformat_free_context(o);
            DeleteFileW(tmp.c_str());
            throw;
        }
        avformat_free_context(o);
    }
};
mutex lockJobs;
condition_variable ready;
deque<deque<Job>> jobs;
void writer() {
    for (;;) {
        unique_lock l(lockJobs);
        ready.wait(l, [] { return stopAll || !jobs.empty(); });
        if (jobs.empty())
            return;
        auto j = std::move(jobs.front());
        jobs.pop_front();
        l.unlock();
        bool ok = true;
        try {
            j.front().write(j);
        } catch (...) {
            ok = false;
        }
        PostMessage(win, WM_APP + 2, ok, 0);
        pending--;
    }
}
atomic_long err;
void eventLog(const char *event, long code) {
    auto path = fs::path(ini).parent_path() / L"InstantReplay.log";
    error_code ec;
    auto size = fs::file_size(path, ec);
    FILE *log = _wfopen(path.c_str(), !ec && size > 262144 ? L"w" : L"a");
    if (!log)
        return;
    SYSTEMTIME t;
    GetLocalTime(&t);
    fprintf(log, "%04d-%02d-%02d %02d:%02d:%02d.%03d %s %s 0x%08lX desktop=%dx%d capture=%dx%d video=%dx%d gpu=%04x\n", t.wYear,
            t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond, t.wMilliseconds, event, stage, code,
            GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN), aw.load(), ah.load(),
            vw.load(), vh.load(), displayVendor.load());
    fclose(log);
}
fs::path outputFolder() {
    wchar_t dir[4096];
    ExpandEnvironmentStringsW(get(L"Replay", L"OutputDirectory", L"%USERPROFILE%\\Videos\\Replays").c_str(),
                              dir, 4096);
    return fs::path(dir);
}
bool shortTest = false, cycleTest = false;
atomic_int buffered, actualFps;
struct History {
    deque<Job> clips;
    size_t bytes = 0;
    void trim(int64_t cutoff, size_t limit) {
        while (!clips.empty()) {
            auto &clip = clips.front();
            auto &q = clip.packets;
            while (!q.empty()) {
                auto &p = q.front();
                if (!p->stream_index && (p->flags & AV_PKT_FLAG_KEY) && bytes <= limit &&
                    clip.start + p->pts * 1000000 / clip.fps >= cutoff)
                    break;
                bytes -= p->size;
                q.pop_front();
            }
            if (!q.empty())
                break;
            clips.pop_front();
        }
        mb = bytes >> 20;
        buffered = clips.empty() ? 0
                                 : int((us() - clips.front().start) / 1000000 -
                                       clips.front().packets.front()->pts / clips.front().fps);
    }
    // `last` is the newest frame wanted in the clip; -1 takes everything.
    void save(int64_t last = -1) {
        if (saves <= 0 || clips.empty())
            return;
        saves--;
        if (pending >= 3) {
            PostMessage(win, WM_APP + 2, 0, 0);
            return;
        }
        auto snapshot = clips;
        if (last >= 0) {
            auto &clip = snapshot.back();
            erase_if(clip.packets, [&](const Packet &p) {
                return p->stream_index ? p->pts * clip.fps >= (last + 1) * 48000 : p->pts > last;
            });
            if (clip.packets.empty())
                snapshot.pop_back();
            if (snapshot.empty())
                return;
        }
        {
            lock_guard l(lockJobs);
            jobs.push_back(std::move(snapshot));
            pending++;
        }
        ready.notify_one();
    }
};
void record(History &history) {
    stage = "DXGI-init";
    aw = ah = vw = vh = displayVendor = 0;
    Screen sc;
    sc.init();
    if (shortTest && history.clips.size() == 1)
        sc.w = 1920;
    if (testing) {
        sc.sw = sc.w;
        sc.sh = sc.h;
    }
    aw = sc.sw;
    ah = sc.sh;
    vw = sc.w;
    vh = sc.h;
    stage = "video-init";
    int fps = num(L"Capture", L"FPS", 60, 1, 60), sec = num(L"Replay", L"DurationSeconds", 120, 1, 600);
    size_t limit = size_t(num(L"Replay", L"MaxBufferMB", 512, 16, 4096)) << 20;
    Codec v, audio[5];
    int tracks = num(L"Audio", L"Tracks", 1, 1, 5);
    bool mkv = !_wcsicmp(get(L"Replay", L"OutputFormat").c_str(), L"MKV");
    VideoPath path;
    path.init(sc, v, fps);
    auto input = path.source;
    stage = "AAC-init";
    for (int n = 0; n < tracks; ++n) {
        auto &a = audio[n];
        a.init("aac");
        auto ac = a.c;
        ac->sample_fmt = AV_SAMPLE_FMT_FLTP;
        ac->sample_rate = 48000;
        ac->time_base = {1, 48000};
        ac->bit_rate = num(L"Audio", L"BitrateKbps", 192, 64, 320) * 1000;
        av_channel_layout_default(&ac->ch_layout, 2);
        check(avcodec_open2(ac, nullptr, nullptr));
        auto af = a.f;
        af->format = ac->sample_fmt;
        af->sample_rate = 48000;
        af->nb_samples = 1024;
        av_channel_layout_default(&af->ch_layout, 2);
        check(av_frame_get_buffer(af, 0));
    }
    int audioSeen = audioVersion;
    auto appTitles = [] {
        auto choice = AudioChoice::read();
        return vector<string>{appTitle(choice.first), appTitle(choice.second)};
    };
    auto apps = appTitles();
    bool systemOn = yes(L"Audio", L"SystemAudio", true);
    // A second, or more at low FPS, so a slow frame does not lose sound.
    size_t capacity = size_t(AudioDelay) + max(48000, 3 * 48000 / fps);
    AudioCapture capture;
    if (!testing)
        capture.start(tracks, systemOn, capacity);
    auto sysRing = capture.sys.input.ring, appRing = capture.app.input.ring, micRing = capture.m.input.ring,
         secondRing = capture.sessions.second.input.ring;
    vector<shared_ptr<Ring>> otherRings;
    vector<float> sysBuf(2048), appBuf(2048), micBuf(2048), secondBuf(2048), otherBuf(2048), scratch(2048);
    auto videoParams = v.params(), audioParams = audio[0].params();
    auto dir = testing ? fs::path(L"test") : outputFolder();
    int64_t start = us(), tick = 0, sample = 0;
    const int64_t opened = start;
    bool started = false;
    // Video packets arrive from the encoder thread a few frames late. Audio packets wait in
    // audioPending until the video has caught up, so History stays in time order: trim cuts at
    // video keyframes and must not discard audio that belongs after them.
    deque<Packet> audioPending, fromEncoder;
    int64_t clipStart = 0, videoNext = 0; // video pts of the clip's first frame and after the newest
    auto store = [&](const Packet &p) {
        history.bytes += p->size;
        prof.live.encoded += p->size;
        history.clips.back().packets.push_back(p);
    };
    auto encodeAudio = [&](Codec &enc, int i, bool flush = false) {
        check(avcodec_send_frame(enc.c, flush ? nullptr : enc.f));
        for (;;) {
            Packet p(av_packet_alloc(), [](auto *p) { av_packet_free(&p); });
            if (!p)
                throw long(AVERROR(ENOMEM));
            int r = avcodec_receive_packet(enc.c, p.get());
            if (r == AVERROR(EAGAIN) || (flush && r == AVERROR_EOF))
                break;
            check(r);
            p->stream_index = i;
            audioPending.push_back(std::move(p));
        }
    };
    VideoEncoder encoder(v.c);
    auto collect = [&] {
        encoder.drain(fromEncoder);
        for (auto &p : fromEncoder) {
            p->stream_index = 0;
            if (!started) {
                if (!(p->flags & AV_PKT_FLAG_KEY))
                    continue;
                history.clips.push_back({videoParams, audioParams, {}, dir, fps, tracks, mkv, start, {{0, apps}}});
                started = true;
                clipStart = p->pts;
            }
            store(p);
            videoNext = p->pts + 1; // No B-frames: video packets come in pts order.
        }
        fromEncoder.clear();
        while (!audioPending.empty()) {
            auto &a = audioPending.front();
            if (!started) {
                // Keep about two seconds until the first keyframe arrives.
                if (audioPending.size() <= size_t(tracks) * 94)
                    break;
            } else if (a->pts * fps >= videoNext * 48000)
                break;
            else if (a->pts * fps >= clipStart * 48000)
                store(a);
            audioPending.pop_front();
        }
    };
    // Mixes and encodes sound up to the given position from the start of the clip.
    auto mixAudio = [&](int64_t until) {
        while (sample + 1024 <= until) {
            for (int n = 0; n < tracks; n++) {
                auto f = audio[n].f;
                check(av_frame_make_writable(f));
                f->pts = sample;
            }
            if (!testing) {
                auto at = start * 6 / 125 + sample;
                sysRing->read(at, sysBuf.data(), 1024);
                micRing->read(at, micBuf.data(), 1024);
                if (tracks >= 4) {
                    appRing->read(at, appBuf.data(), 1024);
                    fill(otherBuf.begin(), otherBuf.end(), 0.f);
                    capture.sessions.sources(otherRings);
                    for (auto &ring : otherRings) {
                        ring->read(at, scratch.data(), 1024);
                        for (int i = 0; i < 2048; i++)
                            otherBuf[i] += scratch[i];
                    }
                }
                if (tracks == 5)
                    secondRing->read(at, secondBuf.data(), 1024);
            }
            for (int k = 0; k < 1024; k++)
                for (int j = 0; j < 2; j++) {
                    int at = 2 * k + j;
                    float left = shortTest && sample + k < 48000 ? 0
                                 : testing                       ? float(.1 * sin((sample + k) * .0576))
                                                                 : sysBuf[at];
                    float isolated = tracks < 4 ? 0
                                     : testing  ? float(.08 * sin((sample + k) * .1728))
                                                : appBuf[at];
                    float chat = tracks != 5 ? 0
                                 : testing   ? float(.05 * sin((sample + k) * .251))
                                             : secondBuf[at];
                    float others = tracks < 4  ? 0
                                   : testing   ? float(.06 * sin((sample + k) * .355))
                                               : otherBuf[at];
                    float voice = shortTest && sample + k < 48000 ? 0
                                  : testing                       ? float(.1 * sin((sample + k) * .1152))
                                                                  : micBuf[at];
                    for (int n = 0; n < tracks; n++) {
                        float val = tracks == 5   ? (n == 0   ? left + voice
                                                     : n == 1 ? isolated
                                                     : n == 2 ? chat
                                                     : n == 3 ? others
                                                              : voice)
                                    : tracks == 4 ? (n == 0   ? clamp(left + voice, -1.f, 1.f)
                                                     : n == 1 ? isolated
                                                     : n == 2 ? others
                                                              : voice)
                                    : tracks == 1 || (tracks == 3 && n == 0) ? clamp(left + voice, -1.f, 1.f)
                                    : n == tracks - 1                        ? voice
                                                                             : left;
                        ((float *)audio[n].f->data[j])[k] = clamp(val, -1.f, 1.f);
                    }
                }
            for (int n = 0; n < tracks; n++)
                encodeAudio(audio[n], n + 1);
            sample += 1024;
        }
    };
    auto finishSegment = [&] {
        encoder.finish();
        mixAudio(tick * 48000 / fps);
        for (int n = 0; n < tracks; ++n)
            encodeAudio(audio[n], n + 1, true);
        collect();
        history.trim(us() - (sec + 1) * 1000000LL, limit);
        history.save();
    };
    int64_t saveAt = -1;
    try {
    while (live) {
        auto now = us();
        auto wait = start + tick * 1000000 / fps - now;
        prof.tick(now);
        if (wait > 0) {
            Span span(Idle);
            this_thread::sleep_for(chrono::microseconds(wait));
            continue;
        }
        // Late ticks are encoded back to back instead of skipped, so timestamps stay contiguous:
        // editors such as Kdenlive treat a single missing frame as a variable frame rate.
        // Only a stall longer than a quarter of a second leaves a gap.
        auto actual = (now - start) * fps / 1000000;
        if (actual - tick > max(1, fps / 4)) {
            drops += actual - tick;
            prof.live.dropped += actual - tick;
            tick = actual;
        } else if (actual > tick)
            prof.live.late++;
        stage = "DXGI-frame";
        if (!sc.read(input, int(tick))) {
            // A new duplication delivers the current image at once. Without it nothing would be
            // recorded, so report the error and open the display again.
            if (us() - opened > 3000000)
                throw long(DXGI_ERROR_WAIT_TIMEOUT);
            Span span(Idle);
            Sleep(10);
            start = us();
            tick = 0;
            continue;
        }
        if (shortTest && tick < fps + 3)
            memset(input->data[0], tick < fps ? 0 : 255, input->linesize[0] * sc.h);
        stage = "video-frame";
        AVFrame *frame;
        {
            Span span(Convert);
            frame = path.produce();
        }
        frame->pts = tick;
        {
            Span span(Handoff);
            stage = "video-encode";
            encoder.push(frame);
        }
        // Frames in system memory are uploaded to the encoder: BGRA, or NV12 after swscale.
        if (!sc.gpu && !testing)
            prof.live.toDevice += size_t(sc.w) * sc.h * (path.convert ? 3 : 8) / 2;
        prof.live.ticks++;
        frames++;
        if (err.exchange(0))
            PostMessage(win, WM_APP + 4, 0, 0);
        if (!tick)
            eventLog("ready", 0);
        stage = "audio";
        if (int latest = audioVersion; latest != audioSeen) {
            audioSeen = latest;
            apps = appTitles();
            if (started)
                history.clips.back().apps.push_back({(us() - start) * 6 / 125, apps});
        }
        auto mixStart = us();
        mixAudio((tick + 1) * 48000 / fps - AudioDelay);
        auto bufferStart = us();
        prof.add(AudioMix, bufferStart - mixStart);
        stage = "video-encode";
        collect();
        history.trim(now - (sec + 1) * 1000000LL, limit);
        if (history.clips.empty())
            started = false;
        if (cycleTest && tick >= fps * 2) {
            live = false;
            break;
        }
        if (shortTest && tick >= fps * 2) {
            if (history.clips.size() < 3) {
                stage = "simulated-mode-change";
                throw long(DXGI_ERROR_ACCESS_LOST);
            }
            saves++;
            live = false;
        } else if (testing && !win && (tick == fps * 3 || tick == fps * 4 || tick >= fps * 121)) {
            saves++;
            if (tick >= fps * 121)
                live = false;
        }
        // A hotkey must include the frame currently being captured. Keep encoding
        // while waiting for its packet, without closing a running encoder.
        if (saves > 0 && saveAt < 0)
            saveAt = tick;
        // Sound arrives AudioDelay later; frames after the requested one are left out.
        if (live && saveAt >= 0 && videoNext > saveAt && sample >= (saveAt + 1) * 48000 / fps + 2048) {
            history.save(saveAt);
            saveAt = -1;
        }
        prof.add(Buffer, us() - bufferStart);
        tick++;
    }
    } catch (long) {
        finishSegment();
        throw;
    }
    finishSegment();
}

void worker() {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    timeBeginPeriod(1);
    // MMCSS keeps the capture loop scheduled on time when the CPU is busy, without the
    // starvation risk of a realtime priority class.
    DWORD task = 0;
    HANDLE mmcss = AvSetMmThreadCharacteristicsW(L"Capture", &task);
    if (mmcss)
        boost |= 1;
    History history;
    prof.reset();
    int failures = 0, simulated = 0;
    while (live) {
        auto before = frames.load();
        try {
            record(history);
        } catch (long r) {
            err = r;
        } catch (...) {
            err = -1;
        }
        if (frames != before)
            failures = 0;
        if (err) {
            history.trim(us() - (num(L"Replay", L"DurationSeconds", 120, 1, 600) + 1) * 1000000LL, SIZE_MAX);
            history.save();
            sound = 0;
            if (++failures <= 3 || failures % 30 == 0)
                eventLog("failed", err);
        }
        if (testing && (!shortTest || err != DXGI_ERROR_ACCESS_LOST || ++simulated >= 3))
            break;
        if (err) {
            if (failures == 3)
                PostMessage(win, WM_APP + 3, 0, 0);
            for (int i = 0; i < (failures < 3 ? 2 : 20) && live; i++)
                Sleep(100);
        }
    }
    if (mmcss)
        AvRevertMmThreadCharacteristics(mmcss);
    boost &= ~1;
    timeEndPeriod(1);
    CoUninitialize();
}
int probe() {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    int result = 0;
    try {
        Screen screen;
        screen.init();
        Codec pic;
        pic.f->format = AV_PIX_FMT_BGRA;
        pic.f->width = screen.w;
        pic.f->height = screen.h;
        Input input;
        input.open(false, 0, false);
        HWND h = CreateWindowW(L"STATIC", L"", WS_POPUP | SS_WHITERECT, 24, 24, 96, 96, nullptr, nullptr,
                               GetModuleHandle(nullptr), nullptr);
        SetWindowPos(h, HWND_TOPMOST, 24, 24, 96, 96, SWP_NOACTIVATE | SWP_SHOWWINDOW);
        UpdateWindow(h);
        MessageBeep(MB_OK);
        for (int i = 0; i < 90; i++) {
            Sleep(16);
            if (screen.read(pic.f, i) &&
                (*(unsigned *)(pic.f->data[0] + 48 * pic.f->linesize[0] + 48 * 4) & 0xffffff) == 0xffffff)
                result |= 1;
            input.poll(true, false, us());
            if (input.cap.p)
                result |= 2;
            if (input.ring->peak() > .0001f)
                result |= 4;
        }
        DestroyWindow(h);
    } catch (long r) {
        result = r;
    }
    CoUninitialize();
    return result;
}
thread capture;
#include "ui.inc"
NOTIFYICONDATAW icon{};
UINT taskbar;
void notify(const wchar_t *s) {
    icon.uFlags = NIF_INFO;
    wcscpy_s(icon.szInfoTitle, L"Instant Replay");
    wcscpy_s(icon.szInfo, s);
    Shell_NotifyIconW(NIM_MODIFY, &icon);
}
void tip(DWORD action = NIM_MODIFY) {
    icon.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    icon.hIcon = LoadIconW(GetModuleHandle(nullptr), MAKEINTRESOURCEW(!live ? 2 : err ? 3 : 1));
    swprintf_s(icon.szTip, L"Instant Replay • %ls • %d s / %lu MiB",
               !live ? tr(L"Выключено", L"Idle")
               : err ? tr(L"Ошибка", L"Error")
               : mic ? tr(L"Запись + микрофон", L"Recording + mic")
                     : tr(L"Запись", L"Recording"),
               buffered.load(), mb.load());
    Shell_NotifyIconW(action, &icon);
}
void toggle() {
    if (live) {
        live = false;
        capture.join();
        saves = 0;
        mb = 0;
        sound = 0;
        buffered = 0;
    } else {
        live = true;
        err = 0;
        frames = drops = 0;
        capture = thread(worker);
    }
    tip();
}
#include "settings.inc"
LRESULT CALLBACK proc(HWND h, UINT msg, WPARAM w, LPARAM l) {
    if (msg == taskbar && taskbar) {
        tip(NIM_ADD);
        return 0;
    }
    switch (msg) {
    case WM_APP + 1:
        if (l == WM_RBUTTONUP || l == WM_LBUTTONUP) {
            HMENU menu = CreatePopupMenu();
            vector<wstring> programs; // Menu items 100... choose the first application, 200... the second.
            AppendMenuW(menu, live ? 0 : MF_GRAYED, 1, tr(L"Сохранить повтор", L"Save replay"));
            AppendMenuW(menu, 0, 2,
                        live ? tr(L"Остановить мгновенный повтор", L"Stop replay")
                             : tr(L"Начать мгновенный повтор", L"Start replay"));
            AppendMenuW(menu, mic ? MF_CHECKED : 0, 3,
                        mic ? tr(L"Выключить микрофон", L"Mute microphone")
                            : tr(L"Включить микрофон", L"Enable microphone"));
            audioMenu(menu, programs);
            AppendMenuW(menu, 0, 8, tr(L"Открыть папку с повторами", L"Open replay folder"));
            AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
            AppendMenuW(menu, 0, 4, tr(L"Настройки…", L"Settings…"));

            AppendMenuW(menu, 0, 6, tr(L"Диагностика", L"Diagnostics"));
            AppendMenuW(menu, 0, 7, tr(L"Выход", L"Exit"));
            POINT p;
            GetCursorPos(&p);
            SetForegroundWindow(h);
            int id = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, p.x, p.y, 0, h, nullptr);
            DestroyMenu(menu);
            if (id >= 100)
                chooseApplication(id / 100 - 1, programs[id % 100]);
            else if (id)
                PostMessage(h, WM_COMMAND, id, 0);
        }
        return 0;
    case WM_APP + 2:
        if (!w)
            notify(tr(L"Не удалось сохранить повтор. Проверьте папку, место и очередь.",
                      L"Save failed. Check the folder, free space and queue."));
        else {
            if (yes(L"General", L"SoundNotifications", true))
                MessageBeep(MB_OK);
        }
        return 0;
    case WM_APP + 4:
        tip();
        return 0;
    case WM_APP + 5:
        audioVersion++;
        return 0;
    case WM_APP + 3:
        if (err) {
            tip();
            notify(tr(L"Запись прервана. Повтор через 2 с. Подробности в InstantReplay.log",
                      L"Capture interrupted. Retrying in 2 s. Check InstantReplay.log."));
        }
        return 0;
    case WM_HOTKEY:
    case WM_COMMAND:
        switch (w) {
        case 1:
            if (live && saves < 3)
                saves++;
            else
                notify(!live ? tr(L"Сначала включите мгновенный повтор через трей или горячую клавишу.",
                                  L"Start buffering from the tray or use the shortcut first.")
                             : tr(L"Буфер недоступен", L"Buffer unavailable"));
            break;
        case 2:
            toggle();
            break;
        case 3:
            mic = !mic;
            tip();
            break;
        case 5:
            WritePrivateProfileStringW(L"Audio", L"RecordOther", AudioChoice::read().other ? L"false" : L"true",
                                       ini.c_str());
            audioVersion++;
            break;
        case 4:
            DialogBoxW(GetModuleHandle(nullptr), MAKEINTRESOURCEW(101), h, settings);
            break;

        case 6:
            diagnostics(h);
            break;
        case 8: {
            auto dir = outputFolder();
            error_code ec;
            fs::create_directories(dir, ec);
            if (ec || (INT_PTR)ShellExecuteW(h, L"open", dir.c_str(), nullptr, nullptr, SW_SHOWNORMAL) <= 32)
                notify(tr(L"Не удалось открыть папку с повторами", L"Cannot open the replay folder"));
            break;
        }
        case 7:
            PostQuitMessage(0);
            break;
        }
        return 0;
    case WM_TIMER:
        if (w == 43) {
            sampleStats();
            if (live)
                tip();
        }
        if (w == 42)
            PostQuitMessage(0);
        return 0;
    case WM_CLOSE:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(h, msg, w, l);
}
// Draws every kind of pointer on the red and green test picture, partly outside of it, and
// checks the pixels. Returns 0, or 6 and more for what is wrong.
int cursorTest(Screen &sc) {
    const unsigned red = 0xc81e14, green = 0x1ec814;
    Com<ID3D11Texture2D> copy;
    D3D11_TEXTURE2D_DESC td{};
    sc.image->GetDesc(&td);
    td.BindFlags = 0;
    td.Usage = D3D11_USAGE_STAGING;
    td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    check(sc.d->CreateTexture2D(&td, nullptr, &copy.p));
    auto matches = [&](int x, int y, unsigned want) {
        sc.c->CopyResource(copy.p, sc.image.p);
        D3D11_MAPPED_SUBRESOURCE m{};
        check(sc.c->Map(copy.p, 0, D3D11_MAP_READ, 0, &m));
        auto p = (const uint8_t *)m.pData + y * m.RowPitch + x * 4;
        bool same = true;
        for (int n = 0; n < 3; n++)
            same &= abs(p[n] - int(want >> 8 * n & 255)) <= 1;
        sc.c->Unmap(copy.p, 0);
        return same;
    };
    auto &cursor = sc.cursor;
    auto show = [&](int x, int y) {
        cursor.restore(sc.c.p, sc.image.p);
        cursor.x = x;
        cursor.y = y;
        cursor.visible = true;
        cursor.draw(sc.c.p, sc.image.p, sc.sw, sc.sh);
    };
    const int right = sc.sw - 2, bottom = sc.sh - 2;
    // Four columns: black, white, the screen unchanged, the screen inverted.
    const uint8_t masks[8]{0x3f, 0x3f, 0x3f, 0x3f, 0x5f, 0x5f, 0x5f, 0x5f};
    DXGI_OUTDUPL_POINTER_SHAPE_INFO info{DXGI_OUTDUPL_POINTER_SHAPE_TYPE_MONOCHROME, 8, 8, 1, {}};
    cursor.setShape(sc.d.p, info, masks);
    show(10, 20);
    if (!matches(10, 20, 0) || !matches(11, 23, 0xffffff) || !matches(12, 20, red) ||
        !matches(13, 20, red ^ 0xffffff) || !matches(10, 24, red))
        return 6;
    show(right, bottom); // Moved: the old place is restored, the rest is cut off at the corner.
    if (!matches(10, 20, red) || !matches(13, 20, red) || !matches(right, bottom, 0) ||
        !matches(right + 1, bottom + 1, 0xffffff))
        return 7;
    show(-1, -1);
    if (!matches(right, bottom, green) || !matches(0, 0, 0xffffff) || !matches(2, 2, red ^ 0xffffff))
        return 8;
    // Colour with opacity: opaque blue, half white, transparent.
    unsigned colours[3]{0xff0000ff, 0x80ffffff, 0x00ffffff};
    cursor.restore(sc.c.p, sc.image.p);
    info = {DXGI_OUTDUPL_POINTER_SHAPE_TYPE_COLOR, 3, 1, 12, {}};
    cursor.setShape(sc.d.p, info, (const uint8_t *)colours);
    show(40, 40);
    if (!matches(40, 40, 0x0000ff) || !matches(41, 40, 0xe48f8a) || !matches(42, 40, red) || !matches(0, 0, red))
        return 9;
    // Colour with a mask: replaced, then inverted by the given bits.
    unsigned masked[2]{0x00123456, 0xffff00ff};
    cursor.restore(sc.c.p, sc.image.p);
    info = {DXGI_OUTDUPL_POINTER_SHAPE_TYPE_MASKED_COLOR, 2, 1, 8, {}};
    cursor.setShape(sc.d.p, info, (const uint8_t *)masked);
    show(50, 50);
    if (!matches(50, 50, 0x123456) || !matches(51, 50, red ^ 0xff00ff))
        return 10;
    cursor.restore(sc.c.p, sc.image.p);
    return matches(50, 50, red) && matches(51, 50, red) ? 0 : 11;
}
int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR args, int) {
    wchar_t file[MAX_PATH];
    GetModuleFileNameW(nullptr, file, MAX_PATH);
    ini = (fs::path(file).parent_path() / L"config.ini").wstring();
    if (wstring(args) == L"--cycle-test") {
        cycleTest = testing = true;
        for (int i = 0; i < 3; i++) {
            live = true;
            frames = drops = 0;
            thread t(worker);
            t.join();
            if (err)
                return err;
            char result[100];
            sprintf_s(result, "released frames=%lu missed=%lu", frames.load(), drops.load());
            eventLog(result, 0);
            Sleep(500);
        }
        return 0;
    }
    if (wstring(args) == L"--gpu-test") {
        // The display as it is, a square image stretched to the video, and the same through memory.
        for (int pass = 0; pass < 3; pass++) try {
            Screen sc;
            sc.init();
            if (pass)
                sc.sw = sc.sh = 1080;
            if (pass == 1 && !sc.stretched())
                sc.sw = 1440;
            // Left half red, right half green, to see where the pixels go.
            auto pixels = make_unique<unsigned[]>(size_t(sc.sw) * sc.sh);
            for (size_t i = 0; i < size_t(sc.sw) * sc.sh; i++)
                pixels[i] = int(i % sc.sw) < sc.sw / 2 ? 0xffc81e14 : 0xff1ec814;
            sc.initImage();
            sc.c->UpdateSubresource(sc.image.p, 0, nullptr, pixels.get(), sc.sw * 4, 0);
            if (!pass) {
                if (int wrong = cursorTest(sc))
                    return wrong;
            }
            if (pass == 2) {
                if (!sc.stretched())
                    continue;
                sc.ensureStaging();
                sc.process(sc.full.p, 0);
                sc.c->CopyResource(sc.staging[0].p, sc.full.p);
                D3D11_MAPPED_SUBRESOURCE m{};
                check(sc.c->Map(sc.staging[0].p, 0, D3D11_MAP_READ, 0, &m));
                bool same = true;
                for (int y : {0, sc.h / 2, sc.h - 1})
                    for (int x : {0, sc.w / 2 - 8, sc.w / 2 + 8, sc.w - 1}) {
                        auto p = (const uint8_t *)m.pData + y * m.RowPitch + x * 4;
                        unsigned want = x < sc.w / 2 ? 0xc81e14 : 0x1ec814;
                        for (int n = 0; n < 3; n++)
                            same &= abs(p[n] - int(want >> 8 * n & 255)) <= 3;
                    }
                sc.c->Unmap(sc.staging[0].p, 0);
                if (!same)
                    return 5;
                continue;
            }
            Codec video;
            VideoPath path;
            path.init(sc, video, 60);
            if (!sc.gpu)
                return 3;
            int count = 0;
            for (int i = 0; i < 40; i++) {
                auto f = path.source;
                av_frame_unref(f);
                check(av_hwframe_get_buffer(sc.gpu, f, 0));
                sc.transfer(f);
                AVFrame *frame = path.produce();
                frame->pts = i;
                int sent = avcodec_send_frame(video.c, frame);
                av_frame_free(&frame);
                check(sent);
                AVPacket pkt{};
                while (avcodec_receive_packet(video.c, &pkt) >= 0) {
                    count++;
                    av_packet_unref(&pkt);
                }
            }
            if (!count)
                return 4;
        } catch (long e) {
            return e;
        }
        return 0;
    }
    if (wstring(args) == L"--display-test") {
        try {
            for (int i = 0; i < 3; i++) {
                Screen sc;
                sc.init();
                aw = sc.sw;
                ah = sc.sh;
                vw = sc.w;
                vh = sc.h;
                stage = "DXGI-open";
                eventLog("ready", 0);
            }
            return 0;
        } catch (long r) {
            eventLog("failed", r);
            return r;
        }
    }
    if (wstring(args) == L"--probe")
        return probe();
    if (wstring(args) == L"--audio-test") {
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        int status = 0;
        try {
            Input source;
            source.open(false, GetCurrentProcessId(), false);
            PlaySoundW(L"tone.wav", nullptr, SND_FILENAME | SND_ASYNC | SND_NODEFAULT);
            for (int i = 0; i < 90; i++) {
                Sleep(15);
                source.poll(true, false, us(), GetCurrentProcessId());
                if (source.ring->peak() > .0001f)
                    status = 1;
            }
        } catch (long e) {
            CoUninitialize();
            return e;
        }
        CoUninitialize();
        return status ? 0 : 1;
    }
    if (wstring(args) == L"--preview-en" || wstring(args) == L"--preview-ru") {
        english = wstring(args) == L"--preview-en";
        dark = !english;
        HWND preview = CreateDialogW(inst, MAKEINTRESOURCEW(101), nullptr, settings);
        if (!preview)
            return 2;
        SetDlgItemTextW(preview, 212, L"%USERPROFILE%\\Videos\\Replays");
        SendDlgItemMessageW(preview, 213, CB_SETCURSEL, 0, 0);
        ShowWindow(preview, SW_SHOWNOACTIVATE);
        UpdateWindow(preview);
        auto finish = GetTickCount64() + 3600;
        while (IsWindow(preview) && GetTickCount64() < finish) {
            MSG msg;
            while (PeekMessage(&msg, nullptr, 0, 0, PM_REMOVE)) {
                TranslateMessage(&msg);
                DispatchMessage(&msg);
            }
            Sleep(20);
        }
        DestroyWindow(preview);
        return 0;
    }
    if (wstring(args) == L"--settings-test") {
        HWND dialog = CreateDialogW(inst, MAKEINTRESOURCEW(101), nullptr, settings);
        if (!dialog)
            return 2;
        wchar_t caption[120];
        GetWindowTextW(dialog, caption, 120);
        bool valid = SendDlgItemMessageW(dialog, 213, CB_GETCOUNT, 0, 0) >= 2 &&
                     wstring(caption).find(L"Настройки") != wstring::npos &&
                     SendDlgItemMessageW(dialog, 207, CB_GETCOUNT, 0, 0) == 5 &&
                     SendDlgItemMessageW(dialog, 201, CB_GETCOUNT, 0, 0) == 2 &&
                     GetDlgItemInt(dialog, 204, nullptr, FALSE) > 0;
        DestroyWindow(dialog);
        return valid ? 0 : 3;
    }
    bool hot = wstring(args) == L"--hotkey-test";
    shortTest = wstring(args) == L"--segment-test";
    testing = shortTest || wstring(args) == L"--test";
    thread writerThread(writer);
    if (testing) {
        live = true;
        worker();
    } else {
        HANDLE guard = CreateMutexW(nullptr, FALSE, L"Local\\InstantReplayDXGI");
        if (GetLastError() != ERROR_ALREADY_EXISTS) {
            WNDCLASSW wc{};
            wc.hInstance = inst;
            wc.lpfnWndProc = proc;
            wc.lpszClassName = L"InstantReplayDXGI";
            RegisterClassW(&wc);
            win = CreateWindowW(wc.lpszClassName, L"Instant Replay", 0, 0, 0, 0, 0, nullptr, nullptr, inst,
                                nullptr);
            taskbar = RegisterWindowMessageW(L"TaskbarCreated");
            icon.cbSize = sizeof(icon);
            icon.uID = 1;
            icon.hWnd = win;
            icon.hIcon = LoadIcon(nullptr, IDI_APPLICATION);
            icon.uCallbackMessage = WM_APP + 1;
            if (hot)
                testing = true;
            CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
            configure();
            startProfiler();
            tip(NIM_ADD);
            SetTimer(win, 43, 1000, nullptr);
            if (hot || yes(L"General", L"StartBufferOnLaunch", false))
                toggle();
            if (hot) {
                SetTimer(win, 42, 5000, nullptr);
            }
            MSG msg;
            while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }
            if (live)
                toggle();
            stopProfiler();
            Shell_NotifyIconW(NIM_DELETE, &icon);
            DestroyWindow(win);
            CoUninitialize();
        }
        if (guard)
            CloseHandle(guard);
    }
    {
        lock_guard l(lockJobs);
        stopAll = true;
    }
    ready.notify_one();
    writerThread.join();
    return err;
}
