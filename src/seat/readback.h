#pragma once

#include "seat/capture.h"
#include <d3d11.h>

namespace astra::capture {

// Keep the mapped resource and CPU copy proportional to the requested area.
// The source texture belongs to the caller and need only live through Read().
class TextureReadback {
public:
    bool Read(ID3D11Device* device, ID3D11DeviceContext* context, ID3D11Texture2D* source, Region area);
    void Clear();
    Region Area() const { return area_; }
    std::vector<uint8_t>& Pixels() { return pixels_; }

private:
    ComPtr<ID3D11Texture2D> staging_;
    Region area_{};
    std::vector<uint8_t> pixels_;
};

// bytes must be a multiple of the BGRA pixel size.
void CopyOpaque(uint8_t* dst, const uint8_t* src, size_t bytes);
bool CopyGdiRegion(HDC source, Region area, std::vector<uint8_t>& output, bool includeLayered);

}  // namespace astra::capture
