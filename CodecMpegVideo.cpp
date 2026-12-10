#include "Helper.h"
#include "CodecMpegVideo.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <iomanip>
#include <map>

// Shared MPEG-1/2, MPEG-4 Part 2, H.263 and MS-MPEG-4/WMV7/8 analysis, see CodecMpegVideo.h
// References: ISO/IEC 11172-2, ISO/IEC 13818-2 (2013), ISO/IEC 14496-2 (2004), ITU-T H.263 (01/2005), ATSC A/53 Part 4
// (GA94 cc_data, bar data), CEA-608, ETSI TS 101 154 (AFD in DTG1 user data), SMPTE 356M (D-10), FFmpeg msmpeg4dec.c,
// wmv2dec.c, flvdec.c (bit layouts of the Microsoft and Sorenson picture headers)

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
static std::string Mbit( QWORD nBps ) { return Fixed( (double)nBps / 1000000.0, nBps % 100000 ? 3 : 1 ) + " Mbit/s"; }

// printable ASCII prefix of user data (at most nMax characters), empty if it is shorter than nMin
static std::string PrintableText( const BYTE* p, size_t n, size_t nMin, size_t nMax )
{
	size_t k = 0;
	while ( k < n && k < nMax && p[k] >= 0x20 && p[k] < 0x7F )
		++k;
	if ( k < nMin )
		return std::string();
	std::string s;
	for ( size_t i = 0; i < k; ++i )
		s += (char)p[i];
	return s;
}

// =========================================================================================================================
// MPEG-1/2 video

static constexpr BYTE SC_PICTURE = 0x00, SC_USER_DATA = 0xB2, SC_SEQUENCE = 0xB3, SC_SEQ_ERROR = 0xB4, SC_EXTENSION = 0xB5, SC_SEQ_END = 0xB7, SC_GOP = 0xB8;

const char* Mpeg2ProfileName( unsigned n )
{
	static constexpr const char* s_a[] = { nullptr, "High", "Spatially Scalable", "SNR Scalable", "Main", "Simple" };
	return n < std::size( s_a ) ? s_a[n] : nullptr;
}

const char* Mpeg2LevelName( unsigned n )
{
	switch ( n ) {
	case 4: return "High";
	case 6: return "High 1440";
	case 8: return "Main";
	case 10: return "Low";
	}
	return nullptr;
}

std::string Mpeg2ProfileLevel( unsigned n )
{
	if ( n & 0x80 ) { // escape: 4:2:2 and multi-view profiles
		switch ( n ) {
		case 0x85: return "4:2:2@Main";
		case 0x82: return "4:2:2@High";
		case 0x8E: return "Multi-view@Low";
		case 0x8D: return "Multi-view@Main";
		case 0x8B: return "Multi-view@High 1440";
		case 0x8A: return "Multi-view@High";
		}
		return "escape 0x" + ToHexString( (BYTE)n ) + " (reserved)";
	}
	const char* sP = Mpeg2ProfileName( (n >> 4) & 7 );
	const char* sL = Mpeg2LevelName( n & 15 );
	return std::string( sP ? sP : "reserved" ) + "@" + (sL ? sL : "reserved");
}

static const char* Mpeg2ExtensionName( unsigned n )
{
	static constexpr const char* s_a[] = { nullptr, "sequence extension", "sequence display extension", "quant matrix extension", "copyright extension",
		"sequence scalable extension", nullptr, "picture display extension", "picture coding extension", "picture spatial scalable extension",
		"picture temporal scalable extension", "camera parameters extension", "ITU-T extension" };
	return n < std::size( s_a ) ? s_a[n] : nullptr;
}

static const char* Mpeg2VideoFormatName( unsigned n )
{
	static constexpr const char* s_a[] = { "component", "PAL", "NTSC", "SECAM", "MAC", "unspecified" };
	return n < std::size( s_a ) ? s_a[n] : nullptr;
}

static const char* Mpeg2ChromaName( unsigned n )
{
	static constexpr const char* s_a[] = { nullptr, "4:2:0", "4:2:2", "4:4:4" };
	return n < std::size( s_a ) ? s_a[n] : nullptr;
}

static const char* Mpeg2StructureName( unsigned n )
{
	static constexpr const char* s_a[] = { nullptr, "top field", "bottom field", "frame" };
	return n < std::size( s_a ) ? s_a[n] : nullptr;
}

static const char* Mpeg2PictureTypeName( unsigned n )
{
	static constexpr const char* s_a[] = { nullptr, "I", "P", "B", "D" };
	return n < std::size( s_a ) ? s_a[n] : nullptr;
}

struct Mpeg2Seq {
	bool bValid = false, bExt = false, bDisplay = false, bColour = false, bIntraQ = false, bNonIntraQ = false, bCpf = false, bLowDelay = false, bProgressive = true;
	unsigned nW = 0, nH = 0, nAspect = 0, nRateCode = 0, nPl = 0, nChroma = 1, nFrN = 0, nFrD = 0;
	DWORD nBitRate = 0, nVbv = 0; // units of 400 bit/s, 16384 bits
	unsigned nVideoFormat = 5, nPrimaries = 2, nTransfer = 2, nMatrix = 2, nDispW = 0, nDispH = 0;
	std::vector<BYTE> vRaw;

	QWORD BitRate() const { return nBitRate == 0x3FFFF ? 0 : (QWORD)nBitRate * 400; } // all ones: variable bit rate (MPEG-1), also written by MPEG-2 VBR encoders
	QWORD VbvBits() const { return (QWORD)nVbv * 16384; }
	bool Fps( QWORD& nNum, QWORD& nDen ) const
	{
		DWORD a = 0, b = 0;
		if ( !Mpeg2FrameRate( nRateCode, a, b ) )
			return false;
		nNum = (QWORD)a * (nFrN + 1);
		nDen = (QWORD)b * (nFrD + 1);
		return true;
	}
	std::string ProfileLevel() const { return bExt ? Mpeg2ProfileLevel( nPl ) : std::string( "MPEG-1" ); }
};

static bool ParseSeqHeader( const BYTE* p, size_t n, Mpeg2Seq& s ) // p behind 00 00 01 B3
{
	CBitReader br( p, n );
	s.nW = br.Bits( 12 );
	s.nH = br.Bits( 12 );
	s.nAspect = br.Bits( 4 );
	s.nRateCode = br.Bits( 4 );
	s.nBitRate = br.Bits( 18 );
	const bool bMarker = br.Bit();
	s.nVbv = br.Bits( 10 );
	s.bCpf = br.Bit();
	s.bIntraQ = br.Bit();
	if ( s.bIntraQ )
		br.Skip( 64 * 8 );
	s.bNonIntraQ = br.Bit();
	if ( s.bNonIntraQ )
		br.Skip( 64 * 8 );
	s.bValid = !br.Overrun();
	s.bExt = s.bDisplay = false;
	s.nFrN = s.nFrD = 0;
	s.bProgressive = true;
	s.vRaw.assign( p, p + std::min<size_t>( n, 8 ) );
	return s.bValid && bMarker;
}

static void SeqHeaderLines( const Mpeg2Seq& s, CCodecOutput& out, bool bMpeg1Hint )
{
	QWORD a = 0, b = 0;
	const bool bFps = s.Fps( a, b );
	const char* sAr = s.bExt || !bMpeg1Hint ? Mpeg2AspectRatioName( s.nAspect ) : Mpeg1PelAspectRatioName( s.nAspect );
	out.Value( 2, "Sequence header: " + Num( s.nW ) + "x" + Num( s.nH ) + ", aspect_ratio_information " + Named( s.nAspect, sAr ) + ", frame_rate_code " + Num( s.nRateCode )
		+ (bFps ? " (" + FormatFrameRate( a, b ) + " fps)" : std::string( " (reserved)" )) + ", bit_rate " + (s.nBitRate == 0x3FFFF ? std::string( "variable (0x3FFFF)" ) : Mbit( (QWORD)s.nBitRate * 400 ))
		+ ", vbv_buffer_size " + Num( s.nVbv ) + " (" + Num( s.VbvBits() ) + " bits)" );
	out.Value( 3, "constrained_parameters_flag " + Flag( s.bCpf ) + ", load_intra_quantiser_matrix " + Flag( s.bIntraQ ) + ", load_non_intra_quantiser_matrix " + Flag( s.bNonIntraQ ) );
}

static bool ParseSeqExt( const BYTE* p, size_t n, Mpeg2Seq& s ) // p behind 00 00 01 B5, extension id 1
{
	CBitReader br( p, n );
	br.Bits( 4 );
	s.nPl = br.Bits( 8 );
	s.bProgressive = br.Bit();
	s.nChroma = br.Bits( 2 );
	const DWORD nHExt = br.Bits( 2 ), nVExt = br.Bits( 2 ), nBrExt = br.Bits( 12 );
	br.Bits( 1 ); // marker
	const DWORD nVbvExt = br.Bits( 8 );
	s.bLowDelay = br.Bit();
	s.nFrN = br.Bits( 2 );
	s.nFrD = br.Bits( 5 );
	if ( br.Overrun() )
		return false;
	s.nW = (s.nW & 0xFFF) | (nHExt << 12);
	s.nH = (s.nH & 0xFFF) | (nVExt << 12);
	s.nBitRate = (s.nBitRate & 0x3FFFF) | (nBrExt << 18);
	s.nVbv = (s.nVbv & 0x3FF) | (nVbvExt << 10);
	s.bExt = true;
	return true;
}

static void SeqExtLines( const Mpeg2Seq& s, CCodecOutput& out )
{
	QWORD a = 0, b = 0;
	s.Fps( a, b );
	out.Value( 2, "Sequence extension: profile_and_level_indication 0x" + ToHexString( (BYTE)s.nPl ) + " (" + Mpeg2ProfileLevel( s.nPl ) + "), "
		+ (s.bProgressive ? "progressive_sequence" : "interlaced (progressive_sequence 0)") + ", chroma_format " + Named( s.nChroma, Mpeg2ChromaName( s.nChroma ) )
		+ ", low_delay " + Flag( s.bLowDelay ) + ((s.nFrN || s.nFrD) ? ", frame_rate_extension " + Num( s.nFrN ) + "/" + Num( s.nFrD ) + " (" + FormatFrameRate( a, b ) + " fps)" : std::string()) );
	out.Value( 3, "With extensions: " + Num( s.nW ) + "x" + Num( s.nH ) + ", bit_rate " + Mbit( s.BitRate() ) + ", vbv_buffer_size " + Num( s.nVbv ) + " (" + Num( s.VbvBits() ) + " bits)" );
}

static bool ParseDisplayExt( const BYTE* p, size_t n, Mpeg2Seq& s )
{
	CBitReader br( p, n );
	br.Bits( 4 );
	s.nVideoFormat = br.Bits( 3 );
	s.bColour = br.Bit();
	if ( s.bColour ) {
		s.nPrimaries = br.Bits( 8 );
		s.nTransfer = br.Bits( 8 );
		s.nMatrix = br.Bits( 8 );
	}
	s.nDispW = br.Bits( 14 );
	br.Bits( 1 );
	s.nDispH = br.Bits( 14 );
	s.bDisplay = !br.Overrun();
	return s.bDisplay;
}

static void DisplayExtLines( const Mpeg2Seq& s, CCodecOutput& out )
{
	out.Value( 2, "Sequence display extension: video_format " + Named( s.nVideoFormat, Mpeg2VideoFormatName( s.nVideoFormat ) ) + ", display size " + Num( s.nDispW ) + "x" + Num( s.nDispH )
		+ (s.bColour ? ", " + ColourDescription( s.nPrimaries, s.nTransfer, s.nMatrix ) : std::string()) );
}

struct Mpeg2Tc { bool bDrop = false; unsigned h = 0, m = 0, s = 0, f = 0; };

static std::string TcText( const Mpeg2Tc& t )
{
	std::stringstream ss;
	ss << std::setfill( '0' ) << std::setw( 2 ) << t.h << ':' << std::setw( 2 ) << t.m << ':' << std::setw( 2 ) << t.s << (t.bDrop ? ';' : ':') << std::setw( 2 ) << t.f;
	return ss.str();
}

static long long TcFrames( const Mpeg2Tc& t, unsigned nNominal )
{
	const long long nMin = (long long)t.h * 60 + t.m;
	long long n = (nMin * 60 + t.s) * nNominal + t.f;
	if ( t.bDrop && (nNominal == 30 || nNominal == 60) ) {
		const long long nDrop = nNominal == 30 ? 2 : 4;
		n -= nDrop * (nMin - nMin / 10);
	}
	return n;
}

static Mpeg2Tc ParseGop( const BYTE* p, size_t n, bool& bClosed, bool& bBroken )
{
	CBitReader br( p, n );
	Mpeg2Tc t;
	t.bDrop = br.Bit();
	t.h = br.Bits( 5 );
	t.m = br.Bits( 6 );
	br.Bits( 1 );
	t.s = br.Bits( 6 );
	t.f = br.Bits( 6 );
	bClosed = br.Bit();
	bBroken = br.Bit();
	return t;
}

// ATSC A/53 / DTG1 / DVD user data
struct Mpeg2UserData {
	QWORD nGa94 = 0, nCc608 = 0, nCc608F2 = 0, nCc708 = 0, nBar = 0, nAfd = 0, nDvdCc = 0, nOther = 0;
	std::map<unsigned, QWORD> mAfd;
	std::string sText608, sBar;
	std::vector<std::string> vStrings;
	BYTE nLast608a = 0, nLast608b = 0;
};

static void Cea608Text( Mpeg2UserData& u, BYTE a, BYTE b )
{
	a &= 0x7F;
	b &= 0x7F;
	if ( u.sText608.size() >= 120 )
		return;
	if ( a >= 0x10 && a <= 0x1F ) { // control codes (sent twice)
		if ( a == u.nLast608a && b == u.nLast608b )
			return;
		u.nLast608a = a;
		u.nLast608b = b;
		if ( !u.sText608.empty() && u.sText608.back() != ' ' )
			u.sText608 += ' ';
		return;
	}
	u.nLast608a = u.nLast608b = 0;
	if ( a >= 0x20 )
		u.sText608 += (char)a;
	if ( b >= 0x20 )
		u.sText608 += (char)b;
}

static std::string ParseUserData( const BYTE* p, size_t n, Mpeg2UserData& u, bool bCount = true )
{
	if ( n >= 5 && BE32( p ) == 0x47413934 ) { // 'GA94'
		++u.nGa94;
		const unsigned nType = p[4];
		if ( nType == 0x03 && n >= 7 ) {
			const unsigned nCount = p[5] & 0x1Fu;
			unsigned n608 = 0, n708 = 0;
			for ( unsigned i = 0; i < nCount && 7 + 3 * (size_t)i + 3 <= n; ++i ) {
				const BYTE* c = p + 7 + 3 * i;
				if ( !(c[0] & 0x04) )
					continue;
				const unsigned t = c[0] & 3u;
				if ( t < 2 ) {
					++n608;
					if ( bCount ) {
						if ( t == 0 ) {
							++u.nCc608;
							Cea608Text( u, c[1], c[2] );
						} else
							++u.nCc608F2;
					}
				} else {
					++n708;
					if ( bCount )
						++u.nCc708;
				}
			}
			return "ATSC A/53 captions (GA94 cc_data): cc_count " + Num( nCount ) + ", CEA-608 " + Num( n608 ) + ", CEA-708 " + Num( n708 ) + ((p[5] & 0x40) ? "" : ", process_cc_data_flag 0");
		}
		if ( nType == 0x06 && n >= 6 ) {
			++u.nBar;
			CBitReader br( p + 5, n - 5 );
			const bool bTop = br.Bit(), bBottom = br.Bit(), bLeft = br.Bit(), bRight = br.Bit();
			br.Bits( 4 );
			std::string s;
			auto Bar = [&]( bool b, const char* sName ) { if ( b ) { br.Bits( 2 ); Append( s, std::string( sName ) + " " + Num( br.Bits( 14 ) ) ); } };
			Bar( bTop, "line_number_end_of_top_bar" );
			Bar( bBottom, "line_number_start_of_bottom_bar" );
			Bar( bLeft, "pixel_number_end_of_left_bar" );
			Bar( bRight, "pixel_number_start_of_right_bar" );
			s = "ATSC bar data: " + (s.empty() ? std::string( "no bars" ) : s);
			if ( u.sBar.empty() )
				u.sBar = s;
			return s;
		}
		return "ATSC GA94 user data, user_data_type_code 0x" + ToHexString( (BYTE)nType );
	}
	if ( n >= 5 && BE32( p ) == 0x44544731 ) { // 'DTG1'
		if ( !(p[4] & 0x40) )
			return "AFD (DTG1): active_format_flag 0";
		if ( n < 6 )
			return "AFD (DTG1): truncated!";
		const unsigned nAfd = p[5] & 0x0Fu;
		++u.nAfd;
		++u.mAfd[nAfd];
		return "AFD (DTG1): active_format " + Named( nAfd, AfdName( nAfd ) );
	}
	if ( n >= 4 && p[0] == 'C' && p[1] == 'C' && p[2] == 0x01 && p[3] == 0xF8 ) {
		++u.nDvdCc;
		return "DVD closed captions ('CC')";
	}
	++u.nOther;
	const std::string s = PrintableText( p, n, 4, 120 );
	if ( !s.empty() ) {
		if ( u.vStrings.size() < 6 && std::find( u.vStrings.begin(), u.vStrings.end(), s ) == u.vStrings.end() )
			u.vStrings.push_back( s );
		return "user data \"" + s + "\"";
	}
	return "user data (" + Num( n ) + " bytes)";
}

// headers of one start code unit into out (sequence header/extensions, GOP, picture header, user data)
static void Mpeg2UnitLines( BYTE nCode, const BYTE* p, size_t n, Mpeg2Seq& seq, CCodecOutput& out, VideoInfo* pInfo, bool bMpeg1Hint )
{
	switch ( nCode ) {
	case SC_SEQUENCE:
		if ( !ParseSeqHeader( p, n, seq ) && !seq.bValid ) {
			out.Alert( ESeverity::Warning, "Sequence header truncated!" );
			break;
		}
		SeqHeaderLines( seq, out, bMpeg1Hint );
		break;
	case SC_EXTENSION: {
		if ( n < 1 )
			break;
		const unsigned nId = p[0] >> 4;
		if ( nId == 1 ) {
			if ( seq.bValid && ParseSeqExt( p, n, seq ) )
				SeqExtLines( seq, out );
		} else if ( nId == 2 ) {
			if ( ParseDisplayExt( p, n, seq ) )
				DisplayExtLines( seq, out );
		} else if ( nId == 8 && n >= 5 ) {
			out.Value( 3, "Picture coding extension: picture_structure " + Named( p[2] & 3u, Mpeg2StructureName( p[2] & 3u ) ) + ", top_field_first " + Flag( (p[3] & 0x80) != 0 )
				+ ", repeat_first_field " + Flag( (p[3] & 0x02) != 0 ) + ", progressive_frame " + Flag( (p[4] & 0x80) != 0 ) + ", intra_dc_precision " + Num( 8 + ((p[2] >> 2) & 3u) ) );
		} else if ( nId == 4 && n >= 3 ) {
			out.Value( 3, "Copyright extension: copyright_flag " + Flag( (p[0] & 0x08) != 0 ) + ", copyright_identifier " + Num( ((p[0] & 7u) << 5) | (p[1] >> 3) ) + ", original_or_copy " + Flag( (p[1] & 4) != 0 ) );
		} else {
			const char* s = Mpeg2ExtensionName( nId );
			out.Value( 3, (s ? std::string( s ) : "reserved extension " + Num( nId )) + " (" + Num( n ) + " bytes)" );
		}
		break; }
	case SC_GOP: {
		bool bClosed = false, bBroken = false;
		const Mpeg2Tc t = ParseGop( p, n, bClosed, bBroken );
		out.Value( 3, "GOP header: time_code " + TcText( t ) + ", closed_gop " + Flag( bClosed ) + ", broken_link " + Flag( bBroken ) );
		break; }
	case SC_PICTURE:
		if ( n >= 2 )
			out.Value( 3, "Picture header: temporal_reference " + Num( ((unsigned)p[0] << 2) | (p[1] >> 6) ) + ", picture_coding_type " + Named( (p[1] >> 3) & 7u, Mpeg2PictureTypeName( (p[1] >> 3) & 7u ) ) );
		break;
	case SC_USER_DATA: {
		Mpeg2UserData u;
		out.Value( 3, ParseUserData( p, n, u, false ) );
		break; }
	default:
		break;
	}
	if ( pInfo && seq.bValid ) {
		pInfo->bHeader = true;
		pInfo->nWidth = seq.nW;
		pInfo->nHeight = seq.nH;
		pInfo->nBitrate = seq.BitRate();
		QWORD a = 0, b = 0;
		if ( seq.Fps( a, b ) ) {
			pInfo->nFpsNum = a;
			pInfo->nFpsDen = b;
		}
		pInfo->nChroma = seq.bExt ? seq.nChroma : 1u;
		pInfo->bInterlaced = seq.bExt && !seq.bProgressive;
		pInfo->sProfile = seq.ProfileLevel();
		pInfo->nProfileLevel = seq.bExt ? seq.nPl : 0u;
		if ( seq.nAspect >= 2 && seq.nAspect <= 4 && (seq.bExt || !bMpeg1Hint) ) {
			static constexpr unsigned s_aDar[5][2] = { { 0, 0 }, { 1, 1 }, { 4, 3 }, { 16, 9 }, { 221, 100 } };
			pInfo->nDarW = s_aDar[seq.nAspect][0];
			pInfo->nDarH = s_aDar[seq.nAspect][1];
		}
		if ( seq.bDisplay && seq.bColour ) {
			pInfo->bColour = true;
			pInfo->nPrimaries = seq.nPrimaries;
			pInfo->nTransfer = seq.nTransfer;
			pInfo->nMatrix = seq.nMatrix;
		}
	}
}

template<typename F> static void ForEachStartCode( const BYTE* p, size_t n, F f )
{
	size_t i = FindStartCode( p, n, 0 );
	while ( i + 4 <= n ) {
		const size_t j = FindStartCode( p, n, i + 4 );
		// zero bytes in front of the next start code stay in the unit: they may be the last bytes of a header (e.g. a
		// sequence extension ending with frame_rate_extension 0), the parsers only read the bits they need
		f( p[i + 3], p + i + 4, j - (i + 4) );
		i = j;
	}
}

bool DecodeMpeg2Headers( std::span<const BYTE> data, CCodecOutput& out, VideoInfo* pInfo )
{
	Mpeg2Seq seq;
	bool bAny = false;
	ForEachStartCode( data.data(), data.size(), [&]( BYTE c, const BYTE* p, size_t n ) {
		if ( c == SC_SEQUENCE || c == SC_EXTENSION || c == SC_GOP || c == SC_PICTURE || c == SC_USER_DATA ) {
			Mpeg2UnitLines( c, p, n, seq, out, pInfo, false );
			bAny = true;
		}
	} );
	if ( !bAny )
		out.Alert( ESeverity::Warning, "No MPEG video sequence header found!" );
	return seq.bValid;
}

// profile/level limits (ISO/IEC 13818-2 Tables 8-11 to 8-15)
struct Mpeg2Limit { unsigned nPl; unsigned nW, nH; unsigned nFps; DWORD nMbps; DWORD nVbv; };
static constexpr Mpeg2Limit s_aLimits[] = {
	{ 0x58, 720, 576, 30, 15, 1835008 },     // SP@ML
	{ 0x4A, 352, 288, 30, 4, 475136 },       // MP@LL
	{ 0x48, 720, 576, 30, 15, 1835008 },     // MP@ML
	{ 0x46, 1440, 1152, 60, 60, 7340032 },   // MP@H-14
	{ 0x44, 1920, 1152, 60, 80, 9781248 },   // MP@HL
	{ 0x85, 720, 608, 30, 50, 9437184 },     // 422P@ML
	{ 0x82, 1920, 1088, 60, 300, 47185920 }, // 422P@HL
	{ 0x3A, 352, 288, 30, 4, 475136 },       // SNR@LL
	{ 0x38, 720, 576, 30, 15, 1835008 },     // SNR@ML
	{ 0x26, 1440, 1152, 60, 60, 7340032 },   // Spatial@H-14
	{ 0x18, 720, 576, 30, 20, 2441216 },     // HP@ML
	{ 0x16, 1440, 1152, 60, 80, 9781248 },   // HP@H-14
	{ 0x14, 1920, 1152, 60, 100, 12222464 }, // HP@HL
};

struct Mpeg2Pic { unsigned nTr = 0, nType = 0, nStructure = 3; bool bTff = false, bRff = false, bProgFrame = true, bExt = false; };

class CMpeg2Stream final : public CVideoStream
{
public:
	explicit CMpeg2Stream( bool bMpeg1 ) : CVideoStream( bMpeg1 ? EVideo::Mpeg1 : EVideo::Mpeg2 ), m_bMpeg1( bMpeg1 ) {}

	bool Config( std::span<const BYTE> rec, CCodecOutput* pOut ) override
	{
		CCodecOutput tmp;
		CCodecOutput& out = pOut ? *pOut : tmp;
		bool bSeq = false;
		ForEachStartCode( rec.data(), rec.size(), [&]( BYTE c, const BYTE* p, size_t n ) {
			if ( c == SC_SEQUENCE || c == SC_EXTENSION || c == SC_USER_DATA || c == SC_GOP ) {
				Mpeg2UnitLines( c, p, n, m_seq, out, &m_info, m_bMpeg1 );
				bSeq |= c == SC_SEQUENCE;
			}
		} );
		if ( m_seq.bValid ) {
			m_bConfigShown = true;
			m_seqFirst = m_seq;
		}
		if ( !bSeq )
			out.Alert( ESeverity::Warning, "No sequence header in the codec private data!" );
		return bSeq;
	}

	VideoFrame Frame( std::span<const BYTE> data, int nContainerKey, CCodecOutput* pTrace, QWORD nFullSize, std::span<const BYTE> ) override
	{
		VideoFrame f;
		f.bIncomplete = nFullSize > data.size();
		const QWORD nSize = nFullSize ? nFullSize : data.size();
		const QWORD nSample = m_st.nSamples;
		std::string sTrace;
		bool bSeqHere = false, bGopHere = false;
		std::vector<Mpeg2Pic> vPics;
		ForEachStartCode( data.data(), data.size(), [&]( BYTE c, const BYTE* p, size_t n ) {
			if ( c >= 0x01 && c <= 0xAF ) {
				++m_nSlices;
				return;
			}
			switch ( c ) {
			case SC_SEQUENCE: {
				bSeqHere = true;
				++m_nSeqHeaders;
				Mpeg2Seq s;
				if ( !ParseSeqHeader( p, n, s ) ) {
					++m_nBadSeq;
					break;
				}
				if ( !m_seq.bValid || m_bConfigShown ) {
					if ( !m_bFirstSeq ) {
						m_bFirstSeq = true;
						if ( !m_bConfigShown ) {
							SeqHeaderLines( s, m_outSeq, m_bMpeg1 );
						} else if ( m_seq.bValid && s.vRaw != m_seq.vRaw )
							++m_nSeqDiffConfig;
					}
					const bool bKeepExt = m_seq.bExt;
					const Mpeg2Seq old = m_seq;
					m_seq = s;
					if ( bKeepExt && m_bConfigShown ) { // the extension of the configuration stays until the next one is seen
						m_seq.bExt = true;
						m_seq.nPl = old.nPl;
						m_seq.bProgressive = old.bProgressive;
						m_seq.nChroma = old.nChroma;
					}
					m_bConfigShown = false;
				} else {
					if ( s.vRaw != m_seq.vRaw && !m_bSeqChangeCounted ) {
						if ( s.nW != (m_seq.nW & 0xFFF) || s.nH != (m_seq.nH & 0xFFF) || s.nAspect != m_seq.nAspect || s.nRateCode != m_seq.nRateCode )
							++m_nSeqChanges;
					}
					const bool bExt = m_seq.bExt;
					const Mpeg2Seq old = m_seq;
					m_seq = s;
					m_seq.bExt = bExt;
					m_seq.nPl = old.nPl;
					m_seq.bProgressive = old.bProgressive;
					m_seq.nChroma = old.nChroma;
					m_seq.bDisplay = old.bDisplay;
					m_seq.bColour = old.bColour;
					m_seq.nPrimaries = old.nPrimaries;
					m_seq.nTransfer = old.nTransfer;
					m_seq.nMatrix = old.nMatrix;
					m_seq.nVideoFormat = old.nVideoFormat;
					m_seq.nDispW = old.nDispW;
					m_seq.nDispH = old.nDispH;
				}
				m_bExpectSeqExt = true;
				break; }
			case SC_EXTENSION: {
				if ( n < 1 )
					break;
				const unsigned nId = p[0] >> 4;
				++m_aExt[nId & 15];
				if ( nId == 1 ) {
					if ( m_seq.bValid ) {
						const bool bWas = m_seq.bExt;
						ParseSeqExt( p, n, m_seq );
						if ( !bWas && m_outSeqExt.Empty() )
							SeqExtLines( m_seq, m_outSeqExt );
					}
					m_bExpectSeqExt = false;
				} else if ( nId == 2 ) {
					if ( ParseDisplayExt( p, n, m_seq ) && m_outDisplay.Empty() )
						DisplayExtLines( m_seq, m_outDisplay );
				} else if ( nId == 8 && n >= 5 && !vPics.empty() ) {
					Mpeg2Pic& pic = vPics.back();
					pic.bExt = true;
					pic.nStructure = p[2] & 3u;
					pic.bTff = (p[3] & 0x80) != 0;
					pic.bRff = (p[3] & 0x02) != 0;
					pic.bProgFrame = (p[4] & 0x80) != 0;
				} else if ( nId == 4 && n >= 3 && m_sCopyright.empty() )
					m_sCopyright = "copyright_flag " + Flag( (p[0] & 0x08) != 0 ) + ", copyright_identifier " + Num( ((p[0] & 7u) << 5) | (p[1] >> 3) ) + ", original_or_copy " + Flag( (p[1] & 4) != 0 );
				break; }
			case SC_GOP: {
				bGopHere = true;
				bool bClosed = false, bBroken = false;
				const Mpeg2Tc t = ParseGop( p, n, bClosed, bBroken );
				GopEnd();
				++m_nGops;
				if ( bClosed )
					++m_nClosedGops;
				if ( bBroken )
					++m_nBrokenLinks;
				if ( t.h || t.m || t.s || t.f )
					m_bTcNonZero = true;
				if ( m_nGops == 1 )
					m_sFirstTc = TcText( t );
				m_sLastTc = TcText( t );
				// continuity: the time code advances by the display frames of the previous GOP
				QWORD a = 0, b = 0;
				const unsigned nNominal = m_seq.Fps( a, b ) && b ? (unsigned)((a + b / 2) / b) : 0u;
				const bool bZero = !(t.h || t.m || t.s || t.f) && !(m_tcLast.h || m_tcLast.m || m_tcLast.s || m_tcLast.f); // time code not set by the encoder
				if ( m_bHaveTc && nNominal && m_nGopFields && !bZero ) {
					const long long d = TcFrames( t, nNominal ) - TcFrames( m_tcLast, nNominal );
					const long long nExpected = (long long)((m_nGopFields + 1) / 2);
					if ( d != nExpected && !(d >= nExpected - 1 && d <= nExpected + 1 && (m_nGopFields & 1)) ) {
						if ( m_nTcErrors++ == 0 )
							m_sTcError = "GOP at sample " + Num( nSample ) + ": " + TcText( m_tcLast ) + " -> " + TcText( t ) + ", " + Num( (QWORD)std::max( 0LL, nExpected ) ) + " frames expected";
					}
				}
				if ( t.bDrop )
					++m_nDropFrame;
				m_tcLast = t;
				m_bHaveTc = true;
				m_nGopFields = 0;
				m_bGopClosed = bClosed;
				m_bGopFirstI = true;
				break; }
			case SC_PICTURE: {
				Mpeg2Pic pic;
				if ( n >= 2 ) {
					pic.nTr = ((unsigned)p[0] << 2) | (p[1] >> 6);
					pic.nType = (p[1] >> 3) & 7u;
				}
				vPics.push_back( pic );
				if ( m_bExpectSeqExt && m_seq.bValid && !m_seq.bExt )
					m_bMpeg1Stream = true;
				m_bExpectSeqExt = false;
				break; }
			case SC_USER_DATA: {
				const std::string s = ParseUserData( p, n, m_ud );
				if ( pTrace )
					Append( sTrace, s );
				break; }
			case SC_SEQ_END: ++m_nSeqEnd; break;
			case SC_SEQ_ERROR: ++m_nSeqError; break;
			default: ++m_nOtherCodes; break;
			}
		} );
		// pictures of the sample
		char cFirst = 0;
		for ( const Mpeg2Pic& pic : vPics ) {
			++f.nPictures;
			++f.nCoded;
			++m_aPicType[pic.nType & 7];
			if ( !f.bPicture ) {
				f.bPicture = true;
				f.eType = pic.nType == 1 ? EFrameType::I : pic.nType == 2 ? EFrameType::P : pic.nType == 3 ? EFrameType::B : pic.nType == 4 ? EFrameType::D : EFrameType::Unknown;
				f.bKey = pic.nType == 1;
				cFirst = 1;
			}
			Picture( pic );
		}
		(void)cFirst;
		if ( f.bKey && m_seq.bValid ) {
			f.nWidth = m_seq.nW;
			f.nHeight = m_seq.nH;
		}
		if ( f.bKey && !bSeqHere && !bGopHere )
			++m_nIWithoutHeaders;
		if ( m_seq.bValid ) {
			m_info.bHeader = true;
			m_info.nWidth = m_seq.nW;
			m_info.nHeight = m_seq.nH;
			QWORD a = 0, b = 0;
			if ( m_seq.Fps( a, b ) ) {
				m_info.nFpsNum = a;
				m_info.nFpsDen = b;
			}
			m_info.nBitrate = m_seq.BitRate();
			m_info.nChroma = m_seq.bExt ? m_seq.nChroma : 1u;
			m_info.bInterlaced = m_seq.bExt && !m_seq.bProgressive;
			m_info.sProfile = m_seq.ProfileLevel();
			m_info.nProfileLevel = m_seq.bExt ? m_seq.nPl : 0u;
		}
		Count( f, nContainerKey, nSize );
		if ( pTrace ) {
			std::string s;
			for ( const Mpeg2Pic& pic : vPics ) {
				const char* t = Mpeg2PictureTypeName( pic.nType );
				Append( s, std::string( t ? t : "?" ) + (pic.nStructure == 1 ? " (top field)" : pic.nStructure == 2 ? " (bottom field)" : "") + (pic.bRff ? " RFF" : "") + " tr " + Num( pic.nTr ), " " );
			}
			pTrace->Value( 3, (bSeqHere ? "sequence header, " : "") + std::string( bGopHere ? "GOP, " : "" ) + (s.empty() ? std::string( "no picture" ) : "pictures: " + s)
				+ (sTrace.empty() ? std::string() : ", " + sTrace) + TraceText( f, nContainerKey ) );
		}
		return f;
	}

	void StreamEnd() override
	{
		CVideoStream::StreamEnd();
		GopEnd();
	}

	void Summary( CCodecOutput& out ) const override
	{
		const_cast<CMpeg2Stream*>( this )->GopEnd(); // the last GOP of a container track
		if ( !m_outSeq.Empty() || !m_outSeqExt.Empty() || !m_outDisplay.Empty() ) {
			out.Begin( 2, "Sequence header (first in the stream)" );
			for ( const CCodecOutput* o : { &m_outSeq, &m_outSeqExt, &m_outDisplay } )
				for ( const auto& l : o->Lines() )
					if ( l.eSeverity == ESeverity::None )
						out.Value( l.nLevel, l.sText );
					else
						out.Alert( l.eSeverity, l.sText );
			out.End();
		}
		if ( !m_sCopyright.empty() )
			out.Value( 3, "Copyright extension: " + m_sCopyright );
		// pictures
		std::string sTypes;
		static constexpr const char* s_aT[] = { "forbidden", "I", "P", "B", "D", "reserved 5", "reserved 6", "reserved 7" };
		for ( unsigned i = 0; i < 8; ++i )
			if ( m_aPicType[i] )
				Append( sTypes, std::string( s_aT[i] ) + " " + Num( m_aPicType[i] ) );
		if ( !sTypes.empty() )
			out.Value( 2, "Pictures: " + Num( m_nFramePics + m_nFieldPics ) + " (" + sTypes + "), frame pictures " + Num( m_nFramePics ) + ", field pictures " + Num( m_nFieldPics ) );
		CommonSummary( out, "I-frames" );
		if ( m_nGops )
			out.Value( 2, "GOP headers: " + Num( m_nGops ) + ", closed " + Num( m_nClosedGops ) + (m_nBrokenLinks ? ", broken_link " + Num( m_nBrokenLinks ) : std::string())
				+ (m_nOpenGops ? ", open GOPs with leading B-pictures " + Num( m_nOpenGops ) : std::string()) + ", time code " + m_sFirstTc + (m_nGops > 1 ? " ... " + m_sLastTc : std::string())
				+ (m_nDropFrame ? " (drop frame)" : "") );
		if ( m_nTcErrors )
			out.Alert( ESeverity::Warning, Num( m_nTcErrors ) + " GOP time code discontinuities (first: " + m_sTcError + ")!" );
		else if ( m_nGops > 1 && !m_bTcNonZero )
			out.Alert( ESeverity::Info, "All GOP time codes are 0." );
		if ( m_nBrokenLinks )
			out.Alert( ESeverity::Info, Num( m_nBrokenLinks ) + " GOPs with broken_link set (B-pictures before the first P are not decodable)." );
		FieldSummary( out );
		UserDataSummary( out );
		if ( m_nSeqHeaders || m_bConfigShown || m_seq.bValid )
			out.Value( 3, "Sequence headers " + Num( m_nSeqHeaders ) + ", slices " + Num( m_nSlices ) + (m_nSeqEnd ? ", sequence end codes " + Num( m_nSeqEnd ) : std::string()) );
		if ( m_nSeqChanges )
			out.Alert( ESeverity::Info, "Sequence header parameters (size, aspect ratio, frame rate) change " + Num( m_nSeqChanges ) + " times." );
		if ( m_nSeqDiffConfig )
			out.Alert( ESeverity::Warning, "Sequence header in the stream differs from the codec private data!" );
		if ( m_nBadSeq )
			out.Alert( ESeverity::Warning, Num( m_nBadSeq ) + " truncated or invalid sequence headers!" );
		if ( m_nSeqError )
			out.Alert( ESeverity::Warning, Num( m_nSeqError ) + " sequence_error_codes!" );
		if ( m_aPicType[0] || m_aPicType[5] || m_aPicType[6] || m_aPicType[7] )
			out.Alert( ESeverity::Warning, "Pictures with a forbidden/reserved picture_coding_type!" );
		if ( m_nIWithoutHeaders && m_nGops == 0 && m_nSeqHeaders == 0 && m_st.nSamples > 1 )
			out.Alert( ESeverity::Info, "No sequence header or GOP header in the samples (random access needs the codec private data)." );
		if ( m_bMpeg1Stream && m_e == EVideo::Mpeg2 )
			out.Alert( ESeverity::Info, "No sequence extension: the stream is MPEG-1 video." );
		if ( m_seq.bExt && m_e == EVideo::Mpeg1 )
			out.Alert( ESeverity::Info, "Sequence extension present: the stream is MPEG-2 video." );
		Checks( out );
	}

	std::string SummaryLine() const override
	{
		std::string s = m_info.Short();
		if ( m_st.nSamples > m_st.nNoPicture )
			Append( s, FramesText() );
		if ( !m_sPulldown.empty() )
			Append( s, m_sPulldown );
		return s;
	}

private:
	// display order bookkeeping of one GOP (temporal_reference) for the field parity / cadence check
	struct DispPic { unsigned nTr; bool bTff, bRff, bProg; };

	void Picture( const Mpeg2Pic& pic )
	{
		const bool bField = pic.bExt && pic.nStructure != 3;
		const bool bProgSeq = !m_seq.bExt || m_seq.bProgressive;
		if ( bField ) {
			++m_nFieldPics;
			++m_nGopFields;
			if ( m_bSecondField ) {
				m_bSecondField = false;
				return;
			}
			m_bSecondField = true;
			++m_nFieldPairs;
			if ( pic.nStructure == 1 )
				++m_nTff;
			else
				++m_nBff;
			if ( m_vGop.size() < 4096 )
				m_vGop.push_back( { pic.nTr, pic.nStructure == 1, false, false } );
			return;
		}
		m_bSecondField = false;
		++m_nFramePics;
		if ( !pic.bExt ) { // MPEG-1
			m_nGopFields += 2;
			return;
		}
		if ( bProgSeq ) {
			m_nGopFields += 2 * (1 + (pic.bRff ? (pic.bTff ? 2u : 1u) : 0u));
			if ( pic.bRff )
				++m_nFrameRepeat;
			return;
		}
		m_nGopFields += 2 + (pic.bRff ? 1u : 0u);
		if ( pic.bTff )
			++m_nTff;
		else
			++m_nBff;
		if ( pic.bRff )
			++m_nRff;
		if ( pic.bProgFrame )
			++m_nProgFrames;
		else
			++m_nIntFrames;
		if ( m_bGopFirstI && pic.nType == 1 ) {
			m_bGopFirstI = false;
			m_nGopITr = pic.nTr;
		} else if ( pic.nType == 3 && !m_bGopFirstI && pic.nTr < m_nGopITr && !m_bGopClosed )
			m_bGopOpen = true;
		if ( m_vGop.size() < 4096 )
			m_vGop.push_back( { pic.nTr, pic.bTff, pic.bRff, pic.bProgFrame } );
	}

	void GopEnd()
	{
		if ( m_bGopOpen )
			++m_nOpenGops;
		m_bGopOpen = false;
		if ( m_vGop.empty() )
			return;
		std::stable_sort( m_vGop.begin(), m_vGop.end(), []( const DispPic& a, const DispPic& b ) { return a.nTr < b.nTr; } );
		for ( const DispPic& d : m_vGop ) {
			if ( m_bHaveLast ) {
				const bool bExpectTff = m_last.bTff != m_last.bRff;
				if ( d.bTff != bExpectTff ) {
					if ( m_nParityBreaks++ == 0 )
						m_nFirstBreakFrame = m_nDispFrames;
				}
			}
			// cadence: RFF pattern in display order
			if ( m_sCadence.size() < 24 )
				m_sCadence += d.bRff ? (d.bTff ? 'T' : 'B') : (d.bTff ? 't' : 'b');
			m_last = d;
			m_bHaveLast = true;
			++m_nDispFrames;
		}
		m_vGop.clear();
		// pulldown classification (once enough frames are known)
		const QWORD nFrames = m_nTff + m_nBff;
		if ( nFrames >= 10 ) {
			const double fRff = (double)m_nRff / (double)nFrames;
			if ( fRff > 0.4 && fRff < 0.6 )
				m_sPulldown = "3:2 pulldown (soft telecine)";
			else if ( m_nRff == 0 )
				m_sPulldown.clear();
			else
				m_sPulldown = "irregular repeat_first_field";
		}
	}

	void FieldSummary( CCodecOutput& out ) const
	{
		if ( !m_seq.bExt && m_nFieldPics == 0 )
			return;
		const QWORD nFrames = m_nTff + m_nBff;
		if ( m_seq.bExt && m_seq.bProgressive ) {
			out.Value( 2, "Fields: progressive_sequence" + (m_nFrameRepeat ? ", " + Num( m_nFrameRepeat ) + " frames with frame repetition (repeat_first_field)" : std::string()) );
			return;
		}
		if ( !nFrames )
			return;
		std::string s = "Fields: interlaced sequence, " + (m_nTff && m_nBff ? "mixed field order (TFF " + Num( m_nTff ) + ", BFF " + Num( m_nBff ) + ")"
			: m_nTff ? std::string( "top field first" ) : std::string( "bottom field first" ));
		if ( m_nFramePics )
			s += ", progressive_frame " + Num( m_nProgFrames ) + ", interlaced frames " + Num( m_nIntFrames );
		if ( m_nFieldPairs )
			s += ", field pairs " + Num( m_nFieldPairs );
		if ( m_nRff )
			s += ", repeat_first_field " + Num( m_nRff );
		out.Value( 2, s );
		if ( !m_sCadence.empty() && m_nRff )
			out.Value( 3, "Field flags in display order (T/B: TFF/BFF with RFF, t/b: without): " + m_sCadence + (m_nDispFrames > 24 ? " ..." : "") );
		const double fRff = (double)m_nRff / (double)nFrames;
		QWORD a = 0, b = 0;
		const bool bFps = m_seq.Fps( a, b ) && b;
		if ( fRff > 0.4 && fRff < 0.6 ) {
			std::string t = "3:2 pulldown (soft telecine): " + Num( m_nRff ) + " of " + Num( nFrames ) + " frames repeat a field";
			if ( bFps )
				t += ", coded " + FormatFrameRate( a * 4, b * 5 ) + " fps, displayed " + FormatFrameRate( a, b ) + " fps";
			if ( m_nIntFrames > m_nProgFrames / 10 )
				t += ", " + Num( m_nIntFrames ) + " interlaced frames (mixed film/video)";
			out.Value( 2, t );
		} else if ( m_nRff )
			out.Alert( ESeverity::Info, "repeat_first_field set on " + Num( m_nRff ) + " of " + Num( nFrames ) + " frames (no regular 3:2 cadence)." );
		if ( m_nProgFrames && m_nIntFrames && !(fRff > 0.4 && fRff < 0.6) )
			out.Value( 2, "Mixed progressive (" + Num( m_nProgFrames ) + ") and interlaced (" + Num( m_nIntFrames ) + ") frames" );
		if ( m_nParityBreaks )
			out.Alert( m_nRff ? ESeverity::Warning : ESeverity::Info, Num( m_nParityBreaks ) + " field parity breaks in display order (first after display frame " + Num( m_nFirstBreakFrame ) + ")"
				+ (m_nRff ? ": broken pulldown cadence!" : ".") );
	}

	void UserDataSummary( CCodecOutput& out ) const
	{
		const Mpeg2UserData& u = m_ud;
		if ( u.nGa94 && (u.nCc608 || u.nCc608F2 || u.nCc708) ) {
			out.Value( 2, "Closed captions (ATSC A/53 GA94): CEA-608 field 1 " + Num( u.nCc608 ) + ", field 2 " + Num( u.nCc608F2 ) + ", CEA-708 (DTVCC) " + Num( u.nCc708 ) + " byte pairs" );
			std::string t = u.sText608;
			while ( !t.empty() && t.back() == ' ' )
				t.pop_back();
			if ( !t.empty() )
				out.Value( 3, "CEA-608 text (field 1, first characters): \"" + t + "\"" );
		} else if ( u.nGa94 )
			out.Value( 2, "ATSC GA94 user data: " + Num( u.nGa94 ) );
		if ( u.nAfd ) {
			std::string s;
			for ( const auto& [a, c] : u.mAfd )
				Append( s, Named( a, AfdName( a ) ) + " x" + Num( c ) );
			out.Value( 2, "Active format description (DTG1): " + s );
		}
		if ( u.nBar )
			out.Value( 2, "Bar data: " + Num( u.nBar ) + " (first: " + u.sBar + ")" );
		if ( u.nDvdCc )
			out.Value( 2, "DVD closed captions ('CC' user data): " + Num( u.nDvdCc ) );
		if ( !u.vStrings.empty() ) {
			std::string s;
			for ( const std::string& t : u.vStrings )
				Append( s, "\"" + t + "\"" );
			out.Value( 2, "User data strings: " + s );
		}
	}

	void Checks( CCodecOutput& out ) const
	{
		if ( !m_seq.bValid )
			return;
		const Mpeg2Seq& s = m_seq;
		QWORD a = 0, b = 0;
		const bool bFps = s.Fps( a, b ) && b;
		const double fFps = bFps ? (double)a / (double)b : 0.0;
		const QWORD nBps = s.BitRate();
		if ( !s.bExt ) {
			if ( s.bCpf && (s.nW > 768 || s.nH > 576 || ((s.nW + 15) / 16) * ((s.nH + 15) / 16) > 396 || nBps > 1856000 || s.nVbv > 20) )
				out.Alert( ESeverity::Warning, "constrained_parameters_flag set, but the parameters exceed the MPEG-1 constrained parameters!" );
			if ( s.nW == 352 && (s.nH == 288 || s.nH == 240) && nBps && nBps <= 1150000 + 50000 )
				out.Value( 2, "Parameters of Video CD (VCD) MPEG-1 video" );
			return;
		}
		const Mpeg2Limit* pL = nullptr;
		for ( const Mpeg2Limit& l : s_aLimits )
			if ( l.nPl == s.nPl )
				pL = &l;
		if ( pL ) {
			const std::string sPl = Mpeg2ProfileLevel( s.nPl );
			if ( s.nW > pL->nW || s.nH > pL->nH )
				out.Alert( ESeverity::Warning, "Size " + Num( s.nW ) + "x" + Num( s.nH ) + " exceeds the limit of " + sPl + " (" + Num( pL->nW ) + "x" + Num( pL->nH ) + ")!" );
			if ( fFps > pL->nFps + 0.01 )
				out.Alert( ESeverity::Warning, "Frame rate " + FormatFrameRate( fFps ) + " exceeds the limit of " + sPl + " (" + Num( pL->nFps ) + ")!" );
			if ( nBps > (QWORD)pL->nMbps * 1000000 )
				out.Alert( ESeverity::Warning, "bit_rate " + Mbit( nBps ) + " exceeds the limit of " + sPl + " (" + Num( pL->nMbps ) + " Mbit/s)!" );
			if ( s.VbvBits() > pL->nVbv )
				out.Alert( ESeverity::Warning, "vbv_buffer_size " + Num( s.VbvBits() ) + " bits exceeds the limit of " + sPl + " (" + Num( pL->nVbv ) + " bits)!" );
		} else if ( (s.nPl & 0x80) == 0 && (Mpeg2ProfileName( (s.nPl >> 4) & 7 ) == nullptr || Mpeg2LevelName( s.nPl & 15 ) == nullptr) )
			out.Alert( ESeverity::Warning, "Reserved profile_and_level_indication 0x" + ToHexString( (BYTE)s.nPl ) + "!" );
		if ( nBps && s.VbvBits() ) {
			const double fBuf = (double)s.VbvBits() / (double)nBps;
			out.Value( 3, "VBV buffer: " + Num( s.VbvBits() ) + " bits = " + Fixed( fBuf * 1000.0, 0 ) + " ms at bit_rate" );
			if ( fBuf > 10.0 )
				out.Alert( ESeverity::Info, "VBV buffer holds more than 10 s at the signalled bit_rate (bit_rate too low?)." );
		}
		if ( s.nChroma == 0 )
			out.Alert( ESeverity::Warning, "Reserved chroma_format 0!" );
		if ( s.nChroma == 2 && (s.nPl & 0xF0) != 0x80 && (s.nPl & 0x70) != 0x10 )
			out.Alert( ESeverity::Warning, "4:2:2 chroma outside the 4:2:2/High profile!" );
		Flavour( out, fFps, nBps );
	}

	void Flavour( CCodecOutput& out, double fFps, QWORD nBps ) const
	{
		const Mpeg2Seq& s = m_seq;
		const QWORD nFrames = m_st.nSamples - m_st.nNoPicture;
		const bool bIntraOnly = nFrames > 1 && m_aPicType[2] == 0 && m_aPicType[3] == 0 && m_aPicType[1] > 0;
		const double fMbps = (double)nBps / 1000000.0;
		auto Near = []( double f, double t ) { return f > t * 0.9 && f < t * 1.06; };
		std::string sHint;
		if ( s.nPl == 0x85 && s.nW == 720 && (s.nH == 608 || s.nH == 512) && bIntraOnly ) {
			const int nRate = Near( fMbps, 50 ) ? 50 : Near( fMbps, 40 ) ? 40 : Near( fMbps, 30 ) ? 30 : 0;
			sHint = "D-10 (IMX" + (nRate ? " " + Num( (QWORD)nRate ) : std::string()) + "): 422P@ML, I-frames only, 720x" + Num( s.nH ) + (nRate ? std::string() : ", unusual bit rate " + Mbit( nBps ));
		} else if ( s.nPl == 0x82 && s.nW == 1920 && (s.nH == 1080 || s.nH == 1088) && !bIntraOnly && Near( fMbps, 50 ) )
			sHint = "XDCAM HD422 (422P@HL long GOP, 50 Mbit/s)";
		else if ( (s.nPl == 0x44 || s.nPl == 0x46) && s.nW == 1440 && (s.nH == 1080 || s.nH == 1088) && !bIntraOnly ) {
			if ( Near( fMbps, 25 ) && s.nPl == 0x46 )
				sHint = "HDV 1080 (MP@H-14, 1440x1080, 25 Mbit/s) or XDCAM HD 25";
			else if ( Near( fMbps, 35 ) || Near( fMbps, 18 ) )
				sHint = "XDCAM HD (" + Mbit( nBps ) + ", 1440x1080 long GOP)";
		} else if ( s.nPl == 0x44 && s.nW == 1920 && (s.nH == 1080 || s.nH == 1088) && Near( fMbps, 35 ) && !bIntraOnly )
			sHint = "XDCAM EX (MP@HL, 1920x1080, 35 Mbit/s)";
		else if ( s.nPl == 0x46 && s.nW == 1280 && s.nH == 720 && fMbps > 18.0 && fMbps < 21.0 )
			sHint = "HDV 720p (MP@H-14, 1280x720, 19.7 Mbit/s)";
		else if ( (s.nPl & 0x8F) == 0x08 && (s.nW == 720 || s.nW == 704 || s.nW == 352) && (s.nH == 480 || s.nH == 576 || s.nH == 240 || s.nH == 288) ) {
			const bool bNtsc = s.nH == 480 || s.nH == 240, bRate = bNtsc ? (fFps > 29.9 && fFps < 30.0) || (fFps > 23.9 && fFps < 24.0) : fFps == 25.0;
			if ( bRate && nBps <= 9800000 )
				sHint = "DVD-Video compatible (MP@ML, " + Num( s.nW ) + "x" + Num( s.nH ) + ", <= 9.8 Mbit/s)";
			else if ( nBps > 9800000 && bRate )
				sHint = "DVD sized MP@ML, but bit_rate " + Mbit( nBps ) + " exceeds the DVD-Video maximum of 9.8 Mbit/s";
		}
		if ( !sHint.empty() )
			out.Value( 2, "Format hint: " + sHint );
	}

	bool IsAuStart( const BYTE* p, size_t, bool bPictureSeen ) const override
	{
		const BYTE c = p[3];
		if ( c == SC_SEQUENCE || c == SC_GOP )
			return bPictureSeen;
		if ( c != SC_PICTURE || !bPictureSeen )
			return false;
		// a second field belongs to the access unit of the first one
		unsigned nFields = 0;
		bool bInPic = false;
		const size_t nEnd = (size_t)(p - m_vAu.data());
		ForEachStartCode( m_vAu.data(), nEnd, [&]( BYTE k, const BYTE* q, size_t n ) {
			if ( k == SC_PICTURE )
				bInPic = true;
			else if ( k == SC_EXTENSION && bInPic && n >= 3 && (q[0] >> 4) == 8 ) {
				bInPic = false;
				if ( (q[2] & 3u) != 3 )
					++nFields;
			}
		} );
		return (nFields & 1) == 0;
	}
	bool IsPictureStart( const BYTE* p, size_t ) const override { return p[3] == SC_PICTURE; }

	bool m_bMpeg1, m_bConfigShown = false, m_bFirstSeq = false, m_bExpectSeqExt = false, m_bMpeg1Stream = false, m_bSeqChangeCounted = false;
	Mpeg2Seq m_seq, m_seqFirst;
	CCodecOutput m_outSeq, m_outSeqExt, m_outDisplay;
	std::string m_sCopyright, m_sFirstTc, m_sLastTc, m_sTcError, m_sCadence, m_sPulldown;
	Mpeg2UserData m_ud;
	QWORD m_aPicType[8] = {}, m_aExt[16] = {};
	QWORD m_nSlices = 0, m_nSeqHeaders = 0, m_nSeqChanges = 0, m_nSeqDiffConfig = 0, m_nBadSeq = 0, m_nSeqEnd = 0, m_nSeqError = 0, m_nOtherCodes = 0, m_nIWithoutHeaders = 0;
	QWORD m_nGops = 0, m_nClosedGops = 0, m_nBrokenLinks = 0, m_nOpenGops = 0, m_nDropFrame = 0, m_nTcErrors = 0, m_nGopFields = 0;
	QWORD m_nFramePics = 0, m_nFieldPics = 0, m_nFieldPairs = 0, m_nTff = 0, m_nBff = 0, m_nRff = 0, m_nProgFrames = 0, m_nIntFrames = 0, m_nFrameRepeat = 0;
	QWORD m_nParityBreaks = 0, m_nFirstBreakFrame = 0, m_nDispFrames = 0;
	Mpeg2Tc m_tcLast;
	bool m_bHaveTc = false, m_bTcNonZero = false, m_bSecondField = false, m_bGopClosed = false, m_bGopFirstI = false, m_bGopOpen = false, m_bHaveLast = false;
	unsigned m_nGopITr = 0;
	std::vector<DispPic> m_vGop;
	DispPic m_last = {};
};

std::unique_ptr<CVideoStream> CreateMpeg2Stream( bool bMpeg1 )
{
	return std::make_unique<CMpeg2Stream>( bMpeg1 );
}

// =========================================================================================================================
// MPEG-4 Part 2 (Visual)

static constexpr BYTE SC4_VOS = 0xB0, SC4_USER_DATA = 0xB2, SC4_GOV = 0xB3, SC4_VO = 0xB5, SC4_VOP = 0xB6;

const char* Mpeg4VisualProfileName( unsigned n )
{
	struct Entry { BYTE n; const char* s; };
	static constexpr Entry s_a[] = {
		{ 0x01, "Simple@L1" }, { 0x02, "Simple@L2" }, { 0x03, "Simple@L3" }, { 0x04, "Simple@L4a" }, { 0x05, "Simple@L5" }, { 0x06, "Simple@L6" },
		{ 0x08, "Simple@L0" }, { 0x09, "Simple@L0b" }, { 0x10, "Simple Scalable@L0" }, { 0x11, "Simple Scalable@L1" }, { 0x12, "Simple Scalable@L2" },
		{ 0x21, "Core@L1" }, { 0x22, "Core@L2" }, { 0x32, "Main@L2" }, { 0x33, "Main@L3" }, { 0x34, "Main@L4" }, { 0x42, "N-bit@L2" },
		{ 0x51, "Scalable Texture@L1" }, { 0x61, "Simple Face Animation@L1" }, { 0x62, "Simple Face Animation@L2" }, { 0x63, "Simple FBA@L1" },
		{ 0x64, "Simple FBA@L2" }, { 0x71, "Basic Animated Texture@L1" }, { 0x72, "Basic Animated Texture@L2" }, { 0x81, "Hybrid@L1" }, { 0x82, "Hybrid@L2" },
		{ 0x91, "Advanced Real Time Simple@L1" }, { 0x92, "Advanced Real Time Simple@L2" }, { 0x93, "Advanced Real Time Simple@L3" }, { 0x94, "Advanced Real Time Simple@L4" },
		{ 0xA1, "Core Scalable@L1" }, { 0xA2, "Core Scalable@L2" }, { 0xA3, "Core Scalable@L3" }, { 0xB1, "Advanced Coding Efficiency@L1" },
		{ 0xB2, "Advanced Coding Efficiency@L2" }, { 0xB3, "Advanced Coding Efficiency@L3" }, { 0xB4, "Advanced Coding Efficiency@L4" }, { 0xC1, "Advanced Core@L1" },
		{ 0xC2, "Advanced Core@L2" }, { 0xD1, "Advanced Scalable Texture@L1" }, { 0xD2, "Advanced Scalable Texture@L2" }, { 0xD3, "Advanced Scalable Texture@L3" },
		{ 0xE1, "Simple Studio@L1" }, { 0xE2, "Simple Studio@L2" }, { 0xE3, "Simple Studio@L3" }, { 0xE4, "Simple Studio@L4" }, { 0xE5, "Core Studio@L1" },
		{ 0xE6, "Core Studio@L2" }, { 0xE7, "Core Studio@L3" }, { 0xE8, "Core Studio@L4" }, { 0xF0, "Advanced Simple@L0" }, { 0xF1, "Advanced Simple@L1" },
		{ 0xF2, "Advanced Simple@L2" }, { 0xF3, "Advanced Simple@L3" }, { 0xF4, "Advanced Simple@L4" }, { 0xF5, "Advanced Simple@L5" }, { 0xF7, "Advanced Simple@L3b" },
		{ 0xF8, "Fine Granularity Scalable@L0" }, { 0xF9, "Fine Granularity Scalable@L1" }, { 0xFA, "Fine Granularity Scalable@L2" }, { 0xFB, "Fine Granularity Scalable@L3" },
		{ 0xFC, "Fine Granularity Scalable@L4" }, { 0xFD, "Fine Granularity Scalable@L5" },
	};
	for ( const Entry& e : s_a )
		if ( e.n == n )
			return e.s;
	return nullptr;
}

const char* Mpeg4VideoObjectTypeName( unsigned n )
{
	static constexpr const char* s_a[] = { nullptr, "Simple", "Simple Scalable", "Core", "Main", "N-bit", "Basic Anim. 2D Texture", "Anim. 2D Mesh",
		"Simple Face", "Still Scalable Texture", "Advanced Real Time Simple", "Core Scalable", "Advanced Coding Efficiency", "Advanced Scalable Texture",
		"Simple FBA", "Simple Studio", "Core Studio", "Advanced Simple", "Fine Granularity Scalable" };
	return n < std::size( s_a ) ? s_a[n] : nullptr;
}

static const char* Mpeg4AspectName( unsigned n )
{
	static constexpr const char* s_a[] = { "forbidden", "1:1", "12:11 (625-type 4:3)", "10:11 (525-type 4:3)", "16:11 (625-type 16:9)", "40:33 (525-type 16:9)" };
	return n < std::size( s_a ) ? s_a[n] : n == 15 ? "extended PAR" : "reserved";
}

struct Mpeg4Vol {
	bool bValid = false, bInterlaced = false, bFixedRate = false, bLowDelay = false, bVbv = false, bQuarterPel = false, bObmcDisable = true, bQuantType = false;
	bool bIntraMatrix = false, bNonIntraMatrix = false, bNewPred = false, bReducedRes = false, bDataPartitioned = false, bRvlc = false, bResyncDisable = false, bComplexity = false, bScalability = false;
	bool bNot8Bit = false, bColour = false;
	unsigned nObjectType = 0, nVerId = 1, nAspect = 1, nParW = 0, nParH = 0, nChroma = 1, nShape = 0, nTimeIncRes = 0, nTimeIncBits = 1, nFixedInc = 0, nW = 0, nH = 0, nSprite = 0;
	unsigned nSpriteWarpPoints = 0, nQuantPrecision = 5, nBitsPerPixel = 8;
	DWORD nVbvBitrate = 0, nVbvBuffer = 0;
	bool bParsedToEnd = false;
};

static Mpeg4Vol ParseVol( const BYTE* p, size_t n ) // p behind 00 00 01 2x
{
	Mpeg4Vol v;
	CBitReader br( p, n );
	br.Bits( 1 ); // random_accessible_vol
	v.nObjectType = br.Bits( 8 );
	if ( br.Bit() ) { // is_object_layer_identifier
		v.nVerId = br.Bits( 4 );
		br.Bits( 3 ); // video_object_layer_priority
	}
	v.nAspect = br.Bits( 4 );
	if ( v.nAspect == 15 ) {
		v.nParW = br.Bits( 8 );
		v.nParH = br.Bits( 8 );
	}
	if ( br.Bit() ) { // vol_control_parameters
		v.nChroma = br.Bits( 2 );
		v.bLowDelay = br.Bit();
		v.bVbv = br.Bit();
		if ( v.bVbv ) {
			const DWORD a = br.Bits( 15 );
			br.Bits( 1 );
			const DWORD b = br.Bits( 15 );
			br.Bits( 1 );
			v.nVbvBitrate = (a << 15) | b; // units of 400 bit/s
			const DWORD c = br.Bits( 15 );
			br.Bits( 1 );
			const DWORD d = br.Bits( 3 );
			v.nVbvBuffer = (c << 3) | d; // units of 16384 bits
			br.Bits( 11 );
			br.Bits( 1 );
			br.Bits( 15 );
			br.Bits( 1 );
		}
	}
	v.nShape = br.Bits( 2 );
	if ( v.nShape == 3 && v.nVerId != 1 )
		br.Bits( 4 ); // video_object_layer_shape_extension
	br.Bits( 1 );
	v.nTimeIncRes = br.Bits( 16 );
	br.Bits( 1 );
	v.nTimeIncBits = 1;
	while ( v.nTimeIncBits < 16 && (1u << v.nTimeIncBits) < v.nTimeIncRes )
		++v.nTimeIncBits;
	v.bFixedRate = br.Bit();
	if ( v.bFixedRate )
		v.nFixedInc = br.Bits( (int)v.nTimeIncBits );
	v.bValid = !br.Overrun() && v.nTimeIncRes > 0;
	if ( v.nShape == 2 ) // binary only: no further texture fields decoded
		return v;
	if ( v.nShape == 0 ) {
		br.Bits( 1 );
		v.nW = br.Bits( 13 );
		br.Bits( 1 );
		v.nH = br.Bits( 13 );
		br.Bits( 1 );
	}
	v.bInterlaced = br.Bit();
	v.bObmcDisable = br.Bit();
	v.nSprite = br.Bits( v.nVerId == 1 ? 1 : 2 );
	if ( v.nSprite == 1 || v.nSprite == 2 ) { // static sprite / GMC
		if ( v.nSprite != 2 )
			br.Skip( 4 * 14 ); // sprite_width/height/left/top with markers
		v.nSpriteWarpPoints = br.Bits( 6 );
		br.Bits( 2 ); // sprite_warping_accuracy
		br.Bits( 1 ); // sprite_brightness_change
		if ( v.nSprite != 2 )
			br.Bits( 1 ); // low_latency_sprite_enable
	}
	if ( v.nVerId != 1 && v.nShape != 0 )
		br.Bits( 1 ); // sadct_disable
	v.bNot8Bit = br.Bit();
	if ( v.bNot8Bit ) {
		v.nQuantPrecision = br.Bits( 4 );
		v.nBitsPerPixel = br.Bits( 4 );
	}
	if ( v.nShape == 3 )
		br.Bits( 3 ); // no_gray_quant_update, composition_method, linear_composition
	v.bQuantType = br.Bit();
	if ( v.bQuantType ) {
		for ( int k = 0; k < 2; ++k ) {
			if ( br.Bit() ) { // load_intra_quant_mat / load_nonintra_quant_mat
				(k == 0 ? v.bIntraMatrix : v.bNonIntraMatrix) = true;
				for ( int i = 0; i < 64; ++i )
					if ( br.Bits( 8 ) == 0 )
						break;
			}
		}
		if ( v.nShape == 3 ) // grayscale matrices not decoded
			return v;
	}
	if ( v.nVerId != 1 )
		v.bQuarterPel = br.Bit();
	v.bComplexity = !br.Bit(); // complexity_estimation_disable
	if ( v.bComplexity ) // define_vop_complexity_estimation_header() not decoded
		return v;
	v.bResyncDisable = br.Bit();
	v.bDataPartitioned = br.Bit();
	if ( v.bDataPartitioned )
		v.bRvlc = br.Bit();
	if ( v.nVerId != 1 ) {
		v.bNewPred = br.Bit();
		if ( v.bNewPred )
			br.Bits( 3 ); // requested_upstream_message_type, newpred_segment_type
		v.bReducedRes = br.Bit();
	}
	v.bScalability = br.Bit();
	v.bParsedToEnd = !br.Overrun();
	return v;
}

static void VolLines( const Mpeg4Vol& v, CCodecOutput& out )
{
	std::string s = "Video object layer: video_object_type_indication " + Named( v.nObjectType, Mpeg4VideoObjectTypeName( v.nObjectType ) ) + ", verid " + Num( v.nVerId );
	if ( v.nShape == 0 )
		s += ", " + Num( v.nW ) + "x" + Num( v.nH ) + (v.bInterlaced ? " interlaced" : " progressive");
	else
		s += ", shape " + Num( v.nShape ) + (v.nShape == 1 ? " (binary)" : v.nShape == 2 ? " (binary only)" : " (grayscale)");
	out.Value( 2, s );
	std::string a = "aspect_ratio_info " + Named( v.nAspect, Mpeg4AspectName( v.nAspect ) );
	if ( v.nAspect == 15 )
		a += " " + Num( v.nParW ) + ":" + Num( v.nParH );
	a += ", vop_time_increment_resolution " + Num( v.nTimeIncRes ) + " (" + Num( v.nTimeIncBits ) + " bits)";
	if ( v.bFixedRate && v.nFixedInc )
		a += ", fixed_vop_rate " + FormatFrameRate( v.nTimeIncRes, v.nFixedInc ) + " fps";
	out.Value( 2, a );
	out.Value( 3, "chroma_format " + Num( v.nChroma ) + ", low_delay " + Flag( v.bLowDelay ) + (v.bVbv ? ", vbv bit_rate " + Mbit( (QWORD)v.nVbvBitrate * 400 ) + ", vbv_buffer_size " + Num( (QWORD)v.nVbvBuffer * 16384 ) + " bits" : std::string()) );
	std::string t = "obmc_disable " + Flag( v.bObmcDisable ) + ", sprite_enable " + Num( v.nSprite ) + (v.nSprite == 1 ? " (static)" : v.nSprite == 2 ? " (GMC, " + Num( v.nSpriteWarpPoints ) + " warping points)" : std::string());
	if ( v.bNot8Bit )
		t += ", quant_precision " + Num( v.nQuantPrecision ) + ", bits_per_pixel " + Num( v.nBitsPerPixel );
	t += ", quant_type " + std::string( v.bQuantType ? "MPEG" : "H.263" ) + (v.bIntraMatrix ? " (custom intra matrix)" : "") + (v.bNonIntraMatrix ? " (custom non-intra matrix)" : "");
	t += ", quarter_sample " + Flag( v.bQuarterPel );
	if ( v.bComplexity )
		t += ", complexity estimation header present (further fields not decoded)";
	else
		t += ", resync_marker_disable " + Flag( v.bResyncDisable ) + ", data_partitioned " + Flag( v.bDataPartitioned ) + (v.bDataPartitioned ? ", reversible_vlc " + Flag( v.bRvlc ) : std::string())
			+ (v.nVerId != 1 ? ", newpred " + Flag( v.bNewPred ) + ", reduced_resolution_vop " + Flag( v.bReducedRes ) : std::string()) + ", scalability " + Flag( v.bScalability );
	out.Value( 3, t );
	if ( !v.bValid )
		out.Alert( ESeverity::Warning, "Video object layer truncated or invalid (vop_time_increment_resolution 0)!" );
}

// visual_object(): verid, type, video_signal_type
static std::string VoText( const BYTE* p, size_t n, VideoInfo* pInfo )
{
	CBitReader br( p, n );
	unsigned nVerId = 1;
	if ( br.Bit() ) {
		nVerId = br.Bits( 4 );
		br.Bits( 3 );
	}
	const unsigned nType = br.Bits( 4 );
	static constexpr const char* s_aType[] = { "reserved", "video", "still texture", "mesh", "FBA", "3D mesh" };
	std::string s = "Visual object: verid " + Num( nVerId ) + ", type " + Named( nType, nType < 6 ? s_aType[nType] : "reserved" );
	if ( nType == 1 || nType == 2 ) {
		if ( br.Bit() ) { // video_signal_type
			const unsigned nFormat = br.Bits( 3 );
			const bool bFull = br.Bit();
			s += ", video_format " + Named( nFormat, Mpeg2VideoFormatName( nFormat ) ) + (bFull ? ", full range" : ", limited range");
			if ( br.Bit() ) {
				const unsigned cp = br.Bits( 8 ), tc = br.Bits( 8 ), mc = br.Bits( 8 );
				s += ", " + ColourDescription( cp, tc, mc );
				if ( pInfo ) {
					pInfo->bColour = true;
					pInfo->nPrimaries = cp;
					pInfo->nTransfer = tc;
					pInfo->nMatrix = mc;
				}
			}
			if ( pInfo )
				pInfo->bFullRange = bFull;
		}
	}
	return s;
}

// encoder identification from user data
static std::string EncoderFromUserData( const std::string& s, bool& bPacked )
{
	bPacked = false;
	if ( s.compare( 0, 4, "DivX" ) == 0 ) {
		size_t i = 4;
		std::string sVer, sBuild;
		while ( i < s.size() && isdigit( static_cast<unsigned char>( s[i] ) ) )
			sVer += s[i++];
		if ( i < s.size() && (s[i] == 'b' || s.compare( i, 5, "Build" ) == 0) ) {
			i += s[i] == 'b' ? 1 : 5;
			while ( i < s.size() && isdigit( static_cast<unsigned char>( s[i] ) ) )
				sBuild += s[i++];
		}
		bPacked = !s.empty() && s.back() == 'p';
		std::string v;
		for ( size_t k = 0; k < sVer.size(); ++k )
			v += (k ? "." : "") + sVer.substr( k, 1 );
		return "DivX" + (v.empty() ? std::string() : " " + v) + (sBuild.empty() ? std::string() : " build " + sBuild) + (bPacked ? " (packed bitstream)" : "");
	}
	if ( s.compare( 0, 4, "XviD" ) == 0 || s.compare( 0, 4, "Xvid" ) == 0 ) {
		const std::string sBuild = s.substr( 4 );
		const int nBuild = atoi( sBuild.c_str() );
		return "Xvid" + (sBuild.empty() ? std::string() : " build " + Num( (QWORD)std::max( 0, nBuild ) ));
	}
	if ( s.compare( 0, 4, "Lavc" ) == 0 )
		return "FFmpeg libavcodec " + s.substr( 4 );
	if ( s.compare( 0, 6, "FFmpeg" ) == 0 || s.compare( 0, 6, "ffmpeg" ) == 0 )
		return "FFmpeg (" + s + ")";
	if ( s.compare( 0, 4, "3ivx" ) == 0 || s.compare( 0, 4, "3IVX" ) == 0 )
		return "3ivx (" + s + ")";
	return std::string();
}

bool DecodeMpeg4Headers( std::span<const BYTE> data, CCodecOutput& out, VideoInfo* pInfo )
{
	bool bVol = false, bAny = false;
	ForEachStartCode( data.data(), data.size(), [&]( BYTE c, const BYTE* p, size_t n ) {
		bAny = true;
		if ( c == SC4_VOS && n >= 1 ) {
			out.Value( 2, "Visual object sequence: profile_and_level_indication 0x" + ToHexString( p[0] ) + " (" + (Mpeg4VisualProfileName( p[0] ) ? Mpeg4VisualProfileName( p[0] ) : "reserved") + ")" );
			if ( pInfo && Mpeg4VisualProfileName( p[0] ) )
				pInfo->sProfile = Mpeg4VisualProfileName( p[0] );
		} else if ( c == SC4_VO )
			out.Value( 2, VoText( p, n, pInfo ) );
		else if ( c >= 0x20 && c <= 0x2F ) {
			const Mpeg4Vol v = ParseVol( p, n );
			VolLines( v, out );
			if ( v.bValid && !bVol && pInfo ) {
				pInfo->bHeader = true;
				pInfo->nWidth = v.nW;
				pInfo->nHeight = v.nH;
				pInfo->bInterlaced = v.bInterlaced;
				if ( v.bFixedRate && v.nFixedInc ) {
					pInfo->nFpsNum = v.nTimeIncRes;
					pInfo->nFpsDen = v.nFixedInc;
				}
				if ( v.nAspect >= 1 && v.nAspect <= 5 ) {
					static constexpr unsigned s_aPar[6][2] = { { 0, 0 }, { 1, 1 }, { 12, 11 }, { 10, 11 }, { 16, 11 }, { 40, 33 } };
					pInfo->nSarW = s_aPar[v.nAspect][0];
					pInfo->nSarH = s_aPar[v.nAspect][1];
				} else if ( v.nAspect == 15 && v.nParW && v.nParH ) {
					pInfo->nSarW = v.nParW;
					pInfo->nSarH = v.nParH;
				}
				if ( pInfo->sProfile.empty() && Mpeg4VideoObjectTypeName( v.nObjectType ) )
					pInfo->sProfile = Mpeg4VideoObjectTypeName( v.nObjectType );
			}
			bVol |= v.bValid;
		} else if ( c == SC4_USER_DATA ) {
			const std::string s = PrintableText( p, n, 1, 200 );
			bool bPacked = false;
			const std::string e = EncoderFromUserData( s, bPacked );
			out.Value( 2, "User data: \"" + s + "\"" + (e.empty() ? std::string() : " (" + e + ")") );
			if ( pInfo ) {
				if ( !e.empty() && pInfo->sEncoder.empty() )
					pInfo->sEncoder = e;
				pInfo->bPackedFlag |= bPacked;
			}
		} else if ( c == SC4_GOV )
			out.Value( 3, "Group of VOP" );
		else if ( c == SC4_VOP )
			out.Value( 3, "VOP" );
	} );
	if ( !bAny )
		out.Alert( ESeverity::Warning, "No MPEG-4 Visual start code found!" );
	return bVol;
}

class CMpeg4Stream final : public CVideoStream
{
public:
	CMpeg4Stream() : CVideoStream( EVideo::Mpeg4 ) {}

	bool Config( std::span<const BYTE> rec, CCodecOutput* pOut ) override
	{
		CCodecOutput tmp;
		CCodecOutput& out = pOut ? *pOut : tmp;
		const bool b = DecodeMpeg4Headers( rec, out, &m_info );
		Headers( rec.data(), rec.size(), true );
		if ( b )
			m_bConfigVol = true;
		return b;
	}

	VideoFrame Frame( std::span<const BYTE> data, int nContainerKey, CCodecOutput* pTrace, QWORD nFullSize, std::span<const BYTE> ) override
	{
		VideoFrame f;
		f.bIncomplete = nFullSize > data.size();
		const QWORD nSize = nFullSize ? nFullSize : data.size();
		std::string sTypes;
		Headers( data.data(), data.size(), false );
		ForEachStartCode( data.data(), data.size(), [&]( BYTE c, const BYTE* p, size_t n ) {
			if ( c != SC4_VOP )
				return;
			const unsigned nType = Vop( p, n );
			++f.nPictures;
			if ( nType < 4 )
				++f.nCoded;
			if ( !f.bPicture ) {
				f.bPicture = true;
				static constexpr EFrameType s_a[] = { EFrameType::I, EFrameType::P, EFrameType::B, EFrameType::S, EFrameType::NotCoded, EFrameType::Unknown };
				f.eType = s_a[std::min( nType, 5u )];
				f.bKey = nType == 0;
			}
			if ( pTrace && sTypes.size() < 40 ) {
				static constexpr const char* s_aT[] = { "I", "P", "B", "S", "N", "?" };
				Append( sTypes, s_aT[std::min( nType, 5u )], " " );
			}
		} );
		if ( data.empty() || (nSize <= 8 && !f.bPicture) )
			++m_nEmptyOrTiny;
		if ( f.nCoded >= 2 ) {
			if ( m_nPacked++ == 0 )
				m_nFirstPacked = m_st.nSamples;
		} else if ( f.nCoded == 0 && m_bPrevPacked )
			++m_nDummy;
		m_bPrevPacked = f.nCoded >= 2;
		if ( f.bKey && m_vol.bValid && m_vol.nShape == 0 ) {
			f.nWidth = m_vol.nW;
			f.nHeight = m_vol.nH;
		}
		Count( f, nContainerKey, nSize );
		if ( pTrace )
			pTrace->Value( 3, "VOPs: " + (sTypes.empty() ? std::string( "none" ) : sTypes) + (f.nCoded >= 2 ? " (packed)" : "") + TraceText( f, nContainerKey ) );
		return f;
	}

	void Summary( CCodecOutput& out ) const override
	{
		if ( !m_outHeaders.Empty() ) {
			out.Begin( 2, "Headers (first in the stream)" );
			for ( const auto& l : m_outHeaders.Lines() )
				if ( l.eSeverity == ESeverity::None )
					out.Value( l.nLevel, l.sText );
				else
					out.Alert( l.eSeverity, l.sText );
			out.End();
		}
		if ( !m_info.sEncoder.empty() )
			out.Value( 2, "Encoder: " + m_info.sEncoder );
		std::string s;
		static constexpr const char* s_aT[] = { "I", "P", "B", "S (sprite/GMC)", "N (not coded)" };
		for ( unsigned i = 0; i < 5; ++i )
			if ( m_aVop[i] )
				Append( s, std::string( s_aT[i] ) + " " + Num( m_aVop[i] ) );
		if ( !s.empty() )
			out.Value( 2, "VOPs: " + s );
		CommonSummary( out, "I-VOPs" );
		if ( m_nGov )
			out.Value( 3, "GOV headers: " + Num( m_nGov ) + (m_nGovClosed ? ", closed " + Num( m_nGovClosed ) : std::string()) + (m_nGovBroken ? ", broken_link " + Num( m_nGovBroken ) : std::string()) );
		if ( m_nPacked )
			out.Value( 2, "Packed bitstream: " + Num( m_nPacked ) + " samples with more than one coded VOP (first: sample " + Num( m_nFirstPacked ) + "), " + Num( m_nDummy ) + " placeholder samples" );
		if ( m_info.bPackedFlag && !m_nPacked && m_st.nSamples > 10 )
			out.Alert( ESeverity::Info, "DivX user data signals a packed bitstream ('p'), but no sample with more than one VOP was found." );
		if ( m_nVopNoVol )
			out.Alert( ESeverity::Warning, "No video object layer header (VOL) before " + Num( m_nVopNoVol ) + " VOPs: not coded VOPs can not be detected!" );
		if ( m_nVolChanges )
			out.Alert( ESeverity::Info, "VOL content changes " + Num( m_nVolChanges ) + " times." );
		if ( m_nBadVop )
			out.Alert( ESeverity::Warning, Num( m_nBadVop ) + " truncated VOP headers!" );
		if ( m_vol.bValid && m_vol.nSprite == 1 )
			out.Alert( ESeverity::Info, "Static sprite coding (rarely supported by decoders)." );
	}

	std::string SummaryLine() const override
	{
		std::string s = m_info.Short();
		if ( !m_info.sEncoder.empty() )
			Append( s, m_info.sEncoder );
		if ( m_st.nSamples > m_st.nNoPicture )
			Append( s, FramesText() );
		if ( m_nPacked )
			Append( s, "packed bitstream" );
		return s;
	}

	// per container: packed bitstream counts (AVI keeps its own checks)
	QWORD Packed() const { return m_nPacked; }

private:
	void Headers( const BYTE* d, size_t nd, bool bConfig )
	{
		ForEachStartCode( d, nd, [&]( BYTE c, const BYTE* p, size_t n ) {
			if ( c >= 0x20 && c <= 0x2F ) {
				const Mpeg4Vol v = ParseVol( p, n );
				if ( !v.bValid )
					return;
				const std::vector<BYTE> raw( p, p + std::min<size_t>( n, 64 ) );
				if ( m_vol.bValid && raw != m_vVolRaw && !bConfig && !m_bConfigVol )
					++m_nVolChanges;
				m_bConfigVol = false;
				m_vVolRaw = raw;
				m_vol = v;
				if ( !bConfig && m_outHeaders.Empty() && !m_bHeadersShown )
					VolLines( v, m_outHeaders );
				m_bHeadersShown |= bConfig;
				m_info.bHeader = true;
				m_info.nWidth = v.nW;
				m_info.nHeight = v.nH;
				m_info.bInterlaced = v.bInterlaced;
				if ( v.bFixedRate && v.nFixedInc ) {
					m_info.nFpsNum = v.nTimeIncRes;
					m_info.nFpsDen = v.nFixedInc;
				}
				if ( m_info.sProfile.empty() && Mpeg4VideoObjectTypeName( v.nObjectType ) )
					m_info.sProfile = Mpeg4VideoObjectTypeName( v.nObjectType );
			} else if ( c == SC4_VOS && n >= 1 ) {
				if ( Mpeg4VisualProfileName( p[0] ) )
					m_info.sProfile = Mpeg4VisualProfileName( p[0] );
				if ( !bConfig && !m_bHeadersShown && m_nVos++ == 0 )
					m_outHeaders.Value( 2, "Visual object sequence: profile_and_level_indication 0x" + ToHexString( p[0] ) + " (" + (Mpeg4VisualProfileName( p[0] ) ? Mpeg4VisualProfileName( p[0] ) : "reserved") + ")" );
			} else if ( c == SC4_VO ) {
				const std::string s = VoText( p, n, &m_info );
				if ( !bConfig && !m_bHeadersShown && m_nVo++ == 0 )
					m_outHeaders.Value( 2, s );
			} else if ( c == SC4_USER_DATA ) {
				const std::string s = PrintableText( p, n, 1, 200 );
				bool bPacked = false;
				const std::string e = EncoderFromUserData( s, bPacked );
				m_info.bPackedFlag |= bPacked;
				if ( !e.empty() && m_info.sEncoder.empty() )
					m_info.sEncoder = e;
				if ( !s.empty() && !bConfig && !m_bHeadersShown && m_vUserData.size() < 4 && std::find( m_vUserData.begin(), m_vUserData.end(), s ) == m_vUserData.end() ) {
					m_vUserData.push_back( s );
					m_outHeaders.Value( 2, "User data: \"" + s + "\"" );
				}
			} else if ( c == SC4_GOV && !bConfig ) {
				++m_nGov;
				if ( n >= 3 ) {
					if ( p[2] & 0x20 )
						++m_nGovClosed;
					if ( p[2] & 0x10 )
						++m_nGovBroken;
				}
			}
		} );
	}

	unsigned Vop( const BYTE* p, size_t n )
	{
		CBitReader br( p, n );
		const unsigned nType = br.Bits( 2 );
		if ( br.Overrun() ) {
			++m_nBadVop;
			return 5;
		}
		unsigned nMod = 0;
		while ( br.Bit() && nMod < 64 )
			++nMod;
		br.Bits( 1 );
		if ( !m_vol.bValid ) {
			++m_nVopNoVol;
			++m_aVop[nType];
			return nType;
		}
		br.Bits( (int)m_vol.nTimeIncBits );
		br.Bits( 1 );
		const bool bCoded = br.Bit();
		if ( br.Overrun() ) {
			++m_nBadVop;
			++m_aVop[nType];
			return nType;
		}
		if ( !bCoded ) {
			++m_aVop[4];
			return 4;
		}
		++m_aVop[nType];
		return nType;
	}

	bool IsAuStart( const BYTE* p, size_t, bool bPictureSeen ) const override
	{
		const BYTE c = p[3];
		return bPictureSeen && (c == SC4_VOP || c == SC4_VOS || c == SC4_GOV || c == SC4_VO || c <= 0x2F);
	}
	bool IsPictureStart( const BYTE* p, size_t ) const override { return p[3] == SC4_VOP; }

	Mpeg4Vol m_vol;
	std::vector<BYTE> m_vVolRaw;
	CCodecOutput m_outHeaders;
	std::vector<std::string> m_vUserData;
	bool m_bConfigVol = false, m_bHeadersShown = false, m_bPrevPacked = false;
	QWORD m_aVop[5] = {}, m_nVos = 0, m_nVo = 0, m_nGov = 0, m_nGovClosed = 0, m_nGovBroken = 0, m_nPacked = 0, m_nFirstPacked = 0, m_nDummy = 0, m_nVopNoVol = 0, m_nVolChanges = 0;
	QWORD m_nBadVop = 0, m_nEmptyOrTiny = 0;
};

std::unique_ptr<CVideoStream> CreateMpeg4Stream()
{
	return std::make_unique<CMpeg4Stream>();
}

// =========================================================================================================================
// H.263 / Sorenson Spark

struct H263Pic {
	bool bOk = false, bPlus = false, bCustom = false;
	unsigned nTr = 0, nFormat = 0, nType = 0, nW = 0, nH = 0, nVersion = 0, nParW = 0, nParH = 0;
	EFrameType eType = EFrameType::Unknown;
	std::string sOptions;
};

static bool H263SourceSize( unsigned nFormat, unsigned& w, unsigned& h )
{
	static constexpr unsigned s_a[6][2] = { { 0, 0 }, { 128, 96 }, { 176, 144 }, { 352, 288 }, { 704, 576 }, { 1408, 1152 } };
	if ( nFormat < 1 || nFormat > 5 )
		return false;
	w = s_a[nFormat][0];
	h = s_a[nFormat][1];
	return true;
}

static H263Pic ParseH263( const BYTE* p, size_t n, bool bSorenson )
{
	H263Pic h;
	CBitReader br( p, n );
	if ( bSorenson ) {
		if ( br.Bits( 17 ) != 1 )
			return h;
		h.nVersion = br.Bits( 5 );
		h.nTr = br.Bits( 8 );
		const unsigned nSize = br.Bits( 3 );
		static constexpr unsigned s_a[7][2] = { { 0, 0 }, { 0, 0 }, { 352, 288 }, { 176, 144 }, { 128, 96 }, { 320, 240 }, { 160, 120 } };
		if ( nSize == 0 ) {
			h.nW = br.Bits( 8 );
			h.nH = br.Bits( 8 );
		} else if ( nSize == 1 ) {
			h.nW = br.Bits( 16 );
			h.nH = br.Bits( 16 );
		} else if ( nSize < 7 ) {
			h.nW = s_a[nSize][0];
			h.nH = s_a[nSize][1];
		}
		h.nType = br.Bits( 2 );
		h.eType = h.nType == 0 ? EFrameType::I : h.nType == 1 ? EFrameType::P : h.nType == 2 ? EFrameType::P : EFrameType::Unknown;
		const bool bDeblock = br.Bit();
		const unsigned nQ = br.Bits( 5 );
		h.sOptions = "version " + Num( h.nVersion ) + (h.nType == 2 ? ", disposable" : "") + ", deblocking " + Flag( bDeblock ) + ", quantizer " + Num( nQ );
		h.bOk = !br.Overrun() && h.nType != 3 && h.nVersion <= 1;
		return h;
	}
	if ( br.Bits( 22 ) != 0x20 ) // PSC 0000 0000 0000 0000 1000 00
		return h;
	h.nTr = br.Bits( 8 );
	if ( !br.Bit() || br.Bit() ) // PTYPE bit 1 = 1, bit 2 = 0
		return h;
	br.Bits( 3 ); // split screen, document camera, freeze picture release
	h.nFormat = br.Bits( 3 );
	if ( h.nFormat != 7 ) {
		H263SourceSize( h.nFormat, h.nW, h.nH );
		h.nType = br.Bits( 1 );
		const bool bUmv = br.Bit(), bSac = br.Bit(), bAp = br.Bit(), bPb = br.Bit();
		h.eType = bPb ? EFrameType::PB : h.nType == 0 ? EFrameType::I : EFrameType::P;
		if ( bUmv )
			Append( h.sOptions, "UMV" );
		if ( bSac )
			Append( h.sOptions, "SAC" );
		if ( bAp )
			Append( h.sOptions, "AP" );
		h.bOk = !br.Overrun() && h.nFormat != 0 && h.nFormat != 6;
		return h;
	}
	h.bPlus = true; // PLUSPTYPE (H.263+)
	const unsigned nUfep = br.Bits( 3 );
	bool bCustomPcf = false;
	if ( nUfep == 1 ) {
		h.nFormat = br.Bits( 3 );
		bCustomPcf = br.Bit();
		static constexpr const char* s_aOpt[] = { "UMV", "SAC", "AP", "AIC", "DF", "SS", "RPS", "ISD", "AIV", "MQ" };
		for ( const char* s : s_aOpt )
			if ( br.Bit() )
				Append( h.sOptions, s );
		br.Bits( 4 ); // 1 0 0 0
	}
	h.nType = br.Bits( 3 );
	static constexpr EFrameType s_aType[] = { EFrameType::I, EFrameType::P, EFrameType::PB, EFrameType::B, EFrameType::I, EFrameType::P, EFrameType::Unknown, EFrameType::Unknown };
	h.eType = s_aType[h.nType & 7];
	if ( h.nType == 4 || h.nType == 5 )
		Append( h.sOptions, h.nType == 4 ? "EI" : "EP" );
	br.Bits( 3 ); // RPR, RRU, rounding type
	br.Bits( 3 ); // 0 0 1
	if ( br.Bit() ) // CPM
		br.Bits( 2 ); // PSBI
	if ( nUfep == 1 && h.nFormat == 6 ) { // custom picture format
		h.bCustom = true;
		const unsigned nPar = br.Bits( 4 );
		h.nW = (br.Bits( 9 ) + 1) * 4;
		br.Bits( 1 );
		h.nH = br.Bits( 9 ) * 4;
		if ( nPar == 15 ) {
			h.nParW = br.Bits( 8 );
			h.nParH = br.Bits( 8 );
		}
		if ( bCustomPcf ) {
			const bool b1001 = br.Bit();
			const unsigned nDiv = br.Bits( 7 );
			Append( h.sOptions, "custom picture clock " + (nDiv ? Fixed( 1800000.0 / (nDiv * (b1001 ? 1001.0 : 1000.0)), 3 ) + " Hz" : std::string( "?" )) );
		}
	} else if ( nUfep == 1 )
		H263SourceSize( h.nFormat, h.nW, h.nH );
	h.bOk = !br.Overrun() && h.nType < 6;
	return h;
}

std::string DescribeH263Picture( std::span<const BYTE> data, bool bSorenson, bool* pKey )
{
	const H263Pic h = ParseH263( data.data(), data.size(), bSorenson );
	if ( pKey )
		*pKey = h.bOk && h.eType == EFrameType::I;
	if ( !h.bOk )
		return bSorenson ? "no Sorenson H.263 picture header" : "no H.263 picture header";
	return (bSorenson ? "Sorenson H.263 " : h.bPlus ? "H.263+ " : "H.263 ") + std::string( FrameTypeName( h.eType ) ) + " picture, TR " + Num( h.nTr )
		+ (h.nW ? ", " + Num( h.nW ) + "x" + Num( h.nH ) : std::string()) + (h.sOptions.empty() ? std::string() : ", " + h.sOptions);
}

class CH263Stream final : public CVideoStream
{
public:
	explicit CH263Stream( bool bSorenson ) : CVideoStream( bSorenson ? EVideo::Sorenson : EVideo::H263 ), m_bSorenson( bSorenson ) {}
	bool Config( std::span<const BYTE> rec, CCodecOutput* pOut ) override
	{
		if ( pOut && !rec.empty() )
			pOut->Value( 3, "Codec private data: " + Num( rec.size() ) + " bytes (not used by H.263)" );
		return false;
	}
	VideoFrame Frame( std::span<const BYTE> data, int nContainerKey, CCodecOutput* pTrace, QWORD nFullSize, std::span<const BYTE> ) override
	{
		VideoFrame f;
		f.bIncomplete = nFullSize > data.size();
		const H263Pic h = ParseH263( data.data(), data.size(), m_bSorenson );
		if ( h.bOk ) {
			f.bPicture = true;
			f.nPictures = f.nCoded = 1;
			f.eType = h.eType;
			f.bKey = h.eType == EFrameType::I;
			f.nWidth = h.nW;
			f.nHeight = h.nH;
			if ( h.nW && !m_info.bHeader ) {
				m_info.bHeader = true;
				m_info.nWidth = h.nW;
				m_info.nHeight = h.nH;
				m_info.sProfile = m_bSorenson ? "Sorenson version " + Num( h.nVersion ) : h.bPlus ? std::string( "H.263+ (PLUSPTYPE)" ) : std::string( "H.263 baseline" );
				if ( h.nParW && h.nParH ) {
					m_info.nSarW = h.nParW;
					m_info.nSarH = h.nParH;
				}
				m_sFirst = DescribeH263Picture( data, m_bSorenson );
			}
			if ( h.bPlus )
				++m_nPlus;
			if ( m_bSorenson && h.nType == 2 )
				++m_nDisposable;
			if ( !h.sOptions.empty() && m_sOptions.empty() && !m_bSorenson )
				m_sOptions = h.sOptions;
		} else if ( !data.empty() )
			++m_nBad;
		Count( f, nContainerKey, nFullSize ? nFullSize : data.size() );
		if ( pTrace )
			pTrace->Value( 3, DescribeH263Picture( data, m_bSorenson ) + TraceText( f, nContainerKey ) );
		return f;
	}
	void Summary( CCodecOutput& out ) const override
	{
		if ( !m_sFirst.empty() )
			out.Value( 2, "First picture header: " + m_sFirst );
		CommonSummary( out, "I-pictures" );
		if ( m_nDisposable )
			out.Value( 2, Num( m_nDisposable ) + " disposable inter frames" );
		if ( m_nPlus && !m_sOptions.empty() )
			out.Value( 3, "Optional modes (first picture with PLUSPTYPE): " + m_sOptions );
		if ( m_nBad )
			out.Alert( ESeverity::Warning, Num( m_nBad ) + " samples without a valid picture header!" );
	}
	std::string SummaryLine() const override
	{
		std::string s = m_info.Short();
		if ( m_st.nSamples > m_st.nNoPicture )
			Append( s, FramesText() );
		return s;
	}
private:
	bool m_bSorenson;
	QWORD m_nPlus = 0, m_nDisposable = 0, m_nBad = 0;
	std::string m_sFirst, m_sOptions;
};

std::unique_ptr<CVideoStream> CreateH263Stream( bool bSorenson )
{
	return std::make_unique<CH263Stream>( bSorenson );
}

// =========================================================================================================================
// MS-MPEG-4 v1/v2/v3, WMV7, WMV8: picture type from the first bits (FFmpeg msmpeg4dec.c, wmv2dec.c)

bool DecodeWmv2ExtraData( std::span<const BYTE> data, CCodecOutput& out )
{
	if ( data.size() < 4 ) {
		out.Alert( ESeverity::Warning, "WMV2 extra data too short (" + Num( data.size() ) + " bytes, 4 expected)!" );
		return false;
	}
	CBitReader br( data.data(), 4 );
	const unsigned nFps = br.Bits( 5 ), nRate = br.Bits( 11 );
	const bool bMspel = br.Bit(), bLoop = br.Bit(), bAbt = br.Bit(), bJType = br.Bit(), bTopLeft = br.Bit(), bPerMbRl = br.Bit();
	const unsigned nSlice = br.Bits( 3 );
	out.Value( 2, "WMV2 extra data: frame rate " + Num( nFps ) + ", bit rate " + Num( (QWORD)nRate * 1024 / 1000 ) + " kbit/s, mspel " + Flag( bMspel ) + ", loop filter " + Flag( bLoop )
		+ ", abt " + Flag( bAbt ) + ", j_type " + Flag( bJType ) + ", top_left_mv " + Flag( bTopLeft ) + ", per_mb_rl " + Flag( bPerMbRl ) + ", slice code " + Num( nSlice ) );
	if ( nSlice == 0 )
		out.Alert( ESeverity::Warning, "WMV2 extra data: slice code 0 (invalid)!" );
	return nSlice != 0;
}

class CMsVideoStream final : public CVideoStream
{
public:
	explicit CMsVideoStream( EVideo e ) : CVideoStream( e ) {}
	bool Config( std::span<const BYTE> rec, CCodecOutput* pOut ) override
	{
		CCodecOutput tmp;
		if ( m_e == EVideo::Wmv2 )
			return DecodeWmv2ExtraData( rec, pOut ? *pOut : tmp );
		if ( pOut && !rec.empty() )
			pOut->Value( 3, "Extra data: " + Num( rec.size() ) + " bytes" );
		return false;
	}
	VideoFrame Frame( std::span<const BYTE> data, int nContainerKey, CCodecOutput* pTrace, QWORD nFullSize, std::span<const BYTE> ) override
	{
		VideoFrame f;
		f.bIncomplete = nFullSize > data.size();
		const QWORD nSize = nFullSize ? nFullSize : data.size();
		CBitReader br( data.data(), data.size() );
		int nType = -1; // 0 I, 1 P
		if ( data.size() <= 1 ) {
			f.bPicture = true;
			f.eType = EFrameType::Skipped;
			f.nPictures = 1;
			++m_nSkipped;
		} else {
			if ( m_e == EVideo::MsMpeg4v1 ) {
				if ( br.Bits( 32 ) != 0x00000100 ) {
					++m_nBad;
					nType = -2;
				} else
					br.Bits( 5 );
			}
			if ( nType != -2 ) {
				if ( m_e == EVideo::Wmv2 )
					nType = (int)br.Bits( 1 );
				else {
					const unsigned t = br.Bits( 2 );
					if ( t <= 1 )
						nType = (int)t;
					else
						++m_nBad;
				}
				if ( nType >= 0 ) {
					f.bPicture = true;
					f.nPictures = f.nCoded = 1;
					f.eType = nType == 0 ? EFrameType::I : EFrameType::P;
					f.bKey = nType == 0;
					if ( m_e == EVideo::Wmv2 && nType == 0 )
						br.Bits( 7 ); // I-frame: 7 bits before the quantizer (FFmpeg wmv2dec.c)
					const unsigned nQ = br.Bits( 5 );
					if ( nQ == 0 )
						++m_nQZero;
				}
			}
		}
		Count( f, nContainerKey, nSize );
		if ( pTrace )
			pTrace->Value( 3, (f.bPicture ? std::string( FrameTypeName( f.eType ) ) + " picture" : std::string( "invalid picture type" )) + TraceText( f, nContainerKey ) );
		return f;
	}
	void Summary( CCodecOutput& out ) const override
	{
		out.Value( 3, std::string( VideoName( m_e ) ) + ": picture type from the first header bits only (I/P), the macroblock layer is not decoded" );
		CommonSummary( out, "I-frames" );
		if ( m_nSkipped )
			out.Value( 2, Num( m_nSkipped ) + " empty/1 byte samples (skipped frames)" );
		if ( m_nBad )
			out.Alert( ESeverity::Warning, Num( m_nBad ) + " samples with an invalid picture type or start code!" );
		if ( m_nQZero )
			out.Alert( ESeverity::Warning, Num( m_nQZero ) + " pictures with quantizer 0 (invalid, maybe not " + VideoName( m_e ) + ")!" );
	}
	std::string SummaryLine() const override
	{
		return m_st.nSamples > m_st.nNoPicture ? FramesText() : std::string();
	}
private:
	QWORD m_nSkipped = 0, m_nBad = 0, m_nQZero = 0;
};

std::unique_ptr<CVideoStream> CreateMsVideoStream( EVideo e )
{
	return std::make_unique<CMsVideoStream>( e );
}

} // namespace codec
