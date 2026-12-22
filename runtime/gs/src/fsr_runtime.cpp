#include "fsr_runtime.h"
#include "runtime_flags.h"
#include "signed_module.h"

#include <d3d12.h>
#include <windows.h>

#include <mutex>

namespace gsr::fsr {
namespace {
constexpr const wchar_t* kSigner = L"Advanced Micro Devices";
constexpr const wchar_t* kLoader = L"amd_fidelityfx_loader_dx12.dll";

const wchar_t* effectDll(Effect effect) {
    return effect == Effect::Upscaler ? L"amd_fidelityfx_upscaler_dx12.dll"
                                      : L"amd_fidelityfx_framegeneration_dx12.dll";
}

bool isFile(const std::wstring& path) {
    const DWORD attributes = GetFileAttributesW(path.c_str());
    return attributes != INVALID_FILE_ATTRIBUTES && !(attributes & FILE_ATTRIBUTE_DIRECTORY);
}

std::wstring exeFolder() {
    wchar_t buffer[MAX_PATH * 2] = {};
    GetModuleFileNameW(nullptr, buffer, static_cast<DWORD>(std::size(buffer)));
    const std::wstring path = buffer;
    const size_t slash = path.find_last_of(L"\\/");
    return slash == std::wstring::npos ? L"." : path.substr(0, slash);
}

// The folder that has both the loader and the effect's DLL.
std::wstring findFolder(Effect effect) {
    std::vector<std::wstring> folders;
    if (const char* extra = cstr(runtimeFlags().fsrDir)) {
        const int length = MultiByteToWideChar(CP_UTF8, 0, extra, -1, nullptr, 0);
        if (length > 1) {
            std::wstring wide(static_cast<size_t>(length), L'\0');
            MultiByteToWideChar(CP_UTF8, 0, extra, -1, wide.data(), length);
            wide.resize(static_cast<size_t>(length) - 1);
            folders.push_back(wide);
        }
    }
    folders.push_back(exeFolder());
    folders.push_back(exeFolder() + L"\\fsr");
    for (const std::wstring& folder : folders)
        if (isFile(folder + L"\\" + kLoader) && isFile(folder + L"\\" + effectDll(effect)))
            return folder;
    return {};
}

struct State {
    std::mutex mutex;
    Api api;
    bool loaderTried = false;
    std::string loaderStatus;
    bool effectTried[2] = {}, effectOk[2] = {};
    std::string effectStatus[2];
};
State& state() {
    static State s;
    return s;
}

bool loadLoader(State& s, const std::wstring& folder) {
    if (s.loaderTried)
        return s.api.dispatch != nullptr;
    s.loaderTried = true;
    const HMODULE module = signed_module::load(folder + L"\\" + kLoader, kSigner, s.loaderStatus);
    if (!module)
        return false;
    Api api;
    api.create = reinterpret_cast<PfnFfxCreateContext>(GetProcAddress(module, "ffxCreateContext"));
    api.destroy = reinterpret_cast<PfnFfxDestroyContext>(GetProcAddress(module, "ffxDestroyContext"));
    api.configure = reinterpret_cast<PfnFfxConfigure>(GetProcAddress(module, "ffxConfigure"));
    api.query = reinterpret_cast<PfnFfxQuery>(GetProcAddress(module, "ffxQuery"));
    api.dispatch = reinterpret_cast<PfnFfxDispatch>(GetProcAddress(module, "ffxDispatch"));
    if (!api.create || !api.destroy || !api.configure || !api.query || !api.dispatch) {
        s.loaderStatus = "AMD's FSR loader lacks a function this game needs";
        return false;
    }
    s.api = api;
    return true;
}

// The runtime reports a lost device in the middle of a call by throwing through its C interface. Nobody above expects
// that: here it becomes an error code.
template <class Call>
ffxReturnCode_t contained(Call call) {
    try {
        return call(state().api);
    } catch (...) {
        return FFX_API_RETURN_ERROR_RUNTIME_ERROR;
    }
}
const Api kContained = {
    [](ffxContext* c, ffxCreateContextDescHeader* d, const ffxAllocationCallbacks* m) {
        return contained([&](const Api& api) { return api.create(c, d, m); });
    },
    [](ffxContext* c, const ffxAllocationCallbacks* m) {
        return contained([&](const Api& api) { return api.destroy(c, m); });
    },
    [](ffxContext* c, const ffxConfigureDescHeader* d) {
        return contained([&](const Api& api) { return api.configure(c, d); });
    },
    [](ffxContext* c, ffxQueryDescHeader* d) { return contained([&](const Api& api) { return api.query(c, d); }); },
    [](ffxContext* c, const ffxDispatchDescHeader* d) {
        return contained([&](const Api& api) { return api.dispatch(c, d); });
    },
};
} // namespace

bool present(Effect effect, std::string& status) {
    if (!findFolder(effect).empty())
        return true;
    status = "AMD's FSR files are not next to the game";
    return false;
}

const Api* load(Effect effect, std::string& status) {
    State& s = state();
    const std::lock_guard<std::mutex> lock(s.mutex);
    const size_t index = static_cast<size_t>(effect);
    if (!s.effectTried[index]) {
        // Missing files are looked for again at the next call; a file that was refused is not.
        const std::wstring folder = findFolder(effect);
        if (folder.empty()) {
            present(effect, status);
            return nullptr;
        }
        s.effectTried[index] = true;
        // The effect's DLL first, by its full path: the loader then finds this checked module by name and can not pick
        // up another file.
        s.effectOk[index] =
            signed_module::load(folder + L"\\" + effectDll(effect), kSigner, s.effectStatus[index]) != nullptr &&
            loadLoader(s, folder);
        if (!s.effectOk[index] && s.effectStatus[index].empty())
            s.effectStatus[index] = s.loaderStatus;
    }
    if (!s.effectOk[index]) {
        status = s.effectStatus[index];
        return nullptr;
    }
    return &kContained;
}

std::vector<Version> versions(const Api& api, uint64_t createDescType, ID3D12Device* device) {
    uint64_t count = 0;
    ffxQueryDescGetVersions query{};
    query.header.type = FFX_API_QUERY_DESC_TYPE_GET_VERSIONS;
    query.createDescType = createDescType;
    query.device = device;
    query.outputCount = &count;
    if (api.query(nullptr, &query.header) != FFX_API_RETURN_OK || !count)
        return {};
    std::vector<uint64_t> ids(count);
    std::vector<const char*> names(count);
    query.versionIds = ids.data();
    query.versionNames = names.data();
    if (api.query(nullptr, &query.header) != FFX_API_RETURN_OK)
        return {};
    std::vector<Version> result;
    for (size_t i = 0; i < count && i < ids.size(); ++i)
        result.push_back({ids[i], names[i] ? names[i] : ""});
    return result;
}

std::string contextVersion(const Api& api, ffxContext& context) {
    ffxQueryGetProviderVersion query{};
    query.header.type = FFX_API_QUERY_DESC_TYPE_GET_PROVIDER_VERSION;
    if (api.query(&context, &query.header) != FFX_API_RETURN_OK || !query.versionName)
        return {};
    return query.versionName;
}
} // namespace gsr::fsr
