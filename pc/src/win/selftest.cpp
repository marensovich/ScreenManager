#include "selftest.h"

#include <cstdio>
#include <fstream>
#include <vector>

#include <d3d11_1.h>

#include "capture.h"
#include "core/h264.h"
#include "core/stats.h"
#include "nvenc.h"
#include "vdisplay.h"

namespace td::win {

int run_selftest(const SelftestOptions& o) {
    std::wstring gdi = o.output.empty() ? primary_gdi_name() : o.output;
    std::printf("output: %ls\n", gdi.c_str());
    std::string why;
    if (!NvEncoder::runtime_available(&why)) {
        std::printf("NVENC unavailable: %s\n", why.c_str());
        return 2;
    }
    auto gpu = create_gpu_for_output(gdi, o.gpu);
    if (!gpu) {
        std::printf("no GPU\n");
        return 2;
    }
    std::printf("gpu: %ls (vendor %04x)\n", gpu->desc.Description, gpu->desc.VendorId);
    DesktopCapture cap;
    if (!cap.init(*gpu, gdi)) {
        std::printf("capture init failed\n");
        return 3;
    }
    std::printf("capture: %ux%u\n", cap.width(), cap.height());
    // NVENC needs even dimensions
    EncoderParams ep;
    ep.width = cap.width() & ~1u;
    ep.height = cap.height() & ~1u;
    ep.bitrate_kbps = o.bitrate_kbps;
    ep.slices = o.slices;
    NvEncoder enc;
    if (!enc.init(gpu->device.Get(), ep, &why)) {
        std::printf("encoder init failed: %s\n", why.c_str());
        return 4;
    }
    auto seq = enc.sequence_header();
    if (auto nals = h264::split_annexb(seq); !nals.empty()) {
        auto& n = nals[0];
        auto sps = h264::parse_sps(std::span<const uint8_t>(seq).subspan(n.header, n.size - (n.header - n.offset)));
        if (sps)
            std::printf("SPS: profile %u level %u %ux%u poc_type=%u refs=%u reorder=%u dpb=%u\n", sps->profile_idc,
                        sps->level_idc, sps->width, sps->height, sps->poc_type, sps->max_num_ref_frames,
                        sps->max_num_reorder_frames, sps->max_dec_frame_buffering);
    }

    std::ofstream dump;
    if (!o.out_file.empty()) dump.open(o.out_file, std::ios::binary);
    std::ofstream raw;
    if (!o.raw_file.empty()) {
        raw.open(o.raw_file, std::ios::binary);
        enc.set_keep_raw(true);
    }

    std::vector<double> enc_ms, sizes_kb;
    int frames = 0, timeouts = 0, slices_total = 0;
    uint64_t t_end = now_ns() + uint64_t(o.seconds * 1e9);
    bool first = true;
    uint64_t bytes = 0;
    D3D11_BOX box{0, 0, 0, ep.width, ep.height, 1};
    ComPtr<ID3D11RenderTargetView> rtv;
    ComPtr<ID3D11DeviceContext1> ctx1;
    if (o.synthetic_motion) {
        gpu->device->CreateRenderTargetView(enc.input(), nullptr, &rtv);
        gpu->context.As(&ctx1);
        if (!ctx1) rtv.Reset();
    }
    uint64_t next_synth = now_ns();
    uint64_t trim_at = o.trim ? now_ns() + 1'000'000'000ull : 0;
    while (now_ns() < t_end) {
        if (trim_at && now_ns() >= trim_at) {
            trim_at = 0;
            auto m = process_memory();
            trim_working_set();
            std::printf("trim after 1 s: working set %.1f MB -> %.1f MB\n", m.ws_mb, process_memory().ws_mb);
        }
        DesktopCapture::Info info;
        auto r = cap.acquire(o.synthetic_motion ? 1 : 100, info);
        if (o.synthetic_motion) {
            uint64_t t = now_ns();
            if (t < next_synth) {
                if (r == DesktopCapture::Result::Frame) cap.release();
                Sleep(1);
                continue;
            }
            next_synth += 1'000'000'000ull / ep.fps;
        }
        if (r == DesktopCapture::Result::Timeout) {
            ++timeouts;
            if (!first && !o.synthetic_motion) continue;
        } else if (r != DesktopCapture::Result::Frame) {
            std::printf("capture lost (%d), re-init\n", int(r));
            if (!cap.init(*gpu, gdi)) return 3;
            continue;
        }
        if (r == DesktopCapture::Result::Frame && !info.image_updated && !first && !o.synthetic_motion) {
            cap.release();
            continue;
        }
        uint64_t t0 = now_ns();
        if (cap.texture()) gpu->context->CopySubresourceRegion(enc.input(), 0, 0, 0, 0, cap.texture(), 0, &box);
        cap.release();
        if (o.synthetic_motion && rtv) {
            // moving square so P-frames carry real content even on a static desktop
            float color[4] = {float(frames % 60) / 60.f, 0.5f, 1.f - float(frames % 60) / 60.f, 1.f};
            LONG x = LONG((frames * 16) % (ep.width - 256));
            D3D11_RECT rc{x, 100, x + 256, 356};
            ctx1->ClearView(rtv.Get(), color, &rc, 1);
        }
        NvEncoder::Output out;
        if (!enc.encode(first, out)) {
            std::printf("encode failed\n");
            return 5;
        }
        first = false;
        enc_ms.push_back(double(now_ns() - t0) / 1e6);
        sizes_kb.push_back(double(out.data.size()) / 1024.0);
        slices_total += int(h264::group_slices(out.data).size());
        bytes += out.data.size();
        ++frames;
        if (dump) dump.write(reinterpret_cast<const char*>(out.data.data()), std::streamsize(out.data.size()));
        if (raw) raw.write(reinterpret_cast<const char*>(out.raw.data()), std::streamsize(out.raw.size()));
    }
    std::printf("frames encoded: %d in %.1f s (static-screen timeouts: %d)\n", frames, o.seconds, timeouts);
    if (frames) {
        std::printf("copy+encode ms: avg %.2f  p95 %.2f  max %.2f\n", mean(enc_ms), percentile(enc_ms, 95),
                    percentile(enc_ms, 100));
        std::printf("frame KiB: avg %.1f  max %.1f   slices/frame %.1f   bitrate %.1f Mbit/s\n", mean(sizes_kb),
                    percentile(sizes_kb, 100), double(slices_total) / frames, double(bytes) * 8 / 1e6 / o.seconds);
    }
    {
        auto m = process_memory();
        std::printf("memory: working set %.1f MB (peak %.1f), private %.1f MB\n", m.ws_mb, m.peak_ws_mb, m.private_mb);
    }
    std::printf("POC type 2 rewrite: %s\n", enc.poc2_active() ? "on" : "off");
    std::printf("SELFTEST OK\n");
    return 0;
}

}  // namespace td::win
