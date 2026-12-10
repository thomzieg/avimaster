#include "Helper.h"
#include "CodecVPx.h"
#include <algorithm>
#include <cstring>
#include <map>

// Shared VP8/VP9 analysis, see CodecVPx.h
// References: RFC 6386 (VP8), VP9 Bitstream & Decoding Process Specification v0.7, VP Codec ISO Media File Format
// Binding v1.0, Matroska codec mapping (V_VP9 CodecPrivate)

namespace codec {

static std::string Num( QWORD n ) { return ToString( n ); }
static std::string Flag( bool b ) { return b ? "1" : "0"; }
static std::string Named( QWORD n, const char* s ) { return Num( n ) + (s ? " (" + std::string( s ) + ")" : std::string()); }
static void Append( std::string& s, const std::string& t, const char* sSep = ", " ) { if ( !t.empty() ) s += (s.empty() ? "" : sSep) + t; }

// -------------------------------------------------------------------------------------------------------------------------
// names

const char* Vp9ColorSpaceName( unsigned n )
{
	static constexpr const char* s_a[] = { "unknown", "BT.601", "BT.709", "SMPTE-170", "SMPTE-240", "BT.2020", "reserved", "sRGB" };
	return n < std::size( s_a ) ? s_a[n] : nullptr;
}

std::string Vp9LevelName( unsigned n )
{
	if ( n == 0 )
		return "unspecified";
	return Num( n / 10 ) + (n % 10 ? "." + Num( n % 10 ) : std::string());
}

static const char* VpcChromaName( unsigned n )
{
	static constexpr const char* s_a[] = { "4:2:0 vertical", "4:2:0 colocated with luma (0,0)", "4:2:2", "4:4:4" };
	return n < std::size( s_a ) ? s_a[n] : nullptr;
}

// VP9 level limits (Annex A): level, MaxLumaPictureSize
struct Vp9Level { unsigned nLevel; DWORD nPicSize; };
static constexpr Vp9Level s_aVp9Levels[] = { { 10, 36864 }, { 11, 73728 }, { 20, 122880 }, { 21, 245760 }, { 30, 552960 }, { 31, 983040 }, { 40, 2228224 }, { 41, 2228224 },
	{ 50, 8912896 }, { 51, 8912896 }, { 52, 8912896 }, { 60, 35651584 }, { 61, 35651584 }, { 62, 35651584 } };

static DWORD Vp9LevelPicSize( unsigned nLevel )
{
	for ( const Vp9Level& l : s_aVp9Levels )
		if ( l.nLevel == nLevel )
			return l.nPicSize;
	return 0;
}

// -------------------------------------------------------------------------------------------------------------------------
// configuration records

bool DecodeVpcC( std::span<const BYTE> data, CCodecOutput& out, VideoInfo* pInfo, bool bFullBox )
{
	const BYTE* p = data.data();
	size_t n = data.size();
	unsigned nVersion = 1;
	size_t o = 0;
	if ( bFullBox ) {
		if ( n < 4 ) {
			out.Alert( ESeverity::Error, "vpcC too short!" );
			return false;
		}
		nVersion = p[0];
		o = 4;
	} else if ( n >= 12 && p[0] == 1 && p[1] == 0 && p[2] == 0 && p[3] == 0 ) { // FullBox header written in front of the record (FFmpeg in FLV)
		o = 4;
		out.Value( 3, "vpcC with FullBox version/flags" );
	}
	if ( n - o < (nVersion == 0 ? 6u : 8u) ) {
		out.Alert( ESeverity::Error, "VPCodecConfigurationRecord too short (" + Num( n - o ) + " bytes)!" );
		return false;
	}
	p += o;
	n -= o;
	const unsigned nProfile = p[0], nLevel = p[1];
	unsigned nBitDepth = p[2] >> 4, nChroma = 0, nPrimaries = 2, nTransfer = 2, nMatrix = 2;
	bool bFull = false;
	size_t nInit = 0, nPos = 0;
	if ( nVersion == 0 ) { // draft: bitDepth 4, colorSpace 4, chromaSubsampling 4, transferFunction 3, videoFullRangeFlag 1, codecIntializationDataSize 16
		const unsigned nColorSpace = p[2] & 0x0F;
		nChroma = p[3] >> 4;
		bFull = (p[3] & 1) != 0;
		nInit = BE16( p + 4 );
		nPos = 6;
		out.Value( 2, "vpcC version 0: profile " + Num( nProfile ) + ", level " + Num( nLevel ) + " (" + Vp9LevelName( nLevel ) + "), bit depth " + Num( nBitDepth )
			+ ", color space " + Named( nColorSpace, Vp9ColorSpaceName( nColorSpace ) ) + ", chroma subsampling " + Named( nChroma, VpcChromaName( nChroma ) )
			+ ", transfer function " + Num( (p[3] >> 1) & 7u ) + ", full range " + Flag( bFull ) );
	} else {
		nChroma = (p[2] >> 1) & 7u;
		bFull = (p[2] & 1) != 0;
		nPrimaries = p[3];
		nTransfer = p[4];
		nMatrix = p[5];
		nInit = BE16( p + 6 );
		nPos = 8;
		out.Value( 2, "vpcC: profile " + Num( nProfile ) + ", level " + Num( nLevel ) + " (" + Vp9LevelName( nLevel ) + "), bit depth " + Num( nBitDepth )
			+ ", chroma subsampling " + Named( nChroma, VpcChromaName( nChroma ) ) + ", full range " + Flag( bFull ) );
		out.Value( 2, "Colour description: " + ColourDescription( nPrimaries, nTransfer, nMatrix ) );
	}
	if ( nInit )
		out.Value( 3, "codecInitializationData: " + Num( nInit ) + " bytes" + (nInit != 0 ? " (shall be 0 for VP8/VP9)" : "") );
	if ( nPos + nInit > n )
		out.Alert( ESeverity::Warning, "codecInitializationDataSize exceeds the box!" );
	if ( nProfile > 3 )
		out.Alert( ESeverity::Warning, "Invalid profile " + Num( nProfile ) + "!" );
	if ( nBitDepth != 8 && nBitDepth != 10 && nBitDepth != 12 )
		out.Alert( ESeverity::Warning, "Invalid bit depth " + Num( nBitDepth ) + "!" );
	if ( nLevel != 0 && Vp9LevelPicSize( nLevel ) == 0 && nLevel > 10 )
		out.Alert( ESeverity::Info, "Level " + Num( nLevel ) + " is not a VP9 level." );
	if ( (nProfile == 0 || nProfile == 2) && nChroma > 1 )
		out.Alert( ESeverity::Warning, "Profile " + Num( nProfile ) + " allows only 4:2:0!" );
	if ( (nProfile == 1 || nProfile == 3) && nChroma <= 1 )
		out.Alert( ESeverity::Warning, "Profile " + Num( nProfile ) + " requires 4:2:2 or 4:4:4!" );
	if ( nProfile < 2 && nBitDepth > 8 )
		out.Alert( ESeverity::Warning, "Profile " + Num( nProfile ) + " allows only 8 bit!" );
	if ( pInfo ) {
		pInfo->nBitDepth = nBitDepth;
		pInfo->nChroma = nChroma <= 1 ? 1u : nChroma;
		pInfo->bFullRange = bFull;
		if ( nVersion != 0 ) {
			pInfo->bColour = true;
			pInfo->nPrimaries = nPrimaries;
			pInfo->nTransfer = nTransfer;
			pInfo->nMatrix = nMatrix;
		}
		pInfo->sProfile = "profile " + Num( nProfile ) + (nLevel ? "@" + Vp9LevelName( nLevel ) : std::string());
	}
	return true;
}

bool DecodeVp9CodecPrivate( std::span<const BYTE> data, CCodecOutput& out, VideoInfo* pInfo )
{
	const BYTE* p = data.data();
	const size_t n = data.size();
	size_t pos = 0;
	std::string s;
	int nProfile = -1, nLevel = -1;
	while ( pos + 2 <= n ) {
		const unsigned nId = p[pos], nLen = p[pos + 1];
		pos += 2;
		if ( pos + nLen > n ) {
			out.Alert( ESeverity::Error, "VP9 CodecPrivate truncated!" );
			break;
		}
		QWORD v = 0;
		for ( unsigned i = 0; i < nLen && i < 8; ++i )
			v = (v << 8) | p[pos + i];
		switch ( nId ) {
		case 1: Append( s, "profile " + Num( v ) ); nProfile = (int)std::min<QWORD>( v, 255 ); break;
		case 2: Append( s, "level " + Num( v ) + " (" + Vp9LevelName( (unsigned)std::min<QWORD>( v, 255 ) ) + ")" ); nLevel = (int)std::min<QWORD>( v, 255 ); break;
		case 3: Append( s, "bit depth " + Num( v ) ); if ( pInfo ) pInfo->nBitDepth = (unsigned)std::min<QWORD>( v, 16 ); break;
		case 4: Append( s, "chroma subsampling " + Named( v, VpcChromaName( (unsigned)std::min<QWORD>( v, 255 ) ) ) ); break;
		default: Append( s, "feature " + Num( nId ) + " (unknown) " + Num( v ) ); break;
		}
		if ( nLen != 1 )
			out.Alert( ESeverity::Warning, "Feature " + Num( nId ) + " with length " + Num( nLen ) + " (1 expected)!" );
		pos += nLen;
	}
	if ( !s.empty() )
		out.Value( 2, "VP9 CodecPrivate: " + s );
	if ( pos < n )
		out.Value( 3, Num( n - pos ) + " trailing bytes" );
	if ( pInfo && nProfile >= 0 )
		pInfo->sProfile = "profile " + Num( (unsigned)nProfile ) + (nLevel > 0 ? "@" + Vp9LevelName( (unsigned)nLevel ) : std::string());
	return !s.empty();
}

// -------------------------------------------------------------------------------------------------------------------------
// VP8

struct Vp8Frame {
	bool bOk = false, bKey = false, bShow = false, bStartCode = true;
	unsigned nVersion = 0, nFirstPart = 0, nW = 0, nH = 0, nScaleH = 0, nScaleV = 0, nColorSpace = 0, nClamping = 0;
};

// boolean decoder (RFC 6386 7.3), enough for the first header bits
class CVp8BoolReader
{
public:
	CVp8BoolReader( const BYTE* p, size_t n ) : m_p( p ), m_n( n )
	{
		m_nValue = (Next() << 8) | Next();
	}
	unsigned Bool( unsigned nProb )
	{
		const unsigned nSplit = 1 + (((m_nRange - 1) * nProb) >> 8);
		const unsigned nBigSplit = nSplit << 8;
		unsigned r;
		if ( m_nValue >= nBigSplit ) {
			r = 1;
			m_nRange -= nSplit;
			m_nValue -= nBigSplit;
		} else {
			r = 0;
			m_nRange = nSplit;
		}
		while ( m_nRange < 128 ) {
			m_nValue <<= 1;
			m_nRange <<= 1;
			if ( ++m_nBitCount == 8 ) {
				m_nBitCount = 0;
				m_nValue |= Next();
			}
		}
		return r;
	}
	bool Overrun() const { return m_bOverrun; }
private:
	unsigned Next() { if ( m_nPos < m_n ) return m_p[m_nPos++]; m_bOverrun = true; return 0; }
	const BYTE* m_p;
	size_t m_n, m_nPos = 0;
	unsigned m_nValue = 0, m_nRange = 255, m_nBitCount = 0;
	bool m_bOverrun = false;
};

static Vp8Frame ParseVp8( const BYTE* p, size_t n )
{
	Vp8Frame f;
	if ( n < 3 )
		return f;
	const DWORD nTag = LE24( p );
	f.bKey = (nTag & 1) == 0;
	f.nVersion = (nTag >> 1) & 7;
	f.bShow = ((nTag >> 4) & 1) != 0;
	f.nFirstPart = nTag >> 5;
	f.bOk = true;
	if ( f.bKey ) {
		if ( n < 10 ) {
			f.bOk = false;
			return f;
		}
		f.bStartCode = p[3] == 0x9D && p[4] == 0x01 && p[5] == 0x2A;
		const WORD w = LE16( p + 6 ), h = LE16( p + 8 );
		f.nW = w & 0x3FFFu;
		f.nScaleH = w >> 14;
		f.nH = h & 0x3FFFu;
		f.nScaleV = h >> 14;
		if ( n > 10 ) {
			CVp8BoolReader br( p + 10, n - 10 );
			f.nColorSpace = br.Bool( 128 );
			f.nClamping = br.Bool( 128 );
		}
	}
	return f;
}

static const char* Vp8ScaleName( unsigned n )
{
	static constexpr const char* s_a[] = { "none", "5/4", "5/3", "2" };
	return s_a[n & 3];
}

std::string DescribeVp8Frame( std::span<const BYTE> data, bool* pKey )
{
	const Vp8Frame f = ParseVp8( data.data(), data.size() );
	if ( pKey )
		*pKey = f.bOk && f.bKey;
	if ( !f.bOk )
		return "VP8: frame too short";
	std::string s = "VP8 " + std::string( f.bKey ? "key frame" : "interframe" ) + ", version " + Num( f.nVersion ) + ", show_frame " + Flag( f.bShow ) + ", first partition " + Num( f.nFirstPart ) + " bytes";
	if ( f.bKey ) {
		if ( !f.bStartCode )
			return s + ", invalid start code";
		s += ", " + Num( f.nW ) + "x" + Num( f.nH );
		if ( f.nScaleH || f.nScaleV )
			s += ", scaling " + std::string( Vp8ScaleName( f.nScaleH ) ) + "/" + Vp8ScaleName( f.nScaleV );
		s += ", color space " + Num( f.nColorSpace ) + (f.nColorSpace ? " (reserved)" : " (YUV)") + ", clamping " + (f.nClamping ? "not required" : "required");
	}
	return s;
}

class CVp8Stream final : public CVideoStream
{
public:
	CVp8Stream() : CVideoStream( EVideo::Vp8 ) {}
	bool Config( std::span<const BYTE> rec, CCodecOutput* pOut ) override
	{
		CCodecOutput tmp;
		return DecodeVpcC( rec, pOut ? *pOut : tmp, &m_info, true );
	}
	VideoFrame Frame( std::span<const BYTE> data, int nContainerKey, CCodecOutput* pTrace, QWORD nFullSize, std::span<const BYTE> ) override
	{
		VideoFrame v;
		v.bIncomplete = nFullSize > data.size();
		const QWORD nSize = nFullSize ? nFullSize : data.size();
		const Vp8Frame f = ParseVp8( data.data(), data.size() );
		if ( f.bOk ) {
			v.bPicture = true;
			v.nPictures = v.nCoded = 1;
			v.bKey = f.bKey;
			v.eType = f.bKey ? EFrameType::Key : EFrameType::Inter;
			if ( !f.bShow ) {
				v.nHidden = 1;
				++m_nHidden;
			}
			++m_aVersion[f.nVersion];
			if ( f.nFirstPart + (f.bKey ? 10u : 3u) > nSize )
				++m_nPartErrors;
			if ( f.bKey ) {
				if ( !f.bStartCode )
					++m_nBadStart;
				else {
					v.nWidth = f.nW;
					v.nHeight = f.nH;
					if ( !m_info.bHeader ) {
						m_info.bHeader = true;
						m_info.nWidth = f.nW;
						m_info.nHeight = f.nH;
						m_sFirstKey = DescribeVp8Frame( data );
						m_info.sProfile = "version " + Num( f.nVersion );
					}
					if ( f.nScaleH || f.nScaleV )
						++m_nScaled;
					if ( f.nColorSpace )
						++m_nReservedCs;
				}
			}
		} else
			++m_nShort;
		Count( v, nContainerKey, nSize );
		if ( pTrace )
			pTrace->Value( 3, DescribeVp8Frame( data ) + TraceText( v, nContainerKey ) );
		return v;
	}
	void Summary( CCodecOutput& out ) const override
	{
		if ( !m_sFirstKey.empty() )
			out.Value( 2, "First key frame: " + m_sFirstKey );
		std::string s;
		for ( unsigned i = 0; i < 8; ++i )
			if ( m_aVersion[i] )
				Append( s, Num( i ) + " (" + (i == 0 ? "bicubic, normal loop filter" : i == 1 ? "bilinear, simple loop filter" : i == 2 ? "bilinear, no loop filter"
					: i == 3 ? "full pixel, no loop filter" : "reserved") + ") x" + Num( m_aVersion[i] ) );
		if ( !s.empty() )
			out.Value( 3, "Versions: " + s );
		CommonSummary( out );
		if ( m_nHidden )
			out.Value( 2, Num( m_nHidden ) + " frames with show_frame 0 (alternate reference frames)" );
		if ( m_nScaled )
			out.Value( 2, Num( m_nScaled ) + " key frames with upscaling" );
		if ( m_nBadStart )
			out.Alert( ESeverity::Warning, Num( m_nBadStart ) + " key frames with an invalid start code!" );
		if ( m_nPartErrors )
			out.Alert( ESeverity::Warning, Num( m_nPartErrors ) + " frames with a first partition size larger than the frame!" );
		if ( m_nShort )
			out.Alert( ESeverity::Warning, Num( m_nShort ) + " frames too short for a frame tag!" );
		if ( m_nReservedCs )
			out.Alert( ESeverity::Warning, Num( m_nReservedCs ) + " key frames with a reserved color space!" );
		for ( unsigned i = 4; i < 8; ++i )
			if ( m_aVersion[i] ) {
				out.Alert( ESeverity::Warning, "Frames with a reserved version number (> 3)!" );
				break;
			}
	}
	std::string SummaryLine() const override
	{
		std::string s = m_info.Short();
		if ( m_st.nSamples > m_st.nNoPicture )
			Append( s, FramesText() );
		return s;
	}
private:
	QWORD m_aVersion[8] = {}, m_nHidden = 0, m_nScaled = 0, m_nBadStart = 0, m_nPartErrors = 0, m_nShort = 0, m_nReservedCs = 0;
	std::string m_sFirstKey;
};

std::unique_ptr<CVideoStream> CreateVp8Stream()
{
	return std::make_unique<CVp8Stream>();
}

// -------------------------------------------------------------------------------------------------------------------------
// VP9

struct Vp9RefSizes { bool bValid[8] = {}; unsigned aW[8] = {}, aH[8] = {}; };

struct Vp9Frame {
	bool bOk = false, bMarker = true, bShowExisting = false, bKey = false, bShow = false, bErrorRes = false, bIntraOnly = false, bSync = true, bColor = false, bSize = false, bReservedZero = false;
	unsigned nProfile = 0, nShowIdx = 0, nBitDepth = 8, nColorSpace = 0, nSubX = 1, nSubY = 1, nRefresh = 0, nW = 0, nH = 0, nRenderW = 0, nRenderH = 0, nResetContext = 0;
	bool bFullRange = false;
};

static void Vp9ColorConfig( CBitReader& br, Vp9Frame& f )
{
	f.bColor = true;
	f.nBitDepth = f.nProfile >= 2 ? (br.Bit() ? 12u : 10u) : 8u;
	f.nColorSpace = br.Bits( 3 );
	if ( f.nColorSpace != 7 ) {
		f.bFullRange = br.Bit();
		if ( f.nProfile == 1 || f.nProfile == 3 ) {
			f.nSubX = br.Bits( 1 );
			f.nSubY = br.Bits( 1 );
			if ( br.Bit() )
				f.bReservedZero = true;
		} else
			f.nSubX = f.nSubY = 1;
	} else {
		f.bFullRange = true;
		if ( f.nProfile == 1 || f.nProfile == 3 ) {
			f.nSubX = f.nSubY = 0;
			if ( br.Bit() )
				f.bReservedZero = true;
		}
	}
}

static Vp9Frame ParseVp9( const BYTE* p, size_t n, Vp9RefSizes* pRef )
{
	Vp9Frame f;
	CBitReader br( p, n );
	if ( n == 0 )
		return f;
	if ( br.Bits( 2 ) != 2 ) {
		f.bMarker = false;
		return f;
	}
	const unsigned nLow = br.Bits( 1 ), nHigh = br.Bits( 1 );
	f.nProfile = (nHigh << 1) | nLow;
	if ( f.nProfile == 3 && br.Bit() )
		f.bReservedZero = true;
	f.bShowExisting = br.Bit();
	if ( f.bShowExisting ) {
		f.nShowIdx = br.Bits( 3 );
		f.bShow = true;
		f.bOk = !br.Overrun();
		return f;
	}
	f.bKey = br.Bits( 1 ) == 0;
	f.bShow = br.Bit();
	f.bErrorRes = br.Bit();
	auto FrameSize = [&]() { f.nW = br.Bits( 16 ) + 1; f.nH = br.Bits( 16 ) + 1; f.bSize = true; };
	auto RenderSize = [&]() {
		if ( br.Bit() ) {
			f.nRenderW = br.Bits( 16 ) + 1;
			f.nRenderH = br.Bits( 16 ) + 1;
		} else {
			f.nRenderW = f.nW;
			f.nRenderH = f.nH;
		}
	};
	if ( f.bKey ) {
		f.bSync = br.Bits( 24 ) == 0x498342;
		Vp9ColorConfig( br, f );
		FrameSize();
		RenderSize();
		f.nRefresh = 0xFF;
	} else {
		f.bIntraOnly = f.bShow ? false : br.Bit();
		if ( !f.bErrorRes )
			f.nResetContext = br.Bits( 2 );
		if ( f.bIntraOnly ) {
			f.bSync = br.Bits( 24 ) == 0x498342;
			if ( f.nProfile > 0 )
				Vp9ColorConfig( br, f );
			f.nRefresh = br.Bits( 8 );
			FrameSize();
			RenderSize();
		} else {
			f.nRefresh = br.Bits( 8 );
			unsigned aIdx[3] = {};
			for ( unsigned i = 0; i < 3; ++i ) {
				aIdx[i] = br.Bits( 3 );
				br.Bits( 1 ); // ref_frame_sign_bias
			}
			bool bFound = false;
			for ( unsigned i = 0; i < 3 && !bFound; ++i )
				if ( br.Bit() ) {
					bFound = true;
					if ( pRef && pRef->bValid[aIdx[i]] ) {
						f.nW = pRef->aW[aIdx[i]];
						f.nH = pRef->aH[aIdx[i]];
						f.bSize = true;
					}
				}
			if ( !bFound )
				FrameSize();
			RenderSize();
		}
	}
	f.bOk = !br.Overrun();
	if ( !f.bOk )
		f.bSize = false;
	if ( pRef )
		for ( unsigned i = 0; i < 8; ++i )
			if ( (f.nRefresh >> i) & 1 ) {
				pRef->bValid[i] = f.bSize;
				pRef->aW[i] = f.nW;
				pRef->aH[i] = f.nH;
			}
	return f;
}

static std::string Vp9Text( const Vp9Frame& f )
{
	if ( !f.bMarker )
		return "VP9: invalid frame marker";
	if ( f.bShowExisting )
		return "VP9 profile " + Num( f.nProfile ) + ", show_existing_frame " + Num( f.nShowIdx );
	std::string s = "VP9 profile " + Num( f.nProfile ) + ", " + (f.bKey ? "key frame" : f.bIntraOnly ? "intra-only frame" : "interframe") + ", show_frame " + Flag( f.bShow );
	if ( f.bErrorRes )
		s += ", error resilient";
	if ( (f.bKey || f.bIntraOnly) && !f.bSync )
		s += ", invalid sync code";
	if ( f.bColor )
		s += ", " + Num( f.nBitDepth ) + " bit, " + Named( f.nColorSpace, Vp9ColorSpaceName( f.nColorSpace ) ) + (f.bFullRange ? " full range" : " limited range")
			+ ", subsampling " + Num( f.nSubX ) + "," + Num( f.nSubY );
	if ( f.bSize )
		s += ", " + Num( f.nW ) + "x" + Num( f.nH ) + (f.nRenderW && (f.nRenderW != f.nW || f.nRenderH != f.nH) ? " (render " + Num( f.nRenderW ) + "x" + Num( f.nRenderH ) + ")" : std::string());
	if ( !f.bKey )
		s += ", refresh 0x" + ToHexString( (BYTE)f.nRefresh );
	if ( !f.bOk )
		s += " (truncated)";
	return s;
}

// superframe index (Annex B): frame sizes, false if there is no index
static bool Vp9Superframe( const BYTE* pEnd, size_t n, std::vector<DWORD>& v, size_t& nIndex ) // pEnd: end of the frame data, n: bytes available before it
{
	v.clear();
	if ( n == 0 )
		return false;
	const BYTE b = pEnd[-1];
	if ( (b & 0xE0) != 0xC0 )
		return false;
	const unsigned nFrames = (b & 7u) + 1, nBytes = ((b >> 3) & 3u) + 1;
	nIndex = 2 + (size_t)nBytes * nFrames;
	if ( n < nIndex || pEnd[-(ptrdiff_t)nIndex] != b )
		return false;
	const BYTE* q = pEnd - nIndex + 1;
	for ( unsigned i = 0; i < nFrames; ++i ) {
		DWORD s = 0;
		for ( unsigned k = 0; k < nBytes; ++k )
			s |= (DWORD)q[i * nBytes + k] << (8 * k);
		v.push_back( s );
	}
	return true;
}

std::string DescribeVp9Frame( std::span<const BYTE> data, bool* pKey )
{
	std::vector<DWORD> v;
	size_t nIndex = 0;
	const BYTE* p = data.data();
	const size_t n = data.size();
	bool bKey = false;
	std::string s;
	if ( Vp9Superframe( p + n, n, v, nIndex ) ) {
		s = "superframe with " + Num( v.size() ) + " frames:";
		size_t pos = 0;
		for ( size_t i = 0; i < v.size() && pos < n; ++i ) {
			const size_t m = std::min<size_t>( v[i], n - pos );
			const Vp9Frame f = ParseVp9( p + pos, m, nullptr );
			bKey |= f.bOk && f.bKey;
			s += " [" + Vp9Text( f ) + "]";
			pos += v[i];
		}
	} else {
		const Vp9Frame f = ParseVp9( p, n, nullptr );
		bKey = f.bOk && f.bKey;
		s = Vp9Text( f );
	}
	if ( pKey )
		*pKey = bKey;
	return s;
}

class CVp9Stream final : public CVideoStream
{
public:
	CVp9Stream() : CVideoStream( EVideo::Vp9 ) {}
	bool Config( std::span<const BYTE> rec, CCodecOutput* pOut ) override
	{
		CCodecOutput tmp;
		CCodecOutput& out = pOut ? *pOut : tmp;
		if ( rec.size() >= 2 && rec[0] >= 1 && rec[0] <= 4 && rec[1] <= 8 && !(rec.size() >= 12 && rec[1] == 0 && rec[2] == 0 && rec[3] == 0) ) // Matroska feature list
			return DecodeVp9CodecPrivate( rec, out, &m_info );
		return DecodeVpcC( rec, out, &m_info, false );
	}
	VideoFrame Frame( std::span<const BYTE> data, int nContainerKey, CCodecOutput* pTrace, QWORD nFullSize, std::span<const BYTE> tail ) override
	{
		VideoFrame v;
		const QWORD nSize = nFullSize ? nFullSize : data.size();
		const bool bPartial = nFullSize > data.size();
		v.bIncomplete = bPartial && tail.empty();
		// superframe index at the end of the sample (from the tail if the sample was read partially)
		std::vector<DWORD> vSizes;
		size_t nIndex = 0;
		bool bSuper = false;
		if ( !bPartial )
			bSuper = Vp9Superframe( data.data() + data.size(), data.size(), vSizes, nIndex );
		else if ( !tail.empty() )
			bSuper = Vp9Superframe( tail.data() + tail.size(), tail.size(), vSizes, nIndex );
		std::string sTrace;
		auto OneFrame = [&]( const BYTE* p, size_t n, size_t nFrameSize ) {
			const Vp9Frame f = ParseVp9( p, n, &m_ref );
			++v.nPictures;
			if ( pTrace )
				Append( sTrace, Vp9Text( f ), " | " );
			if ( !f.bMarker ) {
				++m_nBadMarker;
				return;
			}
			++m_aProfile[f.nProfile & 3];
			if ( f.bShowExisting ) {
				++m_nShowExisting;
				++v.nCoded;
				if ( !v.bPicture || v.eType == EFrameType::Unknown )
					v.eType = EFrameType::ShowExisting;
				v.bPicture = true;
				if ( nFrameSize > 2 )
					++m_nShowExistingLarge;
				++nShown;
				return;
			}
			++v.nCoded;
			v.bPicture = true;
			if ( !f.bOk )
				++m_nTruncated;
			if ( f.bReservedZero )
				++m_nReservedBit;
			if ( f.bErrorRes )
				++m_nErrorRes;
			const EFrameType e = f.bKey ? EFrameType::Key : f.bIntraOnly ? EFrameType::IntraOnly : EFrameType::Inter;
			if ( f.bKey )
				++m_nKey;
			else if ( f.bIntraOnly )
				++m_nIntraOnly;
			else
				++m_nInter;
			if ( f.bShow ) {
				++nShown;
				v.eType = e;
			} else {
				++v.nHidden;
				if ( v.eType == EFrameType::Unknown )
					v.eType = e;
			}
			if ( f.bKey ) {
				v.bKey = true;
				v.eType = EFrameType::Key;
			}
			if ( (f.bKey || f.bIntraOnly) && !f.bSync )
				++m_nBadSync;
			if ( f.bColor && f.bOk ) {
				const unsigned nCfg = (f.nBitDepth << 16) | (f.nColorSpace << 8) | (f.bFullRange ? 0x80u : 0u) | (f.nSubX << 1) | f.nSubY;
				if ( !m_bColor ) {
					m_bColor = true;
					m_nColorCfg = nCfg;
					m_info.bHeader = true;
					m_info.nBitDepth = f.nBitDepth;
					m_info.nChroma = (f.nSubX && f.nSubY) ? 1u : f.nSubX ? 2u : 3u;
					m_info.bFullRange = f.bFullRange;
					m_sColor = Num( f.nBitDepth ) + " bit, color space " + Named( f.nColorSpace, Vp9ColorSpaceName( f.nColorSpace ) ) + (f.bFullRange ? ", full range" : ", limited range")
						+ ", subsampling " + Num( f.nSubX ) + "," + Num( f.nSubY );
					if ( m_info.sProfile.empty() )
						m_info.sProfile = "profile " + Num( f.nProfile );
				} else if ( nCfg != m_nColorCfg )
					++m_nColorChanges;
				if ( f.nColorSpace == 6 )
					++m_nReservedCs;
			}
			if ( f.bSize ) {
				if ( f.bKey || f.bShow ) {
					v.nWidth = f.nW;
					v.nHeight = f.nH;
				}
				if ( !m_info.nWidth ) {
					m_info.nWidth = f.nW;
					m_info.nHeight = f.nH;
				}
				if ( f.nRenderW != f.nW || f.nRenderH != f.nH )
					++m_nRenderDiff;
				m_nMaxPic = std::max<QWORD>( m_nMaxPic, (QWORD)f.nW * f.nH );
			}
		};
		nShown = 0;
		if ( bSuper ) {
			++m_nSuperframes;
			m_nMaxInSuper = std::max<QWORD>( m_nMaxInSuper, vSizes.size() );
			QWORD nSum = 0;
			for ( DWORD s : vSizes )
				nSum += s;
			if ( nSum + nIndex != nSize )
				++m_nSuperSizeErrors;
			QWORD pos = 0;
			const QWORD nTailStart = nSize - tail.size();
			for ( size_t i = 0; i < vSizes.size() && pos < nSize; ++i ) {
				if ( pos < data.size() )
					OneFrame( data.data() + pos, (size_t)std::min<QWORD>( vSizes[i], data.size() - pos ), vSizes[i] );
				else if ( bPartial && pos >= nTailStart )
					OneFrame( tail.data() + (pos - nTailStart), (size_t)std::min<QWORD>( vSizes[i], nSize - pos ), vSizes[i] );
				else
					++m_nFramesInGap;
				pos += vSizes[i];
			}
		} else if ( !data.empty() )
			OneFrame( data.data(), data.size(), (size_t)nSize );
		if ( v.bPicture ) {
			if ( nShown == 0 )
				++m_nNoShown;
			else if ( nShown > 1 )
				++m_nMultiShown;
		}
		Count( v, nContainerKey, nSize );
		if ( pTrace )
			pTrace->Value( 3, (bSuper ? "superframe (" + Num( vSizes.size() ) + " frames): " : std::string()) + sTrace + TraceText( v, nContainerKey ) );
		return v;
	}
	void Summary( CCodecOutput& out ) const override
	{
		if ( !m_sColor.empty() )
			out.Value( 2, "Colour config (first key frame): " + m_sColor );
		std::string s;
		for ( unsigned i = 0; i < 4; ++i )
			if ( m_aProfile[i] )
				Append( s, "profile " + Num( i ) + " x" + Num( m_aProfile[i] ) );
		std::string t = "key " + Num( m_nKey ) + ", inter " + Num( m_nInter );
		if ( m_nIntraOnly )
			t += ", intra-only " + Num( m_nIntraOnly );
		if ( m_nShowExisting )
			t += ", show_existing_frame " + Num( m_nShowExisting );
		out.Value( 2, "Frame headers: " + t + (s.empty() ? std::string() : " (" + s + ")") );
		CommonSummary( out );
		if ( m_nSuperframes )
			out.Value( 2, "Superframes: " + Num( m_nSuperframes ) + " (up to " + Num( m_nMaxInSuper ) + " frames), hidden frames " + Num( m_st.nHidden ) );
		else if ( m_st.nHidden )
			out.Value( 2, "Hidden frames (show_frame 0) outside superframes: " + Num( m_st.nHidden ) );
		if ( m_nErrorRes )
			out.Value( 2, Num( m_nErrorRes ) + " error resilient frames" );
		if ( m_nRenderDiff )
			out.Value( 2, Num( m_nRenderDiff ) + " frames with a render size different from the frame size" );
		if ( m_nNoShown )
			out.Alert( ESeverity::Warning, Num( m_nNoShown ) + " samples without a shown frame (a hidden frame must be in a superframe with a shown frame)!" );
		if ( m_nMultiShown )
			out.Alert( ESeverity::Warning, Num( m_nMultiShown ) + " samples with more than one shown frame!" );
		if ( m_nSuperSizeErrors )
			out.Alert( ESeverity::Warning, Num( m_nSuperSizeErrors ) + " superframe indexes whose frame sizes do not add up to the sample size!" );
		if ( m_nFramesInGap )
			out.Value( 3, Num( m_nFramesInGap ) + " frames of large superframes were not read" );
		if ( m_nBadMarker )
			out.Alert( ESeverity::Warning, Num( m_nBadMarker ) + " frames with an invalid frame marker!" );
		if ( m_nBadSync )
			out.Alert( ESeverity::Warning, Num( m_nBadSync ) + " key/intra-only frames with an invalid sync code!" );
		if ( m_nTruncated )
			out.Alert( ESeverity::Warning, Num( m_nTruncated ) + " truncated frame headers!" );
		if ( m_nReservedBit )
			out.Alert( ESeverity::Warning, Num( m_nReservedBit ) + " frames with a reserved bit set!" );
		if ( m_nReservedCs )
			out.Alert( ESeverity::Warning, Num( m_nReservedCs ) + " frames with the reserved color space 6!" );
		if ( m_nColorChanges )
			out.Alert( ESeverity::Info, "Colour config changes in " + Num( m_nColorChanges ) + " frames." );
		if ( m_nShowExistingLarge )
			out.Alert( ESeverity::Info, Num( m_nShowExistingLarge ) + " show_existing_frame frames larger than 2 bytes." );
		if ( m_aProfile[0] + m_aProfile[1] + m_aProfile[2] + m_aProfile[3] > 0 ) {
			unsigned nProfiles = 0;
			for ( unsigned i = 0; i < 4; ++i )
				nProfiles += m_aProfile[i] ? 1u : 0u;
			if ( nProfiles > 1 )
				out.Alert( ESeverity::Warning, "Frames with different profiles!" );
		}
		const size_t nAt = m_info.sProfile.find( '@' );
		if ( nAt != std::string::npos && m_nMaxPic ) { // level from vpcC/CodecPrivate
			unsigned nLevel = 0;
			const std::string sLevel = m_info.sProfile.substr( nAt + 1 );
			const size_t nDot = sLevel.find( '.' );
			nLevel = (unsigned)atoi( sLevel.c_str() ) * 10 + (nDot != std::string::npos ? (unsigned)atoi( sLevel.c_str() + nDot + 1 ) : 0u);
			const DWORD nMax = Vp9LevelPicSize( nLevel );
			if ( nMax && m_nMaxPic > nMax )
				out.Alert( ESeverity::Warning, "Frame size (" + Num( m_nMaxPic ) + " samples) exceeds the maximum picture size of level " + Vp9LevelName( nLevel ) + " (" + Num( nMax ) + ")!" );
		}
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
	Vp9RefSizes m_ref;
	unsigned nShown = 0;
	QWORD m_aProfile[4] = {}, m_nKey = 0, m_nInter = 0, m_nIntraOnly = 0, m_nShowExisting = 0, m_nShowExistingLarge = 0, m_nSuperframes = 0, m_nMaxInSuper = 0, m_nSuperSizeErrors = 0;
	QWORD m_nFramesInGap = 0, m_nBadMarker = 0, m_nBadSync = 0, m_nTruncated = 0, m_nReservedBit = 0, m_nReservedCs = 0, m_nErrorRes = 0, m_nRenderDiff = 0, m_nNoShown = 0, m_nMultiShown = 0;
	QWORD m_nColorChanges = 0, m_nMaxPic = 0;
	bool m_bColor = false;
	unsigned m_nColorCfg = 0;
	std::string m_sColor;
};

std::unique_ptr<CVideoStream> CreateVp9Stream()
{
	return std::make_unique<CVp9Stream>();
}

} // namespace codec
