#pragma once

// =========================================================================================================================
// Shared codec module, part 1: common helpers (stage 1 of the codec module)
//
// Goal: every container parser (AVI, ASF, MKV, MOV/MP4, MPEG-PS/TS, FLV, Ogg, FLAC, RIFF WAV/W64/CAF/AIFF, RMF, MXF)
// shows every codec with the same depth, without duplicated decoders. The module is independent of CIOService/CParser:
// decoders work on memory buffers and write their result into a CCodecOutput; a parser emits that output below one of
// its nodes with CParser::EmitCodecOutput(). The module only depends on Helper.h (BYTE/WORD/DWORD/QWORD, std::string).
//
// Files
//   CodecCommon.h/.cpp  this file: byte order helpers, CBitReader (MSB first, exp-Golomb), CByteReader (bounds checked),
//                       NAL -> RBSP, start code search, CRC-8/16/32 variants, ISO/IEC 23091-2 colour tables (H.273),
//                       aspect ratio tables, frame rate formatting, result model (CCodecOutput)
//   CodecNames.h/.cpp   name tables: video FourCC (BITMAPINFOHEADER biCompression, AVI fccHandler, ASF, MKV V_MS/VFW),
//                       ISO base media sample entries, WAVE format tags, Matroska CodecIDs, MP4 ObjectTypeIndication
//
// Conventions for the stage 2-4 decoders (H.264/HEVC/VVC, AV1/VP9/MPEG-2/MPEG-4 Part 2/VC-1, audio)
//   - one header + cpp per codec family, e.g. CodecH26x.h/.cpp, CodecVideo.h/.cpp, CodecAudio.h/.cpp, all in namespace
//     codec, free functions:  bool codec::DecodeXxx( std::span<const BYTE> data, CCodecOutput& out, XxxInfo* pInfo = nullptr );
//     returning false if the data is not decodable (an alert has been added to out in that case).
//   - the Info structs carry the values the containers need for their plausibility checks (width/height, profile,
//     sample rate, channels, NAL length size, ...); the text goes into CCodecOutput only.
//   - never read past the buffer: use CBitReader/CByteReader and check Overrun(); no ASSERT on file data.
//   - verbosity: line level 1 = always shown (-v1), 2 = default (-v2), 3 = verbose (-v3), 4+ = debug.
//
// Result model
//   CCodecOutput is a flat list of lines; nDepth builds a tree (a line with depth d+1 is a child of the last line with
//   depth d). Value() adds a value line, Alert() an alert (severity INFO/WARNING/ERROR), Begin()/End() open and close a
//   child level whose head line is the given text:
//       CCodecOutput out;
//       out.Value( 2, "profile_idc: 100 (High)" );
//       out.Begin( 3, "VUI" ); out.Value( 3, "colour_primaries: 1 (BT.709)" ); out.End();
//       out.Alert( codec::ESeverity::Warning, "SPS truncated!" );
//       EmitCodecOutput( hti, out );        // CParser, see Parser.h
// =========================================================================================================================

#include "Helper.h"
#include <span>
#include <string_view>
#include <vector>

namespace codec {

// -------------------------------------------------------------------------------------------------------------------------
// byte order

constexpr WORD BE16( const BYTE* p ) { return (WORD)((p[0] << 8) | p[1]); }
constexpr DWORD BE24( const BYTE* p ) { return ((DWORD)p[0] << 16) | ((DWORD)p[1] << 8) | (DWORD)p[2]; }
constexpr DWORD BE32( const BYTE* p ) { return ((DWORD)p[0] << 24) | ((DWORD)p[1] << 16) | ((DWORD)p[2] << 8) | (DWORD)p[3]; }
constexpr QWORD BE64( const BYTE* p ) { return ((QWORD)BE32( p ) << 32) | BE32( p + 4 ); }
constexpr WORD LE16( const BYTE* p ) { return (WORD)(p[0] | (p[1] << 8)); }
constexpr DWORD LE24( const BYTE* p ) { return (DWORD)p[0] | ((DWORD)p[1] << 8) | ((DWORD)p[2] << 16); }
constexpr DWORD LE32( const BYTE* p ) { return (DWORD)p[0] | ((DWORD)p[1] << 8) | ((DWORD)p[2] << 16) | ((DWORD)p[3] << 24); }
constexpr QWORD LE64( const BYTE* p ) { return (QWORD)LE32( p ) | ((QWORD)LE32( p + 4 ) << 32); }

// FourCC as stored in memory (first character in the lowest byte), same value as FCC('abcd') of RIFFParser.h
constexpr FOURCC FourCC( const char( &s )[5] ) { return (DWORD)(BYTE)s[0] | ((DWORD)(BYTE)s[1] << 8) | ((DWORD)(BYTE)s[2] << 16) | ((DWORD)(BYTE)s[3] << 24); }
// 'abcd' with non printable characters as '.'; bQuote adds the apostrophes
std::string FourCCToString( FOURCC fcc, bool bQuote = true );

// -------------------------------------------------------------------------------------------------------------------------
// CBitReader: MSB first bit reader on a memory buffer. Never reads past the end: missing bits are read as 0 and set
// Overrun(). Replaces the former per parser readers (AVIBitReader, MPGBitReader, CMKVParser::CBitReader, CBitReaderMSB,
// CASFParser::CBitReader and the MOV CBitReader).

class CBitReader
{
public:
	CBitReader( const BYTE* p, size_t nBytes ) : m_p( p ), m_nBits( (QWORD)nBytes * 8 ) {}
	explicit CBitReader( std::span<const BYTE> s ) : CBitReader( s.data(), s.size() ) {}

	QWORD Get( int nBits ) // nBits <= 64
	{
		QWORD v = 0;
		for ( int i = 0; i < nBits; ++i ) {
			v <<= 1;
			if ( m_nPos >= m_nBits ) {
				m_bOverrun = true;
				continue;
			}
			v |= (QWORD)((m_p[(size_t)(m_nPos >> 3)] >> (7 - (m_nPos & 7))) & 1u);
			++m_nPos;
		}
		return v;
	}
	DWORD Bits( int nBits ) { return (DWORD)Get( nBits ); } // nBits <= 32
	QWORD Bits64( int nBits ) { return Get( nBits ); }
	bool Bit() { return Get( 1 ) != 0; }
	DWORD Peek( int nBits ) const { CBitReader r( *this ); return r.Bits( nBits ); }
	void Skip( QWORD nBits ) { m_nPos += nBits; if ( m_nPos > m_nBits ) { m_nPos = m_nBits; m_bOverrun = true; } }
	DWORD UE() // exp-Golomb ue(v), at most 31 leading zeros
	{
		int nZeros = 0;
		while ( Get( 1 ) == 0 ) {
			if ( m_bOverrun || ++nZeros > 31 ) {
				m_bOverrun = true;
				return 0;
			}
		}
		return (DWORD)((((QWORD)1) << nZeros) - 1 + Get( nZeros ));
	}
	int SE() { const DWORD k = UE(); return (k & 1) ? (int)((k + 1) / 2) : -(int)(k / 2); } // exp-Golomb se(v)
	void AlignByte() { Skip( (8 - (m_nPos & 7)) & 7 ); }
	bool IsByteAligned() const { return (m_nPos & 7) == 0; }
	bool MoreRbspData() const; // H.264/HEVC more_rbsp_data(): anything but the rbsp_stop_one_bit and alignment zeros left

	bool Overrun() const { return m_bOverrun; }
	QWORD BitPos() const { return m_nPos; }
	size_t BytePos() const { return (size_t)(m_nPos >> 3); }
	size_t BitsLeft() const { return (size_t)(m_nBits - m_nPos); }
private:
	const BYTE* m_p;
	QWORD m_nBits;
	QWORD m_nPos = 0;
	bool m_bOverrun = false;
};

// -------------------------------------------------------------------------------------------------------------------------
// CByteReader: byte aligned reader on a memory buffer with bounds check. Reading past the end returns 0, the position
// stays at the end and Overrun() is set.

class CByteReader
{
public:
	CByteReader( const BYTE* p, size_t n ) : m_p( p ), m_n( n ) {}
	explicit CByteReader( std::span<const BYTE> s ) : CByteReader( s.data(), s.size() ) {}

	BYTE U8() { return Has( 1 ) ? m_p[m_nPos++] : (BYTE)0; }
	WORD BE16() { return Has( 2 ) ? Adv( codec::BE16( m_p + m_nPos ), 2 ) : (WORD)0; }
	DWORD BE24() { return Has( 3 ) ? Adv( codec::BE24( m_p + m_nPos ), 3 ) : 0u; }
	DWORD BE32() { return Has( 4 ) ? Adv( codec::BE32( m_p + m_nPos ), 4 ) : 0u; }
	QWORD BE64() { return Has( 8 ) ? Adv( codec::BE64( m_p + m_nPos ), 8 ) : 0u; }
	WORD LE16() { return Has( 2 ) ? Adv( codec::LE16( m_p + m_nPos ), 2 ) : (WORD)0; }
	DWORD LE32() { return Has( 4 ) ? Adv( codec::LE32( m_p + m_nPos ), 4 ) : 0u; }
	QWORD LE64() { return Has( 8 ) ? Adv( codec::LE64( m_p + m_nPos ), 8 ) : 0u; }
	std::span<const BYTE> Bytes( size_t n ) { if ( !Has( n ) ) n = m_n - m_nPos; const std::span<const BYTE> s( m_p + m_nPos, n ); m_nPos += n; return s; }
	void Skip( size_t n ) { if ( !Has( n ) ) n = m_n - m_nPos; m_nPos += n; }

	size_t Pos() const { return m_nPos; }
	size_t Size() const { return m_n; }
	size_t Remaining() const { return m_n - m_nPos; }
	const BYTE* Data() const { return m_p + m_nPos; }
	bool Overrun() const { return m_bOverrun; }
private:
	bool Has( size_t n ) { if ( n <= m_n - m_nPos ) return true; m_nPos = m_n; m_bOverrun = true; return false; }
	template<typename T> T Adv( T t, size_t n ) { m_nPos += n; return t; }
	const BYTE* m_p;
	size_t m_n;
	size_t m_nPos = 0;
	bool m_bOverrun = false;
};

// -------------------------------------------------------------------------------------------------------------------------
// NAL units (H.264, HEVC, VVC, MPEG-2/4 start codes)

// position of the next start code prefix 00 00 01 at or after nFrom, n if there is none
size_t FindStartCode( const BYTE* p, size_t n, size_t nFrom );
// NAL unit payload without emulation prevention bytes (00 00 03 -> 00 00), at most nMax bytes
void NalToRbsp( const BYTE* p, size_t n, std::vector<BYTE>& v, size_t nMax = (size_t)-1 );

// -------------------------------------------------------------------------------------------------------------------------
// CRC variants used in the project (all table driven, tables built at compile time)

BYTE Crc8( const BYTE* p, size_t n, BYTE crc = 0 );                 // poly 0x07, MSB first: FLAC frame header (init 0)
WORD Crc16Update( WORD crc, BYTE b );                                // poly 0x8005, MSB first, no reflection
WORD Crc16( const BYTE* p, size_t n, WORD crc = 0 );                 // FLAC frame (init 0), AC-3/E-AC-3 (init 0)
WORD Crc16Bits( const BYTE* p, size_t nBits, WORD crc = 0xFFFF );    // same polynomial bit by bit: MPEG audio frame CRC
WORD Crc16Arc( const BYTE* p, size_t n, WORD crc = 0 );              // CRC-16/ARC (0x8005 reflected): LAME tag / music CRC
DWORD Crc32Msb( const BYTE* p, size_t n, DWORD crc );                // poly 0x04C11DB7, MSB first, no final xor
inline DWORD Crc32Mpeg2( const BYTE* p, size_t n ) { return Crc32Msb( p, n, 0xFFFFFFFFu ); } // MPEG-2 PSI sections, 0 over section incl. CRC_32
inline DWORD Crc32Ogg( const BYTE* p, size_t n ) { return Crc32Msb( p, n, 0 ); }             // Ogg page checksum
DWORD Crc32IeeeUpdate( DWORD crc, const BYTE* p, size_t n );         // reflected 0xEDB88320, caller does init/final xor
inline DWORD Crc32Ieee( const BYTE* p, size_t n ) { return ~Crc32IeeeUpdate( 0xFFFFFFFFu, p, n ); } // Matroska CRC-32, zip, PNG

// -------------------------------------------------------------------------------------------------------------------------
// ISO/IEC 23091-2 (ITU-T H.273) video code points, shared by H.264/HEVC/VVC VUI, AV1, VP9 (vpcC), MKV Colour, MOV colr nclx

const char* ColourPrimariesName( unsigned n );                    // nullptr if reserved/unknown
const char* TransferCharacteristicsName( unsigned n );
const char* MatrixCoefficientsName( unsigned n );
const char* ChromaSampleLocName( unsigned n );                    // chroma_sample_loc_type 0..5
const char* VideoFormatName( unsigned n );                        // H.264/HEVC video_format 0..5
std::span<const char* const> ColourPrimariesTable();             // index = code point, nullptr = reserved
std::span<const char* const> TransferCharacteristicsTable();
std::span<const char* const> MatrixCoefficientsTable();
// "n (name)", "n" if the name is unknown
std::string ColourPrimaries( unsigned n );
std::string TransferCharacteristics( unsigned n );
std::string MatrixCoefficients( unsigned n );
std::string ChromaSampleLoc( unsigned n );
// "primaries 1 (BT.709), transfer 1 (BT.709), matrix 1 (BT.709)"
std::string ColourDescription( unsigned nPrimaries, unsigned nTransfer, unsigned nMatrix );

// -------------------------------------------------------------------------------------------------------------------------
// aspect ratio, frame rate

// H.264/HEVC/VVC aspect_ratio_idc (Table E-1): SAR of idc 1..16, false for 0 (unspecified), 17..254 (reserved), 255 (Extended_SAR)
bool AspectRatioIdcSar( unsigned nIdc, unsigned& nSarW, unsigned& nSarH );
// "aspect_ratio_idc 1 (SAR 1:1)", for 255 the explicit sar_width:sar_height
std::string AspectRatioIdc( unsigned nIdc, unsigned nSarW = 0, unsigned nSarH = 0 );
// MPEG-1/2 video aspect_ratio_information / frame_rate_code
const char* Mpeg2AspectRatioName( unsigned nCode );              // 1: "1:1 (square pixels)", 2: "4:3", 3: "16:9", 4: "2.21:1"
const char* Mpeg1PelAspectRatioName( unsigned nCode );           // MPEG-1 pel_aspect_ratio 1..14
bool Mpeg2FrameRate( unsigned nCode, DWORD& nNum, DWORD& nDen );    // frame_rate_code 1..8
// "25", "29.97 (30000/1001)", "23.976 (24000/1001)"; nDen == 0 -> "unknown"
std::string FormatFrameRate( QWORD nNum, QWORD nDen );
std::string FormatFrameRate( double fFps );
// "1920x1080", "720x576 (SAR 16:15, DAR 4:3)"
std::string FormatAspect( DWORD nWidth, DWORD nHeight, DWORD nSarW, DWORD nSarH );
// reduces a:b by the greatest common divisor
void ReduceRatio( QWORD& a, QWORD& b );

// -------------------------------------------------------------------------------------------------------------------------
// result model

enum class ESeverity { None, Info, Warning, Error };

struct CCodecLine {
	int nLevel = 2;                        // verbosity needed to show the line (1..6)
	int nDepth = 0;                        // tree depth below the node the output is emitted to
	ESeverity eSeverity = ESeverity::None; // None: value line, else alert
	std::string sText;
};

class CCodecOutput
{
public:
	void Value( int nLevel, const std::string& s ) { m_v.push_back( { nLevel, m_nDepth, ESeverity::None, s } ); }
	void Alert( ESeverity e, const std::string& s ) { m_v.push_back( { 1, m_nDepth, e, s } ); }
	void Begin( int nLevel, const std::string& s ) { Value( nLevel, s ); ++m_nDepth; }
	void End() { if ( m_nDepth > 0 ) --m_nDepth; }
	bool Empty() const { return m_v.empty(); }
	void Clear() { m_v.clear(); m_nDepth = 0; }
	const std::vector<CCodecLine>& Lines() const { return m_v; }
	bool HasAlert( ESeverity eMin = ESeverity::Warning ) const;
private:
	std::vector<CCodecLine> m_v;
	int m_nDepth = 0;
};

} // namespace codec
