// Capture loop profiler. The capture thread adds wall time per stage and the bytes it moves,
// and publishes a one-second window that diagnostics and the CSV sampler read.
// handoff: waiting for room in the encoder thread's queue.
enum Stage { Idle, Acquire, Copy, MapWait, Convert, Handoff, AudioMix, Buffer, StageCount };
const char *stageNames[StageCount] = {"idle", "acquire", "copy", "map", "convert", "handoff", "audio", "buffer"};
struct LoopStats {
    int64_t wall = 0;   // microseconds covered by the window
    int64_t thread = 0; // CPU time of the capture thread in the window, microseconds
    int64_t total[StageCount]{}, peak[StageCount]{};
    // late: frames encoded a whole interval or more after their slot while catching up.
    uint64_t ticks = 0, fresh = 0, dropped = 0, late = 0;
    // Bytes: GPU to system memory (staging copies), system memory to GPU (encoder uploads),
    // copies inside video memory, and compressed output.
    uint64_t toHost = 0, toDevice = 0, onDevice = 0, encoded = 0;
    // Encoder thread: time inside send_frame and receive_packet, total and longest frame.
    int64_t encoderBusy = 0, encoderPeak = 0;
};
struct Profiler {
    LoopStats live; // capture thread only
    int64_t since = 0, cpu = 0;
    mutex lock;
    LoopStats last;
    int64_t stamp = 0; // us() when `last` was published, 0 when none
    atomic<int64_t> encoderBusy{0}, encoderPeak{0}; // written by the encoder thread
    void encoder(int64_t t) {
        encoderBusy += t;
        auto peak = encoderPeak.load();
        while (t > peak && !encoderPeak.compare_exchange_weak(peak, t)) {
        }
    }
    void add(Stage s, int64_t t) {
        live.total[s] += t;
        live.peak[s] = max(live.peak[s], t);
    }
    static int64_t threadTime() {
        FILETIME a, b, kernel, user;
        if (!GetThreadTimes(GetCurrentThread(), &a, &b, &kernel, &user))
            return 0;
        auto ticks = [](FILETIME f) { return int64_t((uint64_t(f.dwHighDateTime) << 32) + f.dwLowDateTime); };
        return (ticks(kernel) + ticks(user)) / 10;
    }
    void tick(int64_t now) {
        if (!since) {
            since = now;
            cpu = threadTime();
            return;
        }
        if (now - since < 1000000)
            return;
        auto used = threadTime();
        live.wall = now - since;
        live.thread = used - cpu;
        live.encoderBusy = encoderBusy.exchange(0);
        live.encoderPeak = encoderPeak.exchange(0);
        {
            lock_guard l(lock);
            last = live;
            stamp = now;
        }
        live = {};
        since = now;
        cpu = used;
    }
    void reset() {
        live = {};
        since = 0;
        encoderBusy = encoderPeak = 0;
        lock_guard l(lock);
        last = {};
        stamp = 0;
    }
    bool snapshot(LoopStats &out, int64_t &when) {
        lock_guard l(lock);
        out = last;
        when = stamp;
        return stamp != 0;
    }
} prof;
struct Span {
    Stage s;
    int64_t t = us();
    explicit Span(Stage stage) : s(stage) {}
    ~Span() { prof.add(s, us() - t); }
};
