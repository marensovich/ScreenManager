#include "nvenc.h"

#include <ffnvcodec/nvEncodeAPI.h>

#include <cstring>
#include <mutex>

#include "core/h264.h"
#include "core/log.h"

namespace td::win {

namespace {

using PfnGetMax = NVENCSTATUS(NVENCAPI*)(uint32_t*);
using PfnCreate = NVENCSTATUS(NVENCAPI*)(NV_ENCODE_API_FUNCTION_LIST*);

struct Api {
    HMODULE dll = nullptr;
    NV_ENCODE_API_FUNCTION_LIST fn{};
    bool ok = false;
    std::string why;
};

Api& api() {
    static Api a;
    static std::once_flag once;
    std::call_once(once, [] {
        a.dll = LoadLibraryW(L"nvEncodeAPI64.dll");
        if (!a.dll) {
            a.why = "nvEncodeAPI64.dll не найден (нет драйвера NVIDIA?)";
            return;
        }
        auto get_max = reinterpret_cast<PfnGetMax>(GetProcAddress(a.dll, "NvEncodeAPIGetMaxSupportedVersion"));
        auto create = reinterpret_cast<PfnCreate>(GetProcAddress(a.dll, "NvEncodeAPICreateInstance"));
        if (!get_max || !create) {
            a.why = "nvEncodeAPI64.dll: нет точек входа";
            return;
        }
        uint32_t ver = 0;
        get_max(&ver);
        uint32_t need = (NVENCAPI_MAJOR_VERSION << 4) | NVENCAPI_MINOR_VERSION;
        if (ver < need) {
            char b[160];
            std::snprintf(b, sizeof b, "Драйвер NVIDIA поддерживает NVENC API %u.%u, нужно %u.%u — обновите драйвер",
                          ver >> 4, ver & 15, unsigned(NVENCAPI_MAJOR_VERSION), unsigned(NVENCAPI_MINOR_VERSION));
            a.why = b;
            return;
        }
        a.fn.version = NV_ENCODE_API_FUNCTION_LIST_VER;
        if (create(&a.fn) != NV_ENC_SUCCESS) {
            a.why = "NvEncodeAPICreateInstance failed";
            return;
        }
        a.ok = true;
    });
    return a;
}

GUID preset_guid(uint32_t p) {
    switch (p) {
        case 2: return NV_ENC_PRESET_P2_GUID;
        case 3: return NV_ENC_PRESET_P3_GUID;
        case 4: return NV_ENC_PRESET_P4_GUID;
        case 5: return NV_ENC_PRESET_P5_GUID;
        case 6: return NV_ENC_PRESET_P6_GUID;
        case 7: return NV_ENC_PRESET_P7_GUID;
        default: return NV_ENC_PRESET_P1_GUID;
    }
}

}  // namespace

struct NvEncoder::Impl {
    NV_ENC_INITIALIZE_PARAMS init{};
    NV_ENC_CONFIG config{};
};

bool NvEncoder::runtime_available(std::string* why) {
    auto& a = api();
    if (!a.ok && why) *why = a.why;
    return a.ok;
}

NvEncoder::~NvEncoder() { shutdown(); }

bool NvEncoder::init(ID3D11Device* device, const EncoderParams& p, std::string* err) {
    shutdown();
    auto& a = api();
    if (!a.ok) {
        if (err) *err = a.why;
        return false;
    }
    auto fail = [&](const char* what, NVENCSTATUS st) {
        char b[256];
        const char* detail = encoder_ ? a.fn.nvEncGetLastErrorString(encoder_) : "";
        std::snprintf(b, sizeof b, "%s failed: %d %s", what, int(st), detail ? detail : "");
        if (err) *err = b;
        TD_LOGE("NVENC: %s", b);
        shutdown();
        return false;
    };
    device_ = device;
    params_ = p;

    NV_ENC_OPEN_ENCODE_SESSION_EX_PARAMS op{};
    op.version = NV_ENC_OPEN_ENCODE_SESSION_EX_PARAMS_VER;
    op.device = device;
    op.deviceType = NV_ENC_DEVICE_TYPE_DIRECTX;
    op.apiVersion = NVENCAPI_VERSION;
    NVENCSTATUS st = a.fn.nvEncOpenEncodeSessionEx(&op, &encoder_);
    if (st != NV_ENC_SUCCESS) {
        encoder_ = nullptr;
        return fail("nvEncOpenEncodeSessionEx", st);
    }

    impl_ = new Impl;
    GUID codec = p.codec == proto::Codec::HEVC ? NV_ENC_CODEC_HEVC_GUID : NV_ENC_CODEC_H264_GUID;
    GUID preset = preset_guid(p.preset);

    NV_ENC_PRESET_CONFIG pc{};
    pc.version = NV_ENC_PRESET_CONFIG_VER;
    pc.presetCfg.version = NV_ENC_CONFIG_VER;
    st = a.fn.nvEncGetEncodePresetConfigEx(encoder_, codec, preset, NV_ENC_TUNING_INFO_ULTRA_LOW_LATENCY, &pc);
    if (st != NV_ENC_SUCCESS) return fail("nvEncGetEncodePresetConfigEx", st);

    auto& cfg = impl_->config;
    cfg = pc.presetCfg;
    cfg.version = NV_ENC_CONFIG_VER;
    cfg.gopLength = NVENC_INFINITE_GOPLENGTH;
    cfg.frameIntervalP = 1;  // no B-frames
    auto& rc = cfg.rcParams;
    rc.rateControlMode = NV_ENC_PARAMS_RC_CBR;
    rc.averageBitRate = p.bitrate_kbps * 1000;
    rc.maxBitRate = rc.averageBitRate;
    // VBV ≈ one frame: frames never need more than ~1 frame time to drain through the link.
    rc.vbvBufferSize = uint32_t(uint64_t(rc.averageBitRate) * std::max(1u, p.vbv_frames) / std::max(1u, p.fps));
    rc.vbvInitialDelay = rc.vbvBufferSize;
    rc.enableLookahead = 0;
    rc.zeroReorderDelay = 1;
    rc.enableAQ = 0;

    if (p.codec == proto::Codec::H264) {
        auto& h = cfg.encodeCodecConfig.h264Config;
        cfg.profileGUID = NV_ENC_H264_PROFILE_HIGH_GUID;
        h.idrPeriod = NVENC_INFINITE_GOPLENGTH;
        h.repeatSPSPPS = 1;
        h.outputAUD = 0;
        h.maxNumRefFrames = 1;
        h.sliceMode = 3;
        h.sliceModeData = std::max(1u, p.slices);
        h.enableIntraRefresh = p.intra_refresh ? 1 : 0;
        if (p.intra_refresh) {
            h.intraRefreshPeriod = p.fps * 2;  // refresh wave every 2 s instead of periodic I-frames
            h.intraRefreshCnt = std::max(2u, p.fps / 6);
        }
        auto& vui = h.h264VUIParameters;
        vui.videoSignalTypePresentFlag = 1;
        vui.videoFormat = NV_ENC_VUI_VIDEO_FORMAT_UNSPECIFIED;
        vui.videoFullRangeFlag = 0;
        vui.colourDescriptionPresentFlag = 1;
        vui.colourPrimaries = NV_ENC_VUI_COLOR_PRIMARIES_BT709;
        vui.transferCharacteristics = NV_ENC_VUI_TRANSFER_CHARACTERISTIC_BT709;
        vui.colourMatrix = NV_ENC_VUI_MATRIX_COEFFS_BT709;
        vui.bitstreamRestrictionFlag = 1;
    } else {
        auto& h = cfg.encodeCodecConfig.hevcConfig;
        cfg.profileGUID = NV_ENC_HEVC_PROFILE_MAIN_GUID;
        h.idrPeriod = NVENC_INFINITE_GOPLENGTH;
        h.repeatSPSPPS = 1;
        h.maxNumRefFramesInDPB = 1;
        h.sliceMode = 3;
        h.sliceModeData = std::max(1u, p.slices);
        h.enableIntraRefresh = p.intra_refresh ? 1 : 0;
        if (p.intra_refresh) {
            h.intraRefreshPeriod = p.fps * 2;
            h.intraRefreshCnt = std::max(2u, p.fps / 6);
        }
        auto& vui = h.hevcVUIParameters;
        vui.videoSignalTypePresentFlag = 1;
        vui.videoFormat = NV_ENC_VUI_VIDEO_FORMAT_UNSPECIFIED;
        vui.colourDescriptionPresentFlag = 1;
        vui.colourPrimaries = NV_ENC_VUI_COLOR_PRIMARIES_BT709;
        vui.transferCharacteristics = NV_ENC_VUI_TRANSFER_CHARACTERISTIC_BT709;
        vui.colourMatrix = NV_ENC_VUI_MATRIX_COEFFS_BT709;
        vui.bitstreamRestrictionFlag = 1;
    }

    auto& ip = impl_->init;
    ip.version = NV_ENC_INITIALIZE_PARAMS_VER;
    ip.encodeGUID = codec;
    ip.presetGUID = preset;
    ip.tuningInfo = NV_ENC_TUNING_INFO_ULTRA_LOW_LATENCY;
    ip.encodeWidth = p.width;
    ip.encodeHeight = p.height;
    ip.darWidth = p.width;
    ip.darHeight = p.height;
    ip.frameRateNum = p.fps;
    ip.frameRateDen = 1;
    ip.enablePTD = 1;
    ip.enableEncodeAsync = 0;
    ip.encodeConfig = &cfg;
    ip.maxEncodeWidth = p.width;
    ip.maxEncodeHeight = p.height;

    st = a.fn.nvEncInitializeEncoder(encoder_, &ip);
    if (st != NV_ENC_SUCCESS && p.intra_refresh) {
        TD_LOGW("NVENC: init with intra-refresh failed (%d), retrying without", int(st));
        if (p.codec == proto::Codec::H264) cfg.encodeCodecConfig.h264Config.enableIntraRefresh = 0;
        else cfg.encodeCodecConfig.hevcConfig.enableIntraRefresh = 0;
        params_.intra_refresh = false;
        st = a.fn.nvEncInitializeEncoder(encoder_, &ip);
    }
    if (st != NV_ENC_SUCCESS) return fail("nvEncInitializeEncoder", st);

    // Input texture owned by us: the duplicated frame is copied here on the GPU.
    D3D11_TEXTURE2D_DESC td{};
    td.Width = p.width;
    td.Height = p.height;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_RENDER_TARGET;  // render target: cursor compositor may draw onto it
    HRESULT hr = device->CreateTexture2D(&td, nullptr, &input_);
    if (FAILED(hr)) {
        if (err) *err = "CreateTexture2D " + hr_str(hr);
        shutdown();
        return false;
    }

    NV_ENC_REGISTER_RESOURCE reg{};
    reg.version = NV_ENC_REGISTER_RESOURCE_VER;
    reg.resourceType = NV_ENC_INPUT_RESOURCE_TYPE_DIRECTX;
    reg.width = p.width;
    reg.height = p.height;
    reg.resourceToRegister = input_.Get();
    reg.bufferFormat = NV_ENC_BUFFER_FORMAT_ARGB;  // == DXGI B8G8R8A8 memory layout
    reg.bufferUsage = NV_ENC_INPUT_IMAGE;
    st = a.fn.nvEncRegisterResource(encoder_, &reg);
    if (st != NV_ENC_SUCCESS) return fail("nvEncRegisterResource", st);
    registered_ = reg.registeredResource;

    NV_ENC_CREATE_BITSTREAM_BUFFER bb{};
    bb.version = NV_ENC_CREATE_BITSTREAM_BUFFER_VER;
    st = a.fn.nvEncCreateBitstreamBuffer(encoder_, &bb);
    if (st != NV_ENC_SUCCESS) return fail("nvEncCreateBitstreamBuffer", st);
    bitstream_ = bb.bitstreamBuffer;
    frame_idx_ = 0;
    TD_LOGI("NVENC: %s %ux%u@%u %u kbit/s P%u slices=%u intra_refresh=%d", p.codec == proto::Codec::HEVC ? "HEVC" : "H.264",
            p.width, p.height, p.fps, p.bitrate_kbps, p.preset, p.slices, int(params_.intra_refresh));
    return true;
}

void NvEncoder::shutdown() {
    auto& a = api();
    if (encoder_) {
        if (bitstream_) a.fn.nvEncDestroyBitstreamBuffer(encoder_, bitstream_);
        if (registered_) a.fn.nvEncUnregisterResource(encoder_, registered_);
        a.fn.nvEncDestroyEncoder(encoder_);
    }
    encoder_ = nullptr;
    bitstream_ = nullptr;
    registered_ = nullptr;
    input_.Reset();
    device_.Reset();
    delete impl_;
    impl_ = nullptr;
}

bool NvEncoder::encode(bool force_idr, Output& out) {
    if (!encoder_) return false;
    auto& a = api();
    NV_ENC_MAP_INPUT_RESOURCE map{};
    map.version = NV_ENC_MAP_INPUT_RESOURCE_VER;
    map.registeredResource = registered_;
    NVENCSTATUS st = a.fn.nvEncMapInputResource(encoder_, &map);
    if (st != NV_ENC_SUCCESS) {
        TD_LOGE("nvEncMapInputResource: %d", int(st));
        return false;
    }
    NV_ENC_PIC_PARAMS pp{};
    pp.version = NV_ENC_PIC_PARAMS_VER;
    pp.inputWidth = params_.width;
    pp.inputHeight = params_.height;
    pp.inputBuffer = map.mappedResource;
    pp.bufferFmt = map.mappedBufferFmt;
    pp.outputBitstream = bitstream_;
    pp.pictureStruct = NV_ENC_PIC_STRUCT_FRAME;
    pp.frameIdx = frame_idx_;
    pp.inputTimeStamp = frame_idx_;
    if (force_idr) pp.encodePicFlags = NV_ENC_PIC_FLAG_FORCEIDR | NV_ENC_PIC_FLAG_OUTPUT_SPSPPS;
    st = a.fn.nvEncEncodePicture(encoder_, &pp);
    bool ok = st == NV_ENC_SUCCESS;
    if (ok) {
        NV_ENC_LOCK_BITSTREAM lb{};
        lb.version = NV_ENC_LOCK_BITSTREAM_VER;
        lb.outputBitstream = bitstream_;
        st = a.fn.nvEncLockBitstream(encoder_, &lb);
        if (st == NV_ENC_SUCCESS) {
            auto* p = static_cast<const uint8_t*>(lb.bitstreamBufferPtr);
            out.idr = lb.pictureType == NV_ENC_PIC_TYPE_IDR || lb.pictureType == NV_ENC_PIC_TYPE_I;
            out.frame_idx = frame_idx_;
            if (out.idr && params_.codec == proto::Codec::H264) {
                out.data = h264::patch_annexb_sps(std::span<const uint8_t>(p, lb.bitstreamSizeInBytes));
            } else {
                out.data.assign(p, p + lb.bitstreamSizeInBytes);
            }
            a.fn.nvEncUnlockBitstream(encoder_, bitstream_);
        } else {
            TD_LOGE("nvEncLockBitstream: %d", int(st));
            ok = false;
        }
    } else {
        TD_LOGE("nvEncEncodePicture: %d", int(st));
    }
    a.fn.nvEncUnmapInputResource(encoder_, map.mappedResource);
    ++frame_idx_;
    return ok;
}

std::vector<uint8_t> NvEncoder::sequence_header() {
    if (!encoder_) return {};
    auto& a = api();
    std::vector<uint8_t> buf(1024);
    uint32_t size = 0;
    NV_ENC_SEQUENCE_PARAM_PAYLOAD sp{};
    sp.version = NV_ENC_SEQUENCE_PARAM_PAYLOAD_VER;
    sp.inBufferSize = uint32_t(buf.size());
    sp.spsppsBuffer = buf.data();
    sp.outSPSPPSPayloadSize = &size;
    if (a.fn.nvEncGetSequenceParams(encoder_, &sp) != NV_ENC_SUCCESS) return {};
    buf.resize(size);
    if (params_.codec == proto::Codec::H264) return h264::patch_annexb_sps(buf);
    return buf;
}

bool NvEncoder::set_bitrate(uint32_t kbps) {
    if (!encoder_ || !impl_) return false;
    auto& a = api();
    auto& rc = impl_->config.rcParams;
    rc.averageBitRate = kbps * 1000;
    rc.maxBitRate = rc.averageBitRate;
    rc.vbvBufferSize = uint32_t(uint64_t(rc.averageBitRate) * std::max(1u, params_.vbv_frames) / std::max(1u, params_.fps));
    rc.vbvInitialDelay = rc.vbvBufferSize;
    NV_ENC_RECONFIGURE_PARAMS rp{};
    rp.version = NV_ENC_RECONFIGURE_PARAMS_VER;
    rp.reInitEncodeParams = impl_->init;
    rp.reInitEncodeParams.encodeConfig = &impl_->config;
    rp.resetEncoder = 0;
    rp.forceIDR = 0;
    if (a.fn.nvEncReconfigureEncoder(encoder_, &rp) != NV_ENC_SUCCESS) return false;
    params_.bitrate_kbps = kbps;
    return true;
}

}  // namespace td::win
