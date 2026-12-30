#pragma once

// =========================================================================================================================
// Shared codec module, part 2: codec name tables (see CodecCommon.h for the module overview)
//
// All lookups return nullptr if the value is unknown, so the caller decides how to show that ("(unknown)" etc.).
// =========================================================================================================================

#include "CodecCommon.h"

namespace codec {

// Video FourCC as used in BITMAPINFOHEADER.biCompression, AVI strh.fccHandler, ASF and Matroska V_MS/VFW/FOURCC.
// Exact match first, then case insensitive ('xvid' == 'XVID').
const char* VideoFourCCName( FOURCC fcc );
// biCompression: BI_RGB .. BI_PNG (0..5) or a video FourCC
const char* BitmapCompressionName( DWORD nCompression );

// ISO base media / QuickTime sample entry types (stsd), also used by Enhanced FLV. Separate from the VFW FourCCs because
// the same code means different things there ('dvh1' is DVCPRO HD in AVI and Dolby Vision HEVC in MP4).
const char* IsoSampleEntryName( FOURCC fcc );

// WAVEFORMATEX.wFormatTag (mmreg.h / RFC 2361), used by RIFF WAVE, AVI, ASF, Matroska A_MS/ACM, MOV wfex
const char* WaveFormatTagName( DWORD nTag );

// Matroska / WebM CodecID ("V_MPEG4/ISO/AVC" -> "H.264/AVC")
const char* MatroskaCodecIdName( std::string_view sCodecId );

// MPEG-4 Systems DecoderConfigDescriptor objectTypeIndication (MP4RA)
const char* Mp4ObjectTypeName( unsigned nObjectType );

// 'mdhd' and QuickTime text language: Macintosh language code (below 0x400) or packed ISO 639-2/T (3 x 5 bits), "unknown" for others
std::string QuickTimeLanguageName( WORD nLanguage );

} // namespace codec
