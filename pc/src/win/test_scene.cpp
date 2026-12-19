#include "test_scene.h"

#include <cmath>
#include <cstring>

#include "core/log.h"

namespace td::win {

namespace {

// Deterministic "page of text": lines of glyph-like dark blocks on a light background.
std::vector<uint32_t> make_text_page(uint32_t w, uint32_t h) {
    std::vector<uint32_t> px(size_t(w) * h, 0xFFF4F4F4);
    uint32_t rng = 12345;
    auto rnd = [&] {
        rng = rng * 1664525u + 1013904223u;
        return rng >> 8;
    };
    const uint32_t line_h = 22, glyph_h = 14;
    for (uint32_t ly = 6; ly + glyph_h < h; ly += line_h) {
        uint32_t x = 24 + rnd() % 40;
        uint32_t line_end = w - 24 - rnd() % (w / 3);
        while (x + 12 < line_end) {
            uint32_t word = 2 + rnd() % 9;
            for (uint32_t c = 0; c < word && x + 10 < line_end; ++c) {
                uint32_t gw = 6 + rnd() % 4;
                uint32_t pattern = rnd();
                uint32_t color = (rnd() % 11 == 0) ? 0xFF1A4FB0 : 0xFF202020;
                for (uint32_t gy = 0; gy < glyph_h; ++gy)
                    for (uint32_t gx = 0; gx < gw; ++gx) {
                        bool on = ((pattern >> ((gy / 3) * 3 + gx / 3)) & 1) != 0 || gx == 0 || gy == glyph_h - 1;
                        if (on && ((gx + gy + pattern) % 5 != 0)) px[size_t(ly + gy) * w + x + gx] = color;
                    }
                x += gw + 2;
            }
            x += 8;
        }
    }
    return px;
}

}  // namespace

std::optional<TestClip> encode_test_clip(const GpuContext& gpu, const Profile& p, const EncoderParams& base,
                                         double seconds, std::string* err) {
    EncoderParams ep = base;
    ep.width = p.width;
    ep.height = p.height;
    ep.fps = p.fps;
    ep.bitrate_kbps = p.bitrate_kbps;
    NvEncoder enc;
    if (!enc.init(gpu.device.Get(), ep, err)) return std::nullopt;

    const uint32_t W = p.width, H = p.height;
    const uint32_t grad_h = H / 4;
    auto page = make_text_page(W, H * 2);
    std::vector<uint32_t> frame(size_t(W) * H);
    std::vector<uint8_t> lut(W);
    for (uint32_t x = 0; x < W; ++x) lut[x] = uint8_t(127.5 + 127.5 * std::sin(double(x) / W * 6.283185307));
    TestClip clip;
    clip.csd = enc.sequence_header();
    const int n = int(std::lround(seconds * p.fps));
    for (int i = 0; i < n; ++i) {
        // moving gradient band: one sine period across the width, phase-shifted per row (LUT, no per-pixel sin)
        uint32_t shift = uint32_t(double(i) / p.fps * 0.5 * W) % W;
        for (uint32_t y = 0; y < grad_h; ++y) {
            uint32_t* row = frame.data() + size_t(y) * W;
            uint32_t ry = (shift + y * W / (3 * grad_h)) % W;
            uint32_t by = (shift + W - y * W / (6 * grad_h) % W) % W;
            for (uint32_t x = 0; x < W; ++x) {
                uint32_t xr = x + ry, xb = x + by, xg = x + shift;
                row[x] = 0xFF000000u | (uint32_t(lut[xr >= W ? xr - W : xr]) << 16) |
                         (uint32_t(lut[(xg >= W ? xg - W : xg + W / 3) % W]) << 8) | lut[(xb + 2 * W / 3) % W];
            }
        }
        // scrolling text, ~10 px per frame at 60 FPS (fast scroll, worst case for the decoder)
        uint32_t scroll = uint32_t(double(i) * 600.0 / p.fps) % H;
        for (uint32_t y = grad_h; y < H; ++y)
            std::memcpy(frame.data() + size_t(y) * W, page.data() + size_t(y + scroll) * W, size_t(W) * 4);

        gpu.context->UpdateSubresource(enc.input(), 0, nullptr, frame.data(), W * 4, 0);
        NvEncoder::Output out;
        if (!enc.encode(i == 0, out)) {
            if (err) *err = "encode failed";
            return std::nullopt;
        }
        clip.frames.push_back(std::move(out.data));
    }
    TD_LOGI("test clip %s: %d frames", p.name().c_str(), n);
    return clip;
}

}  // namespace td::win
