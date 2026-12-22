// DLSS 5 at half size: the model sees a picture of half the width and height, and only the change it makes there is
// added to the full picture, which keeps its own detail. A little over a third of the cost at 2560x2560. D3D11 side
// of the renderer; needs no NVIDIA header.
#pragma once
#include <cstdint>
#include <memory>
#include <string>

struct ID3D11Device;
struct ID3D11DeviceContext;
struct ID3D11Texture2D;

namespace gsr::dlssnr {
class HalfPass {
public:
    HalfPass(ID3D11Device* device, ID3D11DeviceContext* context);
    ~HalfPass();
    HalfPass(const HalfPass&) = delete;
    HalfPass& operator=(const HalfPass&) = delete;
    // The half-size copy of `picture` (RGBA16F with a shader view), or null with a reason. The model writes into
    // enhanced(), of the same size.
    ID3D11Texture2D* reduce(ID3D11Texture2D* picture, std::string& status);
    ID3D11Texture2D* enhanced() const;
    // output = picture + (enhanced - reduced), sampled smoothly; `output` may be `picture`. Alpha is the picture's.
    bool combine(ID3D11Texture2D* picture, ID3D11Texture2D* output, std::string& status);

private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};
} // namespace gsr::dlssnr
