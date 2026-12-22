// The signature check NVIDIA requires before a Streamline library is loaded (sl_security.h of the Streamline SDK): the
// file is unmodified and carries NVIDIA's Streamline certificate. `path` must be a full path.
#pragma once
#include <string>
namespace gsr {
bool streamlineSignatureValid(const std::wstring& path);
}
