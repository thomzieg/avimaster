#pragma once

// =========================================================================================================================
// Shared codec module: AV1 (AOMedia AV1 Bitstream & Decoding Process Specification 1.0.0 with Errata 1, AV1 Codec ISO
// Media File Format Binding 1.2.0, see CodecVideo.h for the module overview)
//
//   av1C (AV1CodecConfigurationRecord) incl. the configOBUs, OBU parsing in the low overhead bitstream format (Section 5,
//   obu_has_size_field) and the length delimited Annex B format, sequence header (operating points, timing/decoder
//   model, colour config), frame header basics (frame type, show_frame/show_existing_frame, frame size, tile info),
//   metadata OBUs (HDR CLL/MDCV, ITU-T T.35, scalability, timecode); temporal unit analysis (CreateVideoStream(EVideo::Av1)).
// =========================================================================================================================

#include "CodecVideo.h"

namespace codec {

std::string Av1LevelName( unsigned nSeqLevelIdx );            // "4.0", "max" (31)
const char* Av1ProfileName( unsigned nProfile );         // "Main", "High", "Professional"
const char* Av1ObuTypeName( unsigned nType );            // "sequence header", ... nullptr if reserved

// AV1CodecConfigurationRecord incl. the sequence header in configOBUs
bool DecodeAv1C( std::span<const BYTE> data, CCodecOutput& out, VideoInfo* pInfo = nullptr );
// OBUs in the low overhead bitstream format (e.g. configOBUs, a HEIF/AVIF item, a MP4 sample): sequence header,
// metadata; frame headers are listed only
bool DecodeAv1Obus( std::span<const BYTE> data, CCodecOutput& out, VideoInfo* pInfo = nullptr );

// raw AV1 OBU files (.obu): 0 = no AV1, 1 = low overhead bitstream format (Section 5), 2 = Annex B length delimited
int DetectAv1Stream( std::span<const BYTE> data );

// nFormat 0: container samples (MP4, Matroska, FLV, AVI, MPEG-2 TS via Stream()), 1: raw low overhead OBU stream
// (one temporal unit per Frame()), 2: raw Annex B (one temporal_unit() per Frame())
std::unique_ptr<CVideoStream> CreateAv1Stream( int nFormat = 0 );

} // namespace codec
