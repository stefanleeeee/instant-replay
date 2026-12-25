#include <commctrl.h>
#include <uxtheme.h>
#include <dwmapi.h>
#include <shlobj.h>
#include <psapi.h>
#include <pdh.h>
bool english = false, dark = false;
const wchar_t *tr(const wchar_t *ru, const wchar_t *en) { return english ? en : ru; }
const wchar_t *keyNames[] = {L"SaveReplay", L"ToggleBuffer", L"ToggleMicrophone"};
wstring shortcut(int i) { return get(L"Hotkeys", keyNames[i], (L"CTRL+ALT+F" + to_wstring(10 - i)).c_str()); }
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
// Programs with a window on the taskbar: executable name and window title.
map<wstring, wstring> windowPrograms() {
    struct Search {
        map<DWORD, wstring> names;
        map<wstring, wstring> found;
    } search;
    HANDLE h = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (h == INVALID_HANDLE_VALUE)
        return {};
    PROCESSENTRY32W p{};
    p.dwSize = sizeof(p);
    if (Process32FirstW(h, &p))
        do
            search.names[p.th32ProcessID] = p.szExeFile;
        while (Process32NextW(h, &p));
    CloseHandle(h);
    EnumWindows(
        [](HWND w, LPARAM l) -> BOOL {
            auto &search = *(Search *)l;
            wchar_t title[128];
            DWORD cloaked = 0, pid = 0;
            auto style = GetWindowLongW(w, GWL_EXSTYLE);
            if (!IsWindowVisible(w) || (style & WS_EX_TOOLWINDOW) ||
                (GetWindow(w, GW_OWNER) && !(style & WS_EX_APPWINDOW)) || !GetWindowTextW(w, title, 128) ||
                (SUCCEEDED(DwmGetWindowAttribute(w, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked))
                return TRUE;
            GetWindowThreadProcessId(w, &pid);
            // Store apps are shown inside a window of another process.
            if (!_wcsicmp(search.names[pid].c_str(), L"ApplicationFrameHost.exe"))
                EnumChildWindows(
                    w,
                    [](HWND child, LPARAM out) -> BOOL {
                        DWORD inner = 0;
                        GetWindowThreadProcessId(child, &inner);
                        if (inner == *(DWORD *)out)
                            return TRUE;
                        *(DWORD *)out = inner;
                        return FALSE;
                    },
                    (LPARAM)&pid);
            auto &name = search.names[pid];
            // Every program started from Explorer is its child, so Explorer would mean all of them.
            if (pid != GetCurrentProcessId() && !name.empty() && _wcsicmp(name.c_str(), L"explorer.exe") &&
                _wcsicmp(name.c_str(), L"ApplicationFrameHost.exe"))
                search.found.emplace(name, title);
            return TRUE;
        },
        (LPARAM)&search);
    return search.found;
}
bool writeApplications(const wstring &first, const wstring &second) {
    auto text = second.empty() ? first : first + L";" + second;
    return WritePrivateProfileStringW(L"Audio", L"Application", text.c_str(), ini.c_str());
}
void chooseApplication(int slot, const wstring &name) {
    auto choice = AudioChoice::read();
    auto &mine = slot ? choice.second : choice.first, &its = slot ? choice.first : choice.second;
    if (!name.empty() && !_wcsicmp(name.c_str(), its.c_str()))
        its = mine; // Taken from the other track: swap.
    mine = name;
    writeApplications(choice.first, choice.second);
    audioVersion++;
}
HWND settingsWindow;
void audioMenu(HMENU menu, vector<wstring> &programs) {
    int tracks = num(L"Audio", L"Tracks", 1, 1, 5);
    auto choice = AudioChoice::read();
    bool usable = tracks >= 4 && !settingsWindow && yes(L"Audio", L"SystemAudio", true);
    auto windows = usable ? windowPrograms() : map<wstring, wstring>{};
    programs = {L""};
    for (auto &name : {choice.first, choice.second}) // Selected ones are listed even when not running.
        if (!name.empty() && find_if(windows.begin(), windows.end(), [&](auto &w) {
                                 return !_wcsicmp(w.first.c_str(), name.c_str());
                             }) == windows.end())
            windows[name] = tr(L"окна нет", L"no window");
    for (auto &[name, title] : windows)
        if (programs.size() < 60)
            programs.push_back(name);
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    for (int slot = 0; slot < (tracks == 5 ? 2 : 1); slot++) {
        auto &current = slot ? choice.second : choice.first;
        auto label = wstring(tr(L"Приложение ", L"Application ")) + to_wstring(slot + 1) + L": " +
                     (current.empty() ? tr(L"нет", L"none") : current.c_str());
        if (!usable) {
            AppendMenuW(menu, MF_GRAYED, 0, tr(L"Приложение отдельно: режим 4–5 дорожек", L"Separate app: needs 4–5 tracks"));
            break;
        }
        HMENU list = CreatePopupMenu();
        for (size_t i = 0; i < programs.size(); i++) {
            wstring text = tr(L"Нет (тишина)", L"None (silence)");
            if (i) {
                auto title = windows[programs[i]];
                if (title.size() > 40)
                    title = title.substr(0, 39) + L"…";
                for (size_t at = 0; (at = title.find(L'&', at)) != wstring::npos; at += 2)
                    title.insert(at, 1, L'&');
                text = programs[i] + L"\t" + title;
            }
            AppendMenuW(list, _wcsicmp(programs[i].c_str(), current.c_str()) ? 0 : MF_CHECKED,
                        100 * (slot + 1) + i, text.c_str());
        }
        AppendMenuW(menu, MF_POPUP, (UINT_PTR)list, label.c_str());
    }
    AppendMenuW(menu, (usable ? 0 : MF_GRAYED) | (choice.other ? MF_CHECKED : 0), 5,
                tr(L"Записывать остальные программы (other)", L"Record the other programs (other)"));
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
}
void fillPrograms(HWND h, int id) {
    wchar_t text[260];
    GetDlgItemTextW(h, id, text, 260);
    SendDlgItemMessageW(h, id, CB_RESETCONTENT, 0, 0);
    SendDlgItemMessageW(h, id, CB_ADDSTRING, 0, (LPARAM)tr(L"(нет)", L"(none)"));
    for (auto &[name, title] : windowPrograms())
        SendDlgItemMessageW(h, id, CB_ADDSTRING, 0, (LPARAM)name.c_str());
    SetDlgItemTextW(h, id, text);
}
void refreshEstimate(HWND h) {
    int n = SendDlgItemMessageW(h, 207, CB_GETCURSEL, 0, 0) + 1;
    for (int id : {217, 226})
        EnableWindow(GetDlgItem(h, id), n >= 4);
    EnableWindow(GetDlgItem(h, 225), n == 5);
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
    int gpuVendor = displayVendor;
    auto adapter = gpuVendor == 0x10de ? L"NVIDIA" : gpuVendor == 0x1002 ? L"AMD" : gpuVendor == 0x8086 ? L"Intel" : L"?";
    auto size = to_wstring(aw) + L" × " + to_wstring(ah);
    if (aw != vw || ah != vh)
        size += L" → " + to_wstring(vw) + L" × " + to_wstring(vh);
    swprintf_s(report,
               L"Instant Replay " IR_VERSION L"\nDXGI %ls → %ls → %ls / %ls\n%ls     %d FPS\nCPU %.1f%%    "
               L"RAM %lu MiB    VRAM %ls\n%ls %lu     %ls %lu\n%ls %d s / %lu "
               L"MiB\n%ls %d\n%ls %ls   %ls %ls   App %ls\nMMCSS %ls   GPU priority %ls\nHRESULT 0x%08lX",
               adapter, gpuRoute ? L"D3D11" : L"RAM", engines[backend], formats[codecId], size.c_str(),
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
