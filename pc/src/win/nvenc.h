// NVENC encoder fed directly with a D3D11 texture (zero-copy: DXGI duplication -> CopyResource on GPU -> NVENC).
#pragma once

#include "core/h264.h"

#include <d3d11.h>

#include <cstdint>
#include <string>
#include <vector>

#include "core/protocol.h"
#include "util.h"

namespace td::win {

struct EncoderParams {
    proto::Codec codec = proto::Codec::H264;
    uint32_t width = 1920, height = 1200;
    uint32_t fps = 60;
    uint32_t bitrate_kbps = 25000;
    uint32_t preset = 1;   // P1..P7
    uint32_t slices = 4;
    bool intra_refresh = true;
    uint32_t vbv_frames = 1;
    bool poc_type2 = true;  // H.264: rewrite to pic_order_cnt_type 2 (core/h264 LowLatencyRewriter)
};

class NvEncoder {
public:
    NvEncoder() = default;
    ~NvEncoder();
    NvEncoder(const NvEncoder&) = delete;
    NvEncoder& operator=(const NvEncoder&) = delete;

    static bool runtime_available(std::string* why);

    bool init(ID3D11Device* device, const EncoderParams& p, std::string* err);
    void shutdown();
    bool ready() const { return encoder_ != nullptr; }
    const EncoderParams& params() const { return params_; }

    // Texture to copy the captured frame into (BGRA, encoder size).
    ID3D11Texture2D* input() const { return input_.Get(); }

    struct Output {
        std::vector<uint8_t> data;  // Annex-B
        bool idr = false;
        uint32_t frame_idx = 0;
        std::vector<uint8_t> raw;  // encoder output before the rewrite, only with set_keep_raw(true)
    };
    // Synchronous: returns when the bitstream is ready (NVENC runs on its own ASIC block, ~1–3 ms at 1080p P1).
    bool encode(bool force_idr, Output& out);

    // SPS+PPS (Annex-B), patched for low-latency decoding.
    std::vector<uint8_t> sequence_header();

    bool set_bitrate(uint32_t kbps);

    void set_keep_raw(bool v) { keep_raw_ = v; }
    bool poc2_active() const { return rewriter_.poc2_active(); }

private:
    struct Impl;
    Impl* impl_ = nullptr;
    void* encoder_ = nullptr;
    EncoderParams params_;
    ComPtr<ID3D11Device> device_;
    ComPtr<ID3D11Texture2D> input_;
    // BGRA -> NV12 (BT.709, limited range) in a pixel shader, opt-in with TD_NVENC_NV12=1. NVENC fed with ARGB
    // converts on CUDA itself: RTX 3070, 1920x1200@60, 3D engine 12% -> 7.5% with this pass, but capture->sent
    // +1.5 ms while the GPU stays at idle clocks (P5, video clock 555 MHz), so ARGB stays the default.
    struct Nv12;
    Nv12* nv12_ = nullptr;
    bool convert_to_nv12();
    void* registered_ = nullptr;
    void* bitstream_ = nullptr;
    uint32_t frame_idx_ = 0;
    h264::LowLatencyRewriter rewriter_;
    bool keep_raw_ = false;
};

}  // namespace td::win
