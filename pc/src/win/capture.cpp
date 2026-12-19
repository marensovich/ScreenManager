#include "capture.h"

#include "core/log.h"

namespace td::win {

namespace {

bool name_matches(const DXGI_ADAPTER_DESC1& d, const std::string& pref) {
    if (pref.empty()) return d.VendorId == 0x10DE;
    auto desc = narrow(d.Description);
    return desc.find(pref) != std::string::npos;
}

std::optional<GpuContext> make_device(ComPtr<IDXGIAdapter1> a) {
    GpuContext g;
    g.adapter = a;
    a->GetDesc1(&g.desc);
    D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
    UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
    HRESULT hr = D3D11CreateDevice(a.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, flags, levels, 2, D3D11_SDK_VERSION,
                                   &g.device, nullptr, &g.context);
    if (FAILED(hr)) {
        TD_LOGE("D3D11CreateDevice failed: %s", hr_str(hr).c_str());
        return std::nullopt;
    }
    // Hot path runs on its own thread; keep GPU scheduling priority high so games don't starve DWM->NVENC.
    ComPtr<IDXGIDevice> dxgi;
    if (SUCCEEDED(g.device.As(&dxgi))) dxgi->SetGPUThreadPriority(7);
    ComPtr<ID3D10Multithread> mt;
    if (SUCCEEDED(g.context.As(&mt))) mt->SetMultithreadProtected(TRUE);
    return g;
}

ComPtr<IDXGIFactory1> factory() {
    ComPtr<IDXGIFactory1> f;
    CreateDXGIFactory1(IID_PPV_ARGS(&f));
    return f;
}

}  // namespace

std::vector<std::string> list_gpus() {
    std::vector<std::string> out;
    auto f = factory();
    ComPtr<IDXGIAdapter1> a;
    for (UINT i = 0; f && f->EnumAdapters1(i, &a) != DXGI_ERROR_NOT_FOUND; ++i) {
        DXGI_ADAPTER_DESC1 d;
        a->GetDesc1(&d);
        if (d.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) continue;
        out.push_back(narrow(d.Description));
    }
    return out;
}

std::optional<GpuContext> create_gpu(const std::string& pref) {
    auto f = factory();
    ComPtr<IDXGIAdapter1> a, fallback;
    for (UINT i = 0; f && f->EnumAdapters1(i, &a) != DXGI_ERROR_NOT_FOUND; ++i) {
        DXGI_ADAPTER_DESC1 d;
        a->GetDesc1(&d);
        if (d.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) continue;
        if (name_matches(d, pref)) return make_device(a);
        if (!fallback && d.VendorId == 0x10DE) fallback = a;
    }
    if (fallback) return make_device(fallback);
    return std::nullopt;
}

LUID gpu_luid(const std::string& pref) {
    auto f = factory();
    ComPtr<IDXGIAdapter1> a;
    for (UINT i = 0; f && f->EnumAdapters1(i, &a) != DXGI_ERROR_NOT_FOUND; ++i) {
        DXGI_ADAPTER_DESC1 d;
        a->GetDesc1(&d);
        if (!(d.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) && name_matches(d, pref)) return d.AdapterLuid;
    }
    return LUID{};
}

std::optional<GpuContext> create_gpu_for_output(const std::wstring& gdi, const std::string& pref) {
    auto f = factory();
    ComPtr<IDXGIAdapter1> a;
    for (UINT i = 0; f && f->EnumAdapters1(i, &a) != DXGI_ERROR_NOT_FOUND; ++i) {
        ComPtr<IDXGIOutput> o;
        for (UINT j = 0; a->EnumOutputs(j, &o) != DXGI_ERROR_NOT_FOUND; ++j) {
            DXGI_OUTPUT_DESC od;
            o->GetDesc(&od);
            if (_wcsicmp(od.DeviceName, gdi.c_str()) == 0) return make_device(a);
        }
    }
    TD_LOGW("output %ls not found on any adapter, using preferred GPU", gdi.c_str());
    return create_gpu(pref);
}

bool switch_to_input_desktop() {
    HDESK d = OpenInputDesktop(0, FALSE, GENERIC_ALL);
    if (!d) return false;
    BOOL ok = SetThreadDesktop(d);
    // The previous desktop handle is intentionally not closed (it may still be in use by the thread's GDI).
    if (!ok) {
        CloseDesktop(d);
        return false;
    }
    return true;
}

bool DesktopCapture::init(const GpuContext& gpu, const std::wstring& gdi) {
    shutdown();
    gpu_ = gpu;
    gdi_ = gdi;
    ComPtr<IDXGIOutput> out;
    ComPtr<IDXGIOutput> o;
    for (UINT j = 0; gpu.adapter->EnumOutputs(j, &o) != DXGI_ERROR_NOT_FOUND; ++j) {
        DXGI_OUTPUT_DESC od;
        o->GetDesc(&od);
        if (_wcsicmp(od.DeviceName, gdi.c_str()) == 0) {
            out = o;
            break;
        }
    }
    if (!out) {
        TD_LOGE("capture: output %ls not on adapter %ls", gdi.c_str(), gpu.desc.Description);
        return false;
    }
    HRESULT hr = E_FAIL;
    ComPtr<IDXGIOutput5> o5;
    if (SUCCEEDED(out.As(&o5))) {
        // Ask for 8-bit BGRA: what NVENC takes as ARGB without conversion (HDR desktops would otherwise give FP16).
        DXGI_FORMAT fmts[] = {DXGI_FORMAT_B8G8R8A8_UNORM};
        hr = o5->DuplicateOutput1(gpu.device.Get(), 0, 1, fmts, &dup_);
    }
    if (FAILED(hr)) {
        ComPtr<IDXGIOutput1> o1;
        if (SUCCEEDED(out.As(&o1))) hr = o1->DuplicateOutput(gpu.device.Get(), &dup_);
    }
    if (FAILED(hr)) {
        if (hr == E_ACCESSDENIED || hr == DXGI_ERROR_SESSION_DISCONNECTED)
            TD_LOGW("DuplicateOutput: access denied (secure desktop?) %s", hr_str(hr).c_str());
        else
            TD_LOGE("DuplicateOutput failed: %s", hr_str(hr).c_str());
        dup_.Reset();
        return false;
    }
    DXGI_OUTDUPL_DESC dd;
    dup_->GetDesc(&dd);
    width_ = dd.ModeDesc.Width;
    height_ = dd.ModeDesc.Height;
    format_ = dd.ModeDesc.Format;
    if (dd.Rotation != DXGI_MODE_ROTATION_IDENTITY && dd.Rotation != DXGI_MODE_ROTATION_UNSPECIFIED)
        TD_LOGW("capture: output is rotated (%d); create portrait monitors natively instead", int(dd.Rotation));
    TD_LOGI("capture: %ls %ux%u fmt=%d", gdi.c_str(), width_, height_, int(format_));
    return true;
}

void DesktopCapture::shutdown() {
    release();
    dup_.Reset();
}

void DesktopCapture::release() {
    if (holding_ && dup_) dup_->ReleaseFrame();
    holding_ = false;
    frame_.Reset();
}

DesktopCapture::Result DesktopCapture::acquire(UINT timeout_ms, Info& info) {
    info = Info{};
    if (!dup_) return Result::AccessLost;
    release();
    DXGI_OUTDUPL_FRAME_INFO fi{};
    ComPtr<IDXGIResource> res;
    HRESULT hr = dup_->AcquireNextFrame(timeout_ms, &fi, &res);
    if (hr == DXGI_ERROR_WAIT_TIMEOUT) return Result::Timeout;
    if (hr == DXGI_ERROR_ACCESS_LOST || hr == DXGI_ERROR_INVALID_CALL) {
        dup_.Reset();
        return Result::AccessLost;
    }
    if (FAILED(hr)) {
        TD_LOGW("AcquireNextFrame: %s", hr_str(hr).c_str());
        dup_.Reset();
        return Result::Error;
    }
    holding_ = true;
    info.image_updated = fi.LastPresentTime.QuadPart != 0 && fi.AccumulatedFrames > 0;
    info.present_qpc = fi.LastPresentTime.QuadPart;
    if (info.image_updated) res.As(&frame_);

    if (fi.LastMouseUpdateTime.QuadPart != 0) {
        info.pointer_moved = true;
        cursor_visible_ = fi.PointerPosition.Visible != 0;
        info.cursor.x = int16_t(fi.PointerPosition.Position.x);
        info.cursor.y = int16_t(fi.PointerPosition.Position.y);
        info.cursor.visible = cursor_visible_ ? 1 : 0;
    }
    if (fi.PointerShapeBufferSize > 0) {
        shape_buf_.resize(fi.PointerShapeBufferSize);
        UINT need = 0;
        DXGI_OUTDUPL_POINTER_SHAPE_INFO si{};
        if (SUCCEEDED(dup_->GetFramePointerShape(UINT(shape_buf_.size()), shape_buf_.data(), &need, &si)))
            info.shape_changed = convert_shape(si, shape_buf_, info.shape);
    }
    return Result::Frame;
}

bool DesktopCapture::convert_shape(const DXGI_OUTDUPL_POINTER_SHAPE_INFO& si, const std::vector<uint8_t>& raw,
                                   proto::CursorShape& out) {
    out.hot_x = uint16_t(si.HotSpot.x);
    out.hot_y = uint16_t(si.HotSpot.y);
    if (si.Type == DXGI_OUTDUPL_POINTER_SHAPE_TYPE_MONOCHROME) {
        UINT w = si.Width, h = si.Height / 2;
        out.width = uint16_t(w);
        out.height = uint16_t(h);
        out.rgba.assign(size_t(w) * h * 4, 0);
        for (UINT y = 0; y < h; ++y)
            for (UINT x = 0; x < w; ++x) {
                uint8_t mask = uint8_t(0x80 >> (x % 8));
                bool and_bit = raw[y * si.Pitch + x / 8] & mask;
                bool xor_bit = raw[(y + h) * si.Pitch + x / 8] & mask;
                uint8_t* p = &out.rgba[(size_t(y) * w + x) * 4];
                if (!and_bit) {  // opaque: black or white
                    uint8_t c = xor_bit ? 255 : 0;
                    p[0] = p[1] = p[2] = c;
                    p[3] = 255;
                } else if (xor_bit) {  // invert screen: approximate with opaque black (visible on light UIs)
                    p[0] = p[1] = p[2] = 0;
                    p[3] = 255;
                }
            }
        return true;
    }
    UINT w = si.Width, h = si.Height;
    out.width = uint16_t(w);
    out.height = uint16_t(h);
    out.rgba.resize(size_t(w) * h * 4);
    bool masked = si.Type == DXGI_OUTDUPL_POINTER_SHAPE_TYPE_MASKED_COLOR;
    for (UINT y = 0; y < h; ++y)
        for (UINT x = 0; x < w; ++x) {
            const uint8_t* s = &raw[y * si.Pitch + x * 4];  // BGRA
            uint8_t* p = &out.rgba[(size_t(y) * w + x) * 4];
            p[0] = s[2];
            p[1] = s[1];
            p[2] = s[0];
            if (masked) {
                // mask 0: replace with color; 0xFF: XOR with screen -> show only non-black pixels
                bool xor_px = s[3] == 0xFF;
                p[3] = xor_px ? ((s[0] | s[1] | s[2]) ? 255 : 0) : 255;
            } else {
                p[3] = s[3];
            }
        }
    return true;
}

}  // namespace td::win
