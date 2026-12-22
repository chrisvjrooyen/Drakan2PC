// Built when the DLSS module is off (GSR_DLSS=OFF, or no SDK found): neural rendering is then never available.
#include "dlssnr_ngx.h"

namespace gsr::dlssnr {
struct Session::Impl {
    Timing timing;
};
Session::Session(std::unique_ptr<Impl> state) : impl(std::move(state)) {}
Session::~Session() = default;
bool runtimePresent(ID3D11Device*, const std::wstring&, std::string& status) {
    status = "DLSS 5 is not included in this build";
    return false;
}
std::unique_ptr<Session> Session::open(ID3D11Device*, const std::wstring&, std::string& status) {
    status = "DLSS 5 is not included in this build";
    return nullptr;
}
bool Session::evaluate(const Frame&, const Tuning&, std::string&) {
    return false;
}
bool Session::lost() const {
    return true;
}
bool Session::rest() {
    return false;
}
std::string Session::ready() const {
    return {};
}
const Timing& Session::timing() const {
    return impl->timing;
}
std::string Session::describe() const {
    return {};
}
} // namespace gsr::dlssnr
