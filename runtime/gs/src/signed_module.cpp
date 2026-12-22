#include "signed_module.h"

#include <softpub.h>
#include <wincrypt.h>
#include <wintrust.h>

#include <cwchar>

namespace gsr::signed_module {
namespace {
std::string fileName(const std::wstring& path) {
    const size_t slash = path.find_last_of(L"\\/");
    const std::wstring name = slash == std::wstring::npos ? path : path.substr(slash + 1);
    char text[MAX_PATH] = {};
    WideCharToMultiByte(CP_UTF8, 0, name.c_str(), -1, text, sizeof text - 1, nullptr, nullptr);
    return text;
}

bool signerMatches(HANDLE trustState, const wchar_t* signer) {
    CRYPT_PROVIDER_DATA* data = WTHelperProvDataFromStateData(trustState);
    CRYPT_PROVIDER_SGNR* chain = data ? WTHelperGetProvSignerFromChain(data, 0, FALSE, 0) : nullptr;
    CRYPT_PROVIDER_CERT* certificate = chain ? WTHelperGetProvCertFromChain(chain, 0) : nullptr;
    if (!certificate || !certificate->pCert)
        return false;
    wchar_t name[256] = {};
    CertGetNameStringW(certificate->pCert, CERT_NAME_SIMPLE_DISPLAY_TYPE, 0, nullptr, name,
                       static_cast<DWORD>(std::size(name)));
    return std::wcsncmp(name, signer, std::wcslen(signer)) == 0;
}

bool verify(const std::wstring& path, HANDLE file, const wchar_t* signer, std::string& status) {
    WINTRUST_FILE_INFO info{};
    info.cbStruct = sizeof info;
    info.pcwszFilePath = path.c_str();
    info.hFile = file;
    WINTRUST_DATA trust{};
    trust.cbStruct = sizeof trust;
    trust.dwUIChoice = WTD_UI_NONE;
    trust.fdwRevocationChecks = WTD_REVOKE_NONE;
    trust.dwUnionChoice = WTD_CHOICE_FILE;
    trust.pFile = &info;
    trust.dwStateAction = WTD_STATEACTION_VERIFY;
    trust.dwProvFlags = WTD_CACHE_ONLY_URL_RETRIEVAL;
    GUID action = WINTRUST_ACTION_GENERIC_VERIFY_V2;
    const HWND noWindow = static_cast<HWND>(INVALID_HANDLE_VALUE);
    const LONG result = WinVerifyTrust(noWindow, &action, &trust);
    const bool named = result == ERROR_SUCCESS && signerMatches(trust.hWVTStateData, signer);
    trust.dwStateAction = WTD_STATEACTION_CLOSE;
    WinVerifyTrust(noWindow, &action, &trust);
    if (named)
        return true;
    status = fileName(path) + (result == ERROR_SUCCESS ? " is signed by someone else and was not loaded"
                                                       : " has no valid signature and was not loaded");
    return false;
}
} // namespace

HMODULE load(const std::wstring& path, const wchar_t* signer, std::string& status) {
    // Kept open without write or delete sharing until the module is loaded.
    const HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                                    FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        status = fileName(path) + " cannot be opened";
        return nullptr;
    }
    HMODULE module = nullptr;
    if (verify(path, file, signer, status)) {
        module = LoadLibraryExW(path.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
        if (!module)
            status = fileName(path) + " could not be loaded (error " + std::to_string(GetLastError()) + ")";
    }
    CloseHandle(file);
    return module;
}
} // namespace gsr::signed_module
