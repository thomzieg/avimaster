#include "Helper.h"
#include "CodecH26x.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <iomanip>
#include <map>
#include <set>

// Shared H.264/AVC, H.265/HEVC and H.266/VVC analysis, see CodecH26x.h
// References: ITU-T H.264 (08/2021), ITU-T H.265 (09/2023), ITU-T H.266 (09/2023), ITU-T H.274, ISO/IEC 14496-15,
// ATSC A/53 Part 4 (GA94 cc_data, bar data), ETSI TS 101 154 (AFD), SMPTE ST 2094-40 (HDR10+), CTA-861.3

namespace codec {

// -------------------------------------------------------------------------------------------------------------------------
// small helpers

static std::string Num( QWORD n ) { return ToString( n ); }
static std::string SNum( long long n ) { return ToString( n ); }
static std::string Flag( bool b ) { return b ? "1" : "0"; }
static std::string Hex( QWORD n, int nDigits )
{
	std::stringstream s;
	s.fill( '0' );
	s.flags( std::ios::right );
	s << std::hex << std::uppercase << std::setw( nDigits ) << n;
	return "0x" + s.str();
}
static std::string Fixed( double f, int nDigits )
{
	std::stringstream s;
	s << std::fixed << std::setprecision( nDigits ) << f;
	return s.str();
}
static std::string Named( QWORD n, const char* s ) { return Num( n ) + (s ? " (" + std::string( s ) + ")" : std::string()); }
static void Append( std::string& s, const std::string& t, const char* sSep = ", " ) { if ( !t.empty() ) s += (s.empty() ? "" : sSep) + t; }
static unsigned UEc( CBitReader& br, unsigned nMax ) { return std::min<unsigned>( br.UE(), nMax ); } // ue(v) clamped for loop counts and shifts
static int SEc( CBitReader& br, int nMin, int nMax ) { return (int)std::clamp<long long>( br.SE(), nMin, nMax ); } // se(v) clamped
static DWORD Bitsc( CBitReader& br, unsigned n ) { return n == 0 ? 0u : (DWORD)br.Get( (int)std::min<unsigned>( n, 32 ) ); } // u(v) with v from the data

// payload of a NAL unit without header and emulation prevention bytes, trailing zero bytes removed
static void NalRbsp( const BYTE* p, size_t n, size_t nHeader, std::vector<BYTE>& v, size_t nMax = (size_t)-1 )
{
	v.clear();
	if ( n <= nHeader )
		return;
	NalToRbsp( p + nHeader, n - nHeader, v, nMax );
	while ( !v.empty() && v.back() == 0 )
		v.pop_back();
}

// printable ASCII text (user data), at most nMax characters, control characters as blanks
static std::string AsciiText( const BYTE* p, size_t n, size_t nMax, bool& bPrintable )
{
	std::string s;
	size_t nBad = 0, i = 0;
	for ( ; i < n && p[i] != 0; ++i ) {
		const BYTE b = p[i];
		if ( b < 0x20 || b >= 0x7f ) {
			++nBad;
			if ( s.size() < nMax )
				s += ' ';
		} else if ( s.size() < nMax )
			s += (char)b;
	}
	bPrintable = i > 0 && nBad * 10 <= i;
	return s;
}
static std::string ToT( const std::string& s ) { return ToStringFromMBCS( s.c_str(), s.length() ); }

// "a, b, c" wrapped into lines of at most nWidth characters at blanks
static std::vector<std::string> Wrap( const std::string& s, size_t nWidth )
{
	std::vector<std::string> v;
	size_t i = 0;
	while ( i < s.length() && v.size() < 256 ) {
		size_t n = std::min( nWidth, s.length() - i );
		if ( i + n < s.length() ) {
			const size_t b = s.rfind( ' ', i + n );
			if ( b != std::string::npos && b > i )
				n = b - i;
		}
		v.push_back( s.substr( i, n ) );
		i += n;
		while ( i < s.length() && s[i] == ' ' )
			++i;
	}
	return v;
}

// -------------------------------------------------------------------------------------------------------------------------
// names

const char* H26xName( EH26x e )
{
	return e == EH26x::Avc ? "H.264/AVC" : e == EH26x::Hevc ? "H.265/HEVC" : "H.266/VVC";
}

const char* AvcProfileName( unsigned nProfile, unsigned nConstraints )
{
	const bool b1 = (nConstraints & 0x40) != 0, b3 = (nConstraints & 0x10) != 0, b4 = (nConstraints & 0x08) != 0, b5 = (nConstraints & 0x04) != 0;
	switch ( nProfile ) {
	case 66: return b1 ? "Constrained Baseline" : "Baseline";
	case 77: return "Main";
	case 88: return "Extended";
	case 100: return (b4 && b5) ? "Constrained High" : b4 ? "Progressive High" : "High";
	case 110: return b3 ? "High 10 Intra" : b4 ? "Progressive High 10" : "High 10";
	case 122: return b3 ? "High 4:2:2 Intra" : "High 4:2:2";
	case 244: return b3 ? "High 4:4:4 Intra" : "High 4:4:4 Predictive";
	case 44: return "CAVLC 4:4:4 Intra";
	case 83: return b5 ? "Scalable Constrained Baseline" : "Scalable Baseline";
	case 86: return b3 ? "Scalable High Intra" : b5 ? "Scalable Constrained High" : "Scalable High";
	case 118: return "Multiview High";
	case 128: return "Stereo High";
	case 134: return "MFC High";
	case 135: return "MFC Depth High";
	case 138: return "Multiview Depth High";
	case 139: return "Enhanced Multiview Depth High";
	case 144: return "High 4:4:4 (removed)";
	}
	return nullptr;
}

static bool AvcHighProfileSyntax( unsigned nProfile ) // chroma_format_idc etc. present in the SPS
{
	switch ( nProfile ) {
	case 100: case 110: case 122: case 244: case 44: case 83: case 86: case 118: case 128: case 138: case 139: case 134: case 135:
		return true;
	}
	return false;
}

std::string AvcLevelName( unsigned nLevel, unsigned nConstraints, unsigned nProfile )
{
	if ( nLevel == 9 || (nLevel == 11 && (nConstraints & 0x10) && (nProfile == 66 || nProfile == 77 || nProfile == 88)) )
		return "1b";
	return Num( nLevel / 10 ) + "." + Num( nLevel % 10 );
}

const char* HevcProfileName( unsigned nProfile )
{
	static constexpr const char* s_a[] = { nullptr, "Main", "Main 10", "Main Still Picture", "Format Range Extensions", "High Throughput",
		"Multiview Main", "Scalable Main", "3D Main", "Screen Content Coding", "Scalable Format Range Extensions", "High Throughput Screen Content Coding" };
	return nProfile < std::size( s_a ) ? s_a[nProfile] : nullptr;
}

std::string HevcLevelName( unsigned nLevel )
{
	if ( nLevel == 255 )
		return "8.5 (unconstrained)";
	return Num( nLevel / 30 ) + "." + Num( (nLevel % 30) / 3 );
}

const char* VvcProfileName( unsigned nProfile )
{
	switch ( nProfile ) {
	case 1: return "Main 10";
	case 2: return "Main 12";
	case 10: return "Main 12 Intra";
	case 17: return "Multilayer Main 10";
	case 33: return "Main 10 4:4:4";
	case 34: return "Main 12 4:4:4";
	case 35: return "Main 16 4:4:4";
	case 42: return "Main 12 4:4:4 Intra";
	case 43: return "Main 16 4:4:4 Intra";
	case 49: return "Multilayer Main 10 4:4:4";
	case 65: return "Main 10 Still Picture";
	case 66: return "Main 12 Still Picture";
	case 97: return "Main 10 4:4:4 Still Picture";
	case 98: return "Main 12 4:4:4 Still Picture";
	case 99: return "Main 16 4:4:4 Still Picture";
	}
	return nullptr;
}

std::string VvcLevelName( unsigned nLevel )
{
	if ( nLevel == 255 )
		return "15.5 (unconstrained)";
	return Num( nLevel / 16 ) + "." + Num( (nLevel % 16) / 3 );
}

const char* ChromaFormatName( unsigned n )
{
	static constexpr const char* s_a[] = { "4:0:0", "4:2:0", "4:2:2", "4:4:4" };
	return n < 4 ? s_a[n] : nullptr;
}

const char* NalTypeName( EH26x e, unsigned n )
{
	if ( e == EH26x::Avc ) {
		static constexpr const char* s_a[] = { nullptr, "non-IDR slice", "slice data partition A", "slice data partition B", "slice data partition C",
			"IDR slice", "SEI", "SPS", "PPS", "AUD", "end of sequence", "end of stream", "filler data", "SPS extension",
			"prefix NAL (SVC/MVC)", "subset SPS", "depth parameter set", nullptr, nullptr, "auxiliary slice", "slice extension (SVC/MVC)",
			"slice extension (3D-AVC/MVCD depth)" };
		return n < std::size( s_a ) ? s_a[n] : nullptr;
	}
	if ( e == EH26x::Hevc ) {
		static constexpr const char* s_a[] = { "TRAIL_N", "TRAIL_R", "TSA_N", "TSA_R", "STSA_N", "STSA_R", "RADL_N", "RADL_R",
			"RASL_N", "RASL_R", nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, "BLA_W_LP", "BLA_W_RADL", "BLA_N_LP", "IDR_W_RADL",
			"IDR_N_LP", "CRA", nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, "VPS", "SPS", "PPS",
			"AUD", "EOS", "EOB", "FD", "prefix SEI", "suffix SEI" };
		if ( n < std::size( s_a ) )
			return s_a[n];
		if ( n == 62 )
			return "Dolby Vision RPU (unspecified 62)";
		if ( n == 63 )
			return "Dolby Vision EL (unspecified 63)";
		return nullptr;
	}
	static constexpr const char* s_a[] = { "TRAIL", "STSA", "RADL", "RASL", nullptr, nullptr, nullptr, "IDR_W_RADL", "IDR_N_LP", "CRA",
		"GDR", nullptr, "OPI", "DCI", "VPS", "SPS", "PPS", "prefix APS", "suffix APS", "PH", "AUD", "EOS", "EOB",
		"prefix SEI", "suffix SEI", "FD" };
	return n < std::size( s_a ) ? s_a[n] : nullptr;
}

unsigned NalHeaderSize( EH26x e ) { return e == EH26x::Avc ? 1u : 2u; }

unsigned NalUnitType( EH26x e, const BYTE* p )
{
	switch ( e ) {
	case EH26x::Avc: return p[0] & 0x1Fu;
	case EH26x::Hevc: return (p[0] >> 1) & 0x3Fu;
	default: return (p[1] >> 3) & 0x1Fu;
	}
}

const char* SeiPayloadName( EH26x e, unsigned n )
{
	switch ( n ) {
	case 0: return "buffering period";
	case 1: return "pic timing";
	case 2: return "pan-scan rectangle";
	case 3: return "filler payload";
	case 4: return "user data registered ITU-T T.35";
	case 5: return "user data unregistered";
	case 6: return "recovery point";
	case 9: return "scene info";
	case 15: return "picture snapshot";
	case 16: return "progressive refinement segment start";
	case 17: return "progressive refinement segment end";
	case 19: return "film grain characteristics";
	case 22: return "post-filter hint";
	case 23: return "tone mapping info";
	case 45: return "frame packing arrangement";
	case 47: return "display orientation";
	case 56: return "green metadata";
	case 137: return "mastering display colour volume";
	case 142: return "colour remapping info";
	case 144: return "content light level info";
	case 147: return "alternative transfer characteristics";
	case 148: return "ambient viewing environment";
	case 149: return "content colour volume";
	case 150: return "equirectangular projection";
	case 151: return "cubemap projection";
	case 152: return "fisheye video info";
	case 154: return "sphere rotation";
	case 155: return "region-wise packing";
	case 156: return "omni viewport";
	case 200: return "SEI manifest";
	case 201: return "SEI prefix indication";
	case 202: return "annotated regions";
	case 203: return "subpicture level info";
	case 204: return "sample aspect ratio info";
	case 205: return "shutter interval info";
	}
	if ( e == EH26x::Avc ) {
		switch ( n ) {
		case 7: return "dec ref pic marking repetition";
		case 8: return "spare pic";
		case 10: return "sub-sequence info";
		case 11: return "sub-sequence layer characteristics";
		case 12: return "sub-sequence characteristics";
		case 13: return "full-frame freeze";
		case 14: return "full-frame freeze release";
		case 18: return "motion-constrained slice group set";
		case 20: return "deblocking filter display preference";
		case 21: return "stereo video info";
		case 24: return "scalability info (SVC)";
		case 25: return "sub-picture scalable layer (SVC)";
		case 26: return "non-required layer representation (SVC)";
		case 27: return "priority layer info (SVC)";
		case 28: return "layers not present (SVC)";
		case 29: return "layer dependency change (SVC)";
		case 30: return "scalable nesting (SVC)";
		case 31: return "base layer temporal HRD (SVC)";
		case 32: return "quality layer integrity check (SVC)";
		case 33: return "redundant pic property (SVC)";
		case 34: return "tl0 dependency representation index (SVC)";
		case 35: return "tl switching point (SVC)";
		case 36: return "parallel decoding info (MVC)";
		case 37: return "MVC scalable nesting";
		case 38: return "view scalability info (MVC)";
		case 39: return "multiview scene info (MVC)";
		case 40: return "multiview acquisition info (MVC)";
		case 41: return "non-required view component (MVC)";
		case 42: return "view dependency change (MVC)";
		case 43: return "operation points not present (MVC)";
		case 44: return "base view temporal HRD (MVC)";
		case 46: return "multiview view position (MVC)";
		case 48: return "MVCD scalable nesting";
		case 49: return "MVCD view scalability info";
		case 50: return "depth representation info";
		case 51: return "3D reference displays info";
		case 52: return "depth timing";
		case 53: return "depth sampling info";
		case 54: return "constrained depth parameter set identifier";
		case 181: return "alternative depth info";
		}
		return nullptr;
	}
	switch ( n ) {
	case 128: return "structure of pictures info";
	case 129: return "active parameter sets";
	case 130: return "decoding unit info";
	case 131: return "temporal sub-layer zero index";
	case 132: return "decoded picture hash";
	case 133: return "scalable nesting";
	case 134: return "region refresh info";
	case 135: return "no display";
	case 136: return "time code";
	case 138: return "segmented rectangular frame packing";
	case 139: return "temporal motion-constrained tile sets";
	case 140: return "chroma resampling filter hint";
	case 141: return "knee function info";
	case 143: return "deinterlaced field identification";
	case 145: return "dependent RAP indication";
	case 146: return "coded region completion";
	case 157: return "regional nesting";
	case 158: return "MCTS extraction info sets";
	case 159: return "MCTS extraction info nesting";
	case 160: return "layers not present";
	case 161: return "inter-layer constrained tile sets";
	case 162: return "BSP nesting";
	case 163: return "BSP initial arrival time";
	case 164: return "sub-bitstream property";
	case 165: return "alpha channel info";
	case 166: return "overlay info";
	case 167: return "temporal MV prediction constraints";
	case 168: return "frame-field info";
	case 176: return "3D reference displays info";
	case 177: return "depth representation info";
	case 178: return "multiview scene info";
	case 179: return "multiview acquisition info";
	case 180: return "multiview view position";
	case 181: return "alternative depth info";
	}
	return nullptr;
}

// -------------------------------------------------------------------------------------------------------------------------
// level limits (H.264 Table A-1, H.265 Table A.8) for the conformance hints

struct AvcLevelLimit { unsigned nLevel; DWORD nMaxMbps, nMaxFs, nMaxDpbMbs; };
static constexpr AvcLevelLimit s_aAvcLevels[] = {
	{ 9, 1485, 99, 396 }, { 10, 1485, 99, 396 }, { 11, 3000, 396, 900 }, { 12, 6000, 396, 2376 }, { 13, 11880, 396, 2376 }, { 20, 11880, 396, 2376 },
	{ 21, 19800, 792, 4752 }, { 22, 20250, 1620, 8100 }, { 30, 40500, 1620, 8100 }, { 31, 108000, 3600, 18000 }, { 32, 216000, 5120, 20480 },
	{ 40, 245760, 8192, 32768 }, { 41, 245760, 8192, 32768 }, { 42, 522240, 8704, 34816 }, { 50, 589824, 22080, 110400 }, { 51, 983040, 36864, 184320 },
	{ 52, 2073600, 36864, 184320 }, { 60, 4177920, 139264, 696320 }, { 61, 8355840, 139264, 696320 }, { 62, 16711680, 139264, 696320 } };
static const AvcLevelLimit* AvcLevel( unsigned nLevel )
{
	for ( const auto& l : s_aAvcLevels )
		if ( l.nLevel == nLevel )
			return &l;
	return nullptr;
}

struct HevcLevelLimit { unsigned nLevel; QWORD nMaxLumaPs; QWORD nMaxLumaSr; };
static constexpr HevcLevelLimit s_aHevcLevels[] = {
	{ 30, 36864, 552960 }, { 60, 122880, 3686400 }, { 63, 245760, 7372800 }, { 90, 552960, 16588800 }, { 93, 983040, 33177600 },
	{ 120, 2228224, 66846720 }, { 123, 2228224, 133693440 }, { 150, 8912896, 267386880 }, { 153, 8912896, 534773760 }, { 156, 8912896, 1069547520 },
	{ 180, 35651584, 1069547520 }, { 183, 35651584, 2139095040 }, { 186, 35651584, 4278190080 } };
static const HevcLevelLimit* HevcLevel( unsigned nLevel )
{
	for ( const auto& l : s_aHevcLevels )
		if ( l.nLevel == nLevel )
			return &l;
	return nullptr;
}

// -------------------------------------------------------------------------------------------------------------------------
// H26xInfo

std::string H26xInfo::ProfileLevel() const
{
	std::string s;
	switch ( eCodec ) {
	case EH26x::Avc: {
		const char* p = AvcProfileName( nProfile, nConstraints );
		s = (p ? std::string( p ) : "profile " + Num( nProfile )) + "@" + AvcLevelName( nLevel, nConstraints, nProfile );
		break; }
	case EH26x::Hevc: {
		const char* p = HevcProfileName( nProfile );
		s = (p ? std::string( p ) : "profile " + Num( nProfile )) + "@" + HevcLevelName( nLevel ) + (bHighTier ? " High tier" : "");
		break; }
	case EH26x::Vvc: {
		const char* p = VvcProfileName( nProfile );
		s = (p ? std::string( p ) : "profile " + Num( nProfile )) + "@" + VvcLevelName( nLevel ) + (bHighTier ? " High tier" : "");
		break; }
	}
	return s;
}

std::string H26xInfo::Short() const
{
	if ( !bSps && !bConfig )
		return std::string();
	std::string s = ProfileLevel();
	if ( nWidth && nHeight )
		s += ", " + Num( nWidth ) + "x" + Num( nHeight );
	const char* c = ChromaFormatName( nChromaFormat );
	s += ", " + (c ? std::string( c ) : "chroma " + Num( nChromaFormat )) + " " + Num( nBitDepthLuma ) + " bit";
	if ( bInterlaced )
		s += ", interlaced";
	if ( nFpsDen )
		s += ", " + FormatFrameRate( nFpsNum, nFpsDen ) + " fps";
	if ( nViews > 1 )
		s += ", " + Num( nViews ) + " views";
	else if ( nLayers > 1 )
		s += ", " + Num( nLayers ) + " layers";
	return s;
}


// -------------------------------------------------------------------------------------------------------------------------
// parameter set structures (only what the analysis and the output need)

struct H26xHrd {
	bool bPresent = false;
	unsigned nCpbCnt = 0;
	QWORD nBitRate = 0, nCpbSize = 0; // first CPB (highest sub-layer), bit/s and bits
	bool bCbr = false;
	unsigned nInitialDelayLen = 24, nCpbRemovalDelayLen = 24, nDpbOutputDelayLen = 24, nTimeOffsetLen = 24;
	bool bSubPic = false;
};

struct H26xVui {
	bool bPresent = false, bTruncated = false;
	bool bAspect = false; unsigned nAspectIdc = 0, nSarW = 0, nSarH = 0;
	bool bOverscan = false, bOverscanAppropriate = false;
	bool bSignal = false; unsigned nVideoFormat = 5; bool bFullRange = false;
	bool bColour = false; unsigned nPrimaries = 2, nTransfer = 2, nMatrix = 2;
	bool bChromaLoc = false; unsigned nLocTop = 0, nLocBottom = 0;
	bool bTiming = false; DWORD nUnitsInTick = 0, nTimeScale = 0; bool bFixedFrameRate = false;
	bool bPocProportional = false; unsigned nTicksPocDiff = 0;
	H26xHrd nal, vcl; bool bHrd = false, bLowDelay = false, bPicStruct = false;
	bool bRestriction = false, bMvOverPic = false; unsigned nMaxReorder = 0, nMaxDecBuf = 0, nMinSpatialSeg = 0;
	bool bNeutralChroma = false, bFieldSeq = false, bFrameFieldInfo = false; // HEVC
	bool bDefaultDisplay = false; unsigned aDisplay[4] = {};                  // HEVC
	bool bProgressive = false, bInterlaced = false, bNonPacked = false, bNonProjected = false; // VVC
};

struct AvcSps {
	bool bValid = false, bSubset = false, bTruncated = false;
	unsigned nId = 0, nProfile = 0, nConstraints = 0, nLevel = 0;
	unsigned nChroma = 1, nDepthY = 8, nDepthC = 8;
	bool bSeparate = false, bLossless = false, bScaling = false;
	unsigned nLog2MaxFrameNum = 4, nPocType = 0, nLog2MaxPocLsb = 4, nPocCycle = 0;
	bool bDeltaPocZero = false;
	int nOffsetNonRef = 0, nOffsetTopToBottom = 0; std::vector<int> vOffsetRefFrame; // pic_order_cnt_type 1
	unsigned nMaxRef = 0; bool bGaps = false;
	unsigned nWidthMbs = 0, nHeightMapUnits = 0;
	bool bFrameMbsOnly = true, bMbaff = false, bDirect8x8 = false, bCrop = false;
	unsigned aCrop[4] = {};
	unsigned nWidth = 0, nHeight = 0, nCodedW = 0, nCodedH = 0;
	H26xVui vui;
	unsigned nViews = 0; std::vector<unsigned> vViewIds; // MVC subset SPS
	bool bSvcExt = false, bMvcExt = false;
};

struct AvcPps {
	bool bValid = false, bTruncated = false;
	unsigned nId = 0, nSpsId = 0;
	bool bCabac = false, bBottomFieldPicOrder = false;
	unsigned nSliceGroups = 1, nSliceGroupMapType = 0, nRefL0 = 1, nRefL1 = 1, nWeightedBipred = 0;
	bool bWeighted = false;
	int nInitQp = 26, nInitQs = 26, nChromaQpOffset = 0, nChromaQpOffset2 = 0;
	bool bDeblockingCtrl = false, bConstrainedIntra = false, bRedundantPicCnt = false;
	bool bExt = false, bTransform8x8 = false, bScaling = false;
};

struct HevcPtl {
	bool bProfile = false;
	unsigned nProfileSpace = 0, nTier = 0, nProfile = 0; DWORD nCompat = 0;
	bool bProgressive = false, bInterlaced = false, bNonPacked = false, bFrameOnly = false;
	unsigned nRextFlags = 0; // max_12bit .. lower_bit_rate (9 bits, MSB first)
	unsigned nLevel = 0;
	unsigned nSubLayers = 0; // max_sub_layers_minus1
	bool aSubProfile[8] = {}, aSubLevel[8] = {};
	unsigned aSubProfileIdc[8] = {}, aSubLevelIdc[8] = {};
};

struct HevcVps {
	bool bValid = false, bTruncated = false;
	unsigned nId = 0, nMaxLayers = 1, nMaxSubLayers = 1;
	bool bBaseInternal = true, bBaseAvailable = true, bTemporalIdNesting = false;
	HevcPtl ptl;
	unsigned nMaxDecBuf = 0, nNumReorder = 0;
	unsigned nLayerSets = 1, nMaxLayerId = 0;
	bool bTiming = false; DWORD nUnitsInTick = 0, nTimeScale = 0; unsigned nHrd = 0;
	bool bExt = false, bExtDecoded = false, bSplitting = false;
	unsigned nScalabilityMask = 0, nNumViews = 1;
	std::vector<unsigned> vLayerIds, vViewIds, vAuxIds, vViewOrder;
};

struct HevcSps {
	bool bValid = false, bTruncated = false;
	unsigned nLayerId = 0, nVpsId = 0, nMaxSubLayers = 1;
	bool bMultiLayerExt = false, bTemporalIdNesting = false;
	HevcPtl ptl;
	unsigned nId = 0, nChroma = 1;
	bool bSeparate = false;
	unsigned nCodedW = 0, nCodedH = 0, nWidth = 0, nHeight = 0;
	bool bConf = false; unsigned aConf[4] = {};
	unsigned nDepthY = 8, nDepthC = 8, nLog2MaxPocLsb = 4;
	unsigned aMaxDecBuf[8] = {}, aNumReorder[8] = {}, aMaxLatency[8] = {}; bool bOrderingAll = false;
	unsigned nLog2MinCb = 3, nLog2Ctb = 4, nLog2MinTb = 2, nLog2MaxTb = 5;
	bool bScaling = false, bAmp = false, bSao = false, bPcm = false, bLongTerm = false, bTmvp = false, bStrongIntra = false;
	unsigned nStRps = 0, nLongTerm = 0;
	H26xVui vui;
	bool bExtPresent = false, bRangeExt = false, bMultilayerExt = false, b3dExt = false, bSccExt = false;
	unsigned nRangeFlags = 0;
	unsigned nCtbsW = 0, nCtbsH = 0;
	bool bRepFormatFromVps = false;
};

struct HevcPps {
	bool bValid = false, bTruncated = false;
	unsigned nId = 0, nSpsId = 0;
	bool bDependentSlices = false, bOutputFlag = false, bSignHiding = false, bCabacInit = false;
	unsigned nExtraBits = 0, nRefL0 = 1, nRefL1 = 1;
	int nInitQp = 26;
	bool bConstrainedIntra = false, bTransformSkip = false, bCuQpDelta = false, bWeighted = false, bWeightedBi = false, bTransquantBypass = false;
	bool bTiles = false, bWpp = false, bUniform = true, bLoopAcrossSlices = false, bDeblockingCtrl = false, bDeblockingOverride = false, bDeblockingDisabled = false;
	unsigned nTileCols = 1, nTileRows = 1;
	bool bScaling = false, bListsMod = false, bSliceHeaderExt = false, bExt = false;
};

struct VvcPtl {
	unsigned nProfile = 0, nTier = 0, nLevel = 0;
	bool bFrameOnly = false, bMultilayer = false, bGci = false, bIntraOnly = false;
	unsigned nMaxBitDepthConstraint = 0, nMaxChromaConstraint = 0;
	unsigned nSubProfiles = 0;
	unsigned aSubLevel[8] = {}; bool aSubLevelPresent[8] = {};
};

// 7.3.10 ref_pic_list_struct(): what the picture and slice headers need of it
struct VvcRpl {
	unsigned nEntries = 0, nLtrp = 0; // num_ref_entries, long term entries (NumLtrpEntries)
	bool bLtrpInHeader = true;        // ltrp_in_header_flag (inferred 1 in picture/slice headers)
};

struct VvcSubpic { unsigned nX = 0, nY = 0, nW = 0, nH = 0; }; // in CTUs

struct VvcSps {
	bool bValid = false, bTruncated = false, bComplete = false;
	unsigned nId = 0, nVpsId = 0, nMaxSubLayers = 1, nChroma = 1, nLog2Ctb = 5;
	bool bPtl = false; VvcPtl ptl;
	bool bGdr = false, bRpr = false, bResChange = false;
	unsigned nMaxW = 0, nMaxH = 0, nWidth = 0, nHeight = 0;
	bool bConf = false; unsigned aConf[4] = {};
	bool bSubpic = false; unsigned nSubpics = 1;
	bool bSubpicIndependent = true, bSubpicSameSize = false, bSubpicIdExplicit = false, bSubpicIdInSps = false;
	unsigned nSubpicIdLen = 0;
	std::vector<VvcSubpic> vSubpics;    // layout (sps_subpic_info_present_flag 1)
	std::vector<unsigned> vSubpicIds;   // sps_subpic_id
	// what the picture header and the slice header need (7.3.2.8, 7.3.7)
	bool bPocMsbCycle = false; unsigned nPocMsbCycleLen = 0, nExtraPhBits = 0, nExtraShBits = 0;
	bool bPartitionOverride = false, bDualTree = false, bAlf = false, bCcAlf = false, bLmcs = false, bScaling = false;
	bool bVirtualBoundaries = false, bVirtualBoundariesInSps = false, bWeighted = false, bWeightedBi = false, bLongTerm = false, bInterLayer = false;
	unsigned aNumRpl[2] = {};
	std::vector<VvcRpl> vRpl[2];
	bool bTmvp = false, bMmvdFullpel = false, bBdofInPh = false, bDmvrInPh = false, bProfInPh = false, bSao = false, bJointCbCr = false;
	unsigned nDepth = 8, nLog2MaxPocLsb = 4;
	bool bWpp = false, bEntryPoints = false;
	unsigned nMaxDecBuf = 0, nNumReorder = 0;
	bool bTimingHrd = false; DWORD nUnitsInTick = 0, nTimeScale = 0; unsigned nElementalDuration = 0; H26xHrd hrd;
	bool bFieldSeq = false;
	H26xVui vui;
	std::string sTools;
	bool bExtension = false;
};

struct VvcPps {
	bool bValid = false, bTruncated = false, bComplete = false;
	unsigned nId = 0, nSpsId = 0, nWidth = 0, nHeight = 0;
	bool bMixedNalTypes = false, bConf = false, bScalingWindow = false, bOutputFlag = false, bNoPicPartition = false;
	unsigned aConf[4] = {};
	// subpicture ids
	bool bSubpicIdMapping = false; unsigned nSubpics = 1, nSubpicIdLen = 0; std::vector<unsigned> vSubpicIds;
	// tiles and slices (6.5.1)
	unsigned nLog2Ctu = 0;                       // 0: not signalled (no_pic_partition)
	std::vector<unsigned> vColW, vRowH;          // tile columns/rows in CTUs
	bool bRectSlice = true, bSingleSlicePerSubpic = false, bLoopAcrossTiles = false, bLoopAcrossSlices = false;
	unsigned nSlices = 1;                        // pps_num_slices_in_pic_minus1 + 1 (rectangular slices)
	std::vector<std::pair<unsigned, unsigned>> vSliceCtu; // top left CTU (x, y) of each rectangular slice
	bool bPartitionComplete = true;              // the slice layout could be derived
	// what the picture header and the slice header need
	bool bCabacInit = false, bRpl1IdxPresent = false, bWeighted = false, bWeightedBi = false, bWraparound = false;
	unsigned aNumRefIdxDefault[2] = { 1, 1 };
	int nInitQp = 26;
	bool bCuQpDelta = false, bChromaToolOffsets = false, bCuChromaQpOffsetList = false;
	bool bDbfControl = false, bDbfOverride = false, bDbfDisabled = false, bDbfInPh = false;
	bool bRplInPh = false, bSaoInPh = false, bAlfInPh = false, bWpInPh = false, bQpDeltaInPh = false;
	bool bPhExtension = false, bShExtension = false;
	unsigned Tiles() const { return (unsigned)std::max<size_t>( 1, vColW.size() * vRowH.size() ); }
};

// 7.3.2.6 adaptation_parameter_set_rbsp(): type and id
struct VvcApsKey { unsigned nType = 0, nId = 0; auto operator<=>( const VvcApsKey& ) const = default; };

struct VvcVps {
	bool bValid = false, bTruncated = false;
	unsigned nId = 0, nMaxLayers = 1, nMaxSubLayers = 1;
	bool bAllIndependent = true;
	std::vector<unsigned> vLayerIds;
};

// -------------------------------------------------------------------------------------------------------------------------
// HRD and VUI

// H.264 E.1.2 hrd_parameters()
static void ParseAvcHrd( CBitReader& br, H26xHrd& h )
{
	h.bPresent = true;
	h.nCpbCnt = UEc( br, 31 ) + 1;
	const unsigned nBrScale = br.Bits( 4 ), nCpbScale = br.Bits( 4 );
	for ( unsigned i = 0; i < h.nCpbCnt && !br.Overrun(); ++i ) {
		const QWORD nBr = ((QWORD)br.UE() + 1) << (6 + nBrScale);
		const QWORD nCpb = ((QWORD)br.UE() + 1) << (4 + nCpbScale);
		const bool bCbr = br.Bit();
		if ( i == 0 ) {
			h.nBitRate = nBr;
			h.nCpbSize = nCpb;
			h.bCbr = bCbr;
		}
	}
	h.nInitialDelayLen = br.Bits( 5 ) + 1;
	h.nCpbRemovalDelayLen = br.Bits( 5 ) + 1;
	h.nDpbOutputDelayLen = br.Bits( 5 ) + 1;
	h.nTimeOffsetLen = br.Bits( 5 );
}

// H.264 E.1.1 vui_parameters()
static void ParseAvcVui( CBitReader& br, H26xVui& v )
{
	v.bPresent = true;
	v.bAspect = br.Bit();
	if ( v.bAspect ) {
		v.nAspectIdc = br.Bits( 8 );
		if ( v.nAspectIdc == 255 ) {
			v.nSarW = br.Bits( 16 );
			v.nSarH = br.Bits( 16 );
		} else
			AspectRatioIdcSar( v.nAspectIdc, v.nSarW, v.nSarH );
	}
	v.bOverscan = br.Bit();
	if ( v.bOverscan )
		v.bOverscanAppropriate = br.Bit();
	v.bSignal = br.Bit();
	if ( v.bSignal ) {
		v.nVideoFormat = br.Bits( 3 );
		v.bFullRange = br.Bit();
		v.bColour = br.Bit();
		if ( v.bColour ) {
			v.nPrimaries = br.Bits( 8 );
			v.nTransfer = br.Bits( 8 );
			v.nMatrix = br.Bits( 8 );
		}
	}
	v.bChromaLoc = br.Bit();
	if ( v.bChromaLoc ) {
		v.nLocTop = UEc( br, 1000 );
		v.nLocBottom = UEc( br, 1000 );
	}
	v.bTiming = br.Bit();
	if ( v.bTiming ) {
		v.nUnitsInTick = br.Bits( 32 );
		v.nTimeScale = br.Bits( 32 );
		v.bFixedFrameRate = br.Bit();
	}
	if ( br.Bit() )
		ParseAvcHrd( br, v.nal );
	if ( br.Bit() )
		ParseAvcHrd( br, v.vcl );
	v.bHrd = v.nal.bPresent || v.vcl.bPresent;
	if ( v.bHrd )
		v.bLowDelay = br.Bit();
	v.bPicStruct = br.Bit();
	v.bRestriction = br.Bit();
	if ( v.bRestriction ) {
		v.bMvOverPic = br.Bit();
		br.UE(); // max_bytes_per_pic_denom
		br.UE(); // max_bits_per_mb_denom
		br.UE(); // log2_max_mv_length_horizontal
		br.UE(); // log2_max_mv_length_vertical
		v.nMaxReorder = UEc( br, 100000 );
		v.nMaxDecBuf = UEc( br, 100000 );
	}
	if ( br.Overrun() )
		v.bTruncated = true;
}

// H.265 E.2.3 sub_layer_hrd_parameters() / E.2.2 hrd_parameters()
static void ParseHevcHrd( CBitReader& br, bool bCommon, unsigned nMaxSubLayersMinus1, H26xVui& v )
{
	bool bNal = false, bVcl = false, bSubPic = false;
	unsigned nBrScale = 0, nCpbScale = 0, nInit = 24, nRemoval = 24, nOutput = 24;
	if ( bCommon ) {
		bNal = br.Bit();
		bVcl = br.Bit();
		if ( bNal || bVcl ) {
			bSubPic = br.Bit();
			if ( bSubPic ) {
				br.Bits( 8 ); // tick_divisor_minus2
				br.Bits( 5 ); // du_cpb_removal_delay_increment_length_minus1
				br.Bits( 1 ); // sub_pic_cpb_params_in_pic_timing_sei_flag
				br.Bits( 5 ); // dpb_output_delay_du_length_minus1
			}
			nBrScale = br.Bits( 4 );
			nCpbScale = br.Bits( 4 );
			if ( bSubPic )
				br.Bits( 4 ); // cpb_size_du_scale
			nInit = br.Bits( 5 ) + 1;
			nRemoval = br.Bits( 5 ) + 1;
			nOutput = br.Bits( 5 ) + 1;
		}
	}
	H26xHrd* aHrd[2] = { bNal ? &v.nal : nullptr, bVcl ? &v.vcl : nullptr };
	for ( H26xHrd* h : aHrd ) {
		if ( !h )
			continue;
		h->bPresent = true;
		h->bSubPic = bSubPic;
		h->nInitialDelayLen = nInit;
		h->nCpbRemovalDelayLen = nRemoval;
		h->nDpbOutputDelayLen = nOutput;
	}
	for ( unsigned i = 0; i <= nMaxSubLayersMinus1 && i < 8 && !br.Overrun(); ++i ) {
		const bool bFixedGeneral = br.Bit();
		bool bFixedCvs = true, bLowDelay = false;
		if ( !bFixedGeneral )
			bFixedCvs = br.Bit();
		if ( bFixedCvs )
			br.UE(); // elemental_duration_in_tc_minus1
		else
			bLowDelay = br.Bit();
		unsigned nCpbCnt = 1;
		if ( !bLowDelay )
			nCpbCnt = UEc( br, 31 ) + 1;
		if ( i == nMaxSubLayersMinus1 ) {
			v.bFixedFrameRate = bFixedCvs;
			v.bLowDelay = bLowDelay;
		}
		for ( H26xHrd* h : aHrd ) {
			if ( !h )
				continue;
			for ( unsigned j = 0; j < nCpbCnt && !br.Overrun(); ++j ) {
				const QWORD nBr = ((QWORD)br.UE() + 1) << (6 + nBrScale);
				const QWORD nCpb = ((QWORD)br.UE() + 1) << (4 + nCpbScale);
				if ( bSubPic ) {
					br.UE(); // cpb_size_du_value_minus1
					br.UE(); // bit_rate_du_value_minus1
				}
				const bool bCbr = br.Bit();
				if ( j == 0 && i == nMaxSubLayersMinus1 ) {
					h->nCpbCnt = nCpbCnt;
					h->nBitRate = nBr;
					h->nCpbSize = nCpb;
					h->bCbr = bCbr;
				}
			}
		}
	}
	v.bHrd = v.nal.bPresent || v.vcl.bPresent;
}

// H.265 E.2.1 vui_parameters()
static void ParseHevcVui( CBitReader& br, unsigned nMaxSubLayersMinus1, H26xVui& v )
{
	v.bPresent = true;
	v.bAspect = br.Bit();
	if ( v.bAspect ) {
		v.nAspectIdc = br.Bits( 8 );
		if ( v.nAspectIdc == 255 ) {
			v.nSarW = br.Bits( 16 );
			v.nSarH = br.Bits( 16 );
		} else
			AspectRatioIdcSar( v.nAspectIdc, v.nSarW, v.nSarH );
	}
	v.bOverscan = br.Bit();
	if ( v.bOverscan )
		v.bOverscanAppropriate = br.Bit();
	v.bSignal = br.Bit();
	if ( v.bSignal ) {
		v.nVideoFormat = br.Bits( 3 );
		v.bFullRange = br.Bit();
		v.bColour = br.Bit();
		if ( v.bColour ) {
			v.nPrimaries = br.Bits( 8 );
			v.nTransfer = br.Bits( 8 );
			v.nMatrix = br.Bits( 8 );
		}
	}
	v.bChromaLoc = br.Bit();
	if ( v.bChromaLoc ) {
		v.nLocTop = UEc( br, 1000 );
		v.nLocBottom = UEc( br, 1000 );
	}
	v.bNeutralChroma = br.Bit();
	v.bFieldSeq = br.Bit();
	v.bFrameFieldInfo = br.Bit();
	v.bDefaultDisplay = br.Bit();
	if ( v.bDefaultDisplay )
		for ( unsigned& n : v.aDisplay )
			n = UEc( br, 0xFFFFFF );
	v.bTiming = br.Bit();
	if ( v.bTiming ) {
		v.nUnitsInTick = br.Bits( 32 );
		v.nTimeScale = br.Bits( 32 );
		v.bPocProportional = br.Bit();
		if ( v.bPocProportional )
			v.nTicksPocDiff = UEc( br, 0xFFFFFFF ) + 1;
		if ( br.Bit() ) // vui_hrd_parameters_present_flag
			ParseHevcHrd( br, true, nMaxSubLayersMinus1, v );
	}
	v.bRestriction = br.Bit();
	if ( v.bRestriction ) {
		br.Bits( 1 ); // tiles_fixed_structure_flag
		v.bMvOverPic = br.Bit();
		br.Bits( 1 ); // restricted_ref_pic_lists_flag
		v.nMinSpatialSeg = UEc( br, 0xFFFF );
		br.UE(); // max_bytes_per_pic_denom
		br.UE(); // max_bits_per_min_cu_denom
		br.UE(); // log2_max_mv_length_horizontal
		br.UE(); // log2_max_mv_length_vertical
	}
	if ( br.Overrun() )
		v.bTruncated = true;
}

// H.266 D.? vui_parameters() (in vui_payload)
static void ParseVvcVui( CBitReader& br, unsigned nChroma, H26xVui& v )
{
	v.bPresent = true;
	v.bProgressive = br.Bit();
	v.bInterlaced = br.Bit();
	v.bNonPacked = br.Bit();
	v.bNonProjected = br.Bit();
	v.bAspect = br.Bit();
	if ( v.bAspect ) {
		br.Bits( 1 ); // vui_aspect_ratio_constant_flag
		v.nAspectIdc = br.Bits( 8 );
		if ( v.nAspectIdc == 255 ) {
			v.nSarW = br.Bits( 16 );
			v.nSarH = br.Bits( 16 );
		} else
			AspectRatioIdcSar( v.nAspectIdc, v.nSarW, v.nSarH );
	}
	v.bOverscan = br.Bit();
	if ( v.bOverscan )
		v.bOverscanAppropriate = br.Bit();
	v.bColour = br.Bit();
	if ( v.bColour ) {
		v.bSignal = true;
		v.nPrimaries = br.Bits( 8 );
		v.nTransfer = br.Bits( 8 );
		v.nMatrix = br.Bits( 8 );
		v.bFullRange = br.Bit();
	}
	v.bChromaLoc = br.Bit();
	if ( v.bChromaLoc && nChroma == 1 ) {
		if ( v.bProgressive && !v.bInterlaced )
			v.nLocTop = v.nLocBottom = UEc( br, 1000 );
		else {
			v.nLocTop = UEc( br, 1000 );
			v.nLocBottom = UEc( br, 1000 );
		}
	}
	if ( br.Overrun() )
		v.bTruncated = true;
}

static std::string HrdText( const char* sName, const H26xHrd& h )
{
	std::string s = std::string( sName ) + " HRD: " + Num( h.nCpbCnt ) + " CPB, bit rate " + Num( h.nBitRate ) + " bit/s, CPB size " + Num( h.nCpbSize ) + " bits, "
		+ (h.bCbr ? "CBR" : "VBR");
	if ( h.bSubPic )
		s += ", sub-picture parameters";
	return s;
}

// frame rate of the timing info: H.264 time_scale / (2 * num_units_in_tick) (field based ticks), HEVC/VVC time_scale / num_units_in_tick
static bool TimingFps( EH26x e, DWORD nUnits, DWORD nScale, QWORD& nNum, QWORD& nDen )
{
	if ( nUnits == 0 || nScale == 0 )
		return false;
	nNum = nScale;
	nDen = (QWORD)nUnits * (e == EH26x::Avc ? 2 : 1);
	ReduceRatio( nNum, nDen );
	return true;
}

static void VuiOutput( EH26x e, const H26xVui& v, unsigned nWidth, unsigned nHeight, CCodecOutput& out )
{
	out.Begin( 3, "VUI" );
	if ( e == EH26x::Vvc )
		out.Value( 3, "progressive_source " + Flag( v.bProgressive ) + ", interlaced_source " + Flag( v.bInterlaced ) + ", non_packed_constraint " + Flag( v.bNonPacked )
			+ ", non_projected_constraint " + Flag( v.bNonProjected ) );
	if ( v.bAspect )
		out.Value( 3, AspectRatioIdc( v.nAspectIdc, v.nSarW, v.nSarH ) + (nWidth && nHeight && v.nSarW && v.nSarH ? " -> " + FormatAspect( nWidth, nHeight, v.nSarW, v.nSarH ) : std::string()) );
	else
		out.Value( 3, "aspect ratio: not signalled" );
	if ( v.bOverscan )
		out.Value( 3, "overscan_appropriate_flag " + Flag( v.bOverscanAppropriate ) );
	if ( e != EH26x::Vvc && v.bSignal ) {
		const char* f = VideoFormatName( v.nVideoFormat );
		out.Value( 3, "video_signal_type: video_format " + Named( v.nVideoFormat, f ) + ", video_full_range_flag " + Flag( v.bFullRange )
			+ (v.bColour ? ", " + ColourDescription( v.nPrimaries, v.nTransfer, v.nMatrix ) : std::string( ", no colour description" )) );
	} else if ( e == EH26x::Vvc && v.bColour )
		out.Value( 3, "colour description: " + ColourDescription( v.nPrimaries, v.nTransfer, v.nMatrix ) + ", full range " + Flag( v.bFullRange ) );
	if ( v.bChromaLoc )
		out.Value( 3, "chroma_sample_loc_type top " + ChromaSampleLoc( v.nLocTop ) + ", bottom " + ChromaSampleLoc( v.nLocBottom ) );
	if ( e == EH26x::Hevc && (v.bNeutralChroma || v.bFieldSeq || v.bFrameFieldInfo) )
		out.Value( 3, "neutral_chroma_indication " + Flag( v.bNeutralChroma ) + ", field_seq_flag " + Flag( v.bFieldSeq ) + ", frame_field_info_present " + Flag( v.bFrameFieldInfo ) );
	if ( v.bDefaultDisplay )
		out.Value( 3, "default display window: left " + Num( v.aDisplay[0] ) + ", right " + Num( v.aDisplay[1] ) + ", top " + Num( v.aDisplay[2] ) + ", bottom " + Num( v.aDisplay[3] ) );
	if ( v.bTiming ) {
		QWORD n = 0, d = 0;
		std::string s = "timing: num_units_in_tick " + Num( v.nUnitsInTick ) + ", time_scale " + Num( v.nTimeScale );
		if ( e == EH26x::Avc )
			s += ", fixed_frame_rate_flag " + Flag( v.bFixedFrameRate );
		if ( v.bPocProportional )
			s += ", poc_proportional_to_timing (ticks per POC " + Num( v.nTicksPocDiff ) + ")";
		if ( TimingFps( e, v.nUnitsInTick, v.nTimeScale, n, d ) )
			s += " -> " + FormatFrameRate( n, d ) + " fps" + (e == EH26x::Hevc && v.bFieldSeq ? " (fields)" : "");
		else
			s += " (invalid)";
		out.Value( 3, s );
	}
	if ( v.nal.bPresent )
		out.Value( 3, HrdText( "NAL", v.nal ) );
	if ( v.vcl.bPresent )
		out.Value( 3, HrdText( "VCL", v.vcl ) );
	if ( v.bHrd )
		out.Value( 3, "low_delay_hrd_flag " + Flag( v.bLowDelay ) + (e == EH26x::Hevc ? ", fixed picture rate " + Flag( v.bFixedFrameRate ) : std::string()) );
	if ( e == EH26x::Avc )
		out.Value( 3, "pic_struct_present_flag " + Flag( v.bPicStruct ) );
	if ( v.bRestriction ) {
		if ( e == EH26x::Avc )
			out.Value( 3, "bitstream restriction: max_num_reorder_frames " + Num( v.nMaxReorder ) + (v.nMaxReorder ? " (B-frames/reordering)" : " (no reordering)")
				+ ", max_dec_frame_buffering " + Num( v.nMaxDecBuf ) + ", motion_vectors_over_pic_boundaries " + Flag( v.bMvOverPic ) );
		else
			out.Value( 3, "bitstream restriction: min_spatial_segmentation_idc " + Num( v.nMinSpatialSeg ) + ", motion_vectors_over_pic_boundaries " + Flag( v.bMvOverPic ) );
	}
	if ( v.bTruncated )
		out.Alert( ESeverity::Warning, "VUI truncated or invalid!" );
	out.End();
}

// -------------------------------------------------------------------------------------------------------------------------
// H.264 SPS / subset SPS / PPS

static void SkipAvcScalingList( CBitReader& br, int nSize )
{
	int nLast = 8, nNext = 8;
	for ( int j = 0; j < nSize && !br.Overrun(); ++j ) {
		if ( nNext != 0 )
			nNext = ((nLast + br.SE()) % 256 + 256) % 256;
		nLast = (nNext == 0 ? nLast : nNext);
	}
}

// 7.3.2.1.1 seq_parameter_set_data()
static void ParseAvcSpsData( CBitReader& br, AvcSps& s )
{
	s.nProfile = br.Bits( 8 );
	s.nConstraints = br.Bits( 8 );
	s.nLevel = br.Bits( 8 );
	s.nId = UEc( br, 1000 );
	if ( AvcHighProfileSyntax( s.nProfile ) ) {
		s.nChroma = UEc( br, 1000 );
		if ( s.nChroma == 3 )
			s.bSeparate = br.Bit();
		s.nDepthY = UEc( br, 1000 ) + 8;
		s.nDepthC = UEc( br, 1000 ) + 8;
		s.bLossless = br.Bit();
		s.bScaling = br.Bit();
		if ( s.bScaling )
			for ( int i = 0; i < (s.nChroma != 3 ? 8 : 12) && !br.Overrun(); ++i )
				if ( br.Bit() )
					SkipAvcScalingList( br, i < 6 ? 16 : 64 );
	}
	s.nLog2MaxFrameNum = UEc( br, 1000 ) + 4;
	s.nPocType = UEc( br, 1000 );
	if ( s.nPocType == 0 )
		s.nLog2MaxPocLsb = UEc( br, 1000 ) + 4;
	else if ( s.nPocType == 1 ) {
		s.bDeltaPocZero = br.Bit();
		s.nOffsetNonRef = br.SE();
		s.nOffsetTopToBottom = br.SE();
		s.nPocCycle = UEc( br, 255 );
		for ( unsigned i = 0; i < s.nPocCycle && !br.Overrun(); ++i )
			s.vOffsetRefFrame.push_back( br.SE() );
	}
	s.nMaxRef = UEc( br, 1000 );
	s.bGaps = br.Bit();
	s.nWidthMbs = UEc( br, 0xFFFF ) + 1;
	s.nHeightMapUnits = UEc( br, 0xFFFF ) + 1;
	s.bFrameMbsOnly = br.Bit();
	if ( !s.bFrameMbsOnly )
		s.bMbaff = br.Bit();
	s.bDirect8x8 = br.Bit();
	s.bCrop = br.Bit();
	if ( s.bCrop )
		for ( unsigned& n : s.aCrop )
			n = UEc( br, 0xFFFFF );
	const bool bVui = br.Bit();
	if ( br.Overrun() ) {
		s.bTruncated = true;
		return;
	}
	const unsigned nArrayType = s.bSeparate ? 0 : s.nChroma;
	const QWORD nCropX = (nArrayType == 1 || nArrayType == 2) ? 2 : 1;
	const QWORD nCropY = (nArrayType == 1 ? 2 : 1) * (s.bFrameMbsOnly ? 1 : 2);
	const QWORD w = (QWORD)s.nWidthMbs * 16, h = (QWORD)s.nHeightMapUnits * 16 * (s.bFrameMbsOnly ? 1 : 2);
	const QWORD cx = nCropX * ((QWORD)s.aCrop[0] + s.aCrop[1]), cy = nCropY * ((QWORD)s.aCrop[2] + s.aCrop[3]);
	s.nCodedW = (unsigned)w;
	s.nCodedH = (unsigned)h;
	s.nWidth = (unsigned)(cx < w ? w - cx : 0);
	s.nHeight = (unsigned)(cy < h ? h - cy : 0);
	s.bValid = true;
	if ( bVui )
		ParseAvcVui( br, s.vui );
}

// 7.3.2.1.3 subset_seq_parameter_set_rbsp(): seq_parameter_set_data() + SVC/MVC extension (views only)
static void ParseAvcSubsetSps( CBitReader& br, AvcSps& s )
{
	s.bSubset = true;
	ParseAvcSpsData( br, s );
	if ( !s.bValid || s.vui.bTruncated )
		return;
	if ( s.nProfile == 83 || s.nProfile == 86 ) {
		s.bSvcExt = true; // seq_parameter_set_svc_extension() not decoded
		return;
	}
	if ( s.nProfile == 118 || s.nProfile == 128 || s.nProfile == 134 ) {
		if ( !br.Bit() ) // bit_equal_to_one
			return;
		s.bMvcExt = true;
		s.nViews = UEc( br, 1023 ) + 1;
		for ( unsigned i = 0; i < s.nViews && !br.Overrun(); ++i ) {
			const unsigned nViewId = UEc( br, 1023 );
			if ( s.vViewIds.size() < 16 )
				s.vViewIds.push_back( nViewId );
		}
		if ( br.Overrun() )
			s.bTruncated = true;
	}
}

static std::string AvcSpsHead( const AvcSps& s )
{
	const char* p = AvcProfileName( s.nProfile, s.nConstraints );
	std::string t = (s.bSubset ? "Subset SPS id " : "SPS id ") + Num( s.nId ) + ": " + (p ? std::string( p ) : "profile " + Num( s.nProfile )) + "@"
		+ AvcLevelName( s.nLevel, s.nConstraints, s.nProfile );
	if ( !s.bValid )
		return t;
	const char* c = ChromaFormatName( s.nChroma );
	t += ", " + Num( s.nWidth ) + "x" + Num( s.nHeight ) + ", " + (c ? std::string( c ) : "chroma " + Num( s.nChroma )) + " " + Num( s.nDepthY ) + " bit";
	t += s.bFrameMbsOnly ? ", progressive" : s.bMbaff ? ", interlaced (MBAFF/PAFF)" : ", interlaced (field pictures)";
	QWORD n = 0, d = 0;
	if ( s.vui.bTiming && TimingFps( EH26x::Avc, s.vui.nUnitsInTick, s.vui.nTimeScale, n, d ) )
		t += ", " + FormatFrameRate( n, d ) + " fps";
	if ( s.nViews > 1 )
		t += ", " + Num( s.nViews ) + " views";
	return t;
}

static void AvcSpsOutput( const AvcSps& s, CCodecOutput& out )
{
	out.Begin( 2, AvcSpsHead( s ) );
	const char* p = AvcProfileName( s.nProfile, s.nConstraints );
	std::string sFlags;
	for ( int i = 0; i < 6; ++i )
		sFlags += (s.nConstraints & (0x80 >> i)) ? "1" : "0";
	out.Value( 3, "profile_idc " + Named( s.nProfile, p ) + ", constraint_set0..5 flags " + sFlags + " (" + Hex( s.nConstraints, 2 ) + "), level_idc " + Num( s.nLevel )
		+ " (" + AvcLevelName( s.nLevel, s.nConstraints, s.nProfile ) + ")" );
	if ( !p )
		out.Alert( ESeverity::Warning, "Unknown profile_idc " + Num( s.nProfile ) + "!" );
	if ( !s.bValid ) {
		out.Alert( ESeverity::Warning, "SPS truncated or invalid!" );
		out.End();
		return;
	}
	const char* c = ChromaFormatName( s.nChroma );
	out.Value( 3, "chroma_format_idc " + Named( s.nChroma, c ) + (s.bSeparate ? " (separate colour planes)" : "") + ", bit depth luma " + Num( s.nDepthY )
		+ ", chroma " + Num( s.nDepthC ) + (s.bLossless ? ", qpprime_y_zero_transform_bypass (lossless possible)" : "") + ", scaling matrices "
		+ (s.bScaling ? "present" : "not present") );
	if ( s.nChroma > 3 || s.nDepthY > 14 || s.nDepthC > 14 )
		out.Alert( ESeverity::Warning, "Invalid chroma format or bit depth!" );
	std::string sSize = "coded size " + Num( s.nCodedW ) + "x" + Num( s.nCodedH ) + " (" + Num( s.nWidthMbs ) + "x" + Num( s.nHeightMapUnits )
		+ (s.bFrameMbsOnly ? " macroblocks)" : " map units)");
	if ( s.bCrop )
		sSize += ", frame cropping left " + Num( s.aCrop[0] ) + ", right " + Num( s.aCrop[1] ) + ", top " + Num( s.aCrop[2] ) + ", bottom " + Num( s.aCrop[3] )
			+ " -> display size " + Num( s.nWidth ) + "x" + Num( s.nHeight );
	out.Value( 3, sSize );
	if ( s.nWidth == 0 || s.nHeight == 0 )
		out.Alert( ESeverity::Warning, "Cropping exceeds the coded size!" );
	out.Value( 3, "frame_mbs_only_flag " + Flag( s.bFrameMbsOnly ) + (s.bFrameMbsOnly ? std::string( " (progressive frames only)" ) : ", mb_adaptive_frame_field_flag "
		+ Flag( s.bMbaff ) + (s.bMbaff ? " (interlaced: MBAFF frames and/or field pictures (PAFF))" : " (interlaced: field pictures (PAFF) or progressive frames)"))
		+ ", direct_8x8_inference_flag " + Flag( s.bDirect8x8 ) );
	out.Value( 3, "max_num_ref_frames " + Num( s.nMaxRef ) + ", gaps_in_frame_num_allowed " + Flag( s.bGaps ) + ", log2_max_frame_num " + Num( s.nLog2MaxFrameNum )
		+ ", pic_order_cnt_type " + Num( s.nPocType ) + (s.nPocType == 0 ? " (log2_max_pic_order_cnt_lsb " + Num( s.nLog2MaxPocLsb ) + ")"
		: s.nPocType == 1 ? " (" + Num( s.nPocCycle ) + " ref frames in the POC cycle, delta_pic_order_always_zero " + Flag( s.bDeltaPocZero ) + ")"
		: s.nPocType == 2 ? std::string( " (output order = decoding order, no B-frame reordering)" ) : std::string()) );
	if ( s.nLog2MaxFrameNum > 16 || s.nPocType > 2 || (s.nPocType == 0 && s.nLog2MaxPocLsb > 16) )
		out.Alert( ESeverity::Warning, "Invalid log2_max_frame_num, pic_order_cnt_type or log2_max_pic_order_cnt_lsb!" );
	if ( s.bMvcExt ) {
		std::string v;
		for ( const unsigned n : s.vViewIds )
			Append( v, Num( n ) );
		out.Value( 3, "MVC extension: " + Num( s.nViews ) + " views, view_id " + v + (s.nViews > s.vViewIds.size() ? ", ..." : "") );
	} else if ( s.bSvcExt )
		out.Value( 3, "SVC extension (not decoded)" );
	if ( s.vui.bPresent )
		VuiOutput( EH26x::Avc, s.vui, s.nWidth, s.nHeight, out );
	else
		out.Value( 3, "VUI: not present" );
	if ( s.bTruncated )
		out.Alert( ESeverity::Warning, "SPS extension truncated!" );
	out.End();
}

// 7.3.2.2 pic_parameter_set_rbsp(), the SPS is needed for the scaling lists (nullptr: chroma 4:2:0 assumed)
static void ParseAvcPps( CBitReader& br, AvcPps& p, const AvcSps* pSps )
{
	p.nId = UEc( br, 1000 );
	p.nSpsId = UEc( br, 1000 );
	p.bCabac = br.Bit();
	p.bBottomFieldPicOrder = br.Bit();
	p.nSliceGroups = UEc( br, 1000 ) + 1;
	if ( p.nSliceGroups > 1 ) {
		p.nSliceGroupMapType = UEc( br, 1000 );
		if ( p.nSliceGroupMapType == 0 )
			for ( unsigned i = 0; i < p.nSliceGroups && i < 8 && !br.Overrun(); ++i )
				br.UE(); // run_length_minus1
		else if ( p.nSliceGroupMapType == 2 )
			for ( unsigned i = 0; i + 1 < p.nSliceGroups && i < 8 && !br.Overrun(); ++i ) {
				br.UE(); // top_left
				br.UE(); // bottom_right
			}
		else if ( p.nSliceGroupMapType >= 3 && p.nSliceGroupMapType <= 5 ) {
			br.Bits( 1 ); // slice_group_change_direction_flag
			br.UE(); // slice_group_change_rate_minus1
		} else if ( p.nSliceGroupMapType == 6 ) {
			const unsigned nUnits = UEc( br, 139264 ) + 1;
			unsigned nBits = 0;
			while ( (1u << nBits) < p.nSliceGroups && nBits < 31 )
				++nBits;
			br.Skip( (QWORD)nUnits * nBits );
		}
	}
	p.nRefL0 = UEc( br, 1000 ) + 1;
	p.nRefL1 = UEc( br, 1000 ) + 1;
	p.bWeighted = br.Bit();
	p.nWeightedBipred = br.Bits( 2 );
	p.nInitQp = 26 + br.SE();
	p.nInitQs = 26 + br.SE();
	p.nChromaQpOffset = br.SE();
	p.nChromaQpOffset2 = p.nChromaQpOffset;
	p.bDeblockingCtrl = br.Bit();
	p.bConstrainedIntra = br.Bit();
	p.bRedundantPicCnt = br.Bit();
	if ( br.Overrun() ) {
		p.bTruncated = true;
		return;
	}
	p.bValid = true;
	if ( br.MoreRbspData() ) {
		p.bExt = true;
		p.bTransform8x8 = br.Bit();
		p.bScaling = br.Bit();
		if ( p.bScaling ) {
			const unsigned nChroma = pSps ? pSps->nChroma : 1;
			const int nLists = 6 + ((nChroma != 3) ? 2 : 6) * (p.bTransform8x8 ? 1 : 0);
			for ( int i = 0; i < nLists && !br.Overrun(); ++i )
				if ( br.Bit() )
					SkipAvcScalingList( br, i < 6 ? 16 : 64 );
		}
		p.nChromaQpOffset2 = br.SE();
		if ( br.Overrun() )
			p.bTruncated = true;
	}
}

static std::string AvcPpsHead( const AvcPps& p )
{
	std::string s = "PPS id " + Num( p.nId ) + " (SPS " + Num( p.nSpsId ) + "): " + (p.bCabac ? "CABAC" : "CAVLC");
	if ( p.bTransform8x8 )
		s += ", 8x8 transform";
	if ( p.bWeighted || p.nWeightedBipred )
		s += ", weighted prediction P " + Flag( p.bWeighted ) + "/B " + Num( p.nWeightedBipred );
	if ( p.nSliceGroups > 1 )
		s += ", " + Num( p.nSliceGroups ) + " slice groups (FMO)";
	s += ", init QP " + SNum( p.nInitQp );
	return s;
}

static void AvcPpsOutput( const AvcPps& p, CCodecOutput& out )
{
	out.Begin( 2, AvcPpsHead( p ) );
	if ( !p.bValid ) {
		out.Alert( ESeverity::Warning, "PPS truncated or invalid!" );
		out.End();
		return;
	}
	static constexpr const char* s_aMap[] = { "interleaved", "dispersed", "foreground with left-over", "box-out", "raster scan", "wipe", "explicit" };
	out.Value( 3, "entropy_coding_mode_flag " + Flag( p.bCabac ) + (p.bCabac ? " (CABAC)" : " (CAVLC)") + ", bottom_field_pic_order_in_frame_present " + Flag( p.bBottomFieldPicOrder )
		+ ", num_slice_groups " + Num( p.nSliceGroups ) + (p.nSliceGroups > 1 ? " (map type " + Named( p.nSliceGroupMapType, p.nSliceGroupMapType < 7 ? s_aMap[p.nSliceGroupMapType] : nullptr ) + ")" : std::string()) );
	out.Value( 3, "num_ref_idx_default_active l0 " + Num( p.nRefL0 ) + ", l1 " + Num( p.nRefL1 ) + ", weighted_pred_flag " + Flag( p.bWeighted ) + ", weighted_bipred_idc " + Num( p.nWeightedBipred )
		+ (p.nWeightedBipred == 1 ? " (explicit)" : p.nWeightedBipred == 2 ? " (implicit)" : "") );
	out.Value( 3, "pic_init_qp " + SNum( p.nInitQp ) + ", pic_init_qs " + SNum( p.nInitQs ) + ", chroma_qp_index_offset " + SNum( p.nChromaQpOffset )
		+ (p.bExt ? ", second_chroma_qp_index_offset " + SNum( p.nChromaQpOffset2 ) : std::string()) );
	out.Value( 3, "deblocking_filter_control_present " + Flag( p.bDeblockingCtrl ) + ", constrained_intra_pred " + Flag( p.bConstrainedIntra ) + ", redundant_pic_cnt_present "
		+ Flag( p.bRedundantPicCnt ) + ", transform_8x8_mode " + Flag( p.bTransform8x8 ) + ", pic_scaling_matrix_present " + Flag( p.bScaling ) );
	if ( p.bTruncated )
		out.Alert( ESeverity::Warning, "PPS truncated!" );
	out.End();
}


// -------------------------------------------------------------------------------------------------------------------------
// H.265 profile_tier_level, VPS, SPS, PPS

// 7.3.3 profile_tier_level()
static void ParseHevcPtl( CBitReader& br, bool bProfilePresent, unsigned nMaxSubLayersMinus1, HevcPtl& t )
{
	t.bProfile = bProfilePresent;
	t.nSubLayers = std::min( nMaxSubLayersMinus1, 7u );
	if ( bProfilePresent ) {
		t.nProfileSpace = br.Bits( 2 );
		t.nTier = br.Bits( 1 );
		t.nProfile = br.Bits( 5 );
		t.nCompat = br.Bits( 32 );
		t.bProgressive = br.Bit();
		t.bInterlaced = br.Bit();
		t.bNonPacked = br.Bit();
		t.bFrameOnly = br.Bit();
		t.nRextFlags = br.Bits( 9 ); // max_12bit .. lower_bit_rate (RExt/SCC profiles, else reserved)
		br.Skip( 43 - 9 + 1 );       // remaining constraint flags, general_inbld_flag/reserved
	}
	t.nLevel = br.Bits( 8 );
	for ( unsigned i = 0; i < t.nSubLayers; ++i ) {
		t.aSubProfile[i] = br.Bit();
		t.aSubLevel[i] = br.Bit();
	}
	if ( t.nSubLayers > 0 )
		br.Skip( 2 * (8 - (QWORD)t.nSubLayers ) );
	for ( unsigned i = 0; i < t.nSubLayers; ++i ) {
		if ( t.aSubProfile[i] ) {
			br.Skip( 3 );
			t.aSubProfileIdc[i] = br.Bits( 5 );
			br.Skip( 32 + 4 + 43 + 1 );
		}
		if ( t.aSubLevel[i] )
			t.aSubLevelIdc[i] = br.Bits( 8 );
	}
}

// RExt sub-profile name from the constraint flags (Table A.2)
static const char* HevcRextName( unsigned nFlags )
{
	struct R { unsigned nFlags; const char* s; };
	// max_12bit max_10bit max_8bit max_422 max_420 max_mono intra one_picture (lower_bit_rate ignored)
	static constexpr R s_a[] = {
		{ 0b11111100, "Monochrome" }, { 0b11011100, "Monochrome 10" }, { 0b10011100, "Monochrome 12" }, { 0b00011100, "Monochrome 16" },
		{ 0b10011000, "Main 12" }, { 0b11010000, "Main 4:2:2 10" }, { 0b10010000, "Main 4:2:2 12" }, { 0b11100000, "Main 4:4:4" },
		{ 0b11000000, "Main 4:4:4 10" }, { 0b10000000, "Main 4:4:4 12" }, { 0b11111010, "Main Intra" }, { 0b11011010, "Main 10 Intra" },
		{ 0b10011010, "Main 12 Intra" }, { 0b11010010, "Main 4:2:2 10 Intra" }, { 0b10010010, "Main 4:2:2 12 Intra" }, { 0b11100010, "Main 4:4:4 Intra" },
		{ 0b11000010, "Main 4:4:4 10 Intra" }, { 0b10000010, "Main 4:4:4 12 Intra" }, { 0b00000010, "Main 4:4:4 16 Intra" },
		{ 0b11100011, "Main 4:4:4 Still Picture" }, { 0b00000011, "Main 4:4:4 16 Still Picture" } };
	const unsigned n = (nFlags >> 1) & 0xFF;
	for ( const auto& r : s_a )
		if ( r.nFlags == n )
			return r.s;
	return nullptr;
}

static unsigned HevcEffectiveProfile( const HevcPtl& t )
{
	if ( t.nProfile != 0 )
		return t.nProfile;
	for ( unsigned i = 1; i < 32; ++i )
		if ( t.nCompat & (0x80000000u >> i) )
			return i;
	return 0;
}

static std::string HevcPtlName( const HevcPtl& t )
{
	const unsigned nProfile = HevcEffectiveProfile( t );
	const char* p = HevcProfileName( nProfile );
	const char* r = (nProfile == 4 || nProfile == 10) ? HevcRextName( t.nRextFlags ) : nullptr;
	std::string s = (r ? std::string( r ) : p ? std::string( p ) : "profile " + Num( nProfile )) + "@" + HevcLevelName( t.nLevel );
	if ( t.nTier )
		s += " High tier";
	return s;
}

static void HevcPtlOutput( const HevcPtl& t, CCodecOutput& out )
{
	if ( t.bProfile ) {
		const unsigned nProfile = HevcEffectiveProfile( t );
		const char* r = (nProfile == 4 || nProfile == 10) ? HevcRextName( t.nRextFlags ) : nullptr;
		std::string sCompat;
		for ( unsigned i = 0; i < 32; ++i )
			if ( t.nCompat & (0x80000000u >> i) )
				Append( sCompat, Num( i ), " " );
		out.Value( 3, "general_profile_idc " + Named( t.nProfile, HevcProfileName( t.nProfile ) ) + (r ? " (" + std::string( r ) + ")" : std::string())
			+ (t.nProfileSpace ? ", profile_space " + Num( t.nProfileSpace ) : std::string()) + ", tier " + (t.nTier ? "High" : "Main")
			+ ", compatibility flags " + (sCompat.empty() ? std::string( "none" ) : sCompat) + ", level_idc " + Num( t.nLevel ) + " (" + HevcLevelName( t.nLevel ) + ")" );
		out.Value( 3, "progressive_source " + Flag( t.bProgressive ) + ", interlaced_source " + Flag( t.bInterlaced ) + ", non_packed_constraint " + Flag( t.bNonPacked )
			+ ", frame_only_constraint " + Flag( t.bFrameOnly ) );
		if ( nProfile == 0 )
			out.Alert( ESeverity::Warning, "general_profile_idc 0 and no compatibility flag!" );
	} else
		out.Value( 3, "level_idc " + Num( t.nLevel ) + " (" + HevcLevelName( t.nLevel ) + ")" );
	std::string s;
	for ( unsigned i = 0; i < t.nSubLayers; ++i )
		if ( t.aSubProfile[i] || t.aSubLevel[i] )
			Append( s, "sub-layer " + Num( i ) + (t.aSubProfile[i] ? " profile " + Named( t.aSubProfileIdc[i], HevcProfileName( t.aSubProfileIdc[i] ) ) : std::string())
				+ (t.aSubLevel[i] ? " level " + HevcLevelName( t.aSubLevelIdc[i] ) : std::string()) );
	if ( !s.empty() )
		out.Value( 3, "sub-layer profile/level: " + s );
}

// 7.3.2.1 video_parameter_set_rbsp() incl. F.7.3.2.1.1 vps_extension() up to the view ids
static void ParseHevcVps( CBitReader& br, HevcVps& v )
{
	v.nId = br.Bits( 4 );
	v.bBaseInternal = br.Bit();
	v.bBaseAvailable = br.Bit();
	v.nMaxLayers = br.Bits( 6 ) + 1;
	v.nMaxSubLayers = br.Bits( 3 ) + 1;
	v.bTemporalIdNesting = br.Bit();
	br.Bits( 16 ); // vps_reserved_0xffff_16bits
	ParseHevcPtl( br, true, v.nMaxSubLayers - 1, v.ptl );
	const bool bOrderingAll = br.Bit();
	for ( unsigned i = bOrderingAll ? 0 : v.nMaxSubLayers - 1; i < v.nMaxSubLayers && !br.Overrun(); ++i ) {
		v.nMaxDecBuf = UEc( br, 1000 ) + 1;
		v.nNumReorder = UEc( br, 1000 );
		br.UE(); // vps_max_latency_increase_plus1
	}
	v.nMaxLayerId = br.Bits( 6 );
	v.nLayerSets = UEc( br, 1023 ) + 1;
	br.Skip( (QWORD)(v.nLayerSets - 1) * (v.nMaxLayerId + 1) ); // layer_id_included_flag
	v.bTiming = br.Bit();
	if ( v.bTiming ) {
		v.nUnitsInTick = br.Bits( 32 );
		v.nTimeScale = br.Bits( 32 );
		if ( br.Bit() ) // vps_poc_proportional_to_timing_flag
			br.UE();
		v.nHrd = UEc( br, 1024 );
		for ( unsigned i = 0; i < v.nHrd && !br.Overrun(); ++i ) {
			br.UE(); // hrd_layer_set_idx
			const bool bCommon = (i == 0) ? true : br.Bit();
			H26xVui tmp;
			ParseHevcHrd( br, bCommon, v.nMaxSubLayers - 1, tmp );
		}
	}
	if ( br.Overrun() ) {
		v.bTruncated = true;
		return;
	}
	v.bValid = true;
	v.bExt = br.Bit();
	if ( !v.bExt )
		return;
	while ( !br.IsByteAligned() && !br.Overrun() )
		br.Bits( 1 ); // vps_extension_alignment_bit_equal_to_one
	if ( v.nMaxLayers > 1 && v.bBaseInternal ) {
		HevcPtl tmp;
		ParseHevcPtl( br, false, v.nMaxSubLayers - 1, tmp );
	}
	v.bSplitting = br.Bit();
	v.nScalabilityMask = br.Bits( 16 );
	unsigned nTypes = 0;
	for ( unsigned i = 0; i < 16; ++i )
		if ( v.nScalabilityMask & (0x8000u >> i) )
			++nTypes;
	unsigned aLen[16] = {};
	for ( unsigned j = 0; j + (v.bSplitting ? 1 : 0) < nTypes; ++j )
		aLen[j] = br.Bits( 3 ) + 1;
	if ( v.bSplitting && nTypes > 0 ) {
		unsigned nSum = 0;
		for ( unsigned j = 0; j + 1 < nTypes; ++j )
			nSum += aLen[j];
		aLen[nTypes - 1] = nSum < 6 ? 6 - nSum : 0;
	}
	const bool bLayerIdPresent = br.Bit();
	const unsigned nLayers = std::min( v.nMaxLayers, 64u );
	std::vector<std::array<unsigned, 16>> vDim( nLayers );
	v.vLayerIds.assign( 1, 0 );
	for ( unsigned i = 1; i < nLayers && !br.Overrun(); ++i ) {
		const unsigned nLayerId = bLayerIdPresent ? br.Bits( 6 ) : i;
		v.vLayerIds.push_back( nLayerId );
		if ( !v.bSplitting )
			for ( unsigned j = 0; j < nTypes; ++j )
				vDim[i][j] = Bitsc( br, aLen[j] );
		else {
			unsigned nOffset = 0;
			for ( unsigned j = 0; j < nTypes; ++j ) {
				vDim[i][j] = (nLayerId >> nOffset) & ((1u << aLen[j]) - 1);
				nOffset += aLen[j];
			}
		}
	}
	// ScalabilityId: smIdx 1 = view order index, 3 = auxiliary id
	v.vViewOrder.assign( nLayers, 0 );
	v.vAuxIds.assign( nLayers, 0 );
	for ( unsigned i = 0; i < nLayers; ++i ) {
		unsigned j = 0;
		for ( unsigned sm = 0; sm < 16; ++sm ) {
			if ( !(v.nScalabilityMask & (0x8000u >> sm)) )
				continue;
			const unsigned n = vDim[i][j++];
			if ( sm == 1 )
				v.vViewOrder[i] = n;
			else if ( sm == 3 )
				v.vAuxIds[i] = n;
		}
	}
	v.nNumViews = 1;
	for ( unsigned i = 1; i < nLayers; ++i ) {
		bool bNew = true;
		for ( unsigned j = 0; j < i; ++j )
			if ( v.vViewOrder[i] == v.vViewOrder[j] )
				bNew = false;
		v.nNumViews += bNew ? 1 : 0;
	}
	const unsigned nViewIdLen = br.Bits( 4 );
	if ( nViewIdLen > 0 )
		for ( unsigned i = 0; i < v.nNumViews && !br.Overrun(); ++i )
			v.vViewIds.push_back( Bitsc( br, nViewIdLen ) );
	v.bExtDecoded = !br.Overrun();
}

static void HevcVpsOutput( const HevcVps& v, CCodecOutput& out )
{
	std::string sHead = "VPS id " + Num( v.nId ) + ": " + HevcPtlName( v.ptl ) + ", " + Num( v.nMaxLayers ) + (v.nMaxLayers > 1 ? " layers" : " layer")
		+ ", " + Num( v.nMaxSubLayers ) + (v.nMaxSubLayers > 1 ? " temporal sub-layers" : " temporal sub-layer");
	if ( v.bExtDecoded && v.nNumViews > 1 )
		sHead += ", " + Num( v.nNumViews ) + " views";
	out.Begin( 2, sHead );
	if ( !v.bValid ) {
		out.Alert( ESeverity::Warning, "VPS truncated or invalid!" );
		out.End();
		return;
	}
	HevcPtlOutput( v.ptl, out );
	out.Value( 3, "base_layer_internal " + Flag( v.bBaseInternal ) + ", base_layer_available " + Flag( v.bBaseAvailable ) + ", temporal_id_nesting " + Flag( v.bTemporalIdNesting )
		+ ", max_dec_pic_buffering " + Num( v.nMaxDecBuf ) + ", max_num_reorder_pics " + Num( v.nNumReorder ) + ", layer sets " + Num( v.nLayerSets ) + ", max_layer_id " + Num( v.nMaxLayerId ) );
	if ( v.bTiming ) {
		QWORD n = 0, d = 0;
		out.Value( 3, "timing: num_units_in_tick " + Num( v.nUnitsInTick ) + ", time_scale " + Num( v.nTimeScale )
			+ (TimingFps( EH26x::Hevc, v.nUnitsInTick, v.nTimeScale, n, d ) ? " -> " + FormatFrameRate( n, d ) + " fps" : std::string()) + ", " + Num( v.nHrd ) + " HRD parameter sets" );
	}
	if ( v.bExt ) {
		if ( !v.bExtDecoded )
			out.Value( 3, "VPS extension: present (truncated or not decodable)" );
		else {
			static constexpr const char* s_aMask[] = { "depth", "multiview", "spatial/quality (SHVC)", "auxiliary (alpha/depth)" };
			std::string sMask;
			for ( unsigned i = 0; i < 16; ++i )
				if ( v.nScalabilityMask & (0x8000u >> i) )
					Append( sMask, i < 4 ? std::string( s_aMask[i] ) : "reserved " + Num( i ) );
			std::string sLayers;
			for ( size_t i = 0; i < v.vLayerIds.size() && i < 16; ++i ) {
				std::string s = "nuh_layer_id " + Num( v.vLayerIds[i] );
				if ( v.nScalabilityMask & 0x4000 )
					s += " view order " + Num( v.vViewOrder[i] );
				if ( (v.nScalabilityMask & 0x1000) && v.vAuxIds[i] )
					s += v.vAuxIds[i] == 1 ? " (alpha)" : v.vAuxIds[i] == 2 ? " (depth)" : " (aux " + Num( v.vAuxIds[i] ) + ")";
				Append( sLayers, s );
			}
			std::string sViews;
			for ( const unsigned n : v.vViewIds )
				Append( sViews, Num( n ) );
			out.Value( 3, "VPS extension: scalability " + (sMask.empty() ? std::string( "none" ) : sMask) + (v.bSplitting ? " (splitting)" : "") + ", layers: " + sLayers );
			if ( !sViews.empty() )
				out.Value( 3, "views: " + Num( v.nNumViews ) + ", view_id_val " + sViews );
		}
	}
	if ( v.bTruncated )
		out.Alert( ESeverity::Warning, "VPS truncated!" );
	out.End();
}

static void SkipHevcScalingListData( CBitReader& br )
{
	for ( unsigned nSize = 0; nSize < 4 && !br.Overrun(); ++nSize )
		for ( unsigned nMatrix = 0; nMatrix < 6 && !br.Overrun(); nMatrix += (nSize == 3) ? 3 : 1 ) {
			if ( !br.Bit() )
				br.UE(); // scaling_list_pred_matrix_id_delta
			else {
				const unsigned nCoef = std::min( 64u, 1u << (4 + (nSize << 1)) );
				if ( nSize > 1 )
					br.SE(); // scaling_list_dc_coef_minus8
				for ( unsigned i = 0; i < nCoef && !br.Overrun(); ++i )
					br.SE();
			}
		}
}

// 7.3.7 st_ref_pic_set() in the SPS; aNumDeltaPocs: NumDeltaPocs of the sets so far
static void SkipHevcStRps( CBitReader& br, unsigned nIdx, std::vector<unsigned>& vNumDelta )
{
	bool bInter = false;
	if ( nIdx != 0 )
		bInter = br.Bit();
	unsigned nDelta = 0;
	if ( bInter ) {
		br.Bits( 1 ); // delta_rps_sign
		br.UE(); // abs_delta_rps_minus1
		const unsigned nRef = vNumDelta.empty() ? 0 : vNumDelta.back();
		for ( unsigned j = 0; j <= nRef && !br.Overrun(); ++j ) {
			const bool bUsed = br.Bit();
			bool bUseDelta = true;
			if ( !bUsed )
				bUseDelta = br.Bit();
			if ( bUsed || bUseDelta )
				++nDelta;
		}
	} else {
		const unsigned nNeg = UEc( br, 16 ), nPos = UEc( br, 16 );
		for ( unsigned i = 0; i < nNeg + nPos && !br.Overrun(); ++i ) {
			br.UE(); // delta_poc_minus1
			br.Bits( 1 ); // used_by_curr_pic_flag
		}
		nDelta = nNeg + nPos;
	}
	vNumDelta.push_back( std::min( nDelta, 32u ) );
}

// 7.3.2.2 seq_parameter_set_rbsp()
static void ParseHevcSps( CBitReader& br, unsigned nLayerId, HevcSps& s )
{
	s.nLayerId = nLayerId;
	s.nVpsId = br.Bits( 4 );
	const unsigned nMax = br.Bits( 3 );
	s.bMultiLayerExt = (nLayerId != 0 && nMax == 7);
	s.nMaxSubLayers = (nMax == 7 && nLayerId != 0) ? 1 : nMax + 1;
	if ( !s.bMultiLayerExt ) {
		s.bTemporalIdNesting = br.Bit();
		ParseHevcPtl( br, true, s.nMaxSubLayers - 1, s.ptl );
	}
	s.nId = UEc( br, 1000 );
	if ( s.bMultiLayerExt ) {
		s.bRepFormatFromVps = true;
		if ( br.Bit() ) // update_rep_format_flag
			br.Bits( 8 ); // sps_rep_format_idx
	} else {
		s.nChroma = UEc( br, 1000 );
		if ( s.nChroma == 3 )
			s.bSeparate = br.Bit();
		s.nCodedW = UEc( br, 0xFFFFFF );
		s.nCodedH = UEc( br, 0xFFFFFF );
		s.bConf = br.Bit();
		if ( s.bConf )
			for ( unsigned& n : s.aConf )
				n = UEc( br, 0xFFFFFF );
		s.nDepthY = UEc( br, 1000 ) + 8;
		s.nDepthC = UEc( br, 1000 ) + 8;
	}
	s.nLog2MaxPocLsb = UEc( br, 1000 ) + 4;
	if ( !s.bMultiLayerExt ) {
		s.bOrderingAll = br.Bit();
		for ( unsigned i = s.bOrderingAll ? 0 : s.nMaxSubLayers - 1; i < s.nMaxSubLayers && !br.Overrun(); ++i ) {
			s.aMaxDecBuf[i] = UEc( br, 1000 ) + 1;
			s.aNumReorder[i] = UEc( br, 1000 );
			s.aMaxLatency[i] = UEc( br, 0xFFFFFF );
		}
	}
	s.nLog2MinCb = UEc( br, 100 ) + 3;
	s.nLog2Ctb = s.nLog2MinCb + UEc( br, 100 );
	s.nLog2MinTb = UEc( br, 100 ) + 2;
	s.nLog2MaxTb = s.nLog2MinTb + UEc( br, 100 );
	br.UE(); // max_transform_hierarchy_depth_inter
	br.UE(); // max_transform_hierarchy_depth_intra
	s.bScaling = br.Bit();
	if ( s.bScaling ) {
		bool bInfer = false;
		if ( s.bMultiLayerExt )
			bInfer = br.Bit();
		if ( bInfer )
			br.Bits( 6 ); // sps_scaling_list_ref_layer_id
		else if ( br.Bit() ) // sps_scaling_list_data_present_flag
			SkipHevcScalingListData( br );
	}
	s.bAmp = br.Bit();
	s.bSao = br.Bit();
	s.bPcm = br.Bit();
	if ( s.bPcm ) {
		br.Bits( 4 + 4 );
		br.UE();
		br.UE();
		br.Bits( 1 );
	}
	s.nStRps = UEc( br, 64 );
	std::vector<unsigned> vNumDelta;
	for ( unsigned i = 0; i < s.nStRps && !br.Overrun(); ++i )
		SkipHevcStRps( br, i, vNumDelta );
	s.bLongTerm = br.Bit();
	if ( s.bLongTerm ) {
		s.nLongTerm = UEc( br, 32 );
		br.Skip( (QWORD)s.nLongTerm * (std::min( s.nLog2MaxPocLsb, 32u ) + 1) );
	}
	s.bTmvp = br.Bit();
	s.bStrongIntra = br.Bit();
	if ( br.Overrun() ) {
		s.bTruncated = true;
		return;
	}
	if ( !s.bMultiLayerExt ) {
		const unsigned nSubW = (s.nChroma == 1 || s.nChroma == 2) && !s.bSeparate ? 2 : 1, nSubH = (s.nChroma == 1 && !s.bSeparate) ? 2 : 1;
		const QWORD cx = (QWORD)nSubW * ((QWORD)s.aConf[0] + s.aConf[1]), cy = (QWORD)nSubH * ((QWORD)s.aConf[2] + s.aConf[3]);
		s.nWidth = cx < s.nCodedW ? (unsigned)(s.nCodedW - cx) : 0;
		s.nHeight = cy < s.nCodedH ? (unsigned)(s.nCodedH - cy) : 0;
		if ( s.nLog2Ctb < 32 ) {
			const unsigned nCtb = 1u << s.nLog2Ctb;
			s.nCtbsW = (s.nCodedW + nCtb - 1) / nCtb;
			s.nCtbsH = (s.nCodedH + nCtb - 1) / nCtb;
		}
	}
	s.bValid = true;
	if ( br.Bit() )
		ParseHevcVui( br, s.nMaxSubLayers - 1, s.vui );
	if ( s.vui.bTruncated )
		return;
	s.bExtPresent = br.Bit();
	if ( s.bExtPresent ) {
		s.bRangeExt = br.Bit();
		s.bMultilayerExt = br.Bit();
		s.b3dExt = br.Bit();
		s.bSccExt = br.Bit();
		br.Bits( 4 );
		if ( s.bRangeExt )
			s.nRangeFlags = br.Bits( 9 );
	}
	if ( br.Overrun() )
		s.bTruncated = true;
}

static std::string HevcSpsHead( const HevcSps& s )
{
	std::string t = "SPS id " + Num( s.nId ) + (s.nLayerId ? " (nuh_layer_id " + Num( s.nLayerId ) + ")" : std::string()) + ": ";
	if ( s.bMultiLayerExt )
		t += "multi-layer extension SPS";
	else
		t += HevcPtlName( s.ptl );
	if ( !s.bValid )
		return t;
	if ( !s.bMultiLayerExt ) {
		const char* c = ChromaFormatName( s.nChroma );
		t += ", " + Num( s.nWidth ) + "x" + Num( s.nHeight ) + ", " + (c ? std::string( c ) : "chroma " + Num( s.nChroma )) + " " + Num( s.nDepthY ) + " bit";
	}
	if ( s.vui.bFieldSeq || s.ptl.bInterlaced )
		t += ", interlaced";
	QWORD n = 0, d = 0;
	if ( s.vui.bTiming && TimingFps( EH26x::Hevc, s.vui.nUnitsInTick, s.vui.nTimeScale, n, d ) )
		t += ", " + FormatFrameRate( n, d ) + (s.vui.bFieldSeq ? " fields/s" : " fps");
	return t;
}

static void HevcSpsOutput( const HevcSps& s, CCodecOutput& out )
{
	out.Begin( 2, HevcSpsHead( s ) );
	if ( !s.bMultiLayerExt )
		HevcPtlOutput( s.ptl, out );
	if ( !s.bValid ) {
		out.Alert( ESeverity::Warning, "SPS truncated or invalid!" );
		out.End();
		return;
	}
	if ( s.bMultiLayerExt )
		out.Value( 3, "sps_ext_or_max_sub_layers 7: profile/tier/level and representation format (size, chroma, bit depth) from the VPS extension" );
	else {
		const char* c = ChromaFormatName( s.nChroma );
		out.Value( 3, "chroma_format_idc " + Named( s.nChroma, c ) + (s.bSeparate ? " (separate colour planes)" : "") + ", bit depth luma " + Num( s.nDepthY ) + ", chroma " + Num( s.nDepthC ) );
		if ( s.nChroma > 3 || s.nDepthY > 16 || s.nDepthC > 16 )
			out.Alert( ESeverity::Warning, "Invalid chroma format or bit depth!" );
		out.Value( 3, "coded size " + Num( s.nCodedW ) + "x" + Num( s.nCodedH ) + (s.bConf ? ", conformance window left " + Num( s.aConf[0] ) + ", right " + Num( s.aConf[1] )
			+ ", top " + Num( s.aConf[2] ) + ", bottom " + Num( s.aConf[3] ) + " -> display size " + Num( s.nWidth ) + "x" + Num( s.nHeight ) : std::string()) );
		if ( s.nWidth == 0 || s.nHeight == 0 )
			out.Alert( ESeverity::Warning, "Conformance window exceeds the coded size!" );
	}
	std::string sOrder;
	for ( unsigned i = s.bOrderingAll ? 0 : s.nMaxSubLayers - 1; i < s.nMaxSubLayers && !s.bMultiLayerExt; ++i )
		Append( sOrder, (s.nMaxSubLayers > 1 ? "T" + Num( i ) + " " : std::string()) + "dpb " + Num( s.aMaxDecBuf[i] ) + "/reorder " + Num( s.aNumReorder[i] )
			+ "/latency " + Num( s.aMaxLatency[i] ), "; " );
	out.Value( 3, "max_sub_layers " + Num( s.nMaxSubLayers ) + ", temporal_id_nesting " + Flag( s.bTemporalIdNesting ) + (sOrder.empty() ? std::string() : ", sub-layer ordering: " + sOrder)
		+ ", log2_max_pic_order_cnt_lsb " + Num( s.nLog2MaxPocLsb ) );
	out.Value( 3, "CTB " + Num( s.nLog2Ctb < 32 ? 1u << s.nLog2Ctb : 0 ) + ", min CB " + Num( s.nLog2MinCb < 32 ? 1u << s.nLog2MinCb : 0 ) + ", TB " + Num( s.nLog2MinTb < 32 ? 1u << s.nLog2MinTb : 0 )
		+ ".." + Num( s.nLog2MaxTb < 32 ? 1u << s.nLog2MaxTb : 0 ) + ", scaling lists " + Flag( s.bScaling ) + ", AMP " + Flag( s.bAmp ) + ", SAO " + Flag( s.bSao ) + ", PCM " + Flag( s.bPcm )
		+ ", temporal MVP " + Flag( s.bTmvp ) + ", strong intra smoothing " + Flag( s.bStrongIntra ) );
	out.Value( 3, "short-term RPS " + Num( s.nStRps ) + ", long-term reference pictures " + Flag( s.bLongTerm ) + (s.bLongTerm ? " (" + Num( s.nLongTerm ) + " in the SPS)" : std::string()) );
	if ( s.nLog2Ctb < 4 || s.nLog2Ctb > 6 )
		out.Alert( ESeverity::Warning, "Invalid CTB size!" );
	if ( s.vui.bPresent )
		VuiOutput( EH26x::Hevc, s.vui, s.nWidth, s.nHeight, out );
	else
		out.Value( 3, "VUI: not present" );
	if ( s.bExtPresent ) {
		std::string e;
		if ( s.bRangeExt )
			Append( e, "range extension (flags " + Hex( s.nRangeFlags, 3 ) + ")" );
		if ( s.bMultilayerExt )
			Append( e, "multi-layer" );
		if ( s.b3dExt )
			Append( e, "3D" );
		if ( s.bSccExt )
			Append( e, "screen content coding" );
		out.Value( 3, "SPS extensions: " + (e.empty() ? std::string( "none" ) : e) );
	}
	if ( s.bTruncated )
		out.Alert( ESeverity::Warning, "SPS truncated!" );
	out.End();
}

// 7.3.2.3 pic_parameter_set_rbsp() (up to the extensions)
static void ParseHevcPps( CBitReader& br, HevcPps& p )
{
	p.nId = UEc( br, 1000 );
	p.nSpsId = UEc( br, 1000 );
	p.bDependentSlices = br.Bit();
	p.bOutputFlag = br.Bit();
	p.nExtraBits = br.Bits( 3 );
	p.bSignHiding = br.Bit();
	p.bCabacInit = br.Bit();
	p.nRefL0 = UEc( br, 1000 ) + 1;
	p.nRefL1 = UEc( br, 1000 ) + 1;
	p.nInitQp = 26 + br.SE();
	p.bConstrainedIntra = br.Bit();
	p.bTransformSkip = br.Bit();
	p.bCuQpDelta = br.Bit();
	if ( p.bCuQpDelta )
		br.UE(); // diff_cu_qp_delta_depth
	br.SE(); // pps_cb_qp_offset
	br.SE(); // pps_cr_qp_offset
	br.Bits( 1 ); // pps_slice_chroma_qp_offsets_present_flag
	p.bWeighted = br.Bit();
	p.bWeightedBi = br.Bit();
	p.bTransquantBypass = br.Bit();
	p.bTiles = br.Bit();
	p.bWpp = br.Bit();
	if ( p.bTiles ) {
		p.nTileCols = UEc( br, 1000 ) + 1;
		p.nTileRows = UEc( br, 1000 ) + 1;
		p.bUniform = br.Bit();
		if ( !p.bUniform ) {
			for ( unsigned i = 0; i + 1 < p.nTileCols && !br.Overrun(); ++i )
				br.UE();
			for ( unsigned i = 0; i + 1 < p.nTileRows && !br.Overrun(); ++i )
				br.UE();
		}
		br.Bits( 1 ); // loop_filter_across_tiles_enabled_flag
	}
	p.bLoopAcrossSlices = br.Bit();
	p.bDeblockingCtrl = br.Bit();
	if ( p.bDeblockingCtrl ) {
		p.bDeblockingOverride = br.Bit();
		p.bDeblockingDisabled = br.Bit();
		if ( !p.bDeblockingDisabled ) {
			br.SE();
			br.SE();
		}
	}
	p.bScaling = br.Bit();
	if ( p.bScaling )
		SkipHevcScalingListData( br );
	p.bListsMod = br.Bit();
	br.UE(); // log2_parallel_merge_level_minus2
	p.bSliceHeaderExt = br.Bit();
	p.bExt = br.Bit();
	if ( br.Overrun() ) {
		p.bTruncated = true;
		return;
	}
	p.bValid = true;
}

static void HevcPpsOutput( const HevcPps& p, CCodecOutput& out )
{
	std::string sHead = "PPS id " + Num( p.nId ) + " (SPS " + Num( p.nSpsId ) + "): init QP " + SNum( p.nInitQp );
	if ( p.bTiles )
		sHead += ", tiles " + Num( p.nTileCols ) + "x" + Num( p.nTileRows );
	if ( p.bWpp )
		sHead += ", WPP";
	if ( p.bWeighted || p.bWeightedBi )
		sHead += ", weighted prediction";
	out.Begin( 2, sHead );
	if ( !p.bValid ) {
		out.Alert( ESeverity::Warning, "PPS truncated or invalid!" );
		out.End();
		return;
	}
	out.Value( 3, "dependent_slice_segments " + Flag( p.bDependentSlices ) + ", output_flag_present " + Flag( p.bOutputFlag ) + ", num_extra_slice_header_bits " + Num( p.nExtraBits )
		+ ", sign_data_hiding " + Flag( p.bSignHiding ) + ", cabac_init_present " + Flag( p.bCabacInit ) + ", num_ref_idx_default_active l0 " + Num( p.nRefL0 ) + ", l1 " + Num( p.nRefL1 ) );
	out.Value( 3, "constrained_intra_pred " + Flag( p.bConstrainedIntra ) + ", transform_skip " + Flag( p.bTransformSkip ) + ", cu_qp_delta " + Flag( p.bCuQpDelta )
		+ ", weighted_pred " + Flag( p.bWeighted ) + ", weighted_bipred " + Flag( p.bWeightedBi ) + ", transquant_bypass " + Flag( p.bTransquantBypass ) );
	out.Value( 3, "tiles " + Flag( p.bTiles ) + (p.bTiles ? " (" + Num( p.nTileCols ) + " columns, " + Num( p.nTileRows ) + " rows, " + (p.bUniform ? "uniform" : "explicit") + " spacing)" : std::string())
		+ ", entropy_coding_sync (WPP) " + Flag( p.bWpp ) + ", loop filter across slices " + Flag( p.bLoopAcrossSlices ) + ", deblocking control " + Flag( p.bDeblockingCtrl )
		+ (p.bDeblockingDisabled ? " (disabled)" : "") + ", scaling lists " + Flag( p.bScaling ) + ", lists_modification " + Flag( p.bListsMod ) );
	if ( p.bTruncated )
		out.Alert( ESeverity::Warning, "PPS truncated!" );
	out.End();
}

// -------------------------------------------------------------------------------------------------------------------------
// H.266 profile_tier_level, VPS, SPS, PPS

// 7.3.3.1 general_constraints_info()
static void ParseVvcGci( CBitReader& br, VvcPtl& t )
{
	t.bGci = br.Bit();
	if ( t.bGci ) {
		t.bIntraOnly = br.Bit();
		br.Bits( 2 ); // all_layers_independent, one_au_only
		t.nMaxBitDepthConstraint = br.Bits( 4 );
		t.nMaxChromaConstraint = br.Bits( 2 );
		br.Skip( 71 - 9 );
		const unsigned nAdditional = br.Bits( 8 );
		br.Skip( nAdditional );
	}
	while ( !br.IsByteAligned() && !br.Overrun() )
		br.Bits( 1 );
}

// 7.3.3.2 profile_tier_level()
static void ParseVvcPtl( CBitReader& br, bool bProfileTier, unsigned nMaxSubLayersMinus1, VvcPtl& t )
{
	if ( bProfileTier ) {
		t.nProfile = br.Bits( 7 );
		t.nTier = br.Bits( 1 );
	}
	t.nLevel = br.Bits( 8 );
	t.bFrameOnly = br.Bit();
	t.bMultilayer = br.Bit();
	if ( bProfileTier )
		ParseVvcGci( br, t );
	const unsigned nSub = std::min( nMaxSubLayersMinus1, 7u );
	for ( int i = (int)nSub - 1; i >= 0; --i )
		t.aSubLevelPresent[i] = br.Bit();
	while ( !br.IsByteAligned() && !br.Overrun() )
		br.Bits( 1 );
	for ( int i = (int)nSub - 1; i >= 0; --i )
		if ( t.aSubLevelPresent[i] )
			t.aSubLevel[i] = br.Bits( 8 );
	if ( bProfileTier ) {
		t.nSubProfiles = br.Bits( 8 );
		br.Skip( 32 * (QWORD)t.nSubProfiles );
	}
}

static std::string VvcPtlName( const VvcPtl& t )
{
	const char* p = VvcProfileName( t.nProfile );
	return (p ? std::string( p ) : "profile " + Num( t.nProfile )) + "@" + VvcLevelName( t.nLevel ) + (t.nTier ? " High tier" : "");
}

static void VvcPtlOutput( const VvcPtl& t, CCodecOutput& out )
{
	out.Value( 3, "general_profile_idc " + Named( t.nProfile, VvcProfileName( t.nProfile ) ) + ", tier " + (t.nTier ? "High" : "Main") + ", level_idc " + Num( t.nLevel )
		+ " (" + VvcLevelName( t.nLevel ) + "), frame_only_constraint " + Flag( t.bFrameOnly ) + ", multilayer_enabled " + Flag( t.bMultilayer )
		+ (t.bGci ? ", general constraints info present" + std::string( t.bIntraOnly ? " (intra only)" : "" ) : std::string()) + (t.nSubProfiles ? ", " + Num( t.nSubProfiles ) + " sub-profiles" : std::string()) );
	std::string s;
	for ( unsigned i = 0; i < 8; ++i )
		if ( t.aSubLevelPresent[i] )
			Append( s, "T" + Num( i ) + " " + VvcLevelName( t.aSubLevel[i] ) );
	if ( !s.empty() )
		out.Value( 3, "sub-layer levels: " + s );
}

// 7.3.2.3 video_parameter_set_rbsp(), first part
static void ParseVvcVps( CBitReader& br, VvcVps& v )
{
	v.nId = br.Bits( 4 );
	v.nMaxLayers = br.Bits( 6 ) + 1;
	v.nMaxSubLayers = br.Bits( 3 ) + 1;
	if ( v.nMaxLayers > 1 && v.nMaxSubLayers > 1 )
		br.Bits( 1 ); // vps_default_ptl_dpb_hrd_max_tid_flag
	if ( v.nMaxLayers > 1 )
		v.bAllIndependent = br.Bit();
	for ( unsigned i = 0; i < v.nMaxLayers && !br.Overrun(); ++i ) {
		v.vLayerIds.push_back( br.Bits( 6 ) );
		if ( i > 0 && !v.bAllIndependent ) {
			if ( !br.Bit() ) { // vps_independent_layer_flag
				const bool bMaxTid = br.Bit();
				for ( unsigned j = 0; j < i; ++j )
					if ( br.Bit() && bMaxTid )
						br.Bits( 3 );
			}
		}
	}
	v.bTruncated = br.Overrun();
	v.bValid = !v.bTruncated;
}

static void VvcVpsOutput( const VvcVps& v, CCodecOutput& out )
{
	std::string s;
	for ( const unsigned n : v.vLayerIds )
		Append( s, Num( n ) );
	out.Begin( 2, "VPS id " + Num( v.nId ) + ": " + Num( v.nMaxLayers ) + (v.nMaxLayers > 1 ? " layers" : " layer") + ", " + Num( v.nMaxSubLayers ) + " temporal sub-layer(s)" );
	out.Value( 3, "nuh_layer_id " + s + (v.nMaxLayers > 1 ? ", all layers independent " + Flag( v.bAllIndependent ) : std::string()) + " (further fields not decoded)" );
	if ( v.bTruncated )
		out.Alert( ESeverity::Warning, "VPS truncated or invalid!" );
	out.End();
}

// 7.3.10 ref_pic_list_struct()
static VvcRpl ParseVvcRpl( CBitReader& br, unsigned nRplsIdx, unsigned nNumRpl, bool bLongTerm, bool bInterLayer, bool bWeighted, unsigned nPocLsbBits )
{
	VvcRpl rpl;
	const unsigned nEntries = UEc( br, 64 );
	rpl.nEntries = nEntries;
	bool bLtrpInHeader = true; // inferred 1 when not present
	if ( bLongTerm && nRplsIdx < nNumRpl && nEntries > 0 )
		bLtrpInHeader = br.Bit();
	rpl.bLtrpInHeader = bLtrpInHeader;
	for ( unsigned i = 0; i < nEntries && !br.Overrun(); ++i ) {
		bool bIlrp = false;
		if ( bInterLayer )
			bIlrp = br.Bit();
		if ( !bIlrp ) {
			bool bSt = true;
			if ( bLongTerm )
				bSt = br.Bit();
			if ( bSt ) {
				const unsigned nAbs = UEc( br, 0xFFFF );
				const unsigned nAbsDelta = (bWeighted && i != 0) ? nAbs : nAbs + 1;
				if ( nAbsDelta > 0 )
					br.Bits( 1 ); // strp_entry_sign_flag
			} else {
				++rpl.nLtrp;
				if ( !bLtrpInHeader )
					br.Skip( nPocLsbBits );
			}
		} else
			br.UE(); // ilrp_idx
	}
	return rpl;
}

// 7.3.2.4 seq_parameter_set_rbsp()
static void ParseVvcSps( CBitReader& br, VvcSps& s )
{
	s.nId = br.Bits( 4 );
	s.nVpsId = br.Bits( 4 );
	s.nMaxSubLayers = br.Bits( 3 ) + 1;
	s.nChroma = br.Bits( 2 );
	s.nLog2Ctb = br.Bits( 2 ) + 5;
	s.bPtl = br.Bit();
	if ( s.bPtl )
		ParseVvcPtl( br, true, s.nMaxSubLayers - 1, s.ptl );
	s.bGdr = br.Bit();
	s.bRpr = br.Bit();
	if ( s.bRpr )
		s.bResChange = br.Bit();
	s.nMaxW = UEc( br, 0xFFFFFF );
	s.nMaxH = UEc( br, 0xFFFFFF );
	s.bConf = br.Bit();
	if ( s.bConf )
		for ( unsigned& n : s.aConf )
			n = UEc( br, 0xFFFFFF );
	const unsigned nCtb = 1u << s.nLog2Ctb;
	s.bSubpic = br.Bit();
	if ( s.bSubpic ) {
		s.nSubpics = UEc( br, 600 ) + 1;
		bool bIndependent = true, bSameSize = false;
		if ( s.nSubpics > 1 ) {
			bIndependent = br.Bit();
			bSameSize = br.Bit();
		}
		s.bSubpicIndependent = bIndependent;
		s.bSubpicSameSize = bSameSize;
		const unsigned nCtbsW = (s.nMaxW + nCtb - 1) / nCtb, nCtbsH = (s.nMaxH + nCtb - 1) / nCtb;
		unsigned nBitsW = 0, nBitsH = 0;
		while ( (1u << nBitsW) < nCtbsW && nBitsW < 31 )
			++nBitsW;
		while ( (1u << nBitsH) < nCtbsH && nBitsH < 31 )
			++nBitsH;
		// subpicture layout in CTUs (7.4.3.4: missing positions 0, missing sizes up to the picture edge)
		s.vSubpics.assign( s.nSubpics, VvcSubpic() );
		for ( unsigned i = 0; s.nSubpics > 1 && i < s.nSubpics && !br.Overrun(); ++i ) {
			VvcSubpic& sp = s.vSubpics[i];
			bool bW = false, bH = false;
			if ( !bSameSize || i == 0 ) {
				if ( i > 0 && s.nMaxW > nCtb )
					sp.nX = br.Bits( (int)nBitsW );
				if ( i > 0 && s.nMaxH > nCtb )
					sp.nY = br.Bits( (int)nBitsH );
				if ( i < s.nSubpics - 1 && s.nMaxW > nCtb ) {
					sp.nW = br.Bits( (int)nBitsW ) + 1;
					bW = true;
				}
				if ( i < s.nSubpics - 1 && s.nMaxH > nCtb ) {
					sp.nH = br.Bits( (int)nBitsH ) + 1;
					bH = true;
				}
			}
			if ( bSameSize && i > 0 && s.vSubpics[0].nW && s.vSubpics[0].nH ) {
				const unsigned nCols = std::max( 1u, nCtbsW / s.vSubpics[0].nW );
				sp.nX = (i % nCols) * s.vSubpics[0].nW;
				sp.nY = (i / nCols) * s.vSubpics[0].nH;
				sp.nW = s.vSubpics[0].nW;
				sp.nH = s.vSubpics[0].nH;
				bW = bH = true;
			}
			if ( !bW )
				sp.nW = nCtbsW > sp.nX ? nCtbsW - sp.nX : 1;
			if ( !bH )
				sp.nH = nCtbsH > sp.nY ? nCtbsH - sp.nY : 1;
			if ( !bIndependent )
				br.Bits( 2 );
		}
		if ( s.nSubpics == 1 )
			s.vSubpics[0] = { 0, 0, nCtbsW, nCtbsH };
		const unsigned nIdLen = UEc( br, 15 ) + 1;
		s.nSubpicIdLen = nIdLen;
		s.bSubpicIdExplicit = br.Bit(); // sps_subpic_id_mapping_explicitly_signalled_flag
		if ( s.bSubpicIdExplicit ) {
			s.bSubpicIdInSps = br.Bit(); // sps_subpic_id_mapping_present_flag
			for ( unsigned i = 0; s.bSubpicIdInSps && i < s.nSubpics && !br.Overrun(); ++i )
				s.vSubpicIds.push_back( br.Bits( (int)nIdLen ) );
		}
	}
	s.nDepth = UEc( br, 1000 ) + 8;
	s.bWpp = br.Bit();
	s.bEntryPoints = br.Bit();
	s.nLog2MaxPocLsb = br.Bits( 4 ) + 4;
	s.bPocMsbCycle = br.Bit();
	if ( s.bPocMsbCycle )
		s.nPocMsbCycleLen = UEc( br, 31 ) + 1;
	for ( unsigned i = 0, n = 8 * br.Bits( 2 ); i < n; ++i ) // sps_num_extra_ph_bytes, sps_extra_ph_bit_present_flag
		s.nExtraPhBits += br.Bit() ? 1 : 0;
	for ( unsigned i = 0, n = 8 * br.Bits( 2 ); i < n; ++i ) // sps_num_extra_sh_bytes, sps_extra_sh_bit_present_flag
		s.nExtraShBits += br.Bit() ? 1 : 0;
	if ( s.bPtl ) {
		bool bSubLayerDpb = false;
		if ( s.nMaxSubLayers > 1 )
			bSubLayerDpb = br.Bit();
		for ( unsigned i = bSubLayerDpb ? 0 : s.nMaxSubLayers - 1; i < s.nMaxSubLayers && !br.Overrun(); ++i ) {
			s.nMaxDecBuf = UEc( br, 1000 ) + 1;
			s.nNumReorder = UEc( br, 1000 );
			br.UE(); // dpb_max_latency_increase_plus1
		}
	}
	br.UE(); // sps_log2_min_luma_coding_block_size_minus2
	s.bPartitionOverride = br.Bit();
	br.UE(); // sps_log2_diff_min_qt_min_cb_intra_slice_luma
	if ( br.UE() != 0 ) { // sps_max_mtt_hierarchy_depth_intra_slice_luma
		br.UE();
		br.UE();
	}
	bool bDualTree = false;
	if ( s.nChroma != 0 )
		bDualTree = br.Bit();
	s.bDualTree = bDualTree;
	if ( bDualTree ) {
		br.UE();
		if ( br.UE() != 0 ) {
			br.UE();
			br.UE();
		}
	}
	br.UE(); // sps_log2_diff_min_qt_min_cb_inter_slice
	if ( br.UE() != 0 ) { // sps_max_mtt_hierarchy_depth_inter_slice
		br.UE();
		br.UE();
	}
	bool bTs64 = false;
	if ( nCtb > 32 )
		bTs64 = br.Bit();
	const bool bTransformSkip = br.Bit();
	if ( bTransformSkip ) {
		br.UE();
		br.Bits( 1 ); // sps_bdpcm_enabled_flag
	}
	if ( br.Bit() ) // sps_mts_enabled_flag
		br.Bits( 2 );
	const bool bLfnst = br.Bit();
	if ( s.nChroma != 0 ) {
		const bool bJointCbCr = br.Bit();
		s.bJointCbCr = bJointCbCr;
		const bool bSameQp = br.Bit();
		const unsigned nTables = bSameQp ? 1 : (bJointCbCr ? 3 : 2);
		for ( unsigned i = 0; i < nTables && !br.Overrun(); ++i ) {
			br.SE();
			const unsigned nPoints = UEc( br, 64 ) + 1;
			for ( unsigned j = 0; j < nPoints && !br.Overrun(); ++j ) {
				br.UE();
				br.UE();
			}
		}
	}
	const bool bSao = br.Bit(), bAlf = br.Bit();
	bool bCcAlf = false;
	if ( bAlf && s.nChroma != 0 )
		bCcAlf = br.Bit();
	const bool bLmcs = br.Bit();
	const bool bWeighted = br.Bit(), bWeightedBi = br.Bit();
	const bool bLongTerm = br.Bit();
	bool bInterLayer = false;
	if ( s.nVpsId > 0 )
		bInterLayer = br.Bit();
	s.bSao = bSao;
	s.bAlf = bAlf;
	s.bCcAlf = bCcAlf;
	s.bLmcs = bLmcs;
	s.bWeighted = bWeighted;
	s.bWeightedBi = bWeightedBi;
	s.bLongTerm = bLongTerm;
	s.bInterLayer = bInterLayer;
	br.Bits( 1 ); // sps_idr_rpl_present_flag
	const bool bRpl1Same = br.Bit();
	for ( unsigned i = 0; i < (bRpl1Same ? 1u : 2u) && !br.Overrun(); ++i ) {
		const unsigned nNum = UEc( br, 64 );
		s.aNumRpl[i] = nNum;
		for ( unsigned j = 0; j < nNum && !br.Overrun(); ++j )
			s.vRpl[i].push_back( ParseVvcRpl( br, j, nNum, bLongTerm, bInterLayer, bWeighted || bWeightedBi, s.nLog2MaxPocLsb ) );
	}
	if ( bRpl1Same ) {
		s.aNumRpl[1] = s.aNumRpl[0];
		s.vRpl[1] = s.vRpl[0];
	}
	br.Bits( 1 ); // sps_ref_wraparound_enabled_flag
	s.bTmvp = br.Bit();
	if ( s.bTmvp )
		br.Bits( 1 ); // sps_sbtmvp_enabled_flag
	const bool bAmvr = br.Bit();
	if ( br.Bit() ) // sps_bdof_enabled_flag
		s.bBdofInPh = br.Bit();
	br.Bits( 1 ); // sps_smvd_enabled_flag
	if ( br.Bit() ) // sps_dmvr_enabled_flag
		s.bDmvrInPh = br.Bit();
	if ( br.Bit() ) // sps_mmvd_enabled_flag
		s.bMmvdFullpel = br.Bit();
	const unsigned nMaxMerge = 6 - std::min( UEc( br, 6 ), 6u );
	br.Bits( 1 ); // sps_sbt_enabled_flag
	const bool bAffine = br.Bit();
	if ( bAffine ) {
		br.UE();
		br.Bits( 1 ); // sps_6param_affine_enabled_flag
		if ( bAmvr )
			br.Bits( 1 );
		if ( br.Bit() ) // sps_affine_prof_enabled_flag
			s.bProfInPh = br.Bit();
	}
	br.Bits( 1 ); // sps_bcw_enabled_flag
	br.Bits( 1 ); // sps_ciip_enabled_flag
	if ( nMaxMerge >= 2 ) {
		if ( br.Bit() && nMaxMerge >= 3 ) // sps_gpm_enabled_flag
			br.UE();
	}
	br.UE(); // sps_log2_parallel_merge_level_minus2
	br.Bits( 3 ); // isp, mrl, mip
	if ( s.nChroma != 0 )
		br.Bits( 1 ); // sps_cclm_enabled_flag
	if ( s.nChroma == 1 )
		br.Bits( 2 ); // chroma horizontal/vertical collocated
	const bool bPalette = br.Bit();
	bool bAct = false;
	if ( s.nChroma == 3 && !bTs64 )
		bAct = br.Bit();
	if ( bTransformSkip || bPalette )
		br.UE(); // sps_min_qp_prime_ts
	const bool bIbc = br.Bit();
	if ( bIbc )
		br.UE();
	if ( br.Bit() ) { // sps_ladf_enabled_flag
		const unsigned n = br.Bits( 2 ) + 1;
		br.SE();
		for ( unsigned i = 0; i < n && !br.Overrun(); ++i ) {
			br.SE();
			br.UE();
		}
	}
	const bool bScaling = br.Bit();
	s.bScaling = bScaling;
	if ( bLfnst && bScaling )
		br.Bits( 1 );
	bool bScalingAltDisabled = false;
	if ( bAct && bScaling )
		bScalingAltDisabled = br.Bit();
	if ( bScalingAltDisabled )
		br.Bits( 1 );
	br.Bits( 2 ); // dep_quant, sign_data_hiding
	s.bVirtualBoundaries = br.Bit();
	if ( s.bVirtualBoundaries ) {
		s.bVirtualBoundariesInSps = br.Bit();
		if ( s.bVirtualBoundariesInSps ) {
			const unsigned nVer = UEc( br, 3 );
			for ( unsigned i = 0; i < nVer; ++i )
				br.UE();
			const unsigned nHor = UEc( br, 3 );
			for ( unsigned i = 0; i < nHor; ++i )
				br.UE();
		}
	}
	if ( s.bPtl ) {
		s.bTimingHrd = br.Bit();
		if ( s.bTimingHrd ) {
			s.nUnitsInTick = br.Bits( 32 );
			s.nTimeScale = br.Bits( 32 );
			const bool bNal = br.Bit(), bVcl = br.Bit();
			bool bDu = false;
			unsigned nBrScale = 0, nCpbScale = 0, nCpbCnt = 1;
			if ( bNal || bVcl ) {
				br.Bits( 1 ); // general_same_pic_timing_in_all_ols_flag
				bDu = br.Bit();
				if ( bDu )
					br.Bits( 8 );
				nBrScale = br.Bits( 4 );
				nCpbScale = br.Bits( 4 );
				if ( bDu )
					br.Bits( 4 );
				nCpbCnt = UEc( br, 31 ) + 1;
			}
			bool bSubLayerCpb = false;
			if ( s.nMaxSubLayers > 1 )
				bSubLayerCpb = br.Bit();
			for ( unsigned i = bSubLayerCpb ? 0 : s.nMaxSubLayers - 1; i < s.nMaxSubLayers && !br.Overrun(); ++i ) {
				bool bFixedCvs = true;
				if ( !br.Bit() ) // fixed_pic_rate_general_flag
					bFixedCvs = br.Bit();
				if ( bFixedCvs ) {
					const unsigned n = UEc( br, 2047 ) + 1;
					if ( i == s.nMaxSubLayers - 1 )
						s.nElementalDuration = n;
				} else if ( (bNal || bVcl) && nCpbCnt == 1 )
					br.Bits( 1 ); // low_delay_hrd_flag
				for ( int k = 0; k < (bNal ? 1 : 0) + (bVcl ? 1 : 0); ++k )
					for ( unsigned j = 0; j < nCpbCnt && !br.Overrun(); ++j ) {
						const QWORD nBr = ((QWORD)br.UE() + 1) << (6 + nBrScale);
						const QWORD nCpb = ((QWORD)br.UE() + 1) << (4 + nCpbScale);
						if ( bDu ) {
							br.UE();
							br.UE();
						}
						const bool bCbr = br.Bit();
						if ( j == 0 && k == 0 && i == s.nMaxSubLayers - 1 ) {
							s.hrd.bPresent = true;
							s.hrd.nCpbCnt = nCpbCnt;
							s.hrd.nBitRate = nBr;
							s.hrd.nCpbSize = nCpb;
							s.hrd.bCbr = bCbr;
							s.hrd.bSubPic = bDu;
						}
					}
			}
		}
	}
	s.bFieldSeq = br.Bit();
	if ( br.Overrun() ) {
		s.bTruncated = true;
		return;
	}
	const QWORD nSubW = (s.nChroma == 1 || s.nChroma == 2) ? 2 : 1, nSubH = s.nChroma == 1 ? 2 : 1;
	const QWORD cx = nSubW * ((QWORD)s.aConf[0] + s.aConf[1]), cy = nSubH * ((QWORD)s.aConf[2] + s.aConf[3]);
	s.nWidth = cx < s.nMaxW ? (unsigned)(s.nMaxW - cx) : 0;
	s.nHeight = cy < s.nMaxH ? (unsigned)(s.nMaxH - cy) : 0;
	s.bValid = true;
	std::string t;
	if ( bSao ) Append( t, "SAO" );
	if ( bAlf ) Append( t, bCcAlf ? "ALF+CCALF" : "ALF" );
	if ( bLmcs ) Append( t, "LMCS" );
	if ( bAffine ) Append( t, "affine" );
	if ( bIbc ) Append( t, "IBC" );
	if ( bPalette ) Append( t, "palette" );
	if ( bAct ) Append( t, "ACT" );
	if ( bLfnst ) Append( t, "LFNST" );
	if ( bScaling ) Append( t, "scaling lists" );
	if ( bWeighted || bWeightedBi ) Append( t, "weighted prediction" );
	if ( s.bRpr ) Append( t, "reference picture resampling" );
	s.sTools = t;
	if ( br.Bit() ) { // sps_vui_parameters_present_flag
		const unsigned nVuiSize = UEc( br, 0xFFFF ) + 1;
		while ( !br.IsByteAligned() && !br.Overrun() )
			br.Bits( 1 );
		const QWORD nStart = br.BitPos();
		ParseVvcVui( br, s.nChroma, s.vui );
		const QWORD nEnd = nStart + 8ull * nVuiSize;
		if ( br.BitPos() <= nEnd )
			br.Skip( nEnd - br.BitPos() );
	}
	s.bExtension = br.Bit();
	s.bComplete = !br.Overrun();
}

static std::string VvcSpsHead( const VvcSps& s )
{
	std::string t = "SPS id " + Num( s.nId ) + ": " + (s.bPtl ? VvcPtlName( s.ptl ) : std::string( "no profile/tier/level" ));
	const char* c = ChromaFormatName( s.nChroma );
	t += ", " + Num( s.nWidth ) + "x" + Num( s.nHeight ) + ", " + (c ? std::string( c ) : std::string()) + " " + Num( s.nDepth ) + " bit";
	if ( s.bFieldSeq || s.vui.bInterlaced )
		t += ", interlaced";
	QWORD n = 0, d = 0;
	if ( s.bTimingHrd && TimingFps( EH26x::Vvc, s.nUnitsInTick * std::max( s.nElementalDuration, 1u ), s.nTimeScale, n, d ) )
		t += ", " + FormatFrameRate( n, d ) + " fps";
	return t;
}

static void VvcSpsOutput( const VvcSps& s, CCodecOutput& out )
{
	out.Begin( 2, VvcSpsHead( s ) );
	if ( s.bPtl )
		VvcPtlOutput( s.ptl, out );
	if ( !s.bValid ) {
		out.Alert( ESeverity::Warning, "SPS truncated or invalid!" );
		out.End();
		return;
	}
	out.Value( 3, "chroma_format_idc " + Named( s.nChroma, ChromaFormatName( s.nChroma ) ) + ", bit depth " + Num( s.nDepth ) + ", CTB " + Num( (QWORD)1 << s.nLog2Ctb )
		+ ", max sub-layers " + Num( s.nMaxSubLayers ) + ", VPS id " + Num( s.nVpsId ) + ", GDR enabled " + Flag( s.bGdr ) + ", log2_max_pic_order_cnt_lsb " + Num( s.nLog2MaxPocLsb ) );
	out.Value( 3, "max size " + Num( s.nMaxW ) + "x" + Num( s.nMaxH ) + (s.bConf ? ", conformance window left " + Num( s.aConf[0] ) + ", right " + Num( s.aConf[1] ) + ", top "
		+ Num( s.aConf[2] ) + ", bottom " + Num( s.aConf[3] ) + " -> display size " + Num( s.nWidth ) + "x" + Num( s.nHeight ) : std::string())
		+ (s.bSubpic ? ", " + Num( s.nSubpics ) + " subpictures" : std::string()) + (s.bRpr ? ", resolution change in CLVS " + Flag( s.bResChange ) : std::string()) );
	if ( s.bSubpic ) {
		const unsigned nCtb = 1u << s.nLog2Ctb;
		std::string t = "subpictures: " + Num( s.nSubpics ) + (s.bSubpicIndependent ? ", independent" : "") + (s.bSubpicSameSize ? ", same size" : "")
			+ ", id length " + Num( s.nSubpicIdLen ) + " bit" + (s.bSubpicIdExplicit ? (s.bSubpicIdInSps ? ", ids in the SPS" : ", ids in the PPS") : "");
		for ( size_t i = 0; i < s.vSubpics.size() && i < 8; ++i ) {
			const VvcSubpic& sp = s.vSubpics[i];
			t += (i ? "; " : ": ") + Num( sp.nW * nCtb ) + "x" + Num( sp.nH * nCtb ) + " at " + Num( sp.nX * nCtb ) + "," + Num( sp.nY * nCtb );
		}
		if ( s.vSubpics.size() > 8 )
			t += "; ...";
		out.Value( 3, t );
	}
	if ( s.nExtraPhBits || s.nExtraShBits )
		out.Value( 3, "extra bits: picture header " + Num( s.nExtraPhBits ) + ", slice header " + Num( s.nExtraShBits ) );
	if ( s.bPtl )
		out.Value( 3, "dpb: max_dec_pic_buffering " + Num( s.nMaxDecBuf ) + ", max_num_reorder_pics " + Num( s.nNumReorder ) + ", WPP " + Flag( s.bWpp ) + ", entry points " + Flag( s.bEntryPoints ) );
	if ( !s.sTools.empty() )
		out.Value( 3, "tools: " + s.sTools );
	if ( s.bTimingHrd ) {
		QWORD n = 0, d = 0;
		out.Value( 3, "timing: num_units_in_tick " + Num( s.nUnitsInTick ) + ", time_scale " + Num( s.nTimeScale ) + (s.nElementalDuration > 1 ? ", elemental duration " + Num( s.nElementalDuration ) : std::string())
			+ (TimingFps( EH26x::Vvc, s.nUnitsInTick * std::max( s.nElementalDuration, 1u ), s.nTimeScale, n, d ) ? " -> " + FormatFrameRate( n, d ) + " fps" : std::string()) );
		if ( s.hrd.bPresent )
			out.Value( 3, HrdText( "HRD", s.hrd ) );
	}
	out.Value( 3, "field_seq_flag " + Flag( s.bFieldSeq ) );
	if ( s.vui.bPresent )
		VuiOutput( EH26x::Vvc, s.vui, s.nWidth, s.nHeight, out );
	else if ( s.bComplete )
		out.Value( 3, "VUI: not present" );
	if ( !s.bComplete )
		out.Alert( ESeverity::Info, "SPS not decoded completely (truncated or not supported syntax)" );
	out.End();
}

// 7.3.2.5 pic_parameter_set_rbsp(), tile and rectangular slice layout from 6.5.1
static unsigned CeilLog2( unsigned n )
{
	unsigned b = 0;
	while ( b < 31 && (1u << b) < n )
		++b;
	return b;
}

// explicit sizes, then the last one repeated, the rest at the end (6.5.1, colWidth/RowHeight)
static std::vector<unsigned> VvcTileSizes( const std::vector<unsigned>& vExplicit, unsigned nTotal )
{
	std::vector<unsigned> v;
	unsigned nRemaining = nTotal;
	for ( unsigned n : vExplicit ) {
		if ( n > nRemaining )
			return {}; // invalid
		v.push_back( n );
		nRemaining -= n;
	}
	const unsigned nUniform = vExplicit.empty() ? nTotal : vExplicit.back();
	while ( nUniform && nRemaining >= nUniform && v.size() < 1024 ) {
		v.push_back( nUniform );
		nRemaining -= nUniform;
	}
	if ( nRemaining > 0 )
		v.push_back( nRemaining );
	return v;
}

static void ParseVvcPps( CBitReader& br, VvcPps& p )
{
	p.nId = br.Bits( 6 );
	p.nSpsId = br.Bits( 4 );
	p.bMixedNalTypes = br.Bit();
	p.nWidth = UEc( br, 0xFFFFFF );
	p.nHeight = UEc( br, 0xFFFFFF );
	p.bConf = br.Bit();
	if ( p.bConf )
		for ( unsigned& n : p.aConf )
			n = UEc( br, 0xFFFFFF );
	p.bScalingWindow = br.Bit();
	if ( p.bScalingWindow )
		for ( int i = 0; i < 4; ++i )
			br.SE();
	p.bOutputFlag = br.Bit();
	p.bNoPicPartition = br.Bit();
	p.bSubpicIdMapping = br.Bit();
	if ( p.bSubpicIdMapping ) {
		if ( !p.bNoPicPartition )
			p.nSubpics = UEc( br, 600 ) + 1;
		p.nSubpicIdLen = UEc( br, 15 ) + 1;
		for ( unsigned i = 0; i < p.nSubpics && !br.Overrun(); ++i )
			p.vSubpicIds.push_back( br.Bits( (int)p.nSubpicIdLen ) );
	}
	if ( !p.bNoPicPartition ) {
		p.nLog2Ctu = br.Bits( 2 ) + 5;
		const unsigned nCtb = 1u << p.nLog2Ctu;
		const unsigned nPicW = (p.nWidth + nCtb - 1) / nCtb, nPicH = (p.nHeight + nCtb - 1) / nCtb;
		const unsigned nExpCols = UEc( br, 1024 ) + 1, nExpRows = UEc( br, 1024 ) + 1;
		std::vector<unsigned> vCols, vRows;
		for ( unsigned i = 0; i < nExpCols && !br.Overrun(); ++i )
			vCols.push_back( UEc( br, 0xFFFF ) + 1 );
		for ( unsigned i = 0; i < nExpRows && !br.Overrun(); ++i )
			vRows.push_back( UEc( br, 0xFFFF ) + 1 );
		p.vColW = VvcTileSizes( vCols, nPicW );
		p.vRowH = VvcTileSizes( vRows, nPicH );
		if ( p.vColW.empty() || p.vRowH.empty() ) {
			p.bTruncated = true; // tile sizes larger than the picture
			return;
		}
		const unsigned nCols = (unsigned)p.vColW.size(), nRows = (unsigned)p.vRowH.size(), nTiles = nCols * nRows;
		if ( nTiles > 1 ) {
			p.bLoopAcrossTiles = br.Bit();
			p.bRectSlice = br.Bit();
		}
		if ( p.bRectSlice )
			p.bSingleSlicePerSubpic = br.Bit();
		std::vector<unsigned> vColX( nCols + 1, 0 ), vRowY( nRows + 1, 0 );
		for ( unsigned i = 0; i < nCols; ++i )
			vColX[i + 1] = vColX[i] + p.vColW[i];
		for ( unsigned i = 0; i < nRows; ++i )
			vRowY[i + 1] = vRowY[i] + p.vRowH[i];
		unsigned nSlicesMinus1 = 0;
		if ( p.bRectSlice && !p.bSingleSlicePerSubpic ) {
			nSlicesMinus1 = UEc( br, 1000 );
			p.nSlices = nSlicesMinus1 + 1;
			bool bTileIdxDelta = false;
			if ( nSlicesMinus1 > 1 )
				bTileIdxDelta = br.Bit();
			// interleaved syntax and derivation of SliceTopLeftTileIdx / NumSlicesInTile
			long long nTileIdx = 0;
			unsigned nPrevHeight = 0;
			for ( unsigned i = 0; i <= nSlicesMinus1 && !br.Overrun(); ++i ) {
				if ( nTileIdx < 0 || nTileIdx >= (long long)nTiles ) {
					p.bPartitionComplete = false;
					break;
				}
				const unsigned nTileX = (unsigned)nTileIdx % nCols, nTileY = (unsigned)nTileIdx / nCols;
				unsigned nWidth = 0, nHeight = 0; // _minus1
				if ( i < nSlicesMinus1 ) {
					if ( nTileX != nCols - 1 )
						nWidth = UEc( br, nCols );
					if ( nTileY != nRows - 1 && (bTileIdxDelta || nTileX == 0) )
						nHeight = UEc( br, nRows );
					else if ( !bTileIdxDelta && nTileX > 0 )
						nHeight = nPrevHeight; // inferred
				} else {
					nWidth = nCols - nTileX - 1;
					nHeight = nRows - nTileY - 1;
				}
				nPrevHeight = nHeight;
				unsigned nInTile = 1;
				if ( i < nSlicesMinus1 && nWidth == 0 && nHeight == 0 && p.vRowH[nTileY] > 1 ) {
					const unsigned nExp = UEc( br, p.vRowH[nTileY] );
					std::vector<unsigned> vExp;
					for ( unsigned j = 0; j < nExp && !br.Overrun(); ++j )
						vExp.push_back( UEc( br, p.vRowH[nTileY] ) + 1 );
					if ( nExp ) {
						const std::vector<unsigned> vH = VvcTileSizes( vExp, p.vRowH[nTileY] );
						nInTile = std::max<unsigned>( 1, (unsigned)vH.size() );
						unsigned y = vRowY[nTileY];
						for ( unsigned h : vH ) {
							p.vSliceCtu.emplace_back( vColX[nTileX], y );
							y += h;
						}
					}
				}
				if ( nInTile == 1 )
					p.vSliceCtu.emplace_back( vColX[nTileX], vRowY[nTileY] );
				i += nInTile - 1;
				if ( bTileIdxDelta && i < nSlicesMinus1 )
					nTileIdx += SEc( br, -(int)nTiles, (int)nTiles );
				else if ( i < nSlicesMinus1 ) {
					nTileIdx += nWidth + 1;
					if ( nTileIdx % nCols == 0 )
						nTileIdx += (long long)nHeight * nCols;
				}
			}
			if ( p.vSliceCtu.size() != p.nSlices )
				p.bPartitionComplete = false;
		}
		if ( !p.bRectSlice || p.bSingleSlicePerSubpic || nSlicesMinus1 > 0 )
			p.bLoopAcrossSlices = br.Bit();
	}
	p.bCabacInit = br.Bit();
	for ( unsigned& n : p.aNumRefIdxDefault )
		n = UEc( br, 14 ) + 1;
	p.bRpl1IdxPresent = br.Bit();
	p.bWeighted = br.Bit();
	p.bWeightedBi = br.Bit();
	p.bWraparound = br.Bit();
	if ( p.bWraparound )
		br.UE(); // pps_pic_width_minus_wraparound_offset
	p.nInitQp = 26 + SEc( br, -100, 100 );
	p.bCuQpDelta = br.Bit();
	p.bChromaToolOffsets = br.Bit();
	if ( p.bChromaToolOffsets ) {
		br.SE(); // pps_cb_qp_offset
		br.SE(); // pps_cr_qp_offset
		const bool bJoint = br.Bit();
		if ( bJoint )
			br.SE();
		br.Bits( 1 ); // pps_slice_chroma_qp_offsets_present_flag
		p.bCuChromaQpOffsetList = br.Bit();
		if ( p.bCuChromaQpOffsetList ) {
			const unsigned nLen = UEc( br, 5 ) + 1;
			for ( unsigned i = 0; i < nLen && !br.Overrun(); ++i ) {
				br.SE();
				br.SE();
				if ( bJoint )
					br.SE();
			}
		}
	}
	p.bDbfControl = br.Bit();
	if ( p.bDbfControl ) {
		p.bDbfOverride = br.Bit();
		p.bDbfDisabled = br.Bit();
		if ( !p.bNoPicPartition && p.bDbfOverride )
			p.bDbfInPh = br.Bit();
		if ( !p.bDbfDisabled ) {
			br.SE();
			br.SE();
			if ( p.bChromaToolOffsets )
				for ( int i = 0; i < 4; ++i )
					br.SE();
		}
	}
	if ( !p.bNoPicPartition ) {
		p.bRplInPh = br.Bit();
		p.bSaoInPh = br.Bit();
		p.bAlfInPh = br.Bit();
		if ( (p.bWeighted || p.bWeightedBi) && p.bRplInPh )
			p.bWpInPh = br.Bit();
		p.bQpDeltaInPh = br.Bit();
	}
	p.bPhExtension = br.Bit();
	p.bShExtension = br.Bit();
	br.Bits( 1 ); // pps_extension_flag
	p.bTruncated = br.Overrun();
	p.bValid = !p.bTruncated;
	p.bComplete = p.bValid;
}

static void VvcPpsOutput( const VvcPps& p, CCodecOutput& out )
{
	out.Begin( 2, "PPS id " + Num( p.nId ) + " (SPS " + Num( p.nSpsId ) + "): " + Num( p.nWidth ) + "x" + Num( p.nHeight ) + (p.bMixedNalTypes ? ", mixed NAL unit types" : "") );
	out.Value( 3, "conformance window " + Flag( p.bConf ) + ", scaling window " + Flag( p.bScalingWindow ) + ", output_flag_present " + Flag( p.bOutputFlag )
		+ ", no_pic_partition " + Flag( p.bNoPicPartition ) );
	if ( !p.bNoPicPartition && !p.vColW.empty() ) {
		std::string s = "CTU " + Num( (QWORD)1 << p.nLog2Ctu ) + ", tiles " + Num( (QWORD)p.vColW.size() ) + "x" + Num( (QWORD)p.vRowH.size() );
		if ( p.bRectSlice )
			s += p.bSingleSlicePerSubpic ? ", one rectangular slice per subpicture" : ", " + Num( p.nSlices ) + (p.nSlices == 1 ? " rectangular slice" : " rectangular slices");
		else
			s += ", raster scan slices";
		s += ", loop filter across tiles " + Flag( p.bLoopAcrossTiles ) + ", across slices " + Flag( p.bLoopAcrossSlices );
		out.Value( 3, s );
		if ( !p.bPartitionComplete )
			out.Alert( ESeverity::Warning, "PPS: the rectangular slice layout does not fit the tiles!" );
	}
	if ( p.bSubpicIdMapping )
		out.Value( 3, "subpicture ids (" + Num( p.nSubpics ) + ", " + Num( p.nSubpicIdLen ) + " bit)" );
	if ( p.bValid ) {
		std::string s = "init_qp " + SNum( p.nInitQp ) + ", num_ref_idx_default_active " + Num( p.aNumRefIdxDefault[0] ) + "/" + Num( p.aNumRefIdxDefault[1] );
		if ( p.bCabacInit ) Append( s, "cabac_init" );
		if ( p.bWeighted || p.bWeightedBi ) Append( s, std::string( "weighted prediction" ) + (p.bWeighted && p.bWeightedBi ? " P/B" : p.bWeighted ? " P" : " B") );
		if ( p.bWraparound ) Append( s, "wraparound" );
		if ( p.bCuQpDelta ) Append( s, "cu_qp_delta" );
		if ( p.bChromaToolOffsets ) Append( s, "chroma QP offsets" );
		if ( p.bDbfControl ) Append( s, std::string( "deblocking " ) + (p.bDbfDisabled ? "disabled" : "enabled") + (p.bDbfOverride ? " (override)" : "") );
		std::string sPh;
		if ( p.bRplInPh ) Append( sPh, "RPL" );
		if ( p.bWpInPh ) Append( sPh, "weights" );
		if ( p.bSaoInPh ) Append( sPh, "SAO" );
		if ( p.bAlfInPh ) Append( sPh, "ALF" );
		if ( p.bQpDeltaInPh ) Append( sPh, "QP delta" );
		if ( p.bDbfInPh ) Append( sPh, "deblocking" );
		if ( !sPh.empty() )
			s += "; in the picture header: " + sPh;
		out.Value( 3, s );
	}
	if ( p.bTruncated )
		out.Alert( ESeverity::Warning, "PPS truncated or invalid!" );
	out.End();
}


// -------------------------------------------------------------------------------------------------------------------------
// ITU-T T.35

struct T35Facts {
	bool bHdr10Plus = false, bCaptions = false, bAfd = false, bBar = false, bDolby = false, bHdrVivid = false;
	unsigned nCc608 = 0, nCc708 = 0;
	int nAfd = -1;
};

const char* AfdName( unsigned n )
{
	switch ( n ) {
	case 2: return "box 16:9 (top)";
	case 3: return "box 14:9 (top)";
	case 4: return "box > 16:9 (center)";
	case 8: return "full frame (as coded)";
	case 9: return "4:3 (center)";
	case 10: return "16:9 (center)";
	case 11: return "14:9 (center)";
	case 13: return "4:3 (with shoot and protect 14:9 center)";
	case 14: return "16:9 (with shoot and protect 14:9 center)";
	case 15: return "16:9 (with shoot and protect 4:3 center)";
	}
	return nullptr;
}

// ATSC A/53 cc_data(): counts the valid CEA-608 and CEA-708 (DTVCC) byte pairs
static std::string DecodeCcData( const BYTE* p, size_t n, T35Facts& f )
{
	if ( n < 2 )
		return "cc_data truncated!";
	const unsigned nCount = p[0] & 0x1F;
	const bool bProcess = (p[0] & 0x40) != 0;
	unsigned n608 = 0, n708 = 0;
	for ( unsigned i = 0; i < nCount && 2 + 3 * (size_t)i + 3 <= n; ++i ) {
		const BYTE b = p[2 + 3 * i];
		if ( !(b & 0x04) )
			continue;
		((b & 3) < 2 ? n608 : n708)++;
	}
	f.bCaptions = true;
	f.nCc608 += n608;
	f.nCc708 += n708;
	std::string s = "ATSC A/53 closed captions (cc_data): cc_count " + Num( nCount ) + ", valid CEA-608 pairs " + Num( n608 ) + ", CEA-708 (DTVCC) pairs " + Num( n708 );
	if ( !bProcess )
		s += ", process_cc_data_flag 0";
	if ( 2 + 3 * (size_t)nCount > n )
		s += " (truncated!)";
	return s;
}

// ITU-T T.35 message (country code, provider code, ...); HDR10+ fields decoded, ATSC captions/AFD/bar data recognized
static std::string DecodeT35Ex( const BYTE* p, size_t n, T35Facts& f )
{
	if ( n < 1 )
		return "empty";
	size_t pos = 0;
	const unsigned nCountry = p[pos++];
	std::string s = "country code 0x" + ToHexString( (BYTE)nCountry ) + (nCountry == 0xB5 ? " (United States)" : nCountry == 0x26 ? " (China)" : "");
	if ( nCountry == 0xFF ) {
		if ( pos >= n )
			return s + ", truncated!";
		s += ", extension 0x" + ToHexString( p[pos++] );
	}
	if ( pos + 2 > n )
		return s + ", truncated!";
	const DWORD nProvider = BE16( p + pos );
	pos += 2;
	s += ", provider code 0x" + ToHexString( (WORD)nProvider ) + (nProvider == 0x003C ? " (Samsung)" : nProvider == 0x003B ? " (Dolby)"
		: (nCountry == 0xB5 && nProvider == 0x0031) ? " (ATSC)" : (nCountry == 0xB5 && nProvider == 0x002F) ? " (DirecTV)" : "");
	if ( nCountry == 0xB5 && (nProvider == 0x0031 || nProvider == 0x002F) ) {
		if ( nProvider == 0x002F ) { // DirecTV: user_data_type_code directly
			if ( pos >= n )
				return s + ", truncated!";
			pos++;
		}
		if ( pos + 4 > n )
			return s + ", truncated!";
		const DWORD nId = BE32( p + pos );
		pos += 4;
		if ( nId == 0x47413934 ) { // 'GA94'
			if ( pos >= n )
				return s + ", GA94, truncated!";
			const unsigned nType = p[pos++];
			if ( nType == 0x03 )
				return s + ", GA94, " + DecodeCcData( p + pos, n - pos, f );
			if ( nType == 0x06 ) {
				f.bBar = true;
				return s + ", GA94, bar data";
			}
			return s + ", GA94, user_data_type_code " + Hex( nType, 2 );
		}
		if ( nId == 0x44544731 ) { // 'DTG1'
			f.bAfd = true;
			if ( pos >= n )
				return s + ", AFD (DTG1), truncated!";
			if ( !(p[pos] & 0x40) )
				return s + ", AFD (DTG1), active_format_flag 0";
			if ( pos + 1 >= n )
				return s + ", AFD (DTG1), truncated!";
			f.nAfd = p[pos + 1] & 0x0F;
			return s + ", active format description (DTG1): " + Named( (unsigned)f.nAfd, AfdName( (unsigned)f.nAfd ) );
		}
		return s + ", user identifier " + Hex( nId, 8 ) + ", " + Num( n - pos ) + " payload bytes";
	}
	if ( pos + 2 > n )
		return s + ", truncated!";
	const DWORD nOriented = BE16( p + pos );
	pos += 2;
	s += ", provider oriented code 0x" + ToHexString( (WORD)nOriented );
	if ( nCountry == 0x26 && nProvider == 0x0004 && nOriented == 0x0005 ) {
		f.bHdrVivid = true;
		return s + " (HDR Vivid, CUVA 005), " + Num( n - pos ) + " payload bytes";
	}
	if ( nCountry == 0xB5 && nProvider == 0x003B ) {
		f.bDolby = true;
		return s + " (Dolby Vision metadata), " + Num( n - pos ) + " payload bytes";
	}
	if ( !(nCountry == 0xB5 && nProvider == 0x003C && nOriented == 0x0001) )
		return s + ", " + ToString( n - pos ) + " payload bytes";
	if ( pos + 2 > n )
		return s + ", truncated!";
	const unsigned nApp = p[pos];
	const unsigned nVersion = p[pos + 1];
	pos += 2;
	s += ", application identifier " + ToString( nApp ) + (nApp == 4 ? " (HDR10+, SMPTE ST 2094-40)" : "") + ", application version " + ToString( nVersion );
	if ( nApp != 4 )
		return s;
	f.bHdr10Plus = true;
	CBitReader br( p + pos, n - pos );
	const unsigned nWindows = (unsigned)br.Get( 2 );
	for ( unsigned w = 1; w < nWindows; ++w ) { // window geometry
		for ( int i = 0; i < 6; ++i )
			br.Get( 16 );
		br.Get( 8 );
		for ( int i = 0; i < 3; ++i )
			br.Get( 16 );
		br.Get( 1 );
	}
	const DWORD nTargetMax = (DWORD)br.Get( 27 );
	if ( br.Get( 1 ) ) { // targeted_system_display_actual_peak_luminance
		const unsigned nRows = (unsigned)br.Get( 5 ), nCols = (unsigned)br.Get( 5 );
		for ( unsigned i = 0; i < nRows * nCols && !br.Overrun(); ++i )
			br.Get( 4 );
	}
	s += ", windows " + ToString( nWindows ) + ", targeted system display maximum luminance " + ToString( nTargetMax );
	if ( nWindows >= 1 ) {
		const DWORD nR = (DWORD)br.Get( 17 ), nG = (DWORD)br.Get( 17 ), nB = (DWORD)br.Get( 17 );
		const DWORD nAvg = (DWORD)br.Get( 17 );
		const unsigned nPercentiles = (unsigned)br.Get( 4 );
		s += ", maxscl " + ToString( nR ) + "/" + ToString( nG ) + "/" + ToString( nB ) + ", average maxrgb " + ToString( nAvg ) + ", " + ToString( nPercentiles )
			+ " distribution percentiles";
	}
	if ( br.Overrun() )
		s += " (truncated!)";
	return s;
}

std::string DecodeT35( std::span<const BYTE> data, bool* pHdr10Plus )
{
	T35Facts f;
	const std::string s = DecodeT35Ex( data.data(), data.size(), f );
	if ( pHdr10Plus )
		*pHdr10Plus = f.bHdr10Plus;
	return s;
}

// -------------------------------------------------------------------------------------------------------------------------
// SEI

// what the SEI parser needs from the active parameter sets
struct SeiContext {
	bool bAvcCpbDpb = false, bAvcPicStruct = false;
	unsigned nCpbRemovalLen = 24, nDpbOutputLen = 24;
	bool bHevcFrameField = false;
};

struct SeiMsg {
	unsigned nType = 0;
	size_t nSize = 0;
	bool bSuffix = false;
	std::string sText;                 // one line (verbosity 2)
	std::vector<std::string> vDetail;  // more lines (verbosity 3)
	int nRecovery = -1;             // recovery_frame_cnt / recovery_poc_cnt
	bool bBrokenLink = false;
	int nPicStruct = -1;
	T35Facts t35;
	bool bEncoder = false;          // x264/x265/... settings string
	std::string sEncoder;              // the full string
	bool bMdcv = false, bCll = false;
	unsigned nMaxCll = 0, nMaxFall = 0;
	unsigned nHashType = 256;
};

static const char* AvcPicStructName( unsigned n )
{
	static constexpr const char* s_a[] = { "frame", "top field", "bottom field", "top field, bottom field", "bottom field, top field",
		"top, bottom, top repeated", "bottom, top, bottom repeated", "frame doubling", "frame tripling" };
	return n < std::size( s_a ) ? s_a[n] : nullptr;
}

static const char* HevcPicStructName( unsigned n )
{
	static constexpr const char* s_a[] = { "frame", "top field", "bottom field", "top field, bottom field", "bottom field, top field",
		"top, bottom, top repeated", "bottom, top, bottom repeated", "frame doubling", "frame tripling", "top field paired with previous bottom",
		"bottom field paired with previous top", "top field paired with next bottom", "bottom field paired with next top" };
	return n < std::size( s_a ) ? s_a[n] : nullptr;
}

static std::string Chromaticity( unsigned x, unsigned y ) { return "(" + Fixed( x / 50000.0, 4 ) + ", " + Fixed( y / 50000.0, 4 ) + ")"; }

// known encoder strings in user data unregistered
static bool IsEncoderString( const std::string& s )
{
	static constexpr const char* s_a[] = { "x264 - core", "x265 (build", "x265 - ", "Lavc", "Lavf", "kvazaar", "SVT-HEVC", "VVenC", "uvg266", "NVENC", "MainConcept", "Elecard", "Ateme", "DivX" };
	for ( const char* p : s_a )
		if ( s.find( p ) != std::string::npos )
			return true;
	return false;
}

static void DecodeSeiPayload( EH26x e, unsigned nType, const BYTE* p, size_t n, const SeiContext& ctx, SeiMsg& m )
{
	CBitReader br( p, n );
	switch ( nType ) {
	case 0: // buffering period
		m.sText = "SPS id " + Num( UEc( br, 1000 ) );
		break;
	case 1: // pic timing
		if ( e == EH26x::Avc ) {
			if ( ctx.bAvcCpbDpb ) {
				br.Skip( ctx.nCpbRemovalLen );
				br.Skip( ctx.nDpbOutputLen );
			}
			if ( ctx.bAvcPicStruct ) {
				m.nPicStruct = (int)br.Bits( 4 );
				m.sText = "pic_struct " + Named( (unsigned)m.nPicStruct, AvcPicStructName( (unsigned)m.nPicStruct ) );
			}
		} else if ( e == EH26x::Hevc && ctx.bHevcFrameField ) {
			m.nPicStruct = (int)br.Bits( 4 );
			const unsigned nScan = br.Bits( 2 );
			m.sText = "pic_struct " + Named( (unsigned)m.nPicStruct, HevcPicStructName( (unsigned)m.nPicStruct ) ) + ", source_scan_type " + Num( nScan )
				+ (nScan == 0 ? " (interlaced)" : nScan == 1 ? " (progressive)" : "") + ", duplicate_flag " + Flag( br.Bit() );
		}
		if ( br.Overrun() ) {
			m.nPicStruct = -1;
			m.sText = "truncated!";
		}
		break;
	case 4: // ITU-T T.35
		m.sText = DecodeT35Ex( p, n, m.t35 );
		break;
	case 5: { // user data unregistered
		if ( n < 16 ) {
			m.sText = "truncated!";
			break;
		}
		std::string sUuid;
		for ( int i = 0; i < 16; ++i )
			sUuid += ToHexString( p[i] ) + ((i == 3 || i == 5 || i == 7 || i == 9) ? "-" : "");
		bool bPrintable = false;
		const std::string s = AsciiText( p + 16, n - 16, 65536, bPrintable );
		if ( bPrintable && IsEncoderString( s ) ) {
			m.bEncoder = true;
			m.sEncoder = ToT( s );
			const size_t nOptions = s.find( "options: " );
			std::string sShort = ToT( nOptions != std::string::npos ? s.substr( 0, nOptions ) : s.substr( 0, std::min<size_t>( s.size(), 120 ) ) );
			while ( !sShort.empty() && (sShort.back() == ' ' || sShort.back() == '-') )
				sShort.pop_back();
			m.sText = "encoder: " + sShort + (nOptions != std::string::npos || s.size() > 120 ? " (settings at verbosity 3)" : "");
			if ( nOptions != std::string::npos ) {
				for ( const auto& t : Wrap( ToT( s.substr( nOptions + 9 ) ), 160 ) )
					m.vDetail.push_back( "settings: " + t );
			} else if ( s.size() > 120 )
				for ( const auto& t : Wrap( ToT( s ), 160 ) )
					m.vDetail.push_back( t );
		} else if ( bPrintable )
			m.sText = "UUID " + sUuid + ", text \"" + ToT( s.substr( 0, 120 ) ) + (s.size() > 120 ? "...\"" : "\"");
		else
			m.sText = "UUID " + sUuid + ", " + Num( n - 16 ) + " bytes";
		break; }
	case 6: // recovery point
		if ( e == EH26x::Avc ) {
			m.nRecovery = (int)UEc( br, 0xFFFF );
			const bool bExact = br.Bit();
			m.bBrokenLink = br.Bit();
			m.sText = "recovery_frame_cnt " + SNum( m.nRecovery ) + ", exact_match " + Flag( bExact ) + ", broken_link " + Flag( m.bBrokenLink );
		} else {
			const int n2 = br.SE();
			m.nRecovery = n2 < 0 ? 0 : n2;
			const bool bExact = br.Bit();
			m.bBrokenLink = br.Bit();
			m.sText = "recovery_poc_cnt " + SNum( n2 ) + ", exact_match " + Flag( bExact ) + ", broken_link " + Flag( m.bBrokenLink );
		}
		if ( br.Overrun() ) {
			m.nRecovery = -1;
			m.sText = "truncated!";
		}
		break;
	case 19: // film grain characteristics
		if ( br.Bit() )
			m.sText = "cancel";
		else {
			const unsigned nModel = br.Bits( 2 );
			m.sText = "film_grain_model_id " + Num( nModel ) + (nModel == 0 ? " (frequency filtering)" : nModel == 1 ? " (auto-regression)" : "");
		}
		break;
	case 45: { // frame packing arrangement
		static constexpr const char* s_a[] = { "checkerboard", "column interleaving", "row interleaving", "side-by-side", "top-bottom",
			"temporal interleaving (frame alternation)", "2D (no packing)", "tile format" };
		const unsigned nId = UEc( br, 0xFFFF );
		if ( br.Bit() ) {
			m.sText = "id " + Num( nId ) + ", cancel";
			break;
		}
		const unsigned t = br.Bits( 7 );
		const bool bQuincunx = br.Bit();
		const unsigned nInterp = br.Bits( 6 );
		m.sText = "id " + Num( nId ) + ", type " + Named( t, t < std::size( s_a ) ? s_a[t] : nullptr ) + (bQuincunx ? ", quincunx sampling" : "")
			+ ", content_interpretation_type " + Num( nInterp ) + (nInterp == 1 ? " (frame 0 = left view)" : nInterp == 2 ? " (frame 0 = right view)" : "");
		break; }
	case 47: // display orientation
		if ( br.Bit() ) // display_orientation_cancel_flag
			m.sText = "cancel";
		else {
			const bool bHor = br.Bit(), bVer = br.Bit();
			const unsigned nRot = br.Bits( 16 );
			m.sText = "hor_flip " + Flag( bHor ) + ", ver_flip " + Flag( bVer ) + ", anticlockwise rotation " + Fixed( nRot * 360.0 / 65536.0, 1 ) + " degrees";
		}
		break;
	case 137: { // mastering display colour volume
		if ( n < 24 ) {
			m.sText = "truncated!";
			break;
		}
		unsigned a[8];
		for ( int i = 0; i < 8; ++i )
			a[i] = BE16( p + 2 * i );
		const DWORD nMax = BE32( p + 16 ), nMin = BE32( p + 20 );
		m.bMdcv = true;
		m.sText = "primaries G" + Chromaticity( a[0], a[1] ) + " B" + Chromaticity( a[2], a[3] ) + " R" + Chromaticity( a[4], a[5] ) + ", white point"
			+ Chromaticity( a[6], a[7] ) + ", luminance max " + Fixed( nMax / 10000.0, 4 ) + " cd/m2, min " + Fixed( nMin / 10000.0, 4 ) + " cd/m2";
		break; }
	case 144: // content light level info
		if ( n < 4 ) {
			m.sText = "truncated!";
			break;
		}
		m.bCll = true;
		m.nMaxCll = BE16( p );
		m.nMaxFall = BE16( p + 2 );
		m.sText = "MaxCLL " + Num( m.nMaxCll ) + " cd/m2, MaxFALL " + Num( m.nMaxFall ) + " cd/m2";
		break;
	case 147: // alternative transfer characteristics
		if ( n < 1 ) {
			m.sText = "truncated!";
			break;
		}
		m.sText = "preferred_transfer_characteristics " + TransferCharacteristics( p[0] );
		break;
	default:
		if ( e == EH26x::Avc )
			break;
		switch ( nType ) {
		case 129: // active parameter sets
			m.sText = "active VPS id " + Num( br.Bits( 4 ) );
			break;
		case 132: { // decoded picture hash
			if ( n < 1 ) {
				m.sText = "truncated!";
				break;
			}
			m.nHashType = p[0];
			m.sText = "hash_type " + Named( p[0], p[0] == 0 ? "MD5" : p[0] == 1 ? "CRC" : p[0] == 2 ? "checksum" : nullptr );
			break; }
		case 136: { // time code
			const unsigned nTs = br.Bits( 2 );
			for ( unsigned i = 0; i < nTs && m.sText.empty() && !br.Overrun(); ++i ) {
				if ( !br.Bit() )
					continue;
				br.Bits( 1 + 5 ); // units_field_based_flag, counting_type
				const bool bFull = br.Bit();
				br.Bits( 2 ); // discontinuity, cnt_dropped
				const unsigned nFrames = br.Bits( 9 );
				unsigned h = 0, mi = 0, se = 0;
				if ( bFull ) {
					se = br.Bits( 6 );
					mi = br.Bits( 6 );
					h = br.Bits( 5 );
				} else if ( br.Bit() ) {
					se = br.Bits( 6 );
					if ( br.Bit() ) {
						mi = br.Bits( 6 );
						if ( br.Bit() )
							h = br.Bits( 5 );
					}
				}
				if ( !br.Overrun() ) {
					char sz[32];
					sprintf_s( sz, "%02u:%02u:%02u:%02u", h, mi, se, nFrames );
					m.sText = "time code " + std::string( sz );
				}
			}
			break; }
		case 165: // alpha channel info
			if ( br.Bit() )
				m.sText = "cancel";
			else {
				const unsigned nUse = br.Bits( 3 );
				const unsigned nDepth = br.Bits( 3 ) + 8;
				m.sText = "alpha_channel_use_idc " + Num( nUse ) + (nUse == 0 ? " (multiply, straight alpha)" : nUse == 1 ? " (premultiplied)" : "") + ", bit depth " + Num( nDepth );
			}
			break;
		}
	}
}

// sei_rbsp(): all messages of one SEI NAL unit (rbsp without NAL header)
static void ParseSei( EH26x e, const BYTE* p, size_t n, bool bSuffix, const SeiContext& ctx, std::vector<SeiMsg>& v )
{
	size_t pos = 0;
	while ( pos < n && v.size() < 64 ) {
		if ( n - pos == 1 && p[pos] == 0x80 ) // rbsp_trailing_bits
			break;
		unsigned nType = 0;
		while ( pos < n && p[pos] == 0xFF && nType < 0x10000 ) {
			nType += 255;
			++pos;
		}
		if ( pos >= n )
			break;
		nType += p[pos++];
		size_t nSize = 0;
		while ( pos < n && p[pos] == 0xFF && nSize < 0x1000000 ) {
			nSize += 255;
			++pos;
		}
		if ( pos >= n )
			break;
		nSize += p[pos++];
		SeiMsg m;
		m.nType = nType;
		m.nSize = nSize;
		m.bSuffix = bSuffix;
		const size_t nAvail = std::min( nSize, n - pos );
		DecodeSeiPayload( e, nType, p + pos, nAvail, ctx, m );
		if ( nAvail < nSize && m.sText.find( "truncated" ) == std::string::npos )
			m.sText += m.sText.empty() ? "truncated!" : " (truncated!)";
		v.push_back( std::move( m ) );
		pos += nAvail;
	}
}

static std::string SeiLine( EH26x e, const SeiMsg& m )
{
	const char* sName = SeiPayloadName( e, m.nType );
	std::string s = (sName ? std::string( sName ) : "payload type " + Num( m.nType )) + " (" + Num( m.nSize ) + " bytes)";
	if ( !m.sText.empty() )
		s += ": " + m.sText;
	return s;
}

static void SeiOutput( EH26x e, const std::vector<SeiMsg>& v, CCodecOutput& out )
{
	for ( const auto& m : v ) {
		out.Value( 2, "SEI " + SeiLine( e, m ) );
		for ( const auto& d : m.vDetail )
			out.Value( 3, "  " + d );
	}
}


// -------------------------------------------------------------------------------------------------------------------------
// output helpers

// copies the lines of src into dst below the current position, keeping the tree structure
static void Replay( const CCodecOutput& src, CCodecOutput& dst )
{
	const auto& v = src.Lines();
	int nOpen = 0;
	for ( size_t i = 0; i < v.size(); ++i ) {
		const CCodecLine& l = v[i];
		while ( nOpen > l.nDepth ) {
			dst.End();
			--nOpen;
		}
		if ( l.eSeverity != ESeverity::None )
			dst.Alert( l.eSeverity, l.sText );
		else if ( i + 1 < v.size() && v[i + 1].nDepth > l.nDepth ) {
			dst.Begin( l.nLevel, l.sText );
			++nOpen;
		} else
			dst.Value( l.nLevel, l.sText );
	}
	while ( nOpen-- > 0 )
		dst.End();
}

static std::string Interval( QWORD nMin, QWORD nMax, QWORD nSum, QWORD nCount )
{
	if ( nCount == 0 )
		return "-";
	if ( nMin == nMax )
		return Num( nMin );
	return "avg " + Fixed( (double)nSum / (double)nCount, 1 ) + " (min " + Num( nMin ) + ", max " + Num( nMax ) + ")";
}

struct IntervalStat {
	QWORD nLast = (QWORD)-1, nMin = 0, nMax = 0, nSum = 0, nCount = 0;
	void Add( QWORD nPos )
	{
		if ( nLast != (QWORD)-1 && nPos > nLast ) {
			const QWORD d = nPos - nLast;
			nMin = nCount ? std::min( nMin, d ) : d;
			nMax = std::max( nMax, d );
			nSum += d;
			++nCount;
		}
		nLast = nPos;
	}
	std::string Text() const { return Interval( nMin, nMax, nSum, nCount ); }
};

// -------------------------------------------------------------------------------------------------------------------------
// CH26xStream implementation

struct CH26xStream::CImpl {
	explicit CImpl( EH26x e ) : e( e ) { info.eCodec = e; }

	EH26x e;
	unsigned nLengthSize = 0;
	std::string sKeyName = "container key frame flag";
	bool bDv = false, bDvRpu = false, bDvEl = false, bDvBl = false;
	unsigned nDvProfile = 0;
	H26xInfo info;

	// parameter sets by id (latest)
	std::map<unsigned, AvcSps> mAvcSps, mAvcSubset;
	std::map<unsigned, AvcPps> mAvcPps;
	std::map<unsigned, HevcVps> mHevcVps;
	std::map<unsigned, HevcSps> mHevcSps; // key: nuh_layer_id << 8 | id
	std::map<unsigned, HevcPps> mHevcPps;
	std::map<unsigned, VvcSps> mVvcSps;
	std::map<unsigned, VvcPps> mVvcPps;
	std::map<unsigned, VvcVps> mVvcVps;
	std::set<VvcApsKey> sVvcAps;                // received adaptation parameter sets
	QWORD aVvcApsCount[3] = {}, nVvcApsReserved = 0, nApsMissing = 0, nVvcSliceUnknown = 0, nVvcBadSubpicId = 0;
	unsigned nVvcFirstBadSubpicId = 0;
	std::string sFirstApsMissing;
	bool bVvcIrapSeen = false;
	QWORD nVvcRprPics = 0, nVvcSizeErrors = 0, nVvcSizeChanges = 0, nVvcPicSizes = 0, nVvcSubpicErrors = 0;
	unsigned nVvcLastSize = 0, nVvcMinW = 0xFFFFFFFF, nVvcMinH = 0xFFFFFFFF;
	std::string sVvcSizeError, sVvcSubpicError;

	// distinct parameter sets for the output
	struct PsOut { unsigned nType = 0; std::vector<BYTE> vData; CCodecOutput out; QWORD nCount = 0; };
	std::vector<PsOut> vPs;
	std::map<unsigned, unsigned> mPsDistinct;   // NAL type -> distinct count
	std::map<unsigned, QWORD> mPsTotal;         // NAL type -> count incl. configuration records
	std::map<unsigned, QWORD> mPsChanges;       // NAL type -> content changes for the same id
	std::map<unsigned, std::vector<BYTE>> mPsLast; // NAL type << 16 | id -> last content

	// SEI
	struct SeiStat { QWORD nCount = 0; SeiMsg first; unsigned nDistinctText = 1; std::string sLast; };
	std::map<unsigned, SeiStat> mSei;
	QWORD nSeiMsgs = 0;
	std::array<QWORD, 16> aPicStruct{};
	QWORD nCc608 = 0, nCc708 = 0, nCcMsgs = 0, nHdr10Plus = 0, nAfd = 0, nBar = 0, nDolbyT35 = 0, nHdrVivid = 0;
	std::map<unsigned, QWORD> mAfd;
	std::string sEncoder;

	// NAL units
	std::array<QWORD, 64> aNal{};
	std::array<QWORD, 64> aNalBytes{};
	QWORD nNals = 0, nForbidden = 0, nBadHeader = 0, nLengthErrors = 0, nAnnexBInLength = 0, nEmpty = 0;
	std::map<unsigned, QWORD> mLayerNals;
	std::array<QWORD, 8> aTid{};
	std::map<unsigned, QWORD> mLayerPics;      // HEVC/VVC nuh_layer_id > 0, AVC MVC view_id / SVC dependency_id
	bool bSvc = false, bMvc = false;
	QWORD nMissingPps = 0, nMissingSps = 0, nRedundant = 0, nBeforePps = 0;
	unsigned nFirstMissingPps = 0;

	// current picture
	struct Pic {
		bool bActive = false;
		unsigned nNalType = 0, nLayer = 0, nTid = 0;
		bool bIdr = false, bIrap = false, bCra = false, bBla = false, bGdr = false, bRasl = false, bRadl = false, bRef = true;
		bool bI = false, bP = false, bB = false, bSp = false, bSi = false, bUnknownType = false;
		bool bField = false, bBottom = false, bRecovery = false;
		// AVC first slice detection
		unsigned nFrameNum = 0, nPpsId = 0, nPocLsb = 0, nIdrPicId = 0, nRefIdc = 0;
		int nDeltaBottom = 0, aDelta[2] = {};
		unsigned nSlices = 0;
		// picture order count: AVC from the SPS (pAvcSps), HEVC/VVC from the slice/picture header lsb (bPocLsb)
		const AvcSps* pAvcSps = nullptr;
		bool bPocLsb = false, bNonRef = false; // bNonRef: VVC ph_non_ref_pic_flag
		unsigned nLog2MaxPocLsb = 4;
		int nDeclReorder = -1;                 // max_num_reorder_frames / sps_max_num_reorder_pics of the SPS, -1 unknown
	};
	Pic cur;

	// picture order count (base layer)
	bool bPocStarted = false, bSkipRasl = false, bPocFields = false;
	int nPrevPocMsb = 0, nPrevTid0Poc = 0;
	unsigned nPrevPocLsb = 0, nPrevFrameNum = 0, nPocPeriod = 0;
	long long nPrevFrameNumOffset = 0;
	std::vector<int> vPeriodPocs;          // POCs of the current period in decoding order (last 128, frames only)
	QWORD nPocPics = 0, nReorderOver = 0, nFirstReorderOver = 0;
	unsigned nReorderMax = 0;
	int nDeclReorder = -1;
	bool bPendingRecovery = false;
	int nPendingPicStruct = -1;

	// pictures (base layer / base view)
	QWORD nPics = 0, nFramePics = 0, nFieldPics = 0;
	QWORD nI = 0, nP = 0, nB = 0, nSp = 0, nSi = 0, nUnknownType = 0;
	QWORD nIdr = 0, nIrapCra = 0, nBla = 0, nGdr = 0, nRasl = 0, nRadl = 0, nRecoveryI = 0, nINonKey = 0;
	QWORD nRefB = 0, nBRun = 0, nMaxBRun = 0, nOpenGop = 0, nIntraOnlyPics = 0;
	bool bPrevNonKeyI = false, bPrevCra = false;
	IntervalStat keyInt, iInt;
	std::array<QWORD, 8> aTidPics{};

	// samples (Frame())
	QWORD nSamples = 0, nSamplesNoPic = 0, nSamplesMultiPic = 0, nIncomplete = 0;
	QWORD nSingleField = 0, nFirstSingleField = 0, nSameParity = 0, nFirstSameParity = 0; // AVC field pictures per sample
	QWORD nCKey = 0, nCKeyNonKey = 0, nCKeyRecovery = 0, nCKeyIntra = 0, nCKeyCra = 0, nCKeyGdr = 0, nMissedKey = 0;
	QWORD nFirstCKeyNonKey = 0, nFirstMissedKey = 0;
	H26xFrame frame;
	bool bInFrame = false;

	// raw byte stream
	std::vector<BYTE> vNal;
	QWORD nNalSize = 0, nNalOffset = 0, nStreamPos = 0;
	unsigned nTrailZeros = 0;
	bool bInNal = false;
	QWORD nLeadingBytes = 0;
	CCodecOutput* pStreamTrace = nullptr;
	unsigned nTraceAUs = 0;
	QWORD nAUs = 0, nAuOffset = 0;

	// NAL list of the current access unit for the trace
	std::vector<std::pair<unsigned, unsigned>> vAuNals;

	std::vector<BYTE> vRbsp;

	// ---------------------------------------------------------------------------------------------------------------------

	bool IsVcl( unsigned t ) const
	{
		switch ( e ) {
		case EH26x::Avc: return (t >= 1 && t <= 5) || t == 20 || t == 21;
		case EH26x::Hevc: return t < 32;
		default: return t < 12;
		}
	}
	// non-VCL NAL units that start a new access unit when they follow the VCL NAL units of a picture
	bool StartsAu( unsigned t ) const
	{
		switch ( e ) {
		case EH26x::Avc: return t == 6 || t == 7 || t == 8 || t == 9 || (t >= 14 && t <= 18);
		case EH26x::Hevc: return (t >= 32 && t <= 35) || t == 39 || (t >= 41 && t <= 44) || (t >= 48 && t <= 55);
		default: return (t >= 12 && t <= 17) || t == 19 || t == 20 || t == 23 || t == 26 || t == 27;
		}
	}
	std::string NalName( unsigned t ) const
	{
		const char* s = NalTypeName( e, t );
		return s ? std::string( s ) : "type " + Num( t );
	}

	void AddAuNal( unsigned t )
	{
		if ( !vAuNals.empty() && vAuNals.back().first == t )
			++vAuNals.back().second;
		else if ( vAuNals.size() < 32 )
			vAuNals.push_back( { t, 1 } );
	}
	std::string AuNalText() const
	{
		std::string s;
		for ( const auto& [t, n] : vAuNals )
			Append( s, NalName( t ) + (n > 1 ? " x" + Num( n ) : std::string()) );
		return s;
	}

	// ---------------------------------------------------------------------------------------------------------------------
	// parameter sets

	const AvcSps* AvcSpsForPps( unsigned nPpsId ) const
	{
		const auto p = mAvcPps.find( nPpsId );
		if ( p == mAvcPps.end() )
			return nullptr;
		const auto s = mAvcSps.find( p->second.nSpsId );
		return s == mAvcSps.end() ? nullptr : &s->second;
	}
	const AvcSps* AnyAvcSps() const { return mAvcSps.empty() ? nullptr : &mAvcSps.begin()->second; }
	const HevcSps* AnyHevcSps() const
	{
		for ( const auto& [k, s] : mHevcSps )
			if ( (k >> 8) == 0 )
				return &s;
		return mHevcSps.empty() ? nullptr : &mHevcSps.begin()->second;
	}

	void SetInfoAvc( const AvcSps& s )
	{
		if ( info.bSps || !s.bValid )
			return;
		info.bSps = true;
		info.nProfile = s.nProfile;
		info.nConstraints = s.nConstraints;
		info.nLevel = s.nLevel;
		info.nWidth = s.nWidth;
		info.nHeight = s.nHeight;
		info.nCodedWidth = s.nCodedW;
		info.nCodedHeight = s.nCodedH;
		info.nChromaFormat = s.nChroma;
		info.nBitDepthLuma = s.nDepthY;
		info.nBitDepthChroma = s.nDepthC;
		SetInfoVui( s.vui );
		info.bInterlaced = !s.bFrameMbsOnly;
	}
	void SetInfoVui( const H26xVui& v )
	{
		if ( v.bAspect ) {
			info.nSarW = v.nSarW;
			info.nSarH = v.nSarH;
		}
		if ( v.bTiming ) {
			info.nUnitsInTick = v.nUnitsInTick;
			info.bFixedFrameRate = v.bFixedFrameRate;
			info.nTimeScale = v.nTimeScale;
			QWORD n = 0, d = 0;
			if ( TimingFps( e, v.nUnitsInTick, v.nTimeScale, n, d ) ) {
				info.nFpsNum = n;
				info.nFpsDen = d;
			}
		}
		info.bColour = v.bColour;
		info.nPrimaries = v.nPrimaries;
		info.nTransfer = v.nTransfer;
		info.nMatrix = v.nMatrix;
		info.bFullRange = v.bFullRange;
	}
	void SetInfoHevc( const HevcSps& s )
	{
		if ( info.bSps || !s.bValid || s.bMultiLayerExt )
			return;
		info.bSps = true;
		info.nProfile = HevcEffectiveProfile( s.ptl );
		info.nLevel = s.ptl.nLevel;
		info.bHighTier = s.ptl.nTier != 0;
		info.nWidth = s.nWidth;
		info.nHeight = s.nHeight;
		info.nCodedWidth = s.nCodedW;
		info.nCodedHeight = s.nCodedH;
		info.nChromaFormat = s.nChroma;
		info.nBitDepthLuma = s.nDepthY;
		info.nBitDepthChroma = s.nDepthC;
		SetInfoVui( s.vui );
		info.bInterlaced = s.vui.bFieldSeq || s.ptl.bInterlaced;
	}
	void SetInfoVvc( const VvcSps& s )
	{
		if ( info.bSps || !s.bValid )
			return;
		info.bSps = true;
		info.nProfile = s.ptl.nProfile;
		info.nLevel = s.ptl.nLevel;
		info.bHighTier = s.ptl.nTier != 0;
		info.nWidth = s.nWidth;
		info.nHeight = s.nHeight;
		info.nCodedWidth = s.nMaxW;
		info.nCodedHeight = s.nMaxH;
		info.nChromaFormat = s.nChroma;
		info.nBitDepthLuma = info.nBitDepthChroma = s.nDepth;
		SetInfoVui( s.vui );
		info.bInterlaced = s.bFieldSeq || s.vui.bInterlaced;
		if ( s.bTimingHrd ) {
			QWORD n = 0, d = 0;
			if ( TimingFps( e, (DWORD)std::min<QWORD>( (QWORD)s.nUnitsInTick * std::max( s.nElementalDuration, 1u ), 0xFFFFFFFF ), s.nTimeScale, n, d ) ) {
				info.nUnitsInTick = s.nUnitsInTick;
				info.nTimeScale = s.nTimeScale;
				info.nFpsNum = n;
				info.nFpsDen = d;
			}
		}
	}

	// stores the decoded output of a parameter set if its content was not seen before
	void KeepPs( unsigned nType, unsigned nId, const BYTE* p, size_t n, CCodecOutput& o, CCodecOutput* pDirect )
	{
		if ( pDirect )
			Replay( o, *pDirect );
		const std::vector<BYTE> v( p, p + n );
		std::vector<BYTE>& last = mPsLast[(nType << 16) | (nId & 0xFFFF)];
		++mPsTotal[nType];
		if ( !last.empty() && last != v )
			++mPsChanges[nType];
		last = v;
		for ( auto& ps : vPs )
			if ( ps.nType == nType && ps.vData == v ) {
				++ps.nCount;
				return;
			}
		++mPsDistinct[nType];
		if ( mPsDistinct[nType] > 4 || vPs.size() >= 24 )
			return;
		PsOut ps;
		ps.nType = nType;
		ps.vData = v;
		ps.out = std::move( o );
		ps.nCount = 1;
		vPs.push_back( std::move( ps ) );
	}

	void ParamSet( unsigned t, unsigned nLayer, const BYTE* p, size_t n, CCodecOutput* pDirect )
	{
		const size_t h = NalHeaderSize( e );
		NalRbsp( p, n, h, vRbsp, 65536 );
		CBitReader br( vRbsp.data(), vRbsp.size() );
		CCodecOutput o;
		if ( e == EH26x::Avc ) {
			if ( t == 7 || t == 15 ) {
				AvcSps s;
				s.bSubset = t == 15;
				if ( t == 7 )
					ParseAvcSpsData( br, s );
				else
					ParseAvcSubsetSps( br, s );
				AvcSpsOutput( s, o );
				if ( t == 7 ) {
					SetInfoAvc( s );
					mAvcSps[s.nId] = s;
				} else {
					if ( s.bMvcExt ) {
						bMvc = true;
						info.nViews = std::max( info.nViews, s.nViews );
					}
					bSvc |= s.bSvcExt;
					mAvcSubset[s.nId] = s;
				}
				KeepPs( t, s.nId, p, n, o, pDirect );
			} else if ( t == 8 ) {
				AvcPps pp;
				// the SPS id is the second ue(v), needed for the scaling lists of the extension
				CBitReader br2( vRbsp.data(), vRbsp.size() );
				br2.UE();
				const auto it = mAvcSps.find( br2.UE() );
				ParseAvcPps( br, pp, it == mAvcSps.end() ? nullptr : &it->second );
				AvcPpsOutput( pp, o );
				mAvcPps[pp.nId] = pp;
				KeepPs( t, pp.nId, p, n, o, pDirect );
			}
		} else if ( e == EH26x::Hevc ) {
			if ( t == 32 ) {
				HevcVps v;
				ParseHevcVps( br, v );
				HevcVpsOutput( v, o );
				if ( v.bValid ) {
					info.nLayers = std::max( info.nLayers, v.nMaxLayers );
					if ( v.bExtDecoded )
						info.nViews = std::max( info.nViews, v.nNumViews );
				}
				mHevcVps[v.nId] = v;
				KeepPs( t, v.nId, p, n, o, pDirect );
			} else if ( t == 33 ) {
				HevcSps s;
				ParseHevcSps( br, nLayer, s );
				HevcSpsOutput( s, o );
				if ( nLayer == 0 )
					SetInfoHevc( s );
				mHevcSps[(nLayer << 8) | (s.nId & 0xFF)] = s;
				KeepPs( t, (nLayer << 8) | s.nId, p, n, o, pDirect );
			} else if ( t == 34 ) {
				HevcPps pp;
				ParseHevcPps( br, pp );
				HevcPpsOutput( pp, o );
				mHevcPps[pp.nId] = pp;
				KeepPs( t, (nLayer << 8) | pp.nId, p, n, o, pDirect );
			}
		} else {
			if ( t == 14 ) {
				VvcVps v;
				ParseVvcVps( br, v );
				VvcVpsOutput( v, o );
				if ( v.bValid )
					info.nLayers = std::max( info.nLayers, v.nMaxLayers );
				mVvcVps[v.nId] = v;
				KeepPs( t, v.nId, p, n, o, pDirect );
			} else if ( t == 15 ) {
				VvcSps s;
				ParseVvcSps( br, s );
				VvcSpsOutput( s, o );
				SetInfoVvc( s );
				mVvcSps[s.nId] = s;
				KeepPs( t, s.nId, p, n, o, pDirect );
			} else if ( t == 16 ) {
				VvcPps pp;
				ParseVvcPps( br, pp );
				VvcPpsOutput( pp, o );
				mVvcPps[pp.nId] = pp;
				KeepPs( t, pp.nId, p, n, o, pDirect );
			}
		}
	}

	bool IsParamSet( unsigned t ) const
	{
		switch ( e ) {
		case EH26x::Avc: return t == 7 || t == 8 || t == 15;
		case EH26x::Hevc: return t >= 32 && t <= 34;
		default: return t >= 14 && t <= 16;
		}
	}

	// ---------------------------------------------------------------------------------------------------------------------
	// SEI

	SeiContext MakeSeiContext() const
	{
		SeiContext c;
		if ( e == EH26x::Avc ) {
			const AvcSps* s = cur.bActive ? AvcSpsForPps( cur.nPpsId ) : nullptr;
			if ( !s )
				s = AnyAvcSps();
			if ( s && s->vui.bPresent ) {
				const H26xHrd& h = s->vui.nal.bPresent ? s->vui.nal : s->vui.vcl;
				c.bAvcCpbDpb = s->vui.nal.bPresent || s->vui.vcl.bPresent;
				c.nCpbRemovalLen = h.nCpbRemovalDelayLen;
				c.nDpbOutputLen = h.nDpbOutputDelayLen;
				c.bAvcPicStruct = s->vui.bPicStruct;
			}
		} else if ( e == EH26x::Hevc ) {
			const HevcSps* s = AnyHevcSps();
			c.bHevcFrameField = s && s->vui.bFrameFieldInfo;
		}
		return c;
	}

	void Sei( const BYTE* p, size_t n, bool bSuffix, CCodecOutput* pDirect )
	{
		NalRbsp( p, n, NalHeaderSize( e ), vRbsp, 65536 );
		std::vector<SeiMsg> v;
		ParseSei( e, vRbsp.data(), vRbsp.size(), bSuffix, MakeSeiContext(), v );
		if ( pDirect )
			SeiOutput( e, v, *pDirect );
		for ( auto& m : v ) {
			++nSeiMsgs;
			if ( m.nRecovery >= 0 )
				bPendingRecovery = true;
			if ( m.nPicStruct >= 0 && m.nPicStruct < 16 ) {
				++aPicStruct[(size_t)m.nPicStruct];
				nPendingPicStruct = m.nPicStruct;
			}
			if ( m.t35.bCaptions ) {
				++nCcMsgs;
				nCc608 += m.t35.nCc608;
				nCc708 += m.t35.nCc708;
			}
			nHdr10Plus += m.t35.bHdr10Plus ? 1 : 0;
			nBar += m.t35.bBar ? 1 : 0;
			nDolbyT35 += m.t35.bDolby ? 1 : 0;
			nHdrVivid += m.t35.bHdrVivid ? 1 : 0;
			if ( m.t35.bAfd ) {
				++nAfd;
				if ( m.t35.nAfd >= 0 )
					++mAfd[(unsigned)m.t35.nAfd];
			}
			if ( m.bEncoder && sEncoder.empty() )
				sEncoder = m.sEncoder;
			if ( mSei.size() >= 64 && !mSei.contains( m.nType ) )
				continue;
			SeiStat& st = mSei[m.nType];
			if ( st.nCount++ == 0 ) {
				st.sLast = m.sText;
				st.first = std::move( m );
			} else if ( (m.bMdcv || m.bCll) && m.sText != st.sLast ) {
				++st.nDistinctText;
				st.sLast = m.sText;
			}
		}
	}

	// ---------------------------------------------------------------------------------------------------------------------
	// picture order count of a base layer picture (H.264 8.2.1, H.265 8.3.1, H.266 8.3.1); bReset: the POC starts anew
	// (IDR, IRAP with NoRaslOutputFlag/NoOutputBeforeRecoveryFlag). memory_management_control_operation 5 (AVC) is not
	// detected, the dec_ref_pic_marking is not parsed.

	static int MsbFromPrev( unsigned nLsb, unsigned nPrevLsb, int nPrevMsb, unsigned nMaxLsb )
	{
		if ( nLsb < nPrevLsb && nPrevLsb - nLsb >= nMaxLsb / 2 )
			return nPrevMsb + (int)nMaxLsb;
		if ( nLsb > nPrevLsb && nLsb - nPrevLsb > nMaxLsb / 2 )
			return nPrevMsb - (int)nMaxLsb;
		return nPrevMsb;
	}

	bool AvcPoc( const Pic& p, int& nPoc, bool& bReset )
	{
		const AvcSps* s = p.pAvcSps;
		if ( !s || s->nLog2MaxPocLsb > 16 || s->nLog2MaxFrameNum > 16 )
			return false;
		bReset = p.bIdr;
		int nTop = 0, nBottom = 0;
		if ( s->nPocType == 0 ) {
			const unsigned nMaxLsb = 1u << s->nLog2MaxPocLsb;
			const int nMsb = p.bIdr ? 0 : MsbFromPrev( p.nPocLsb, nPrevPocLsb, nPrevPocMsb, nMaxLsb );
			nTop = nMsb + (int)p.nPocLsb;
			nBottom = p.bField ? nTop : nTop + p.nDeltaBottom;
			if ( p.bRef ) {
				nPrevPocMsb = nMsb;
				nPrevPocLsb = p.nPocLsb;
			}
		} else {
			const long long nMaxFrameNum = 1ll << s->nLog2MaxFrameNum;
			const long long nOffset = p.bIdr ? 0 : nPrevFrameNum > p.nFrameNum ? nPrevFrameNumOffset + nMaxFrameNum : nPrevFrameNumOffset;
			nPrevFrameNumOffset = nOffset;
			nPrevFrameNum = p.nFrameNum;
			if ( s->nPocType == 2 ) {
				nTop = nBottom = p.bIdr ? 0 : (int)(2 * (nOffset + p.nFrameNum) - (p.bRef ? 0 : 1));
			} else if ( s->nPocType == 1 ) {
				const long long nCycle = (long long)s->vOffsetRefFrame.size();
				long long nAbs = nCycle ? nOffset + p.nFrameNum : 0;
				if ( !p.bRef && nAbs > 0 )
					--nAbs;
				long long nExpected = 0;
				if ( nAbs > 0 ) {
					long long nDeltaCycle = 0;
					for ( const int d : s->vOffsetRefFrame )
						nDeltaCycle += d;
					nExpected = (nAbs - 1) / nCycle * nDeltaCycle;
					for ( long long i = 0; i <= (nAbs - 1) % nCycle; ++i )
						nExpected += s->vOffsetRefFrame[(size_t)i];
				}
				if ( !p.bRef )
					nExpected += s->nOffsetNonRef;
				nTop = (int)nExpected + p.aDelta[0];
				nBottom = p.bField ? (int)nExpected + s->nOffsetTopToBottom + p.aDelta[0] : nTop + s->nOffsetTopToBottom + p.aDelta[1];
			} else
				return false;
		}
		nPoc = p.bField ? (p.bBottom ? nBottom : nTop) : std::min( nTop, nBottom );
		return true;
	}

	bool HevcVvcPoc( const Pic& p, int& nPoc, bool& bReset )
	{
		if ( !p.bPocLsb && !(p.bIdr && e == EH26x::Hevc) ) // HEVC IDR: slice_pic_order_cnt_lsb is not sent, 0
			return false;
		const unsigned nMaxLsb = 1u << std::min( p.nLog2MaxPocLsb, 16u );
		const unsigned nLsb = p.bIdr && e == EH26x::Hevc ? 0 : p.nPocLsb;
		// HEVC: IDR, BLA and the first CRA; VVC: IDR and the first CRA/GDR start a coded video sequence
		const bool bStart = p.bIdr || p.bBla || ((p.bCra || p.bGdr) && !bPocStarted);
		if ( p.bIrap || p.bGdr )
			bSkipRasl = p.bCra && bStart; // RASL pictures of a CRA that starts the stream are not output
		if ( p.bRasl && bSkipRasl )
			return false;
		int nMsb = 0;
		if ( !bStart ) {
			const unsigned nPrevLsb = (unsigned)nPrevTid0Poc & (nMaxLsb - 1);
			nMsb = MsbFromPrev( nLsb, nPrevLsb, nPrevTid0Poc - (int)nPrevLsb, nMaxLsb );
		}
		nPoc = nMsb + (int)nLsb;
		bReset = bStart;
		// prevTid0Pic: TemporalId 0, not RASL/RADL, not a sub-layer non-reference picture (HEVC) / ph_non_ref_pic_flag 0 (VVC)
		const bool bNonRef = e == EH26x::Hevc ? !p.bRef : p.bNonRef;
		if ( p.nTid == 0 && !p.bRasl && !p.bRadl && !bNonRef )
			nPrevTid0Poc = nPoc;
		return true;
	}

	// POC of the finished base layer picture, display order statistics (reorder depth)
	bool PicturePoc( const Pic& p, int& nPoc )
	{
		bool bReset = false;
		if ( !(e == EH26x::Avc ? AvcPoc( p, nPoc, bReset ) : HevcVvcPoc( p, nPoc, bReset )) )
			return false;
		if ( bReset && bPocStarted ) {
			++nPocPeriod;
			vPeriodPocs.clear();
		}
		bPocStarted = true;
		++nPocPics;
		if ( p.bField ) {
			bPocFields = true;
			return true;
		}
		// reorder depth: pictures before this one in decoding order that follow it in output order
		unsigned nReorder = 0;
		for ( const int n : vPeriodPocs )
			if ( n > nPoc )
				++nReorder;
		nReorderMax = std::max( nReorderMax, nReorder );
		if ( p.nDeclReorder >= 0 ) {
			nDeclReorder = p.nDeclReorder;
			if ( nReorder > (unsigned)p.nDeclReorder && nReorderOver++ == 0 )
				nFirstReorderOver = nPics;
		}
		vPeriodPocs.push_back( nPoc );
		if ( vPeriodPocs.size() > 128 )
			vPeriodPocs.erase( vPeriodPocs.begin() );
		return true;
	}

	// ---------------------------------------------------------------------------------------------------------------------
	// pictures

	void FinishPicture()
	{
		if ( !cur.bActive )
			return;
		Pic p = cur;
		cur = Pic();
		const bool bBase = p.nLayer == 0;
		if ( !bBase ) {
			if ( mLayerPics.size() < 64 || mLayerPics.contains( p.nLayer ) )
				++mLayerPics[p.nLayer];
			if ( bInFrame )
				++frame.nPictures;
			return;
		}
		++nPics;
		int nPoc = 0;
		const bool bPoc = PicturePoc( p, nPoc );
		++(p.bField ? nFieldPics : nFramePics);
		if ( p.nTid < 8 )
			++aTidPics[p.nTid];
		const bool bKey = p.bIdr || p.bIrap || p.bGdr;
		const bool bIntra = !p.bB && !p.bP && !p.bSp && !p.bUnknownType && (p.bI || p.bSi);
		char c = '?';
		if ( p.bB ) {
			c = 'B';
			++nB;
		} else if ( p.bP || p.bSp ) {
			c = 'P';
			++(p.bSp && !p.bP ? nSp : nP);
		} else if ( p.bI || p.bSi ) {
			c = 'I';
			++(p.bSi && !p.bI ? nSi : nI);
		} else
			++nUnknownType;
		if ( bIntra )
			++nIntraOnlyPics;
		if ( p.bIdr )
			++nIdr;
		if ( p.bCra || p.bBla )
			++(p.bCra ? nIrapCra : nBla);
		if ( p.bGdr )
			++nGdr;
		if ( p.bRasl )
			++nRasl;
		if ( p.bRadl )
			++nRadl;
		if ( c == 'I' && !bKey ) {
			++nINonKey;
			if ( p.bRecovery )
				++nRecoveryI;
		}
		// B run / reference B
		if ( c == 'B' ) {
			nMaxBRun = std::max( nMaxBRun, ++nBRun );
			if ( p.bRef )
				++nRefB;
		} else
			nBRun = 0;
		// open GOP: a B-picture (AVC) or RASL picture (HEVC/VVC) directly after a non-IDR I-picture / CRA in decoding order
		if ( (bPrevNonKeyI && c == 'B' && e == EH26x::Avc) || (bPrevCra && p.bRasl) )
			++nOpenGop;
		bPrevNonKeyI = (c == 'I' && !p.bIdr);
		bPrevCra = p.bCra;
		const QWORD nIndex = nPics - 1;
		if ( bKey )
			keyInt.Add( nIndex );
		if ( c == 'I' )
			iInt.Add( nIndex );
		if ( bInFrame ) {
			if ( frame.nPictures++ == 0 ) {
				frame.bKey = bKey;
				frame.bIdr = p.bIdr;
				frame.bCra = p.bCra || p.bBla;
				frame.bGdr = p.bGdr;
				frame.bRecovery = p.bRecovery;
				frame.bIntra = bIntra;
				frame.bLeading = p.bRasl || p.bRadl;
				frame.cType = c;
				frame.bPoc = bPoc;
				frame.nPoc = nPoc;
				frame.nPocPeriod = nPocPeriod;
				frame.nNalType = p.nNalType;
				frame.bRef = e == EH26x::Vvc ? !p.bNonRef : p.bRef;
				frame.bRasl = p.bRasl;
				frame.bRadl = p.bRadl;
			}
			frame.bPicture = true;
			if ( p.bField ) {
				++frame.nFields;
				(p.bBottom ? frame.bBottomField : frame.bTopField) = true;
			}
		}
		// access unit trace of the byte stream
		++nAUs;
		if ( !bInFrame && pStreamTrace && nAUs <= nTraceAUs ) {
			std::string s = "Offset " + Num( nAuOffset ) + ": access unit " + Num( nAUs ) + ", " + std::string( 1, c ) + (p.bField ? (p.bBottom ? " bottom field" : " top field") : "")
				+ (p.bIdr ? " (IDR)" : p.bCra ? " (CRA)" : p.bBla ? " (BLA)" : p.bGdr ? " (GDR)" : p.bRasl ? " (RASL)" : p.bRadl ? " (RADL)" : p.bRecovery ? " (recovery point)" : "")
				+ (e != EH26x::Avc && p.nTid ? ", TemporalId " + Num( p.nTid ) : std::string()) + ", NAL units: " + AuNalText();
			pStreamTrace->Value( 3, s );
		}
		if ( !bInFrame )
			vAuNals.clear();
	}

	void StartPicture( Pic& p )
	{
		FinishPicture();
		p.bActive = true;
		p.bRecovery = bPendingRecovery;
		bPendingRecovery = false;
		nPendingPicStruct = -1;
		cur = p;
	}

	void AvcSlice( unsigned t, const BYTE* p, size_t n )
	{
		NalRbsp( p, n, 1, vRbsp, 64 );
		CBitReader br( vRbsp.data(), vRbsp.size() );
		Pic s;
		s.nNalType = t;
		s.nRefIdc = (p[0] >> 5) & 3;
		s.bRef = s.nRefIdc != 0;
		s.bIdr = t == 5;
		const DWORD nFirstMb = br.UE();
		const unsigned nSliceType = UEc( br, 9 );
		s.nPpsId = UEc( br, 255 );
		const auto pp = mAvcPps.find( s.nPpsId );
		const AvcSps* ps = pp == mAvcPps.end() ? nullptr : AvcSpsForPps( s.nPpsId );
		switch ( nSliceType % 5 ) {
		case 0: s.bP = true; break;
		case 1: s.bB = true; break;
		case 2: s.bI = true; break;
		case 3: s.bSp = true; break;
		default: s.bSi = true; break;
		}
		if ( br.Overrun() ) {
			s.bP = s.bB = s.bI = s.bSp = s.bSi = false;
			s.bUnknownType = true;
		}
		bool bRedundant = false;
		if ( ps ) {
			s.pAvcSps = ps;
			s.nDeclReorder = ps->vui.bRestriction ? (int)ps->vui.nMaxReorder : -1;
			if ( ps->bSeparate )
				br.Bits( 2 );
			s.nFrameNum = Bitsc( br, ps->nLog2MaxFrameNum );
			if ( !ps->bFrameMbsOnly ) {
				s.bField = br.Bit();
				if ( s.bField )
					s.bBottom = br.Bit();
			}
			if ( s.bIdr )
				s.nIdrPicId = UEc( br, 65535 );
			if ( ps->nPocType == 0 ) {
				s.nPocLsb = Bitsc( br, ps->nLog2MaxPocLsb );
				if ( pp->second.bBottomFieldPicOrder && !s.bField )
					s.nDeltaBottom = br.SE();
			} else if ( ps->nPocType == 1 && !ps->bDeltaPocZero ) {
				s.aDelta[0] = br.SE();
				if ( pp->second.bBottomFieldPicOrder && !s.bField )
					s.aDelta[1] = br.SE();
			}
			if ( pp->second.bRedundantPicCnt )
				bRedundant = UEc( br, 127 ) > 0;
		} else if ( mAvcPps.empty() )
			++nBeforePps; // the stream starts without parameter sets
		else if ( nMissingPps++ == 0 )
			nFirstMissingPps = s.nPpsId;
		if ( bRedundant ) {
			++nRedundant;
			return;
		}
		bool bNew = !cur.bActive || cur.nLayer != 0 || (!ps && nFirstMb == 0);
		if ( !bNew && ps ) {
			const Pic& c = cur;
			bNew = s.nFrameNum != c.nFrameNum || s.nPpsId != c.nPpsId || s.bField != c.bField || (s.bField && s.bBottom != c.bBottom) || ((s.nRefIdc == 0) != (c.nRefIdc == 0))
				|| s.nPocLsb != c.nPocLsb || s.nDeltaBottom != c.nDeltaBottom || s.aDelta[0] != c.aDelta[0] || s.aDelta[1] != c.aDelta[1] || s.bIdr != c.bIdr
				|| (s.bIdr && c.bIdr && s.nIdrPicId != c.nIdrPicId);
		}
		if ( bNew )
			StartPicture( s );
		else {
			cur.bI |= s.bI;
			cur.bP |= s.bP;
			cur.bB |= s.bB;
			cur.bSp |= s.bSp;
			cur.bSi |= s.bSi;
			cur.bUnknownType |= s.bUnknownType;
		}
		++cur.nSlices;
	}

	// AVC NAL 20/21: slice extension of a MVC view / SVC layer, NAL 14: prefix NAL; 3 byte header extension
	void AvcExtension( unsigned t, const BYTE* p, size_t n )
	{
		if ( n < 4 )
			return;
		const bool bSvcHeader = (p[1] & 0x80) != 0;
		unsigned nId = 0;
		if ( bSvcHeader ) {
			bSvc = true;
			nId = ((p[2] >> 4) & 7) * 16 + (p[2] & 0x0F); // dependency_id, quality_id
		} else {
			bMvc = true;
			nId = ((unsigned)(p[2] & 0x3F) << 4) | (p[3] >> 4); // view_id
		}
		if ( t == 14 || n < 5 )
			return;
		// first_mb_in_slice 0: start of a view component / layer representation
		CBitReader br( p + 4, std::min<size_t>( n - 4, 8 ) );
		if ( br.UE() == 0 && !br.Overrun() ) {
			if ( bInFrame )
				++frame.nPictures;
			if ( mLayerPics.size() < 64 || mLayerPics.contains( nId + 1 ) )
				++mLayerPics[nId + 1]; // + 1: view_id 0 of a non-base view is possible
		}
	}

	void HevcSlice( unsigned t, unsigned nLayer, unsigned nTid, const BYTE* p, size_t n )
	{
		NalRbsp( p, n, 2, vRbsp, 64 );
		CBitReader br( vRbsp.data(), vRbsp.size() );
		const bool bFirst = br.Bit();
		if ( t >= 16 && t <= 23 )
			br.Bits( 1 ); // no_output_of_prior_pics_flag
		const unsigned nPpsId = UEc( br, 63 );
		const auto pp = mHevcPps.find( nPpsId );
		const HevcSps* ps = nullptr;
		if ( pp != mHevcPps.end() ) {
			auto s = mHevcSps.find( (nLayer << 8) | pp->second.nSpsId );
			if ( s == mHevcSps.end() )
				s = mHevcSps.find( pp->second.nSpsId );
			if ( s != mHevcSps.end() )
				ps = &s->second;
		} else if ( mHevcPps.empty() )
			++nBeforePps;
		else if ( nMissingPps++ == 0 )
			nFirstMissingPps = nPpsId;
		int nType = -1;
		bool bDependent = false, bPocLsb = false;
		unsigned nPocLsb = 0;
		if ( pp != mHevcPps.end() && ps ) {
			if ( !bFirst ) {
				if ( pp->second.bDependentSlices )
					bDependent = br.Bit();
				const QWORD nCtbs = (QWORD)ps->nCtbsW * ps->nCtbsH;
				unsigned nBits = 0;
				while ( nBits < 32 && (1ull << nBits) < nCtbs )
					++nBits;
				br.Skip( nBits );
			}
			if ( !bDependent ) {
				br.Skip( pp->second.nExtraBits );
				const unsigned v = UEc( br, 9 );
				if ( !br.Overrun() && v <= 2 )
					nType = (int)v;
				if ( bFirst && nType >= 0 && t != 19 && t != 20 ) {
					if ( pp->second.bOutputFlag )
						br.Skip( 1 ); // pic_output_flag
					if ( ps->bSeparate )
						br.Skip( 2 ); // colour_plane_id
					nPocLsb = br.Bits( (int)std::min( ps->nLog2MaxPocLsb, 16u ) );
					bPocLsb = !br.Overrun();
				}
			}
		}
		if ( bFirst || !cur.bActive || cur.nLayer != nLayer ) {
			Pic s;
			s.nNalType = t;
			s.nPocLsb = nPocLsb;
			s.bPocLsb = bPocLsb;
			if ( ps ) {
				s.nLog2MaxPocLsb = ps->nLog2MaxPocLsb;
				s.nDeclReorder = (int)ps->aNumReorder[std::min( ps->nMaxSubLayers, 8u ) - 1];
			}
			s.nLayer = nLayer;
			s.nTid = nTid;
			s.bIrap = t >= 16 && t <= 23;
			s.bIdr = t == 19 || t == 20;
			s.bCra = t == 21;
			s.bBla = t >= 16 && t <= 18;
			s.bRasl = t == 8 || t == 9;
			s.bRadl = t == 6 || t == 7;
			s.bRef = t > 14 || (t & 1) != 0;
			StartPicture( s );
		}
		if ( bDependent )
			return;
		switch ( nType ) {
		case 0: cur.bB = true; break;
		case 1: cur.bP = true; break;
		case 2: cur.bI = true; break;
		default: cur.bUnknownType = true; break;
		}
		++cur.nSlices;
	}

	// VVC: picture header in a PH NAL unit or in the slice header (sh_picture_header_in_slice_header_flag)
	struct VvcPhInfo {
		bool bValid = false;    // PPS/SPS known, picture order count read
		bool bComplete = false; // picture_header_structure() read to its end: the slice headers can be read
		unsigned nPpsId = 0;
		bool bInter = false, bIntra = true;
	};
	VvcPhInfo vvcPh;           // picture header of the current picture

	// APS referenced by a picture or slice header (0 ALF, 1 LMCS, 2 scaling list)
	void UseVvcAps( unsigned nType, unsigned nId )
	{
		if ( !bVvcIrapSeen || sVvcAps.count( { nType, nId } ) )
			return;
		if ( nApsMissing++ == 0 )
			sFirstApsMissing = std::string( nType == 0 ? "ALF" : nType == 1 ? "LMCS" : "scaling list" ) + " APS id " + Num( nId );
	}
	void VvcAlfAps( CBitReader& br, const VvcSps& sps ) // ALF part of the picture or slice header
	{
		if ( !br.Bit() ) // ph_alf_enabled_flag / sh_alf_enabled_flag
			return;
		const unsigned n = br.Bits( 3 );
		for ( unsigned i = 0; i < n; ++i )
			UseVvcAps( 0, br.Bits( 3 ) );
		bool bCb = false, bCr = false;
		if ( sps.nChroma != 0 ) {
			bCb = br.Bit();
			bCr = br.Bit();
		}
		if ( bCb || bCr )
			UseVvcAps( 0, br.Bits( 3 ) );
		if ( sps.bCcAlf ) {
			if ( br.Bit() )
				UseVvcAps( 0, br.Bits( 3 ) );
			if ( br.Bit() )
				UseVvcAps( 0, br.Bits( 3 ) );
		}
	}
	// 7.3.9 ref_pic_lists()
	static bool VvcRefPicLists( CBitReader& br, const VvcSps& sps, const VvcPps& pps, VvcRpl aRpl[2] )
	{
		bool bSps[2] = {};
		unsigned aIdx[2] = {};
		for ( unsigned i = 0; i < 2; ++i ) {
			const bool bSignalled = i == 0 || pps.bRpl1IdxPresent;
			if ( sps.aNumRpl[i] > 0 && bSignalled )
				bSps[i] = br.Bit();
			else if ( sps.aNumRpl[i] > 0 )
				bSps[i] = bSps[0]; // inferred
			if ( bSps[i] ) {
				if ( sps.aNumRpl[i] > 1 && bSignalled )
					aIdx[i] = br.Bits( (int)CeilLog2( sps.aNumRpl[i] ) );
				else if ( i == 1 && sps.aNumRpl[1] > 1 )
					aIdx[1] = aIdx[0];
				if ( aIdx[i] >= sps.vRpl[i].size() )
					return false;
				aRpl[i] = sps.vRpl[i][aIdx[i]];
			} else
				aRpl[i] = ParseVvcRpl( br, sps.aNumRpl[i], sps.aNumRpl[i], sps.bLongTerm, sps.bInterLayer, sps.bWeighted || sps.bWeightedBi, sps.nLog2MaxPocLsb );
			for ( unsigned j = 0; j < aRpl[i].nLtrp && !br.Overrun(); ++j ) {
				if ( aRpl[i].bLtrpInHeader )
					br.Skip( sps.nLog2MaxPocLsb ); // poc_lsb_lt
				if ( br.Bit() ) // delta_poc_msb_cycle_present_flag
					br.UE();
			}
		}
		return !br.Overrun();
	}
	// 7.3.8 pred_weight_table() in the picture header (pps_wp_info_in_ph_flag)
	static void VvcPredWeightTable( CBitReader& br, const VvcSps& sps, const VvcPps& pps, unsigned nEntriesL1 )
	{
		br.UE(); // luma_log2_weight_denom
		if ( sps.nChroma != 0 )
			br.SE();
		for ( unsigned l = 0; l < 2 && !br.Overrun(); ++l ) {
			unsigned n = 0;
			if ( l == 0 || (pps.bWeightedBi && nEntriesL1 > 0) )
				n = UEc( br, 15 ); // num_l0_weights / num_l1_weights
			std::vector<bool> vLuma( n ), vChroma( n );
			for ( unsigned i = 0; i < n; ++i )
				vLuma[i] = br.Bit();
			if ( sps.nChroma != 0 )
				for ( unsigned i = 0; i < n; ++i )
					vChroma[i] = br.Bit();
			for ( unsigned i = 0; i < n && !br.Overrun(); ++i ) {
				if ( vLuma[i] ) {
					br.SE();
					br.SE();
				}
				if ( vChroma[i] )
					for ( int j = 0; j < 4; ++j )
						br.SE();
			}
		}
	}
	// 7.3.2.8 picture_header_structure()
	void VvcPictureHeader( CBitReader& br, Pic& s )
	{
		vvcPh = VvcPhInfo();
		const bool bGdrOrIrap = br.Bit();
		s.bNonRef = br.Bit(); // ph_non_ref_pic_flag
		s.bRef = !s.bNonRef;
		bool bGdr = false;
		if ( bGdrOrIrap )
			bGdr = s.bGdr = br.Bit();
		vvcPh.bInter = br.Bit();
		vvcPh.bIntra = vvcPh.bInter ? br.Bit() : true;
		vvcPh.nPpsId = UEc( br, 63 );
		const auto pp = mVvcPps.find( vvcPh.nPpsId );
		if ( pp == mVvcPps.end() || br.Overrun() )
			return;
		const auto ps = mVvcSps.find( pp->second.nSpsId );
		if ( ps == mVvcSps.end() )
			return;
		const VvcPps& pps = pp->second;
		const VvcSps& sps = ps->second;
		s.nLog2MaxPocLsb = sps.nLog2MaxPocLsb;
		s.nPocLsb = br.Bits( (int)std::min( sps.nLog2MaxPocLsb, 16u ) );
		s.bPocLsb = !br.Overrun();
		if ( sps.bPtl )
			s.nDeclReorder = (int)sps.nNumReorder;
		vvcPh.bValid = s.bPocLsb;
		VvcPictureChecks( sps, pps );
		if ( !sps.bComplete || !pps.bComplete )
			return;
		if ( bGdr )
			br.UE(); // ph_recovery_poc_cnt
		br.Skip( sps.nExtraPhBits );
		if ( sps.bPocMsbCycle && br.Bit() )
			br.Skip( sps.nPocMsbCycleLen );
		if ( sps.bAlf && pps.bAlfInPh )
			VvcAlfAps( br, sps );
		if ( sps.bLmcs && br.Bit() ) {
			UseVvcAps( 1, br.Bits( 2 ) );
			if ( sps.nChroma != 0 )
				br.Bits( 1 ); // ph_chroma_residual_scale_flag
		}
		if ( sps.bScaling && br.Bit() )
			UseVvcAps( 2, br.Bits( 3 ) );
		if ( sps.bVirtualBoundaries && !sps.bVirtualBoundariesInSps && br.Bit() )
			for ( int k = 0; k < 2; ++k )
				for ( unsigned i = 0, n = UEc( br, 3 ); i < n; ++i )
					br.UE();
		if ( pps.bOutputFlag && !s.bNonRef )
			br.Bits( 1 ); // ph_pic_output_flag
		VvcRpl aRpl[2];
		if ( pps.bRplInPh && !VvcRefPicLists( br, sps, pps, aRpl ) )
			return;
		bool bOverride = false;
		if ( sps.bPartitionOverride )
			bOverride = br.Bit();
		auto Partition = [&br]() {
			br.UE();
			if ( br.UE() != 0 ) {
				br.UE();
				br.UE();
			}
		};
		if ( vvcPh.bIntra ) {
			if ( bOverride ) {
				Partition();
				if ( sps.bDualTree )
					Partition();
			}
			if ( pps.bCuQpDelta )
				br.UE();
			if ( pps.bCuChromaQpOffsetList )
				br.UE();
		}
		if ( vvcPh.bInter ) {
			if ( bOverride )
				Partition();
			if ( pps.bCuQpDelta )
				br.UE();
			if ( pps.bCuChromaQpOffsetList )
				br.UE();
			if ( sps.bTmvp && br.Bit() && pps.bRplInPh ) { // ph_temporal_mvp_enabled_flag
				bool bL0 = true;
				if ( aRpl[1].nEntries > 0 )
					bL0 = br.Bit(); // ph_collocated_from_l0_flag
				if ( (bL0 && aRpl[0].nEntries > 1) || (!bL0 && aRpl[1].nEntries > 1) )
					br.UE(); // ph_collocated_ref_idx
			}
			if ( sps.bMmvdFullpel )
				br.Bits( 1 );
			if ( !pps.bRplInPh || aRpl[1].nEntries > 0 ) {
				br.Bits( 1 ); // ph_mvd_l1_zero_flag
				if ( sps.bBdofInPh )
					br.Bits( 1 );
				if ( sps.bDmvrInPh )
					br.Bits( 1 );
			}
			if ( sps.bProfInPh )
				br.Bits( 1 );
			if ( (pps.bWeighted || pps.bWeightedBi) && pps.bWpInPh )
				VvcPredWeightTable( br, sps, pps, aRpl[1].nEntries );
		}
		if ( pps.bQpDeltaInPh )
			br.SE();
		if ( sps.bJointCbCr )
			br.Bits( 1 ); // ph_joint_cbcr_sign_flag
		if ( sps.bSao && pps.bSaoInPh ) {
			br.Bits( 1 );
			if ( sps.nChroma != 0 )
				br.Bits( 1 );
		}
		if ( pps.bDbfInPh && br.Bit() ) { // ph_deblocking_params_present_flag
			bool bDisabled = false;
			if ( !pps.bDbfDisabled )
				bDisabled = br.Bit();
			if ( !bDisabled )
				for ( int i = 0; i < (pps.bChromaToolOffsets ? 6 : 2); ++i )
					br.SE();
		}
		if ( pps.bPhExtension )
			br.Skip( 8 * (QWORD)UEc( br, 256 ) );
		vvcPh.bComplete = !br.Overrun();
	}
	// per picture: size against the SPS (reference picture resampling), subpictures of SPS and PPS
	void VvcPictureChecks( const VvcSps& sps, const VvcPps& pps )
	{
		const bool bSmaller = pps.nWidth != sps.nMaxW || pps.nHeight != sps.nMaxH;
		if ( bSmaller ) {
			++nVvcRprPics;
			if ( !sps.bResChange || pps.nWidth > sps.nMaxW || pps.nHeight > sps.nMaxH ) {
				if ( nVvcSizeErrors++ == 0 )
					sVvcSizeError = Num( pps.nWidth ) + "x" + Num( pps.nHeight ) + " (PPS " + Num( pps.nId ) + "), SPS " + Num( sps.nMaxW ) + "x" + Num( sps.nMaxH )
						+ (sps.bResChange ? "" : ", sps_res_change_in_clvs_allowed_flag 0");
			}
		}
		const unsigned nSize = (pps.nWidth << 16) ^ pps.nHeight;
		if ( nVvcPicSizes && nSize != nVvcLastSize )
			++nVvcSizeChanges;
		nVvcLastSize = nSize;
		++nVvcPicSizes;
		nVvcMinW = std::min( nVvcMinW, pps.nWidth );
		nVvcMinH = std::min( nVvcMinH, pps.nHeight );
		if ( sps.bSubpic && sps.nSubpics > 1 && (pps.bNoPicPartition || (pps.bSubpicIdMapping && pps.nSubpics != sps.nSubpics)) && nVvcSubpicErrors++ == 0 )
			sVvcSubpicError = pps.bNoPicPartition ? "PPS " + Num( pps.nId ) + " has pps_no_pic_partition_flag 1 with " + Num( sps.nSubpics ) + " subpictures in the SPS"
				: "PPS " + Num( pps.nId ) + " maps " + Num( pps.nSubpics ) + " subpicture ids, the SPS has " + Num( sps.nSubpics ) + " subpictures";
	}
	// number of rectangular slices in a subpicture (sh_slice_address length), -1 unknown
	static int VvcSlicesInSubpic( const VvcSps& sps, const VvcPps& pps, unsigned nSubpic )
	{
		if ( pps.bNoPicPartition || pps.bSingleSlicePerSubpic )
			return 1;
		if ( !sps.bSubpic || sps.nSubpics <= 1 )
			return (int)pps.nSlices;
		if ( !pps.bPartitionComplete || pps.nLog2Ctu != sps.nLog2Ctb || nSubpic >= sps.vSubpics.size() )
			return -1;
		const VvcSubpic& sp = sps.vSubpics[nSubpic];
		int n = 0;
		for ( const auto& [x, y] : pps.vSliceCtu )
			if ( x >= sp.nX && x < sp.nX + sp.nW && y >= sp.nY && y < sp.nY + sp.nH )
				++n;
		return n;
	}
	// 7.3.7 slice_header() after the picture header: sh_slice_type (0 B, 1 P, 2 I), -1 unknown; ALF APS of the slice
	int VvcSliceType( CBitReader& br, unsigned t )
	{
		if ( !vvcPh.bComplete )
			return -1;
		const auto pp = mVvcPps.find( vvcPh.nPpsId );
		if ( pp == mVvcPps.end() )
			return -1;
		const auto ps = mVvcSps.find( pp->second.nSpsId );
		if ( ps == mVvcSps.end() )
			return -1;
		const VvcPps& pps = pp->second;
		const VvcSps& sps = ps->second;
		unsigned nSubpic = 0;
		if ( sps.bSubpic ) {
			const unsigned nId = br.Bits( (int)sps.nSubpicIdLen );
			const std::vector<unsigned>& v = pps.bSubpicIdMapping ? pps.vSubpicIds : sps.vSubpicIds;
			if ( sps.bSubpicIdExplicit ) {
				const auto it = std::find( v.begin(), v.end(), nId );
				nSubpic = it == v.end() ? sps.nSubpics : (unsigned)(it - v.begin());
			} else
				nSubpic = nId;
			if ( nSubpic >= sps.nSubpics ) {
				if ( nVvcBadSubpicId++ == 0 )
					nVvcFirstBadSubpicId = nId;
				return -1;
			}
		}
		unsigned nAddress = 0;
		const unsigned nTiles = pps.Tiles();
		if ( pps.bRectSlice ) {
			const int nSlices = VvcSlicesInSubpic( sps, pps, nSubpic );
			if ( nSlices < 0 )
				return -1;
			if ( nSlices > 1 )
				br.Skip( CeilLog2( (unsigned)nSlices ) );
		} else if ( nTiles > 1 )
			nAddress = br.Bits( (int)CeilLog2( nTiles ) );
		br.Skip( sps.nExtraShBits );
		if ( !pps.bRectSlice && nTiles > nAddress + 1 )
			br.UE(); // sh_num_tiles_in_slice_minus1
		const unsigned nType = vvcPh.bInter ? UEc( br, 3 ) : 2;
		if ( (t >= 7 && t <= 10) )
			br.Bits( 1 ); // sh_no_output_of_prior_pics_flag
		if ( sps.bAlf && !pps.bAlfInPh )
			VvcAlfAps( br, sps );
		if ( br.Overrun() || nType > 2 )
			return -1;
		return (int)nType;
	}
	// 7.3.2.6 adaptation_parameter_set_rbsp(): type and id
	void VvcAps( const BYTE* p, size_t n )
	{
		NalRbsp( p, n, 2, vRbsp, 4 );
		CBitReader br( vRbsp.data(), vRbsp.size() );
		const unsigned nType = br.Bits( 3 ), nId = br.Bits( 5 );
		if ( br.Overrun() )
			return;
		if ( nType <= 2 ) {
			sVvcAps.insert( { nType, nId } );
			++aVvcApsCount[nType];
		} else
			++nVvcApsReserved;
	}

	static Pic VvcPic( unsigned t, unsigned nLayer, unsigned nTid )
	{
		Pic s;
		s.nNalType = t;
		s.nLayer = nLayer;
		s.nTid = nTid;
		return s;
	}
	void VvcPh( unsigned nLayer, unsigned nTid, const BYTE* p, size_t n )
	{
		NalRbsp( p, n, 2, vRbsp, 1024 );
		CBitReader br( vRbsp.data(), vRbsp.size() );
		Pic s = VvcPic( 19, nLayer, nTid );
		VvcPictureHeader( br, s );
		StartPicture( s ); // the slices set the picture type
		cur.bGdr = false; // set by the slices (GDR NAL unit type)
	}
	void VvcSlice( unsigned t, unsigned nLayer, unsigned nTid, const BYTE* p, size_t n )
	{
		NalRbsp( p, n, 2, vRbsp, 1024 );
		CBitReader br( vRbsp.data(), vRbsp.size() );
		if ( br.Bit() ) { // sh_picture_header_in_slice_header_flag
			Pic s = VvcPic( t, nLayer, nTid );
			VvcPictureHeader( br, s );
			s.bGdr = false;
			StartPicture( s );
		} else if ( !cur.bActive || cur.nLayer != nLayer ) {
			Pic s = VvcPic( t, nLayer, nTid );
			vvcPh = VvcPhInfo(); // no picture header for this picture
			StartPicture( s );
		}
		cur.nNalType = t;
		cur.bIdr |= t == 7 || t == 8;
		cur.bCra |= t == 9;
		cur.bGdr |= t == 10;
		cur.bIrap |= t >= 7 && t <= 9;
		cur.bRasl |= t == 3;
		cur.bRadl |= t == 2;
		if ( t >= 7 && t <= 10 )
			bVvcIrapSeen = true;
		switch ( VvcSliceType( br, t ) ) {
		case 0: cur.bB = true; break;
		case 1: cur.bP = true; break;
		case 2: cur.bI = true; break;
		default: cur.bUnknownType = true; ++nVvcSliceUnknown; break;
		}
		++cur.nSlices;
	}

	// ---------------------------------------------------------------------------------------------------------------------
	// one NAL unit; nFull: size of the complete NAL unit (only n bytes are available)

	void Nal( const BYTE* p, size_t n, QWORD nFull, CCodecOutput* pDirect )
	{
		const unsigned h = NalHeaderSize( e );
		if ( n < h ) {
			++nEmpty;
			return;
		}
		++nNals;
		if ( p[0] & 0x80 )
			++nForbidden;
		const unsigned t = NalUnitType( e, p );
		unsigned nLayer = 0, nTid = 0;
		if ( e == EH26x::Hevc ) {
			nLayer = ((p[0] & 1u) << 5) | (p[1] >> 3);
			if ( (p[1] & 7) == 0 )
				++nBadHeader;
			else
				nTid = (p[1] & 7u) - 1;
		} else if ( e == EH26x::Vvc ) {
			nLayer = p[0] & 0x3Fu;
			if ( (p[1] & 7) == 0 || (p[0] & 0x40) )
				++nBadHeader;
			else
				nTid = (p[1] & 7u) - 1;
		}
		++aNal[t & 63];
		aNalBytes[t & 63] += nFull;
		if ( nLayer && (mLayerNals.size() < 64 || mLayerNals.contains( nLayer )) )
			++mLayerNals[nLayer];
		if ( e != EH26x::Avc && nTid < 8 )
			++aTid[nTid];
		const bool bVcl = IsVcl( t );
		if ( !bVcl && StartsAu( t ) && cur.bActive )
			FinishPicture();
		if ( !bVcl ) {
			if ( !bInFrame && vAuNals.empty() )
				nAuOffset = nNalOffset;
			AddAuNal( t );
		}
		if ( IsParamSet( t ) ) {
			ParamSet( t, nLayer, p, n, pDirect );
			return;
		}
		switch ( e ) {
		case EH26x::Avc:
			if ( t == 1 || t == 5 )
				AvcSlice( t, p, n );
			else if ( t == 2 ) { // data partition A: slice header like a slice
				AvcSlice( t, p, n );
			} else if ( t == 6 )
				Sei( p, n, false, pDirect );
			else if ( t == 14 || t == 20 || t == 21 )
				AvcExtension( t, p, n );
			else if ( t == 9 && pDirect && n >= 2 )
				pDirect->Value( 2, "AUD: primary_pic_type " + Num( p[1] >> 5 ) );
			break;
		case EH26x::Hevc:
			if ( t < 32 ) {
				if ( t <= 9 || (t >= 16 && t <= 21) )
					HevcSlice( t, nLayer, nTid, p, n );
			} else if ( t == 39 || t == 40 )
				Sei( p, n, t == 40, pDirect );
			break;
		case EH26x::Vvc:
			if ( t < 12 ) {
				if ( t <= 3 || (t >= 7 && t <= 10) )
					VvcSlice( t, nLayer, nTid, p, n );
			} else if ( t == 19 )
				VvcPh( nLayer, nTid, p, n );
			else if ( t == 17 || t == 18 )
				VvcAps( p, n );
			else if ( t == 23 || t == 24 )
				Sei( p, n, t == 24, pDirect );
			break;
		}
		if ( bVcl ) {
			if ( !bInFrame && vAuNals.empty() )
				nAuOffset = nNalOffset;
			AddAuNal( t );
		}
	}

	// ---------------------------------------------------------------------------------------------------------------------
	// container samples

	H26xFrame Frame( const BYTE* p, size_t n, int nContainerKey, CCodecOutput* pTrace, bool bComplete )
	{
		FinishPicture();
		bInFrame = true;
		frame = H26xFrame();
		vAuNals.clear();
		++nSamples;
		if ( !bComplete )
			++nIncomplete;
		const size_t h = NalHeaderSize( e );
		bool bAnnexB = nLengthSize == 0;
		if ( !bAnnexB && n >= 4 ) {
			// length prefixed: if the first length does not fit but the data starts with a start code, the sample is Annex B
			QWORD nLen = 0;
			for ( unsigned i = 0; i < nLengthSize; ++i )
				nLen = (nLen << 8) | p[i];
			const bool bSc4 = p[0] == 0 && p[1] == 0 && p[2] == 0 && p[3] == 1, bSc3 = p[0] == 0 && p[1] == 0 && p[2] == 1;
			if ( (bSc4 && nLengthSize == 4) || ((bSc3 || bSc4) && bComplete && nLen + nLengthSize > n) ) {
				bAnnexB = true;
				++nAnnexBInLength;
			}
		}
		if ( bAnnexB ) {
			size_t i = FindStartCode( p, n, 0 );
			while ( i < n ) {
				const size_t nStart = i + 3;
				size_t j = FindStartCode( p, n, nStart );
				size_t nEnd = j;
				while ( nEnd > nStart && p[nEnd - 1] == 0 )
					--nEnd;
				if ( nEnd - nStart >= h ) {
					++frame.nNals;
					Nal( p + nStart, nEnd - nStart, nEnd - nStart, nullptr );
				}
				i = j;
			}
		} else {
			size_t pos = 0;
			while ( pos + nLengthSize <= n ) {
				QWORD nLen = 0;
				for ( unsigned i = 0; i < nLengthSize; ++i )
					nLen = (nLen << 8) | p[pos + i];
				pos += nLengthSize;
				if ( nLen == 0 ) {
					++nEmpty;
					continue;
				}
				const size_t nAvail = (size_t)std::min<QWORD>( nLen, n - pos );
				if ( nLen > n - pos && bComplete )
					++nLengthErrors;
				if ( nAvail >= h ) {
					++frame.nNals;
					Nal( p + pos, nAvail, nLen, nullptr );
				}
				if ( nLen > n - pos )
					break;
				pos += nAvail;
			}
			if ( pos < n && pos + nLengthSize > n && bComplete )
				++nLengthErrors;
		}
		FinishPicture();
		bInFrame = false;
		if ( !frame.bPicture )
			++nSamplesNoPic;
		else if ( frame.nPictures > 1 )
			++nSamplesMultiPic;
		// field pictures: the two fields of a frame are expected in one sample
		if ( bComplete && frame.nFields == 1 && nSingleField++ == 0 )
			nFirstSingleField = nSamples;
		else if ( frame.nFields == 2 && !(frame.bTopField && frame.bBottomField) && nSameParity++ == 0 )
			nFirstSameParity = nSamples;
		// container key frame flag
		if ( nContainerKey >= 0 && frame.bPicture ) {
			const QWORD nSample = nSamples - 1;
			if ( nContainerKey ) {
				++nCKey;
				if ( frame.bCra && frame.bKey )
					++nCKeyCra;
				if ( frame.bGdr )
					++nCKeyGdr;
				if ( !frame.bKey ) {
					if ( frame.bRecovery && frame.cType == 'I' )
						++nCKeyRecovery;
					else if ( frame.cType == 'I' )
						++nCKeyIntra;
					if ( nCKeyNonKey++ == 0 )
						nFirstCKeyNonKey = nSample;
				}
			} else if ( frame.bKey ) {
				if ( nMissedKey++ == 0 )
					nFirstMissedKey = nSample;
			}
		}
		if ( pTrace ) {
			std::string s;
			if ( frame.bPicture )
				s = std::string( 1, frame.cType ) + (frame.bIdr ? " (IDR)" : frame.bCra ? (e == EH26x::Hevc ? " (CRA/BLA)" : " (CRA)") : frame.bGdr ? " (GDR)"
					: frame.bRecovery ? " (recovery point)" : frame.bLeading ? " (leading)" : "");
			else
				s = "no picture";
			if ( frame.nPictures > 1 )
				s += ", " + Num( frame.nPictures ) + " pictures";
			s += ", NAL units: " + AuNalText();
			if ( nContainerKey >= 0 && frame.bPicture && (nContainerKey != 0) != frame.bKey )
				s += nContainerKey ? " - key frame flag set, but no " + std::string( e == EH26x::Avc ? "IDR" : "IRAP") + " picture" : " - key frame flag not set";
			pTrace->Value( 3, s );
		}
		vAuNals.clear();
		return frame;
	}

	// ---------------------------------------------------------------------------------------------------------------------
	// Annex B byte stream

	void NalByteStreamEnd()
	{
		if ( !bInNal )
			return;
		while ( !vNal.empty() && vNal.back() == 0 )
			vNal.pop_back();
		if ( !vNal.empty() )
			Nal( vNal.data(), vNal.size(), std::max<QWORD>( nNalSize, vNal.size() ), nullptr );
		vNal.clear();
		bInNal = false;
	}
	size_t NalCap() const
	{
		if ( vNal.size() < NalHeaderSize( e ) )
			return 64;
		const unsigned t = NalUnitType( e, vNal.data() );
		return IsVcl( t ) ? 96 : (e == EH26x::Hevc && t >= 41) || (e == EH26x::Avc && t == 12) ? 64 : 65536;
	}
	void AppendNal( const BYTE* p, size_t n )
	{
		if ( !bInNal ) {
			nLeadingBytes += n;
			return;
		}
		nNalSize += n;
		size_t nCap = NalCap();
		if ( vNal.size() < nCap ) {
			const size_t nTake = std::min( n, nCap - vNal.size() );
			vNal.insert( vNal.end(), p, p + nTake );
			if ( vNal.size() >= NalHeaderSize( e ) && nTake < n ) { // header just completed: cap may be larger now
				nCap = NalCap();
				if ( vNal.size() < nCap ) {
					const size_t nMore = std::min( n - nTake, nCap - vNal.size() );
					vNal.insert( vNal.end(), p + nTake, p + nTake + nMore );
				}
			}
		}
	}
	void Stream( const BYTE* d, size_t n )
	{
		size_t pos = 0, nSeg = 0;
		while ( pos < n ) {
			const BYTE* q = (const BYTE*)memchr( d + pos, 1, n - pos );
			if ( !q )
				break;
			const size_t j = (size_t)(q - d);
			size_t z = 0;
			while ( z < j && z < 3 && d[j - 1 - z] == 0 )
				++z;
			unsigned nZeros = (unsigned)z;
			if ( z == j )
				nZeros += nTrailZeros;
			if ( nZeros >= 2 ) {
				// start code: the zeros belong to no NAL unit
				if ( j - z > nSeg )
					AppendNal( d + nSeg, j - z - nSeg );
				NalByteStreamEnd();
				bInNal = true;
				nNalSize = 0;
				nNalOffset = nStreamPos + j + 1;
				nSeg = j + 1;
				nTrailZeros = 0;
			}
			pos = j + 1;
		}
		if ( n > nSeg )
			AppendNal( d + nSeg, n - nSeg );
		// trailing zeros for a start code across the pieces
		size_t z = 0;
		while ( z < n && z < 3 && d[n - 1 - z] == 0 )
			++z;
		nTrailZeros = (z == n) ? std::min( nTrailZeros + (unsigned)z, 3u ) : (unsigned)z;
		nStreamPos += n;
	}
	void StreamEnd()
	{
		NalByteStreamEnd();
		FinishPicture();
		if ( !vAuNals.empty() && pStreamTrace && nAUs < nTraceAUs )
			pStreamTrace->Value( 3, "Offset " + Num( nAuOffset ) + ": NAL units without picture: " + AuNalText() );
		vAuNals.clear();
	}


	// ---------------------------------------------------------------------------------------------------------------------
	// decoder configuration records

	// one array entry / parameter set of a configuration record
	void ConfigNal( const BYTE* p, size_t n, unsigned nExpected, CCodecOutput& o )
	{
		const unsigned h = NalHeaderSize( e );
		if ( n < h ) {
			o.Alert( ESeverity::Warning, "Empty NAL unit in the configuration record!" );
			return;
		}
		const unsigned t = NalUnitType( e, p );
		if ( nExpected != 0xFF && t != nExpected )
			o.Alert( ESeverity::Warning, "NAL unit of type " + Num( t ) + " (" + NalName( t ) + ") in the " + NalName( nExpected ) + " array!" );
		const unsigned nLayer = e == EH26x::Hevc ? (((p[0] & 1u) << 5) | (p[1] >> 3)) : e == EH26x::Vvc ? (p[0] & 0x3Fu) : 0u;
		if ( IsParamSet( t ) )
			ParamSet( t, nLayer, p, n, &o );
		else if ( e == EH26x::Vvc && (t == 17 || t == 18) ) {
			VvcAps( p, n );
			o.Value( 2, NalName( t ) + ", " + Num( n ) + " bytes" );
		}
		else if ( (e == EH26x::Avc && t == 6) || (e == EH26x::Hevc && (t == 39 || t == 40)) || (e == EH26x::Vvc && (t == 23 || t == 24)) ) {
			o.Begin( 2, NalName( t ) + ", " + Num( n ) + " bytes" );
			Sei( p, n, false, &o );
			o.End();
		} else
			o.Value( 2, NalName( t ) + ", " + Num( n ) + " bytes" );
	}

	// arrays of hvcC/lhvC/vvcC
	bool ConfigArrays( CByteReader& r, CCodecOutput& o )
	{
		const unsigned nArrays = r.U8();
		for ( unsigned a = 0; a < nArrays; ++a ) {
			if ( r.Remaining() < 1 ) {
				o.Alert( ESeverity::Warning, "Configuration record truncated in array " + Num( a ) + " of " + Num( nArrays ) + "!" );
				return false;
			}
			const BYTE b = r.U8();
			const unsigned t = e == EH26x::Vvc ? (b & 0x1Fu) : (b & 0x3Fu);
			unsigned nNalus = 1;
			if ( e != EH26x::Vvc || (t != 12 && t != 13) )
				nNalus = r.BE16();
			o.Value( 3, "array " + Num( a ) + ": NAL unit type " + Num( t ) + " (" + NalName( t ) + "), array_completeness " + Flag( (b & 0x80) != 0 ) + ", " + Num( nNalus )
				+ " NAL units" );
			for ( unsigned i = 0; i < nNalus; ++i ) {
				const unsigned nLen = r.BE16();
				if ( r.Overrun() || nLen > r.Remaining() ) {
					o.Alert( ESeverity::Warning, "Configuration record truncated in array " + Num( a ) + " (NAL unit " + Num( i ) + ")!" );
					return false;
				}
				const auto s = r.Bytes( nLen );
				ConfigNal( s.data(), s.size(), t, o );
				if ( t == (e == EH26x::Hevc ? 32u : 14u) )
					++info.nNumVps;
				else if ( t == (e == EH26x::Hevc ? 33u : 15u) )
					++info.nNumSps;
				else if ( t == (e == EH26x::Hevc ? 34u : 16u) )
					++info.nNumPps;
			}
		}
		return true;
	}

	static void TrailingBytes( const CByteReader& r, CCodecOutput& o )
	{
		if ( r.Remaining() > 0 )
			o.Alert( ESeverity::Info, Num( r.Remaining() ) + " bytes after the configuration record." );
	}

	void LengthSize( unsigned nMinus1, CCodecOutput& o )
	{
		nLengthSize = nMinus1 + 1;
		info.nLengthSize = nLengthSize;
		if ( nLengthSize == 3 )
			o.Alert( ESeverity::Warning, "lengthSizeMinusOne 2 (3 byte NAL unit length) is not allowed!" );
	}

	bool AvcC( const BYTE* p, size_t n, CCodecOutput& o )
	{
		if ( n < 7 ) {
			o.Alert( ESeverity::Warning, "avcC truncated (" + Num( n ) + " bytes)!" );
			return false;
		}
		CByteReader r( p, n );
		const unsigned nVersion = r.U8(), nProfile = r.U8(), nCompat = r.U8(), nLevel = r.U8();
		const unsigned nLen = r.U8() & 3u;
		info.bConfig = true;
		o.Value( 2, "configurationVersion " + Num( nVersion ) + ", AVCProfileIndication " + Named( nProfile, AvcProfileName( nProfile, nCompat ) ) + ", profile_compatibility "
			+ Hex( nCompat, 2 ) + ", AVCLevelIndication " + Num( nLevel ) + " (" + AvcLevelName( nLevel, nCompat, nProfile ) + "), NAL length size " + Num( nLen + 1 ) );
		if ( nVersion != 1 )
			o.Alert( ESeverity::Warning, "configurationVersion " + Num( nVersion ) + " is not 1!" );
		LengthSize( nLen, o );
		const unsigned nSps = r.U8() & 0x1Fu;
		for ( unsigned i = 0; i < nSps; ++i ) {
			const unsigned nL = r.BE16();
			if ( r.Overrun() || nL > r.Remaining() ) {
				o.Alert( ESeverity::Warning, "avcC truncated in SPS " + Num( i ) + "!" );
				return false;
			}
			const auto s = r.Bytes( nL );
			ConfigNal( s.data(), s.size(), 7, o );
			++info.nNumSps;
		}
		const unsigned nPps = r.U8();
		if ( r.Overrun() ) {
			o.Alert( ESeverity::Warning, "avcC truncated (numOfPictureParameterSets missing)!" );
			return false;
		}
		for ( unsigned i = 0; i < nPps; ++i ) {
			const unsigned nL = r.BE16();
			if ( r.Overrun() || nL > r.Remaining() ) {
				o.Alert( ESeverity::Warning, "avcC truncated in PPS " + Num( i ) + "!" );
				return false;
			}
			const auto s = r.Bytes( nL );
			ConfigNal( s.data(), s.size(), 8, o );
			++info.nNumPps;
		}
		if ( nSps == 0 )
			o.Alert( ESeverity::Info, "No SPS in the avcC (parameter sets in-band only)." );
		const AvcSps* ps = AnyAvcSps();
		if ( (nProfile == 100 || nProfile == 110 || nProfile == 122 || nProfile == 144) && r.Remaining() >= 4 ) {
			const unsigned nChroma = r.U8() & 3u, nDepthY = (r.U8() & 7u) + 8, nDepthC = (r.U8() & 7u) + 8, nExt = r.U8();
			o.Value( 3, "chroma_format " + Named( nChroma, ChromaFormatName( nChroma ) ) + ", bit depth luma " + Num( nDepthY ) + ", chroma " + Num( nDepthC ) + ", "
				+ Num( nExt ) + " SPS extensions" );
			for ( unsigned i = 0; i < nExt; ++i ) {
				const unsigned nL = r.BE16();
				if ( r.Overrun() || nL > r.Remaining() ) {
					o.Alert( ESeverity::Warning, "avcC truncated in SPS extension " + Num( i ) + "!" );
					return false;
				}
				r.Skip( nL );
			}
			if ( ps && ps->bValid && (ps->nChroma != nChroma || ps->nDepthY != nDepthY || ps->nDepthC != nDepthC) )
				o.Alert( ESeverity::Warning, "avcC chroma format/bit depth (" + Num( nChroma ) + ", " + Num( nDepthY ) + "/" + Num( nDepthC ) + ") differ from the SPS ("
					+ Num( ps->nChroma ) + ", " + Num( ps->nDepthY ) + "/" + Num( ps->nDepthC ) + ")!" );
		}
		if ( ps ) {
			if ( ps->nProfile != nProfile )
				o.Alert( ESeverity::Warning, "AVCProfileIndication " + Num( nProfile ) + " differs from profile_idc " + Num( ps->nProfile ) + " of the SPS!" );
			if ( ps->nLevel != nLevel )
				o.Alert( ESeverity::Warning, "AVCLevelIndication " + Num( nLevel ) + " differs from level_idc " + Num( ps->nLevel ) + " of the SPS!" );
			if ( ps->nConstraints != nCompat )
				o.Alert( ESeverity::Info, "profile_compatibility " + Hex( nCompat, 2 ) + " differs from the constraint flags " + Hex( ps->nConstraints, 2 ) + " of the SPS." );
		}
		TrailingBytes( r, o );
		return true;
	}

	bool HvcC( const BYTE* p, size_t n, CCodecOutput& o )
	{
		if ( n < 23 ) {
			o.Alert( ESeverity::Warning, "hvcC truncated (" + Num( n ) + " bytes)!" );
			return false;
		}
		CByteReader r( p, n );
		const unsigned nVersion = r.U8();
		const unsigned b = r.U8();
		const unsigned nSpace = b >> 6, nTier = (b >> 5) & 1, nProfile = b & 0x1F;
		const DWORD nCompat = r.BE32();
		const QWORD nConstraint = ((QWORD)r.BE16() << 32) | r.BE32();
		const unsigned nLevel = r.U8();
		const unsigned nSeg = r.BE16() & 0xFFF, nPar = r.U8() & 3, nChroma = r.U8() & 3, nDepthY = (r.U8() & 7u) + 8, nDepthC = (r.U8() & 7u) + 8;
		const unsigned nAvgRate = r.BE16();
		const unsigned c = r.U8();
		const unsigned nConst = c >> 6, nTemporal = (c >> 3) & 7, bNested = (c >> 2) & 1;
		info.bConfig = true;
		o.Value( 2, "configurationVersion " + Num( nVersion ) + ", general_profile_space " + Num( nSpace ) + ", tier " + (nTier ? "High" : "Main") + ", general_profile_idc "
			+ Named( nProfile, HevcProfileName( nProfile ) ) + ", compatibility flags " + Hex( nCompat, 8 ) + ", constraint flags " + Hex( nConstraint, 12 ) + ", general_level_idc "
			+ Num( nLevel ) + " (" + HevcLevelName( nLevel ) + ")" );
		static constexpr const char* s_aPar[] = { "mixed/unknown", "slice", "tile", "wavefront" };
		o.Value( 2, "chroma_format_idc " + Named( nChroma, ChromaFormatName( nChroma ) ) + ", bit depth luma " + Num( nDepthY ) + ", chroma " + Num( nDepthC )
			+ ", numTemporalLayers " + Num( nTemporal ) + ", temporalIdNested " + Num( bNested ) + ", NAL length size " + Num( (c & 3) + 1 ) );
		o.Value( 3, "min_spatial_segmentation_idc " + Num( nSeg ) + ", parallelismType " + Named( nPar, s_aPar[nPar] ) + ", avgFrameRate " + Num( nAvgRate )
			+ (nAvgRate ? " (" + Fixed( nAvgRate / 256.0, 3 ) + " fps)" : std::string()) + ", constantFrameRate " + Num( nConst ) );
		if ( nVersion != 1 )
			o.Alert( ESeverity::Warning, "configurationVersion " + Num( nVersion ) + " is not 1!" );
		LengthSize( c & 3, o );
		const bool bOk = ConfigArrays( r, o );
		const HevcSps* ps = AnyHevcSps();
		if ( ps && ps->bValid && !ps->bMultiLayerExt ) {
			if ( ps->ptl.nProfile != nProfile || ps->ptl.nTier != nTier || ps->ptl.nLevel != nLevel )
				o.Alert( ESeverity::Warning, "hvcC profile/tier/level (" + Num( nProfile ) + "/" + Num( nTier ) + "/" + Num( nLevel ) + ") differ from the SPS (" + Num( ps->ptl.nProfile )
					+ "/" + Num( ps->ptl.nTier ) + "/" + Num( ps->ptl.nLevel ) + ")!" );
			if ( ps->nChroma != nChroma || ps->nDepthY != nDepthY || ps->nDepthC != nDepthC )
				o.Alert( ESeverity::Warning, "hvcC chroma format/bit depth (" + Num( nChroma ) + ", " + Num( nDepthY ) + "/" + Num( nDepthC ) + ") differ from the SPS ("
					+ Num( ps->nChroma ) + ", " + Num( ps->nDepthY ) + "/" + Num( ps->nDepthC ) + ")!" );
			if ( nTemporal && nTemporal < ps->nMaxSubLayers )
				o.Alert( ESeverity::Info, "numTemporalLayers " + Num( nTemporal ) + " is lower than sps_max_sub_layers " + Num( ps->nMaxSubLayers ) + "." );
		}
		if ( bOk && info.nNumSps == 0 )
			o.Alert( ESeverity::Info, "No SPS in the hvcC (parameter sets in-band only)." );
		TrailingBytes( r, o );
		return bOk;
	}

	bool LhvC( const BYTE* p, size_t n, CCodecOutput& o )
	{
		if ( n < 6 ) {
			o.Alert( ESeverity::Warning, "lhvC truncated (" + Num( n ) + " bytes)!" );
			return false;
		}
		CByteReader r( p, n );
		const unsigned nVersion = r.U8(), nSeg = r.BE16() & 0xFFF, nPar = r.U8() & 3, c = r.U8();
		info.bConfig = true;
		o.Value( 2, "configurationVersion " + Num( nVersion ) + ", min_spatial_segmentation_idc " + Num( nSeg ) + ", parallelismType " + Num( nPar ) + ", numTemporalLayers "
			+ Num( (c >> 3) & 7 ) + ", temporalIdNested " + Num( (c >> 2) & 1 ) + ", NAL length size " + Num( (c & 3) + 1 ) );
		LengthSize( c & 3, o );
		const bool bOk = ConfigArrays( r, o );
		TrailingBytes( r, o );
		return bOk;
	}

	bool VvcC( const BYTE* p, size_t n, CCodecOutput& o )
	{
		if ( n >= 4 && p[0] == 0 ) { // FullBox version and flags (ISO/IEC 14496-15 11.2.4.2)
			o.Value( 3, "version " + Num( p[0] ) + ", flags " + Hex( BE24( p + 1 ), 6 ) );
			p += 4;
			n -= 4;
		}
		if ( n < 2 ) {
			o.Alert( ESeverity::Warning, "vvcC truncated (" + Num( n ) + " bytes)!" );
			return false;
		}
		CByteReader r( p, n );
		const unsigned b = r.U8();
		const unsigned nLen = (b >> 1) & 3;
		const bool bPtl = (b & 1) != 0;
		info.bConfig = true;
		LengthSize( nLen, o );
		if ( !bPtl )
			o.Value( 2, "ptl_present_flag 0, NAL length size " + Num( nLen + 1 ) );
		unsigned nProfile = 0, nTier = 0, nLevel = 0, nChroma = 0, nDepth = 0, nW = 0, nH = 0;
		if ( bPtl ) {
			const unsigned w = r.BE16();
			const unsigned nOls = w >> 7, nSub = (w >> 4) & 7, nConst = (w >> 2) & 3;
			nChroma = w & 3;
			nDepth = (r.U8() >> 5) + 8;
			// VvcPTLRecord
			const unsigned nConstraintBytes = r.U8() & 0x3F;
			const unsigned pt = r.U8();
			nProfile = pt >> 1;
			nTier = pt & 1;
			nLevel = r.U8();
			const auto gci = r.Bytes( nConstraintBytes );
			const bool bFrameOnly = !gci.empty() && (gci[0] & 0x80);
			const bool bMultilayer = !gci.empty() && (gci[0] & 0x40);
			if ( nSub > 1 ) {
				const unsigned f = r.U8();
				for ( int i = (int)nSub - 2; i >= 0; --i )
					if ( f & (0x80u >> (nSub - 2 - i)) )
						r.U8(); // sublayer_level_idc
			}
			const unsigned nSubProfiles = r.U8();
			r.Skip( 4 * (size_t)nSubProfiles );
			nW = r.BE16();
			nH = r.BE16();
			const unsigned nAvg = r.BE16();
			if ( r.Overrun() ) {
				o.Alert( ESeverity::Warning, "vvcC truncated in the profile/tier/level record!" );
				return false;
			}
			o.Value( 2, "general_profile_idc " + Named( nProfile, VvcProfileName( nProfile ) ) + ", tier " + (nTier ? "High" : "Main") + ", general_level_idc " + Num( nLevel )
				+ " (" + VvcLevelName( nLevel ) + "), chroma_format_idc " + Named( nChroma, ChromaFormatName( nChroma ) ) + ", bit depth " + Num( nDepth ) + ", max picture size "
				+ Num( nW ) + "x" + Num( nH ) + ", NAL length size " + Num( nLen + 1 ) );
			o.Value( 3, "ols_idx " + Num( nOls ) + ", num_sublayers " + Num( nSub ) + ", constant_frame_rate " + Num( nConst ) + ", avg_frame_rate " + Num( nAvg )
				+ (nAvg ? " (" + Fixed( nAvg / 256.0, 3 ) + " fps)" : std::string()) + ", frame_only_constraint " + Flag( bFrameOnly ) + ", multilayer_enabled " + Flag( bMultilayer )
				+ ", " + Num( nConstraintBytes ) + " constraint info bytes, " + Num( nSubProfiles ) + " sub-profiles" );
		}
		const bool bOk = ConfigArrays( r, o );
		if ( bPtl && !mVvcSps.empty() ) {
			const VvcSps& s = mVvcSps.begin()->second;
			if ( s.bValid && s.bPtl && (s.ptl.nProfile != nProfile || s.ptl.nLevel != nLevel || s.ptl.nTier != nTier) )
				o.Alert( ESeverity::Warning, "vvcC profile/tier/level (" + Num( nProfile ) + "/" + Num( nTier ) + "/" + Num( nLevel ) + ") differ from the SPS (" + Num( s.ptl.nProfile )
					+ "/" + Num( s.ptl.nTier ) + "/" + Num( s.ptl.nLevel ) + ")!" );
			if ( s.bValid && (s.nChroma != nChroma || s.nDepth != nDepth) )
				o.Alert( ESeverity::Warning, "vvcC chroma format/bit depth differ from the SPS!" );
			if ( s.bValid && (s.nMaxW != nW || s.nMaxH != nH) )
				o.Alert( ESeverity::Info, "vvcC max picture size " + Num( nW ) + "x" + Num( nH ) + " differs from the SPS (" + Num( s.nMaxW ) + "x" + Num( s.nMaxH ) + ")." );
		}
		TrailingBytes( r, o );
		return bOk;
	}

	// ---------------------------------------------------------------------------------------------------------------------
	// summary

	std::string PicturesText() const
	{
		std::string s = Num( nPics ) + (nPics == 1 ? " picture" : " pictures");
		if ( nFieldPics )
			s += " (" + Num( nFramePics ) + " frames, " + Num( nFieldPics ) + " fields)";
		std::string t;
		if ( nI ) Append( t, "I " + Num( nI ) );
		if ( nP ) Append( t, "P " + Num( nP ) );
		if ( nB ) Append( t, "B " + Num( nB ) );
		if ( nSi ) Append( t, "SI " + Num( nSi ) );
		if ( nSp ) Append( t, "SP " + Num( nSp ) );
		if ( nUnknownType ) Append( t, "unknown " + Num( nUnknownType ) );
		if ( !t.empty() )
			s += ": " + t;
		return s;
	}

	std::string KeysText() const
	{
		std::string s;
		if ( nIdr ) Append( s, "IDR " + Num( nIdr ) );
		if ( nIrapCra ) Append( s, "CRA " + Num( nIrapCra ) );
		if ( nBla ) Append( s, "BLA " + Num( nBla ) );
		if ( nGdr ) Append( s, "GDR " + Num( nGdr ) );
		if ( nINonKey ) Append( s, (e == EH26x::Avc ? "non-IDR I " : "non-IRAP I ") + Num( nINonKey ) + (nRecoveryI ? " (" + Num( nRecoveryI ) + " with recovery point SEI)" : std::string()) );
		if ( nRasl ) Append( s, "RASL " + Num( nRasl ) );
		if ( nRadl ) Append( s, "RADL " + Num( nRadl ) );
		return s;
	}

	void Hints( CCodecOutput& out ) const
	{
		if ( e == EH26x::Avc ) {
			for ( const auto& [id, s] : mAvcSps ) {
				if ( !s.bValid )
					continue;
				const bool bBaseline = s.nProfile == 66, bMain = s.nProfile == 77, bExtended = s.nProfile == 88;
				if ( bBaseline && nB )
					out.Alert( ESeverity::Warning, "B slices in a Baseline profile stream!" );
				if ( bBaseline && !s.bFrameMbsOnly )
					out.Alert( ESeverity::Warning, "Interlaced coding (frame_mbs_only_flag 0) in a Baseline profile stream!" );
				for ( const auto& [pid, pp] : mAvcPps ) {
					if ( pp.nSpsId != id )
						continue;
					if ( bBaseline && pp.bCabac )
						out.Alert( ESeverity::Warning, "CABAC (PPS id " + Num( pid ) + ") in a Baseline profile stream!" );
					if ( (bBaseline || bMain || bExtended) && pp.bTransform8x8 )
						out.Alert( ESeverity::Warning, "8x8 transform (PPS id " + Num( pid ) + ") requires High profile, the SPS signals " + std::string( AvcProfileName( s.nProfile, s.nConstraints ) ) + "!" );
					if ( (s.nConstraints & 0x40) && bBaseline && (pp.nSliceGroups > 1 || pp.bRedundantPicCnt) )
						out.Alert( ESeverity::Warning, "FMO/redundant pictures in a Constrained Baseline profile stream!" );
				}
				if ( (bBaseline || bMain || bExtended || s.nProfile == 100) && (s.nChroma != 1 || s.nDepthY != 8 || s.nDepthC != 8) )
					out.Alert( ESeverity::Warning, "Chroma format/bit depth not allowed in profile " + std::string( AvcProfileName( s.nProfile, s.nConstraints ) ) + "!" );
				if ( const AvcLevelLimit* l = AvcLevel( (s.nLevel == 11 && (s.nConstraints & 0x10) && (bBaseline || bMain || bExtended)) ? 9 : s.nLevel ) ) {
					const QWORD nFs = (QWORD)s.nWidthMbs * s.nHeightMapUnits * (s.bFrameMbsOnly ? 1 : 2);
					if ( nFs > l->nMaxFs )
						out.Alert( ESeverity::Warning, "Frame size " + Num( nFs ) + " macroblocks exceeds MaxFS " + Num( l->nMaxFs ) + " of level " + AvcLevelName( s.nLevel, s.nConstraints, s.nProfile ) + "!" );
					QWORD n = 0, d = 0;
					if ( s.vui.bTiming && TimingFps( e, s.vui.nUnitsInTick, s.vui.nTimeScale, n, d ) && d ) {
						const double fMbps = (double)nFs * (double)n / (double)d;
						if ( fMbps > l->nMaxMbps * 1.01 )
							out.Alert( ESeverity::Info, "Macroblock rate " + Fixed( fMbps, 0 ) + "/s (from the VUI frame rate) exceeds MaxMBPS " + Num( l->nMaxMbps ) + " of level "
								+ AvcLevelName( s.nLevel, s.nConstraints, s.nProfile ) + "." );
					}
				} else
					out.Alert( ESeverity::Warning, "Unknown level_idc " + Num( s.nLevel ) + "!" );
				break; // first SPS only
			}
		} else if ( e == EH26x::Hevc ) {
			const HevcSps* s = AnyHevcSps();
			if ( s && s->bValid && !s->bMultiLayerExt ) {
				const unsigned nProfile = HevcEffectiveProfile( s->ptl );
				if ( (nProfile == 1 || nProfile == 3) && (s->nDepthY > 8 || s->nDepthC > 8 || s->nChroma != 1) )
					out.Alert( ESeverity::Warning, "Chroma format/bit depth not allowed in the Main/Main Still Picture profile!" );
				if ( nProfile == 2 && (s->nDepthY > 10 || s->nDepthC > 10 || s->nChroma != 1) )
					out.Alert( ESeverity::Warning, "Chroma format/bit depth not allowed in the Main 10 profile!" );
				if ( const HevcLevelLimit* l = HevcLevel( s->ptl.nLevel ) ) {
					const QWORD nPs = (QWORD)s->nCodedW * s->nCodedH;
					const double fMax = std::sqrt( (double)l->nMaxLumaPs * 8.0 );
					if ( nPs > l->nMaxLumaPs )
						out.Alert( ESeverity::Warning, "Picture size " + Num( nPs ) + " luma samples exceeds MaxLumaPs " + Num( l->nMaxLumaPs ) + " of level " + HevcLevelName( s->ptl.nLevel ) + "!" );
					else if ( s->nCodedW > fMax || s->nCodedH > fMax )
						out.Alert( ESeverity::Warning, "Picture width or height exceeds sqrt(MaxLumaPs * 8) of level " + HevcLevelName( s->ptl.nLevel ) + "!" );
					QWORD n = 0, d = 0;
					if ( s->vui.bTiming && TimingFps( e, s->vui.nUnitsInTick, s->vui.nTimeScale, n, d ) && d ) {
						const double fSr = (double)nPs * (double)n / (double)d;
						if ( fSr > (double)l->nMaxLumaSr * 1.01 )
							out.Alert( ESeverity::Info, "Luma sample rate " + Fixed( fSr, 0 ) + "/s (from the VUI frame rate) exceeds MaxLumaSr " + Num( l->nMaxLumaSr ) + " of level "
								+ HevcLevelName( s->ptl.nLevel ) + "." );
					}
				} else if ( s->ptl.nLevel != 255 && s->ptl.nLevel != 0 )
					out.Alert( ESeverity::Info, "Unusual general_level_idc " + Num( s->ptl.nLevel ) + "." );
			}
		}
	}

	// VVC: adaptation parameter sets, picture size changes, subpictures, slice headers
	void VvcSummary( CCodecOutput& out ) const
	{
		if ( aVvcApsCount[0] || aVvcApsCount[1] || aVvcApsCount[2] ) {
			std::string s;
			const char* aName[3] = { "ALF", "LMCS", "scaling list" };
			for ( unsigned k = 0; k < 3; ++k ) {
				if ( !aVvcApsCount[k] )
					continue;
				std::string sIds;
				for ( const VvcApsKey& a : sVvcAps )
					if ( a.nType == k )
						Append( sIds, Num( a.nId ), " " );
				Append( s, std::string( aName[k] ) + " " + Num( aVvcApsCount[k] ) + " (ids " + sIds + ")" );
			}
			out.Value( 2, "Adaptation parameter sets: " + s );
		}
		if ( nVvcApsReserved )
			out.Alert( ESeverity::Warning, Num( nVvcApsReserved ) + " APS with a reserved aps_params_type!" );
		if ( nApsMissing )
			out.Alert( ESeverity::Error, Num( nApsMissing ) + " references of picture or slice headers to adaptation parameter sets that were not received (first: " + sFirstApsMissing + ")!" );
		if ( nVvcRprPics )
			out.Value( 2, "Reference picture resampling: " + Num( nVvcRprPics ) + " of " + Num( nVvcPicSizes ) + " pictures smaller than the SPS maximum (down to " + Num( nVvcMinW ) + "x" + Num( nVvcMinH )
				+ "), picture size changes " + Num( nVvcSizeChanges ) + " times" );
		if ( nVvcSizeErrors )
			out.Alert( ESeverity::Error, Num( nVvcSizeErrors ) + " pictures have a size that the SPS does not allow (first: " + sVvcSizeError + ")!" );
		if ( nVvcSubpicErrors )
			out.Alert( ESeverity::Error, Num( nVvcSubpicErrors ) + " pictures with subpictures that do not match the PPS (first: " + sVvcSubpicError + ")!" );
		if ( nVvcBadSubpicId )
			out.Alert( ESeverity::Error, Num( nVvcBadSubpicId ) + " slices with an unknown sh_subpic_id (first: " + Num( nVvcFirstBadSubpicId ) + ")!" );
		if ( nVvcSliceUnknown )
			out.Value( 2, Num( nVvcSliceUnknown ) + " slice headers not decoded (no picture header or parameter set, or not supported syntax): slice type unknown" );
	}

	void Summary( CCodecOutput& out ) const
	{
		// parameter sets
		std::string sPs;
		for ( const auto& [t, n] : mPsDistinct )
			Append( sPs, NalName( t ) + " " + Num( mPsTotal.at( t ) ) + (n != mPsTotal.at( t ) ? " (" + Num( n ) + " distinct)" : std::string()) );
		if ( !vPs.empty() ) {
			out.Begin( 2, "Parameter sets: " + sPs );
			for ( const auto& ps : vPs )
				Replay( ps.out, out );
			for ( const auto& [t, n] : mPsDistinct )
				if ( n > 4 )
					out.Value( 2, Num( n - 4 ) + " more distinct " + NalName( t ) + " not shown" );
			for ( const auto& [t, n] : mPsChanges )
				out.Alert( ESeverity::Info, NalName( t ) + " content changed " + Num( n ) + " times for the same id." );
			out.End();
		} else if ( nNals )
			out.Alert( ESeverity::Warning, "No parameter sets found!" );
		// SEI
		if ( nSeiMsgs ) {
			out.Begin( 2, "SEI messages: " + Num( nSeiMsgs ) );
			for ( const auto& [t, st] : mSei ) {
				std::string s = SeiLine( e, st.first );
				const size_t nColon = s.find( " bytes)" );
				if ( st.nCount > 1 && nColon != std::string::npos ) // "name (n bytes)" -> "name, count x (first n bytes)"
					s = s.substr( 0, s.find( " (" ) ) + ", " + Num( st.nCount ) + " times" + s.substr( nColon + 7 ) ;
				if ( st.nDistinctText > 1 )
					s += " (" + Num( st.nDistinctText ) + " different values)";
				out.Value( 2, s );
				for ( const auto& d : st.first.vDetail )
					out.Value( 3, "  " + d );
			}
			out.End();
		}
		// NAL units
		std::string sNal;
		for ( unsigned t = 0; t < 64; ++t )
			if ( aNal[t] )
				Append( sNal, NalName( t ) + " " + Num( aNal[t] ) );
		if ( nNals )
			out.Value( 2, "NAL units: " + Num( nNals ) + " (" + sNal + ")" );
		if ( nForbidden )
			out.Alert( ESeverity::Warning, Num( nForbidden ) + " NAL units with forbidden_zero_bit 1!" );
		if ( nBadHeader )
			out.Alert( ESeverity::Warning, Num( nBadHeader ) + " NAL units with an invalid header (nuh_temporal_id_plus1 0 or reserved bit set)!" );
		if ( nLengthErrors )
			out.Alert( ESeverity::Warning, Num( nLengthErrors ) + " NAL unit lengths exceed the sample size!" );
		if ( nAnnexBInLength )
			out.Alert( ESeverity::Warning, Num( nAnnexBInLength ) + " samples use start codes instead of NAL unit length fields!" );
		if ( nBeforePps )
			out.Value( 2, Num( nBeforePps ) + " slices before the first PPS (the stream does not start with parameter sets), not decodable" );
		if ( nMissingPps )
			out.Alert( ESeverity::Warning, Num( nMissingPps ) + " slices refer to a missing PPS (first: id " + Num( nFirstMissingPps ) + ")!" );
		if ( nRedundant )
			out.Value( 2, Num( nRedundant ) + " redundant coded slices (redundant_pic_cnt > 0)" );
		if ( e == EH26x::Vvc )
			VvcSummary( out );
		// pictures
		if ( nPics ) {
			out.Value( 2, "Pictures: " + PicturesText() );
			const std::string sKeys = KeysText();
			if ( !sKeys.empty() )
				out.Value( 2, "Random access: " + sKeys );
			std::string sGop = keyInt.nCount ? "key picture interval " + keyInt.Text() : std::string( keyInt.nLast == (QWORD)-1 ? "no key picture" : "one key picture" );
			if ( iInt.nCount && (iInt.nCount != keyInt.nCount || iInt.nSum != keyInt.nSum) )
				sGop += ", I-picture interval " + iInt.Text();
			if ( nB )
				sGop += ", max consecutive B " + Num( nMaxBRun ) + (nRefB ? ", reference B-pictures " + Num( nRefB ) + " (B-pyramid)" : std::string());
			if ( nOpenGop )
				sGop += ", open GOP (" + Num( nOpenGop ) + (e == EH26x::Avc ? " B after non-IDR I)" : " RASL after CRA)");
			else if ( nB || nRadl || nRasl )
				sGop += ", closed GOPs";
			if ( nIntraOnlyPics == nPics && nPics > 1 )
				sGop += ", intra only";
			if ( nPocPics > 1 && !bPocFields && (nReorderMax || nB) )
				sGop += ", reorder depth " + Num( nReorderMax ) + " (picture order count)";
			out.Value( 2, "GOP: " + sGop );
			if ( nReorderOver ) {
				const char* sName = e == EH26x::Avc ? "max_num_reorder_frames" : "max_num_reorder_pics";
				out.Alert( ESeverity::Error, Num( nReorderOver ) + " pictures are reordered further than the SPS allows (" + sName + " " + Num( (unsigned)nDeclReorder )
					+ "; up to " + Num( nReorderMax ) + " pictures precede a picture in decoding order and follow it in output order, first: picture " + Num( nFirstReorderOver ) + ")!" );
			}
			if ( nIdr == 0 && nIrapCra == 0 && nBla == 0 && nGdr == 0 && nSamples )
				out.Alert( ESeverity::Info, nRecoveryI ? std::string( "No IDR/IRAP picture, random access via recovery point SEI." ) : std::string( "No IDR/IRAP picture found." ) );
		}
		if ( e != EH26x::Avc ) {
			std::string s;
			unsigned nMaxTid = 0;
			for ( unsigned i = 0; i < 8; ++i )
				if ( aTidPics[i] ) {
					Append( s, "T" + Num( i ) + " " + Num( aTidPics[i] ) );
					nMaxTid = i;
				}
			if ( nMaxTid > 0 )
				out.Value( 2, "Temporal sub-layers (pictures): " + s );
		}
		if ( !mLayerPics.empty() || !mLayerNals.empty() ) {
			std::string s;
			for ( const auto& [l, n] : mLayerPics )
				Append( s, (e == EH26x::Avc ? (bSvc ? "dependency/quality " + Num( (l - 1) / 16 ) + "/" + Num( (l - 1) % 16 ) : "view_id " + Num( l - 1 )) : "nuh_layer_id " + Num( l )) + ": "
					+ Num( n ) + " pictures" );
			for ( const auto& [l, n] : mLayerNals )
				if ( !mLayerPics.contains( l ) && e != EH26x::Avc )
					Append( s, "nuh_layer_id " + Num( l ) + ": " + Num( n ) + " NAL units" );
			out.Value( 2, (e == EH26x::Avc ? (bSvc ? "SVC layers: " : "MVC non-base views: ") : "Layers above the base layer: ") + s );
		}
		// pic_struct, captions, HDR
		std::string sPs2;
		for ( unsigned i = 0; i < 16; ++i )
			if ( aPicStruct[i] )
				Append( sPs2, Named( i, e == EH26x::Avc ? AvcPicStructName( i ) : HevcPicStructName( i ) ) + " x" + Num( aPicStruct[i] ) );
		if ( !sPs2.empty() )
			out.Value( 2, "pic_struct: " + sPs2 );
		if ( nCcMsgs )
			out.Value( 2, "Closed captions (ATSC A/53): " + Num( nCcMsgs ) + " SEI messages, CEA-608 byte pairs " + Num( nCc608 ) + ", CEA-708 byte pairs " + Num( nCc708 ) );
		if ( nAfd ) {
			std::string s;
			for ( const auto& [a, n] : mAfd )
				Append( s, Named( a, AfdName( a ) ) + " x" + Num( n ) );
			out.Value( 2, "Active format description: " + Num( nAfd ) + " messages" + (s.empty() ? std::string() : ", " + s) );
		}
		if ( nBar )
			out.Value( 2, "Bar data: " + Num( nBar ) + " messages" );
		if ( nHdr10Plus )
			out.Value( 2, "HDR10+ (SMPTE ST 2094-40) metadata: " + Num( nHdr10Plus ) + " SEI messages" );
		if ( nHdrVivid )
			out.Value( 2, "HDR Vivid (CUVA) metadata: " + Num( nHdrVivid ) + " SEI messages" );
		if ( nDolbyT35 )
			out.Value( 2, "Dolby Vision T.35 metadata: " + Num( nDolbyT35 ) + " SEI messages" );
		// Dolby Vision
		if ( e == EH26x::Hevc && (bDv || aNal[62] || aNal[63]) ) {
			std::string s = "Dolby Vision: RPU NAL units (62) " + Num( aNal[62] ) + ", EL NAL units (63) " + Num( aNal[63] );
			if ( bDv )
				s += ", configuration profile " + Num( nDvProfile ) + " (rpu_present " + Flag( bDvRpu ) + ", el_present " + Flag( bDvEl ) + ", bl_present " + Flag( bDvBl ) + ")";
			out.Value( 2, s );
			if ( bDv && nPics && !nIncomplete ) {
				if ( bDvRpu && aNal[62] == 0 )
					out.Alert( ESeverity::Warning, "Dolby Vision configuration signals an RPU, but no RPU NAL unit (type 62) was found!" );
				if ( bDvRpu && aNal[62] && aNal[62] < nPics )
					out.Alert( ESeverity::Info, "Only " + Num( aNal[62] ) + " of " + Num( nPics ) + " pictures carry a Dolby Vision RPU." );
				if ( (nDvProfile == 5 || nDvProfile == 8) && aNal[63] )
					out.Alert( ESeverity::Warning, "Enhancement layer NAL units (type 63) in a single layer Dolby Vision profile " + Num( nDvProfile ) + " stream!" );
				if ( bDvEl && bDvBl && aNal[63] == 0 && nDvProfile == 7 )
					out.Alert( ESeverity::Info, "Dolby Vision profile 7 with BL and EL in one track, but no EL NAL units (type 63) were found." );
			}
		}
		// container samples
		if ( nSamples ) {
			if ( nSamplesNoPic )
				out.Alert( ESeverity::Info, Num( nSamplesNoPic ) + " of " + Num( nSamples ) + " samples contain no slice." );
			if ( nSamplesMultiPic )
				out.Value( 2, Num( nSamplesMultiPic ) + " samples contain more than one picture (field pairs/layers/views)" );
			if ( nSingleField )
				out.Alert( ESeverity::Info, Num( nSingleField ) + " samples contain a single field picture (first: sample " + Num( nFirstSingleField )
					+ "): the fields of a frame are stored in separate samples, the sample count and the sample durations refer to fields." );
			if ( nSameParity )
				out.Alert( ESeverity::Warning, Num( nSameParity ) + " samples contain two fields of the same parity (first: sample " + Num( nFirstSameParity ) + ")!" );
			if ( nIncomplete )
				out.Value( nFieldPics ? 2 : 3, Num( nIncomplete ) + " samples were analysed partially (beginning of the sample)"
					+ (nFieldPics ? ", the second field of a field pair that starts later in a sample is not counted" : "") );
			if ( nCKeyNonKey ) {
				std::string s = sKeyName + " set on " + Num( nCKeyNonKey ) + " pictures that are no " + (e == EH26x::Avc ? "IDR" : "IRAP/GDR") + " pictures (first: sample " + Num( nFirstCKeyNonKey ) + ")";
				if ( nCKeyRecovery )
					s += ", " + Num( nCKeyRecovery ) + " I-pictures with recovery point SEI";
				if ( nCKeyIntra )
					s += ", " + Num( nCKeyIntra ) + " other I-pictures";
				const QWORD nOther = nCKeyNonKey - nCKeyRecovery - nCKeyIntra;
				if ( nOther )
					s += ", " + Num( nOther ) + " P/B-pictures";
				out.Alert( nOther ? ESeverity::Warning : ESeverity::Info, s + (nOther ? "!" : ".") );
			}
			if ( nMissedKey )
				out.Alert( ESeverity::Warning, Num( nMissedKey ) + (e == EH26x::Avc ? " IDR pictures" : " IRAP/GDR pictures") + " without " + sKeyName + " (first: sample "
					+ Num( nFirstMissedKey ) + ")!" );
			if ( nCKeyCra )
				out.Alert( ESeverity::Info, Num( nCKeyCra ) + " CRA/BLA pictures are marked as key frames (open GOP, RASL pictures after them are not decodable when starting there)." );
			if ( nCKeyGdr )
				out.Alert( ESeverity::Info, Num( nCKeyGdr ) + " GDR pictures are marked as key frames (gradual decoding refresh)." );
		}
		Hints( out );
	}

	std::string SummaryLine() const
	{
		std::string s = info.Short();
		if ( nPics ) {
			Append( s, PicturesText() );
			if ( nB )
				s += ", B-frames";
			if ( nOpenGop )
				s += ", open GOP";
		}
		return s;
	}
};

// -------------------------------------------------------------------------------------------------------------------------
// CH26xStream

CH26xStream::CH26xStream( EH26x e ) : m_p( std::make_unique<CImpl>( e ) ) {}
CH26xStream::~CH26xStream() = default;
EH26x CH26xStream::Codec() const { return m_p->e; }
void CH26xStream::SetNalLengthSize( unsigned n ) const
{ m_p->nLengthSize = n <= 4 ? n : 4; m_p->info.nLengthSize = m_p->nLengthSize; }
unsigned CH26xStream::NalLengthSize() const { return m_p->nLengthSize; }
void CH26xStream::SetContainerKeyName( const std::string& s ) const { m_p->sKeyName = s; }
void CH26xStream::SetDolbyVision( unsigned nProfile, bool bRpu, bool bEl, bool bBl ) const
{
	m_p->bDv = true;
	m_p->nDvProfile = nProfile;
	m_p->bDvRpu = bRpu;
	m_p->bDvEl = bEl;
	m_p->bDvBl = bBl;
}

bool CH26xStream::Config( std::span<const BYTE> rec, CCodecOutput* pOut ) const
{
	CCodecOutput o;
	bool b = false;
	switch ( m_p->e ) {
	case EH26x::Avc: b = m_p->AvcC( rec.data(), rec.size(), o ); break;
	case EH26x::Hevc: b = m_p->HvcC( rec.data(), rec.size(), o ); break;
	case EH26x::Vvc: b = m_p->VvcC( rec.data(), rec.size(), o ); break;
	}
	if ( pOut )
		Replay( o, *pOut );
	return b;
}

bool CH26xStream::ConfigLhvC( std::span<const BYTE> rec, CCodecOutput* pOut ) const
{
	CCodecOutput o;
	const bool b = m_p->e == EH26x::Hevc && m_p->LhvC( rec.data(), rec.size(), o );
	if ( pOut )
		Replay( o, *pOut );
	return b;
}

bool CH26xStream::DecodeNal( std::span<const BYTE> nal, CCodecOutput& out ) const
{
	if ( nal.size() < NalHeaderSize( m_p->e ) ) {
		out.Alert( ESeverity::Warning, "NAL unit truncated!" );
		return false;
	}
	const unsigned t = NalUnitType( m_p->e, nal.data() );
	if ( !m_p->IsParamSet( t ) && !(m_p->e == EH26x::Avc ? t == 6 || t == 9 : m_p->e == EH26x::Hevc ? t == 39 || t == 40 : t == 23 || t == 24) )
		out.Value( 2, m_p->NalName( t ) + ", " + Num( nal.size() ) + " bytes" );
	m_p->Nal( nal.data(), nal.size(), nal.size(), &out );
	return true;
}

H26xFrame CH26xStream::Frame( std::span<const BYTE> data, int nContainerKey, CCodecOutput* pTrace, bool bComplete ) const
{
	return m_p->Frame( data.data(), data.size(), nContainerKey, pTrace, bComplete );
}

void CH26xStream::Stream( std::span<const BYTE> data ) const { m_p->Stream( data.data(), data.size() ); }
void CH26xStream::StreamEnd() const { m_p->StreamEnd(); }
void CH26xStream::SetStreamTrace( CCodecOutput* pOut, unsigned nAccessUnits ) const
{ m_p->pStreamTrace = pOut; m_p->nTraceAUs = nAccessUnits; }
void CH26xStream::Summary( CCodecOutput& out ) const { m_p->Summary( out ); }
std::string CH26xStream::SummaryLine() const { return m_p->SummaryLine(); }
const H26xInfo& CH26xStream::Info() const { return m_p->info; }
bool CH26xStream::HasSps() const { return m_p->info.bSps; }
QWORD CH26xStream::Pictures() const { return m_p->nPics; }
QWORD CH26xStream::AccessUnits() const { return m_p->nAUs; }
QWORD CH26xStream::NalUnits() const { return m_p->nNals; }
QWORD CH26xStream::LeadingBytes() const { return m_p->nLeadingBytes; }

// -------------------------------------------------------------------------------------------------------------------------
// single structures

bool DecodeAvcC( std::span<const BYTE> data, CCodecOutput& out, H26xInfo* pInfo )
{
	CH26xStream s( EH26x::Avc );
	const bool b = s.Config( data, &out );
	if ( pInfo )
		*pInfo = s.Info();
	return b;
}

bool DecodeHvcC( std::span<const BYTE> data, CCodecOutput& out, H26xInfo* pInfo )
{
	CH26xStream s( EH26x::Hevc );
	const bool b = s.Config( data, &out );
	if ( pInfo )
		*pInfo = s.Info();
	return b;
}

bool DecodeLhvC( std::span<const BYTE> data, CCodecOutput& out, H26xInfo* pInfo )
{
	CH26xStream s( EH26x::Hevc );
	const bool b = s.ConfigLhvC( data, &out );
	if ( pInfo )
		*pInfo = s.Info();
	return b;
}

bool DecodeVvcC( std::span<const BYTE> data, CCodecOutput& out, H26xInfo* pInfo )
{
	CH26xStream s( EH26x::Vvc );
	const bool b = s.Config( data, &out );
	if ( pInfo )
		*pInfo = s.Info();
	return b;
}

bool DecodeH26xNal( EH26x e, std::span<const BYTE> nal, CCodecOutput& out, H26xInfo* pInfo )
{
	CH26xStream s( e );
	const bool b = s.DecodeNal( nal, out );
	if ( pInfo )
		*pInfo = s.Info();
	return b;
}

} // namespace codec
