// Draws the cursor into the encoder's input texture. Used only in the "hybrid" cursor mode while a mouse
// button is held (drag), and in "video" mode: then the tablet hides its overlay and the cursor travels in the
// video, perfectly in sync with the dragged content. One textured quad, alpha-blended.
#pragma once

#include <d3d11.h>

#include "core/protocol.h"
#include "util.h"

namespace td::win {

class CursorCompositor {
public:
    bool init(ID3D11Device* dev);
    void set_shape(const proto::CursorShape& s);
    bool has_shape() const { return tex_ != nullptr; }
    // x/y: top-left of the cursor image in target pixel coordinates.
    void draw(ID3D11DeviceContext* ctx, ID3D11Texture2D* target, int x, int y);

private:
    ComPtr<ID3D11Device> dev_;
    ComPtr<ID3D11VertexShader> vs_;
    ComPtr<ID3D11PixelShader> ps_;
    ComPtr<ID3D11BlendState> blend_;
    ComPtr<ID3D11SamplerState> sampler_;
    ComPtr<ID3D11RasterizerState> raster_;
    ComPtr<ID3D11Buffer> cb_;
    ComPtr<ID3D11Texture2D> tex_;
    ComPtr<ID3D11ShaderResourceView> srv_;
    ComPtr<ID3D11RenderTargetView> rtv_;
    ID3D11Texture2D* rtv_target_ = nullptr;
    int w_ = 0, h_ = 0;
};

}  // namespace td::win
