#include "Helper.h"
#include "CodecAV1.h"
#include "CodecH26x.h"
#include <algorithm>
#include <cstring>
#include <iomanip>
#include <map>
#include <set>

// Shared AV1 analysis, see CodecAV1.h
// References: AV1 Bitstream & Decoding Process Specification 1.0.0 with Errata 1 (sections 5, 6, 7, Annex A, Annex B),
// AV1 Codec ISO Media File Format Binding 1.2.0, Carriage of AV1 in MPEG-2 TS (AOM), Matroska AV1 codec mapping

namespace codec {

static std::string Num( QWORD n ) { return ToString( n ); }
static std::string Flag( bool b ) { return b ? "1" : "0"; }
static std::string Named( QWORD n, const char* s ) { return Num( n ) + (s ? " (" + std::string( s ) + ")" : std::string()); }
static void Append( std::string& s, const std::string& t, const char* sSep = ", " ) { if ( !t.empty() ) s += (s.empty() ? "" : sSep) + t; }
static std::string Fixed( double f, int nDigits )
{
	std::stringstream s;
	s << std::fixed << std::setprecision( nDigits ) << f;
	return s.str();
}

// -------------------------------------------------------------------------------------------------------------------------
// names

static constexpr unsigned OBU_SEQUENCE_HEADER = 1, OBU_TEMPORAL_DELIMITER = 2, OBU_FRAME_HEADER = 3, OBU_TILE_GROUP = 4, OBU_METADATA = 5, OBU_FRAME = 6,
	OBU_REDUNDANT_FRAME_HEADER = 7, OBU_TILE_LIST = 8, OBU_PADDING = 15;
static constexpr unsigned KEY_FRAME = 0, INTER_FRAME = 1, INTRA_ONLY_FRAME = 2, SWITCH_FRAME = 3;

const char* Av1ObuTypeName( unsigned n )
{
	static constexpr const char* s_a[] = { nullptr, "sequence header", "temporal delimiter", "frame header", "tile group", "metadata", "frame",
		"redundant frame header", "tile list", nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, "padding" };
	return n < std::size( s_a ) ? s_a[n] : nullptr;
}

const char* Av1ProfileName( unsigned n )
{
	static constexpr const char* s_a[] = { "Main", "High", "Professional" };
	return n < std::size( s_a ) ? s_a[n] : nullptr;
}

std::string Av1LevelName( unsigned n )
{
	if ( n == 31 )
		return "max";
	return Num( 2 + (n >> 2) ) + "." + Num( n & 3 );
}

static const char* FrameTypeText( unsigned n )
{
	static constexpr const char* s_a[] = { "KEY_FRAME", "INTER_FRAME", "INTRA_ONLY_FRAME", "SWITCH_FRAME" };
	return n < 4 ? s_a[n] : "?";
}

static EFrameType FrameTypeOf( unsigned n )
{
	static constexpr EFrameType s_a[] = { EFrameType::Key, EFrameType::Inter, EFrameType::IntraOnly, EFrameType::Switch };
	return n < 4 ? s_a[n] : EFrameType::Unknown;
}

// Annex A level limits (MaxPicSize, MaxHSize, MaxVSize), index seq_level_idx, 0 = level not defined
struct Av1Level { DWORD nPicSize, nHSize, nVSize; };
static constexpr Av1Level s_aLevels[] = {
	{ 147456, 2048, 1152 }, { 278784, 2816, 1584 }, { 0, 0, 0 }, { 0, 0, 0 },
	{ 665856, 4352, 2448 }, { 1065024, 5504, 3096 }, { 0, 0, 0 }, { 0, 0, 0 },
	{ 2359296, 6144, 3456 }, { 2359296, 6144, 3456 }, { 0, 0, 0 }, { 0, 0, 0 },
	{ 8912896, 8192, 4352 }, { 8912896, 8192, 4352 }, { 8912896, 8192, 4352 }, { 8912896, 8192, 4352 },
	{ 35651584, 16384, 8704 }, { 35651584, 16384, 8704 }, { 35651584, 16384, 8704 }, { 35651584, 16384, 8704 },
};

// -------------------------------------------------------------------------------------------------------------------------
// bit reading helpers

static bool ReadLeb128( const BYTE* p, size_t n, size_t& pos, QWORD& v )
{
	v = 0;
	for ( unsigned i = 0; i < 8; ++i ) {
		if ( pos >= n )
			return false;
		const BYTE b = p[pos++];
		v |= (QWORD)(b & 0x7F) << (7 * i);
		if ( !(b & 0x80) )
			return true;
	}
	return false;
}

static DWORD Uvlc( CBitReader& br )
{
	unsigned nZeros = 0;
	while ( !br.Bit() ) {
		if ( br.Overrun() || ++nZeros >= 32 )
			return 0xFFFFFFFFu;
	}
	return br.Bits( (int)nZeros ) + (DWORD)((1ull << nZeros) - 1);
}

static DWORD Ns( CBitReader& br, DWORD n ) // ns(n), 4.10.7
{
	if ( n <= 1 )
		return 0;
	int w = 0;
	for ( DWORD x = n; x != 0; x >>= 1 )
		++w;
	const DWORD m = (DWORD)((1ull << w) - n);
	const DWORD v = br.Bits( w - 1 );
	if ( v < m )
		return v;
	return (v << 1) - m + br.Bits( 1 );
}

static unsigned TileLog2( unsigned nBlk, unsigned nTarget )
{
	unsigned k = 0;
	while ( (nBlk << k) < nTarget && k < 31 )
		++k;
	return k;
}

// -------------------------------------------------------------------------------------------------------------------------
// sequence header

struct Av1Seq {
	bool bValid = false;
	unsigned nProfile = 0;
	bool bStill = false, bReduced = false;
	bool bTiming = false, bEqualPicInterval = false, bDecoderModel = false, bInitialDisplayDelay = false;
	DWORD nUnitsInTick = 0, nTimeScale = 0, nTicksPerPic = 0;
	unsigned nBufferDelayLen = 0, nBufferRemovalLen = 0, nFramePresLen = 0;
	unsigned nOps = 1;
	unsigned aOpIdc[32] = {}, aLevel[32] = {}, aTier[32] = {};
	bool aDecModel[32] = {};
	unsigned nMaxW = 0, nMaxH = 0, nWBits = 0, nHBits = 0;
	bool bFrameIdNumbers = false;
	unsigned nIdLen = 0, nDeltaIdLen = 0;
	bool b128 = false, bOrderHint = false, bRefFrameMvs = false, bSuperres = false, bCdef = false, bRestoration = false, bFilmGrain = false;
	unsigned nOrderHintBits = 0, nForceScreenContent = 0, nForceIntegerMv = 2;
	unsigned nBitDepth = 8;
	bool bMono = false, bColour = false, bFullRange = false, bSeparateUvDeltaQ = false;
	unsigned nPrimaries = 2, nTransfer = 2, nMatrix = 2, nSubX = 1, nSubY = 1, nChromaPos = 0;
	std::vector<BYTE> vRaw; // payload, for the change detection

	unsigned Chroma() const { return bMono ? 0u : (nSubX && nSubY) ? 1u : nSubX ? 2u : 3u; }
};

static const char* ChromaText( unsigned n )
{
	static constexpr const char* s_a[] = { "4:0:0", "4:2:0", "4:2:2", "4:4:4" };
	return n < 4 ? s_a[n] : "?";
}

static const char* ChromaPosName( unsigned n )
{
	static constexpr const char* s_a[] = { "unknown", "vertical", "colocated", "reserved" };
	return n < 4 ? s_a[n] : nullptr;
}

static bool ParseSequenceHeader( const BYTE* p, size_t n, Av1Seq& s, CCodecOutput* pOut )
{
	s = Av1Seq();
	s.vRaw.assign( p, p + n );
	CBitReader br( p, n );
	s.nProfile = br.Bits( 3 );
	s.bStill = br.Bit();
	s.bReduced = br.Bit();
	if ( s.bReduced ) {
		s.aLevel[0] = br.Bits( 5 );
	} else {
		s.bTiming = br.Bit();
		if ( s.bTiming ) {
			s.nUnitsInTick = br.Bits( 32 );
			s.nTimeScale = br.Bits( 32 );
			s.bEqualPicInterval = br.Bit();
			if ( s.bEqualPicInterval )
				s.nTicksPerPic = Uvlc( br );
			s.bDecoderModel = br.Bit();
			if ( s.bDecoderModel ) {
				s.nBufferDelayLen = br.Bits( 5 ) + 1;
				br.Bits( 32 ); // num_units_in_decoding_tick
				s.nBufferRemovalLen = br.Bits( 5 ) + 1;
				s.nFramePresLen = br.Bits( 5 ) + 1;
			}
		}
		s.bInitialDisplayDelay = br.Bit();
		s.nOps = br.Bits( 5 ) + 1;
		for ( unsigned i = 0; i < s.nOps; ++i ) {
			s.aOpIdc[i] = br.Bits( 12 );
			s.aLevel[i] = br.Bits( 5 );
			if ( s.aLevel[i] > 7 )
				s.aTier[i] = br.Bits( 1 );
			if ( s.bDecoderModel ) {
				s.aDecModel[i] = br.Bit();
				if ( s.aDecModel[i] ) {
					br.Skip( 2ull * s.nBufferDelayLen ); // decoder_buffer_delay, encoder_buffer_delay
					br.Bits( 1 ); // low_delay_mode_flag
				}
			}
			if ( s.bInitialDisplayDelay && br.Bit() )
				br.Bits( 4 );
		}
	}
	s.nWBits = br.Bits( 4 ) + 1;
	s.nHBits = br.Bits( 4 ) + 1;
	s.nMaxW = br.Bits( (int)s.nWBits ) + 1;
	s.nMaxH = br.Bits( (int)s.nHBits ) + 1;
	if ( !s.bReduced ) {
		s.bFrameIdNumbers = br.Bit();
		if ( s.bFrameIdNumbers ) {
			s.nDeltaIdLen = br.Bits( 4 ) + 2;
			s.nIdLen = br.Bits( 3 ) + 1 + s.nDeltaIdLen;
		}
	}
	s.b128 = br.Bit();
	const bool bFilterIntra = br.Bit(), bIntraEdge = br.Bit();
	bool bInterIntra = false, bMasked = false, bWarped = false, bDualFilter = false, bJntComp = false;
	if ( !s.bReduced ) {
		bInterIntra = br.Bit();
		bMasked = br.Bit();
		bWarped = br.Bit();
		bDualFilter = br.Bit();
		s.bOrderHint = br.Bit();
		if ( s.bOrderHint ) {
			bJntComp = br.Bit();
			s.bRefFrameMvs = br.Bit();
		}
		s.nForceScreenContent = br.Bit() ? 2u : br.Bits( 1 );
		if ( s.nForceScreenContent > 0 )
			s.nForceIntegerMv = br.Bit() ? 2u : br.Bits( 1 );
		else
			s.nForceIntegerMv = 2;
		if ( s.bOrderHint )
			s.nOrderHintBits = br.Bits( 3 ) + 1;
	} else {
		s.nForceScreenContent = 2;
		s.nForceIntegerMv = 2;
	}
	s.bSuperres = br.Bit();
	s.bCdef = br.Bit();
	s.bRestoration = br.Bit();
	// color_config()
	const bool bHigh = br.Bit();
	if ( s.nProfile == 2 && bHigh )
		s.nBitDepth = br.Bit() ? 12u : 10u;
	else
		s.nBitDepth = bHigh ? 10u : 8u;
	s.bMono = s.nProfile == 1 ? false : br.Bit();
	s.bColour = br.Bit();
	if ( s.bColour ) {
		s.nPrimaries = br.Bits( 8 );
		s.nTransfer = br.Bits( 8 );
		s.nMatrix = br.Bits( 8 );
	}
	if ( s.bMono ) {
		s.bFullRange = br.Bit();
		s.nSubX = s.nSubY = 1;
	} else if ( s.nPrimaries == 1 && s.nTransfer == 13 && s.nMatrix == 0 ) {
		s.bFullRange = true;
		s.nSubX = s.nSubY = 0;
	} else {
		s.bFullRange = br.Bit();
		if ( s.nProfile == 0 )
			s.nSubX = s.nSubY = 1;
		else if ( s.nProfile == 1 )
			s.nSubX = s.nSubY = 0;
		else if ( s.nBitDepth == 12 ) {
			s.nSubX = br.Bits( 1 );
			s.nSubY = s.nSubX ? br.Bits( 1 ) : 0u;
		} else {
			s.nSubX = 1;
			s.nSubY = 0;
		}
		if ( s.nSubX && s.nSubY )
			s.nChromaPos = br.Bits( 2 );
	}
	if ( !s.bMono )
		s.bSeparateUvDeltaQ = br.Bit();
	s.bFilmGrain = br.Bit();
	s.bValid = !br.Overrun();
	if ( !pOut )
		return s.bValid;
	CCodecOutput& out = *pOut;
	const char* sProfile = Av1ProfileName( s.nProfile );
	out.Begin( 2, "Sequence header: seq_profile " + Named( s.nProfile, sProfile ) + ", seq_level_idx[0] " + Num( s.aLevel[0] ) + " (level " + Av1LevelName( s.aLevel[0] )
		+ (s.aTier[0] ? ", High tier)" : ")") + ", max " + Num( s.nMaxW ) + "x" + Num( s.nMaxH ) + ", " + ChromaText( s.Chroma() ) + " " + Num( s.nBitDepth ) + " bit"
		+ (s.bStill ? ", still picture" : "") + (s.bReduced ? ", reduced still picture header" : "") );
	if ( s.bTiming ) {
		std::string t = "Timing info: num_units_in_display_tick " + Num( s.nUnitsInTick ) + ", time_scale " + Num( s.nTimeScale );
		if ( s.bEqualPicInterval && s.nTicksPerPic != 0xFFFFFFFFu && s.nUnitsInTick )
			t += ", equal_picture_interval, " + FormatFrameRate( s.nTimeScale, (QWORD)s.nUnitsInTick * (s.nTicksPerPic + 1ull) ) + " fps";
		out.Value( 2, t );
		if ( s.bDecoderModel )
			out.Value( 3, "Decoder model info: buffer_delay_length " + Num( s.nBufferDelayLen ) + ", buffer_removal_time_length " + Num( s.nBufferRemovalLen )
				+ ", frame_presentation_time_length " + Num( s.nFramePresLen ) );
	}
	if ( s.nOps > 1 || s.aOpIdc[0] ) {
		for ( unsigned i = 0; i < s.nOps; ++i )
			out.Value( 3, "Operating point " + Num( i ) + ": idc 0x" + ToHexString( (WORD)s.aOpIdc[i] ) + " (temporal layers 0x" + ToHexString( (BYTE)(s.aOpIdc[i] & 0xFF) )
				+ ", spatial layers 0x" + ToHexString( (BYTE)(s.aOpIdc[i] >> 8) ) + "), level " + Av1LevelName( s.aLevel[i] ) + (s.aTier[i] ? " High tier" : "")
				+ (s.aDecModel[i] ? ", decoder model" : "") );
	}
	out.Value( 3, "Colour config: BitDepth " + Num( s.nBitDepth ) + ", mono_chrome " + Flag( s.bMono ) + ", subsampling " + Num( s.nSubX ) + "," + Num( s.nSubY )
		+ (s.nSubX && s.nSubY && !s.bMono ? ", chroma_sample_position " + Named( s.nChromaPos, ChromaPosName( s.nChromaPos ) ) : std::string()) + ", color_range " + (s.bFullRange ? "full" : "limited") );
	if ( s.bColour )
		out.Value( 2, "Colour description: " + ColourDescription( s.nPrimaries, s.nTransfer, s.nMatrix ) );
	out.Value( 3, "Tools: 128x128 superblocks " + Flag( s.b128 ) + ", filter_intra " + Flag( bFilterIntra ) + ", intra_edge " + Flag( bIntraEdge ) + ", interintra " + Flag( bInterIntra )
		+ ", masked_compound " + Flag( bMasked ) + ", warped_motion " + Flag( bWarped ) + ", dual_filter " + Flag( bDualFilter ) + ", order_hint " + Flag( s.bOrderHint )
		+ (s.bOrderHint ? " (" + Num( s.nOrderHintBits ) + " bits), jnt_comp " + Flag( bJntComp ) + ", ref_frame_mvs " + Flag( s.bRefFrameMvs ) : std::string())
		+ ", superres " + Flag( s.bSuperres ) + ", cdef " + Flag( s.bCdef ) + ", restoration " + Flag( s.bRestoration ) + ", screen content tools "
		+ (s.nForceScreenContent == 2 ? "per frame" : Flag( s.nForceScreenContent != 0 )) + (s.bFrameIdNumbers ? ", frame_id_numbers" : "") );
	out.Value( 2, "film_grain_params_present " + Flag( s.bFilmGrain ) );
	if ( !s.bValid )
		out.Alert( ESeverity::Warning, "Sequence header truncated!" );
	if ( s.nProfile > 2 )
		out.Alert( ESeverity::Warning, "Reserved seq_profile " + Num( s.nProfile ) + "!" );
	const unsigned nLev = s.aLevel[0];
	if ( nLev < std::size( s_aLevels ) && s_aLevels[nLev].nPicSize ) {
		const Av1Level& l = s_aLevels[nLev];
		if ( (QWORD)s.nMaxW * s.nMaxH > l.nPicSize || s.nMaxW > l.nHSize || s.nMaxH > l.nVSize )
			out.Alert( ESeverity::Warning, "Maximum frame size " + Num( s.nMaxW ) + "x" + Num( s.nMaxH ) + " exceeds the limits of level " + Av1LevelName( nLev ) + " ("
				+ Num( l.nHSize ) + "x" + Num( l.nVSize ) + ", " + Num( l.nPicSize ) + " samples)!" );
	} else if ( nLev != 31 && nLev < 24 )
		out.Alert( ESeverity::Warning, "seq_level_idx " + Num( nLev ) + " is not defined!" );
	out.End();
	return s.bValid;
}

static void SeqToInfo( const Av1Seq& s, VideoInfo& i )
{
	i.bHeader = true;
	i.nWidth = s.nMaxW;
	i.nHeight = s.nMaxH;
	i.nBitDepth = s.nBitDepth;
	i.nChroma = s.Chroma();
	i.bColour = s.bColour;
	i.nPrimaries = s.nPrimaries;
	i.nTransfer = s.nTransfer;
	i.nMatrix = s.nMatrix;
	i.bFullRange = s.bFullRange;
	if ( s.bTiming && s.bEqualPicInterval && s.nUnitsInTick && s.nTicksPerPic != 0xFFFFFFFFu ) {
		i.nFpsNum = s.nTimeScale;
		i.nFpsDen = (QWORD)s.nUnitsInTick * (s.nTicksPerPic + 1ull);
	}
	const char* sProfile = Av1ProfileName( s.nProfile );
	i.sProfile = std::string( sProfile ? sProfile : "profile " ) + (sProfile ? "" : Num( s.nProfile ).c_str()) + "@" + Av1LevelName( s.aLevel[0] ) + (s.aTier[0] ? " High tier" : "");
}

// -------------------------------------------------------------------------------------------------------------------------
// frame header (uncompressed_header up to tile_info)

struct Av1RefState {
	bool bValid[8] = {};
	unsigned aType[8] = {}, aW[8] = {}, aH[8] = {}, aRenderW[8] = {}, aRenderH[8] = {}, aUpscaledW[8] = {};
};

struct Av1FrameHdr {
	bool bOk = false, bShowExisting = false, bShow = true, bShowable = false, bErrorRes = false;
	unsigned nType = KEY_FRAME, nShowIdx = 0, nRefresh = 0;
	unsigned nW = 0, nH = 0, nUpW = 0, nRenderW = 0, nRenderH = 0;
	bool bSize = false, bTiles = false, bSuperres = false, bIntrabc = false;
	unsigned nTileCols = 0, nTileRows = 0;
};

static void TileInfo( CBitReader& br, const Av1Seq& s, Av1FrameHdr& h )
{
	const unsigned nMiCols = 2 * ((h.nW + 7) >> 3), nMiRows = 2 * ((h.nH + 7) >> 3);
	const unsigned sbCols = s.b128 ? (nMiCols + 31) >> 5 : (nMiCols + 15) >> 4;
	const unsigned sbRows = s.b128 ? (nMiRows + 31) >> 5 : (nMiRows + 15) >> 4;
	const unsigned sbShift = s.b128 ? 5u : 4u, sbSize = sbShift + 2;
	const unsigned maxTileWidthSb = 4096u >> sbSize;
	unsigned maxTileAreaSb = (4096u * 2304u) >> (2 * sbSize);
	const unsigned minLog2TileCols = TileLog2( maxTileWidthSb, sbCols );
	const unsigned maxLog2TileCols = TileLog2( 1, std::min( sbCols, 64u ) );
	const unsigned maxLog2TileRows = TileLog2( 1, std::min( sbRows, 64u ) );
	const unsigned minLog2Tiles = std::max( minLog2TileCols, TileLog2( maxTileAreaSb, sbRows * sbCols ) );
	unsigned nCols = 0, nRows = 0;
	if ( br.Bit() ) { // uniform_tile_spacing_flag
		unsigned nColsLog2 = minLog2TileCols;
		while ( nColsLog2 < maxLog2TileCols && br.Bit() )
			++nColsLog2;
		const unsigned w = (sbCols + (1u << nColsLog2) - 1) >> nColsLog2;
		for ( unsigned start = 0; start < sbCols && w; start += w )
			++nCols;
		const unsigned minLog2TileRows = minLog2Tiles > nColsLog2 ? minLog2Tiles - nColsLog2 : 0;
		unsigned nRowsLog2 = minLog2TileRows;
		while ( nRowsLog2 < maxLog2TileRows && br.Bit() )
			++nRowsLog2;
		const unsigned hh = (sbRows + (1u << nRowsLog2) - 1) >> nRowsLog2;
		for ( unsigned start = 0; start < sbRows && hh; start += hh )
			++nRows;
	} else {
		unsigned widest = 0;
		for ( unsigned start = 0; start < sbCols && nCols < 64 && !br.Overrun(); ++nCols ) {
			const unsigned maxWidth = std::min( sbCols - start, maxTileWidthSb );
			const unsigned size = Ns( br, maxWidth ) + 1;
			widest = std::max( widest, size );
			start += size;
		}
		if ( minLog2Tiles > 0 )
			maxTileAreaSb = (sbRows * sbCols) >> (minLog2Tiles + 1);
		else
			maxTileAreaSb = sbRows * sbCols;
		const unsigned maxTileHeightSb = std::max( widest ? maxTileAreaSb / widest : 1u, 1u );
		for ( unsigned start = 0; start < sbRows && nRows < 64 && !br.Overrun(); ++nRows ) {
			const unsigned maxHeight = std::min( sbRows - start, maxTileHeightSb );
			start += Ns( br, maxHeight ) + 1;
		}
	}
	if ( !br.Overrun() ) {
		h.bTiles = true;
		h.nTileCols = nCols;
		h.nTileRows = nRows;
	}
}

static void SuperresAndSize( CBitReader& br, const Av1Seq& s, Av1FrameHdr& h )
{
	h.nUpW = h.nW;
	if ( s.bSuperres && br.Bit() ) {
		const unsigned nDenom = br.Bits( 3 ) + 9;
		h.bSuperres = true;
		h.nW = (h.nUpW * 8 + nDenom / 2) / nDenom;
	}
}

static void RenderSize( CBitReader& br, Av1FrameHdr& h )
{
	if ( br.Bit() ) {
		h.nRenderW = br.Bits( 16 ) + 1;
		h.nRenderH = br.Bits( 16 ) + 1;
	} else {
		h.nRenderW = h.nUpW;
		h.nRenderH = h.nH;
	}
}

static Av1FrameHdr ParseFrameHeader( const BYTE* p, size_t n, const Av1Seq& s, Av1RefState& ref, unsigned nTid, unsigned nSid )
{
	Av1FrameHdr h;
	CBitReader br( p, n );
	bool bFrameSizeOverride = false;
	if ( s.bReduced ) {
		h.nType = KEY_FRAME;
		h.bShow = true;
		h.bShowable = false;
	} else {
		h.bShowExisting = br.Bit();
		if ( h.bShowExisting ) {
			h.nShowIdx = br.Bits( 3 );
			h.bOk = !br.Overrun();
			h.nType = ref.bValid[h.nShowIdx] ? ref.aType[h.nShowIdx] : INTER_FRAME;
			if ( h.nType == KEY_FRAME ) // a shown key frame refreshes all reference frames (7.21)
				for ( unsigned i = 0; i < 8; ++i ) {
					ref.bValid[i] = ref.bValid[h.nShowIdx];
					ref.aType[i] = KEY_FRAME;
					ref.aW[i] = ref.aW[h.nShowIdx];
					ref.aH[i] = ref.aH[h.nShowIdx];
					ref.aUpscaledW[i] = ref.aUpscaledW[h.nShowIdx];
					ref.aRenderW[i] = ref.aRenderW[h.nShowIdx];
					ref.aRenderH[i] = ref.aRenderH[h.nShowIdx];
				}
			return h;
		}
		h.nType = br.Bits( 2 );
		h.bShow = br.Bit();
		if ( h.bShow && s.bDecoderModel && !s.bEqualPicInterval )
			br.Skip( s.nFramePresLen ); // temporal_point_info
		h.bShowable = h.bShow ? h.nType != KEY_FRAME : br.Bit();
		if ( h.nType == SWITCH_FRAME || (h.nType == KEY_FRAME && h.bShow) )
			h.bErrorRes = true;
		else
			h.bErrorRes = br.Bit();
	}
	const bool bIntra = h.nType == KEY_FRAME || h.nType == INTRA_ONLY_FRAME;
	if ( h.nType == KEY_FRAME && h.bShow )
		for ( unsigned i = 0; i < 8; ++i )
			ref.bValid[i] = false;
	const bool bDisableCdfUpdate = br.Bit();
	(void)bDisableCdfUpdate;
	const unsigned nScreen = s.nForceScreenContent == 2 ? br.Bits( 1 ) : s.nForceScreenContent;
	if ( nScreen && s.nForceIntegerMv == 2 )
		br.Bits( 1 ); // force_integer_mv
	if ( s.bFrameIdNumbers )
		br.Skip( s.nIdLen ); // current_frame_id
	if ( h.nType == SWITCH_FRAME )
		bFrameSizeOverride = true;
	else if ( !s.bReduced )
		bFrameSizeOverride = br.Bit();
	br.Skip( s.nOrderHintBits ); // order_hint
	if ( !(bIntra || h.bErrorRes) )
		br.Bits( 3 ); // primary_ref_frame
	if ( s.bDecoderModel && br.Bit() ) { // buffer_removal_time_present_flag
		for ( unsigned op = 0; op < s.nOps; ++op ) {
			if ( !s.aDecModel[op] )
				continue;
			const unsigned idc = s.aOpIdc[op];
			const bool bIn = idc == 0 || (((idc >> nTid) & 1) && ((idc >> (nSid + 8)) & 1));
			if ( bIn )
				br.Skip( s.nBufferRemovalLen );
		}
	}
	if ( h.nType == SWITCH_FRAME || (h.nType == KEY_FRAME && h.bShow) )
		h.nRefresh = 0xFF;
	else
		h.nRefresh = br.Bits( 8 );
	if ( (!bIntra || h.nRefresh != 0xFF) && h.bErrorRes && s.bOrderHint )
		br.Skip( 8ull * s.nOrderHintBits ); // ref_order_hint[]
	bool bSize = false;
	if ( bIntra ) {
		if ( bFrameSizeOverride ) {
			h.nW = br.Bits( (int)s.nWBits ) + 1;
			h.nH = br.Bits( (int)s.nHBits ) + 1;
		} else {
			h.nW = s.nMaxW;
			h.nH = s.nMaxH;
		}
		SuperresAndSize( br, s, h );
		RenderSize( br, h );
		if ( nScreen && h.nUpW == h.nW )
			h.bIntrabc = br.Bit();
		bSize = true;
	} else {
		bool bShort = false;
		if ( s.bOrderHint ) {
			bShort = br.Bit(); // frame_refs_short_signaling
			if ( bShort )
				br.Bits( 6 ); // last_frame_idx, gold_frame_idx
		}
		unsigned aIdx[7] = {};
		for ( unsigned i = 0; i < 7; ++i ) {
			if ( !bShort )
				aIdx[i] = br.Bits( 3 );
			if ( s.bFrameIdNumbers )
				br.Skip( s.nDeltaIdLen );
		}
		if ( bShort ) // the derived indices are not computed: frame_size_with_refs can not be resolved
			bSize = false;
		if ( bFrameSizeOverride && !h.bErrorRes ) {
			bool bFound = false;
			for ( unsigned i = 0; i < 7 && !bFound; ++i ) {
				if ( br.Bit() ) {
					bFound = true;
					const unsigned r = aIdx[i];
					if ( bShort || !ref.bValid[r] )
						break;
					h.nUpW = ref.aUpscaledW[r];
					h.nW = h.nUpW;
					h.nH = ref.aH[r];
					h.nRenderW = ref.aRenderW[r];
					h.nRenderH = ref.aRenderH[r];
					bSize = true;
				}
			}
			if ( bFound && bSize ) {
				if ( s.bSuperres && br.Bit() ) {
					const unsigned nDenom = br.Bits( 3 ) + 9;
					h.bSuperres = true;
					h.nW = (h.nUpW * 8 + nDenom / 2) / nDenom;
				}
			} else if ( !bFound ) {
				h.nW = br.Bits( (int)s.nWBits ) + 1;
				h.nH = br.Bits( (int)s.nHBits ) + 1;
				SuperresAndSize( br, s, h );
				RenderSize( br, h );
				bSize = true;
			}
		} else {
			if ( bFrameSizeOverride ) {
				h.nW = br.Bits( (int)s.nWBits ) + 1;
				h.nH = br.Bits( (int)s.nHBits ) + 1;
			} else {
				h.nW = s.nMaxW;
				h.nH = s.nMaxH;
			}
			SuperresAndSize( br, s, h );
			RenderSize( br, h );
			bSize = true;
		}
		if ( bSize ) {
			const bool bForceIntegerMv = s.nForceIntegerMv == 2 ? false : s.nForceIntegerMv != 0;
			if ( !bForceIntegerMv )
				br.Bits( 1 ); // allow_high_precision_mv
			if ( !br.Bit() ) // is_filter_switchable
				br.Bits( 2 ); // interpolation_filter
			br.Bits( 1 ); // is_motion_mode_switchable
			if ( !h.bErrorRes && s.bRefFrameMvs )
				br.Bits( 1 ); // use_ref_frame_mvs
		}
	}
	h.bSize = bSize && !br.Overrun();
	if ( h.bSize ) {
		if ( !(s.bReduced || bDisableCdfUpdate) )
			br.Bits( 1 ); // disable_frame_end_update_cdf
		TileInfo( br, s, h );
	}
	h.bOk = !br.Overrun() || h.bSize;
	// reference frame update (sizes for frame_size_with_refs)
	for ( unsigned i = 0; i < 8; ++i )
		if ( (h.nRefresh >> i) & 1 ) {
			ref.bValid[i] = h.bSize;
			ref.aType[i] = h.nType;
			ref.aW[i] = h.nW;
			ref.aH[i] = h.nH;
			ref.aUpscaledW[i] = h.nUpW;
			ref.aRenderW[i] = h.nRenderW;
			ref.aRenderH[i] = h.nRenderH;
		}
	return h;
}

// -------------------------------------------------------------------------------------------------------------------------
// metadata OBU

struct Av1MetaFacts { bool bCll = false, bMdcv = false, bT35 = false, bHdr10Plus = false, bScal = false, bTimecode = false; std::string sText; };

static Av1MetaFacts ParseMetadata( const BYTE* p, size_t n )
{
	Av1MetaFacts f;
	size_t pos = 0;
	QWORD nType = 0;
	if ( !ReadLeb128( p, n, pos, nType ) ) {
		f.sText = "metadata: truncated!";
		return f;
	}
	CBitReader br( p + pos, n - pos );
	switch ( nType ) {
	case 1: {
		f.bCll = true;
		const DWORD nCll = br.Bits( 16 ), nFall = br.Bits( 16 );
		f.sText = "HDR content light level: max_cll " + Num( nCll ) + " cd/m2, max_fall " + Num( nFall ) + " cd/m2";
		break; }
	case 2: {
		f.bMdcv = true;
		std::string s = "HDR mastering display colour volume: primaries";
		for ( int i = 0; i < 3; ++i ) {
			const DWORD x = br.Bits( 16 ), y = br.Bits( 16 );
			s += " (" + Fixed( x / 65536.0, 4 ) + "," + Fixed( y / 65536.0, 4 ) + ")";
		}
		const DWORD wx = br.Bits( 16 ), wy = br.Bits( 16 );
		const DWORD lmax = br.Bits( 32 ), lmin = br.Bits( 32 );
		f.sText = s + ", white point (" + Fixed( wx / 65536.0, 4 ) + "," + Fixed( wy / 65536.0, 4 ) + "), luminance max " + Fixed( lmax / 256.0, 2 ) + " min "
			+ Fixed( lmin / 16384.0, 4 ) + " cd/m2";
		break; }
	case 3: {
		f.bScal = true;
		const DWORD nMode = br.Bits( 8 );
		f.sText = "scalability: scalability_mode_idc " + Num( nMode ) + (nMode < 14 ? " (" + std::string( nMode < 3 ? "L1T2/L1T3/L2T1 family" : "predefined structure") + ")" : nMode == 14 ? std::string( " (SCALABILITY_SS)" ) : std::string());
		if ( nMode == 14 ) {
			const DWORD nSpatial = br.Bits( 2 ) + 1;
			f.sText += ", spatial layers " + Num( nSpatial );
		}
		break; }
	case 4: {
		f.bT35 = true;
		bool bHdr10Plus = false;
		// payload up to the trailing bits (last non-zero byte 0x80)
		size_t m = n - pos;
		while ( m > 0 && p[pos + m - 1] == 0 )
			--m;
		if ( m > 0 && p[pos + m - 1] == 0x80 )
			--m;
		f.sText = "ITU-T T.35: " + DecodeT35( std::span<const BYTE>( p + pos, m ), &bHdr10Plus );
		f.bHdr10Plus = bHdr10Plus;
		break; }
	case 5: {
		f.bTimecode = true;
		const DWORD nCounting = br.Bits( 5 );
		const bool bFull = br.Bit(), bDisc = br.Bit(), bDropped = br.Bit();
		const DWORD nFrames = br.Bits( 9 );
		DWORD nS = 0, nM = 0, nH = 0;
		if ( bFull ) {
			nS = br.Bits( 6 );
			nM = br.Bits( 6 );
			nH = br.Bits( 5 );
		} else if ( br.Bit() ) {
			nS = br.Bits( 6 );
			if ( br.Bit() ) {
				nM = br.Bits( 6 );
				if ( br.Bit() )
					nH = br.Bits( 5 );
			}
		}
		std::stringstream ss;
		ss << std::setfill( '0' ) << std::setw( 2 ) << nH << ':' << std::setw( 2 ) << nM << ':' << std::setw( 2 ) << nS << (bDropped ? ';' : ':') << std::setw( 2 ) << nFrames;
		f.sText = "timecode " + ss.str() + ", counting_type " + Num( nCounting ) + (bDisc ? ", discontinuity" : "") + (bFull ? "" : ", partial");
		break; }
	default:
		f.sText = "metadata_type " + Num( nType ) + (nType >= 6 && nType <= 31 ? " (reserved)" : " (unregistered user private)");
		break;
	}
	if ( br.Overrun() )
		f.sText += " (truncated!)";
	return f;
}

// -------------------------------------------------------------------------------------------------------------------------
// OBU iteration

struct Av1Obu {
	unsigned nType = 0, nTid = 0, nSid = 0;
	bool bExt = false, bHasSize = false, bForbidden = false;
	const BYTE* p = nullptr; // payload
	size_t n = 0;            // payload bytes available
	QWORD nSize = 0;         // payload size declared
};

// low overhead bitstream format: calls f( obu ) for every OBU, returns false on a structure error (sError set)
template<typename F> static bool ForEachObu( const BYTE* p, size_t n, F f, std::string& sError )
{
	size_t pos = 0;
	unsigned nCount = 0;
	while ( pos < n && nCount < 100000 ) {
		Av1Obu o;
		const BYTE h = p[pos++];
		o.bForbidden = (h & 0x80) != 0;
		o.nType = (h >> 3) & 0x0F;
		o.bExt = (h & 0x04) != 0;
		o.bHasSize = (h & 0x02) != 0;
		if ( o.bExt ) {
			if ( pos >= n ) {
				sError = "OBU extension header truncated";
				return false;
			}
			o.nTid = p[pos] >> 5;
			o.nSid = (p[pos] >> 3) & 3;
			++pos;
		}
		if ( o.bHasSize ) {
			if ( !ReadLeb128( p, n, pos, o.nSize ) ) {
				sError = "obu_size truncated";
				return false;
			}
		} else
			o.nSize = n - pos;
		o.p = p + pos;
		o.n = (size_t)std::min<QWORD>( o.nSize, n - pos );
		++nCount;
		if ( !f( o ) )
			return true;
		if ( o.nSize > n - pos ) {
			sError = "obu_size " + Num( o.nSize ) + " exceeds the data (" + Num( n - pos ) + " bytes left)";
			return false;
		}
		pos += (size_t)o.nSize;
	}
	return true;
}

// -------------------------------------------------------------------------------------------------------------------------
// single structures

bool DecodeAv1Obus( std::span<const BYTE> data, CCodecOutput& out, VideoInfo* pInfo )
{
	bool bSeq = false;
	std::string sError;
	Av1Seq seq;
	Av1RefState ref;
	ForEachObu( data.data(), data.size(), [&]( const Av1Obu& o ) {
		const char* sName = Av1ObuTypeName( o.nType );
		std::string sHead = "OBU " + Named( o.nType, sName ) + ", " + Num( o.nSize ) + " bytes" + (o.bExt ? ", temporal_id " + Num( o.nTid ) + ", spatial_id " + Num( o.nSid ) : std::string());
		if ( o.bForbidden )
			out.Alert( ESeverity::Warning, "obu_forbidden_bit set!" );
		if ( o.nType == OBU_SEQUENCE_HEADER ) {
			out.Begin( 3, sHead );
			if ( ParseSequenceHeader( o.p, o.n, seq, &out ) ) {
				bSeq = true;
				if ( pInfo )
					SeqToInfo( seq, *pInfo );
			}
			out.End();
		} else if ( o.nType == OBU_METADATA ) {
			out.Value( 2, sHead + ": " + ParseMetadata( o.p, o.n ).sText );
		} else if ( (o.nType == OBU_FRAME || o.nType == OBU_FRAME_HEADER) && seq.bValid ) {
			const Av1FrameHdr fh = ParseFrameHeader( o.p, o.n, seq, ref, o.nTid, o.nSid );
			out.Value( 3, sHead + ": " + (fh.bShowExisting ? "show_existing_frame " + Num( fh.nShowIdx ) : std::string( FrameTypeText( fh.nType ) ) + ", show_frame " + Flag( fh.bShow )
				+ (fh.bSize ? ", " + Num( fh.nUpW ) + "x" + Num( fh.nH ) : std::string()) + (fh.bTiles ? ", tiles " + Num( fh.nTileCols ) + "x" + Num( fh.nTileRows ) : std::string())) );
		} else
			out.Value( 3, sHead );
		return true;
	}, sError );
	if ( !sError.empty() )
		out.Alert( ESeverity::Warning, sError + "!" );
	return bSeq;
}

bool DecodeAv1C( std::span<const BYTE> data, CCodecOutput& out, VideoInfo* pInfo )
{
	if ( data.size() < 4 ) {
		out.Alert( ESeverity::Error, "av1C too short (" + Num( data.size() ) + " bytes)!" );
		return false;
	}
	const BYTE* p = data.data();
	const unsigned nMarker = p[0] >> 7, nVersion = p[0] & 0x7Fu;
	const unsigned nProfile = p[1] >> 5, nLevel = p[1] & 0x1Fu;
	const unsigned nTier = p[2] >> 7;
	const bool bHigh = (p[2] & 0x40) != 0, bTwelve = (p[2] & 0x20) != 0, bMono = (p[2] & 0x10) != 0;
	const unsigned nSubX = (p[2] >> 3) & 1u, nSubY = (p[2] >> 2) & 1u, nPos = p[2] & 3u;
	const unsigned nBitDepth = bHigh ? ((nProfile == 2 && bTwelve) ? 12u : 10u) : 8u;
	const unsigned nChroma = bMono ? 0u : (nSubX && nSubY) ? 1u : nSubX ? 2u : 3u;
	out.Value( 2, "av1C: version " + Num( nVersion ) + ", seq_profile " + Named( nProfile, Av1ProfileName( nProfile ) ) + ", seq_level_idx_0 " + Num( nLevel ) + " (level "
		+ Av1LevelName( nLevel ) + "), tier " + (nTier ? "High" : "Main") + ", " + ChromaText( nChroma ) + " " + Num( nBitDepth ) + " bit"
		+ (nChroma == 1 ? ", chroma_sample_position " + Named( nPos, ChromaPosName( nPos ) ) : std::string())
		+ ((p[3] & 0x10) ? ", initial_presentation_delay " + Num( (p[3] & 0x0Fu) + 1 ) : std::string()) );
	if ( nMarker != 1 || nVersion != 1 )
		out.Alert( ESeverity::Warning, "Unexpected av1C marker/version (" + Num( nMarker ) + "/" + Num( nVersion ) + ")!" );
	if ( p[3] & 0xE0 )
		out.Alert( ESeverity::Info, "av1C reserved bits are not 0." );
	if ( pInfo ) {
		pInfo->nBitDepth = nBitDepth;
		pInfo->nChroma = nChroma;
		pInfo->sProfile = std::string( Av1ProfileName( nProfile ) ? Av1ProfileName( nProfile ) : "?" ) + "@" + Av1LevelName( nLevel ) + (nTier ? " High tier" : "");
	}
	if ( data.size() == 4 ) {
		out.Value( 3, "configOBUs: none" );
		return true;
	}
	out.Begin( 2, "configOBUs: " + Num( data.size() - 4 ) + " bytes" );
	Av1Seq seq;
	bool bSeq = false;
	std::string sError;
	ForEachObu( p + 4, data.size() - 4, [&]( const Av1Obu& o ) {
		if ( o.nType == OBU_SEQUENCE_HEADER && !bSeq ) {
			bSeq = ParseSequenceHeader( o.p, o.n, seq, &out );
			if ( bSeq && pInfo )
				SeqToInfo( seq, *pInfo );
		} else if ( o.nType == OBU_METADATA )
			out.Value( 2, "Metadata OBU: " + ParseMetadata( o.p, o.n ).sText );
		else if ( o.nType != OBU_SEQUENCE_HEADER )
			out.Alert( ESeverity::Warning, "configOBUs contain a " + std::string( Av1ObuTypeName( o.nType ) ? Av1ObuTypeName( o.nType ) : "reserved" ) + " OBU (only sequence header and metadata OBUs are allowed)!" );
		if ( !o.bHasSize )
			out.Alert( ESeverity::Warning, "OBU in configOBUs without obu_size!" );
		return true;
	}, sError );
	if ( !sError.empty() )
		out.Alert( ESeverity::Warning, sError + "!" );
	if ( bSeq ) { // av1C fields must match the sequence header
		std::string s;
		if ( seq.nProfile != nProfile )
			Append( s, "seq_profile " + Num( seq.nProfile ) );
		if ( seq.aLevel[0] != nLevel )
			Append( s, "seq_level_idx " + Num( seq.aLevel[0] ) );
		if ( seq.aTier[0] != nTier )
			Append( s, "seq_tier " + Num( seq.aTier[0] ) );
		if ( seq.nBitDepth != nBitDepth )
			Append( s, "bit depth " + Num( seq.nBitDepth ) );
		if ( seq.bMono != bMono || (!bMono && (seq.nSubX != nSubX || seq.nSubY != nSubY)) )
			Append( s, "chroma " + std::string( ChromaText( seq.Chroma() ) ) );
		if ( !bMono && nSubX && nSubY && seq.nChromaPos != nPos )
			Append( s, "chroma_sample_position " + Num( seq.nChromaPos ) );
		if ( !s.empty() )
			out.Alert( ESeverity::Warning, "av1C differs from the sequence header in configOBUs: " + s + "!" );
		else
			out.Value( 3, "av1C matches the sequence header" );
	}
	out.End();
	return true;
}

int DetectAv1Stream( std::span<const BYTE> data )
{
	const BYTE* p = data.data();
	const size_t n = data.size();
	if ( n < 4 )
		return 0;
	// low overhead format: temporal delimiter OBU with size 0 (0x12 0x00), then a sequence header with size field
	if ( p[0] == 0x12 && p[1] == 0x00 && (p[2] & 0x80) == 0 && ((p[2] >> 3) & 0x0F) == OBU_SEQUENCE_HEADER && (p[2] & 0x02) ) {
		Av1Seq s;
		size_t pos = 3 + ((p[2] & 0x04) ? 1u : 0u);
		QWORD nSize = 0;
		if ( ReadLeb128( p, n, pos, nSize ) && nSize <= n - pos && ParseSequenceHeader( p + pos, (size_t)nSize, s, nullptr ) && s.nProfile <= 2 && s.nMaxW && s.nMaxH )
			return 1;
	}
	// Annex B: temporal_unit_size, frame_unit_size, obu_length, temporal delimiter OBU (0x10, size field optional)
	size_t pos = 0;
	QWORD nTu = 0, nFu = 0, nObu = 0;
	if ( !ReadLeb128( p, n, pos, nTu ) || nTu == 0 || !ReadLeb128( p, n, pos, nFu ) || nFu == 0 || nFu > nTu || !ReadLeb128( p, n, pos, nObu ) || nObu == 0 || nObu > nFu || pos >= n )
		return 0;
	if ( (p[pos] & 0x80) || ((p[pos] >> 3) & 0x0F) != OBU_TEMPORAL_DELIMITER )
		return 0;
	pos += (size_t)nObu;
	QWORD nObu2 = 0;
	if ( !ReadLeb128( p, n, pos, nObu2 ) || pos >= n || (p[pos] & 0x80) || ((p[pos] >> 3) & 0x0F) != OBU_SEQUENCE_HEADER )
		return 0;
	size_t q = pos + 1 + ((p[pos] & 0x04) ? 1u : 0u);
	QWORD nPayload = nObu2 - (q - pos);
	if ( p[pos] & 0x02 ) {
		const size_t q0 = q;
		if ( !ReadLeb128( p, n, q, nPayload ) )
			return 0;
		(void)q0;
	}
	Av1Seq s;
	if ( q < n && ParseSequenceHeader( p + q, (size_t)std::min<QWORD>( nPayload, n - q ), s, nullptr ) && s.nProfile <= 2 && s.nMaxW && s.nMaxH )
		return 2;
	return 0;
}

// -------------------------------------------------------------------------------------------------------------------------
// temporal unit analysis

class CAv1Stream final : public CVideoStream
{
public:
	explicit CAv1Stream( int nFormat ) : CVideoStream( EVideo::Av1 ), m_bAnnexB( nFormat == 2 ), m_bRawFile( nFormat != 0 ) {}

	bool Config( std::span<const BYTE> rec, CCodecOutput* pOut ) override
	{
		CCodecOutput tmp;
		CCodecOutput& out = pOut ? *pOut : tmp;
		const bool b = DecodeAv1C( rec, out, &m_info );
		if ( rec.size() > 4 ) { // sequence header of the configOBUs as the active one
			std::string sError;
			ForEachObu( rec.data() + 4, rec.size() - 4, [&]( const Av1Obu& o ) {
				if ( o.nType == OBU_SEQUENCE_HEADER && !m_seq.bValid ) {
					ParseSequenceHeader( o.p, o.n, m_seq, nullptr );
					m_bConfigSeq = m_seq.bValid;
				}
				return true;
			}, sError );
		}
		return b;
	}

	VideoFrame Frame( std::span<const BYTE> data, int nContainerKey, CCodecOutput* pTrace, QWORD nFullSize, std::span<const BYTE> ) override
	{
		VideoFrame f;
		f.bIncomplete = nFullSize > data.size();
		const BYTE* p = data.data();
		size_t n = data.size();
		std::vector<BYTE> v;
		if ( m_bStartCodes && n >= 3 && p[0] == 0 && p[1] == 0 && (p[2] == 1 || (n >= 4 && p[2] == 0 && p[3] == 1)) ) { // MPEG-2 TS: start code, emulation prevention
			const size_t o = p[2] == 1 ? 3 : 4;
			NalToRbsp( p + o, n - o, v );
			p = v.data();
			n = v.size();
		}
		bool bSeqInSample = false, bTd = false;
		std::string sObus, sError;
		unsigned nObus = 0;
		bool bFirstFrame = true;
		auto Obu = [&]( const Av1Obu& o ) {
			++nObus;
			++m_aObu[o.nType];
			if ( o.bForbidden )
				++m_nForbidden;
			if ( !o.bHasSize && !m_bAnnexB )
				++m_nNoSize;
			if ( o.bExt ) {
				m_nMaxTid = std::max( m_nMaxTid, o.nTid );
				m_nMaxSid = std::max( m_nMaxSid, o.nSid );
			}
			if ( pTrace && nObus <= 12 ) {
				const char* s = Av1ObuTypeName( o.nType );
				Append( sObus, s ? std::string( s ) : "type " + Num( o.nType ), " " );
			}
			switch ( o.nType ) {
			case OBU_TEMPORAL_DELIMITER:
				bTd = true;
				break;
			case OBU_SEQUENCE_HEADER: {
				bSeqInSample = true;
				const std::vector<BYTE> vNew( o.p, o.p + o.n );
				if ( !m_seq.bValid || m_bConfigSeq ) {
					Av1Seq s;
					CCodecOutput tmp;
					ParseSequenceHeader( o.p, o.n, s, &tmp );
					if ( m_bConfigSeq && s.bValid && !SameSeq( s, m_seq ) )
						++m_nSeqDiffConfig;
					if ( !m_seq.bValid || m_bConfigSeq ) {
						if ( m_out.Empty() )
							m_out = tmp;
						if ( s.bValid ) {
							m_seq = s;
							SeqToInfo( m_seq, m_info );
						}
					}
					m_bConfigSeq = false;
				} else if ( !SameSeq( vNew, m_seq ) ) {
					Av1Seq s;
					if ( ParseSequenceHeader( o.p, o.n, s, nullptr ) ) {
						++m_nSeqChanges;
						m_seq = s;
						SeqToInfo( m_seq, m_info );
					}
				}
				++m_nSeqHeaders;
				break; }
			case OBU_FRAME_HEADER: case OBU_FRAME: case OBU_REDUNDANT_FRAME_HEADER: {
				if ( o.nType == OBU_REDUNDANT_FRAME_HEADER )
					break;
				if ( !m_seq.bValid ) {
					++m_nFrameNoSeq;
					break;
				}
				const Av1FrameHdr h = ParseFrameHeader( o.p, o.n, m_seq, m_ref, o.nTid, o.nSid );
				if ( !h.bOk )
					++m_nBadFrameHeader;
				++f.nPictures;
				if ( h.bShowExisting ) {
					++m_nShowExisting;
					if ( h.nType == KEY_FRAME )
						++m_nShowExistingKey;
				} else {
					++m_aFrameType[h.nType & 3];
					if ( !h.bShow ) {
						++f.nHidden;
						if ( h.nType == KEY_FRAME )
							++m_nHiddenKey;
					}
					if ( h.bSize ) {
						if ( h.nUpW != m_nLastW || h.nH != m_nLastH ) {
							if ( m_nLastW )
								++m_nSizeChanges;
							m_nLastW = h.nUpW;
							m_nLastH = h.nH;
						}
						if ( h.nRenderW && (h.nRenderW != h.nUpW || h.nRenderH != h.nH) )
							++m_nRenderDiff;
						if ( h.bSuperres )
							++m_nSuperres;
						if ( h.bIntrabc )
							++m_nIntrabc;
					}
					if ( h.bTiles )
						++m_mTiles[(h.nTileCols << 8) | h.nTileRows];
				}
				const bool bShown = h.bShowExisting || h.bShow;
				if ( bFirstFrame || bShown ) {
					f.eType = h.bShowExisting ? EFrameType::ShowExisting : FrameTypeOf( h.nType );
					bFirstFrame = false;
				}
				if ( !h.bShowExisting && h.nType == KEY_FRAME && h.bShow ) {
					f.bKey = true;
					f.eType = EFrameType::Key;
					if ( h.bSize ) {
						f.nWidth = h.nUpW;
						f.nHeight = h.nH;
					}
				}
				f.bPicture = true;
				break; }
			case OBU_METADATA: {
				const Av1MetaFacts m = ParseMetadata( o.p, o.n );
				m_nCll += m.bCll;
				m_nMdcv += m.bMdcv;
				m_nT35 += m.bT35;
				m_nHdr10Plus += m.bHdr10Plus;
				m_nTimecode += m.bTimecode;
				m_nScal += m.bScal;
				if ( m_vMeta.size() < 8 && std::find( m_vMeta.begin(), m_vMeta.end(), m.sText ) == m_vMeta.end() )
					m_vMeta.push_back( m.sText );
				break; }
			case OBU_TILE_GROUP: case OBU_TILE_LIST: case OBU_PADDING:
				break;
			default:
				++m_nReserved;
				break;
			}
			return true;
		};
		if ( m_bAnnexB ) { // temporal_unit( sz ): frame_unit_size, obu_length, obu
			size_t pos = 0;
			QWORD nTu = 0;
			if ( !ReadLeb128( p, n, pos, nTu ) )
				sError = "temporal_unit_size truncated";
			const size_t nEndTu = (size_t)std::min<QWORD>( n, pos + nTu );
			while ( sError.empty() && pos < nEndTu ) {
				QWORD nFu = 0;
				if ( !ReadLeb128( p, nEndTu, pos, nFu ) ) {
					sError = "frame_unit_size truncated";
					break;
				}
				const size_t nEndFu = (size_t)std::min<QWORD>( nEndTu, pos + nFu );
				while ( pos < nEndFu ) {
					QWORD nLen = 0;
					if ( !ReadLeb128( p, nEndFu, pos, nLen ) || nLen == 0 || nLen > nEndFu - pos ) {
						sError = "obu_length invalid";
						break;
					}
					ForEachObu( p + pos, (size_t)nLen, [&]( const Av1Obu& o ) { Obu( o ); return false; }, sError );
					pos += (size_t)nLen;
				}
			}
		} else
			ForEachObu( p, n, Obu, sError );
		if ( !sError.empty() && !f.bIncomplete ) {
			if ( m_nStructErrors++ == 0 )
				m_sFirstError = sError;
		}
		if ( bTd )
			++m_nTdSamples;
		if ( nContainerKey > 0 && !bSeqInSample )
			++m_nKeyNoSeq;
		if ( f.bKey && !bSeqInSample && !m_bStartCodes && !m_bRawFile )
			++m_nKeyFrameNoSeq;
		Count( f, nContainerKey, nFullSize ? nFullSize : data.size() );
		if ( pTrace )
			pTrace->Value( 3, (f.bPicture ? std::string( FrameTypeName( f.eType ) ) : std::string( "no frame" )) + (f.nHidden ? ", " + Num( f.nHidden ) + " hidden" : std::string())
				+ ", OBUs: " + sObus + (nObus > 12 ? " ..." : "") + (sError.empty() ? std::string() : " (" + sError + ")") + TraceText( f, nContainerKey ) );
		return f;
	}

	void Stream( std::span<const BYTE> data ) override
	{
		if ( !m_bStreamKind && !data.empty() ) {
			m_bStreamKind = true;
			m_bStartCodes = data.size() >= 3 && data[0] == 0 && data[1] == 0 && (data[2] == 1 || data[2] == 0);
		}
		if ( m_bStartCodes ) {
			CVideoStream::Stream( data );
			return;
		}
		Frame( data, -1, nullptr, 0, {} );
	}

	void Summary( CCodecOutput& out ) const override
	{
		if ( !m_out.Empty() && m_nSeqHeaders ) {
			out.Begin( 2, "Sequence header (first in the stream)" );
			for ( size_t i = 0; i < m_out.Lines().size(); ++i ) {
				const CCodecLine& l = m_out.Lines()[i];
				if ( l.eSeverity == ESeverity::None )
					out.Value( l.nLevel, l.sText );
				else
					out.Alert( l.eSeverity, l.sText );
			}
			out.End();
		}
		std::string s;
		for ( unsigned t = 0; t < 16; ++t )
			if ( m_aObu[t] ) {
				const char* sName = Av1ObuTypeName( t );
				Append( s, (sName ? std::string( sName ) : "reserved " + Num( t )) + " " + Num( m_aObu[t] ) );
			}
		if ( !s.empty() )
			out.Value( 2, "OBUs: " + s );
		std::string sTypes;
		static constexpr const char* s_aType[] = { "KEY", "INTER", "INTRA_ONLY", "SWITCH" };
		for ( unsigned i = 0; i < 4; ++i )
			if ( m_aFrameType[i] )
				Append( sTypes, std::string( s_aType[i] ) + " " + Num( m_aFrameType[i] ) );
		if ( m_nShowExisting )
			Append( sTypes, "show_existing_frame " + Num( m_nShowExisting ) + (m_nShowExistingKey ? " (" + Num( m_nShowExistingKey ) + " of key frames)" : std::string()) );
		if ( !sTypes.empty() )
			out.Value( 2, "Frame headers: " + sTypes );
		CommonSummary( out, "key frames (shown)" );
		if ( m_nHiddenKey )
			out.Value( 2, Num( m_nHiddenKey ) + " hidden key frames (forward key frames, shown later by show_existing_frame)" );
		if ( m_nMaxTid || m_nMaxSid )
			out.Value( 2, "Layers: temporal_id up to " + Num( m_nMaxTid ) + ", spatial_id up to " + Num( m_nMaxSid ) );
		if ( !m_mTiles.empty() ) {
			std::string t;
			for ( const auto& [k, c] : m_mTiles )
				Append( t, Num( k >> 8 ) + "x" + Num( k & 0xFF ) + " (" + Num( c ) + ")" );
			out.Value( 2, "Tiles (columns x rows): " + t );
		}
		if ( m_nSizeChanges )
			out.Alert( ESeverity::Info, "Frame size changes " + Num( m_nSizeChanges ) + " times (last " + Num( m_nLastW ) + "x" + Num( m_nLastH ) + ")" );
		if ( m_nRenderDiff )
			out.Value( 2, Num( m_nRenderDiff ) + " frames with a render size different from the frame size" );
		if ( m_nSuperres )
			out.Value( 2, Num( m_nSuperres ) + " frames use superres" );
		if ( m_nIntrabc )
			out.Value( 2, Num( m_nIntrabc ) + " frames allow intra block copy" );
		if ( m_nCll || m_nMdcv || m_nT35 || m_nTimecode || m_nScal ) {
			std::string t;
			if ( m_nCll )
				Append( t, "HDR CLL " + Num( m_nCll ) );
			if ( m_nMdcv )
				Append( t, "HDR MDCV " + Num( m_nMdcv ) );
			if ( m_nT35 )
				Append( t, "ITU-T T.35 " + Num( m_nT35 ) + (m_nHdr10Plus ? " (HDR10+ " + Num( m_nHdr10Plus ) + ")" : std::string()) );
			if ( m_nTimecode )
				Append( t, "timecode " + Num( m_nTimecode ) );
			if ( m_nScal )
				Append( t, "scalability " + Num( m_nScal ) );
			out.Begin( 2, "Metadata OBUs: " + t );
			for ( const std::string& m : m_vMeta )
				out.Value( 2, m );
			out.End();
		}
		if ( m_nSeqChanges )
			out.Alert( ESeverity::Info, "Sequence header content changed " + Num( m_nSeqChanges ) + " times." );
		if ( m_nSeqDiffConfig )
			out.Alert( ESeverity::Warning, "Sequence header in the samples differs from the one in av1C/CodecPrivate!" );
		if ( m_nFrameNoSeq )
			out.Alert( ESeverity::Warning, Num( m_nFrameNoSeq ) + " frame headers before the first sequence header (not decodable)!" );
		if ( m_nForbidden )
			out.Alert( ESeverity::Warning, Num( m_nForbidden ) + " OBUs with obu_forbidden_bit set!" );
		if ( m_nReserved )
			out.Alert( ESeverity::Warning, Num( m_nReserved ) + " OBUs with a reserved type!" );
		if ( m_nBadFrameHeader )
			out.Alert( ESeverity::Warning, Num( m_nBadFrameHeader ) + " frame headers truncated or invalid!" );
		if ( m_nStructErrors )
			out.Alert( ESeverity::Warning, Num( m_nStructErrors ) + " samples with OBU structure errors (first: " + m_sFirstError + ")!" );
		if ( !m_bStartCodes && !m_bRawFile && !m_bAnnexB ) {
			if ( m_nNoSize )
				out.Alert( ESeverity::Info, Num( m_nNoSize ) + " OBUs without obu_size (allowed only for the last OBU of a sample)." );
			if ( m_nTdSamples )
				out.Alert( ESeverity::Info, Num( m_nTdSamples ) + " samples contain a temporal delimiter OBU (should be removed in MP4/Matroska)." );
			if ( m_nKeyFrameNoSeq )
				out.Alert( ESeverity::Info, Num( m_nKeyFrameNoSeq ) + " key frame samples without a sequence header OBU (ISOBMFF: sync samples shall contain one)." );
		}
		if ( m_seq.bValid && m_seq.bStill && m_st.nSamples > 1 )
			out.Alert( ESeverity::Info, "still_picture set, but the stream has " + Num( m_st.nSamples ) + " samples." );
	}

	std::string SummaryLine() const override
	{
		std::string s = m_info.Short();
		if ( m_st.nSamples > m_st.nNoPicture )
			Append( s, FramesText() );
		if ( m_st.nHidden )
			Append( s, Num( m_st.nHidden ) + " hidden" );
		return s;
	}
private:
	static bool SameSeq( const Av1Seq& a, const Av1Seq& b ) { return a.vRaw == b.vRaw; }
	static bool SameSeq( const std::vector<BYTE>& v, const Av1Seq& b ) { return v == b.vRaw; }

	bool m_bAnnexB, m_bRawFile, m_bStartCodes = false, m_bStreamKind = false, m_bConfigSeq = false;
	Av1Seq m_seq;
	Av1RefState m_ref;
	CCodecOutput m_out;
	QWORD m_aObu[16] = {}, m_aFrameType[4] = {};
	QWORD m_nShowExisting = 0, m_nShowExistingKey = 0, m_nHiddenKey = 0, m_nSeqHeaders = 0, m_nSeqChanges = 0, m_nSeqDiffConfig = 0, m_nFrameNoSeq = 0;
	QWORD m_nForbidden = 0, m_nReserved = 0, m_nNoSize = 0, m_nBadFrameHeader = 0, m_nStructErrors = 0, m_nTdSamples = 0, m_nKeyNoSeq = 0, m_nKeyFrameNoSeq = 0;
	QWORD m_nCll = 0, m_nMdcv = 0, m_nT35 = 0, m_nHdr10Plus = 0, m_nTimecode = 0, m_nScal = 0;
	QWORD m_nSizeChanges = 0, m_nRenderDiff = 0, m_nSuperres = 0, m_nIntrabc = 0;
	unsigned m_nMaxTid = 0, m_nMaxSid = 0, m_nLastW = 0, m_nLastH = 0;
	std::map<unsigned, QWORD> m_mTiles;
	std::vector<std::string> m_vMeta;
	std::string m_sFirstError;
	bool IsAuStart( const BYTE*, size_t, bool ) const override { return true; }   // MPEG-2 TS: every start code begins a temporal unit
	bool IsPictureStart( const BYTE*, size_t ) const override { return true; }
};

std::unique_ptr<CVideoStream> CreateAv1Stream( int nFormat )
{
	return std::make_unique<CAv1Stream>( nFormat );
}

} // namespace codec
