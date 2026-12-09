#pragma once

// =========================================================================================================================
// Shared codec module: VP8 (RFC 6386) and VP9 (VP9 Bitstream & Decoding Process Specification v0.7), VP Codec ISO Media
// File Format Binding (vpcC) and the Matroska/WebM CodecPrivate of V_VP9, see CodecVideo.h for the module overview
//
//   VP8: frame tag, key frame start code, size/scaling, colour space/clamping (first partition header bits)
//   VP9: uncompressed header (profile, show_existing_frame, frame type, error resilient, intra only, colour config,
//        frame/render size, refresh flags), superframe index (hidden frames)
// =========================================================================================================================

#include "CodecVideo.h"

namespace codec {

// vpcC box (VPCodecConfigurationRecord, version 0 or 1, with or without FullBox header)
bool DecodeVpcC( std::span<const BYTE> data, CCodecOutput& out, VideoInfo* pInfo = nullptr, bool bFullBox = true );
// Matroska V_VP9 CodecPrivate: feature list (ID, length, value): profile, level, bit depth, chroma subsampling
bool DecodeVp9CodecPrivate( std::span<const BYTE> data, CCodecOutput& out, VideoInfo* pInfo = nullptr );
const char* Vp9ColorSpaceName( unsigned n );             // color_space 0..7: "BT.601", "sRGB", ...
std::string Vp9LevelName( unsigned nLevel );                  // 10 -> "1", 11 -> "1.1"

// one VP8/VP9 frame (VP9: superframes are split), one line description
std::string DescribeVp8Frame( std::span<const BYTE> data, bool* pKey = nullptr );
std::string DescribeVp9Frame( std::span<const BYTE> data, bool* pKey = nullptr );

std::unique_ptr<CVideoStream> CreateVp8Stream();
std::unique_ptr<CVideoStream> CreateVp9Stream();

} // namespace codec
