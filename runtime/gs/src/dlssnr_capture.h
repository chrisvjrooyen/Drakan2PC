// Matched pictures before and after neural rendering from the same frames, for reviews and flicker checks.
//   GSR_NR_CAPTURE=<folder>;<seconds>;<frames>[;<every>[;<x>;<y>;<width>;<height>]]
// Starts <seconds> after the first evaluation and takes every <every>-th evaluated world. The frames only copy on the
// GPU, so they follow each other at the game's own pace; the files are written after the last one:
// nr<k>-in.raw and nr<k>-out.raw (width, height, DXGI format, bytes per pixel as four uint32, then the rows).
#pragma once
#include <d3d11.h>
#include <wrl/client.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

namespace gsr::dlssnr {
class Capture {
public:
    Capture() {
        const char* e = std::getenv("GSR_NR_CAPTURE");
        if (!e)
            return;
        std::vector<std::string> parts;
        const std::string text = e;
        for (size_t at = 0; at <= text.size();) {
            const size_t end = std::min(text.find(';', at), text.size());
            parts.push_back(text.substr(at, end - at));
            at = end + 1;
        }
        const auto number = [&](size_t i, unsigned fallback) {
            return i < parts.size() ? static_cast<unsigned>(std::atoi(parts[i].c_str())) : fallback;
        };
        folder = parts[0];
        seconds = number(1, 0);
        wanted = std::min(number(2, 0), 64u);
        every = std::max(1u, number(3, 1));
        for (unsigned i = 0; i < 4; ++i)
            region[i] = number(4 + i, 0);
    }
    void before(ID3D11DeviceContext* ctx, ID3D11Texture2D* picture) {
        taking = false;
        if (pairs.size() / 2 >= wanted)
            return;
        const auto now = std::chrono::steady_clock::now();
        if (!seen++)
            start = now;
        if (now - start < std::chrono::seconds(seconds) || seen % every)
            return;
        taking = copy(ctx, picture);
    }
    // `evaluated`: neural rendering wrote `picture`; otherwise the pair is dropped.
    void after(ID3D11DeviceContext* ctx, ID3D11Texture2D* picture, bool evaluated) {
        if (!taking)
            return;
        taking = false;
        if (!evaluated || !copy(ctx, picture)) {
            pairs.pop_back();
            return;
        }
        if (pairs.size() / 2 == wanted)
            write(ctx);
    }

private:
    using Texture = Microsoft::WRL::ComPtr<ID3D11Texture2D>;
    bool copy(ID3D11DeviceContext* ctx, ID3D11Texture2D* source) {
        D3D11_TEXTURE2D_DESC d{};
        source->GetDesc(&d);
        const UINT x = std::min(region[0], d.Width - 1), y = std::min(region[1], d.Height - 1);
        D3D11_BOX box{x,
                      y,
                      0,
                      region[2] ? std::min(x + region[2], d.Width) : d.Width,
                      region[3] ? std::min(y + region[3], d.Height) : d.Height,
                      1};
        d.Width = box.right - box.left;
        d.Height = box.bottom - box.top;
        d.MipLevels = d.ArraySize = 1;
        d.Usage = D3D11_USAGE_STAGING;
        d.BindFlags = d.MiscFlags = 0;
        d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        Microsoft::WRL::ComPtr<ID3D11Device> device;
        ctx->GetDevice(&device);
        Texture made;
        if (FAILED(device->CreateTexture2D(&d, nullptr, &made)))
            return false;
        ctx->CopySubresourceRegion(made.Get(), 0, 0, 0, 0, source, 0, &box);
        pairs.push_back(made);
        return true;
    }
    void write(ID3D11DeviceContext* ctx) {
        for (size_t i = 0; i < pairs.size(); ++i) {
            D3D11_TEXTURE2D_DESC d{};
            pairs[i]->GetDesc(&d);
            D3D11_MAPPED_SUBRESOURCE m{};
            const std::string path = folder + "/nr" + std::to_string(i / 2) + (i % 2 ? "-out.raw" : "-in.raw");
            std::FILE* f = std::fopen(path.c_str(), "wb");
            if (f && SUCCEEDED(ctx->Map(pairs[i].Get(), 0, D3D11_MAP_READ, 0, &m))) {
                const uint32_t texel = d.Format == DXGI_FORMAT_R16G16B16A16_FLOAT ? 8u : 4u;
                const uint32_t header[4] = {d.Width, d.Height, static_cast<uint32_t>(d.Format), texel};
                std::fwrite(header, sizeof header, 1, f);
                for (UINT y = 0; y < d.Height; ++y)
                    std::fwrite(static_cast<const uint8_t*>(m.pData) + size_t{y} * m.RowPitch, texel, d.Width, f);
                ctx->Unmap(pairs[i].Get(), 0);
            }
            if (f)
                std::fclose(f);
        }
        std::fprintf(stderr, "[nr-capture] %zu matched pictures in %s\n", pairs.size() / 2, folder.c_str());
        pairs.clear();
        wanted = 0;
    }
    std::string folder;
    unsigned seconds = 0, wanted = 0, every = 1, region[4] = {};
    uint64_t seen = 0;
    bool taking = false;
    std::chrono::steady_clock::time_point start;
    std::vector<Texture> pairs; // before, after, before, after ...
};
} // namespace gsr::dlssnr
