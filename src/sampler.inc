// [Diagnostics] Profile=true: once a second, join the capture loop's last window with GPU engine
// load (PDH, as in Task Manager) and PCIe throughput (NVML, NVIDIA only), and append a CSV row.
#include <pdh.h>
#include <pdhmsg.h>
#include <map>
const wchar_t *tr(const wchar_t *ru, const wchar_t *en); // ui.inc
const wchar_t *engineTypes[] = {L"engtype_3D", L"engtype_Copy", L"engtype_VideoEncode",
                                L"engtype_VideoProcessing"};
constexpr int EngineCount = 4;
struct EngineLoad {
    // Busiest engine of each type: this process alone, and all processes together.
    double own[EngineCount]{}, all[EngineCount]{};
    bool valid = false;
};
struct GpuEngines {
    PDH_HQUERY query{};
    PDH_HCOUNTER counter{};
    ~GpuEngines() {
        if (query)
            PdhCloseQuery(query);
    }
    bool open() {
        if (query)
            return true;
        if (PdhOpenQueryW(nullptr, 0, &query))
            return false;
        if (PdhAddEnglishCounterW(query, L"\\GPU Engine(*)\\Utilization Percentage", 0, &counter)) {
            PdhCloseQuery(query);
            query = nullptr;
            return false;
        }
        PdhCollectQueryData(query); // Rates need a previous sample.
        return true;
    }
    EngineLoad sample() {
        EngineLoad r;
        if (!open() || PdhCollectQueryData(query))
            return r;
        DWORD bytes = 0, count = 0;
        PdhGetFormattedCounterArrayW(counter, PDH_FMT_DOUBLE, &bytes, &count, nullptr);
        if (!bytes)
            return r;
        auto data = make_unique<BYTE[]>(bytes);
        auto items = (PDH_FMT_COUNTERVALUE_ITEM_W *)data.get();
        if (PdhGetFormattedCounterArrayW(counter, PDH_FMT_DOUBLE, &bytes, &count, items))
            return r;
        // Instances look like pid_<pid>_luid_<adapter>_phys_<n>_eng_<n>_engtype_<type>.
        auto prefix = L"pid_" + to_wstring(GetCurrentProcessId()) + L"_";
        std::map<wstring, double> perEngine;
        for (DWORD i = 0; i < count; i++) {
            auto &value = items[i].FmtValue;
            if (value.CStatus != PDH_CSTATUS_VALID_DATA && value.CStatus != PDH_CSTATUS_NEW_DATA)
                continue;
            wstring name = items[i].szName;
            int type = -1;
            for (int k = 0; k < EngineCount; k++)
                if (name.ends_with(engineTypes[k]))
                    type = k;
            if (type < 0)
                continue;
            if (name.starts_with(prefix))
                r.own[type] = max(r.own[type], value.doubleValue);
            auto at = name.find(L"_luid_");
            if (at != wstring::npos)
                perEngine[name.substr(at)] += value.doubleValue;
        }
        for (auto &[engine, load] : perEngine)
            for (int k = 0; k < EngineCount; k++)
                if (engine.ends_with(engineTypes[k]))
                    r.all[k] = max(r.all[k], min(load, 100.0));
        r.valid = true;
        return r;
    }
};
// NVML ships with the NVIDIA driver. Throughput is per device and includes every process.
struct Nvml {
    using Init = int (*)();
    using Count = int (*)(unsigned *);
    using Handle = int (*)(unsigned, void **);
    using Throughput = int (*)(void *, int, unsigned *);
    HMODULE dll = nullptr;
    Init shutdown = nullptr;
    Throughput throughput = nullptr;
    vector<void *> devices;
    Nvml() {
        dll = LoadLibraryExW(L"nvml.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!dll)
            return;
        auto init = (Init)GetProcAddress(dll, "nvmlInit_v2");
        auto count = (Count)GetProcAddress(dll, "nvmlDeviceGetCount_v2");
        auto handle = (Handle)GetProcAddress(dll, "nvmlDeviceGetHandleByIndex_v2");
        shutdown = (Init)GetProcAddress(dll, "nvmlShutdown");
        throughput = (Throughput)GetProcAddress(dll, "nvmlDeviceGetPcieThroughput");
        if (!init || !count || !handle || !shutdown || !throughput || init()) {
            FreeLibrary(dll);
            dll = nullptr;
            return;
        }
        unsigned n = 0;
        if (!count(&n))
            for (unsigned i = 0; i < n; i++) {
                void *device = nullptr;
                if (!handle(i, &device))
                    devices.push_back(device);
            }
    }
    ~Nvml() {
        if (dll) {
            shutdown();
            FreeLibrary(dll);
        }
    }
    // KB/s over all NVIDIA devices: GPU to host (TX) and host to GPU (RX); -1 when unavailable.
    // Each call samples a 20 ms window.
    void pcie(long &tx, long &rx) {
        tx = rx = -1;
        if (!dll || devices.empty())
            return;
        tx = rx = 0;
        for (auto device : devices) {
            unsigned value = 0;
            if (!throughput(device, 0, &value))
                tx += long(value);
            if (!throughput(device, 1, &value))
                rx += long(value);
        }
    }
};
struct SystemSample {
    EngineLoad gpu;
    long pcieTx = -1, pcieRx = -1;
    double cpu = 0; // process CPU, percent of all cores
};
mutex sampleLock;
SystemSample lastSample;
atomic_bool profiling, samplerStop;
thread samplerThread;
void writeProfileRow(const LoopStats &loop, const SystemSample &s) {
    auto path = fs::path(ini).parent_path() / L"InstantReplay-profile.csv";
    string header = "time,width,height,route,encoder,frames,new_frames,dropped,thread_cpu_ms";
    for (string name : stageNames)
        header += "," + name + "_ms," + name + "_max_ms";
    header += ",other_ms,gpu_to_ram_MBps,ram_to_gpu_MBps,vram_copy_MBps,encoded_Mbps,process_cpu_pct";
    for (string kind : {"own", "all"})
        header += ",gpu_3d_" + kind + ",gpu_copy_" + kind + ",gpu_encode_" + kind + ",gpu_vp_" + kind;
    header += ",pcie_tx_MBps,pcie_rx_MBps,late_frames,encoder_busy_ms,encoder_max_ms\n";
    error_code ec;
    auto size = fs::file_size(path, ec);
    bool fresh = ec || !size || size > (32u << 20);
    if (!fresh) {
        // Start over when the columns changed since the file was written.
        char first[1024]{};
        FILE *old = _wfopen(path.c_str(), L"r");
        fresh = !old || !fgets(first, sizeof(first), old) || header != first;
        if (old)
            fclose(old);
    }
    FILE *f = _wfopen(path.c_str(), fresh ? L"w" : L"a");
    if (!f)
        return;
    if (fresh)
        fputs(header.c_str(), f);
    SYSTEMTIME t;
    GetLocalTime(&t);
    double seconds = max<int64_t>(loop.wall, 1) / 1e6;
    auto rate = [&](uint64_t bytes) { return bytes / seconds / 1048576; };
    fprintf(f, "%02d:%02d:%02d,%d,%d,%s,%ls,%llu,%llu,%llu,%.1f", t.wHour, t.wMinute, t.wSecond, aw.load(),
            ah.load(), gpuRoute ? "d3d11" : "ram", engines[backend], (unsigned long long)loop.ticks,
            (unsigned long long)loop.fresh, (unsigned long long)loop.dropped, loop.thread / 1000.0);
    int64_t accounted = 0;
    for (int i = 0; i < StageCount; i++) {
        accounted += loop.total[i];
        fprintf(f, ",%.2f,%.2f", loop.total[i] / 1000.0, loop.peak[i] / 1000.0);
    }
    fprintf(f, ",%.2f,%.1f,%.1f,%.1f,%.2f,%.1f", (loop.wall - accounted) / 1000.0, rate(loop.toHost),
            rate(loop.toDevice), rate(loop.onDevice), loop.encoded * 8 / seconds / 1e6, s.cpu);
    for (auto values : {s.gpu.own, s.gpu.all})
        for (int k = 0; k < EngineCount; k++)
            s.gpu.valid ? fprintf(f, ",%.1f", values[k]) : fprintf(f, ",");
    s.pcieTx < 0 ? fprintf(f, ",,") : fprintf(f, ",%.1f,%.1f", s.pcieTx / 1024.0, s.pcieRx / 1024.0);
    fprintf(f, ",%llu,%.2f,%.2f\n", (unsigned long long)loop.late, loop.encoderBusy / 1000.0,
            loop.encoderPeak / 1000.0);
    fclose(f);
}
void sampler() {
    GpuEngines gpuEngines;
    Nvml nvml;
    int64_t seen = 0, lastWall = us();
    auto processTime = [] {
        FILETIME a, b, kernel, user;
        if (!GetProcessTimes(GetCurrentProcess(), &a, &b, &kernel, &user))
            return int64_t(0);
        auto ticks = [](FILETIME f) { return int64_t((uint64_t(f.dwHighDateTime) << 32) + f.dwLowDateTime); };
        return (ticks(kernel) + ticks(user)) / 10;
    };
    int64_t lastCpu = processTime();
    while (!samplerStop) {
        for (int i = 0; i < 10 && !samplerStop; i++)
            Sleep(100);
        SystemSample s;
        s.gpu = gpuEngines.sample();
        nvml.pcie(s.pcieTx, s.pcieRx);
        auto now = us(), cpu = processTime();
        s.cpu = (cpu - lastCpu) * 100.0 / max<int64_t>(now - lastWall, 1) / max(1u, thread::hardware_concurrency());
        lastCpu = cpu;
        lastWall = now;
        {
            lock_guard l(sampleLock);
            lastSample = s;
        }
        LoopStats loop;
        int64_t stamp;
        if (!live || !prof.snapshot(loop, stamp) || stamp == seen)
            continue;
        seen = stamp;
        writeProfileRow(loop, s);
    }
}
void startProfiler() {
    profiling = yes(L"Diagnostics", L"Profile");
    if (!profiling)
        return;
    samplerStop = false;
    samplerThread = thread(sampler);
}
void stopProfiler() {
    samplerStop = true;
    if (samplerThread.joinable())
        samplerThread.join();
}
// Lines appended to the diagnostics report.
wstring profileSummary() {
    LoopStats loop;
    int64_t stamp;
    wchar_t line[512];
    wstring text;
    if (live && prof.snapshot(loop, stamp)) {
        double seconds = max<int64_t>(loop.wall, 1) / 1e6;
        auto ms = [&](Stage s) { return loop.total[s] / 1000.0 / seconds; };
        auto rate = [&](uint64_t bytes) { return bytes / seconds / 1048576; };
        swprintf_s(line,
                   L"\n%ls: %ls %.0f  acquire %.1f  copy %.1f  map %.1f  convert %.1f  handoff %.1f  audio %.1f"
                   L"\n%ls: %.1f ms/s, max %.1f ms"
                   L"\n%ls: GPU→RAM %.0f  RAM→GPU %.0f  VRAM %.0f MB/s   %ls %llu/%llu   %ls %llu",
                   tr(L"Цикл, мс/с", L"Loop, ms/s"), tr(L"ожидание", L"idle"), ms(Idle), ms(Acquire), ms(Copy),
                   ms(MapWait), ms(Convert), ms(Handoff), ms(AudioMix), tr(L"Поток кодирования", L"Encoder thread"),
                   loop.encoderBusy / 1000.0 / seconds, loop.encoderPeak / 1000.0,
                   tr(L"Шина (расчёт)", L"Bus (estimate)"),
                   rate(loop.toHost), rate(loop.toDevice), rate(loop.onDevice), tr(L"новых кадров", L"new frames"),
                   (unsigned long long)loop.fresh, (unsigned long long)loop.ticks, tr(L"догнано", L"late"),
                   (unsigned long long)loop.late);
        text += line;
    }
    if (profiling) {
        SystemSample s;
        {
            lock_guard l(sampleLock);
            s = lastSample;
        }
        if (s.gpu.valid) {
            swprintf_s(line, L"\nGPU %ls: 3D %.0f/%.0f  Copy %.0f/%.0f  Encode %.0f/%.0f  VP %.0f/%.0f %%",
                       tr(L"своё/всего", L"own/all"), s.gpu.own[0], s.gpu.all[0], s.gpu.own[1], s.gpu.all[1],
                       s.gpu.own[2], s.gpu.all[2], s.gpu.own[3], s.gpu.all[3]);
            text += line;
        }
        if (s.pcieTx >= 0) {
            swprintf_s(line, L"\nPCIe (NVML): GPU→CPU %.0f  CPU→GPU %.0f MB/s", s.pcieTx / 1024.0,
                       s.pcieRx / 1024.0);
            text += line;
        }
    }
    return text;
}
