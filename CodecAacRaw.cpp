#include "helper.h"
#include "CodecAudioImpl.h"

// AAC raw_data_block (ISO/IEC 14496-3 4.4.2.1, ISO/IEC 13818-7 8.2): the length of a frame without a header, as stored in
// MP4/MOV, see CodecAudio.h. The frame is parsed completely (section data, scale factors, pulse/TNS data, Huffman coded
// spectral data) because a raw frame has neither a sync word nor a length field. AAC LC only (also the core of HE-AAC: SBR
// and PS data are in FIL elements); Main/LTP prediction, gain control (SSR), CCE and PCE elements are not supported.
// The Huffman tables are the ones of ISO/IEC 14496-3 4.A.1 (scalefactor, spectrum codebooks 1-11), the scalefactor band
// tables 4.5.4 (swb_offset_long_window / swb_offset_short_window).

namespace codec {

// -------------------------------------------------------------------------------------------------------------------------
// tables

static constexpr DWORD s_aSfCodes[121] = {
	0x3ffe8, 0x3ffe6, 0x3ffe7, 0x3ffe5, 0x7fff5, 0x7fff1, 0x7ffed, 0x7fff6, 0x7ffee, 0x7ffef, 0x7fff0, 0x7fffc, 0x7fffd, 0x7ffff, 0x7fffe, 0x7fff7,
	0x7fff8, 0x7fffb, 0x7fff9, 0x3ffe4, 0x7fffa, 0x3ffe3, 0x1ffef, 0x1fff0, 0x0fff5, 0x1ffee, 0x0fff2, 0x0fff3, 0x0fff4, 0x0fff1, 0x07ff6, 0x07ff7,
	0x03ff9, 0x03ff5, 0x03ff7, 0x03ff3, 0x03ff6, 0x03ff2, 0x01ff7, 0x01ff5, 0x00ff9, 0x00ff7, 0x00ff6, 0x007f9, 0x00ff4, 0x007f8, 0x003f9, 0x003f7,
	0x003f5, 0x001f8, 0x001f7, 0x000fa, 0x000f8, 0x000f6, 0x00079, 0x0003a, 0x00038, 0x0001a, 0x0000b, 0x00004, 0x00000, 0x0000a, 0x0000c, 0x0001b,
	0x00039, 0x0003b, 0x00078, 0x0007a, 0x000f7, 0x000f9, 0x001f6, 0x001f9, 0x003f4, 0x003f6, 0x003f8, 0x007f5, 0x007f4, 0x007f6, 0x007f7, 0x00ff5,
	0x00ff8, 0x01ff4, 0x01ff6, 0x01ff8, 0x03ff8, 0x03ff4, 0x0fff0, 0x07ff4, 0x0fff6, 0x07ff5, 0x3ffe2, 0x7ffd9, 0x7ffda, 0x7ffdb, 0x7ffdc, 0x7ffdd,
	0x7ffde, 0x7ffd8, 0x7ffd2, 0x7ffd3, 0x7ffd4, 0x7ffd5, 0x7ffd6, 0x7fff2, 0x7ffdf, 0x7ffe7, 0x7ffe8, 0x7ffe9, 0x7ffea, 0x7ffeb, 0x7ffe6, 0x7ffe0,
	0x7ffe1, 0x7ffe2, 0x7ffe3, 0x7ffe4, 0x7ffe5, 0x7ffd7, 0x7ffec, 0x7fff4, 0x7fff3 };
static constexpr BYTE s_aSfBits[121] = {
	18, 18, 18, 18, 19, 19, 19, 19, 19, 19, 19, 19, 19, 19, 19, 19, 19, 19, 19, 18, 19, 18, 17, 17, 16, 17, 16, 16, 16, 16, 15, 15,
	14, 14, 14, 14, 14, 14, 13, 13, 12, 12, 12, 11, 12, 11, 10, 10, 10, 9, 9, 8, 8, 8, 7, 6, 6, 5, 4, 3, 1, 4, 4, 5,
	6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 10, 11, 11, 11, 11, 12, 12, 13, 13, 13, 14, 14, 16, 15, 16, 15, 18, 19, 19, 19, 19, 19,
	19, 19, 19, 19, 19, 19, 19, 19, 19, 19, 19, 19, 19, 19, 19, 19, 19, 19, 19, 19, 19, 19, 19, 19, 19 };

static constexpr WORD s_aCodes1[81] = {
	0x7f8, 0x1f1, 0x7fd, 0x3f5, 0x068, 0x3f0, 0x7f7, 0x1ec, 0x7f5, 0x3f1, 0x072, 0x3f4, 0x074, 0x011, 0x076, 0x1eb, 0x06c, 0x3f6, 0x7fc, 0x1e1, 0x7f1,
	0x1f0, 0x061, 0x1f6, 0x7f2, 0x1ea, 0x7fb, 0x1f2, 0x069, 0x1ed, 0x077, 0x017, 0x06f, 0x1e6, 0x064, 0x1e5, 0x067, 0x015, 0x062, 0x012, 0x000, 0x014,
	0x065, 0x016, 0x06d, 0x1e9, 0x063, 0x1e4, 0x06b, 0x013, 0x071, 0x1e3, 0x070, 0x1f3, 0x7fe, 0x1e7, 0x7f3, 0x1ef, 0x060, 0x1ee, 0x7f0, 0x1e2, 0x7fa,
	0x3f3, 0x06a, 0x1e8, 0x075, 0x010, 0x073, 0x1f4, 0x06e, 0x3f7, 0x7f6, 0x1e0, 0x7f9, 0x3f2, 0x066, 0x1f5, 0x7ff, 0x1f7, 0x7f4 };
static constexpr BYTE s_aBits1[81] = {
	11, 9, 11, 10, 7, 10, 11, 9, 11, 10, 7, 10, 7, 5, 7, 9, 7, 10, 11, 9, 11, 9, 7, 9, 11, 9, 11, 9, 7, 9, 7, 5, 7, 9, 7, 9, 7, 5, 7, 5, 1, 5,
	7, 5, 7, 9, 7, 9, 7, 5, 7, 9, 7, 9, 11, 9, 11, 9, 7, 9, 11, 9, 11, 10, 7, 9, 7, 5, 7, 9, 7, 10, 11, 9, 11, 10, 7, 9, 11, 9, 11 };

static constexpr WORD s_aCodes2[81] = {
	0x1f3, 0x06f, 0x1fd, 0x0eb, 0x023, 0x0ea, 0x1f7, 0x0e8, 0x1fa, 0x0f2, 0x02d, 0x070, 0x020, 0x006, 0x02b, 0x06e, 0x028, 0x0e9, 0x1f9, 0x066, 0x0f8,
	0x0e7, 0x01b, 0x0f1, 0x1f4, 0x06b, 0x1f5, 0x0ec, 0x02a, 0x06c, 0x02c, 0x00a, 0x027, 0x067, 0x01a, 0x0f5, 0x024, 0x008, 0x01f, 0x009, 0x000, 0x007,
	0x01d, 0x00b, 0x030, 0x0ef, 0x01c, 0x064, 0x01e, 0x00c, 0x029, 0x0f3, 0x02f, 0x0f0, 0x1fc, 0x071, 0x1f2, 0x0f4, 0x021, 0x0e6, 0x0f7, 0x068, 0x1f8,
	0x0ee, 0x022, 0x065, 0x031, 0x002, 0x026, 0x0ed, 0x025, 0x06a, 0x1fb, 0x072, 0x1fe, 0x069, 0x02e, 0x0f6, 0x1ff, 0x06d, 0x1f6 };
static constexpr BYTE s_aBits2[81] = {
	9, 7, 9, 8, 6, 8, 9, 8, 9, 8, 6, 7, 6, 5, 6, 7, 6, 8, 9, 7, 8, 8, 6, 8, 9, 7, 9, 8, 6, 7, 6, 5, 6, 7, 6, 8, 6, 5, 6, 5, 3, 5,
	6, 5, 6, 8, 6, 7, 6, 5, 6, 8, 6, 8, 9, 7, 9, 8, 6, 8, 8, 7, 9, 8, 6, 7, 6, 4, 6, 8, 6, 7, 9, 7, 9, 7, 6, 8, 9, 7, 9 };

static constexpr WORD s_aCodes3[81] = {
	0x0000, 0x0009, 0x00ef, 0x000b, 0x0019, 0x00f0, 0x01eb, 0x01e6, 0x03f2, 0x000a, 0x0035, 0x01ef, 0x0034, 0x0037, 0x01e9, 0x01ed, 0x01e7, 0x03f3,
	0x01ee, 0x03ed, 0x1ffa, 0x01ec, 0x01f2, 0x07f9, 0x07f8, 0x03f8, 0x0ff8, 0x0008, 0x0038, 0x03f6, 0x0036, 0x0075, 0x03f1, 0x03eb, 0x03ec, 0x0ff4,
	0x0018, 0x0076, 0x07f4, 0x0039, 0x0074, 0x03ef, 0x01f3, 0x01f4, 0x07f6, 0x01e8, 0x03ea, 0x1ffc, 0x00f2, 0x01f1, 0x0ffb, 0x03f5, 0x07f3, 0x0ffc,
	0x00ee, 0x03f7, 0x7ffe, 0x01f0, 0x07f5, 0x7ffd, 0x1ffb, 0x3ffa, 0xffff, 0x00f1, 0x03f0, 0x3ffc, 0x01ea, 0x03ee, 0x3ffb, 0x0ff6, 0x0ffa, 0x7ffc,
	0x07f2, 0x0ff5, 0xfffe, 0x03f4, 0x07f7, 0x7ffb, 0x0ff7, 0x0ff9, 0x7ffa };
static constexpr BYTE s_aBits3[81] = {
	1, 4, 8, 4, 5, 8, 9, 9, 10, 4, 6, 9, 6, 6, 9, 9, 9, 10, 9, 10, 13, 9, 9, 11, 11, 10, 12, 4, 6, 10, 6, 7, 10, 10, 10, 12, 5, 7, 11, 6, 7, 10,
	9, 9, 11, 9, 10, 13, 8, 9, 12, 10, 11, 12, 8, 10, 15, 9, 11, 15, 13, 14, 16, 8, 10, 14, 9, 10, 14, 12, 12, 15, 11, 12, 16, 10, 11, 15, 12, 12, 15 };

static constexpr WORD s_aCodes4[81] = {
	0x007, 0x016, 0x0f6, 0x018, 0x008, 0x0ef, 0x1ef, 0x0f3, 0x7f8, 0x019, 0x017, 0x0ed, 0x015, 0x001, 0x0e2, 0x0f0, 0x070, 0x3f0, 0x1ee, 0x0f1, 0x7fa,
	0x0ee, 0x0e4, 0x3f2, 0x7f6, 0x3ef, 0x7fd, 0x005, 0x014, 0x0f2, 0x009, 0x004, 0x0e5, 0x0f4, 0x0e8, 0x3f4, 0x006, 0x002, 0x0e7, 0x003, 0x000, 0x06b,
	0x0e3, 0x069, 0x1f3, 0x0eb, 0x0e6, 0x3f6, 0x06e, 0x06a, 0x1f4, 0x3ec, 0x1f0, 0x3f9, 0x0f5, 0x0ec, 0x7fb, 0x0ea, 0x06f, 0x3f7, 0x7f9, 0x3f3, 0xfff,
	0x0e9, 0x06d, 0x3f8, 0x06c, 0x068, 0x1f5, 0x3ee, 0x1f2, 0x7f4, 0x7f7, 0x3f1, 0xffe, 0x3ed, 0x1f1, 0x7f5, 0x7fe, 0x3f5, 0x7fc };
static constexpr BYTE s_aBits4[81] = {
	4, 5, 8, 5, 4, 8, 9, 8, 11, 5, 5, 8, 5, 4, 8, 8, 7, 10, 9, 8, 11, 8, 8, 10, 11, 10, 11, 4, 5, 8, 4, 4, 8, 8, 8, 10, 4, 4, 8, 4, 4, 7,
	8, 7, 9, 8, 8, 10, 7, 7, 9, 10, 9, 10, 8, 8, 11, 8, 7, 10, 11, 10, 12, 8, 7, 10, 7, 7, 9, 10, 9, 11, 11, 10, 12, 10, 9, 11, 11, 10, 11 };

static constexpr WORD s_aCodes5[81] = {
	0x1fff, 0x0ff7, 0x07f4, 0x07e8, 0x03f1, 0x07ee, 0x07f9, 0x0ff8, 0x1ffd, 0x0ffd, 0x07f1, 0x03e8, 0x01e8, 0x00f0, 0x01ec, 0x03ee, 0x07f2, 0x0ffa,
	0x0ff4, 0x03ef, 0x01f2, 0x00e8, 0x0070, 0x00ec, 0x01f0, 0x03ea, 0x07f3, 0x07eb, 0x01eb, 0x00ea, 0x001a, 0x0008, 0x0019, 0x00ee, 0x01ef, 0x07ed,
	0x03f0, 0x00f2, 0x0073, 0x000b, 0x0000, 0x000a, 0x0071, 0x00f3, 0x07e9, 0x07ef, 0x01ee, 0x00ef, 0x0018, 0x0009, 0x001b, 0x00eb, 0x01e9, 0x07ec,
	0x07f6, 0x03eb, 0x01f3, 0x00ed, 0x0072, 0x00e9, 0x01f1, 0x03ed, 0x07f7, 0x0ff6, 0x07f0, 0x03e9, 0x01ed, 0x00f1, 0x01ea, 0x03ec, 0x07f8, 0x0ff9,
	0x1ffc, 0x0ffc, 0x0ff5, 0x07ea, 0x03f3, 0x03f2, 0x07f5, 0x0ffb, 0x1ffe };
static constexpr BYTE s_aBits5[81] = {
	13, 12, 11, 11, 10, 11, 11, 12, 13, 12, 11, 10, 9, 8, 9, 10, 11, 12, 12, 10, 9, 8, 7, 8, 9, 10, 11, 11, 9, 8, 5, 4, 5, 8, 9, 11,
	10, 8, 7, 4, 1, 4, 7, 8, 11, 11, 9, 8, 5, 4, 5, 8, 9, 11, 11, 10, 9, 8, 7, 8, 9, 10, 11, 12, 11, 10, 9, 8, 9, 10, 11, 12, 13, 12, 12, 11, 10, 10, 11, 12, 13 };

static constexpr WORD s_aCodes6[81] = {
	0x7fe, 0x3fd, 0x1f1, 0x1eb, 0x1f4, 0x1ea, 0x1f0, 0x3fc, 0x7fd, 0x3f6, 0x1e5, 0x0ea, 0x06c, 0x071, 0x068, 0x0f0, 0x1e6, 0x3f7, 0x1f3, 0x0ef, 0x032,
	0x027, 0x028, 0x026, 0x031, 0x0eb, 0x1f7, 0x1e8, 0x06f, 0x02e, 0x008, 0x004, 0x006, 0x029, 0x06b, 0x1ee, 0x1ef, 0x072, 0x02d, 0x002, 0x000, 0x003,
	0x02f, 0x073, 0x1fa, 0x1e7, 0x06e, 0x02b, 0x007, 0x001, 0x005, 0x02c, 0x06d, 0x1ec, 0x1f9, 0x0ee, 0x030, 0x024, 0x02a, 0x025, 0x033, 0x0ec, 0x1f2,
	0x3f8, 0x1e4, 0x0ed, 0x06a, 0x070, 0x069, 0x074, 0x0f1, 0x3fa, 0x7ff, 0x3f9, 0x1f6, 0x1ed, 0x1f8, 0x1e9, 0x1f5, 0x3fb, 0x7fc };
static constexpr BYTE s_aBits6[81] = {
	11, 10, 9, 9, 9, 9, 9, 10, 11, 10, 9, 8, 7, 7, 7, 8, 9, 10, 9, 8, 6, 6, 6, 6, 6, 8, 9, 9, 7, 6, 4, 4, 4, 6, 7, 9, 9, 7, 6, 4, 4, 4,
	6, 7, 9, 9, 7, 6, 4, 4, 4, 6, 7, 9, 9, 8, 6, 6, 6, 6, 6, 8, 9, 10, 9, 8, 7, 7, 7, 7, 8, 10, 11, 10, 9, 9, 9, 9, 9, 10, 11 };

static constexpr WORD s_aCodes7[64] = {
	0x000, 0x005, 0x037, 0x074, 0x0f2, 0x1eb, 0x3ed, 0x7f7, 0x004, 0x00c, 0x035, 0x071, 0x0ec, 0x0ee, 0x1ee, 0x1f5, 0x036, 0x034, 0x072, 0x0ea, 0x0f1,
	0x1e9, 0x1f3, 0x3f5, 0x073, 0x070, 0x0eb, 0x0f0, 0x1f1, 0x1f0, 0x3ec, 0x3fa, 0x0f3, 0x0ed, 0x1e8, 0x1ef, 0x3ef, 0x3f1, 0x3f9, 0x7fb, 0x1ed, 0x0ef,
	0x1ea, 0x1f2, 0x3f3, 0x3f8, 0x7f9, 0x7fc, 0x3ee, 0x1ec, 0x1f4, 0x3f4, 0x3f7, 0x7f8, 0xffd, 0xffe, 0x7f6, 0x3f0, 0x3f2, 0x3f6, 0x7fa, 0x7fd, 0xffc,
	0xfff };
static constexpr BYTE s_aBits7[64] = {
	1, 3, 6, 7, 8, 9, 10, 11, 3, 4, 6, 7, 8, 8, 9, 9, 6, 6, 7, 8, 8, 9, 9, 10, 7, 7, 8, 8, 9, 9, 10, 10,
	8, 8, 9, 9, 10, 10, 10, 11, 9, 8, 9, 9, 10, 10, 11, 11, 10, 9, 9, 10, 10, 11, 12, 12, 11, 10, 10, 10, 11, 11, 12, 12 };

static constexpr WORD s_aCodes8[64] = {
	0x00e, 0x005, 0x010, 0x030, 0x06f, 0x0f1, 0x1fa, 0x3fe, 0x003, 0x000, 0x004, 0x012, 0x02c, 0x06a, 0x075, 0x0f8, 0x00f, 0x002, 0x006, 0x014, 0x02e,
	0x069, 0x072, 0x0f5, 0x02f, 0x011, 0x013, 0x02a, 0x032, 0x06c, 0x0ec, 0x0fa, 0x071, 0x02b, 0x02d, 0x031, 0x06d, 0x070, 0x0f2, 0x1f9, 0x0ef, 0x068,
	0x033, 0x06b, 0x06e, 0x0ee, 0x0f9, 0x3fc, 0x1f8, 0x074, 0x073, 0x0ed, 0x0f0, 0x0f6, 0x1f6, 0x1fd, 0x3fd, 0x0f3, 0x0f4, 0x0f7, 0x1f7, 0x1fb, 0x1fc,
	0x3ff };
static constexpr BYTE s_aBits8[64] = {
	5, 4, 5, 6, 7, 8, 9, 10, 4, 3, 4, 5, 6, 7, 7, 8, 5, 4, 4, 5, 6, 7, 7, 8, 6, 5, 5, 6, 6, 7, 8, 8,
	7, 6, 6, 6, 7, 7, 8, 9, 8, 7, 6, 7, 7, 8, 8, 10, 9, 7, 7, 8, 8, 8, 9, 9, 10, 8, 8, 8, 9, 9, 9, 10 };

static constexpr WORD s_aCodes9[169] = {
	0x0000, 0x0005, 0x0037, 0x00e7, 0x01de, 0x03ce, 0x03d9, 0x07c8, 0x07cd, 0x0fc8, 0x0fdd, 0x1fe4, 0x1fec, 0x0004, 0x000c, 0x0035, 0x0072, 0x00ea,
	0x00ed, 0x01e2, 0x03d1, 0x03d3, 0x03e0, 0x07d8, 0x0fcf, 0x0fd5, 0x0036, 0x0034, 0x0071, 0x00e8, 0x00ec, 0x01e1, 0x03cf, 0x03dd, 0x03db, 0x07d0,
	0x0fc7, 0x0fd4, 0x0fe4, 0x00e6, 0x0070, 0x00e9, 0x01dd, 0x01e3, 0x03d2, 0x03dc, 0x07cc, 0x07ca, 0x07de, 0x0fd8, 0x0fea, 0x1fdb, 0x01df, 0x00eb,
	0x01dc, 0x01e6, 0x03d5, 0x03de, 0x07cb, 0x07dd, 0x07dc, 0x0fcd, 0x0fe2, 0x0fe7, 0x1fe1, 0x03d0, 0x01e0, 0x01e4, 0x03d6, 0x07c5, 0x07d1, 0x07db,
	0x0fd2, 0x07e0, 0x0fd9, 0x0feb, 0x1fe3, 0x1fe9, 0x07c4, 0x01e5, 0x03d7, 0x07c6, 0x07cf, 0x07da, 0x0fcb, 0x0fda, 0x0fe3, 0x0fe9, 0x1fe6, 0x1ff3,
	0x1ff7, 0x07d3, 0x03d8, 0x03e1, 0x07d4, 0x07d9, 0x0fd3, 0x0fde, 0x1fdd, 0x1fd9, 0x1fe2, 0x1fea, 0x1ff1, 0x1ff6, 0x07d2, 0x03d4, 0x03da, 0x07c7,
	0x07d7, 0x07e2, 0x0fce, 0x0fdb, 0x1fd8, 0x1fee, 0x3ff0, 0x1ff4, 0x3ff2, 0x07e1, 0x03df, 0x07c9, 0x07d6, 0x0fca, 0x0fd0, 0x0fe5, 0x0fe6, 0x1feb,
	0x1fef, 0x3ff3, 0x3ff4, 0x3ff5, 0x0fe0, 0x07ce, 0x07d5, 0x0fc6, 0x0fd1, 0x0fe1, 0x1fe0, 0x1fe8, 0x1ff0, 0x3ff1, 0x3ff8, 0x3ff6, 0x7ffc, 0x0fe8,
	0x07df, 0x0fc9, 0x0fd7, 0x0fdc, 0x1fdc, 0x1fdf, 0x1fed, 0x1ff5, 0x3ff9, 0x3ffb, 0x7ffd, 0x7ffe, 0x1fe7, 0x0fcc, 0x0fd6, 0x0fdf, 0x1fde, 0x1fda,
	0x1fe5, 0x1ff2, 0x3ffa, 0x3ff7, 0x3ffc, 0x3ffd, 0x7fff };
static constexpr BYTE s_aBits9[169] = {
	1, 3, 6, 8, 9, 10, 10, 11, 11, 12, 12, 13, 13, 3, 4, 6, 7, 8, 8, 9, 10, 10, 10, 11, 12, 12, 6, 6, 7, 8, 8, 9, 10, 10, 10, 11, 12, 12, 12,
	8, 7, 8, 9, 9, 10, 10, 11, 11, 11, 12, 12, 13, 9, 8, 9, 9, 10, 10, 11, 11, 11, 12, 12, 12, 13, 10, 9, 9, 10, 11, 11, 11, 12, 11, 12, 12, 13,
	13, 11, 9, 10, 11, 11, 11, 12, 12, 12, 12, 13, 13, 13, 11, 10, 10, 11, 11, 12, 12, 13, 13, 13, 13, 13, 13, 11, 10, 10, 11, 11, 11, 12, 12, 13,
	13, 14, 13, 14, 11, 10, 11, 11, 12, 12, 12, 12, 13, 13, 14, 14, 14, 12, 11, 11, 12, 12, 12, 13, 13, 13, 14, 14, 14, 15, 12, 11, 12, 12, 12, 13,
	13, 13, 13, 14, 14, 15, 15, 13, 12, 12, 12, 13, 13, 13, 13, 14, 14, 14, 14, 15 };

static constexpr WORD s_aCodes10[169] = {
	0x022, 0x008, 0x01d, 0x026, 0x05f, 0x0d3, 0x1cf, 0x3d0, 0x3d7, 0x3ed, 0x7f0, 0x7f6, 0xffd, 0x007, 0x000, 0x001, 0x009, 0x020, 0x054, 0x060, 0x0d5,
	0x0dc, 0x1d4, 0x3cd, 0x3de, 0x7e7, 0x01c, 0x002, 0x006, 0x00c, 0x01e, 0x028, 0x05b, 0x0cd, 0x0d9, 0x1ce, 0x1dc, 0x3d9, 0x3f1, 0x025, 0x00b, 0x00a,
	0x00d, 0x024, 0x057, 0x061, 0x0cc, 0x0dd, 0x1cc, 0x1de, 0x3d3, 0x3e7, 0x05d, 0x021, 0x01f, 0x023, 0x027, 0x059, 0x064, 0x0d8, 0x0df, 0x1d2, 0x1e2,
	0x3dd, 0x3ee, 0x0d1, 0x055, 0x029, 0x056, 0x058, 0x062, 0x0ce, 0x0e0, 0x0e2, 0x1da, 0x3d4, 0x3e3, 0x7eb, 0x1c9, 0x05e, 0x05a, 0x05c, 0x063, 0x0ca,
	0x0da, 0x1c7, 0x1ca, 0x1e0, 0x3db, 0x3e8, 0x7ec, 0x1e3, 0x0d2, 0x0cb, 0x0d0, 0x0d7, 0x0db, 0x1c6, 0x1d5, 0x1d8, 0x3ca, 0x3da, 0x7ea, 0x7f1, 0x1e1,
	0x0d4, 0x0cf, 0x0d6, 0x0de, 0x0e1, 0x1d0, 0x1d6, 0x3d1, 0x3d5, 0x3f2, 0x7ee, 0x7fb, 0x3e9, 0x1cd, 0x1c8, 0x1cb, 0x1d1, 0x1d7, 0x1df, 0x3cf, 0x3e0,
	0x3ef, 0x7e6, 0x7f8, 0xffa, 0x3eb, 0x1dd, 0x1d3, 0x1d9, 0x1db, 0x3d2, 0x3cc, 0x3dc, 0x3ea, 0x7ed, 0x7f3, 0x7f9, 0xff9, 0x7f2, 0x3ce, 0x1e4, 0x3cb,
	0x3d8, 0x3d6, 0x3e2, 0x3e5, 0x7e8, 0x7f4, 0x7f5, 0x7f7, 0xffb, 0x7fa, 0x3ec, 0x3df, 0x3e1, 0x3e4, 0x3e6, 0x3f0, 0x7e9, 0x7ef, 0xff8, 0xffe, 0xffc,
	0xfff };
static constexpr BYTE s_aBits10[169] = {
	6, 5, 6, 6, 7, 8, 9, 10, 10, 10, 11, 11, 12, 5, 4, 4, 5, 6, 7, 7, 8, 8, 9, 10, 10, 11, 6, 4, 5, 5, 6, 6, 7, 8, 8, 9, 9, 10, 10,
	6, 5, 5, 5, 6, 7, 7, 8, 8, 9, 9, 10, 10, 7, 6, 6, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 8, 7, 6, 7, 7, 7, 8, 8, 8, 9, 10, 10,
	11, 9, 7, 7, 7, 7, 8, 8, 9, 9, 9, 10, 10, 11, 9, 8, 8, 8, 8, 8, 9, 9, 9, 10, 10, 11, 11, 9, 8, 8, 8, 8, 8, 9, 9, 10,
	10, 10, 11, 11, 10, 9, 9, 9, 9, 9, 9, 10, 10, 10, 11, 11, 12, 10, 9, 9, 9, 9, 10, 10, 10, 10, 11, 11, 11, 12, 11, 10, 9, 10, 10, 10,
	10, 10, 11, 11, 11, 11, 12, 11, 10, 10, 10, 10, 10, 10, 11, 11, 12, 12, 12, 12 };

static constexpr WORD s_aCodes11[289] = {
	0x000, 0x006, 0x019, 0x03d, 0x09c, 0x0c6, 0x1a7, 0x390, 0x3c2, 0x3df, 0x7e6, 0x7f3, 0xffb, 0x7ec, 0xffa, 0xffe, 0x38e, 0x005, 0x001, 0x008, 0x014,
	0x037, 0x042, 0x092, 0x0af, 0x191, 0x1a5, 0x1b5, 0x39e, 0x3c0, 0x3a2, 0x3cd, 0x7d6, 0x0ae, 0x017, 0x007, 0x009, 0x018, 0x039, 0x040, 0x08e, 0x0a3,
	0x0b8, 0x199, 0x1ac, 0x1c1, 0x3b1, 0x396, 0x3be, 0x3ca, 0x09d, 0x03c, 0x015, 0x016, 0x01a, 0x03b, 0x044, 0x091, 0x0a5, 0x0be, 0x196, 0x1ae, 0x1b9,
	0x3a1, 0x391, 0x3a5, 0x3d5, 0x094, 0x09a, 0x036, 0x038, 0x03a, 0x041, 0x08c, 0x09b, 0x0b0, 0x0c3, 0x19e, 0x1ab, 0x1bc, 0x39f, 0x38f, 0x3a9, 0x3cf,
	0x093, 0x0bf, 0x03e, 0x03f, 0x043, 0x045, 0x09e, 0x0a7, 0x0b9, 0x194, 0x1a2, 0x1ba, 0x1c3, 0x3a6, 0x3a7, 0x3bb, 0x3d4, 0x09f, 0x1a0, 0x08f, 0x08d,
	0x090, 0x098, 0x0a6, 0x0b6, 0x0c4, 0x19f, 0x1af, 0x1bf, 0x399, 0x3bf, 0x3b4, 0x3c9, 0x3e7, 0x0a8, 0x1b6, 0x0ab, 0x0a4, 0x0aa, 0x0b2, 0x0c2, 0x0c5,
	0x198, 0x1a4, 0x1b8, 0x38c, 0x3a4, 0x3c4, 0x3c6, 0x3dd, 0x3e8, 0x0ad, 0x3af, 0x192, 0x0bd, 0x0bc, 0x18e, 0x197, 0x19a, 0x1a3, 0x1b1, 0x38d, 0x398,
	0x3b7, 0x3d3, 0x3d1, 0x3db, 0x7dd, 0x0b4, 0x3de, 0x1a9, 0x19b, 0x19c, 0x1a1, 0x1aa, 0x1ad, 0x1b3, 0x38b, 0x3b2, 0x3b8, 0x3ce, 0x3e1, 0x3e0, 0x7d2,
	0x7e5, 0x0b7, 0x7e3, 0x1bb, 0x1a8, 0x1a6, 0x1b0, 0x1b2, 0x1b7, 0x39b, 0x39a, 0x3ba, 0x3b5, 0x3d6, 0x7d7, 0x3e4, 0x7d8, 0x7ea, 0x0ba, 0x7e8, 0x3a0,
	0x1bd, 0x1b4, 0x38a, 0x1c4, 0x392, 0x3aa, 0x3b0, 0x3bc, 0x3d7, 0x7d4, 0x7dc, 0x7db, 0x7d5, 0x7f0, 0x0c1, 0x7fb, 0x3c8, 0x3a3, 0x395, 0x39d, 0x3ac,
	0x3ae, 0x3c5, 0x3d8, 0x3e2, 0x3e6, 0x7e4, 0x7e7, 0x7e0, 0x7e9, 0x7f7, 0x190, 0x7f2, 0x393, 0x1be, 0x1c0, 0x394, 0x397, 0x3ad, 0x3c3, 0x3c1, 0x3d2,
	0x7da, 0x7d9, 0x7df, 0x7eb, 0x7f4, 0x7fa, 0x195, 0x7f8, 0x3bd, 0x39c, 0x3ab, 0x3a8, 0x3b3, 0x3b9, 0x3d0, 0x3e3, 0x3e5, 0x7e2, 0x7de, 0x7ed, 0x7f1,
	0x7f9, 0x7fc, 0x193, 0xffd, 0x3dc, 0x3b6, 0x3c7, 0x3cc, 0x3cb, 0x3d9, 0x3da, 0x7d3, 0x7e1, 0x7ee, 0x7ef, 0x7f5, 0x7f6, 0xffc, 0xfff, 0x19d, 0x1c2,
	0x0b5, 0x0a1, 0x096, 0x097, 0x095, 0x099, 0x0a0, 0x0a2, 0x0ac, 0x0a9, 0x0b1, 0x0b3, 0x0bb, 0x0c0, 0x18f, 0x004 };
static constexpr BYTE s_aBits11[289] = {
	4, 5, 6, 7, 8, 8, 9, 10, 10, 10, 11, 11, 12, 11, 12, 12, 10, 5, 4, 5, 6, 7, 7, 8, 8, 9, 9, 9, 10, 10, 10, 10, 11, 8, 6, 5, 5, 6, 7, 7, 8,
	8, 8, 9, 9, 9, 10, 10, 10, 10, 8, 7, 6, 6, 6, 7, 7, 8, 8, 8, 9, 9, 9, 10, 10, 10, 10, 8, 8, 7, 7, 7, 7, 8, 8, 8, 8, 9, 9, 9, 10, 10,
	10, 10, 8, 8, 7, 7, 7, 7, 8, 8, 8, 9, 9, 9, 9, 10, 10, 10, 10, 8, 9, 8, 8, 8, 8, 8, 8, 8, 9, 9, 9, 10, 10, 10, 10, 10, 8, 9, 8, 8, 8,
	8, 8, 8, 9, 9, 9, 10, 10, 10, 10, 10, 10, 8, 10, 9, 8, 8, 9, 9, 9, 9, 9, 10, 10, 10, 10, 10, 10, 11, 8, 10, 9, 9, 9, 9, 9, 9, 9, 10, 10, 10,
	10, 10, 10, 11, 11, 8, 11, 9, 9, 9, 9, 9, 9, 10, 10, 10, 10, 10, 11, 10, 11, 11, 8, 11, 10, 9, 9, 10, 9, 10, 10, 10, 10, 10, 11, 11, 11, 11, 11, 8, 11,
	10, 10, 10, 10, 10, 10, 10, 10, 10, 10, 11, 11, 11, 11, 11, 9, 11, 10, 9, 9, 10, 10, 10, 10, 10, 10, 11, 11, 11, 11, 11, 11, 9, 11, 10, 10, 10, 10, 10, 10, 10,
	10, 10, 11, 11, 11, 11, 11, 11, 9, 12, 10, 10, 10, 10, 10, 10, 10, 11, 11, 11, 11, 11, 11, 12, 12, 9, 9, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8,
	9, 5 };

static constexpr WORD s_aSwbLong96[] = { 0, 4, 8, 12, 16, 20, 24, 28, 32, 36, 40, 44, 48, 52, 56, 64, 72, 80, 88, 96, 108, 120, 132, 144, 156, 172, 188, 212,
	240, 276, 320, 384, 448, 512, 576, 640, 704, 768, 832, 896, 960, 1024 };
static constexpr WORD s_aSwbLong64[] = { 0, 4, 8, 12, 16, 20, 24, 28, 32, 36, 40, 44, 48, 52, 56, 64, 72, 80, 88, 100, 112, 124, 140, 156, 172, 192, 216, 240,
	268, 304, 344, 384, 424, 464, 504, 544, 584, 624, 664, 704, 744, 784, 824, 864, 904, 944, 984, 1024 };
static constexpr WORD s_aSwbLong48[] = { 0, 4, 8, 12, 16, 20, 24, 28, 32, 36, 40, 48, 56, 64, 72, 80, 88, 96, 108, 120, 132, 144, 160, 176, 196, 216, 240, 264,
	292, 320, 352, 384, 416, 448, 480, 512, 544, 576, 608, 640, 672, 704, 736, 768, 800, 832, 864, 896, 928, 1024 };
static constexpr WORD s_aSwbLong32[] = { 0, 4, 8, 12, 16, 20, 24, 28, 32, 36, 40, 48, 56, 64, 72, 80, 88, 96, 108, 120, 132, 144, 160, 176, 196, 216, 240, 264,
	292, 320, 352, 384, 416, 448, 480, 512, 544, 576, 608, 640, 672, 704, 736, 768, 800, 832, 864, 896, 928, 960, 992, 1024 };
static constexpr WORD s_aSwbLong24[] = { 0, 4, 8, 12, 16, 20, 24, 28, 32, 36, 40, 44, 52, 60, 68, 76, 84, 92, 100, 108, 116, 124, 136, 148, 160, 172, 188, 204,
	220, 240, 260, 284, 308, 336, 364, 396, 432, 468, 508, 552, 600, 652, 704, 768, 832, 896, 960, 1024 };
static constexpr WORD s_aSwbLong16[] = { 0, 8, 16, 24, 32, 40, 48, 56, 64, 72, 80, 88, 100, 112, 124, 136, 148, 160, 172, 184, 196, 212, 228, 244, 260, 280,
	300, 320, 344, 368, 396, 424, 456, 492, 532, 572, 616, 664, 716, 772, 832, 896, 960, 1024 };
static constexpr WORD s_aSwbLong8[] = { 0, 12, 24, 36, 48, 60, 72, 84, 96, 108, 120, 132, 144, 156, 172, 188, 204, 220, 236, 252, 268, 288, 308, 328, 348,
	372, 396, 420, 448, 476, 508, 544, 580, 620, 664, 712, 764, 820, 880, 944, 1024 };
static constexpr WORD s_aSwbShort96[] = { 0, 4, 8, 12, 16, 20, 24, 32, 40, 48, 64, 92, 128 };        // also 64 kHz
static constexpr WORD s_aSwbShort48[] = { 0, 4, 8, 12, 16, 20, 28, 36, 44, 56, 68, 80, 96, 112, 128 }; // also 44.1, 32 kHz
static constexpr WORD s_aSwbShort24[] = { 0, 4, 8, 12, 16, 20, 24, 28, 36, 44, 52, 64, 76, 92, 108, 128 };
static constexpr WORD s_aSwbShort16[] = { 0, 4, 8, 12, 16, 20, 24, 28, 32, 40, 48, 60, 72, 88, 108, 128 };
static constexpr WORD s_aSwbShort8[] = { 0, 4, 8, 12, 16, 20, 24, 28, 36, 44, 52, 60, 72, 88, 108, 128 };

struct SwbTable { const WORD* pLong; unsigned nLong; const WORD* pShort; unsigned nShort; };

static SwbTable Swb( unsigned nSfIndex )
{
#define T( a ) a, (unsigned)std::size( a ) - 1
	switch ( nSfIndex ) {
	case 0: case 1: return { T( s_aSwbLong96 ), T( s_aSwbShort96 ) };
	case 2: return { T( s_aSwbLong64 ), T( s_aSwbShort96 ) };
	case 3: case 4: return { T( s_aSwbLong48 ), T( s_aSwbShort48 ) };
	case 5: return { T( s_aSwbLong32 ), T( s_aSwbShort48 ) };
	case 6: case 7: return { T( s_aSwbLong24 ), T( s_aSwbShort24 ) };
	case 8: case 9: case 10: return { T( s_aSwbLong16 ), T( s_aSwbShort16 ) };
	default: return { T( s_aSwbLong8 ), T( s_aSwbShort8 ) };
	}
#undef T
}

unsigned AacSwbGroup( unsigned nSfIndex )
{
	static constexpr BYTE s_an[16] = { 0, 0, 2, 3, 3, 5, 6, 6, 8, 8, 8, 11, 11, 11, 11, 11 };
	return s_an[nSfIndex & 15];
}

unsigned AacSfIndexForRate( DWORD nRate )
{
	// ISO/IEC 14496-3 Table 4.82: sampling frequency ranges for rates that are not in the table
	static constexpr DWORD s_an[11] = { 92017, 75132, 55426, 46009, 37566, 27713, 23004, 18783, 13856, 11502, 9391 };
	for ( unsigned i = 0; i < std::size( s_an ); ++i )
		if ( nRate >= s_an[i] )
			return i;
	return 11;
}

// -------------------------------------------------------------------------------------------------------------------------
// bit reader and Huffman decoder

struct AacBits {
	const BYTE* p;
	size_t nBits;
	size_t i = 0;
	bool bBad = false;
	unsigned Bit() {
		if ( i >= nBits ) {
			bBad = true;
			return 0;
		}
		const unsigned b = (p[i >> 3] >> (7 - (i & 7))) & 1;
		++i;
		return b;
	}
	unsigned Get( unsigned n ) {
		unsigned v = 0;
		for ( unsigned k = 0; k < n; ++k )
			v = (v << 1) | Bit();
		return v;
	}
	void Skip( size_t n ) {
		if ( i + n > nBits ) {
			bBad = true;
			i = nBits;
		} else
			i += n;
	}
	void Align() { Skip( (8 - (i & 7)) & 7 ); }
};

class CAacHuffman {
public:
	CAacHuffman() : m_bOk( false ) {}
	template<class T> CAacHuffman( const T* pCodes, const BYTE* pBits, size_t n ) : m_v( 2, 0 )
	{
		QWORD nKraft = 0;                                  // a complete prefix code: sum of 2^(32 - len) == 2^32
		for ( size_t s = 0; s < n; ++s ) {
			const unsigned nLen = pBits[s];
			if ( nLen == 0 || nLen > 31 ) {
				m_bOk = false;
				continue;
			}
			nKraft += 1ull << (32 - nLen);
			size_t nNode = 0;
			for ( unsigned k = 0; k < nLen; ++k ) {
				const size_t nSlot = nNode * 2 + ((pCodes[s] >> (nLen - 1 - k)) & 1);
				if ( k + 1 == nLen ) {
					if ( m_v[nSlot] != 0 )
						m_bOk = false;                     // not prefix free
					m_v[nSlot] = -(int)s - 1;
				} else {
					if ( m_v[nSlot] < 0 ) {
						m_bOk = false;
						break;
					}
					if ( m_v[nSlot] == 0 ) {
						m_v[nSlot] = (int)(m_v.size() / 2);
						m_v.push_back( 0 );
						m_v.push_back( 0 );
					}
					nNode = (size_t)m_v[nSlot];
				}
			}
		}
		m_bOk = m_bOk && nKraft == 1ull << 32;
	}
	int Decode( AacBits& b ) const // symbol, -1: invalid
	{
		size_t nNode = 0;
		for ( ;; ) {
			const int x = m_v[nNode * 2 + b.Bit()];
			if ( b.bBad || x == 0 )
				return -1;
			if ( x < 0 )
				return -x - 1;
			nNode = (size_t)x;
		}
	}
	bool Ok() const { return m_bOk; }
private:
	std::vector<int> m_v;                                  // two children per node: > 0 node, < 0 -(symbol + 1), 0 none
	bool m_bOk = true;
};

struct AacBook { CAacHuffman h; unsigned nTuple, nMod, nOff; bool bSigned, bEsc; };

struct AacTables {
	CAacHuffman sf{ s_aSfCodes, s_aSfBits, std::size( s_aSfCodes ) };
	AacBook a[12] = {
		{ { s_aCodes1, s_aBits1, 0 }, 4, 3, 1, true, false }, // [0] unused
		{ { s_aCodes1, s_aBits1, 81 }, 4, 3, 1, true, false },
		{ { s_aCodes2, s_aBits2, 81 }, 4, 3, 1, true, false },
		{ { s_aCodes3, s_aBits3, 81 }, 4, 3, 0, false, false },
		{ { s_aCodes4, s_aBits4, 81 }, 4, 3, 0, false, false },
		{ { s_aCodes5, s_aBits5, 81 }, 2, 9, 4, true, false },
		{ { s_aCodes6, s_aBits6, 81 }, 2, 9, 4, true, false },
		{ { s_aCodes7, s_aBits7, 64 }, 2, 8, 0, false, false },
		{ { s_aCodes8, s_aBits8, 64 }, 2, 8, 0, false, false },
		{ { s_aCodes9, s_aBits9, 169 }, 2, 13, 0, false, false },
		{ { s_aCodes10, s_aBits10, 169 }, 2, 13, 0, false, false },
		{ { s_aCodes11, s_aBits11, 289 }, 2, 17, 0, false, true } };
	bool bOk = false;
	AacTables() {
		bOk = sf.Ok();
		for ( unsigned i = 1; i < 12; ++i )
			bOk = bOk && a[i].h.Ok();
	}
};

static const AacTables& Tables()
{
	static const AacTables s_t;
	return s_t;
}

// -------------------------------------------------------------------------------------------------------------------------
// raw_data_block

static constexpr unsigned EIGHT_SHORT_SEQUENCE = 2, ZERO_HCB = 0, NOISE_HCB = 13, INTENSITY_HCB2 = 14, INTENSITY_HCB = 15;

struct AacIcs {
	bool bShort = false;
	unsigned nMaxSfb = 0, nGroups = 1;
	unsigned anGroupLen[8] = { 1 };
};

static bool IcsInfo( AacBits& b, AacIcs& x, const SwbTable& t )
{
	if ( b.Bit() )                                         // ics_reserved_bit
		return false;
	const unsigned nSeq = b.Get( 2 );
	b.Bit();                                               // window_shape
	x = AacIcs();
	x.bShort = nSeq == EIGHT_SHORT_SEQUENCE;
	if ( x.bShort ) {
		x.nMaxSfb = b.Get( 4 );
		const unsigned nGrouping = b.Get( 7 );
		for ( unsigned w = 0; w < 7; ++w )
			if ( nGrouping & (0x40u >> w) )
				++x.anGroupLen[x.nGroups - 1];
			else
				x.anGroupLen[x.nGroups++] = 1;
		return !b.bBad && x.nMaxSfb <= t.nShort;
	}
	x.nMaxSfb = b.Get( 6 );
	if ( b.Bit() )                                         // predictor_data_present: AAC Main/LTP
		return false;
	return !b.bBad && x.nMaxSfb <= t.nLong;
}

static bool SectionData( AacBits& b, const AacIcs& x, BYTE* aCb )
{
	const unsigned nBits = x.bShort ? 3 : 5, nEsc = (1u << nBits) - 1;
	for ( unsigned g = 0; g < x.nGroups; ++g )
		for ( unsigned k = 0; k < x.nMaxSfb; ) {
			const unsigned nCb = b.Get( 4 );
			if ( nCb == 12 )                               // reserved
				return false;
			unsigned nLen = 0, nIncr;
			do {
				nIncr = b.Get( nBits );
				nLen += nIncr;
			} while ( nIncr == nEsc && !b.bBad && nLen <= 64 );
			if ( b.bBad || nLen == 0 || k + nLen > x.nMaxSfb )
				return false;
			for ( ; nLen; --nLen )
				aCb[g * 64 + k++] = (BYTE)nCb;
		}
	return !b.bBad;
}

static bool ScaleFactors( AacBits& b, const AacIcs& x, const BYTE* aCb, unsigned nGlobalGain )
{
	const AacTables& t = Tables();
	int nSf = (int)nGlobalGain;
	bool bFirstNoise = true;
	for ( unsigned g = 0; g < x.nGroups; ++g )
		for ( unsigned k = 0; k < x.nMaxSfb; ++k ) {
			const unsigned nCb = aCb[g * 64 + k];
			if ( nCb == ZERO_HCB )
				continue;
			if ( nCb == NOISE_HCB && bFirstNoise ) {
				bFirstNoise = false;
				b.Skip( 9 );                               // noise energy start value
				continue;
			}
			const int d = t.sf.Decode( b );
			if ( d < 0 )
				return false;
			if ( nCb != NOISE_HCB && nCb != INTENSITY_HCB && nCb != INTENSITY_HCB2 ) {
				nSf += d - 60;
				if ( nSf < 0 || nSf > 255 )
					return false;
			}
		}
	return !b.bBad;
}

static bool SpectralData( AacBits& b, const AacIcs& x, const BYTE* aCb, const SwbTable& sw )
{
	const AacTables& t = Tables();
	const WORD* pSwb = x.bShort ? sw.pShort : sw.pLong;
	for ( unsigned g = 0; g < x.nGroups; ++g )
		for ( unsigned k = 0; k < x.nMaxSfb; ++k ) {
			const unsigned nCb = aCb[g * 64 + k];
			if ( nCb == ZERO_HCB || nCb >= NOISE_HCB )
				continue;
			const AacBook& bk = t.a[nCb];
			const unsigned nWidth = (pSwb[k + 1] - pSwb[k]) * x.anGroupLen[g];
			for ( unsigned i = 0; i < nWidth; i += bk.nTuple ) {
				const int s = bk.h.Decode( b );
				if ( s < 0 )
					return false;
				if ( bk.bSigned )
					continue;
				unsigned av[4], n = 0;
				if ( bk.nTuple == 4 ) {
					av[n++] = (unsigned)s / 27;
					av[n++] = (unsigned)s / 9 % 3;
					av[n++] = (unsigned)s / 3 % 3;
					av[n++] = (unsigned)s % 3;
				} else {
					av[n++] = (unsigned)s / bk.nMod;
					av[n++] = (unsigned)s % bk.nMod;
				}
				for ( unsigned j = 0; j < n; ++j )         // sign bits
					if ( av[j] )
						b.Skip( 1 );
				if ( bk.bEsc )
					for ( unsigned j = 0; j < n; ++j )
						if ( av[j] == 16 ) {               // escape: N ones, a zero, N + 4 bits
							unsigned nOnes = 0;
							while ( b.Bit() ) {
								if ( ++nOnes > 8 || b.bBad )
									return false;
							}
							b.Skip( nOnes + 4 );
						}
				if ( b.bBad )
					return false;
			}
		}
	return !b.bBad;
}

static bool ChannelStream( AacBits& b, AacIcs& x, bool bCommonWindow, const SwbTable& sw )
{
	const unsigned nGlobalGain = b.Get( 8 );
	if ( !bCommonWindow && !IcsInfo( b, x, sw ) )
		return false;
	BYTE aCb[8 * 64];
	if ( !SectionData( b, x, aCb ) || !ScaleFactors( b, x, aCb, nGlobalGain ) )
		return false;
	if ( b.Bit() ) {                                       // pulse_data_present
		if ( x.bShort )
			return false;
		const unsigned nPulses = b.Get( 2 ) + 1, nStartSfb = b.Get( 6 );
		if ( nStartSfb >= sw.nLong )
			return false;
		unsigned nOffset = sw.pLong[nStartSfb];
		for ( unsigned i = 0; i < nPulses; ++i ) {
			nOffset += b.Get( 5 );
			b.Skip( 4 );                                   // pulse_amp
			if ( nOffset > 1023 )
				return false;
		}
	}
	if ( b.Bit() ) {                                       // tns_data_present
		const unsigned nWindows = x.bShort ? 8 : 1;
		for ( unsigned w = 0; w < nWindows; ++w ) {
			const unsigned nFilt = b.Get( x.bShort ? 1 : 2 );
			if ( !nFilt )
				continue;
			const unsigned nCoefRes = b.Bit();
			for ( unsigned f = 0; f < nFilt; ++f ) {
				b.Skip( x.bShort ? 4 : 6 );                // length
				const unsigned nOrder = b.Get( x.bShort ? 3 : 5 );
				if ( nOrder > (x.bShort ? 7u : 12u) )       // TNS_MAX_ORDER of AAC LC
					return false;
				if ( nOrder ) {
					b.Bit();                               // direction
					const unsigned nCompress = b.Bit();
					b.Skip( (size_t)nOrder * (3 + nCoefRes - nCompress) );
				}
			}
		}
	}
	if ( b.Bit() )                                         // gain_control_data_present: AAC SSR
		return false;
	return SpectralData( b, x, aCb, sw );
}

size_t AacRawFrameSize( const BYTE* p, size_t n, const AacRawParams& c, std::vector<BYTE>* pElements )
{
	const AacTables& t = Tables();
	if ( !t.bOk || !p )
		return 0;
	const SwbTable sw = Swb( c.nSfIndex );
	AacBits b{ p, std::min<size_t>( n, AAC_RAW_MAX_FRAME ) * 8 };
	BYTE aEl[16];
	unsigned nEl = 0;
	for ( unsigned nElements = 0; nElements < 32; ++nElements ) {
		const unsigned nId = b.Get( 3 );
		if ( b.bBad )
			return 0;
		const bool bChannel = nId == 0 || nId == 1 || nId == 3;
		if ( nElements == 0 && !bChannel && nId != 4 && nId != 6 ) // a frame starts with audio, fill or data (encoder info)
			return 0;
		if ( bChannel ) {
			if ( nEl >= std::size( aEl ) )
				return 0;
			aEl[nEl++] = (BYTE)nId;
			if ( !c.vElements.empty() && (nEl > c.vElements.size() || c.vElements[nEl - 1] != nId) )
				return 0;
		}
		switch ( nId ) {
		case 0:                                            // SCE
		case 3: {                                          // LFE
			b.Skip( 4 );
			AacIcs x;
			if ( !ChannelStream( b, x, false, sw ) )
				return 0;
			break;
		}
		case 1: {                                          // CPE
			b.Skip( 4 );
			AacIcs x;
			const bool bCommon = b.Bit() != 0;
			if ( bCommon ) {
				if ( !IcsInfo( b, x, sw ) )
					return 0;
				const unsigned nMs = b.Get( 2 );
				if ( nMs == 3 )
					return 0;
				if ( nMs == 1 )
					b.Skip( (size_t)x.nGroups * x.nMaxSfb );
			}
			AacIcs x2 = x;
			if ( !ChannelStream( b, x, bCommon, sw ) || !ChannelStream( b, x2, bCommon, sw ) )
				return 0;
			break;
		}
		case 4: {                                          // DSE
			b.Skip( 4 );
			const bool bAlign = b.Bit() != 0;
			unsigned nCount = b.Get( 8 );
			if ( nCount == 255 )
				nCount += b.Get( 8 );
			if ( bAlign )
				b.Align();
			b.Skip( 8ull * nCount );
			break;
		}
		case 6: {                                          // FIL (SBR, PS, fill data)
			unsigned nCount = b.Get( 4 );
			if ( nCount == 15 )
				nCount += b.Get( 8 ) - 1;
			b.Skip( 8ull * nCount );
			break;
		}
		case 7:                                            // END
			if ( !nEl || (!c.vElements.empty() && nEl != c.vElements.size()) )
				return 0;
			b.Align();
			if ( b.bBad )
				return 0;
			if ( pElements )
				pElements->assign( aEl, aEl + nEl );
			return b.i / 8;
		default:                                           // CCE, PCE
			return 0;
		}
		if ( b.bBad )
			return 0;
	}
	return 0;
}

std::vector<BYTE> AacElementsForConfig( unsigned nChannelConfig )
{
	switch ( nChannelConfig ) {
	case 1: return { 0 };
	case 2: return { 1 };
	case 3: return { 0, 1 };
	case 4: return { 0, 1, 0 };
	case 5: return { 0, 1, 1 };
	case 6: return { 0, 1, 1, 3 };
	case 7: return { 0, 1, 1, 1, 3 };
	default: return {};
	}
}

unsigned AacConfigForElements( const std::vector<BYTE>& v )
{
	for ( unsigned n = 1; n <= 7; ++n )
		if ( AacElementsForConfig( n ) == v )
			return n;
	return 0;
}

} // namespace codec
