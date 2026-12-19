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

// Apply rewrite_sps_low_latency to every SPS inside an Annex-B buffer. Returns the new buffer.
std::vector<uint8_t> patch_annexb_sps(std::span<const uint8_t> data, bool* changed = nullptr);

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
    std::vector<uint8_t> take();

private:
    std::vector<uint8_t> out_;
    uint8_t cur_ = 0;
    int nbits_ = 0;
};

}  // namespace td::h264
