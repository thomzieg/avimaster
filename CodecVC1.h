#pragma once

// =========================================================================================================================
// Shared codec module: VC-1 (SMPTE 421M-2006, Annex J STRUCT_C, Annex E byte stream / Annex G ASF, Annex L RCV), see
// CodecVideo.h for the module overview
//
//   Simple/Main profile: STRUCT_C sequence layer (WMV3 codec private data), frame layer picture type (FINTERPFLAG,
//   RANGERED, MAXBFRAMES from STRUCT_C), BI and skipped frames
//   Advanced profile: sequence header incl. display extension (display size, aspect ratio, frame rate, colour) and HRD
//   leaky buckets, entry point header, frame/field/slice/user data start codes, FCM, picture types, TFF/RFF/RPTFRM
// =========================================================================================================================

#include "CodecVideo.h"

namespace codec {

const char* Vc1ProfileName( unsigned nProfile );                      // 0 "Simple", 1 "Main", 2 "Complex", 3 "Advanced"
std::string Vc1ProfileLevel( unsigned nProfile, int nLevel );              // "Advanced@L3", "Main@High", "Main" (level -1: unknown)

// WMV3 STRUCT_C (4 bytes, more bytes are listed), with or without a following Advanced sequence header
bool DecodeVc1StructC( std::span<const BYTE> data, CCodecOutput& out, VideoInfo* pInfo = nullptr );
// Advanced profile sequence header (searched: 00 00 01 0F) and entry point header (00 00 01 0E)
bool DecodeVc1Advanced( std::span<const BYTE> data, CCodecOutput& out, VideoInfo* pInfo = nullptr );
// MP4 'dvc1' box (VC1DecoderSpecificInfo / VC1 sample entry)
bool DecodeDvc1( std::span<const BYTE> data, CCodecOutput& out, VideoInfo* pInfo = nullptr );

// bBluRay: TS stream_type 0xEA/registration 'VC-1' on a Blu-ray: hints on the BD constraints in the summary
std::unique_ptr<CVideoStream> CreateVc1Stream( bool bAdvanced, bool bBluRay = false );

} // namespace codec
