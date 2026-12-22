// How the picture of DLSS 5 is put together with the game's own. Two choices, alone or together:
//  - half size: the model sees half the width and height, and only the change it makes there is added to the full
//    picture, which keeps its own detail. A little over a third of the cost at 2560x2560.
//  - the game's colours: only the change of brightness is taken, as one factor for red, green and blue. The model
//    otherwise shifts hues (brown cloth to purple, skin to pink).
// D3D11 side of the renderer; needs no NVIDIA header.
#pragma once
#include <cstdint>
#include <memory>
#include <string>

struct ID3D11Device;
struct ID3D11DeviceContext;
struct ID3D11Texture2D;

namespace gsr::dlssnr {
class ComposePass {
public:
    ComposePass(ID3D11Device* device, ID3D11DeviceContext* context);
    ~ComposePass();
    ComposePass(const ComposePass&) = delete;
    ComposePass& operator=(const ComposePass&) = delete;
    // What the model gets for `picture` (RGBA16F with a shader view): its half-size copy, or `picture` itself. Null
    // with a reason after a failure. The model writes into enhanced(), of the same size.
    ID3D11Texture2D* begin(ID3D11Texture2D* picture, bool half, std::string& status);
    ID3D11Texture2D* enhanced() const;
    // output = picture + what the model changed; with `keepColors` the picture times the change of its brightness.
    // `output` may be `picture`. Alpha is the picture's.
    bool combine(ID3D11Texture2D* picture, ID3D11Texture2D* output, bool keepColors, std::string& status);

private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};
} // namespace gsr::dlssnr
