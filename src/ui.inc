#include <commctrl.h>
#include <uxtheme.h>
#include <dwmapi.h>
#include <shlobj.h>
#include <psapi.h>
#include <pdh.h>
bool english = false, dark = false;
const wchar_t *tr(const wchar_t *ru, const wchar_t *en) { return english ? en : ru; }
const wchar_t *keyNames[] = {L"SaveReplay", L"ToggleBuffer", L"ToggleMicrophone"};
wstring shortcut(int i) { return get(L"Hotkeys", keyNames[i], (L"ALT+SHIFT+F" + to_wstring(10 - i)).c_str()); }
bool bindKey(int i, wstring k) {
    CharUpperBuffW(k.data(), DWORD(k.size()));
    UINT mod = MOD_NOREPEAT;
    if (k.find(L"ALT+") != wstring::npos)
        mod |= MOD_ALT;
    if (k.find(L"CTRL+") != wstring::npos)
        mod |= MOD_CONTROL;
    if (k.find(L"SHIFT+") != wstring::npos)
        mod |= MOD_SHIFT;
    auto last = k.substr(k.rfind(L'+') + 1);
    int f = last.size() > 1 && last[0] == 'F' ? _wtoi(last.c_str() + 1) : 0;
    UINT vk = f > 0 && f <= 24 ? VK_F1 + f - 1 : last.size() == 1 ? last[0] : 0;
    return vk && RegisterHotKey(win, i + 1, mod, vk);
}
void bindAll() {
    for (int i = 0; i < 3; i++)
        UnregisterHotKey(win, i + 1);
    for (int i = 0; i < 3; i++)
        if (!bindKey(i, shortcut(i)))
            MessageBoxW(win, shortcut(i).c_str(), tr(L"Сочетание недоступно", L"Shortcut unavailable"),
                        MB_ICONWARNING);
}
LRESULT CALLBACK keyEdit(HWND h, UINT msg, WPARAM key, LPARAM l, UINT_PTR, DWORD_PTR) {
    if (msg == WM_CHAR || msg == WM_SYSCHAR || msg == WM_PASTE || msg == WM_CUT)
        return 0;
    if ((msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN) && key != VK_TAB && key != VK_ESCAPE) {
        wstring s;
        if (GetKeyState(VK_CONTROL) < 0)
            s += L"CTRL+";
        if (GetKeyState(VK_MENU) < 0)
            s += L"ALT+";
        if (GetKeyState(VK_SHIFT) < 0)
            s += L"SHIFT+";
        if (key >= VK_F1 && key <= VK_F24)
            s += L"F" + to_wstring(key - VK_F1 + 1);
        else if (!s.empty() && ((key >= 'A' && key <= 'Z') || (key >= '0' && key <= '9')))
            s += wchar_t(key);
        else
            return 0;
        SetWindowTextW(h, s.c_str());
        return 0;
    }
    return DefSubclassProc(h, msg, key, l);
}
fs::path linkPath() {
    wchar_t dir[MAX_PATH];
    if (FAILED(SHGetFolderPathW(nullptr, CSIDL_STARTUP, nullptr, 0, dir)))
        return {};
    return fs::path(dir) / L"Instant Replay (Portable).lnk";
}
bool setStartup(bool enable) {
    auto file = linkPath();
    if (file.empty())
        return false;
    error_code ec;
    if (fs::exists(file, ec) == enable)
        return !ec;
    if (!enable) {
        Com<IShellLinkW> target;
        Com<IPersistFile> existing;
        wchar_t path[MAX_PATH]{};
        if (FAILED(
                CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&target.p))) ||
            FAILED(target->QueryInterface(IID_PPV_ARGS(&existing.p))) ||
            FAILED(existing->Load(file.c_str(), STGM_READ)) ||
            FAILED(target->GetPath(path, MAX_PATH, nullptr, SLGP_RAWPATH)) ||
            fs::path(path).filename() != L"InstantReplay.exe")
            return false;
        return fs::remove(file, ec);
    }
    Com<IShellLinkW> link;
    Com<IPersistFile> save;
    wchar_t exe[MAX_PATH];
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    return SUCCEEDED(
               CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&link.p))) &&
           SUCCEEDED(link->SetPath(exe)) && SUCCEEDED(link->QueryInterface(IID_PPV_ARGS(&save.p))) &&
           SUCCEEDED(save->Save(file.c_str(), TRUE));
}
void configure() {
    english = get(L"General", L"Language") == L"en";
    dark = yes(L"General", L"Dark");
    mic = yes(L"Audio", L"Microphone");
    bindAll();
}
void refreshEstimate(HWND h) {
    int n = SendDlgItemMessageW(h, 207, CB_GETCURSEL, 0, 0) + 1;
    EnableWindow(GetDlgItem(h, 217), n >= 4);
    SetDlgItemTextW(
        h, 313,
        n == 5 ? tr(L"Два приложения · cs2.exe;Discord.exe", L"Two apps · cs2.exe;Discord.exe")
               : tr(L"Приложение для отдельной дорожки (.exe)", L"App for the isolated track (.exe)"));
    auto seconds = min(600u, GetDlgItemInt(h, 202, nullptr, FALSE));
    auto rate = min(50u, GetDlgItemInt(h, 203, nullptr, FALSE));
    auto size = seconds * (rate * 1000 + n * num(L"Audio", L"BitrateKbps", 192, 64, 320)) / 8388;
    SetDlgItemTextW(h, 230, (L"RAM ≈ " + to_wstring(size) + L" MiB").c_str());
}
void updateStyle(HWND h, bool value) {
    BOOL flag = value;
    DwmSetWindowAttribute(h, 20, &flag, sizeof(flag));
    SetPropW(h, L"Night", (HANDLE)(INT_PTR)value);
    EnumChildWindows(
        h,
        [](HWND child, LPARAM night) -> BOOL {
            SetWindowTheme(child, night ? L"DarkMode_Explorer" : L"Explorer", nullptr);
            return TRUE;
        },
        value);
    RedrawWindow(h, nullptr, nullptr, RDW_INVALIDATE | RDW_ALLCHILDREN | RDW_ERASE);
}

long vramMB() {
    PDH_HQUERY q{};
    PDH_HCOUNTER counter{};
    long total = -1;
    if (PdhOpenQueryW(nullptr, 0, &q))
        return -1;
    if (!PdhAddEnglishCounterW(q, L"\\GPU Process Memory(*)\\Dedicated Usage", 0, &counter) &&
        !PdhCollectQueryData(q)) {
        DWORD bytes = 0, count = 0;
        PdhGetFormattedCounterArrayW(counter, PDH_FMT_LARGE, &bytes, &count, nullptr);
        if (bytes) {
            auto data = make_unique<BYTE[]>(bytes);
            auto entries = (PDH_FMT_COUNTERVALUE_ITEM_W *)data.get();
            if (!PdhGetFormattedCounterArrayW(counter, PDH_FMT_LARGE, &bytes, &count, entries)) {
                auto prefix = L"pid_" + to_wstring(GetCurrentProcessId()) + L"_";
                for (DWORD i = 0; i < count; i++)
                    if (wstring(entries[i].szName).starts_with(prefix)) {
                        if (total < 0)
                            total = 0;
                        total += long(entries[i].FmtValue.largeValue >> 20);
                    }
            }
        }
    }
    PdhCloseQuery(q);
    return total;
}
double cpuPercent = 0;
void sampleStats() {
    static auto last = us();
    static uint64_t previous = 0;
    static auto count = frames.load();
    FILETIME start, end, kernel, user;
    if (!GetProcessTimes(GetCurrentProcess(), &start, &end, &kernel, &user))
        return;
    auto ticks = [](FILETIME f) { return (uint64_t(f.dwHighDateTime) << 32) + f.dwLowDateTime; };
    auto current = ticks(kernel) + ticks(user);
    auto now = us();
    auto delta = now - last;
    if (delta > 0 && previous) {
        cpuPercent = (current - previous) * 10.0 / delta / max(1u, thread::hardware_concurrency());
        actualFps = live && frames >= count ? int((frames - count) * 1000000.0 / delta + .5) : 0;
    }
    count = frames;
    last = now;
    previous = current;
}
void diagnostics(HWND h) {
    PROCESS_MEMORY_COUNTERS mem{sizeof(mem)};
    GetProcessMemoryInfo(GetCurrentProcess(), &mem, sizeof(mem));
    long gpu = vramMB();
    wchar_t report[1024];
    swprintf_s(report,
               L"Instant Replay " IR_VERSION L"\nDXGI → %ls → %ls / %ls\n%d × %d     %d FPS\nCPU %.1f%%    "
               L"RAM %lu MiB    VRAM %ls\n%ls %lu     %ls %lu\n%ls %d s / %lu "
               L"MiB\n%ls %d\n%ls %ls   %ls %ls   App %ls\nMMCSS %ls   GPU priority %ls\nHRESULT 0x%08lX",
               gpuRoute ? L"D3D11" : L"RAM", engines[backend], formats[codecId], aw.load(), ah.load(),
               actualFps.load(), cpuPercent, (unsigned long)(mem.WorkingSetSize >> 20),
               gpu < 0 ? L"N/A" : (to_wstring(gpu) + L" MiB").c_str(), tr(L"Кадров", L"Frames"),
               frames.load(), tr(L"Пропущено", L"Dropped"), drops.load(), tr(L"Буфер", L"Buffer"),
               buffered.load(), mb.load(), tr(L"Очередь", L"Queue"), pending.load(),
               tr(L"Система", L"System"), sound & 1 ? L"ON" : L"OFF", tr(L"Микрофон", L"Mic"),
               sound & 2 ? L"ON" : L"OFF", sound & 4 ? L"ON" : L"OFF", boost & 1 ? L"ON" : L"OFF",
               boost & 2 ? L"ON" : L"OFF", err.load());
    wstring full = wstring(report) + profileSummary();
    wstring ask = full + tr(L"\n\nЭкспортировать отчёт без имён и путей рядом с EXE?",
                                       L"\n\nExport a report without names or paths next to the EXE?");
    if (MessageBoxW(h, ask.c_str(), tr(L"Диагностика", L"Diagnostics"), MB_YESNO | MB_DEFBUTTON2) == IDYES) {
        auto path = fs::path(ini).parent_path() / (L"Report-" + to_wstring(GetTickCount64()) + L".txt");
        FILE *f = _wfopen(path.c_str(), L"wb");
        if (f) {
            unsigned short bom = 0xfeff;
            fwrite(&bom, 2, 1, f);
            fwrite(full.c_str(), sizeof(wchar_t), full.size(), f);
            fclose(f);
        }
        MessageBoxW(h, path.c_str(), f ? L"Instant Replay" : L"Error", MB_OK);
    }
}
