#include "game_audio_options.h"
#include "host/windows/audio.h"
#include <windows.h>
#include <dshow.h>
#include <initguid.h>
#include <mmdeviceapi.h>
#include <functiondiscoverykeys_devpkey.h>
#include <wrl/client.h>
#include <mutex>
extern "C" {
#include "apu/apu_xaudio2.h"
}

namespace {
using Microsoft::WRL::ComPtr;
struct ComScope {
    HRESULT status = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    ~ComScope() { if (SUCCEEDED(status)) CoUninitialize(); }
};
std::mutex endpointLock;
std::wstring movieDeviceGuid;

std::wstring property(IPropertyStore *store, const PROPERTYKEY &key) {
    PROPVARIANT value{};
    std::wstring result;
    if (SUCCEEDED(store->GetValue(key, &value)) && value.vt == VT_LPWSTR && value.pwszVal)
        result = value.pwszVal;
    PropVariantClear(&value);
    return result;
}
}

std::vector<GameAudioDevice> game_audio_devices() {
    std::vector<GameAudioDevice> result{{L"", L"System default", L""}};
    ComScope com;
    ComPtr<IMMDeviceEnumerator> enumerator;
    ComPtr<IMMDeviceCollection> devices;
    UINT count = 0;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(&enumerator))) ||
        FAILED(enumerator->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, &devices)) ||
        FAILED(devices->GetCount(&count))) return result;
    for (UINT i = 0; i < count; ++i) {
        ComPtr<IMMDevice> device;
        ComPtr<IPropertyStore> properties;
        LPWSTR id = nullptr;
        if (FAILED(devices->Item(i, &device)) || FAILED(device->OpenPropertyStore(STGM_READ, &properties)) ||
            FAILED(device->GetId(&id))) continue;
        auto name = property(properties.Get(), PKEY_Device_FriendlyName);
        result.push_back({id, name.empty() ? id : name, property(properties.Get(), PKEY_AudioEndpoint_GUID)});
        CoTaskMemFree(id);
    }
    return result;
}

bool game_audio_select(const GameAudioDevice &device) {
    ComScope com;
    if (!xa2_select_output(device.id.empty() ? nullptr : device.id.c_str())) return false;
    std::lock_guard<std::mutex> lock(endpointLock);
    movieDeviceGuid = device.directSoundGuid;
    return true;
}

extern "C" void game_audio_prepare_movie(IGraphBuilder *graph) {
    std::lock_guard<std::mutex> lock(endpointLock);
    if (movieDeviceGuid.empty()) return;
    ComPtr<ICreateDevEnum> enumerator;
    ComPtr<IEnumMoniker> devices;
    if (FAILED(CoCreateInstance(CLSID_SystemDeviceEnum, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&enumerator))) ||
        enumerator->CreateClassEnumerator(CLSID_AudioRendererCategory, &devices, 0) != S_OK) return;
    ComPtr<IMoniker> moniker;
    while (devices->Next(1, moniker.ReleaseAndGetAddressOf(), nullptr) == S_OK) {
        ComPtr<IPropertyBag> bag;
        if (FAILED(moniker->BindToStorage(nullptr, nullptr, IID_PPV_ARGS(&bag)))) continue;
        VARIANT guid{};
        bool matches = SUCCEEDED(bag->Read(L"DSGuid", &guid, nullptr)) && guid.vt == VT_BSTR &&
                       guid.bstrVal && !_wcsicmp(movieDeviceGuid.c_str(), guid.bstrVal);
        VariantClear(&guid);
        if (!matches) continue;
        ComPtr<IBaseFilter> renderer;
        if (SUCCEEDED(moniker->BindToObject(nullptr, nullptr, IID_PPV_ARGS(&renderer))))
            graph->AddFilter(renderer.Get(), L"Game audio output");
        return;
    }
}
