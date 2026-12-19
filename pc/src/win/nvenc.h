// NVENC encoder fed directly with a D3D11 texture (zero-copy: DXGI duplication -> CopyResource on GPU -> NVENC).
#pragma once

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
    };
    // Synchronous: returns when the bitstream is ready (NVENC runs on its own ASIC block, ~1–3 ms at 1080p P1).
    bool encode(bool force_idr, Output& out);

    // SPS+PPS (Annex-B), patched for low-latency decoding.
    std::vector<uint8_t> sequence_header();

    bool set_bitrate(uint32_t kbps);

private:
    struct Impl;
    Impl* impl_ = nullptr;
    void* encoder_ = nullptr;
    EncoderParams params_;
    ComPtr<ID3D11Device> device_;
    ComPtr<ID3D11Texture2D> input_;
    void* registered_ = nullptr;
    void* bitstream_ = nullptr;
    uint32_t frame_idx_ = 0;
};

}  // namespace td::win
