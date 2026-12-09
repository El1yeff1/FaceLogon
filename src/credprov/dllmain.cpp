#include "credprov/common.hpp"

#include <shlwapi.h>

#include <string>

namespace {

LONG g_dllRefs = 0;

LONG WriteString(HKEY root, const wchar_t* subkey, const wchar_t* name, const wchar_t* value) {
    HKEY key = nullptr;
    const LONG opened = RegCreateKeyExW(root, subkey, 0, nullptr, 0, KEY_SET_VALUE | KEY_WOW64_64KEY, nullptr, &key, nullptr);
    if (opened != ERROR_SUCCESS) {
        return opened;
    }
    const DWORD bytes = static_cast<DWORD>((wcslen(value) + 1) * sizeof(wchar_t));
    const LONG wrote = RegSetValueExW(key, name, 0, REG_SZ, reinterpret_cast<const BYTE*>(value), bytes);
    RegCloseKey(key);
    return wrote;
}

class ClassFactory : public IClassFactory {
public:
    ClassFactory() { DllAddRef(); }
    ~ClassFactory() { DllRelease(); }

    IFACEMETHODIMP QueryInterface(REFIID riid, void** object) override {
        if (object == nullptr) {
            return E_INVALIDARG;
        }
        if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, IID_IClassFactory)) {
            *object = static_cast<IClassFactory*>(this);
            AddRef();
            return S_OK;
        }
        *object = nullptr;
        return E_NOINTERFACE;
    }
    IFACEMETHODIMP_(ULONG) AddRef() override { return static_cast<ULONG>(InterlockedIncrement(&refs_)); }
    IFACEMETHODIMP_(ULONG) Release() override {
        const LONG left = InterlockedDecrement(&refs_);
        if (left == 0) {
            delete this;
        }
        return static_cast<ULONG>(left);
    }
    IFACEMETHODIMP CreateInstance(IUnknown* outer, REFIID riid, void** object) override {
        if (outer != nullptr) {
            return CLASS_E_NOAGGREGATION;
        }
        try {
            return FaceProviderCreate(riid, object);
        } catch (...) {
            return E_OUTOFMEMORY;
        }
    }
    IFACEMETHODIMP LockServer(BOOL) override { return S_OK; }

private:
    LONG refs_ = 1;
};

}  // namespace

HINSTANCE g_instance = nullptr;

void DllAddRef() {
    InterlockedIncrement(&g_dllRefs);
}

void DllRelease() {
    InterlockedDecrement(&g_dllRefs);
}

BOOL APIENTRY DllMain(HINSTANCE instance, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        g_instance = instance;
    }
    return TRUE;
}

STDAPI DllCanUnloadNow() {
    return g_dllRefs == 0 ? S_OK : S_FALSE;
}

STDAPI DllGetClassObject(REFCLSID clsid, REFIID riid, void** object) {
    if (object == nullptr) {
        return E_INVALIDARG;
    }
    *object = nullptr;
    if (!IsEqualGUID(clsid, CLSID_FaceLogon)) {
        return CLASS_E_CLASSNOTAVAILABLE;
    }
    try {
        auto* factory = new ClassFactory();
        const HRESULT hr = factory->QueryInterface(riid, object);
        factory->Release();
        return hr;
    } catch (...) {
        return E_OUTOFMEMORY;
    }
}

STDAPI DllRegisterServer() {
    wchar_t path[32768]{};
    const DWORD pathCap = static_cast<DWORD>(sizeof(path) / sizeof(path[0]));
    const DWORD length = GetModuleFileNameW(g_instance, path, pathCap);
    if (length == 0 || length >= pathCap) {
        return HRESULT_FROM_WIN32(GetLastError());
    }
    const std::wstring com = std::wstring(FACELOGON_COM_SUBKEY);
    const std::wstring inproc = com + L"\\InprocServer32";
    if (WriteString(HKEY_LOCAL_MACHINE, com.c_str(), nullptr, L"FaceLogon Credential Provider") != ERROR_SUCCESS ||
        WriteString(HKEY_LOCAL_MACHINE, inproc.c_str(), nullptr, path) != ERROR_SUCCESS ||
        WriteString(HKEY_LOCAL_MACHINE, inproc.c_str(), L"ThreadingModel", L"Apartment") != ERROR_SUCCESS ||
        WriteString(HKEY_LOCAL_MACHINE, FACELOGON_CP_SUBKEY, nullptr, L"FaceLogon") != ERROR_SUCCESS) {
        return E_FAIL;
    }
    // Intentionally no Credential Provider Filters key. FaceLogon must never hide password or PIN.
    return S_OK;
}

STDAPI DllUnregisterServer() {
    RegDeleteTreeW(HKEY_LOCAL_MACHINE, FACELOGON_CP_SUBKEY);
    RegDeleteTreeW(HKEY_LOCAL_MACHINE, FACELOGON_COM_SUBKEY);
    return S_OK;
}
