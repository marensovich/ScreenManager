#include "h264.h"

#include <algorithm>
#include <iterator>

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

size_t BitWriter::bits() const { return out_.size() * 8 + size_t(nbits_); }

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
// poc_mode: 0 keep, 2 = type 0 -> 2, 100 = type 2 -> 0 (debug_to_poc0, log2_max_poc_lsb = log2_max_frame_num + 1)
bool walk_sps(BitReader& r, BitWriter* w, SpsInfo& info, bool& stopped_at_vui_flag, int poc_mode = 0) {
    Copier c{r, w};
    info.profile_idc = uint8_t(c.u(8));
    c.u(8);  // constraint flags + reserved
    info.level_idc = uint8_t(c.u(8));
    info.sps_id = c.ue();
    uint32_t chroma = 1;
    if (high_profile(info.profile_idc)) {
        chroma = c.ue();
        if (chroma == 3) info.separate_colour_plane = c.u(1) != 0;
        c.ue();
        c.ue();
        c.u(1);
        if (c.u(1)) return false;  // seq_scaling_matrix_present: not supported (NVENC never emits it)
    }
    info.chroma_format_idc = chroma;
    info.log2_max_frame_num = c.ue() + 4;
    // pic_order_cnt_type: with poc_to_2 the type-0 field is dropped (read without copying)
    info.poc_type = r.ue();
    bool to2 = poc_mode == 2 && info.poc_type == 0;
    bool to0 = poc_mode == 100 && info.poc_type == 2;
    if (w) w->ue(to2 ? 2 : to0 ? 0 : info.poc_type);
    if (to0 && w) w->ue(info.log2_max_frame_num + 1 - 4);
    if (info.poc_type == 0) {
        info.log2_max_poc_lsb = r.ue() + 4;
        if (w && !to2) w->ue(info.log2_max_poc_lsb - 4);
    } else if (info.poc_type == 1) {
        info.delta_pic_order_always_zero = c.u(1) != 0;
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
    info.frame_mbs_only = frame_mbs_only != 0;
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
    return rewrite_sps(nal, false);
}

std::optional<std::vector<uint8_t>> rewrite_sps(std::span<const uint8_t> nal, bool poc_to_2) {
    if (nal.size() < 4 || (nal[0] & 0x1f) != kSps) return std::nullopt;
    auto rbsp = unescape(nal.subspan(1));
    BitReader r(rbsp);
    BitWriter w;
    SpsInfo info;
    bool stopped_at_vui_flag = false;
    if (!walk_sps(r, &w, info, stopped_at_vui_flag, poc_to_2 ? 2 : 0)) return std::nullopt;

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

// ---------------------------------------------------------------- PPS / slices (POC type 2)

std::optional<PpsInfo> parse_pps(std::span<const uint8_t> nal) {
    if (nal.size() < 2 || (nal[0] & 0x1f) != kPps) return std::nullopt;
    auto rbsp = unescape(nal.subspan(1));
    BitReader r(rbsp);
    PpsInfo p;
    p.pps_id = r.ue();
    p.sps_id = r.ue();
    p.cabac = r.u(1) != 0;
    p.bottom_field_pic_order_in_frame_present = r.u(1) != 0;
    p.num_slice_groups = r.ue() + 1;
    if (p.num_slice_groups > 1) return std::nullopt;  // FMO: not produced by NVENC, not supported
    p.num_ref_idx_l0_default = r.ue() + 1;
    p.num_ref_idx_l1_default = r.ue() + 1;
    p.weighted_pred = r.u(1) != 0;
    p.weighted_bipred_idc = r.u(2);
    r.se();  // pic_init_qp_minus26
    r.se();  // pic_init_qs_minus26
    r.se();  // chroma_qp_index_offset
    p.deblocking_filter_control_present = r.u(1) != 0;
    r.u(1);  // constrained_intra_pred_flag
    p.redundant_pic_cnt_present = r.u(1) != 0;
    if (!r.ok() || p.pps_id > 255 || p.sps_id > 31) return std::nullopt;
    return p;
}

namespace {

// Copies a slice header from r to w, dropping the POC fields (pic_order_cnt_lsb, delta_pic_order_cnt_bottom).
// Returns false on syntax we do not handle.
// to_poc0 (debug): the opposite, a type-2 slice gets pic_order_cnt_lsb = 2 * frame_num.
bool copy_slice_header(BitReader& r, BitWriter& w, uint8_t nal_header, const SpsInfo& sps, const PpsInfo& pps,
                       bool to_poc0 = false) {
    Copier c{r, &w};
    const uint32_t nal_ref_idc = (nal_header >> 5) & 3;
    const bool idr = (nal_header & 0x1f) == kSliceIdr;
    if (!sps.frame_mbs_only || sps.poc_type != (to_poc0 ? 2u : 0u)) return false;
    c.ue();                            // first_mb_in_slice
    uint32_t slice_type = c.ue() % 5;  // 0 P, 1 B, 2 I, 3 SP, 4 SI
    c.ue();                            // pic_parameter_set_id
    if (sps.separate_colour_plane) c.u(2);
    uint32_t frame_num = c.u(int(sps.log2_max_frame_num));
    if (idr) c.ue();                   // idr_pic_id
    if (to_poc0) {
        if (pps.bottom_field_pic_order_in_frame_present) return false;
        uint32_t bits = sps.log2_max_frame_num + 1;
        w.u(int(bits), (2 * frame_num) & ((1u << bits) - 1));
    } else {
        r.u(int(sps.log2_max_poc_lsb));  // pic_order_cnt_lsb: dropped
        if (pps.bottom_field_pic_order_in_frame_present) r.se();  // delta_pic_order_cnt_bottom: dropped
    }
    if (pps.redundant_pic_cnt_present) c.ue();
    const bool P = slice_type == 0 || slice_type == 3, B = slice_type == 1;
    if (B) c.u(1);  // direct_spatial_mv_pred_flag
    uint32_t l0 = pps.num_ref_idx_l0_default, l1 = pps.num_ref_idx_l1_default;
    if ((P || B) && c.u(1)) {  // num_ref_idx_active_override_flag
        l0 = c.ue() + 1;
        if (B) l1 = c.ue() + 1;
    }
    auto rplm = [&] {  // ref_pic_list_modification(), one list
        if (!c.u(1)) return true;
        for (int guard = 0; guard < 64; ++guard) {
            uint32_t idc = c.ue();
            if (idc == 3) return true;
            if (idc > 5) return false;
            c.ue();
        }
        return false;
    };
    if (slice_type != 2 && slice_type != 4 && !rplm()) return false;
    if (B && !rplm()) return false;
    if ((pps.weighted_pred && P) || (pps.weighted_bipred_idc == 1 && B)) {  // pred_weight_table()
        uint32_t chroma_array_type = sps.separate_colour_plane ? 0 : sps.chroma_format_idc;
        c.ue();
        if (chroma_array_type != 0) c.ue();
        auto table = [&](uint32_t n) {
            for (uint32_t i = 0; i < n && i < 32; ++i) {
                if (c.u(1)) {
                    c.se();
                    c.se();
                }
                if (chroma_array_type != 0 && c.u(1)) {
                    c.se();
                    c.se();
                    c.se();
                    c.se();
                }
            }
        };
        table(l0);
        if (B) table(l1);
    }
    if (nal_ref_idc != 0) {  // dec_ref_pic_marking()
        if (idr) {
            c.u(1);
            c.u(1);
        } else if (c.u(1)) {
            for (int guard = 0;; ++guard) {
                if (guard == 64) return false;
                uint32_t op = c.ue();
                if (op == 0) break;
                if (op > 6) return false;
                if (op == 1 || op == 3) c.ue();
                if (op == 2) c.ue();
                if (op == 3 || op == 6) c.ue();
                if (op == 4) c.ue();
            }
        }
    }
    if (pps.cabac && slice_type != 2 && slice_type != 4) c.ue();  // cabac_init_idc
    c.se();                                                         // slice_qp_delta
    if (slice_type == 3 || slice_type == 4) {
        if (slice_type == 3) c.u(1);
        c.se();
    }
    if (pps.deblocking_filter_control_present && c.ue() != 1) {
        c.se();
        c.se();
    }
    return r.ok();
}

// Position (in bits) of the rbsp_stop_one_bit: the last 1 bit of the buffer. SIZE_MAX if there is none.
size_t stop_bit_pos(const std::vector<uint8_t>& rbsp) {
    for (size_t i = rbsp.size(); i-- > 0;) {
        if (uint8_t b = rbsp[i]) {
            int t = 0;
            while (!(b & 1)) {
                b >>= 1;
                ++t;
            }
            return i * 8 + size_t(7 - t);
        }
    }
    return SIZE_MAX;
}

}  // namespace

namespace {
std::optional<std::vector<uint8_t>> rewrite_slice(std::span<const uint8_t> nal, const SpsInfo& sps,
                                                  const PpsInfo& pps, bool to_poc0) {
    if (nal.size() < 2) return std::nullopt;
    auto rbsp = unescape(nal.subspan(1));
    BitReader r(rbsp);
    BitWriter w;
    if (!copy_slice_header(r, w, nal[0], sps, pps, to_poc0)) return std::nullopt;
    if (pps.cabac) {
        // slice_data() starts with cabac_alignment_one_bit up to a byte boundary; after that everything is
        // byte-aligned and is copied as is.
        while (w.bits() % 8) w.u(1, 1);
        size_t data_byte = (r.pos() + 7) / 8;
        if (data_byte > rbsp.size()) return std::nullopt;
        auto out_rbsp = w.take();
        out_rbsp.insert(out_rbsp.end(), rbsp.begin() + data_byte, rbsp.end());
        rbsp.swap(out_rbsp);
    } else {
        // CAVLC: slice data is a bit stream, every bit after the header moves.
        size_t stop = stop_bit_pos(rbsp);
        if (stop == SIZE_MAX || stop < r.pos()) return std::nullopt;
        size_t n = stop - r.pos();
        while (n >= 24) {
            w.u(24, r.u(24));
            n -= 24;
        }
        if (n) w.u(int(n), r.u(int(n)));
        w.trailing();
        rbsp = w.take();
    }
    std::vector<uint8_t> out;
    out.reserve(rbsp.size() + rbsp.size() / 64 + 2);
    out.push_back(nal[0]);
    auto esc = escape(rbsp);
    out.insert(out.end(), esc.begin(), esc.end());
    if (out.back() == 0) out.push_back(3);  // cabac_zero_word at the very end
    return out;
}
}  // namespace

std::optional<std::vector<uint8_t>> rewrite_slice_poc2(std::span<const uint8_t> nal, const SpsInfo& sps,
                                                       const PpsInfo& pps) {
    return rewrite_slice(nal, sps, pps, false);
}

std::optional<std::vector<uint8_t>> debug_to_poc0(std::span<const uint8_t> d) {
    std::vector<uint8_t> out;
    std::optional<SpsInfo> sps[32];
    std::optional<PpsInfo> pps[256];
    for (auto& nal : split_annexb(d)) {
        size_t sc = nal.header - nal.offset;
        auto body = d.subspan(nal.header, nal.size - sc);
        size_t len = body.size();
        while (len > 1 && body[len - 1] == 0) --len;
        body = body.subspan(0, len);
        std::optional<std::vector<uint8_t>> repl;
        if (nal.type == kSps) {
            auto info = parse_sps(body);
            if (!info || info->poc_type != 2 || info->sps_id > 31) return std::nullopt;
            auto rbsp = unescape(body.subspan(1));
            BitReader r(rbsp);
            BitWriter w;
            SpsInfo tmp;
            bool stop = false;
            if (!walk_sps(r, &w, tmp, stop, 100)) return std::nullopt;
            // walk_sps stops before vui_parameters_present_flag (no VUI) or before bitstream_restriction_flag:
            // either way one 0 bit ends the SPS (the low-latency rewrite adds bitstream_restriction back).
            w.u(1, 0);
            w.trailing();
            std::vector<uint8_t> n = {body[0]};
            auto e = escape(w.take());
            n.insert(n.end(), e.begin(), e.end());
            info->poc_type = 0;
            info->log2_max_poc_lsb = info->log2_max_frame_num + 1;
            sps[info->sps_id] = info;
            repl = std::move(n);
        } else if (nal.type == kPps) {
            if (auto info = parse_pps(body)) pps[info->pps_id] = info;
        } else if (nal.type == kSliceNonIdr || nal.type == kSliceIdr) {
            auto pre = unescape(body.subspan(1, std::min<size_t>(body.size() - 1, 16)));
            BitReader r(pre);
            r.ue();
            r.ue();
            uint32_t id = r.ue();
            if (!r.ok() || id > 255 || !pps[id] || !sps[pps[id]->sps_id]) return std::nullopt;
            SpsInfo s2 = *sps[pps[id]->sps_id];
            s2.poc_type = 2;
            repl = rewrite_slice(body, s2, *pps[id], true);
            if (!repl) return std::nullopt;
        }
        out.insert(out.end(), d.begin() + nal.offset, d.begin() + nal.header);
        if (repl) out.insert(out.end(), repl->begin(), repl->end());
        else out.insert(out.end(), d.begin() + nal.offset + sc, d.begin() + nal.offset + nal.size);
    }
    return out;
}

std::optional<std::vector<uint8_t>> LowLatencyRewriter::process(std::span<const uint8_t> d) {
    std::vector<uint8_t> out;
    out.reserve(d.size() + 32);
    for (auto& nal : split_annexb(d)) {
        size_t sc = nal.header - nal.offset;
        auto body = d.subspan(nal.header, nal.size - sc);
        size_t len = body.size();
        while (len > 1 && body[len - 1] == 0) --len;  // trailing_zero_8bits / leading zero of the next start code
        body = body.subspan(0, len);
        std::optional<std::vector<uint8_t>> repl;

        if (nal.type == kSps) {
            if (auto info = parse_sps(body); info && info->sps_id < 32) {
                bool to2 = poc2_ && info->poc_type == 0 && info->frame_mbs_only;
                repl = rewrite_sps(body, to2);
                if (repl) {
                    sps_[info->sps_id] = info;
                    sps_poc2_[info->sps_id] = to2;
                } else {
                    sps_poc2_[info->sps_id] = false;
                }
            }
        } else if (nal.type == kPps) {
            if (auto info = parse_pps(body)) pps_[info->pps_id] = info;
        } else if (nal.type == kSliceNonIdr || nal.type == kSliceIdr) {
            // pic_parameter_set_id is the third ue() of the header
            auto pre = unescape(body.subspan(1, std::min<size_t>(body.size() - 1, 16)));
            BitReader r(pre);
            r.ue();
            r.ue();
            uint32_t pps_id = r.ue();
            const PpsInfo* pps = r.ok() && pps_id < 256 && pps_[pps_id] ? &*pps_[pps_id] : nullptr;
            if (!pps && poc2_ && std::any_of(std::begin(sps_poc2_), std::end(sps_poc2_), [](bool v) { return v; })) {
                poc2_ = false;  // slice of an unknown PPS in a converted stream
                for (auto& f : sps_poc2_) f = false;
                return std::nullopt;
            }
            if (pps && sps_poc2_[pps->sps_id] && sps_[pps->sps_id]) {
                // POC type 2 needs output order == decoding order and no two non-reference pictures in a row;
                // NVENC low-latency streams (no B-frames) only have reference pictures, anything else bails out.
                if (((body[0] >> 5) & 3) == 0) repl = std::nullopt;
                else repl = rewrite_slice_poc2(body, *sps_[pps->sps_id], *pps);
                if (!repl) {
                    poc2_ = false;  // the decoder already has a type-2 SPS: this AU cannot be sent, restart at an IDR
                    for (auto& f : sps_poc2_) f = false;
                    return std::nullopt;
                }
            }
        }
        out.insert(out.end(), d.begin() + nal.offset, d.begin() + nal.header);
        if (repl) out.insert(out.end(), repl->begin(), repl->end());
        else out.insert(out.end(), d.begin() + nal.offset + sc, d.begin() + nal.offset + nal.size);
    }
    return out;
}

}  // namespace td::h264
