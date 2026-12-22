// Loads a vendor's DLL only when it carries a valid Authenticode signature by that vendor (internal, Windows).
#pragma once
#include <windows.h>

#include <string>

namespace gsr::signed_module {
// `path` is a full path, `signer` the start of the signing certificate's subject name. The file cannot be replaced
// between the check and the load. Null with a one-line `status` when the check or the load fails; no network access.
HMODULE load(const std::wstring& path, const wchar_t* signer, std::string& status);
} // namespace gsr::signed_module
