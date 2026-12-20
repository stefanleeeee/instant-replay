// ABI from mmdeviceapi.h and audioclientactivationparams.h (missing in older MinGW).
#include <tlhelp32.h>
#include <propidl.h>
struct ActivationOp : IUnknown {
    virtual HRESULT STDMETHODCALLTYPE GetActivateResult(HRESULT *, IUnknown **) = 0;
};
struct Completion : IUnknown {
    virtual HRESULT STDMETHODCALLTYPE ActivateCompleted(ActivationOp *) = 0;
};
struct AudioCallback final : Completion {
    atomic<ULONG> refs{1};
    HANDLE done = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    HRESULT status = E_FAIL;
    Com<IUnknown> object;
    ~AudioCallback() { CloseHandle(done); }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void **value) override {
        static constexpr GUID callback = {
            0x41d949ab, 0x9862, 0x444a, {0x80, 0xf6, 0xc2, 0x61, 0x33, 0x4d, 0xa5, 0xeb}};
        if (!value)
            return E_POINTER;
        *value = nullptr;
        if (id != IID_IUnknown && id != callback && id != __uuidof(IAgileObject))
            return E_NOINTERFACE;
        *value = static_cast<Completion *>(this);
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
    HRESULT STDMETHODCALLTYPE ActivateCompleted(ActivationOp *op) override {
        HRESULT hr = op->GetActivateResult(&status, &object.p);
        if (FAILED(hr))
            status = hr;
        SetEvent(done);
        return S_OK;
    }
};
#include <map>
#include <set>
map<DWORD, DWORD> processParents(const wchar_t *name = nullptr) {
    map<DWORD, DWORD> tree;
    HANDLE h = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (h == INVALID_HANDLE_VALUE)
        return tree;
    PROCESSENTRY32W p{};
    p.dwSize = sizeof(p);
    if (Process32FirstW(h, &p))
        do {
            if (!name || !_wcsicmp(name, p.szExeFile))
                tree[p.th32ProcessID] = p.th32ParentProcessID;
        } while (Process32NextW(h, &p));
    CloseHandle(h);
    return tree;
}
DWORD processTree(const wstring &name) {
    auto tree = processParents(name.c_str());
    for (auto &[pid, parent] : tree)
        if (!tree.contains(parent))
            return pid;
    return 0;
}
void processClient(IAudioClient **out, DWORD pid, bool exclude) {
    using Activate = HRESULT(WINAPI *)(LPCWSTR, REFIID, PROPVARIANT *, Completion *, ActivationOp **);
    static HMODULE mm = LoadLibraryExW(L"mmdevapi.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    static auto activate = (Activate)GetProcAddress(mm, "ActivateAudioInterfaceAsync");
    if (!activate || !pid)
        throw long(E_INVALIDARG);
    struct {
        DWORD type, target, mode;
    } params{1, pid, DWORD(exclude)};
    PROPVARIANT data{};
    data.vt = VT_BLOB;
    data.blob = {sizeof(params), (BYTE *)&params};
    Com<AudioCallback> cb;
    cb.p = new AudioCallback;
    Com<ActivationOp> op;
    check(activate(L"VAD\\Process_Loopback", __uuidof(IAudioClient), &data, cb.p, &op.p));
    if (WaitForSingleObject(cb->done, 2000) != WAIT_OBJECT_0)
        throw long(E_FAIL);
    check(cb->status);
    if (!cb->object.p)
        throw long(E_FAIL);
    check(cb->object->QueryInterface(IID_PPV_ARGS(out)));
}
