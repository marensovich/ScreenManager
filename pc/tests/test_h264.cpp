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
