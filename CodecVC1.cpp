#include "Helper.h"
#include "CodecVC1.h"
#include <algorithm>
#include <cstring>
#include <iomanip>

// Shared VC-1 analysis, see CodecVC1.h
// References: SMPTE 421M-2006 (sequence/entry point/picture layer, Annex E start codes, Annex J STRUCT_C, Annex L
// RCV), SMPTE RP 2025-2007 (VC-1 in MP4, 'dvc1'), FFmpeg vc1.c (parse order of the frame headers), Blu-ray BD-ROM
// Part 3 (VC-1 constraints)

namespace codec {

static std::string Num( QWORD n ) { return ToString( n ); }
static std::string Flag( bool b ) { return b ? "1" : "0"; }
static std::string Named( QWORD n, const char* s ) { return Num( n ) + (s ? " (" + std::string( s ) + ")" : std::string()); }
static void Append( std::string& s, const std::string& t, const char* sSep = ", " ) { if ( !t.empty() ) s += (s.empty() ? "" : sSep) + t; }
static std::string Mbit( QWORD nBps )
{
	std::stringstream s;
	s << std::fixed << std::setprecision( nBps % 100000 ? 3 : 1 ) << (double)nBps / 1000000.0 << " Mbit/s";
	return s.str();
}

static constexpr BYTE VC1_END_OF_SEQ = 0x0A, VC1_SLICE = 0x0B, VC1_FIELD = 0x0C, VC1_FRAME = 0x0D, VC1_ENTRY = 0x0E, VC1_SEQ = 0x0F;
static constexpr BYTE VC1_UD_SLICE = 0x1B, VC1_UD_FIELD = 0x1C, VC1_UD_FRAME = 0x1D, VC1_UD_ENTRY = 0x1E, VC1_UD_SEQ = 0x1F;

const char* Vc1ProfileName( unsigned n )
{
	static constexpr const char* s_a[] = { "Simple", "Main", "Complex", "Advanced" };
	return n < std::size( s_a ) ? s_a[n] : nullptr;
}

std::string Vc1ProfileLevel( unsigned nProfile, int nLevel )
{
	const char* s = Vc1ProfileName( nProfile );
	std::string r = s ? s : "reserved";
	if ( nLevel < 0 )
		return r;
	if ( nProfile == 3 )
		return r + (nLevel <= 4 ? "@L" + Num( (QWORD)nLevel ) : std::string( "@reserved level " ) + Num( (QWORD)nLevel ));
	static constexpr const char* s_aL[] = { "Low", "Medium", "High" };
	return r + "@" + (nLevel < 3 && !(nProfile == 0 && nLevel == 2) ? std::string( s_aL[nLevel] ) : "reserved level " + Num( (QWORD)nLevel ));
}

static const char* Vc1AspectName( unsigned n )
{
	static constexpr const char* s_a[] = { "unspecified", "1:1", "12:11", "10:11", "16:11", "40:33", "24:11", "20:11", "32:11",
		"80:33", "18:11", "15:11", "64:33", "160:99", "reserved", "explicit" };
	return n < std::size( s_a ) ? s_a[n] : nullptr;
}

static bool Vc1Sar( unsigned n, unsigned& w, unsigned& h )
{
	static constexpr BYTE s_a[14][2] = { { 0, 0 }, { 1, 1 }, { 12, 11 }, { 10, 11 }, { 16, 11 }, { 40, 33 }, { 24, 11 }, { 20, 11 }, { 32, 11 }, { 80, 33 }, { 18, 11 },
		{ 15, 11 }, { 64, 33 }, { 160, 99 } };
	if ( n < 1 || n > 13 )
		return false;
	w = s_a[n][0];
	h = s_a[n][1];
	return true;
}

// -------------------------------------------------------------------------------------------------------------------------
// sequence layer

struct Vc1Seq {
	bool bValid = false, bAdvanced = false;
	unsigned nProfile = 0, nLevel = 0, nChroma = 1, nFrmRtq = 0, nBitRtq = 0;
	// Simple/Main (STRUCT_C)
	bool bLoopFilter = false, bMultiRes = false, bFastUvmc = false, bExtendedMv = false, bVsTransform = false, bOverlap = false, bSyncMarker = false;
	bool bRangeRed = false, bFinterp = false, bY411 = false, bSprite = false, bX8 = false, bFastTx = false, bTransTab = false, bRtm = false;
	unsigned nDquant = 0, nMaxBFrames = 0, nQuantizer = 0;
	// Advanced
	bool bPostProc = false, bPulldown = false, bInterlace = false, bTfCntr = false, bPsf = false, bDisplay = false, bAspect = false, bFrameRate = false, bColour = false, bHrd = false;
	unsigned nMaxW = 0, nMaxH = 0, nDispW = 0, nDispH = 0, nAspect = 0, nArW = 0, nArH = 0, nPrimaries = 2, nTransfer = 2, nMatrix = 2;
	QWORD nFpsNum = 0, nFpsDen = 0;
	unsigned nBuckets = 0, nRateExp = 0, nBufExp = 0;
	DWORD aRate[32] = {}, aBuf[32] = {};
	bool bTruncated = false;

	QWORD HrdRate( unsigned i ) const { return i < nBuckets ? ((QWORD)aRate[i] + 1) << (6 + nRateExp) : 0; }
	QWORD HrdBuffer( unsigned i ) const { return i < nBuckets ? ((QWORD)aBuf[i] + 1) << (4 + nBufExp) : 0; }
	QWORD MaxHrdRate() const { QWORD r = 0; for ( unsigned i = 0; i < nBuckets; ++i ) r = std::max( r, HrdRate( i ) ); return r; }
};

static bool ParseStructC( const BYTE* p, size_t n, Vc1Seq& s )
{
	CBitReader br( p, std::min<size_t>( n, 4 ) );
	s = Vc1Seq();
	s.nProfile = br.Bits( 2 );
	if ( s.nProfile == 3 ) {
		s.bAdvanced = true;
		return false;
	}
	s.bY411 = br.Bit();
	s.bSprite = br.Bit();
	s.nFrmRtq = br.Bits( 3 );
	s.nBitRtq = br.Bits( 5 );
	s.bLoopFilter = br.Bit();
	s.bX8 = br.Bit();
	s.bMultiRes = br.Bit();
	s.bFastTx = br.Bit();
	s.bFastUvmc = br.Bit();
	s.bExtendedMv = br.Bit();
	s.nDquant = br.Bits( 2 );
	s.bVsTransform = br.Bit();
	s.bTransTab = br.Bit();
	s.bOverlap = br.Bit();
	s.bSyncMarker = br.Bit();
	s.bRangeRed = br.Bit();
	s.nMaxBFrames = br.Bits( 3 );
	s.nQuantizer = br.Bits( 2 );
	s.bFinterp = br.Bit();
	s.bRtm = br.Bit();
	s.bValid = !br.Overrun();
	return s.bValid;
}

static void StructCLines( const Vc1Seq& s, const BYTE* p, size_t n, CCodecOutput& out )
{
	static constexpr const char* s_aQ[] = { "implicit", "explicit", "non-uniform", "uniform" };
	std::string sHex;
	for ( size_t i = 0; i < std::min<size_t>( n, 4 ); ++i )
		sHex += ToHexString( p[i] );
	out.Value( 2, "STRUCT_C (SMPTE 421M Annex J) " + sHex + ": profile " + Named( s.nProfile, Vc1ProfileName( s.nProfile ) ) + ", max B-frames " + Num( s.nMaxBFrames )
		+ ", quantizer " + Named( s.nQuantizer, s_aQ[s.nQuantizer & 3] ) + ", FRMRTQ_POSTPROC " + Num( s.nFrmRtq ) + ", BITRTQ_POSTPROC " + Num( s.nBitRtq ) );
	out.Value( 3, "LOOPFILTER " + Flag( s.bLoopFilter ) + ", MULTIRES " + Flag( s.bMultiRes ) + ", FASTUVMC " + Flag( s.bFastUvmc ) + ", EXTENDED_MV " + Flag( s.bExtendedMv )
		+ ", DQUANT " + Num( s.nDquant ) + ", VSTRANSFORM " + Flag( s.bVsTransform ) + ", OVERLAP " + Flag( s.bOverlap ) + ", SYNCMARKER " + Flag( s.bSyncMarker )
		+ ", RANGERED " + Flag( s.bRangeRed ) + ", FINTERPFLAG " + Flag( s.bFinterp ) );
	out.Value( 4, "Reserved bits: RES_Y411 " + Flag( s.bY411 ) + ", RES_SPRITE " + Flag( s.bSprite ) + ", RES_X8 " + Flag( s.bX8 ) + ", RES_FASTTX " + Flag( s.bFastTx )
		+ ", RES_TRANSTAB " + Flag( s.bTransTab ) + ", RES_RTM_FLAG " + Flag( s.bRtm ) );
	if ( s.nProfile == 2 )
		out.Alert( ESeverity::Warning, "STRUCT_C: Complex profile (reserved, not decodable by standard VC-1 decoders)!" );
	if ( s.nProfile == 0 && (s.bLoopFilter || s.bExtendedMv || s.nDquant || s.bOverlap || s.bRangeRed || s.nMaxBFrames) )
		out.Alert( ESeverity::Warning, "STRUCT_C: Simple profile with Main profile tools (LOOPFILTER/EXTENDED_MV/DQUANT/OVERLAP/RANGERED/B-frames) set!" );
	if ( s.bSprite || s.bY411 )
		out.Alert( ESeverity::Info, "STRUCT_C: RES_SPRITE/RES_Y411 set (WMV9 image/sprite variant, WMVP/WVP2?)." );
	if ( !s.bRtm )
		out.Alert( ESeverity::Info, "STRUCT_C: RES_RTM_FLAG 0 (pre-release WMV9 encoder, often not decodable)." );
}

static bool ParseSeqAdv( const BYTE* p, size_t n, Vc1Seq& s ) // p behind 00 00 01 0F, RBSP
{
	CBitReader br( p, n );
	s = Vc1Seq();
	s.bAdvanced = true;
	s.nProfile = br.Bits( 2 );
	s.nLevel = br.Bits( 3 );
	s.nChroma = br.Bits( 2 );
	s.nFrmRtq = br.Bits( 3 );
	s.nBitRtq = br.Bits( 5 );
	s.bPostProc = br.Bit();
	s.nMaxW = (br.Bits( 12 ) + 1) * 2;
	s.nMaxH = (br.Bits( 12 ) + 1) * 2;
	s.bPulldown = br.Bit();
	s.bInterlace = br.Bit();
	s.bTfCntr = br.Bit();
	s.bFinterp = br.Bit();
	br.Bits( 1 ); // reserved
	s.bPsf = br.Bit();
	s.bDisplay = br.Bit();
	if ( s.bDisplay ) {
		s.nDispW = br.Bits( 14 ) + 1;
		s.nDispH = br.Bits( 14 ) + 1;
		s.bAspect = br.Bit();
		if ( s.bAspect ) {
			s.nAspect = br.Bits( 4 );
			if ( s.nAspect == 15 ) {
				s.nArW = br.Bits( 8 );
				s.nArH = br.Bits( 8 );
			}
		}
		s.bFrameRate = br.Bit();
		if ( s.bFrameRate ) {
			if ( !br.Bit() ) {
				const unsigned nNr = br.Bits( 8 ), nDr = br.Bits( 4 );
				static constexpr unsigned s_aNr[] = { 0, 24, 25, 30, 50, 60, 48, 72 };
				if ( nNr >= 1 && nNr <= 7 && (nDr == 1 || nDr == 2) ) {
					s.nFpsNum = (QWORD)s_aNr[nNr] * 1000;
					s.nFpsDen = nDr == 1 ? 1000 : 1001;
				}
			} else {
				s.nFpsNum = (QWORD)br.Bits( 16 ) + 1;
				s.nFpsDen = 32;
			}
		}
		s.bColour = br.Bit();
		if ( s.bColour ) {
			s.nPrimaries = br.Bits( 8 );
			s.nTransfer = br.Bits( 8 );
			s.nMatrix = br.Bits( 8 );
		}
	}
	s.bHrd = br.Bit();
	if ( s.bHrd ) {
		s.nBuckets = br.Bits( 5 );
		s.nRateExp = br.Bits( 4 );
		s.nBufExp = br.Bits( 4 );
		for ( unsigned i = 0; i < s.nBuckets; ++i ) {
			s.aRate[i] = br.Bits( 16 );
			s.aBuf[i] = br.Bits( 16 );
		}
	}
	s.bTruncated = br.Overrun();
	s.bValid = !s.bTruncated;
	return s.bValid;
}

static void SeqAdvLines( const Vc1Seq& s, CCodecOutput& out )
{
	out.Value( 2, "Sequence header: profile " + Named( s.nProfile, Vc1ProfileName( s.nProfile ) ) + ", level " + Num( s.nLevel ) + " (" + Vc1ProfileLevel( 3, (int)s.nLevel ) + ")"
		+ ", max coded size " + Num( s.nMaxW ) + "x" + Num( s.nMaxH ) + ", COLORDIFF_FORMAT " + Num( s.nChroma ) + (s.nChroma == 1 ? " (4:2:0)" : " (reserved)")
		+ (s.bInterlace ? ", interlace" : ", progressive") );
	out.Value( 3, "PULLDOWN " + Flag( s.bPulldown ) + ", INTERLACE " + Flag( s.bInterlace ) + ", TFCNTRFLAG " + Flag( s.bTfCntr ) + ", FINTERPFLAG " + Flag( s.bFinterp )
		+ ", PSF " + Flag( s.bPsf ) + ", POSTPROCFLAG " + Flag( s.bPostProc ) + ", FRMRTQ_POSTPROC " + Num( s.nFrmRtq ) + ", BITRTQ_POSTPROC " + Num( s.nBitRtq ) );
	if ( s.bDisplay ) {
		std::string d = "Display extension: display size " + Num( s.nDispW ) + "x" + Num( s.nDispH );
		if ( s.bAspect )
			d += ", ASPECT_RATIO " + Named( s.nAspect, Vc1AspectName( s.nAspect ) ) + (s.nAspect == 15 ? " " + Num( s.nArW ) + ":" + Num( s.nArH ) : std::string());
		if ( s.bFrameRate )
			d += ", frame rate " + (s.nFpsDen ? FormatFrameRate( s.nFpsNum, s.nFpsDen ) + " fps" : std::string( "reserved" ));
		if ( s.bColour )
			d += ", " + ColourDescription( s.nPrimaries, s.nTransfer, s.nMatrix );
		out.Value( 2, d );
	}
	if ( s.bHrd ) {
		std::string h = "HRD: " + Num( s.nBuckets ) + " leaky buckets";
		for ( unsigned i = 0; i < s.nBuckets && i < 4; ++i )
			h += (i ? ", " : ": ") + Mbit( s.HrdRate( i ) ) + " / " + Num( s.HrdBuffer( i ) ) + " bits";
		if ( s.nBuckets > 4 )
			h += ", ...";
		out.Value( 2, h );
	}
	if ( s.bTruncated )
		out.Alert( ESeverity::Warning, "VC-1 sequence header truncated!" );
	if ( s.nProfile != 3 )
		out.Alert( ESeverity::Warning, "Sequence header start code with profile " + Num( s.nProfile ) + " (only the Advanced profile uses it)!" );
	if ( s.nLevel > 4 )
		out.Alert( ESeverity::Warning, "Reserved level " + Num( s.nLevel ) + "!" );
	if ( s.nChroma != 1 )
		out.Alert( ESeverity::Warning, "Reserved COLORDIFF_FORMAT " + Num( s.nChroma ) + "!" );
	if ( s.bDisplay && s.bAspect && s.nAspect == 14 )
		out.Alert( ESeverity::Warning, "Reserved ASPECT_RATIO 14!" );
	if ( s.bDisplay && s.bFrameRate && !s.nFpsDen )
		out.Alert( ESeverity::Warning, "Reserved FRAMERATENR/FRAMERATEDR!" );
	if ( s.bPsf && !s.bInterlace )
		out.Alert( ESeverity::Info, "PSF set without INTERLACE." );
}

struct Vc1Entry {
	bool bValid = false, bBrokenLink = false, bClosed = false, bPanScan = false, bRefDist = false, bLoopFilter = false, bFastUvmc = false, bExtendedMv = false;
	bool bVsTransform = false, bOverlap = false, bCodedSize = false, bExtendedDmv = false, bRangeY = false, bRangeUv = false;
	unsigned nDquant = 0, nQuantizer = 0, nW = 0, nH = 0, nRangeY = 0, nRangeUv = 0;
};

static Vc1Entry ParseEntry( const BYTE* p, size_t n, const Vc1Seq& s )
{
	CBitReader br( p, n );
	Vc1Entry e;
	e.bBrokenLink = br.Bit();
	e.bClosed = br.Bit();
	e.bPanScan = br.Bit();
	e.bRefDist = br.Bit();
	e.bLoopFilter = br.Bit();
	e.bFastUvmc = br.Bit();
	e.bExtendedMv = br.Bit();
	e.nDquant = br.Bits( 2 );
	e.bVsTransform = br.Bit();
	e.bOverlap = br.Bit();
	e.nQuantizer = br.Bits( 2 );
	if ( s.bHrd )
		br.Skip( 8 * (QWORD)s.nBuckets ); // HRD_FULL
	e.bCodedSize = br.Bit();
	if ( e.bCodedSize ) {
		e.nW = (br.Bits( 12 ) + 1) * 2;
		e.nH = (br.Bits( 12 ) + 1) * 2;
	}
	if ( e.bExtendedMv )
		e.bExtendedDmv = br.Bit();
	e.bRangeY = br.Bit();
	if ( e.bRangeY )
		e.nRangeY = br.Bits( 3 );
	e.bRangeUv = br.Bit();
	if ( e.bRangeUv )
		e.nRangeUv = br.Bits( 3 );
	e.bValid = !br.Overrun();
	return e;
}

static void EntryLines( const Vc1Entry& e, CCodecOutput& out, int nLevel )
{
	out.Value( nLevel, "Entry point header: BROKEN_LINK " + Flag( e.bBrokenLink ) + ", CLOSED_ENTRY " + Flag( e.bClosed ) + ", PANSCAN_FLAG " + Flag( e.bPanScan )
		+ ", REFDIST_FLAG " + Flag( e.bRefDist ) + ", LOOPFILTER " + Flag( e.bLoopFilter ) + ", EXTENDED_MV " + Flag( e.bExtendedMv ) + ", DQUANT " + Num( e.nDquant )
		+ ", VSTRANSFORM " + Flag( e.bVsTransform ) + ", OVERLAP " + Flag( e.bOverlap ) + ", QUANTIZER " + Num( e.nQuantizer )
		+ (e.bCodedSize ? ", coded size " + Num( e.nW ) + "x" + Num( e.nH ) : std::string()) + (e.bRangeY ? ", RANGE_MAPY " + Num( e.nRangeY ) : std::string())
		+ (e.bRangeUv ? ", RANGE_MAPUV " + Num( e.nRangeUv ) : std::string()) );
	if ( !e.bValid )
		out.Alert( ESeverity::Warning, "Entry point header truncated!" );
}

static void FillInfo( const Vc1Seq& s, VideoInfo& i )
{
	if ( !s.bValid )
		return;
	i.bHeader = true;
	if ( s.bAdvanced ) {
		i.nWidth = s.nMaxW;
		i.nHeight = s.nMaxH;
		i.sProfile = Vc1ProfileLevel( 3, (int)s.nLevel );
		i.bInterlaced = s.bInterlace;
		if ( s.bDisplay ) {
			i.nDisplayWidth = s.nDispW;
			i.nDisplayHeight = s.nDispH;
			unsigned w = 0, h = 0;
			if ( s.bAspect && Vc1Sar( s.nAspect, w, h ) ) {
				i.nSarW = w;
				i.nSarH = h;
			} else if ( s.bAspect && s.nAspect == 15 && s.nArW && s.nArH ) {
				i.nSarW = s.nArW;
				i.nSarH = s.nArH;
			}
			if ( s.nFpsDen ) {
				i.nFpsNum = s.nFpsNum;
				i.nFpsDen = s.nFpsDen;
			}
			if ( s.bColour ) {
				i.bColour = true;
				i.nPrimaries = s.nPrimaries;
				i.nTransfer = s.nTransfer;
				i.nMatrix = s.nMatrix;
			}
		}
		i.nBitrate = s.MaxHrdRate();
	} else
		i.sProfile = Vc1ProfileName( s.nProfile ) ? Vc1ProfileName( s.nProfile ) : "reserved";
}

// start code units (RBSP) of an Advanced profile byte stream
template<typename F> static void ForEachVc1Unit( const BYTE* p, size_t n, F f, size_t nMaxRbsp = 4096 )
{
	std::vector<BYTE> v;
	size_t i = FindStartCode( p, n, 0 );
	while ( i + 4 <= n ) {
		const size_t j = FindStartCode( p, n, i + 4 );
		const BYTE c = p[i + 3];
		v.clear();
		NalToRbsp( p + i + 4, j - (i + 4), v, nMaxRbsp );
		f( c, v.data(), v.size(), j - (i + 4) );
		i = j;
	}
}

static const char* Vc1StartCodeName( BYTE c )
{
	switch ( c ) {
	case VC1_END_OF_SEQ: return "end of sequence";
	case VC1_SLICE: return "slice";
	case VC1_FIELD: return "field";
	case VC1_FRAME: return "frame";
	case VC1_ENTRY: return "entry point";
	case VC1_SEQ: return "sequence header";
	case VC1_UD_SLICE: return "slice user data";
	case VC1_UD_FIELD: return "field user data";
	case VC1_UD_FRAME: return "frame user data";
	case VC1_UD_ENTRY: return "entry point user data";
	case VC1_UD_SEQ: return "sequence user data";
	}
	return nullptr;
}

bool DecodeVc1Advanced( std::span<const BYTE> data, CCodecOutput& out, VideoInfo* pInfo )
{
	Vc1Seq s;
	bool bSeq = false, bEntry = false;
	ForEachVc1Unit( data.data(), data.size(), [&]( BYTE c, const BYTE* p, size_t n, size_t ) {
		if ( c == VC1_SEQ ) {
			ParseSeqAdv( p, n, s );
			SeqAdvLines( s, out );
			bSeq = true;
			if ( pInfo )
				FillInfo( s, *pInfo );
		} else if ( c == VC1_ENTRY ) {
			EntryLines( ParseEntry( p, n, s ), out, 2 );
			bEntry = true;
		} else if ( c >= VC1_UD_SLICE && c <= VC1_UD_SEQ ) {
			std::string t;
			for ( size_t k = 0; k < n && k < 80 && p[k] >= 0x20 && p[k] < 0x7F; ++k )
				t += (char)p[k];
			out.Value( 3, std::string( Vc1StartCodeName( c ) ) + " (" + Num( n ) + " bytes)" + (t.size() >= 4 ? ": \"" + t + "\"" : std::string()) );
		} else {
			const char* sName = Vc1StartCodeName( c );
			out.Value( 3, "Start code 0x" + ToHexString( c ) + (sName ? " (" + std::string( sName ) + ")" : std::string( " (reserved)" )) );
		}
	} );
	if ( !bSeq )
		out.Alert( ESeverity::Warning, "No VC-1 sequence header (0x0000010F) found!" );
	else if ( !bEntry )
		out.Alert( ESeverity::Info, "No entry point header (0x0000010E) after the sequence header." );
	return bSeq && s.bValid;
}

bool DecodeVc1StructC( std::span<const BYTE> data, CCodecOutput& out, VideoInfo* pInfo )
{
	if ( data.size() < 4 ) {
		out.Alert( ESeverity::Warning, "VC-1 STRUCT_C too short (" + Num( data.size() ) + " bytes, 4 expected)!" );
		return false;
	}
	Vc1Seq s;
	if ( !ParseStructC( data.data(), data.size(), s ) ) {
		if ( s.bAdvanced ) {
			out.Value( 2, "STRUCT_C signals the Advanced profile" );
			return DecodeVc1Advanced( data, out, pInfo );
		}
		return false;
	}
	StructCLines( s, data.data(), data.size(), out );
	if ( pInfo )
		FillInfo( s, *pInfo );
	if ( data.size() > 4 ) {
		std::string sHex;
		for ( size_t i = 4; i < data.size() && i < 36; ++i )
			sHex += ToHexString( data[i] );
		out.Value( 3, "Additional bytes after STRUCT_C (" + Num( data.size() - 4 ) + "): " + sHex + (data.size() > 36 ? "..." : "") );
	}
	return true;
}

bool DecodeDvc1( std::span<const BYTE> data, CCodecOutput& out, VideoInfo* pInfo )
{
	if ( data.size() < 7 ) {
		out.Alert( ESeverity::Warning, "dvc1 too short (" + Num( data.size() ) + " bytes, 7 expected)!" );
		return false;
	}
	CBitReader br( data.data(), 7 );
	const unsigned nProfile = br.Bits( 4 ), nLevel1 = br.Bits( 3 );
	br.Bits( 1 );
	const unsigned nLevel = br.Bits( 3 );
	const bool bCbr = br.Bit();
	br.Bits( 6 );
	const bool bNoInterlace = br.Bit(), bNoMultiSeq = br.Bit(), bNoMultiEntry = br.Bit(), bNoSlice = br.Bit(), bNoB = br.Bit();
	br.Bits( 1 );
	const DWORD nRate = br.Bits( 32 );
	const unsigned nP = nProfile == 12 ? 3u : nProfile == 4 ? 1u : nProfile == 0 ? 0u : 4u;
	out.Value( 2, "VC-1 decoder specific info (SMPTE RP 2025): profile " + Num( nProfile ) + (nP < 4 ? " (" + std::string( Vc1ProfileName( nP ) ) + ")" : std::string( " (reserved)" ))
		+ ", level " + Num( nLevel ) + (nP < 4 ? " (" + Vc1ProfileLevel( nP, (int)nLevel ) + ")" : std::string()) + ", cbr " + Flag( bCbr )
		+ ", frame rate " + (nRate == 0xFFFFFFFF ? std::string( "unknown" ) : Num( nRate )) );
	out.Value( 3, "no_interlace " + Flag( bNoInterlace ) + ", no_multiple_seq " + Flag( bNoMultiSeq ) + ", no_multiple_entry " + Flag( bNoMultiEntry )
		+ ", no_slice_code " + Flag( bNoSlice ) + ", no_bframe " + Flag( bNoB ) + (nLevel1 != nLevel ? ", first level field " + Num( nLevel1 ) : std::string()) );
	if ( nP == 4 )
		out.Alert( ESeverity::Warning, "dvc1: reserved profile " + Num( nProfile ) + "!" );
	const std::span<const BYTE> rest = data.subspan( 7 );
	if ( rest.empty() ) {
		out.Alert( ESeverity::Warning, "dvc1 without sequence header!" );
		return false;
	}
	VideoInfo tmp;
	VideoInfo& i = pInfo ? *pInfo : tmp;
	bool b = false;
	if ( nP == 3 ) {
		b = DecodeVc1Advanced( rest, out, &i );
		if ( b && i.sProfile != Vc1ProfileLevel( 3, (int)nLevel ) )
			out.Alert( ESeverity::Warning, "dvc1 level " + Num( nLevel ) + " differs from the sequence header (" + i.sProfile + ")!" );
		if ( b && bNoInterlace && i.bInterlaced )
			out.Alert( ESeverity::Warning, "dvc1 no_interlace set, but the sequence header signals INTERLACE!" );
	} else {
		b = DecodeVc1StructC( rest, out, &i );
		if ( b )
			i.sProfile = Vc1ProfileLevel( nP, (int)nLevel );
	}
	return b;
}

// -------------------------------------------------------------------------------------------------------------------------
// picture layer

struct Vc1Pic {
	bool bOk = false;
	EFrameType eType = EFrameType::Unknown, eType2 = EFrameType::Unknown; // eType2: second field
	unsigned nFcm = 0;                                                    // 0 progressive, 1 frame interlace, 2 field interlace
	bool bTff = true, bRff = false, bFields = false;
	unsigned nRptFrm = 0;
};

static Vc1Pic ParsePicSimple( const BYTE* p, size_t n, const Vc1Seq& s )
{
	Vc1Pic r;
	if ( n <= 1 ) {
		r.bOk = true;
		r.eType = EFrameType::Skipped;
		return r;
	}
	CBitReader br( p, n );
	if ( s.bFinterp )
		br.Bits( 1 ); // INTERPFRM
	br.Bits( 2 ); // FRMCNT
	if ( s.bRangeRed )
		br.Bits( 1 ); // RANGEREDFRM
	if ( br.Bit() )
		r.eType = EFrameType::P;
	else if ( s.nMaxBFrames == 0 || br.Bit() )
		r.eType = EFrameType::I;
	else {
		unsigned nBf = br.Bits( 3 );
		if ( nBf == 7 )
			nBf = (nBf << 4) | br.Bits( 4 );
		r.eType = nBf == 0x7F ? EFrameType::BI : EFrameType::B;
	}
	r.bOk = !br.Overrun();
	return r;
}

static EFrameType Vc1Ptype( CBitReader& br )
{
	if ( !br.Bit() )
		return EFrameType::P;
	if ( !br.Bit() )
		return EFrameType::B;
	if ( !br.Bit() )
		return EFrameType::I;
	if ( !br.Bit() )
		return EFrameType::BI;
	return EFrameType::Skipped;
}

static Vc1Pic ParsePicAdv( const BYTE* p, size_t n, const Vc1Seq& s )
{
	Vc1Pic r;
	CBitReader br( p, n );
	if ( s.bInterlace ) {
		if ( br.Bit() )
			r.nFcm = br.Bit() ? 2u : 1u;
	}
	if ( r.nFcm == 2 ) {
		static constexpr EFrameType s_a[8][2] = { { EFrameType::I, EFrameType::I }, { EFrameType::I, EFrameType::P }, { EFrameType::P, EFrameType::I }, { EFrameType::P, EFrameType::P },
			{ EFrameType::B, EFrameType::B }, { EFrameType::B, EFrameType::BI }, { EFrameType::BI, EFrameType::B }, { EFrameType::BI, EFrameType::BI } };
		const unsigned f = br.Bits( 3 );
		r.eType = s_a[f][0];
		r.eType2 = s_a[f][1];
		r.bFields = true;
	} else
		r.eType = Vc1Ptype( br );
	if ( s.bTfCntr )
		br.Bits( 8 );
	if ( s.bPulldown ) {
		if ( !s.bInterlace || s.bPsf )
			r.nRptFrm = br.Bits( 2 );
		else {
			r.bTff = br.Bit();
			r.bRff = br.Bit();
		}
	}
	r.bOk = !br.Overrun();
	return r;
}

// -------------------------------------------------------------------------------------------------------------------------
// stream

struct Vc1Limit { unsigned nLevel; DWORD nMbps; DWORD nMbPerFrame; DWORD nMbPerSec; };
static constexpr Vc1Limit s_aAdvLimits[] = { { 0, 2, 396, 11880 }, { 1, 10, 1620, 48600 }, { 2, 20, 3680, 110400 }, { 3, 45, 8192, 245760 }, { 4, 135, 16384, 491520 } };

class CVc1Stream final : public CVideoStream
{
public:
	CVc1Stream( bool bAdvanced, bool bBluRay ) : CVideoStream( bAdvanced ? EVideo::Vc1Adv : EVideo::Vc1 ), m_bAdvanced( bAdvanced ), m_bBluRay( bBluRay ) {}

	bool Config( std::span<const BYTE> rec, CCodecOutput* pOut ) override
	{
		CCodecOutput tmp;
		CCodecOutput& out = pOut ? *pOut : tmp;
		bool bAdv = m_bAdvanced;
		if ( !bAdv && rec.size() >= 1 && (rec[0] >> 6) == 3 )
			bAdv = true;
		if ( !bAdv && FindStartCode( rec.data(), rec.size(), 0 ) + 4 <= rec.size() && rec.size() > 8 ) {
			const size_t i = FindStartCode( rec.data(), rec.size(), 0 );
			if ( rec[i + 3] == VC1_SEQ )
				bAdv = true;
		}
		if ( bAdv ) {
			m_bAdvanced = true;
			m_e = EVideo::Vc1Adv;
			const bool b = DecodeVc1Advanced( rec, out, &m_info );
			Units( rec.data(), rec.size(), true );
			return b;
		}
		const bool b = DecodeVc1StructC( rec, out, &m_info );
		if ( b ) {
			ParseStructC( rec.data(), rec.size(), m_seq );
			m_bConfig = true;
		}
		return b;
	}

	VideoFrame Frame( std::span<const BYTE> data, int nContainerKey, CCodecOutput* pTrace, QWORD nFullSize, std::span<const BYTE> ) override
	{
		VideoFrame f;
		f.bIncomplete = nFullSize > data.size();
		const QWORD nSize = nFullSize ? nFullSize : data.size();
		std::string sTrace;
		if ( !m_bAdvanced ) {
			if ( !m_seq.bValid ) {
				++m_nNoConfig;
			} else {
				const Vc1Pic r = ParsePicSimple( data.data(), data.size(), m_seq );
				if ( r.bOk ) {
					f.bPicture = true;
					f.nPictures = 1;
					f.nCoded = r.eType == EFrameType::Skipped ? 0u : 1u;
					f.eType = r.eType;
					f.bKey = r.eType == EFrameType::I;
					if ( r.eType == EFrameType::Skipped )
						++m_nSkipped;
					if ( pTrace )
						sTrace = std::string( FrameTypeName( r.eType ) ) + " frame";
				} else
					++m_nBadPic;
			}
		} else {
			const bool bStartCode = data.size() >= 4 && data[0] == 0 && data[1] == 0 && data[2] == 1;
			bool bSeqHere = false, bEntryHere = false;
			if ( !bStartCode ) { // ASF/MKV/MP4: the frame start code may be omitted
				if ( data.size() <= 1 ) {
					f.bPicture = true;
					f.nPictures = 1;
					f.eType = EFrameType::Skipped;
					++m_nSkipped;
				} else {
					++m_nNoStartCode;
					std::vector<BYTE> v;
					NalToRbsp( data.data(), data.size(), v, 64 );
					Picture( v.data(), v.size(), f, sTrace );
				}
			} else {
				Units( data.data(), data.size(), false, &f, &sTrace, &bSeqHere, &bEntryHere );
			}
			if ( f.bKey && !bEntryHere && !bSeqHere )
				++m_nKeyNoEntry;
			if ( bEntryHere && !f.bKey && f.bPicture )
				++m_nEntryNonKey;
		}
		if ( f.bKey && m_info.nWidth ) {
			f.nWidth = m_info.nWidth;
			f.nHeight = m_info.nHeight;
		}
		Count( f, nContainerKey, nSize );
		if ( pTrace )
			pTrace->Value( 3, (sTrace.empty() ? std::string( "no picture header" ) : sTrace) + TraceText( f, nContainerKey ) );
		return f;
	}

	void Summary( CCodecOutput& out ) const override
	{
		if ( !m_outSeq.Empty() ) {
			out.Begin( 2, "Sequence header (first in the stream)" );
			for ( const auto& l : m_outSeq.Lines() )
				if ( l.eSeverity == ESeverity::None )
					out.Value( l.nLevel, l.sText );
				else
					out.Alert( l.eSeverity, l.sText );
			out.End();
		}
		CommonSummary( out, "I-frames" );
		if ( m_bAdvanced ) {
			if ( m_nEntry )
				out.Value( 2, "Entry point headers: " + Num( m_nEntry ) + ", closed " + Num( m_nEntryClosed ) + (m_nBrokenLink ? ", broken_link " + Num( m_nBrokenLink ) : std::string()) );
			std::string s;
			if ( m_nFcm[0] )
				Append( s, "progressive " + Num( m_nFcm[0] ) );
			if ( m_nFcm[1] )
				Append( s, "frame interlace " + Num( m_nFcm[1] ) );
			if ( m_nFcm[2] )
				Append( s, "field interlace " + Num( m_nFcm[2] ) + " (second fields: " + m_sField2 + ")" );
			if ( m_seq.bInterlace && !s.empty() )
				out.Value( 2, "Frame coding mode (FCM): " + s );
			if ( m_seq.bPulldown ) {
				std::string p;
				if ( !m_seq.bInterlace || m_seq.bPsf ) {
					p = "RPTFRM: ";
					for ( unsigned i = 0; i < 4; ++i )
						if ( m_nRpt[i] )
							Append( p, Num( i ) + " x" + Num( m_nRpt[i] ) );
				} else
					p = "TFF " + Num( m_nTff ) + ", BFF " + Num( m_nBff ) + ", RFF " + Num( m_nRff );
				out.Value( 2, "Pulldown: " + p );
				const QWORD nF = m_nTff + m_nBff;
				if ( nF >= 10 && m_nRff * 10 > nF * 4 && m_nRff * 10 < nF * 6 )
					out.Value( 2, "3:2 pulldown (repeat_first_field on " + Num( m_nRff ) + " of " + Num( nF ) + " frames)" );
			}
			if ( m_nUserData )
				out.Value( 3, "User data units: " + Num( m_nUserData ) );
			if ( m_nSlices )
				out.Value( 3, "Slice start codes: " + Num( m_nSlices ) );
			if ( m_nNoStartCode && m_nSeq )
				out.Value( 3, Num( m_nNoStartCode ) + " samples without frame start code (start code omitted by the container)" );
			if ( m_nKeyNoEntry && (m_nEntry || m_nSeq) )
				out.Alert( ESeverity::Info, Num( m_nKeyNoEntry ) + " I-frames without an entry point header (no random access)." );
			if ( m_nEntryNonKey )
				out.Alert( ESeverity::Warning, Num( m_nEntryNonKey ) + " entry point headers before a non I-frame!" );
			if ( m_nSeqChanges )
				out.Alert( ESeverity::Info, "Sequence header content changes " + Num( m_nSeqChanges ) + " times." );
			if ( m_nNoSeq )
				out.Alert( ESeverity::Warning, Num( m_nNoSeq ) + " frames before any sequence header: frame headers not decoded!" );
		} else if ( m_nNoConfig )
			out.Alert( ESeverity::Warning, "No STRUCT_C: frame headers of " + Num( m_nNoConfig ) + " samples not decoded!" );
		if ( m_nSkipped )
			out.Value( 2, Num( m_nSkipped ) + " skipped frames" );
		if ( m_nBadPic )
			out.Alert( ESeverity::Warning, Num( m_nBadPic ) + " truncated frame headers!" );
		Checks( out );
	}

	std::string SummaryLine() const override
	{
		std::string s = m_info.Short();
		if ( m_st.nSamples > m_st.nNoPicture )
			Append( s, FramesText() );
		return s;
	}

private:
	void Picture( const BYTE* p, size_t n, VideoFrame& f, std::string& sTrace )
	{
		if ( !m_seq.bValid ) {
			++m_nNoSeq;
			return;
		}
		const Vc1Pic r = ParsePicAdv( p, n, m_seq );
		if ( !r.bOk ) {
			++m_nBadPic;
			return;
		}
		++f.nPictures;
		if ( r.eType != EFrameType::Skipped )
			++f.nCoded;
		if ( !f.bPicture ) {
			f.bPicture = true;
			f.eType = r.eType;
			f.bKey = r.eType == EFrameType::I;
		}
		if ( r.eType == EFrameType::Skipped )
			++m_nSkipped;
		++m_nFcm[r.nFcm % 3];
		if ( r.bFields ) {
			++f.nPictures;
			if ( m_sField2.size() < 60 ) {
				const std::string t = std::string( FrameTypeName( r.eType ) ) + "/" + FrameTypeName( r.eType2 );
				if ( m_sField2.find( t ) == std::string::npos )
					Append( m_sField2, t, " " );
			}
		}
		if ( m_seq.bPulldown ) {
			if ( !m_seq.bInterlace || m_seq.bPsf )
				++m_nRpt[r.nRptFrm & 3];
			else {
				++(r.bTff ? m_nTff : m_nBff);
				if ( r.bRff )
					++m_nRff;
			}
		}
		Append( sTrace, std::string( FrameTypeName( r.eType ) ) + (r.bFields ? "/" + std::string( FrameTypeName( r.eType2 ) ) + " fields" : r.nFcm == 1 ? std::string( " interlaced frame" ) : std::string( " frame" ))
			+ (m_seq.bPulldown && m_seq.bInterlace && !m_seq.bPsf ? (r.bTff ? " TFF" : " BFF") + std::string( r.bRff ? " RFF" : "" ) : std::string()), " " );
	}

	void Units( const BYTE* d, size_t nd, bool bConfig, VideoFrame* pF = nullptr, std::string* pTrace = nullptr, bool* pSeq = nullptr, bool* pEntry = nullptr )
	{
		ForEachVc1Unit( d, nd, [&]( BYTE c, const BYTE* p, size_t n, size_t ) {
			switch ( c ) {
			case VC1_SEQ: {
				Vc1Seq s;
				ParseSeqAdv( p, n, s );
				const std::vector<BYTE> raw( p, p + std::min<size_t>( n, 64 ) );
				if ( !bConfig ) {
					++m_nSeq;
					if ( pSeq )
						*pSeq = true;
				}
				if ( m_seq.bValid && raw != m_vSeqRaw && !bConfig && !m_bConfig )
					++m_nSeqChanges;
				if ( !bConfig && !m_bConfig && !m_bSeqShown ) {
					SeqAdvLines( s, m_outSeq );
					m_bSeqShown = true;
				}
				if ( bConfig )
					m_bSeqShown = true;
				m_bConfig = bConfig;
				m_vSeqRaw = raw;
				m_seq = s;
				FillInfo( s, m_info );
				if ( pTrace )
					Append( *pTrace, "sequence header", " " );
				break; }
			case VC1_ENTRY: {
				const Vc1Entry e = ParseEntry( p, n, m_seq );
				if ( !bConfig ) {
					++m_nEntry;
					if ( e.bClosed )
						++m_nEntryClosed;
					if ( e.bBrokenLink )
						++m_nBrokenLink;
					if ( pEntry )
						*pEntry = true;
					if ( !m_bEntryShown && !SeqFromConfig() ) {
						EntryLines( e, m_outSeq, 3 );
						m_bEntryShown = true;
					}
				}
				if ( e.bCodedSize && e.bValid ) {
					m_info.nWidth = e.nW;
					m_info.nHeight = e.nH;
				}
				if ( pTrace )
					Append( *pTrace, "entry point", " " );
				break; }
			case VC1_FRAME:
				if ( pF && pTrace )
					Picture( p, n, *pF, *pTrace );
				break;
			case VC1_FIELD:
				if ( pF )
					++pF->nPictures;
				break;
			case VC1_SLICE:
				++m_nSlices;
				break;
			case VC1_END_OF_SEQ:
				break;
			default:
				if ( c >= VC1_UD_SLICE && c <= VC1_UD_SEQ )
					++m_nUserData;
				break;
			}
		}, 256 );
	}
	bool SeqFromConfig() const { return m_bSeqShown && m_outSeq.Empty(); }

	void Checks( CCodecOutput& out ) const
	{
		if ( !m_seq.bValid || !m_bAdvanced )
			return;
		const Vc1Seq& s = m_seq;
		const QWORD nRate = s.MaxHrdRate();
		for ( const Vc1Limit& l : s_aAdvLimits ) {
			if ( l.nLevel != s.nLevel )
				continue;
			const QWORD nMb = ((QWORD)(s.nMaxW + 15) / 16) * ((s.nMaxH + 15) / 16);
			if ( nMb > l.nMbPerFrame )
				out.Alert( ESeverity::Warning, "Max coded size " + Num( s.nMaxW ) + "x" + Num( s.nMaxH ) + " (" + Num( nMb ) + " macroblocks) exceeds level " + Num( s.nLevel )
					+ " (" + Num( l.nMbPerFrame ) + ")!" );
			const QWORD nNum = m_info.nFpsDen ? m_info.nFpsNum : 0, nDen = m_info.nFpsDen;
			if ( nDen && nMb * nNum > (QWORD)l.nMbPerSec * nDen * (s.bInterlace ? 2u : 1u) )
				out.Alert( ESeverity::Warning, "Macroblock rate exceeds level " + Num( s.nLevel ) + " (" + Num( l.nMbPerSec ) + " MB/s)!" );
			if ( nRate > (QWORD)l.nMbps * 1000000 )
				out.Alert( ESeverity::Warning, "HRD rate " + Mbit( nRate ) + " exceeds level " + Num( s.nLevel ) + " (" + Num( l.nMbps ) + " Mbit/s)!" );
		}
		if ( m_bBluRay ) {
			std::string sIssues;
			if ( s.nLevel > 3 )
				Append( sIssues, "level " + Num( s.nLevel ) + " > 3" );
			const bool bSize = (s.nMaxW == 1920 && s.nMaxH == 1080) || (s.nMaxW == 1440 && s.nMaxH == 1080) || (s.nMaxW == 1280 && s.nMaxH == 720) || (s.nMaxW == 720 && (s.nMaxH == 480 || s.nMaxH == 576));
			if ( !bSize )
				Append( sIssues, "size " + Num( s.nMaxW ) + "x" + Num( s.nMaxH ) + " not a BD format" );
			if ( nRate > 40000000 )
				Append( sIssues, "HRD rate " + Mbit( nRate ) + " > 40 Mbit/s" );
			if ( !s.bDisplay )
				Append( sIssues, "no display extension" );
			if ( m_nSeq + (m_bConfig ? 1 : 0) == 0 || (m_nEntry == 0 && m_st.nSamples > 1) )
				Append( sIssues, "no sequence/entry point headers in the stream" );
			if ( sIssues.empty() )
				out.Value( 2, "Blu-ray: VC-1 Advanced profile within the BD-ROM constraints (level <= 3, BD frame size, <= 40 Mbit/s)" );
			else
				out.Alert( ESeverity::Info, "Blu-ray VC-1 constraints not met: " + sIssues + "." );
		}
	}

	bool IsAuStart( const BYTE* p, size_t, bool bPictureSeen ) const override
	{
		const BYTE c = p[3];
		return bPictureSeen && (c == VC1_FRAME || c == VC1_SEQ || c == VC1_ENTRY || c == VC1_UD_FRAME || c == VC1_UD_ENTRY || c == VC1_UD_SEQ || c == VC1_END_OF_SEQ);
	}
	bool IsPictureStart( const BYTE* p, size_t ) const override { return p[3] == VC1_FRAME; }

	bool m_bAdvanced, m_bBluRay, m_bConfig = false, m_bSeqShown = false, m_bEntryShown = false;
	Vc1Seq m_seq;
	std::vector<BYTE> m_vSeqRaw;
	CCodecOutput m_outSeq;
	std::string m_sField2;
	QWORD m_nSkipped = 0, m_nBadPic = 0, m_nNoConfig = 0, m_nNoSeq = 0, m_nNoStartCode = 0, m_nSeq = 0, m_nSeqChanges = 0, m_nEntry = 0, m_nEntryClosed = 0, m_nBrokenLink = 0;
	QWORD m_nKeyNoEntry = 0, m_nEntryNonKey = 0, m_nUserData = 0, m_nSlices = 0, m_nFcm[3] = {}, m_nRpt[4] = {}, m_nTff = 0, m_nBff = 0, m_nRff = 0;
};

std::unique_ptr<CVideoStream> CreateVc1Stream( bool bAdvanced, bool bBluRay )
{
	return std::make_unique<CVc1Stream>( bAdvanced, bBluRay );
}

} // namespace codec
