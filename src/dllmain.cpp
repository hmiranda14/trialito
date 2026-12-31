// COM plumbing and registration.
#include <new>
#include <string>

#include "driver.h"

extern "C" IMAGE_DOS_HEADER __ImageBase;

namespace {
constexpr wchar_t kName[] = L"Trialito - 3 Audio Devices";
constexpr wchar_t kAsioKey[] = L"SOFTWARE\\ASIO\\Trialito - 3 Audio Devices";

class Factory final : public IClassFactory {
public:
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** object) override {
        if (!object) return E_POINTER;
        *object = iid == IID_IUnknown || iid == IID_IClassFactory ? this : nullptr;
        return *object ? S_OK : E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return 2; }  // static object
    ULONG STDMETHODCALLTYPE Release() override { return 1; }
    HRESULT STDMETHODCALLTYPE CreateInstance(IUnknown* outer, REFIID iid, void** object) override {
        if (outer) return CLASS_E_NOAGGREGATION;
        auto* driver = new (std::nothrow) dad::DualDriver();
        if (!driver) return E_OUTOFMEMORY;
        const HRESULT result = driver->QueryInterface(iid, object);
        driver->Release();
        return result;
    }
    HRESULT STDMETHODCALLTYPE LockServer(BOOL) override { return S_OK; }
};
Factory g_factory;

std::wstring classKey() {
    wchar_t id[64];
    StringFromGUID2(CLSID_Trialito, id, 64);
    return std::wstring(L"SOFTWARE\\Classes\\CLSID\\") + id;
}

bool setText(const std::wstring& key, const wchar_t* name, const std::wstring& value) {
    return RegSetKeyValueW(HKEY_LOCAL_MACHINE, key.c_str(), name, REG_SZ, value.c_str(), static_cast<DWORD>((value.size() + 1) * sizeof(wchar_t))) == ERROR_SUCCESS;
}
}  // namespace

BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) DisableThreadLibraryCalls(module);
    return TRUE;
}

STDAPI DllGetClassObject(REFCLSID clsid, REFIID iid, void** object) {
    if (clsid != CLSID_Trialito) return CLASS_E_CLASSNOTAVAILABLE;
    return g_factory.QueryInterface(iid, object);
}

// Stays loaded: a device driver may still be returning from one of our callbacks.
STDAPI DllCanUnloadNow() { return S_FALSE; }

STDAPI DllRegisterServer() {
    wchar_t path[MAX_PATH];
    const DWORD n = GetModuleFileNameW(reinterpret_cast<HMODULE>(&__ImageBase), path, MAX_PATH);
    if (n == 0 || n == MAX_PATH) return E_FAIL;
    wchar_t id[64];
    StringFromGUID2(CLSID_Trialito, id, 64);
    const std::wstring key = classKey();
    const bool ok = setText(key, nullptr, kName) && setText(key + L"\\InprocServer32", nullptr, path) &&
                    setText(key + L"\\InprocServer32", L"ThreadingModel", L"Apartment") && setText(kAsioKey, L"CLSID", id) &&
                    setText(kAsioKey, L"Description", kName);
    return ok ? S_OK : E_ACCESSDENIED;
}

STDAPI DllUnregisterServer() {
    RegDeleteTreeW(HKEY_LOCAL_MACHINE, classKey().c_str());
    RegDeleteTreeW(HKEY_LOCAL_MACHINE, kAsioKey);
    return S_OK;
}
