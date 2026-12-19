// DXGI Desktop Duplication of one output; the frame stays on the GPU.
#pragma once

#include <d3d11.h>
#include <dxgi1_6.h>

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "core/protocol.h"
#include "util.h"

namespace td::win {

struct GpuContext {
    ComPtr<IDXGIAdapter1> adapter;
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    DXGI_ADAPTER_DESC1 desc{};
    bool is_nvidia() const { return desc.VendorId == 0x10DE; }
};

// Device on the adapter that drives `gdi_name` (falls back to `preferred_gpu` substring / first NVIDIA).
std::optional<GpuContext> create_gpu_for_output(const std::wstring& gdi_name, const std::string& preferred_gpu);
std::optional<GpuContext> create_gpu(const std::string& preferred_gpu);
std::vector<std::string> list_gpus();
LUID gpu_luid(const std::string& preferred_gpu);  // for SudoVDA render adapter

// Switch the calling thread to the current input desktop (Default <-> Winlogon). Needs the thread to own no windows.
bool switch_to_input_desktop();

class DesktopCapture {
public:
    enum class Result { Frame, Timeout, AccessLost, Error };

    struct Info {
        bool image_updated = false;       // AccumulatedFrames > 0 / LastPresentTime != 0
        int64_t present_qpc = 0;
        bool pointer_moved = false;
        proto::CursorPos cursor{};
        bool shape_changed = false;
        proto::CursorShape shape;
    };

    bool init(const GpuContext& gpu, const std::wstring& gdi_name);
    void shutdown();
    bool ready() const { return dup_ != nullptr; }

    // Blocks up to timeout_ms waiting for DWM. On Frame, `texture()` is valid until release().
    Result acquire(UINT timeout_ms, Info& info);
    ID3D11Texture2D* texture() const { return frame_.Get(); }
    void release();

    UINT width() const { return width_; }
    UINT height() const { return height_; }
    DXGI_FORMAT format() const { return format_; }
    const std::wstring& output_name() const { return gdi_; }

private:
    bool convert_shape(const DXGI_OUTDUPL_POINTER_SHAPE_INFO& si, const std::vector<uint8_t>& raw,
                       proto::CursorShape& out);

    GpuContext gpu_;
    std::wstring gdi_;
    ComPtr<IDXGIOutputDuplication> dup_;
    ComPtr<ID3D11Texture2D> frame_;
    bool holding_ = false;
    UINT width_ = 0, height_ = 0;
    DXGI_FORMAT format_ = DXGI_FORMAT_B8G8R8A8_UNORM;
    std::vector<uint8_t> shape_buf_;
    bool cursor_visible_ = false;
};

}  // namespace td::win
