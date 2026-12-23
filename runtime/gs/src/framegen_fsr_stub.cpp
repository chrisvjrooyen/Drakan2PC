// Built when the FSR module is off (GSR_FSR=OFF, or no SDK found).
#include "framegen_generator.h"

namespace gsr::framegen {
namespace {
class NoFsr final : public Library {
public:
    void load(LUID) override {}
    Support support() const override { return {true, false, 2, "this build has no FSR Frame Generation", false}; }
    Generator12* generator(std::string&) override { return nullptr; }
    void shutdown() override {}
};
} // namespace
std::unique_ptr<Library> createFsrLibrary() {
    return std::make_unique<NoFsr>();
}
} // namespace gsr::framegen
