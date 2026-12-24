#include <audiopolicy.h>
#include <map>
#include <set>
// Tells the audio thread that a program has opened an audio session.
struct SessionWatch final : IAudioSessionNotification {
    atomic<ULONG> refs{1};
    atomic_bool created{false};
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void **value) override {
        if (!value)
            return E_POINTER;
        *value = nullptr;
        if (id != IID_IUnknown && id != __uuidof(IAudioSessionNotification))
            return E_NOINTERFACE;
        *value = static_cast<IAudioSessionNotification *>(this);
        AddRef();
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs; }
    ULONG STDMETHODCALLTYPE Release() override {
        auto n = --refs;
        if (!n)
            delete this;
        return n;
    }
    HRESULT STDMETHODCALLTYPE OnSessionCreated(IAudioSessionControl *) override {
        created = true;
        return S_OK;
    }
};
// Captures every process tree with an audio session, except the selected applications.
// Sessions are captured while still silent, so the beginning of a sound is not lost.
// Each tree contributes at most once.
struct AppSessions {
    struct Source {
        Feed feed;
        int64_t gone = 0; // Since when the tree is not wanted; its ring may still hold unread sound.
    };
    std::map<DWORD, unique_ptr<Source>> other;
    Feed second;
    DWORD secondPid = 0;
    size_t capacity = 48000;
    Com<IAudioSessionManager2> manager;
    Com<SessionWatch> watch;
    wstring endpointId;
    // Rings of `other`, published for the capture thread.
    mutex lock;
    vector<shared_ptr<Ring>> rings;
    void publish() {
        vector<shared_ptr<Ring>> next;
        for (auto &[pid, source] : other)
            next.push_back(source->feed.input.ring);
        lock_guard l(lock);
        rings.swap(next);
    }
    void sources(vector<shared_ptr<Ring>> &out) {
        lock_guard l(lock);
        out = rings;
    }
    void forget() {
        if (manager.p && watch.p)
            manager->UnregisterSessionNotification(watch.p);
        manager.reset();
        endpointId.clear();
    }
    void start(size_t frames) {
        capacity = frames;
        second.start(frames);
    }
    void clear() {
        forget();
        for (auto &[pid, source] : other)
            source->feed.stop = true;
        other.clear();
        publish();
    }
    // True once after a program has opened a session.
    bool changed() { return watch.p && watch->created.exchange(false); }
    // Follows the default playback device.
    void attach() {
        Com<IMMDeviceEnumerator> devices;
        check(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&devices.p)));
        Com<IMMDevice> endpoint;
        check(devices->GetDefaultAudioEndpoint(eRender, eConsole, &endpoint.p));
        LPWSTR text = nullptr;
        check(endpoint->GetId(&text));
        wstring id = text;
        CoTaskMemFree(text);
        if (manager.p && id == endpointId)
            return;
        forget();
        check(endpoint->Activate(__uuidof(IAudioSessionManager2), CLSCTX_ALL, nullptr, (void **)&manager.p));
        if (!watch.p)
            watch.p = new SessionWatch;
        check(manager->RegisterSessionNotification(watch.p));
        endpointId = id;
        // Windows sends notifications only after the sessions have been listed once.
        Com<IAudioSessionEnumerator> sessions;
        check(manager->GetSessionEnumerator(&sessions.p));
        int count = 0;
        check(sessions->GetCount(&count));
    }
    // Starts and stops captures so that exactly these trees are recorded.
    void keep(const set<DWORD> &wanted, int64_t now) {
        for (auto &[pid, source] : other)
            if (wanted.contains(pid)) {
                source->gone = 0;
                source->feed.set(true, pid);
            } else if (!source->gone) {
                source->feed.set(false);
                source->gone = now;
            }
        erase_if(other, [&](auto &it) { return it.second->gone && now - it.second->gone > 1000000; });
        for (auto pid : wanted)
            if (!other.contains(pid)) {
                auto source = make_unique<Source>();
                source->feed.start(capacity);
                source->feed.set(true, pid);
                other[pid] = std::move(source);
            }
    }
    // Without `others` nothing but the selected applications is captured.
    void refresh(DWORD first, DWORD next, bool others, int64_t now) {
        secondPid = next;
        second.set(next, next);
        try {
            attach();
            if (!others) {
                keep({}, now);
                publish();
                return;
            }
            Com<IAudioSessionEnumerator> sessions;
            check(manager->GetSessionEnumerator(&sessions.p));
            int count = 0;
            check(sessions->GetCount(&count));
            set<DWORD> found;
            for (int i = 0; i < count; i++) {
                Com<IAudioSessionControl> base;
                Com<IAudioSessionControl2> item;
                DWORD pid = 0;
                AudioSessionState state;
                if (SUCCEEDED(sessions->GetSession(i, &base.p)) &&
                    SUCCEEDED(base->QueryInterface(IID_PPV_ARGS(&item.p))) &&
                    SUCCEEDED(item->GetState(&state)) && state != AudioSessionStateExpired &&
                    item->IsSystemSoundsSession() != S_OK && SUCCEEDED(item->GetProcessId(&pid)) && pid)
                    found.insert(pid);
            }
            auto tree = processParents();
            auto parents = [&](DWORD pid, auto visit) {
                for (int i = 0; i < 64; i++) {
                    auto it = tree.find(pid);
                    if (it == tree.end() || !it->second)
                        break;
                    pid = it->second;
                    visit(pid);
                }
            };
            // A parent of a selected application, such as Explorer, would bring that application along.
            for (DWORD selected : {first, secondPid}) {
                found.erase(selected);
                parents(selected, [&](DWORD pid) { found.erase(pid); });
            }
            set<DWORD> wanted;
            for (DWORD pid : found) {
                bool covered = false;
                parents(pid, [&](DWORD p) {
                    if (p == first || p == secondPid || found.contains(p))
                        covered = true;
                });
                if (!covered)
                    wanted.insert(pid);
            }
            keep(wanted, now);
        } catch (long) {
            forget();
        }
        publish();
    }
};
