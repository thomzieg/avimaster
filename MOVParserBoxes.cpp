// MOVParserBoxes.cpp
//
// ISO/IEC 14496-12 (ISO Base Media File Format) boxes which the table driven QuickTime atom readers in
// MOVParser.cpp do not handle: fragmented MP4 (moof/traf/trun/sidx/...), the sample tables, the sample
// descriptions with their codec configuration boxes (avcC, hvcC, av1C, esds, dOps, ...), Common Encryption
// (sinf/tenc/pssh/senc/...) and iTunes style metadata items.
//
// A box is read into memory as a whole and decoded from there with CBoxReader, so version and flag
// dependent layouts can be handled directly. All values are big endian.

#include "MOVParser.h"
#include "RIFFParser.h"
#include "CodecNames.h"
#include "CodecH26x.h"
#include "CodecAV1.h"
#include "CodecVPx.h"
#include "CodecMpegVideo.h"
#include "CodecVC1.h"
#include "Inflate.h"

#include <cstring>
#include <ctime>
#include <iomanip>
#include <algorithm>
#include <cmath>
#include <set>

#if (defined(_WIN32) || defined(_WIN64)) && defined(_DEBUG)
#ifndef _CONSOLE
#define new DEBUG_NEW
#endif
#endif

// Boxes bigger than this are not read into memory but only skipped.
static const DWORD MAX_DECODE_BOX_SIZE = 64 * 1024 * 1024;
static const int MAX_DECODE_DEPTH = 64; // nesting of boxes/descriptors, each level costs only 8 bytes of input

// -------------------------------------------------------------------------------------------------------------------------
// Big endian reader on a memory block. Reading past the end sets the overrun flag and returns zeros.

class CBoxReader
{
public:
	CBoxReader( const BYTE* p, DWORD nSize, QWORD nFilePos ) : m_p( p ), m_nSize( nSize ), m_nPos( 0 ), m_nFilePos( nFilePos ), m_bOverrun( false ) {}

	DWORD Size() const { return m_nSize; }
	DWORD Pos() const { return m_nPos; }
	DWORD Remaining() const { return m_nSize - m_nPos; }
	QWORD FilePos() const { return m_nFilePos + m_nPos; }
	QWORD EndFilePos() const { return m_nFilePos + m_nSize; }
	bool Overrun() const { return m_bOverrun; }
	bool Has( DWORD n ) const { return n <= m_nSize - m_nPos; }
	const BYTE* Data() const { return m_p + m_nPos; }

	BYTE U8() { return static_cast<BYTE>( UN( 1 ) ); }
	WORD U16() { return static_cast<WORD>( UN( 2 ) ); }
	DWORD U24() { return static_cast<DWORD>( UN( 3 ) ); }
	DWORD U32() { return static_cast<DWORD>( UN( 4 ) ); }
	QWORD U64() { return UN( 8 ); }
	short S16() { return static_cast<short>( U16() ); }
	long S32() { return static_cast<long>( U32() ); }
	long long S64() { return static_cast<long long>( U64() ); }
	QWORD UN( DWORD nBytes ) // 1..8 bytes
	{
		if ( !Has( nBytes ) ) {
			SetOverrun();
			return 0;
		}
		QWORD n = 0;
		for ( DWORD i = 0; i < nBytes; ++i )
			n = (n << 8) | m_p[m_nPos++];
		return n;
	}
	FOURCC Fcc() // as stored in the file, comparable with FCC('xxxx')
	{
		FOURCC fcc = 0;
		if ( !Has( 4 ) ) {
			SetOverrun();
			return 0;
		}
		memcpy( &fcc, m_p + m_nPos, 4 );
		m_nPos += 4;
		return fcc;
	}
	const BYTE* Bytes( DWORD n ) // nullptr if not available
	{
		if ( !Has( n ) ) {
			SetOverrun();
			return nullptr;
		}
		const BYTE* p = m_p + m_nPos;
		m_nPos += n;
		return p;
	}
	void Skip( DWORD n ) { Bytes( n ); }
	CBoxReader Sub( DWORD n ) // reader on the next n bytes, which are consumed here
	{
		if ( !Has( n ) ) {
			SetOverrun();
			n = Remaining();
		}
		CBoxReader r( m_p + m_nPos, n, FilePos() );
		m_nPos += n;
		return r;
	}
	std::string CString() // zero terminated (terminator consumed) or up to the end
	{
		DWORD n = 0;
		while ( m_nPos + n < m_nSize && m_p[m_nPos + n] != 0 )
			++n;
		std::string s( reinterpret_cast<const char*>( m_p + m_nPos ), n );
		m_nPos += n;
		if ( m_nPos < m_nSize )
			++m_nPos;
		return s;
	}
	std::string String( DWORD n ) // fixed length
	{
		const BYTE* p = Bytes( n );
		return p ? std::string( reinterpret_cast<const char*>( p ), n ) : std::string();
	}

private:
	void SetOverrun() { m_bOverrun = true; m_nPos = m_nSize; }

	const BYTE* m_p;
	DWORD m_nSize;
	DWORD m_nPos;
	QWORD m_nFilePos;
	bool m_bOverrun;
};

using CBitReader = codec::CBitReader; // MSB first, bounds checked (CodecCommon.h)

// -------------------------------------------------------------------------------------------------------------------------
// formatting helpers

static std::string Num( QWORD n ) { return ToString( n ); }
static std::string Num( long long n ) { return ToString( n ); }
static std::string Num( DWORD n ) { return ToString( n ); }
static std::string Num( long n ) { return ToString( n ); }
static std::string Num( WORD n ) { return ToString( (DWORD)n ); }
static std::string Num( short n ) { return ToString( (long)n ); }
static std::string Num( BYTE n ) { return ToString( (DWORD)n ); }

static std::string Hex( QWORD n, int nDigits )
{
	std::stringstream s;
	s << "0x" << std::hex << std::setfill( '0' ) << std::setw( nDigits ) << n;
	return s.str();
}

static std::string HexBytes( const BYTE* p, DWORD n )
{
	std::stringstream s;
	s << std::hex << std::setfill( '0' );
	for ( DWORD i = 0; i < n; ++i )
		s << std::setw( 2 ) << (DWORD)p[i];
	return s.str();
}

static std::string Uuid( const BYTE* p ) // 16 bytes, big endian as stored in ISO files
{
	if ( !p )
		return "?";
	std::stringstream s;
	s << std::hex << std::setfill( '0' );
	for ( int i = 0; i < 16; ++i ) {
		if ( i == 4 || i == 6 || i == 8 || i == 10 )
			s << '-';
		s << std::setw( 2 ) << (DWORD)p[i];
	}
	return s.str();
}

static std::string Utf8( const std::string& s ) { return ToStringFromUTF8( s.c_str(), s.length() ); }

static std::string Fixed16_16( DWORD n )
{
	std::stringstream s;
	s << std::setprecision( 6 ) << (double)n / 65536.0;
	return s.str();
}

static std::string Seconds( QWORD nTime, DWORD nTimescale ) // " (12.345 s)"
{
	if ( nTimescale == 0 )
		return "";
	std::stringstream s;
	s << std::fixed << std::setprecision( 3 ) << " (" << (double)(long long)nTime / (double)nTimescale << " s)";
	return s.str();
}

std::string FccText( FOURCC fcc ) // like FCCToString, but shows the iTunes copyright sign prefix
{
	const BYTE* p = reinterpret_cast<const BYTE*>( &fcc );
	std::string s = "'";
	for ( int i = 0; i < 4; ++i ) {
		if ( p[i] == 0xa9 )
			s += "(c)";
		else
			s += (p[i] >= 0x20 && p[i] < 0x7f) ? (char)p[i] : '.';
	}
	return s + "'";
}

static std::string SampleFlags( DWORD n )
{
	static constexpr const char* sDepends[] = { "unknown", "depends on others (not I)", "independent (I)", "reserved" };
	std::string s = Hex( n, 8 ) + ((n & 0x00010000) ? " non-sync" : " sync");
	s += ", ";
	s += sDepends[(n >> 24) & 3];
	if ( (n >> 22 & 3) == 2 )
		s += ", not depended on (disposable)";
	if ( (n >> 26 & 3) != 0 )
		s += ", leading " + Num( (DWORD)(n >> 26 & 3) );
	if ( (n >> 17 & 7) != 0 )
		s += ", padding " + Num( (DWORD)(n >> 17 & 7) );
	if ( (n & 0xffff) != 0 )
		s += ", degradation priority " + Num( (DWORD)(n & 0xffff) );
	return s;
}

static const char* DrmSystem( const BYTE* p )
{
	static const struct { const char* sId; const char* sName; } systems[] = {
		{ "edef8ba979d64acea3c827dcd51d21ed", "Widevine" },
		{ "9a04f07998404286ab92e65be0885f95", "PlayReady" },
		{ "94ce86fb07ff4f43adb893d2fa968ca2", "Apple FairPlay" },
		{ "1077efecc0b24d02ace33c1e52e2fb4b", "W3C Common PSSH (ClearKey)" },
		{ "e2719d58a985b3c9781ab030af78d30e", "ClearKey (DASH-IF)" },
		{ "5e629af538da4063897797ffbd9902d4", "Marlin" },
		{ "adb41c242dbf4a6d958b4457c0d27b95", "Nagra" },
		{ "f239e769efa348509c16a903c6932efb", "Adobe Primetime" },
		{ "80a6be7e14484c379e70d5aebe04c8d2", "Irdeto" },
		{ "3d5e6d359b9a41e8b843dd3c6e72c42c", "ChinaDRM" },
	};
	if ( !p )
		return "?";
	std::string s;
	static const char hexdigits[] = "0123456789abcdef";
	for ( int i = 0; i < 16; ++i ) {
		s += hexdigits[p[i] >> 4];
		s += hexdigits[p[i] & 15];
	}
	for ( const auto& sys : systems )
		if ( s == sys.sId )
			return sys.sName;
	return "unknown system";
}

// -------------------------------------------------------------------------------------------------------------------------
// helpers for HEIF items, metadata and the consistency checks

static const size_t MAX_TRACK_TABLE = 4 * 1024 * 1024; // sample table entries kept per track for the consistency checks
static const DWORD MAX_CHECK_SAMPLES = 1024 * 1024; // sample ranges checked per track
static const DWORD MAX_VIDEO_SAMPLES = 2000; // video samples analysed per track (all up to MAX_CHECK_SAMPLES at -v4)
static const DWORD MAX_AUDIO_SAMPLES = 20000; // audio samples analysed per track (all up to MAX_CHECK_SAMPLES at -v4)
static const QWORD MAX_AUDIO_READ = 16 * 1024 * 1024; // per track: audio samples read for the analysis
static const QWORD MAX_VIDEO_READ = 64 * 1024 * 1024; // per track: samples are read completely (up to codec::VIDEO_FRAME_FULL) until this many bytes were read, then 4 KB + tail
static const size_t MAX_RECORDS = 200000; // fragments, top level boxes, sidx references kept
static const size_t MAX_TRACKS = 4096;
static const size_t MAX_HEIF_ENTRIES = 65536; // items, properties, references kept
static const DWORD MAX_ITEM_READ = 1024 * 1024; // bytes of an item read for decoding
static const DWORD MAX_IDAT_KEEP = 16 * 1024 * 1024;
static const int MAX_GPMF_DEPTH = 8;
static const DWORD MAX_GPMF_NODES = 2000;
static const DWORD MAX_EXAMPLES = 5; // per problem type in the consistency checks
static const FOURCC FCC_XYZ = 0x7a7978a9; // "\xa9xyz" as stored in the file

static const CIOService::EPRIORITY MOV_INFO = CIOService::EPRIORITY::EP_INFO;
static const CIOService::EPRIORITY MOV_WARNING = CIOService::EPRIORITY::EP_WARNING;
static const CIOService::EPRIORITY MOV_ERROR = CIOService::EPRIORITY::EP_ERROR;

static std::string Num( int n ) { return ToString( n ); }

static std::string Fixed( double d, int nPrecision )
{
	std::stringstream s;
	s << std::fixed << std::setprecision( nPrecision ) << d;
	return s.str();
}

static std::string Double( double d ) // compact
{
	std::stringstream s;
	s << std::setprecision( 8 ) << d;
	return s.str();
}

static std::string TimeHMS( double f ) // h:mm:ss.mmm
{
	if ( !(f >= 0.0) || f > 1e12 )
		return Fixed( f, 3 ) + " s";
	const QWORD nMs = static_cast<QWORD>( f * 1000.0 + 0.5 );
	std::stringstream s;
	s << nMs / 3600000 << ":" << std::setfill( '0' ) << std::setw( 2 ) << nMs / 60000 % 60 << ":" << std::setw( 2 ) << nMs / 1000 % 60
		<< "." << std::setw( 3 ) << nMs % 1000;
	return s.str();
}

static std::string OneLine( const std::string& s, size_t nMax ) // control characters replaced, capped
{
	const bool bTruncated = TextLength( s ) > nMax;
	std::string t = bTruncated ? TextLeft( s, nMax ) : s;
	for ( auto& c : t )
		if ( c == '\r' || c == '\n' || c == '\t' || c == '\0' )
			c = ' ';
	if ( bTruncated )
		t += "...";
	return t;
}

static std::string LangCode( WORD n ) // ISO 639-2/T, 3x5 bits
{
	std::string s;
	for ( int i = 2; i >= 0; --i ) {
		const DWORD c = ((DWORD)n >> (5 * i) & 0x1fu) + 0x60u;
		s += (c >= 0x61 && c <= 0x7a) ? static_cast<char>( c ) : '?';
	}
	return s + " (" + Hex( n, 4 ) + ")";
}

static DWORD MovBE32( const BYTE* p ) { return (DWORD)p[0] << 24 | (DWORD)p[1] << 16 | (DWORD)p[2] << 8 | p[3]; }
static WORD MovBE16( const BYTE* p ) { return static_cast<WORD>( (DWORD)p[0] << 8 | p[1] ); }
static DWORD MovLE32( const BYTE* p ) { return (DWORD)p[3] << 24 | (DWORD)p[2] << 16 | (DWORD)p[1] << 8 | p[0]; }
static WORD MovLE16( const BYTE* p ) { return static_cast<WORD>( (DWORD)p[1] << 8 | p[0] ); }

static bool AllZero( const BYTE* p, DWORD n )
{
	for ( DWORD i = 0; i < n; ++i )
		if ( p[i] != 0 )
			return false;
	return true;
}

static bool IsTextFcc( FOURCC fcc )
{
	const BYTE* p = reinterpret_cast<const BYTE*>( &fcc );
	for ( int i = 0; i < 4; ++i )
		if ( (p[i] < 0x20 || p[i] >= 0x7f) && p[i] != 0xa9 )
			return false;
	return true;
}

static std::string TextWithBom( const BYTE* p, DWORD n ) // UTF-16 with BOM or UTF-8
{
	if ( n >= 2 && ((p[0] == 0xfe && p[1] == 0xff) || (p[0] == 0xff && p[1] == 0xfe)) ) {
		const bool bBE = p[0] == 0xfe;
		std::u16string s;
		for ( DWORD i = 2; i + 1 < n; i += 2 ) {
			const WORD c = bBE ? MovBE16( p + i ) : MovLE16( p + i );
			if ( c == 0 )
				break;
			s += static_cast<char16_t>( c );
		}
		return ToStringFromUTF16( s.c_str(), s.length() );
	}
	DWORD nLen = 0;
	while ( nLen < n && p[nLen] != 0 )
		++nLen;
	return ToStringFromUTF8( reinterpret_cast<const char*>( p ), nLen );
}

static std::string String3gpp( CBoxReader& r ) // zero terminated, UTF-8 or UTF-16 with BOM
{
	if ( r.Remaining() >= 2 && ((r.Data()[0] == 0xfe && r.Data()[1] == 0xff) || (r.Data()[0] == 0xff && r.Data()[1] == 0xfe)) ) {
		DWORD n = 2;
		while ( n + 1 < r.Remaining() && (r.Data()[n] != 0 || r.Data()[n + 1] != 0) )
			n += 2;
		const std::string s = TextWithBom( r.Data(), n );
		r.Skip( n + 2 <= r.Remaining() ? n + 2 : r.Remaining() );
		return s;
	}
	return Utf8( r.CString() );
}

// ISO 6709 location, e.g. "+48.1351+011.5820+520.000/" (degrees, also DDMM.M and DDMMSS.S)
static bool ParseIso6709( const std::string& s, double& fLat, double& fLon, double& fAlt, bool& bAlt )
{
	size_t i = 0;
	auto Number = [&s, &i]( size_t& nIntDigits, double& fInt, double& fFrac ) -> bool {
		const size_t nStart = i;
		fInt = 0.0;
		fFrac = 0.0;
		while ( i < s.length() && s[i] >= '0' && s[i] <= '9' && i - nStart < 12 ) {
			fInt = fInt * 10.0 + (double)(s[i] - '0');
			++i;
		}
		nIntDigits = i - nStart;
		if ( i < s.length() && s[i] == '.' ) {
			++i;
			double f = 0.1;
			while ( i < s.length() && s[i] >= '0' && s[i] <= '9' ) {
				fFrac += f * (double)(s[i] - '0');
				f /= 10.0;
				++i;
			}
		}
		return nIntDigits > 0;
	};
	auto Coordinate = [&s, &i, &Number]( size_t nDegDigits, double& f ) -> bool {
		if ( i >= s.length() || (s[i] != '+' && s[i] != '-') )
			return false;
		const bool bNeg = s[i] == '-';
		++i;
		size_t n = 0;
		double fInt = 0.0, fFrac = 0.0;
		if ( !Number( n, fInt, fFrac ) )
			return false;
		double v;
		if ( n <= nDegDigits )
			v = fInt + fFrac;
		else if ( n == nDegDigits + 2 )
			v = std::floor( fInt / 100.0 ) + (std::fmod( fInt, 100.0 ) + fFrac) / 60.0;
		else if ( n == nDegDigits + 4 )
			v = std::floor( fInt / 10000.0 ) + std::floor( std::fmod( fInt, 10000.0 ) / 100.0 ) / 60.0 + (std::fmod( fInt, 100.0 ) + fFrac) / 3600.0;
		else
			return false;
		f = bNeg ? -v : v;
		return true;
	};
	if ( !Coordinate( 2, fLat ) || !Coordinate( 3, fLon ) )
		return false;
	bAlt = false;
	if ( i < s.length() && (s[i] == '+' || s[i] == '-') ) {
		const bool bNeg = s[i] == '-';
		++i;
		size_t n = 0;
		double fInt = 0.0, fFrac = 0.0;
		if ( Number( n, fInt, fFrac ) ) {
			fAlt = bNeg ? -(fInt + fFrac) : fInt + fFrac;
			bAlt = true;
		}
	}
	return fLat >= -90.0 && fLat <= 90.0 && fLon >= -180.0 && fLon <= 180.0;
}

static std::string LocationText( const std::string& s ) // empty if not ISO 6709
{
	double fLat = 0.0, fLon = 0.0, fAlt = 0.0;
	bool bAlt = false;
	if ( !ParseIso6709( s, fLat, fLon, fAlt, bAlt ) )
		return "";
	return Fixed( std::fabs( fLat ), 6 ) + (fLat < 0.0 ? " S, " : " N, ") + Fixed( std::fabs( fLon ), 6 ) + (fLon < 0.0 ? " W" : " E")
		+ (bAlt ? ", altitude " + Fixed( fAlt, 1 ) + " m" : std::string());
}

// -------------------------------------------------------------------------------------------------------------------------
// output helpers

void CMOVParser::Value( int hti, int nLevel, const std::string& sName, const std::string& sValue ) const
{
	OSNodeCreateValue( hti, nLevel, sName + ": " + sValue );
}

void CMOVParser::HexValue( int hti, int nLevel, const std::string& sName, CBoxReader& r, DWORD nBytes ) const
{
	const DWORD nShowMax = Settings.nVerbosity >= 4 ? 256 : 32;
	const BYTE* p = r.Bytes( nBytes );
	if ( !p || nLevel > Settings.nVerbosity )
		return;
	std::string s = HexBytes( p, nBytes < nShowMax ? nBytes : nShowMax );
	if ( nBytes > nShowMax )
		s += "...";
	OSNodeCreateValue( hti, sName + " (" + Num( nBytes ) + " bytes): " + s );
}

bool CMOVParser::ShowEntry( DWORD nIndex ) const
{
	return Settings.nVerbosity >= 3 && nIndex < Settings.nTraceIdx1Entries;
}

void CMOVParser::MoreEntries( int hti, DWORD nShown, DWORD nTotal ) const
{
	if ( Settings.nVerbosity >= 3 && nTotal > nShown )
		OSNodeCreateValue( hti, "... " + Num( nTotal - nShown ) + " more entries (-tx#### shows more)" );
}

void CMOVParser::DecodeFullBoxHeader( int hti, CBoxReader& r, BYTE& nVersion, DWORD& nFlags, int nLevel ) const
{
	nVersion = r.U8();
	nFlags = r.U24();
	Value( hti, nLevel, "Version", Num( nVersion ) );
	Value( hti, nLevel, "Flags", Hex( nFlags, 6 ) );
}

// -------------------------------------------------------------------------------------------------------------------------
// box table

enum class EBoxKind { BK_LEAF, BK_CONTAINER, BK_FULLCONTAINER };
typedef void (CMOVParser::*BoxDecoder)( int hti, CBoxReader& r );

#pragma warning(push)
#pragma warning(disable: 4371) // informational (/Wall): pointer to member layout differs from compilers before VS 2015, irrelevant here
struct CMOVIsoBoxDesc {
	FOURCC fcc;
	const char* sName;
	EBoxKind eKind;
	BoxDecoder pDecoder;
	bool bTopLevel; // also handled when found in the QuickTime atom loops of MOVParser.cpp (otherwise only inside other ISO boxes)
};
#pragma warning(pop)

/*static*/ const CMOVIsoBoxDesc* CMOVParser::FindIsoBox( FOURCC fcc )
{
	typedef CMOVParser P;
	static const CMOVIsoBoxDesc boxes[] = {
		// fragmented MP4 / segments
		{ FCC('styp'), "Segment Type", EBoxKind::BK_LEAF, &P::Box_ftyp, true },
		{ FCC('sidx'), "Segment Index", EBoxKind::BK_LEAF, &P::Box_sidx, true },
		{ FCC('ssix'), "Subsegment Index", EBoxKind::BK_LEAF, &P::Box_ssix, true },
		{ FCC('moof'), "Movie Fragment", EBoxKind::BK_CONTAINER, nullptr, true },
		{ FCC('mfhd'), "Movie Fragment Header", EBoxKind::BK_LEAF, &P::Box_mfhd, false },
		{ FCC('traf'), "Track Fragment", EBoxKind::BK_CONTAINER, nullptr, false },
		{ FCC('tfhd'), "Track Fragment Header", EBoxKind::BK_LEAF, &P::Box_tfhd, false },
		{ FCC('tfdt'), "Track Fragment Decode Time", EBoxKind::BK_LEAF, &P::Box_tfdt, false },
		{ FCC('trun'), "Track Fragment Run", EBoxKind::BK_LEAF, &P::Box_trun, false },
		{ FCC('mvex'), "Movie Extends", EBoxKind::BK_CONTAINER, nullptr, true },
		{ FCC('mehd'), "Movie Extends Header", EBoxKind::BK_LEAF, &P::Box_mehd, false },
		{ FCC('trex'), "Track Extends", EBoxKind::BK_LEAF, &P::Box_trex, false },
		{ FCC('leva'), "Level Assignment", EBoxKind::BK_LEAF, &P::Box_hex, false },
		{ FCC('mfra'), "Movie Fragment Random Access", EBoxKind::BK_CONTAINER, nullptr, true },
		{ FCC('tfra'), "Track Fragment Random Access", EBoxKind::BK_LEAF, &P::Box_tfra, false },
		{ FCC('mfro'), "Movie Fragment Random Access Offset", EBoxKind::BK_LEAF, &P::Box_mfro, false },
		{ FCC('emsg'), "Event Message", EBoxKind::BK_LEAF, &P::Box_emsg, true },
		{ FCC('prft'), "Producer Reference Time", EBoxKind::BK_LEAF, &P::Box_prft, true },
		{ FCC('uuid'), "User Extension", EBoxKind::BK_LEAF, &P::Box_uuid, true },
		// sample tables
		{ FCC('stsd'), "Sample Description", EBoxKind::BK_LEAF, &P::Box_stsd, true },
		{ FCC('stts'), "Decoding Time To Sample", EBoxKind::BK_LEAF, &P::Box_stts, true },
		{ FCC('ctts'), "Composition Time To Sample", EBoxKind::BK_LEAF, &P::Box_ctts, true },
		{ FCC('cslg'), "Composition To Decode", EBoxKind::BK_LEAF, &P::Box_cslg, true },
		{ FCC('stss'), "Sync Samples (Key Frames)", EBoxKind::BK_LEAF, &P::Box_stss, true },
		{ FCC('stps'), "Partial Sync Samples", EBoxKind::BK_LEAF, &P::Box_stss, true },
		{ FCC('stsc'), "Sample To Chunk", EBoxKind::BK_LEAF, &P::Box_stsc, true },
		{ FCC('stsz'), "Sample Sizes", EBoxKind::BK_LEAF, &P::Box_stsz, true },
		{ FCC('stz2'), "Compact Sample Sizes", EBoxKind::BK_LEAF, &P::Box_stz2, true },
		{ FCC('stco'), "Chunk Offsets", EBoxKind::BK_LEAF, &P::Box_stco, true },
		{ FCC('co64'), "Chunk Offsets (64-bit)", EBoxKind::BK_LEAF, &P::Box_co64, true },
		{ FCC('stsh'), "Shadow Sync Samples", EBoxKind::BK_LEAF, &P::Box_stsh, true },
		{ FCC('sdtp'), "Sample Dependency Types", EBoxKind::BK_LEAF, &P::Box_sdtp, true },
		{ FCC('subs'), "Sub-Sample Information", EBoxKind::BK_LEAF, &P::Box_subs, true },
		{ FCC('sbgp'), "Sample To Group", EBoxKind::BK_LEAF, &P::Box_sbgp, true },
		{ FCC('sgpd'), "Sample Group Description", EBoxKind::BK_LEAF, &P::Box_sgpd, true },
		{ FCC('saiz'), "Sample Auxiliary Information Sizes", EBoxKind::BK_LEAF, &P::Box_saiz, true },
		{ FCC('saio'), "Sample Auxiliary Information Offsets", EBoxKind::BK_LEAF, &P::Box_saio, true },
		{ FCC('padb'), "Padding Bits", EBoxKind::BK_LEAF, &P::Box_hex, true },
		// common encryption
		{ FCC('senc'), "Sample Encryption", EBoxKind::BK_LEAF, &P::Box_senc, true },
		{ FCC('pssh'), "Protection System Specific Header", EBoxKind::BK_LEAF, &P::Box_pssh, true },
		{ FCC('sinf'), "Protection Scheme Information", EBoxKind::BK_CONTAINER, nullptr, false },
		{ FCC('frma'), "Original Format", EBoxKind::BK_LEAF, &P::Box_frma, false },
		{ FCC('schm'), "Scheme Type", EBoxKind::BK_LEAF, &P::Box_schm, false },
		{ FCC('schi'), "Scheme Information", EBoxKind::BK_CONTAINER, nullptr, false },
		{ FCC('tenc'), "Track Encryption", EBoxKind::BK_LEAF, &P::Box_tenc, false },
		// metadata
		{ FCC('keys'), "Metadata Keys", EBoxKind::BK_LEAF, &P::Box_keys, true },
		// sample entry children: codec configurations and extensions
		{ FCC('avcC'), "AVC (H.264) Configuration", EBoxKind::BK_LEAF, &P::Box_avcC, false },
		{ FCC('hvcC'), "HEVC (H.265) Configuration", EBoxKind::BK_LEAF, &P::Box_hvcC, false },
		{ FCC('lhvC'), "Layered HEVC Configuration", EBoxKind::BK_LEAF, &P::Box_lhvC, false },
		{ FCC('hvcE'), "Dolby Vision Enhancement Layer HEVC Configuration", EBoxKind::BK_LEAF, &P::Box_hvcC, false },
		{ FCC('avcE'), "Dolby Vision Enhancement Layer AVC Configuration", EBoxKind::BK_LEAF, &P::Box_avcC, false },
		{ FCC('av1C'), "AV1 Configuration", EBoxKind::BK_LEAF, &P::Box_av1C, false },
		{ FCC('vpcC'), "VP Codec Configuration", EBoxKind::BK_LEAF, &P::Box_vpcC, false },
		{ FCC('esds'), "Elementary Stream Descriptor", EBoxKind::BK_LEAF, &P::Box_esds, false },
		{ FCC('dOps'), "Opus Specific", EBoxKind::BK_LEAF, &P::Box_dOps, false },
		{ FCC('dac3'), "AC-3 Specific", EBoxKind::BK_LEAF, &P::Box_dac3, false },
		{ FCC('dec3'), "E-AC-3 Specific", EBoxKind::BK_LEAF, &P::Box_dec3, false },
		{ FCC('dac4'), "AC-4 Specific", EBoxKind::BK_LEAF, &P::Box_hex, false },
		{ FCC('dfLa'), "FLAC Specific", EBoxKind::BK_LEAF, &P::Box_dfLa, false },
		{ FCC('alac'), "Apple Lossless Configuration", EBoxKind::BK_LEAF, &P::Box_alac, false },
		{ FCC('chan'), "Audio Channel Layout", EBoxKind::BK_LEAF, &P::Box_chan, false },
		{ FCC('chnl'), "Channel Layout", EBoxKind::BK_LEAF, &P::Box_hex, false },
		{ FCC('wave'), "QuickTime Sound Decompression Parameters", EBoxKind::BK_LEAF, &P::Box_wave, false },
		{ FCC('enda'), "Audio Endianness", EBoxKind::BK_LEAF, &P::Box_enda, false },
		{ FCC('srat'), "Sampling Rate", EBoxKind::BK_LEAF, &P::Box_srat, false },
		{ FCC('colr'), "Colour Information", EBoxKind::BK_LEAF, &P::Box_colr, false },
		{ FCC('pasp'), "Pixel Aspect Ratio", EBoxKind::BK_LEAF, &P::Box_pasp, false },
		{ FCC('btrt'), "Bit Rate", EBoxKind::BK_LEAF, &P::Box_btrt, false },
		{ FCC('clap'), "Clean Aperture", EBoxKind::BK_LEAF, &P::Box_clap, false },
		{ FCC('fiel'), "Field Handling", EBoxKind::BK_LEAF, &P::Box_fiel, false },
		{ FCC('gama'), "Gamma", EBoxKind::BK_LEAF, &P::Box_gama, false },
		{ FCC('mdcv'), "Mastering Display Colour Volume", EBoxKind::BK_LEAF, &P::Box_mdcv, false },
		{ FCC('clli'), "Content Light Level", EBoxKind::BK_LEAF, &P::Box_clli, false },
		{ FCC('dvcC'), "Dolby Vision Configuration", EBoxKind::BK_LEAF, &P::Box_dvcC, false },
		{ FCC('dvvC'), "Dolby Vision Configuration", EBoxKind::BK_LEAF, &P::Box_dvcC, false },
		{ FCC('dvwC'), "Dolby Vision Configuration", EBoxKind::BK_LEAF, &P::Box_dvcC, false },
		{ FCC('ftab'), "Font Table", EBoxKind::BK_LEAF, &P::Box_ftab, false },
		{ FCC('vttC'), "WebVTT Configuration", EBoxKind::BK_LEAF, &P::Box_text, false },
		{ FCC('vlab'), "WebVTT Source Label", EBoxKind::BK_LEAF, &P::Box_text, false },
		{ FCC('st3d'), "Stereoscopic 3D Video", EBoxKind::BK_LEAF, &P::Box_st3d, false },
		{ FCC('sv3d'), "Spherical Video", EBoxKind::BK_CONTAINER, nullptr, false },
		{ FCC('svhd'), "Spherical Video Header", EBoxKind::BK_LEAF, &P::Box_svhd, false },
		{ FCC('proj'), "Projection", EBoxKind::BK_CONTAINER, nullptr, false }, // in 'sv3d' and in Apple 'vexu'
		{ FCC('prhd'), "Projection Header", EBoxKind::BK_LEAF, &P::Box_prhd, false },
		{ FCC('equi'), "Equirectangular Projection", EBoxKind::BK_LEAF, &P::Box_equi, false },
		{ FCC('cbmp'), "Cubemap Projection", EBoxKind::BK_LEAF, &P::Box_cbmp, false },
		{ FCC('mshp'), "Mesh Projection", EBoxKind::BK_LEAF, &P::Box_hex, false },
		{ FCC('vexu'), "Video Extended Usage (Apple spatial video)", EBoxKind::BK_CONTAINER, nullptr, false },
		{ FCC('eyes'), "Stereo View Information", EBoxKind::BK_CONTAINER, nullptr, false },
		{ FCC('stri'), "Stereo View Indicators", EBoxKind::BK_LEAF, &P::Box_stri, false },
		{ FCC('hero'), "Hero Eye", EBoxKind::BK_LEAF, &P::Box_hero, false },
		{ FCC('cams'), "Camera System", EBoxKind::BK_CONTAINER, nullptr, false },
		{ FCC('blin'), "Stereo Camera Baseline", EBoxKind::BK_LEAF, &P::Box_blin, false },
		{ FCC('cmfy'), "Viewing Comfort", EBoxKind::BK_CONTAINER, nullptr, false },
		{ FCC('dadj'), "Disparity Adjustment", EBoxKind::BK_LEAF, &P::Box_dadj, false },
		{ FCC('prji'), "Projection Information", EBoxKind::BK_LEAF, &P::Box_fcctype, false },
		{ FCC('pack'), "View Packing", EBoxKind::BK_CONTAINER, nullptr, false },
		{ FCC('pkin'), "View Packing Information", EBoxKind::BK_LEAF, &P::Box_fcctype, false },
		{ FCC('hfov'), "Horizontal Field of View", EBoxKind::BK_LEAF, &P::Box_hfov, false },
		{ FCC('SA3D'), "Spatial Audio", EBoxKind::BK_LEAF, &P::Box_hex, false },
		{ FCC('glbl'), "Global Codec Header", EBoxKind::BK_LEAF, &P::Box_hex, false },
		{ FCC('jpeg'), "JPEG Description", EBoxKind::BK_LEAF, &P::Box_hex, false },
		// Avid DNxHD/DNxHR sample entry extensions (QuickTime)
		{ FCC('ACLR'), "Avid Color Range", EBoxKind::BK_LEAF, &P::Box_hex, false },
		{ FCC('APRG'), "Avid Progressive", EBoxKind::BK_LEAF, &P::Box_hex, false },
		{ FCC('ARES'), "Avid Resolution (CID)", EBoxKind::BK_LEAF, &P::Box_hex, false },
		{ FCC('AVdh'), "Avid DNxHD Header", EBoxKind::BK_LEAF, &P::Box_hex, false },
		{ FCC('ADHR'), "Avid DNxHR Header", EBoxKind::BK_LEAF, &P::Box_hex, false },
		// HEIF / AVIF image items (in 'meta')
		{ FCC('pitm'), "Primary Item", EBoxKind::BK_LEAF, &P::Box_pitm, true },
		{ FCC('iinf'), "Item Information", EBoxKind::BK_LEAF, &P::Box_iinf, true },
		{ FCC('infe'), "Item Information Entry", EBoxKind::BK_LEAF, &P::Box_infe, false },
		{ FCC('iloc'), "Item Location", EBoxKind::BK_LEAF, &P::Box_iloc, true },
		{ FCC('iref'), "Item Reference", EBoxKind::BK_LEAF, &P::Box_iref, true },
		{ FCC('idat'), "Item Data", EBoxKind::BK_LEAF, &P::Box_idat, true },
		{ FCC('ipro'), "Item Protection", EBoxKind::BK_LEAF, &P::Box_ipro, true },
		{ FCC('grpl'), "Groups List", EBoxKind::BK_LEAF, &P::Box_grpl, true },
		{ FCC('iprp'), "Item Properties", EBoxKind::BK_CONTAINER, nullptr, true },
		{ FCC('ipco'), "Item Property Container", EBoxKind::BK_LEAF, &P::Box_ipco, false },
		{ FCC('ipma'), "Item Property Association", EBoxKind::BK_LEAF, &P::Box_ipma, false },
		{ FCC('ispe'), "Image Spatial Extents", EBoxKind::BK_LEAF, &P::Box_ispe, false },
		{ FCC('pixi'), "Pixel Information", EBoxKind::BK_LEAF, &P::Box_pixi, false },
		{ FCC('irot'), "Image Rotation", EBoxKind::BK_LEAF, &P::Box_irot, false },
		{ FCC('imir'), "Image Mirroring", EBoxKind::BK_LEAF, &P::Box_imir, false },
		{ FCC('auxC'), "Auxiliary Type", EBoxKind::BK_LEAF, &P::Box_auxC, false },
		{ FCC('lsel'), "Layer Selector", EBoxKind::BK_LEAF, &P::Box_lsel, false },
		{ FCC('a1op'), "AV1 Operating Point", EBoxKind::BK_LEAF, &P::Box_a1op, false },
		{ FCC('a1lx'), "AV1 Layered Image Indexing", EBoxKind::BK_LEAF, &P::Box_a1lx, false },
		{ FCC('rloc'), "Relative Location", EBoxKind::BK_LEAF, &P::Box_rloc, false },
		{ FCC('amve'), "Ambient Viewing Environment", EBoxKind::BK_LEAF, &P::Box_amve, false },
		{ FCC('cclv'), "Content Colour Volume", EBoxKind::BK_LEAF, &P::Box_cclv, false },
		{ FCC('udes'), "User Description", EBoxKind::BK_LEAF, &P::Box_udes, false },
		{ FCC('altt'), "Accessibility Text", EBoxKind::BK_LEAF, &P::Box_altt, false },
		{ FCC('iscl'), "Image Scaling", EBoxKind::BK_LEAF, &P::Box_iscl, false },
		{ FCC('tols'), "Target Output Layer Set", EBoxKind::BK_LEAF, &P::Box_tols, false },
		{ FCC('rref'), "Required Reference Types", EBoxKind::BK_LEAF, &P::Box_rref, false },
		{ FCC('crtt'), "Creation Time", EBoxKind::BK_LEAF, &P::Box_crtt, false },
		{ FCC('mdft'), "Modification Time", EBoxKind::BK_LEAF, &P::Box_crtt, false },
		{ FCC('oinf'), "Operating Points Information (L-HEVC)", EBoxKind::BK_LEAF, &P::Box_hex, false },
		{ FCC('ccst'), "Coding Constraints", EBoxKind::BK_LEAF, &P::Box_ccst, false },
		{ FCC('auxi'), "Auxiliary Track Type", EBoxKind::BK_LEAF, &P::Box_auxi, false },
		{ FCC('etyp'), "Extended Type", EBoxKind::BK_CONTAINER, nullptr, true },
		{ FCC('tyco'), "Type Combination", EBoxKind::BK_LEAF, &P::Box_tyco, false },
		{ FCC('mini'), "Minimized Image (low-overhead HEIF)", EBoxKind::BK_LEAF, &P::Box_hex, true },
		// further codec configurations
		{ FCC('vvcC'), "VVC Configuration", EBoxKind::BK_LEAF, &P::Box_vvcC, false },
		{ FCC('evcC'), "EVC Configuration", EBoxKind::BK_LEAF, &P::Box_evcC, false },
		{ FCC('ddts'), "DTS Specific", EBoxKind::BK_LEAF, &P::Box_ddts, false },
		{ FCC('dmlp'), "Dolby TrueHD (MLP) Specific", EBoxKind::BK_LEAF, &P::Box_dmlp, false },
		{ FCC('mhaC'), "MPEG-H 3D Audio Configuration", EBoxKind::BK_LEAF, &P::Box_mhaC, false },
		{ FCC('iacb'), "IAMF Configuration", EBoxKind::BK_LEAF, &P::Box_iacb, false },
		{ FCC('uncC'), "Uncompressed Frame Configuration", EBoxKind::BK_LEAF, &P::Box_uncC, false },
		{ FCC('cmpd'), "Component Definition", EBoxKind::BK_LEAF, &P::Box_cmpd, false },
		// loudness
		{ FCC('ludt'), "Loudness", EBoxKind::BK_CONTAINER, nullptr, false },
		{ FCC('tlou'), "Track Loudness Info", EBoxKind::BK_LEAF, &P::Box_loudness, false },
		{ FCC('alou'), "Album Loudness Info", EBoxKind::BK_LEAF, &P::Box_loudness, false },
		// chapters, track references, user data
		{ FCC('chpl'), "Chapter List (Nero)", EBoxKind::BK_LEAF, &P::Box_chpl, false },
		{ FCC('tref'), "Track Reference", EBoxKind::BK_LEAF, &P::Box_tref, true },
		{ FCC('loci'), "Location Information (3GPP)", EBoxKind::BK_LEAF, &P::Box_loci, false },
		{ FCC_XYZ, "Location (ISO 6709)", EBoxKind::BK_LEAF, &P::Box_xyz, false },
		{ FCC('yrrc'), "Recording Year (3GPP)", EBoxKind::BK_LEAF, &P::Box_yrrc, false },
		{ FCC('albm'), "Album (3GPP)", EBoxKind::BK_LEAF, &P::Box_albm, false },
		{ FCC('kind'), "Track Kind", EBoxKind::BK_LEAF, &P::Box_kind, false },
		{ FCC('XMP_'), "XMP Metadata", EBoxKind::BK_LEAF, &P::Box_xmp, false },
		{ FCC('sthd'), "Subtitle Media Header", EBoxKind::BK_LEAF, &P::Box_fullbox, true },
		{ FCC('nmhd'), "MP4 Null Media Header", EBoxKind::BK_LEAF, &P::Box_fullbox, false },
		{ FCC('pdin'), "Progressive Download Information", EBoxKind::BK_LEAF, &P::Box_pdin, true },
		// QuickTime base media information ('gmhd' children), free space, Smooth Streaming, further extensions
		{ FCC('tmcd'), "Timecode Media Information", EBoxKind::BK_CONTAINER, nullptr, false },
		{ FCC('tcmi'), "Timecode Media Information", EBoxKind::BK_LEAF, &P::Box_tcmi, false },
		{ FCC('text'), "Text Media Information", EBoxKind::BK_LEAF, &P::Box_hex, false },
		{ FCC('gpmd'), "GoPro Metadata Media Information", EBoxKind::BK_LEAF, &P::Box_hex, false },
		{ FCC('elng'), "Extended Language Tag", EBoxKind::BK_LEAF, &P::Box_elng, true },
		{ FCC('ID32'), "ID3v2 Metadata", EBoxKind::BK_LEAF, &P::Box_ID32, true },
		{ FCC('free'), "Free Space", EBoxKind::BK_LEAF, &P::Box_hex, false },
		{ FCC('skip'), "Free Space", EBoxKind::BK_LEAF, &P::Box_hex, false },
		{ FCC('edts'), "Edit", EBoxKind::BK_CONTAINER, nullptr, false }, // in 'trak' (called by CMOVParser::ReadEdtsChunk()) and 'traf' (not standard)
		{ FCC('elst'), "Edit List", EBoxKind::BK_LEAF, &P::Box_elst, false },
		{ FCC('trep'), "Track Extension Properties", EBoxKind::BK_LEAF, &P::Box_trep, false },
		{ FCC('assp'), "Alternative Startup Sequence Properties", EBoxKind::BK_LEAF, &P::Box_hex, false },
		{ FCC('wfex'), "Audio Format (WAVEFORMATEX, Smooth Streaming)", EBoxKind::BK_LEAF, &P::Box_wfex, false },
		{ FCC('dvc1'), "VC-1 Configuration", EBoxKind::BK_LEAF, &P::Box_dvc1, false },
		{ FCC('taic'), "TAI Clock Information", EBoxKind::BK_LEAF, &P::Box_taic, false },
		{ FCC('chrm'), "Chroma Information (QuickTime, undocumented)", EBoxKind::BK_LEAF, &P::Box_hex, false },
		// QuickTime: reference movies, compressed movie, clipping, preload settings, color table, ...
		{ FCC('mdra'), "Movie Data Reference", EBoxKind::BK_CONTAINER, nullptr, true },
		{ FCC('dref'), "Data References", EBoxKind::BK_LEAF, &P::Box_dref, false },
		{ FCC('rmra'), "Reference Movie", EBoxKind::BK_CONTAINER, nullptr, true },
		{ FCC('rmda'), "Reference Movie Descriptor", EBoxKind::BK_CONTAINER, nullptr, false },
		{ FCC('rdrf'), "Data Reference", EBoxKind::BK_LEAF, &P::Box_rdrf, false },
		{ FCC('rmqu'), "Quality", EBoxKind::BK_LEAF, &P::Box_rmqu, false },
		{ FCC('rmcs'), "CPU Speed", EBoxKind::BK_LEAF, &P::Box_rmcs, false },
		{ FCC('rmvc'), "Version Check", EBoxKind::BK_LEAF, &P::Box_rmvc, false },
		{ FCC('rmcd'), "Component Check", EBoxKind::BK_LEAF, &P::Box_rmcd, false },
		{ FCC('rmdr'), "Data Rate", EBoxKind::BK_LEAF, &P::Box_rmdr, false },
		{ FCC('rmla'), "Language", EBoxKind::BK_LEAF, &P::Box_rmla, false },
		{ FCC('rmag'), "Alternate Group", EBoxKind::BK_LEAF, &P::Box_rmag, false },
		{ FCC('cmov'), "Compressed Movie", EBoxKind::BK_CONTAINER, nullptr, true },
		{ FCC('dcom'), "Data Compression", EBoxKind::BK_LEAF, &P::Box_dcom, false },
		{ FCC('cmvd'), "Compressed Movie Data", EBoxKind::BK_LEAF, &P::Box_cmvd, false },
		{ FCC('clip'), "Clipping", EBoxKind::BK_CONTAINER, nullptr, true },
		{ FCC('crgn'), "Clipping Region", EBoxKind::BK_LEAF, &P::Box_crgn, false },
		{ FCC('matt'), "Track Matte", EBoxKind::BK_CONTAINER, nullptr, true },
		{ FCC('kmat'), "Compressed Matte", EBoxKind::BK_LEAF, &P::Box_kmat, false },
		{ FCC('load'), "Track Load Settings", EBoxKind::BK_LEAF, &P::Box_load, true },
		{ FCC('ctab'), "Color Table", EBoxKind::BK_LEAF, &P::Box_ctab, true },
		{ FCC('hmhd'), "Hint Media Header", EBoxKind::BK_LEAF, &P::Box_hmhd, true },
		{ FCC('tapt'), "Track Aperture Mode Dimensions", EBoxKind::BK_CONTAINER, nullptr, true },
		{ FCC('clef'), "Clean Aperture Dimensions", EBoxKind::BK_LEAF, &P::Box_tapt, false },
		{ FCC('prof'), "Production Aperture Dimensions", EBoxKind::BK_LEAF, &P::Box_tapt, false },
		{ FCC('enof'), "Encoded Pixels Dimensions", EBoxKind::BK_LEAF, &P::Box_tapt, false },
		{ FCC('imap'), "Input Map (non-primary Sources)", EBoxKind::BK_LEAF, &P::Box_imap, true },
		{ FCC('ptv '), "Print To Video", EBoxKind::BK_LEAF, &P::Box_ptv, false },
		{ FCC('xml '), "XML Metadata", EBoxKind::BK_LEAF, &P::Box_xml, true },
		{ FCC('bxml'), "Binary XML Metadata", EBoxKind::BK_LEAF, &P::Box_bxml, true },
		{ FCC('bmdc'), "Blackmagic Design Camera Information (private)", EBoxKind::BK_LEAF, &P::Box_hex, false },
	};
	for ( const auto& box : boxes )
		if ( box.fcc == fcc )
			return &box;
	return nullptr;
}

/*static*/ bool CMOVParser::IsIsoBox( FOURCC fcc )
{
	const CMOVIsoBoxDesc* p = FindIsoBox( fcc );
	return p && p->bTopLevel;
}

bool CMOVParser::SkipInvalidAtom( int hti, FOURCC fcc, DWORD nSize, DWORD& nParentSize ) const
{
	OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Invalid Atom Size " + Num( nSize ) + " for " + FCCToString( fcc ) + "!" );
	// the 8 header bytes are read already, there is no way to find the next atom
	const DWORD nRest = nParentSize - 8;
	nParentSize = 0;
	return nRest == 0 || ReadSeekFwdDump( nRest, hti );
}

bool CMOVParser::ReadIsoBox( int hti, FOURCC fcc, QWORD nBoxPos, DWORD nHeaderSize, DWORD nPayloadSize )
{
	if ( nPayloadSize > MAX_DECODE_BOX_SIZE ) {
		const CMOVIsoBoxDesc* d = FindIsoBox( fcc );
		const int htibox = OSNodeCreate( hti, nBoxPos, d ? ToString( d->sName ) : "Box", FCCToString( fcc ), (QWORD)nHeaderSize + nPayloadSize );
		OSNodeCreateAlert( htibox, CIOService::EPRIORITY::EP_WARNING, "Box too big to be decoded, skipped." );
		return ReadSeekFwdDump( nPayloadSize, htibox );
	}
	std::vector<BYTE> buffer( nPayloadSize + 1 );
	if ( nPayloadSize > 0 && !ReadBytes( buffer.data(), nPayloadSize, hti ) )
		return false;
	CBoxReader r( buffer.data(), nPayloadSize, nBoxPos + nHeaderSize );
	DecodeBox( hti, fcc, nBoxPos, nHeaderSize, r );
	return true;
}

void CMOVParser::DecodeBox( int hti, FOURCC fcc, QWORD nBoxPos, DWORD nHeaderSize, CBoxReader& r )
{
	const CMOVIsoBoxDesc* d = FindIsoBox( fcc );
	if ( !d && r.Size() == 0 && !IsTextFcc( fcc ) ) {
		const int htiempty = OSNodeCreate( hti, nBoxPos, "Empty Box", FccText( fcc ), (QWORD)nHeaderSize );
		OSNodeCreateAlert( htiempty, MOV_INFO, "Empty box with a type which is no text (" + Hex( MovBE32( reinterpret_cast<const BYTE*>( &fcc ) ), 8 ) + "), ignored." );
		return;
	}
	if ( !d && m_fccHandler == FCC('soun') && r.Size() <= 4 ) { // QuickTime 'wave': atom named after the sound format, 4 reserved bytes
		const int htifmt = OSNodeCreate( hti, nBoxPos, "Sound Format (QuickTime)", FccText( fcc ), (QWORD)nHeaderSize + r.Size() );
		HexValue( htifmt, 3, "Reserved", r, r.Remaining() );
		return;
	}
	const int htibox = OSNodeCreate( hti, nBoxPos, d ? ToString( d->sName ) : "??? Box", FccText( fcc ), (QWORD)nHeaderSize + r.Size() );
	if ( !d ) {
		OSNodeCreateAlert( htibox, CIOService::EPRIORITY::EP_WARNING, "Unknown Box!" );
		HexValue( htibox, 3, "Data", r, r.Remaining() );
		return;
	}
	if ( m_nDecodeDepth >= MAX_DECODE_DEPTH ) {
		OSNodeCreateAlert( htibox, CIOService::EPRIORITY::EP_ERROR, "Boxes nested too deeply, not decoded!" );
		r.Skip( r.Remaining() );
		return;
	}
	if ( fcc == FCC('moof') ) {
		m_bFragmented = true;
		m_nCurMoofPos = nBoxPos;
	}
	else if ( fcc == FCC('mvex') )
		m_bFragmented = true;
	++m_nDecodeDepth;
	switch ( d->eKind ) {
	case EBoxKind::BK_CONTAINER:
		DecodeChildBoxes( htibox, r );
		break;
	case EBoxKind::BK_FULLCONTAINER: {
		BYTE nVersion; DWORD nFlags;
		DecodeFullBoxHeader( htibox, r, nVersion, nFlags );
		DecodeChildBoxes( htibox, r );
		break; }
	case EBoxKind::BK_LEAF: {
		const FOURCC fccOuter = m_fccBox;
		m_fccBox = fcc;
		(this->*d->pDecoder)( htibox, r );
		m_fccBox = fccOuter;
		break; }
	}
	--m_nDecodeDepth;
	if ( r.Overrun() )
		OSNodeCreateAlert( htibox, CIOService::EPRIORITY::EP_ERROR, "Box too short, data missing!" );
	else if ( r.Remaining() > 0 ) {
		OSNodeCreateAlert( htibox, CIOService::EPRIORITY::EP_WARNING, "Additional Data " + Num( r.Remaining() ) );
		HexValue( htibox, 3, "Additional Data", r, r.Remaining() );
	}
}

void CMOVParser::DecodeChildBoxes( int hti, CBoxReader& r )
{
	while ( r.Remaining() >= 8 ) {
		const QWORD nPos = r.FilePos();
		QWORD nSize = r.U32();
		const FOURCC fcc = r.Fcc();
		DWORD nHeaderSize = 8;
		if ( nSize == 1 ) {
			nSize = r.U64();
			nHeaderSize = 16;
		}
		else if ( nSize == 0 ) // to the end of the parent
			nSize = (QWORD)r.Remaining() + 8;
		if ( fcc == 0 && nSize == 8 ) { // QuickTime terminator atom (e.g. at the end of 'wave')
			OSNodeCreateValue( hti, 3, "Terminator Atom" );
			continue;
		}
		if ( r.Overrun() || nSize < nHeaderSize || nSize - nHeaderSize > r.Remaining() ) {
			OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Invalid Box Size " + Num( nSize ) + " for " + FccText( fcc ) + "!" );
			HexValue( hti, 3, "Rest", r, r.Remaining() );
			return;
		}
		CBoxReader sub = r.Sub( static_cast<DWORD>( nSize - nHeaderSize ) );
		const bool bTraf = fcc == FCC('traf');
		if ( bTraf ) {
			m_Tfhd = TfhdDefaults(); // tfhd defaults are valid for one track fragment only
			m_nCurTraf = (size_t)-1;
			if ( m_vTrafs.size() < MAX_RECORDS ) {
				FragTraf traf;
				traf.nMoofPos = m_nCurMoofPos;
				m_vTrafs.push_back( traf );
				m_nCurTraf = m_vTrafs.size() - 1;
			}
		}
		DecodeBox( hti, fcc, nPos, nHeaderSize, sub );
		if ( bTraf )
			m_nCurTraf = (size_t)-1;
	}
	if ( r.Remaining() == 4 && r.Data()[0] == 0 && r.Data()[1] == 0 && r.Data()[2] == 0 && r.Data()[3] == 0 ) {
		r.Skip( 4 ); // QuickTime 32-bit zero terminator (e.g. at the end of 'udta')
		OSNodeCreateValue( hti, 3, "Terminator" );
	}
	else if ( r.Remaining() > 0 ) {
		OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_WARNING, "Additional Data " + Num( r.Remaining() ) );
		HexValue( hti, 3, "Additional Data", r, r.Remaining() );
	}
}

// -------------------------------------------------------------------------------------------------------------------------
// fragmented MP4

void CMOVParser::Box_ftyp( int hti, CBoxReader& r ) 
{
	Value( hti, 2, "MajorBrand", FCCToString( r.Fcc() ) );
	Value( hti, 2, "MinorVersion", Num( r.U32() ) );
	std::string s;
	while ( r.Remaining() >= 4 )
		s += (s.empty() ? "" : " ") + FCCToString( r.Fcc() );
	Value( hti, 2, "CompatibleBrands", s );
}

void CMOVParser::Box_sidx( int hti, CBoxReader& r )
{
	BYTE v; DWORD f;
	DecodeFullBoxHeader( hti, r, v, f );
	Value( hti, 2, "ReferenceID", Num( r.U32() ) );
	const DWORD nTimescale = r.U32();
	Value( hti, 3, "Timescale", Num( nTimescale ) );
	QWORD nTime = v == 0 ? r.U32() : r.U64();
	const QWORD nFirstOffset = v == 0 ? r.U32() : r.U64();
	Value( hti, 2, "EarliestPresentationTime", Num( nTime ) + Seconds( nTime, nTimescale ) );
	Value( hti, 3, "FirstOffset", Num( nFirstOffset ) );
	r.Skip( 2 ); // reserved
	const WORD nCount = r.U16();
	Value( hti, 2, "ReferenceCount", Num( nCount ) );
	QWORD nTotalSize = 0, nTotalDuration = 0;
	for ( DWORD i = 0; i < nCount && !r.Overrun(); ++i ) {
		const DWORD a = r.U32(), nDuration = r.U32(), c = r.U32();
		if ( m_bTopLevelBox && m_nDecodeDepth == 1 && !r.Overrun() && m_vSidx.size() < MAX_RECORDS ) // references relative to the end of this box
			m_vSidx.push_back( { r.EndFilePos() + nFirstOffset + nTotalSize, (QWORD)(a & 0x7fffffff), (a & 0x80000000) != 0 } );
		nTotalSize += a & 0x7fffffff;
		nTotalDuration += nDuration;
		if ( ShowEntry( i ) )
			OSNodeCreateValue( hti, "Reference #" + Num( i + 1 ) + ": " + ((a & 0x80000000) ? "index" : "media") + ", Size " + Num( a & 0x7fffffff )
				+ ", Duration " + Num( nDuration ) + Seconds( nDuration, nTimescale ) + ((c & 0x80000000) ? ", starts with SAP type " + Num( c >> 28 & 7 ) : ", no SAP")
				+ ((c & 0x0fffffff) ? ", SAP delta " + Num( c & 0x0fffffff ) : "") );
	}
	MoreEntries( hti, Settings.nTraceIdx1Entries, nCount );
	Value( hti, 2, "Total", Num( nTotalSize ) + " bytes, duration " + Num( nTotalDuration ) + Seconds( nTotalDuration, nTimescale ) );
}

void CMOVParser::Box_ssix( int hti, CBoxReader& r )
{
	BYTE v; DWORD f;
	DecodeFullBoxHeader( hti, r, v, f );
	const DWORD nCount = r.U32();
	Value( hti, 2, "SubsegmentCount", Num( nCount ) );
	for ( DWORD i = 0; i < nCount && !r.Overrun(); ++i ) {
		const DWORD nRanges = r.U32();
		std::string s;
		for ( DWORD j = 0; j < nRanges && !r.Overrun(); ++j ) {
			const DWORD n = r.U32();
			if ( j < 8 )
				s += " L" + Num( n >> 24 ) + ":" + Num( n & 0xffffff );
		}
		if ( ShowEntry( i ) )
			OSNodeCreateValue( hti, "Subsegment #" + Num( i + 1 ) + ": " + Num( nRanges ) + " ranges" + s );
	}
	MoreEntries( hti, Settings.nTraceIdx1Entries, nCount );
}

void CMOVParser::Box_mfhd( int hti, CBoxReader& r )
{
	BYTE v; DWORD f;
	DecodeFullBoxHeader( hti, r, v, f );
	const DWORD nSequence = r.U32();
	Value( hti, 2, "SequenceNumber", Num( nSequence ) );
	if ( !r.Overrun() && m_vMfhd.size() < MAX_RECORDS )
		m_vMfhd.push_back( { nSequence, m_nCurMoofPos } );
}

void CMOVParser::Box_tfhd( int hti, CBoxReader& r ) 
{
	BYTE v; DWORD f;
	DecodeFullBoxHeader( hti, r, v, f );
	m_Tfhd = TfhdDefaults();
	m_Tfhd.nTrackID = r.U32();
	m_Tfhd.nBase = m_Tfhd.nNext = m_nCurMoofPos; // default-base-is-moof, also correct for the first 'traf' without a base offset
	if ( m_nCurTraf < m_vTrafs.size() )
		m_vTrafs[m_nCurTraf].nTrackID = m_Tfhd.nTrackID;
	Value( hti, 2, "TrackID", Num( m_Tfhd.nTrackID ) );
	if ( f & 0x000001 ) {
		m_Tfhd.nBase = m_Tfhd.nNext = r.U64();
		Value( hti, 3, "BaseDataOffset", Num( m_Tfhd.nBase ) );
	}
	if ( f & 0x000002 )
		Value( hti, 3, "SampleDescriptionIndex", Num( r.U32() ) );
	if ( f & 0x000008 ) {
		m_Tfhd.bDuration = true;
		m_Tfhd.nDuration = r.U32();
		Value( hti, 3, "DefaultSampleDuration", Num( m_Tfhd.nDuration ) );
	}
	if ( f & 0x000010 ) {
		m_Tfhd.bSize = true;
		m_Tfhd.nSize = r.U32();
		Value( hti, 3, "DefaultSampleSize", Num( m_Tfhd.nSize ) );
	}
	if ( f & 0x000020 ) {
		m_Tfhd.bFlags = true;
		m_Tfhd.nFlags = r.U32();
		Value( hti, 3, "DefaultSampleFlags", SampleFlags( m_Tfhd.nFlags ) );
	}
	if ( f & 0x010000 )
		Value( hti, 2, "DurationIsEmpty", "yes" );
	if ( f & 0x020000 )
		Value( hti, 3, "DefaultBaseIsMoof", "yes" );
}

void CMOVParser::Box_tfdt( int hti, CBoxReader& r )
{
	BYTE v; DWORD f;
	DecodeFullBoxHeader( hti, r, v, f );
	const QWORD nTime = v == 1 ? r.U64() : (QWORD)r.U32();
	Value( hti, 2, "BaseMediaDecodeTime", Num( nTime ) );
	if ( m_nCurTraf < m_vTrafs.size() && !r.Overrun() ) {
		m_vTrafs[m_nCurTraf].bTfdt = true;
		m_vTrafs[m_nCurTraf].nTfdt = nTime;
	}
	if ( !r.Overrun() )
		for ( MOVTrack& t : m_vTracks )
			if ( t.nTrackID == m_Tfhd.nTrackID )
				t.nFragDts = nTime; // decoding time of the first sample of the following 'trun'
}

void CMOVParser::Box_trun( int hti, CBoxReader& r )
{
	BYTE v; DWORD f;
	DecodeFullBoxHeader( hti, r, v, f );
	const DWORD nCount = r.U32();
	Value( hti, 2, "SampleCount", Num( nCount ) );
	long nDataOffset = 0;
	DWORD nFirstFlags = 0;
	if ( f & 0x000001 ) {
		nDataOffset = r.S32();
		Value( hti, 3, "DataOffset", Num( nDataOffset ) );
	}
	if ( f & 0x000004 ) {
		nFirstFlags = r.U32();
		Value( hti, 3, "FirstSampleFlags", SampleFlags( nFirstFlags ) );
	}

	// defaults for fields not present per sample: tfhd, then trex of the track
	TrexDefaults trex;
	auto it = m_mTrex.find( m_Tfhd.nTrackID );
	if ( it != m_mTrex.end() )
		trex = it->second;
	const DWORD nDefDuration = m_Tfhd.bDuration ? m_Tfhd.nDuration : trex.nDuration;
	const DWORD nDefSize = m_Tfhd.bSize ? m_Tfhd.nSize : trex.nSize;
	const DWORD nDefFlags = m_Tfhd.bFlags ? m_Tfhd.nFlags : trex.nFlags;
	// sample locations and sync flags of the video and audio tracks for the per sample analysis (FinishVideoSamples, FinishAudioSamples)
	MOVTrack* pVideo = nullptr;
	for ( MOVTrack& t : m_vTracks )
		if ( t.nTrackID == m_Tfhd.nTrackID && (t.fccHandler == FCC('vide') || t.fccHandler == FCC('soun')) )
			pVideo = &t;
	const size_t nMaxFrag = Settings.nVerbosity >= 4 ? MAX_CHECK_SAMPLES : MAX_VIDEO_SAMPLES;
	QWORD nSamplePos = (f & 0x000001) ? m_Tfhd.nBase + (QWORD)(long long)nDataOffset : m_Tfhd.nNext;
	auto AddSample = [&]( DWORD i, DWORD nSize, DWORD nFlags, DWORD nDuration, long long nCto ) {
		if ( !pVideo )
			return;
		++pVideo->nFragSamples;
		const DWORD nSampleFlags = (f & 0x000400) ? nFlags : (i == 0 && (f & 0x000004)) ? nFirstFlags : nDefFlags;
		if ( pVideo->vFragSamples.size() < nMaxFrag )
			pVideo->vFragSamples.push_back( { nSamplePos, nSize, (nSampleFlags & 0x10000) == 0, pVideo->nFragDts, nCto, (BYTE)((nSampleFlags >> 20) & 0xFF) } );
		pVideo->nFragDts += nDuration;
	};
	if ( pVideo && (f & 0x000800) )
		pVideo->bFragCto = true;
	if ( (f & 0x000f00) == 0 ) { // all samples use the defaults
		DWORD nAdded = 0;
		for ( ; nAdded < nCount && pVideo && pVideo->vFragSamples.size() < nMaxFrag; ++nAdded ) {
			AddSample( nAdded, nDefSize, 0, nDefDuration, 0 );
			nSamplePos += nDefSize;
		}
		if ( pVideo ) {
			pVideo->nFragSamples += nCount - nAdded;
			pVideo->nFragDts += (QWORD)(nCount - nAdded) * nDefDuration;
		}
		m_Tfhd.nNext = ((f & 0x000001) ? m_Tfhd.nBase + (QWORD)(long long)nDataOffset : m_Tfhd.nNext) + (QWORD)nCount * nDefSize;
	}

	const bool bPerSample = (f & 0x000f00) != 0; // without per sample fields all samples use the defaults
	QWORD nTotalDuration = 0, nTotalSize = 0;
	if ( !bPerSample ) {
		nTotalDuration = (QWORD)nCount * nDefDuration;
		nTotalSize = (QWORD)nCount * nDefSize;
	}
	// with per sample fields every entry reads data, so Overrun() ends the loop for bogus counts
	for ( DWORD i = 0; i < nCount && !r.Overrun() && (bPerSample || ShowEntry( i )); ++i ) {
		const DWORD nDuration = (f & 0x000100) ? r.U32() : nDefDuration;
		const DWORD nSize = (f & 0x000200) ? r.U32() : nDefSize;
		const DWORD nFlags = (f & 0x000400) ? r.U32() : 0;
		const DWORD nOffset = (f & 0x000800) ? r.U32() : 0;
		if ( bPerSample ) {
			nTotalDuration += nDuration;
			nTotalSize += nSize;
			AddSample( i, nSize, nFlags, nDuration, (long long)(long)nOffset ); // signed: version 1, version 0 is often written signed
			nSamplePos += nSize;
		}
		if ( ShowEntry( i ) ) {
			std::string s = "Sample #" + Num( i + 1 ) + ": Duration " + Num( nDuration ) + ", Size " + Num( nSize );
			if ( f & 0x000400 )
				s += ", Flags " + SampleFlags( nFlags );
			if ( f & 0x000800 )
				s += ", CompositionOffset " + (v == 0 ? Num( nOffset ) : Num( static_cast<decltype( r.S32() )>( nOffset ) ));
			OSNodeCreateValue( hti, s );
		}
	}
	if ( bPerSample )
		m_Tfhd.nNext = nSamplePos;
	MoreEntries( hti, Settings.nTraceIdx1Entries, nCount );
	Value( hti, 2, "Total", Num( nTotalSize ) + " bytes, duration " + Num( nTotalDuration ) );
	if ( m_nCurTraf < m_vTrafs.size() ) {
		FragTraf& traf = m_vTrafs[m_nCurTraf];
		traf.nDuration += nTotalDuration;
		traf.nSamples += nCount;
		if ( nCount > 0 && !(f & 0x000100) && nDefDuration == 0 )
			traf.bDurationUnknown = true;
	}
}

void CMOVParser::Box_mehd( int hti, CBoxReader& r ) 
{
	BYTE v; DWORD f;
	DecodeFullBoxHeader( hti, r, v, f );
	Value( hti, 2, "FragmentDuration", Num( v == 1 ? r.U64() : (QWORD)r.U32() ) );
}

void CMOVParser::Box_trex( int hti, CBoxReader& r )
{
	BYTE v; DWORD f;
	DecodeFullBoxHeader( hti, r, v, f );
	const DWORD nTrackID = r.U32();
	Value( hti, 2, "TrackID", Num( nTrackID ) );
	Value( hti, 3, "DefaultSampleDescriptionIndex", Num( r.U32() ) );
	TrexDefaults trex;
	trex.nDuration = r.U32();
	trex.nSize = r.U32();
	trex.nFlags = r.U32();
	Value( hti, 3, "DefaultSampleDuration", Num( trex.nDuration ) );
	Value( hti, 3, "DefaultSampleSize", Num( trex.nSize ) );
	Value( hti, 3, "DefaultSampleFlags", SampleFlags( trex.nFlags ) );
	m_mTrex[nTrackID] = trex;
}

void CMOVParser::Box_tfra( int hti, CBoxReader& r ) 
{
	BYTE v; DWORD f;
	DecodeFullBoxHeader( hti, r, v, f );
	Value( hti, 2, "TrackID", Num( r.U32() ) );
	const DWORD nSizes = r.U32();
	const DWORD nTrafSize = (nSizes >> 4 & 3) + 1, nTrunSize = (nSizes >> 2 & 3) + 1, nSampleSize = (nSizes & 3) + 1;
	const DWORD nCount = r.U32();
	Value( hti, 2, "NumberOfEntries", Num( nCount ) );
	for ( DWORD i = 0; i < nCount && !r.Overrun(); ++i ) {
		const QWORD nTime = v == 1 ? r.U64() : r.U32();
		const QWORD nOffset = v == 1 ? r.U64() : r.U32();
		const QWORD nTraf = r.UN( nTrafSize ), nTrun = r.UN( nTrunSize ), nSample = r.UN( nSampleSize );
		if ( ShowEntry( i ) )
			OSNodeCreateValue( hti, "Entry #" + Num( i + 1 ) + ": Time " + Num( nTime ) + ", MoofOffset " + Num( nOffset )
				+ ", Traf " + Num( nTraf ) + ", Trun " + Num( nTrun ) + ", Sample " + Num( nSample ) );
	}
	MoreEntries( hti, Settings.nTraceIdx1Entries, nCount );
}

void CMOVParser::Box_mfro( int hti, CBoxReader& r ) 
{
	BYTE v; DWORD f;
	DecodeFullBoxHeader( hti, r, v, f );
	Value( hti, 2, "MfraSize", Num( r.U32() ) );
}

void CMOVParser::Box_emsg( int hti, CBoxReader& r ) 
{
	BYTE v; DWORD f;
	DecodeFullBoxHeader( hti, r, v, f );
	if ( v == 0 ) {
		Value( hti, 2, "SchemeIdUri", Utf8( r.CString() ) );
		Value( hti, 2, "Value", Utf8( r.CString() ) );
		const DWORD nTimescale = r.U32();
		Value( hti, 3, "Timescale", Num( nTimescale ) );
		const DWORD nDelta = r.U32();
		Value( hti, 2, "PresentationTimeDelta", Num( nDelta ) + Seconds( nDelta, nTimescale ) );
		const DWORD nDuration = r.U32();
		Value( hti, 2, "EventDuration", nDuration == 0xffffffff ? "unknown" : Num( nDuration ) + Seconds( nDuration, nTimescale ) );
		Value( hti, 3, "ID", Num( r.U32() ) );
	}
	else {
		const DWORD nTimescale = r.U32();
		Value( hti, 3, "Timescale", Num( nTimescale ) );
		const QWORD nTime = r.U64();
		Value( hti, 2, "PresentationTime", Num( nTime ) + Seconds( nTime, nTimescale ) );
		const DWORD nDuration = r.U32();
		Value( hti, 2, "EventDuration", nDuration == 0xffffffff ? "unknown" : Num( nDuration ) + Seconds( nDuration, nTimescale ) );
		Value( hti, 3, "ID", Num( r.U32() ) );
		Value( hti, 2, "SchemeIdUri", Utf8( r.CString() ) );
		Value( hti, 2, "Value", Utf8( r.CString() ) );
	}
	HexValue( hti, 3, "MessageData", r, r.Remaining() );
}

void CMOVParser::Box_prft( int hti, CBoxReader& r ) 
{
	BYTE v; DWORD f;
	DecodeFullBoxHeader( hti, r, v, f );
	const char* sReference = "?";
	switch ( f ) {
	case 0: sReference = "encoder input"; break;
	case 1: sReference = "encoder output"; break;
	case 2: sReference = "finalized (moof)"; break;
	case 4: sReference = "written"; break;
	case 8: sReference = "arbitrary consistent"; break;
	case 24: sReference = "captured (external time source)"; break;
	}
	Value( hti, 2, "Reference", Hex( f, 2 ) + " (" + sReference + ")" );
	Value( hti, 2, "ReferenceTrackID", Num( r.U32() ) );
	const QWORD nNtp = r.U64();
	// NTP: seconds since 1900-01-01 in the upper 32 bits
	const std::string s = nNtp == 0 ? std::string( " (not set)" ) : " (" + FormatUTCDateTime( (long long)(nNtp >> 32) - 2208988800LL ) + " UTC)";
	Value( hti, 2, "NtpTimestamp", Num( nNtp ) + s );
	Value( hti, 2, "MediaTime", Num( v == 0 ? (QWORD)r.U32() : r.U64() ) );
}

void CMOVParser::Box_uuid( int hti, CBoxReader& r )
{
	static const struct { const char* sUuid; const char* sName; } uuids[] = {
		{ "6d1d9b05-42d5-44e6-80e2-141daff757b2", "Smooth Streaming Fragment Absolute Time ('tfxd')" },
		{ "d4807ef2-ca39-4695-8e54-26cb9e46a79f", "Smooth Streaming Fragment Reference ('tfrf')" },
		{ "a2394f52-5a9b-4f14-a244-6c427c648df4", "PIFF Sample Encryption" },
		{ "d08a4f18-10f3-4a82-b6c8-32d8aba183d3", "PIFF Protection System Specific Header" },
		{ "8974dbce-7be7-4c51-84f9-7148f9882554", "PIFF Track Encryption" },
		{ "be7acfcb-97a9-42e8-9c71-999491e3afac", "XMP Metadata" },
		{ "ffcc8263-f855-4a93-8814-587a02521fdd", "Spherical Video V1 (XML)" },
		{ "0537cdab-9d0c-4431-a72a-fa561f2a113e", "Sony PRO Metadata" },
		{ "50524f46-21d2-4fce-bb88-695cfac9c740", "Sony PROF" },
		{ "55534d54-21d2-4fce-bb88-695cfac9c740", "Sony USMT" },
	};
	const BYTE* p = r.Bytes( 16 );
	const std::string sUuid = Uuid( p );
	const char* sName = "unknown";
	for ( const auto& u : uuids )
		if ( sUuid == ToString( std::string( u.sUuid ) ) )
			sName = u.sName;
	Value( hti, 2, "ExtendedType", sUuid + " (" + sName + ")" );
	if ( sUuid == "6d1d9b05-42d5-44e6-80e2-141daff757b2" ) { // tfxd
		BYTE v; DWORD f;
		DecodeFullBoxHeader( hti, r, v, f );
		Value( hti, 2, "FragmentAbsoluteTime", Num( v == 1 ? r.U64() : (QWORD)r.U32() ) );
		Value( hti, 2, "FragmentDuration", Num( v == 1 ? r.U64() : (QWORD)r.U32() ) );
	}
	else if ( sUuid == "d4807ef2-ca39-4695-8e54-26cb9e46a79f" ) { // tfrf
		BYTE v; DWORD f;
		DecodeFullBoxHeader( hti, r, v, f );
		const BYTE nCount = r.U8();
		for ( DWORD i = 0; i < nCount && !r.Overrun(); ++i ) {
			const QWORD nTime = v == 1 ? r.U64() : r.U32();
			const QWORD nDuration = v == 1 ? r.U64() : r.U32();
			OSNodeCreateValue( hti, 3, "Next Fragment #" + Num( i + 1 ) + ": Time " + Num( nTime ) + ", Duration " + Num( nDuration ) );
		}
	}
	else if ( sUuid == "a2394f52-5a9b-4f14-a244-6c427c648df4" ) // PIFF senc, same layout as 'senc' (flags 1: AlgorithmID, IV size, KID)
		Box_senc( hti, r );
	else if ( sUuid == "d08a4f18-10f3-4a82-b6c8-32d8aba183d3" ) { // PIFF pssh
		BYTE v; DWORD f;
		DecodeFullBoxHeader( hti, r, v, f );
		const BYTE* pSystem = r.Bytes( 16 );
		Value( hti, 2, "SystemID", Uuid( pSystem ) + " (" + DrmSystem( pSystem ) + ")" );
		const DWORD nSize = r.U32();
		HexValue( hti, 3, "Data", r, nSize );
	}
	else if ( sUuid == "be7acfcb-97a9-42e8-9c71-999491e3afac" || sUuid == "ffcc8263-f855-4a93-8814-587a02521fdd" ) { // XML text
		const DWORD n = r.Remaining();
		XmlText( hti, "XML", r.Bytes( n ), n );
	}
	else
		HexValue( hti, 3, "Data", r, r.Remaining() );
}

// -------------------------------------------------------------------------------------------------------------------------
// sample tables

void CMOVParser::Box_stts( int hti, CBoxReader& r )
{
	BYTE v; DWORD f;
	DecodeFullBoxHeader( hti, r, v, f );
	const DWORD nCount = r.U32();
	Value( hti, 3, "EntryCount", Num( nCount ) );
	QWORD nSamples = 0, nDuration = 0;
	MOVTrack* pTrack = CurTrack();
	if ( pTrack )
		pTrack->vStts.clear();
	for ( DWORD i = 0; i < nCount && !r.Overrun(); ++i ) {
		const DWORD nSampleCount = r.U32(), nDelta = r.U32();
		nSamples += nSampleCount;
		nDuration += (QWORD)nSampleCount * nDelta;
		if ( pTrack && !r.Overrun() ) {
			if ( nSampleCount && nDelta > pTrack->nSttsMaxDelta )
				pTrack->nSttsMaxDelta = nDelta;
			if ( pTrack->vStts.size() < MAX_TRACK_TABLE )
				pTrack->vStts.push_back( { nSampleCount, nDelta } );
			else
				pTrack->bCapped = true;
		}
		if ( ShowEntry( i ) )
			OSNodeCreateValue( hti, "Entry #" + Num( i + 1 ) + ": " + Num( nSampleCount ) + " samples, delta " + Num( nDelta ) );
	}
	MoreEntries( hti, Settings.nTraceIdx1Entries, nCount );
	Value( hti, 2, "Total", Num( nSamples ) + " samples, duration " + Num( nDuration ) + (nCount == 1 ? " (constant delta)" : "") );
	if ( pTrack ) {
		pTrack->bStts = true;
		pTrack->nSttsSamples = nSamples;
		pTrack->nSttsDuration = nDuration;
	}
}

void CMOVParser::Box_ctts( int hti, CBoxReader& r )
{
	BYTE v; DWORD f;
	DecodeFullBoxHeader( hti, r, v, f );
	if ( MOVTrack* pT = CurTrack() )
		pT->vCtts.clear();
	const DWORD nCount = r.U32();
	Value( hti, 2, "EntryCount", Num( nCount ) );
	QWORD nCttsSamples = 0;
	long long nMaxOffset = 0;
	for ( DWORD i = 0; i < nCount && !r.Overrun(); ++i ) {
		const DWORD nSampleCount = r.U32();
		const DWORD nRaw = r.U32();
		if ( r.Overrun() )
			break;
		nCttsSamples += nSampleCount;
		const long nSigned = static_cast<long>( nRaw ); // version 0: unsigned, but often written signed
		if ( nSampleCount && nSigned > nMaxOffset )
			nMaxOffset = nSigned;
		if ( MOVTrack* pT = CurTrack(); pT && pT->vCtts.size() < MAX_TRACK_TABLE )
			pT->vCtts.emplace_back( nSampleCount, (long long)nSigned );
		const std::string sOffset = v != 0 ? Num( nSigned ) : nSigned < 0 ? Num( nRaw ) + " (" + Num( nSigned ) + " signed)" : Num( nRaw );
		if ( ShowEntry( i ) )
			OSNodeCreateValue( hti, "Entry #" + Num( i + 1 ) + ": " + Num( nSampleCount ) + " samples, offset " + sOffset );
	}
	MoreEntries( hti, Settings.nTraceIdx1Entries, nCount );
	if ( MOVTrack* pTrack = CurTrack() ) {
		pTrack->bCtts = true;
		pTrack->nCttsSamples = nCttsSamples;
		pTrack->nCttsMaxOffset = nMaxOffset;
	}
}

void CMOVParser::Box_cslg( int hti, CBoxReader& r ) 
{
	BYTE v; DWORD f;
	DecodeFullBoxHeader( hti, r, v, f );
	static constexpr const char* sNames[] = { "CompositionToDTSShift", "LeastDecodeToDisplayDelta", "GreatestDecodeToDisplayDelta", "CompositionStartTime", "CompositionEndTime" };
	MOVTrack* pTrack = CurTrack();
	for ( size_t i = 0; i < 5; ++i ) {
		const long long n = v == 0 ? (long long)r.S32() : r.S64();
		Value( hti, 3, sNames[i], Num( n ) );
		if ( pTrack )
			pTrack->aCslg[i] = n;
	}
	if ( pTrack && !r.Overrun() )
		pTrack->bCslg = true;
}

void CMOVParser::Box_stss( int hti, CBoxReader& r )
{
	BYTE v; DWORD f;
	DecodeFullBoxHeader( hti, r, v, f );
	const DWORD nCount = r.U32();
	Value( hti, 2, "EntryCount", Num( nCount ) );
	std::string s;
	MOVTrack* pTrack = m_fccBox == FCC('stss') ? CurTrack() : nullptr; // not 'stps'
	if ( pTrack ) {
		pTrack->bStss = true;
		pTrack->nStssCount = 0;
		pTrack->vStss.clear();
	}
	for ( DWORD i = 0; i < nCount && !r.Overrun(); ++i ) {
		const DWORD n = r.U32();
		if ( pTrack && !r.Overrun() ) {
			++pTrack->nStssCount;
			if ( pTrack->vStss.size() < MAX_TRACK_TABLE )
				pTrack->vStss.push_back( n );
			else
				pTrack->bCapped = true;
		}
		if ( ShowEntry( i ) )
			s += (s.empty() ? "" : ", ") + Num( n );
	}
	if ( !s.empty() )
		Value( hti, 3, "SampleNumbers", s + (nCount > Settings.nTraceIdx1Entries ? ", ..." : "") );
}

void CMOVParser::Box_stsc( int hti, CBoxReader& r )
{
	BYTE v; DWORD f;
	DecodeFullBoxHeader( hti, r, v, f );
	const DWORD nCount = r.U32();
	Value( hti, 2, "EntryCount", Num( nCount ) );
	MOVTrack* pTrack = CurTrack();
	if ( pTrack ) {
		pTrack->bStsc = true;
		pTrack->vStsc.clear();
	}
	for ( DWORD i = 0; i < nCount && !r.Overrun(); ++i ) {
		const DWORD nFirstChunk = r.U32(), nSamples = r.U32(), nDesc = r.U32();
		if ( pTrack && !r.Overrun() ) {
			if ( pTrack->vStsc.size() < MAX_TRACK_TABLE )
				pTrack->vStsc.push_back( { nFirstChunk, nSamples, nDesc } );
			else
				pTrack->bCapped = true;
		}
		if ( ShowEntry( i ) )
			OSNodeCreateValue( hti, "Entry #" + Num( i + 1 ) + ": FirstChunk " + Num( nFirstChunk ) + ", SamplesPerChunk " + Num( nSamples ) + ", SampleDescriptionIndex " + Num( nDesc ) );
		if ( i == 0 && nFirstChunk != 1 )
			OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_WARNING, "First entry does not start with chunk 1!" );
	}
	MoreEntries( hti, Settings.nTraceIdx1Entries, nCount );
}

void CMOVParser::Box_stsz( int hti, CBoxReader& r )
{
	BYTE v; DWORD f;
	DecodeFullBoxHeader( hti, r, v, f );
	const DWORD nSampleSize = r.U32();
	const DWORD nCount = r.U32();
	Value( hti, 2, "SampleCount", Num( nCount ) );
	MOVTrack* pTrack = CurTrack();
	if ( pTrack ) {
		pTrack->bStsz = true;
		pTrack->nStszCount = nCount;
		pTrack->nStszConstant = nSampleSize;
		pTrack->nStszTotal = (QWORD)nSampleSize * nCount;
		pTrack->vStsz.clear();
	}
	if ( nSampleSize != 0 ) {
		Value( hti, 2, "SampleSize", Num( nSampleSize ) + " (constant)" );
		Value( hti, 2, "TotalSize", Num( (QWORD)nSampleSize * nCount ) );
		return;
	}
	QWORD nTotal = 0; DWORD nMax = 0;
	for ( DWORD i = 0; i < nCount && !r.Overrun(); ++i ) {
		const DWORD n = r.U32();
		nTotal += n;
		if ( pTrack && !r.Overrun() ) {
			if ( pTrack->vStsz.size() < MAX_TRACK_TABLE )
				pTrack->vStsz.push_back( n );
			else
				pTrack->bCapped = true;
		}
		if ( n > nMax )
			nMax = n;
		if ( ShowEntry( i ) )
			OSNodeCreateValue( hti, "Sample #" + Num( i + 1 ) + ": " + Num( n ) );
	}
	MoreEntries( hti, Settings.nTraceIdx1Entries, nCount );
	if ( pTrack )
		pTrack->nStszTotal = nTotal;
	Value( hti, 2, "TotalSize", Num( nTotal ) + ", max. sample " + Num( nMax ) + (nCount ? ", avg. " + Num( nTotal / nCount ) : "") );
}

void CMOVParser::Box_stz2( int hti, CBoxReader& r )
{
	BYTE v; DWORD f;
	DecodeFullBoxHeader( hti, r, v, f );
	r.Skip( 3 ); // reserved
	const BYTE nFieldSize = r.U8();
	const DWORD nCount = r.U32();
	Value( hti, 3, "FieldSize", Num( nFieldSize ) );
	Value( hti, 2, "SampleCount", Num( nCount ) );
	if ( nFieldSize != 4 && nFieldSize != 8 && nFieldSize != 16 ) {
		OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Invalid Field Size!" );
		HexValue( hti, 3, "Data", r, r.Remaining() );
		return;
	}
	QWORD nTotal = 0;
	MOVTrack* pTrack = CurTrack();
	if ( pTrack ) {
		pTrack->bStsz = true;
		pTrack->nStszCount = nCount;
		pTrack->nStszConstant = 0;
		pTrack->vStsz.clear();
	}
	for ( DWORD i = 0; i < nCount && !r.Overrun(); ++i ) {
		DWORD n;
		if ( nFieldSize == 4 ) {
			if ( !r.Has( 1 ) ) {
				r.Skip( 1 ); // sets overrun
				break;
			}
			const BYTE b = (i % 2 == 0) ? r.Data()[0] : r.U8(); // two entries per byte, high nibble first
			n = (i % 2 == 0) ? (DWORD)(b >> 4) : (DWORD)(b & 15);
			if ( i % 2 == 0 && i + 1 == nCount )
				r.Skip( 1 );
		}
		else
			n = (DWORD)r.UN( nFieldSize / 8u );
		nTotal += n;
		if ( pTrack && !r.Overrun() ) {
			if ( pTrack->vStsz.size() < MAX_TRACK_TABLE )
				pTrack->vStsz.push_back( n );
			else
				pTrack->bCapped = true;
		}
		if ( ShowEntry( i ) )
			OSNodeCreateValue( hti, "Sample #" + Num( i + 1 ) + ": " + Num( n ) );
	}
	MoreEntries( hti, Settings.nTraceIdx1Entries, nCount );
	Value( hti, 2, "TotalSize", Num( nTotal ) );
	if ( pTrack )
		pTrack->nStszTotal = nTotal;
}

void CMOVParser::Box_stco( int hti, CBoxReader& r ) { DecodeChunkOffsets( hti, r, false ); }
void CMOVParser::Box_co64( int hti, CBoxReader& r ) { DecodeChunkOffsets( hti, r, true ); }

void CMOVParser::DecodeChunkOffsets( int hti, CBoxReader& r, bool b64 )
{
	BYTE v; DWORD f;
	DecodeFullBoxHeader( hti, r, v, f );
	const DWORD nCount = r.U32();
	Value( hti, 2, "EntryCount", Num( nCount ) );
	const QWORD nFileSize = GetReadFileSize();
	DWORD nBeyondEOF = 0;
	MOVTrack* pTrack = CurTrack();
	if ( pTrack ) {
		pTrack->bStco = true;
		pTrack->nChunkCount = 0;
		pTrack->vChunks.clear();
	}
	for ( DWORD i = 0; i < nCount && !r.Overrun(); ++i ) {
		const QWORD n = b64 ? r.U64() : r.U32();
		if ( pTrack && !r.Overrun() ) {
			++pTrack->nChunkCount;
			if ( pTrack->vChunks.size() < MAX_TRACK_TABLE )
				pTrack->vChunks.push_back( n );
			else
				pTrack->bCapped = true;
		}
		if ( n >= nFileSize )
			++nBeyondEOF;
		if ( ShowEntry( i ) )
			OSNodeCreateValue( hti, "Chunk #" + Num( i + 1 ) + ": Offset " + Num( n ) );
	}
	MoreEntries( hti, Settings.nTraceIdx1Entries, nCount );
	if ( nBeyondEOF > 0 )
		OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, Num( nBeyondEOF ) + " chunk offsets point beyond the end of the file (truncated file?)!" );
}

void CMOVParser::Box_stsh( int hti, CBoxReader& r ) 
{
	BYTE v; DWORD f;
	DecodeFullBoxHeader( hti, r, v, f );
	const DWORD nCount = r.U32();
	Value( hti, 2, "EntryCount", Num( nCount ) );
	for ( DWORD i = 0; i < nCount && !r.Overrun(); ++i ) {
		const DWORD nShadowed = r.U32(), nSync = r.U32();
		if ( ShowEntry( i ) )
			OSNodeCreateValue( hti, "Entry #" + Num( i + 1 ) + ": Shadowed " + Num( nShadowed ) + ", Sync " + Num( nSync ) );
	}
	MoreEntries( hti, Settings.nTraceIdx1Entries, nCount );
}

void CMOVParser::Box_sdtp( int hti, CBoxReader& r )
{
	BYTE v; DWORD f;
	DecodeFullBoxHeader( hti, r, v, f );
	const DWORD nCount = r.Remaining(); // one byte per sample, count from stsz
	MOVTrack* pSdtp = m_nCurTraf == (size_t)-1 ? CurTrack() : nullptr; // not the 'sdtp' of a track fragment
	if ( pSdtp )
		pSdtp->vSdtp.clear();
	DWORD nIndependent = 0, nDisposable = 0;
	for ( DWORD i = 0; i < nCount; ++i ) {
		const BYTE b = r.U8();
		if ( pSdtp && pSdtp->vSdtp.size() < MAX_TRACK_TABLE )
			pSdtp->vSdtp.push_back( b );
		if ( (b >> 4 & 3) == 2 )
			++nIndependent;
		if ( (b >> 2 & 3) == 2 )
			++nDisposable;
		if ( ShowEntry( i ) )
			OSNodeCreateValue( hti, "Sample #" + Num( i + 1 ) + ": leading " + Num( (DWORD)(b >> 6) ) + ", depends on " + Num( (DWORD)(b >> 4 & 3) )
				+ ", depended on " + Num( (DWORD)(b >> 2 & 3) ) + ", redundancy " + Num( (DWORD)(b & 3) ) );
	}
	MoreEntries( hti, Settings.nTraceIdx1Entries, nCount );
	Value( hti, 2, "Samples", Num( nCount ) + ", independent " + Num( nIndependent ) + ", disposable " + Num( nDisposable ) );
	if ( MOVTrack* pTrack = CurTrack() ) {
		pTrack->bSdtp = true;
		pTrack->nSdtpCount = nCount;
	}
}

void CMOVParser::Box_subs( int hti, CBoxReader& r ) 
{
	BYTE v; DWORD f;
	DecodeFullBoxHeader( hti, r, v, f );
	const DWORD nCount = r.U32();
	Value( hti, 2, "EntryCount", Num( nCount ) );
	for ( DWORD i = 0; i < nCount && !r.Overrun(); ++i ) {
		const DWORD nDelta = r.U32();
		const WORD nSubs = r.U16();
		std::string s;
		for ( DWORD j = 0; j < nSubs && !r.Overrun(); ++j ) {
			const DWORD nSize = v == 1 ? r.U32() : r.U16();
			r.Skip( 2 + 4 ); // priority, discardable, codec specific parameters
			if ( j < 8 )
				s += " " + Num( nSize );
		}
		if ( ShowEntry( i ) )
			OSNodeCreateValue( hti, "Entry #" + Num( i + 1 ) + ": SampleDelta " + Num( nDelta ) + ", " + Num( nSubs ) + " sub-samples, sizes" + s );
	}
	MoreEntries( hti, Settings.nTraceIdx1Entries, nCount );
}

void CMOVParser::Box_sbgp( int hti, CBoxReader& r ) 
{
	BYTE v; DWORD f;
	DecodeFullBoxHeader( hti, r, v, f );
	const FOURCC fccType = r.Fcc();
	Value( hti, 2, "GroupingType", FCCToString( fccType ) );
	// sample table (not a track fragment): mapping of the grouping types checked against the bitstream (FinishVideoSamples)
	MOVTrack* pTrack = m_nCurTraf == (size_t)-1 && (fccType == FCC('roll') || fccType == FCC('rap ') || fccType == FCC('sync')) ? CurTrack() : nullptr;
	MOVTrack::SampleGroup* pGroup = nullptr;
	if ( pTrack ) {
		for ( MOVTrack::SampleGroup& g : pTrack->vGroups )
			if ( g.fcc == fccType )
				pGroup = &g;
		if ( !pGroup ) {
			pTrack->vGroups.emplace_back();
			pGroup = &pTrack->vGroups.back();
			pGroup->fcc = fccType;
		}
		pGroup->vMap.clear();
	}
	if ( v == 1 )
		Value( hti, 3, "GroupingTypeParameter", Num( r.U32() ) );
	const DWORD nCount = r.U32();
	Value( hti, 2, "EntryCount", Num( nCount ) );
	for ( DWORD i = 0; i < nCount && !r.Overrun(); ++i ) {
		const DWORD nSamples = r.U32(), nIndex = r.U32();
		if ( pGroup && !r.Overrun() && pGroup->vMap.size() < MAX_TRACK_TABLE )
			pGroup->vMap.emplace_back( nSamples, nIndex );
		if ( ShowEntry( i ) )
			OSNodeCreateValue( hti, "Entry #" + Num( i + 1 ) + ": " + Num( nSamples ) + " samples, group description index "
				+ (nIndex == 0 ? "0 (none)" : (nIndex > 0x10000 ? Num( nIndex - 0x10000 ) + " (fragment local)" : Num( nIndex ))) );
	}
	MoreEntries( hti, Settings.nTraceIdx1Entries, nCount );
}

void CMOVParser::Box_sgpd( int hti, CBoxReader& r )
{
	BYTE v; DWORD f;
	DecodeFullBoxHeader( hti, r, v, f );
	const FOURCC fccType = r.Fcc();
	Value( hti, 2, "GroupingType", FCCToString( fccType ) );
	DWORD nDefaultLength = 0;
	MOVTrack* pTrack = m_nCurTraf == (size_t)-1 && (fccType == FCC('roll') || fccType == FCC('rap ') || fccType == FCC('sync')) ? CurTrack() : nullptr;
	MOVTrack::SampleGroup* pGroup = nullptr;
	if ( pTrack ) {
		for ( MOVTrack::SampleGroup& g : pTrack->vGroups )
			if ( g.fcc == fccType )
				pGroup = &g;
		if ( !pGroup ) {
			pTrack->vGroups.emplace_back();
			pGroup = &pTrack->vGroups.back();
			pGroup->fcc = fccType;
		}
		pGroup->vValues.clear();
	}
	if ( v == 1 )
		Value( hti, 3, "DefaultLength", Num( nDefaultLength = r.U32() ) );
	else if ( v >= 2 )
		Value( hti, 3, "DefaultSampleDescriptionIndex", Num( r.U32() ) );
	const DWORD nCount = r.U32();
	Value( hti, 2, "EntryCount", Num( nCount ) );
	for ( DWORD i = 0; i < nCount && !r.Overrun(); ++i ) {
		DWORD nLength = nDefaultLength;
		if ( v == 1 && nDefaultLength == 0 )
			nLength = r.U32();
		else if ( v != 1 ) { // length implied by the grouping type
			if ( fccType == FCC('roll') || fccType == FCC('prol') )
				nLength = 2;
			else if ( fccType == FCC('seig') )
				nLength = r.Remaining() >= 20 && r.Data()[2] == 1 && r.Data()[3] == 0 && r.Remaining() > 20 ? 20 + 1u + r.Data()[20] : 20;
			else if ( fccType == FCC('rap ') || fccType == FCC('sync') || fccType == FCC('tele') )
				nLength = 1;
			else
				nLength = r.Remaining() / (nCount - i);
		}
		if ( nLength == 0 && v != 1 )
			break; // unknown grouping type and more entries than bytes left: no progress possible
		CBoxReader e = r.Sub( nLength );
		if ( pGroup && pGroup->vValues.size() < 65536 ) // value of the entry: 'roll' distance, 'rap ' byte, 'sync' NAL unit type
			pGroup->vValues.push_back( e.Remaining() < (fccType == FCC('roll') ? 2u : 1u) ? 0 : fccType == FCC('roll') ? (int)(short)((e.Data()[0] << 8) | e.Data()[1]) : fccType == FCC('sync') ? e.Data()[0] & 0x3f : (int)e.Data()[0] );
		if ( fccType == FCC('seig') && e.Remaining() >= 20 && e.Data()[2] == 1 ) { // protected: per sample IV size for 'senc' in this 'traf'
			m_Tfhd.bIVSize = true;
			m_Tfhd.nIVSize = e.Data()[3];
		}
		const int htie = ShowEntry( i ) ? OSNodeCreateValue( hti, "Entry #" + Num( i + 1 ) ) : hti;
		if ( !ShowEntry( i ) )
			continue;
		if ( (fccType == FCC('roll') || fccType == FCC('prol')) && nLength >= 2 )
			Value( htie, 3, "RollDistance", Num( e.S16() ) );
		else if ( fccType == FCC('seig') && nLength >= 20 ) {
			e.Skip( 1 );
			const BYTE b = e.U8();
			Value( htie, 3, "CryptByteBlock/SkipByteBlock", Num( (DWORD)(b >> 4) ) + "/" + Num( (DWORD)(b & 15) ) );
			const BYTE nProtected = e.U8(), nIVSize = e.U8();
			Value( htie, 3, "IsProtected", Num( nProtected ) );
			Value( htie, 3, "PerSampleIVSize", Num( nIVSize ) );
			Value( htie, 3, "KID", Uuid( e.Bytes( 16 ) ) );
			if ( nProtected && nIVSize == 0 ) {
				const BYTE nConstSize = e.U8();
				HexValue( htie, 3, "ConstantIV", e, nConstSize );
			}
		}
		else if ( fccType == FCC('rap ') && nLength >= 1 ) {
			const BYTE b = e.U8();
			Value( htie, 3, "NumLeadingSamplesKnown/NumLeadingSamples", Num( (DWORD)(b >> 7) ) + "/" + Num( (DWORD)(b & 0x7f) ) );
		}
		else if ( fccType == FCC('sync') && nLength >= 1 )
			Value( htie, 3, "NAL Unit Type", Num( (DWORD)(e.U8() & 0x3f) ) );
		else
			HexValue( htie, 3, "Data", e, e.Remaining() );
	}
	MoreEntries( hti, Settings.nTraceIdx1Entries, nCount );
}

void CMOVParser::Box_saiz( int hti, CBoxReader& r ) 
{
	BYTE v; DWORD f;
	DecodeFullBoxHeader( hti, r, v, f );
	if ( f & 1 ) {
		Value( hti, 3, "AuxInfoType", FCCToString( r.Fcc() ) );
		Value( hti, 3, "AuxInfoTypeParameter", Num( r.U32() ) );
	}
	const BYTE nDefault = r.U8();
	const DWORD nCount = r.U32();
	Value( hti, 3, "DefaultSampleInfoSize", Num( nDefault ) );
	Value( hti, 2, "SampleCount", Num( nCount ) );
	if ( nDefault == 0 ) {
		for ( DWORD i = 0; i < nCount && !r.Overrun(); ++i ) {
			const BYTE n = r.U8();
			if ( ShowEntry( i ) )
				OSNodeCreateValue( hti, "Sample #" + Num( i + 1 ) + ": " + Num( n ) );
		}
		MoreEntries( hti, Settings.nTraceIdx1Entries, nCount );
	}
}

void CMOVParser::Box_saio( int hti, CBoxReader& r ) 
{
	BYTE v; DWORD f;
	DecodeFullBoxHeader( hti, r, v, f );
	if ( f & 1 ) {
		Value( hti, 3, "AuxInfoType", FCCToString( r.Fcc() ) );
		Value( hti, 3, "AuxInfoTypeParameter", Num( r.U32() ) );
	}
	const DWORD nCount = r.U32();
	Value( hti, 2, "EntryCount", Num( nCount ) );
	for ( DWORD i = 0; i < nCount && !r.Overrun(); ++i ) {
		const QWORD n = v == 0 ? r.U32() : r.U64();
		if ( ShowEntry( i ) )
			OSNodeCreateValue( hti, "Offset #" + Num( i + 1 ) + ": " + Num( n ) );
	}
	MoreEntries( hti, Settings.nTraceIdx1Entries, nCount );
}

// -------------------------------------------------------------------------------------------------------------------------
// common encryption

void CMOVParser::Box_senc( int hti, CBoxReader& r )
{
	BYTE v; DWORD f;
	DecodeFullBoxHeader( hti, r, v, f );
	// per sample IV size: 'seig' sample group of this 'traf', else 'tenc' of the track; 0 = constant IV ('cbcs')
	bool bKnown = m_Tfhd.bIVSize;
	BYTE nIVSize = m_Tfhd.nIVSize;
	if ( !bKnown ) {
		auto it = m_mIVSize.find( m_Tfhd.nTrackID );
		if ( it == m_mIVSize.end() && m_mIVSize.size() == 1 )
			it = m_mIVSize.begin(); // 'senc' outside of a 'traf' (or no 'tfhd'), only one encrypted track
		if ( it != m_mIVSize.end() ) {
			bKnown = true;
			nIVSize = it->second;
		}
	}
	if ( f & 1 ) { // PIFF: override track encryption
		Value( hti, 3, "AlgorithmID", Num( r.U24() ) );
		bKnown = true;
		nIVSize = r.U8();
		Value( hti, 3, "IVSize", Num( nIVSize ) );
		Value( hti, 3, "KID", Uuid( r.Bytes( 16 ) ) );
	}
	const DWORD nCount = r.U32();
	Value( hti, 2, "SampleCount", Num( nCount ) );
	if ( !bKnown && nCount > 0 ) { // no 'tenc' seen
		if ( !(f & 2) )
			nIVSize = static_cast<BYTE>( std::min<DWORD>( r.Remaining() / nCount, 16 ) ); // derive from the size
		else
			nIVSize = 8; // most common
	}
	Value( hti, 3, bKnown ? "PerSampleIVSize" : "PerSampleIVSize (assumed)", Num( nIVSize ) );
	for ( DWORD i = 0; i < nCount && !r.Overrun(); ++i ) {
		const BYTE* pIV = r.Bytes( nIVSize );
		std::string s = "Sample #" + Num( i + 1 ) + ": IV " + (pIV ? HexBytes( pIV, nIVSize ) : "?");
		if ( f & 2 ) {
			const WORD nSubs = r.U16();
			s += ", " + Num( nSubs ) + " sub-samples (clear/protected)";
			for ( DWORD j = 0; j < nSubs && !r.Overrun(); ++j ) {
				const WORD nClear = r.U16();
				const DWORD nProtected = r.U32();
				if ( j < 4 )
					s += " " + Num( nClear ) + "/" + Num( nProtected );
			}
		}
		if ( ShowEntry( i ) )
			OSNodeCreateValue( hti, s );
	}
	MoreEntries( hti, Settings.nTraceIdx1Entries, nCount );
}

void CMOVParser::Box_pssh( int hti, CBoxReader& r ) 
{
	BYTE v; DWORD f;
	DecodeFullBoxHeader( hti, r, v, f );
	const BYTE* pSystem = r.Bytes( 16 );
	Value( hti, 2, "SystemID", Uuid( pSystem ) + " (" + DrmSystem( pSystem ) + ")" );
	if ( v > 0 ) {
		const DWORD nKIDs = r.U32();
		for ( DWORD i = 0; i < nKIDs && !r.Overrun(); ++i )
			Value( hti, 2, "KID #" + Num( i + 1 ), Uuid( r.Bytes( 16 ) ) );
	}
	const DWORD nSize = r.U32();
	HexValue( hti, 3, "Data", r, nSize );
}

void CMOVParser::Box_tenc( int hti, CBoxReader& r )
{
	BYTE v; DWORD f;
	DecodeFullBoxHeader( hti, r, v, f );
	r.Skip( 1 );
	const BYTE b = r.U8();
	if ( v > 0 )
		Value( hti, 3, "DefaultCryptByteBlock/SkipByteBlock", Num( (DWORD)(b >> 4) ) + "/" + Num( (DWORD)(b & 15) ) );
	const BYTE nProtected = r.U8();
	const BYTE nIVSize = r.U8();
	m_mIVSize[m_nCurrentTrackID] = nIVSize;
	Value( hti, 2, "DefaultIsProtected", Num( nProtected ) );
	Value( hti, 2, "DefaultPerSampleIVSize", Num( nIVSize ) );
	Value( hti, 2, "DefaultKID", Uuid( r.Bytes( 16 ) ) );
	if ( nProtected == 1 && nIVSize == 0 ) {
		const BYTE nSize = r.U8();
		HexValue( hti, 2, "DefaultConstantIV", r, nSize );
	}
}

void CMOVParser::Box_schm( int hti, CBoxReader& r ) 
{
	BYTE v; DWORD f;
	DecodeFullBoxHeader( hti, r, v, f );
	const FOURCC fcc = r.Fcc();
	std::string s = FCCToString( fcc );
	if ( fcc == FCC('cenc') ) s += " (AES-CTR full sample)";
	else if ( fcc == FCC('cbc1') ) s += " (AES-CBC full sample)";
	else if ( fcc == FCC('cens') ) s += " (AES-CTR subsample pattern)";
	else if ( fcc == FCC('cbcs') ) s += " (AES-CBC subsample pattern)";
	else if ( fcc == FCC('piff') ) s += " (PIFF)";
	Value( hti, 2, "SchemeType", s );
	const DWORD n = r.U32();
	Value( hti, 3, "SchemeVersion", Num( n >> 16 ) + "." + Num( n & 0xffff ) );
	if ( f & 1 )
		Value( hti, 3, "SchemeUri", Utf8( r.CString() ) );
}

void CMOVParser::Box_frma( int hti, CBoxReader& r ) 
{
	Value( hti, 2, "DataFormat", FCCToString( r.Fcc() ) );
}

// -------------------------------------------------------------------------------------------------------------------------
// metadata

void CMOVParser::Box_keys( int hti, CBoxReader& r )
{
	BYTE v; DWORD f;
	DecodeFullBoxHeader( hti, r, v, f );
	const DWORD nCount = r.U32();
	Value( hti, 3, "EntryCount", Num( nCount ) );
	m_vMetaKeys.clear();
	for ( DWORD i = 0; i < nCount && !r.Overrun(); ++i ) {
		const DWORD nSize = r.U32();
		const FOURCC fccNamespace = r.Fcc();
		const std::string s = nSize >= 8 ? r.String( nSize - 8 ) : std::string();
		m_vMetaKeys.push_back( s );
		OSNodeCreateValue( hti, 3, "Key #" + Num( i + 1 ) + ": " + FCCToString( fccNamespace ) + " " + Utf8( s ) );
	}
}

std::string CMOVParser::IlstItemName( FOURCC fcc ) const
{
	const BYTE* p = reinterpret_cast<const BYTE*>( &fcc );
	const DWORD nIndex = (DWORD)p[0] << 24 | (DWORD)p[1] << 16 | (DWORD)p[2] << 8 | p[3];
	if ( !m_vMetaKeys.empty() && nIndex >= 1 && nIndex <= m_vMetaKeys.size() ) // QuickTime 'mdta': index into 'keys'
		return Utf8( m_vMetaKeys[nIndex - 1] );
	static const struct { const char* sFcc; const char* sName; } items[] = { // "\xa9" is the copyright sign
		{ "\xa9nam", "Title" }, { "\xa9""ART", "Artist" }, { "aART", "Album Artist" }, { "\xa9""alb", "Album" },
		{ "\xa9""day", "Year" }, { "\xa9gen", "Genre" }, { "gnre", "Genre (ID3)" }, { "\xa9too", "Encoder" },
		{ "\xa9""cmt", "Comment" }, { "\xa9wrt", "Composer" }, { "\xa9lyr", "Lyrics" }, { "\xa9grp", "Grouping" },
		{ "trkn", "Track Number" }, { "disk", "Disc Number" }, { "covr", "Cover Art" }, { "cpil", "Compilation" },
		{ "tmpo", "Tempo" }, { "desc", "Description" }, { "ldes", "Long Description" }, { "cprt", "Copyright" },
		{ "sonm", "Sort Title" }, { "soar", "Sort Artist" }, { "soal", "Sort Album" }, { "soaa", "Sort Album Artist" },
		{ "tvsh", "TV Show" }, { "tven", "TV Episode ID" }, { "tvsn", "TV Season" }, { "tves", "TV Episode" },
		{ "stik", "Media Type" }, { "pgap", "Gapless Playback" }, { "purd", "Purchase Date" }, { "rtng", "Rating" },
		{ "\xa9xyz", "Location (ISO 6709)" }, { "\xa9mak", "Make" }, { "\xa9mod", "Model" }, { "\xa9swr", "Software" },
		{ "----", "Freeform" },
	};
	for ( const auto& item : items )
		if ( memcmp( item.sFcc, p, 4 ) == 0 )
			return item.sName;
	return "Item";
}

bool CMOVParser::ReadIlstItem( int hti, FOURCC fcc, DWORD nPayloadSize )
{
	if ( nPayloadSize > MAX_DECODE_BOX_SIZE ) {
		OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_WARNING, "Item too big to be decoded, skipped." );
		return ReadSeekFwdDump( nPayloadSize, hti );
	}
	std::vector<BYTE> buffer( nPayloadSize + 1 );
	if ( nPayloadSize > 0 && !ReadBytes( buffer.data(), nPayloadSize, hti ) )
		return false;
	CBoxReader r( buffer.data(), nPayloadSize, GetReadPos() - nPayloadSize );
	// children: 'data' (one or more), for freeform '----' items before that 'mean' and 'name'
	while ( r.Remaining() >= 8 ) {
		const QWORD nPos = r.FilePos();
		const DWORD nSize = r.U32();
		const FOURCC fccChild = r.Fcc();
		if ( nSize < 8 || nSize - 8 > r.Remaining() ) {
			OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Invalid Atom Size " + Num( nSize ) + " for " + FCCToString( fccChild ) + "!" );
			HexValue( hti, 3, "Rest", r, r.Remaining() );
			break;
		}
		CBoxReader c = r.Sub( nSize - 8 );
		if ( fccChild == FCC('data') )
			DecodeIlstData( hti, fcc, c );
		else if ( fccChild == FCC('mean') || fccChild == FCC('name') ) {
			BYTE v; DWORD f;
			const int htitmp = OSNodeCreate( hti, nPos, fccChild == FCC('mean') ? "Freeform Mean" : "Freeform Name", FCCToString( fccChild ), nSize );
			DecodeFullBoxHeader( htitmp, c, v, f );
			Value( htitmp, 2, "Text", Utf8( c.String( c.Remaining() ) ) );
		}
		else {
			const int htitmp = OSNodeCreate( hti, nPos, "??? Atom", FCCToString( fccChild ), nSize );
			HexValue( htitmp, 3, "Data", c, c.Remaining() );
		}
	}
	if ( r.Remaining() > 0 && !r.Overrun() ) {
		OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_WARNING, "Additional Data " + Num( r.Remaining() ) );
		HexValue( hti, 3, "Additional Data", r, r.Remaining() );
	}
	return true;
}

void CMOVParser::DecodeIlstData( int hti, FOURCC fccItem, CBoxReader& r ) const
{
	const DWORD nType = r.U32() & 0x00ffffff; // 8-bit version (0) + 24-bit type indicator
	const DWORD nLocale = r.U32();
	Value( hti, 3, "TypeIndicator", Num( nType ) );
	if ( nLocale != 0 )
		Value( hti, 3, "Locale", Hex( nLocale, 8 ) );
	const DWORD n = r.Remaining();
	switch ( nType ) {
	case 1: // UTF-8
	case 4: { // UTF-8 sort
		const std::string s = r.String( n );
		Value( hti, 2, "Value", "\"" + Utf8( s ) + "\"" );
		if ( fccItem == FCC_XYZ || IlstItemName( fccItem ) == "com.apple.quicktime.location.ISO6709" ) {
			const std::string sLocation = LocationText( s );
			if ( !sLocation.empty() )
				Value( hti, 2, "Location", sLocation );
		}
		break; }
	case 2: // UTF-16 BE
	case 5: {
		std::u16string s;
		for ( DWORD i = 0; i + 1 < n; i += 2 )
			s += static_cast<char16_t>( r.U16() );
		r.Skip( r.Remaining() );
		Value( hti, 2, "Value", "\"" + ToStringFromUTF16( s.c_str(), s.length() ) + "\"" );
		break; }
	case 13:
	case 14:
	case 27:
		Value( hti, 2, "Value", (nType == 13 ? "JPEG image, " : nType == 14 ? "PNG image, " : "BMP image, ") + Num( n ) + " bytes" );
		r.Skip( n );
		break;
	case 21: // signed big endian integer
		if ( n == 1 || n == 2 || n == 4 || n == 8 ) {
			const QWORD v = r.UN( n );
			const long long s = n == 8 ? (long long)v : (long long)(v << (64 - 8 * n)) >> (64 - 8 * n);
			Value( hti, 2, "Value", Num( s ) );
		}
		else
			HexValue( hti, 2, "Value", r, n );
		break;
	case 22: // unsigned big endian integer
		if ( n >= 1 && n <= 8 )
			Value( hti, 2, "Value", Num( r.UN( n ) ) );
		else
			HexValue( hti, 2, "Value", r, n );
		break;
	case 23: // float32 BE
	case 24: { // float64 BE
		std::stringstream s;
		if ( nType == 23 && n == 4 ) {
			const DWORD v = r.U32(); float x; memcpy( &x, &v, 4 ); s << x;
		}
		else if ( nType == 24 && n == 8 ) {
			const QWORD v = r.U64(); double x; memcpy( &x, &v, 8 ); s << x;
		}
		if ( s.str().empty() )
			HexValue( hti, 2, "Value", r, n );
		else
			Value( hti, 2, "Value", s.str() );
		break; }
	case 0: // implicit: by item
		if ( (fccItem == FCC('trkn') || fccItem == FCC('disk')) && n >= 6 ) {
			r.Skip( 2 );
			const WORD nNumber = r.U16(), nTotal = r.U16();
			r.Skip( r.Remaining() );
			Value( hti, 2, "Value", Num( nNumber ) + " of " + Num( nTotal ) );
		}
		else if ( fccItem == FCC('gnre') && n == 2 )
		{
			const WORD nGenre = r.U16(); // 1-based
			Value( hti, 2, "Value", nGenre ? "ID3 genre " + Num( (DWORD)(nGenre - 1) ) : std::string( "none" ) );
		}
		else if ( n >= 1 && n <= 4 )
			Value( hti, 2, "Value", Num( r.UN( n ) ) );
		else
			HexValue( hti, 2, "Value", r, n );
		break;
	default:
		HexValue( hti, 2, "Value", r, n );
		break;
	}
}

// -------------------------------------------------------------------------------------------------------------------------
// sample descriptions

enum class ESampleEntry { SE_VIDEO, SE_AUDIO, SE_TIMECODE, SE_TX3G, SE_WVTT, SE_STPP, SE_META, SE_OTHER };

static ESampleEntry SampleEntryType( FOURCC fccHandler, FOURCC fcc )
{
	static const FOURCC video[] = { FCC('avc1'), FCC('avc2'), FCC('avc3'), FCC('avc4'), FCC('hvc1'), FCC('hev1'), FCC('dvh1'), FCC('dvhe'),
		FCC('dva1'), FCC('dvav'), FCC('av01'), FCC('vp08'), FCC('vp09'), FCC('mp4v'), FCC('encv'), FCC('s263'), FCC('h263'), FCC('jpeg'),
		FCC('mjpa'), FCC('mjpb'), FCC('apch'), FCC('apcn'), FCC('apcs'), FCC('apco'), FCC('ap4h'), FCC('ap4x'), FCC('SVQ1'), FCC('SVQ3'),
		FCC('raw '), FCC('rle '), FCC('cvid'), FCC('dvc '), FCC('dvcp'), FCC('dvpp'), FCC('dv5n'), FCC('dv5p'), FCC('xdvc'), FCC('mx5p'),
		FCC('AVdn'), FCC('AVdh'), FCC('vvc1'), FCC('vvi1'), FCC('mjp2'), FCC('evc1'), FCC('uncv') };
	static const FOURCC audio[] = { FCC('mp4a'), FCC('ac-3'), FCC('ec-3'), FCC('ac-4'), FCC('Opus'), FCC('fLaC'), FCC('alac'), FCC('lpcm'),
		FCC('sowt'), FCC('twos'), FCC('ipcm'), FCC('fpcm'), FCC('in24'), FCC('in32'), FCC('fl32'), FCC('fl64'), FCC('.mp3'), FCC('samr'),
		FCC('sawb'), FCC('ulaw'), FCC('alaw'), FCC('ima4'), FCC('enca'), FCC('mha1'), FCC('mha2'), FCC('mhm1'), FCC('mhm2'), FCC('dtsc'),
		FCC('dtsh'), FCC('dtsl'), FCC('dtse'), FCC('dtsx'), FCC('raw '), FCC('NONE'), FCC('aac '), FCC('mp3 '), FCC('mlpa'), FCC('iamf'), FCC('dtsy') };
	if ( fcc == FCC('tmcd') )
		return ESampleEntry::SE_TIMECODE;
	if ( fcc == FCC('tx3g') )
		return ESampleEntry::SE_TX3G;
	if ( fcc == FCC('wvtt') )
		return ESampleEntry::SE_WVTT;
	if ( fcc == FCC('stpp') )
		return ESampleEntry::SE_STPP;
	if ( fcc == FCC('gpmd') || fcc == FCC('camm') )
		return ESampleEntry::SE_META;
	if ( fccHandler == FCC('vide') )
		return ESampleEntry::SE_VIDEO;
	if ( fccHandler == FCC('soun') )
		return ESampleEntry::SE_AUDIO;
	for ( const FOURCC f : video )
		if ( f == fcc )
			return ESampleEntry::SE_VIDEO;
	for ( const FOURCC f : audio )
		if ( f == fcc )
			return ESampleEntry::SE_AUDIO;
	return ESampleEntry::SE_OTHER;
}


void CMOVParser::Box_stsd( int hti, CBoxReader& r )
{
	BYTE v; DWORD f;
	DecodeFullBoxHeader( hti, r, v, f );
	const DWORD nCount = r.U32();
	Value( hti, 3, "EntryCount", Num( nCount ) );
	m_nStsdVersion = v;
	for ( DWORD i = 0; i < nCount && r.Remaining() >= 8; ++i ) {
		const QWORD nPos = r.FilePos();
		const DWORD nSize = r.U32();
		const FOURCC fcc = r.Fcc();
		if ( nSize < 16 || nSize - 8 > r.Remaining() ) {
			OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Invalid Sample Description Size " + Num( nSize ) + "!" );
			HexValue( hti, 3, "Rest", r, r.Remaining() );
			return;
		}
		CBoxReader e = r.Sub( nSize - 8 );
		MOVTrack* pTrack = CurTrack();
		if ( i == 0 && pTrack )
			pTrack->fccFormat = fcc;
		const char* sCodec = codec::IsoSampleEntryName( fcc ); // shared table (CodecNames.h)
		const int htientry = OSNodeCreate( hti, nPos, "Sample Description #" + Num( i + 1 ) + (sCodec ? ": " + std::string( sCodec ) : ""), FCCToString( fcc ), nSize );
		m_fccSampleEntry = fcc;
		DecodeSampleEntry( htientry, fcc, e );
		m_fccSampleEntry = 0;
		if ( e.Overrun() )
			OSNodeCreateAlert( htientry, CIOService::EPRIORITY::EP_ERROR, "Sample Description too short, data missing!" );
	}
	if ( r.Remaining() > 0 ) {
		OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_WARNING, "Additional Data " + Num( r.Remaining() ) );
		HexValue( hti, 3, "Additional Data", r, r.Remaining() );
	}
}

void CMOVParser::DecodeSampleEntry( int hti, FOURCC fcc, CBoxReader& r )
{
	r.Skip( 6 ); // reserved
	Value( hti, 3, "DataReferenceIndex", Num( r.U16() ) );
	switch ( SampleEntryType( m_fccHandler, fcc ) ) {
	case ESampleEntry::SE_VIDEO:
		DecodeVisualSampleEntry( hti, r );
		break;
	case ESampleEntry::SE_AUDIO:
		DecodeAudioSampleEntry( hti, r );
		break;
	case ESampleEntry::SE_TIMECODE: {
		r.Skip( 4 ); // reserved
		const DWORD nFlags = r.U32();
		std::string s = Hex( nFlags, 8 );
		if ( nFlags & 1 ) s += " drop frame";
		if ( nFlags & 2 ) s += " 24h max";
		if ( nFlags & 4 ) s += " negative times";
		if ( nFlags & 8 ) s += " counter";
		Value( hti, 2, "Flags", s );
		const DWORD nTimescale = r.U32(), nFrameDuration = r.U32();
		Value( hti, 2, "TimeScale/FrameDuration", Num( nTimescale ) + "/" + Num( nFrameDuration ) );
		Value( hti, 2, "NumberOfFrames", Num( r.U8() ) );
		r.Skip( 1 );
		// optional QuickTime 'name' atom: 16-bit length, 16-bit language, text
		while ( r.Remaining() >= 8 ) {
			const DWORD nSize = r.U32();
			const FOURCC fccChild = r.Fcc();
			if ( nSize < 8 || nSize - 8 > r.Remaining() )
				break;
			CBoxReader c = r.Sub( nSize - 8 );
			if ( fccChild == FCC('name') && c.Remaining() >= 4 ) {
				const WORD nLen = c.U16();
				c.Skip( 2 );
				Value( hti, 2, "Name", Utf8( c.String( nLen <= c.Remaining() ? nLen : c.Remaining() ) ) );
			}
			c.Skip( c.Remaining() );
		}
		break; }
	case ESampleEntry::SE_TX3G: {
		Value( hti, 3, "DisplayFlags", Hex( r.U32(), 8 ) );
		const BYTE nHor = r.U8(), nVer = r.U8();
		Value( hti, 3, "Justification (horizontal/vertical)", Num( (long)(signed char)nHor ) + "/" + Num( (long)(signed char)nVer ) );
		Value( hti, 3, "BackgroundColor (RGBA)", Hex( r.U32(), 8 ) );
		const short t = r.S16(), l = r.S16(), b = r.S16(), rr = r.S16();
		Value( hti, 3, "DefaultTextBox (t,l,b,r)", Num( t ) + "," + Num( l ) + "," + Num( b ) + "," + Num( rr ) );
		r.Skip( 4 ); // startChar, endChar
		Value( hti, 3, "FontID", Num( r.U16() ) );
		Value( hti, 3, "FaceStyleFlags", Hex( r.U8(), 2 ) );
		Value( hti, 3, "FontSize", Num( r.U8() ) );
		Value( hti, 3, "TextColor (RGBA)", Hex( r.U32(), 8 ) );
		DecodeChildBoxes( hti, r );
		break; }
	case ESampleEntry::SE_WVTT:
		DecodeChildBoxes( hti, r );
		break;
	case ESampleEntry::SE_STPP:
		Value( hti, 2, "Namespace", Utf8( r.CString() ) );
		Value( hti, 3, "SchemaLocation", Utf8( r.CString() ) );
		Value( hti, 3, "AuxiliaryMimeTypes", Utf8( r.CString() ) );
		DecodeChildBoxes( hti, r );
		break;
	case ESampleEntry::SE_META: { // 'gpmd', 'camm': no own fields, maybe child boxes
		const BYTE* p = r.Data();
		const DWORD nChild = r.Remaining() >= 8 ? MovBE32( p ) : 0;
		if ( nChild >= 8 && nChild <= r.Remaining() && ((p[4] >= 'a' && p[4] <= 'z') || (p[4] >= 'A' && p[4] <= 'Z')) )
			DecodeChildBoxes( hti, r );
		else if ( r.Remaining() > 0 )
			HexValue( hti, 3, "Data", r, r.Remaining() );
		break; }
	case ESampleEntry::SE_OTHER:
		HexValue( hti, 3, "Data", r, r.Remaining() );
		break;
	}
}

void CMOVParser::DecodeVisualSampleEntry( int hti, CBoxReader& r )
{
	const WORD nVersion = r.U16(), nRevision = r.U16();
	const FOURCC fccVendor = r.Fcc();
	if ( nVersion || nRevision || fccVendor )
		Value( hti, 3, "Version/Revision/Vendor", Num( nVersion ) + "/" + Num( nRevision ) + "/" + FCCToString( fccVendor ) );
	const DWORD nTemporal = r.U32(), nSpatial = r.U32();
	if ( nTemporal || nSpatial )
		Value( hti, 3, "TemporalQuality/SpatialQuality", Num( nTemporal ) + "/" + Num( nSpatial ) );
	const WORD nWidth = r.U16(), nHeight = r.U16();
	Value( hti, 2, "Size", Num( nWidth ) + "x" + Num( nHeight ) );
	const DWORD nHRes = r.U32(), nVRes = r.U32();
	Value( hti, 3, "Resolution (dpi)", Fixed16_16( nHRes ) + "x" + Fixed16_16( nVRes ) );
	r.Skip( 4 ); // data size, reserved
	Value( hti, 3, "FrameCount", Num( r.U16() ) );
	const BYTE* pName = r.Bytes( 32 ); // Pascal string
	if ( pName && pName[0] > 0 && pName[0] < 32 )
		Value( hti, 2, "CompressorName", "\"" + Utf8( std::string( reinterpret_cast<const char*>( pName + 1 ), pName[0] ) ) + "\"" );
	Value( hti, 3, "Depth", Num( r.U16() ) );
	Value( hti, 3, "ColorTableID", Num( r.S16() ) );
	DecodeChildBoxes( hti, r );
}

void CMOVParser::DecodeAudioSampleEntry( int hti, CBoxReader& r )
{
	const WORD nVersion = r.U16(), nRevision = r.U16();
	const FOURCC fccVendor = r.Fcc();
	Value( hti, 3, "Version", Num( nVersion ) );
	if ( nRevision || fccVendor )
		Value( hti, 3, "Revision/Vendor", Num( nRevision ) + "/" + FCCToString( fccVendor ) );
	const WORD nChannels = r.U16(), nSampleSize = r.U16();
	const short nCompressionID = r.S16();
	const WORD nPacketSize = r.U16();
	const DWORD nSampleRate = r.U32();
	// ISO AudioSampleEntryV1 only occurs in 'stsd' version 1, in version 0 a version 1/2 entry is QuickTime
	// (also in MP4 branded files written by QuickTime/iTunes)
	const bool bQuickTime = !m_bMP4 || m_nStsdVersion == 0;
	if ( nVersion == 2 && bQuickTime ) { // QuickTime sound description version 2: the real values follow
		Value( hti, 3, "SizeOfStructOnly", Num( r.U32() ) );
		const QWORD nRate = r.U64();
		double fRate; memcpy( &fRate, &nRate, sizeof( fRate ) );
		std::stringstream s; s << fRate;
		Value( hti, 2, "SampleRate", s.str() + " Hz" );
		const DWORD nChannels2 = r.U32();
		Value( hti, 2, "Channels", Num( nChannels2 ) );
		if ( MOVTrack* t = CurTrack(); t && t->nEntryChannels == 0 ) {
			t->nEntryChannels = nChannels2;
			t->nEntryRate = fRate > 0 && fRate < 4294967295.0 ? (DWORD)fRate : 0;
		}
		r.Skip( 4 ); // always 0x7F000000
		Value( hti, 2, "BitsPerChannel", Num( r.U32() ) );
		Value( hti, 3, "FormatSpecificFlags", Hex( r.U32(), 8 ) );
		Value( hti, 3, "BytesPerAudioPacket", Num( r.U32() ) );
		Value( hti, 3, "LPCMFramesPerAudioPacket", Num( r.U32() ) );
	}
	else {
		Value( hti, 2, "Channels", Num( nChannels ) );
		Value( hti, 2, "SampleSize", Num( nSampleSize ) + " bits" );
		if ( nCompressionID || nPacketSize )
			Value( hti, 3, "CompressionID/PacketSize", Num( nCompressionID ) + "/" + Num( nPacketSize ) );
		Value( hti, 2, "SampleRate", Num( nSampleRate >> 16 ) + " Hz" );
		if ( MOVTrack* t = CurTrack(); t && t->nEntryChannels == 0 ) {
			t->nEntryChannels = nChannels;
			t->nEntryRate = nSampleRate >> 16;
		}
		if ( nVersion == 1 && bQuickTime ) { // QuickTime sound description version 1 (ISO version 1 has no extra fields)
			Value( hti, 3, "SamplesPerPacket", Num( r.U32() ) );
			Value( hti, 3, "BytesPerPacket", Num( r.U32() ) );
			Value( hti, 3, "BytesPerFrame", Num( r.U32() ) );
			Value( hti, 3, "BytesPerSample", Num( r.U32() ) );
		}
	}
	DecodeChildBoxes( hti, r );
}

// -------------------------------------------------------------------------------------------------------------------------
// codec configurations

// avcC, hvcC, lhvC, vvcC: decoded by the shared codec module (CodecH26x.h) incl. the parameter sets
static codec::CCodecOutput DecodeH26xConfigRecord( CBoxReader& r, int nKind ) // 0 avcC, 1 hvcC, 2 lhvC, 3 vvcC
{
	codec::CCodecOutput out;
	const std::span<const BYTE> s( r.Data(), r.Remaining() );
	switch ( nKind ) {
	case 0: codec::DecodeAvcC( s, out ); break;
	case 1: codec::DecodeHvcC( s, out ); break;
	case 2: codec::DecodeLhvC( s, out ); break;
	default: codec::DecodeVvcC( s, out ); break;
	}
	r.Skip( r.Remaining() );
	return out;
}

void CMOVParser::StoreVideoConfig( std::span<const BYTE> s )
{
	MOVTrack* t = CurTrack();
	if ( t && t->vVideoConfig.empty() && m_fccBox != FCC('hvcE') )
		t->vVideoConfig.assign( s.begin(), s.end() );
}

void CMOVParser::Box_avcC( int hti, CBoxReader& r )
{
	StoreVideoConfig( std::span<const BYTE>( r.Data(), r.Remaining() ) );
	EmitCodecOutput( hti, DecodeH26xConfigRecord( r, 0 ) );
}

void CMOVParser::Box_hvcC( int hti, CBoxReader& r )
{
	StoreVideoConfig( std::span<const BYTE>( r.Data(), r.Remaining() ) );
	EmitCodecOutput( hti, DecodeH26xConfigRecord( r, 1 ) );
}

void CMOVParser::Box_av1C( int hti, CBoxReader& r ) // also the HEIF/AVIF item property
{
	const std::span<const BYTE> s( r.Data(), r.Remaining() );
	StoreVideoConfig( s );
	codec::CCodecOutput out;
	codec::DecodeAv1C( s, out );
	r.Skip( r.Remaining() );
	EmitCodecOutput( hti, out );
}

void CMOVParser::Box_vpcC( int hti, CBoxReader& r )
{
	const std::span<const BYTE> s( r.Data(), r.Remaining() );
	StoreVideoConfig( s );
	codec::CCodecOutput out;
	codec::DecodeVpcC( s, out, nullptr, true );
	r.Skip( r.Remaining() );
	EmitCodecOutput( hti, out );
}

static const char* ObjectTypeName( BYTE n ) { const char* s = codec::Mp4ObjectTypeName( n ); return s ? s : "?"; } // shared table (CodecNames.h)

void CMOVParser::Box_esds( int hti, CBoxReader& r )
{
	BYTE v; DWORD f;
	DecodeFullBoxHeader( hti, r, v, f );
	DecodeDescriptors( hti, r, 0 );
}

void CMOVParser::DecodeDescriptors( int hti, CBoxReader& r, BYTE nObjectType )
{
	if ( m_nDecodeDepth >= MAX_DECODE_DEPTH ) {
		OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Descriptors nested too deeply, not decoded!" );
		r.Skip( r.Remaining() );
		return;
	}
	++m_nDecodeDepth;
	while ( r.Remaining() >= 2 && !r.Overrun() ) {
		const BYTE nTag = r.U8();
		DWORD nLen = 0;
		for ( int i = 0; i < 4; ++i ) { // expandable size: 7 bits per byte, MSB = more
			const BYTE b = r.U8();
			nLen = nLen << 7 | (b & 0x7fu);
			if ( !(b & 0x80) )
				break;
		}
		if ( nLen > r.Remaining() ) {
			OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Descriptor length " + Num( nLen ) + " exceeds box!" );
			nLen = r.Remaining();
		}
		CBoxReader d = r.Sub( nLen );
		switch ( nTag ) {
		case 0x03: { // ES_Descriptor
			const int htid = OSNodeCreateValue( hti, 3, "ES Descriptor (" + Num( nLen ) + ")" );
			Value( htid, 3, "ES_ID", Num( d.U16() ) );
			const BYTE nFlags = d.U8();
			Value( htid, 3, "StreamPriority", Num( (DWORD)(nFlags & 0x1f) ) );
			if ( nFlags & 0x80 )
				Value( htid, 3, "DependsOn_ES_ID", Num( d.U16() ) );
			if ( nFlags & 0x40 ) {
				const BYTE n = d.U8();
				Value( htid, 3, "URL", Utf8( d.String( n ) ) );
			}
			if ( nFlags & 0x20 )
				Value( htid, 3, "OCR_ES_ID", Num( d.U16() ) );
			DecodeDescriptors( Settings.nVerbosity >= 3 ? htid : hti, d, nObjectType );
			break; }
		case 0x04: { // DecoderConfigDescriptor
			const BYTE nOTI = d.U8();
			if ( MOVTrack* t = CurTrack(); t && t->nObjectType == 0 )
				t->nObjectType = nOTI;
			const int htid = OSNodeCreateValue( hti, 3, "Decoder Config Descriptor (" + Num( nLen ) + ")" );
			Value( hti, 2, "ObjectType", Hex( nOTI, 2 ) + " (" + ObjectTypeName( nOTI ) + ")" );
			const BYTE b = d.U8();
			static constexpr const char* sStreams[] = { "?", "ObjectDescriptor", "ClockReference", "SceneDescription", "Visual", "Audio", "MPEG-7", "IPMP", "OCI", "MPEG-J" };
			const DWORD nStream = b >> 2;
			Value( htid, 3, "StreamType", Num( nStream ) + " (" + (nStream < 10 ? sStreams[nStream] : "user private") + ")" );
			Value( htid, 3, "BufferSizeDB", Num( d.U24() ) );
			const DWORD nMax = d.U32(), nAvg = d.U32();
			Value( hti, 2, "Bitrate (max/avg)", Num( nMax ) + "/" + Num( nAvg ) );
			MOVTrack* pTrack = CurTrack();
			if ( pTrack && !d.Overrun() ) {
				pTrack->nEsdsMax = nMax;
				pTrack->nEsdsAvg = nAvg;
			}
			DecodeDescriptors( Settings.nVerbosity >= 3 ? htid : hti, d, nOTI );
			break; }
		case 0x05: // DecoderSpecificInfo
			if ( nObjectType == 0x40 || nObjectType == 0x66 || nObjectType == 0x67 || nObjectType == 0x68 )
				DecodeAudioSpecificConfig( hti, d );
			else if ( nObjectType == 0x20 || (nObjectType >= 0x60 && nObjectType <= 0x65) || nObjectType == 0x6A ) { // MPEG-4 Visual VOS/VOL, MPEG-1/2 sequence header
				const std::span<const BYTE> s( d.Data(), d.Remaining() );
				StoreVideoConfig( s );
				codec::CCodecOutput out;
				if ( nObjectType == 0x20 )
					codec::DecodeMpeg4Headers( s, out );
				else
					codec::DecodeMpeg2Headers( s, out );
				d.Skip( d.Remaining() );
				EmitCodecOutput( hti, out );
			}
			else
				HexValue( hti, 3, "DecoderSpecificInfo", d, d.Remaining() );
			break;
		case 0x06: // SLConfigDescriptor
			Value( hti, 3, "SLConfig Predefined", Num( d.U8() ) );
			d.Skip( d.Remaining() );
			break;
		default:
			HexValue( hti, 3, "Descriptor Tag " + Hex( nTag, 2 ), d, d.Remaining() );
			break;
		}
	}
	if ( r.Remaining() == 1 )
		r.Skip( 1 ); // padding
	--m_nDecodeDepth;
}

void CMOVParser::DecodeAudioBox( int hti, CBoxReader& r, codec::EAudio e )
{
	const std::span<const BYTE> s( r.Data(), r.Remaining() );
	codec::CCodecOutput out;
	size_t nUsed = s.size();
	if ( e == codec::EAudio::Dts )
		codec::DecodeDdts( s, out, nullptr, &nUsed );
	else
		codec::DecodeAudioConfig( e, s, out );
	EmitCodecOutput( hti, out );
	nUsed = std::min( nUsed, s.size() );
	MOVTrack* t = CurTrack();
	if ( t && t->vAudioConfig.empty() )
		t->vAudioConfig.assign( s.begin(), s.begin() + (ptrdiff_t)nUsed );
	r.Skip( (DWORD)nUsed );
}

void CMOVParser::DecodeAudioSpecificConfig( int hti, CBoxReader& r )
{
	DecodeAudioBox( hti, r, codec::EAudio::Aac );
}

void CMOVParser::Box_dOps( int hti, CBoxReader& r )
{
	DecodeAudioBox( hti, r, codec::EAudio::Opus );
}

void CMOVParser::Box_dac3( int hti, CBoxReader& r )
{
	DecodeAudioBox( hti, r, codec::EAudio::Ac3 );
}

void CMOVParser::Box_dec3( int hti, CBoxReader& r )
{
	DecodeAudioBox( hti, r, codec::EAudio::Eac3 );
}

void CMOVParser::Box_dfLa( int hti, CBoxReader& r )
{
	BYTE v; DWORD f;
	DecodeFullBoxHeader( hti, r, v, f );
	DecodeAudioBox( hti, r, codec::EAudio::Flac );
}

void CMOVParser::Box_alac( int hti, CBoxReader& r )
{
	if ( r.Remaining() == 28 ) { // full box variant in MP4, QuickTime 'wave' has the plain 24 bytes
		BYTE v; DWORD f;
		DecodeFullBoxHeader( hti, r, v, f );
	}
	DecodeAudioBox( hti, r, codec::EAudio::Alac );
}
void CMOVParser::Box_chan( int hti, CBoxReader& r ) 
{
	BYTE v; DWORD f;
	DecodeFullBoxHeader( hti, r, v, f );
	const DWORD nTag = r.U32();
	std::string s = Hex( nTag, 8 );
	if ( nTag == 0 ) s += " (use channel descriptions)";
	else if ( nTag == 0x10000 ) s += " (use bitmap)";
	else s += " (" + Num( nTag & 0xffff ) + " channels)";
	Value( hti, 2, "ChannelLayoutTag", s );
	Value( hti, 3, "ChannelBitmap", Hex( r.U32(), 8 ) );
	const DWORD nCount = r.U32();
	for ( DWORD i = 0; i < nCount && !r.Overrun(); ++i ) {
		const DWORD nLabel = r.U32(), nFlags = r.U32();
		r.Skip( 12 ); // coordinates
		OSNodeCreateValue( hti, 3, "Channel #" + Num( i + 1 ) + ": Label " + Num( nLabel ) + ", Flags " + Hex( nFlags, 8 ) );
	}
	if ( r.Remaining() > 0 && AllZero( r.Data(), r.Remaining() ) ) { // seen: space for one description, but count 0
		Value( hti, 3, "Unused (zero filled)", Num( r.Remaining() ) + " bytes" );
		r.Skip( r.Remaining() );
	}
}

void CMOVParser::Box_colr( int hti, CBoxReader& r )
{
	const FOURCC fcc = r.Fcc();
	Value( hti, 2, "ColourType", FCCToString( fcc ) );
	if ( m_nCurHeifProp < m_Heif.vProps.size() )
		m_Heif.vProps[m_nCurHeifProp].fccColour = fcc;
	if ( fcc == FCC('nclx') || fcc == FCC('nclc') ) {
		const WORD nPrimaries = r.U16(), nTransfer = r.U16(), nMatrix = r.U16(); // ISO/IEC 23091-2 code points (CodecCommon.h)
		Value( hti, 2, "ColourPrimaries", codec::ColourPrimaries( nPrimaries ) );
		Value( hti, 2, "TransferCharacteristics", codec::TransferCharacteristics( nTransfer ) );
		Value( hti, 2, "MatrixCoefficients", codec::MatrixCoefficients( nMatrix ) );
		if ( fcc == FCC('nclx') )
			Value( hti, 2, "FullRange", (r.U8() & 0x80) ? "yes" : "no" );
	}
	else // 'rICC', 'prof': ICC profile
		HexValue( hti, 3, "ICC Profile", r, r.Remaining() );
}

void CMOVParser::Box_pasp( int hti, CBoxReader& r ) 
{
	const DWORD h = r.U32(), v = r.U32();
	Value( hti, 2, "PixelAspectRatio", Num( h ) + ":" + Num( v ) );
}

void CMOVParser::Box_btrt( int hti, CBoxReader& r )
{
	Value( hti, 3, "BufferSizeDB", Num( r.U32() ) );
	const DWORD nMax = r.U32(), nAvg = r.U32();
	Value( hti, 2, "MaxBitrate", Num( nMax ) );
	Value( hti, 2, "AvgBitrate", Num( nAvg ) );
	MOVTrack* pTrack = CurTrack();
	if ( pTrack && !r.Overrun() ) {
		pTrack->nBtrtMax = nMax;
		pTrack->nBtrtAvg = nAvg;
	}
}

void CMOVParser::Box_clap( int hti, CBoxReader& r ) 
{
	static constexpr const char* sNames[] = { "Width", "Height", "HorizOffset", "VertOffset" };
	for ( const auto sName : sNames ) {
		const long n = r.S32(), d = r.S32();
		Value( hti, 3, sName, Num( n ) + "/" + Num( d ) );
	}
}

void CMOVParser::Box_fiel( int hti, CBoxReader& r ) 
{
	const BYTE nFields = r.U8(), nDetail = r.U8();
	Value( hti, 2, "Fields", nFields == 1 ? "1 (progressive)" : Num( nFields ) + " (interlaced), detail " + Num( nDetail ) );
}

void CMOVParser::Box_gama( int hti, CBoxReader& r ) 
{
	Value( hti, 2, "Gamma", Fixed16_16( r.U32() ) );
}

void CMOVParser::Box_mdcv( int hti, CBoxReader& r ) 
{
	std::stringstream s;
	s << std::setprecision( 4 );
	for ( int i = 0; i < 3; ++i ) {
		const WORD x = r.U16(), y = r.U16();
		s << (i ? ", " : "") << "(" << x * 0.00002 << "," << y * 0.00002 << ")";
	}
	Value( hti, 3, "DisplayPrimaries (x,y)", s.str() );
	const WORD wx = r.U16(), wy = r.U16();
	std::stringstream w; w << std::setprecision( 4 ) << "(" << wx * 0.00002 << "," << wy * 0.00002 << ")";
	Value( hti, 3, "WhitePoint (x,y)", w.str() );
	const DWORD nMax = r.U32(), nMin = r.U32();
	std::stringstream l; l << nMax * 0.0001 << " / " << nMin * 0.0001 << " cd/m2";
	Value( hti, 2, "Luminance (max/min)", l.str() );
}

void CMOVParser::Box_clli( int hti, CBoxReader& r ) 
{
	const WORD nMaxCLL = r.U16(), nMaxFALL = r.U16();
	Value( hti, 2, "MaxCLL/MaxFALL (cd/m2)", Num( nMaxCLL ) + "/" + Num( nMaxFALL ) );
}

void CMOVParser::Box_dvcC( int hti, CBoxReader& r ) 
{
	const BYTE nMajor = r.U8(), nMinor = r.U8();
	Value( hti, 3, "Version", Num( nMajor ) + "." + Num( nMinor ) );
	const WORD a = r.U16();
	Value( hti, 2, "Profile/Level", Num( (DWORD)(a >> 9) ) + "/" + Num( (DWORD)(a >> 3 & 0x3f) ) );
	Value( hti, 3, "RPU/EL/BL present", Num( (DWORD)(a >> 2 & 1) ) + "/" + Num( (DWORD)(a >> 1 & 1) ) + "/" + Num( (DWORD)(a & 1) ) );
	Value( hti, 3, "BL Signal Compatibility ID", Num( (DWORD)(r.U8() >> 4) ) );
	r.Skip( r.Remaining() ); // reserved
}

void CMOVParser::Box_ftab( int hti, CBoxReader& r ) 
{
	const WORD nCount = r.U16();
	for ( DWORD i = 0; i < nCount && !r.Overrun(); ++i ) {
		const WORD nID = r.U16();
		const BYTE nLen = r.U8();
		Value( hti, 3, "Font " + Num( nID ), Utf8( r.String( nLen ) ) );
	}
}

void CMOVParser::Box_text( int hti, CBoxReader& r ) 
{
	Value( hti, 2, "Text", "\"" + Utf8( r.String( r.Remaining() ) ) + "\"" );
}

// ReSharper disable once CppMemberFunctionMayBeConst
void CMOVParser::Box_enda( int hti, CBoxReader& r )
{
	Value( hti, 2, "LittleEndian", r.U16() ? "yes" : "no" );
}

void CMOVParser::Box_srat( int hti, CBoxReader& r ) 
{
	BYTE v; DWORD f;
	DecodeFullBoxHeader( hti, r, v, f );
	Value( hti, 2, "SamplingRate", Num( r.U32() ) + " Hz" );
}

void CMOVParser::Box_hex( int hti, CBoxReader& r ) 
{
	HexValue( hti, 3, "Data", r, r.Remaining() );
}

// =========================================================================================================================
// HEIF / AVIF (ISO/IEC 23008-12): items and item properties of a 'meta' box

static const char* ItemTypeName( FOURCC fcc )
{
	static const struct { FOURCC fcc; const char* sName; } types[] = {
		{ FCC('hvc1'), "HEVC image" }, { FCC('av01'), "AV1 image" }, { FCC('avc1'), "AVC image" }, { FCC('vvc1'), "VVC image" },
		{ FCC('evc1'), "EVC image" }, { FCC('jpeg'), "JPEG image" }, { FCC('j2k1'), "JPEG 2000 image" }, { FCC('unci'), "uncompressed image" },
		{ FCC('grid'), "image grid" }, { FCC('iden'), "identity derivation" }, { FCC('iovl'), "image overlay" },
		{ FCC('tmap'), "tone map derivation (gain map)" }, { FCC('Exif'), "Exif metadata" }, { FCC('mime'), "MIME content" },
		{ FCC('uri '), "URI" }, { FCC('mski'), "mask image" }, { FCC('hvt1'), "HEVC tile" }, { FCC('lhv1'), "layered HEVC image" },
	};
	for ( const auto& t : types )
		if ( t.fcc == fcc )
			return t.sName;
	return "?";
}

static std::string ItemTypeText( FOURCC fcc ) { return FCCToString( fcc ) + " (" + ItemTypeName( fcc ) + ")"; }

static const char* ItemRefName( FOURCC fcc )
{
	switch ( fcc ) {
	case FCC('dimg'): return "derived image from";
	case FCC('thmb'): return "thumbnail of";
	case FCC('auxl'): return "auxiliary image of";
	case FCC('cdsc'): return "describes";
	case FCC('prem'): return "pre-multiplied with";
	case FCC('base'): return "pre-derived from";
	case FCC('tbas'): return "tile base";
	case FCC('font'): return "font of";
	case FCC('iloc'): return "data of";
	case FCC('exbl'): return "extension of";
	default: return "references";
	}
}

static const char* AuxTypeName( const std::string& s )
{
	if ( s == "urn:mpeg:mpegB:cicp:systems:auxiliary:alpha" || s == "urn:mpeg:hevc:2015:auxid:1" || s == "urn:mpeg:avc:2015:auxid:1" )
		return "alpha plane";
	if ( s == "urn:mpeg:mpegB:cicp:systems:auxiliary:depth" || s == "urn:mpeg:hevc:2015:auxid:2" || s == "urn:mpeg:avc:2015:auxid:2" )
		return "depth map";
	if ( s == "urn:com:apple:photo:2020:aux:hdrgainmap" )
		return "Apple HDR gain map";
	if ( s.compare( 0, 33, "urn:com:apple:photo:2018:aux:port" ) == 0 || s.compare( 0, 26, "urn:com:apple:photo:2019:a" ) == 0 )
		return "Apple portrait matte";
	return "other";
}

CMOVParser::HeifItem* CMOVParser::HeifGetItem( DWORD nID )
{
	auto it = m_Heif.mItems.find( nID );
	if ( it != m_Heif.mItems.end() )
		return &it->second;
	if ( m_Heif.mItems.size() >= MAX_HEIF_ENTRIES ) {
		++m_Heif.nItemsDropped;
		return nullptr;
	}
	return &m_Heif.mItems[nID];
}

const CMOVParser::HeifProp* CMOVParser::HeifItemProp( const HeifItem& item, FOURCC fcc ) const
{
	for ( const auto& p : item.vProps )
		if ( p.second >= 1 && p.second <= m_Heif.vProps.size() && m_Heif.vProps[p.second - 1u].fcc == fcc )
			return &m_Heif.vProps[p.second - 1u];
	return nullptr;
}

void CMOVParser::HeifBegin()
{
	m_Heif = HeifState();
	m_nCurHeifProp = (size_t)-1;
}

void CMOVParser::Box_pitm( int hti, CBoxReader& r )
{
	BYTE v; DWORD f;
	DecodeFullBoxHeader( hti, r, v, f );
	const DWORD nID = v == 0 ? (DWORD)r.U16() : r.U32();
	Value( hti, 2, "ItemID", Num( nID ) );
	m_Heif.bActive = true;
	m_Heif.bPrimary = !r.Overrun();
	m_Heif.nPrimary = nID;
}

void CMOVParser::Box_iinf( int hti, CBoxReader& r )
{
	BYTE v; DWORD f;
	DecodeFullBoxHeader( hti, r, v, f );
	const DWORD nCount = v == 0 ? (DWORD)r.U16() : r.U32();
	Value( hti, 2, "EntryCount", Num( nCount ) );
	m_Heif.bActive = true;
	const DWORD nBefore = m_Heif.nInfe;
	DecodeChildBoxes( hti, r );
	if ( !r.Overrun() && m_Heif.nInfe - nBefore != nCount )
		OSNodeCreateAlert( hti, MOV_WARNING, "EntryCount " + Num( nCount ) + " does not match the " + Num( m_Heif.nInfe - nBefore ) + " 'infe' boxes!" );
}

void CMOVParser::Box_infe( int hti, CBoxReader& r )
{
	BYTE v; DWORD f;
	DecodeFullBoxHeader( hti, r, v, f );
	++m_Heif.nInfe;
	m_Heif.bActive = true;
	DWORD nID = 0;
	WORD nProtection = 0;
	FOURCC fccType = 0;
	if ( v <= 1 ) {
		nID = r.U16();
		nProtection = r.U16();
	}
	else {
		nID = v == 2 ? (DWORD)r.U16() : r.U32();
		nProtection = r.U16();
		fccType = r.Fcc();
	}
	if ( r.Overrun() )
		return;
	Value( hti, 2, "ItemID", Num( nID ) );
	if ( nProtection )
		Value( hti, 2, "ProtectionIndex", Num( nProtection ) );
	if ( v >= 2 )
		Value( hti, 2, "ItemType", ItemTypeText( fccType ) );
	if ( f & 1 )
		Value( hti, 2, "Hidden", "yes" );
	HeifItem* p = HeifGetItem( nID );
	if ( p && p->bInfe )
		OSNodeCreateAlert( hti, MOV_WARNING, "Item ID " + Num( nID ) + " defined more than once!" );
	bool bUnterminated = false;
	auto Str = [&r, &bUnterminated]() -> std::string {
		if ( r.Remaining() > 0 && !memchr( r.Data(), 0, r.Remaining() ) )
			bUnterminated = true;
		return r.CString();
	};
	const std::string sName = Str();
	if ( !sName.empty() )
		Value( hti, 2, "ItemName", "\"" + OneLine( Utf8( sName ), 256 ) + "\"" );
	std::string sContentType, sEncoding;
	if ( v <= 1 || fccType == FCC('mime') ) {
		sContentType = Str();
		Value( hti, 2, "ContentType", "\"" + OneLine( Utf8( sContentType ), 256 ) + "\"" );
		if ( r.Remaining() > (v == 1 ? 4u : 0u) ) {
			sEncoding = Str();
			if ( !sEncoding.empty() )
				Value( hti, 2, "ContentEncoding", "\"" + OneLine( Utf8( sEncoding ), 256 ) + "\"" );
		}
	}
	else if ( fccType == FCC('uri ') )
		Value( hti, 2, "ItemUriType", "\"" + OneLine( Utf8( Str() ), 256 ) + "\"" );
	if ( v == 1 && r.Remaining() >= 4 ) {
		Value( hti, 3, "ExtensionType", FCCToString( r.Fcc() ) );
		HexValue( hti, 3, "Extension", r, r.Remaining() );
	}
	if ( bUnterminated )
		OSNodeCreateAlert( hti, MOV_WARNING, "String not zero terminated!" );
	if ( p ) {
		p->bInfe = true;
		p->fccType = fccType;
		p->nProtection = nProtection;
		p->bHidden = (f & 1) != 0;
		p->sName = sName.substr( 0, 256 );
		p->sContentType = sContentType.substr( 0, 256 );
		p->sEncoding = sEncoding.substr( 0, 256 );
	}
}

void CMOVParser::Box_iloc( int hti, CBoxReader& r )
{
	BYTE v; DWORD f;
	DecodeFullBoxHeader( hti, r, v, f );
	m_Heif.bActive = true;
	const BYTE a = r.U8(), b = r.U8();
	const DWORD nOffsetSize = (DWORD)(a >> 4), nLengthSize = (DWORD)(a & 15), nBaseSize = (DWORD)(b >> 4), nIndexSize = (v == 1 || v == 2) ? (DWORD)(b & 15) : 0;
	Value( hti, 3, "OffsetSize/LengthSize/BaseOffsetSize/IndexSize", Num( nOffsetSize ) + "/" + Num( nLengthSize ) + "/" + Num( nBaseSize ) + "/" + Num( nIndexSize ) );
	auto Valid = []( DWORD n ) { return n == 0 || n == 4 || n == 8; };
	if ( v > 2 || !Valid( nOffsetSize ) || !Valid( nLengthSize ) || !Valid( nBaseSize ) || !Valid( nIndexSize ) ) {
		OSNodeCreateAlert( hti, MOV_ERROR, v > 2 ? "Unsupported version!" : "Invalid field size (must be 0, 4 or 8)!" );
		HexValue( hti, 3, "Data", r, r.Remaining() );
		return;
	}
	const DWORD nCount = v < 2 ? (DWORD)r.U16() : r.U32();
	Value( hti, 2, "ItemCount", Num( nCount ) );
	static constexpr const char* sMethods[] = { "file", "idat", "item", "?" };
	const QWORD nFileSize = GetReadFileSize();
	const DWORD nPerExtent = nIndexSize + nOffsetSize + nLengthSize;
	DWORD nBeyond = 0, nDuplicate = 0, i = 0;
	for ( ; i < nCount && !r.Overrun(); ++i ) {
		const DWORD nID = v < 2 ? (DWORD)r.U16() : r.U32();
		BYTE nMethod = 0;
		if ( v == 1 || v == 2 )
			nMethod = static_cast<BYTE>( r.U16() & 15u );
		const WORD nDataRef = r.U16();
		const QWORD nBase = r.UN( nBaseSize );
		const WORD nExtents = r.U16();
		if ( r.Overrun() )
			break;
		HeifItem* p = HeifGetItem( nID );
		if ( p ) {
			if ( p->bLoc )
				++nDuplicate;
			p->bLoc = true;
			p->nMethod = nMethod;
			p->nDataRef = nDataRef;
			p->nBase = nBase;
			p->nExtents = nExtents;
			p->nLength = 0;
			p->vExtents.clear();
		}
		const bool bShow = ShowEntry( i );
		const int htie = bShow ? OSNodeCreateValue( hti, "Item ID " + Num( nID ) + ": construction method " + Num( nMethod ) + " (" + sMethods[nMethod < 3 ? nMethod : 3]
			+ "), data reference " + Num( nDataRef ) + (nDataRef == 0 ? " (this file)" : "") + ", base offset " + Num( nBase ) + ", " + Num( nExtents ) + " extents" ) : hti;
		if ( nPerExtent == 0 ) { // nothing stored per extent: offset 0, length 0 (the whole data)
			if ( p && nExtents > 0 )
				p->vExtents.push_back( { 0, 0 } );
			continue;
		}
		for ( DWORD j = 0; j < nExtents && !r.Overrun(); ++j ) {
			const QWORD nIndex = r.UN( nIndexSize ), nOffset = r.UN( nOffsetSize ), nLength = r.UN( nLengthSize );
			if ( r.Overrun() )
				break;
			if ( p ) {
				p->nLength += nLength;
				if ( p->vExtents.size() < 64 )
					p->vExtents.push_back( { nOffset, nLength } );
			}
			std::string s = "Extent #" + Num( j + 1 ) + ": offset " + Num( nOffset ) + ", length " + Num( nLength ) + (nLength == 0 ? " (all data)" : "");
			if ( nIndexSize )
				s += ", item reference index " + Num( nIndex );
			if ( nMethod == 0 && nDataRef == 0 ) {
				const bool bOverflow = nOffset > ~0ULL - nBase;
				const QWORD nPos = nBase + nOffset;
				s += bOverflow ? std::string( " -> file offset overflows" ) : " -> file offset " + Num( nPos );
				if ( bOverflow || nPos > nFileSize || nLength > nFileSize - nPos ) {
					++nBeyond;
					s += " (beyond the end of the file!)";
				}
			}
			else if ( nMethod == 1 )
				s += " -> idat offset " + Num( nBase + nOffset );
			if ( bShow && j < 8 )
				OSNodeCreateValue( htie, s );
			else if ( bShow && j == 8 )
				OSNodeCreateValue( htie, "... " + Num( nExtents - 8u ) + " more extents" );
		}
	}
	MoreEntries( hti, Settings.nTraceIdx1Entries, i );
	if ( nBeyond )
		OSNodeCreateAlert( hti, MOV_ERROR, Num( nBeyond ) + " extents point beyond the end of the file!" );
	if ( nDuplicate )
		OSNodeCreateAlert( hti, MOV_WARNING, Num( nDuplicate ) + " item IDs located more than once!" );
}

void CMOVParser::Box_iref( int hti, CBoxReader& r )
{
	BYTE v; DWORD f;
	DecodeFullBoxHeader( hti, r, v, f );
	m_Heif.bActive = true;
	const DWORD nIDSize = v == 0 ? 2u : 4u;
	while ( r.Remaining() >= 8 ) {
		const DWORD nSize = r.U32();
		const FOURCC fcc = r.Fcc();
		if ( nSize < 8 || nSize - 8 > r.Remaining() ) {
			OSNodeCreateAlert( hti, MOV_ERROR, "Invalid Box Size " + Num( nSize ) + " for " + FccText( fcc ) + "!" );
			HexValue( hti, 3, "Rest", r, r.Remaining() );
			return;
		}
		CBoxReader e = r.Sub( nSize - 8 );
		HeifRef ref;
		ref.fcc = fcc;
		ref.nFrom = static_cast<DWORD>( e.UN( nIDSize ) );
		ref.nCount = e.U16();
		std::string s;
		for ( DWORD i = 0; i < ref.nCount && !e.Overrun(); ++i ) {
			const DWORD nTo = static_cast<DWORD>( e.UN( nIDSize ) );
			if ( e.Overrun() )
				break;
			if ( ref.vTo.size() < 4096 )
				ref.vTo.push_back( nTo );
			if ( i < 16 )
				s += (i ? ", " : "") + Num( nTo );
		}
		if ( ref.nCount > 16 )
			s += ", ... (" + Num( ref.nCount ) + " items)";
		const int h = OSNodeCreateValue( hti, 2, FCCToString( fcc ) + ": item " + Num( ref.nFrom ) + " " + ItemRefName( fcc ) + " " + s );
		if ( e.Overrun() )
			OSNodeCreateAlert( h, MOV_ERROR, "Reference box too short, data missing!" );
		else if ( e.Remaining() ) {
			OSNodeCreateAlert( h, MOV_WARNING, "Additional Data " + Num( e.Remaining() ) );
			HexValue( h, 3, "Additional Data", e, e.Remaining() );
		}
		if ( m_Heif.vRefs.size() < MAX_HEIF_ENTRIES )
			m_Heif.vRefs.push_back( ref );
	}
}

void CMOVParser::Box_idat( int hti, CBoxReader& r )
{
	m_Heif.bActive = true;
	m_Heif.bIdat = true;
	m_Heif.nIdatPos = r.FilePos();
	m_Heif.nIdatSize = r.Remaining();
	const DWORD n = std::min<DWORD>( r.Remaining(), MAX_IDAT_KEEP );
	m_Heif.vIdat.assign( r.Data(), r.Data() + n );
	Value( hti, 2, "Size", Num( r.Remaining() ) );
	HexValue( hti, 3, "Data", r, r.Remaining() );
}

void CMOVParser::Box_ipro( int hti, CBoxReader& r )
{
	BYTE v; DWORD f;
	DecodeFullBoxHeader( hti, r, v, f );
	Value( hti, 2, "ProtectionCount", Num( r.U16() ) );
	DecodeChildBoxes( hti, r );
}

void CMOVParser::Box_grpl( int hti, CBoxReader& r )
{
	m_Heif.bActive = true;
	while ( r.Remaining() >= 8 ) {
		const QWORD nPos = r.FilePos();
		const DWORD nSize = r.U32();
		const FOURCC fcc = r.Fcc();
		if ( nSize < 8 || nSize - 8 > r.Remaining() ) {
			OSNodeCreateAlert( hti, MOV_ERROR, "Invalid Box Size " + Num( nSize ) + " for " + FccText( fcc ) + "!" );
			HexValue( hti, 3, "Rest", r, r.Remaining() );
			return;
		}
		CBoxReader e = r.Sub( nSize - 8 );
		const char* sName = fcc == FCC('altr') ? "Alternatives" : fcc == FCC('ster') ? "Stereo Pair" : fcc == FCC('brst') ? "Burst"
			: fcc == FCC('pymd') ? "Image Pyramid" : "Entity Group";
		const int h = OSNodeCreate( hti, nPos, sName, FccText( fcc ), nSize );
		BYTE v; DWORD fl;
		DecodeFullBoxHeader( h, e, v, fl );
		const DWORD nGroupID = e.U32();
		Value( h, 2, "GroupID", Num( nGroupID ) );
		if ( !e.Overrun() && m_Heif.vGroups.size() < MAX_HEIF_ENTRIES )
			m_Heif.vGroups.push_back( nGroupID );
		const DWORD nCount = e.U32();
		std::string s;
		for ( DWORD i = 0; i < nCount && !e.Overrun(); ++i ) {
			const DWORD nID = e.U32();
			if ( !e.Overrun() && i < 32 )
				s += (i ? ", " : "") + Num( nID );
		}
		Value( h, 2, "EntityIDs (" + Num( nCount ) + ")", s + (nCount > 32 ? ", ..." : "") );
		if ( e.Overrun() )
			OSNodeCreateAlert( h, MOV_ERROR, "Box too short, data missing!" );
		else if ( e.Remaining() )
			HexValue( h, 3, "Group specific data", e, e.Remaining() );
	}
	if ( r.Remaining() ) {
		OSNodeCreateAlert( hti, MOV_WARNING, "Additional Data " + Num( r.Remaining() ) );
		HexValue( hti, 3, "Additional Data", r, r.Remaining() );
	}
}

void CMOVParser::Box_ipco( int hti, CBoxReader& r )
{
	m_Heif.bActive = true;
	m_Heif.bIpco = true;
	DWORD nIndex = 0;
	while ( r.Remaining() >= 8 ) {
		const QWORD nPos = r.FilePos();
		QWORD nSize = r.U32();
		const FOURCC fcc = r.Fcc();
		DWORD nHeaderSize = 8;
		if ( nSize == 1 ) {
			nSize = r.U64();
			nHeaderSize = 16;
		}
		else if ( nSize == 0 )
			nSize = (QWORD)r.Remaining() + 8;
		if ( r.Overrun() || nSize < nHeaderSize || nSize - nHeaderSize > r.Remaining() ) {
			OSNodeCreateAlert( hti, MOV_ERROR, "Invalid Box Size " + Num( nSize ) + " for " + FccText( fcc ) + "!" );
			HexValue( hti, 3, "Rest", r, r.Remaining() );
			return;
		}
		CBoxReader sub = r.Sub( static_cast<DWORD>( nSize - nHeaderSize ) );
		++nIndex;
		m_nCurHeifProp = (size_t)-1;
		if ( m_Heif.vProps.size() < MAX_HEIF_ENTRIES ) {
			HeifProp prop;
			prop.fcc = fcc;
			m_Heif.vProps.push_back( prop );
			m_nCurHeifProp = m_Heif.vProps.size() - 1;
		}
		OSNodeCreateValue( hti, 3, "Property #" + Num( nIndex ) + ": " + FccText( fcc ) );
		DecodeBox( hti, fcc, nPos, nHeaderSize, sub );
		m_nCurHeifProp = (size_t)-1;
	}
	if ( r.Remaining() > 0 ) {
		OSNodeCreateAlert( hti, MOV_WARNING, "Additional Data " + Num( r.Remaining() ) );
		HexValue( hti, 3, "Additional Data", r, r.Remaining() );
	}
}

void CMOVParser::Box_ipma( int hti, CBoxReader& r )
{
	BYTE v; DWORD f;
	DecodeFullBoxHeader( hti, r, v, f );
	m_Heif.bActive = true;
	const DWORD nCount = r.U32();
	Value( hti, 2, "EntryCount", Num( nCount ) );
	DWORD i = 0;
	for ( ; i < nCount && !r.Overrun(); ++i ) {
		const DWORD nID = v < 1 ? (DWORD)r.U16() : r.U32();
		const BYTE nAssoc = r.U8();
		if ( r.Overrun() )
			break;
		HeifItem* p = HeifGetItem( nID );
		std::string s;
		for ( DWORD j = 0; j < nAssoc && !r.Overrun(); ++j ) {
			bool bEssential;
			WORD nIndex;
			if ( f & 1 ) {
				const WORD w = r.U16();
				bEssential = (w & 0x8000) != 0;
				nIndex = static_cast<WORD>( w & 0x7fff );
			}
			else {
				const BYTE b = r.U8();
				bEssential = (b & 0x80) != 0;
				nIndex = static_cast<WORD>( b & 0x7f );
			}
			if ( r.Overrun() )
				break;
			if ( p && p->vProps.size() < 256 )
				p->vProps.push_back( { bEssential, nIndex } );
			s += j ? ", " : " ";
			s += "#" + Num( nIndex );
			if ( nIndex >= 1 && nIndex <= m_Heif.vProps.size() )
				s += " " + FccText( m_Heif.vProps[nIndex - 1u].fcc );
			if ( bEssential )
				s += " (essential)";
		}
		if ( ShowEntry( i ) )
			OSNodeCreateValue( hti, "Item ID " + Num( nID ) + ":" + (s.empty() ? std::string( " no properties" ) : s) );
	}
	MoreEntries( hti, Settings.nTraceIdx1Entries, i );
}

void CMOVParser::Box_ispe( int hti, CBoxReader& r )
{
	BYTE v; DWORD f;
	DecodeFullBoxHeader( hti, r, v, f );
	const DWORD w = r.U32(), h = r.U32();
	Value( hti, 2, "ImageSize", Num( w ) + "x" + Num( h ) );
	if ( m_nCurHeifProp < m_Heif.vProps.size() ) {
		m_Heif.vProps[m_nCurHeifProp].nWidth = w;
		m_Heif.vProps[m_nCurHeifProp].nHeight = h;
	}
}

void CMOVParser::Box_pixi( int hti, CBoxReader& r ) 
{
	BYTE v; DWORD f;
	DecodeFullBoxHeader( hti, r, v, f );
	const BYTE nChannels = r.U8();
	std::string s;
	for ( DWORD i = 0; i < nChannels && !r.Overrun(); ++i ) {
		const BYTE n = r.U8();
		if ( !r.Overrun() )
			s += (i ? "," : "") + Num( n );
	}
	Value( hti, 2, "Channels", Num( nChannels ) );
	Value( hti, 2, "BitsPerChannel", s );
}

void CMOVParser::Box_irot( int hti, CBoxReader& r )
{
	const BYTE b = r.U8();
	const int nAngle = (b & 3) * 90;
	Value( hti, 2, "Rotation", Num( nAngle ) + " degrees anti-clockwise" );
	if ( m_nCurHeifProp < m_Heif.vProps.size() && !r.Overrun() )
		m_Heif.vProps[m_nCurHeifProp].nAngle = nAngle;
}

void CMOVParser::Box_imir( int hti, CBoxReader& r )
{
	const BYTE b = r.U8();
	const int nAxis = b & 1;
	Value( hti, 2, "MirrorAxis", nAxis ? "1 (horizontal axis, top-bottom flip)" : "0 (vertical axis, left-right flip)" );
	if ( m_nCurHeifProp < m_Heif.vProps.size() && !r.Overrun() )
		m_Heif.vProps[m_nCurHeifProp].nMirror = nAxis;
}

void CMOVParser::Box_auxC( int hti, CBoxReader& r )
{
	BYTE v; DWORD f;
	DecodeFullBoxHeader( hti, r, v, f );
	const std::string s = r.CString();
	Value( hti, 2, "AuxType", "\"" + OneLine( Utf8( s ), 256 ) + "\" (" + AuxTypeName( s ) + ")" );
	if ( r.Remaining() )
		HexValue( hti, 3, "AuxSubtype", r, r.Remaining() );
	if ( m_nCurHeifProp < m_Heif.vProps.size() )
		m_Heif.vProps[m_nCurHeifProp].sAuxType = s.substr( 0, 256 );
}

void CMOVParser::Box_lsel( int hti, CBoxReader& r ) 
{
	const WORD n = r.U16();
	Value( hti, 2, "LayerID", Num( n ) + (n == 0xffff ? " (all layers)" : "") );
}

void CMOVParser::Box_a1op( int hti, CBoxReader& r ) 
{
	Value( hti, 2, "OperatingPoint", Num( r.U8() ) );
}

void CMOVParser::Box_a1lx( int hti, CBoxReader& r ) 
{
	const BYTE b = r.U8();
	const bool bLarge = (b & 1) != 0;
	std::string s;
	for ( int i = 0; i < 3; ++i )
		s += (i ? ", " : "") + Num( bLarge ? r.U32() : (DWORD)r.U16() );
	Value( hti, 2, "LayerSizes", s );
}

void CMOVParser::Box_rloc( int hti, CBoxReader& r ) 
{
	BYTE v; DWORD f;
	DecodeFullBoxHeader( hti, r, v, f );
	const DWORD x = r.U32(), y = r.U32();
	Value( hti, 2, "Offset (horizontal/vertical)", Num( x ) + "/" + Num( y ) );
}

void CMOVParser::Box_amve( int hti, CBoxReader& r ) 
{
	const DWORD nIlluminance = r.U32();
	const WORD x = r.U16(), y = r.U16();
	Value( hti, 2, "AmbientIlluminance", Fixed( nIlluminance * 0.0001, 4 ) + " lux" );
	Value( hti, 2, "AmbientLight (x,y)", Fixed( x * 0.00002, 5 ) + "," + Fixed( y * 0.00002, 5 ) );
}

bool CMOVParser::HeifReadItem( const HeifItem& item, DWORD nMax, std::vector<BYTE>& v )
{
	v.clear();
	if ( !item.bLoc || item.nDataRef != 0 || item.nMethod > 1 )
		return false;
	const QWORD nFileSize = GetReadFileSize();
	for ( const auto& e : item.vExtents ) {
		if ( v.size() >= nMax )
			break;
		const QWORD nStart = item.nBase + e.first;
		if ( e.first > ~0ULL - item.nBase )
			return false;
		if ( item.nMethod == 0 ) {
			if ( nStart > nFileSize )
				return false;
			QWORD nLength = e.second ? e.second : nFileSize - nStart;
			if ( nLength > nFileSize - nStart )
				return false;
			const DWORD n = static_cast<DWORD>( std::min<QWORD>( nLength, nMax - v.size() ) );
			const size_t nOld = v.size();
			v.resize( nOld + n );
			if ( n > 0 && !PeekFile( nStart, v.data() + nOld, n ) )
				return false;
		}
		else {
			if ( nStart > m_Heif.vIdat.size() )
				return false;
			QWORD nLength = e.second ? e.second : m_Heif.vIdat.size() - nStart;
			if ( nLength > m_Heif.vIdat.size() - nStart )
				return false;
			const size_t n = static_cast<size_t>( std::min<QWORD>( nLength, nMax - v.size() ) );
			v.insert( v.end(), m_Heif.vIdat.begin() + static_cast<ptrdiff_t>( nStart ), m_Heif.vIdat.begin() + static_cast<ptrdiff_t>( nStart + n ) );
		}
	}
	return true;
}

void CMOVParser::DecodeItemData( int hti, DWORD nItemID, FOURCC fccType, const BYTE* p, DWORD n, DWORD nTotal ) const
{
	const int h = OSNodeCreateValue( hti, "Item ID " + Num( nItemID ) + " " + ItemTypeText( fccType ) + ", " + Num( nTotal ) + " bytes" );
	CBoxReader r( p, n, 0 );
	if ( fccType == FCC('grid') || fccType == FCC('iovl') ) {
		const BYTE v = r.U8(), f = r.U8();
		Value( h, 3, "Version/Flags", Num( v ) + "/" + Hex( f, 2 ) );
		if ( fccType == FCC('grid') ) {
			const DWORD nRows = (DWORD)r.U8() + 1, nCols = (DWORD)r.U8() + 1;
			Value( h, 2, "Layout", Num( nRows ) + " rows x " + Num( nCols ) + " columns (" + Num( nRows * nCols ) + " tiles)" );
		}
		else {
			std::string s;
			for ( int i = 0; i < 4; ++i )
				s += (i ? "," : "") + Num( r.U16() );
			Value( h, 2, "CanvasFillValue (RGBA)", s );
		}
		const DWORD w = (f & 1) ? r.U32() : r.U16();
		const DWORD hh = (f & 1) ? r.U32() : r.U16();
		Value( h, 2, "OutputSize", Num( w ) + "x" + Num( hh ) );
		if ( r.Overrun() )
			OSNodeCreateAlert( h, MOV_ERROR, "Item data too short!" );
		else if ( fccType == FCC('grid') && r.Remaining() )
			OSNodeCreateAlert( h, MOV_WARNING, "Additional Data " + Num( r.Remaining() ) );
	}
	else if ( fccType == FCC('Exif') )
		DecodeExif( h, p, n );
	else if ( fccType == FCC('mime') )
		XmlText( h, "Content", p, n );
	else
		HexValue( h, 3, "Data", r, std::min<DWORD>( n, 64 ) );
}

// manufacturer of an Exif MakerNote, only from its well known header (no decoding)
static const char* MakerNoteKind( const BYTE* p, DWORD n, const std::string& sMake )
{
	auto Has = [p, n]( const char* s ) { const size_t l = strlen( s ); return n >= l && memcmp( p, s, l ) == 0; };
	if ( Has( "Apple iOS" ) )
		return "Apple";
	if ( Has( "Nikon" ) )
		return "Nikon";
	if ( Has( "OLYMPUS" ) || Has( "OM SYSTEM" ) )
		return "Olympus / OM System";
	if ( Has( "FUJIFILM" ) )
		return "Fujifilm";
	if ( Has( "Panasonic" ) )
		return "Panasonic";
	if ( Has( "SONY" ) )
		return "Sony";
	if ( Has( "PENTAX" ) || Has( "AOC" ) )
		return "Pentax";
	if ( Has( "LEICA" ) )
		return "Leica";
	if ( Has( "HUAWEI" ) )
		return "Huawei";
	if ( sMake.compare( 0, 5, "Canon" ) == 0 )
		return "Canon (no header, by Make)";
	if ( sMake.compare( 0, 7, "samsung" ) == 0 || sMake.compare( 0, 7, "Samsung" ) == 0 || sMake.compare( 0, 7, "SAMSUNG" ) == 0 )
		return "Samsung (no header, by Make)";
	return nullptr;
}

// Exif: 4 bytes offset to the TIFF header, then TIFF with IFD0, which may point to the Exif IFD (0x8769) and the GPS IFD (0x8825)
void CMOVParser::DecodeExif( int hti, const BYTE* p, DWORD n ) const
{
	if ( n < 4 ) {
		OSNodeCreateAlert( hti, MOV_ERROR, "Exif data too short!" );
		return;
	}
	const DWORD nTiffOffset = MovBE32( p );
	Value( hti, 3, "TiffHeaderOffset", Num( nTiffOffset ) );
	if ( nTiffOffset > n - 4 || n - 4 - nTiffOffset < 8 ) {
		OSNodeCreateAlert( hti, MOV_ERROR, "TIFF header offset beyond the Exif data!" );
		return;
	}
	const BYTE* t = p + 4 + nTiffOffset;
	const DWORD nTiff = n - 4 - nTiffOffset;
	const bool bLE = t[0] == 'I' && t[1] == 'I';
	if ( !bLE && !(t[0] == 'M' && t[1] == 'M') ) {
		OSNodeCreateAlert( hti, MOV_ERROR, "No TIFF byte order mark!" );
		return;
	}
	auto R16 = [bLE]( const BYTE* q ) { return bLE ? MovLE16( q ) : MovBE16( q ); };
	auto R32 = [bLE]( const BYTE* q ) { return bLE ? MovLE32( q ) : MovBE32( q ); };
	Value( hti, 2, "ByteOrder", bLE ? "little endian (II)" : "big endian (MM)" );
	if ( R16( t + 2 ) != 42 )
		OSNodeCreateAlert( hti, MOV_WARNING, "TIFF magic number is not 42!" );
	const DWORD nIfd0 = R32( t + 4 );
	if ( nIfd0 > nTiff - 2 || nIfd0 < 8 ) {
		OSNodeCreateAlert( hti, MOV_ERROR, "IFD0 offset " + Num( nIfd0 ) + " outside of the Exif data (" + Num( n ) + " bytes read)!" );
		return;
	}

	// field access, all bounded by the TIFF data
	static const BYTE nTypeSize[] = { 0, 1, 1, 2, 4, 8, 1, 1, 2, 4, 8, 4, 8 }; // TIFF field types 1..12
	auto Data = [&]( const BYTE* e, WORD nType, DWORD nCount, DWORD nMin ) -> const BYTE* {
		if ( nType == 0 || nType >= _countof( nTypeSize ) || nCount < nMin || nCount > nTiff )
			return nullptr;
		const QWORD nBytes = (QWORD)nCount * nTypeSize[nType];
		if ( nBytes <= 4 )
			return e + 8; // value inside the entry
		const DWORD nOffset = R32( e + 8 );
		return nOffset <= nTiff && nBytes <= nTiff - nOffset ? t + nOffset : nullptr;
	};
	auto Text = [&]( const BYTE* e, WORD nType, DWORD nCount, bool& bOk ) -> std::string {
		const BYTE* s = nType == 2 ? Data( e, nType, nCount, 1 ) : nullptr;
		bOk = s != nullptr;
		if ( !s )
			return std::string();
		DWORD nLen = 0;
		while ( nLen < nCount && nLen < 256 && s[nLen] != 0 )
			++nLen;
		return OneLine( ToStringFromUTF8( reinterpret_cast<const char*>( s ), nLen ), 256 );
	};
	auto UInt = [&]( const BYTE* e, WORD nType, DWORD nCount, DWORD i, DWORD& nValue ) -> bool {
		if ( nType != 1 && nType != 3 && nType != 4 )
			return false;
		const BYTE* d = Data( e, nType, nCount, i + 1 );
		if ( !d )
			return false;
		nValue = nType == 1 ? d[i] : nType == 3 ? (DWORD)R16( d + 2 * i ) : R32( d + 4 * i );
		return true;
	};
	auto Rat = [&]( const BYTE* e, WORD nType, DWORD nCount, DWORD i, double& f ) -> bool {
		if ( nType != 5 && nType != 10 )
			return false;
		const BYTE* d = Data( e, nType, nCount, i + 1 );
		if ( !d )
			return false;
		const DWORD a = R32( d + 8 * i ), b = R32( d + 8 * i + 4 );
		if ( b == 0 )
			return false;
		f = nType == 5 ? (double)a / (double)b : (double)static_cast<int>( a ) / (double)static_cast<int>( b );
		return true;
	};
	auto Deg = [&]( const BYTE* e, WORD nType, DWORD nCount, double& f ) -> bool { // degrees, minutes, seconds
		double d = 0, m = 0, s = 0;
		if ( !Rat( e, nType, nCount, 0, d ) || !Rat( e, nType, nCount, 1, m ) || !Rat( e, nType, nCount, 2, s ) )
			return false;
		f = d + m / 60.0 + s / 3600.0;
		return true;
	};
	auto Pad2 = []( DWORD v ) { return (v < 10 ? "0" : "") + Num( v ); };

	static constexpr const char* sOrientation[] = { "?", "normal", "mirrored horizontally", "rotated 180", "mirrored vertically",
		"mirrored horizontally, rotated 270 CW", "rotated 90 CW", "mirrored horizontally, rotated 90 CW", "rotated 270 CW" };
	static constexpr const char* sProgram[] = { "not defined", "manual", "normal program", "aperture priority", "shutter priority",
		"creative program", "action program", "portrait mode", "landscape mode" };

	struct ExifIfd { DWORD nOffset; int nKind; int hti; }; // kind 0: IFD0, 1: Exif IFD, 2: GPS IFD
	std::vector<ExifIfd> vIfds;
	vIfds.push_back( { nIfd0, 0, hti } );
	std::vector<DWORD> vSeen;
	DWORD nTotal = 0;
	std::string sMake, sLatRef, sLonRef;
	DWORD nAltRef = 0;
	for ( size_t k = 0; k < vIfds.size() && k < 3; ++k ) {
		ExifIfd ifd = vIfds[k];
		if ( ifd.nKind != 0 ) // node created here, the text output is sequential
			ifd.hti = OSNodeCreate( hti, ifd.nKind == 1 ? "Exif IFD" : "GPS IFD" );
		const std::string sIfd = ifd.nKind == 0 ? "IFD0" : ifd.nKind == 1 ? "Exif IFD" : "GPS IFD";
		if ( std::find( vSeen.begin(), vSeen.end(), ifd.nOffset ) != vSeen.end() ) {
			OSNodeCreateAlert( ifd.hti, MOV_WARNING, sIfd + " points to an IFD read before (loop)!" );
			continue;
		}
		vSeen.push_back( ifd.nOffset );
		if ( ifd.nOffset < 8 || ifd.nOffset > nTiff - 2 ) {
			OSNodeCreateAlert( ifd.hti, MOV_WARNING, sIfd + " offset " + Num( ifd.nOffset ) + " outside of the Exif data!" );
			continue;
		}
		const DWORD nEntries = R16( t + ifd.nOffset );
		Value( ifd.hti, 3, sIfd + " Entries", Num( nEntries ) );
		for ( DWORD i = 0; i < nEntries && i < 512; ++i ) {
			if ( ++nTotal > 2048 ) {
				OSNodeCreateAlert( ifd.hti, MOV_WARNING, "Too many Exif entries, rest not evaluated!" );
				break;
			}
			const DWORD nPos = ifd.nOffset + 2 + i * 12;
			if ( nTiff < 12 || nPos > nTiff - 12 ) {
				OSNodeCreateAlert( ifd.hti, MOV_WARNING, sIfd + " truncated!" );
				break;
			}
			const BYTE* e = t + nPos;
			const WORD nTag = R16( e ), nType = R16( e + 2 );
			const DWORD nCount = R32( e + 4 );
			const int h = ifd.hti;
			bool bOk = false;
			DWORD u = 0;
			double f = 0;
			const char* sText = nullptr; // name of a plain text field
			if ( ifd.nKind == 0 ) {
				switch ( nTag ) {
				case 0x010e: sText = "ImageDescription"; break;
				case 0x010f: sText = "Make"; break;
				case 0x0110: sText = "Model"; break;
				case 0x0131: sText = "Software"; break;
				case 0x0132: sText = "DateTime"; break;
				case 0x013b: sText = "Artist"; break;
				case 0x013c: sText = "HostComputer"; break;
				case 0x8298: sText = "Copyright"; break;
				case 0x0112:
					if ( UInt( e, nType, nCount, 0, u ) )
						Value( h, 2, "Orientation", Num( u ) + " (" + sOrientation[u <= 8 ? u : 0] + ")" );
					break;
				case 0x011a:
				case 0x011b:
					if ( Rat( e, nType, nCount, 0, f ) )
						Value( h, 2, nTag == 0x011a ? "XResolution" : "YResolution", Double( f ) );
					break;
				case 0x0128:
					if ( UInt( e, nType, nCount, 0, u ) )
						Value( h, 2, "ResolutionUnit", Num( u ) + (u == 2 ? " (inch)" : u == 3 ? " (cm)" : "") );
					break;
				case 0x8769:
				case 0x8825:
					if ( UInt( e, nType, nCount, 0, u ) && vIfds.size() < 3 )
						vIfds.push_back( { u, nTag == 0x8769 ? 1 : 2, hti } );
					break;
				}
			}
			else if ( ifd.nKind == 1 ) {
				switch ( nTag ) {
				case 0x9003: sText = "DateTimeOriginal"; break;
				case 0x9004: sText = "DateTimeDigitized"; break;
				case 0x9010: sText = "OffsetTime"; break;
				case 0x9011: sText = "OffsetTimeOriginal"; break;
				case 0xa433: sText = "LensMake"; break;
				case 0xa434: sText = "LensModel"; break;
				case 0x9000:
					if ( nType == 7 && nCount == 4 )
						Value( h, 2, "ExifVersion", Utf8( std::string( reinterpret_cast<const char*>( e + 8 ), 4 ) ) );
					break;
				case 0x829a:
					if ( Rat( e, nType, nCount, 0, f ) )
						Value( h, 2, "ExposureTime", (f > 0.000001 && f < 1.0 ? "1/" + Num( static_cast<DWORD>( 1.0 / f + 0.5 ) ) : Double( f )) + " s" );
					break;
				case 0x829d:
					if ( Rat( e, nType, nCount, 0, f ) )
						Value( h, 2, "FNumber", "f/" + Fixed( f, 1 ) );
					break;
				case 0x8822:
					if ( UInt( e, nType, nCount, 0, u ) )
						Value( h, 2, "ExposureProgram", Num( u ) + " (" + (u <= 8 ? sProgram[u] : "?") + ")" );
					break;
				case 0x8827:
					if ( UInt( e, nType, nCount, 0, u ) )
						Value( h, 2, "ISO", Num( u ) );
					break;
				case 0x920a:
					if ( Rat( e, nType, nCount, 0, f ) )
						Value( h, 2, "FocalLength", Fixed( f, 2 ) + " mm" );
					break;
				case 0xa405:
					if ( UInt( e, nType, nCount, 0, u ) )
						Value( h, 2, "FocalLengthIn35mmFilm", Num( u ) + " mm" );
					break;
				case 0x9209:
					if ( UInt( e, nType, nCount, 0, u ) ) {
						static constexpr const char* sMode[] = { "", ", compulsory flash", ", flash suppressed", ", auto mode" };
						Value( h, 2, "Flash", Num( u ) + " (" + ((u & 0x20) ? "no flash function" : (u & 1) ? "fired" : "did not fire") + sMode[(u >> 3) & 3]
							+ ((u & 0x40) ? ", red-eye reduction" : "") + ")" );
					}
					break;
				case 0xa403:
					if ( UInt( e, nType, nCount, 0, u ) )
						Value( h, 2, "WhiteBalance", Num( u ) + (u == 0 ? " (auto)" : u == 1 ? " (manual)" : "") );
					break;
				case 0xa001:
					if ( UInt( e, nType, nCount, 0, u ) )
						Value( h, 2, "ColorSpace", Num( u ) + (u == 1 ? " (sRGB)" : u == 2 ? " (Adobe RGB)" : u == 0xffff ? " (uncalibrated)" : "") );
					break;
				case 0xa002:
					if ( UInt( e, nType, nCount, 0, u ) )
						Value( h, 2, "PixelXDimension", Num( u ) );
					break;
				case 0xa003:
					if ( UInt( e, nType, nCount, 0, u ) )
						Value( h, 2, "PixelYDimension", Num( u ) );
					break;
				case 0x9286:
					if ( const BYTE* d = nType == 7 ? Data( e, nType, nCount, 8 ) : nullptr ) {
						if ( memcmp( d, "ASCII\0\0\0", 8 ) == 0 ) {
							DWORD nLen = 0;
							while ( nLen < nCount - 8 && nLen < 256 && d[8 + nLen] != 0 )
								++nLen;
							Value( h, 2, "UserComment", "\"" + OneLine( ToStringFromUTF8( reinterpret_cast<const char*>( d + 8 ), nLen ), 256 ) + "\"" );
						}
						else
							Value( h, 2, "UserComment", Num( nCount - 8 ) + " bytes, " + (memcmp( d, "UNICODE\0", 8 ) == 0 ? "Unicode"
								: memcmp( d, "JIS\0\0\0\0\0", 8 ) == 0 ? "JIS" : "undefined character code") );
					}
					break;
				case 0x927c:
					if ( const BYTE* d = Data( e, nType, nCount, 1 ) ) {
						const char* sKind = MakerNoteKind( d, nCount, sMake );
						Value( h, 2, "MakerNote", Num( nCount ) + " bytes" + (sKind ? ", " + std::string( sKind ) : std::string( ", unknown format" )) + " (not decoded)" );
					}
					else
						OSNodeCreateAlert( h, MOV_WARNING, "MakerNote outside of the Exif data!" );
					break;
				}
			}
			else {
				switch ( nTag ) {
				case 0x0000:
					if ( nType == 1 && nCount == 4 )
						Value( h, 2, "GPSVersionID", Num( (DWORD)e[8] ) + "." + Num( (DWORD)e[9] ) + "." + Num( (DWORD)e[10] ) + "." + Num( (DWORD)e[11] ) );
					break;
				case 0x0001:
					sLatRef = Text( e, nType, nCount, bOk );
					break;
				case 0x0003:
					sLonRef = Text( e, nType, nCount, bOk );
					break;
				case 0x0002:
				case 0x0004:
					if ( Deg( e, nType, nCount, f ) ) {
						const std::string& sRef = nTag == 2 ? sLatRef : sLonRef;
						const bool bNeg = sRef == "S" || sRef == "W";
						Value( h, 2, nTag == 2 ? "Latitude" : "Longitude", Fixed( f, 6 ) + " " + (sRef.empty() ? std::string( "(no reference)" ) : sRef)
							+ " (" + Fixed( bNeg ? -f : f, 6 ) + ")" );
					}
					else
						OSNodeCreateAlert( h, MOV_WARNING, nTag == 2 ? "Invalid GPS latitude!" : "Invalid GPS longitude!" );
					break;
				case 0x0005:
					UInt( e, nType, nCount, 0, nAltRef );
					break;
				case 0x0006:
					if ( Rat( e, nType, nCount, 0, f ) )
						Value( h, 2, "Altitude", Fixed( f, 2 ) + (nAltRef == 1 ? " m below sea level" : " m above sea level") );
					break;
				case 0x0007: {
					double m = 0, s = 0;
					if ( Rat( e, nType, nCount, 0, f ) && Rat( e, nType, nCount, 1, m ) && Rat( e, nType, nCount, 2, s ) && f >= 0 && f < 24 && m >= 0 && m < 60 && s >= 0 && s < 61 )
						Value( h, 2, "TimeStamp", Pad2( static_cast<DWORD>( f ) ) + ":" + Pad2( static_cast<DWORD>( m ) ) + ":" + Pad2( static_cast<DWORD>( s ) )
							+ (s != floor( s ) ? "." + Num( static_cast<DWORD>( (s - floor( s )) * 1000.0 + 0.5 ) ) : std::string()) + " UTC" );
					break; }
				case 0x001d: sText = "DateStamp"; break;
				case 0x0010: sText = "ImgDirectionRef"; break;
				case 0x0011:
					if ( Rat( e, nType, nCount, 0, f ) )
						Value( h, 2, "ImgDirection", Fixed( f, 2 ) + " degrees" );
					break;
				case 0x000c: sText = "SpeedRef"; break;
				case 0x000d:
					if ( Rat( e, nType, nCount, 0, f ) )
						Value( h, 2, "Speed", Fixed( f, 2 ) );
					break;
				}
			}
			if ( sText ) {
				const std::string s = Text( e, nType, nCount, bOk );
				if ( bOk ) {
					Value( h, 2, sText, "\"" + s + "\"" );
					if ( nTag == 0x010f && ifd.nKind == 0 )
						sMake = s;
				}
				else if ( nType != 2 )
					OSNodeCreateAlert( h, MOV_WARNING, std::string( sText ) + ": not a text field (type " + Num( (DWORD)nType ) + ")!" );
				else
					OSNodeCreateAlert( h, MOV_WARNING, std::string( sText ) + ": text (" + Num( nCount ) + " bytes at TIFF offset " + Num( nCount > 4 ? R32( e + 8 ) : 0u )
						+ ") outside of the Exif TIFF data (" + Num( nTiff ) + " bytes)!" );
			}
		}
	}
}
void CMOVParser::XmlText( int hti, const std::string& sName, const BYTE* p, DWORD n ) const
{
	if ( !p )
		return;
	const DWORD nMax = Settings.nVerbosity >= 4 ? 1024u * 1024u : 2000u;
	const DWORD nConvert = std::min<DWORD>( n, nMax * 4u ); // UTF-8: at most 4 bytes per character
	std::string s = OneLine( ToStringFromUTF8( reinterpret_cast<const char*>( p ), nConvert ), nMax );
	if ( nConvert < n && TextLength( s ) <= nMax )
		s += "...";
	Value( hti, 3, sName + " (" + Num( n ) + " bytes)", s );
}

void CMOVParser::HeifFinish( int hti )
{
	if ( !m_Heif.bActive )
		return;
	const bool bPict = m_Heif.fccHandler == 0 || m_Heif.fccHandler == FCC('pict'); // other handlers ('null', 'meta', ...): no image collection
	const int htiSum = OSNodeCreate( hti, bPict ? "Image Items Summary" : "Items Summary" );
	const size_t nProps = m_Heif.vProps.size();
	auto IsGroup = [this]( DWORD nID ) { return std::find( m_Heif.vGroups.begin(), m_Heif.vGroups.end(), nID ) != m_Heif.vGroups.end(); };
	size_t nGroupEntries = 0; // entity groups with associated properties are listed in mItems as well
	for ( const auto& e : m_Heif.mItems )
		if ( !e.second.bInfe && IsGroup( e.first ) )
			++nGroupEntries;
	Value( htiSum, 2, "Items", Num( m_Heif.mItems.size() - nGroupEntries ) + (m_Heif.vGroups.empty() ? std::string() : ", entity groups " + Num( m_Heif.vGroups.size() ))
		+ ", properties " + Num( nProps ) + ", references " + Num( m_Heif.vRefs.size() ) );
	if ( m_Heif.nItemsDropped )
		OSNodeCreateAlert( htiSum, MOV_WARNING, "Too many items, " + Num( m_Heif.nItemsDropped ) + " not evaluated!" );

	// structural checks
	std::vector<std::string> vNoInfe, vNoLoc, vBadProp, vBadRef, vBeyond;
	DWORD nNoInfe = 0, nNoLoc = 0, nBadProp = 0, nBadRef = 0, nBeyond = 0;
	const QWORD nFileSize = GetReadFileSize();
	for ( const auto& e : m_Heif.mItems ) {
		const HeifItem& item = e.second;
		if ( !item.bInfe && !IsGroup( e.first ) && nNoInfe++ < MAX_EXAMPLES )
			vNoInfe.push_back( "Item ID " + Num( e.first ) );
		const bool bNeedsData = item.fccType != 0 && item.fccType != FCC('iden');
		if ( item.bInfe && bNeedsData && !item.bLoc && nNoLoc++ < MAX_EXAMPLES )
			vNoLoc.push_back( "Item ID " + Num( e.first ) + " " + FCCToString( item.fccType ) );
		for ( const auto& prop : item.vProps )
			if ( prop.second > nProps && nBadProp++ < MAX_EXAMPLES )
				vBadProp.push_back( "Item ID " + Num( e.first ) + ": property index " + Num( prop.second ) + " of " + Num( nProps ) );
		if ( item.bLoc && item.nDataRef == 0 && item.nMethod <= 1 ) {
			const QWORD nLimit = item.nMethod == 0 ? nFileSize : m_Heif.nIdatSize;
			for ( const auto& x : item.vExtents ) {
				const bool bOverflow = x.first > ~0ULL - item.nBase;
				const QWORD nStart = item.nBase + x.first;
				if ( (bOverflow || nStart > nLimit || x.second > nLimit - nStart || (item.nMethod == 1 && !m_Heif.bIdat)) && nBeyond++ < MAX_EXAMPLES )
					vBeyond.push_back( "Item ID " + Num( e.first ) + ": " + (item.nMethod == 0 ? "file" : "idat") + " offset " + (bOverflow ? std::string( "overflow" ) : Num( nStart ))
						+ ", length " + Num( x.second ) + " beyond " + (item.nMethod == 0 ? "the end of the file (" : "the idat (") + Num( nLimit ) + " bytes)" );
			}
		}
	}
	std::vector<std::string> vZeroRef;
	DWORD nZeroRef = 0;
	auto IsKnown = [this, &IsGroup]( DWORD nID ) { return m_Heif.mItems.contains( nID ) || IsGroup( nID ); };
	for ( const auto& ref : m_Heif.vRefs ) {
		if ( !IsKnown( ref.nFrom ) && nBadRef++ < MAX_EXAMPLES )
			vBadRef.push_back( FCCToString( ref.fcc ) + " from unknown item ID " + Num( ref.nFrom ) );
		for ( const DWORD nTo : ref.vTo ) {
			if ( nTo == 0 ) { // item ID 0 is never a valid item, seen e.g. for the 'auxl' of the alpha image in GPAC written AVIF sequences
				if ( nZeroRef++ < MAX_EXAMPLES )
					vZeroRef.push_back( FCCToString( ref.fcc ) + " from item ID " + Num( ref.nFrom ) + " to item ID 0" );
			}
			else if ( !IsKnown( nTo ) && nBadRef++ < MAX_EXAMPLES )
				vBadRef.push_back( FCCToString( ref.fcc ) + " from item ID " + Num( ref.nFrom ) + " to unknown item ID " + Num( nTo ) );
		}
	}
	auto Report = [this, htiSum]( CIOService::EPRIORITY e, DWORD nCount, const std::string& sMsg, const std::vector<std::string>& vEx ) {
		if ( nCount == 0 )
			return;
		const int h = OSNodeCreateAlert( htiSum, e, Num( nCount ) + " " + sMsg );
		for ( const auto& s : vEx )
			OSNodeCreateValue( h, s );
	};
	Report( MOV_WARNING, nNoInfe, "items without 'infe' entry (located or with properties)!", vNoInfe );
	Report( MOV_WARNING, nNoLoc, "items without 'iloc' entry!", vNoLoc );
	Report( MOV_ERROR, nBadProp, "property associations with an index beyond 'ipco'!", vBadProp );
	Report( MOV_ERROR, nBadRef, "item references to unknown items!", vBadRef );
	Report( MOV_WARNING, nZeroRef, "item references to the invalid item ID 0, the referenced image is not linked!", vZeroRef );
	Report( MOV_ERROR, nBeyond, "item extents beyond the data!", vBeyond );

	// primary item
	auto Find = [this]( DWORD nID ) -> const HeifItem* {
		auto it = m_Heif.mItems.find( nID );
		return it != m_Heif.mItems.end() ? &it->second : nullptr;
	};
	const HeifItem* pPrimary = m_Heif.bPrimary ? Find( m_Heif.nPrimary ) : nullptr;
	if ( !m_Heif.bPrimary && bPict )
		OSNodeCreateAlert( htiSum, MOV_WARNING, "No primary item ('pitm')!" );
	else if ( !m_Heif.bPrimary )
		Value( htiSum, 3, "PrimaryItem", "none (handler " + FCCToString( m_Heif.fccHandler ) + ", no image collection)" );
	else if ( !pPrimary || !pPrimary->bInfe )
		OSNodeCreateAlert( htiSum, MOV_ERROR, "Primary item ID " + Num( m_Heif.nPrimary ) + " not defined in 'iinf'!" );
	if ( pPrimary ) {
		Value( htiSum, 2, "PrimaryItem", "ID " + Num( m_Heif.nPrimary ) + ", " + ItemTypeText( pPrimary->fccType ) );
		if ( const HeifProp* p = HeifItemProp( *pPrimary, FCC('ispe') ) )
			Value( htiSum, 2, "ImageSize", Num( p->nWidth ) + "x" + Num( p->nHeight ) );
		else
			OSNodeCreateAlert( htiSum, MOV_WARNING, "Primary item has no 'ispe' (image size) property!" );
		const HeifProp* pRot = HeifItemProp( *pPrimary, FCC('irot') );
		Value( htiSum, 2, "Rotation", pRot && pRot->nAngle >= 0 ? Num( pRot->nAngle ) + " degrees anti-clockwise" : std::string( "none" ) );
		if ( const HeifProp* p = HeifItemProp( *pPrimary, FCC('imir') ) )
			Value( htiSum, 2, "Mirror", p->nMirror == 1 ? "top-bottom" : "left-right" );
		if ( const HeifProp* p = HeifItemProp( *pPrimary, FCC('colr') ) )
			Value( htiSum, 2, "Colour", FCCToString( p->fccColour ) );
		for ( const auto& prop : pPrimary->vProps )
			if ( prop.first && prop.second >= 1 && prop.second <= nProps && !FindIsoBox( m_Heif.vProps[prop.second - 1u].fcc ) )
				OSNodeCreateAlert( htiSum, MOV_WARNING, "Primary item has the unknown essential property " + FccText( m_Heif.vProps[prop.second - 1u].fcc ) + "!" );
		// grid / overlay layout
		if ( pPrimary->fccType == FCC('grid') || pPrimary->fccType == FCC('iovl') ) {
			DWORD nTiles = 0;
			for ( const auto& ref : m_Heif.vRefs )
				if ( ref.fcc == FCC('dimg') && ref.nFrom == m_Heif.nPrimary )
					nTiles += ref.nCount;
			std::vector<BYTE> v;
			if ( HeifReadItem( *pPrimary, 64, v ) && v.size() >= 8 && pPrimary->fccType == FCC('grid') ) {
				const DWORD nRows = (DWORD)v[2] + 1, nCols = (DWORD)v[3] + 1;
				const bool b32 = (v[1] & 1) != 0;
				const DWORD w = b32 ? (v.size() >= 12 ? MovBE32( v.data() + 4 ) : 0) : MovBE16( v.data() + 4 );
				const DWORD hh = b32 ? (v.size() >= 12 ? MovBE32( v.data() + 8 ) : 0) : MovBE16( v.data() + 6 );
				Value( htiSum, 2, "Grid", Num( nRows ) + " rows x " + Num( nCols ) + " columns, output " + Num( w ) + "x" + Num( hh ) + ", " + Num( nTiles ) + " tiles referenced ('dimg')" );
				if ( nTiles != nRows * nCols )
					OSNodeCreateAlert( htiSum, MOV_ERROR, "Grid needs " + Num( nRows * nCols ) + " tiles, but " + Num( nTiles ) + " are referenced!" );
			}
			else
				Value( htiSum, 2, "DerivedFrom", Num( nTiles ) + " images ('dimg')" );
		}
		// thumbnails, auxiliary images, metadata
		for ( const auto& ref : m_Heif.vRefs ) {
			const bool bToPrimary = std::find( ref.vTo.begin(), ref.vTo.end(), m_Heif.nPrimary ) != ref.vTo.end();
			if ( !bToPrimary )
				continue;
			const HeifItem* pFrom = Find( ref.nFrom );
			const HeifProp* pSize = pFrom ? HeifItemProp( *pFrom, FCC('ispe') ) : nullptr;
			const std::string sSize = pSize ? ", " + Num( pSize->nWidth ) + "x" + Num( pSize->nHeight ) : std::string();
			const std::string sType = pFrom ? " " + FCCToString( pFrom->fccType ) : std::string();
			if ( ref.fcc == FCC('thmb') )
				Value( htiSum, 2, "Thumbnail", "item ID " + Num( ref.nFrom ) + sType + sSize );
			else if ( ref.fcc == FCC('auxl') ) {
				const HeifProp* pAux = pFrom ? HeifItemProp( *pFrom, FCC('auxC') ) : nullptr;
				Value( htiSum, 2, "AuxiliaryImage", "item ID " + Num( ref.nFrom ) + sType + sSize + (pAux ? ", " + std::string( AuxTypeName( pAux->sAuxType ) ) : std::string( ", no 'auxC'" )) );
			}
			else if ( ref.fcc == FCC('cdsc') )
				Value( htiSum, 2, "Metadata", "item ID " + Num( ref.nFrom ) + sType + (pFrom && pFrom->fccType == FCC('mime') ? " \"" + OneLine( Utf8( pFrom->sContentType ), 100 ) + "\"" : std::string()) );
		}
	}

	// item data: derived images and metadata
	int htiData = 0;
	DWORD nDecoded = 0;
	for ( const auto& e : m_Heif.mItems ) {
		const HeifItem& item = e.second;
		if ( item.fccType != FCC('grid') && item.fccType != FCC('iovl') && item.fccType != FCC('Exif') && item.fccType != FCC('mime') )
			continue;
		if ( !item.bLoc || nDecoded >= 32 )
			continue;
		if ( !htiData )
			htiData = OSNodeCreate( hti, "Item Data" );
		++nDecoded;
		std::vector<BYTE> v;
		if ( !HeifReadItem( item, MAX_ITEM_READ, v ) ) {
			OSNodeCreateAlert( htiData, MOV_WARNING, "Item ID " + Num( e.first ) + ": data not readable (external, constructed or beyond the data)!" );
			continue;
		}
		const QWORD nTotal = item.nLength;
		DecodeItemData( htiData, e.first, item.fccType, v.data(), static_cast<DWORD>( v.size() ), static_cast<DWORD>( std::min<QWORD>( nTotal ? nTotal : v.size(), 0xffffffffULL ) ) );
	}
	// remember the coding of the primary image for the file summary
	if ( pPrimary && m_fccPrimaryCodec == 0 ) {
		auto IsDerived = []( FOURCC fcc ) { return fcc == FCC('grid') || fcc == FCC('iovl') || fcc == FCC('iden'); };
		DWORD nID = m_Heif.nPrimary;
		FOURCC fcc = pPrimary->fccType;
		for ( int nDepth = 0; nDepth < 8 && IsDerived( fcc ); ++nDepth ) {
			m_bPrimaryGrid = m_bPrimaryGrid || fcc == FCC('grid');
			DWORD nNext = 0;
			FOURCC fccNext = 0;
			for ( const auto& ref : m_Heif.vRefs )
				if ( ref.fcc == FCC('dimg') && ref.nFrom == nID && !ref.vTo.empty() ) {
					nNext = ref.vTo[0];
					if ( const HeifItem* pTile = Find( nNext ) )
						fccNext = pTile->fccType;
					break;
				}
			nID = nNext;
			fcc = fccNext;
		}
		m_fccPrimaryCodec = IsDerived( fcc ) ? 0 : fcc;
	}
	HeifBegin(); // reset
}

// =========================================================================================================================
// further codec configurations

void CMOVParser::Box_vvcC( int hti, CBoxReader& r )
{
	BYTE v; DWORD f;
	DecodeFullBoxHeader( hti, r, v, f );
	StoreVideoConfig( std::span<const BYTE>( r.Data(), r.Remaining() ) );
	EmitCodecOutput( hti, DecodeH26xConfigRecord( r, 3 ) );
}

void CMOVParser::Box_evcC( int hti, CBoxReader& r ) 
{
	Value( hti, 3, "ConfigurationVersion", Num( r.U8() ) );
	const BYTE nProfile = r.U8(), nLevel = r.U8();
	static constexpr const char* sProfiles[] = { "Baseline", "Main", "Baseline Still", "Main Still" };
	Value( hti, 2, "Profile", Num( nProfile ) + " (" + (nProfile < 4 ? sProfiles[nProfile] : "?") + ")" );
	Value( hti, 2, "Level", Num( (DWORD)(nLevel / 30) ) + "." + Num( (DWORD)(nLevel % 30 / 3) ) + " (" + Num( nLevel ) + ")" );
	const DWORD nToolsH = r.U32(), nToolsL = r.U32();
	Value( hti, 3, "Toolset (high/low)", Hex( nToolsH, 8 ) + "/" + Hex( nToolsL, 8 ) );
	const BYTE b = r.U8();
	static constexpr const char* sChroma[] = { "4:0:0", "4:2:0", "4:2:2", "4:4:4" };
	Value( hti, 2, "ChromaFormat", sChroma[b >> 6] );
	Value( hti, 2, "BitDepth (luma/chroma)", Num( (DWORD)(b >> 3 & 7) + 8 ) + "/" + Num( (DWORD)(b & 7) + 8 ) );
	const WORD nWidth = r.U16(), nHeight = r.U16();
	Value( hti, 2, "PictureSize", Num( nWidth ) + "x" + Num( nHeight ) );
	Value( hti, 3, "NALUnitLengthSize", Num( (DWORD)(r.U8() & 3) + 1 ) );
	const BYTE nArrays = r.U8();
	for ( DWORD i = 0; i < nArrays && !r.Overrun(); ++i ) {
		const DWORD nType = (DWORD)(r.U8() & 0x3f);
		const WORD nNalus = r.U16();
		const char* sType = nType == 24 ? "SPS" : nType == 25 ? "PPS" : nType == 26 ? "APS" : nType == 28 ? "SEI" : "NAL";
		for ( DWORD j = 0; j < nNalus && !r.Overrun(); ++j )
			HexValue( hti, 3, std::string( sType ) + " (type " + Num( nType ) + ") #" + Num( j + 1 ), r, r.U16() );
	}
}

void CMOVParser::Box_ddts( int hti, CBoxReader& r )
{
	DecodeAudioBox( hti, r, codec::EAudio::Dts );
	if ( r.Remaining() )
		DecodeChildBoxes( hti, r ); // ReservedBoxPresent
}
void CMOVParser::Box_dmlp( int hti, CBoxReader& r )
{
	DecodeAudioBox( hti, r, codec::EAudio::TrueHd );
}
void CMOVParser::Box_mhaC( int hti, CBoxReader& r ) 
{
	Value( hti, 3, "ConfigurationVersion", Num( r.U8() ) );
	const BYTE nProfile = r.U8();
	const char* sProfile = (nProfile >= 0x0b && nProfile <= 0x0f) ? "Low Complexity" : (nProfile >= 0x10 && nProfile <= 0x14) ? "Baseline" : "?";
	Value( hti, 2, "ProfileLevelIndication", Hex( nProfile, 2 ) + " (" + sProfile + ")" );
	const BYTE nLayout = r.U8();
	Value( hti, 2, "ReferenceChannelLayout (CICP)", Num( nLayout ) + (nLayout == 1 ? " (mono)" : nLayout == 2 ? " (stereo)" : nLayout == 6 ? " (5.1)"
		: nLayout == 12 ? " (7.1)" : nLayout == 13 ? " (22.2)" : nLayout == 16 ? " (5.1+4)" : nLayout == 19 ? " (7.1+4)" : "") );
	const WORD nLen = r.U16();
	HexValue( hti, 3, "mpegh3daConfig", r, nLen );
}

void CMOVParser::Box_iacb( int hti, CBoxReader& r ) 
{
	Value( hti, 3, "ConfigurationVersion", Num( r.U8() ) );
	auto Leb128 = []( CBoxReader& x ) -> QWORD {
		QWORD n = 0;
		for ( int i = 0; i < 8; ++i ) {
			const BYTE b = x.U8();
			n |= (QWORD)(b & 0x7f) << (7 * i);
			if ( !(b & 0x80) )
				break;
		}
		return n;
	};
	const QWORD nSize = Leb128( r );
	Value( hti, 2, "ConfigOBUsSize", Num( nSize ) );
	if ( nSize > r.Remaining() ) {
		OSNodeCreateAlert( hti, MOV_ERROR, "ConfigOBUs size exceeds the box!" );
		HexValue( hti, 3, "Rest", r, r.Remaining() );
		return;
	}
	CBoxReader o = r.Sub( static_cast<DWORD>( nSize ) );
	static constexpr const char* sTypes[] = { "Codec Config", "Audio Element", "Mix Presentation", "Parameter Block", "Temporal Delimiter", "Audio Frame" };
	for ( DWORD i = 0; o.Remaining() > 0 && !o.Overrun() && i < 64; ++i ) {
		const BYTE h = o.U8();
		const DWORD nType = (DWORD)(h >> 3);
		if ( h & 1 ) { // obu_extension_flag: extension header follows the size
		}
		const QWORD nObuSize = Leb128( o );
		const std::string sType = nType < 6 ? std::string( sTypes[nType] ) : nType <= 23 ? "Audio Frame ID " + Num( nType - 6 ) : nType == 31 ? std::string( "IA Sequence Header" ) : std::string( "reserved" );
		Value( hti, i == 0 ? 2 : 3, "OBU #" + Num( i + 1 ), "type " + Num( nType ) + " (" + sType + "), " + Num( nObuSize ) + " bytes" );
		if ( nObuSize > o.Remaining() ) {
			OSNodeCreateAlert( hti, MOV_ERROR, "OBU size exceeds the ConfigOBUs!" );
			o.Skip( o.Remaining() );
			break;
		}
		o.Skip( static_cast<DWORD>( nObuSize ) );
	}
}

static const char* ComponentTypeName( WORD n )
{
	static constexpr const char* s[] = { "monochrome", "Y (luma)", "Cb", "Cr", "red", "green", "blue", "alpha", "depth", "disparity",
		"palette", "filter array", "padded", "cyan", "magenta", "yellow", "key (black)" };
	if ( n < sizeof( s ) / sizeof( s[0] ) )
		return s[n];
	return n >= 0x8000 ? "user defined (URI)" : "reserved";
}

void CMOVParser::Box_uncC( int hti, CBoxReader& r ) 
{
	BYTE v; DWORD f;
	DecodeFullBoxHeader( hti, r, v, f );
	const FOURCC fccProfile = r.Fcc();
	Value( hti, 2, "Profile", fccProfile ? FCCToString( fccProfile ) : std::string( "none" ) );
	if ( v != 0 )
		return;
	const DWORD nCount = r.U32();
	Value( hti, 2, "ComponentCount", Num( nCount ) );
	static constexpr const char* sFormats[] = { "unsigned", "float", "complex", "signed" };
	for ( DWORD i = 0; i < nCount && !r.Overrun(); ++i ) {
		const WORD nIndex = r.U16();
		const BYTE nBits = r.U8(), nFormat = r.U8(), nAlign = r.U8();
		if ( r.Overrun() )
			break;
		if ( ShowEntry( i ) || i < 4 )
			OSNodeCreateValue( hti, 2, "Component #" + Num( i + 1 ) + ": index " + Num( nIndex ) + ", " + Num( (DWORD)nBits + 1 ) + " bits, "
				+ (nFormat < 4 ? sFormats[nFormat] : "?") + (nAlign ? ", align " + Num( nAlign ) + " bytes" : std::string()) );
	}
	static constexpr const char* sSampling[] = { "no subsampling", "4:2:2", "4:2:0", "4:1:1" };
	static constexpr const char* sInterleave[] = { "component", "pixel", "mixed", "row", "tile-component", "multi-Y" };
	const BYTE nSampling = r.U8(), nInterleave = r.U8(), nBlock = r.U8(), nFlags = r.U8();
	Value( hti, 2, "SamplingType", Num( nSampling ) + " (" + (nSampling < 4 ? sSampling[nSampling] : "?") + ")" );
	Value( hti, 2, "InterleaveType", Num( nInterleave ) + " (" + (nInterleave < 6 ? sInterleave[nInterleave] : "?") + ")" );
	Value( hti, 3, "BlockSize", Num( nBlock ) );
	std::string s = Hex( nFlags, 2 );
	if ( nFlags & 0x80 ) s += " components_little_endian";
	if ( nFlags & 0x40 ) s += " block_pad_lsb";
	if ( nFlags & 0x20 ) s += " block_little_endian";
	if ( nFlags & 0x10 ) s += " block_reversed";
	if ( nFlags & 0x08 ) s += " pad_unknown";
	Value( hti, 3, "Flags", s );
	Value( hti, 3, "PixelSize", Num( r.U32() ) );
	Value( hti, 3, "RowAlignSize", Num( r.U32() ) );
	Value( hti, 3, "TileAlignSize", Num( r.U32() ) );
	const DWORD nCols = r.U32(), nRows = r.U32();
	Value( hti, 2, "Tiles (columns x rows)", Num( (QWORD)nCols + 1 ) + "x" + Num( (QWORD)nRows + 1 ) );
}

void CMOVParser::Box_cmpd( int hti, CBoxReader& r ) 
{
	const DWORD nCount = r.U32();
	Value( hti, 2, "ComponentCount", Num( nCount ) );
	for ( DWORD i = 0; i < nCount && !r.Overrun(); ++i ) {
		const WORD nType = r.U16();
		std::string s = "Component #" + Num( i ) + ": " + Num( nType ) + " (" + ComponentTypeName( nType ) + ")";
		if ( nType >= 0x8000 )
			s += " \"" + OneLine( Utf8( r.CString() ), 256 ) + "\"";
		if ( r.Overrun() )
			break;
		if ( ShowEntry( i ) || i < 8 )
			OSNodeCreateValue( hti, 2, s );
	}
}

// =========================================================================================================================
// loudness (ISO/IEC 14496-12 12.2.7, values per ISO/IEC 23003-4)

static const char* LoudnessMethodName( BYTE n )
{
	static constexpr const char* s[] = { "unknown/other", "program loudness", "anchor loudness", "maximum of the loudness range",
		"maximum momentary loudness", "maximum short-term loudness", "loudness range", "mixing level", "room type", "short-term loudness" };
	return n < sizeof( s ) / sizeof( s[0] ) ? s[n] : "reserved";
}

static std::string LoudnessMethodValue( BYTE nMethod, BYTE v )
{
	switch ( nMethod ) {
	case 1: case 2: case 3: case 4: case 5:
		return Fixed( -57.75 + v * 0.25, 2 ) + " LKFS";
	case 6: {
		const double f = v <= 128 ? v * 0.25 : v <= 204 ? 0.5 * v - 32.0 : (double)v - 134.0;
		return Fixed( f, 2 ) + " LU"; }
	case 7:
		return Num( 80 + (v & 31) ) + " dB SPL";
	case 8:
		return v == 0 ? "not indicated" : v == 1 ? "large room" : v == 2 ? "small room" : "reserved";
	case 9:
		return Fixed( -116.0 + v * 0.5, 1 ) + " LKFS";
	default:
		return Num( v );
	}
}

static const char* MeasurementSystemName( DWORD n )
{
	static constexpr const char* s[] = { "unknown/other", "EBU R 128", "ITU-R BS.1770-4", "ITU-R BS.1770-4 with pre-processing", "user",
		"expert/panel", "ITU-R BS.1771-1", "reserved A", "reserved B", "reserved C", "reserved D", "reserved E" };
	return n < sizeof( s ) / sizeof( s[0] ) ? s[n] : "reserved";
}

static const char* ReliabilityName( DWORD n )
{
	static constexpr const char* s[] = { "reliability unknown", "unverified", "ceiling (upper bound)", "accurate" };
	return n < 4 ? s[n] : "reserved";
}

void CMOVParser::Box_loudness( int hti, CBoxReader& r ) 
{
	BYTE v; DWORD f;
	DecodeFullBoxHeader( hti, r, v, f );
	DWORD nBases = 1;
	if ( v >= 1 ) {
		nBases = (DWORD)(r.U8() & 0x3f);
		Value( hti, 3, "LoudnessBaseCount", Num( nBases ) );
	}
	for ( DWORD n = 0; n < nBases && !r.Overrun(); ++n ) {
		const int h = nBases > 1 ? OSNodeCreateValue( hti, "Loudness Base #" + Num( n + 1 ) ) : hti;
		if ( v >= 1 )
			Value( h, 2, "EQSetID", Num( (DWORD)(r.U8() & 0x3f) ) );
		const WORD a = r.U16(); // reserved(3) downmix_ID(7) DRC_set_ID(6)
		Value( h, 2, "DownmixID", Num( (DWORD)(a >> 6 & 0x7f) ) );
		Value( h, 2, "DRCSetID", Num( (DWORD)(a & 0x3f) ) );
		const DWORD b = r.U24(); // bsSamplePeakLevel(12) bsTruePeakLevel(12)
		const DWORD nSample = b >> 12, nTrue = b & 0xfff;
		Value( h, 2, "SamplePeakLevel", nSample == 0 ? std::string( "not present" ) : Fixed( 20.0 - (double)nSample / 32.0, 2 ) + " dBFS (" + Num( nSample ) + ")" );
		Value( h, 2, "TruePeakLevel", nTrue == 0 ? std::string( "not present" ) : Fixed( 20.0 - (double)nTrue / 32.0, 2 ) + " dBTP (" + Num( nTrue ) + ")" );
		const BYTE c = r.U8();
		Value( h, 3, "TruePeak MeasurementSystem/Reliability", std::string( MeasurementSystemName( (DWORD)(c >> 4) ) ) + " / " + ReliabilityName( (DWORD)(c & 15) ) );
		const BYTE nCount = r.U8();
		Value( h, 3, "MeasurementCount", Num( nCount ) );
		for ( DWORD i = 0; i < nCount && !r.Overrun(); ++i ) {
			const BYTE nMethod = r.U8(), nValue = r.U8(), d = r.U8();
			if ( r.Overrun() )
				break;
			OSNodeCreateValue( h, 2, "Measurement #" + Num( i + 1 ) + ": " + LoudnessMethodName( nMethod ) + " = " + LoudnessMethodValue( nMethod, nValue )
				+ " (" + MeasurementSystemName( (DWORD)(d >> 4) ) + ", " + ReliabilityName( (DWORD)(d & 15) ) + ")" );
		}
	}
}

// =========================================================================================================================
// chapters, track references, location and other user data

// Nero chapters: version 1 has 4 reserved bytes (ffmpeg), the count is a BYTE (some writers: DWORD), 64-bit start in 100 ns, Pascal title
static bool ChplFits( CBoxReader r, DWORD nSkip, DWORD nCountSize, DWORD& nCount )
{
	r.Skip( nSkip );
	nCount = static_cast<DWORD>( r.UN( nCountSize ) );
	for ( DWORD i = 0; i < nCount && !r.Overrun(); ++i ) {
		r.Skip( 8 );
		r.Skip( r.U8() );
	}
	return !r.Overrun() && r.Remaining() == 0;
}

void CMOVParser::Box_chpl( int hti, CBoxReader& r ) 
{
	BYTE v; DWORD f;
	DecodeFullBoxHeader( hti, r, v, f );
	const DWORD nReserved = v == 1 ? 4u : 0u;
	static const DWORD nCountSizes[] = { 1, 4 };
	DWORD nSkip = nReserved, nCountSize = 1, nCount = 0;
	bool bFits = false;
	for ( DWORD k = 0; k < 4 && !bFits; ++k ) {
		const DWORD s = (k < 2) ? nReserved : 4u - nReserved;
		if ( ChplFits( r, s, nCountSizes[k & 1], nCount ) ) {
			bFits = true;
			nSkip = s;
			nCountSize = nCountSizes[k & 1];
		}
	}
	if ( !bFits )
		OSNodeCreateAlert( hti, MOV_ERROR, "Chapter count does not match the box size!" );
	if ( nSkip )
		HexValue( hti, 3, "Reserved", r, nSkip );
	nCount = static_cast<DWORD>( r.UN( nCountSize ) );
	Value( hti, 2, "ChapterCount", Num( nCount ) + (nCountSize == 4 ? " (32-bit count)" : "") );
	const DWORD nShow = std::max<DWORD>( 50, Settings.nTraceIdx1Entries );
	DWORD i = 0;
	for ( ; i < nCount && !r.Overrun(); ++i ) {
		const QWORD nStart = r.U64();
		const BYTE nLen = r.U8();
		const std::string s = r.String( std::min<DWORD>( nLen, r.Remaining() ) );
		if ( r.Overrun() )
			break;
		if ( i < nShow )
			OSNodeCreateValue( hti, 2, "Chapter #" + Num( i + 1 ) + ": " + TimeHMS( (double)nStart / 1e7 ) + " \"" + OneLine( Utf8( s ), 256 ) + "\"" );
	}
	if ( i > nShow )
		OSNodeCreateValue( hti, 2, "... " + Num( i - nShow ) + " more chapters" );
	if ( r.Overrun() || i < nCount )
		OSNodeCreateAlert( hti, MOV_ERROR, "Only " + Num( i ) + " of " + Num( nCount ) + " chapters in the box!" );
}

static const char* TrefName( FOURCC fcc )
{
	switch ( fcc ) {
	case FCC('chap'): return "Chapters";
	case FCC('tmcd'): return "Timecode";
	case FCC('hint'): return "Hint";
	case FCC('cdsc'): return "Content Describes";
	case FCC('cdep'): return "Content Depends (Apple)";
	case FCC('font'): return "Font";
	case FCC('hind'): return "Hint Dependency";
	case FCC('vdep'): return "Auxiliary Depth Video";
	case FCC('vplx'): return "Auxiliary Parallax Video";
	case FCC('subt'): return "Subtitles";
	case FCC('forc'): return "Forced Subtitles";
	case FCC('folw'): return "Follows (forced subtitles)";
	case FCC('sync'): return "Synchronization";
	case FCC('scpt'): return "Transcript";
	case FCC('ssrc'): return "Non-primary Source";
	case FCC('mpod'): return "MPEG-4 Object Descriptor";
	case FCC('dpnd'): return "Dependency";
	case FCC('ipir'): return "IPI Declarations";
	case FCC('sbas'): return "Scalable Base";
	case FCC('scal'): return "Scalable Extractor";
	case FCC('auxl'): return "Auxiliary";
	case FCC('fall'): return "Fallback";
	case FCC('adda'): return "Additional Audio";
	default: return "?";
	}
}

void CMOVParser::Box_tref( int hti, CBoxReader& r )
{
	while ( r.Remaining() >= 8 ) {
		const QWORD nPos = r.FilePos();
		const DWORD nSize = r.U32();
		const FOURCC fcc = r.Fcc();
		if ( nSize < 8 || nSize - 8 > r.Remaining() ) {
			OSNodeCreateAlert( hti, MOV_ERROR, "Invalid Box Size " + Num( nSize ) + " for " + FccText( fcc ) + "!" );
			HexValue( hti, 3, "Rest", r, r.Remaining() );
			return;
		}
		CBoxReader e = r.Sub( nSize - 8 );
		const int h = OSNodeCreate( hti, nPos, "Track Reference Type: " + std::string( TrefName( fcc ) ), FccText( fcc ), nSize );
		std::string s;
		DWORD n = 0;
		MOVTrack* t = CurTrack();
		while ( e.Remaining() >= 4 ) {
			const DWORD nID = e.U32();
			if ( n < 32 )
				s += (n ? ", " : "") + Num( nID );
			++n;
			if ( fcc == FCC('chap') && t && t->vChapterRefs.size() < 16 )
				t->vChapterRefs.push_back( nID );
		}
		Value( h, 2, "TrackIDs", s + (n > 32 ? ", ..." : "") );
		if ( e.Remaining() ) {
			OSNodeCreateAlert( h, MOV_WARNING, "Additional Data " + Num( e.Remaining() ) );
			HexValue( h, 3, "Additional Data", e, e.Remaining() );
		}
	}
	if ( r.Remaining() ) {
		OSNodeCreateAlert( hti, MOV_WARNING, "Additional Data " + Num( r.Remaining() ) );
		HexValue( hti, 3, "Additional Data", r, r.Remaining() );
	}
}

void CMOVParser::Box_loci( int hti, CBoxReader& r ) 
{
	BYTE v; DWORD f;
	DecodeFullBoxHeader( hti, r, v, f );
	Value( hti, 3, "Language", LangCode( r.U16() ) );
	Value( hti, 2, "Name", "\"" + OneLine( String3gpp( r ), 256 ) + "\"" );
	const BYTE nRole = r.U8();
	Value( hti, 2, "Role", Num( nRole ) + (nRole == 0 ? " (shooting location)" : nRole == 1 ? " (real location)" : nRole == 2 ? " (fictional location)" : " (reserved)") );
	const long nLon = r.S32(), nLat = r.S32(), nAlt = r.S32();
	Value( hti, 2, "Longitude", Fixed( nLon / 65536.0, 6 ) + " degrees" );
	Value( hti, 2, "Latitude", Fixed( nLat / 65536.0, 6 ) + " degrees" );
	Value( hti, 2, "Altitude", Fixed( nAlt / 65536.0, 2 ) + " m" );
	Value( hti, 2, "AstronomicalBody", "\"" + OneLine( String3gpp( r ), 256 ) + "\"" );
	Value( hti, 2, "AdditionalNotes", "\"" + OneLine( String3gpp( r ), 256 ) + "\"" );
}

void CMOVParser::Box_xyz( int hti, CBoxReader& r ) 
{
	// QuickTime international text: 16-bit length, 16-bit language, text
	while ( r.Remaining() >= 4 ) {
		const WORD nLen = r.U16(), nLang = r.U16();
		if ( nLen > r.Remaining() )
			OSNodeCreateAlert( hti, MOV_ERROR, "Text length " + Num( nLen ) + " exceeds the atom!" );
		const std::string s = r.String( std::min<DWORD>( nLen, r.Remaining() ) );
		Value( hti, 2, "Text", "\"" + OneLine( Utf8( s ), 256 ) + "\"" );
		Value( hti, 3, "Language", Num( nLang ) );
		const std::string sLoc = LocationText( s );
		if ( sLoc.empty() )
			OSNodeCreateAlert( hti, MOV_WARNING, "Not a valid ISO 6709 location!" );
		else
			Value( hti, 2, "Location", sLoc );
	}
}

void CMOVParser::Box_yrrc( int hti, CBoxReader& r ) 
{
	BYTE v; DWORD f;
	DecodeFullBoxHeader( hti, r, v, f );
	Value( hti, 2, "RecordingYear", Num( r.U16() ) );
}

void CMOVParser::Box_albm( int hti, CBoxReader& r ) 
{
	BYTE v; DWORD f;
	DecodeFullBoxHeader( hti, r, v, f );
	Value( hti, 3, "Language", LangCode( r.U16() ) );
	Value( hti, 2, "AlbumTitle", "\"" + OneLine( String3gpp( r ), 256 ) + "\"" );
	if ( r.Remaining() >= 1 )
		Value( hti, 2, "TrackNumber", Num( r.U8() ) );
}

void CMOVParser::Box_kind( int hti, CBoxReader& r ) 
{
	BYTE v; DWORD f;
	DecodeFullBoxHeader( hti, r, v, f );
	Value( hti, 2, "SchemeURI", "\"" + OneLine( Utf8( r.CString() ), 256 ) + "\"" );
	Value( hti, 2, "Value", "\"" + OneLine( Utf8( r.CString() ), 256 ) + "\"" );
}

void CMOVParser::Box_fullbox( int hti, CBoxReader& r ) 
{
	BYTE v; DWORD f;
	DecodeFullBoxHeader( hti, r, v, f );
}

void CMOVParser::Box_xmp( int hti, CBoxReader& r ) 
{
	const DWORD n = r.Remaining();
	XmlText( hti, "XMP", r.Bytes( n ), n );
}

void CMOVParser::Box_pdin( int hti, CBoxReader& r ) 
{
	BYTE v; DWORD f;
	DecodeFullBoxHeader( hti, r, v, f );
	for ( DWORD i = 0; r.Remaining() >= 8; ++i ) {
		const DWORD nRate = r.U32(), nDelay = r.U32();
		if ( ShowEntry( i ) || i < 8 )
			OSNodeCreateValue( hti, 2, "Rate " + Num( nRate ) + " bytes/s: initial delay " + Num( nDelay ) + " ms" );
	}
}

// =========================================================================================================================
// timed metadata: GoPro GPMF ('gpmd') and Camera Motion Metadata ('camm')

static DWORD GpmfTypeSize( BYTE t )
{
	switch ( t ) {
	case 'b': case 'B': case 'c': return 1;
	case 's': case 'S': return 2;
	case 'l': case 'L': case 'f': case 'F': case 'q': return 4;
	case 'd': case 'j': case 'J': case 'Q': return 8;
	case 'G': case 'U': return 16;
	default: return 0;
	}
}

static double GpmfValue( CBoxReader& r, BYTE t )
{
	switch ( t ) {
	case 'b': return (double)static_cast<signed char>( r.U8() );
	case 'B': return (double)r.U8();
	case 's': return (double)r.S16();
	case 'S': return (double)r.U16();
	case 'l': return (double)r.S32();
	case 'L': return (double)r.U32();
	case 'f': { const DWORD v = r.U32(); float x; memcpy( &x, &v, sizeof( x ) ); return (double)x; }
	case 'd': { const QWORD v = r.U64(); double x; memcpy( &x, &v, sizeof( x ) ); return x; }
	case 'j': return (double)r.S64();
	case 'J': return (double)r.U64();
	case 'q': return (double)r.S32() / 65536.0;
	case 'Q': return (double)r.S64() / 4294967296.0;
	default: r.Skip( GpmfTypeSize( t ) ); return 0.0;
	}
}

static const char* GpmfKeyName( FOURCC fcc )
{
	static const struct { FOURCC fcc; const char* s; } keys[] = {
		{ FCC('DEVC'), "Device" }, { FCC('DVID'), "Device ID" }, { FCC('DVNM'), "Device Name" }, { FCC('STRM'), "Stream" },
		{ FCC('STNM'), "Stream Name" }, { FCC('SIUN'), "SI Units" }, { FCC('UNIT'), "Units" }, { FCC('SCAL'), "Scale" },
		{ FCC('TSMP'), "Total Samples" }, { FCC('STMP'), "Timestamp (us)" }, { FCC('TYPE'), "Structure Type" }, { FCC('EMPT'), "Empty Payloads" },
		{ FCC('GPS5'), "GPS (lat, lon, alt, 2D speed, 3D speed)" }, { FCC('GPS9'), "GPS9" }, { FCC('GPSU'), "GPS UTC Time" }, { FCC('GPSF'), "GPS Fix" },
		{ FCC('GPSP'), "GPS Precision (DOP x 100)" }, { FCC('ACCL'), "Accelerometer" }, { FCC('GYRO'), "Gyroscope" }, { FCC('MAGN'), "Magnetometer" },
		{ FCC('TMPC'), "Temperature" }, { FCC('CORI'), "Camera Orientation" }, { FCC('IORI'), "Image Orientation" }, { FCC('GRAV'), "Gravity Vector" },
		{ FCC('ORIN'), "Orientation (axes)" }, { FCC('TICK'), "Tick" }, { FCC('TOCK'), "Tock" }, { FCC('SHUT'), "Exposure Time" },
		{ FCC('ISOE'), "Sensor ISO" }, { FCC('WBAL'), "White Balance" }, { FCC('FACE'), "Face Detection" },
	};
	for ( const auto& k : keys )
		if ( k.fcc == fcc )
			return k.s;
	return nullptr;
}

void CMOVParser::DecodeGpmf( int hti, CBoxReader& r, int nDepth, DWORD& nNodes ) const
{
	std::vector<double> vScale;
	while ( r.Remaining() >= 8 ) {
		if ( ++nNodes > MAX_GPMF_NODES ) {
			OSNodeCreateAlert( hti, MOV_WARNING, "Too many GPMF entries, rest not decoded." );
			r.Skip( r.Remaining() );
			return;
		}
		const FOURCC fccKey = r.Fcc();
		const BYTE nType = r.U8(), nSize = r.U8();
		const WORD nRepeat = r.U16();
		if ( fccKey == 0 ) { // padding
			r.Skip( r.Remaining() );
			return;
		}
		const DWORD nData = (DWORD)nSize * nRepeat;
		const char* sName = GpmfKeyName( fccKey );
		const std::string sKey = FccText( fccKey ) + (sName ? " " + std::string( sName ) : std::string());
		if ( nData > r.Remaining() ) {
			OSNodeCreateAlert( hti, MOV_ERROR, sKey + ": data size " + Num( nData ) + " (" + Num( nSize ) + " x " + Num( nRepeat ) + ") exceeds the remaining " + Num( r.Remaining() ) + " bytes!" );
			r.Skip( r.Remaining() );
			return;
		}
		CBoxReader d = r.Sub( nData );
		r.Skip( std::min<DWORD>( (4 - nData % 4) % 4, r.Remaining() ) );
		if ( nType == 0 ) { // nested
			const int h = OSNodeCreateValue( hti, 2, sKey + " (" + Num( nData ) + " bytes)" );
			if ( nDepth + 1 >= MAX_GPMF_DEPTH ) {
				OSNodeCreateAlert( h, MOV_WARNING, "Nested too deeply, not decoded!" );
				continue;
			}
			DecodeGpmf( h, d, nDepth + 1, nNodes );
			continue;
		}
		if ( nType == 'c' || nType == 'U' ) { // strings
			std::string s( reinterpret_cast<const char*>( d.Data() ), nData );
			for ( auto& c : s )
				if ( c == 0 )
					c = ' ';
			while ( !s.empty() && s.back() == ' ' )
				s.pop_back();
			Value( hti, 2, sKey, "\"" + OneLine( Utf8( s ), 200 ) + "\"" );
			continue;
		}
		const DWORD nElemSize = GpmfTypeSize( nType );
		if ( nType == 'F' && nElemSize <= nSize ) { // FourCCs
			std::string s;
			for ( DWORD i = 0; i < nData / 4 && i < 16; ++i )
				s += (i ? " " : "") + FccText( d.Fcc() );
			Value( hti, 2, sKey, s );
			continue;
		}
		if ( nElemSize == 0 || nSize % nElemSize != 0 ) { // complex structures ('?' with TYPE) not decoded
			std::string s = "type " + Hex( nType, 2 ) + ", " + Num( nSize ) + " bytes x " + Num( nRepeat ) + ": ";
			s += HexBytes( d.Data(), std::min<DWORD>( nData, 16 ) ) + (nData > 16 ? "..." : "");
			Value( hti, 3, sKey, s );
			continue;
		}
		const DWORD nElems = nSize / nElemSize;
		if ( fccKey == FCC('SCAL') ) {
			vScale.clear();
			std::string s;
			for ( DWORD i = 0; i < (DWORD)nRepeat * nElems && i < 64; ++i ) {
				vScale.push_back( GpmfValue( d, nType ) );
				s += (i ? ", " : "") + Double( vScale.back() );
			}
			Value( hti, 2, sKey, s );
			continue;
		}
		const bool bScaled = !vScale.empty() && fccKey != FCC('TSMP') && fccKey != FCC('STMP') && fccKey != FCC('EMPT') && fccKey != FCC('TICK') && fccKey != FCC('TOCK');
		const DWORD nShow = std::min<DWORD>( nRepeat, Settings.nVerbosity >= 3 ? 3u : 1u );
		std::string s;
		for ( DWORD i = 0; i < nShow; ++i ) {
			s += i ? "; " : "";
			for ( DWORD j = 0; j < nElems && j < 16; ++j ) {
				double x = GpmfValue( d, nType );
				if ( bScaled ) {
					const double fScale = vScale.size() == 1 ? vScale[0] : j < vScale.size() ? vScale[j] : 1.0;
					if ( fScale != 0.0 )
						x /= fScale;
				}
				s += (j ? ", " : "") + Double( x );
			}
			if ( nElems > 16 )
				d.Skip( (nElems - 16) * nElemSize );
		}
		if ( nRepeat > nShow )
			s += "; ... (" + Num( nRepeat ) + " samples)";
		Value( hti, 2, sKey, s );
	}
	if ( r.Remaining() > 0 )
		r.Skip( r.Remaining() );
}

void CMOVParser::DecodeCamm( int hti, const BYTE* p, DWORD n ) const
{
	if ( n < 4 ) {
		OSNodeCreateAlert( hti, MOV_ERROR, "Sample too short!" );
		return;
	}
	const WORD nType = MovLE16( p + 2 ); // little endian
	static const struct { const char* sName; DWORD nSize; } types[] = {
		{ "angle axis (rad)", 12 }, { "exposure time / rolling shutter skew (ns)", 8 }, { "gyroscope (rad/s)", 12 }, { "acceleration (m/s2)", 12 },
		{ "position (m)", 12 }, { "GPS (latitude, longitude, altitude)", 24 },
		{ "GPS (time, fix, latitude, longitude, altitude, h/v accuracy, velocity east/north/up, speed accuracy)", 56 }, { "magnetic field (uT)", 12 } };
	if ( nType >= sizeof( types ) / sizeof( types[0] ) ) {
		Value( hti, 2, "Type", Num( nType ) + " (unknown)" );
		return;
	}
	Value( hti, 2, "Type", Num( nType ) + " (" + types[nType].sName + ")" );
	if ( n < 4 + types[nType].nSize ) {
		OSNodeCreateAlert( hti, MOV_ERROR, "Sample too short for the type!" );
		return;
	}
	const BYTE* d = p + 4;
	auto F = [d]( DWORD o ) { const DWORD v = MovLE32( d + o ); float x; memcpy( &x, &v, sizeof( x ) ); return Double( (double)x ); };
	auto D = [d]( DWORD o ) { const QWORD v = (QWORD)MovLE32( d + o + 4 ) << 32 | MovLE32( d + o ); double x; memcpy( &x, &v, sizeof( x ) ); return Double( x ); };
	auto I = [d]( DWORD o ) { return Num( static_cast<long>( MovLE32( d + o ) ) ); };
	std::string s;
	switch ( nType ) {
	case 1: s = I( 0 ) + ", " + I( 4 ); break;
	case 5: s = D( 0 ) + ", " + D( 8 ) + ", " + D( 16 ); break;
	case 6: s = D( 0 ) + ", fix " + I( 8 ) + ", " + D( 12 ) + ", " + D( 20 ) + ", " + F( 28 ) + ", " + F( 32 ) + "/" + F( 36 ) + ", "
		+ F( 40 ) + "/" + F( 44 ) + "/" + F( 48 ) + ", " + F( 52 ); break;
	default: s = F( 0 ) + ", " + F( 4 ) + ", " + F( 8 ); break;
	}
	Value( hti, 2, "Values", s );
}

// =========================================================================================================================
// state collected while parsing, evaluated at the end of the file

/*static*/ bool CMOVParser::IsUdtaIsoBox( FOURCC fcc )
{
	return fcc == FCC('chpl') || fcc == FCC('loci') || fcc == FCC_XYZ || fcc == FCC('yrrc') || fcc == FCC('albm') || fcc == FCC('kind')
		|| fcc == FCC('XMP_') || fcc == FCC('ludt') || fcc == FCC('uuid') || fcc == FCC('ptv ');
}

void CMOVParser::BeginTrack()
{
	m_nCurTrack = (size_t)-1;
	if ( m_vTracks.size() < MAX_TRACKS ) {
		m_vTracks.emplace_back();
		m_nCurTrack = m_vTracks.size() - 1;
	}
}

void CMOVParser::RecordTopBox( QWORD nPos, DWORD nHeaderSize, QWORD nSize, FOURCC fcc )
{
	if ( nPos > GetReadFileSize() || nSize > GetReadFileSize() - nPos )
		m_bTruncated = true;
	if ( m_vTopBoxes.size() < MAX_RECORDS )
		m_vTopBoxes.push_back( { nPos, nSize, fcc } );
	if ( fcc == FCC('mdat') && nSize >= nHeaderSize && m_vMdat.size() < MAX_RECORDS )
		m_vMdat.push_back( { nPos + nHeaderSize, nSize - nHeaderSize, fcc } );
}

bool CMOVParser::PeekFile( QWORD nPos, BYTE* p, DWORD n ) const
{
	const QWORD nFileSize = GetReadFileSize();
	if ( nPos > nFileSize || n > nFileSize - nPos )
		return false;
	if ( n == 0 )
		return true;
	const QWORD nSave = GetReadPos();
	const bool b = SetReadPos( nPos ) && ReadBytes( p, n, 0, false );
	SetReadPos( nSave );
	return b;
}

void CMOVParser::PeekAtom( FOURCC fcc, DWORD nSize )
{
	const QWORD nPos = GetReadPos(), nFileSize = GetReadFileSize();
	if ( nPos >= nFileSize || nSize == 0 )
		return;
	DWORD n = std::min<DWORD>( nSize, fcc == FCC('edts') ? 1024u * 1024u : 64u );
	if ( n > nFileSize - nPos )
		n = static_cast<DWORD>( nFileSize - nPos );
	std::vector<BYTE> buffer( n );
	const bool bRead = ReadBytes( buffer.data(), n, 0, false );
	SetReadPos( nPos );
	if ( !bRead )
		return;
	CBoxReader r( buffer.data(), n, nPos );
	MOVTrack* t = CurTrack();
	switch ( fcc ) {
	case FCC('mvhd'): {
		const BYTE v = r.U8();
		r.Skip( v == 1 ? 19u : 11u );
		const DWORD nTimescale = r.U32();
		if ( !r.Overrun() )
			m_nMovieTimescale = nTimescale;
		break; }
	case FCC('tkhd'):
		if ( t ) {
			const BYTE v = r.U8();
			r.Skip( v == 1 ? 19u : 11u );
			const DWORD nID = r.U32();
			r.Skip( 4 );
			const QWORD nDuration = v == 1 ? r.U64() : (QWORD)r.U32();
			if ( !r.Overrun() ) {
				t->nTrackID = nID;
				t->bTkhd = true;
				t->nTkhdDuration = (v != 1 && nDuration == 0xffffffff) ? ~0ULL : nDuration;
			}
		}
		break;
	case FCC('mdhd'):
		if ( t ) {
			const BYTE v = r.U8();
			r.Skip( v == 1 ? 19u : 11u );
			const DWORD nTimescale = r.U32();
			const QWORD nDuration = v == 1 ? r.U64() : (QWORD)r.U32();
			if ( !r.Overrun() ) {
				t->bMdhd = true;
				t->nTimescale = nTimescale;
				t->nMdhdDuration = (v != 1 && nDuration == 0xffffffff) ? ~0ULL : nDuration;
			}
		}
		break;
	case FCC('hdlr'):
		if ( t ) {
			r.Skip( 4 );
			const FOURCC fccType = r.Fcc(), fccSubtype = r.Fcc();
			if ( !r.Overrun() && fccType != FCC('dhlr') && t->fccHandler == 0 ) // the media handler, not the data handler in 'minf'
				t->fccHandler = fccSubtype;
		}
		break;
	case FCC('edts'):
		while ( t && r.Remaining() >= 8 ) {
			const DWORD nBoxSize = r.U32();
			const FOURCC fccBox = r.Fcc();
			if ( nBoxSize < 8 || nBoxSize - 8 > r.Remaining() )
				break;
			CBoxReader e = r.Sub( nBoxSize - 8 );
			if ( fccBox != FCC('elst') )
				continue;
			const BYTE v = e.U8();
			DWORD nFlags = e.U8();
			nFlags = (nFlags << 16) | e.U16();
			const DWORD nCount = e.U32();
			t->bElst = true;
			t->nElstFlags = nFlags;
			t->nElstDuration = 0;
			t->vElstMediaTime.clear();
			for ( DWORD i = 0; i < nCount && !e.Overrun(); ++i ) {
				const QWORD nDuration = v == 1 ? e.U64() : (QWORD)e.U32();
				const long long nMediaTime = v == 1 ? e.S64() : (long long)e.S32();
				e.Skip( 4 ); // rate
				if ( e.Overrun() )
					break;
				t->nElstDuration += nDuration;
				if ( t->vElstMediaTime.size() < 1024 )
					t->vElstMediaTime.push_back( nMediaTime );
			}
		}
		break;
	case FCC('dinf'): // first data reference: self contained?
		if ( t && n >= 28 ) {
			r.Skip( 4 );
			if ( r.Fcc() != FCC('dref') )
				break;
			r.Skip( 4 );
			const DWORD nCount = r.U32();
			r.Skip( 8 );
			const DWORD nFlags = r.U32() & 0xffffff;
			if ( nCount >= 1 && !r.Overrun() )
				t->bSelfContained = (nFlags & 1) != 0;
		}
		break;
	default:
		break;
	}
}

const CMOVParser::MOVTrack* CMOVParser::FindTrack( DWORD nTrackID ) const
{
	for ( const MOVTrack& t : m_vTracks )
		if ( t.nTrackID == nTrackID )
			return &t;
	return nullptr;
}

// derived sample count of stsc and the chunk offsets, false if 'stsc' is not ascending
/*static*/ bool CMOVParser::StscSampleCount( const MOVTrack& t, QWORD& nSamples )
{
	nSamples = 0;
	const QWORD nChunks = t.nChunkCount;
	for ( size_t i = 0; i < t.vStsc.size(); ++i ) {
		const QWORD nFirst = t.vStsc[i].nFirstChunk;
		if ( nFirst == 0 || (i > 0 && nFirst <= t.vStsc[i - 1].nFirstChunk) )
			return false;
		QWORD nLast = i + 1 < t.vStsc.size() ? (QWORD)t.vStsc[i + 1].nFirstChunk - 1 : nChunks;
		if ( nLast > nChunks )
			nLast = nChunks;
		if ( nLast >= nFirst )
			nSamples += (nLast - nFirst + 1) * t.vStsc[i].nSamplesPerChunk;
	}
	return true;
}

// first nMax samples of a track (offset, size)
bool CMOVParser::ResolveSamples( const MOVTrack& t, DWORD nMax, std::vector<SampleLoc>& v )
{
	v.clear();
	if ( !t.bStsc || !t.bStco || !t.bStsz )
		return false;
	const size_t nChunks = t.vChunks.size();
	const DWORD nSamples = t.nStszCount;
	DWORD nSample = 0;
	for ( size_t i = 0; i < t.vStsc.size() && nSample < nSamples && v.size() < nMax; ++i ) {
		const QWORD nFirst = t.vStsc[i].nFirstChunk;
		if ( nFirst == 0 || (i > 0 && nFirst <= t.vStsc[i - 1].nFirstChunk) )
			return false; // not ascending
		const QWORD nLast = i + 1 < t.vStsc.size() ? (QWORD)t.vStsc[i + 1].nFirstChunk - 1 : nChunks;
		for ( QWORD c = nFirst; c <= nLast && c <= nChunks && nSample < nSamples && v.size() < nMax; ++c ) {
			QWORD nOffset = t.vChunks[static_cast<size_t>( c - 1 )];
			for ( DWORD s = 0; s < t.vStsc[i].nSamplesPerChunk && nSample < nSamples && v.size() < nMax; ++s ) {
				const DWORD nSize = t.nStszConstant ? t.nStszConstant : (nSample < t.vStsz.size() ? t.vStsz[nSample] : 0);
				v.push_back( { nOffset, nSize } );
				nOffset += nSize;
				++nSample;
			}
		}
	}
	return true;
}

void CMOVParser::FinishFile( int hti )
{
	FinishChapters( hti );
	FinishTimedMetadata( hti );
	FinishVideoSamples( hti );
	FinishAudioSamples( hti );
	FinishConsistency( hti );
}

void CMOVParser::FinishChapters( int hti ) const
{
	for ( const MOVTrack& t : m_vTracks ) {
		for ( const DWORD nRef : t.vChapterRefs ) {
			const int h = OSNodeCreate( hti, "QuickTime Chapters (track " + Num( t.nTrackID ) + " -> chapter track " + Num( nRef ) + ")" );
			const MOVTrack* c = FindTrack( nRef );
			if ( !c ) {
				OSNodeCreateAlert( h, MOV_ERROR, "Chapter track not found!" );
				continue;
			}
			if ( c->fccFormat != FCC('text') && c->fccFormat != FCC('tx3g') ) {
				OSNodeCreateAlert( h, MOV_INFO, "Chapter track format " + FCCToString( c->fccFormat ) + " not decoded." );
				continue;
			}
			std::vector<SampleLoc> v;
			if ( !ResolveSamples( *c, 50, v ) ) {
				OSNodeCreateAlert( h, MOV_WARNING, "Sample tables of the chapter track incomplete or invalid!" );
				continue;
			}
			QWORD nTime = 0;
			size_t nStts = 0;
			DWORD nInEntry = 0;
			for ( size_t i = 0; i < v.size(); ++i ) {
				while ( nStts < c->vStts.size() && c->vStts[nStts].first == 0 )
					++nStts;
				BYTE buffer[1024];
				const DWORD n = std::min<DWORD>( v[i].nSize, sizeof( buffer ) );
				std::string sTitle;
				if ( n < 2 || !PeekFile( v[i].nOffset, buffer, n ) )
					sTitle = "(not readable)";
				else {
					const DWORD nLen = std::min<DWORD>( MovBE16( buffer ), n - 2 );
					sTitle = "\"" + OneLine( TextWithBom( buffer + 2, nLen ), 200 ) + "\"";
				}
				OSNodeCreateValue( h, 2, "Chapter #" + Num( i + 1 ) + ": " + TimeHMS( c->nTimescale ? (double)nTime / c->nTimescale : 0.0 ) + " " + sTitle );
				if ( nStts < c->vStts.size() ) {
					nTime += c->vStts[nStts].second;
					if ( ++nInEntry >= c->vStts[nStts].first ) {
						++nStts;
						nInEntry = 0;
					}
				}
			}
			if ( c->nStszCount > v.size() )
				OSNodeCreateValue( h, 2, "... " + Num( c->nStszCount - v.size() ) + " more chapters" );
		}
	}
}

void CMOVParser::FinishTimedMetadata( int hti ) const
{
	for ( const MOVTrack& t : m_vTracks ) {
		const bool bGpmd = t.fccFormat == FCC('gpmd');
		if ( !bGpmd && t.fccFormat != FCC('camm') )
			continue;
		const int h = OSNodeCreate( hti, (bGpmd ? "GoPro Metadata (GPMF), track " : "Camera Motion Metadata (camm), track ") + Num( t.nTrackID ) );
		std::vector<SampleLoc> v;
		const DWORD nMax = bGpmd ? (Settings.nVerbosity >= 4 ? 3u : 1u) : 5u;
		if ( !ResolveSamples( t, nMax, v ) || v.empty() ) {
			OSNodeCreateAlert( h, MOV_INFO, "No samples (sample tables empty or invalid)." );
			continue;
		}
		Value( h, 2, "Samples", Num( t.nStszCount ) + ", first " + Num( v.size() ) + " decoded" );
		for ( size_t i = 0; i < v.size(); ++i ) {
			const DWORD n = std::min<DWORD>( v[i].nSize, bGpmd ? MAX_ITEM_READ : 256u );
			std::vector<BYTE> buffer( n + 1u );
			const int hs = OSNodeCreate( h, v[i].nOffset, "Sample #" + Num( i + 1 ), "", v[i].nSize );
			if ( !PeekFile( v[i].nOffset, buffer.data(), n ) ) {
				OSNodeCreateAlert( hs, MOV_ERROR, "Sample not readable (beyond the end of the file)!" );
				continue;
			}
			if ( bGpmd ) {
				CBoxReader r( buffer.data(), n, v[i].nOffset );
				DWORD nNodes = 0;
				DecodeGpmf( hs, r, 0, nNodes );
				if ( n < v[i].nSize )
					OSNodeCreateAlert( hs, MOV_INFO, "Only the first " + Num( n ) + " bytes decoded." );
			}
			else
				DecodeCamm( hs, buffer.data(), n );
		}
	}
}

// per sample analysis of the video tracks (first MAX_VIDEO_SAMPLES samples, all at -v4): sample tables or track fragments
void CMOVParser::FinishVideoSamples( int hti ) const
{
	if ( Settings.nFastmodeCount > 0 || m_bTruncated )
		return;
	const DWORD nMax = Settings.nVerbosity >= 4 ? MAX_CHECK_SAMPLES : MAX_VIDEO_SAMPLES;
	for ( const MOVTrack& t : m_vTracks ) {
		if ( t.fccHandler != FCC('vide') )
			continue;
		codec::EVideo e = codec::VideoFromIsoEntry( t.fccFormat );
		if ( t.fccFormat == FCC('mp4v') && t.nObjectType )
			e = codec::VideoFromMp4ObjectType( t.nObjectType );
		if ( e == codec::EVideo::Vc1Adv && !t.vVideoConfig.empty() && codec::FindStartCode( t.vVideoConfig.data(), t.vVideoConfig.size(), 0 ) >= t.vVideoConfig.size() )
			e = codec::EVideo::Vc1; // dvc1 of the Simple/Main profile: STRUCT_C
		if ( e == codec::EVideo::Unknown )
			continue;
		struct Sample { QWORD nOffset; DWORD nSize; bool bKey; QWORD nDts; long long nCto; bool bDep; BYTE nDep; };
		std::vector<Sample> v;
		std::vector<SampleLoc> vLoc;
		const bool bStbl = ResolveSamples( t, nMax, vLoc ) && !vLoc.empty();
		if ( bStbl ) {
			v.reserve( vLoc.size() );
			// decoding time ('stts') and composition offset ('ctts') of every sample
			size_t nStts = 0, nCtts = 0;
			DWORD nSttsLeft = t.vStts.empty() ? 0 : t.vStts[0].first, nCttsLeft = t.vCtts.empty() ? 0 : t.vCtts[0].first;
			QWORD nDts = 0;
			for ( size_t i = 0; i < vLoc.size(); ++i ) {
				while ( nCtts < t.vCtts.size() && nCttsLeft == 0 && ++nCtts < t.vCtts.size() )
					nCttsLeft = t.vCtts[nCtts].first;
				long long nCto = 0;
				if ( nCtts < t.vCtts.size() && nCttsLeft ) {
					nCto = t.vCtts[nCtts].second;
					--nCttsLeft;
				}
				v.push_back( { vLoc[i].nOffset, vLoc[i].nSize, !t.bStss || std::binary_search( t.vStss.begin(), t.vStss.end(), (DWORD)(i + 1) ), nDts, nCto, i < t.vSdtp.size(), i < t.vSdtp.size() ? t.vSdtp[i] : (BYTE)0 } );
				while ( nStts < t.vStts.size() && nSttsLeft == 0 && ++nStts < t.vStts.size() )
					nSttsLeft = t.vStts[nStts].first;
				if ( nStts < t.vStts.size() && nSttsLeft ) {
					nDts += t.vStts[nStts].second;
					--nSttsLeft;
				}
			}
		} else
			for ( const MOVTrack::FragSample& s : t.vFragSamples )
				v.push_back( { s.nOffset, s.nSize, s.bKey, s.nDts, s.nCto, true, s.nDep } );
		if ( v.empty() )
			continue;
		std::unique_ptr<codec::CVideoStream> s = codec::CreateVideoStream( e );
		if ( !s )
			continue;
		if ( !t.vVideoConfig.empty() )
			s->Config( t.vVideoConfig, nullptr );
		s->SetFourCC( t.fccFormat );
		s->SetContainerKeyName( bStbl ? (t.bStss ? "'stss' sync sample" : "sync sample (no 'stss', all samples)") : "'trun' sample flags" );
		const int h = OSNodeCreate( hti, std::string( codec::VideoName( e ) ) + " samples, track " + Num( t.nTrackID ) );
		const size_t nTrace = Settings.nVerbosity >= 4 ? (size_t)Settings.nTraceIdx1Entries : 0;
		std::vector<BYTE> head, tail;
		std::vector<SampleTime> vTimes;
		vTimes.reserve( v.size() );
		QWORD nBytes = 0, nUnreadable = 0;
		for ( size_t i = 0; i < v.size(); ++i ) {
			const QWORD nFrame = v[i].nSize;
			const DWORD nHead = (DWORD)std::min<QWORD>( nFrame, nBytes >= MAX_VIDEO_READ ? 4096u : nFrame <= codec::VIDEO_FRAME_FULL ? nFrame : codec::VIDEO_FRAME_HEAD );
			const DWORD nTail = nFrame > nHead ? (DWORD)std::min<QWORD>( codec::VIDEO_FRAME_TAIL, nFrame - nHead ) : 0u;
			head.resize( nHead );
			tail.resize( nTail );
			if ( (nHead && !PeekFile( v[i].nOffset, head.data(), nHead )) || (nTail && !PeekFile( v[i].nOffset + nFrame - nTail, tail.data(), nTail )) ) {
				++nUnreadable;
				continue;
			}
			nBytes += nHead + nTail;
			codec::CCodecOutput trace;
			const codec::VideoFrame f = s->Frame( head, v[i].bKey ? 1 : 0, i < nTrace ? &trace : nullptr, nHead < nFrame ? nFrame : 0, tail );
			vTimes.push_back( { (DWORD)(i + 1), v[i].nDts, v[i].nCto, f.bPoc, f.nPoc, f.nPocPeriod, f.bPicture, f.bKey, f.bCra, f.bIntra, f.bRef, f.bRasl, f.bRadl, f.bRecovery, f.bGdr,
				f.nNalType, v[i].bKey, v[i].bDep, v[i].nDep } );
			if ( !trace.Empty() )
				OSNodeCreateValue( h, "Sample #" + Num( (QWORD)i + 1 ) + ": " + trace.Lines().front().sText );
		}
		const QWORD nTotal = bStbl ? t.nStszCount : t.nFragSamples;
		Value( h, 2, "Analysed", Num( (QWORD)v.size() ) + " of " + Num( nTotal ) + " samples" + (bStbl ? "" : " (track fragments)") );
		if ( nUnreadable )
			OSNodeCreateAlert( h, MOV_WARNING, Num( nUnreadable ) + " samples not readable (beyond the end of the file)!" );
		codec::CCodecOutput out;
		s->Summary( out );
		const int h2 = OSNodeCreateValue( h, s->SummaryLine() );
		EmitCodecOutput( h2, out );
		CheckCompositionTimes( h, t, vTimes, bStbl );
		if ( codec::IsH26x( e ) )
			CheckSampleFlags( h, t, vTimes, bStbl, e );
		CheckFrameRate( h, t, vTimes, bStbl, s->Info() );
	}
}

void CMOVParser::CheckCompositionTimes( int hti, const MOVTrack& t, const std::vector<SampleTime>& v, bool bStbl ) const
{
	if ( v.empty() || t.nTimescale == 0 )
		return;
	const bool bCto = bStbl ? t.bCtts : t.bFragCto;
	const std::string sTable = bStbl ? "'ctts'" : "'trun'";
	auto Ms = [&t]( long long n ) { return Num( (long long)std::llround( (double)n * 1000.0 / t.nTimescale ) ) + " ms"; };
	auto Ct = []( const SampleTime& s ) { return (long long)s.nDts + s.nCto; };

	// display order: the composition times must be in the order of the picture order count of the bitstream (H.26x)
	std::vector<const SampleTime*> vPoc;
	for ( const SampleTime& s : v )
		if ( s.bPoc )
			vPoc.push_back( &s );
	auto Before = []( const SampleTime* a, const SampleTime* b ) { return a->nPocPeriod != b->nPocPeriod ? a->nPocPeriod < b->nPocPeriod : a->nPoc < b->nPoc; };
	bool bReordered = false;
	for ( size_t i = 1; i < vPoc.size() && !bReordered; ++i )
		bReordered = Before( vPoc[i], vPoc[i - 1] );
	if ( bReordered && !bCto )
		OSNodeCreateAlert( hti, MOV_ERROR, "The pictures are reordered (picture order count of the bitstream), but the track has no composition offsets (" + sTable
			+ "): they are shown in decoding order!" );
	else if ( vPoc.size() > 1 ) {
		std::vector<const SampleTime*> vSorted = vPoc;
		std::stable_sort( vSorted.begin(), vSorted.end(), Before );
		QWORD nWrong = 0, nSame = 0;
		DWORD nFirstWrong = 0, nFirstWrongPrev = 0, nFirstSame = 0;
		for ( size_t i = 1; i < vSorted.size(); ++i ) {
			const long long a = Ct( *vSorted[i - 1] ), b = Ct( *vSorted[i] );
			if ( b == a && nSame++ == 0 )
				nFirstSame = vSorted[i]->nSample;
			if ( b < a && nWrong++ == 0 ) {
				nFirstWrongPrev = vSorted[i - 1]->nSample;
				nFirstWrong = vSorted[i]->nSample;
			}
		}
		if ( nWrong )
			OSNodeCreateAlert( hti, MOV_ERROR, Num( nWrong ) + " samples are composed in a different order (" + sTable + ") than the picture order count of the bitstream (first: sample #"
				+ Num( nFirstWrong ) + " is composed before sample #" + Num( nFirstWrongPrev ) + ")!" );
		if ( nSame )
			OSNodeCreateAlert( hti, MOV_ERROR, Num( nSame ) + " samples have the same composition time as the preceding picture in output order (first: sample #" + Num( nFirstSame ) + ")!" );
		if ( !nWrong && !nSame )
			Value( hti, 3, "Composition order", "matches the picture order count (" + Num( (QWORD)vPoc.size() ) + " samples" + (bReordered ? ", reordered" : "") + ")" );
	}

	// presentation start: the edit list should start at the composition time of the first picture (B-frame reorder delay)
	long long nMinCt = Ct( v.front() );
	for ( const SampleTime& s : v )
		nMinCt = std::min( nMinCt, Ct( s ) );
	const long long nDelay = nMinCt - (long long)v.front().nDts;
	if ( bCto && nDelay > 0 ) {
		const auto it = std::find_if( t.vElstMediaTime.begin(), t.vElstMediaTime.end(), []( long long n ) { return n >= 0; } );
		if ( !t.bElst || it == t.vElstMediaTime.end() )
			OSNodeCreateAlert( hti, MOV_INFO, "No edit list: the first picture is composed at " + Num( nMinCt ) + ", " + Ms( nDelay ) + " after the first decoding time; players that follow the"
				" composition times show the video " + Ms( nDelay ) + " later than the audio." );
		else if ( *it != nMinCt )
			OSNodeCreateAlert( hti, MOV_WARNING, "The edit list starts at media time " + Num( (long long)*it ) + ", the first picture is composed at " + Num( nMinCt ) + ": the video is "
				+ (*it < nMinCt ? "delayed by " + Ms( nMinCt - *it ) : "cut by " + Ms( *it - nMinCt )) + "!" );
		else
			Value( hti, 3, "Edit list", "starts at the composition time of the first picture (" + Num( nMinCt ) + ", " + Ms( nDelay ) + " after the first decoding time)" );
	}

	// 'cslg' against the 'ctts' offsets
	if ( bStbl && t.bCslg && !t.vCtts.empty() && !t.bCapped ) {
		long long nLeast = 0, nGreatest = 0;
		bool bFirst = true;
		for ( const auto& [n, o] : t.vCtts )
			if ( n ) {
				nLeast = bFirst ? o : std::min( nLeast, o );
				nGreatest = bFirst ? o : std::max( nGreatest, o );
				bFirst = false;
			}
		if ( !bFirst && (t.aCslg[1] != nLeast || t.aCslg[2] != nGreatest) )
			OSNodeCreateAlert( hti, MOV_WARNING, "'cslg' LeastDecodeToDisplayDelta " + Num( t.aCslg[1] ) + " / GreatestDecodeToDisplayDelta " + Num( t.aCslg[2] )
				+ " differ from the 'ctts' offsets (" + Num( nLeast ) + " to " + Num( nGreatest ) + ")!" );
		if ( !bFirst && t.aCslg[0] + nLeast < 0 )
			OSNodeCreateAlert( hti, MOV_WARNING, "'cslg' CompositionToDTSShift " + Num( t.aCslg[0] ) + " does not shift the smallest 'ctts' offset " + Num( nLeast )
				+ " to a composition time at or after the decoding time!" );
	}
}

// H.26x video track: 'sdtp'/'trun' sample flags and the 'sync', 'rap ' and 'roll' sample groups against the pictures
void CMOVParser::CheckSampleFlags( int hti, const MOVTrack& t, const std::vector<SampleTime>& v, bool bStbl, codec::EVideo e ) const
{
	struct Count {
		QWORD n = 0; DWORD nFirst = 0;
		void Add( DWORD nSample ) { if ( n++ == 0 ) nFirst = nSample; }
		std::string First() const { return " (first: sample #" + Num( nFirst ) + ")"; }
	};
	const std::string sFlags = bStbl ? "'sdtp'" : "'trun' sample flags";
	Count independent, keyDepends, disposable, leading;
	for ( const SampleTime& s : v ) {
		if ( !s.bPicture || !s.bDep )
			continue;
		const unsigned nLeading = s.nDep >> 6, nDepends = (s.nDep >> 4) & 3u, nDependedOn = (s.nDep >> 2) & 3u;
		if ( nDepends == 2 && !s.bIntra )
			independent.Add( s.nSample );
		if ( nDepends == 1 && s.bKey && s.bIntra )
			keyDepends.Add( s.nSample );
		if ( nDependedOn == 2 && s.bRef )
			disposable.Add( s.nSample );
		// is_leading (HEVC/VVC): 1 leading with a dependency before the IRAP (RASL), 2 not leading, 3 leading without (RADL)
		if ( e != codec::EVideo::Avc && ((nLeading == 2 && (s.bRasl || s.bRadl)) || (nLeading == 1 && !s.bRasl) || (nLeading == 3 && !s.bRadl)) )
			leading.Add( s.nSample );
	}
	if ( independent.n )
		OSNodeCreateAlert( hti, MOV_ERROR, Num( independent.n ) + " samples are marked as independent in the " + sFlags + " (sample_depends_on 2), but contain P/B slices"
			+ independent.First() + "!" );
	if ( keyDepends.n )
		OSNodeCreateAlert( hti, MOV_INFO, Num( keyDepends.n ) + " intra coded random access pictures are marked as depending on other samples in the " + sFlags
			+ " (sample_depends_on 1)" + keyDepends.First() + "." );
	if ( disposable.n )
		OSNodeCreateAlert( hti, e == codec::EVideo::Hevc ? MOV_WARNING : MOV_ERROR, Num( disposable.n ) + (e == codec::EVideo::Hevc ? " pictures with a reference NAL unit type" : " reference pictures")
			+ " are marked as disposable in the " + sFlags + " (sample_is_depended_on 2): players that drop them break the following pictures" + disposable.First() + "!" );
	if ( leading.n )
		OSNodeCreateAlert( hti, MOV_WARNING, Num( leading.n ) + " samples have an is_leading value in the " + sFlags + " that does not match the RASL/RADL NAL unit type"
			+ leading.First() + "!" );

	// sample groups of the sample table
	if ( !bStbl )
		return;
	std::vector<bool> vRap( v.size(), false );
	for ( const MOVTrack::SampleGroup& g : t.vGroups ) {
		if ( g.vMap.empty() )
			continue;
		const std::string sGroup = FCCToString( g.fcc ); // with quotes
		Count wrong, missing;
		QWORD nMapped = 0;
		size_t nEntry = 0;
		QWORD nStart = 1; // first sample of map entry nEntry
		unsigned nType = 0, nExpected = 0;
		for ( size_t i = 0; i < v.size(); ++i ) {
			const SampleTime& s = v[i];
			while ( nEntry < g.vMap.size() && s.nSample >= nStart + g.vMap[nEntry].first ) {
				nStart += g.vMap[nEntry].first;
				++nEntry;
			}
			const DWORD nIndex = nEntry < g.vMap.size() ? g.vMap[nEntry].second : 0;
			if ( nIndex == 0 || nIndex > 0x10000 )
				continue;
			if ( nIndex > g.vValues.size() ) {
				missing.Add( s.nSample );
				continue;
			}
			++nMapped;
			const int nValue = g.vValues[nIndex - 1];
			if ( g.fcc == FCC('rap ') )
				vRap[i] = true;
			if ( !s.bPicture )
				continue;
			bool bWrong = false;
			if ( g.fcc == FCC('sync') )
				bWrong = s.nNalType != (unsigned)nValue;
			else if ( g.fcc == FCC('rap ') )
				bWrong = !s.bKey;
			else if ( g.fcc == FCC('roll') )
				bWrong = !s.bKey && !s.bRecovery && !s.bGdr;
			if ( bWrong && wrong.n == 0 ) {
				nType = s.nNalType;
				nExpected = (unsigned)nValue;
			}
			if ( bWrong )
				wrong.Add( s.nSample );
		}
		if ( missing.n )
			OSNodeCreateAlert( hti, MOV_WARNING, "'sbgp' " + sGroup + ": " + Num( missing.n ) + " samples refer to a group description that is not in the 'sgpd'" + missing.First() + "!" );
		if ( wrong.n && g.fcc == FCC('sync') )
			OSNodeCreateAlert( hti, MOV_ERROR, Num( wrong.n ) + " samples of the 'sync' sample group have another NAL unit type than their group entry (first: sample #" + Num( wrong.nFirst )
				+ " has type " + Num( (DWORD)nType ) + ", the entry says " + Num( (DWORD)nExpected ) + ")!" );
		else if ( wrong.n && g.fcc == FCC('rap ') )
			OSNodeCreateAlert( hti, MOV_ERROR, Num( wrong.n ) + " samples of the 'rap ' sample group are no random access points (IDR/CRA/BLA/GDR)" + wrong.First() + "!" );
		else if ( wrong.n )
			OSNodeCreateAlert( hti, MOV_WARNING, Num( wrong.n ) + " samples of the 'roll' sample group are no random access point and have no recovery point SEI" + wrong.First() + "!" );
		if ( nMapped && !wrong.n && !missing.n )
			Value( hti, 3, "Sample group " + sGroup, Num( nMapped ) + " samples, they match the bitstream" );
	}
	// CRA pictures (open GOP) that players cannot find as random access points
	if ( t.bStss && e != codec::EVideo::Avc ) {
		Count hidden;
		for ( size_t i = 0; i < v.size(); ++i )
			if ( v[i].bPicture && v[i].bCra && v[i].bKey && !v[i].bSync && !vRap[i] )
				hidden.Add( v[i].nSample );
		if ( hidden.n )
			OSNodeCreateAlert( hti, MOV_INFO, Num( hidden.n ) + " CRA pictures are neither sync samples ('stss') nor in a 'rap ' sample group" + hidden.First()
				+ ": players cannot start playback there." );
	}
}

// video track: constant or variable frame rate from the sample durations, against the timing of the bitstream
void CMOVParser::CheckFrameRate( int hti, const MOVTrack& t, const std::vector<SampleTime>& v, bool bStbl, const codec::VideoInfo& info ) const
{
	if ( t.nTimescale == 0 )
		return;
	std::map<DWORD, QWORD> mDur; // sample duration -> number of samples
	if ( bStbl ) {
		for ( size_t i = 0; i < t.vStts.size(); ++i ) {
			if ( i + 1 == t.vStts.size() && i > 0 && t.vStts[i].first == 1 )
				break; // the last sample may have its own duration
			if ( t.vStts[i].first )
				mDur[t.vStts[i].second] += t.vStts[i].first;
		}
	} else
		for ( size_t i = 1; i < v.size(); ++i )
			if ( v[i].nSample == v[i - 1].nSample + 1 && v[i].nDts >= v[i - 1].nDts )
				++mDur[(DWORD)std::min<QWORD>( v[i].nDts - v[i - 1].nDts, 0xFFFFFFFF )];
	if ( mDur.empty() )
		return;
	const std::string sSource = bStbl ? "'stts'" : "'trun', first " + Num( (QWORD)v.size() ) + " samples";
	double fContainer = 0.0;
	if ( mDur.size() == 1 ) {
		const DWORD d = mDur.begin()->first;
		if ( d == 0 )
			return;
		fContainer = (double)t.nTimescale / d;
		Value( hti, 3, "Frame rate", "constant " + codec::FormatFrameRate( t.nTimescale, d ) + " fps (" + sSource + ")" );
	} else {
		QWORD nSamples = 0, nTicks = 0;
		for ( const auto& [d, n] : mDur ) {
			nSamples += n;
			nTicks += (QWORD)d * n;
		}
		const DWORD nMin = mDur.begin()->first, nMax = mDur.rbegin()->first;
		std::string s = "variable: " + Num( (QWORD)mDur.size() ) + " different sample durations (" + Num( nMin ) + " to " + Num( nMax ) + " ticks";
		if ( nMin )
			s += ", " + codec::FormatFrameRate( t.nTimescale, nMax ) + " to " + codec::FormatFrameRate( t.nTimescale, nMin ) + " fps";
		if ( nTicks )
			s += "), average " + codec::FormatFrameRate( (double)nSamples * t.nTimescale / (double)nTicks ) + " fps (" + sSource + ")";
		else
			s += ")";
		Value( hti, 2, "Frame rate", s );
		if ( info.bFixedFrameRate )
			OSNodeCreateAlert( hti, MOV_WARNING, "The bitstream signals a fixed frame rate (fixed_frame_rate_flag), but the sample durations vary!" );
	}
	// timing of the bitstream against the constant sample duration (fields in separate samples: twice the frame rate)
	if ( fContainer > 0.0 && info.nFpsNum && info.nFpsDen ) {
		const double fBitstream = (double)info.nFpsNum / (double)info.nFpsDen;
		auto Near = []( double a, double b ) { return std::fabs( a - b ) <= b * 0.002; };
		if ( !Near( fContainer, fBitstream ) && !(info.bInterlaced && Near( fContainer, 2 * fBitstream )) )
			OSNodeCreateAlert( hti, info.bFixedFrameRate ? MOV_WARNING : MOV_INFO, "The frame rate of the bitstream timing (" + codec::FormatFrameRate( info.nFpsNum, info.nFpsDen )
				+ " fps) differs from the sample durations (" + codec::FormatFrameRate( fContainer ) + " fps)" + (info.bFixedFrameRate ? "!" : ".") );
	}
}

// per sample analysis of the audio tracks (first MAX_AUDIO_SAMPLES samples, all at -v4): sample tables or track fragments
void CMOVParser::FinishAudioSamples( int hti ) const
{
	if ( Settings.nFastmodeCount > 0 || m_bTruncated )
		return;
	const DWORD nMax = Settings.nVerbosity >= 4 ? MAX_CHECK_SAMPLES : MAX_AUDIO_SAMPLES;
	for ( const MOVTrack& t : m_vTracks ) {
		if ( t.fccHandler != FCC('soun') )
			continue;
		codec::EAudio e = codec::AudioFromIsoEntry( t.fccFormat );
		if ( t.fccFormat == FCC('mp4a') && t.nObjectType )
			e = codec::AudioFromMp4ObjectType( t.nObjectType );
		if ( e == codec::EAudio::Unknown || e == codec::EAudio::Pcm )
			continue;
		std::vector<SampleLoc> vLoc;
		const bool bStbl = ResolveSamples( t, nMax, vLoc ) && !vLoc.empty();
		if ( !bStbl )
			for ( const MOVTrack::FragSample& s : t.vFragSamples )
				vLoc.push_back( { s.nOffset, s.nSize } );
		if ( vLoc.empty() )
			continue;
		std::unique_ptr<codec::CAudioStream> s = codec::CreateAudioStream( e );
		if ( !s )
			continue;
		if ( !t.vAudioConfig.empty() )
			s->Config( t.vAudioConfig, nullptr );
		const int h = OSNodeCreate( hti, std::string( codec::AudioName( e ) ) + " samples, track " + Num( t.nTrackID ) );
		const size_t nTrace = Settings.nVerbosity >= 4 ? (size_t)Settings.nTraceIdx1Entries : 0;
		std::vector<BYTE> v;
		QWORD nBytes = 0, nUnreadable = 0;
		size_t nAnalysed = 0;
		for ( size_t i = 0; i < vLoc.size() && nBytes < MAX_AUDIO_READ; ++i, ++nAnalysed ) {
			const DWORD nSize = std::min<DWORD>( vLoc[i].nSize, 1024 * 1024 );
			v.resize( nSize );
			if ( nSize && !PeekFile( vLoc[i].nOffset, v.data(), nSize ) ) {
				++nUnreadable;
				continue;
			}
			nBytes += nSize;
			codec::CCodecOutput trace;
			s->Frame( v, i < nTrace ? &trace : nullptr, nSize < vLoc[i].nSize ? vLoc[i].nSize : 0 );
			if ( !trace.Empty() )
				OSNodeCreateValue( h, "Sample #" + Num( (QWORD)i + 1 ) + ": " + trace.Lines().front().sText );
		}
		const QWORD nTotal = bStbl ? t.nStszCount : t.nFragSamples;
		Value( h, 2, "Analysed", Num( (QWORD)nAnalysed ) + " of " + Num( nTotal ) + " samples" + (bStbl ? "" : " (track fragments)") );
		if ( nUnreadable )
			OSNodeCreateAlert( h, MOV_WARNING, Num( nUnreadable ) + " samples not readable (beyond the end of the file)!" );
		codec::CCodecOutput out;
		s->Summary( out );
		const int h2 = OSNodeCreateValue( h, s->SummaryLine() );
		EmitCodecOutput( h2, out );
		const codec::AudioInfo& inf = s->Info(); // sample entry against the codec data
		if ( inf.nSampleRate && t.nEntryRate && e != codec::EAudio::Opus && inf.nSampleRate != t.nEntryRate && inf.nSampleRate != 2 * t.nEntryRate && inf.nSampleRate < 65536 )
			OSNodeCreateAlert( h, MOV_WARNING, "Sample rate " + Num( inf.nSampleRate ) + " Hz of the codec data differs from the sample entry SampleRate " + Num( t.nEntryRate ) + " Hz!" );
	}
}

void CMOVParser::FinishConsistency( int hti ) const
{
	if ( m_vTracks.empty() && m_vTrafs.empty() && m_vMfhd.empty() && m_vSidx.empty() )
		return;
	const int htiChecks = OSNodeCreate( hti, "Consistency Checks" );
	if ( m_bTruncated ) {
		OSNodeCreateAlert( htiChecks, MOV_INFO, "File truncated or damaged, consistency checks skipped." );
		return;
	}
	if ( Settings.nFastmodeCount > 0 ) {
		OSNodeCreateAlert( htiChecks, MOV_INFO, "Fast mode, consistency checks skipped." );
		return;
	}
	std::vector<FileRange> vMdat = m_vMdat;
	std::sort( vMdat.begin(), vMdat.end(), []( const FileRange& a, const FileRange& b ) { return a.nPos < b.nPos; } );
	const QWORD nFileSize = GetReadFileSize();
	auto Where = [&vMdat, nFileSize]( QWORD nPos, QWORD nSize ) -> int { // 0: in an mdat (or file without mdat), 1: in the file, 2: beyond
		if ( nPos > nFileSize || nSize > nFileSize - nPos )
			return 2;
		if ( vMdat.empty() )
			return 0;
		auto it = std::upper_bound( vMdat.begin(), vMdat.end(), nPos, []( QWORD n, const FileRange& m ) { return n < m.nPos; } );
		if ( it != vMdat.begin() ) {
			--it;
			if ( nPos - it->nPos <= it->nSize && nSize <= it->nSize - (nPos - it->nPos) )
				return 0;
		}
		return 1;
	};
	auto Report = [this]( int h, CIOService::EPRIORITY e, const std::string& sMsg, const std::vector<std::string>& vEx ) {
		const int ha = OSNodeCreateAlert( h, e, sMsg );
		for ( const auto& s : vEx )
			OSNodeCreateValue( ha, s );
	};
	auto Seconds2 = []( QWORD n, DWORD nTimescale ) { return nTimescale ? " (" + Fixed( (double)n / nTimescale, 3 ) + " s)" : std::string(); };

	for ( const MOVTrack& t : m_vTracks ) {
		std::string sHead = "Track ID " + Num( t.nTrackID ) + " (" + (t.fccHandler ? FCCToString( t.fccHandler ) : std::string( "no handler" )) + (t.fccFormat ? ", " + FCCToString( t.fccFormat ) : std::string()) + "): "
			+ Num( t.bStsz ? (QWORD)t.nStszCount : t.nSttsSamples ) + " samples";
		const double fDuration = t.nTimescale ? (double)t.nSttsDuration / t.nTimescale : 0.0;
		if ( t.nTimescale && t.bStts )
			sHead += ", " + Fixed( fDuration, 3 ) + " s";
		if ( t.fccHandler == FCC('vide') && t.nTimescale && t.bStts && t.nSttsDuration > 0 && t.nSttsSamples > 1 ) { // frame rate from 'stts': constant delta or average
			const bool bConst = t.vStts.size() == 1 || (t.vStts.size() == 2 && t.vStts[1].first == 1); // the last sample may have its own duration
			if ( bConst && t.vStts[0].second > 0 )
				sHead += ", " + codec::FormatFrameRate( t.nTimescale, t.vStts[0].second ) + " fps";
			else
				sHead += ", " + codec::FormatFrameRate( (double)t.nSttsSamples * (double)t.nTimescale / (double)t.nSttsDuration ) + " fps (average)";
		}
		const int h = OSNodeCreateValue( htiChecks, sHead );
		DWORD nProblems = 0;
		if ( t.bCapped )
			OSNodeCreateAlert( h, MOV_INFO, "Sample tables too big, only partly checked." );

		// sample counts
		std::vector<std::pair<std::string, QWORD>> vCounts;
		if ( t.bStts )
			vCounts.push_back( { "stts", t.nSttsSamples } );
		if ( t.bStsz )
			vCounts.push_back( { "stsz", t.nStszCount } );
		QWORD nDerived = 0;
		if ( t.bStsc && t.bStco ) {
			if ( StscSampleCount( t, nDerived ) )
				vCounts.push_back( { "stsc/stco", nDerived } );
			else {
				++nProblems;
				Report( h, MOV_ERROR, "'stsc' first chunk numbers not ascending!", {} );
			}
		}
		if ( t.bCtts )
			vCounts.push_back( { "ctts", t.nCttsSamples } );
		if ( t.bSdtp )
			vCounts.push_back( { "sdtp", t.nSdtpCount } );
		bool bDiffer = false;
		for ( const auto& c : vCounts )
			bDiffer |= c.second != vCounts[0].second;
		if ( bDiffer ) {
			++nProblems;
			std::string s;
			for ( const auto& c : vCounts )
				s += (s.empty() ? "" : ", ") + c.first + " " + Num( c.second );
			Report( h, MOV_ERROR, "Sample counts differ: " + s + "!", {} );
		}
		const QWORD nSamples = t.bStsz ? t.nStszCount : t.nSttsSamples;

		// sync samples
		if ( t.bStss ) {
			std::vector<std::string> vEx;
			DWORD nBad = 0;
			for ( size_t i = 0; i < t.vStss.size(); ++i ) {
				const DWORD n = t.vStss[i];
				const bool bRange = n == 0 || n > nSamples;
				const bool bOrder = i > 0 && n <= t.vStss[i - 1];
				if ( (bRange || bOrder) && nBad++ < MAX_EXAMPLES )
					vEx.push_back( "Entry #" + Num( i + 1 ) + ": sample " + Num( n ) + (bRange ? " outside 1.." + Num( nSamples ) : " not ascending") );
			}
			if ( nBad ) {
				++nProblems;
				Report( h, MOV_ERROR, Num( nBad ) + " invalid 'stss' sample numbers!", vEx );
			}
			if ( !t.vStss.empty() ) {
				DWORD nMin = 0xffffffff, nMax = 0;
				QWORD nSum = 0;
				for ( size_t i = 1; i < t.vStss.size(); ++i ) {
					const DWORD d = t.vStss[i] > t.vStss[i - 1] ? t.vStss[i] - t.vStss[i - 1] : 0;
					nMin = std::min( nMin, d );
					nMax = std::max( nMax, d );
					nSum += d;
				}
				std::string s = Num( t.nStssCount );
				if ( t.vStss.size() > 1 )
					s += ", interval min/avg/max " + Num( nMin ) + "/" + Fixed( (double)nSum / (double)(t.vStss.size() - 1), 1 ) + "/" + Num( nMax ) + " samples";
				if ( t.vStss[0] != 1 )
					s += ", first sync sample " + Num( t.vStss[0] );
				Value( h, 2, "SyncSamples", s );
			}
			else
				Value( h, 2, "SyncSamples", "none (empty 'stss')" );
		}
		else if ( t.fccHandler == FCC('vide') && nSamples > 0 )
			Value( h, 2, "SyncSamples", "no 'stss': all samples are sync samples" );

		// chunk and sample positions
		if ( !t.bSelfContained ) {
			if ( t.bStco && t.nChunkCount )
				OSNodeCreateAlert( h, MOV_INFO, "Media data in an external file ('dref'), positions not checked." );
		}
		else if ( t.bStco ) {
			std::vector<std::string> vEx;
			DWORD nOutside = 0, nBeyond = 0;
			for ( size_t i = 0; i < t.vChunks.size(); ++i ) {
				const int k = Where( t.vChunks[i], 0 );
				if ( k == 0 )
					continue;
				++(k == 2 ? nBeyond : nOutside);
				if ( vEx.size() < MAX_EXAMPLES )
					vEx.push_back( "Chunk #" + Num( i + 1 ) + ": offset " + Num( t.vChunks[i] ) + (k == 2 ? " beyond the end of the file" : " not inside an 'mdat'") );
			}
			if ( nOutside + nBeyond ) {
				++nProblems;
				Report( h, nBeyond ? MOV_ERROR : MOV_WARNING, Num( nOutside + nBeyond ) + " chunk offsets outside of the media data (" + Num( nBeyond ) + " beyond the end of the file)!", vEx );
			}
			std::vector<SampleLoc> v;
			if ( ResolveSamples( t, MAX_CHECK_SAMPLES, v ) ) {
				vEx.clear();
				nOutside = 0;
				nBeyond = 0;
				for ( size_t i = 0; i < v.size(); ++i ) {
					const int k = Where( v[i].nOffset, v[i].nSize );
					if ( k == 0 )
						continue;
					++(k == 2 ? nBeyond : nOutside);
					if ( vEx.size() < MAX_EXAMPLES )
						vEx.push_back( "Sample #" + Num( i + 1 ) + ": " + Num( v[i].nOffset ) + " - " + Num( v[i].nOffset + v[i].nSize ) + (k == 2 ? " beyond the end of the file" : " not inside an 'mdat'") );
				}
				if ( nOutside + nBeyond ) {
					++nProblems;
					Report( h, nBeyond ? MOV_ERROR : MOV_WARNING, Num( nOutside + nBeyond ) + " samples outside of the media data (" + Num( nBeyond ) + " beyond the end of the file)"
						+ (v.size() < nSamples ? ", first " + Num( v.size() ) + " samples checked" : std::string()) + "!", vEx );
				}
			}
		}

		// durations
		if ( !m_bFragmented && t.bMdhd && t.nMdhdDuration != ~0ULL ) {
			if ( t.bStts && t.nSttsDuration != t.nMdhdDuration ) {
				const QWORD nDiff = t.nSttsDuration > t.nMdhdDuration ? t.nSttsDuration - t.nMdhdDuration : t.nMdhdDuration - t.nSttsDuration;
				// with composition offsets some writers (e.g. FFmpeg) use the presentation end (decode end + largest offset)
				const bool bCompositionEnd = t.bCtts && t.nCttsMaxOffset > 0 && t.nMdhdDuration > t.nSttsDuration
					&& t.nMdhdDuration - t.nSttsDuration <= static_cast<QWORD>( t.nCttsMaxOffset ) + t.nSttsMaxDelta;
				if ( nDiff > t.nSttsMaxDelta && !bCompositionEnd ) {
					++nProblems;
					Report( h, MOV_WARNING, "'mdhd' duration " + Num( t.nMdhdDuration ) + Seconds2( t.nMdhdDuration, t.nTimescale ) + " differs from the 'stts' total "
						+ Num( t.nSttsDuration ) + Seconds2( t.nSttsDuration, t.nTimescale ) + "!", {} );
				}
			}
			if ( t.bTkhd && t.nTkhdDuration != ~0ULL && m_nMovieTimescale && t.nTimescale ) {
				const double fScale = (double)m_nMovieTimescale / t.nTimescale;
				const QWORD nExpected = t.bElst ? t.nElstDuration : static_cast<QWORD>( (double)t.nMdhdDuration * fScale + 0.5 );
				const QWORD nTolerance = 1 + static_cast<QWORD>( (double)t.nSttsMaxDelta * fScale + 0.5 );
				const QWORD nDiff = t.nTkhdDuration > nExpected ? t.nTkhdDuration - nExpected : nExpected - t.nTkhdDuration;
				// 'elst' flag 1 (HEIF image sequences): the edit list is repeated, the track duration covers all repetitions
				const bool bRepeated = t.bElst && (t.nElstFlags & 1) != 0 && t.nTkhdDuration > nExpected;
				if ( nDiff > nTolerance && !bRepeated ) {
					++nProblems;
					// edit list changed (e.g. FATE test files) or written without updating 'tkhd': it still has the media duration
					const QWORD nMedia = static_cast<QWORD>( (double)t.nMdhdDuration * fScale + 0.5 );
					const bool bMedia = t.bElst && (t.nTkhdDuration > nMedia ? t.nTkhdDuration - nMedia : nMedia - t.nTkhdDuration) <= nTolerance;
					Report( h, MOV_WARNING, "'tkhd' duration " + Num( t.nTkhdDuration ) + Seconds2( t.nTkhdDuration, m_nMovieTimescale ) + " differs from the "
						+ (t.bElst ? "edit list total " : "'mdhd' duration ") + Num( nExpected ) + Seconds2( nExpected, m_nMovieTimescale ) + " (movie timescale)"
						+ (bMedia ? ", it is the media duration" : "") + "!", {} );
				}
			}
			std::vector<std::string> vEx;
			DWORD nBad = 0;
			for ( size_t i = 0; i < t.vElstMediaTime.size(); ++i ) {
				const long long n = t.vElstMediaTime[i];
				if ( n == -1 )
					continue;
				if ( (n < -1 || (t.nMdhdDuration > 0 && static_cast<QWORD>( n ) >= t.nMdhdDuration)) && nBad++ < MAX_EXAMPLES )
					vEx.push_back( "Edit #" + Num( i + 1 ) + ": media time " + Num( n ) + ", media duration " + Num( t.nMdhdDuration ) );
			}
			if ( nBad ) {
				++nProblems;
				Report( h, MOV_WARNING, Num( nBad ) + " edits start outside of the media!", vEx );
			}
		}

		// bitrate
		if ( fDuration > 0.0 && t.bStsz && t.nStszTotal > 0 ) {
			const double fKbps = (double)t.nStszTotal * 8.0 / fDuration / 1000.0;
			std::string s = Fixed( fKbps, 1 ) + " kbit/s";
			if ( t.nBtrtAvg || t.nBtrtMax )
				s += ", 'btrt' avg/max " + Fixed( t.nBtrtAvg / 1000.0, 1 ) + "/" + Fixed( t.nBtrtMax / 1000.0, 1 );
			if ( t.nEsdsAvg || t.nEsdsMax )
				s += ", 'esds' avg/max " + Fixed( t.nEsdsAvg / 1000.0, 1 ) + "/" + Fixed( t.nEsdsMax / 1000.0, 1 );
			Value( h, 2, "Bitrate (measured)", s );
			const DWORD nDeclaredMax = std::max( t.nBtrtMax, t.nEsdsMax );
			if ( nDeclaredMax > 0 && fKbps * 1000.0 > nDeclaredMax * 1.1 && fDuration >= 1.0 ) {
				++nProblems;
				Report( h, MOV_WARNING, "Measured bitrate exceeds the declared maximum bitrate!", {} );
			}
		}
		if ( nProblems == 0 )
			OSNodeCreateValue( h, 2, "No problems found." );
	}

	// movie fragments
	if ( !m_vMfhd.empty() || !m_vTrafs.empty() ) {
		const int hf = OSNodeCreateValue( htiChecks, "Fragments: " + Num( m_vMfhd.size() ) + " movie fragments, " + Num( m_vTrafs.size() ) + " track fragments" );
		DWORD nProblems = 0;
		std::vector<std::string> vEx;
		DWORD nBad = 0;
		for ( size_t i = 1; i < m_vMfhd.size(); ++i )
			if ( m_vMfhd[i].first <= m_vMfhd[i - 1].first && nBad++ < MAX_EXAMPLES )
				vEx.push_back( "'moof' at " + Num( m_vMfhd[i].second ) + ": sequence number " + Num( m_vMfhd[i].first ) + " after " + Num( m_vMfhd[i - 1].first ) );
		if ( nBad ) {
			++nProblems;
			Report( hf, MOV_WARNING, Num( nBad ) + " 'mfhd' sequence numbers not increasing!", vEx );
		}
		// decode time continuity per track
		std::map<DWORD, std::pair<bool, QWORD>> mNext; // valid, expected tfdt
		std::vector<std::string> vGap;
		DWORD nGaps = 0, nNoTrex = 0, nUnknown = 0, nNoTfdt = 0;
		std::vector<std::string> vNoTrex;
		std::set<DWORD> sNoTrex;
		for ( const FragTraf& f : m_vTrafs ) {
			if ( !m_mTrex.contains( f.nTrackID ) && sNoTrex.insert( f.nTrackID ).second ) {
				++nNoTrex;
				if ( vNoTrex.size() < MAX_EXAMPLES )
					vNoTrex.push_back( "Track ID " + Num( f.nTrackID ) + ", first 'moof' at " + Num( f.nMoofPos ) );
			}
			if ( f.bDurationUnknown )
				++nUnknown;
			auto& next = mNext[f.nTrackID];
			if ( f.bTfdt ) {
				if ( next.first && f.nTfdt != next.second && nGaps++ < MAX_EXAMPLES ) {
					const bool bGap = f.nTfdt > next.second;
					vGap.push_back( "Track ID " + Num( f.nTrackID ) + ", 'moof' at " + Num( f.nMoofPos ) + ": tfdt " + Num( f.nTfdt ) + ", expected " + Num( next.second )
						+ (bGap ? " (gap of " + Num( f.nTfdt - next.second ) : " (overlap of " + Num( next.second - f.nTfdt )) + ")" );
				}
				next.first = !f.bDurationUnknown;
				next.second = f.nTfdt + f.nDuration;
			}
			else {
				++nNoTfdt;
				next.second += f.nDuration;
				next.first = next.first && !f.bDurationUnknown;
			}
		}
		if ( nGaps ) {
			++nProblems;
			Report( hf, MOV_WARNING, Num( nGaps ) + " discontinuities of the base media decode time ('tfdt')!", vGap );
		}
		if ( nNoTrex && !m_vTracks.empty() ) {
			++nProblems;
			Report( hf, MOV_WARNING, Num( nNoTrex ) + " tracks in fragments without 'trex'!", vNoTrex );
		}
		if ( nUnknown ) {
			++nProblems;
			Report( hf, MOV_WARNING, Num( nUnknown ) + " track fragments without sample durations (no per sample, 'tfhd' or 'trex' default)!", {} );
		}
		if ( nNoTfdt && nNoTfdt < m_vTrafs.size() )
			OSNodeCreateAlert( hf, MOV_INFO, Num( nNoTfdt ) + " track fragments without 'tfdt'." );
		if ( nProblems == 0 )
			OSNodeCreateValue( hf, 2, "No problems found." );
	}

	// segment index references must start and end at top level boxes
	if ( !m_vSidx.empty() ) {
		std::set<QWORD> sStarts, sEnds;
		for ( const FileRange& b : m_vTopBoxes ) {
			sStarts.insert( b.nPos );
			sEnds.insert( b.nPos + b.nSize );
		}
		std::vector<std::string> vEx;
		DWORD nBad = 0;
		for ( const SidxRef& s : m_vSidx ) {
			const QWORD nEnd = s.nStart + s.nSize;
			const bool bStart = sStarts.contains( s.nStart ), bEnd = sEnds.contains( nEnd ) || nEnd == nFileSize;
			if ( (!bStart || !bEnd) && nBad++ < MAX_EXAMPLES )
				vEx.push_back( (s.bIndex ? "Index reference " : "Media reference ") + Num( s.nStart ) + " - " + Num( nEnd ) + ": "
					+ (!bStart ? "no box starts there" : "no box ends there") );
		}
		const int hs = OSNodeCreateValue( htiChecks, "Segment Index: " + Num( m_vSidx.size() ) + " references" );
		if ( m_vTopBoxes.size() >= MAX_RECORDS )
			OSNodeCreateAlert( hs, MOV_INFO, "Too many boxes, references not checked." );
		else if ( nBad )
			Report( hs, MOV_WARNING, Num( nBad ) + " 'sidx' references do not match the box boundaries!", vEx );
		else
			OSNodeCreateValue( hs, 2, "No problems found." );
	}
}
// =========================================================================================================================
// further HEIF boxes (ISO/IEC 23008-12 2nd edition and amendments)

void CMOVParser::Box_ccst( int hti, CBoxReader& r ) 
{
	BYTE v; DWORD f;
	DecodeFullBoxHeader( hti, r, v, f );
	const DWORD n = r.U32();
	Value( hti, 2, "AllRefPicsIntra", (n & 0x80000000u) ? "yes" : "no" );
	Value( hti, 2, "IntraPredUsed", (n & 0x40000000u) ? "yes" : "no" );
	const DWORD nMaxRef = (n >> 26) & 0x0fu;
	Value( hti, 2, "MaxRefPerPic", nMaxRef == 15 ? std::string( "15 (any)" ) : Num( nMaxRef ) );
}

void CMOVParser::Box_auxi( int hti, CBoxReader& r ) 
{
	BYTE v; DWORD f;
	DecodeFullBoxHeader( hti, r, v, f );
	const std::string s = r.CString();
	Value( hti, 2, "AuxTrackType", "\"" + OneLine( Utf8( s ), 256 ) + "\" (" + AuxTypeName( s ) + ")" );
}

void CMOVParser::Box_tyco( int hti, CBoxReader& r ) 
{
	std::string s;
	DWORD i = 0;
	for ( ; r.Remaining() >= 4; ++i ) {
		const FOURCC fcc = r.Fcc();
		if ( i < 64 )
			s += (i ? ", " : "") + FCCToString( fcc );
	}
	Value( hti, 2, "CompatibleBrands (" + Num( i ) + ")", s + (i > 64 ? ", ..." : "") );
}

void CMOVParser::Box_rref( int hti, CBoxReader& r ) 
{
	BYTE v; DWORD f;
	DecodeFullBoxHeader( hti, r, v, f );
	// 23008-12: 8 bit count; some files (e.g. the Nokia conformance files) use a 32 bit count
	const DWORD nRest = r.Remaining();
	const BYTE* d = r.Data();
	DWORD nCount = 0;
	if ( nRest >= 4 && (nRest - 4) % 4 == 0 && MovBE32( d ) == (nRest - 4) / 4 ) {
		nCount = r.U32();
		Value( hti, 3, "Note", "32 bit reference_type_count" );
	}
	else
		nCount = r.U8();
	std::string s;
	for ( DWORD i = 0; i < nCount; ++i ) {
		const FOURCC fcc = r.Fcc();
		if ( r.Overrun() )
			break;
		if ( i < 64 )
			s += (i ? ", " : "") + FCCToString( fcc );
	}
	Value( hti, 2, "ReferenceTypes (" + Num( nCount ) + ")", s );
}

// date and time from seconds since 1904-01-01 00:00 UTC
static std::string Date1904Text( QWORD nSeconds )
{
	if ( nSeconds > 500ULL * 366 * 86400 )
		return "?";
	const long long z = static_cast<long long>( nSeconds / 86400 ) + 695361; // days since 0000-03-01
	const QWORD nRest = nSeconds % 86400;
	const long long era = z / 146097, doe = z - era * 146097;
	const long long yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
	const long long doy = doe - (365 * yoe + yoe / 4 - yoe / 100), mp = (5 * doy + 2) / 153;
	const long long d = doy - (153 * mp + 2) / 5 + 1, m = mp < 10 ? mp + 3 : mp - 9, y = yoe + era * 400 + (m <= 2 ? 1 : 0);
	auto Pad2 = []( QWORD v ) { return (v < 10 ? "0" : "") + Num( v ); };
	return Num( static_cast<QWORD>( y ) ) + "-" + Pad2( static_cast<QWORD>( m ) ) + "-" + Pad2( static_cast<QWORD>( d ) ) + " "
		+ Pad2( nRest / 3600 ) + ":" + Pad2( nRest / 60 % 60 ) + ":" + Pad2( nRest % 60 ) + " UTC";
}

void CMOVParser::Box_crtt( int hti, CBoxReader& r ) 
// also 'mdft'
{
	BYTE v; DWORD f;
	DecodeFullBoxHeader( hti, r, v, f );
	const QWORD n = r.U64(); // microseconds since 1904-01-01 00:00 UTC
	Value( hti, 2, m_fccBox == FCC('mdft') ? "ModificationTime" : "CreationTime", Num( n ) + " us (" + Date1904Text( n / 1000000u ) + ")" );
}

void CMOVParser::Box_cclv( int hti, CBoxReader& r ) 
// layout as in libheif (flags byte as in the H.265 content colour volume SEI)
{
	const BYTE nFlags = r.U8();
	Value( hti, 3, "Flags", Num( (DWORD)nFlags ) );
	if ( nFlags & 0x20 ) {
		for ( int c = 0; c < 3; ++c ) {
			const int x = static_cast<int>( r.U32() ), y = static_cast<int>( r.U32() );
			Value( hti, 2, "Primary #" + Num( (DWORD)c ) + " (x,y)", Fixed( x * 0.00002, 5 ) + "," + Fixed( y * 0.00002, 5 ) );
		}
	}
	if ( nFlags & 0x10 )
		Value( hti, 2, "MinLuminance", Fixed( r.U32() * 0.0000001, 7 ) + " cd/m2" );
	if ( nFlags & 0x08 )
		Value( hti, 2, "MaxLuminance", Fixed( r.U32() * 0.0000001, 4 ) + " cd/m2" );
	if ( nFlags & 0x04 )
		Value( hti, 2, "AvgLuminance", Fixed( r.U32() * 0.0000001, 4 ) + " cd/m2" );
}

void CMOVParser::Box_udes( int hti, CBoxReader& r ) 
{
	BYTE v; DWORD f;
	DecodeFullBoxHeader( hti, r, v, f );
	static constexpr const char* sNames[] = { "Language", "Name", "Description", "Tags" };
	for ( const char* sName : sNames )
		Value( hti, 2, sName, "\"" + OneLine( Utf8( r.CString() ), 256 ) + "\"" );
}

void CMOVParser::Box_altt( int hti, CBoxReader& r ) 
{
	BYTE v; DWORD f;
	DecodeFullBoxHeader( hti, r, v, f );
	Value( hti, 2, "AltText", "\"" + OneLine( Utf8( r.CString() ), 256 ) + "\"" );
	Value( hti, 2, "Language", "\"" + OneLine( Utf8( r.CString() ), 256 ) + "\"" );
}

void CMOVParser::Box_iscl( int hti, CBoxReader& r ) 
{
	BYTE v; DWORD f;
	DecodeFullBoxHeader( hti, r, v, f );
	const WORD wn = r.U16(), wd = r.U16(), hn = r.U16(), hd = r.U16();
	Value( hti, 2, "TargetWidth", Num( (DWORD)wn ) + "/" + Num( (DWORD)wd ) + " of the input width" );
	Value( hti, 2, "TargetHeight", Num( (DWORD)hn ) + "/" + Num( (DWORD)hd ) + " of the input height" );
	if ( !r.Overrun() && (wd == 0 || hd == 0) )
		OSNodeCreateAlert( hti, MOV_WARNING, "Denominator 0!" );
}

void CMOVParser::Box_tols( int hti, CBoxReader& r ) 
{
	BYTE v; DWORD f;
	DecodeFullBoxHeader( hti, r, v, f );
	Value( hti, 2, "TargetOlsIndex", Num( (DWORD)r.U16() ) );
}

// one line description for HEIF / AVIF files, empty for other files
std::string CMOVParser::ImageFileKind() const
{
	const FOURCC b = m_fccMajorBrand;
	if ( b == FCC('crx ') )
		return "a Canon CR3 raw image file";
	bool bSeq = false;
	if ( b == FCC('hevc') || b == FCC('hevx') || b == FCC('hevm') || b == FCC('hevs') || b == FCC('msf1') || b == FCC('avis') || b == FCC('avio')
		|| b == FCC('avcs') || b == FCC('jpgs') || b == FCC('vvis') )
		bSeq = true;
	else if ( !(b == FCC('heic') || b == FCC('heix') || b == FCC('heim') || b == FCC('heis') || b == FCC('mif1') || b == FCC('mif2') || b == FCC('avif')
		|| b == FCC('avci') || b == FCC('jpeg') || b == FCC('vvic')) )
		return std::string();
	// codec: primary item (first tile of a grid), else the first video track
	FOURCC fccCodec = m_fccPrimaryCodec;
	const bool bGrid = m_bPrimaryGrid;
	if ( bSeq || !fccCodec )
		for ( const auto& t : m_vTracks )
			if ( t.fccHandler == FCC('pict') || t.fccHandler == FCC('vide') ) {
				fccCodec = t.fccFormat;
				break;
			}
	const char* sCodec = fccCodec == FCC('hvc1') || fccCodec == FCC('hev1') ? "HEVC" : fccCodec == FCC('av01') ? "AV1"
		: fccCodec == FCC('avc1') || fccCodec == FCC('avc3') ? "AVC" : fccCodec == FCC('jpeg') || fccCodec == FCC('mjpg') ? "JPEG"
		: fccCodec == FCC('vvc1') || fccCodec == FCC('vvi1') ? "VVC" : fccCodec == FCC('lhv1') ? "L-HEVC" : fccCodec == FCC('j2k1') ? "JPEG 2000"
		: fccCodec == FCC('unci') || fccCodec == FCC('uncv') ? "uncompressed" : fccCodec == FCC('evc1') ? "EVC" : nullptr;
	const bool bAvif = fccCodec == FCC('av01') || b == FCC('avif') || b == FCC('avis') || b == FCC('avio');
	std::string s = bAvif ? "an AVIF image" : "a HEIF image";
	s += bSeq ? " sequence file" : " file";
	if ( (sCodec && !bAvif) || bGrid )
		s += " (" + (sCodec && !bAvif ? std::string( sCodec ) + (bGrid ? ", " : "") : std::string()) + (bGrid ? "grid" : "") + ")";
	return s;
}
// =========================================================================================================================
// QuickTime sound decompression parameters, Apple spatial video / Google spherical video, timecode media information,
// Smooth Streaming and further sample entry extensions

// 'wave' (siDecompressionParam) normally holds atoms ('frma', 'enda', 'esds', the codec atom, a terminator), for some codecs
// (ALAC, iLBC) it is the raw codec configuration without any atom header.
void CMOVParser::Box_wave( int hti, CBoxReader& r )
{
	const BYTE* p = r.Data();
	const DWORD n = r.Remaining();
	bool bAtoms = n < 8 ? (n == 0 || AllZero( p, n )) : false;
	if ( n >= 8 ) {
		const DWORD nFirst = MovBE32( p );
		FOURCC fcc;
		memcpy( &fcc, p + 4, sizeof( fcc ) );
		bAtoms = (nFirst >= 8 && nFirst <= n && IsTextFcc( fcc )) || (nFirst == 8 && fcc == 0);
	}
	if ( bAtoms ) {
		DecodeChildBoxes( hti, r );
		return;
	}
	if ( m_fccSampleEntry == FCC('alac') && n >= 24 ) { // ALACSpecificConfig
		OSNodeCreateValue( hti, 3, "ALAC configuration without 'alac' atom header" );
		CBoxReader c = r.Sub( 24 );
		Box_alac( hti, c );
	}
	else {
		HexValue( hti, 3, "Codec Specific Data (no atoms)", r, r.Remaining() );
		return;
	}
	if ( r.Remaining() > 0 && AllZero( r.Data(), r.Remaining() ) ) {
		Value( hti, 3, "Padding", Num( r.Remaining() ) + " zero bytes" );
		r.Skip( r.Remaining() );
	}
}

void CMOVParser::Box_lhvC( int hti, CBoxReader& r ) 
// ISO/IEC 14496-15 L-HEVC decoder configuration (MV-HEVC, SHVC)
{
	EmitCodecOutput( hti, DecodeH26xConfigRecord( r, 2 ) );
}

void CMOVParser::Box_stri( int hti, CBoxReader& r ) 
{
	BYTE v; DWORD f;
	DecodeFullBoxHeader( hti, r, v, f );
	const BYTE b = r.U8();
	std::string s = Hex( b, 2 );
	if ( b & 1 ) s += " left eye";
	if ( b & 2 ) s += " right eye";
	if ( b & 4 ) s += " additional views";
	if ( b & 8 ) s += " eye views reversed";
	Value( hti, 2, "StereoViews", s );
}

void CMOVParser::Box_hero( int hti, CBoxReader& r ) 
{
	BYTE v; DWORD f;
	DecodeFullBoxHeader( hti, r, v, f );
	const BYTE b = r.U8();
	Value( hti, 2, "HeroEye", Num( b ) + (b == 0 ? " (none)" : b == 1 ? " (left)" : b == 2 ? " (right)" : "") );
}

void CMOVParser::Box_blin( int hti, CBoxReader& r ) 
{
	BYTE v; DWORD f;
	DecodeFullBoxHeader( hti, r, v, f );
	const DWORD n = r.U32();
	Value( hti, 2, "Baseline", Num( n ) + " micrometers (" + Fixed( n / 1000.0, 3 ) + " mm)" );
}

void CMOVParser::Box_dadj( int hti, CBoxReader& r ) 
{
	BYTE v; DWORD f;
	DecodeFullBoxHeader( hti, r, v, f );
	const long n = r.S32();
	Value( hti, 2, "HorizontalDisparityAdjustment", Num( n ) + " (" + Fixed( n / 100.0, 2 ) + " % of the image width)" );
}

void CMOVParser::Box_fcctype( int hti, CBoxReader& r ) 
// 'prji', 'pkin'
{
	BYTE v; DWORD f;
	DecodeFullBoxHeader( hti, r, v, f );
	const FOURCC fcc = r.Fcc();
	const char* s = fcc == FCC('rect') ? " (rectilinear)" : fcc == FCC('equi') ? " (equirectangular)" : fcc == FCC('hequ') ? " (half equirectangular)"
		: fcc == FCC('fish') ? " (fisheye)" : fcc == FCC('prim') ? " (parametric immersive)" : fcc == FCC('side') ? " (side by side)"
		: fcc == FCC('over') ? " (over under)" : "";
	Value( hti, 2, m_fccBox == FCC('pkin') ? "PackingKind" : "ProjectionKind", FCCToString( fcc ) + s );
}

void CMOVParser::Box_hfov( int hti, CBoxReader& r ) 
{
	const DWORD n = r.U32();
	Value( hti, 2, "HorizontalFieldOfView", Fixed( n / 1000.0, 3 ) + " degrees" );
}

void CMOVParser::Box_st3d( int hti, CBoxReader& r ) 
// Google spherical video V2
{
	BYTE v; DWORD f;
	DecodeFullBoxHeader( hti, r, v, f );
	static constexpr const char* sModes[] = { "mono", "top-bottom", "left-right", "stereo custom", "right-left" };
	const BYTE b = r.U8();
	Value( hti, 2, "StereoMode", Num( b ) + (b < 5 ? " (" + std::string( sModes[b] ) + ")" : std::string()) );
}

void CMOVParser::Box_svhd( int hti, CBoxReader& r ) 
{
	BYTE v; DWORD f;
	DecodeFullBoxHeader( hti, r, v, f );
	Value( hti, 2, "MetadataSource", "\"" + Utf8( r.CString() ) + "\"" );
}

void CMOVParser::Box_prhd( int hti, CBoxReader& r ) 
{
	BYTE v; DWORD f;
	DecodeFullBoxHeader( hti, r, v, f );
	const long nYaw = r.S32(), nPitch = r.S32(), nRoll = r.S32();
	Value( hti, 2, "Yaw/Pitch/Roll (degrees)", Fixed( nYaw / 65536.0, 3 ) + "/" + Fixed( nPitch / 65536.0, 3 ) + "/" + Fixed( nRoll / 65536.0, 3 ) );
}

void CMOVParser::Box_equi( int hti, CBoxReader& r ) 
{
	BYTE v; DWORD f;
	DecodeFullBoxHeader( hti, r, v, f );
	const DWORD t = r.U32(), b = r.U32(), l = r.U32(), rr = r.U32();
	Value( hti, 2, "Bounds (top/bottom/left/right, 0.32 fixed)", Num( t ) + "/" + Num( b ) + "/" + Num( l ) + "/" + Num( rr ) );
}

void CMOVParser::Box_cbmp( int hti, CBoxReader& r ) 
{
	BYTE v; DWORD f;
	DecodeFullBoxHeader( hti, r, v, f );
	Value( hti, 2, "Layout", Num( r.U32() ) );
	Value( hti, 2, "Padding", Num( r.U32() ) );
}

void CMOVParser::Box_taic( int hti, CBoxReader& r ) 
// ISO/IEC 23001-17 TAI clock information
{
	BYTE v; DWORD f;
	DecodeFullBoxHeader( hti, r, v, f );
	const QWORD nUncertainty = r.U64();
	Value( hti, 2, "TimeUncertainty", nUncertainty == ~0ULL ? std::string( "unknown" ) : Num( nUncertainty ) + " ns" );
	Value( hti, 2, "ClockResolution", Num( r.U32() ) + " ns" );
	const long nDrift = r.S32();
	Value( hti, 2, "ClockDriftRate", nDrift == 0x7fffffff ? std::string( "unknown" ) : Num( nDrift ) + " ppt" );
	const BYTE nType = static_cast<BYTE>( r.U8() >> 6 );
	Value( hti, 2, "ClockType", Num( nType ) + (nType == 0 ? " (unknown)" : nType == 1 ? " (not synchronized to TAI)" : nType == 2 ? " (synchronized to TAI)" : " (reserved)") );
}

void CMOVParser::Box_wfex( int hti, CBoxReader& r ) 
// little endian WAVEFORMATEX
{
	const BYTE* p = r.Bytes( 18 );
	if ( !p )
		return;
	const WORD nTag = static_cast<WORD>( p[0] | p[1] << 8 );
	const char* sTag = codec::WaveFormatTagName( nTag ); // shared table (CodecNames.h)
	Value( hti, 2, "FormatTag", Hex( nTag, 4 ) + (sTag ? " (" + std::string( sTag ) + ")" : std::string()) );
	Value( hti, 2, "Channels", Num( (DWORD)(p[2] | p[3] << 8) ) );
	Value( hti, 2, "SamplesPerSec", Num( MovLE32( p + 4 ) ) );
	Value( hti, 3, "AvgBytesPerSec", Num( MovLE32( p + 8 ) ) );
	Value( hti, 3, "BlockAlign", Num( (DWORD)(p[12] | p[13] << 8) ) );
	Value( hti, 2, "BitsPerSample", Num( (DWORD)(p[14] | p[15] << 8) ) );
	const DWORD nExtra = (DWORD)(p[16] | p[17] << 8);
	Value( hti, 3, "ExtraSize", Num( nExtra ) );
	if ( nExtra > 0 )
		HexValue( hti, 3, "ExtraData", r, std::min( nExtra, r.Remaining() ) );
}

void CMOVParser::Box_dvc1( int hti, CBoxReader& r ) // SMPTE RP 2025 VC-1 decoder specific structure
{
	const std::span<const BYTE> s( r.Data(), r.Remaining() );
	if ( s.size() > 7 )
		StoreVideoConfig( s.subspan( 7 ) );
	codec::CCodecOutput out;
	codec::DecodeDvc1( s, out );
	r.Skip( r.Remaining() );
	EmitCodecOutput( hti, out );
}

void CMOVParser::Box_elst( int hti, CBoxReader& r ) // only shown, the values of the 'trak' edit list are recorded by PeekAtom()
{
	BYTE v; DWORD f;
	DecodeFullBoxHeader( hti, r, v, f );
	const DWORD nCount = r.U32();
	Value( hti, 3, "EntryCount", Num( nCount ) );
	for ( DWORD i = 0; i < nCount && !r.Overrun(); ++i ) {
		const QWORD nDuration = v == 1 ? r.U64() : (QWORD)r.U32();
		const long long nMediaTime = v == 1 ? r.S64() : (long long)r.S32();
		const DWORD nRate = r.U32();
		if ( !r.Overrun() && ShowEntry( i ) )
			OSNodeCreateValue( hti, "Edit #" + Num( i + 1 ) + ": duration " + Num( nDuration ) + ", media time " + Num( nMediaTime )
				+ (nMediaTime == -1 ? " (empty edit)" : "") + ", rate " + Fixed16_16( nRate ) );
	}
	MoreEntries( hti, Settings.nTraceIdx1Entries, nCount );
}

void CMOVParser::Box_trep( int hti, CBoxReader& r )
{
	BYTE v; DWORD f;
	DecodeFullBoxHeader( hti, r, v, f );
	Value( hti, 2, "TrackID", Num( r.U32() ) );
	DecodeChildBoxes( hti, r );
}

void CMOVParser::Box_ID32( int hti, CBoxReader& r ) 
{
	BYTE v; DWORD f;
	DecodeFullBoxHeader( hti, r, v, f );
	const WORD nLang = r.U16();
	std::string sLang;
	for ( int i = 2; i >= 0; --i )
		sLang += static_cast<char>( ((nLang >> (5 * i)) & 0x1f) + 0x60 );
	Value( hti, 3, "Language", sLang );
	const BYTE* p = r.Data();
	if ( r.Remaining() >= 10 && p[0] == 'I' && p[1] == 'D' && p[2] == '3' ) {
		const DWORD nSize = (DWORD)(p[6] & 0x7f) << 21 | (DWORD)(p[7] & 0x7f) << 14 | (DWORD)(p[8] & 0x7f) << 7 | (DWORD)(p[9] & 0x7f);
		Value( hti, 2, "ID3 Tag", "version 2." + Num( p[3] ) + "." + Num( p[4] ) + ", flags " + Hex( p[5], 2 ) + ", size " + Num( nSize ) );
	}
	HexValue( hti, 3, "ID3v2 Data", r, r.Remaining() );
}

void CMOVParser::Box_elng( int hti, CBoxReader& r ) 
{
	BYTE v; DWORD f;
	DecodeFullBoxHeader( hti, r, v, f );
	Value( hti, 2, "ExtendedLanguage", "\"" + Utf8( r.CString() ) + "\"" );
}

void CMOVParser::Box_tcmi( int hti, CBoxReader& r ) 
// QuickTime timecode media information
{
	BYTE v; DWORD f;
	DecodeFullBoxHeader( hti, r, v, f );
	const WORD nFont = r.U16(), nFace = r.U16(), nSize = r.U16();
	r.Skip( 2 ); // reserved
	Value( hti, 3, "TextFont/Face/Size", Num( nFont ) + "/" + Hex( nFace, 4 ) + "/" + Num( nSize ) );
	const WORD r1 = r.U16(), g1 = r.U16(), b1 = r.U16(), r2 = r.U16(), g2 = r.U16(), b2 = r.U16();
	Value( hti, 3, "TextColor/BackgroundColor (RGB)", Hex( r1, 4 ) + "," + Hex( g1, 4 ) + "," + Hex( b1, 4 ) + " / " + Hex( r2, 4 ) + "," + Hex( g2, 4 ) + "," + Hex( b2, 4 ) );
	if ( r.Remaining() > 0 ) {
		const BYTE nLen = r.U8();
		Value( hti, 3, "FontName", "\"" + Utf8( r.String( std::min<DWORD>( nLen, r.Remaining() ) ) ) + "\"" );
	}
}

// =========================================================================================================================
// QuickTime atoms (QTFF, MoviesFormat.h)

static std::string DataRefTypeText( FOURCC fcc )
{
	const char* s = fcc == FCC('alis') ? "Mac OS file alias" : fcc == FCC('rsrc') ? "Mac OS file alias with resource" : fcc == FCC('url ') ? "URL" : fcc == FCC('urn ') ? "URN" : nullptr;
	return FccText( fcc ) + (s ? " (" + std::string( s ) + ")" : std::string());
}

void CMOVParser::DataReference( int hti, FOURCC fccType, DWORD nFlags, CBoxReader& r ) const
{
	if ( fccType == FCC('url ') || fccType == FCC('urn ') ) {
		if ( r.Remaining() > 0 )
			Value( hti, 2, fccType == FCC('url ') ? "URL" : "URN", "\"" + Utf8( r.CString() ) + "\"" );
		if ( r.Remaining() > 0 && fccType == FCC('urn ') )
			Value( hti, 2, "URL", "\"" + Utf8( r.CString() ) + "\"" );
	}
	else if ( r.Remaining() > 0 )
		HexValue( hti, 3, "Data", r, r.Remaining() );
	else if ( (nFlags & 1) == 0 )
		OSNodeCreateAlert( hti, MOV_WARNING, "Data Reference without Data!" );
}

void CMOVParser::Box_dref( int hti, CBoxReader& r ) // in 'mdra', the 'dref' in 'dinf' is dumped by ReadDinfChunk()
{
	FOURCC fccType = 0;
	if ( r.Has( 4 ) )
		memcpy( &fccType, r.Data(), sizeof( fccType ) );
	if ( fccType == FCC('alis') || fccType == FCC('rsrc') || fccType == FCC('url ') ) { // one reference without entry header
		Value( hti, 2, "ReferenceType", DataRefTypeText( r.Fcc() ) );
		BYTE v; DWORD f;
		DecodeFullBoxHeader( hti, r, v, f );
		DataReference( hti, fccType, f, r );
		return;
	}
	BYTE v; DWORD f;
	DecodeFullBoxHeader( hti, r, v, f );
	const DWORD nCount = r.U32();
	Value( hti, 3, "EntryCount", Num( nCount ) );
	for ( DWORD i = 0; i < nCount && r.Remaining() >= 12; ++i ) {
		const QWORD nPos = r.FilePos();
		const DWORD nSize = r.U32();
		const FOURCC fcc = r.Fcc();
		if ( nSize < 12 || nSize - 8 > r.Remaining() ) {
			OSNodeCreateAlert( hti, MOV_ERROR, "Invalid Box Size " + Num( nSize ) + " for " + FccText( fcc ) + "!" );
			break;
		}
		CBoxReader e = r.Sub( nSize - 8 );
		const int h = OSNodeCreate( hti, nPos, "Data Reference: " + DataRefTypeText( fcc ), FccText( fcc ), (QWORD)nSize );
		DecodeFullBoxHeader( h, e, v, f );
		DataReference( h, fcc, f, e );
	}
}

void CMOVParser::Box_rdrf( int hti, CBoxReader& r )
{
	const DWORD nFlags = r.U32();
	Value( hti, 2, "Flags", Hex( nFlags, 8 ) + ((nFlags & 1) ? " (movie is in this file)" : "") );
	const FOURCC fccType = r.Fcc();
	Value( hti, 2, "ReferenceType", DataRefTypeText( fccType ) );
	const DWORD nSize = r.U32();
	Value( hti, 3, "DataSize", Num( nSize ) );
	CBoxReader d = r.Sub( nSize );
	DataReference( hti, fccType, nFlags, d );
}

void CMOVParser::Box_rmqu( int hti, CBoxReader& r )
{
	Value( hti, 2, "Quality", Num( r.U32() ) + " (the movie with the highest value is preferred)" );
}

void CMOVParser::Box_rmcs( int hti, CBoxReader& r )
{
	Value( hti, 3, "Flags", Hex( r.U32(), 8 ) );
	Value( hti, 2, "CPUSpeed", Num( r.U16() ) + " (100 slowest .. 500 fastest)" );
}

void CMOVParser::Box_rmvc( int hti, CBoxReader& r )
{
	Value( hti, 3, "Flags", Hex( r.U32(), 8 ) );
	Value( hti, 2, "SoftwarePackage", FccText( r.Fcc() ) );
	const DWORD n1 = r.U32(), n2 = r.U32();
	const WORD nCheck = r.U16();
	if ( nCheck == 1 )
		Value( hti, 2, "Check", "1 (version & " + Hex( n2, 8 ) + " == " + Hex( n1, 8 ) + ")" );
	else {
		Value( hti, 2, "Check", Num( nCheck ) + (nCheck == 0 ? " (minimum version " + Hex( n1, 8 ) + ")" : std::string( " (unknown), version " ) + Hex( n1, 8 )) );
		Value( hti, 3, "Mask", Hex( n2, 8 ) );
	}
}

void CMOVParser::Box_rmcd( int hti, CBoxReader& r )
{
	Value( hti, 3, "Flags", Hex( r.U32(), 8 ) );
	Value( hti, 2, "ComponentType", FccText( r.Fcc() ) );
	Value( hti, 2, "ComponentSubtype", FccText( r.Fcc() ) );
	const FOURCC fcc = r.Fcc();
	Value( hti, 2, "ComponentManufacturer", fcc ? FccText( fcc ) : "0 (any)" );
	Value( hti, 3, "ComponentFlags", Hex( r.U32(), 8 ) );
	Value( hti, 3, "ComponentFlagsMask", Hex( r.U32(), 8 ) );
	Value( hti, 2, "MinimumVersion", Hex( r.U32(), 8 ) );
}

void CMOVParser::Box_rmdr( int hti, CBoxReader& r )
{
	Value( hti, 3, "Flags", Hex( r.U32(), 8 ) );
	const DWORD nRate = r.U32(); // in hundreds of bits per second
	Value( hti, 2, "DataRate", Num( nRate ) + (nRate == 0x7fffffff ? std::string( " (no limit, LAN)" ) : " (" + Num( (QWORD)nRate * 100 ) + " bit/s)") );
}

void CMOVParser::Box_rmla( int hti, CBoxReader& r )
{
	Value( hti, 3, "Flags", Hex( r.U32(), 8 ) );
	const WORD nLanguage = r.U16();
	Value( hti, 2, "Language", Num( nLanguage ) + " (" + codec::QuickTimeLanguageName( nLanguage ) + ")" );
}

void CMOVParser::Box_rmag( int hti, CBoxReader& r )
{
	Value( hti, 3, "Flags", Hex( r.U32(), 8 ) );
	Value( hti, 2, "AlternateGroup", Num( r.U16() ) );
}

void CMOVParser::Box_dcom( int hti, CBoxReader& r )
{
	m_fccMovieCompression = r.Fcc();
	Value( hti, 2, "Compression", FccText( m_fccMovieCompression ) + (m_fccMovieCompression == FCC('zlib') ? " (Deflate)" : m_fccMovieCompression == FCC('adec') ? " (Apple Compression)" : "") );
}

void CMOVParser::Box_cmvd( int hti, CBoxReader& r )
{
	const DWORD nSize = r.U32();
	Value( hti, 2, "UncompressedSize", Num( nSize ) );
	const DWORD n = r.Remaining();
	const BYTE* p = r.Bytes( n );
	if ( m_bCompressedMovie ) {
		OSNodeCreateAlert( hti, MOV_ERROR, "Compressed Movie inside a Compressed Movie, not decoded!" );
		return;
	}
	if ( m_fccMovieCompression != FCC('zlib') ) {
		OSNodeCreateAlert( hti, MOV_WARNING, "Compression " + FccText( m_fccMovieCompression ) + " not supported, not decoded!" );
		return;
	}
	std::vector<BYTE> v;
	const bool bOk = CInflate::Zlib( p, n, MAX_DECODE_BOX_SIZE, v );
	if ( !bOk )
		OSNodeCreateAlert( hti, MOV_ERROR, "Compressed Data damaged, " + Num( (QWORD)v.size() ) + " bytes decompressed!" );
	else if ( v.size() != nSize )
		OSNodeCreateAlert( hti, MOV_WARNING, "Uncompressed Size is " + Num( (QWORD)v.size() ) + ", not " + Num( nSize ) + "!" );
	if ( v.size() < 8 || memcmp( v.data() + 4, "moov", 4 ) != 0 ) {
		OSNodeCreateAlert( hti, MOV_ERROR, "Decompressed Data is no 'moov' Atom!" );
		return;
	}
	const DWORD nMovie = MovBE32( v.data() );
	if ( nMovie != v.size() )
		OSNodeCreateAlert( hti, MOV_WARNING, "Atom Size " + Num( nMovie ) + " differs from the decompressed size " + Num( (QWORD)v.size() ) + "!" );
	const int h = OSNodeCreate( hti, 0, "Movie (decompressed, positions are relative to its start)", FCC('moov'), v.size() );
	m_bCompressedMovie = true;
	ReadFromMemory( v.data(), v.size() );
	ReadSeek( 8 );
	if ( !ReadMoovChunk( h, static_cast<DWORD>( std::min<size_t>( std::max<DWORD>( nMovie, 8 ), v.size() ) ) - 8 ) )
		OSNodeCreateAlert( h, MOV_ERROR, "Decompressed Movie damaged!" );
	ReadFromFile();
	m_bCompressedMovie = false;
}

void CMOVParser::Box_crgn( int hti, CBoxReader& r )
{
	const WORD nSize = r.U16();
	Value( hti, 3, "RegionSize", Num( nSize ) );
	const short nTop = r.S16(), nLeft = r.S16(), nBottom = r.S16(), nRight = r.S16();
	Value( hti, 2, "Boundary", "left " + Num( nLeft ) + ", top " + Num( nTop ) + ", right " + Num( nRight ) + ", bottom " + Num( nBottom ) );
	if ( r.Remaining() > 0 )
		HexValue( hti, 3, "RegionData", r, r.Remaining() );
}

void CMOVParser::Box_kmat( int hti, CBoxReader& r )
{
	BYTE v; DWORD f;
	DecodeFullBoxHeader( hti, r, v, f );
	HexValue( hti, 3, "MatteImageDescriptionAndData", r, r.Remaining() );
}

void CMOVParser::Box_load( int hti, CBoxReader& r )
{
	Value( hti, 2, "PreloadStartTime", Num( r.U32() ) );
	const DWORD nDuration = r.U32();
	Value( hti, 2, "PreloadDuration", nDuration == 0xffffffff ? "to the end of the track" : Num( nDuration ) );
	const DWORD nFlags = r.U32();
	Value( hti, 2, "PreloadFlags", Num( nFlags ) + (nFlags == 1 ? " (always)" : nFlags == 2 ? " (only if the track is enabled)" : "") );
	const DWORD nHints = r.U32();
	std::string s;
	for ( const auto& [nBit, sName] : { std::pair<DWORD, const char*>{ 0x4, "keep in buffer" }, { 0x100, "high quality" }, { 0x100000, "single field playback" }, { 0x4000000, "deinterlace fields" } } )
		if ( nHints & nBit )
			s += (s.empty() ? "" : ", ") + std::string( sName );
	Value( hti, 2, "DefaultHints", Hex( nHints, 8 ) + (s.empty() ? s : " (" + s + ")") );
}

void CMOVParser::Box_ctab( int hti, CBoxReader& r )
{
	Value( hti, 3, "Seed", Num( r.U32() ) );
	Value( hti, 3, "Flags", Hex( r.U16(), 4 ) );
	const DWORD nCount = (DWORD)r.U16() + 1; // stored: index of the last entry
	Value( hti, 2, "Colors", Num( nCount ) );
	for ( DWORD i = 0; i < nCount && !r.Overrun(); ++i ) {
		const WORD nIndex = r.U16(), nRed = r.U16(), nGreen = r.U16(), nBlue = r.U16();
		if ( !r.Overrun() && ShowEntry( i ) )
			OSNodeCreateValue( hti, "Color #" + Num( i ) + ": value " + Num( nIndex ) + ", RGB " + Hex( nRed, 4 ) + "," + Hex( nGreen, 4 ) + "," + Hex( nBlue, 4 ) );
	}
	MoreEntries( hti, Settings.nTraceIdx1Entries, nCount );
}

void CMOVParser::Box_tapt( int hti, CBoxReader& r ) // 'clef', 'prof', 'enof'
{
	BYTE v; DWORD f;
	DecodeFullBoxHeader( hti, r, v, f );
	const DWORD nWidth = r.U32(), nHeight = r.U32();
	Value( hti, 2, "Dimensions", Fixed16_16( nWidth ) + " x " + Fixed16_16( nHeight ) );
}

static const char* InputTypeName( DWORD n )
{
	static constexpr const char* s_a[] = { "?", "matrix", "clip", "volume", "audio balance", "graphics mode", "matrix object", "graphics mode object" };
	return n == 0x76696465 ? "image, 'vide'" : n < std::size( s_a ) ? s_a[n] : "?";
}

void CMOVParser::Box_imap( int hti, CBoxReader& r ) // QT atom containers: '\0\0in' with the children '\0\0ty' and 'obid'
{
	auto Header = [&]( CBoxReader& p, int h, QWORD& nPos, DWORD& nSize, FOURCC& fcc, DWORD nMin ) {
		nPos = p.FilePos();
		nSize = p.U32();
		fcc = p.Fcc();
		if ( nSize >= nMin && nSize - 8 <= p.Remaining() )
			return true;
		OSNodeCreateAlert( h, MOV_ERROR, "Invalid Atom Size " + Num( nSize ) + " for " + FccText( fcc ) + "!" );
		HexValue( h, 3, "Rest", p, p.Remaining() );
		return false;
	};
	auto Is = []( FOURCC fcc, char c1, char c2 ) { // the leading characters are zeros
		const BYTE* p = reinterpret_cast<const BYTE*>( &fcc );
		return p[0] == 0 && p[1] == 0 && p[2] == (BYTE)c1 && p[3] == (BYTE)c2;
	};
	QWORD nPos; DWORD nSize; FOURCC fcc;
	while ( r.Remaining() >= 8 && Header( r, hti, nPos, nSize, fcc, 8 ) ) {
		CBoxReader e = r.Sub( nSize - 8 );
		if ( !Is( fcc, 'i', 'n' ) ) {
			const int h = OSNodeCreate( hti, nPos, "??? Atom", FccText( fcc ), (QWORD)nSize );
			HexValue( h, 3, "Data", e, e.Remaining() );
			continue;
		}
		const int h = OSNodeCreate( hti, nPos, "Input", "'in'", (QWORD)nSize );
		Value( h, 2, "AtomID", Num( e.U32() ) );
		e.Skip( 2 ); // reserved
		const WORD nChildren = e.U16();
		Value( h, 3, "ChildCount", Num( nChildren ) );
		e.Skip( 4 ); // reserved
		while ( e.Remaining() >= 8 && Header( e, h, nPos, nSize, fcc, 8 ) ) {
			CBoxReader c = e.Sub( nSize - 8 );
			if ( Is( fcc, 't', 'y' ) && c.Remaining() == 4 ) {
				const DWORD n = c.U32();
				Value( h, 2, "InputType", Num( n ) + " (" + InputTypeName( n ) + ")" );
			}
			else if ( fcc == FCC('obid') && c.Remaining() == 4 )
				Value( h, 2, "ObjectID", Num( c.U32() ) );
			else
				HexValue( h, 3, "Atom " + FccText( fcc ), c, c.Remaining() );
		}
		if ( e.Overrun() )
			OSNodeCreateAlert( h, MOV_ERROR, "Atom too short, data missing!" );
	}
}

void CMOVParser::Box_hmhd( int hti, CBoxReader& r )
{
	BYTE v; DWORD f;
	DecodeFullBoxHeader( hti, r, v, f );
	Value( hti, 2, "MaxPDUSize", Num( r.U16() ) );
	Value( hti, 2, "AvgPDUSize", Num( r.U16() ) );
	Value( hti, 2, "MaxBitrate", Num( r.U32() ) );
	Value( hti, 2, "AvgBitrate", Num( r.U32() ) );
	Value( hti, 3, "Reserved", Num( r.U32() ) );
}

void CMOVParser::Box_xml( int hti, CBoxReader& r )
{
	BYTE v; DWORD f;
	DecodeFullBoxHeader( hti, r, v, f );
	DWORD n = r.Remaining();
	const BYTE* p = r.Bytes( n );
	while ( n > 0 && p[n - 1] == 0 ) // zero terminated string
		--n;
	XmlText( hti, "XML", p, n );
}

void CMOVParser::Box_bxml( int hti, CBoxReader& r )
{
	BYTE v; DWORD f;
	DecodeFullBoxHeader( hti, r, v, f );
	HexValue( hti, 3, "BinaryXML", r, r.Remaining() );
}

void CMOVParser::Box_ptv( int hti, CBoxReader& r ) // print to video (full screen mode)
{
	static constexpr const char* s_aSize[] = { "normal", "double", "half", "full screen", "current" };
	WORD nSize = r.U8(); // this field is little endian
	nSize = static_cast<WORD>( nSize | r.U8() << 8 );
	Value( hti, 2, "DisplaySize", Num( nSize ) + " (" + (nSize < std::size( s_aSize ) ? s_aSize[nSize] : "unknown") + ")" );
	Value( hti, 3, "Reserved1", Num( r.U16() ) );
	Value( hti, 3, "Reserved2", Num( r.U16() ) );
	const BYTE nSlideShow = r.U8(), nPlay = r.U8();
	Value( hti, 2, "SlideShow", Num( nSlideShow ) + (nSlideShow ? " (yes)" : " (no)") );
	Value( hti, 2, "PlayOnOpen", Num( nPlay ) + (nPlay ? " (yes)" : " (no)") );
}
