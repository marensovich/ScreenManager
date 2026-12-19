// H.264 Annex-B helpers: NAL splitting and SPS VUI rewrite (bitstream_restriction, as Moonlight does)
// so that Android decoders output each frame immediately instead of holding it for reordering.
#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace td::h264 {

enum NalType : uint8_t {
    kSliceNonIdr = 1,
    kSliceIdr = 5,
    kSei = 6,
    kSps = 7,
    kPps = 8,
    kAud = 9,
};

struct Nal {
    size_t offset;  // start of start code
    size_t size;    // including start code
    size_t header;  // offset of NAL header byte (after start code)
    uint8_t type;
};

// Split an Annex-B buffer into NAL units (3- or 4-byte start codes).
std::vector<Nal> split_annexb(std::span<const uint8_t> data);

// Groups NALs into "slices" for transport: every VCL NAL becomes its own group;
// non-VCL NALs (SPS/PPS/SEI/AUD) are prepended to the following VCL NAL.
struct SliceGroup {
    size_t offset;
    size_t size;
    bool has_idr;
};
std::vector<SliceGroup> group_slices(std::span<const uint8_t> data);

// RBSP <-> EBSP
std::vector<uint8_t> unescape(std::span<const uint8_t> ebsp);
std::vector<uint8_t> escape(std::span<const uint8_t> rbsp);

struct SpsInfo {
    uint8_t profile_idc = 0;
    uint8_t level_idc = 0;
    uint32_t sps_id = 0;
    uint32_t chroma_format_idc = 1;
    bool separate_colour_plane = false;
    uint32_t log2_max_frame_num = 4;
    uint32_t log2_max_poc_lsb = 4;  // poc_type 0
    bool delta_pic_order_always_zero = false;  // poc_type 1
    bool frame_mbs_only = true;
    uint32_t width = 0, height = 0;
    uint32_t poc_type = 0;
    uint32_t max_num_ref_frames = 0;
    bool vui_present = false;
    bool bitstream_restriction = false;
    uint32_t max_num_reorder_frames = 0;
    uint32_t max_dec_frame_buffering = 0;
};

// Parse SPS NAL payload (starting with the NAL header byte, escaped).
std::optional<SpsInfo> parse_sps(std::span<const uint8_t> nal);

// Rewrite SPS NAL (header byte + escaped payload) so that VUI carries bitstream_restriction with
// max_num_reorder_frames = 0 and max_dec_frame_buffering = max(1, max_num_ref_frames).
// Returns nullopt if the SPS uses features we don't round-trip (scaling matrices).
std::optional<std::vector<uint8_t>> rewrite_sps_low_latency(std::span<const uint8_t> nal);

// Same, and with poc_to_2: pic_order_cnt_type 0 -> 2 (log2_max_pic_order_cnt_lsb removed). Slices of such an
// SPS must then be rewritten too (rewrite_slice_poc2). Only for frame_mbs_only streams.
std::optional<std::vector<uint8_t>> rewrite_sps(std::span<const uint8_t> nal, bool poc_to_2);

// Apply rewrite_sps_low_latency to every SPS inside an Annex-B buffer. Returns the new buffer.
std::vector<uint8_t> patch_annexb_sps(std::span<const uint8_t> data, bool* changed = nullptr);

struct PpsInfo {
    uint32_t pps_id = 0;
    uint32_t sps_id = 0;
    bool cabac = false;
    bool bottom_field_pic_order_in_frame_present = false;
    uint32_t num_slice_groups = 1;
    uint32_t num_ref_idx_l0_default = 1;
    uint32_t num_ref_idx_l1_default = 1;
    bool weighted_pred = false;
    uint32_t weighted_bipred_idc = 0;
    bool deblocking_filter_control_present = false;
    bool redundant_pic_cnt_present = false;
};
std::optional<PpsInfo> parse_pps(std::span<const uint8_t> nal);

// Rewrite one slice NAL (header byte + escaped payload) of a poc_type 0 stream as poc_type 2:
// pic_order_cnt_lsb (and delta_pic_order_cnt_bottom) are dropped from the slice header, the rest is kept
// bit-exact. CABAC slices: only the header is re-encoded, the byte-aligned slice data is copied as is.
std::optional<std::vector<uint8_t>> rewrite_slice_poc2(std::span<const uint8_t> nal, const SpsInfo& sps,
                                                       const PpsInfo& pps);

// Debug/test only: the inverse conversion (POC type 2 -> 0, pic_order_cnt_lsb = 2 * frame_num) over a whole
// Annex-B stream, so the 0 -> 2 path can be checked on real encoder output (encoders without B-frames emit type 2).
std::optional<std::vector<uint8_t>> debug_to_poc0(std::span<const uint8_t> annexb);

// Stateful low-latency rewriter for one encoder's output:
//  - SPS: VUI bitstream_restriction (max_num_reorder_frames = 0, max_dec_frame_buffering = max_num_ref_frames);
//  - poc2: pic_order_cnt_type 0 -> 2 in SPS and slices (ТЗ, "Сокращение задержки", as Moonlight does), so the
//    decoder outputs every frame right away without POC bookkeeping. Valid because NVENC low-latency output has
//    no B-frames and only reference pictures.
// Returns nullopt when a slice cannot be converted: POC rewriting is then switched off for good, the access unit
// must be dropped and the stream restarted with an IDR (whose SPS will be type 0 again).
class LowLatencyRewriter {
public:
    explicit LowLatencyRewriter(bool poc2 = true) : poc2_(poc2) {}
    std::optional<std::vector<uint8_t>> process(std::span<const uint8_t> annexb);
    bool poc2_active() const { return poc2_; }

private:
    bool poc2_;
    std::optional<SpsInfo> sps_[32];
    bool sps_poc2_[32] = {};
    std::optional<PpsInfo> pps_[256];
};

// Bit IO, exposed for tests.
class BitReader {
public:
    explicit BitReader(std::span<const uint8_t> d) : d_(d) {}
    uint32_t u(int n);
    uint32_t ue();
    int32_t se();
    bool ok() const { return ok_; }
    size_t bits_left() const { return d_.size() * 8 - pos_; }
    size_t pos() const { return pos_; }

private:
    std::span<const uint8_t> d_;
    size_t pos_ = 0;
    bool ok_ = true;
};

class BitWriter {
public:
    void u(int n, uint32_t v);
    void ue(uint32_t v);
    void se(int32_t v);
    void trailing();  // rbsp_stop_one_bit + alignment
    size_t bits() const;
    std::vector<uint8_t> take();

private:
    std::vector<uint8_t> out_;
    uint8_t cur_ = 0;
    int nbits_ = 0;
};

}  // namespace td::h264
