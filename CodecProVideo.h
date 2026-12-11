#pragma once

// =========================================================================================================================
// Shared codec module: Apple ProRes (SMPTE RDD 36) and VC-3 / Avid DNxHD and DNxHR (SMPTE ST 2019-1), see CodecVideo.h
// for the module overview
//
//   ProRes: frame header (frame size, 'icpf', encoder, size, chroma format, interlace mode, aspect ratio, frame rate,
//           colour, alpha, quantization matrices), picture headers of both fields, slice table (number of slices from the
//           picture size and the slice size, sum of the slice sizes); the Matroska layout without frame size/'icpf'
//   VC-3:   header prefix, CID (DNxHD: frame size, size, bit depth, interlacing of the compression ID), field headers,
//           size, bit depth, macroblock rows, end of frame marker
// =========================================================================================================================

#include "CodecVideo.h"

namespace codec {

const char* ProResProfileName( FOURCC fcc );           // 'apch' -> "ProRes 422 HQ", nullptr if no ProRes sample entry
std::string Vc3CidName( DWORD nCid );                 // 1238 -> "DNxHD 1080p 8 bit 175/185/220", "CID n" if unknown

// one frame (sample), one line description; the header is decoded from the first bytes only
std::string DescribeProResFrame( std::span<const BYTE> data );
std::string DescribeVc3Frame( std::span<const BYTE> data );

std::unique_ptr<CVideoStream> CreateProResStream();
std::unique_ptr<CVideoStream> CreateVc3Stream();

} // namespace codec
