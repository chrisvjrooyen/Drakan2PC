// The only file that includes sl_security.h: the header defines functions and globals with external linkage.
#include "streamline_signature.h"

#include <sl_security.h>

namespace gsr {
bool streamlineSignatureValid(const std::wstring& path) {
    return sl::security::verifyEmbeddedSignature(path.c_str());
}
} // namespace gsr
