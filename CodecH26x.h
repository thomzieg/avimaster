#pragma once

// =========================================================================================================================
// Shared codec module, part 3: H.264/AVC, H.265/HEVC and H.266/VVC (stage 2 of the codec module, see CodecCommon.h)
//
// One implementation of the NAL unit, parameter set, SEI and access unit analysis for all containers:
//   - configuration records: avcC (ISO/IEC 14496-15 5.3.3), hvcC (8.3.3), lhvC (9.6.3, MV-HEVC/SHVC), vvcC (11.2.4)
//   - parameter sets: AVC SPS/subset SPS (MVC/SVC)/PPS incl. VUI and HRD, HEVC VPS (incl. multi-layer extension)/SPS/PPS
//     incl. VUI, HRD and sub-layers, VVC VPS/SPS/PPS basics incl. PTL, timing/HRD and VUI
//   - SEI: user data (x264/x265 settings), recovery point, pic timing (pic_struct), buffering period, mastering display,
//     content light level, alternative transfer, ITU-T T.35 (ATSC captions GA94, AFD, bar data, HDR10+, HDR Vivid),
//     frame packing, display orientation, film grain, decoded picture hash, time code, alpha channel, ...
//   - stream analysis (CH26xStream): NAL unit statistics, access unit and picture detection, picture types, GOP structure,
//     temporal layers, multi-layer pictures, Dolby Vision RPU/EL, comparison with the container key frame flags,
//     profile/level conformance hints
//
// Usage
//   configuration record:  codec::CCodecOutput out; codec::H26xInfo info; codec::DecodeAvcC( span, out, &info ); EmitCodecOutput( hti, out );
//   samples of a track:     codec::CH26xStream s( codec::EH26x::Avc ); s.Config( avcC, nullptr ); per sample s.Frame( span, bKey );
//                           at the end: codec::CCodecOutput out; s.Summary( out ); EmitCodecOutput( hti, out );
//   raw elementary stream:  s.Stream( piece ) for consecutive pieces of the Annex B byte stream, s.StreamEnd(), s.Summary( out )
// =========================================================================================================================

#include "CodecCommon.h"
#include <memory>

namespace codec {

enum class EH26x : BYTE { Avc, Hevc, Vvc };

// -------------------------------------------------------------------------------------------------------------------------
// names

const char* H26xName( EH26x e );                                                    // "H.264/AVC", "H.265/HEVC", "H.266/VVC"
const char* AvcProfileName( unsigned nProfile, unsigned nConstraints = 0 );         // nullptr if unknown, constraint flags select e.g. "Constrained Baseline"
std::string AvcLevelName( unsigned nLevel, unsigned nConstraints = 0, unsigned nProfile = 0 ); // "4.1", "1b"
const char* HevcProfileName( unsigned nProfile );                                  // general_profile_idc
std::string HevcLevelName( unsigned nLevel );                                            // general_level_idc / 30: "4.1"
const char* VvcProfileName( unsigned nProfile );
std::string VvcLevelName( unsigned nLevel );                                             // general_level_idc / 16: "5.1"
const char* ChromaFormatName( unsigned nChromaFormatIdc );                         // "4:2:0", nullptr if > 3
const char* NalTypeName( EH26x e, unsigned nType );                                // "IDR slice", "SPS", nullptr if reserved/unspecified
unsigned NalHeaderSize( EH26x e );                                                    // 1 (AVC) or 2 (HEVC, VVC)
unsigned NalUnitType( EH26x e, const BYTE* pHeader );                                // nal_unit_type of a NAL header (NalHeaderSize() bytes)
const char* SeiPayloadName( EH26x e, unsigned nPayloadType );                      // nullptr if unknown

// -------------------------------------------------------------------------------------------------------------------------
// values the containers need for their plausibility checks (the text goes into the CCodecOutput)

struct H26xInfo {
	EH26x eCodec = EH26x::Avc;
	bool bConfig = false;                   // decoder configuration record decoded
	bool bSps = false;                      // a SPS was decoded, the values below are from the first one
	unsigned nProfile = 0, nConstraints = 0, nLevel = 0;
	bool bHighTier = false;
	unsigned nWidth = 0, nHeight = 0;       // display size (AVC cropping, HEVC/VVC conformance window applied)
	unsigned nCodedWidth = 0, nCodedHeight = 0;
	unsigned nChromaFormat = 1, nBitDepthLuma = 8, nBitDepthChroma = 8;
	unsigned nSarW = 0, nSarH = 0;          // VUI sample aspect ratio, 0 = not signalled
	bool bInterlaced = false;               // AVC frame_mbs_only_flag 0, HEVC field_seq_flag/interlaced_source_flag
	DWORD nUnitsInTick = 0, nTimeScale = 0; // VUI/HRD timing
	QWORD nFpsNum = 0, nFpsDen = 0;         // frame rate from the timing info, nFpsDen 0 = unknown
	bool bFixedFrameRate = false;           // AVC VUI fixed_frame_rate_flag
	bool bColour = false;                   // colour description present
	unsigned nPrimaries = 2, nTransfer = 2, nMatrix = 2;
	bool bFullRange = false;
	unsigned nLengthSize = 0;               // NAL unit length size of the configuration record, 0 = unknown
	unsigned nNumVps = 0, nNumSps = 0, nNumPps = 0;
	unsigned nLayers = 1, nViews = 1;       // HEVC VPS (extension), AVC MVC subset SPS
	std::string ProfileLevel() const;          // "High@4.0", "Main 10@5.1 High tier"
	std::string Short() const;                 // "High@4.0, 1920x1080, 4:2:0 8 bit, 25 fps"
};

// -------------------------------------------------------------------------------------------------------------------------
// single structures; all return false if the data is not decodable (an alert is in out then)

bool DecodeAvcC( std::span<const BYTE> data, CCodecOutput& out, H26xInfo* pInfo = nullptr );  // AVCDecoderConfigurationRecord
bool DecodeHvcC( std::span<const BYTE> data, CCodecOutput& out, H26xInfo* pInfo = nullptr );  // HEVCDecoderConfigurationRecord
bool DecodeLhvC( std::span<const BYTE> data, CCodecOutput& out, H26xInfo* pInfo = nullptr );  // LHEVCDecoderConfigurationRecord
bool DecodeVvcC( std::span<const BYTE> data, CCodecOutput& out, H26xInfo* pInfo = nullptr );  // VvcDecoderConfigurationRecord, with or without FullBox header
// one NAL unit incl. its header, emulation prevention bytes still present (parameter sets, SEI, AUD, slice header basics)
bool DecodeH26xNal( EH26x e, std::span<const BYTE> nal, CCodecOutput& out, H26xInfo* pInfo = nullptr );
// ITU-T T.35 message (SEI user_data_registered_itu_t_t35, Matroska BlockAdditional type 4): one line description
std::string DecodeT35( std::span<const BYTE> data, bool* pHdr10Plus = nullptr );

// -------------------------------------------------------------------------------------------------------------------------
// stream analysis

// classification of one container sample (Frame()), all pictures that start in the sample
struct H26xFrame {
	bool bPicture = false;   // at least one slice found
	bool bKey = false;       // random access point: AVC IDR, HEVC IRAP (IDR/CRA/BLA), VVC IRAP (IDR/CRA) or GDR
	bool bIdr = false;       // IDR picture
	bool bCra = false;       // HEVC/VVC CRA, HEVC BLA
	bool bGdr = false;       // VVC GDR
	bool bRecovery = false;  // recovery point SEI (AVC/HEVC)
	bool bIntra = false;     // only I/SI slices
	bool bLeading = false;   // HEVC/VVC RASL/RADL
	char cType = '?';  // 'I', 'P', 'B'; VVC: 'I' or 'P' (inter, P/B not distinguished)
	unsigned nPictures = 0;  // pictures (fields, layer pictures) that start in the sample
	unsigned nNals = 0;
	// picture order count of the first base layer picture (field: of that field); bPoc false: unknown (no parameter sets,
	// RASL picture of a CRA that starts the stream); nPocPeriod is incremented at every POC reset (AVC IDR, HEVC/VVC IRAP
	// that starts a coded video sequence): the display order of the pictures is the order of (nPocPeriod, nPoc)
	bool bPoc = false;
	int nPoc = 0;
	unsigned nPocPeriod = 0;
	// first base layer picture: first VCL NAL unit type, reference picture (AVC nal_ref_idc > 0, HEVC not a sub-layer non-reference
	// picture, VVC ph_non_ref_pic_flag 0), RASL/RADL; base layer field pictures of the sample and their parity
	unsigned nNalType = 0;
	bool bRef = true, bRasl = false, bRadl = false;
	unsigned nFields = 0;
	bool bTopField = false, bBottomField = false;
};

// NAL unit cut at the end of a partially read sample: with fewer bytes the slice header may be incomplete, its fields
// would look like a new picture
constexpr size_t H26X_MIN_CUT_NAL = 64;

class CH26xStream
{
public:
	explicit CH26xStream( EH26x e );
	~CH26xStream(); // defined in CodecH26x.cpp: CImpl is incomplete here (unique_ptr)
	CH26xStream( const CH26xStream& ) = delete;
	CH26xStream& operator=( const CH26xStream& ) = delete;

	EH26x Codec() const;
	void SetNalLengthSize( unsigned n ) const;                      // 1..4: length prefix, 0: Annex B start codes (default)
	unsigned NalLengthSize() const;
	void SetContainerKeyName( const std::string& s ) const;            // e.g. "SimpleBlock keyframe flag", used in the summary
	void SetDolbyVision( unsigned nProfile, bool bRpu, bool bEl, bool bBl ) const; // from dvcC/dvvC/BlockAdditionMapping
	// decoder configuration record of the codec (avcC/hvcC/vvcC), the parameter sets are stored; pOut: decoded output
	bool Config( std::span<const BYTE> rec, CCodecOutput* pOut ) const;
	// one container sample (access unit), NAL units with length prefix or Annex B start codes; bComplete false: only the
	// beginning of the sample is given; nContainerKey: key frame flag of the container (-1 unknown); pTrace: one line
	H26xFrame Frame( std::span<const BYTE> data, int nContainerKey = -1, CCodecOutput* pTrace = nullptr, bool bComplete = true ) const;
	// HEVC: layered HEVC configuration record (lhvC, MV-HEVC/SHVC), the parameter sets are stored
	bool ConfigLhvC( std::span<const BYTE> rec, CCodecOutput* pOut ) const;
	// one NAL unit without prefix (parameter set, SEI, AUD): decoded into out, parameter sets are stored
	bool DecodeNal( std::span<const BYTE> nal, CCodecOutput& out ) const;
	// Annex B byte stream in consecutive pieces (raw elementary stream), access units are detected from the NAL units
	void Stream( std::span<const BYTE> data ) const;
	void StreamEnd() const;
	// traces the first nAccessUnits access units of Stream() into the output given (level 3 lines)
	void SetStreamTrace( CCodecOutput* pOut, unsigned nAccessUnits ) const;

	void Summary( CCodecOutput& out ) const;                  // parameter sets, SEI, NAL units, pictures, GOP, hints
	std::string SummaryLine() const;                             // "High@4.0, 1920x1080, ..., 250 frames (I 3, P 120, B 127)"
	const H26xInfo& Info() const;
	bool HasSps() const;
	QWORD Pictures() const;
	QWORD AccessUnits() const;
	QWORD LeadingBytes() const;                               // Stream(): bytes before the first start code
private:
	struct CImpl;
	std::unique_ptr<CImpl> m_p;
};

} // namespace codec
