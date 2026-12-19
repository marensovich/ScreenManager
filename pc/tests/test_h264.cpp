#include "core/h264.h"
#include "test.h"

using namespace td::h264;

// Builds a High-profile SPS similar to what NVENC emits (1920x1200, POC type 2, 1 ref, with/without VUI).
static std::vector<uint8_t> make_sps(bool with_vui, uint32_t poc_type = 2) {
    BitWriter w;
    w.u(8, 100);  // profile_idc High
    w.u(8, 0);
    w.u(8, 42);   // level 4.2
    w.ue(0);      // sps id
    w.ue(1);      // chroma 4:2:0
    w.ue(0);
    w.ue(0);
    w.u(1, 0);
    w.u(1, 0);    // no scaling matrix
    w.ue(0);      // log2_max_frame_num-4
    w.ue(poc_type);
    if (poc_type == 0) w.ue(2);
    w.ue(1);      // max_num_ref_frames
    w.u(1, 0);
    w.ue(119);    // 1920/16 - 1
    w.ue(74);     // 1200/16 = 75 -> 74
    w.u(1, 1);    // frame_mbs_only
    w.u(1, 1);    // direct_8x8
    w.u(1, 0);    // no cropping (1200 = 75*16)
    w.u(1, with_vui ? 1 : 0);
    if (with_vui) {
        w.u(1, 0);  // aspect
        w.u(1, 0);  // overscan
        w.u(1, 1);  // video signal
        w.u(3, 5);
        w.u(1, 0);
        w.u(1, 1);
        w.u(8, 1);
        w.u(8, 1);
        w.u(8, 1);
        w.u(1, 0);  // chroma loc
        w.u(1, 1);  // timing
        w.u(32, 1);
        w.u(32, 120);
        w.u(1, 0);
        w.u(1, 0);  // nal hrd
        w.u(1, 0);  // vcl hrd
        w.u(1, 0);  // pic struct
        w.u(1, 0);  // bitstream restriction absent
    }
    w.trailing();
    auto rbsp = w.take();
    std::vector<uint8_t> nal = {0x67};
    auto e = escape(rbsp);
    nal.insert(nal.end(), e.begin(), e.end());
    return nal;
}

TEST("h264: bit writer/reader exp-golomb") {
    BitWriter w;
    for (uint32_t v : {0u, 1u, 2u, 7u, 255u, 65535u}) w.ue(v);
    w.se(-3);
    w.se(4);
    auto b = w.take();
    BitReader r(b);
    for (uint32_t v : {0u, 1u, 2u, 7u, 255u, 65535u}) CHECK_EQ(r.ue(), v);
    CHECK_EQ(r.se(), -3);
    CHECK_EQ(r.se(), 4);
    CHECK(r.ok());
}

TEST("h264: escape/unescape") {
    std::vector<uint8_t> raw = {0, 0, 0, 0, 0, 1, 0, 0, 2, 5};
    auto e = escape(raw);
    CHECK((e == std::vector<uint8_t>{0, 0, 3, 0, 0, 3, 0, 1, 0, 0, 3, 2, 5}));
    CHECK(unescape(e) == raw);
}

TEST("h264: parse synthetic sps") {
    auto sps = make_sps(true);
    auto i = parse_sps(sps);
    REQUIRE(i.has_value());
    CHECK_EQ(i->width, 1920u);
    CHECK_EQ(i->height, 1200u);
    CHECK_EQ(i->poc_type, 2u);
    CHECK(i->vui_present);
    CHECK(!i->bitstream_restriction);
}

TEST("h264: rewrite adds bitstream_restriction (with VUI)") {
    auto sps = make_sps(true);
    auto out = rewrite_sps_low_latency(sps);
    REQUIRE(out.has_value());
    auto i = parse_sps(*out);
    REQUIRE(i.has_value());
    CHECK(i->bitstream_restriction);
    CHECK_EQ(i->max_num_reorder_frames, 0u);
    CHECK_EQ(i->max_dec_frame_buffering, 1u);
    CHECK_EQ(i->width, 1920u);
}

TEST("h264: rewrite adds VUI when absent") {
    auto sps = make_sps(false, 0);
    auto out = rewrite_sps_low_latency(sps);
    REQUIRE(out.has_value());
    auto i = parse_sps(*out);
    REQUIRE(i.has_value());
    CHECK(i->vui_present);
    CHECK(i->bitstream_restriction);
    CHECK_EQ(i->max_dec_frame_buffering, 1u);
    CHECK_EQ(i->poc_type, 0u);
}

TEST("h264: split and group annexb") {
    auto sps = make_sps(true);
    std::vector<uint8_t> au = {0, 0, 0, 1};
    au.insert(au.end(), sps.begin(), sps.end());
    for (int b : {0, 0, 0, 1, 0x68, 0xce, 0x3c, 0x80}) au.push_back(uint8_t(b));           // PPS
    for (int b : {0, 0, 1, 0x65, 0x88, 0x84, 0x00, 0x10}) au.push_back(uint8_t(b));        // IDR slice 0
    for (int b : {0, 0, 1, 0x65, 0x00, 0x22, 0x33}) au.push_back(uint8_t(b));              // IDR slice 1
    auto nals = split_annexb(au);
    REQUIRE(nals.size() == 4);
    CHECK_EQ(nals[0].type, uint8_t(7));
    CHECK_EQ(nals[1].type, uint8_t(8));
    CHECK_EQ(nals[2].type, uint8_t(5));
    auto g = group_slices(au);
    REQUIRE(g.size() == 2);
    CHECK_EQ(g[0].offset, size_t(0));             // SPS+PPS ride with the first slice
    CHECK_EQ(g[0].size + g[1].size, au.size());
    CHECK(g[0].has_idr && g[1].has_idr);

    bool changed = false;
    auto patched = patch_annexb_sps(au, &changed);
    CHECK(changed);
    auto pn = split_annexb(patched);
    REQUIRE(pn.size() == 4);
    auto si = parse_sps(std::span<const uint8_t>(patched).subspan(pn[0].header, pn[0].size - (pn[0].header - pn[0].offset)));
    REQUIRE(si.has_value());
    CHECK(si->bitstream_restriction);
}

// ---------------------------------------------------------------- POC type 2

static std::vector<uint8_t> nal_of(uint8_t hdr, BitWriter& w) {
    auto rbsp = w.take();
    std::vector<uint8_t> n = {hdr};
    auto e = escape(rbsp);
    n.insert(n.end(), e.begin(), e.end());
    return n;
}

static std::vector<uint8_t> make_pps(bool cabac) {
    BitWriter w;
    w.ue(0);           // pps id
    w.ue(0);           // sps id
    w.u(1, cabac);     // entropy_coding_mode
    w.u(1, 0);         // bottom_field_pic_order_in_frame_present
    w.ue(0);           // slice groups - 1
    w.ue(0);           // num_ref_idx_l0_default - 1
    w.ue(0);
    w.u(1, 0);         // weighted_pred
    w.u(2, 0);
    w.se(0);
    w.se(0);
    w.se(0);
    w.u(1, 1);         // deblocking_filter_control_present
    w.u(1, 0);
    w.u(1, 0);         // redundant_pic_cnt_present
    w.trailing();
    return nal_of(0x68, w);
}

struct SliceSpec {
    bool idr;
    bool cabac;
    uint32_t frame_num;
    uint32_t poc_lsb;     // dropped by the rewrite
    uint32_t first_mb;
};

// Writes the slice header; if poc0 the pic_order_cnt_lsb (4+2 = 6 bits) is present. Followed by payload bits.
static void slice_header(BitWriter& w, const SliceSpec& s, bool poc0) {
    w.ue(s.first_mb);
    w.ue(s.idr ? 7 : 5);  // I / P (all slices same type)
    w.ue(0);              // pps id
    w.u(4, s.frame_num);  // log2_max_frame_num = 4
    if (s.idr) w.ue(0);   // idr_pic_id
    if (poc0) w.u(6, s.poc_lsb);
    if (!s.idr) {
        w.u(1, 0);  // num_ref_idx_active_override_flag
        w.u(1, 0);  // ref_pic_list_modification_flag_l0
    }
    if (s.idr) {
        w.u(1, 0);  // no_output_of_prior_pics
        w.u(1, 0);  // long_term_reference_flag
    } else {
        w.u(1, 0);  // adaptive_ref_pic_marking_mode_flag
    }
    if (s.cabac && !s.idr) w.ue(0);  // cabac_init_idc
    w.se(-3);                        // slice_qp_delta
    w.ue(0);                         // disable_deblocking_filter_idc = 0
    w.se(0);
    w.se(0);
}

static std::vector<uint8_t> make_slice(const SliceSpec& s, bool poc0) {
    BitWriter w;
    slice_header(w, s, poc0);
    if (s.cabac) {
        while (w.bits() % 8) w.u(1, 1);  // cabac_alignment_one_bit
        // "slice data" with zero runs that need emulation prevention
        for (int b : {0x00, 0x00, 0x01, 0xAB, 0x00, 0x00, 0x00, 0x02, 0x7F, 0x80}) w.u(8, uint32_t(b));
        w.trailing();
    } else {
        w.u(13, 0x1ABC);  // non-aligned "macroblock" bits
        w.u(16, 0);
        w.u(8, 3);
        w.u(5, 0x15);
        w.trailing();
    }
    return nal_of(s.idr ? 0x65 : 0x41, w);
}

static void append_nal(std::vector<uint8_t>& au, const std::vector<uint8_t>& n) {
    for (int b : {0, 0, 0, 1}) au.push_back(uint8_t(b));
    au.insert(au.end(), n.begin(), n.end());
}

static void check_poc2(bool cabac) {
    LowLatencyRewriter rw(true);
    SliceSpec idr0{true, cabac, 0, 0, 0}, idr1{true, cabac, 0, 0, 120}, p0{false, cabac, 1, 2, 0};
    std::vector<uint8_t> au;
    append_nal(au, make_sps(false, 0));
    append_nal(au, make_pps(cabac));
    append_nal(au, make_slice(idr0, true));
    append_nal(au, make_slice(idr1, true));
    auto out = rw.process(au);
    REQUIRE(out.has_value());
    CHECK(rw.poc2_active());
    auto n = split_annexb(*out);
    REQUIRE(n.size() == 4);
    auto body = [&](size_t i) {
        auto& x = n[i];
        return std::vector<uint8_t>(out->begin() + long(x.header), out->begin() + long(x.offset + x.size));
    };
    auto sps = parse_sps(body(0));
    REQUIRE(sps.has_value());
    CHECK_EQ(sps->poc_type, 2u);
    CHECK(sps->bitstream_restriction);
    CHECK_EQ(sps->width, 1920u);
    // expected = slices written directly without POC fields
    CHECK(body(2) == make_slice(idr0, false));
    CHECK(body(3) == make_slice(idr1, false));

    std::vector<uint8_t> au2;
    append_nal(au2, make_slice(p0, true));
    auto out2 = rw.process(au2);
    REQUIRE(out2.has_value());
    auto n2 = split_annexb(*out2);
    REQUIRE(n2.size() == 1);
    std::vector<uint8_t> b2(out2->begin() + long(n2[0].header), out2->end());
    CHECK(b2 == make_slice(p0, false));
}

TEST("h264: POC type 0 -> 2 rewrite, CAVLC") { check_poc2(false); }
TEST("h264: POC type 0 -> 2 rewrite, CABAC") { check_poc2(true); }

TEST("h264: POC rewrite off keeps slices, bails out on non-reference slice") {
    LowLatencyRewriter off(false);
    std::vector<uint8_t> au;
    append_nal(au, make_sps(false, 0));
    append_nal(au, make_pps(true));
    append_nal(au, make_slice({true, true, 0, 0, 0}, true));
    auto o = off.process(au);
    REQUIRE(o.has_value());
    auto n = split_annexb(*o);
    REQUIRE(n.size() == 3);
    CHECK_EQ(parse_sps(std::span<const uint8_t>(*o).subspan(n[0].header, n[0].size - 4))->poc_type, 0u);
    CHECK(std::vector<uint8_t>(o->begin() + long(n[2].header), o->end()) == make_slice({true, true, 0, 0, 0}, true));

    LowLatencyRewriter on(true);
    REQUIRE(on.process(au).has_value());
    auto nonref = make_slice({false, true, 1, 2, 0}, true);
    nonref[0] = 0x01;  // nal_ref_idc = 0
    std::vector<uint8_t> au2;
    append_nal(au2, nonref);
    CHECK(!on.process(au2).has_value());
    CHECK(!on.poc2_active());
}
