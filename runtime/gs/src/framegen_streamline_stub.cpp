// Built when the Streamline module is off (GSR_STREAMLINE=OFF, or no SDK found).
#include "framegen_generator.h"

namespace gsr::framegen {
namespace {
class NoStreamline final : public Library {
public:
    void load(LUID) override {}
    Support support() const override { return {true, false, 2, "this build has no DLSS Frame Generation", false}; }
    Generator12* generator(std::string&) override { return nullptr; }
    void shutdown() override {}
};
} // namespace
std::unique_ptr<Library> createStreamlineLibrary() {
    return std::make_unique<NoStreamline>();
}
} // namespace gsr::framegen
