#include "Helper.h"
#include "CodecVideo.h"
#include "CodecH26x.h"
#include "CodecAV1.h"
#include "CodecVPx.h"
#include "CodecMpegVideo.h"
#include "CodecVC1.h"
#include "CodecProVideo.h"
#include <algorithm>
#include <cstring>

// Shared video codec interface, see CodecVideo.h

namespace codec {

static std::string Num( QWORD n ) { return ToString( n ); }
static void Append( std::string& s, const std::string& t, const char* sSep = ", " ) { if ( !t.empty() ) s += (s.empty() ? "" : sSep) + t; }

// -------------------------------------------------------------------------------------------------------------------------
// names and identification

const char* VideoName( EVideo e )
{
	static constexpr const char* s_a[] = { "unknown video", "H.264/AVC", "H.265/HEVC", "H.266/VVC", "AV1", "VP8", "VP9",
		"MPEG-1 Video", "MPEG-2 Video", "MPEG-4 Visual", "H.263", "Sorenson Spark (H.263)", "MS-MPEG-4 v1", "MS-MPEG-4 v2",
		"MS-MPEG-4 v3", "Windows Media Video 7", "Windows Media Video 8", "VC-1 Simple/Main (WMV9)", "VC-1 Advanced", "Apple ProRes", "VC-3 (DNxHD/DNxHR)" };
	return (size_t)e < std::size( s_a ) ? s_a[(size_t)e] : s_a[0];
}

bool IsH26x( EVideo e )
{
	return e == EVideo::Avc || e == EVideo::Hevc || e == EVideo::Vvc;
}

static FOURCC UpperFourCC( FOURCC fcc )
{
	FOURCC r = 0;
	for ( int i = 0; i < 4; ++i ) {
		BYTE c = (BYTE)(fcc >> (8 * i));
		if ( c >= 'a' && c <= 'z' )
			c = (BYTE)(c - 'a' + 'A');
		r |= (FOURCC)c << (8 * i);
	}
	return r;
}

EVideo VideoFromVfwFourCC( FOURCC fcc )
{
	struct Entry { FOURCC fcc; EVideo e; };
	static constexpr Entry s_a[] = {
		{ FourCC( "H264" ), EVideo::Avc }, { FourCC( "X264" ), EVideo::Avc }, { FourCC( "AVC1" ), EVideo::Avc }, { FourCC( "DAVC" ), EVideo::Avc }, { FourCC( "VSSH" ), EVideo::Avc },
		{ FourCC( "HEVC" ), EVideo::Hevc }, { FourCC( "H265" ), EVideo::Hevc }, { FourCC( "X265" ), EVideo::Hevc }, { FourCC( "HVC1" ), EVideo::Hevc }, { FourCC( "HEV1" ), EVideo::Hevc },
		{ FourCC( "VVC1" ), EVideo::Vvc }, { FourCC( "H266" ), EVideo::Vvc }, { FourCC( "VVI1" ), EVideo::Vvc },
		{ FourCC( "APCH" ), EVideo::ProRes }, { FourCC( "APCN" ), EVideo::ProRes }, { FourCC( "APCS" ), EVideo::ProRes }, { FourCC( "APCO" ), EVideo::ProRes },
		{ FourCC( "AP4H" ), EVideo::ProRes }, { FourCC( "AP4X" ), EVideo::ProRes }, { FourCC( "AVDN" ), EVideo::Vc3 }, { FourCC( "AVDH" ), EVideo::Vc3 },
		{ FourCC( "AV01" ), EVideo::Av1 }, { FourCC( "VP80" ), EVideo::Vp8 }, { FourCC( "VP90" ), EVideo::Vp9 },
		{ FourCC( "MPG1" ), EVideo::Mpeg1 }, { FourCC( "PIM1" ), EVideo::Mpeg1 }, { FourCC( "VCR2" ), EVideo::Mpeg1 },
		{ FourCC( "MPG2" ), EVideo::Mpeg2 }, { FourCC( "MPEG" ), EVideo::Mpeg2 }, { FourCC( "PIM2" ), EVideo::Mpeg2 }, { FourCC( "MMES" ), EVideo::Mpeg2 },
		{ FourCC( "DVR " ), EVideo::Mpeg2 }, { FourCC( "M701" ), EVideo::Mpeg2 }, { FourCC( "EM2V" ), EVideo::Mpeg2 }, { FourCC( "LMP2" ), EVideo::Mpeg2 },
		{ FourCC( "SLIF" ), EVideo::Mpeg2 }, { FourCC( "MX5P" ), EVideo::Mpeg2 }, { FourCC( "MX4P" ), EVideo::Mpeg2 }, { FourCC( "MX3P" ), EVideo::Mpeg2 },
		{ FourCC( "XVID" ), EVideo::Mpeg4 }, { FourCC( "DIVX" ), EVideo::Mpeg4 }, { FourCC( "DX50" ), EVideo::Mpeg4 }, { FourCC( "MP4V" ), EVideo::Mpeg4 },
		{ FourCC( "FMP4" ), EVideo::Mpeg4 }, { FourCC( "3IV2" ), EVideo::Mpeg4 }, { FourCC( "XVIX" ), EVideo::Mpeg4 }, { FourCC( "MP4S" ), EVideo::Mpeg4 },
		{ FourCC( "M4S2" ), EVideo::Mpeg4 }, { FourCC( "BLZ0" ), EVideo::Mpeg4 }, { FourCC( "UMP4" ), EVideo::Mpeg4 }, { FourCC( "RMP4" ), EVideo::Mpeg4 },
		{ FourCC( "SEDG" ), EVideo::Mpeg4 }, { FourCC( "WV1F" ), EVideo::Mpeg4 }, { FourCC( "GEOV" ), EVideo::Mpeg4 }, { FourCC( "SMP4" ), EVideo::Mpeg4 },
		{ FourCC( "DM4V" ), EVideo::Mpeg4 }, { FourCC( "DMK2" ), EVideo::Mpeg4 }, { FourCC( "DIGI" ), EVideo::Mpeg4 }, { FourCC( "INMC" ), EVideo::Mpeg4 },
		{ FourCC( "EPHV" ), EVideo::Mpeg4 }, { FourCC( "EM4A" ), EVideo::Mpeg4 }, { FourCC( "M4CC" ), EVideo::Mpeg4 }, { FourCC( "SN40" ), EVideo::Mpeg4 },
		{ FourCC( "VSPX" ), EVideo::Mpeg4 }, { FourCC( "ULDX" ), EVideo::Mpeg4 }, { FourCC( "GEOX" ), EVideo::Mpeg4 }, { FourCC( "HDX4" ), EVideo::Mpeg4 },
		{ FourCC( "DYM4" ), EVideo::Mpeg4 }, { FourCC( "FVFW" ), EVideo::Mpeg4 }, { FourCC( "XVIX" ), EVideo::Mpeg4 }, { FourCC( "DXGM" ), EVideo::Mpeg4 },
		{ FourCC( "MPG4" ), EVideo::MsMpeg4v1 }, { FourCC( "MP41" ), EVideo::MsMpeg4v1 },
		{ FourCC( "MP42" ), EVideo::MsMpeg4v2 }, { FourCC( "DIV2" ), EVideo::MsMpeg4v2 },
		{ FourCC( "MP43" ), EVideo::MsMpeg4v3 }, { FourCC( "DIV3" ), EVideo::MsMpeg4v3 }, { FourCC( "MPG3" ), EVideo::MsMpeg4v3 }, { FourCC( "DIV4" ), EVideo::MsMpeg4v3 },
		{ FourCC( "DIV5" ), EVideo::MsMpeg4v3 }, { FourCC( "DIV6" ), EVideo::MsMpeg4v3 }, { FourCC( "DVX3" ), EVideo::MsMpeg4v3 }, { FourCC( "AP41" ), EVideo::MsMpeg4v3 },
		{ FourCC( "COL1" ), EVideo::MsMpeg4v3 }, { FourCC( "COL0" ), EVideo::MsMpeg4v3 },
		{ FourCC( "WMV1" ), EVideo::Wmv1 }, { FourCC( "WMV2" ), EVideo::Wmv2 }, { FourCC( "WMV3" ), EVideo::Vc1 }, { FourCC( "WMVP" ), EVideo::Vc1 },
		{ FourCC( "WVC1" ), EVideo::Vc1Adv }, { FourCC( "WMVA" ), EVideo::Vc1Adv }, { FourCC( "WVP2" ), EVideo::Vc1Adv },
		{ FourCC( "H263" ), EVideo::H263 }, { FourCC( "U263" ), EVideo::H263 }, { FourCC( "I263" ), EVideo::H263 }, { FourCC( "M263" ), EVideo::H263 },
		{ FourCC( "X263" ), EVideo::H263 }, { FourCC( "L263" ), EVideo::H263 }, { FourCC( "VX1K" ), EVideo::H263 }, { FourCC( "S263" ), EVideo::H263 },
		{ FourCC( "FLV1" ), EVideo::Sorenson },
	};
	if ( fcc == 0x10000001 )
		return EVideo::Mpeg1;
	if ( fcc == 0x10000002 )
		return EVideo::Mpeg2;
	if ( fcc == 0x10000004 )
		return EVideo::Mpeg4;
	const FOURCC u = UpperFourCC( fcc );
	for ( const Entry& x : s_a )
		if ( x.fcc == u )
			return x.e;
	return EVideo::Unknown;
}

EVideo VideoFromIsoEntry( FOURCC fcc )
{
	struct Entry { FOURCC fcc; EVideo e; };
	static constexpr Entry s_a[] = {
		{ FourCC( "avc1" ), EVideo::Avc }, { FourCC( "avc2" ), EVideo::Avc }, { FourCC( "avc3" ), EVideo::Avc }, { FourCC( "avc4" ), EVideo::Avc },
		{ FourCC( "dvav" ), EVideo::Avc }, { FourCC( "dva1" ), EVideo::Avc }, { FourCC( "encv" ), EVideo::Unknown },
		{ FourCC( "hvc1" ), EVideo::Hevc }, { FourCC( "hev1" ), EVideo::Hevc }, { FourCC( "hvc2" ), EVideo::Hevc }, { FourCC( "hev2" ), EVideo::Hevc },
		{ FourCC( "dvhe" ), EVideo::Hevc }, { FourCC( "dvh1" ), EVideo::Hevc },
		{ FourCC( "vvc1" ), EVideo::Vvc }, { FourCC( "vvi1" ), EVideo::Vvc },
		{ FourCC( "av01" ), EVideo::Av1 }, { FourCC( "dav1" ), EVideo::Av1 },
		{ FourCC( "vp08" ), EVideo::Vp8 }, { FourCC( "vp09" ), EVideo::Vp9 },
		{ FourCC( "mp4v" ), EVideo::Mpeg4 },
		{ FourCC( "mp1v" ), EVideo::Mpeg1 }, { FourCC( "m1v " ), EVideo::Mpeg1 }, { FourCC( "m1v1" ), EVideo::Mpeg1 },
		{ FourCC( "mp2v" ), EVideo::Mpeg2 }, { FourCC( "m2v1" ), EVideo::Mpeg2 }, { FourCC( "mx3p" ), EVideo::Mpeg2 }, { FourCC( "mx4p" ), EVideo::Mpeg2 },
		{ FourCC( "mx5p" ), EVideo::Mpeg2 }, { FourCC( "mx3n" ), EVideo::Mpeg2 }, { FourCC( "mx4n" ), EVideo::Mpeg2 }, { FourCC( "mx5n" ), EVideo::Mpeg2 },
		{ FourCC( "s263" ), EVideo::H263 }, { FourCC( "h263" ), EVideo::H263 }, { FourCC( "H263" ), EVideo::H263 },
		{ FourCC( "apch" ), EVideo::ProRes }, { FourCC( "apcn" ), EVideo::ProRes }, { FourCC( "apcs" ), EVideo::ProRes }, { FourCC( "apco" ), EVideo::ProRes },
		{ FourCC( "ap4h" ), EVideo::ProRes }, { FourCC( "ap4x" ), EVideo::ProRes }, { FourCC( "AVdn" ), EVideo::Vc3 }, { FourCC( "AVdh" ), EVideo::Vc3 },
		{ FourCC( "vc-1" ), EVideo::Vc1Adv }, { FourCC( "WVC1" ), EVideo::Vc1Adv }, { FourCC( "WMV3" ), EVideo::Vc1 },
		{ FourCC( "WMV2" ), EVideo::Wmv2 }, { FourCC( "WMV1" ), EVideo::Wmv1 },
		{ FourCC( "DIVX" ), EVideo::Mpeg4 }, { FourCC( "XVID" ), EVideo::Mpeg4 }, { FourCC( "DX50" ), EVideo::Mpeg4 }, { FourCC( "3IV2" ), EVideo::Mpeg4 },
		{ FourCC( "FMP4" ), EVideo::Mpeg4 }, { FourCC( "MP4V" ), EVideo::Mpeg4 },
		{ FourCC( "MP43" ), EVideo::MsMpeg4v3 }, { FourCC( "DIV3" ), EVideo::MsMpeg4v3 },
	};
	for ( const Entry& x : s_a )
		if ( x.fcc == fcc )
			return x.e;
	const BYTE c0 = (BYTE)fcc, c1 = (BYTE)(fcc >> 8), c2 = (BYTE)(fcc >> 16);
	if ( c0 == 'x' && c1 == 'd' ) // XDCAM: xdv1..xdvf, xd51..xd5f, xdhd, xdh2, xdvc, ...
		return EVideo::Mpeg2;
	if ( c0 == 'h' && c1 == 'd' && c2 == 'v' ) // HDV: hdv1..hdva
		return EVideo::Mpeg2;
	return EVideo::Unknown;
}

EVideo VideoFromMatroska( std::string_view s )
{
	if ( s == "V_MPEG4/ISO/AVC" )
		return EVideo::Avc;
	if ( s == "V_MPEGH/ISO/HEVC" )
		return EVideo::Hevc;
	if ( s == "V_MPEGI/ISO/VVC" )
		return EVideo::Vvc;
	if ( s == "V_PRORES" )
		return EVideo::ProRes;
	if ( s == "V_AV1" )
		return EVideo::Av1;
	if ( s == "V_VP8" )
		return EVideo::Vp8;
	if ( s == "V_VP9" )
		return EVideo::Vp9;
	if ( s == "V_MPEG1" )
		return EVideo::Mpeg1;
	if ( s == "V_MPEG2" )
		return EVideo::Mpeg2;
	if ( s == "V_MPEG4/ISO/SP" || s == "V_MPEG4/ISO/ASP" || s == "V_MPEG4/ISO/AP" )
		return EVideo::Mpeg4;
	if ( s == "V_MPEG4/MS/V3" )
		return EVideo::MsMpeg4v3;
	return EVideo::Unknown;
}

EVideo VideoFromMp4ObjectType( unsigned n )
{
	if ( n == 0x20 )
		return EVideo::Mpeg4;
	if ( n == 0x21 )
		return EVideo::Avc;
	if ( n == 0x23 )
		return EVideo::Hevc;
	if ( n >= 0x60 && n <= 0x65 )
		return EVideo::Mpeg2;
	if ( n == 0x6A )
		return EVideo::Mpeg1;
	if ( n == 0xA3 )
		return EVideo::Vc1Adv;
	return EVideo::Unknown;
}

const char* FrameTypeName( EFrameType e )
{
	static constexpr const char* s_a[] = { "?", "I", "P", "B", "S", "BI", "D", "PB", "key", "inter", "intra-only",
		"switch", "skipped", "not coded", "show existing" };
	return (size_t)e < std::size( s_a ) ? s_a[(size_t)e] : s_a[0];
}

std::string VideoInfo::Short() const
{
	std::string s = sProfile;
	if ( nWidth )
		Append( s, FormatAspect( nWidth, nHeight, nSarW, nSarH ) );
	static constexpr const char* s_aChroma[] = { "4:0:0", "4:2:0", "4:2:2", "4:4:4" };
	if ( bHeader && nChroma < 4 )
		Append( s, std::string( s_aChroma[nChroma] ) + (nBitDepth != 8 ? " " + Num( nBitDepth ) + " bit" : std::string()) );
	if ( bInterlaced )
		Append( s, "interlaced" );
	if ( nFpsDen )
		Append( s, FormatFrameRate( nFpsNum, nFpsDen ) + " fps" );
	if ( nBitrate )
		Append( s, Num( (nBitrate + 500) / 1000 ) + " kbit/s" );
	return s;
}

// -------------------------------------------------------------------------------------------------------------------------
// CVideoStream: statistics

void CVideoStream::Count( const VideoFrame& f, int nContainerKey, QWORD nSize )
{
	CVideoStats& s = m_st;
	const QWORD nSample = s.nSamples++;
	if ( f.bIncomplete )
		++s.nIncomplete;
	if ( nSample == 0 || nSize < s.nSizeMin )
		s.nSizeMin = nSize;
	s.nSizeMax = std::max( s.nSizeMax, nSize );
	s.nSizeSum += nSize;
	s.nPictures += f.nPictures;
	s.nHidden += f.nHidden;
	if ( !f.bPicture ) {
		++s.nNoPicture;
		return;
	}
	if ( f.nPictures > 1 )
		++s.nMultiPicture;
	++s.aTypes[(size_t)f.eType];
	if ( s.sFirstTypes.size() < 60 )
		Append( s.sFirstTypes, f.bKey && f.eType != EFrameType::Key ? std::string( FrameTypeName( f.eType ) ) + "*" : std::string( FrameTypeName( f.eType ) ), " " );
	if ( f.eType == EFrameType::B || f.eType == EFrameType::BI ) {
		if ( ++s.nBRun > s.nMaxBRun )
			s.nMaxBRun = s.nBRun;
	} else
		s.nBRun = 0;
	if ( f.bKey ) {
		++s.nKeys;
		s.nSizeKeySum += nSize;
		if ( s.nLastKey != (QWORD)-1 ) {
			const QWORD d = nSample - s.nLastKey;
			if ( s.nKeyInts == 0 || d < s.nKeyIntMin )
				s.nKeyIntMin = d;
			s.nKeyIntMax = std::max( s.nKeyIntMax, d );
			s.nKeyIntSum += d;
			++s.nKeyInts;
		}
		s.nLastKey = nSample;
	}
	if ( f.nWidth && f.nHeight ) {
		if ( s.nLastW && (f.nWidth != s.nLastW || f.nHeight != s.nLastH) )
			++s.nResChanges;
		s.nLastW = f.nWidth;
		s.nLastH = f.nHeight;
	}
	if ( nContainerKey >= 0 ) {
		if ( nContainerKey ) {
			++s.nCKey;
			if ( !f.bKey && s.nCKeyNonKey++ == 0 )
				s.nFirstCKeyNonKey = nSample;
		} else if ( f.bKey && s.nMissedKey++ == 0 )
			s.nFirstMissedKey = nSample;
	}
}

std::string CVideoStream::FramesText() const
{
	std::string s;
	for ( size_t i = 1; i < (size_t)EFrameType::Count; ++i )
		if ( m_st.aTypes[i] )
			Append( s, std::string( FrameTypeName( (EFrameType)i ) ) + " " + Num( m_st.aTypes[i] ) );
	if ( m_st.aTypes[0] )
		Append( s, "unknown " + Num( m_st.aTypes[0] ) );
	return Num( m_st.nSamples - m_st.nNoPicture ) + " frames" + (s.empty() ? std::string() : " (" + s + ")");
}

std::string CVideoStream::TraceText( const VideoFrame& f, int nContainerKey ) const
{
	if ( nContainerKey < 0 || !f.bPicture || (nContainerKey != 0) == f.bKey )
		return std::string();
	return nContainerKey ? " - " + m_sKeyName + " set, but no key frame" : " - " + m_sKeyName + " not set";
}

void CVideoStream::CommonSummary( CCodecOutput& out, const char* sKeyText ) const
{
	const CVideoStats& s = m_st;
	if ( s.nSamples == 0 )
		return;
	if ( s.nSamples > s.nNoPicture )
		out.Value( 2, "Frames: " + FramesText() + (s.nHidden ? ", hidden (not shown) " + Num( s.nHidden ) : std::string()) );
	if ( !s.sFirstTypes.empty() )
		out.Value( 3, "First frames: " + s.sFirstTypes + (s.nSamples - s.nNoPicture > 20 ? " ..." : "") );
	std::string sGop;
	if ( s.nKeyInts )
		sGop = std::string( sKeyText ) + " " + Num( s.nKeys ) + ", interval min/avg/max " + Num( s.nKeyIntMin ) + "/" + Num( (s.nKeyIntSum + s.nKeyInts / 2) / s.nKeyInts ) + "/" + Num( s.nKeyIntMax );
	else
		sGop = std::string( sKeyText ) + " " + Num( s.nKeys );
	if ( s.nMaxBRun )
		sGop += ", max consecutive B " + Num( s.nMaxBRun );
	if ( s.nKeys == s.nSamples - s.nNoPicture && s.nKeys > 1 )
		sGop += ", intra only";
	if ( s.nSamples > s.nNoPicture )
		out.Value( 2, "GOP: " + sGop );
	const QWORD nAvg = s.nSizeSum / s.nSamples;
	std::string sSize = "Sample sizes min/avg/max: " + Num( s.nSizeMin ) + "/" + Num( nAvg ) + "/" + Num( s.nSizeMax ) + " bytes";
	if ( s.nKeys && s.nKeys < s.nSamples )
		sSize += ", key frames avg " + Num( s.nSizeKeySum / s.nKeys ) + ", others avg " + Num( (s.nSizeSum - s.nSizeKeySum) / (s.nSamples - s.nKeys) );
	out.Value( 3, sSize );
	if ( s.nResChanges )
		out.Alert( ESeverity::Info, "Frame size changes " + Num( s.nResChanges ) + " times (last " + Num( s.nLastW ) + "x" + Num( s.nLastH ) + ")" );
	if ( s.nNoPicture )
		out.Alert( ESeverity::Info, Num( s.nNoPicture ) + " of " + Num( s.nSamples ) + " samples contain no picture header." );
	if ( s.nMultiPicture )
		out.Value( 2, Num( s.nMultiPicture ) + " samples contain more than one picture" );
	if ( s.nIncomplete )
		out.Value( 3, Num( s.nIncomplete ) + " samples were analysed partially" );
	if ( s.nCKeyNonKey )
		out.Alert( ESeverity::Warning, m_sKeyName + " set on " + Num( s.nCKeyNonKey ) + " frames that are no key frames (first: sample " + Num( s.nFirstCKeyNonKey ) + ")!" );
	if ( s.nMissedKey )
		out.Alert( ESeverity::Warning, Num( s.nMissedKey ) + " key frames without " + m_sKeyName + " (first: sample " + Num( s.nFirstMissedKey ) + ")!" );
	else if ( s.nCKey && !s.nCKeyNonKey )
		out.Value( 3, m_sKeyName + " matches the bitstream key frames (" + Num( s.nCKey ) + ")" );
}

// -------------------------------------------------------------------------------------------------------------------------
// CVideoStream: byte stream access unit detection (start code based codecs)

static constexpr size_t AU_CAP = 4 * 1024 * 1024;   // bytes of an access unit kept for the analysis
static constexpr size_t AU_KEEP = 512 * 1024;       // kept from the beginning of a larger access unit

void CVideoStream::Stream( std::span<const BYTE> data )
{
	if ( data.empty() )
		return;
	m_bStreamStarted = true;
	m_vAu.insert( m_vAu.end(), data.begin(), data.end() );
	m_nAuSize += data.size();
	for ( ;; ) {
		const size_t n = m_vAu.size();
		const size_t i = FindStartCode( m_vAu.data(), n, m_nScan );
		if ( i >= n || i + 4 > n ) { // no (complete) start code: keep the last 3 bytes for the next piece
			m_nScan = n >= 3 ? n - 3 : 0;
			if ( i < n )
				m_nScan = std::min( m_nScan, i );
			break;
		}
		const BYTE* p = m_vAu.data() + i;
		if ( IsAuStart( p, n - i, m_bAuPicture ) && m_bAuPicture ) {
			size_t nEnd = i;
			while ( nEnd > 0 && m_vAu[nEnd - 1] == 0 ) // zero_byte / trailing zeros belong to the next access unit
				--nEnd;
			const QWORD nFull = m_nAuSize - (n - nEnd);
			VideoFrame f = Frame( std::span<const BYTE>( m_vAu.data(), nEnd ), -1, nullptr, m_bAuTruncated ? nFull : 0 );
			(void)f;
			m_vAu.erase( m_vAu.begin(), m_vAu.begin() + (ptrdiff_t)nEnd );
			m_nAuSize = m_vAu.size();
			m_bAuTruncated = false;
			m_bAuPicture = false;
			m_nScan = 0;
			continue;
		}
		if ( IsPictureStart( p, n - i ) )
			m_bAuPicture = true;
		m_nScan = i + 3;
	}
	if ( m_vAu.size() > AU_CAP ) { // very large access unit: keep its beginning and the last bytes (start code search)
		const size_t nDrop = m_vAu.size() - AU_KEEP - 3;
		m_vAu.erase( m_vAu.begin() + (ptrdiff_t)AU_KEEP, m_vAu.begin() + (ptrdiff_t)(AU_KEEP + nDrop) );
		m_nScan = m_vAu.size() >= 3 ? m_vAu.size() - 3 : 0;
		m_bAuTruncated = true;
	}
}

void CVideoStream::StreamEnd()
{
	if ( !m_vAu.empty() && (m_bAuPicture || m_st.nSamples == 0) ) {
		size_t nEnd = m_vAu.size();
		if ( m_bAuPicture || nEnd > 0 )
			Frame( std::span<const BYTE>( m_vAu.data(), nEnd ), -1, nullptr, m_bAuTruncated ? m_nAuSize : 0 );
	}
	m_vAu.clear();
	m_nAuSize = 0;
	m_nScan = 0;
	m_bAuPicture = m_bAuTruncated = false;
}

// -------------------------------------------------------------------------------------------------------------------------
// partially read samples

bool JoinLengthPrefixed( std::span<const BYTE> head, std::span<const BYTE> tail, QWORD nFullSize, unsigned nLengthSize, std::vector<BYTE>& v )
{
	v.clear();
	if ( nLengthSize < 1 || nLengthSize > 4 || nFullSize <= head.size() || tail.empty() || tail.size() > nFullSize ) {
		v.assign( head.begin(), head.end() );
		return false;
	}
	const QWORD nTailStart = nFullSize - tail.size();
	QWORD pos = 0;
	bool bGap = false;
	while ( pos + nLengthSize <= nFullSize ) {
		// length field: in head or in tail
		BYTE ab[4] = {};
		bool bHave = true;
		for ( unsigned i = 0; i < nLengthSize; ++i ) {
			const QWORD q = pos + i;
			if ( q < head.size() )
				ab[i] = head[(size_t)q];
			else if ( q >= nTailStart )
				ab[i] = tail[(size_t)(q - nTailStart)];
			else
				bHave = false;
		}
		if ( !bHave )
			break;
		QWORD nLen = 0;
		for ( unsigned i = 0; i < nLengthSize; ++i )
			nLen = (nLen << 8) | ab[i];
		const QWORD nStart = pos + nLengthSize, nEnd = nStart + nLen;
		if ( nEnd > nFullSize )
			break;
		if ( nEnd <= head.size() ) // completely in head
			v.insert( v.end(), head.begin() + (ptrdiff_t)pos, head.begin() + (ptrdiff_t)nEnd );
		else if ( pos >= nTailStart ) // completely in tail
			v.insert( v.end(), tail.begin() + (ptrdiff_t)(pos - nTailStart), tail.begin() + (ptrdiff_t)(nEnd - nTailStart) );
		else if ( nStart < head.size() ) { // starts in head, cut at the end of head
			const QWORD nPart = head.size() - nStart;
			bGap = true;
			if ( nPart < H26X_MIN_CUT_NAL && !v.empty() ) { // cut within the slice header: useless, skipped like a NAL unit in the gap
				pos = nEnd;
				continue;
			}
			for ( unsigned i = 0; i < nLengthSize; ++i )
				v.push_back( (BYTE)(nPart >> (8 * (nLengthSize - 1 - i))) );
			v.insert( v.end(), head.begin() + (ptrdiff_t)nStart, head.end() );
		} else
			bGap = true; // NAL unit in the gap: skipped
		pos = nEnd;
	}
	if ( pos != nFullSize ) { // the walk did not reach the end: head only
		v.assign( head.begin(), head.end() );
		return false;
	}
	(void)bGap;
	return true;
}

// -------------------------------------------------------------------------------------------------------------------------
// H.26x adapter

class CH26xVideoStream final : public CVideoStream
{
public:
	explicit CH26xVideoStream( EVideo e ) : CVideoStream( e ), m_s( e == EVideo::Avc ? EH26x::Avc : e == EVideo::Hevc ? EH26x::Hevc : EH26x::Vvc ) {}
	bool Config( std::span<const BYTE> rec, CCodecOutput* pOut ) override
	{
		const bool b = m_s.Config( rec, pOut );
		Sync();
		return b;
	}
	VideoFrame Frame( std::span<const BYTE> data, int nContainerKey, CCodecOutput* pTrace, QWORD nFullSize, std::span<const BYTE> tail ) override
	{
		if ( !m_bLength && m_s.NalLengthSize() == 0 && m_e != EVideo::Unknown && !m_bStream ) {
			m_bLength = true;
			const bool bStartCode = data.size() >= 4 && data[0] == 0 && data[1] == 0 && (data[2] == 1 || (data[2] == 0 && data[3] == 1));
			if ( !bStartCode )
				m_s.SetNalLengthSize( 4 );
		}
		bool bComplete = nFullSize == 0 || nFullSize <= data.size();
		H26xFrame h;
		if ( !bComplete && !tail.empty() && m_s.NalLengthSize() > 0 && JoinLengthPrefixed( data, tail, nFullSize, m_s.NalLengthSize(), m_vJoin ) )
			h = m_s.Frame( m_vJoin, nContainerKey, pTrace, true );
		else
			h = m_s.Frame( data, nContainerKey, pTrace, bComplete );
		VideoFrame f;
		f.bPicture = h.bPicture;
		f.bKey = h.bKey;
		f.nPictures = h.nPictures;
		f.nCoded = h.nPictures;
		f.eType = h.cType == 'I' ? EFrameType::I : h.cType == 'P' ? EFrameType::P : h.cType == 'B' ? EFrameType::B : EFrameType::Unknown;
		f.bIncomplete = !bComplete;
		f.bPoc = h.bPoc;
		f.nPoc = h.nPoc;
		f.nPocPeriod = h.nPocPeriod;
		f.nNalType = h.nNalType;
		f.bRef = h.bRef;
		f.bRasl = h.bRasl;
		f.bRadl = h.bRadl;
		f.bIntra = h.bIntra;
		f.nFields = h.nFields;
		f.bCra = h.bCra;
		f.bGdr = h.bGdr;
		f.bRecovery = h.bRecovery;
		Sync();
		return f;
	}
	void Stream( std::span<const BYTE> data ) override { m_bStream = true; m_s.Stream( data ); }
	void StreamEnd() override { m_s.StreamEnd(); Sync(); }
	void Summary( CCodecOutput& out ) const override { m_s.Summary( out ); }
	std::string SummaryLine() const override { return m_s.SummaryLine(); }
	QWORD Samples() const override { return m_s.AccessUnits(); }
	QWORD Pictures() const override { return m_s.Pictures(); }
	bool HasHeader() const override { return m_s.HasSps(); }
private:
	void Sync()
	{
		const H26xInfo& i = m_s.Info();
		m_info.bHeader = i.bSps;
		m_info.nWidth = i.nWidth;
		m_info.nHeight = i.nHeight;
		m_info.nSarW = i.nSarW;
		m_info.nSarH = i.nSarH;
		m_info.nFpsNum = i.nFpsNum;
		m_info.nFpsDen = i.nFpsDen;
		m_info.bFixedFrameRate = i.bFixedFrameRate;
		m_info.nBitDepth = i.nBitDepthLuma;
		m_info.nChroma = i.nChromaFormat;
		m_info.bInterlaced = i.bInterlaced;
		m_info.bColour = i.bColour;
		m_info.nPrimaries = i.nPrimaries;
		m_info.nTransfer = i.nTransfer;
		m_info.nMatrix = i.nMatrix;
		m_info.bFullRange = i.bFullRange;
		if ( i.bSps )
			m_info.sProfile = i.ProfileLevel();
		if ( !m_bKeyName && m_sKeyName != "key frame flag" ) {
			m_bKeyName = true;
			m_s.SetContainerKeyName( m_sKeyName );
		}
	}
	CH26xStream m_s;
	std::vector<BYTE> m_vJoin;
	bool m_bLength = false, m_bStream = false, m_bKeyName = false;
};

std::unique_ptr<CVideoStream> CreateVideoStream( EVideo e )
{
	switch ( e ) {
	case EVideo::Avc: case EVideo::Hevc: case EVideo::Vvc: return std::make_unique<CH26xVideoStream>( e );
	case EVideo::Av1: return CreateAv1Stream( 0 );
	case EVideo::Vp8: return CreateVp8Stream();
	case EVideo::Vp9: return CreateVp9Stream();
	case EVideo::Mpeg1: return CreateMpeg2Stream( true );
	case EVideo::Mpeg2: return CreateMpeg2Stream( false );
	case EVideo::Mpeg4: return CreateMpeg4Stream();
	case EVideo::H263: return CreateH263Stream( false );
	case EVideo::Sorenson: return CreateH263Stream( true );
	case EVideo::MsMpeg4v1: case EVideo::MsMpeg4v2: case EVideo::MsMpeg4v3: case EVideo::Wmv1: case EVideo::Wmv2: return CreateMsVideoStream( e );
	case EVideo::Vc1: return CreateVc1Stream( false );
	case EVideo::Vc1Adv: return CreateVc1Stream( true );
	case EVideo::ProRes: return CreateProResStream();
	case EVideo::Vc3: return CreateVc3Stream();
	case EVideo::Unknown: break;
	}
	return nullptr;
}

} // namespace codec
