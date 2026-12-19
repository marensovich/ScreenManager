#include "cursor_compositor.h"

#include <d3dcompiler.h>

#include <cstring>

#include "core/log.h"

namespace td::win {

namespace {
const char kShader[] = R"(
cbuffer C : register(b0) { float4 rect; };  // x0, y0, x1, y1 in NDC
struct V { float4 pos : SV_Position; float2 uv : TEXCOORD0; };
V vs(uint id : SV_VertexID) {
    float2 t = float2(id & 1, id >> 1);
    V o;
    o.pos = float4(lerp(rect.x, rect.z, t.x), lerp(rect.y, rect.w, t.y), 0, 1);
    o.uv = t;
    return o;
}
Texture2D tex : register(t0);
SamplerState smp : register(s0);
float4 ps(V i) : SV_Target { return tex.Sample(smp, i.uv); }
)";

ComPtr<ID3DBlob> compile(const char* entry, const char* target) {
    ComPtr<ID3DBlob> code, err;
    HRESULT hr = D3DCompile(kShader, sizeof kShader - 1, "cursor", nullptr, nullptr, entry, target,
                            D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &err);
    if (FAILED(hr)) {
        TD_LOGE("cursor shader %s: %s", entry, err ? static_cast<const char*>(err->GetBufferPointer()) : "?");
        return nullptr;
    }
    return code;
}
}  // namespace

bool CursorCompositor::init(ID3D11Device* dev) {
    dev_ = dev;
    auto vsb = compile("vs", "vs_4_0");
    auto psb = compile("ps", "ps_4_0");
    if (!vsb || !psb) return false;
    if (FAILED(dev->CreateVertexShader(vsb->GetBufferPointer(), vsb->GetBufferSize(), nullptr, &vs_)) ||
        FAILED(dev->CreatePixelShader(psb->GetBufferPointer(), psb->GetBufferSize(), nullptr, &ps_)))
        return false;
    D3D11_BLEND_DESC bd{};
    auto& rt = bd.RenderTarget[0];
    rt.BlendEnable = TRUE;
    rt.SrcBlend = D3D11_BLEND_ONE;  // set_shape() premultiplies
    rt.DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
    rt.BlendOp = D3D11_BLEND_OP_ADD;
    rt.SrcBlendAlpha = D3D11_BLEND_ONE;
    rt.DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
    rt.BlendOpAlpha = D3D11_BLEND_OP_ADD;
    rt.RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    dev->CreateBlendState(&bd, &blend_);
    D3D11_SAMPLER_DESC sd{};
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    dev->CreateSamplerState(&sd, &sampler_);
    D3D11_RASTERIZER_DESC rd{};
    rd.FillMode = D3D11_FILL_SOLID;
    rd.CullMode = D3D11_CULL_NONE;
    dev->CreateRasterizerState(&rd, &raster_);
    D3D11_BUFFER_DESC cbd{};
    cbd.ByteWidth = 16;
    cbd.Usage = D3D11_USAGE_DYNAMIC;
    cbd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    cbd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    dev->CreateBuffer(&cbd, nullptr, &cb_);
    return blend_ && sampler_ && raster_ && cb_;
}

void CursorCompositor::set_shape(const proto::CursorShape& s) {
    tex_.Reset();
    srv_.Reset();
    if (!dev_ || s.width == 0 || s.height == 0 || s.rgba.size() < size_t(s.width) * s.height * 4) return;
    // premultiply so that semi-transparent shadows blend correctly
    std::vector<uint8_t> px(s.rgba);
    for (size_t i = 0; i < px.size(); i += 4) {
        unsigned a = px[i + 3];
        px[i] = uint8_t(px[i] * a / 255);
        px[i + 1] = uint8_t(px[i + 1] * a / 255);
        px[i + 2] = uint8_t(px[i + 2] * a / 255);
    }
    D3D11_TEXTURE2D_DESC td{};
    td.Width = s.width;
    td.Height = s.height;
    td.MipLevels = td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_IMMUTABLE;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA init{px.data(), UINT(s.width) * 4, 0};
    if (FAILED(dev_->CreateTexture2D(&td, &init, &tex_))) return;
    dev_->CreateShaderResourceView(tex_.Get(), nullptr, &srv_);
    w_ = s.width;
    h_ = s.height;
}

void CursorCompositor::draw(ID3D11DeviceContext* ctx, ID3D11Texture2D* target, int x, int y) {
    if (!srv_ || !target) return;
    if (target != rtv_target_) {
        rtv_.Reset();
        dev_->CreateRenderTargetView(target, nullptr, &rtv_);
        rtv_target_ = target;
    }
    if (!rtv_) return;
    D3D11_TEXTURE2D_DESC td;
    target->GetDesc(&td);
    float W = float(td.Width), H = float(td.Height);
    float rect[4] = {float(x) / W * 2 - 1, 1 - float(y) / H * 2, float(x + w_) / W * 2 - 1, 1 - float(y + h_) / H * 2};
    D3D11_MAPPED_SUBRESOURCE m;
    if (FAILED(ctx->Map(cb_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) return;
    std::memcpy(m.pData, rect, sizeof rect);
    ctx->Unmap(cb_.Get(), 0);

    D3D11_VIEWPORT vp{0, 0, W, H, 0, 1};
    ctx->RSSetViewports(1, &vp);
    ctx->RSSetState(raster_.Get());
    ctx->OMSetRenderTargets(1, rtv_.GetAddressOf(), nullptr);
    float bf[4] = {};
    ctx->OMSetBlendState(blend_.Get(), bf, 0xffffffff);
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    ctx->IASetInputLayout(nullptr);
    ctx->VSSetShader(vs_.Get(), nullptr, 0);
    ctx->VSSetConstantBuffers(0, 1, cb_.GetAddressOf());
    ctx->PSSetShader(ps_.Get(), nullptr, 0);
    ctx->PSSetShaderResources(0, 1, srv_.GetAddressOf());
    ctx->PSSetSamplers(0, 1, sampler_.GetAddressOf());
    ctx->Draw(4, 0);
    ID3D11RenderTargetView* none = nullptr;
    ctx->OMSetRenderTargets(1, &none, nullptr);
}

}  // namespace td::win
