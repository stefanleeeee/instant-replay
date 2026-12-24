INT_PTR CALLBACK settings(HWND h, UINT msg, WPARAM w, LPARAM) {
    if ((msg == WM_CTLCOLORDLG || msg == WM_CTLCOLORSTATIC || msg == WM_CTLCOLOREDIT ||
         msg == WM_CTLCOLORLISTBOX || msg == WM_CTLCOLORBTN) &&
        GetPropW(h, L"Night")) {
        static HBRUSH bg = CreateSolidBrush(RGB(30, 32, 37)), edit = CreateSolidBrush(RGB(48, 52, 59));
        bool light = msg == WM_CTLCOLOREDIT || msg == WM_CTLCOLORLISTBOX;
        SetTextColor((HDC)w, RGB(241, 244, 248));
        SetBkColor((HDC)w, light ? RGB(48, 52, 59) : RGB(30, 32, 37));
        return (INT_PTR)(light ? edit : bg);
    }
    if (msg == WM_DESTROY && h && win) {
        settingsWindow = nullptr;
        bindAll();
        tip();
    }
    if (msg == WM_INITDIALOG) {
        settingsWindow = h;
        SetDlgItemTextW(h, 321, L"Instant Replay   /   " IR_VERSION);
        SetWindowTextW(h, tr(L"Instant Replay  —  Настройки", L"Instant Replay  —  Settings"));
        if (english) {
            const struct {
                int id;
                const wchar_t *text;
            } labels[] = {
#include "labels.inc"
            };
            for (auto &item : labels)
                SetDlgItemTextW(h, item.id, item.text);
        }
        for (int i = 0; i < 3; i++) {
            if (win)
                UnregisterHotKey(win, i + 1);
            SetDlgItemTextW(h, 220 + i, shortcut(i).c_str());
            SetWindowSubclass(GetDlgItem(h, 220 + i), keyEdit, 1, 0);
        }
        CheckDlgButton(h, 219, dark);
        CheckDlgButton(h, 223, fs::exists(linkPath()));
        CheckDlgButton(h, 224, yes(L"General", L"StartBufferOnLaunch"));
        auto sources = AudioChoice::read();
        for (int id : {217, 225}) {
            fillPrograms(h, id);
            SendDlgItemMessageW(h, id, CB_LIMITTEXT, 120, 0);
            SetDlgItemTextW(h, id, (id == 217 ? sources.first : sources.second).c_str());
        }
        CheckDlgButton(h, 226, sources.other);
        auto list = [&](int id, initializer_list<const wchar_t *> values, int index) {
            for (auto value : values)
                SendDlgItemMessageW(h, id, CB_ADDSTRING, 0, (LPARAM)value);
            SendDlgItemMessageW(h, id, CB_SETCURSEL, index, 0);
        };
        list(201, {L"MP4", L"MKV"}, !_wcsicmp(get(L"Replay", L"OutputFormat").c_str(), L"MKV"));
        list(207,
             {tr(L"Одна общая", L"Mix"), tr(L"Система и микрофон отдельно", L"System + microphone"),
              tr(L"Общая + система + микрофон", L"Mix + system + microphone"),
              tr(L"Общая + приложение + прочие + микрофон", L"Mix + app + others + microphone"),
              tr(L"Микс + 2 приложения + прочие + микрофон", L"Mix + 2 apps + others + microphone")},
             num(L"Audio", L"Tracks", 1, 1, 5) - 1);
        list(214, {L"Performance", L"Balanced", L"Quality", L"Custom"}, num(L"Video", L"Profile", 3, 0, 3));
        list(215, {L"Auto", L"NVIDIA NVENC", L"AMD AMF", L"Intel Quick Sync"},
             choice(engines, get(L"Video", L"Encoder")));
        list(216, {L"H.264 / AVC", L"H.265 / HEVC", L"AV1"}, choice(formats, get(L"Video", L"Codec")));
        list(218, {L"Русский", L"English"}, english);
        list(213, {tr(L"Основной монитор Windows", L"Windows primary display")}, 0);
        DISPLAY_DEVICEW d{};
        d.cb = sizeof(d);
        for (DWORD i = 0; EnumDisplayDevicesW(nullptr, i, &d, 0); i++) {
            if (!(d.StateFlags & DISPLAY_DEVICE_ATTACHED_TO_DESKTOP))
                continue;
            DEVMODEW dm{};
            dm.dmSize = sizeof(dm);
            if (!EnumDisplaySettingsW(d.DeviceName, ENUM_CURRENT_SETTINGS, &dm))
                continue;
            wstring label = wstring(d.DeviceName) + L"   " + to_wstring(dm.dmPelsWidth) + L" × " +
                            to_wstring(dm.dmPelsHeight);
            if (d.StateFlags & DISPLAY_DEVICE_PRIMARY_DEVICE)
                label += tr(L"  (основной)", L"  (primary)");
            auto idx = SendDlgItemMessageW(h, 213, CB_ADDSTRING, 0, (LPARAM)label.c_str());
            if (get(L"Capture", L"Display") == d.DeviceName)
                SendDlgItemMessageW(h, 213, CB_SETCURSEL, idx, 0);
        }
        SetDlgItemInt(h, 202, num(L"Replay", L"DurationSeconds", 120, 1, 600), FALSE);
        SetDlgItemInt(h, 203, num(L"Video", L"BitrateKbps", 25000, 15000, 50000) / 1000, FALSE);
        SetDlgItemInt(h, 204, num(L"Capture", L"FPS", 60, 1, 60), FALSE);
        CheckDlgButton(h, 205, _wcsicmp(get(L"Capture", L"AspectRatioMode").c_str(), L"Native") != 0);
        CheckDlgButton(h, 206, yes(L"General", L"SoundNotifications", true));
        CheckDlgButton(h, 208, yes(L"Audio", L"SystemAudio", true));
        CheckDlgButton(h, 209, yes(L"Audio", L"Microphone"));
        SetDlgItemInt(h, 210, num(L"Audio", L"SystemVolume", 100, 0, 200), FALSE);
        SetDlgItemInt(h, 211, num(L"Audio", L"MicVolume", 100, 0, 200), FALSE);
        SendDlgItemMessageW(h, 212, EM_SETLIMITTEXT, 2047, 0);
        SetDlgItemTextW(h, 212,
                        get(L"Replay", L"OutputDirectory", L"%USERPROFILE%\\Videos\\Replays").c_str());
        refreshEstimate(h);
        updateStyle(h, dark);
        return TRUE;
    }
    if (msg != WM_COMMAND)
        return FALSE;
    auto id = LOWORD(w), code = HIWORD(w);
    if ((id == 217 || id == 225) && code == CBN_DROPDOWN)
        fillPrograms(h, id);
    if (id == 219 && code == BN_CLICKED)
        updateStyle(h, IsDlgButtonChecked(h, 219));
    if (id == 214 && code == CBN_SELCHANGE) {
        int index = SendDlgItemMessageW(h, 214, CB_GETCURSEL, 0, 0);
        if (index >= 0 && index < 3) {
            SetDlgItemInt(h, 203, index == 0 ? 15 : index == 1 ? 25 : 40, FALSE);
            SendDlgItemMessageW(h, 214, CB_SETCURSEL, index, 0);
        }
    }
    if ((id == 203 || id == 204) && code == EN_CHANGE && GetFocus() == GetDlgItem(h, id))
        SendDlgItemMessageW(h, 214, CB_SETCURSEL, 3, 0);
    if ((code == EN_CHANGE && (id == 202 || id == 203)) || (id == 207 && code == CBN_SELCHANGE))
        refreshEstimate(h);
    if (LOWORD(w) == IDCANCEL) {
        EndDialog(h, 0);
        return TRUE;
    }
    if (LOWORD(w) != IDOK)
        return FALSE;
    if (!win)
        return TRUE;
    auto field = [&](int id) {
        BOOL valid;
        int x = GetDlgItemInt(h, id, &valid, FALSE);
        return valid ? x : -1;
    };
    auto flag = [&](int id) { return IsDlgButtonChecked(h, id) ? L"true" : L"false"; };
    auto selection = [&](int id) { return SendDlgItemMessageW(h, id, CB_GETCURSEL, 0, 0); };
    int sec = field(202), rate = field(203), fps = field(204), sys = field(210), voice = field(211);
    wchar_t path[2048];
    GetDlgItemTextW(h, 212, path, 2048);
    if (sec < 1 || sec > 600 || rate < 15 || rate > 50 || fps < 1 || fps > 60 || sys < 0 || sys > 200 ||
        voice < 0 || voice > 200 || !*path) {
        MessageBoxW(h,
                    tr(L"Укажите папку, 1–600 секунд, 15–50 Мбит/с, 1–60 кадров/с и уровни 0–200%.",
                       L"Choose a folder, 1–600 seconds, 15–50 Mbps, 1–60 FPS and levels from 0 to 200%."),
                    tr(L"Проверьте значения", L"Check settings"), MB_ICONWARNING);
        return TRUE;
    }
    auto program = [&](int id) {
        wchar_t text[260]{};
        GetDlgItemTextW(h, id, text, 260);
        auto name = trimmed(text);
        if (name == tr(L"(нет)", L"(none)"))
            return wstring();
        if (!name.empty() && _wcsicmp(fs::path(name).extension().c_str(), L".exe"))
            name += L".exe";
        return name;
    };
    auto first = program(217), second = program(225);
    if (selection(207) >= 3) {
        auto good = [](const wstring &name) { return name.find_first_of(L";\\/:*?<>|\"") == wstring::npos; };
        if (!IsDlgButtonChecked(h, 208) || !good(first) || !good(second) ||
            (selection(207) == 4 && !first.empty() && !_wcsicmp(first.c_str(), second.c_str()))) {
            MessageBoxW(h,
                        tr(L"Включите системный звук и выберите разные программы из списка или введите имя .exe.",
                           L"Enable system audio and choose different programs or enter an .exe name."),
                        L"Instant Replay", MB_ICONWARNING);
            return TRUE;
        }
    }
    wchar_t keys[3][80]{};
    bool valid = true;
    for (int i = 0; i < 3; i++) {
        GetDlgItemTextW(h, 220 + i, keys[i], 80);
        for (int j = 0; j < i; j++)
            if (!_wcsicmp(keys[j], keys[i]))
                valid = false;
        if (!bindKey(i, keys[i]))
            valid = false;
    }
    for (int i = 0; i < 3; i++)
        UnregisterHotKey(win, i + 1);
    if (!valid) {
        MessageBoxW(h, tr(L"Горячие клавиши совпадают или заняты.", L"Shortcut conflict or duplicate."),
                    L"Instant Replay", MB_ICONWARNING);
        return TRUE;
    }
    int needed = (sec + 1) * (rate * 1000 + 5 * 320) / 8000 + 16;
    int budget = num(L"Replay", L"MaxBufferMB", 512, 16, 4096);
    if (needed > budget) {
        auto message =
            tr(L"Увеличить лимит буфера до ", L"Increase buffer size to ") + to_wstring(needed) + L" MiB?";
        if (MessageBoxW(h, message.c_str(), L"Instant Replay", MB_YESNO | MB_DEFBUTTON2) != IDYES)
            return TRUE;
        budget = needed;
    }
    struct Value {
        const wchar_t *group, *key;
        wstring value;
    };
    vector<Value> values;
    auto put = [&](const wchar_t *group, const wchar_t *key, wstring value) {
        values.push_back({group, key, std::move(value)});
    };
    for (int i = 0; i < 3; i++)
        put(L"Hotkeys", keyNames[i], keys[i]);
    put(L"General", L"Language", selection(218) ? L"en" : L"ru");
    put(L"General", L"Dark", flag(219));
    put(L"General", L"StartWithWindows", flag(223));
    put(L"General", L"StartBufferOnLaunch", flag(224));
    put(L"Audio", L"Application", second.empty() ? first : first + L";" + second);
    put(L"Audio", L"RecordOther", flag(226));
    put(L"Video", L"Profile", to_wstring(selection(214)));
    put(L"Video", L"Preset", selection(214) == 0 ? L"P1" : selection(214) == 2 ? L"P5" : L"P2");
    put(L"Video", L"Encoder", engines[selection(215)]);
    put(L"Video", L"Codec", formats[selection(216)]);
    put(L"Replay", L"MaxBufferMB", to_wstring(budget));
    put(L"Replay", L"OutputFormat", selection(201) ? L"MKV" : L"MP4");
    put(L"Replay", L"DurationSeconds", to_wstring(sec));
    put(L"Replay", L"OutputDirectory", path);
    put(L"Video", L"BitrateKbps", to_wstring(rate * 1000));
    wchar_t monitor[256]{};
    GetDlgItemTextW(h, 213, monitor, 256);
    put(L"Capture", L"Display",
        selection(213) > 0 ? wstring(monitor).substr(0, wstring(monitor).find(L" ")) : L"Primary");
    put(L"Capture", L"FPS", to_wstring(fps));
    put(L"Capture", L"AspectRatioMode", IsDlgButtonChecked(h, 205) ? L"Auto" : L"Native");
    put(L"General", L"SoundNotifications", flag(206));
    put(L"Audio", L"Tracks", to_wstring(selection(207) + 1));
    put(L"Audio", L"SystemAudio", flag(208));
    put(L"Audio", L"Microphone", flag(209));
    put(L"Audio", L"SystemVolume", to_wstring(sys));
    put(L"Audio", L"MicVolume", to_wstring(voice));
    // These apply while recording; anything else needs a new capture and an empty buffer.
    auto changed = [&](const Value &v) { return get(v.group, v.key) != v.value; };
    bool restart = live && any_of(values.begin(), values.end(), [&](const Value &v) {
                       wstring group = v.group, key = v.key;
                       return group != L"General" && group != L"Hotkeys" && key != L"Application" &&
                              key != L"RecordOther" && key != L"Microphone" && changed(v);
                   });
    if (restart &&
        MessageBoxW(h,
                    tr(L"Применение настроек очистит текущий буфер и возобновит запись. Продолжить?",
                       L"Applying settings will clear the current buffer and restart capture. Continue?"),
                    L"Instant Replay", MB_YESNO | MB_DEFBUTTON2 | MB_ICONWARNING) != IDYES)
        return TRUE;
    if (!setStartup(IsDlgButtonChecked(h, 223))) {
        MessageBoxW(h, tr(L"Не удалось изменить автозапуск.", L"Could not update startup shortcut."),
                    L"Instant Replay", MB_ICONERROR);
        return TRUE;
    }
    if (restart)
        toggle();
    bool ok = true, voiceChanged = false;
    for (auto &v : values) {
        voiceChanged |= !wcscmp(v.key, L"Microphone") && changed(v);
        if (!WritePrivateProfileStringW(v.group, v.key, v.value.c_str(), ini.c_str()))
            ok = false;
    }
    audioVersion++;
    bool voiceNow = mic; // Turned on or off from the tray.
    configure();
    if (!voiceChanged)
        mic = voiceNow;
    if (restart)
        toggle();
    if (!ok) {
        MessageBoxW(h,
                    tr(L"Не удалось записать все параметры. Проверьте доступ к config.ini.",
                       L"Some settings could not be saved. Check config.ini permissions."),
                    L"Instant Replay", MB_ICONERROR);
        return TRUE;
    }
    EndDialog(h, 1);
    return TRUE;
}
