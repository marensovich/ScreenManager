#include "h264.h"

namespace td::h264 {

// ---------------------------------------------------------------- bit IO

uint32_t BitReader::u(int n) {
    uint32_t v = 0;
    for (int i = 0; i < n; ++i) {
        if (pos_ >= d_.size() * 8) {
            ok_ = false;
            return 0;
        }
        uint8_t bit = (d_[pos_ >> 3] >> (7 - (pos_ & 7))) & 1;
        v = (v << 1) | bit;
        ++pos_;
    }
    return v;
}

uint32_t BitReader::ue() {
    int zeros = 0;
    while (u(1) == 0) {
        if (!ok_ || ++zeros > 31) {
            ok_ = false;
            return 0;
        }
    }
    if (zeros == 0) return 0;
    return ((1u << zeros) - 1) + u(zeros);
}

int32_t BitReader::se() {
    uint32_t k = ue();
    return (k & 1) ? int32_t((k + 1) / 2) : -int32_t(k / 2);
}

void BitWriter::u(int n, uint32_t v) {
    for (int i = n - 1; i >= 0; --i) {
        cur_ = uint8_t((cur_ << 1) | ((v >> i) & 1));
        if (++nbits_ == 8) {
            out_.push_back(cur_);
            cur_ = 0;
            nbits_ = 0;
        }
    }
}

void BitWriter::ue(uint32_t v) {
    uint64_t x = uint64_t(v) + 1;
    int len = 0;
    for (uint64_t t = x; t > 1; t >>= 1) ++len;
    u(len, 0);
    // write x in len+1 bits
    for (int i = len; i >= 0; --i) u(1, uint32_t((x >> i) & 1));
}

void BitWriter::se(int32_t v) { ue(v > 0 ? uint32_t(2 * v - 1) : uint32_t(-2 * int64_t(v))); }

void BitWriter::trailing() {
    u(1, 1);
    while (nbits_ != 0) u(1, 0);
}

std::vector<uint8_t> BitWriter::take() {
    if (nbits_) {
        out_.push_back(uint8_t(cur_ << (8 - nbits_)));
        cur_ = 0;
        nbits_ = 0;
    }
    return std::move(out_);
}

// ---------------------------------------------------------------- NAL

std::vector<Nal> split_annexb(std::span<const uint8_t> d) {
    std::vector<Nal> nals;
    size_t n = d.size();
    auto find_start = [&](size_t from, size_t& sc_len) -> size_t {
        for (size_t i = from; i + 3 <= n; ++i) {
            if (d[i] == 0 && d[i + 1] == 0) {
                if (d[i + 2] == 1) {
                    sc_len = 3;
                    return i;
                }
                if (i + 4 <= n && d[i + 2] == 0 && d[i + 3] == 1) {
                    sc_len = 4;
                    return i;
                }
            }
        }
        sc_len = 0;
        return n;
    };
    size_t sc = 0;
    size_t s = find_start(0, sc);
    while (s < n) {
        size_t hdr = s + sc;
        size_t sc2 = 0;
        size_t next = find_start(hdr, sc2);
        if (hdr < n) nals.push_back({s, next - s, hdr, uint8_t(d[hdr] & 0x1f)});
        s = next;
        sc = sc2;
    }
    return nals;
}

std::vector<SliceGroup> group_slices(std::span<const uint8_t> d) {
    std::vector<SliceGroup> out;
    auto nals = split_annexb(d);
    size_t pending_start = SIZE_MAX;
    for (auto& nal : nals) {
        bool vcl = nal.type >= 1 && nal.type <= 5;
        if (!vcl) {
            if (pending_start == SIZE_MAX) pending_start = nal.offset;
            continue;
        }
        size_t start = pending_start == SIZE_MAX ? nal.offset : pending_start;
        out.push_back({start, nal.offset + nal.size - start, nal.type == kSliceIdr});
        pending_start = SIZE_MAX;
    }
    if (pending_start != SIZE_MAX) {
        // trailing non-VCL data: attach to the last group or emit alone
        if (!out.empty()) out.back().size = d.size() - out.back().offset;
        else out.push_back({pending_start, d.size() - pending_start, false});
    }
    return out;
}

std::vector<uint8_t> unescape(std::span<const uint8_t> e) {
    std::vector<uint8_t> r;
    r.reserve(e.size());
    int zeros = 0;
    for (uint8_t b : e) {
        if (zeros >= 2 && b == 3) {
            zeros = 0;
            continue;
        }
        r.push_back(b);
        zeros = b == 0 ? zeros + 1 : 0;
    }
    return r;
}

std::vector<uint8_t> escape(std::span<const uint8_t> r) {
    std::vector<uint8_t> e;
    e.reserve(r.size() + 8);
    int zeros = 0;
    for (uint8_t b : r) {
        if (zeros >= 2 && b <= 3) {
            e.push_back(3);
            zeros = 0;
        }
        e.push_back(b);
        zeros = b == 0 ? zeros + 1 : 0;
    }
    return e;
}

// ---------------------------------------------------------------- SPS

namespace {

bool high_profile(uint32_t p) {
    switch (p) {
        case 100: case 110: case 122: case 244: case 44: case 83:
        case 86: case 118: case 128: case 138: case 139: case 134: case 135:
            return true;
        default:
            return false;
    }
}

// Reads from r and (optionally) copies to w.
struct Copier {
    BitReader& r;
    BitWriter* w;
    uint32_t u(int n) {
        uint32_t v = r.u(n);
        if (w) w->u(n, v);
        return v;
    }
    uint32_t ue() {
        uint32_t v = r.ue();
        if (w) w->ue(v);
        return v;
    }
    int32_t se() {
        int32_t v = r.se();
        if (w) w->se(v);
        return v;
    }
};

void hrd(Copier& c) {
    uint32_t cnt = c.ue() + 1;
    c.u(4);
    c.u(4);
    for (uint32_t i = 0; i < cnt && i < 32; ++i) {
        c.ue();
        c.ue();
        c.u(1);
    }
    c.u(5);
    c.u(5);
    c.u(5);
    c.u(5);
}

// Parses SPS RBSP (without NAL header). If w != nullptr copies everything up to (not including)
// the bitstream_restriction_flag, or up to vui_parameters_present_flag when there is no VUI.
// Returns false on unsupported/malformed input.
bool walk_sps(BitReader& r, BitWriter* w, SpsInfo& info, bool& stopped_at_vui_flag) {
    Copier c{r, w};
    info.profile_idc = uint8_t(c.u(8));
    c.u(8);  // constraint flags + reserved
    info.level_idc = uint8_t(c.u(8));
    c.ue();  // sps id
    uint32_t chroma = 1;
    if (high_profile(info.profile_idc)) {
        chroma = c.ue();
        if (chroma == 3) c.u(1);
        c.ue();
        c.ue();
        c.u(1);
        if (c.u(1)) return false;  // seq_scaling_matrix_present: not supported (NVENC never emits it)
    }
    c.ue();  // log2_max_frame_num_minus4
    info.poc_type = c.ue();
    if (info.poc_type == 0) {
        c.ue();
    } else if (info.poc_type == 1) {
        c.u(1);
        c.se();
        c.se();
        uint32_t n = c.ue();
        for (uint32_t i = 0; i < n && i < 256; ++i) c.se();
    }
    info.max_num_ref_frames = c.ue();
    c.u(1);  // gaps
    uint32_t wmbs = c.ue() + 1;
    uint32_t hmap = c.ue() + 1;
    uint32_t frame_mbs_only = c.u(1);
    if (!frame_mbs_only) c.u(1);
    c.u(1);  // direct_8x8
    uint32_t cl = 0, cr = 0, ct = 0, cb = 0;
    if (c.u(1)) {
        cl = c.ue();
        cr = c.ue();
        ct = c.ue();
        cb = c.ue();
    }
    uint32_t sub_w = chroma == 1 || chroma == 2 ? 2 : 1;
    uint32_t sub_h = (chroma == 1 ? 2 : 1) * (2 - frame_mbs_only);
    info.width = wmbs * 16 - sub_w * (cl + cr);
    info.height = hmap * 16 * (2 - frame_mbs_only) - sub_h * (ct + cb);

    // vui_parameters_present_flag
    uint32_t vui = r.u(1);
    info.vui_present = vui != 0;
    if (!vui) {
        stopped_at_vui_flag = true;
        return r.ok();
    }
    if (w) w->u(1, 1);
    stopped_at_vui_flag = false;
    if (c.u(1)) {  // aspect_ratio_info_present
        if (c.u(8) == 255) {
            c.u(16);
            c.u(16);
        }
    }
    if (c.u(1)) c.u(1);  // overscan
    if (c.u(1)) {        // video_signal_type
        c.u(3);
        c.u(1);
        if (c.u(1)) {
            c.u(8);
            c.u(8);
            c.u(8);
        }
    }
    if (c.u(1)) {  // chroma_loc
        c.ue();
        c.ue();
    }
    if (c.u(1)) {  // timing
        c.u(32);
        c.u(32);
        c.u(1);
    }
    uint32_t nal_hrd = c.u(1);
    if (nal_hrd) hrd(c);
    uint32_t vcl_hrd = c.u(1);
    if (vcl_hrd) hrd(c);
    if (nal_hrd || vcl_hrd) c.u(1);  // low_delay_hrd
    c.u(1);                           // pic_struct_present
    // bitstream_restriction_flag: read without copying
    info.bitstream_restriction = r.u(1) != 0;
    if (info.bitstream_restriction) {
        r.u(1);
        r.ue();
        r.ue();
        r.ue();
        r.ue();
        info.max_num_reorder_frames = r.ue();
        info.max_dec_frame_buffering = r.ue();
    }
    return r.ok();
}

}  // namespace

std::optional<SpsInfo> parse_sps(std::span<const uint8_t> nal) {
    if (nal.size() < 4 || (nal[0] & 0x1f) != kSps) return std::nullopt;
    auto rbsp = unescape(nal.subspan(1));
    BitReader r(rbsp);
    SpsInfo info;
    bool stop = false;
    if (!walk_sps(r, nullptr, info, stop)) return std::nullopt;
    return info;
}

std::optional<std::vector<uint8_t>> rewrite_sps_low_latency(std::span<const uint8_t> nal) {
    if (nal.size() < 4 || (nal[0] & 0x1f) != kSps) return std::nullopt;
    auto rbsp = unescape(nal.subspan(1));
    BitReader r(rbsp);
    BitWriter w;
    SpsInfo info;
    bool stopped_at_vui_flag = false;
    if (!walk_sps(r, &w, info, stopped_at_vui_flag)) return std::nullopt;

    if (stopped_at_vui_flag) {
        // Emit a minimal VUI: everything absent except bitstream_restriction.
        w.u(1, 1);  // vui_parameters_present_flag
        w.u(1, 0);  // aspect_ratio_info_present
        w.u(1, 0);  // overscan
        w.u(1, 0);  // video_signal_type
        w.u(1, 0);  // chroma_loc
        w.u(1, 0);  // timing
        w.u(1, 0);  // nal_hrd
        w.u(1, 0);  // vcl_hrd
        w.u(1, 0);  // pic_struct_present
    }
    uint32_t dpb = info.max_num_ref_frames ? info.max_num_ref_frames : 1;
    w.u(1, 1);   // bitstream_restriction_flag
    w.u(1, 1);   // motion_vectors_over_pic_boundaries_flag
    w.ue(2);     // max_bytes_per_pic_denom
    w.ue(1);     // max_bits_per_mb_denom
    w.ue(16);    // log2_max_mv_length_horizontal
    w.ue(16);    // log2_max_mv_length_vertical
    w.ue(0);     // max_num_reorder_frames
    w.ue(dpb);   // max_dec_frame_buffering
    w.trailing();
    auto out_rbsp = w.take();
    std::vector<uint8_t> out;
    out.push_back(nal[0]);
    auto esc = escape(out_rbsp);
    out.insert(out.end(), esc.begin(), esc.end());
    return out;
}

std::vector<uint8_t> patch_annexb_sps(std::span<const uint8_t> d, bool* changed) {
    if (changed) *changed = false;
    std::vector<uint8_t> out;
    out.reserve(d.size() + 16);
    for (auto& nal : split_annexb(d)) {
        size_t sc = nal.header - nal.offset;
        if (nal.type == kSps) {
            auto body = d.subspan(nal.header, nal.size - sc);
            // strip trailing zero bytes (trailing_zero_8bits) before rewriting
            size_t len = body.size();
            while (len > 1 && body[len - 1] == 0) --len;
            if (auto nsps = rewrite_sps_low_latency(body.subspan(0, len))) {
                out.insert(out.end(), d.begin() + nal.offset, d.begin() + nal.header);
                out.insert(out.end(), nsps->begin(), nsps->end());
                if (changed) *changed = true;
                continue;
            }
        }
        out.insert(out.end(), d.begin() + nal.offset, d.begin() + nal.offset + nal.size);
    }
    return out;
}

}  // namespace td::h264
