#include "Helper.h"
#include "CodecCommon.h"
#include <array>
#include <cmath>

namespace codec {

// -------------------------------------------------------------------------------------------------------------------------
// byte order

std::string FourCCToString( FOURCC fcc, bool bQuote )
{
	std::string s = bQuote ? "'" : "";
	for ( int i = 0; i < 4; ++i ) {
		const BYTE b = (BYTE)(fcc >> (8 * i));
		s += (b >= 0x20 && b < 0x7f) ? (char)b : '.';
	}
	if ( bQuote )
		s += '\'';
	return s;
}

// -------------------------------------------------------------------------------------------------------------------------
// bit reader

bool CBitReader::MoreRbspData() const
{
	if ( m_nPos >= m_nBits )
		return false;
	// the last 1 bit of the buffer is the rbsp_stop_one_bit
	QWORD nLast = m_nBits;
	while ( nLast > m_nPos ) {
		--nLast;
		if ( (m_p[(size_t)(nLast >> 3)] >> (7 - (nLast & 7))) & 1u )
			return nLast > m_nPos;
	}
	return false;
}

// -------------------------------------------------------------------------------------------------------------------------
// NAL units

size_t FindStartCode( const BYTE* p, size_t n, size_t nFrom )
{
	for ( size_t i = nFrom; i + 3 <= n; ++i ) {
		if ( p[i] == 0 && p[i + 1] == 0 && p[i + 2] == 1 )
			return i;
	}
	return n;
}

void NalToRbsp( const BYTE* p, size_t n, std::vector<BYTE>& v, size_t nMax )
{
	v.clear();
	v.reserve( std::min( n, nMax ) );
	DWORD nZeros = 0;
	for ( size_t i = 0; i < n && v.size() < nMax; ++i ) {
		if ( nZeros >= 2 && p[i] == 0x03 ) {
			nZeros = 0;
			continue;
		}
		v.push_back( p[i] );
		nZeros = (p[i] == 0) ? nZeros + 1 : 0;
	}
}

// -------------------------------------------------------------------------------------------------------------------------
// CRC

static constexpr std::array<BYTE, 256> MakeCrc8Table( BYTE nPoly )
{
	std::array<BYTE, 256> a{};
	for ( unsigned i = 0; i < 256; ++i ) {
		BYTE c = (BYTE)i;
		for ( int j = 0; j < 8; ++j )
			c = (BYTE)((c & 0x80) ? ((c << 1) ^ nPoly) : (c << 1));
		a[i] = c;
	}
	return a;
}
static constexpr std::array<WORD, 256> MakeCrc16MsbTable( WORD nPoly )
{
	std::array<WORD, 256> a{};
	for ( unsigned i = 0; i < 256; ++i ) {
		WORD c = (WORD)(i << 8);
		for ( int j = 0; j < 8; ++j )
			c = (WORD)((c & 0x8000) ? ((c << 1) ^ nPoly) : (c << 1));
		a[i] = c;
	}
	return a;
}
static constexpr std::array<WORD, 256> MakeCrc16LsbTable( WORD nPolyReflected )
{
	std::array<WORD, 256> a{};
	for ( unsigned i = 0; i < 256; ++i ) {
		WORD c = (WORD)i;
		for ( int j = 0; j < 8; ++j )
			c = (c & 1) ? (WORD)((c >> 1) ^ nPolyReflected) : (WORD)(c >> 1);
		a[i] = c;
	}
	return a;
}
static constexpr std::array<DWORD, 256> MakeCrc32MsbTable( DWORD nPoly )
{
	std::array<DWORD, 256> a{};
	for ( DWORD i = 0; i < 256; ++i ) {
		DWORD c = i << 24;
		for ( int j = 0; j < 8; ++j )
			c = (c & 0x80000000u) ? ((c << 1) ^ nPoly) : (c << 1);
		a[i] = c;
	}
	return a;
}
static constexpr std::array<DWORD, 256> MakeCrc32LsbTable( DWORD nPolyReflected )
{
	std::array<DWORD, 256> a{};
	for ( DWORD i = 0; i < 256; ++i ) {
		DWORD c = i;
		for ( int j = 0; j < 8; ++j )
			c = (c & 1) ? (nPolyReflected ^ (c >> 1)) : (c >> 1);
		a[i] = c;
	}
	return a;
}

static constexpr std::array<BYTE, 256> s_aCrc8 = MakeCrc8Table( 0x07 );
static constexpr std::array<WORD, 256> s_aCrc16 = MakeCrc16MsbTable( 0x8005 );
static constexpr std::array<WORD, 256> s_aCrc16Arc = MakeCrc16LsbTable( 0xA001 );
static constexpr std::array<DWORD, 256> s_aCrc32Msb = MakeCrc32MsbTable( 0x04C11DB7u );
static constexpr std::array<DWORD, 256> s_aCrc32Ieee = MakeCrc32LsbTable( 0xEDB88320u );

BYTE Crc8( const BYTE* p, size_t n, BYTE crc )
{
	for ( size_t i = 0; i < n; ++i )
		crc = s_aCrc8[(BYTE)(crc ^ p[i])];
	return crc;
}

WORD Crc16Update( WORD crc, BYTE b )
{
	return (WORD)((crc << 8) ^ s_aCrc16[((crc >> 8) ^ b) & 0xff]);
}

WORD Crc16( const BYTE* p, size_t n, WORD crc )
{
	for ( size_t i = 0; i < n; ++i )
		crc = Crc16Update( crc, p[i] );
	return crc;
}

WORD Crc16Bits( const BYTE* p, size_t nBits, WORD crc )
{
	for ( size_t i = 0; i < nBits; ++i ) {
		const bool bBit = ((p[i >> 3] >> (7 - (i & 7))) & 1) != 0;
		const bool bTop = (crc & 0x8000) != 0;
		crc = (WORD)(crc << 1);
		if ( bBit != bTop )
			crc ^= 0x8005;
	}
	return crc;
}

WORD Crc16Arc( const BYTE* p, size_t n, WORD crc )
{
	for ( size_t i = 0; i < n; ++i )
		crc = (WORD)((crc >> 8) ^ s_aCrc16Arc[(crc ^ p[i]) & 0xff]);
	return crc;
}

DWORD Crc32Msb( const BYTE* p, size_t n, DWORD crc )
{
	for ( size_t i = 0; i < n; ++i )
		crc = (crc << 8) ^ s_aCrc32Msb[((crc >> 24) ^ p[i]) & 0xff];
	return crc;
}

DWORD Crc32IeeeUpdate( DWORD crc, const BYTE* p, size_t n )
{
	for ( size_t i = 0; i < n; ++i )
		crc = s_aCrc32Ieee[(crc ^ p[i]) & 0xff] ^ (crc >> 8);
	return crc;
}

// -------------------------------------------------------------------------------------------------------------------------
// ISO/IEC 23091-2 colour tables

static constexpr const char* s_aColourPrimaries[] = {
	"reserved", "BT.709", "unspecified", "reserved", "BT.470M", "BT.470BG / BT.601 625", "SMPTE 170M / BT.601 525", "SMPTE 240M",
	"generic film", "BT.2020", "SMPTE ST 428-1 (XYZ)", "SMPTE RP 431-2 (DCI-P3)", "SMPTE EG 432-1 (Display P3)", nullptr, nullptr, nullptr,
	nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, "EBU Tech. 3213-E" };
static constexpr const char* s_aTransferCharacteristics[] = {
	"reserved", "BT.709", "unspecified", "reserved", "gamma 2.2 (BT.470M)", "gamma 2.8 (BT.470BG)", "SMPTE 170M", "SMPTE 240M",
	"linear", "log 100:1", "log 316:1", "IEC 61966-2-4", "BT.1361 extended colour gamut", "IEC 61966-2-1 (sRGB)", "BT.2020 10 bit", "BT.2020 12 bit",
	"SMPTE ST 2084 (PQ)", "SMPTE ST 428-1", "ARIB STD-B67 (HLG)" };
static constexpr const char* s_aMatrixCoefficients[] = {
	"Identity/GBR", "BT.709", "unspecified", "reserved", "US FCC 73.682", "BT.470BG", "SMPTE 170M", "SMPTE 240M",
	"YCoCg", "BT.2020 non-constant luminance", "BT.2020 constant luminance", "SMPTE ST 2085", "chroma-derived non-constant luminance",
	"chroma-derived constant luminance", "BT.2100 ICtCp" };
static constexpr const char* s_aChromaSampleLoc[] = { "left", "center", "top left", "top", "bottom left", "bottom" };
static constexpr const char* s_aVideoFormat[] = { "component", "PAL", "NTSC", "SECAM", "MAC", "unspecified" };
static_assert( std::size( s_aColourPrimaries ) == 23 && std::size( s_aTransferCharacteristics ) == 19 && std::size( s_aMatrixCoefficients ) == 15, "colour tables" );

template<size_t N> static const char* TableName( const char* const ( &a )[N], unsigned n ) { return n < N ? a[n] : nullptr; }
static std::string Named( unsigned n, const char* s ) { return ToString( n ) + (s ? " (" + std::string( s ) + ")" : std::string()); }

const char* ColourPrimariesName( unsigned n ) { return TableName( s_aColourPrimaries, n ); }
const char* TransferCharacteristicsName( unsigned n ) { return TableName( s_aTransferCharacteristics, n ); }
const char* MatrixCoefficientsName( unsigned n ) { return TableName( s_aMatrixCoefficients, n ); }
const char* ChromaSampleLocName( unsigned n ) { return TableName( s_aChromaSampleLoc, n ); }
const char* VideoFormatName( unsigned n ) { return TableName( s_aVideoFormat, n ); }
std::span<const char* const> ColourPrimariesTable() { return s_aColourPrimaries; }
std::span<const char* const> TransferCharacteristicsTable() { return s_aTransferCharacteristics; }
std::span<const char* const> MatrixCoefficientsTable() { return s_aMatrixCoefficients; }
std::string ColourPrimaries( unsigned n ) { return Named( n, ColourPrimariesName( n ) ); }
std::string TransferCharacteristics( unsigned n ) { return Named( n, TransferCharacteristicsName( n ) ); }
std::string MatrixCoefficients( unsigned n ) { return Named( n, MatrixCoefficientsName( n ) ); }
std::string ChromaSampleLoc( unsigned n ) { return Named( n, ChromaSampleLocName( n ) ); }

std::string ColourDescription( unsigned nPrimaries, unsigned nTransfer, unsigned nMatrix )
{
	return "colour primaries " + ColourPrimaries( nPrimaries ) + ", transfer " + TransferCharacteristics( nTransfer ) + ", matrix " + MatrixCoefficients( nMatrix );
}

// -------------------------------------------------------------------------------------------------------------------------
// aspect ratio, frame rate

bool AspectRatioIdcSar( unsigned nIdc, unsigned& nSarW, unsigned& nSarH )
{
	static constexpr BYTE s_aSar[16][2] = { { 1, 1 }, { 12, 11 }, { 10, 11 }, { 16, 11 }, { 40, 33 }, { 24, 11 }, { 20, 11 }, { 32, 11 },
		{ 80, 33 }, { 18, 11 }, { 15, 11 }, { 64, 33 }, { 160, 99 }, { 4, 3 }, { 3, 2 }, { 2, 1 } };
	if ( nIdc < 1 || nIdc > 16 )
		return false;
	nSarW = s_aSar[nIdc - 1][0];
	nSarH = s_aSar[nIdc - 1][1];
	return true;
}

std::string AspectRatioIdc( unsigned nIdc, unsigned nSarW, unsigned nSarH )
{
	std::string s = "aspect_ratio_idc " + ToString( nIdc );
	unsigned w = 0, h = 0;
	if ( AspectRatioIdcSar( nIdc, w, h ) )
		s += " (SAR " + ToString( w ) + ":" + ToString( h ) + ")";
	else if ( nIdc == 255 )
		s += " (Extended_SAR " + ToString( nSarW ) + ":" + ToString( nSarH ) + ")";
	else if ( nIdc == 0 )
		s += " (unspecified)";
	else
		s += " (reserved)";
	return s;
}

const char* Mpeg2AspectRatioName( unsigned nCode )
{
	static constexpr const char* s_a[] = { nullptr, "1:1 (square pixels)", "4:3", "16:9", "2.21:1" };
	return TableName( s_a, nCode );
}

const char* Mpeg1PelAspectRatioName( unsigned nCode )
{
	static constexpr const char* s_a[] = { nullptr, "1.0 (square pixels)", "0.6735", "0.7031 (16:9, 625 lines)", "0.7615", "0.8055",
		"0.8437 (16:9, 525 lines)", "0.8935", "0.9157 (4:3, 625 lines)", "0.9815", "1.0255", "1.0695", "1.0950 (4:3, 525 lines)",
		"1.1575", "1.2015" };
	return TableName( s_a, nCode );
}

bool Mpeg2FrameRate( unsigned nCode, DWORD& nNum, DWORD& nDen )
{
	static constexpr DWORD s_a[9][2] = { { 0, 0 }, { 24000, 1001 }, { 24, 1 }, { 25, 1 }, { 30000, 1001 }, { 30, 1 }, { 50, 1 }, { 60000, 1001 }, { 60, 1 } };
	if ( nCode < 1 || nCode > 8 )
		return false;
	nNum = s_a[nCode][0];
	nDen = s_a[nCode][1];
	return true;
}

void ReduceRatio( QWORD& a, QWORD& b )
{
	QWORD x = a, y = b;
	while ( y != 0 ) {
		const QWORD t = x % y;
		x = y;
		y = t;
	}
	if ( x > 1 ) {
		a /= x;
		b /= x;
	}
}

static std::string FormatFps( double f )
{
	std::stringstream s;
	s << std::fixed << std::setprecision( 3 ) << f;
	std::string r = s.str();
	while ( !r.empty() && r.back() == '0' )
		r.pop_back();
	if ( !r.empty() && r.back() == '.' )
		r.pop_back();
	return r;
}

std::string FormatFrameRate( QWORD nNum, QWORD nDen )
{
	if ( nDen == 0 )
		return "unknown";
	ReduceRatio( nNum, nDen );
	const std::string s = FormatFps( (double)nNum / (double)nDen );
	if ( nDen == 1 )
		return s;
	return s + " (" + ToString( nNum ) + "/" + ToString( nDen ) + ")";
}

std::string FormatFrameRate( double fFps )
{
	if ( !(fFps > 0.0) || !std::isfinite( fFps ) )
		return "unknown";
	return FormatFps( fFps );
}

std::string FormatAspect( DWORD nWidth, DWORD nHeight, DWORD nSarW, DWORD nSarH )
{
	std::string s = ToString( nWidth ) + "x" + ToString( nHeight );
	if ( nSarW == 0 || nSarH == 0 || nWidth == 0 || nHeight == 0 )
		return s;
	QWORD dw = (QWORD)nWidth * nSarW, dh = (QWORD)nHeight * nSarH;
	ReduceRatio( dw, dh );
	QWORD sw = nSarW, sh = nSarH;
	ReduceRatio( sw, sh );
	return s + " (SAR " + ToString( sw ) + ":" + ToString( sh ) + ", DAR " + ToString( dw ) + ":" + ToString( dh ) + ")";
}

// -------------------------------------------------------------------------------------------------------------------------
// result model

bool CCodecOutput::HasAlert( ESeverity eMin ) const
{
	for ( const auto& l : m_v )
		if ( l.eSeverity != ESeverity::None && l.eSeverity >= eMin )
			return true;
	return false;
}

} // namespace codec
