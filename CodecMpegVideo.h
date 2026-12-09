#pragma once

// =========================================================================================================================
// Shared codec module: MPEG-1/2 video (ISO/IEC 11172-2, ISO/IEC 13818-2), MPEG-4 Part 2 Visual (ISO/IEC 14496-2), H.263
// (ITU-T H.263 incl. PLUSPTYPE), Sorenson Spark (FLV codec 2), Microsoft MPEG-4 v1/v2/v3 and Windows Media Video 7/8
// (picture types from the first bits of a frame), see CodecVideo.h for the module overview
//
// MPEG-1/2: sequence header/extension/display extension, quant matrix/copyright/scalable/picture display extension,
// GOP header (time code continuity, closed GOP, broken link), picture header and picture coding extension (field and
// pulldown statistics, 3:2 cadence), user data (ATSC A/53 GA94 cc_data and bar data, DTG1 AFD, DVD captions, encoder
// strings), profile/level names and limits, VBV checks, broadcast flavour hints (D-10/IMX, XDCAM HD/HD422, HDV, DVD)
// MPEG-4 Part 2: visual object sequence (profile_and_level_indication), visual object (video signal type), VOL (all
// fields up to the scalability flag), GOV, VOP types (I/P/B/S, N-VOP), packed bitstream, encoder user data (DivX,
// Xvid, Lavc/FFmpeg, 3ivx)
// =========================================================================================================================

#include "CodecVideo.h"

namespace codec {

const char* Mpeg2ProfileName( unsigned nProfile );                    // 1..5: "High", ..., "Simple"
const char* Mpeg2LevelName( unsigned nLevel );                        // 4 "High", 6 "High 1440", 8 "Main", 10 "Low"
std::string Mpeg2ProfileLevel( unsigned nProfileAndLevel );                // 0x48 -> "Main@Main", 0x85 -> "4:2:2@Main"
const char* Mpeg4VisualProfileName( unsigned nProfileAndLevel );      // 0xF5 -> "Advanced Simple@L5", nullptr if unknown
const char* Mpeg4VideoObjectTypeName( unsigned nType );               // 1 "Simple", 17 "Advanced Simple", ...

// one MPEG-1/2 start code unit (00 00 01 xx ...) or a sequence of them (e.g. MKV/MP4 CodecPrivate = sequence header)
bool DecodeMpeg2Headers( std::span<const BYTE> data, CCodecOutput& out, VideoInfo* pInfo = nullptr );
// MPEG-4 Part 2 decoder specific info / extra data: VOS, VO, VOL, user data
bool DecodeMpeg4Headers( std::span<const BYTE> data, CCodecOutput& out, VideoInfo* pInfo = nullptr );
// H.263 / Sorenson picture header, one line
std::string DescribeH263Picture( std::span<const BYTE> data, bool bSorenson, bool* pKey = nullptr );
// WMV2 (WMV8) extra data (4 bytes)
bool DecodeWmv2ExtraData( std::span<const BYTE> data, CCodecOutput& out );

std::unique_ptr<CVideoStream> CreateMpeg2Stream( bool bMpeg1 );
std::unique_ptr<CVideoStream> CreateMpeg4Stream();
std::unique_ptr<CVideoStream> CreateH263Stream( bool bSorenson );
std::unique_ptr<CVideoStream> CreateMsVideoStream( EVideo e );          // MsMpeg4v1..v3, Wmv1, Wmv2

} // namespace codec
