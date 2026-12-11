#include "Helper.h"
#include "CodecProVideo.h"
#include <algorithm>
#include <bit>
#include <cstring>
#include <map>

// Shared ProRes / VC-3 analysis, see CodecProVideo.h
// References: SMPTE RDD 36:2022 (Apple ProRes bitstream syntax and decoding process), SMPTE ST 2019-1:2016 (VC-3 picture
// compression and data stream format), Matroska codec mapping (V_PRORES: frames without frame size and 'icpf')

namespace codec {

static std::string Num( QWORD n ) { return ToString( n ); }
static void Append( std::string& s, const std::string& t, const char* sSep = ", " ) { if ( !t.empty() ) s += (s.empty() ? "" : sSep) + t; }

// -------------------------------------------------------------------------------------------------------------------------
// names

const char* ProResProfileName( FOURCC fcc )
{
	for ( int i = 0; i < 32; i += 8 ) // lower case (AVI biCompression)
		if ( ((fcc >> i) & 0xFF) >= 'A' && ((fcc >> i) & 0xFF) <= 'Z' )
			fcc += 0x20u << i;
	switch ( fcc ) {
	case FourCC( "apco" ): return "ProRes 422 Proxy";
	case FourCC( "apcs" ): return "ProRes 422 LT";
	case FourCC( "apcn" ): return "ProRes 422";
	case FourCC( "apch" ): return "ProRes 422 HQ";
	case FourCC( "ap4h" ): return "ProRes 4444";
	case FourCC( "ap4x" ): return "ProRes 4444 XQ";
	default: return nullptr;
	}
}

static bool ProRes4444( FOURCC fcc ) { const char* s = ProResProfileName( fcc ); return s && strstr( s, "4444" ) != nullptr; }

static const char* ProResFrameRate( unsigned n, QWORD& nNum, QWORD& nDen )
{
	static constexpr struct { const char* s; QWORD n, d; } s_a[] = { { "unknown", 0, 0 }, { "23.976", 24000, 1001 }, { "24", 24, 1 }, { "25", 25, 1 },
		{ "29.97", 30000, 1001 }, { "30", 30, 1 }, { "50", 50, 1 }, { "59.94", 60000, 1001 }, { "60", 60, 1 }, { "100", 100, 1 }, { "119.88", 120000, 1001 },
		{ "120", 120, 1 } };
	if ( n >= std::size( s_a ) ) {
		nNum = nDen = 0;
		return nullptr;
	}
	nNum = s_a[n].n;
	nDen = s_a[n].d;
	return s_a[n].s;
}

// VC-3 compression IDs of DNxHD: frame size in bytes (both fields), frame size, interlaced, bit depth (ST 2019-1 table)
struct Vc3Cid { DWORD nCid; DWORD nFrameSize; unsigned nW, nH; bool bInterlaced; unsigned nBits; bool b444; const char* sName; };
static const Vc3Cid* FindVc3Cid( DWORD n )
{
	static constexpr Vc3Cid s_a[] = {
		{ 1235, 917504, 1920, 1080, false, 10, false, "DNxHD 1080p 10 bit 220x/175x/185x/365x" },
		{ 1237, 606208, 1920, 1080, false, 8, false, "DNxHD 1080p 8 bit 115/120/145" },
		{ 1238, 917504, 1920, 1080, false, 8, false, "DNxHD 1080p 8 bit 175/185/220" },
		{ 1241, 917504, 1920, 1080, true, 10, false, "DNxHD 1080i 10 bit 185x/220x" },
		{ 1242, 606208, 1920, 1080, true, 8, false, "DNxHD 1080i 8 bit 120/145" },
		{ 1243, 917504, 1920, 1080, true, 8, false, "DNxHD 1080i 8 bit 185/220" },
		{ 1244, 606208, 1440, 1080, true, 8, false, "DNxHD 1080i 1440 8 bit 120/145" },
		{ 1250, 458752, 1280, 720, false, 10, false, "DNxHD 720p 10 bit 90x/180x/220x" },
		{ 1251, 458752, 1280, 720, false, 8, false, "DNxHD 720p 8 bit 90/180/220" },
		{ 1252, 303104, 1280, 720, false, 8, false, "DNxHD 720p 8 bit 60/75/110" },
		{ 1253, 188416, 1920, 1080, false, 8, false, "DNxHD 1080p 8 bit 36/45" },
		{ 1256, 1835008, 1920, 1080, false, 10, true, "DNxHD 1080p 4:4:4 10 bit 350x/440x" },
		{ 1258, 212992, 1280, 720, false, 8, false, "DNxHD 720p 8 bit 45/60" },
		{ 1259, 417792, 1440, 1080, false, 8, false, "DNxHD 1080p 1440 8 bit 63/85" },
		{ 1260, 835584, 1440, 1080, true, 8, false, "DNxHD 1080i 1440 8 bit 80/100" },
		// DNxHR: resolution independent, the frame size depends on the size
		{ 1270, 0, 0, 0, false, 0, true, "DNxHR 444" },
		{ 1271, 0, 0, 0, false, 0, false, "DNxHR HQX" },
		{ 1272, 0, 0, 0, false, 8, false, "DNxHR HQ" },
		{ 1273, 0, 0, 0, false, 8, false, "DNxHR SQ" },
		{ 1274, 0, 0, 0, false, 8, false, "DNxHR LB" },
	};
	for ( const Vc3Cid& c : s_a )
		if ( c.nCid == n )
			return &c;
	return nullptr;
}

std::string Vc3CidName( DWORD n )
{
	const Vc3Cid* c = FindVc3Cid( n );
	return c ? std::string( c->sName ) : "CID " + Num( n );
}

static std::string ColourText( unsigned nPrim, unsigned nTrans, unsigned nMatrix )
{
	auto Name = []( unsigned n, const char* s ) { return Num( n ) + (s ? " (" + std::string( s ) + ")" : std::string()); };
	return "primaries " + Name( nPrim, ColourPrimariesName( nPrim ) ) + ", transfer " + Name( nTrans, TransferCharacteristicsName( nTrans ) ) + ", matrix "
		+ Name( nMatrix, MatrixCoefficientsName( nMatrix ) );
}

// -------------------------------------------------------------------------------------------------------------------------
// ProRes (RDD 36, 5.1 frame, 5.2 picture)

struct ProResPicture {
	unsigned nHeaderSize = 0;              // picture_header_size (bytes)
	DWORD nSize = 0;                       // picture_size
	unsigned nDeclSlices = 0;              // deprecated_number_of_slices
	unsigned nLog2Slice = 0;               // log2_desired_slice_size_in_mb
	unsigned nSlices = 0;                  // number of slices from the picture size and the slice size
	bool bTable = false;                   // the slice table was in the data
	QWORD nSliceSum = 0;                   // sum of the slice sizes of the table
};

struct ProResFrame {
	bool bOk = false;                      // frame header decoded
	bool bIcpf = true;                     // frame size and 'icpf' present (Matroska stores the frame without them)
	DWORD nFrameSize = 0;                  // frame_size (bIcpf)
	unsigned nHeaderSize = 0, nVersion = 0;
	char sEncoder[5] = {};
	unsigned nW = 0, nH = 0, nChroma = 0, nInterlace = 0, nAspect = 0, nRate = 0, nPrim = 0, nTrans = 0, nMatrix = 0, nAlpha = 0;
	bool bLumaQm = false, bChromaQm = false;
	unsigned nPics = 0;                    // picture headers read (2 for interlaced frames)
	ProResPicture aPic[2];
	bool bPicsBeyond = false;              // a picture starts after the read data
	QWORD nPicEnd = 0;                     // end of the last picture (frame offset, with frame size and 'icpf')
};

static ProResFrame ParseProRes( const BYTE* p, size_t n )
{
	ProResFrame f;
	size_t o = 0;
	if ( n >= 8 && memcmp( p + 4, "icpf", 4 ) == 0 ) {
		f.nFrameSize = BE32( p );
		o = 8;
	} else
		f.bIcpf = false;
	if ( n < o + 20 )
		return f;
	const BYTE* h = p + o;
	f.nHeaderSize = BE16( h );
	f.nVersion = h[3];
	for ( int i = 0; i < 4; ++i )
		f.sEncoder[i] = (h[4 + i] >= 0x20 && h[4 + i] < 0x7f) ? (char)h[4 + i] : '.';
	f.nW = BE16( h + 8 );
	f.nH = BE16( h + 10 );
	f.nChroma = h[12] >> 6;
	f.nInterlace = (h[12] >> 2) & 3;
	f.nAspect = h[13] >> 4;
	f.nRate = h[13] & 15;
	f.nPrim = h[14];
	f.nTrans = h[15];
	f.nMatrix = h[16];
	f.nAlpha = h[17] & 15;
	f.bLumaQm = (h[19] & 2) != 0;
	f.bChromaQm = (h[19] & 1) != 0;
	f.bOk = true;
	// pictures: one, or two fields
	const unsigned nMbW = (f.nW + 15) / 16, nMbH = f.nInterlace ? (f.nH + 31) / 32 : (f.nH + 15) / 16;
	QWORD nPos = o + f.nHeaderSize; // data offset of the picture
	const unsigned nPics = f.nInterlace ? 2 : 1;
	for ( unsigned k = 0; k < nPics; ++k ) {
		if ( nPos + 8 > n ) {
			f.bPicsBeyond = true;
			break;
		}
		const BYTE* ph = p + nPos;
		ProResPicture& pic = f.aPic[k];
		pic.nHeaderSize = ph[0] >> 3;
		pic.nSize = BE32( ph + 1 );
		pic.nDeclSlices = BE16( ph + 5 );
		pic.nLog2Slice = ph[7] >> 4;
		if ( pic.nLog2Slice <= 3 ) {
			const unsigned nSliceMb = 1u << pic.nLog2Slice;
			pic.nSlices = ((nMbW >> pic.nLog2Slice) + (unsigned)std::popcount( nMbW & (nSliceMb - 1) )) * nMbH;
		}
		if ( pic.nHeaderSize >= 8 && pic.nSlices && nPos + pic.nHeaderSize + 2ull * pic.nSlices <= n ) {
			pic.bTable = true;
			const BYTE* t = ph + pic.nHeaderSize;
			for ( unsigned i = 0; i < pic.nSlices; ++i )
				pic.nSliceSum += BE16( t + 2 * i );
		}
		++f.nPics;
		nPos += pic.nSize ? pic.nSize : 8;
		f.nPicEnd = nPos + (f.bIcpf ? 0 : 8);
	}
	return f;
}

static std::string ProResText( const ProResFrame& f )
{
	if ( !f.bOk )
		return "ProRes frame header truncated";
	std::string s = "ProRes frame";
	if ( f.bIcpf )
		s += ", size " + Num( f.nFrameSize );
	else
		s += " without frame size/'icpf'";
	s += ", header " + Num( f.nHeaderSize ) + ", version " + Num( f.nVersion ) + ", encoder '" + f.sEncoder + "', " + Num( f.nW ) + "x" + Num( f.nH ) + ", "
		+ (f.nChroma == 2 ? "4:2:2" : f.nChroma == 3 ? "4:4:4" : "chroma format " + Num( f.nChroma ) + " (reserved)")
		+ (f.nInterlace == 0 ? ", progressive" : f.nInterlace == 1 ? ", interlaced, top field first" : f.nInterlace == 2 ? ", interlaced, bottom field first" : ", interlace mode 3 (reserved)");
	static constexpr const char* s_aAspect[] = { "unknown", "square pixels", "4:3", "16:9" };
	s += ", aspect " + (f.nAspect < 4 ? std::string( s_aAspect[f.nAspect] ) : Num( f.nAspect ) + " (reserved)");
	QWORD n = 0, d = 0;
	const char* sRate = ProResFrameRate( f.nRate, n, d );
	s += ", frame rate " + (sRate ? std::string( sRate ) : Num( f.nRate ) + " (reserved)");
	s += ", " + ColourText( f.nPrim, f.nTrans, f.nMatrix );
	if ( f.nAlpha )
		s += f.nAlpha == 1 ? ", alpha 8 bit" : f.nAlpha == 2 ? ", alpha 16 bit" : ", alpha type " + Num( f.nAlpha ) + " (reserved)";
	if ( f.bLumaQm || f.bChromaQm )
		s += std::string( ", quantization matrices" ) + (f.bLumaQm ? " luma" : "") + (f.bChromaQm ? " chroma" : "");
	for ( unsigned k = 0; k < f.nPics; ++k )
		s += "; " + std::string( f.nPics > 1 ? (k ? "field 2" : "field 1") : "picture" ) + " " + Num( f.aPic[k].nSize ) + " bytes, " + Num( f.aPic[k].nSlices ) + " slices of "
			+ Num( (QWORD)1 << std::min( f.aPic[k].nLog2Slice, 3u ) ) + " MB";
	return s;
}

std::string DescribeProResFrame( std::span<const BYTE> data )
{
	return ProResText( ParseProRes( data.data(), data.size() ) );
}

class CProResStream final : public CVideoStream
{
public:
	CProResStream() : CVideoStream( EVideo::ProRes ) {}
	bool Config( std::span<const BYTE> rec, CCodecOutput* pOut ) override
	{
		const FOURCC fcc = rec.size() == 4 ? (DWORD)rec[0] | ((DWORD)rec[1] << 8) | ((DWORD)rec[2] << 16) | ((DWORD)rec[3] << 24) : 0;
		if ( ProResProfileName( fcc ) ) { // Matroska CodecPrivate: the sample entry FourCC
			SetFourCC( fcc );
			if ( pOut )
				pOut->Value( 2, "ProRes FourCC '" + std::string( (const char*)rec.data(), 4 ) + "' (" + ProResProfileName( m_fcc ) + ")" );
			return true;
		}
		return false;
	}
	VideoFrame Frame( std::span<const BYTE> data, int nContainerKey, CCodecOutput* pTrace, QWORD nFullSize, std::span<const BYTE> ) override
	{
		VideoFrame v;
		v.bIncomplete = nFullSize > data.size();
		const QWORD nSize = nFullSize ? nFullSize : data.size();
		const ProResFrame f = ParseProRes( data.data(), data.size() );
		if ( f.bOk ) {
			v.bPicture = v.bKey = true;
			v.eType = EFrameType::I;
			v.nPictures = v.nCoded = 1;
			v.nWidth = f.nW;
			v.nHeight = f.nH;
			Check( f, nSize, m_st.nSamples + 1 );
		} else
			Add( m_nShort, m_nFirstShort, m_st.nSamples + 1 );
		Count( v, nContainerKey, nSize );
		if ( pTrace )
			pTrace->Value( 3, ProResText( f ) + TraceText( v, nContainerKey ) );
		return v;
	}
	void Summary( CCodecOutput& out ) const override
	{
		if ( !m_sFirst.empty() )
			out.Value( 2, "First frame: " + m_sFirst );
		std::string s;
		for ( const auto& [sEnc, n] : m_mEncoder )
			Append( s, "'" + sEnc + "'" + EncoderName( sEnc ) + " " + Num( n ) );
		if ( !s.empty() )
			out.Value( 3, "Encoders: " + s );
		CommonSummary( out, "frames" );
		if ( m_nInterlaced )
			out.Value( 2, Num( m_nInterlaced ) + " interlaced frames (two field pictures each)" );
		if ( m_nStripped && m_nStripped == m_st.nSamples - m_nShort )
			out.Value( 2, "The frames are stored without frame size and 'icpf' (Matroska layout)" );
		else if ( m_nStripped )
			out.Alert( ESeverity::Warning, Num( m_nStripped ) + " frames without frame size and 'icpf'" + First( m_nFirstStripped ) + "!" );
		if ( m_nSizeMismatch )
			out.Alert( ESeverity::Error, Num( m_nSizeMismatch ) + " frames with a frame_size that differs from the sample size" + First( m_nFirstSizeMismatch ) + "!" );
		if ( m_nBadHeader )
			out.Alert( ESeverity::Error, Num( m_nBadHeader ) + " frames with an invalid frame header (size, reserved chroma format or interlace mode)" + First( m_nFirstBadHeader ) + "!" );
		if ( m_nPicOver )
			out.Alert( ESeverity::Error, Num( m_nPicOver ) + " frames whose pictures extend beyond the frame" + First( m_nFirstPicOver ) + "!" );
		if ( m_nSliceCount )
			out.Alert( ESeverity::Error, Num( m_nSliceCount ) + " pictures whose number of slices (deprecated_number_of_slices) does not match the picture size and slice size"
				+ First( m_nFirstSliceCount ) + "!" );
		if ( m_nSliceSum )
			out.Alert( ESeverity::Error, Num( m_nSliceSum ) + " pictures whose slice sizes do not add up to the picture size" + First( m_nFirstSliceSum ) + "!" );
		if ( m_nProfile )
			out.Alert( m_bProfileError ? ESeverity::Error : ESeverity::Warning, Num( m_nProfile ) + " frames do not match the sample entry '" + FccText( m_fcc ) + "' (" + ProResProfileName( m_fcc ) + "): "
				+ m_sProfile + First( m_nFirstProfile ) + "!" );
		if ( m_nChanges )
			out.Alert( ESeverity::Info, "The frame header (chroma format, interlacing, colour or frame rate) changes " + Num( m_nChanges ) + " times" + First( m_nFirstChange ) + "." );
		if ( m_nShort )
			out.Alert( ESeverity::Warning, Num( m_nShort ) + " samples too short for a ProRes frame header" + First( m_nFirstShort ) + "!" );
	}
	std::string SummaryLine() const override
	{
		std::string s = m_info.Short();
		if ( m_st.nSamples > m_st.nNoPicture )
			Append( s, FramesText() );
		return s;
	}
private:
	static void Add( QWORD& n, QWORD& nFirst, QWORD nSample ) { if ( n++ == 0 ) nFirst = nSample; }
	static std::string First( QWORD n ) { return " (first: frame " + Num( n ) + ")"; }
	static std::string FccText( FOURCC f ) { std::string s; for ( int i = 0; i < 4; ++i ) s += (char)(f >> (8 * i)); return s; }
	static std::string EncoderName( const std::string& s )
	{
		static const std::map<std::string, const char*> s_m = { { "apl0", "Apple" }, { "fmpg", "FFmpeg" }, { "arri", "ARRI" }, { "aja0", "AJA" }, { "atm0", "Atomos" },
			{ "blk0", "Blackmagic" }, { "kumx", "Kumx" }, { "cmrs", "Cinema Raw" }, { "ccla", "Colorfront" }, { "dvsr", "DVS" }, { "telr", "Telestream" }, { "sony", "Sony" } };
		const auto it = s_m.find( s );
		return it == s_m.end() ? std::string() : " (" + std::string( it->second ) + ")";
	}
	void Check( const ProResFrame& f, QWORD nSize, QWORD nSample )
	{
		++m_mEncoder[f.sEncoder];
		if ( f.nInterlace )
			++m_nInterlaced;
		if ( !f.bIcpf )
			Add( m_nStripped, m_nFirstStripped, nSample );
		const QWORD nFrame = f.bIcpf ? nSize : nSize + 8; // logical frame size with frame size and 'icpf'
		if ( f.bIcpf && f.nFrameSize != nSize )
			Add( m_nSizeMismatch, m_nFirstSizeMismatch, nSample );
		const unsigned nMinHeader = 20 + (f.bLumaQm ? 64 : 0) + (f.bChromaQm ? 64 : 0);
		if ( f.nHeaderSize < nMinHeader || f.nChroma < 2 || f.nInterlace == 3 || f.nW == 0 || f.nH == 0 )
			Add( m_nBadHeader, m_nFirstBadHeader, nSample );
		for ( unsigned k = 0; k < f.nPics; ++k ) {
			const ProResPicture& p = f.aPic[k];
			if ( p.nLog2Slice > 3 || (p.nSlices && p.nDeclSlices != p.nSlices) )
				Add( m_nSliceCount, m_nFirstSliceCount, nSample );
			else if ( p.bTable && p.nSize >= p.nHeaderSize + 2ull * p.nSlices && p.nSliceSum != p.nSize - p.nHeaderSize - 2ull * p.nSlices )
				Add( m_nSliceSum, m_nFirstSliceSum, nSample );
		}
		if ( f.nPics && f.nPicEnd > nFrame )
			Add( m_nPicOver, m_nFirstPicOver, nSample );
		// sample entry: 4:2:2 profiles without alpha, 4444 profiles
		if ( const char* sProfile = ProResProfileName( m_fcc ) ) {
			(void)sProfile;
			std::string sWhy;
			bool bError = false;
			if ( !ProRes4444( m_fcc ) && (f.nChroma == 3 || f.nAlpha) ) {
				sWhy = f.nChroma == 3 ? "4:4:4 chroma format" : "alpha channel";
				bError = true;
			} else if ( ProRes4444( m_fcc ) && f.nChroma == 2 )
				sWhy = "4:2:2 chroma format";
			if ( !sWhy.empty() ) {
				if ( m_nProfile == 0 )
					m_sProfile = sWhy;
				m_bProfileError |= bError;
				Add( m_nProfile, m_nFirstProfile, nSample );
			}
		}
		// stream properties from the first frame, changes
		const unsigned nKey = (f.nChroma << 24) ^ (f.nInterlace << 20) ^ (f.nRate << 16) ^ (f.nPrim << 8) ^ (f.nTrans << 4) ^ f.nMatrix ^ (f.nAlpha << 28);
		if ( !m_info.bHeader ) {
			m_info.bHeader = true;
			m_nKey = nKey;
			m_info.nWidth = f.nW;
			m_info.nHeight = f.nH;
			m_info.nChroma = f.nChroma == 3 ? 3 : 2;
			m_info.nBitDepth = f.nChroma == 3 ? 12 : 10;
			m_info.bInterlaced = f.nInterlace != 0;
			ProResFrameRate( f.nRate, m_info.nFpsNum, m_info.nFpsDen );
			m_info.bColour = f.nPrim != 0 || f.nTrans != 0 || f.nMatrix != 0;
			m_info.nPrimaries = f.nPrim ? f.nPrim : 2;
			m_info.nTransfer = f.nTrans ? f.nTrans : 2;
			m_info.nMatrix = f.nMatrix ? f.nMatrix : 2;
			const char* s = ProResProfileName( m_fcc );
			m_info.sProfile = s ? std::string( s ) : f.nChroma == 3 ? "ProRes 4444" : "ProRes 422";
			if ( f.nAlpha )
				m_info.sProfile += " with alpha";
			m_sFirst = ProResText( f );
		} else if ( nKey != m_nKey ) {
			m_nKey = nKey;
			Add( m_nChanges, m_nFirstChange, nSample );
		}
	}
	std::map<std::string, QWORD> m_mEncoder;
	std::string m_sFirst, m_sProfile;
	unsigned m_nKey = 0;
	bool m_bProfileError = false;
	QWORD m_nInterlaced = 0, m_nStripped = 0, m_nFirstStripped = 0, m_nSizeMismatch = 0, m_nFirstSizeMismatch = 0, m_nBadHeader = 0, m_nFirstBadHeader = 0;
	QWORD m_nPicOver = 0, m_nFirstPicOver = 0, m_nSliceCount = 0, m_nFirstSliceCount = 0, m_nSliceSum = 0, m_nFirstSliceSum = 0, m_nProfile = 0, m_nFirstProfile = 0;
	QWORD m_nChanges = 0, m_nFirstChange = 0, m_nShort = 0, m_nFirstShort = 0;
};

std::unique_ptr<CVideoStream> CreateProResStream()
{
	return std::make_unique<CProResStream>();
}

// -------------------------------------------------------------------------------------------------------------------------
// VC-3 (ST 2019-1, 5 bitstream syntax: header of 640 bytes or the DNxHR header size of the prefix)

struct Vc3Frame {
	bool bOk = false;                      // header prefix and header found
	unsigned nVersion = 0;                 // 1 DNxHD, 2 DNxHD 4:4:4, 3 DNxHR (prefix byte 4)
	unsigned nHeaderSize = 0x280;
	bool bInterlaced = false, bField2 = false;
	unsigned nLines = 0, nW = 0, nBits = 0, nMbRows = 0;
	DWORD nCid = 0;
	bool b444 = false;
};

static bool Vc3Prefix( const BYTE* p, size_t n, unsigned& nVersion, unsigned& nHeaderSize )
{
	if ( n < 6 || p[0] != 0 || p[1] != 0 )
		return false;
	if ( p[2] == 0x02 && p[3] == 0x80 && (p[4] == 1 || p[4] == 2) ) {
		nVersion = p[4];
		nHeaderSize = 0x280;
		return true;
	}
	const unsigned nOffset = BE16( p + 2 );
	if ( p[4] == 3 && nOffset >= 0x280 && nOffset <= 0x2170 && (nOffset & 3) == 0 ) {
		nVersion = 3;
		nHeaderSize = nOffset;
		return true;
	}
	return false;
}

static Vc3Frame ParseVc3( const BYTE* p, size_t n )
{
	Vc3Frame f;
	if ( !Vc3Prefix( p, n, f.nVersion, f.nHeaderSize ) || n < 0x2d )
		return f;
	f.bInterlaced = (p[5] & 2) != 0;
	f.bField2 = f.bInterlaced && (p[5] & 1) != 0;
	f.nLines = BE16( p + 0x18 );
	f.nW = BE16( p + 0x1a );
	const unsigned b = (p[0x21] >> 5) & 3;
	f.nBits = b == 1 ? 8 : b == 2 ? 10 : b == 3 ? 12 : 0;
	f.nCid = BE32( p + 0x28 );
	f.b444 = ((p[0x2c] >> 6) & 1) != 0;
	f.nMbRows = n >= 0x16e ? BE16( p + 0x16c ) : 0;
	f.bOk = true;
	return f;
}

static std::string Vc3Text( const Vc3Frame& f, bool bEof, bool bEofKnown )
{
	if ( !f.bOk )
		return "no VC-3 header (prefix 00 00 02 80 01/02 or DNxHR 00 00 hh hh 03)";
	std::string s = "VC-3 frame, " + Vc3CidName( f.nCid ) + " (CID " + Num( f.nCid ) + "), header " + Num( f.nHeaderSize ) + ", " + Num( f.nW ) + "x" + Num( f.nLines )
		+ (f.bInterlaced ? std::string( " per field, interlaced, " ) + (f.bField2 ? "second field" : "first field") : std::string( ", progressive" )) + ", "
		+ (f.nBits ? Num( f.nBits ) + " bit" : std::string( "bit depth reserved" )) + (f.b444 ? ", 4:4:4" : "") + (f.nMbRows ? ", " + Num( f.nMbRows ) + " macroblock rows" : std::string());
	if ( bEofKnown )
		s += bEof ? ", end of frame marker" : ", no end of frame marker";
	return s;
}

std::string DescribeVc3Frame( std::span<const BYTE> data )
{
	return Vc3Text( ParseVc3( data.data(), data.size() ), false, false );
}

class CVc3Stream final : public CVideoStream
{
public:
	CVc3Stream() : CVideoStream( EVideo::Vc3 ) {}
	bool Config( std::span<const BYTE>, CCodecOutput* ) override { return false; }
	VideoFrame Frame( std::span<const BYTE> data, int nContainerKey, CCodecOutput* pTrace, QWORD nFullSize, std::span<const BYTE> tail ) override
	{
		VideoFrame v;
		v.bIncomplete = nFullSize > data.size();
		const QWORD nSize = nFullSize ? nFullSize : data.size();
		const QWORD nSample = m_st.nSamples + 1;
		const Vc3Frame f = ParseVc3( data.data(), data.size() );
		// end of frame marker 0x600DC0DE in the last 4 bytes (of the sample or of the tail of a partly read sample)
		std::span<const BYTE> last = v.bIncomplete ? tail : data;
		const bool bEofKnown = last.size() >= 4 && (!v.bIncomplete || !tail.empty());
		const bool bEof = bEofKnown && BE32( last.data() + last.size() - 4 ) == 0x600DC0DE;
		if ( f.bOk ) {
			v.bPicture = v.bKey = true;
			v.eType = EFrameType::I;
			v.nPictures = v.nCoded = 1;
			v.nWidth = f.nW;
			v.nHeight = f.bInterlaced ? 2 * f.nLines : f.nLines;
			Check( f, nSize, nSample, bEof, bEofKnown );
		} else
			Add( m_nNoHeader, m_nFirstNoHeader, nSample );
		Count( v, nContainerKey, nSize );
		if ( pTrace )
			pTrace->Value( 3, Vc3Text( f, bEof, bEofKnown ) + TraceText( v, nContainerKey ) );
		return v;
	}
	void Summary( CCodecOutput& out ) const override
	{
		if ( !m_sFirst.empty() )
			out.Value( 2, "First frame: " + m_sFirst );
		CommonSummary( out, "frames" );
		if ( m_nCidChanges )
			out.Alert( ESeverity::Info, "The compression ID changes " + Num( m_nCidChanges ) + " times" + First( m_nFirstCidChange ) + "." );
		if ( m_nUnknownCid )
			out.Alert( ESeverity::Warning, Num( m_nUnknownCid ) + " frames with an unknown compression ID" + First( m_nFirstUnknownCid ) + "!" );
		if ( m_nCidMismatch )
			out.Alert( ESeverity::Warning, Num( m_nCidMismatch ) + " frames whose header does not match the compression ID: " + m_sCidMismatch + First( m_nFirstCidMismatch ) + "!" );
		if ( m_nFrameSize )
			out.Alert( ESeverity::Error, Num( m_nFrameSize ) + " samples with another size than the compression ID prescribes: " + m_sFrameSize + First( m_nFirstFrameSize ) + "!" );
		if ( m_nMbRows )
			out.Alert( ESeverity::Error, Num( m_nMbRows ) + " frames whose macroblock rows do not cover the picture height" + First( m_nFirstMbRows ) + "!" );
		if ( m_nBadBits )
			out.Alert( ESeverity::Error, Num( m_nBadBits ) + " frames with a reserved bit depth" + First( m_nFirstBadBits ) + "!" );
		if ( m_nSecondField )
			out.Alert( ESeverity::Warning, Num( m_nSecondField ) + " samples start with the second field of an interlaced frame" + First( m_nFirstSecondField ) + "!" );
		if ( m_nNoEof )
			out.Alert( ESeverity::Warning, Num( m_nNoEof ) + " of " + Num( m_nEofChecked ) + " frames do not end with the end of frame marker 0x600DC0DE (truncated or padded)"
				+ First( m_nFirstNoEof ) + "!" );
		if ( m_nNoHeader )
			out.Alert( ESeverity::Error, Num( m_nNoHeader ) + " samples without a VC-3 header prefix" + First( m_nFirstNoHeader ) + "!" );
	}
	std::string SummaryLine() const override
	{
		std::string s = m_info.Short();
		if ( m_st.nSamples > m_st.nNoPicture )
			Append( s, FramesText() );
		return s;
	}
private:
	static void Add( QWORD& n, QWORD& nFirst, QWORD nSample ) { if ( n++ == 0 ) nFirst = nSample; }
	static std::string First( QWORD n ) { return " (first: frame " + Num( n ) + ")"; }
	void Check( const Vc3Frame& f, QWORD nSize, QWORD nSample, bool bEof, bool bEofKnown )
	{
		const Vc3Cid* c = FindVc3Cid( f.nCid );
		if ( !c )
			Add( m_nUnknownCid, m_nFirstUnknownCid, nSample );
		else {
			std::string sWhy;
			const unsigned nHeight = f.bInterlaced ? 2 * f.nLines : f.nLines;
			if ( c->nW && (f.nW != c->nW || nHeight != c->nH) )
				Append( sWhy, Num( f.nW ) + "x" + Num( nHeight ) + " instead of " + Num( c->nW ) + "x" + Num( c->nH ) );
			if ( c->nFrameSize && f.bInterlaced != c->bInterlaced )
				Append( sWhy, f.bInterlaced ? "interlaced instead of progressive" : "progressive instead of interlaced" );
			if ( c->nBits && f.nBits && f.nBits != c->nBits )
				Append( sWhy, Num( f.nBits ) + " bit instead of " + Num( c->nBits ) );
			if ( !c->nBits && f.nBits == 8 )
				Append( sWhy, "8 bit (DNxHR HQX/444 are 10 or 12 bit)" );
			if ( !sWhy.empty() ) {
				if ( m_nCidMismatch == 0 )
					m_sCidMismatch = sWhy;
				Add( m_nCidMismatch, m_nFirstCidMismatch, nSample );
			}
			// DNxHD: fixed frame size (both fields in one sample)
			if ( c->nFrameSize && nSize != c->nFrameSize ) {
				if ( m_nFrameSize == 0 )
					m_sFrameSize = Num( nSize ) + " instead of " + Num( c->nFrameSize ) + " bytes";
				Add( m_nFrameSize, m_nFirstFrameSize, nSample );
			}
		}
		if ( f.nBits == 0 )
			Add( m_nBadBits, m_nFirstBadBits, nSample );
		if ( f.nMbRows && f.nMbRows * 16ull < f.nLines )
			Add( m_nMbRows, m_nFirstMbRows, nSample );
		if ( f.bField2 )
			Add( m_nSecondField, m_nFirstSecondField, nSample );
		if ( bEofKnown ) {
			++m_nEofChecked;
			if ( !bEof )
				Add( m_nNoEof, m_nFirstNoEof, nSample );
		}
		if ( !m_info.bHeader ) {
			m_info.bHeader = true;
			m_nCid = f.nCid;
			m_info.nWidth = f.nW;
			m_info.nHeight = f.bInterlaced ? 2 * f.nLines : f.nLines;
			m_info.nChroma = (c && c->b444) || f.b444 ? 3 : 2;
			m_info.nBitDepth = f.nBits ? f.nBits : 8;
			m_info.bInterlaced = f.bInterlaced;
			m_info.sProfile = Vc3CidName( f.nCid );
			m_sFirst = Vc3Text( f, bEof, bEofKnown );
		} else if ( f.nCid != m_nCid ) {
			m_nCid = f.nCid;
			Add( m_nCidChanges, m_nFirstCidChange, nSample );
		}
	}
	std::string m_sFirst, m_sCidMismatch, m_sFrameSize;
	DWORD m_nCid = 0;
	QWORD m_nUnknownCid = 0, m_nFirstUnknownCid = 0, m_nCidMismatch = 0, m_nFirstCidMismatch = 0, m_nFrameSize = 0, m_nFirstFrameSize = 0, m_nMbRows = 0, m_nFirstMbRows = 0;
	QWORD m_nBadBits = 0, m_nFirstBadBits = 0, m_nSecondField = 0, m_nFirstSecondField = 0, m_nNoEof = 0, m_nFirstNoEof = 0, m_nEofChecked = 0;
	QWORD m_nNoHeader = 0, m_nFirstNoHeader = 0, m_nCidChanges = 0, m_nFirstCidChange = 0;
};

std::unique_ptr<CVideoStream> CreateVc3Stream()
{
	return std::make_unique<CVc3Stream>();
}

} // namespace codec
