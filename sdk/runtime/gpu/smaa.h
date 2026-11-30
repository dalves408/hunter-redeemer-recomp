#pragma once
// SMAA 1x on the presented frame (gpu/smaa.cpp), the Ultra preset
#include <d3d11.h>

namespace gpu {

// The anti-aliased copy of color (w x h, BGRA), or null to present color as it is: SMAA off, or its shaders still
// compiling. Leaves no render target bound and its own state set; the caller sets its state again.
ID3D11ShaderResourceView* SmaaApply(ID3D11Device* dev, ID3D11DeviceContext* ctx, ID3D11ShaderResourceView* color,
                                    UINT w, UINT h, bool on);

}  // namespace gpu
