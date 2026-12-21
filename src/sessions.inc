#include <audiopolicy.h>
#include <map>
#include <set>
// Group active sessions by process tree. Each tree contributes at most once.
struct AppSessions {
    std::map<DWORD, unique_ptr<Input>> other;
    Input second;
    DWORD secondPid = 0;
    size_t capacity = 48000;
    // Rings of `other`, published for the capture thread.
    mutex lock;
    vector<shared_ptr<Ring>> rings;
    void publish() {
        vector<shared_ptr<Ring>> next;
        for (auto &[pid, input] : other)
            next.push_back(input->ring);
        lock_guard l(lock);
        rings.swap(next);
    }
    void sources(vector<shared_ptr<Ring>> &out) {
        lock_guard l(lock);
        out = rings;
    }
    void clear() {
        second.close();
        other.clear();
        publish();
    }
    void refresh(DWORD first, DWORD next) {
        if (next != secondPid) {
            second.close();
            secondPid = next;
        }
        try {
            Com<IMMDeviceEnumerator> devices;
            check(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                   IID_PPV_ARGS(&devices.p)));
            Com<IMMDevice> endpoint;
            check(devices->GetDefaultAudioEndpoint(eRender, eConsole, &endpoint.p));
            Com<IAudioSessionManager2> manager;
            check(endpoint->Activate(__uuidof(IAudioSessionManager2), CLSCTX_ALL, nullptr,
                                     (void **)&manager.p));
            Com<IAudioSessionEnumerator> sessions;
            check(manager->GetSessionEnumerator(&sessions.p));
            int count = 0;
            check(sessions->GetCount(&count));
            set<DWORD> active;
            for (int i = 0; i < count; i++) {
                Com<IAudioSessionControl> base;
                Com<IAudioSessionControl2> item;
                DWORD pid = 0;
                AudioSessionState state;
                if (SUCCEEDED(sessions->GetSession(i, &base.p)) &&
                    SUCCEEDED(base->QueryInterface(IID_PPV_ARGS(&item.p))) &&
                    SUCCEEDED(item->GetState(&state)) && state == AudioSessionStateActive &&
                    SUCCEEDED(item->GetProcessId(&pid)) && pid)
                    active.insert(pid);
            }
            auto tree = processParents();
            set<DWORD> wanted;
            for (DWORD pid : active) {
                DWORD p = pid;
                bool isolated = false;
                for (int i = 0; p && i < 64; i++) {
                    if (p == first || p == secondPid || (p != pid && active.contains(p))) {
                        isolated = true;
                        break;
                    }
                    auto it = tree.find(p);
                    if (it == tree.end())
                        break;
                    p = it->second;
                }
                if (!isolated)
                    wanted.insert(pid);
            }
            erase_if(other, [&](auto &it) { return !wanted.contains(it.first); });
            for (auto pid : wanted)
                if (!other.contains(pid)) {
                    auto input = make_unique<Input>();
                    input->reserve(capacity);
                    other[pid] = std::move(input);
                }
        } catch (long) {
            other.clear();
        }
        publish();
    }
    void poll(int64_t now) {
        second.poll(secondPid != 0, false, now, secondPid);
        for (auto &[pid, input] : other)
            input->poll(true, false, now, pid);
    }
};
