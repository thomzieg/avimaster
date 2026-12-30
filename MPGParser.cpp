#if 0
1) Elementary stream (ES): 
	is the stream that contains the actual compressed
      	audio and video data, like I, P, B-Frames
       	etc., with respective headers and some
       	other information.

2) Packetized elementary stream (PES): 
	is composed of Packets containing ES data. The packets have
        headers, that specify the respective ES data, like
        0x000001E0 for the first video stream. The header also
        holds the packet length and stuff like the PTS. 

3) Program Stream (PS): 
	mainly contains PES packets with some
        additional packets containing some more
        information for the decoder, like the SCR,
        buffer sizes and mux rates. PSs are used by
        DVDs and distributed .vob files.

4) Transport Stream (TS): 
        is composed of packets that all have the
        same size (188bytes). They all start with 0x47.
        The packets are identified by their PID.
        Some of them contain audio and video data
        in the form of PES packets which are spread
        over many packets of size 188 bytes. Other
        packets contain sections which contain various
        things like the PMT, the PAT or videotext
        data. A TS is meant for transporting data
        over networks. 
		188bytes/packet original TS 
		192bytes/packet m2ts (ts + 4bytes-timecode) 
		204bytes/packet DVB (ts + 16bytes-FEC) 
		208bytes/packet ATSC (ts + 20bytes-reed-solomon) 

5) AV_PES: 
	is the format used by the Siemens (Technotrend) DVB card internally.
        The audio AV_PES packets contain audio PES packets with a
        header that tells you wether there is a PTS in the
        packet. The video packets are video PES packets without the
        PES header (that really means the are ES streams) with a
        header that may contain a PTS. The data originally comes
        from a TS, but has already been processed by the decoder
        and is read from the decoders buffer.
#endif

#include "Helper.h"
#include "MPGParser.h"
#include "CodecVC1.h"
#include "ID3Parser.h"

#if (defined(_WIN32) || defined(_WIN64)) && defined(_DEBUG)
#ifdef _CONSOLE
//#define new _NEW_CRT
#else
#define new DEBUG_NEW
#endif
#endif

// -v4 -o -mt -rs0x200 "d:\testavis\mpeg\priv_dat.ts" output.0x200.mpg >priv_dat.txt


/*static*/ const WORD CMPGParser::m_nMinHeaderSize = 4;

#define TRANSPORT_SYNC_BYTE      0x47
#define PROGRAM_STREAM_MAP       0xBC
#define PRIVATE_STREAM_1         0xBD
#define PADDING_STREAM           0xBE
#define PRIVATE_STREAM_2         0xBF
#define ECM_STREAM               0xF0
#define EMM_STREAM               0xF1
#define PROGRAM_STREAM_DIRECTORY 0xFF
#define DSMCC_STREAM             0xF2
#define ITUTRECH222TYPEE_STREAM  0xF8

#define SUBSTREAM_AC3_0          0x80
#define SUBSTREAM_AC3_8          0x87
#define SUBSTREAM_DTS_0          0x88
#define SUBSTREAM_DTS_8          0x8F
#define SUBSTREAM_PCM_0          0xA0
#define SUBSTREAM_PCM_F          0xAF
#define SUBSTREAM_SUBPIC_0       0x20
#define SUBSTREAM_SUBPIC_1F      0x3F


CMPGParser::CMPGParser( CIOService& ioservice ) : CParser( ioservice ), ParserFactory( this ), Bitstream( ioservice )
{
	Bitstream.Reset();
}

CMPGParser::~CMPGParser()
{
	OSStatsSet(CIOService::EPARSERSTATE::PS_CLEANUP );
	Bitstream.ClearBuffer();
	OSStatsSet(CIOService::EPARSERSTATE::PS_READY );
}


bool CMPGParser::ReadFile(int hti)
{
	m_eMPEG_TYPE = CMPGParser::MPEG_TYPE::MT_UNKNOWN;
	std::string s;
	bool bOK = ReadChunk(hti, GetReadFileSize());
	if (m_eMPEG_TYPE == CMPGParser::MPEG_TYPE::MT_UNKNOWN && ESVideoAnalysis(hti)) {
		m_eMPEG_TYPE = CMPGParser::MPEG_TYPE::MT_ESV;
		bOK = true;
	}
	if (bOK)
		s = "This is a MPEG file of type: ";
	else
		s = "This might not be a valid MPEG file of type: ";

	switch (m_eMPEG_TYPE)
	{
	case CMPGParser::MPEG_TYPE::MT_UNKNOWN:
		s += "Unknown";
		break;
	case CMPGParser::MPEG_TYPE::MT_ESV:
		s += "Elementary Stream Video";
		break;
	case CMPGParser::MPEG_TYPE::MT_ESA:
		s += "Elementary Stream Audio";
		break;
	case CMPGParser::MPEG_TYPE::MT_PES1:
		s += "MPEG-1 Packetized Elementary Stream";
		break;
	case CMPGParser::MPEG_TYPE::MT_PES2:
		s += "MPEG-2 Packetized Elementary Stream";
		break;
	case CMPGParser::MPEG_TYPE::MT_PS1:
		s += "MPEG-1 Program Stream";
		break;
	case CMPGParser::MPEG_TYPE::MT_PS2:
		s += "MPEG-2 Program Stream";
		break;
	case CMPGParser::MPEG_TYPE::MT_TS:
		s += "TS: MPEG-2 Transport Stream (Paketsize: 188)";
		break;
	case CMPGParser::MPEG_TYPE::MT_TS_M2TS:
		s += "M2TS: MPEG-2 Transport Stream (Paketsize: 188+4 Timecode)";
		break;
	case CMPGParser::MPEG_TYPE::MT_TS_DVB:
		s += "DVB: MPEG-2 Transport Stream (Paketsize: 188+16 FEC)";
		break;
	case CMPGParser::MPEG_TYPE::MT_TS_ATSC:
		s += "ATSC: MPEG-2 Transport Stream (Paketsize: 188+20 Reed-Solomon)";
		break;
	case CMPGParser::MPEG_TYPE::MT_AUDIO:
		s += "MPEG Audio";
		break;
	case CMPGParser::MPEG_TYPE::MT_ADTS:
		s += "AAC Audio (ADTS)";
		break;
	case CMPGParser::MPEG_TYPE::MT_LATM:
		s += "AAC Audio (LOAS/LATM)";
		break;
	default:
		ASSERT(false);
		break;
	}
	m_sSummary = s + "\n\n" + m_sSummary;
	return true; // all done
}

// sync word of a raw AC-3/E-AC-3, DTS (16/14 bit, big/little endian) or TrueHD/MLP elementary stream at p (8 bytes)
static codec::EAudio MPGRawSyncAudio( const BYTE* p )
{
	if ( p[0] == 0x0B && p[1] == 0x77 )
		return (p[5] >> 3) > 10 ? codec::EAudio::Eac3 : codec::EAudio::Ac3;
	if ( codec::DtsSyncKind( p, 8 ) >= 0 )
		return codec::EAudio::Dts;
	if ( p[4] == 0xF8 && p[5] == 0x72 && p[6] == 0x6F && (p[7] == 0xBA || p[7] == 0xBB) )
		return codec::EAudio::TrueHd;
	return codec::EAudio::Unknown;
}

bool CMPGParser::ReadChunk( int hti, QWORD nParentSize )
{
	//int htitmp = hti; // ...
	ASSERT( GetReadPos() == 0 );

	DWORD nSize = nParentSize >= 0xFFFFFFFFull ? (DWORD)-1 : (DWORD)nParentSize; // (was truncated to 16 bit)

	if ( Settings.eForce != Settings::EFORCE::EM_FORCEMPEG ) { 
		QWORD w;
		BYTE* header = reinterpret_cast<BYTE*>( &w );
		if ( !Bitstream.GetBytes( header, sizeof( w ) ) )
			return false;
		ReadSeek(-4);
		ASSERT(GetReadPos() == 4); // 8 Bytes gelesen, an Position 4
		switch ( (DWORD)w ) { // first 4 bytes (little endian)
		case 0xb3010000: { // MPEG Video, Elementary Stream
			ReadSeek( -4 );
//			CMPGESVideoParser p;
			bool bOk = ParserFactory.GetParser( 0xe0 )->Parse( hti, 0xe0, nSize, false ); 
//			bool bOk = p.Parse(  ); 
			ParserFactory.Statistics( hti );
			return bOk;
			}
		case 0xba010000: { // VOB MEDIATYPE_*_PACK, PES
			ReadSeek( -4 );
			bool bOk = ParseMuxFrame( hti, nSize ); 
			ParserFactory.Statistics( hti );
			return bOk;
			}
		case 0x05334449:  // MP3 (ID3V2.5)
		case 0x04334449:  // MP3 (ID3V2.4)
		case 0x03334449:  // MP3 (ID3V2.3)
		case 0x02334449:  // MP3 (ID3V2.2)
		case 0x01334449: { // MP3 (ID3V2.1) // TODO eigentlich versionsbyte ausblenden (immer ungleich 0xff)
//			CMPGESAudioParser p;
			CID3Parser* p = new CID3Parser( io );
			if (!p->ReadChunk(hti, (QWORD)-1)) {
				delete p;
				return false;
			}
			delete p;
			const bool bOk = RawAudioFile( hti, GetReadPos() ); // MPEG audio / ADTS / LATM up to the trailing tags
			ParserFactory.Statistics( hti );
			return bOk;
			}
		default:
			if ( const codec::EAudio eSync = MPGRawSyncAudio( header ); eSync != codec::EAudio::Unknown ) {
				ReadSeek( -4 );
				const bool bOk = SyncAudioFile( hti, eSync, GetReadPos(), GetReadFileSize() );
				ParserFactory.Statistics( hti );
				return bOk;
			}
			if ( header[0] == 0xff && (header[1] & 0xf0) == 0xf0 ) {
				// MPEG Audio, Layer 1,2,3 http://flavor.sourceforge.net/samples/mpeg1as.htm
				ReadSeek( -4 );
//				CMPGESAudioParser p;
				const bool bOk = RawAudioFile( hti, GetReadPos() ); // MPEG audio / ADTS up to the trailing tags
				ParserFactory.Statistics( hti );
				return bOk;
			}

			if ( header[0] == 0x56 && (header[1] & 0xe0) == 0xe0 ) { // AAC LOAS/LATM AudioSyncStream
				const QWORD nPos0 = GetReadPos() - 4;
				if ( RawProbeLATM( nPos0 ) ) {
					const bool bOk = RawAudioFile( hti, nPos0 );
					ParserFactory.Statistics( hti );
					return bOk;
				}
				if ( !SetReadPos( nPos0 + 4 ) )
					return false;
			}
			if (header[0] == TRANSPORT_SYNC_BYTE && header[4] != TRANSPORT_SYNC_BYTE) {
				if ( !ReadSeek( 188 - 4 ) )
					return false;

				ASSERT( GetReadPos() == 188 );
				BYTE b;
				if ( !Bitstream.GetBytes( &b, 1 ) )
					return false;
				ReadSeek( -(188 + 1 - 4) );
				if ( b == TRANSPORT_SYNC_BYTE ) {
					ReadSeek( -4 );
					m_eMPEG_TYPE = CMPGParser::MPEG_TYPE::MT_TS;
					bool bOk = ParseTransportDump( hti );
					ParserFactory.Statistics( hti );
					return bOk;
				}
			}
			else if (header[0] != TRANSPORT_SYNC_BYTE && header[4] == TRANSPORT_SYNC_BYTE) {
				if (!ReadSeek(192 - 4 + 4))
					return false;

				ASSERT(GetReadPos() == 192 + 4);
				BYTE b;
				if (!Bitstream.GetBytes(&b, 1))
					return false;
				ReadSeek(-(192 + 4 + 1 - 4));
				if (b == TRANSPORT_SYNC_BYTE) {
					ReadSeek(-4);
					m_eMPEG_TYPE = CMPGParser::MPEG_TYPE::MT_TS_M2TS;
					bool bOk = ParseTransportDump(hti);
					ParserFactory.Statistics(hti);
					return bOk;
				}
			}
		}
		return false;
	} else { // FORCE
		 // 0. ID3
		{
			DWORD w;
			BYTE* header = reinterpret_cast<BYTE*>(&w);
			if (!Bitstream.GetBytes(header, 4))
				return false;
			switch (w) {
			default: // no ID3, restart detection at the original position
				ReadSeek(-4);
				break;
			case 0x05334449:  // MP3 (ID3V2.5)
			case 0x04334449:  // MP3 (ID3V2.4)
			case 0x03334449:  // MP3 (ID3V2.3)
			case 0x02334449:  // MP3 (ID3V2.2)
			case 0x01334449: { // MP3 (ID3V2.1) // TODO eigentlich versionsbyte ausblenden (immer ungleich 0xff)
				CID3Parser* p = new CID3Parser(io);
				if (!p->ReadChunk(hti, (QWORD)-1)) {
					delete p;
					return false;
				}
				//QWORD l1 = p->GetSize();
				delete p;
				// dann ist es mp3 und der Rest audio...
			}
			}
		}
		QWORD nPos = GetReadPos();
		// 1. Transport Stream
		if ( ProbeTransportPaket(hti, CMPGParser::MPEG_TYPE::MT_TS) ) {
			m_eMPEG_TYPE = CMPGParser::MPEG_TYPE::MT_TS;
			bool bOk = ParseTransportDump( hti );
			ParserFactory.Statistics( hti );
			return bOk;
		}
		if (ProbeTransportPaket(hti, CMPGParser::MPEG_TYPE::MT_TS_M2TS)) {
			m_eMPEG_TYPE = CMPGParser::MPEG_TYPE::MT_TS_M2TS;
			bool bOk = ParseTransportDump(hti);
			ParserFactory.Statistics(hti);
			return bOk;
		}
		if (ProbeTransportPaket(hti, CMPGParser::MPEG_TYPE::MT_TS_DVB)) { // TODO unbekannt, ob die Pakete wirklich so aufgebaut sind...
			m_eMPEG_TYPE = CMPGParser::MPEG_TYPE::MT_TS_DVB;
			bool bOk = ParseTransportDump(hti);
			ParserFactory.Statistics(hti);
			return bOk;
		}
		if (ProbeTransportPaket(hti, CMPGParser::MPEG_TYPE::MT_TS_ATSC)) { // TODO unbekannt, ob die Pakete wirklich so aufgebaut sind...
			m_eMPEG_TYPE = CMPGParser::MPEG_TYPE::MT_TS_ATSC;
			bool bOk = ParseTransportDump(hti);
			ParserFactory.Statistics(hti);
			return bOk;
		}

		// 2. MPEG Video
		SetReadPos( nPos );
		for ( DWORD i = 0; i < 10000 && i < nSize; i++ ) {
			DWORD w;
			BYTE* header = reinterpret_cast<BYTE*>( &w );
			if ( !Bitstream.GetBytes( header, 4 ) )
				return false;
			switch ( w ) {
			case 0xb3010000: { // MPEG Video, Elementary Stream
				ReadSeek( -4 );
	//			CMPGESVideoParser p;
				bool bOk = ParserFactory.GetParser( 0xe0 )->Parse( hti, 0xe0, nSize - i, false ); 
	//			bool bOk = p.Parse(  ); 
				ParserFactory.Statistics( hti );
				return bOk;
				}
			case 0xba010000: { // VOB MEDIATYPE_*_PACK, PES
				ReadSeek( -4 );
				nSize -= i;
				bool bOk = ParseMuxFrame( hti, nSize ); 
				ParserFactory.Statistics( hti );
				return bOk;
				}
			}
			ReadSeek( -3 );
		}

		// 3. MPEG Audio
		SetReadPos( nPos );
		for ( DWORD i = 0; i < 10000 && i < nSize; i++ ) {
			DWORD w;
			BYTE* header = reinterpret_cast<BYTE*>( &w );
			if ( !Bitstream.GetBytes( header, 4 ) )
				return false;
			if ( header[0] == 0xff && (header[1] & 0xf0) == 0xf0 ) { 
				// MPEG Audio, Layer 1,2,3 http://flavor.sourceforge.net/samples/mpeg1as.htm
				ReadSeek( -4 );
//				CMPGESAudioParser p;
				bool bOk = RawAudioFile( hti, GetReadPos() );
//				bool bOk = p.Parse( hti, 0x00, nSize - i ); 
				ParserFactory.Statistics( hti );
				return bOk;
			}
			ReadSeek( -3 );
		}
		return false;
	}

#if 0	// TODO hier fehlt der Check ob am Schluss noch Daten übrigbleiben...
	if ( nParentSize > 0 ) {
		hti = OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Chunk Size mismatch!" );
		if ( !Settings.bForceChunkSize && !ReadSeekFwdDump( nParentSize, hti ) )
			return false;
	}
#endif
	return true;
}

//////////////////////////////////////////////////////////////////////////////
// Transport Stream / Program Stream analysis: PSI/SI tables, elementary stream headers, timeline
// All decoders work on bounded memory buffers, file data never triggers ASSERTs (alerts instead).

static const DWORD MPG_MAX_PES_DECODE = 3;          // PES packets per stream analysed in detail
static const DWORD MPG_MAX_PES_BUFFER = 64 * 1024;  // bytes collected per PES packet for the ES analysis
static const DWORD MPG_MAX_SECTION = 4096;          // private sections (ISO 13818-1: section_length <= 4093)
static const DWORD MPG_MAX_SECTION_PSI = 1024;      // PAT, CAT, PMT (section_length <= 1021)
static const size_t MPG_MAX_PCR_SAMPLES = 200000;   // PCR samples kept for the accuracy estimate
static const size_t MPG_MAX_POSITIONS = 5;          // error positions remembered
static const QWORD MPG_PTS_MASK = 0x1FFFFFFFFull;   // 33 bit
static const QWORD MPG_PCR_MOD = 0x200000000ull * 300ull;

static const BYTE TK_UNKNOWN = 0;
static const BYTE TK_PAT = 1;
static const BYTE TK_CAT = 2;
static const BYTE TK_PMT = 3;
static const BYTE TK_NIT = 4;
static const BYTE TK_SDT = 5;
static const BYTE TK_EIT = 6;
static const BYTE TK_TDT = 7;
static const BYTE TK_ATSC = 8;
static const BYTE TK_SCTE35 = 9;
static const BYTE TK_ECM = 10;
static const BYTE TK_EMM = 11;
static const BYTE TK_PES = 20;
static const BYTE TK_OTHER = 21;
static const BYTE TK_NULL = 22;

static const int DC_PROGRAM = 0; // PMT program loop
static const int DC_ES = 1;      // PMT ES loop
static const int DC_CAT = 2;
static const int DC_SI = 3;      // DVB SI (NIT, SDT, EIT, TOT)
static const int DC_PSM = 4;     // Program Stream Map

static bool MPGIsPSIKind( BYTE n ) { return n >= TK_PAT && n <= TK_EMM; }

static WORD MPGBE16( const BYTE* p ) { return (WORD)((p[0] << 8) | p[1]); }
static DWORD MPGBE24( const BYTE* p ) { return ((DWORD)p[0] << 16) | ((DWORD)p[1] << 8) | (DWORD)p[2]; }
static DWORD MPGBE32( const BYTE* p ) { return ((DWORD)p[0] << 24) | ((DWORD)p[1] << 16) | ((DWORD)p[2] << 8) | (DWORD)p[3]; }

// CRC-32/MPEG-2, 0 over a section including its CRC_32
static DWORD MPGCRC32( const BYTE* p, size_t n ) { return codec::Crc32Mpeg2( p, n ); }

static std::string MPGHex( QWORD n, int nDigits )
{
	std::stringstream s;
	s.fill( '0' );
	s.flags( std::ios::right );
	s << std::hex << std::uppercase << std::setw( nDigits ) << n;
	return "0x" + s.str();
}

static std::string MPGFixed( double f, int nDecimals )
{
	std::stringstream s;
	s << std::fixed << std::setprecision( nDecimals ) << f;
	return s.str();
}

// 90 kHz timestamp as h:mm:ss.mmm
static std::string MPGTime90( QWORD n )
{
	const QWORD ms = n / 90;
	std::stringstream s;
	s.fill( '0' );
	s << (ms / 3600000) << ":" << std::setw( 2 ) << (ms / 60000 % 60) << ":" << std::setw( 2 ) << (ms / 1000 % 60) << "." << std::setw( 3 ) << (ms % 1000);
	return s.str();
}

static std::string MPGPTSString( QWORD n )
{
	return ToString( n ) + " (" + MPGTime90( n ) + ")";
}

static std::string MPGPositions( const std::vector<QWORD>& v, QWORD nTotal )
{
	std::string s;
	for ( size_t i = 0; i < v.size(); ++i )
		s += (i ? ", " : " (at ") + ToString( v[i] );
	if ( !v.empty() )
		s += (nTotal > v.size() ? ", ...)" : ")");
	return s;
}

// signed difference a - b of two 33 bit timestamps, wrap-around aware
static long long MPGPTSDelta( QWORD a, QWORD b )
{
	const QWORD d = (a - b) & MPG_PTS_MASK;
	return d >= 0x100000000ull ? (long long)d - 0x200000000ll : (long long)d;
}

static QWORD MPGReadPTS( const BYTE* p, bool& bMarkerError )
{
	if ( (p[0] & 1) == 0 || (p[2] & 1) == 0 || (p[4] & 1) == 0 )
		bMarkerError = true;
	return ((QWORD)((p[0] >> 1) & 0x07) << 30) | ((QWORD)p[1] << 22) | ((QWORD)(p[2] >> 1) << 15) | ((QWORD)p[3] << 7) | (QWORD)(p[4] >> 1);
}

static QWORD MPGReadPCR( const BYTE* p )
{
	const QWORD nBase = ((QWORD)p[0] << 25) | ((QWORD)p[1] << 17) | ((QWORD)p[2] << 9) | ((QWORD)p[3] << 1) | (QWORD)(p[4] >> 7);
	const QWORD nExt = ((QWORD)(p[4] & 0x01) << 8) | p[5];
	return nBase * 300 + nExt;
}

static std::string MPGPCRString( QWORD n )
{
	return ToString( n ) + " (" + MPGTime90( n / 300 ) + ")";
}

static std::string MPGLang( const BYTE* p )
{
	std::string s;
	for ( int i = 0; i < 3; ++i )
		s += (p[i] >= 0x20 && p[i] < 0x7F) ? (char)p[i] : '?';
	return s;
}

static std::string MPGFourCC( DWORD n )
{
	std::string s = "'";
	for ( int i = 3; i >= 0; --i ) {
		const BYTE b = (BYTE)(n >> (i * 8));
		s += (b >= 0x20 && b < 0x7F) ? (char)b : '.';
	}
	return s + "'";
}

static std::string MPGPrintable( const BYTE* p, DWORD n )
{
	std::string s;
	for ( DWORD i = 0; i < n; ++i )
		s += (p[i] >= 0x20 && p[i] < 0x7F) ? (char)p[i] : '.';
	return s;
}

static std::string MPGHexBytes( const BYTE* p, DWORD n, DWORD nMax )
{
	std::string s;
	for ( DWORD i = 0; i < n && i < nMax; ++i )
		s += MPGHex( p[i], 2 ).substr( 2 ) + (i + 1 < n ? " " : "");
	if ( n > nMax )
		s += "...";
	return s;
}

static void MPGAdd( CMPGParser::LINES& v, int nLevel, const std::string& s ) { v.push_back( std::make_pair( nLevel, s ) ); }

using MPGBitReader = codec::CBitReader; // MSB first, bounds checked (CodecCommon.h)

// Position of the next start code prefix 00 00 01 at or after nFrom, n if there is none
static DWORD MPGFindStartCode( const BYTE* p, DWORD n, DWORD nFrom ) { return (DWORD)codec::FindStartCode( p, n, nFrom ); }

// DVB SI text (EN 300 468 Annex A), the first byte selects the character table
static std::string MPGDVBString( const BYTE* p, DWORD n )
{
	if ( n == 0 )
		return std::string();
	DWORD i = 0;
	int nTable = 0; // 0: default table (shown as ISO-8859-1), 1..15: ISO-8859-x, 0x11: UCS-2, 0x15: UTF-8, -1: unsupported
	if ( p[0] < 0x20 ) {
		const BYTE b = p[0];
		i = 1;
		if ( b >= 0x01 && b <= 0x0B )
			nTable = b + 4;
		else if ( b == 0x10 ) {
			if ( n < 3 )
				return "[invalid character table selector]";
			nTable = MPGBE16( p + 1 );
			if ( nTable < 1 || nTable > 15 )
				nTable = -1;
			i = 3;
		} else if ( b == 0x11 || b == 0x15 )
			nTable = b;
		else
			nTable = -1;
		if ( nTable == -1 )
			return "[character table " + MPGHex( b, 2 ) + "] " + MPGHexBytes( p + i, n - i, 64 );
	}
	if ( nTable == 0x15 ) { // UTF-8, control characters dropped
		std::string s;
		for ( ; i < n; ++i )
			s += (p[i] < 0x20) ? ' ' : (char)p[i];
		return ToStringFromUTF8( s.c_str(), s.length() );
	}
	std::u16string w;
	if ( nTable == 0x11 ) { // UCS-2 big endian
		for ( ; i + 1 < n; i += 2 ) {
			const char16_t c = (char16_t)MPGBE16( p + i );
			if ( c >= 0x20 && (c < 0xE080 || c > 0xE09F) )
				w += c;
		}
		return ToStringFromUTF16( w.c_str(), w.length() );
	}
	for ( ; i < n; ++i ) {
		const BYTE b = p[i];
		char16_t c = 0;
		if ( b < 0x20 || b == 0x7F )
			continue;
		if ( b >= 0x80 && b <= 0x9F ) { // DVB control codes, 0x8A is CR/LF
			if ( b == 0x8A )
				w += u' ';
			continue;
		}
		if ( b < 0x80 || nTable == 0 || nTable == 1 )
			c = b;
		else if ( nTable == 15 ) {
			switch ( b ) {
			case 0xA4: c = 0x20AC; break;
			case 0xA6: c = 0x0160; break;
			case 0xA8: c = 0x0161; break;
			case 0xB4: c = 0x017D; break;
			case 0xB8: c = 0x017E; break;
			case 0xBC: c = 0x0152; break;
			case 0xBD: c = 0x0153; break;
			case 0xBE: c = 0x0178; break;
			default: c = b; break;
			}
		} else if ( nTable == 9 ) {
			switch ( b ) {
			case 0xD0: c = 0x011E; break;
			case 0xDD: c = 0x0130; break;
			case 0xDE: c = 0x015E; break;
			case 0xF0: c = 0x011F; break;
			case 0xFD: c = 0x0131; break;
			case 0xFE: c = 0x015F; break;
			default: c = b; break;
			}
		} else { // other ISO-8859 parts: upper half shown as hex
			const std::string sHex = "\\x" + MPGHex( b, 2 ).substr( 2 );
			for ( size_t k = 0; k < sHex.length(); ++k )
				w += (char16_t)sHex[k];
			continue;
		}
		w += c;
	}
	std::string s = ToStringFromUTF16( w.c_str(), w.length() );
	if ( nTable >= 2 && nTable <= 15 && nTable != 9 && nTable != 15 )
		s = "[ISO-8859-" + ToString( nTable ) + "] " + s;
	return s;
}

static std::string MPGBCD2( BYTE b )
{
	std::string s;
	s += (char)((b >> 4) <= 9 ? '0' + (b >> 4) : '?');
	s += (char)((b & 0x0F) <= 9 ? '0' + (b & 0x0F) : '?');
	return s;
}

static std::string MPGBCDTime( const BYTE* p ) // hh mm ss as 6 BCD digits
{
	return MPGBCD2( p[0] ) + ":" + MPGBCD2( p[1] ) + ":" + MPGBCD2( p[2] );
}

static std::string MPGDVBTime( const BYTE* p ) // 16 bit MJD + 24 bit BCD UTC (EN 300 468 Annex C)
{
	const DWORD mjd = MPGBE16( p );
	if ( mjd == 0xFFFF && p[2] == 0xFF && p[3] == 0xFF && p[4] == 0xFF )
		return "undefined";
	const int yp = (int)(((double)mjd - 15078.2) / 365.25);
	const int mp = (int)(((double)mjd - 14956.1 - (double)(int)(yp * 365.25)) / 30.6001);
	const int d = (int)mjd - 14956 - (int)(yp * 365.25) - (int)(mp * 30.6001);
	const int k = (mp == 14 || mp == 15) ? 1 : 0;
	const int y = yp + k + 1900, m = mp - 1 - k * 12;
	std::stringstream s;
	s.fill( '0' );
	s << std::setw( 4 ) << y << "-" << std::setw( 2 ) << m << "-" << std::setw( 2 ) << d << " " << MPGBCDTime( p + 2 );
	return s.str();
}

static std::string MPGDVDTime( const BYTE* p ) // DVD BCD time hh mm ss ff, frame rate in the upper bits of ff
{
	const BYTE r = (BYTE)(p[3] >> 6);
	return MPGBCD2( p[0] ) + ":" + MPGBCD2( p[1] ) + ":" + MPGBCD2( p[2] ) + "." + MPGBCD2( (BYTE)(p[3] & 0x3F) ) + (r == 1 ? " (25 fps)" : (r == 3 ? " (29.97 fps)" : ""));
}

static std::string MPGStreamTypeName( BYTE n, bool bBD )
{
	switch ( n ) {
	case 0x00: return "Reserved";
	case 0x01: return "MPEG-1 Video";
	case 0x02: return "MPEG-2 Video";
	case 0x03: return "MPEG-1 Audio";
	case 0x04: return "MPEG-2 Audio";
	case 0x05: return "Private Sections";
	case 0x06: return "PES Private Data";
	case 0x07: return "MHEG";
	case 0x08: return "DSM-CC";
	case 0x09: return "H.222.1";
	case 0x0A: return "DSM-CC Multiprotocol Encapsulation";
	case 0x0B: return "DSM-CC U-N Messages";
	case 0x0C: return "DSM-CC Stream Descriptors";
	case 0x0D: return "DSM-CC Sections";
	case 0x0E: return "Auxiliary";
	case 0x0F: return "AAC Audio (ADTS)";
	case 0x10: return "MPEG-4 Visual";
	case 0x11: return "AAC Audio (LATM)";
	case 0x12: return "MPEG-4 SL PES";
	case 0x13: return "MPEG-4 SL Sections";
	case 0x14: return "DSM-CC Synchronized Download";
	case 0x15: return "Metadata in PES";
	case 0x16: return "Metadata in Sections";
	case 0x17: return "Metadata in Data Carousel";
	case 0x18: return "Metadata in Object Carousel";
	case 0x19: return "Metadata in Synchronized Download";
	case 0x1A: return "IPMP";
	case 0x1B: return "H.264/AVC Video";
	case 0x1C: return "MPEG-4 Audio (raw)";
	case 0x1D: return "MPEG-4 Text";
	case 0x1E: return "MPEG-4 Auxiliary Video";
	case 0x1F: return "H.264 SVC";
	case 0x20: return "H.264 MVC";
	case 0x21: return "JPEG 2000 Video";
	case 0x22: return "MPEG-2 Video (3D additional view)";
	case 0x23: return "H.264 Video (3D additional view)";
	case 0x24: return "H.265/HEVC Video";
	case 0x25: return "HEVC Temporal Video Subset";
	case 0x26: return "H.264 MVCD Video";
	case 0x27: return "Timeline and External Media Information";
	case 0x2D: return "MPEG-H 3D Audio";
	case 0x32: return "JPEG XS Video";
	case 0x33: return "H.266/VVC Video";
	case 0x34: return "VVC Temporal Video Subset";
	case 0x35: return "EVC Video";
	case 0x42: return "AVS Video";
	case 0x7F: return "IPMP";
	case 0x80: return bBD ? "LPCM Audio (BD)" : "User Private (DigiCipher II Video)";
	case 0x81: return "AC-3 Audio (ATSC)";
	case 0x82: return bBD ? "DTS Audio (BD)" : "SCTE-27 Subtitles";
	case 0x83: return "Dolby TrueHD (BD)";
	case 0x84: return bBD ? "E-AC-3 Audio (BD)" : "SDDS Audio";
	case 0x85: return bBD ? "DTS-HD High Resolution (BD)" : "ATSC Program Identifier";
	case 0x86: return bBD ? "DTS-HD Master Audio (BD)" : "SCTE-35 Splice Information";
	case 0x87: return "E-AC-3 Audio (ATSC)";
	case 0x90: return "Presentation Graphics (PGS, BD)";
	case 0x91: return bBD ? "Interactive Graphics (BD)" : "ATSC DSM-CC";
	case 0x92: return "Text Subtitles (BD)";
	case 0xA1: return "E-AC-3 Secondary Audio (BD)";
	case 0xA2: return "DTS-HD Secondary Audio (BD)";
	case 0xD1: return "Dirac Video";
	case 0xEA: return "VC-1 Video";
	}
	return n >= 0x80 ? "User Private" : "Reserved";
}

static std::string MPGCodecName( CMPGParser::ECODEC e )
{
	switch ( e ) {
	case CMPGParser::ECODEC::EC_UNKNOWN: return "unknown";
	case CMPGParser::ECODEC::EC_PRIVATE: return "private data";
	case CMPGParser::ECODEC::EC_MPEG1V: return "MPEG-1 Video";
	case CMPGParser::ECODEC::EC_MPEG2V: return "MPEG-2 Video";
	case CMPGParser::ECODEC::EC_MPEG4V: return "MPEG-4 Visual";
	case CMPGParser::ECODEC::EC_H264: return "H.264/AVC";
	case CMPGParser::ECODEC::EC_HEVC: return "H.265/HEVC";
	case CMPGParser::ECODEC::EC_VVC: return "H.266/VVC";
	case CMPGParser::ECODEC::EC_VC1: return "VC-1";
	case CMPGParser::ECODEC::EC_JPEG2000: return "JPEG 2000";
	case CMPGParser::ECODEC::EC_MPEGA: return "MPEG Audio";
	case CMPGParser::ECODEC::EC_AAC_ADTS: return "AAC (ADTS)";
	case CMPGParser::ECODEC::EC_AAC_LATM: return "AAC (LATM/LOAS)";
	case CMPGParser::ECODEC::EC_AC3: return "AC-3";
	case CMPGParser::ECODEC::EC_EAC3: return "E-AC-3";
	case CMPGParser::ECODEC::EC_AC4: return "AC-4";
	case CMPGParser::ECODEC::EC_DTS: return "DTS";
	case CMPGParser::ECODEC::EC_TRUEHD: return "Dolby TrueHD";
	case CMPGParser::ECODEC::EC_LPCM: return "LPCM";
	case CMPGParser::ECODEC::EC_SMPTE302M: return "SMPTE 302M LPCM";
	case CMPGParser::ECODEC::EC_OPUS: return "Opus";
	case CMPGParser::ECODEC::EC_DVBSUB: return "DVB Subtitles";
	case CMPGParser::ECODEC::EC_TELETEXT: return "EBU Teletext";
	case CMPGParser::ECODEC::EC_PGS: return "PGS Subtitles";
	case CMPGParser::ECODEC::EC_SUBPIC: return "DVD Subpicture";
	case CMPGParser::ECODEC::EC_SCTE27: return "SCTE-27 Subtitles";
	case CMPGParser::ECODEC::EC_SCTE35: return "SCTE-35 Splice Information";
	case CMPGParser::ECODEC::EC_METADATA: return "Metadata";
	case CMPGParser::ECODEC::EC_AV1: return "AV1";
	}
	return "?";
}

static bool MPGIsVideo( CMPGParser::ECODEC e )
{
	return e == CMPGParser::ECODEC::EC_MPEG1V || e == CMPGParser::ECODEC::EC_MPEG2V || e == CMPGParser::ECODEC::EC_MPEG4V || e == CMPGParser::ECODEC::EC_H264
		|| e == CMPGParser::ECODEC::EC_HEVC || e == CMPGParser::ECODEC::EC_VVC || e == CMPGParser::ECODEC::EC_VC1 || e == CMPGParser::ECODEC::EC_JPEG2000 || e == CMPGParser::ECODEC::EC_AV1;
}

static bool MPGIsAudio( CMPGParser::ECODEC e )
{
	return e == CMPGParser::ECODEC::EC_MPEGA || e == CMPGParser::ECODEC::EC_AAC_ADTS || e == CMPGParser::ECODEC::EC_AAC_LATM || e == CMPGParser::ECODEC::EC_AC3
		|| e == CMPGParser::ECODEC::EC_EAC3 || e == CMPGParser::ECODEC::EC_AC4 || e == CMPGParser::ECODEC::EC_DTS || e == CMPGParser::ECODEC::EC_TRUEHD
		|| e == CMPGParser::ECODEC::EC_LPCM || e == CMPGParser::ECODEC::EC_SMPTE302M || e == CMPGParser::ECODEC::EC_OPUS;
}

static bool MPGHasDecoder( CMPGParser::ECODEC e )
{
	switch ( e ) {
	case CMPGParser::ECODEC::EC_MPEG1V: case CMPGParser::ECODEC::EC_MPEG2V: case CMPGParser::ECODEC::EC_MPEG4V: case CMPGParser::ECODEC::EC_H264: case CMPGParser::ECODEC::EC_HEVC: case CMPGParser::ECODEC::EC_VVC: case CMPGParser::ECODEC::EC_VC1:
	case CMPGParser::ECODEC::EC_MPEGA: case CMPGParser::ECODEC::EC_AAC_ADTS: case CMPGParser::ECODEC::EC_AAC_LATM: case CMPGParser::ECODEC::EC_AC3: case CMPGParser::ECODEC::EC_EAC3:
	case CMPGParser::ECODEC::EC_DTS: case CMPGParser::ECODEC::EC_TRUEHD: case CMPGParser::ECODEC::EC_LPCM: case CMPGParser::ECODEC::EC_SMPTE302M: case CMPGParser::ECODEC::EC_DVBSUB: case CMPGParser::ECODEC::EC_TELETEXT: case CMPGParser::ECODEC::EC_PGS:
		return true;
	default:
		return false;
	}
}

static bool MPGCompatible( CMPGParser::ECODEC a, CMPGParser::ECODEC b )
{
	if ( a == b )
		return true;
	const bool bMPV = (a == CMPGParser::ECODEC::EC_MPEG1V || a == CMPGParser::ECODEC::EC_MPEG2V) && (b == CMPGParser::ECODEC::EC_MPEG1V || b == CMPGParser::ECODEC::EC_MPEG2V);
	const bool bDolby = (a == CMPGParser::ECODEC::EC_AC3 || a == CMPGParser::ECODEC::EC_EAC3 || a == CMPGParser::ECODEC::EC_TRUEHD) && (b == CMPGParser::ECODEC::EC_AC3 || b == CMPGParser::ECODEC::EC_EAC3 || b == CMPGParser::ECODEC::EC_TRUEHD);
	const bool bAAC = (a == CMPGParser::ECODEC::EC_AAC_ADTS || a == CMPGParser::ECODEC::EC_AAC_LATM) && (b == CMPGParser::ECODEC::EC_AAC_ADTS || b == CMPGParser::ECODEC::EC_AAC_LATM);
	return bMPV || bDolby || bAAC;
}

static CMPGParser::ECODEC MPGCodecFromStreamType( BYTE st, const CMPGParser::ESDESC& d, bool bBD )
{
	typedef CMPGParser::ECODEC E;
	switch ( st ) {
	case 0x01: return E::EC_MPEG1V;
	case 0x02: return E::EC_MPEG2V;
	case 0x03: case 0x04: return E::EC_MPEGA;
	case 0x0F: return E::EC_AAC_ADTS;
	case 0x10: return E::EC_MPEG4V;
	case 0x11: return E::EC_AAC_LATM;
	case 0x15: return E::EC_METADATA;
	case 0x1B: case 0x1F: case 0x20: return E::EC_H264;
	case 0x21: return E::EC_JPEG2000;
	case 0x24: case 0x25: return E::EC_HEVC;
	case 0x33: case 0x34: return E::EC_VVC;
	case 0x81: return E::EC_AC3;
	case 0x83: return E::EC_TRUEHD;
	case 0x87: case 0xA1: return E::EC_EAC3;
	case 0xA2: return E::EC_DTS;
	case 0x90: return E::EC_PGS;
	case 0xEA: return E::EC_VC1;
	case 0x80: if ( bBD ) return E::EC_LPCM; break;
	case 0x82: return bBD ? E::EC_DTS : E::EC_SCTE27;
	case 0x84: if ( bBD ) return E::EC_EAC3; break;
	case 0x85: if ( bBD ) return E::EC_DTS; break;
	case 0x86: return (bBD && !d.bCUEI) ? E::EC_DTS : E::EC_SCTE35;
	default: break;
	}
	if ( st != 0x06 && st < 0x80 )
		return E::EC_UNKNOWN;
	if ( d.bEAC3 ) return E::EC_EAC3;
	if ( d.bAC3 ) return E::EC_AC3;
	if ( d.bDTS ) return E::EC_DTS;
	if ( d.bAAC ) return E::EC_AAC_ADTS;
	if ( d.bDVBSub ) return E::EC_DVBSUB;
	if ( d.bTeletext ) return E::EC_TELETEXT;
	switch ( d.nRegistration ) {
	case 0x41432D33: return E::EC_AC3; // 'AC-3'
	case 0x45414333: return E::EC_EAC3; // 'EAC3'
	case 0x41432D34: return E::EC_AC4; // 'AC-4'
	case 0x44545331: case 0x44545332: case 0x44545333: return E::EC_DTS; // 'DTS1' 'DTS2' 'DTS3'
	case 0x48455643: return E::EC_HEVC; // 'HEVC'
	case 0x4F707573: return E::EC_OPUS; // 'Opus'
	case 0x42535344: return E::EC_SMPTE302M; // 'BSSD'
	case 0x56432D31: return E::EC_VC1; // 'VC-1'
	case 0x41563031: return E::EC_AV1; // 'AV01' (AOM AV1 in MPEG-2 TS, stream_type 0x06)
	case 0x4B4C5641: case 0x49443320: return E::EC_METADATA; // 'KLVA' 'ID3 '
	default: break;
	}
	return E::EC_PRIVATE;
}

static std::string MPGFormatIdentifierName( DWORD n )
{
	switch ( n ) {
	case 0x41432D33: return "Dolby AC-3";
	case 0x45414333: return "Dolby E-AC-3";
	case 0x41432D34: return "Dolby AC-4";
	case 0x44545331: return "DTS (512 samples)";
	case 0x44545332: return "DTS (1024 samples)";
	case 0x44545333: return "DTS (2048 samples)";
	case 0x48455643: return "HEVC";
	case 0x4F707573: return "Opus";
	case 0x42535344: return "SMPTE 302M AES3 audio";
	case 0x56432D31: return "VC-1";
	case 0x4B4C5641: return "SMPTE KLV metadata";
	case 0x49443320: return "ID3 timed metadata";
	case 0x43554549: return "SCTE-35 cue messages";
	case 0x48444D56: return "Blu-ray (HDMV)";
	case 0x48445052: return "Blu-ray (HDPR)";
	case 0x47413934: return "ATSC";
	case 0x53435445: return "SCTE";
	case 0x64726163: return "Dirac";
	case 0x6D6C7061: return "Dolby TrueHD";
	case 0x41565356: return "AVS Video";
	case 0x54534856: return "DV";
	default: return "";
	}
}

static std::string MPGDescriptorName( BYTE n )
{
	static constexpr const char* asMPEG[] = { "reserved", "reserved", "video_stream", "audio_stream", "hierarchy", "registration", "data_stream_alignment",
		"target_background_grid", "video_window", "CA", "ISO_639_language", "system_clock", "multiplex_buffer_utilization", "copyright",
		"maximum_bitrate", "private_data_indicator", "smoothing_buffer", "STD", "IBP", "carousel_identifier", "association_tag",
		"deferred_association_tags", "reserved", "NPT_reference", "NPT_endpoint", "stream_mode", "stream_event", "MPEG-4_video",
		"MPEG-4_audio", "IOD", "SL", "FMC", "External_ES_ID", "MuxCode", "FmxBufferSize", "multiplexbuffer",
		"content_labeling", "metadata_pointer", "metadata", "metadata_STD", "AVC_video", "IPMP", "AVC_timing_and_HRD",
		"MPEG-2_AAC_audio", "FlexMuxTiming", "MPEG-4_text", "MPEG-4_audio_extension", "auxiliary_video_stream", "SVC_extension",
		"MVC_extension", "J2K_video", "MVC_operation_point", "MPEG2_stereoscopic_video_format", "stereoscopic_program_info",
		"stereoscopic_video_info", "transport_profile", "HEVC_video", "VVC_video", "EVC_video", "reserved", "reserved",
		"reserved", "reserved", "extension" };
	static constexpr const char* asDVB[] = { "network_name", "service_list", "stuffing", "satellite_delivery_system", "cable_delivery_system",
		"VBI_data", "VBI_teletext", "bouquet_name", "service", "country_availability", "linkage", "NVOD_reference",
		"time_shifted_service", "short_event", "extended_event", "time_shifted_event", "component", "mosaic", "stream_identifier",
		"CA_identifier", "content", "parental_rating", "teletext", "telephone", "local_time_offset", "subtitling",
		"terrestrial_delivery_system", "multilingual_network_name", "multilingual_bouquet_name", "multilingual_service_name",
		"multilingual_component", "private_data_specifier", "service_move", "short_smoothing_buffer", "frequency_list",
		"partial_transport_stream", "data_broadcast", "scrambling", "data_broadcast_id", "transport_stream", "DSNG", "PDC",
		"AC-3", "ancillary_data", "cell_list", "cell_frequency_link", "announcement_support", "application_signalling",
		"adaptation_field_data", "service_identifier", "service_availability", "default_authority", "related_content", "TVA_id",
		"content_identifier", "time_slice_fec_identifier", "ECM_repetition_rate", "S2_satellite_delivery_system", "enhanced_AC-3",
		"DTS", "AAC", "XAIT_location", "FTA_content_management", "extension" };
	if ( n < 0x40 )
		return asMPEG[n];
	if ( n < 0x80 )
		return asDVB[n - 0x40];
	switch ( n ) {
	case 0x81: return "AC-3_audio (ATSC)";
	case 0x86: return "caption_service (ATSC)";
	case 0x87: return "content_advisory (ATSC)";
	case 0x8A: return "cue_identifier (SCTE-35)";
	case 0xA0: return "extended_channel_name (ATSC)";
	case 0xA1: return "service_location (ATSC)";
	case 0xCC: return "E-AC-3_audio (ATSC)";
	default: return n == 0xFF ? "forbidden" : "user private";
	}
}

static std::string MPGCASystemName( WORD n )
{
	switch ( n >> 8 ) {
	case 0x01: return "Seca/Mediaguard";
	case 0x05: return "Viaccess";
	case 0x06: return "Irdeto";
	case 0x07: return "DigiCipher II";
	case 0x09: return "NDS Videoguard";
	case 0x0B: return "Conax";
	case 0x0D: return "CryptoWorks";
	case 0x0E: return "PowerVu";
	case 0x10: return "Tandberg";
	case 0x17: return "BetaCrypt";
	case 0x18: return "Nagravision";
	case 0x22: return "Codicrypt";
	case 0x26: return "BISS";
	case 0x56: return n == 0x5601 ? "Verimatrix" : "";
	default: break;
	}
	if ( n >= 0x4AE0 && n <= 0x4AE1 ) return "DRE-Crypt";
	if ( n == 0x4AEE || n == 0x5581 ) return "Bulcrypt";
	if ( n >= 0x4AD0 && n <= 0x4AD1 ) return "XCrypt";
	if ( n == 0x4ADC ) return "SafeView";
	return "";
}

static std::string MPGTableName( BYTE t )
{
	switch ( t ) {
	case 0x00: return "PAT";
	case 0x01: return "CAT";
	case 0x02: return "PMT";
	case 0x03: return "TSDT";
	case 0x04: case 0x05: return "ISO/IEC 14496 Section";
	case 0x06: return "Metadata Section";
	case 0x40: return "NIT (actual network)";
	case 0x41: return "NIT (other network)";
	case 0x42: return "SDT (actual TS)";
	case 0x46: return "SDT (other TS)";
	case 0x4A: return "BAT";
	case 0x4E: return "EIT present/following (actual TS)";
	case 0x4F: return "EIT present/following (other TS)";
	case 0x70: return "TDT";
	case 0x71: return "RST";
	case 0x72: return "ST";
	case 0x73: return "TOT";
	case 0x74: return "AIT";
	case 0x7E: return "DIT";
	case 0x7F: return "SIT";
	case 0xC7: return "ATSC MGT";
	case 0xC8: return "ATSC TVCT";
	case 0xC9: return "ATSC CVCT";
	case 0xCA: return "ATSC RRT";
	case 0xCB: return "ATSC EIT";
	case 0xCC: return "ATSC ETT";
	case 0xCD: return "ATSC STT";
	case 0xD3: return "ATSC DCCT";
	case 0xD4: return "ATSC DCCSCT";
	case 0xFC: return "SCTE-35 splice_info_section";
	default: break;
	}
	if ( t >= 0x38 && t <= 0x3F ) return "DSM-CC Section";
	if ( t >= 0x50 && t <= 0x5F ) return "EIT schedule (actual TS)";
	if ( t >= 0x60 && t <= 0x6F ) return "EIT schedule (other TS)";
	if ( t >= 0x80 && t <= 0x8F ) return "CA message (ECM/EMM)";
	return "Table";
}

static std::string MPGRunningStatus( BYTE n )
{
	static constexpr const char* as[] = { "undefined", "not running", "starts in a few seconds", "pausing", "running", "service off-air", "reserved", "reserved" };
	return ToString( (int)n ) + " (" + as[n & 7] + ")";
}

static std::string MPGServiceType( BYTE n )
{
	switch ( n ) {
	case 0x01: return "digital television";
	case 0x02: return "digital radio";
	case 0x03: return "teletext";
	case 0x0A: return "advanced codec digital radio";
	case 0x0C: return "data broadcast";
	case 0x11: return "MPEG-2 HD digital television";
	case 0x16: return "H.264/AVC SD digital television";
	case 0x19: return "H.264/AVC HD digital television";
	case 0x1F: return "HEVC digital television";
	case 0x20: return "HEVC UHD digital television (HDR/HFR)";
	default: return "";
	}
}

static std::string MPGAudioType( BYTE n )
{
	switch ( n ) {
	case 0: return "undefined";
	case 1: return "clean effects";
	case 2: return "hearing impaired";
	case 3: return "visual impaired commentary";
	default: return "reserved";
	}
}

//////////////////////////////////////////////////////////////////////////////
// Elementary stream header decoders (memory buffers, results as text lines)

struct MPGPESHeader {
	BYTE nStreamId = 0;
	WORD nLength = 0;
	DWORD nHeaderSize = 0;
	bool bMPEG2 = false, bPTS = false, bDTS = false, bMarkerError = false, bFlagsError = false, bDataAlignment = false;
	BYTE nScrambling = 0;
	QWORD nPTS = 0, nDTS = 0;
};

static bool MPGHasPESExtension( BYTE sid )
{
	return !(sid == PROGRAM_STREAM_MAP || sid == PADDING_STREAM || sid == PRIVATE_STREAM_2 || sid == ECM_STREAM || sid == EMM_STREAM
		|| sid == PROGRAM_STREAM_DIRECTORY || sid == DSMCC_STREAM || sid == ITUTRECH222TYPEE_STREAM);
}

// PES packet header (MPEG-2 or MPEG-1 syntax), n: available bytes
static bool MPGParsePESHeader( const BYTE* p, DWORD n, MPGPESHeader& h )
{
	h = MPGPESHeader();
	if ( n < 6 || p[0] != 0 || p[1] != 0 || p[2] != 1 )
		return false;
	h.nStreamId = p[3];
	h.nLength = MPGBE16( p + 4 );
	h.nHeaderSize = 6;
	if ( !MPGHasPESExtension( h.nStreamId ) )
		return true;
	if ( n >= 9 && (p[6] & 0xC0) == 0x80 ) {
		h.bMPEG2 = true;
		h.nScrambling = (BYTE)((p[6] >> 4) & 0x03);
		h.bDataAlignment = (p[6] & 0x04) != 0;
		const BYTE f = p[7];
		const DWORD hl = p[8];
		h.nHeaderSize = 9 + hl;
		if ( (f & 0xC0) == 0x40 )
			h.bFlagsError = true;
		if ( (f & 0x80) && hl >= 5 && n >= 14 ) {
			h.bPTS = true;
			h.nPTS = MPGReadPTS( p + 9, h.bMarkerError );
			if ( (f & 0xC0) == 0xC0 && hl >= 10 && n >= 19 ) {
				h.bDTS = true;
				h.nDTS = MPGReadPTS( p + 14, h.bMarkerError );
			}
		}
		return true;
	}
	DWORD o = 6; // MPEG-1 packet header
	while ( o < n && p[o] == 0xFF && o < 6 + 16 )
		++o;
	if ( o + 2 <= n && (p[o] & 0xC0) == 0x40 )
		o += 2; // STD buffer
	if ( o < n ) {
		if ( (p[o] & 0xF0) == 0x20 && o + 5 <= n ) {
			h.bPTS = true;
			h.nPTS = MPGReadPTS( p + o, h.bMarkerError );
			o += 5;
		} else if ( (p[o] & 0xF0) == 0x30 && o + 10 <= n ) {
			h.bPTS = h.bDTS = true;
			h.nPTS = MPGReadPTS( p + o, h.bMarkerError );
			h.nDTS = MPGReadPTS( p + o + 5, h.bMarkerError );
			o += 10;
		} else if ( p[o] == 0x0F )
			o += 1;
		else
			h.bFlagsError = true;
	}
	h.nHeaderSize = o;
	return true;
}

// Calls f( nal_start, nal_end ) for every NAL unit of an Annex B byte stream
template<typename F> static DWORD MPGForEachNal( const BYTE* p, DWORD n, F f )
{
	DWORD nCount = 0;
	for ( DWORD i = MPGFindStartCode( p, n, 0 ); i < n && nCount < 100000; ) {
		const DWORD nStart = i + 3;
		const DWORD j = MPGFindStartCode( p, n, nStart );
		DWORD nEnd = j;
		if ( j < n )
			while ( nEnd > nStart && p[nEnd - 1] == 0 )
				--nEnd; // zero_byte of the next 4 byte start code
		if ( nStart < n ) {
			++nCount;
			f( nStart, nEnd );
		}
		i = j;
	}
	return nCount;
}

// HEVC_video_descriptor: profile, tier and level
static std::string MPGHEVCPTLString( DWORD nProfile, DWORD nTier, DWORD nLevel )
{
	const char* sz = codec::HevcProfileName( nProfile );
	return std::string( sz ? sz : "Unknown" ) + " profile (" + ToString( nProfile ) + "), " + (nTier ? "High" : "Main") + " tier, level " + MPGFixed( nLevel / 30.0, 1 );
}

static codec::EH26x MPGH26xOf( CMPGParser::ECODEC e )
{
	return e == CMPGParser::ECODEC::EC_H264 ? codec::EH26x::Avc : (e == CMPGParser::ECODEC::EC_HEVC ? codec::EH26x::Hevc : codec::EH26x::Vvc);
}

// H.264/HEVC/VVC PES payload (Annex B): parameter sets, SEI and the pictures, decoded by the shared codec module (CodecH26x.h)
static bool MPGDecodeH26x( codec::EH26x eCodec, const BYTE* p, DWORD n, codec::CCodecOutput& out )
{
	codec::CH26xStream s( eCodec );
	const unsigned nHdr = codec::NalHeaderSize( eCodec );
	const unsigned nAud = eCodec == codec::EH26x::Avc ? 9u : (eCodec == codec::EH26x::Hevc ? 35u : 20u);
	bool bAUDFirst = false, bForbidden = false;
	DWORD nIndex = 0;
	MPGForEachNal( p, n, [&]( DWORD a, DWORD e ) {
		if ( e < a + nHdr )
			return;
		const BYTE* h = p + a;
		if ( (h[0] & 0x80) || (nHdr == 2 && (h[1] & 0x07) == 0) )
			bForbidden = true;
		const unsigned t = codec::NalUnitType( eCodec, h );
		if ( nIndex++ == 0 && t == nAud )
			bAUDFirst = true;
		bool bDecode = false; // parameter sets and SEI
		switch ( eCodec ) {
		case codec::EH26x::Avc: bDecode = t == 6 || t == 7 || t == 8 || t == 13 || t == 15; break;
		case codec::EH26x::Hevc: bDecode = (t >= 32 && t <= 34) || t == 39 || t == 40; break;
		default: bDecode = (t >= 14 && t <= 16) || t == 23 || t == 24; break;
		}
		if ( bDecode && !bForbidden )
			s.DecodeNal( std::span<const BYTE>( h, e - a ), out );
	} );
	if ( !bForbidden ) {
		codec::CCodecOutput tr;
		s.Frame( std::span<const BYTE>( p, n ), -1, &tr, false );
		for ( const auto& l : tr.Lines() )
			out.Value( 3, "PES payload: " + l.sText );
	} else
		out.Alert( codec::ESeverity::Warning, "NAL unit header with forbidden_zero_bit set" + std::string( nHdr == 2 ? " or temporal_id_plus1 = 0" : "" ) + " (not " + codec::H26xName( eCodec ) + "?)" );
	return s.HasSps() || (bAUDFirst && !bForbidden);
}

static codec::EVideo MPGVideoOf( CMPGParser::ECODEC e )
{
	switch ( e ) {
	case CMPGParser::ECODEC::EC_MPEG1V: return codec::EVideo::Mpeg1;
	case CMPGParser::ECODEC::EC_MPEG2V: return codec::EVideo::Mpeg2;
	case CMPGParser::ECODEC::EC_MPEG4V: return codec::EVideo::Mpeg4;
	case CMPGParser::ECODEC::EC_VC1: return codec::EVideo::Vc1Adv;
	case CMPGParser::ECODEC::EC_H264: return codec::EVideo::Avc;
	case CMPGParser::ECODEC::EC_HEVC: return codec::EVideo::Hevc;
	case CMPGParser::ECODEC::EC_VVC: return codec::EVideo::Vvc;
	default: return codec::EVideo::Unknown;
	}
}

// MPEG-1/2 video, MPEG-4 Visual, VC-1 PES payload: headers and pictures, decoded by the shared codec module (CodecVideo.h)
static bool MPGDecodeVideo( codec::EVideo e, const BYTE* p, DWORD n, codec::CCodecOutput& out )
{
	std::unique_ptr<codec::CVideoStream> s = codec::CreateVideoStream( e );
	if ( !s )
		return false;
	codec::CCodecOutput cfg;
	if ( !s->Config( std::span<const BYTE>( p, n ), &cfg ) )
		return false;
	out = std::move( cfg );
	codec::CCodecOutput tr;
	s->Frame( std::span<const BYTE>( p, n ), -1, &tr );
	for ( const auto& l : tr.Lines() )
		out.Value( 3, "PES payload: " + l.sText );
	return true;
}

// MPEG audio, AAC, AC-3, DTS, TrueHD: shared codec module (CodecAudio.h)
using MPGMPAFrame = codec::MpaHeader;
static bool MPGParseMPAFrame( const BYTE* p, MPGMPAFrame& h, DWORD nFreeSize ) { return codec::ParseMpaHeader( p, h, nFreeSize ); }
using MPGADTSFrame = codec::AdtsHeader;
static bool MPGParseADTSFrame( const BYTE* p, MPGADTSFrame& h ) { return codec::ParseAdtsHeader( p, 7, h ); }

static bool MPGSameADTSStream( const MPGADTSFrame& a, const MPGADTSFrame& b )
{
	return a.nID == b.nID && a.nProfile == b.nProfile && a.nSFI == b.nSFI && a.nChannels == b.nChannels;
}

static std::string MPGAACObjectTypeName( DWORD n ) { return codec::AacObjectTypeName( n ); }

// codec output lines as MPG text lines (level 0: warning, -1: error)
static void MPGAddOutput( CMPGParser::LINES& v, const codec::CCodecOutput& out )
{
	for ( const codec::CCodecLine& l : out.Lines() )
		MPGAdd( v, l.eSeverity == codec::ESeverity::None || l.eSeverity == codec::ESeverity::Info ? l.nLevel : (l.eSeverity == codec::ESeverity::Error ? -1 : 0), l.sText );
}

struct MPGLATMConfig { bool bValid = false; DWORD nAOT = 0, nSampleRate = 0, nChannels = 0, nExtAOT = 0, nExtSampleRate = 0, nSubFrames = 1, nSamples = 1024; };

// StreamMuxConfig at the start of an AudioMuxElement (p: behind the 3 byte LOAS header)
static bool MPGDecodeLATMConfig( const BYTE* p, DWORD n, MPGLATMConfig& c, CMPGParser::LINES& v )
{
	codec::CCodecOutput out;
	codec::AacConfig a;
	unsigned nSub = 1;
	const bool bOK = codec::DecodeLatmConfig( std::span<const BYTE>( p, n ), out, a, nSub );
	MPGAddOutput( v, out );
	c.bValid = bOK && a.bValid;
	c.nAOT = a.nAot;
	c.nSampleRate = a.nSampleRate;
	c.nChannels = a.nChannelConfig;
	c.nExtAOT = a.nExtAot ? (a.bPs ? 29u : 5u) : 0u;
	c.nExtSampleRate = a.nExtSampleRate;
	c.nSubFrames = nSub;
	c.nSamples = a.nFrameLength;
	return c.bValid;
}

static codec::EAudio MPGAudioOf( CMPGParser::ECODEC e )
{
	typedef CMPGParser::ECODEC E;
	switch ( e ) {
	case E::EC_MPEGA: return codec::EAudio::Mpa;
	case E::EC_AAC_ADTS: return codec::EAudio::AacAdts;
	case E::EC_AAC_LATM: return codec::EAudio::AacLatm;
	case E::EC_AC3: return codec::EAudio::Ac3;
	case E::EC_EAC3: return codec::EAudio::Eac3;
	case E::EC_DTS: return codec::EAudio::Dts;
	case E::EC_TRUEHD: return codec::EAudio::TrueHd;
	default: return codec::EAudio::Unknown;
	}
}
static bool MPGDecodeDVBSub( const BYTE* p, DWORD n, CMPGParser::LINES& v )
{
	if ( n < 2 || p[0] != 0x20 || p[1] != 0x00 )
		return false;
	std::map<BYTE, DWORD> m;
	DWORD o = 2, nPage = 0xFFFF;
	while ( o + 6 <= n && p[o] == 0x0F ) {
		++m[p[o + 1]];
		nPage = MPGBE16( p + o + 2 );
		o += 6u + MPGBE16( p + o + 4 );
	}
	std::string s;
	for ( std::map<BYTE, DWORD>::const_iterator it = m.begin(); it != m.end(); ++it ) {
		const BYTE t = it->first;
		const char* sName = t == 0x10 ? "page composition" : t == 0x11 ? "region composition" : t == 0x12 ? "CLUT definition" : t == 0x13 ? "object data"
			: t == 0x14 ? "display definition" : t == 0x15 ? "disparity signalling" : t == 0x80 ? "end of display set" : "other";
		s += (s.empty() ? "" : ", ") + std::string( sName ) + " " + ToString( it->second );
	}
	MPGAdd( v, 2, "DVB subtitle PES: data_identifier 0x20, subtitle_stream_id 0" + (nPage != 0xFFFF ? ", page_id " + ToString( nPage ) : "") );
	if ( !s.empty() )
		MPGAdd( v, 3, "Segments: " + s );
	if ( o < n && p[o] != 0xFF )
		MPGAdd( v, 3, "end_of_PES_data_field_marker missing" );
	return true;
}

static bool MPGDecodeTeletext( const BYTE* p, DWORD n, CMPGParser::LINES& v )
{
	if ( n < 1 || p[0] < 0x10 || p[0] > 0x1F )
		return false;
	DWORD nSub = 0, nText = 0, nStuff = 0, nOther = 0;
	for ( DWORD o = 1; o + 2 <= n; o += 2u + p[o + 1] ) {
		switch ( p[o] ) {
		case 0x02: ++nText; break;
		case 0x03: ++nSub; break;
		case 0xFF: ++nStuff; break;
		default: ++nOther; break;
		}
	}
	MPGAdd( v, 2, "EBU Teletext PES: data_identifier " + MPGHex( p[0], 2 ) + ", data units: teletext " + ToString( nText ) + ", subtitle " + ToString( nSub ) + ", stuffing " + ToString( nStuff ) + ", other " + ToString( nOther ) );
	return true;
}

static bool MPGDecodePGS( const BYTE* p, DWORD n, CMPGParser::LINES& v )
{
	std::map<BYTE, DWORD> m;
	DWORD o = 0;
	while ( o + 3 <= n ) {
		const BYTE t = p[o];
		if ( t < 0x14 || (t > 0x18 && t != 0x80) )
			break;
		++m[t];
		o += 3u + MPGBE16( p + o + 1 );
	}
	if ( m.empty() )
		return false;
	std::string s;
	for ( std::map<BYTE, DWORD>::const_iterator it = m.begin(); it != m.end(); ++it ) {
		const BYTE t = it->first;
		s += (s.empty() ? "" : ", ") + std::string( t == 0x14 ? "PDS" : t == 0x15 ? "ODS" : t == 0x16 ? "PCS" : t == 0x17 ? "WDS" : t == 0x80 ? "END" : "other" ) + " " + ToString( it->second );
	}
	MPGAdd( v, 2, "PGS segments: " + s );
	return true;
}

static CMPGParser::ECODEC MPGDetectES( const BYTE* p, DWORD n )
{
	typedef CMPGParser::ECODEC E;
	if ( n >= 5 && p[0] == 0 && p[1] == 0 && (p[2] == 1 || (p[2] == 0 && p[3] == 1)) ) {
		const DWORD o = (p[2] == 1) ? 3 : 4;
		if ( o + 2 > n )
			return E::EC_UNKNOWN;
		const BYTE b = p[o], b2 = p[o + 1];
		if ( b == 0xB3 || b == 0xB8 || b == 0xB5 || (b == 0x00 && o == 3) )
			return E::EC_MPEG2V;
		if ( b == 0x0F || b == 0x0E )
			return E::EC_VC1;
		if ( b2 == 0x01 && (b == 0x40 || b == 0x42 || b == 0x44 || b == 0x46 || b == 0x4E || b == 0x26 || b == 0x28 || b == 0x2A || b == 0x02) )
			return E::EC_HEVC;
		const BYTE t = (BYTE)(b & 0x1F);
		if ( (b & 0x80) == 0 && (t == 9 || t == 7 || t == 6 || t == 1 || t == 5 || t == 8) )
			return E::EC_H264;
		return E::EC_UNKNOWN;
	}
	if ( n >= 6 && p[0] == 0x0B && p[1] == 0x77 )
		return (p[5] >> 3) <= 10 ? E::EC_AC3 : E::EC_EAC3;
	if ( n >= 4 && MPGBE32( p ) == 0x7FFE8001 )
		return E::EC_DTS;
	if ( n >= 2 && p[0] == 0xFF && (p[1] & 0xF6) == 0xF0 )
		return E::EC_AAC_ADTS;
	if ( n >= 4 && p[0] == 0xFF && (p[1] & 0xE0) == 0xE0 && (p[1] & 0x06) != 0 ) {
		codec::MpaHeader h;
		if ( codec::ParseMpaHeader( p, h ) && !h.bFree )
			return E::EC_MPEGA;
	}
	if ( n >= 3 && p[0] == 0x56 && (p[1] & 0xE0) == 0xE0 )
		return E::EC_AAC_LATM;
	if ( n >= 8 && MPGBE32( p + 4 ) == 0xF8726FBA )
		return E::EC_TRUEHD;
	if ( n >= 3 && p[0] == 0x20 && p[1] == 0x00 && p[2] == 0x0F )
		return E::EC_DVBSUB;
	if ( n >= 2 && p[0] >= 0x10 && p[0] <= 0x1F && (p[1] == 0x02 || p[1] == 0x03 || p[1] == 0xFF) )
		return E::EC_TELETEXT;
	return E::EC_UNKNOWN;
}

static bool MPGDecodeES( CMPGParser::ECODEC e, const BYTE* p, DWORD n, CMPGParser::LINES& v, codec::CCodecOutput& out )
{
	typedef CMPGParser::ECODEC E;
	switch ( e ) {
	case E::EC_H264: case E::EC_HEVC: case E::EC_VVC: return MPGDecodeH26x( MPGH26xOf( e ), p, n, out );
	case E::EC_MPEG1V: case E::EC_MPEG2V: case E::EC_MPEG4V: case E::EC_VC1: return MPGDecodeVideo( MPGVideoOf( e ), p, n, out );
	case E::EC_MPEGA: case E::EC_AAC_ADTS: case E::EC_AAC_LATM: case E::EC_AC3: case E::EC_EAC3: case E::EC_DTS: case E::EC_TRUEHD:
		return codec::DecodeAudioFrames( MPGAudioOf( e ), std::span<const BYTE>( p, n ), out );
	case E::EC_LPCM: return n >= 4 && codec::DecodeBdLpcmHeader( std::span<const BYTE>( p, n ), out );
	case E::EC_SMPTE302M: return n >= 4 && codec::DecodeAes3Header( std::span<const BYTE>( p, n ), out );
	case E::EC_DVBSUB: return MPGDecodeDVBSub( p, n, v );
	case E::EC_TELETEXT: return MPGDecodeTeletext( p, n, v );
	case E::EC_PGS: return MPGDecodePGS( p, n, v );
	case E::EC_METADATA:
		if ( n >= 3 && p[0] == 'I' && p[1] == 'D' && p[2] == '3' ) {
			MPGAdd( v, 2, "ID3 tag (timed metadata)" );
			return true;
		}
		return false;
	default:
		return false;
	}
}

//////////////////////////////////////////////////////////////////////////////
// Shared helpers

const BYTE* CMPGParser::BlockGet( BLOCK& b, QWORD nPos, DWORD n ) const
{
	if ( b.nLen > 0 && nPos >= b.nPos && nPos + n <= b.nPos + b.nLen )
		return b.v.data() + (size_t)(nPos - b.nPos);
	const QWORD nFileSize = GetReadFileSize();
	if ( nPos + n > nFileSize )
		return nullptr;
	if ( b.v.size() < n )
		b.v.resize( n );
	const DWORD nRead = (DWORD)std::min<QWORD>( b.v.size(), nFileSize - nPos );
	b.nLen = 0;
	if ( !SetReadPos( nPos ) || !ReadN( b.v.data(), nRead ) )
		return nullptr;
	b.nPos = nPos;
	b.nLen = nRead;
	return b.v.data();
}

// File position of the next 00 00 01 nCode at or after nFrom, the file size if there is none
QWORD CMPGParser::BlockFindStartCode( BLOCK& b, QWORD nFrom, BYTE nCode ) const
{
	const QWORD nFileSize = GetReadFileSize();
	for ( QWORD nBase = nFrom; nBase + 4 <= nFileSize; ) {
		const DWORD n = (DWORD)std::min<QWORD>( 65536, nFileSize - nBase );
		const BYTE* p = BlockGet( b, nBase, n );
		if ( !p )
			break;
		for ( DWORD i = 0; i + 4 <= n; ++i )
			if ( p[i] == 0 && p[i + 1] == 0 && p[i + 2] == 1 && p[i + 3] == nCode )
				return nBase + i;
		nBase += n - 3;
	}
	return nFileSize;
}

void CMPGParser::PrintLines( int hti, const LINES& v, int nLevelOffset ) const
{
	for ( LINES::const_iterator it = v.begin(); it != v.end(); ++it ) {
		if ( it->first == 0 )
			OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_WARNING, it->second );
		else if ( it->first < 0 )
			OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, it->second );
		else
			OSNodeCreateValue( hti, it->first + nLevelOffset, it->second );
	}
}

// Decodes the beginning of a PES payload, warns if the bitstream does not match the declared stream type
void CMPGParser::ESDecode( int hti, ECODEC eExpected, BYTE nStreamId, const BYTE* p, DWORD n, ESSTATE& es ) const
{
	++es.nDecoded;
	LINES v;
	ECODEC e = eExpected;
	if ( e == ECODEC::EC_UNKNOWN || e == ECODEC::EC_PRIVATE ) {
		e = MPGDetectES( p, n );
		if ( e == ECODEC::EC_UNKNOWN && (nStreamId & 0xE0) == 0xC0 )
			e = ECODEC::EC_MPEGA;
		if ( e != ECODEC::EC_UNKNOWN )
			MPGAdd( v, 2, "Detected from the payload: " + MPGCodecName( e ) );
		if ( es.eDetected == ECODEC::EC_UNKNOWN )
			es.eDetected = e;
	}
	codec::CCodecOutput out;
	const bool bOK = MPGDecodeES( e, p, n, v, out );
	PrintLines( hti, v, es.bOK ? 1 : 0 ); // details of later packets one verbosity level higher
	EmitCodecOutput( hti, out, es.bOK ? 1 : 0 );
	if ( bOK ) {
		es.bOK = true;
		return;
	}
	if ( !MPGHasDecoder( e ) ) {
		if ( e != ECODEC::EC_UNKNOWN )
			OSNodeCreateValue( hti, 3, "No payload decoder for " + MPGCodecName( e ) );
		return;
	}
	OSNodeCreateValue( hti, 3, "No " + MPGCodecName( e ) + " header found in " + ToString( n ) + " bytes" );
	if ( !es.bOK && !es.bWarned && e == eExpected ) {
		const ECODEC d = MPGDetectES( p, n );
		if ( d != ECODEC::EC_UNKNOWN && !MPGCompatible( d, e ) ) {
			OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_WARNING, "Stream is declared as " + MPGCodecName( e ) + ", but the payload looks like " + MPGCodecName( d ) );
			es.bWarned = true;
		}
	}
}

/*static*/ void CMPGParser::TimelineNote( MPGTIMELINE& t, QWORD nPos, bool bPTS, QWORD nPTS, bool bDTS, QWORD nDTS, bool bCheckOrder )
{
	++t.nPES;
	if ( !bPTS )
		return;
	++t.nPTS;
	if ( !t.bHave ) {
		t.bHave = true;
		t.nFirstRaw = t.nLastRaw = nPTS;
		t.nLast = t.nMin = t.nMax = 0;
	} else {
		const long long d = MPGPTSDelta( nPTS, t.nLastRaw );
		t.nLast += d;
		t.nLastRaw = nPTS;
		t.nMin = std::min( t.nMin, t.nLast );
		t.nMax = std::max( t.nMax, t.nLast );
		if ( d > 90000 ) {
			++t.nGaps;
			if ( t.vGapPos.size() < MPG_MAX_POSITIONS )
				t.vGapPos.push_back( nPos );
		}
	}
	if ( bDTS ) {
		++t.nDTS;
		if ( MPGPTSDelta( nPTS, nDTS ) < 0 ) {
			++t.nDTSAfterPTS;
			if ( t.vDTSPos.size() < MPG_MAX_POSITIONS )
				t.vDTSPos.push_back( nPos );
		}
	}
	if ( bCheckOrder ) { // decoding order: DTS if present, else PTS (= DTS)
		const QWORD nDecode = bDTS ? nDTS : nPTS;
		if ( t.bHaveDecode && MPGPTSDelta( nDecode, t.nLastDecodeRaw ) < 0 ) {
			++t.nBackwards;
			if ( t.vBackPos.size() < MPG_MAX_POSITIONS )
				t.vBackPos.push_back( nPos );
		}
		t.bHaveDecode = true;
		t.nLastDecodeRaw = nDecode;
	}
}

void CMPGParser::TimelinePrint( int hti, const MPGTIMELINE& t ) const
{
	if ( !t.bHave ) {
		OSNodeCreateValue( hti, 2, "PES packets: " + ToString( t.nPES ) + ", no PTS" );
		return;
	}
	OSNodeCreateValue( hti, 1, "PTS first " + MPGPTSString( t.nFirstRaw ) + ", last " + MPGPTSString( t.nLastRaw ) + ", duration " + MPGTime90( (QWORD)(t.nMax - t.nMin) ) );
	OSNodeCreateValue( hti, 2, "PES packets: " + ToString( t.nPES ) + ", with PTS " + ToString( t.nPTS ) + ", with DTS " + ToString( t.nDTS ) );
	if ( t.nGaps > 0 )
		OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_WARNING, "PTS gaps > 1 s: " + ToString( t.nGaps ) + MPGPositions( t.vGapPos, t.nGaps ) );
	if ( t.nBackwards > 0 )
		OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_WARNING, "Decoding timestamps (DTS, or PTS without DTS) going backwards: " + ToString( t.nBackwards ) + MPGPositions( t.vBackPos, t.nBackwards ) );
	if ( t.nDTSAfterPTS > 0 )
		OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "DTS > PTS: " + ToString( t.nDTSAfterPTS ) + MPGPositions( t.vDTSPos, t.nDTSAfterPTS ) );
}

//////////////////////////////////////////////////////////////////////////////
// Transport Stream

bool CMPGParser::ParseTransportDump( int hti )
{ // http://happy.emu.id.au/lab/tut/dttb/dtbtut4d.htm
	DWORD nPrefix = 0, nSuffix = 0;
	if ( m_eMPEG_TYPE == CMPGParser::MPEG_TYPE::MT_TS_M2TS )
		nPrefix = 4; // TP_extra_header (copy permission, arrival time stamp)
	else if ( m_eMPEG_TYPE == CMPGParser::MPEG_TYPE::MT_TS_DVB )
		nSuffix = 16; // Reed-Solomon parity after the packet
	else if ( m_eMPEG_TYPE == CMPGParser::MPEG_TYPE::MT_TS_ATSC )
		nSuffix = 20;
	const DWORD nPaketSize = 188 + nPrefix + nSuffix;
	m_nTSPaketSize = nPaketSize;
	m_htiTS = hti;
	m_bTSBluRay = (m_eMPEG_TYPE == CMPGParser::MPEG_TYPE::MT_TS_M2TS);
	const QWORD nFileSize = GetReadFileSize();
	BLOCK b;
	b.v.resize( (size_t)nPaketSize * 512 );
	QWORD nPos = GetReadPos();
	if ( nPrefix > 0 && nPos >= nPrefix && nPos + nPrefix < nFileSize ) { // the probe may stop at the sync byte instead of the TP_extra_header
		const BYTE* p = BlockGet( b, nPos, nPrefix + 1 );
		if ( p && p[0] == TRANSPORT_SYNC_BYTE && p[nPrefix] != TRANSPORT_SYNC_BYTE )
			nPos -= nPrefix;
	}
	QWORD nCount = 0;
	while (nPos < nFileSize) {
		if ( nCount > Settings.nTraceMoviEntries && Settings.nFastmodeCount > 0 && nCount > Settings.nFastmodeCount ) {
			m_bTSFastStop = true;
			break;
		}
		if ( nFileSize - nPos < nPaketSize ) {
			OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_WARNING, "Truncated last packet: " + ToString( nFileSize - nPos ) + " bytes at " + ToString( nPos ) );
			break;
		}
		const BYTE* buf = BlockGet( b, nPos, nPaketSize );
		if ( !buf )
			break;
		const BYTE* p = buf + nPrefix;
		if ( p[0] != TRANSPORT_SYNC_BYTE ) {
			const QWORD nNext = TSResync( b, nPos + 1, nPaketSize, nPrefix );
			++m_nTSSyncLoss;
			m_nTSSyncSkipped += nNext - nPos;
			if ( m_nTSSyncLoss <= MPG_MAX_POSITIONS )
				OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Sync byte 0x47 missing at " + ToString( nPos + nPrefix ) + ", skipped " + ToString( nNext - nPos ) + " bytes to resynchronize" );
			nPos = nNext;
			for ( std::map<WORD, TSPID>::iterator it = m_mTSPID.begin(); it != m_mTSPID.end(); ++it )
				it->second.bLastPCR = false; // byte positions are not continuous: new PCR segment
			continue;
		}
		if ( nPrefix > 0 ) { // arrival time stamp (27 MHz, 30 bit)
			const DWORD nATS = MPGBE32( buf ) & 0x3FFFFFFF;
			if ( m_bTSHaveATS )
				m_nTSATS += (nATS - m_nTSLastATS) & 0x3FFFFFFF;
			m_bTSHaveATS = true;
			m_nTSLastATS = nATS;
		}
		if ( (nCount & 0x3FF) == 0 )
			OSStatsSet( nPos );
		TSPacket( hti, p, nPos + nPrefix, nCount <= Settings.nTraceMoviEntries, nCount, nPrefix > 0 ? buf : nullptr );
		++nCount;
		++m_nTSPackets;
		nPos += nPaketSize;
	}
	SetReadPos( std::min( nPos, nFileSize ) );
	TSSummary( hti );
	return true;
}

// Next packet start after a sync loss: sync byte confirmed by the following packet, the file size if there is none
QWORD CMPGParser::TSResync( BLOCK& b, QWORD nFrom, DWORD nPaketSize, DWORD nPrefix ) const
{
	const QWORD nFileSize = GetReadFileSize();
	const DWORD nChunk = 65536;
	for ( QWORD nBase = nFrom; nBase + nPrefix < nFileSize; nBase += nChunk ) {
		const DWORD n = (DWORD)std::min<QWORD>( (QWORD)nChunk + nPaketSize + 8, nFileSize - nBase );
		const BYTE* p = BlockGet( b, nBase, n );
		if ( !p )
			break;
		for ( DWORD i = 0; i < nChunk && i + nPrefix < n; ++i ) {
			if ( p[i + nPrefix] != TRANSPORT_SYNC_BYTE )
				continue;
			if ( i + nPrefix + nPaketSize < n ) {
				if ( p[i + nPrefix + nPaketSize] == TRANSPORT_SYNC_BYTE )
					return nBase + i;
			} else
				return nBase + i; // last packet of the file
		}
	}
	return nFileSize;
}

CMPGParser::TSPID& CMPGParser::TSGetPID( WORD pid )
{
	std::map<WORD, TSPID>::iterator it = m_mTSPID.find( pid );
	if ( it != m_mTSPID.end() )
		return it->second;
	TSPID& t = m_mTSPID[pid];
	switch ( pid ) {
	case 0x0000: t.nKind = TK_PAT; break;
	case 0x0001: t.nKind = TK_CAT; break;
	case 0x0010: t.nKind = TK_NIT; break;
	case 0x0011: t.nKind = TK_SDT; break;
	case 0x0012: t.nKind = TK_EIT; break;
	case 0x0014: t.nKind = TK_TDT; break;
	case 0x1FFB: t.nKind = TK_ATSC; break;
	case 0x1FFF: t.nKind = TK_NULL; break;
	default: break;
	}
	return t;
}

void CMPGParser::TSRegisterPSI( WORD pid, BYTE nKind, WORD nProgram )
{
	if ( pid == 0x1FFF || (pid < 0x0010 && nKind != TK_CAT) || pid == 0x1FFB ) {
		OSNodeCreateAlert( m_htiTS, CIOService::EPRIORITY::EP_WARNING, "Table signalled on reserved PID " + MPGHex( pid, 4 ) + ", ignored" );
		return;
	}
	TSPID& t = TSGetPID( pid );
	if ( t.nKind == nKind ) {
		t.nProgram = nProgram;
		return;
	}
	if ( t.nKind != TK_UNKNOWN && (pid < 0x0020 || MPGIsPSIKind( t.nKind )) ) {
		OSNodeCreateAlert( m_htiTS, CIOService::EPRIORITY::EP_WARNING, "PID " + MPGHex( pid, 4 ) + " is already used as " + TSPIDLabel( pid ) + ", not redefined" );
		return;
	}
	t.nKind = nKind;
	t.nProgram = nProgram;
	t.bPES = false;
	t.vPES.clear();
}

std::string CMPGParser::TSPIDLabel( WORD pid )
{
	const TSPID& t = TSGetPID( pid );
	switch ( t.nKind ) {
	case TK_PAT: return "PAT";
	case TK_CAT: return "CAT";
	case TK_PMT: return "PMT (program " + ToString( t.nProgram ) + ")";
	case TK_NIT: return "NIT";
	case TK_SDT: return "SDT/BAT";
	case TK_EIT: return "EIT";
	case TK_TDT: return "TDT/TOT";
	case TK_ATSC: return "ATSC PSIP";
	case TK_SCTE35: return "SCTE-35 (program " + ToString( t.nProgram ) + ")";
	case TK_ECM: return "ECM";
	case TK_EMM: return "EMM";
	case TK_NULL: return "Nullpacket";
	case TK_PES: case TK_OTHER: return t.sLabel.empty() ? std::string( "PES" ) : t.sLabel;
	default: return pid < 0x0010 ? "reserved" : (pid < 0x0020 ? "DVB SI" : "");
	}
}

void CMPGParser::TSNotePCR( TSPID& t, QWORD nPCR, QWORD nPos, bool bDisc ) const
{
	nPCR %= MPG_PCR_MOD;
	++t.nPCR;
	bool bNewSegment = !t.bLastPCR;
	if ( t.bLastPCR ) {
		const QWORD d = (nPCR + MPG_PCR_MOD - t.nLastPCR) % MPG_PCR_MOD;
		if ( bDisc ) {
			++t.nPCRDiscFlag;
			bNewSegment = true;
		} else if ( d == 0 || d > 27000000ull ) { // backwards, repeated or > 1 s
			++t.nPCRJumps;
			if ( t.vPCRJumpPos.size() < MPG_MAX_POSITIONS )
				t.vPCRJumpPos.push_back( nPos );
			bNewSegment = true;
		} else {
			const double ms = (double)d / 27000.0;
			if ( t.nInt == 0 || ms < t.fIntMin )
				t.fIntMin = ms;
			if ( t.nInt == 0 || ms > t.fIntMax )
				t.fIntMax = ms;
			t.fIntSum += ms;
			++t.nInt;
			t.nIntPackets += m_nTSPackets - t.nLastPCRPacket;
			if ( ms > 40.0 ) {
				++t.nIntGT40;
				if ( t.vPCRGT40Pos.size() < MPG_MAX_POSITIONS )
					t.vPCRGT40Pos.push_back( nPos );
			}
			if ( ms > 100.0 )
				++t.nIntGT100;
			t.fPCRUnwrapped += (double)d;
		}
	}
	if ( bNewSegment ) {
		++t.nPCRSeg;
		t.fPCRUnwrapped = (double)nPCR;
	}
	t.bLastPCR = true;
	t.nLastPCR = nPCR;
	t.nLastPCRPacket = m_nTSPackets;
	if ( t.vPCR.size() < MPG_MAX_PCR_SAMPLES ) {
		PCRSAMPLE s;
		s.x = m_bTSHaveATS ? (double)m_nTSATS : (double)nPos;
		s.y = t.fPCRUnwrapped;
		s.nSeg = t.nPCRSeg;
		t.vPCR.push_back( s );
	}
}

void CMPGParser::TSPacket( int hti, const BYTE* p, QWORD nPos, bool bTrace, QWORD nIndex, const BYTE* pPrefix )
{
	const bool bTEI = (p[1] & 0x80) != 0, bPUSI = (p[1] & 0x40) != 0, bPrio = (p[1] & 0x20) != 0;
	const WORD pid = (WORD)(((p[1] & 0x1F) << 8) | p[2]);
	const BYTE tsc = (BYTE)(p[3] >> 6), afc = (BYTE)((p[3] >> 4) & 0x03), cc = (BYTE)(p[3] & 0x0F);
	TSPID& t = TSGetPID( pid );
	++t.nPackets;
	if ( t.nPackets == 1 )
		t.nFirstPos = nPos;
	if ( bTEI )
		++t.nTEI;
	if ( tsc != 0 )
		++t.nScrambled;
	const BYTE afl = (afc & 0x02) ? p[4] : (BYTE)0;
	const bool bDisc = (afc & 0x02) && afl > 0 && (p[5] & 0x80) != 0;

	// continuity_counter: +1 per packet with payload, unchanged without payload, one duplicate allowed (ISO 13818-1 2.4.3.3)
	std::string sCC;
	bool bCCError = false, bDup = false;
	if ( pid == 0x1FFF )
		sCC = " (null packet, not checked)";
	else if ( t.nLastCC < 0 )
		sCC = " (first)";
	else if ( bDisc )
		sCC = " (discontinuity_indicator set)";
	else if ( afc & 0x01 ) {
		if ( cc == ((t.nLastCC + 1) & 0x0F) )
			sCC = " (ok)";
		else if ( cc == t.nLastCC && !t.bLastDup ) {
			sCC = " (duplicate packet)";
			bDup = true;
			++t.nDuplicates;
		} else {
			bCCError = true;
			sCC = " (error, expected " + ToString( (t.nLastCC + 1) & 0x0F ) + ")";
		}
	} else if ( cc != t.nLastCC ) {
		bCCError = true;
		sCC = " (error, packet without payload must repeat " + ToString( t.nLastCC ) + ")";
	} else
		sCC = " (ok, no payload)";
	t.bLastDup = bDup;
	if ( bCCError ) {
		++t.nCCErrors;
		if ( t.vCCErrPos.size() < MPG_MAX_POSITIONS )
			t.vCCErrPos.push_back( nPos );
	}
	if ( pid != 0x1FFF )
		t.nLastCC = cc;

	int hticur = 0;
	if ( bTrace ) {
		hticur = OSNodeCreate( hti, nPos, "Sync Byte #" + ToString( nIndex ), "0x47", (QWORD)m_nTSPaketSize );
		if ( bPUSI )
			OSNodeAppendImportant( hticur );
		if ( pPrefix )
			OSNodeCreateValue( hticur, 3, "TP_extra_header: copy_permission_indicator " + ToString( pPrefix[0] >> 6 ) + ", arrival_time_stamp " + ToString( MPGBE32( pPrefix ) & 0x3FFFFFFF ) );
		OSNodeCreateValue( hticur, 3, "Transport Error Indicator: " + ToString( bTEI ) );
		OSNodeCreateValue( hticur, 3, "Payload Unit Start Indicator (PES header or start of PSI table): " + ToString( bPUSI ) );
		OSNodeCreateValue( hticur, 3, "Transport Priority: " + ToString( bPrio ) );
		const std::string sLabel = TSPIDLabel( pid );
		OSNodeCreateValue( hticur, 3, "PID: " + MPGHex( pid, 4 ) + (sLabel.empty() ? "" : " (" + sLabel + ")") );
		OSNodeCreateValue( hticur, 3, "Transport Scrambling Control: " + ToString( (int)tsc ) );
		OSNodeCreateValue( hticur, 3, "Adaption Field Control: " + ToString( (int)afc ) );
		OSNodeCreateValue( hticur, 3, "Continuity Counter: " + ToString( (int)cc ) + sCC );
		if ( bTEI )
			OSNodeCreateAlert( hticur, CIOService::EPRIORITY::EP_ERROR, "Transport Error Indicator set" );
		if ( bCCError )
			OSNodeCreateAlert( hticur, CIOService::EPRIORITY::EP_WARNING, "Continuity counter error" );
	}

	DWORD nOff = 4;
	if ( afc & 0x02 ) {
		const int htiaf = bTrace ? OSNodeCreate( hticur, nPos + 4, "Adaption Field", "", (QWORD)afl + 1 ) : 0;
		if ( bTrace )
			OSNodeCreateValue( htiaf, 3, "Adaption Field Length: " + ToString( (int)afl ) );
		if ( (afc == 0x02 && afl != 183) || (afc == 0x03 && afl > 182) ) {
			++m_nTSAFErrors;
			if ( bTrace )
				OSNodeCreateAlert( htiaf, CIOService::EPRIORITY::EP_ERROR, "Invalid adaptation_field_length " + ToString( (int)afl ) + " for adaptation_field_control " + ToString( (int)afc ) );
		}
		const DWORD nEnd = std::min<DWORD>( 5u + afl, 188u );
		nOff = nEnd;
		if ( afl > 0 ) {
			const BYTE f = p[5];
			const bool bPCR = (f & 0x10) != 0, bOPCR = (f & 0x08) != 0, bSplice = (f & 0x04) != 0, bPriv = (f & 0x02) != 0, bExt = (f & 0x01) != 0;
			if ( bTrace ) {
				OSNodeCreateValue( htiaf, 3, "Discontinuity Indicator: " + ToString( bDisc ) );
				OSNodeCreateValue( htiaf, 3, "Random Access Indicator: " + ToString( (f & 0x40) != 0 ) );
				OSNodeCreateValue( htiaf, 3, "Elem Stream Priority Indicator: " + ToString( (f & 0x20) != 0 ) );
				OSNodeCreateValue( htiaf, 3, "PCR_flag: " + ToString( bPCR ) );
				OSNodeCreateValue( htiaf, 3, "OPCR_flag: " + ToString( bOPCR ) );
				OSNodeCreateValue( htiaf, 3, "splicing_point_flag: " + ToString( bSplice ) );
				OSNodeCreateValue( htiaf, 3, "transport_private_data_flag: " + ToString( bPriv ) );
				OSNodeCreateValue( htiaf, 3, "adaptation_field_extension_flag: " + ToString( bExt ) );
			}
			DWORD o = 6;
			if ( bPCR ) {
				if ( o + 6 <= nEnd ) {
					const QWORD pcr = MPGReadPCR( p + o );
					if ( !bDup )
						TSNotePCR( t, pcr, nPos, bDisc );
					if ( bTrace )
						OSNodeCreateValue( htiaf, 3, "PCR: " + MPGPCRString( pcr ) );
				} else if ( bTrace )
					OSNodeCreateAlert( htiaf, CIOService::EPRIORITY::EP_ERROR, "PCR does not fit into the adaptation field" );
				o += 6;
			}
			if ( bOPCR ) {
				if ( o + 6 <= nEnd && bTrace )
					OSNodeCreateValue( htiaf, 3, "OPCR: " + MPGPCRString( MPGReadPCR( p + o ) ) );
				o += 6;
			}
			if ( bSplice ) {
				if ( o + 1 <= nEnd && bTrace )
					OSNodeCreateValue( htiaf, 3, "Splice Countdown: " + ToString( (int)(signed char)p[o] ) );
				o += 1;
			}
			if ( bPriv && o + 1 <= nEnd ) {
				const DWORD l = p[o];
				if ( o + 1 + l > nEnd ) {
					if ( bTrace )
						OSNodeCreateAlert( htiaf, CIOService::EPRIORITY::EP_ERROR, "transport_private_data_length " + ToString( l ) + " exceeds the adaptation field" );
				} else if ( bTrace ) {
					const int htitmp = OSNodeCreate( htiaf, nPos + o, "Transport Private Data", "", (QWORD)l + 1 );
					OSNodeCreateValue( htitmp, 3, "Length: " + ToString( l ) );
					if ( Settings.nVerbosity > 2 )
						DumpBytes( p + o + 1, l, htitmp );
				}
				o += 1 + l;
			}
			if ( bExt && o + 1 <= nEnd ) {
				const DWORD l = p[o];
				if ( o + 1 + l > nEnd ) {
					if ( bTrace )
						OSNodeCreateAlert( htiaf, CIOService::EPRIORITY::EP_ERROR, "adaptation_field_extension_length " + ToString( l ) + " exceeds the adaptation field" );
				} else if ( bTrace && l >= 1 ) {
					const BYTE ef = p[o + 1];
					const int htitmp = OSNodeCreate( htiaf, nPos + o, "Adaption Field Extension", "", (QWORD)l + 1 );
					OSNodeCreateValue( htitmp, 3, "ltw_flag: " + ToString( (ef & 0x80) != 0 ) + ", piecewise_rate_flag: " + ToString( (ef & 0x40) != 0 ) + ", seamless_splice_flag: " + ToString( (ef & 0x20) != 0 ) );
					DWORD q = o + 2;
					const DWORD qEnd = o + 1 + l;
					if ( (ef & 0x80) && q + 2 <= qEnd ) {
						OSNodeCreateValue( htitmp, 3, "ltw_valid_flag: " + ToString( p[q] >> 7 ) + ", ltw_offset: " + ToString( MPGBE16( p + q ) & 0x7FFF ) );
						q += 2;
					}
					if ( (ef & 0x40) && q + 3 <= qEnd ) {
						OSNodeCreateValue( htitmp, 3, "piecewise_rate: " + ToString( MPGBE24( p + q ) & 0x3FFFFF ) );
						q += 3;
					}
					if ( (ef & 0x20) && q + 5 <= qEnd ) {
						bool bMarker = false;
						OSNodeCreateValue( htitmp, 3, "Splicetype: " + ToString( p[q] >> 4 ) + ", DTS_next_AU: " + MPGPTSString( MPGReadPTS( p + q, bMarker ) ) );
					}
				}
				o += 1 + l;
			}
			if ( o > nEnd && bTrace )
				OSNodeCreateAlert( htiaf, CIOService::EPRIORITY::EP_ERROR, "Adaptation field flags require more bytes than adaptation_field_length provides" );
			else if ( o < nEnd && bTrace )
				OSNodeCreateValue( htiaf, 4, "Stuffing: " + ToString( nEnd - o ) + " bytes" );
		}
	} else if ( afc == 0x00 ) {
		++m_nTSAFErrors;
		if ( bTrace )
			OSNodeCreateAlert( hticur, CIOService::EPRIORITY::EP_ERROR, "Unexpected Adaption Field Type: 0 (reserved), packet discarded" );
		return;
	}

	if ( !(afc & 0x01) || nOff >= 188 )
		return;
	const BYTE* pl = p + nOff;
	const DWORD nl = 188 - nOff;
	t.nPayloadBytes += nl;
	int htipl = 0;
	if ( bTrace ) {
		htipl = OSNodeCreate( hticur, nPos + nOff, "Payload", TSPIDLabel( pid ), (QWORD)nl );
		if ( bDup )
			OSNodeCreateValue( htipl, 3, "Duplicate packet, payload ignored" );
		if ( Settings.nVerbosity > 3 )
			DumpBytes( pl, nl, htipl );
	}
	if ( bDup || pid == 0x1FFF )
		return;
	if ( MPGIsPSIKind( t.nKind ) )
		TSFeedPSI( t, pid, pl, nl, bPUSI, nPos, htipl, bCCError );
	else if ( tsc != 0 ) {
		if ( bTrace )
			OSNodeCreateValue( htipl, 3, "Scrambled payload" );
	} else if ( t.nKind == TK_PES )
		TSFeedPES( t, pid, pl, nl, bPUSI, nPos, htipl, bCCError, bTrace );
	else if ( t.nKind == TK_UNKNOWN && pid >= 0x0020 && bPUSI && nl >= 4 && pl[0] == 0 && pl[1] == 0 && pl[2] == 1 && pl[3] >= 0xBC ) {
		t.nKind = TK_PES; // PES on a PID not (yet) announced by a PMT
		if ( (pl[3] & 0xE0) == 0xC0 )
			t.eCodec = ECODEC::EC_MPEGA;
		else if ( pl[3] == PRIVATE_STREAM_1 )
			t.eCodec = ECODEC::EC_PRIVATE;
		t.sLabel = "PES stream_id " + MPGHex( pl[3], 2 ) + " (not in PMT)";
		TSFeedPES( t, pid, pl, nl, bPUSI, nPos, htipl, bCCError, bTrace );
	} else if ( bTrace && t.nKind == TK_UNKNOWN && bPUSI )
		OSNodeCreateValue( htipl, 3, "PID not (yet) signalled in PAT/PMT" );
}

void CMPGParser::TSFeedPSI( TSPID& t, WORD pid, const BYTE* p, DWORD n, bool bPUSI, QWORD nPos, int htipl, bool bCCError )
{
	if ( bCCError && t.bSection ) { // the section can not be completed
		t.bSection = false;
		t.vSection.clear();
		++m_nTSSectionErrors;
	}
	if ( bPUSI ) {
		if ( n < 1 )
			return;
		const DWORD nPointer = p[0];
		if ( htipl )
			OSNodeCreateValue( htipl, 3, "pointer_field: " + ToString( nPointer ) );
		if ( 1 + nPointer > n ) {
			++m_nTSSectionErrors;
			if ( htipl || t.nSectionErrors++ < MPG_MAX_POSITIONS )
				OSNodeCreateAlert( htipl ? htipl : m_htiTS, CIOService::EPRIORITY::EP_ERROR, "PID " + MPGHex( pid, 4 ) + ": pointer_field " + ToString( nPointer ) + " points beyond the packet payload at " + ToString( nPos ) );
			t.bSection = false;
			t.vSection.clear();
			return;
		}
		if ( t.bSection ) {
			TSSectionBytes( t, pid, p + 1, nPointer, false, nPos );
			if ( t.bSection ) {
				++m_nTSSectionErrors;
				if ( htipl || t.nSectionErrors++ < MPG_MAX_POSITIONS )
					OSNodeCreateAlert( htipl ? htipl : m_htiTS, CIOService::EPRIORITY::EP_WARNING, "PID " + MPGHex( pid, 4 ) + ": section incomplete when the next section starts at " + ToString( nPos ) );
				t.bSection = false;
				t.vSection.clear();
			}
		}
		TSSectionBytes( t, pid, p + 1 + nPointer, n - 1 - nPointer, true, nPos );
	} else if ( t.bSection )
		TSSectionBytes( t, pid, p, n, false, nPos );
}

void CMPGParser::TSSectionBytes( TSPID& t, WORD pid, const BYTE* p, DWORD n, bool bAllowStart, QWORD nPos )
{
	DWORD i = 0;
	while ( i < n ) {
		if ( !t.bSection ) {
			if ( !bAllowStart || p[i] == 0xFF )
				return; // stuffing
			t.bSection = true;
			t.vSection.clear();
			t.nSectionPos = nPos;
		}
		if ( t.vSection.size() < 3 ) {
			t.vSection.push_back( p[i++] );
			if ( t.vSection.size() < 3 )
				continue;
		}
		const DWORD nTotal = 3u + (MPGBE16( &t.vSection[1] ) & 0x0FFFu);
		const DWORD nCap = (t.nKind == TK_PAT || t.nKind == TK_PMT || t.nKind == TK_CAT) ? MPG_MAX_SECTION_PSI : MPG_MAX_SECTION;
		if ( nTotal > nCap ) {
			++m_nTSSectionErrors;
			if ( t.nSectionErrors++ < MPG_MAX_POSITIONS )
				OSNodeCreateAlert( m_htiTS, CIOService::EPRIORITY::EP_ERROR, "PID " + MPGHex( pid, 4 ) + ": section_length " + ToString( nTotal - 3 ) + " exceeds the maximum of " + ToString( nCap - 3 ) + " at " + ToString( t.nSectionPos ) + ", section discarded" );
			t.bSection = false;
			t.vSection.clear();
			return;
		}
		if ( t.vSection.size() < nTotal ) {
			const DWORD nTake = std::min<DWORD>( nTotal - (DWORD)t.vSection.size(), n - i );
			t.vSection.insert( t.vSection.end(), p + i, p + i + nTake );
			i += nTake;
		}
		if ( t.vSection.size() == nTotal ) {
			std::vector<BYTE> v;
			v.swap( t.vSection );
			t.bSection = false;
			TSSection( pid, v.data(), nTotal, t.nSectionPos );
		}
	}
}

void CMPGParser::TSSection( WORD pid, const BYTE* p, DWORD n, QWORD nPos )
{
	if ( n < 3 )
		return;
	const BYTE tid = p[0];
	if ( tid == 0xFF )
		return; // stuffing table
	if ( tid >= 0x50 && tid <= 0x6F ) {
		++m_nTSEITSchedule; // EIT schedule: counted only
		return;
	}
	const bool bSSI = (p[1] & 0x80) != 0;
	const bool bHasCRC = bSSI || tid == 0x73 || tid == 0xFC;
	const std::string sName = MPGTableName( tid );
	if ( bHasCRC && n < (bSSI ? 12u : 7u) ) {
		++m_nTSSectionErrors;
		OSNodeCreateAlert( m_htiTS, CIOService::EPRIORITY::EP_ERROR, sName + " on PID " + MPGHex( pid, 4 ) + " at " + ToString( nPos ) + ": section too short (" + ToString( n ) + " bytes)" );
		return;
	}
	if ( !bSSI && (tid <= 0x02 || (tid >= 0x40 && tid <= 0x4F)) ) {
		++m_nTSSectionErrors;
		OSNodeCreateAlert( m_htiTS, CIOService::EPRIORITY::EP_ERROR, sName + " on PID " + MPGHex( pid, 4 ) + " at " + ToString( nPos ) + ": section_syntax_indicator not set, section ignored" );
		return;
	}
	WORD ext = 0;
	BYTE ver = 0, sec = 0, last = 0;
	bool bCurrent = true;
	if ( bSSI ) {
		ext = MPGBE16( p + 3 );
		ver = (BYTE)((p[5] >> 1) & 0x1F);
		bCurrent = (p[5] & 0x01) != 0;
		sec = p[6];
		last = p[7];
	}
	const QWORD key = ((QWORD)pid << 40) | ((QWORD)tid << 32) | ((QWORD)ext << 16) | ((QWORD)sec << 8);
	TSTABLE& tb = m_mTSTable[key];
	++tb.nSeen;
	if ( bHasCRC && MPGCRC32( p, n ) != 0 ) {
		++tb.nCRCErrors;
		++m_nTSCRCErrors;
		if ( m_nTSCRCErrors <= 10 )
			OSNodeCreateAlert( m_htiTS, CIOService::EPRIORITY::EP_ERROR, "CRC_32 error in " + sName + " (table_id " + MPGHex( tid, 2 ) + ") on PID " + MPGHex( pid, 4 ) + " at " + ToString( nPos )
				+ ": stored " + MPGHex( MPGBE32( p + n - 4 ), 8 ) + ", calculated " + MPGHex( MPGCRC32( p, n - 4 ), 8 ) + ", section discarded" );
		return;
	}
	const DWORD crc = bHasCRC ? MPGBE32( p + n - 4 ) : MPGCRC32( p, n );
	if ( (tid == 0x70 || tid == 0x73) && n >= 8 )
		m_sTSUTC = MPGDVBTime( p + 3 );
	bool bShow;
	if ( tid == 0x70 || tid == 0x73 || (tid >= 0x80 && tid <= 0x8F) || (tid >= 0xC7 && tid <= 0xD4 && !bSSI) )
		bShow = !tb.bHave; // time tables and CA messages change all the time: first one only
	else if ( bSSI && tid != 0xFC ) {
		bShow = !tb.bHave || tb.nVersion != ver;
		if ( !bShow && tb.nCRC != crc && !tb.bWarnedChange ) {
			tb.bWarnedChange = true;
			OSNodeCreateAlert( m_htiTS, CIOService::EPRIORITY::EP_WARNING, sName + " on PID " + MPGHex( pid, 4 ) + " at " + ToString( nPos ) + ": content changed without a new version_number (" + ToString( ver ) + ")" );
		}
	} else
		bShow = !tb.bHave || tb.nCRC != crc;
	tb.bHave = true;
	tb.nVersion = ver;
	tb.nCRC = crc;
	if ( !bShow )
		return;
	++tb.nShown;
	std::string sTitle = sName + " (PID " + MPGHex( pid, 4 ) + ")";
	if ( bSSI )
		sTitle += ", version " + ToString( (int)ver ) + (bCurrent ? "" : " (next)") + ", section " + ToString( (int)sec ) + "/" + ToString( (int)last );
	const int hti = OSNodeCreate( m_htiTS, nPos, sTitle, MPGHex( tid, 2 ), (QWORD)n );
	OSNodeCreateValue( hti, 3, "section_length: " + ToString( n - 3 ) + (bSSI ? ", table_id_extension: " + ToString( ext ) : "") + (bHasCRC ? ", CRC_32: " + MPGHex( crc, 8 ) + " (ok)" : "") );
	const TSPID& t = TSGetPID( pid );
	if ( (pid == 0x0000 && tid != 0x00) || (pid == 0x0001 && tid != 0x01) || (t.nKind == TK_PMT && tid != 0x02 && tid != 0xFC && tid < 0x80) )
		OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_WARNING, "Unexpected table_id " + MPGHex( tid, 2 ) + " on PID " + MPGHex( pid, 4 ) );
	switch ( tid ) {
	case 0x00: TSPAT( hti, p, n ); break;
	case 0x01: Descriptors( hti, p + 8, n - 12, DC_CAT, nullptr, 0 ); break;
	case 0x02: TSPMT( hti, p, n ); break;
	case 0x40: case 0x41: case 0x4A: TSNIT( hti, p, n ); break;
	case 0x42: case 0x46: TSSDT( hti, p, n ); break;
	case 0x4E: case 0x4F: TSEIT( hti, p, n ); break;
	case 0x70: case 0x73: TSTOT( hti, p, n ); break;
	case 0xFC: TSSCTE35( hti, p, n ); break;
	default:
		if ( Settings.nVerbosity > 3 )
			DumpBytes( p, n, hti );
		break;
	}
}

void CMPGParser::TSPAT( int hti, const BYTE* p, DWORD n )
{
	OSNodeCreateValue( hti, 2, "transport_stream_id: " + ToString( MPGBE16( p + 3 ) ) );
	const DWORD nEnd = n - 4;
	if ( (nEnd - 8) % 4 != 0 )
		OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_WARNING, "Program loop length " + ToString( nEnd - 8 ) + " is not a multiple of 4" );
	for ( DWORD o = 8; o + 4 <= nEnd; o += 4 ) {
		const WORD nProgram = MPGBE16( p + o ), pid = (WORD)(MPGBE16( p + o + 2 ) & 0x1FFF);
		if ( nProgram == 0 ) {
			OSNodeCreateValue( hti, 2, "Network PID (NIT): " + MPGHex( pid, 4 ) );
			if ( pid != 0x0010 )
				TSRegisterPSI( pid, TK_NIT, 0 );
		} else {
			OSNodeCreateValue( hti, 2, "Program " + ToString( nProgram ) + " -> PMT PID " + MPGHex( pid, 4 ) );
			TSRegisterPSI( pid, TK_PMT, nProgram );
		}
	}
}

void CMPGParser::TSPMT( int hti, const BYTE* p, DWORD n )
{
	if ( n < 16 ) {
		OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "PMT too short" );
		return;
	}
	const WORD nProgram = MPGBE16( p + 3 ), nPCRPID = (WORD)(MPGBE16( p + 8 ) & 0x1FFF);
	const DWORD nEnd = n - 4;
	DWORD nInfo = MPGBE16( p + 10 ) & 0x0FFFu;
	OSNodeCreateValue( hti, 2, "program_number: " + ToString( nProgram ) );
	OSNodeCreateValue( hti, 2, "PCR_PID: " + MPGHex( nPCRPID, 4 ) + (nPCRPID == 0x1FFF ? " (no PCR)" : "") );
	if ( 12 + nInfo > nEnd ) {
		OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "program_info_length " + ToString( nInfo ) + " exceeds the section" );
		nInfo = nEnd - 12;
	}
	ESDESC prog;
	if ( nInfo > 0 ) {
		const int h = OSNodeCreateValue( hti, 2, "Program info descriptors (" + ToString( nInfo ) + " bytes)" );
		Descriptors( h, p + 12, nInfo, DC_PROGRAM, &prog, 0 );
	}
	if ( prog.bHDMV )
		m_bTSBluRay = true;
	if ( nPCRPID != 0x1FFF )
		TSGetPID( nPCRPID ).bPCRPID = true;
	DWORD o = 12 + nInfo;
	while ( o + 5 <= nEnd ) {
		const BYTE st = p[o];
		const WORD epid = (WORD)(MPGBE16( p + o + 1 ) & 0x1FFF);
		DWORD nES = MPGBE16( p + o + 3 ) & 0x0FFFu;
		const int h = OSNodeCreateValue( hti, 2, "PID " + MPGHex( epid, 4 ) + ": stream_type " + MPGHex( st, 2 ) + " (" + MPGStreamTypeName( st, m_bTSBluRay ) + ")" );
		if ( o + 5 + nES > nEnd ) {
			OSNodeCreateAlert( h, CIOService::EPRIORITY::EP_ERROR, "ES_info_length " + ToString( nES ) + " exceeds the section" );
			nES = nEnd - o - 5;
		}
		ESDESC d;
		d.bHDMV = m_bTSBluRay;
		d.bCUEI = prog.bCUEI;
		Descriptors( h, p + o + 5, nES, DC_ES, &d, st );
		const ECODEC e = MPGCodecFromStreamType( st, d, m_bTSBluRay || d.bHDMV );
		std::string sLabel = MPGCodecName( e ) + (d.sLang.empty() ? "" : " [" + d.sLang + "]");
		OSNodeCreateValue( h, 3, "-> " + sLabel );
		o += 5 + nES;
		if ( epid < 0x0010 || epid == 0x1FFF || epid == 0x1FFB ) {
			OSNodeCreateAlert( h, CIOService::EPRIORITY::EP_WARNING, "Elementary stream on reserved PID" );
			continue;
		}
		TSPID& t = TSGetPID( epid );
		if ( MPGIsPSIKind( t.nKind ) && t.nKind != TK_SCTE35 ) {
			OSNodeCreateAlert( h, CIOService::EPRIORITY::EP_WARNING, "PID is already used as " + TSPIDLabel( epid ) );
			continue;
		}
		if ( e == ECODEC::EC_SCTE35 )
			t.nKind = TK_SCTE35;
		else if ( st == 0x05 || st == 0x0A || st == 0x0B || st == 0x0C || st == 0x0D || st == 0x16 || st == 0x13 )
			t.nKind = TK_OTHER; // sections or DSM-CC, not analysed
		else
			t.nKind = TK_PES;
		t.nStreamType = st;
		t.eCodec = e;
		t.nProgram = nProgram;
		t.sLabel = sLabel + " (stream_type " + MPGHex( st, 2 ) + ", program " + ToString( nProgram ) + ")";
	}
	if ( o != nEnd )
		OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_WARNING, ToString( nEnd - std::min( o, nEnd ) ) + " bytes left over in the ES loop" );
}

void CMPGParser::TSNIT( int hti, const BYTE* p, DWORD n )
{
	if ( n < 16 )
		return;
	const BYTE tid = p[0];
	OSNodeCreateValue( hti, 2, (tid == 0x4A ? "bouquet_id: " : "network_id: ") + ToString( MPGBE16( p + 3 ) ) );
	const DWORD nEnd = n - 4;
	DWORD nDesc = MPGBE16( p + 8 ) & 0x0FFFu;
	if ( 10 + nDesc > nEnd ) {
		OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "descriptors_length " + ToString( nDesc ) + " exceeds the section" );
		nDesc = nEnd - 10;
	}
	Descriptors( hti, p + 10, nDesc, DC_SI, nullptr, 0 );
	DWORD o = 10 + nDesc;
	if ( o + 2 > nEnd )
		return;
	DWORD nLoop = MPGBE16( p + o ) & 0x0FFFu;
	o += 2;
	if ( o + nLoop > nEnd ) {
		OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "transport_stream_loop_length " + ToString( nLoop ) + " exceeds the section" );
		nLoop = nEnd - o;
	}
	const DWORD e = o + nLoop;
	DWORD nTS = 0;
	while ( o + 6 <= e ) {
		const DWORD l = MPGBE16( p + o + 4 ) & 0x0FFFu;
		if ( o + 6 + l > e ) {
			OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "transport_descriptors_length " + ToString( l ) + " exceeds the loop" );
			break;
		}
		++nTS;
		if ( Settings.nVerbosity > 2 ) {
			const int h = OSNodeCreateValue( hti, 3, "transport_stream_id " + ToString( MPGBE16( p + o ) ) + ", original_network_id " + ToString( MPGBE16( p + o + 2 ) ) );
			Descriptors( h, p + o + 6, l, DC_SI, nullptr, 0 );
		}
		o += 6 + l;
	}
	OSNodeCreateValue( hti, 2, "Transport streams: " + ToString( nTS ) );
}

void CMPGParser::TSSDT( int hti, const BYTE* p, DWORD n )
{
	if ( n < 15 )
		return;
	OSNodeCreateValue( hti, 2, "transport_stream_id: " + ToString( MPGBE16( p + 3 ) ) + ", original_network_id: " + ToString( MPGBE16( p + 8 ) ) );
	const DWORD nEnd = n - 4;
	DWORD o = 11;
	while ( o + 5 <= nEnd ) {
		const WORD sid = MPGBE16( p + o );
		const BYTE f = p[o + 2], rs = (BYTE)(p[o + 3] >> 5);
		DWORD l = MPGBE16( p + o + 3 ) & 0x0FFFu;
		const int h = OSNodeCreateValue( hti, 2, "Service " + ToString( sid ) + ": running_status " + MPGRunningStatus( rs ) + ", free_CA_mode " + ToString( (p[o + 3] >> 4) & 1 )
			+ ", EIT schedule " + ToString( (f >> 1) & 1 ) + ", EIT p/f " + ToString( f & 1 ) );
		if ( o + 5 + l > nEnd ) {
			OSNodeCreateAlert( h, CIOService::EPRIORITY::EP_ERROR, "descriptors_loop_length " + ToString( l ) + " exceeds the section" );
			l = nEnd - o - 5;
		}
		Descriptors( h, p + o + 5, l, DC_SI, nullptr, 0 );
		o += 5 + l;
	}
}

void CMPGParser::TSEIT( int hti, const BYTE* p, DWORD n )
{
	if ( n < 18 )
		return;
	OSNodeCreateValue( hti, 2, "service_id: " + ToString( MPGBE16( p + 3 ) ) + ", transport_stream_id: " + ToString( MPGBE16( p + 8 ) ) + ", original_network_id: " + ToString( MPGBE16( p + 10 ) )
		+ (p[6] == 0 ? " (present event)" : (p[6] == 1 ? " (following event)" : "")) );
	const DWORD nEnd = n - 4;
	DWORD o = 14;
	while ( o + 12 <= nEnd ) {
		DWORD l = MPGBE16( p + o + 10 ) & 0x0FFFu;
		const int h = OSNodeCreateValue( hti, 2, "Event " + ToString( MPGBE16( p + o ) ) + ": start " + MPGDVBTime( p + o + 2 ) + " UTC, duration " + MPGBCDTime( p + o + 7 )
			+ ", running_status " + MPGRunningStatus( (BYTE)(p[o + 10] >> 5) ) + ", free_CA_mode " + ToString( (p[o + 10] >> 4) & 1 ) );
		if ( o + 12 + l > nEnd ) {
			OSNodeCreateAlert( h, CIOService::EPRIORITY::EP_ERROR, "descriptors_loop_length " + ToString( l ) + " exceeds the section" );
			l = nEnd - o - 12;
		}
		Descriptors( h, p + o + 12, l, DC_SI, nullptr, 0 );
		o += 12 + l;
	}
}

void CMPGParser::TSTOT( int hti, const BYTE* p, DWORD n )
{
	if ( n < 8 )
		return;
	OSNodeCreateValue( hti, 2, "UTC_time: " + MPGDVBTime( p + 3 ) );
	if ( p[0] == 0x70 ) {
		if ( n != 8 )
			OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_WARNING, "TDT section_length should be 5" );
		return;
	}
	if ( n < 14 )
		return;
	DWORD l = MPGBE16( p + 8 ) & 0x0FFFu;
	if ( 10 + l > n - 4 ) {
		OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "descriptors_loop_length " + ToString( l ) + " exceeds the section" );
		l = n - 4 - 10;
	}
	Descriptors( hti, p + 10, l, DC_SI, nullptr, 0 );
}

void CMPGParser::Descriptors( int hti, const BYTE* p, DWORD n, int nContext, ESDESC* pInfo, BYTE nStreamType )
{
	DWORD o = 0;
	while ( o + 2 <= n ) {
		const BYTE tag = p[o];
		const DWORD len = p[o + 1];
		if ( o + 2 + len > n ) {
			OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Descriptor " + MPGHex( tag, 2 ) + " length " + ToString( len ) + " exceeds the descriptor loop (" + ToString( n - o - 2 ) + " bytes left)" );
			return;
		}
		const BYTE* d = p + o + 2;
		o += 2 + len;
		const std::string sHead = "Descriptor " + MPGHex( tag, 2 ) + " " + MPGDescriptorName( tag ) + ": ";
		std::string s;
		int nLevel = 2;
		switch ( tag ) {
		case 0x02: // video_stream
			if ( len >= 1 ) {
				s = "multiple_frame_rate " + ToString( d[0] >> 7 ) + ", frame_rate_code " + ToString( (d[0] >> 3) & 0x0F ) + ", MPEG_1_only " + ToString( (d[0] >> 2) & 1 ) + ", constrained_parameter " + ToString( (d[0] >> 1) & 1 ) + ", still_picture " + ToString( d[0] & 1 );
				if ( !(d[0] & 0x04) && len >= 3 )
					s += ", profile_and_level " + MPGHex( d[1], 2 ) + ", chroma_format " + ToString( d[2] >> 6 );
			}
			nLevel = 3;
			break;
		case 0x03: // audio_stream
			if ( len >= 1 )
				s = "free_format " + ToString( d[0] >> 7 ) + ", ID " + ToString( (d[0] >> 6) & 1 ) + ", layer " + ToString( (d[0] >> 4) & 3 ) + ", variable_rate_audio " + ToString( (d[0] >> 3) & 1 );
			nLevel = 3;
			break;
		case 0x05: // registration
			if ( len >= 4 ) {
				const DWORD f = MPGBE32( d );
				const std::string sName = MPGFormatIdentifierName( f );
				s = "format_identifier " + MPGFourCC( f ) + (sName.empty() ? "" : " (" + sName + ")") + (len > 4 ? ", " + ToString( len - 4 ) + " bytes additional_identification_info" : "");
				if ( pInfo ) {
					if ( f == 0x48444D56 || f == 0x48445052 ) // 'HDMV' 'HDPR'
						pInfo->bHDMV = true;
					else if ( f == 0x43554549 ) // 'CUEI'
						pInfo->bCUEI = true;
					else if ( nContext == DC_ES || pInfo->nRegistration == 0 )
						pInfo->nRegistration = f;
				}
			}
			break;
		case 0x06: // data_stream_alignment
			if ( len >= 1 )
				s = "alignment_type " + ToString( (int)d[0] ) + (d[0] == 1 ? " (slice or video access unit / audio sync word)" : (d[0] == 2 ? " (video access unit)" : (d[0] == 3 ? " (GOP or SEQ)" : (d[0] == 4 ? " (SEQ)" : ""))));
			nLevel = 3;
			break;
		case 0x09: // CA
			if ( len >= 4 ) {
				const WORD nSys = MPGBE16( d ), pid = (WORD)(MPGBE16( d + 2 ) & 0x1FFF);
				const std::string sSys = MPGCASystemName( nSys );
				s = "CA_system_ID " + MPGHex( nSys, 4 ) + (sSys.empty() ? "" : " (" + sSys + ")") + (nContext == DC_CAT ? ", EMM PID " : ", ECM PID ") + MPGHex( pid, 4 );
				if ( len > 4 )
					s += ", " + ToString( len - 4 ) + " bytes private data";
				if ( (nContext == DC_CAT || nContext == DC_PROGRAM || nContext == DC_ES) && m_htiTS != 0 && pid >= 0x0020 && pid != 0x1FFF )
					TSRegisterPSI( pid, nContext == DC_CAT ? TK_EMM : TK_ECM, 0 );
			}
			break;
		case 0x0A: // ISO_639_language
			for ( DWORD i = 0; i + 4 <= len; i += 4 ) {
				s += (i ? ", " : "") + MPGLang( d + i ) + " (" + MPGAudioType( d[i + 3] ) + ")";
				if ( pInfo && pInfo->sLang.empty() )
					pInfo->sLang = MPGLang( d + i );
			}
			break;
		case 0x0E: // maximum_bitrate
			if ( len >= 3 )
				s = ToString( (QWORD)(MPGBE24( d ) & 0x3FFFFF) * 50 * 8 / 1000 ) + " kbit/s";
			nLevel = 3;
			break;
		case 0x28: // AVC_video
			if ( len >= 4 )
				s = "profile_idc " + ToString( (int)d[0] ) + " (" + std::string( codec::AvcProfileName( d[0], d[1] ) ? codec::AvcProfileName( d[0], d[1] ) : "Unknown" ) + "), constraint flags " + MPGHex( d[1], 2 ) + ", level_idc " + ToString( (int)d[2] )
					+ ", AVC_still_present " + ToString( d[3] >> 7 ) + ", AVC_24_hour_picture " + ToString( (d[3] >> 6) & 1 );
			break;
		case 0x38: // HEVC_video
			if ( len >= 13 ) {
				s = MPGHEVCPTLString( (DWORD)(d[0] & 0x1F), (DWORD)((d[0] >> 5) & 1), d[11] ) + ", progressive_source " + ToString( d[5] >> 7 ) + ", interlaced_source " + ToString( (d[5] >> 6) & 1 ) + ", temporal_layer_subset " + ToString( d[12] >> 7 )
					+ ", HEVC_still_present " + ToString( (d[12] >> 6) & 1 ) + ", HEVC_24hr_picture " + ToString( (d[12] >> 5) & 1 );
			}
			break;
		case 0x40: // network_name
		case 0x47: // bouquet_name
			s = "'" + MPGDVBString( d, len ) + "'";
			break;
		case 0x48: // service
			if ( len >= 2 ) {
				const DWORD lp = d[1];
				if ( 2 + lp + 1 > len ) {
					s = "provider_name_length exceeds the descriptor";
					nLevel = 0;
					break;
				}
				const DWORD ls = d[2 + lp];
				if ( 3 + lp + ls > len ) {
					s = "service_name_length exceeds the descriptor";
					nLevel = 0;
					break;
				}
				const std::string sType = MPGServiceType( d[0] );
				s = "type " + MPGHex( d[0], 2 ) + (sType.empty() ? "" : " (" + sType + ")") + ", provider '" + MPGDVBString( d + 2, lp ) + "', name '" + MPGDVBString( d + 3 + lp, ls ) + "'";
			}
			break;
		case 0x4D: // short_event
			if ( len >= 5 ) {
				const DWORD ln = d[3];
				if ( 4 + ln + 1 > len ) {
					s = "event_name_length exceeds the descriptor";
					nLevel = 0;
					break;
				}
				const DWORD lt = d[4 + ln];
				if ( 5 + ln + lt > len ) {
					s = "text_length exceeds the descriptor";
					nLevel = 0;
					break;
				}
				s = MPGLang( d ) + " '" + MPGDVBString( d + 4, ln ) + "'" + (lt ? ": '" + MPGDVBString( d + 5 + ln, lt ) + "'" : "");
			}
			break;
		case 0x50: // component
			if ( len >= 6 )
				s = "stream_content " + ToString( d[0] & 0x0F ) + ", component_type " + MPGHex( d[1], 2 ) + ", component_tag " + ToString( (int)d[2] ) + ", " + MPGLang( d + 3 ) + (len > 6 ? " '" + MPGDVBString( d + 6, len - 6 ) + "'" : "");
			nLevel = 3;
			break;
		case 0x52: // stream_identifier
			if ( len >= 1 )
				s = "component_tag " + ToString( (int)d[0] );
			nLevel = 3;
			break;
		case 0x55: // parental_rating
			for ( DWORD i = 0; i + 4 <= len; i += 4 )
				s += (i ? ", " : "") + MPGLang( d + i ) + " " + (d[i + 3] >= 1 && d[i + 3] <= 0x0F ? "min. age " + ToString( d[i + 3] + 3 ) : "rating " + MPGHex( d[i + 3], 2 ));
			nLevel = 3;
			break;
		case 0x46: // VBI_teletext
		case 0x56: // teletext
			for ( DWORD i = 0; i + 5 <= len; i += 5 ) {
				static constexpr const char* asType[] = { "reserved", "initial page", "subtitle", "additional information", "programme schedule", "subtitle (hearing impaired)" };
				const BYTE nType = (BYTE)(d[i + 3] >> 3), nMag = (BYTE)(d[i + 3] & 0x07);
				s += (i ? ", " : "") + MPGLang( d + i ) + " " + (nType < 6 ? asType[nType] : "reserved") + " page " + ToString( nMag == 0 ? 8 : nMag ) + MPGHex( d[i + 4], 2 ).substr( 2 );
				if ( pInfo && pInfo->sLang.empty() )
					pInfo->sLang = MPGLang( d + i );
			}
			if ( pInfo )
				pInfo->bTeletext = true;
			break;
		case 0x58: // local_time_offset
			for ( DWORD i = 0; i + 13 <= len; i += 13 )
				s += (i ? ", " : "") + MPGLang( d + i ) + " region " + ToString( d[i + 3] >> 2 ) + " offset " + ((d[i + 3] & 1) ? "-" : "+") + MPGBCD2( d[i + 4] ) + ":" + MPGBCD2( d[i + 5] )
					+ ", change " + MPGDVBTime( d + i + 6 ) + " to " + MPGBCD2( d[i + 11] ) + ":" + MPGBCD2( d[i + 12] );
			break;
		case 0x59: // subtitling
			for ( DWORD i = 0; i + 8 <= len; i += 8 ) {
				const BYTE t = d[i + 3];
				const char* sType = (t >= 0x10 && t <= 0x15) ? "normal" : ((t >= 0x20 && t <= 0x25) ? "hard of hearing" : (t == 0x01 ? "EBU teletext" : (t == 0x02 ? "associated EBU teletext" : "other")));
				s += (i ? ", " : "") + MPGLang( d + i ) + " type " + MPGHex( t, 2 ) + " (" + sType + "), composition_page_id " + ToString( MPGBE16( d + i + 4 ) ) + ", ancillary_page_id " + ToString( MPGBE16( d + i + 6 ) );
				if ( pInfo && pInfo->sLang.empty() )
					pInfo->sLang = MPGLang( d + i );
			}
			if ( pInfo )
				pInfo->bDVBSub = true;
			break;
		case 0x5F: // private_data_specifier
			if ( len >= 4 )
				s = MPGHex( MPGBE32( d ), 8 );
			nLevel = 3;
			break;
		case 0x6A: // AC-3
		case 0x7A: { // enhanced AC-3
			if ( pInfo )
				(tag == 0x6A ? pInfo->bAC3 : pInfo->bEAC3) = true;
			if ( len < 1 )
				break;
			const BYTE f = d[0];
			DWORD i = 1;
			s = "flags " + MPGHex( f, 2 );
			if ( (f & 0x80) && i < len ) s += ", component_type " + MPGHex( d[i++], 2 );
			if ( (f & 0x40) && i < len ) s += ", bsid " + ToString( (int)d[i++] );
			if ( (f & 0x20) && i < len ) s += ", mainid " + ToString( (int)d[i++] );
			if ( (f & 0x10) && i < len ) s += ", asvc " + ToString( (int)d[i++] );
			if ( tag == 0x7A ) {
				if ( f & 0x08 ) s += ", mixinfoexists";
				if ( (f & 0x04) && i < len ) s += ", substream1 " + MPGHex( d[i++], 2 );
				if ( (f & 0x02) && i < len ) s += ", substream2 " + MPGHex( d[i++], 2 );
				if ( (f & 0x01) && i < len ) s += ", substream3 " + MPGHex( d[i++], 2 );
			}
			break; }
		case 0x7B: // DTS
			if ( pInfo )
				pInfo->bDTS = true;
			if ( len >= 5 ) {
				MPGBitReader br( d, len );
				const DWORD sr = br.Bits( 4 ), rate = br.Bits( 6 ), nblks = br.Bits( 7 ), fsize = br.Bits( 14 ), surround = br.Bits( 6 ), lfe = br.Bits( 1 );
				s = "sample_rate_code " + ToString( sr ) + ", bit_rate_code " + ToString( rate ) + ", nblks " + ToString( nblks ) + ", fsize " + ToString( fsize ) + ", surround_mode " + ToString( surround ) + ", lfe " + ToString( lfe );
			}
			break;
		case 0x7C: // AAC
			if ( pInfo )
				pInfo->bAAC = true;
			if ( len >= 1 )
				s = "profile_and_level " + MPGHex( d[0], 2 ) + ((len >= 3 && (d[1] & 0x80)) ? ", AAC_type " + MPGHex( d[2], 2 ) : "");
			break;
		case 0x81: // ATSC AC-3 audio descriptor
			if ( nStreamType == 0x81 || nStreamType == 0x87 ) {
				if ( pInfo )
					pInfo->bAC3 = true;
				if ( len >= 3 )
					s = "sample_rate_code " + ToString( d[0] >> 5 ) + ", bsid " + ToString( d[0] & 0x1F ) + ", bit_rate_code " + ToString( d[1] >> 2 ) + ", surround_mode " + ToString( d[1] & 3 )
						+ ", bsmod " + ToString( d[2] >> 5 ) + ", num_channels " + ToString( (d[2] >> 1) & 0x0F ) + ", full_svc " + ToString( d[2] & 1 );
			} else
				nLevel = 3;
			break;
		case 0x8A: // cue_identifier
			if ( len >= 1 )
				s = "cue_stream_type " + ToString( (int)d[0] ) + (d[0] == 0 ? " (splice_insert, splice_null, splice_schedule)" : (d[0] == 1 ? " (all commands)" : (d[0] == 2 ? " (segmentation)" : "")));
			if ( pInfo )
				pInfo->bCUEI = true;
			break;
		default:
			nLevel = 3;
			break;
		}
		const int h = (nLevel == 0) ? hti : OSNodeCreateValue( hti, nLevel, sHead + (s.empty() ? ToString( len ) + " bytes" : s) );
		if ( nLevel == 0 )
			OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_WARNING, sHead + s );
		else if ( s.empty() && len > 0 && Settings.nVerbosity > 3 )
			DumpBytes( d, len, h );
	}
	if ( o != n )
		OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_WARNING, ToString( n - o ) + " byte(s) left over in the descriptor loop" );
}

//////////////////////////////////////////////////////////////////////////////
// SCTE-35 splice information (ANSI/SCTE 35)

static std::string MPGSCTE35CommandName( BYTE n )
{
	switch ( n ) {
	case 0x00: return "splice_null";
	case 0x04: return "splice_schedule";
	case 0x05: return "splice_insert";
	case 0x06: return "time_signal";
	case 0x07: return "bandwidth_reservation";
	case 0xFF: return "private_command";
	default: return "reserved";
	}
}

static std::string MPGSCTE35SegTypeName( BYTE n )
{
	switch ( n ) {
	case 0x00: return "Not Indicated";
	case 0x01: return "Content Identification";
	case 0x10: return "Program Start";
	case 0x11: return "Program End";
	case 0x12: return "Program Early Termination";
	case 0x13: return "Program Breakaway";
	case 0x14: return "Program Resumption";
	case 0x15: return "Program Runover Planned";
	case 0x16: return "Program Runover Unplanned";
	case 0x17: return "Program Overlap Start";
	case 0x18: return "Program Blackout Override";
	case 0x19: return "Program Join";
	case 0x20: return "Chapter Start";
	case 0x21: return "Chapter End";
	case 0x22: return "Break Start";
	case 0x23: return "Break End";
	case 0x24: return "Opening Credit Start";
	case 0x25: return "Opening Credit End";
	case 0x26: return "Closing Credit Start";
	case 0x27: return "Closing Credit End";
	case 0x30: return "Provider Advertisement Start";
	case 0x31: return "Provider Advertisement End";
	case 0x32: return "Distributor Advertisement Start";
	case 0x33: return "Distributor Advertisement End";
	case 0x34: return "Provider Placement Opportunity Start";
	case 0x35: return "Provider Placement Opportunity End";
	case 0x36: return "Distributor Placement Opportunity Start";
	case 0x37: return "Distributor Placement Opportunity End";
	case 0x38: return "Provider Overlay Placement Opportunity Start";
	case 0x39: return "Provider Overlay Placement Opportunity End";
	case 0x3A: return "Distributor Overlay Placement Opportunity Start";
	case 0x3B: return "Distributor Overlay Placement Opportunity End";
	case 0x3C: return "Provider Promo Start";
	case 0x3D: return "Provider Promo End";
	case 0x3E: return "Distributor Promo Start";
	case 0x3F: return "Distributor Promo End";
	case 0x40: return "Unscheduled Event Start";
	case 0x41: return "Unscheduled Event End";
	case 0x42: return "Alternate Content Opportunity Start";
	case 0x43: return "Alternate Content Opportunity End";
	case 0x44: return "Provider Ad Block Start";
	case 0x45: return "Provider Ad Block End";
	case 0x46: return "Distributor Ad Block Start";
	case 0x47: return "Distributor Ad Block End";
	case 0x50: return "Network Start";
	case 0x51: return "Network End";
	default: return "reserved";
	}
}

static std::string MPGSCTE35UpidName( BYTE n )
{
	static constexpr const char* as[] = { "not used", "User Defined (deprecated)", "ISCI (deprecated)", "Ad-ID", "UMID", "ISAN (deprecated)", "ISAN", "TID",
		"TI", "ADI", "EIDR", "ATSC Content Identifier", "MPU", "MID", "ADS Information", "URI", "UUID", "SCR" };
	return n < sizeof( as ) / sizeof( as[0] ) ? as[n] : "reserved";
}

// splice_time(): "immediate"/"not specified" or the 33 bit pts_time (plus pts_adjustment)
static std::string MPGSCTE35SpliceTime( MPGBitReader& br, QWORD nAdjust )
{
	if ( br.Bit() ) {
		br.Bits( 6 );
		const QWORD t = br.Bits64( 33 );
		return "pts_time " + MPGPTSString( t ) + (nAdjust ? ", adjusted " + MPGPTSString( (t + nAdjust) & MPG_PTS_MASK ) : "");
	}
	br.Bits( 7 );
	return "time not specified";
}

static std::string MPGSCTE35BreakDuration( MPGBitReader& br )
{
	const bool bAuto = br.Bit();
	br.Bits( 6 );
	const QWORD d = br.Bits64( 33 );
	return "break_duration " + MPGTime90( d ) + (bAuto ? " (auto_return)" : "");
}

void CMPGParser::TSSCTE35( int hti, const BYTE* p, DWORD n ) const
{
	if ( n < 20 ) {
		OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "splice_info_section too short" );
		return;
	}
	const DWORD nEnd = n - 4; // without CRC_32
	const bool bEncrypted = (p[4] & 0x80) != 0;
	const QWORD nAdjust = ((QWORD)(p[4] & 0x01) << 32) | MPGBE32( p + 5 );
	DWORD nCmdLen = MPGBE16( p + 11 ) & 0x0FFFu;
	const BYTE nCmd = p[13];
	OSNodeCreateValue( hti, 3, "protocol_version: " + ToString( (int)p[3] ) + ", pts_adjustment: " + ToString( nAdjust ) + ", cw_index: " + ToString( (int)p[9] ) + ", tier: " + MPGHex( (DWORD)(MPGBE16( p + 10 ) >> 4), 3 ) );
	if ( p[3] != 0 )
		OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_WARNING, "Unknown protocol_version " + ToString( (int)p[3] ) );
	if ( bEncrypted ) {
		OSNodeCreateValue( hti, 2, "Encrypted splice_info_section (encryption_algorithm " + ToString( (p[4] >> 1) & 0x3F ) + "), not decoded" );
		return;
	}
	const int h = OSNodeCreateValue( hti, 2, "splice_command_type " + MPGHex( nCmd, 2 ) + " (" + MPGSCTE35CommandName( nCmd ) + "), splice_command_length " + ToString( nCmdLen ) );
	if ( nCmdLen != 0xFFF && 14 + nCmdLen + 2 > nEnd ) {
		OSNodeCreateAlert( h, CIOService::EPRIORITY::EP_ERROR, "splice_command_length exceeds the section" );
		return;
	}
	const DWORD nAvail = (nCmdLen == 0xFFF) ? nEnd - 14 : nCmdLen;
	MPGBitReader br( p + 14, nAvail );
	switch ( nCmd ) {
	case 0x00: case 0x07:
		break;
	case 0x04: { // splice_schedule
		const DWORD nCount = br.Bits( 8 );
		for ( DWORD i = 0; i < nCount && !br.Overrun(); ++i ) {
			const DWORD nId = br.Bits( 32 );
			const bool bCancel = br.Bit();
			br.Bits( 7 );
			std::string s = "splice_event_id " + ToString( nId );
			if ( bCancel )
				s += ", cancelled";
			else {
				const bool bOut = br.Bit(), bProgram = br.Bit(), bDur = br.Bit();
				br.Bits( 5 );
				s += ", out_of_network " + ToString( bOut );
				if ( bProgram )
					s += ", utc_splice_time " + ToString( br.Bits( 32 ) );
				else {
					const DWORD nComp = br.Bits( 8 );
					s += ", " + ToString( nComp ) + " component(s)";
					for ( DWORD c = 0; c < nComp && !br.Overrun(); ++c )
						br.Bits( 8 + 32 );
				}
				if ( bDur )
					s += ", " + MPGSCTE35BreakDuration( br );
				const DWORD nUPID = br.Bits( 16 ), nAvailNum = br.Bits( 8 ), nAvailsExp = br.Bits( 8 );
				s += ", unique_program_id " + ToString( nUPID ) + ", avail " + ToString( nAvailNum ) + "/" + ToString( nAvailsExp );
			}
			OSNodeCreateValue( h, 2, s );
		}
		break; }
	case 0x05: { // splice_insert
		const DWORD nId = br.Bits( 32 );
		const bool bCancel = br.Bit();
		br.Bits( 7 );
		OSNodeCreateValue( h, 2, "splice_event_id: " + ToString( nId ) + (bCancel ? " (cancelled)" : "") );
		if ( bCancel )
			break;
		const bool bOut = br.Bit(), bProgram = br.Bit(), bDur = br.Bit(), bImmediate = br.Bit();
		br.Bits( 4 );
		OSNodeCreateValue( h, 2, "out_of_network_indicator: " + ToString( bOut ) + ", program_splice_flag: " + ToString( bProgram ) + ", duration_flag: " + ToString( bDur ) + ", splice_immediate_flag: " + ToString( bImmediate ) );
		if ( bProgram && !bImmediate )
			OSNodeCreateValue( h, 2, "splice_time: " + MPGSCTE35SpliceTime( br, nAdjust ) );
		if ( !bProgram ) {
			const DWORD nComp = br.Bits( 8 );
			for ( DWORD c = 0; c < nComp && !br.Overrun(); ++c ) {
				const DWORD nTag = br.Bits( 8 );
				OSNodeCreateValue( h, 3, "component_tag " + ToString( nTag ) + (bImmediate ? "" : ": " + MPGSCTE35SpliceTime( br, nAdjust )) );
			}
		}
		if ( bDur )
			OSNodeCreateValue( h, 2, MPGSCTE35BreakDuration( br ) );
		const DWORD nUPID = br.Bits( 16 ), nAvailNum = br.Bits( 8 ), nAvailsExp = br.Bits( 8 );
		OSNodeCreateValue( h, 2, "unique_program_id: " + ToString( nUPID ) + ", avail_num: " + ToString( nAvailNum ) + ", avails_expected: " + ToString( nAvailsExp ) );
		break; }
	case 0x06: // time_signal
		OSNodeCreateValue( h, 2, "splice_time: " + MPGSCTE35SpliceTime( br, nAdjust ) );
		break;
	case 0xFF:
		if ( nAvail >= 4 )
			OSNodeCreateValue( h, 2, "identifier: " + MPGFourCC( MPGBE32( p + 14 ) ) + ", " + ToString( nAvail - 4 ) + " bytes private data" );
		br.Skip( nAvail * 8 );
		break;
	default:
		br.Skip( nAvail * 8 );
		break;
	}
	if ( br.Overrun() ) {
		OSNodeCreateAlert( h, CIOService::EPRIORITY::EP_ERROR, "splice command exceeds splice_command_length" );
		return;
	}
	const DWORD nUsed = (DWORD)((br.BitPos() + 7) / 8);
	if ( nCmdLen == 0xFFF )
		nCmdLen = nUsed;
	else if ( nUsed != nCmdLen )
		OSNodeCreateAlert( h, CIOService::EPRIORITY::EP_WARNING, "splice_command_length " + ToString( nCmdLen ) + ", but the command uses " + ToString( nUsed ) + " bytes" );
	DWORD o = 14 + nCmdLen;
	if ( o + 2 > nEnd ) {
		OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "descriptor_loop_length missing" );
		return;
	}
	DWORD nLoop = MPGBE16( p + o );
	o += 2;
	if ( o + nLoop > nEnd ) {
		OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "descriptor_loop_length " + ToString( nLoop ) + " exceeds the section" );
		nLoop = nEnd - o;
	}
	const DWORD e = o + nLoop;
	while ( o + 2 <= e ) {
		const BYTE tag = p[o];
		const DWORD len = p[o + 1];
		if ( o + 2 + len > e ) {
			OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "splice_descriptor " + MPGHex( tag, 2 ) + " length " + ToString( len ) + " exceeds the descriptor loop" );
			break;
		}
		const BYTE* d = p + o + 2;
		o += 2 + len;
		if ( len < 4 ) {
			OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_WARNING, "splice_descriptor " + MPGHex( tag, 2 ) + " too short" );
			continue;
		}
		const DWORD nIdent = MPGBE32( d );
		const std::string sIdent = (nIdent == 0x43554549) ? std::string() : " identifier " + MPGFourCC( nIdent );
		MPGBitReader dr( d + 4, len - 4 );
		switch ( tag ) {
		case 0x00:
			OSNodeCreateValue( hti, 2, "avail_descriptor" + sIdent + ": provider_avail_id " + ToString( dr.Bits( 32 ) ) );
			break;
		case 0x01: {
			const DWORD nPreroll = dr.Bits( 8 ), nChars = dr.Bits( 3 );
			dr.Bits( 5 );
			std::string s;
			for ( DWORD i = 0; i < nChars && !dr.Overrun(); ++i )
				s += ToString( (char)dr.Bits( 8 ) ); // Latin-1
			OSNodeCreateValue( hti, 2, "DTMF_descriptor" + sIdent + ": preroll " + ToString( nPreroll ) + ", DTMF '" + s + "'" );
			break; }
		case 0x02: { // segmentation_descriptor
			const DWORD nId = dr.Bits( 32 );
			const bool bCancel = dr.Bit();
			dr.Bits( 7 );
			const int hs = OSNodeCreateValue( hti, 2, "segmentation_descriptor" + sIdent + ": segmentation_event_id " + ToString( nId ) + (bCancel ? " (cancelled)" : "") );
			if ( bCancel )
				break;
			const bool bProgram = dr.Bit(), bDur = dr.Bit(), bNotRestricted = dr.Bit();
			if ( !bNotRestricted ) {
				const DWORD w = dr.Bit(), r = dr.Bit(), a = dr.Bit(), dv = dr.Bits( 2 );
				OSNodeCreateValue( hs, 3, "web_delivery_allowed " + ToString( w ) + ", no_regional_blackout " + ToString( r ) + ", archive_allowed " + ToString( a ) + ", device_restrictions " + ToString( dv ) );
			} else
				dr.Bits( 5 );
			if ( !bProgram ) {
				const DWORD nComp = dr.Bits( 8 );
				for ( DWORD c = 0; c < nComp && !dr.Overrun(); ++c ) {
					const DWORD nTag = dr.Bits( 8 );
					dr.Bits( 7 );
					OSNodeCreateValue( hs, 3, "component_tag " + ToString( nTag ) + ", pts_offset " + ToString( dr.Bits64( 33 ) ) );
				}
			}
			if ( bDur )
				OSNodeCreateValue( hs, 2, "segmentation_duration: " + MPGTime90( dr.Bits64( 40 ) ) );
			const BYTE nUpidType = (BYTE)dr.Bits( 8 );
			const DWORD nUpidLen = dr.Bits( 8 );
			const DWORD nUpidPos = (DWORD)(dr.BitPos() / 8);
			if ( nUpidPos + nUpidLen > len - 4 ) {
				OSNodeCreateAlert( hs, CIOService::EPRIORITY::EP_ERROR, "segmentation_upid_length " + ToString( nUpidLen ) + " exceeds the descriptor" );
				break;
			}
			const BYTE* u = d + 4 + nUpidPos;
			const bool bText = nUpidType == 0x01 || nUpidType == 0x02 || nUpidType == 0x03 || nUpidType == 0x07 || nUpidType == 0x09 || nUpidType == 0x0E || nUpidType == 0x0F;
			if ( nUpidLen > 0 || nUpidType != 0 )
				OSNodeCreateValue( hs, 2, "segmentation_upid_type " + MPGHex( nUpidType, 2 ) + " (" + MPGSCTE35UpidName( nUpidType ) + "): " + (bText ? "'" + MPGPrintable( u, nUpidLen ) + "'" : MPGHexBytes( u, nUpidLen, 32 )) );
			dr.Skip( nUpidLen * 8 );
			const BYTE nType = (BYTE)dr.Bits( 8 );
			const DWORD nNum = dr.Bits( 8 ), nExp = dr.Bits( 8 );
			std::string s = "segmentation_type_id " + MPGHex( nType, 2 ) + " (" + MPGSCTE35SegTypeName( nType ) + "), segment " + ToString( nNum ) + "/" + ToString( nExp );
			if ( (nType == 0x34 || nType == 0x36 || nType == 0x38 || nType == 0x3A || nType == 0x44 || nType == 0x46) && dr.BitPos() + 16 <= (QWORD)(len - 4) * 8 ) {
				const DWORD nSub = dr.Bits( 8 ), nSubExp = dr.Bits( 8 );
				s += ", sub_segment " + ToString( nSub ) + "/" + ToString( nSubExp );
			}
			OSNodeCreateValue( hs, 2, s );
			break; }
		case 0x03: {
			const QWORD nTAI = dr.Bits64( 48 );
			const DWORD nNs = dr.Bits( 32 ), nUTC = dr.Bits( 16 );
			OSNodeCreateValue( hti, 2, "time_descriptor" + sIdent + ": TAI_seconds " + ToString( nTAI ) + ", TAI_ns " + ToString( nNs ) + ", UTC_offset " + ToString( nUTC ) );
			break; }
		case 0x04: {
			const DWORD nCount = dr.Bits( 4 );
			dr.Bits( 4 );
			std::string s;
			for ( DWORD i = 0; i < nCount && !dr.Overrun(); ++i ) {
				const DWORD nTag = dr.Bits( 8 ), nLang = dr.Bits( 24 );
				BYTE ab[3] = { (BYTE)(nLang >> 16), (BYTE)(nLang >> 8), (BYTE)nLang };
				dr.Bits( 3 + 4 + 1 );
				s += (i ? ", tag " : "tag ") + ToString( nTag ) + " " + MPGLang( ab );
			}
			OSNodeCreateValue( hti, 2, "audio_descriptor" + sIdent + ": " + s );
			break; }
		default:
			OSNodeCreateValue( hti, 3, "splice_descriptor " + MPGHex( tag, 2 ) + sIdent + ": " + ToString( len ) + " bytes" );
			break;
		}
		if ( dr.Overrun() )
			OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "splice_descriptor " + MPGHex( tag, 2 ) + " is shorter than its content" );
	}
}

//////////////////////////////////////////////////////////////////////////////
// TS PES reassembly and summary

// Opus in MPEG-2 TS: every access unit starts with an opus_control_header (11 bit prefix 0x3FF, start/end trim and
// extension flags, au_size as a sequence of bytes 0xFF + last byte, optional trims and extension); the Opus packets go
// to the codec module, an incomplete access unit waits for the next PES payload
void CMPGParser::TSOpusAccessUnits( TSPID& t )
{
	std::vector<BYTE>& v = t.vOpus;
	size_t i = 0;
	while ( i + 2 <= v.size() ) {
		if ( (MPGBE16( v.data() + i ) & 0xFFE0) != 0x7FE0 ) {
			++i;
			++t.nOpusSkipped;
			continue;
		}
		const BYTE f = v[i + 1];
		size_t k = i + 2;
		size_t nSize = 0;
		bool bMore = false;
		for ( ;; ) {
			if ( k >= v.size() ) {
				bMore = true;
				break;
			}
			const BYTE b = v[k++];
			nSize += b;
			if ( b != 0xFF )
				break;
		}
		if ( bMore )
			break;
		if ( f & 0x10 ) // start_trim_flag
			k += 2;
		if ( f & 0x08 ) // end_trim_flag
			k += 2;
		if ( f & 0x04 ) { // control_extension_flag
			if ( k >= v.size() )
				break;
			k += 1 + v[k];
		}
		if ( k + nSize > v.size() )
			break;
		t.pAudio->Frame( std::span<const BYTE>( v.data() + k, nSize ) );
		i = k + nSize;
	}
	v.erase( v.begin(), v.begin() + (ptrdiff_t)i );
}

void CMPGParser::TSFeedPES( TSPID& t, WORD pid, const BYTE* p, DWORD n, bool bPUSI, QWORD nPos, int htipl, bool bCCError, bool bTrace )
{
	if ( bPUSI ) {
		if ( t.bPES )
			TSFinishPES( t, pid, false );
		if ( n < 6 || p[0] != 0 || p[1] != 0 || p[2] != 1 ) {
			++t.nPESErrors;
			if ( htipl || t.nPESErrors <= MPG_MAX_POSITIONS )
				OSNodeCreateAlert( htipl ? htipl : m_htiTS, CIOService::EPRIORITY::EP_ERROR, "PID " + MPGHex( pid, 4 ) + ": payload_unit_start_indicator set, but no PES start code at " + ToString( nPos ) );
			return;
		}
		t.bPES = true;
		t.bPESBroken = t.bPESHeaderDone = t.bPESDecoded = false;
		t.nPESPos = nPos;
		t.nPESTotal = 0;
		++t.nPESStarts;
		t.nPESLength = MPGBE16( p + 4 );
		t.vPES.clear();
		// stream_type 0x82 outside of Blu-ray means SCTE-27 subtitles, which are carried in sections, not in PES packets;
		// ffmpeg writes DTS with stream_type 0x82 without the HDMV registration: detected from the payload
		if ( t.eCodec == ECODEC::EC_SCTE27 && t.nPESStarts == 1 && n >= 9 && MPGHasPESExtension( p[3] ) && 9u + p[8] < n
			&& codec::DtsSyncKind( p + 9 + p[8], n - 9 - p[8] ) >= 0 ) {
			t.eCodec = ECODEC::EC_DTS;
			const size_t nType = t.sLabel.find( " (stream_type" );
			t.sLabel = MPGCodecName( t.eCodec ) + (nType != std::string::npos ? t.sLabel.substr( nType ) : std::string());
			OSNodeCreateAlert( htipl ? htipl : m_htiTS, CIOService::EPRIORITY::EP_INFO, "PID " + MPGHex( pid, 4 ) + ": stream_type 0x82 without Blu-ray registration carries PES packets with DTS frames, handled as DTS audio" );
		}
		if ( bTrace && htipl ) {
			MPGPESHeader h;
			MPGParsePESHeader( p, n, h );
			OSNodeCreateValue( htipl, 3, "PES: stream_id " + MPGHex( h.nStreamId, 2 ) + ", PES_packet_length " + ToString( h.nLength ) + (h.nLength == 0 ? " (unbounded)" : "")
				+ (h.bPTS ? ", PTS " + MPGPTSString( h.nPTS ) : "") + (h.bDTS ? ", DTS " + MPGPTSString( h.nDTS ) : "") + ", header size " + ToString( h.nHeaderSize ) );
			if ( h.nScrambling != 0 )
				OSNodeCreateValue( htipl, 3, "PES_scrambling_control: " + ToString( (int)h.nScrambling ) );
		}
	} else if ( !t.bPES )
		return;
	else if ( bCCError )
		t.bPESBroken = true;
	if ( t.eCodec == ECODEC::EC_H264 || t.eCodec == ECODEC::EC_HEVC || t.eCodec == ECODEC::EC_VVC ) { // the whole stream through the codec module: pictures, GOP
		DWORD nSkip = 0;
		if ( bPUSI ) {
			t.bH26xSkip = n < 9 || (p[6] & 0x30) != 0 || 9u + p[8] > n || !MPGHasPESExtension( p[3] );
			nSkip = t.bH26xSkip ? n : 9u + p[8];
		}
		if ( !t.bH26xSkip && !t.bPESBroken && n > nSkip ) {
			if ( !t.pH26x )
				t.pH26x = std::make_shared<codec::CH26xStream>( MPGH26xOf( t.eCodec ) );
			t.pH26x->Stream( std::span<const BYTE>( p + nSkip, n - nSkip ) );
		}
	} else if ( const codec::EVideo eVideo = MPGVideoOf( t.eCodec ); eVideo != codec::EVideo::Unknown ) { // MPEG-1/2, MPEG-4 Visual, VC-1: the whole stream through the codec module
		DWORD nSkip = 0;
		if ( bPUSI ) {
			t.bH26xSkip = n < 9 || (p[6] & 0x30) != 0 || 9u + p[8] > n || !MPGHasPESExtension( p[3] );
			nSkip = t.bH26xSkip ? n : 9u + p[8];
		}
		if ( !t.bH26xSkip && !t.bPESBroken && n > nSkip ) {
			if ( !t.pVideo )
				t.pVideo = (eVideo == codec::EVideo::Vc1Adv ? codec::CreateVc1Stream( true, m_bTSBluRay ) : codec::CreateVideoStream( eVideo ));
			if ( t.pVideo )
				t.pVideo->Stream( std::span<const BYTE>( p + nSkip, n - nSkip ) );
		}
	} else if ( t.eCodec == ECODEC::EC_OPUS ) { // Opus: access units with opus_control_header, every Opus packet through the codec module
		DWORD nSkip = 0;
		if ( bPUSI ) {
			t.bH26xSkip = n < 9 || (p[6] & 0x30) != 0 || 9u + p[8] > n || !MPGHasPESExtension( p[3] );
			nSkip = t.bH26xSkip ? n : 9u + p[8];
		}
		if ( !t.bH26xSkip && !t.bPESBroken && n > nSkip ) {
			if ( !t.pAudio ) {
				t.pAudio = codec::CreateAudioStream( codec::EAudio::Opus );
				t.pAudio->SetUnit( "access unit" );
				t.pAudio->SetShowFormat();
			}
			t.vOpus.insert( t.vOpus.end(), p + nSkip, p + n );
			TSOpusAccessUnits( t );
		}
	} else if ( const codec::EAudio eAudio = MPGAudioOf( t.eCodec == ECODEC::EC_PRIVATE || t.eCodec == ECODEC::EC_UNKNOWN ? t.es.eDetected : t.eCodec ); eAudio != codec::EAudio::Unknown ) { // sync word based audio: the whole stream through the codec module
		DWORD nSkip = 0;
		if ( bPUSI ) {
			t.bH26xSkip = n < 9 || (p[6] & 0x30) != 0 || 9u + p[8] > n || !MPGHasPESExtension( p[3] );
			nSkip = t.bH26xSkip ? n : 9u + p[8];
		}
		if ( !t.bH26xSkip && !t.bPESBroken && n > nSkip ) {
			if ( !t.pAudio )
				t.pAudio = codec::CreateAudioStream( eAudio );
			t.pAudio->Stream( std::span<const BYTE>( p + nSkip, n - nSkip ) );
		}
	}
	t.nPESTotal += n;
	const bool bWantDecode = t.es.nDecoded < MPG_MAX_PES_DECODE && !t.bPESDecoded;
	const size_t nCap = bWantDecode ? MPG_MAX_PES_BUFFER : 64;
	if ( t.vPES.size() < nCap ) {
		const size_t nTake = std::min<size_t>( n, nCap - t.vPES.size() );
		t.vPES.insert( t.vPES.end(), p, p + nTake );
	}
	if ( !t.bPESHeaderDone && t.vPES.size() >= 40 ) {
		MPGPESHeader h;
		t.bPESHeaderDone = true;
		if ( MPGParsePESHeader( t.vPES.data(), (DWORD)t.vPES.size(), h ) ) {
			TimelineNote( t.tl, t.nPESPos, h.bPTS, h.nPTS, h.bDTS, h.nDTS, true );
			if ( (h.bMarkerError || h.bFlagsError) && ++t.nPESErrors <= MPG_MAX_POSITIONS )
				OSNodeCreateAlert( m_htiTS, CIOService::EPRIORITY::EP_WARNING, "PID " + MPGHex( pid, 4 ) + ": PES header at " + ToString( t.nPESPos ) + (h.bFlagsError ? " has invalid PTS_DTS_flags" : " has a wrong timestamp marker bit") );
		}
	}
	if ( bWantDecode && !t.bPESBroken && t.vPES.size() >= MPG_MAX_PES_BUFFER ) {
		TSDecodePES( t, pid );
		t.bPESDecoded = true;
	}
}

void CMPGParser::TSDecodePES( TSPID& t, WORD pid )
{
	MPGPESHeader h;
	const DWORD nSize = (DWORD)t.vPES.size();
	if ( !MPGParsePESHeader( t.vPES.data(), nSize, h ) || h.nHeaderSize >= nSize || h.nScrambling != 0 || !MPGHasPESExtension( h.nStreamId ) )
		return;
	const int hti = OSNodeCreateValue( m_htiTS, 2, "PES on PID " + MPGHex( pid, 4 ) + " (" + TSPIDLabel( pid ) + ") at " + ToString( t.nPESPos ) + ": stream_id " + MPGHex( h.nStreamId, 2 )
		+ (h.bPTS ? ", PTS " + MPGPTSString( h.nPTS ) : "") + ", " + ToString( nSize - h.nHeaderSize ) + " payload bytes analysed" );
	ESDecode( hti, t.eCodec, h.nStreamId, t.vPES.data() + h.nHeaderSize, nSize - h.nHeaderSize, t.es );
}

void CMPGParser::TSFinishPES( TSPID& t, WORD pid, bool bEOF )
{
	if ( !t.bPES )
		return;
	t.bPES = false;
	if ( !t.bPESHeaderDone ) {
		MPGPESHeader h;
		t.bPESHeaderDone = true;
		if ( MPGParsePESHeader( t.vPES.data(), (DWORD)t.vPES.size(), h ) )
			TimelineNote( t.tl, t.nPESPos, h.bPTS, h.nPTS, h.bDTS, h.nDTS, true );
	}
	if ( t.nPESLength != 0 && !t.bPESBroken ) {
		const QWORD nExpected = 6ull + t.nPESLength;
		if ( !(bEOF && t.nPESTotal < nExpected) && t.nPESTotal != nExpected ) { // truncated by the end of file: counted in TSSummary
			++t.nPESLenErrors;
			if ( t.nPESLenErrors <= MPG_MAX_POSITIONS )
				OSNodeCreateAlert( m_htiTS, CIOService::EPRIORITY::EP_WARNING, "PID " + MPGHex( pid, 4 ) + ": PES packet at " + ToString( t.nPESPos ) + " has " + ToString( t.nPESTotal ) + " bytes, PES_packet_length announces " + ToString( nExpected ) );
		}
	}
	if ( !t.bPESDecoded && !t.bPESBroken && t.es.nDecoded < MPG_MAX_PES_DECODE && !t.vPES.empty() )
		TSDecodePES( t, pid );
	t.bPESDecoded = true;
	if ( t.es.nDecoded >= MPG_MAX_PES_DECODE )
		std::vector<BYTE>().swap( t.vPES );
	else
		t.vPES.clear();
}

void CMPGParser::TSSummary( int hti )
{
	QWORD nTruncated = 0;
	std::vector<QWORD> vTruncated;
	for ( std::map<WORD, TSPID>::iterator it = m_mTSPID.begin(); it != m_mTSPID.end(); ++it ) {
		const TSPID& t = it->second;
		if ( t.bPES && t.nPESLength != 0 && !t.bPESBroken && t.nPESTotal < 6ull + t.nPESLength && ++nTruncated <= MPG_MAX_POSITIONS )
			vTruncated.push_back( t.nPESPos );
		TSFinishPES( it->second, it->first, true );
	}
	const int hs = OSNodeCreateValue( hti, 1, "Transport Stream summary: " + ToString( m_nTSPackets ) + " packets of " + ToString( m_nTSPaketSize ) + " bytes, " + ToString( m_mTSPID.size() ) + " PIDs" );
	if ( m_bTSFastStop )
		OSNodeCreateValue( hs, 1, "Fast mode: analysis stopped after " + ToString( m_nTSPackets ) + " packets, the statistics cover only this part" );
	if ( m_nTSSyncLoss > 0 )
		OSNodeCreateAlert( hs, CIOService::EPRIORITY::EP_ERROR, "Sync losses: " + ToString( m_nTSSyncLoss ) + ", " + ToString( m_nTSSyncSkipped ) + " bytes skipped" );
	if ( m_nTSAFErrors > 0 )
		OSNodeCreateAlert( hs, CIOService::EPRIORITY::EP_ERROR, "Packets with invalid adaptation field: " + ToString( m_nTSAFErrors ) );
	if ( m_nTSSectionErrors > 0 )
		OSNodeCreateAlert( hs, CIOService::EPRIORITY::EP_WARNING, "PSI/SI section errors (pointer_field, length, incomplete): " + ToString( m_nTSSectionErrors ) );
	if ( m_nTSCRCErrors > 0 )
		OSNodeCreateAlert( hs, CIOService::EPRIORITY::EP_ERROR, "Sections with CRC_32 errors: " + ToString( m_nTSCRCErrors ) );
	if ( nTruncated > 0 )
		OSNodeCreateValue( hs, 2, "PES packets truncated by the end of file: " + ToString( nTruncated ) + MPGPositions( vTruncated, nTruncated ) );
	if ( m_nTSEITSchedule > 0 )
		OSNodeCreateValue( hs, 2, "EIT schedule sections (counted only): " + ToString( m_nTSEITSchedule ) );
	if ( !m_sTSUTC.empty() )
		OSNodeCreateValue( hs, 1, "UTC time (last TDT/TOT): " + m_sTSUTC );

	// duration: arrival time stamps, else the PCR PID with the most intervals, else PTS
	double fSeconds = 0;
	std::string sDurSource;
	if ( m_bTSHaveATS && m_nTSATS > 0 ) {
		fSeconds = (double)m_nTSATS / 27000000.0 * (double)m_nTSPackets / (double)std::max<QWORD>( 1, m_nTSPackets - 1 );
		sDurSource = "arrival time stamps";
	} else {
		const TSPID* pBest = nullptr;
		for ( std::map<WORD, TSPID>::const_iterator it = m_mTSPID.begin(); it != m_mTSPID.end(); ++it )
			if ( it->second.nInt > 0 && (!pBest || it->second.nInt > pBest->nInt) )
				pBest = &it->second;
		if ( pBest && pBest->nIntPackets > 0 ) {
			fSeconds = pBest->fIntSum / 1000.0 * (double)m_nTSPackets / (double)pBest->nIntPackets;
			sDurSource = "PCR";
		} else {
			for ( std::map<WORD, TSPID>::const_iterator it = m_mTSPID.begin(); it != m_mTSPID.end(); ++it )
				if ( it->second.tl.bHave )
					fSeconds = std::max( fSeconds, (double)(it->second.tl.nMax - it->second.tl.nMin) / 90000.0 );
			if ( fSeconds > 0 )
				sDurSource = "PTS";
		}
	}
	if ( fSeconds > 0 )
		OSNodeCreateValue( hs, 1, "Duration (from " + sDurSource + "): " + MPGFixed( fSeconds, 3 ) + " s, total bitrate " + MPGFixed( (double)m_nTSPackets * 188.0 * 8.0 / fSeconds / 1000.0, 1 ) + " kbit/s" );

	const TSPID* pVideo = nullptr;
	const TSPID* pAudio = nullptr;
	WORD nVideoPID = 0, nAudioPID = 0;
	for ( std::map<WORD, TSPID>::const_iterator it = m_mTSPID.begin(); it != m_mTSPID.end(); ++it ) {
		const WORD pid = it->first;
		const TSPID& t = it->second;
		const std::string sLabel = TSPIDLabel( pid );
		if ( t.nPackets == 0 ) {
			if ( !m_bTSFastStop && t.nKind == TK_PES )
				OSNodeCreateValue( hs, 2, "PID " + MPGHex( pid, 4 ) + " (" + sLabel + "): announced, but no packets" );
			continue;
		}
		m_sSummary += "PID: 0x" + ToHexString( pid ) + ", Packets: " + ToString( t.nPackets ) + "\n";
		std::string s = "PID " + MPGHex( pid, 4 ) + (sLabel.empty() ? "" : " (" + sLabel + ")") + ": " + ToString( t.nPackets ) + " packets ("
			+ MPGFixed( 100.0 * (double)t.nPackets / (double)std::max<QWORD>( 1, m_nTSPackets ), 2 ) + " %), " + ToString( t.nPayloadBytes ) + " payload bytes";
		if ( fSeconds > 0 )
			s += ", " + MPGFixed( (double)t.nPackets * 188.0 * 8.0 / fSeconds / 1000.0, 1 ) + " kbit/s";
		const int hp = OSNodeCreateValue( hs, 1, s );
		if ( t.pH26x ) {
			t.pH26x->StreamEnd();
			const int hc = OSNodeCreateValue( hp, 1, std::string( codec::H26xName( t.pH26x->Codec() ) ) + " analysis: " + t.pH26x->SummaryLine() );
			codec::CCodecOutput out;
			t.pH26x->Summary( out );
			EmitCodecOutput( hc, out );
		}
		if ( t.pVideo ) {
			t.pVideo->StreamEnd();
			const int hc = OSNodeCreateValue( hp, 1, std::string( codec::VideoName( t.pVideo->Codec() ) ) + " analysis: " + t.pVideo->SummaryLine() );
			codec::CCodecOutput out;
			t.pVideo->Summary( out );
			EmitCodecOutput( hc, out );
		}
		if ( t.pAudio )
			t.pAudio->StreamEnd();
		if ( t.pAudio && (t.pAudio->Frames() > 0 || t.nPESStarts > 1) ) { // no summary for a PID with a single PES and no frame (hostile/garbage PIDs)
			const int hc = OSNodeCreateValue( hp, 1, std::string( codec::AudioName( t.pAudio->Codec() ) ) + " analysis: " + t.pAudio->SummaryLine() );
			codec::CCodecOutput out;
			t.pAudio->Summary( out );
			EmitCodecOutput( hc, out );
			if ( t.nOpusSkipped )
				OSNodeCreateAlert( hc, CIOService::EPRIORITY::EP_WARNING, ToString( t.nOpusSkipped ) + " bytes skipped while searching the opus_control_header!" );
			if ( !t.vOpus.empty() )
				OSNodeCreateAlert( hc, CIOService::EPRIORITY::EP_INFO, "The last access unit is incomplete (" + ToString( t.vOpus.size() ) + " bytes)." );
		}
		if ( t.nCCErrors > 0 )
			OSNodeCreateAlert( hp, CIOService::EPRIORITY::EP_WARNING, "Continuity counter errors: " + ToString( t.nCCErrors ) + MPGPositions( t.vCCErrPos, t.nCCErrors ) );
		if ( t.nDuplicates > 0 )
			OSNodeCreateValue( hp, 2, "Duplicate packets: " + ToString( t.nDuplicates ) );
		if ( t.nTEI > 0 )
			OSNodeCreateAlert( hp, CIOService::EPRIORITY::EP_ERROR, "Packets with transport_error_indicator: " + ToString( t.nTEI ) );
		if ( t.nScrambled > 0 )
			OSNodeCreateValue( hp, 1, "Scrambled packets: " + ToString( t.nScrambled ) );
		if ( t.nSectionErrors > 0 )
			OSNodeCreateValue( hp, 2, "Section errors: " + ToString( t.nSectionErrors ) );
		if ( t.nPESErrors > 0 )
			OSNodeCreateAlert( hp, CIOService::EPRIORITY::EP_WARNING, "PES header errors: " + ToString( t.nPESErrors ) );
		if ( t.nPESLenErrors > 0 )
			OSNodeCreateAlert( hp, CIOService::EPRIORITY::EP_WARNING, "PES packets not matching PES_packet_length: " + ToString( t.nPESLenErrors ) );
		if ( t.nPCR > 0 ) {
			const int hc = OSNodeCreateValue( hp, 1, "PCR: " + ToString( t.nPCR ) + (t.nInt > 0 ? ", interval min/avg/max " + MPGFixed( t.fIntMin, 2 ) + "/" + MPGFixed( t.fIntSum / (double)t.nInt, 2 ) + "/" + MPGFixed( t.fIntMax, 2 ) + " ms" : "")
				+ (t.bPCRPID ? "" : " (not the PCR_PID of a PMT)") );
			if ( t.nIntGT40 > 0 )
				OSNodeCreateAlert( hc, CIOService::EPRIORITY::EP_WARNING, "PCR intervals > 40 ms: " + ToString( t.nIntGT40 ) + " (> 100 ms: " + ToString( t.nIntGT100 ) + ")" + MPGPositions( t.vPCRGT40Pos, t.nIntGT40 ) );
			if ( t.nPCRDiscFlag > 0 )
				OSNodeCreateValue( hc, 1, "Signalled discontinuities (discontinuity_indicator): " + ToString( t.nPCRDiscFlag ) );
			if ( t.nPCRJumps > 0 )
				OSNodeCreateAlert( hc, CIOService::EPRIORITY::EP_WARNING, "PCR discontinuities without discontinuity_indicator (backwards, repeated or > 1 s): " + ToString( t.nPCRJumps ) + MPGPositions( t.vPCRJumpPos, t.nPCRJumps ) );
			// accuracy: least squares line PCR = a + b * x per segment, x = byte position (or arrival time stamp)
			double fMaxDev = 0, fSumSq = 0, fSlope = 0;
			size_t nUsed = 0, nBestSeg = 0;
			for ( size_t i = 0; i < t.vPCR.size(); ) {
				size_t j = i;
				while ( j < t.vPCR.size() && t.vPCR[j].nSeg == t.vPCR[i].nSeg )
					++j;
				if ( j - i >= 3 ) {
					const double x0 = t.vPCR[i].x, y0 = t.vPCR[i].y;
					double mx = 0, my = 0;
					for ( size_t k = i; k < j; ++k ) {
						mx += t.vPCR[k].x - x0;
						my += t.vPCR[k].y - y0;
					}
					mx /= (double)(j - i);
					my /= (double)(j - i);
					double sxx = 0, sxy = 0;
					for ( size_t k = i; k < j; ++k ) {
						const double dx = t.vPCR[k].x - x0 - mx;
						sxx += dx * dx;
						sxy += dx * (t.vPCR[k].y - y0 - my);
					}
					if ( sxx > 0 ) {
						const double b = sxy / sxx;
						for ( size_t k = i; k < j; ++k ) {
							const double r = (t.vPCR[k].y - y0 - my) - b * (t.vPCR[k].x - x0 - mx);
							fMaxDev = std::max( fMaxDev, r < 0 ? -r : r );
							fSumSq += r * r;
						}
						nUsed += j - i;
						if ( j - i > nBestSeg ) {
							nBestSeg = j - i;
							fSlope = b;
						}
					}
				}
				i = j;
			}
			if ( nUsed > 0 ) {
				const double fMaxNs = fMaxDev * 1000.0 / 27.0, fRmsNs = std::sqrt( fSumSq / (double)nUsed ) * 1000.0 / 27.0;
				std::string sAcc = "PCR deviation from a constant " + std::string( m_bTSHaveATS ? "arrival clock" : "bitrate") + ": max " + MPGFixed( fMaxNs, 0 ) + " ns, rms " + MPGFixed( fRmsNs, 0 ) + " ns (" + ToString( nUsed ) + " PCRs)";
				if ( !m_bTSHaveATS && fSlope > 0 )
					sAcc += ", PCR bitrate " + MPGFixed( 8.0 * 27000000.0 / fSlope / 1000.0, 1 ) + " kbit/s";
				OSNodeCreateValue( hc, 2, sAcc );
				if ( fMaxNs > 500.0 && fMaxNs <= 100000.0 )
					OSNodeCreateAlert( hc, CIOService::EPRIORITY::EP_WARNING, "PCR jitter estimate " + MPGFixed( fMaxNs, 0 ) + " ns exceeds 500 ns" );
				else if ( fMaxNs > 100000.0 )
					OSNodeCreateValue( hc, 2, "Large deviation: the stream is probably not muxed at a constant bitrate (VBR), jitter can not be estimated" );
			}
		}
		if ( t.nKind == TK_PES ) {
			TimelinePrint( hp, t.tl );
			if ( t.tl.bHave ) {
				if ( !pVideo && MPGIsVideo( t.eCodec ) ) {
					pVideo = &t;
					nVideoPID = pid;
				}
				if ( !pAudio && MPGIsAudio( t.eCodec ) ) {
					pAudio = &t;
					nAudioPID = pid;
				}
			}
		}
	}
	if ( pVideo && pAudio ) {
		const long long d = MPGPTSDelta( pAudio->tl.nFirstRaw, pVideo->tl.nFirstRaw );
		const std::string s = "A/V start offset (first PTS audio PID " + MPGHex( nAudioPID, 4 ) + " - video PID " + MPGHex( nVideoPID, 4 ) + "): " + MPGFixed( (double)d / 90.0, 1 ) + " ms";
		if ( d > 90000 || d < -90000 )
			OSNodeCreateAlert( hs, CIOService::EPRIORITY::EP_WARNING, s );
		else
			OSNodeCreateValue( hs, 1, s );
	}
	if ( !m_mTSTable.empty() ) {
		const int ht = OSNodeCreateValue( hs, 2, "Tables: " + ToString( m_mTSTable.size() ) );
		for ( std::map<QWORD, TSTABLE>::const_iterator it = m_mTSTable.begin(); it != m_mTSTable.end(); ++it ) {
			const WORD pid = (WORD)(it->first >> 40);
			const BYTE tid = (BYTE)(it->first >> 32);
			const WORD ext = (WORD)(it->first >> 16);
			const BYTE sec = (BYTE)(it->first >> 8);
			const TSTABLE& tb = it->second;
			OSNodeCreateValue( ht, 2, MPGTableName( tid ) + " (table_id " + MPGHex( tid, 2 ) + ", PID " + MPGHex( pid, 4 ) + ", extension " + ToString( ext ) + ", section " + ToString( (int)sec ) + "): received " + ToString( tb.nSeen )
				+ ", shown " + ToString( tb.nShown ) + (tb.nCRCErrors ? ", CRC errors " + ToString( tb.nCRCErrors ) : "") );
		}
	}
}

//////////////////////////////////////////////////////////////////////////////
// Program Stream

static WORD MPGPSKey( BYTE nStreamId, const BYTE* p, DWORD n ) // p, n: PES payload
{
	if ( nStreamId != PRIVATE_STREAM_1 || n < 1 )
		return nStreamId;
	if ( n >= 2 && p[0] == 0x0B && p[1] == 0x77 )
		return 0xBDFF; // AC-3 without DVD substream header
	return (WORD)(0xBD00 | p[0]);
}

static std::string MPGPSStreamName( WORD nKey )
{
	if ( (nKey & 0xFF00) == 0xBD00 ) {
		const BYTE s = (BYTE)nKey;
		if ( nKey == 0xBDFF ) return "Private Stream 1 (AC-3, no substream header)";
		if ( s >= 0x20 && s <= 0x3F ) return "Subpicture " + ToString( s - 0x20 );
		if ( s >= 0x80 && s <= 0x87 ) return "AC-3 " + ToString( s - 0x80 );
		if ( s >= 0x88 && s <= 0x8F ) return "DTS " + ToString( s - 0x88 );
		if ( s >= 0x90 && s <= 0x97 ) return "SDDS " + ToString( s - 0x90 );
		if ( s >= 0xA0 && s <= 0xA7 ) return "LPCM " + ToString( s - 0xA0 );
		if ( s >= 0xB0 && s <= 0xBF ) return "MLP/TrueHD " + ToString( s - 0xB0 );
		if ( s >= 0xC0 && s <= 0xCF ) return "E-AC-3 " + ToString( s - 0xC0 );
		return "Private Stream 1 substream " + MPGHex( s, 2 );
	}
	if ( nKey >= 0xC0 && nKey <= 0xDF ) return "Audio Stream " + ToString( nKey & 0x1F );
	if ( nKey >= 0xE0 && nKey <= 0xEF ) return "Video Stream " + ToString( nKey & 0x0F );
	switch ( nKey ) {
	case PROGRAM_STREAM_MAP: return "Program Stream Map";
	case PRIVATE_STREAM_1: return "Private Stream 1";
	case PADDING_STREAM: return "Padding Stream";
	case PRIVATE_STREAM_2: return "Private Stream 2 (navigation)";
	default: return "Stream " + MPGHex( nKey, 2 );
	}
}

void CMPGParser::PSReset()
{
	m_mPSStream.clear();
	memset( m_anPSMStreamType, 0, sizeof( m_anPSMStreamType ) );
	m_bPSM = m_bPSHaveSCR = m_bPSRateBound = m_bPSFastStop = false;
	m_nPSMVersion = 0;
	m_nPSMRepeats = m_nPSPacks = m_nPSResync = m_nPSQuietUnits = 0;
	m_nPSQuietStart = (QWORD)-1;
	m_nPSLastSCR = m_nPSLastSCRPos = m_nPSInt = m_nPSIntGT700 = m_nPSSCRJumps = m_nPSRateBytes = 0;
	m_fPSIntMin = m_fPSIntMax = m_fPSIntSum = m_fPSRateSec = 0;
	m_vPSSCRPos.clear();
	m_nPSMuxMin = m_nPSMuxMax = m_nPSRateBound = 0;
}

void CMPGParser::PSNoteSCR( QWORD nPos, QWORD nSCR, DWORD nMuxRate )
{
	++m_nPSPacks;
	if ( m_nPSPacks == 1 || nMuxRate < m_nPSMuxMin )
		m_nPSMuxMin = nMuxRate;
	if ( nMuxRate > m_nPSMuxMax )
		m_nPSMuxMax = nMuxRate;
	nSCR %= MPG_PCR_MOD;
	if ( m_bPSHaveSCR ) {
		const QWORD d = (nSCR + MPG_PCR_MOD - m_nPSLastSCR) % MPG_PCR_MOD;
		if ( d == 0 || d > 27000000ull * 10 || nPos <= m_nPSLastSCRPos )
			++m_nPSSCRJumps;
		else {
			const double ms = (double)d / 27000.0;
			if ( m_nPSInt == 0 || ms < m_fPSIntMin )
				m_fPSIntMin = ms;
			if ( m_nPSInt == 0 || ms > m_fPSIntMax )
				m_fPSIntMax = ms;
			m_fPSIntSum += ms;
			++m_nPSInt;
			if ( ms > 700.0 ) {
				++m_nPSIntGT700;
				if ( m_vPSSCRPos.size() < MPG_MAX_POSITIONS )
					m_vPSSCRPos.push_back( nPos );
			}
			m_nPSRateBytes += nPos - m_nPSLastSCRPos;
			m_fPSRateSec += (double)d / 27000000.0;
		}
	}
	m_bPSHaveSCR = true;
	m_nPSLastSCR = nSCR;
	m_nPSLastSCRPos = nPos;
}

void CMPGParser::PSNotePES( WORD nKey, QWORD nPos, const MPGPESHeader* pHdr, DWORD nSize )
{
	PSSTREAM& s = m_mPSStream[nKey];
	++s.nPackets;
	s.nBytes += nSize;
	if ( pHdr && MPGHasPESExtension( pHdr->nStreamId ) && pHdr->nStreamId != PADDING_STREAM )
		TimelineNote( s.tl, nPos, pHdr->bPTS, pHdr->nPTS, pHdr->bDTS, pHdr->nDTS, true );
}

bool CMPGParser::PSWantsPayload( BYTE bType ) const
{
	if ( bType == PROGRAM_STREAM_MAP || bType == PRIVATE_STREAM_1 || bType == PRIVATE_STREAM_2 )
		return true;
	if ( !m_bPSM || bType < 0xC0 || bType > 0xEF || m_anPSMStreamType[bType] == 0 )
		return false; // MPEG audio/video: the classic parsers
	const ECODEC e = MPGCodecFromStreamType( m_anPSMStreamType[bType], ESDESC(), false );
	return e != ECODEC::EC_MPEG1V && e != ECODEC::EC_MPEG2V && e != ECODEC::EC_MPEGA && e != ECODEC::EC_UNKNOWN;
}

// Whole PES packet read from the file (independent of the Bitstream), the read position is set behind the packet
bool CMPGParser::PSPayloadPacket( int hti, BYTE bType, DWORD nLen, QWORD nPESStart, const MPGPESHeader* pHdr )
{
	const QWORD nEnd = nPESStart + 6 + nLen;
	const QWORD nFileSize = GetReadFileSize();
	const DWORD nSize = (DWORD)(std::min( nEnd, nFileSize ) - std::min( nPESStart, nFileSize ));
	std::vector<BYTE> v( nSize );
	if ( nSize < 6 || !SetReadPos( nPESStart ) || !ReadN( v.data(), nSize ) ) {
		SetReadPos( std::min( nEnd, nFileSize ) );
		return false;
	}
	SetReadPos( std::min( nEnd, nFileSize ) );
	const bool bTruncated = nEnd > nFileSize;
	MPGPESHeader h;
	if ( pHdr )
		h = *pHdr;
	else
		MPGParsePESHeader( v.data(), nSize, h );
	if ( bType == PROGRAM_STREAM_MAP ) {
		PSNotePES( bType, nPESStart, nullptr, nSize );
		PSMap( hti, v.data(), nSize );
		return true;
	}
	if ( bType == PRIVATE_STREAM_2 ) {
		PSNotePES( bType, nPESStart, nullptr, nSize );
		PSNav( hti, v.data(), nSize );
		return true;
	}
	const DWORD hs = h.nHeaderSize;
	if ( hs >= nSize ) {
		PSNotePES( bType, nPESStart, &h, nSize );
		return true;
	}
	const BYTE* pl = v.data() + hs;
	const DWORD nl = nSize - hs;
	const WORD nKey = MPGPSKey( bType, pl, nl );
	PSNotePES( nKey, nPESStart, &h, nSize );
	PSSTREAM& s = m_mPSStream[nKey];
	if ( s.es.nDecoded >= MPG_MAX_PES_DECODE || bTruncated || h.nScrambling != 0 )
		return true;
	const int h2 = OSNodeCreateValue( hti, 2, MPGPSStreamName( nKey ) + " at " + ToString( nPESStart ) + (h.bPTS ? ", PTS " + MPGPTSString( h.nPTS ) : "") );
	if ( bType != PRIVATE_STREAM_1 ) {
		const ECODEC e = MPGCodecFromStreamType( m_anPSMStreamType[bType], ESDESC(), false );
		ESDecode( h2, e, bType, pl, nl, s.es );
		return true;
	}
	const BYTE sub = (BYTE)nKey;
	if ( nKey == 0xBDFF ) {
		ESDecode( h2, ECODEC::EC_AC3, bType, pl, nl, s.es );
	} else if ( sub >= 0x20 && sub <= 0x3F ) {
		++s.es.nDecoded;
		if ( nl >= 5 )
			OSNodeCreateValue( h2, 2, "Subpicture unit: SPU size " + ToString( MPGBE16( pl + 1 ) ) + ", control sequence offset " + ToString( MPGBE16( pl + 3 ) ) + " (valid in the first packet of a unit)" );
	} else if ( sub >= 0xA0 && sub <= 0xA7 ) {
		++s.es.nDecoded;
		codec::CCodecOutput out;
		codec::DecodeDvdLpcmHeader( std::span<const BYTE>( pl + 1, nl - 1 ), out );
		EmitCodecOutput( h2, out );	} else if ( (sub >= 0x80 && sub <= 0x8F) || (sub >= 0xC0 && sub <= 0xCF) ) {
		if ( nl > 4 ) {
			OSNodeCreateValue( h2, 3, "number_of_frame_headers " + ToString( (int)pl[1] ) + ", first_access_unit_pointer " + ToString( MPGBE16( pl + 2 ) ) );
			ESDecode( h2, sub <= 0x87 ? ECODEC::EC_AC3 : (sub <= 0x8F ? ECODEC::EC_DTS : ECODEC::EC_EAC3), bType, pl + 4, nl - 4, s.es );
		}
	} else if ( sub >= 0xB0 && sub <= 0xBF ) {
		ESDecode( h2, ECODEC::EC_TRUEHD, bType, pl + 1, nl - 1, s.es );
	} else
		ESDecode( h2, ECODEC::EC_PRIVATE, bType, pl + 1, nl - 1, s.es );
	return true;
}

// PES packet of a video stream (stream_id 0xE0..0xEF) at nPos: the payload goes to the codec module stream
void CMPGParser::PSVideoPES( BLOCK& b, BYTE code, QWORD nPos, DWORD nLen, DWORD nHeaderSize )
{
	if ( nHeaderSize >= 6 + nLen )
		return;
	const BYTE* p = BlockGet( b, nPos, 6 + nLen );
	if ( !p )
		return;
	PSSTREAM& s = m_mPSStream[code];
	const BYTE* pl = p + nHeaderSize;
	const DWORD nl = 6 + nLen - nHeaderSize;
	if ( !s.bVideoInit ) {
		s.bVideoInit = true;
		ECODEC e = (m_bPSM && m_anPSMStreamType[code] != 0) ? MPGCodecFromStreamType( m_anPSMStreamType[code], ESDESC(), false ) : MPGDetectES( pl, nl );
		if ( e == ECODEC::EC_UNKNOWN && !m_bPSM )
			e = ECODEC::EC_MPEG2V;
		s.pVideo = codec::CreateVideoStream( MPGVideoOf( e ) );
		s.nCodecFrom = nPos;
	}
	if ( s.pVideo )
		s.pVideo->Stream( std::span<const BYTE>( pl, nl ) );
}

// PES packet of an audio stream at nPos: the payload goes to the codec module stream
void CMPGParser::PSAudioPES( BLOCK& b, BYTE code, WORD nKey, QWORD nPos, DWORD nLen, DWORD nHeaderSize )
{
	codec::EAudio e = codec::EAudio::Unknown;
	DWORD nSkip = 0; // private stream 1: sub stream id, number_of_frame_headers, first_access_unit_pointer
	if ( code >= 0xC0 && code <= 0xDF )
		e = (m_bPSM && m_anPSMStreamType[code] != 0) ? MPGAudioOf( MPGCodecFromStreamType( m_anPSMStreamType[code], ESDESC(), false ) ) : codec::EAudio::Mpa;
	else if ( nKey == 0xBDFF )
		e = codec::EAudio::Ac3;
	else if ( nKey >= 0xBD80 && nKey <= 0xBD87 ) {
		e = codec::EAudio::Ac3;
		nSkip = 4;
	} else if ( nKey >= 0xBD88 && nKey <= 0xBD8F ) {
		e = codec::EAudio::Dts;
		nSkip = 4;
	} else if ( nKey >= 0xBDC0 && nKey <= 0xBDCF ) {
		e = codec::EAudio::Eac3;
		nSkip = 4;
	} else if ( nKey >= 0xBDB0 && nKey <= 0xBDBF ) {
		e = codec::EAudio::TrueHd;
		nSkip = 1;
	}
	if ( e == codec::EAudio::Unknown || nHeaderSize + nSkip >= 6 + nLen )
		return;
	const BYTE* p = BlockGet( b, nPos, 6 + nLen );
	if ( !p )
		return;
	PSSTREAM& s = m_mPSStream[nKey];
	if ( !s.pAudio ) {
		s.pAudio = codec::CreateAudioStream( e );
		s.nCodecFrom = nPos;
	}
	s.pAudio->Stream( std::span<const BYTE>( p + nHeaderSize + nSkip, 6 + nLen - nHeaderSize - nSkip ) );
}

void CMPGParser::PSMap( int hti, const BYTE* p, DWORD n )
{
	if ( n < 16 ) {
		OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Program Stream Map too short (" + ToString( n ) + " bytes)" );
		return;
	}
	const BYTE nVersion = (BYTE)(p[6] & 0x1F);
	if ( m_bPSM && nVersion == m_nPSMVersion ) {
		++m_nPSMRepeats;
		return;
	}
	const bool bCRC = MPGCRC32( p, n ) == 0 || MPGCRC32( p + 6, n - 6 ) == 0;
	const int h = OSNodeCreateValue( hti, 2, "Program Stream Map: version " + ToString( (int)nVersion ) + ", current_next_indicator " + ToString( p[6] >> 7 ) + ", single_extension_stream_flag " + ToString( (p[6] >> 6) & 1 )
		+ (bCRC ? ", CRC_32 ok" : "") );
	if ( !bCRC ) {
		OSNodeCreateAlert( h, CIOService::EPRIORITY::EP_ERROR, "Program Stream Map CRC_32 error, map ignored" );
		return;
	}
	if ( n - 6 > 1018 )
		OSNodeCreateAlert( h, CIOService::EPRIORITY::EP_WARNING, "program_stream_map_length > 1018" );
	m_bPSM = true;
	m_nPSMVersion = nVersion;
	const DWORD nEnd = n - 4;
	DWORD nInfo = MPGBE16( p + 8 );
	if ( 10 + nInfo + 2 > nEnd ) {
		OSNodeCreateAlert( h, CIOService::EPRIORITY::EP_ERROR, "program_stream_info_length " + ToString( nInfo ) + " exceeds the map" );
		return;
	}
	Descriptors( h, p + 10, nInfo, DC_PSM, nullptr, 0 );
	DWORD o = 10 + nInfo;
	DWORD nMap = MPGBE16( p + o );
	o += 2;
	if ( o + nMap > nEnd ) {
		OSNodeCreateAlert( h, CIOService::EPRIORITY::EP_ERROR, "elementary_stream_map_length " + ToString( nMap ) + " exceeds the map" );
		nMap = nEnd - o;
	}
	const DWORD e = o + nMap;
	while ( o + 4 <= e ) {
		const BYTE st = p[o], sid = p[o + 1];
		DWORD l = MPGBE16( p + o + 2 );
		const int hs = OSNodeCreateValue( h, 2, "stream_id " + MPGHex( sid, 2 ) + ": stream_type " + MPGHex( st, 2 ) + " (" + MPGStreamTypeName( st, false ) + ")" );
		if ( o + 4 + l > e ) {
			OSNodeCreateAlert( hs, CIOService::EPRIORITY::EP_ERROR, "elementary_stream_info_length " + ToString( l ) + " exceeds the map" );
			l = e - o - 4;
		}
		ESDESC d;
		Descriptors( hs, p + o + 4, l, DC_PSM, &d, st );
		m_anPSMStreamType[sid] = st;
		o += 4 + l;
	}
}

void CMPGParser::PSNav( int hti, const BYTE* p, DWORD n ) const
{
	if ( n < 7 )
		return;
	const BYTE sub = p[6];
	const BYTE* d = p + 7;
	const DWORD nd = n - 7;
	if ( sub == 0x00 ) { // PCI
		if ( nd < 28 ) {
			OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_WARNING, "DVD PCI packet too short" );
			return;
		}
		const DWORD s = MPGBE32( d + 12 ), e = MPGBE32( d + 16 );
		const int h = OSNodeCreateValue( hti, 2, "DVD NAV PCI: nv_pck_lbn " + ToString( MPGBE32( d ) ) + ", vobu_s_ptm " + MPGPTSString( s ) + ", vobu_e_ptm " + MPGPTSString( e ) + ", e_eltm " + MPGDVDTime( d + 24 ) );
		OSNodeCreateValue( h, 3, "vobu_cat " + MPGHex( MPGBE16( d + 4 ), 4 ) + ", vobu_uop_ctl " + MPGHex( MPGBE32( d + 8 ), 8 ) + ", vobu_se_e_ptm " + ToString( MPGBE32( d + 20 ) ) );
		if ( e < s )
			OSNodeCreateAlert( h, CIOService::EPRIORITY::EP_WARNING, "vobu_e_ptm < vobu_s_ptm" );
	} else if ( sub == 0x01 ) { // DSI
		if ( nd < 52 ) {
			OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_WARNING, "DVD DSI packet too short" );
			return;
		}
		const int h = OSNodeCreateValue( hti, 2, "DVD NAV DSI: nv_pck_scr " + ToString( MPGBE32( d ) ) + ", nv_pck_lbn " + ToString( MPGBE32( d + 4 ) ) + ", vobu_ea " + ToString( MPGBE32( d + 8 ) )
			+ ", vob_idn " + ToString( MPGBE16( d + 24 ) ) + ", c_idn " + ToString( (int)d[27] ) + ", c_eltm " + MPGDVDTime( d + 28 ) );
		OSNodeCreateValue( h, 3, "vobu_1stref_ea " + ToString( MPGBE32( d + 12 ) ) + ", vobu_2ndref_ea " + ToString( MPGBE32( d + 16 ) ) + ", vobu_3rdref_ea " + ToString( MPGBE32( d + 20 ) )
			+ ", vob_v_s_ptm " + MPGPTSString( MPGBE32( d + 44 ) ) + ", vob_v_e_ptm " + MPGPTSString( MPGBE32( d + 48 ) ) );
	} else
		OSNodeCreateValue( hti, 3, "Private Stream 2 substream " + MPGHex( sub, 2 ) + ", " + ToString( nd ) + " bytes" );
}

// Quiet pass from nPos to the end of file: pack/SCR statistics, timestamps, decoding of the first PES packets of streams seen late
bool CMPGParser::PSQuietScan( int hti, QWORD nPos )
{
	const QWORD nFileSize = GetReadFileSize();
	BLOCK b;
	b.v.resize( 512 * 1024 );
	const int hq = OSNodeCreateValue( hti, 3, "Quiet analysis of the rest of the file from " + ToString( nPos ) );
	// the video and audio PES packets in front of nPos (traced part) for the whole stream analysis (PSVideoPES, PSAudioPES), packs and PES packets only
	for ( QWORD q = 0; q + 6 <= nPos; ) {
		const BYTE* p = BlockGet( b, q, (DWORD)std::min<QWORD>( 64, nFileSize - q ) );
		if ( !p )
			break;
		const DWORD nAvail = (DWORD)std::min<QWORD>( 64, nFileSize - q );
		if ( p[0] != 0 || p[1] != 0 || p[2] != 1 || p[3] < 0xB9 ) {
			q = BlockFindStartCode( b, q + 1, 0xBA );
			continue;
		}
		if ( p[3] == 0xB9 )
			q += 4;
		else if ( p[3] == 0xBA ) {
			if ( nAvail >= 14 && (p[4] & 0xC0) == 0x40 )
				q += 14 + (p[13] & 7);
			else if ( nAvail >= 12 && (p[4] & 0xF0) == 0x20 )
				q += 12;
			else
				q = BlockFindStartCode( b, q + 4, 0xBA );
		} else {
			const DWORD nLen = MPGBE16( p + 4 );
			if ( nLen == 0 ) {
				q = BlockFindStartCode( b, q + 6, 0xBA );
				continue;
			}
			const BYTE code = p[3];
			const bool bVideo = code >= 0xE0 && code <= 0xEF;
			const bool bAudio = (code >= 0xC0 && code <= 0xDF) || code == PRIVATE_STREAM_1;
			if ( (bVideo || bAudio) && q + 6 + nLen <= nPos ) {
				MPGPESHeader h;
				MPGParsePESHeader( p, nAvail, h );
				if ( h.nScrambling == 0 ) {
					if ( bVideo )
						PSVideoPES( b, code, q, nLen, h.nHeaderSize );
					else if ( code != PRIVATE_STREAM_1 || h.nHeaderSize < nAvail )
						PSAudioPES( b, code, code == PRIVATE_STREAM_1 ? MPGPSKey( code, p + h.nHeaderSize, nAvail - h.nHeaderSize ) : WORD( code ), q, nLen, h.nHeaderSize );
				}
			}
			q += 6 + nLen;
		}
	}
	bool bFirst = true;
	while ( nPos + 4 <= nFileSize ) {
		if ( Settings.nFastmodeCount > 0 && m_nPSQuietUnits >= Settings.nFastmodeCount ) {
			m_bPSFastStop = true;
			break;
		}
		const BYTE* p = BlockGet( b, nPos, (DWORD)std::min<QWORD>( 64, nFileSize - nPos ) );
		if ( !p )
			break;
		const DWORD nAvail = (DWORD)std::min<QWORD>( 64, nFileSize - nPos );
		if ( p[0] != 0 || p[1] != 0 || p[2] != 1 || p[3] < 0xB9 ) {
			if ( !bFirst )
				++m_nPSResync;
			nPos = BlockFindStartCode( b, nPos + 1, 0xBA );
			bFirst = false;
			continue;
		}
		bFirst = false;
		++m_nPSQuietUnits;
		if ( (m_nPSQuietUnits & 0x3FF) == 0 )
			OSStatsSet( nPos );
		const BYTE code = p[3];
		if ( code == 0xB9 ) {
			nPos += 4;
			continue;
		}
		if ( code == 0xBA ) {
			if ( nAvail >= 14 && (p[4] & 0xC0) == 0x40 ) { // MPEG-2
				const QWORD base = ((QWORD)((p[4] >> 3) & 7) << 30) | ((QWORD)(p[4] & 3) << 28) | ((QWORD)p[5] << 20) | ((QWORD)(p[6] >> 3) << 15) | ((QWORD)(p[6] & 3) << 13) | ((QWORD)p[7] << 5) | (QWORD)(p[8] >> 3);
				const QWORD ext = ((QWORD)(p[8] & 3) << 7) | (QWORD)(p[9] >> 1);
				const DWORD mux = ((DWORD)p[10] << 14) | ((DWORD)p[11] << 6) | (DWORD)(p[12] >> 2);
				PSNoteSCR( nPos, base * 300 + ext, mux );
				nPos += 14 + (p[13] & 7);
			} else if ( nAvail >= 12 && (p[4] & 0xF0) == 0x20 ) { // MPEG-1
				const QWORD base = ((QWORD)((p[4] >> 1) & 7) << 30) | ((QWORD)p[5] << 22) | ((QWORD)(p[6] >> 1) << 15) | ((QWORD)p[7] << 7) | (QWORD)(p[8] >> 1);
				const DWORD mux = ((DWORD)(p[9] & 0x7F) << 15) | ((DWORD)p[10] << 7) | (DWORD)(p[11] >> 1);
				PSNoteSCR( nPos, base * 300, mux );
				nPos += 12;
			} else {
				++m_nPSResync;
				nPos = BlockFindStartCode( b, nPos + 4, 0xBA );
			}
			continue;
		}
		if ( nAvail < 6 )
			break;
		const DWORD nLen = MPGBE16( p + 4 );
		if ( code == 0xBB ) {
			if ( nAvail >= 9 )
				PSNoteRateBound( ((DWORD)(p[6] & 0x7F) << 15) | ((DWORD)p[7] << 7) | (DWORD)(p[8] >> 1) );
			nPos += 6 + nLen;
			continue;
		}
		if ( nLen == 0 && code == PADDING_STREAM ) {
			PSNotePES( code, nPos, nullptr, 6 );
			nPos += 6;
			continue;
		}
		if ( nLen == 0 ) { // not allowed in a program stream: continue at the next pack
			++m_nPSResync;
			nPos = BlockFindStartCode( b, nPos + 6, 0xBA );
			continue;
		}
		MPGPESHeader h;
		MPGParsePESHeader( p, nAvail, h );
		WORD nKey = code;
		if ( code == PRIVATE_STREAM_1 && h.nHeaderSize < nAvail )
			nKey = MPGPSKey( code, p + h.nHeaderSize, nAvail - h.nHeaderSize );
		const std::map<WORD, PSSTREAM>::const_iterator it = m_mPSStream.find( nKey );
		const bool bDecode = PSWantsPayload( code ) && code != PRIVATE_STREAM_2 && h.nHeaderSize < nAvail
			&& (code == PROGRAM_STREAM_MAP || it == m_mPSStream.end() || it->second.es.nDecoded < MPG_MAX_PES_DECODE);
		if ( bDecode )
			PSPayloadPacket( hq, code, nLen, nPos, &h );
		else
			PSNotePES( nKey, nPos, MPGHasPESExtension( code ) ? &h : nullptr, 6 + nLen );
		if ( code >= 0xE0 && code <= 0xEF && h.nScrambling == 0 ) // video: the whole stream through the codec module (CodecVideo.h)
			PSVideoPES( b, code, nPos, nLen, h.nHeaderSize );
		else if ( ((code >= 0xC0 && code <= 0xDF) || code == PRIVATE_STREAM_1) && h.nScrambling == 0 ) // audio: the whole stream through the codec module (CodecAudio.h)
			PSAudioPES( b, code, nKey, nPos, nLen, h.nHeaderSize );
		nPos += 6 + nLen;
	}
	return true;
}

void CMPGParser::PSSummary( int hti )
{
	if ( m_nPSPacks == 0 && m_mPSStream.empty() )
		return;
	const int hs = OSNodeCreateValue( hti, 1, "Program Stream summary: " + ToString( m_nPSPacks ) + " packs, " + ToString( m_mPSStream.size() ) + " streams" );
	if ( m_bPSFastStop )
		OSNodeCreateValue( hs, 1, "Fast mode: analysis stopped early, the statistics cover only a part of the file" );
	else if ( m_nPSQuietStart == (QWORD)-1 )
		OSNodeCreateValue( hs, 2, "The statistics cover the traced part of the file only" );
	if ( m_nPSResync > 0 )
		OSNodeCreateAlert( hs, CIOService::EPRIORITY::EP_WARNING, "Resynchronisations to the next pack header: " + ToString( m_nPSResync ) );
	if ( m_nPSInt > 0 ) {
		const int hc = OSNodeCreateValue( hs, 1, "SCR interval min/avg/max: " + MPGFixed( m_fPSIntMin, 2 ) + "/" + MPGFixed( m_fPSIntSum / (double)m_nPSInt, 2 ) + "/" + MPGFixed( m_fPSIntMax, 2 ) + " ms" );
		if ( m_nPSIntGT700 > 0 )
			OSNodeCreateAlert( hc, CIOService::EPRIORITY::EP_WARNING, "SCR intervals > 700 ms: " + ToString( m_nPSIntGT700 ) + MPGPositions( m_vPSSCRPos, m_nPSIntGT700 ) );
	}
	if ( m_nPSSCRJumps > 0 )
		OSNodeCreateAlert( hs, CIOService::EPRIORITY::EP_WARNING, "SCR discontinuities (backwards, repeated or > 10 s): " + ToString( m_nPSSCRJumps ) );
	if ( m_nPSPacks > 0 ) {
		std::string s = "program_mux_rate: " + MPGFixed( m_nPSMuxMin * 0.4, 1 ) + (m_nPSMuxMax != m_nPSMuxMin ? " - " + MPGFixed( m_nPSMuxMax * 0.4, 1 ) : "") + " kbit/s";
		double fMeasured = 0;
		if ( m_fPSRateSec > 0 ) {
			fMeasured = (double)m_nPSRateBytes * 8.0 / m_fPSRateSec / 1000.0;
			s += ", measured (bytes between packs / SCR) " + MPGFixed( fMeasured, 1 ) + " kbit/s";
		}
		const int hm = OSNodeCreateValue( hs, 1, s );
		if ( fMeasured > m_nPSMuxMax * 0.4 * 1.05 && m_nPSMuxMax > 0 )
			OSNodeCreateAlert( hm, CIOService::EPRIORITY::EP_WARNING, "Measured rate exceeds program_mux_rate by " + MPGFixed( (fMeasured / (m_nPSMuxMax * 0.4) - 1.0) * 100.0, 1 ) + " %" );
		if ( m_bPSRateBound ) {
			OSNodeCreateValue( hm, 2, "System header rate_bound: " + MPGFixed( m_nPSRateBound * 0.4, 1 ) + " kbit/s" );
			if ( m_nPSMuxMax > m_nPSRateBound )
				OSNodeCreateAlert( hm, CIOService::EPRIORITY::EP_WARNING, "program_mux_rate (" + ToString( m_nPSMuxMax ) + ") exceeds the rate_bound (" + ToString( m_nPSRateBound ) + ") of the system header" );
		}
	}
	if ( m_nPSMRepeats > 0 )
		OSNodeCreateValue( hs, 2, "Program Stream Map repetitions (same version): " + ToString( m_nPSMRepeats ) );
	const MPGTIMELINE* pVideo = nullptr;
	const MPGTIMELINE* pAudio = nullptr;
	WORD nVideo = 0, nAudio = 0;
	for ( std::map<WORD, PSSTREAM>::const_iterator it = m_mPSStream.begin(); it != m_mPSStream.end(); ++it ) {
		const WORD nKey = it->first;
		const PSSTREAM& s = it->second;
		const BYTE st = nKey <= 0xFF ? m_anPSMStreamType[nKey] : (BYTE)0;
		const int hp = OSNodeCreateValue( hs, 1, MPGPSStreamName( nKey ) + (nKey <= 0xFF ? " (stream_id " + MPGHex( nKey, 2 ) : " (substream_id " + MPGHex( nKey & 0xFF, 2 ))
			+ (st ? ", stream_type " + MPGHex( st, 2 ) + " " + MPGStreamTypeName( st, false ) : "") + "): " + ToString( s.nPackets ) + " packets, " + ToString( s.nBytes ) + " bytes" );
		if ( nKey == PADDING_STREAM || nKey == PROGRAM_STREAM_MAP || nKey == PRIVATE_STREAM_2 )
			continue;
		if ( s.pVideo ) {
			s.pVideo->StreamEnd();
			const int hc = OSNodeCreateValue( hp, 1, std::string( codec::VideoName( s.pVideo->Codec() ) ) + " analysis (from " + ToString( s.nCodecFrom ) + "): " + s.pVideo->SummaryLine() );
			codec::CCodecOutput out;
			s.pVideo->Summary( out );
			EmitCodecOutput( hc, out );
		}
		if ( s.pAudio )
			s.pAudio->StreamEnd();
		if ( s.pAudio && (s.pAudio->Frames() > 0 || s.nPackets > 1) ) { // no summary for a stream with a single packet and no frame
			const int hc = OSNodeCreateValue( hp, 1, std::string( codec::AudioName( s.pAudio->Codec() ) ) + " analysis (from " + ToString( s.nCodecFrom ) + "): " + s.pAudio->SummaryLine() );
			codec::CCodecOutput out;
			s.pAudio->Summary( out );
			EmitCodecOutput( hc, out );
		}
		TimelinePrint( hp, s.tl );
		if ( !s.tl.bHave )
			continue;
		const bool bVideo = (nKey >= 0xE0 && nKey <= 0xEF);
		const bool bAudio = (nKey >= 0xC0 && nKey <= 0xDF) || (nKey >= 0xBD80 && nKey <= 0xBDCF) || nKey == 0xBDFF;
		if ( bVideo && !pVideo ) {
			pVideo = &s.tl;
			nVideo = nKey;
		}
		if ( bAudio && !pAudio ) {
			pAudio = &s.tl;
			nAudio = nKey;
		}
	}
	if ( pVideo && pAudio ) {
		const long long d = MPGPTSDelta( pAudio->nFirstRaw, pVideo->nFirstRaw );
		const std::string s = "A/V start offset (first PTS " + MPGPSStreamName( nAudio ) + " - " + MPGPSStreamName( nVideo ) + "): " + MPGFixed( (double)d / 90.0, 1 ) + " ms";
		if ( d > 90000 || d < -90000 )
			OSNodeCreateAlert( hs, CIOService::EPRIORITY::EP_WARNING, s );
		else
			OSNodeCreateValue( hs, 1, s );
	}
}


// ba, bb, c0...df, e0...ef, 
bool CMPGParser::ParseMuxFrame( int hti, DWORD& nSize )
{
	PSReset();
	const bool bOk = ParseMuxFrameTrace( hti, nSize );
	if ( m_nPSQuietStart != (QWORD)-1 )
		PSQuietScan( hti, m_nPSQuietStart );
	PSSummary( hti );
	return bOk;
}

bool CMPGParser::ParseMuxFrameTrace( int hti, DWORD& nSize )
{
	int htitmp;
//	DWORD nCount = 0;
	DWORD nMaxSize = 0;
	DWORD nCount1 = 0, nCount2 = 0;
	DWORD w;
	if ( nSize > 0 )
		nMaxSize = nSize;

	nSize = 0;
 
	for ( ;; ) {
		nSize += 4;
		if ( nMaxSize > 0 && nSize >= nMaxSize )
			return true;
		BYTE* header = reinterpret_cast<BYTE*>( &w );
		if ( !Bitstream.GetBytes( header, 4 ) )
			return false;

		if ( header[0] || header[1] || (header[2] != 1) ) {
			if ( (!header[0] && !header[1] && !header[2]) || nCount2++ >= Settings.nTraceMoviEntries ) {
				// TODO ReadSeek( -3 ); geht nicht wegen Bitstream.Buffer...
				nSize += Bitstream.FindMarker( true );
				continue;
			}
			ReadDumpErrorContext( 0x100, hti );
			nSize += Bitstream.FindMarker( true );
			ReadDumpErrorContext( 0x100, hti );
			continue;
		}
		if ( nCount1++ >= Settings.nTraceMoviEntries /*&& m_nIFrameSeen > 1*/ ) {
			m_nPSQuietStart = GetReadPos() - 4;
			return true;
		}
		WORD nwPacketLen; 
		switch ( header[3] ) {
		case 0xb0: // Reserved
		case 0xb1: 
		case 0xb6: {
			WORD n = Bitstream.FindMarker( false );
			htitmp = OSNodeCreate( hti, GetReadPos() - 4, "Reserved", "0x" + ToHexString( header[3] ), n + 4 );
			if ( !ReadSeekFwdDump( n, (Settings.nVerbosity > 3 ? htitmp : 0) ) )
				return false;
			TRACE3( "%s (%s): Reserved Header %x.\n", __FUNCTION__, m_sIFilename.c_str(), header[3] );
			break; }
		case 0xb2: { // User Data
			WORD n = Bitstream.FindMarker( false );
			htitmp = OSNodeCreate( hti, GetReadPos() - 4, "User Data Start Code", "0xb2", n + 4 );
			if ( !ReadSeekFwdDump( n, (Settings.nVerbosity > 2 ? htitmp : 0) ) )
				return false;
			TRACE3( "%s (%s): User Data Header %x.\n", __FUNCTION__, m_sIFilename.c_str(), header[3] );
			break; }
		case 0xb9: // program end code
			htitmp = OSNodeCreate( hti, GetReadPos() - 4, "Program End Code", "0xb9", 4 );
			TRACE3( "%s (%s): Programm End Header %x.\n", __FUNCTION__, m_sIFilename.c_str(), header[3] );
			return true;
		case 0xba: { // pack header
			const QWORD nPackPos = GetReadPos() - 4;
			htitmp = OSNodeCreate( hti, GetReadPos() - 4, "Pack Header", "0xba", Bitstream.FindMarker( false ) + 4 );
			if ( !Bitstream.Announce( 1 * 8 ) )
				return false;
			QWORD scr;
			BYTE b = Bitstream.GetAnnouncedBits<BYTE>( 2 );
			if ( b == 0x01 ) { // MPEG-2
				if ( m_eMPEG_TYPE == CMPGParser::MPEG_TYPE::MT_UNKNOWN )
					m_eMPEG_TYPE = CMPGParser::MPEG_TYPE::MT_PS2;
				OSNodeCreateValue( htitmp, 4, "Type: " + ToString( b ) + " (MPEG-2)" );
				if ( !Bitstream.Announce( 9 * 8 ) )
					return false;
				if ( !ReadPSTimestamp( htitmp, true, scr ) )
					goto e;
				OSNodeCreateValue( htitmp, 3, "--> SCR (27Mhz): " + ToString( scr ) );
				DWORD nProgramMuxRate = Bitstream.GetAnnouncedFlippedBits<DWORD>( 22 );
				PSNoteSCR( nPackPos, scr, nProgramMuxRate );
				OSNodeCreateValue( htitmp, 3, "Program_Mux_Rate (50 Bytes/sec): " + ToString( nProgramMuxRate ) );
				if ( nProgramMuxRate == 0 )
					OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_ERROR, "Wrong Program_Mux_Rate" );
				if ( Bitstream.GetAnnouncedBits<BYTE>( 2 ) != 0x03 )
					OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_WARNING, "Wrong marker, expected 11" );
				OSNodeCreateValue( htitmp, 5, "Reserved: " + ToString( Bitstream.GetAnnouncedBits<BYTE>( 5 ) ) );
				WORD n = Bitstream.GetAnnouncedBits<BYTE>( 3 );
				OSNodeCreateValue( htitmp, 4, "pack_stuffing_length: " + ToString( n ) );
				for ( WORD i = 0; i < n; ++i ) {
					if ( Bitstream.GetAnnouncedBits<BYTE>() != 0xff )
						OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_WARNING, "Wrong marker, expected 11111111" );
				}
			} else if ( b == 0x00 ) {
				if ( m_eMPEG_TYPE == CMPGParser::MPEG_TYPE::MT_UNKNOWN )
					m_eMPEG_TYPE = CMPGParser::MPEG_TYPE::MT_PS1;
				OSNodeCreateValue( htitmp, 4, "Type: " + ToString( b ) + " (MPEG-1)" );
				if ( Bitstream.GetAnnouncedBits<BYTE>( 2 ) != 0x02 ) // MPEG-1
					OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_WARNING, "Wrong marker, expected 10" );
				if ( !Bitstream.Announce( 7 * 8 ) )
					return false;
				if ( !ReadPSTimestamp( htitmp, false, scr ) )
					goto e;
				if ( !Bitstream.GetAnnouncedBits<bool>() )
					OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_WARNING, "Wrong marker, expected 1" );
				OSNodeCreateValue( htitmp, 3, "--> SCR (90kHz): " + ToString( scr ) );
				const DWORD nMuxRate1 = Bitstream.GetAnnouncedFlippedBits<DWORD>( 22 );
				OSNodeCreateValue( htitmp, 3, "Program_Mux_Rate (50 Bytes/sec): " + ToString( nMuxRate1 ) );
				PSNoteSCR( nPackPos, scr * 300, nMuxRate1 );
				if ( !Bitstream.GetAnnouncedBits<bool>() )
					OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_WARNING, "Wrong marker, expected 1" );
			} else {
				OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Unknown Pack Header Type: " + ToString( b ) );
				TRACE3( "%s (%s): Undefined Pack Header Type %x.\n", __FUNCTION__, m_sIFilename.c_str(), b );
e:				Bitstream.FindMarker( true ); 
			}
			break; }
		case 0xbb: { // System Header
			if ( !Bitstream.GetFlippedWord( nwPacketLen ) )
				return false;
			htitmp = OSNodeCreate( hti, GetReadPos() - 6, "System Header", "0xbb", nwPacketLen + 6 );
			if ( nwPacketLen < 6 || nwPacketLen > 0xffff / 8 ) { // 6 fixed bytes, the streams (3 bytes each) can never fill the maximum
				OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_ERROR, "Invalid Header Length " + ToString( nwPacketLen ) + ", not decoded!" );
				Bitstream.SkipBytes( nwPacketLen );
				break;
			}
			if ( !Bitstream.Announce( nwPacketLen * 8u ) )
				return false;
			if ( !Bitstream.GetAnnouncedBits<bool>() )
				OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_WARNING, "Wrong marker, expected 1" );
			const DWORD nRateBound = Bitstream.GetAnnouncedFlippedBits<DWORD>( 22 );
			OSNodeCreateValue( htitmp, 3, "rate_bound: " + ToString( nRateBound ) );
			PSNoteRateBound( nRateBound );
			if ( !Bitstream.GetAnnouncedBits<bool>() )
				OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_WARNING, "Wrong marker, expected 1" );
			OSNodeCreateValue( htitmp, 3, "audio_bound: " + ToString( Bitstream.GetAnnouncedBits<BYTE>( 6 ) ) ); // UB on the number of active audio streams
			OSNodeCreateValue( htitmp, 3, "fixed_flag: " + ToString( Bitstream.GetAnnouncedBits<bool>() ) ); // fixed bitrate
			OSNodeCreateValue( htitmp, 3, "CSPS_flag: " + ToString( Bitstream.GetAnnouncedBits<bool>() ) ); // Constrained Parameters
			OSNodeCreateValue( htitmp, 4, "system_audio_lock_flag: " + ToString( Bitstream.GetAnnouncedBits<bool>() ) );
			OSNodeCreateValue( htitmp, 4, "system_video_lock_flag: " + ToString( Bitstream.GetAnnouncedBits<bool>() ) );
			if ( !Bitstream.GetAnnouncedBits<bool>() )
				OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_WARNING, "Wrong marker, expected 1" );
			OSNodeCreateValue( htitmp, 3, "video_bound: " + ToString( Bitstream.GetAnnouncedBits<BYTE>( 5 ) ) );// UB on the number of video streams 
			OSNodeCreateValue( htitmp, 4, "packet_rate_restriction_flag: " + ToString( Bitstream.GetAnnouncedBits<bool>() ) );
			if ( Bitstream.GetAnnouncedBits<BYTE>( 7 ) != 0x7f ) // Reserved
				OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_WARNING, "Wrong marker, expected 1111111" );
			int htitmp2 = OSNodeCreate( htitmp, GetReadPos() - nwPacketLen + 6, "Stream Buffers", "", nwPacketLen - 6 );
			WORD nCount;
			for ( nCount = 0; 6 + nCount * 3 < nwPacketLen; ++nCount ) { // Additional Data, geht um 1 bit nicht auf...
				bool bFlag =  Bitstream.GetAnnouncedBits<bool>();
				if ( !bFlag )
					break; // scheinbar ist das Flag gleichzeitig Teil der Stream-Id...
				BYTE bStreamId = (BYTE)(Bitstream.GetAnnouncedBits<BYTE>( 7 ) | 0x80);
				int htitmp3 = OSNodeCreate( htitmp2, GetReadPos() - nwPacketLen +  nCount * 3, "Stream #" + ToString( nCount ), "0x" + ToHexString( (WORD)bStreamId ), 3 ); // TODO???
				if ( bStreamId < 0xbc && (bStreamId != 0xb8 && bStreamId != 0xb9) )
					OSNodeCreateAlert( htitmp3, CIOService::EPRIORITY::EP_ERROR, "Wrong Stream Id!" );
				// b8 bedeutet Werte beziehen sich auf alle Audio, b9 alle Video streams
				if ( Bitstream.GetAnnouncedBits<BYTE>( 2 ) != 0x3 )
					OSNodeCreateAlert( htitmp3, CIOService::EPRIORITY::EP_WARNING, "Wrong marker, expected 11" );
				OSNodeCreateValue( htitmp3, 4, "P_STD_buffer_bound_scale: " + ToString( Bitstream.GetAnnouncedBits<bool>() ) );
				OSNodeCreateValue( htitmp3, 4, "P_STD_buffer_size_bound: " + ToString( Bitstream.GetAnnouncedFlippedBits<WORD>( 13 ) ) );
			}
//			OSNodeAppendSize( htitmp, ((nCount + 9) * 10) / 10 );
			Bitstream.Align();
			if ( nwPacketLen > 6 + nCount * 3 + 1 ) // nicht ganz korrekt, möglicherweise...
				Bitstream.SkipBytes( nwPacketLen - (6u + nCount * 3u + 1u) );
			break; }
		case 0xbc: // PES simple Program Stream Map
			SkipPacket( hti, "PES Program Stream Map", header[3] );
			TRACE3( "%s (%s): PES Simple Program Stream Map %x.\n", __FUNCTION__, m_sIFilename.c_str(), header[3] );
#if 0
class PSMapTable extends PesBase : const unsigned int(32) st_id = ST_PSMapTable 
{
    if (PES_packet_length > 1018) {
        %g{ 
        print_error(); %g}
    }

    bit(1) current_next_indicator;
    bit(2) reserved;
    unsigned int(5) program_stream_map_version;
    bit(7) reserved;
    bit(1) marker = 0b1;
    unsigned int(16) program_stream_info_length;

    unsigned int parsed;
    for (parsed=0; parsed < program_stream_info_length; ) {
        BaseProgramDescriptor program_descriptor;
        parsed += lengthof(program_descriptor);
    }
    
    unsigned int(16) elementary_stream_map_length;
    unsigned int stream_map_ct;
    for (stream_map_ct=0; stream_map_ct < elementary_stream_map_length; ) {
        BaseStreamDescriptor stream_descriptor;
        stream_map_ct += lengthof(stream_descriptor);
    }
    
    unsigned int(32) CRC_32;

    %.c{
    void print_error() { printf("Error in PSMapTable! The PES_packet_length is too high!"); } %.c}
    %.j{
    void print_error() { System.out.println("Error in PSMapTable! The PES_packet_length is too high!"); } %.j}
}

		case 0x02: { // Video Descriptor
			if ( !Bitstream.GetBytes( nbPacketLen ) ) // Byte
				return false;
			htitmp = OSNodeCreate( hti, GetReadPos()-4, "Video Descriptor", "0x02", nbPacketLen+4 );
			if ( !Bitstream.Announce( 1 * 8 ) )
				return false;
			OSNodeCreateValue( htitmp, 4, "multiple_frame_rate_flag: " + ToString( Bitstream.GetAnnouncedBits<BYTE>( 1 ) ) );
			OSNodeCreateValue( htitmp, 4, "frame_rate_code: " + ToString( Bitstream.GetAnnouncedBits<BYTE>( 4 ) ) );
			bool bMPEG1_only_flag = Bitstream.GetAnnouncedBits<BYTE>( 1 );
			OSNodeCreateValue( htitmp, 3, "MPEG1_only_flag: " + ToString( bMPEG1_only_flag ) );
			OSNodeCreateValue( htitmp, 3, "constrained_parameter_flag: " + ToString( Bitstream.GetAnnouncedBits<BYTE>( 1 ) ) );
			OSNodeCreateValue( htitmp, 3, "still_picture_flag: " + ToString( Bitstream.GetAnnouncedBits<BYTE>( 1 ) ) );
			if ( bMPEG1_only_flag ) {
				if ( !Bitstream.Announce( 2 * 8 ) )
					return false;
				OSNodeCreateValue( htitmp, 3, "profile_and_level_indication: " + ToString( Bitstream.GetAnnouncedBits<BYTE>( 8 ) ) );
				OSNodeCreateValue( htitmp, 4, "chroma_format: " + ToString( Bitstream.GetAnnouncedBits<BYTE>( 2 ) ) );
				OSNodeCreateValue( htitmp, 4, "frame_rate_extension_flag: " + ToString( Bitstream.GetAnnouncedBits<BYTE>( 1 ) ) );
				OSNodeCreateValue( htitmp, 5, "reserved: " + ToString( Bitstream.GetAnnouncedBits<BYTE>( 5 ) ) );
			}
			break; }
		case 0x03: // Audio Descriptor
			if ( !Bitstream.GetBytes( nbPacketLen ) ) // Byte
				return false;
			htitmp = OSNodeCreate( hti, GetReadPos()-4, "Audio Descriptor", "0x03", nbPacketLen+4 ); 
			if ( !Bitstream.Announce( 1 * 8 ) )
				return false;
			OSNodeCreateValue( htitmp, 4, "free_format_flag: " + ToString( Bitstream.GetAnnouncedBits<BYTE>( 1 ) ) );
			OSNodeCreateValue( htitmp, 4, "ID: " + ToString( Bitstream.GetAnnouncedBits<BYTE>( 1 ) ) );
			OSNodeCreateValue( htitmp, 4, "layer: " + ToString( Bitstream.GetAnnouncedBits<BYTE>( 2 ) ) );
			OSNodeCreateValue( htitmp, 3, "variable_rate_audio_indicator: " + ToString( Bitstream.GetAnnouncedBits<BYTE>( 1 ) ) );
			OSNodeCreateValue( htitmp, 4, "reserved: " + ToString( Bitstream.GetAnnouncedBits<BYTE>( 3 ) ) );
			if ( nbPacketLen - 1 != Bitstream.FindMarker( true ) )
				OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_WARNING, "Descriptor Length mismatch!" );
			break;
		case 0x04: { // Hierarchy Descriptor
#if 0
abstract class BaseStreamDescriptor : unsigned int(8) type = 0x00 
{
    unsigned int(8) elementary_stream_id;
    unsigned int(16) elementary_stream_info_length;

    unsigned int parsedBytes;
    for (parsedBytes=0; parsedBytes < elementary_stream_info_length; ) {
        BaseProgramDescriptor descriptor;
        parsedBytes += lengthof(descriptor);
    }
}
class MPEG2AudioStreamDescriptor
#endif
			ReadDumpErrorContext( 0x100, hti );
			htitmp = OSNodeCreate( hti, GetReadPos()-4, "MPEG2AudioStream Descriptor", "0x04", 3+4 ); // TODO
			if ( !Bitstream.Announce( 3 * 8 ) )
				return false;
			OSNodeCreateValue( htitmp, 5, "elementary_stream_id: " + ToString( Bitstream.GetAnnouncedBits<BYTE>( 8 ) ) );
			DWORD nInfoLength = Bitstream.GetAnnouncedFlippedBits<WORD>( 16 );
			OSNodeCreateValue( htitmp, 5, "elementary_stream_info_length: " + ToString( nInfoLength ) );
			while ( nInfoLength ) {
				if ( !Bitstream.Announce( 1 * 8 ) )
					return false;
				OSNodeCreateValue( htitmp, 5, "type: " + ToString( Bitstream.GetAnnouncedBits<BYTE>( 8 ) ) );
				if ( !Bitstream.GetBytes( nbPacketLen ) ) // Byte
					return false;
				if ( !Bitstream.Announce( nbPacketLen * 8 ) )
					return false;
				OSNodeCreateValue( htitmp, 5, "reserved: " + ToString( Bitstream.GetAnnouncedBits<BYTE>( 4 ) ) );
				OSNodeCreateValue( htitmp, 4, "hierarchy_type: " + ToString( Bitstream.GetAnnouncedBits<BYTE>( 4 ) ) );
				OSNodeCreateValue( htitmp, 5, "reserved: " + ToString( Bitstream.GetAnnouncedBits<BYTE>( 2 ) ) );
				OSNodeCreateValue( htitmp, 4, "hierarchy_layer_index: " + ToString( Bitstream.GetAnnouncedBits<BYTE>( 6 ) ) );
				OSNodeCreateValue( htitmp, 5, "reserved: " + ToString( Bitstream.GetAnnouncedBits<BYTE>( 2 ) ) );
				OSNodeCreateValue( htitmp, 4, "hierarchy_embedded_layer_index: " + ToString( Bitstream.GetAnnouncedBits<BYTE>( 6 ) ) );
				OSNodeCreateValue( htitmp, 5, "reserved: " + ToString( Bitstream.GetAnnouncedBits<BYTE>( 2 ) ) );
				OSNodeCreateValue( htitmp, 4, "hierarchy_channel: " + ToString( Bitstream.GetAnnouncedBits<BYTE>( 6 ) ) );
				nInfoLength -= 6;
			}
			break; }
		case 0x05: // Registration Descriptor 
			if ( !Bitstream.GetBytes( nbPacketLen ) ) // Byte
				return false;
			htitmp = OSNodeCreate( hti, GetReadPos()-4, "Registration Descriptor", "0x05", nbPacketLen+4 ); 
			if ( !Bitstream.Announce( nbPacketLen * 8 ) )
				return false;
			OSNodeCreateValue( htitmp, 4, "format_identifier: " + ToString( Bitstream.GetAnnouncedFlippedBits<DWORD>( 32 ) ) );
			nbPacketLen -= 4;
			while ( nbPacketLen-- ) {
				OSNodeCreateValue( htitmp, 4, "additional_identification_info: " + ToString( Bitstream.GetAnnouncedFlippedBits<BYTE>( 8 ) ) );
			}
			if ( 0 != Bitstream.FindMarker( true ) )
				OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_WARNING, "Descriptor Length mismatch!" );
			break;
		case 0x03: // Audio Descriptor
			if ( !Bitstream.GetBytes( nbPacketLen ) ) // Byte
				return false;
			htitmp = OSNodeCreate( hti, GetReadPos()-4, "Audio Descriptor", "0x03", nbPacketLen-4 ); 
			if ( !Bitstream.Announce( 1 * 8 ) )
				return false;
			OSNodeCreateValue( htitmp, 4, "free_format_flag: " + ToString( Bitstream.GetAnnouncedBits<BYTE>( 1 ) ) );
			if ( nbPacketLen != Bitstream.FindMarker( true ) )
				OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_WARNING, "Descriptor Length mismatch!" );
			break;

#endif
			Bitstream.FindMarker( true ); // Sollte eigentlich nicht nötig sein, ist es aber doch...
			break; 
		case 0xbd: // PES complex Private Stream 1, SubPicture or Non-MPEG Audio
			SkipPacket( hti, "PES Private Stream 1 (SubPicture, Non-MPEG Audio)", header[3], true );
			break;
		case 0xbe: // PES simple Padding Stream
			SkipPacket( hti, "PES Padding Stream", header[3] );
			break;
		case 0xbf: // PES simple Private Stream 2, Navigation Data
			SkipPacket( hti, "PES Private Stream 2 (Navigation)", header[3] );
			break;
		// c0-df PES Audio Stream 1, e0-ef PES Video Stream 1, f0-ff PES data streams
		case 0xf0: // PES simple Data Stream ECM
			SkipPacket( hti, "PES DataStream ECM", header[3] );
			TRACE3( "%s (%s): PES Simple Data Stream ECM %x.\n", __FUNCTION__, m_sIFilename.c_str(), header[3] );
			break;
		case 0xf1: // PES simple Data Stream
			SkipPacket( hti, "PES DataStream EMM", header[3] );
			TRACE3( "%s (%s): PES Simple Data Stream EMM %x.\n", __FUNCTION__, m_sIFilename.c_str(), header[3] );
			break;
		case 0xf2: // PES simple Data Stream
			SkipPacket( hti, "PES DataStream DSMCC", header[3] );
			TRACE3( "%s (%s): PES Simple Data Stream DSMCC %x.\n", __FUNCTION__, m_sIFilename.c_str(), header[3] );
			break;
		case 0xf3: // PES complex Data Stream
			SkipPacket( hti, "PES DataStream ISO/IEC13522", header[3] );
			TRACE3( "%s (%s): PES Complex Data Stream ISO/IEC13522 %x.\n", __FUNCTION__, m_sIFilename.c_str(), header[3] );
			break;
		case 0xf4: // PES complex Data Stream
		case 0xf5: // PES complex Data Stream
		case 0xf6: // PES complex Data Stream
		case 0xf7: // PES complex Data Stream
		case 0xf8: // PES simple Data Stream
			SkipPacket( hti, "PES DataStream ITU-T Rec. H.222.1 type A-E", header[3] );
			TRACE3( "%s (%s): PES Complex Data Stream ITU-T Rec. H.222.1 type A-E %x.\n", __FUNCTION__, m_sIFilename.c_str(), header[3] );
			break;
		case 0xf9: // PES complex Data Stream
			SkipPacket( hti, "PES DataStream Ancillary", header[3] ); 
			TRACE3( "%s (%s): PES Complex Data Stream ISO/IEC13522 %x.\n", __FUNCTION__, m_sIFilename.c_str(), header[3] );
			break;
		case 0xfa: // PES complex Data Stream
		case 0xfb: // PES complex Data Stream
		case 0xfc: // PES complex Data Stream
		case 0xfd: // PES complex Data Stream
		case 0xfe: // PES complex Data Stream
			SkipPacket( hti, "DataStream Reserved", header[3] );
			TRACE3( "%s (%s): PES Complex Data Stream Reserved %x.\n", __FUNCTION__, m_sIFilename.c_str(), header[3] );
			break;
		case 0xff: // PES simple Data Stream
			SkipPacket( hti, "PES DataStream Program Stream Directory", header[3] );
			TRACE3( "%s (%s): PES Simple Data Stream Program Stream Directory %x.\n", __FUNCTION__, m_sIFilename.c_str(), header[3] );
#if 0
class PSDirectory extends PesBase : const unsigned int(32) st_id = ST_PSDirectory 
{
    unsigned int(15) number_of_access_units;
    bit(1) marker = 0b1;
    unsigned int(15) previous_directory_offset_1;
    bit(1) marker = 0b1;
    unsigned int(15) previous_directory_offset_2;
    bit(1) marker = 0b1;
    unsigned int(15) previous_directory_offset_3;
    bit(1) marker = 0b1;
    unsigned int(15) previous_directory_offset_4;
    bit(1) marker = 0b1;
    unsigned int(15) previous_directory_offset_5;
    bit(1) marker = 0b1;
    unsigned int(15) previous_directory_offset_6;
    bit(1) marker = 0b1;

    unsigned int i;
    for (i=0; i < number_of_access_units; ++i) {
        unsigned int(8) packet_stream_id;
        int(1) PES_header_position_offset_sign;
        unsigned int(14) PES_header_position_offset_1;
        bit(1) marker = 0b1;
        unsigned int(15) PES_header_position_offset_2;
        bit(1) marker = 0b1;
        unsigned int(15) PES_header_position_offset_3;
        bit(1) marker = 0b1;
        unsigned int(16) reference_offset;
        bit(1) marker = 0b1;
        bit(3) reserved;
        unsigned int(3) PTS_1;
        bit(1) marker = 0b1;
        unsigned int(15) PTS_2;
        bit(1) marker = 0b1;
        unsigned int(15) PTS_3;
        bit(1) marker = 0b1; 
        unsigned int(15) bytes_to_read;
        bit(1) marker = 0b1;
        unsigned int(8) bytes_to_read;
        bit(1) marker = 0b1;
        bit(1) intra_coded_indicator;
        bit(2) coding_parameters_indicator;
        bit(4) reserved;
    }
}
#endif
			break;
		default:
			if ( (header[3] & 0xe0) == 0xc0 ) { // c0-df PES complex Audio Stream
				if ( !SkipPacket( hti, "PES Audio Stream " + ToString( header[3] & 0x1f ), header[3], true ) )
					return false;
			} else if ( (header[3] & 0xf0) == 0xe0 ) { // e0-ef PES complex Video Stream
				if ( !SkipPacket( hti, "PES Video Stream " + ToString( header[3] & 0x1f ), header[3], true ) )
					return false;
			} else { 
				DWORD n = Bitstream.FindMarker( false );
				htitmp = OSNodeCreate( hti, GetReadPos() - 4, "Header", "0x" + ToHexString( header[3] ), n + 4 );
				OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_ERROR, "Unknown Marker in PES Packet" );
				TRACE3( "%s (%s): Undefined PES Header %x.\n", __FUNCTION__, m_sIFilename.c_str(), header[3] );
				nSize += n;
				if ( !ReadSeekFwdDump( n, (Settings.nVerbosity > 3 ? htitmp : 0) ) )  
					return false;
			} 
		}
	}
}


// d:\media\diverses\movies\extrem\Scat_piss_lez_asspeeh.mpg"
// Das Problem ist, dass auch der Header abgeschnitten werden kann, außerdem ist die Bedingung
// 			WORD n = Bitstream.FindMarker( false );
//			ASSERT( nSize + n <= nMaxSize );
// zu schwach, weil man nicht weiss, ob der Header nicht im nächsten PES weitergeht...
// andersrum gesagt, nur wenn nSize + n < nMaxSize kann man überhaupt eine Aussage treffen, sonst nicht.


bool CMPGParser::CMPGESVideoParser::Parse( int hti, BYTE /*nStreamId*/, DWORD nMaxSize, bool bChunk )
{
	int htitmp;
//	DWORD nCount = 0;
	DWORD w;
	DWORD nCount1 = 0, nCount2 = 0;

	DWORD nSize = 0;
	++nCountChunks;


	if ( nBufferSize > 0 ) {
		WORD n = Bitstream.FindMarker( false );
		if ( n >= nMaxSize ) { // Der ganze Chunk besteht aus weiteren zu buffernden Daten
			BYTE* p = new BYTE[nBufferSize + n];
			memcpy( p, pBuffer, nBufferSize );
			delete[] pBuffer;
			pBuffer = p;
			int htitmp = m_pParser->OSNodeCreate( hti, m_pParser->GetReadPos() - 4, "Buffering", "", n + 4 );  // TODO???
			if ( !m_pParser->ReadBytes( pBuffer + nBufferSize, n, htitmp ) )
				return false;
			if ( m_pParser->Settings.nVerbosity > 4 )
				m_pParser->DumpBytes( pBuffer + nBufferSize, n, htitmp );
			nBufferSize += n;
			return true;
		}
		m_pParser->OSNodeCreate( hti, m_pParser->GetReadPos(), "Buffered", "", nBufferSize );  // TODO???
		if ( !Bitstream.SetBuffer( pBuffer, nBufferSize ) )
			return false;
		nMaxSize += nBufferSize;
		nBufferSize = 0;
		pBuffer = nullptr;
	} else {
		WORD n = Bitstream.FindMarker( false );
		if ( n > 0 ) {
			int htitmp = m_pParser->OSNodeCreate( hti, m_pParser->GetReadPos(), "Skipping", "", n );  // TODO???
			if ( !m_pParser->ReadSeekFwdDump( n, (m_pParser->Settings.nVerbosity > 4 ? htitmp : 0) ) )
				return false;
			nSize += n;
		}
	}

	while ( nSize < nMaxSize ) {
		if ( nCount1++ >= m_pParser->Settings.nTraceMoviEntries && (m_nIFrameSeen == 0 || m_nIFrameSeen > 1) && !bChunk ) {
			if ( m_sGOP.length() > 0 && m_sGOP.length() < 48 )
				m_sGOP += "...";
			if ( nSize < nMaxSize ) {
				int htitmp = m_pParser->OSNodeCreate( hti, m_pParser->GetReadPos(), "Skipping", "", nMaxSize - nSize ); 
				Bitstream.ClearBuffer();
				return m_pParser->ReadSeekFwdDump( nMaxSize - nSize, (m_pParser->Settings.nVerbosity > 4 ? htitmp : 0) );
			}
			return true;
		}

		if ( nSize + 4 > nMaxSize ) {
			nBufferSize = nMaxSize - nSize;
			if ( nBufferSize > 0 ) {
				int htitmp = m_pParser->OSNodeCreate( hti, m_pParser->GetReadPos(), "Buffering", "", nBufferSize ); 
				pBuffer = new BYTE[nBufferSize];
				if ( !m_pParser->ReadBytes( pBuffer, nBufferSize, htitmp ) )
					return false;
				if ( m_pParser->Settings.nVerbosity > 4 )
					m_pParser->DumpBytes( pBuffer, nBufferSize, htitmp );
				return true;
			}
			return true;
		}

		BYTE* header = reinterpret_cast<BYTE*>( &w );
		nSize += 4;
		if ( !Bitstream.GetBytes( header, 4 ) )
			return false;
//		w = FlipBytes( &w );

		if ( header[0] || header[1] || (header[2] != 1) ) {
			if ( (!header[0] && !header[1] && !header[2]) || nCount2++ >= m_pParser->Settings.nTraceMoviEntries ) {
				// TODO m_pParser->ReadSeek( -3 ); geht nicht wegen Bitstream.Buffer...
				nSize += Bitstream.FindMarker( true );
				continue;
			}
			m_pParser->ReadDumpErrorContext( 0x100, hti );
			nSize += Bitstream.FindMarker( true );
			m_pParser->ReadDumpErrorContext( 0x100, hti );
			continue;
		}

		WORD n = Bitstream.FindMarker( false );
		if ( nSize + n >= nMaxSize ) {
			m_pParser->ReadSeek( -4 );
			nBufferSize = nMaxSize - nSize + 4;
			int htitmp = m_pParser->OSNodeCreate( hti, m_pParser->GetReadPos(), "Buffering", "", nBufferSize ); 
			pBuffer = new BYTE[nBufferSize]; 
			if ( !m_pParser->ReadBytes( pBuffer, nBufferSize, htitmp ) )
				return false;
			if ( m_pParser->Settings.nVerbosity > 4 )
				m_pParser->DumpBytes( pBuffer, nBufferSize, htitmp );
			return true;
		}

		m_pParser->OSStatsSet( m_pParser->GetReadPos() );
		switch ( header[3] ) {
		case 0x00: {
			++nCountPackets;
			WORD n = Bitstream.FindMarker( false );
			htitmp = m_pParser->OSNodeCreate( hti, m_pParser->GetReadPos() - 4, "Picture Start Code", "0x00", n + 4 );
			if ( !Bitstream.Announce( 4 * 8 ) )
				return false;
			m_pParser->OSNodeCreateValue( htitmp, 4, "Temporal Sequence Nr: " + ToString( Bitstream.GetAnnouncedBits<WORD>( 10 ) ) );
			BYTE frame_type = Bitstream.GetAnnouncedBits<BYTE>( 3 );
			std::string s;
			switch ( frame_type ) {
			case 0x01:
				s = " (I-Frame)";
				if ( m_sGOP.length() < 50 )
					m_sGOP += " I";
				++m_nIFrameSeen;
				m_pParser->OSNodeAppendImportant( hti );
				m_pParser->OSNodeAppendImportant( hti - 1 );
				break;
			case 0x02:
				s = " (P-Frame)";
				if ( m_sGOP.length() < 50 )
					m_sGOP += 'P';
				break;
			case 0x03:
				s = " (B-Frame)";
				if ( m_sGOP.length() < 50 )
					m_sGOP += 'B';
				break;
			default:
				s = " (Undefined)";
				if ( m_sGOP.length() < 50 )
					m_sGOP += '?';
				break;
			}
			m_pParser->OSNodeCreateValue( htitmp, 2, "Frame Type: " + ToString( frame_type ) + s );
			m_pParser->OSNodeCreateValue( htitmp, 4, "VBV Delay: " + ToString( Bitstream.GetAnnouncedBits<WORD>( 16 ) ) );
			if ( frame_type == 2 || frame_type == 3 ) { // TODO enum P, B
				// the fields are mpeg1 only, for mpeg2 its 0111
				if ( !Bitstream.Announce( 4 ) )
					return false;
				m_pParser->OSNodeCreateValue( htitmp, 4, "full_pel_forward_vector: " + ToString( Bitstream.GetAnnouncedBits<bool>() ) );
				m_pParser->OSNodeCreateValue( htitmp, 4, "forward_f_code: " + ToString( Bitstream.GetAnnouncedBits<BYTE>( 3 ) ) );
				if ( frame_type == 3 ) { // TODO enum B
					if ( !Bitstream.Announce( 4 ) )
						return false;
					m_pParser->OSNodeCreateValue( htitmp, 4, "full_pel_backward_vector: " + ToString( Bitstream.GetAnnouncedBits<bool>() ) );
					m_pParser->OSNodeCreateValue( htitmp, 4, "backward_f_code: " + ToString( Bitstream.GetAnnouncedBits<BYTE>( 3 ) ) );
				}
			} 
			for ( ;; ) { // Additional Data
				if ( Bitstream.IsDry() ) {
					if ( !Bitstream.Announce( 1 ) )
						return false;
				}
				bool bFlag =  Bitstream.GetAnnouncedBits<bool>();
				if ( !bFlag )
					break;
				if ( !Bitstream.Announce( 8 ) )
					return false;
				m_pParser->OSNodeCreateValue( htitmp, 4, "Additional Data: " + ToString( Bitstream.GetAnnouncedBits<BYTE>() ) );
			}
			Bitstream.Align(); // ???
			// TODO hier sind noch irgendwelche Daten drin...
			nSize += n;
			Bitstream.FindMarker( true );
			break; }
		// 0x01-0xaf Slice Start Codes
		case 0xb0: // Reserved
		case 0xb1: 
		case 0xb6: {
			WORD n = Bitstream.FindMarker( false );
			htitmp = m_pParser->OSNodeCreate( hti, m_pParser->GetReadPos() - 4, "Reserved", "0x" + ToHexString( header[3] ), n + 4 );
			if ( !m_pParser->ReadSeekFwdDump( n, (m_pParser->Settings.nVerbosity > 3 ? htitmp : 0) ) )
				return false;
			nSize += n;
			TRACE3( "%s (%s): Reserved Header %x.\n", __FUNCTION__, m_pParser->m_sIFilename.c_str(), header[3] );
			break; }
		case 0xb2: { // User Data
			WORD n = Bitstream.FindMarker( false );
			htitmp = m_pParser->OSNodeCreate( hti, m_pParser->GetReadPos() - 4, "User Data Start Code", "0xb2", n + 4 );
			if ( !m_pParser->ReadSeekFwdDump( n, (m_pParser->Settings.nVerbosity > 2 ? htitmp : 0) ) )
				return false;
			nSize += n;
			break; }
		case 0xb3: { // Sequence Header (MPEG Video)
			if (m_pParser->m_eMPEG_TYPE == CMPGParser::MPEG_TYPE::MT_UNKNOWN)
				; // TODO Kann ES? 1 oder 2 sein...
			WORD n = Bitstream.FindMarker( false );
			htitmp = m_pParser->OSNodeCreate( hti, m_pParser->GetReadPos() - 4, "Sequence Header Code", "0xb3", n + 4 ); 
			if ( !Bitstream.Announce( 8 * 8 ) )
				return false;
			m_pParser->OSNodeCreateValue( htitmp, 2, "Horizontal Size: " + ToString( Bitstream.GetAnnouncedBits<WORD>( 12 ) ) );
			m_pParser->OSNodeCreateValue( htitmp, 2, "Vertical Size: " + ToString( Bitstream.GetAnnouncedBits<WORD>( 12 ) ) );
			BYTE ar = Bitstream.GetAnnouncedBits<BYTE>( 4 );
			std::string s;
			switch ( ar ) {
			case 0:
				s = " (forbidden)";
				break;
			case 1:
				s = " (1:1)";
				break;
			case 2:
				s = " (4:3)";
				break;
			case 3:
				s = " (16:9)";
				break;
			case 4:
				s = " (2.21:1)";
				break;
			default:
				s = " (reserved)";
				break;
			}
			m_pParser->OSNodeCreateValue( htitmp, 2, "Aspect Ratio: " + ToString( ar ) + s ); 
			BYTE fr = Bitstream.GetAnnouncedBits<BYTE>( 4 );
			switch ( fr ) {
			case 0:
				s = " (forbidden)";
				break;
			case 1:
				s = " (24000/1001 (23.976 fps))";
				break;
			case 2:
				s = " (24 fps)";
				break;
			case 3:
				s = " (25 fps)";
				break;
			case 4:
				s = " (30000/1001 (29.97 fps))";
				break;
			case 5:
				s = " (30 fps)";
				break;
			case 6:
				s = " (50 fps)";
				break;
			case 7:
				s = " (60000/1001 (59.94 fps))";
				break;
			case 8:
				s = " (60 fps)";
				break;
			default:
				s = " (reserved)";
				break;
			}
			m_pParser->OSNodeCreateValue( htitmp, 2, "Frame Rate: " + ToString( fr ) + s );
			m_pParser->OSNodeCreateValue( htitmp, 3, "Bit Rate: " + ToString( Bitstream.GetAnnouncedBits<DWORD>( 18 ) ) ); // TODO
			if ( !Bitstream.GetAnnouncedBits<bool>() ) // Skip
				m_pParser->OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_WARNING, "Wrong marker, expected 1" );
			m_pParser->OSNodeCreateValue( htitmp, 3, "VBV Buffer Size: " + ToString( Bitstream.GetAnnouncedBits<WORD>( 10 ) ) ); 
			m_pParser->OSNodeCreateValue( htitmp, 3, "Constrained Parameters Flag: " + ToString( Bitstream.GetAnnouncedBits<BYTE>( 1 ) ) ); 
			bool bFlag = Bitstream.GetAnnouncedBits<bool>();
			m_pParser->OSNodeCreateValue( htitmp, 4, "load_intra_quantiser_matrix: " + ToString( bFlag ) ); 
			if ( bFlag ) {
				if ( !Bitstream.Announce( 8 * 8 * 8 ) )
					return false;
				for ( int i = 0; i < 8; ++i ) // Todo Matrix Index is zig_zag
					m_pParser->OSNodeCreateValue( htitmp, 4, "QMatrix: " + ToHexString( Bitstream.GetAnnouncedBits<QWORD>( 64 ) ) ); // keine Ahnung hier muss 64 stehen, damit nicht nur 1 Bit gelesen wird
			}
			bFlag = Bitstream.GetAnnouncedBits<bool>();
			m_pParser->OSNodeCreateValue( htitmp, 4, "load_non_intra_quantiser_matrix: " + ToString( bFlag ) ); 
			if ( bFlag ) {
				if ( !Bitstream.Announce( 8 * 8 * 8 ) )
					return false;
				for ( int i = 0; i < 8; ++i ) // Todo Matrix Index is zig_zag
					m_pParser->OSNodeCreateValue( htitmp, 4, "QMatrix: " + ToHexString( Bitstream.GetAnnouncedBits<QWORD>( 64 ) ) ); // keine Ahnung hier muss 64 stehen, damit nicht nur 1 Bit gelesen wird
			}
			nSize += n;
			Bitstream.FindMarker( true ); 
			break; }
		case 0xb4: {
			if (m_pParser->m_eMPEG_TYPE == CMPGParser::MPEG_TYPE::MT_UNKNOWN)
				m_pParser->m_eMPEG_TYPE = CMPGParser::MPEG_TYPE::MT_PS2;
			WORD n = Bitstream.FindMarker( false );
			htitmp = m_pParser->OSNodeCreate( hti, m_pParser->GetReadPos() - 4, "Sequence Error", "0xb4", n + 4 );
			TRACE3( "%s (%s): Sequence Error Header %x.\n", __FUNCTION__, m_pParser->m_sIFilename.c_str(), header[3] );
			if ( !m_pParser->ReadSeekFwdDump( n, (m_pParser->Settings.nVerbosity > 3 ? htitmp : 0) ) ) // Sollte eigentlich nicht nötig sein, ist es aber doch...
				return false;
			nSize += n;
			break; }
		case 0xb5: { // http://dvd.sourceforge.net/dvdinfo/mpeghdrs.html

			// TODO siehe MPEG-2 Video is138182.pdf, Seite 40ff
			// Dieser Header muss unmittelbar auf 0xb3 "Sequence Header" folgen und gibt es wohl nur in MPEG-2

			WORD n = Bitstream.FindMarker( false );
			htitmp = m_pParser->OSNodeCreate( hti, m_pParser->GetReadPos() - 4u, "Extension Start Code", "0xb5", n + 4 );
			if ( !Bitstream.Announce( 8 ) )
				return false;
			BYTE b = Bitstream.GetAnnouncedBits<BYTE>( 4 );
			// field reader limited to the bytes of this extension
			int nLeft = n > 0 ? n * 8 - 4 : 0;
			bool bShort = false;
			auto Bits = [&]( int nBits ) {
				DWORD t = 0;
				if ( nBits > nLeft || !Bitstream.Announce( (WORD)nBits ) ) {
					bShort = true;
					nLeft = 0;
					return t;
				}
				nLeft -= nBits;
				while ( nBits-- > 0 )
					t = t << 1 | Bitstream.GetAnnouncedBits<BYTE>( 1 );
				return t;
			};
			auto Signed = [&]( int nBits ) { const DWORD t = Bits( nBits ); return (t >> (nBits - 1)) ? (int)t - (1 << nBits) : (int)t; };
			auto Field = [&]( int nLevel, const char* sName, int nBits ) {
				const DWORD t = Bits( nBits );
				if ( !bShort )
					m_pParser->OSNodeCreateValue( htitmp, nLevel, std::string( sName ) + ": " + ToString( t ) );
			};
			auto SignedField = [&]( int nLevel, const char* sName, int nBits ) {
				const int t = Signed( nBits );
				if ( !bShort )
					m_pParser->OSNodeCreateValue( htitmp, nLevel, std::string( sName ) + ": " + ToString( t ) );
			};
			auto Marker = [&]() {
				if ( Bits( 1 ) == 0 && !bShort )
					m_pParser->OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_WARNING, "Wrong marker, expected 1" );
			};
			switch ( b ) {
			case 0x01: { // Sequence_Extension
				if ( !Bitstream.Announce( 5 * 8 ) )
					return false;
				m_pParser->OSNodeCreateValue( htitmp, 2, "Extension Type: " + ToString( b ) + " (Sequence Extension)" );
				int htitmp2 = m_pParser->OSNodeCreateValue( htitmp, 2, "Profile and Level:" );
				m_pParser->OSNodeCreateValue( htitmp2, 2, "Escape Bit: " + ToString( Bitstream.GetAnnouncedBits<BYTE>( 1 ) ) );
				BYTE profile = Bitstream.GetAnnouncedBits<BYTE>( 3 );
				std::string s;
				switch ( profile ) {
				case 0x01:
					s = " (High)";
					break;
				case 0x02:
					s = " (Spatially Scalable)";
					break;
				case 0x03:
					s = " (SNR Scalable)";
					break;
				case 0x04:
					s = " (Main)";
					break;
				case 0x05:
					s = " (Simple)";
					break;
				default:
					s = " (Reserved)";
					break;
				}
				m_pParser->OSNodeCreateValue( htitmp2, 2, "Profile: " + ToString( profile ) + s );
				BYTE level = Bitstream.GetAnnouncedBits<BYTE>( 4 );
				switch ( level ) {
				case 0x04:
					s = " (High)";
					break;
				case 0x06:
					s = " (High 1440)";
					break;
				case 0x08:
					s = " (Main)";
					break;
				case 0x0a:
					s = " (Low)";
					break;
				default:
					s = " (Reserved)";
					break;
				}
				m_pParser->OSNodeCreateValue( htitmp2, 2, "Level: " + ToString( level ) + s );
				m_pParser->OSNodeCreateValue( htitmp, 4, "Progressive Sequence: " + ToString( Bitstream.GetAnnouncedBits<bool>() ) );
				m_pParser->OSNodeCreateValue( htitmp, 4, "Chroma Format: " + ToString( Bitstream.GetAnnouncedBits<BYTE>( 2 ) ) );
				m_pParser->OSNodeCreateValue( htitmp, 4, "Horizontal Size Extension: " + ToString( Bitstream.GetAnnouncedBits<BYTE>( 2 ) ) );
				m_pParser->OSNodeCreateValue( htitmp, 4, "Vertical Size Extension: " + ToString( Bitstream.GetAnnouncedBits<BYTE>( 2 ) ) );
				m_pParser->OSNodeCreateValue( htitmp, 4, "Bitrate Extension: " + ToString( Bitstream.GetAnnouncedBits<WORD>( 12 ) ) );
				if ( !Bitstream.GetAnnouncedBits<bool>() ) // Skip
					m_pParser->OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_WARNING, "Wrong marker, expected 1" );
				m_pParser->OSNodeCreateValue( htitmp, 4, "VBV Buffer Size Extension: " + ToString( Bitstream.GetAnnouncedBits<BYTE>( 8 ) ) );
				m_pParser->OSNodeCreateValue( htitmp, 4, "Low Delay: " + ToString( Bitstream.GetAnnouncedBits<bool>() ) );
				m_pParser->OSNodeCreateValue( htitmp, 4, "Frame Rate Extension n: " + ToString( Bitstream.GetAnnouncedBits<BYTE>( 2 ) ) );
				m_pParser->OSNodeCreateValue( htitmp, 4, "Frame Rate Extension d: " + ToString( Bitstream.GetAnnouncedBits<BYTE>( 2 ) ) );
				Bitstream.Align();
				break; }
			case 0x02: { // MPEG-2
				if ( !Bitstream.Announce( 5 * 8 ) )
					return false;
				m_pParser->OSNodeCreateValue( htitmp, 2, "Extension Type: " + ToString( b ) + " (Sequence Display Extension)" );
				BYTE vf = Bitstream.GetAnnouncedBits<BYTE>( 3 ) ;
				std::string s;
				switch( vf ) {
				case 0x1:
					s = " (PAL)";
					break;
				case 0x2:
					s = " (NTSC)";
					break;
				case 0x3:
					s = " (SECAM)";
					break;
				case 0x4:
					s = " (MAC)";
					break;
				case 0x5:
					s = " (Unspecified video format)";
					break;
				default:
					s = " (reserved)";
					break;
				}
				m_pParser->OSNodeCreateValue( htitmp, 2, "Video Format: " + ToString( vf ) + s );
				bool bFlag = Bitstream.GetAnnouncedBits<bool>();
				m_pParser->OSNodeCreateValue( htitmp, 3, "Color Description Flag: " + ToString( bFlag ) );
				if ( bFlag ) {
					if ( !Bitstream.Announce( 7 * 8 ) )
						return false;
					m_pParser->OSNodeCreateValue( htitmp, 4, "Color Primaries: " + ToString( Bitstream.GetAnnouncedBits<BYTE>( 8 ) ) );
					m_pParser->OSNodeCreateValue( htitmp, 4, "Transfer Characteristics: " + ToString( Bitstream.GetAnnouncedBits<BYTE>( 8 ) ) );
					m_pParser->OSNodeCreateValue( htitmp, 4, "Matrix Coefficients: " + ToString( Bitstream.GetAnnouncedBits<BYTE>( 8 ) ) );
				}
				m_pParser->OSNodeCreateValue( htitmp, 2, "Display Horizontal Size: " + ToString( Bitstream.GetAnnouncedBits<WORD>( 14 ) ) );
				if ( !Bitstream.GetAnnouncedBits<bool>() ) // Skip
					m_pParser->OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_WARNING, "Wrong marker, expected 1" );
				m_pParser->OSNodeCreateValue( htitmp, 2, "Display Vertical Size: " + ToString( Bitstream.GetAnnouncedBits<WORD>( 14 ) ) );
				Bitstream.Align();
				break; }
			case 0x03: {
				m_pParser->OSNodeCreateValue( htitmp, 2, "Extension Type: " + ToString( b ) + " (Quant Matrix Extension)" );
				for ( const char* sName : { "load_intra_quantiser_matrix", "load_non_intra_quantiser_matrix", "load_chroma_intra_quantiser_matrix", "load_chroma_non_intra_quantiser_matrix" } ) {
					const bool bLoad = Bits( 1 ) != 0;
					if ( bShort )
						break;
					m_pParser->OSNodeCreateValue( htitmp, 4, std::string( sName ) + ": " + ToString( bLoad ) );
					for ( int i = 0; bLoad && i < 8 && !bShort; ++i ) { // zigzag order like in the sequence header
						const QWORD nHigh = Bits( 32 ), nLow = Bits( 32 );
						if ( !bShort )
							m_pParser->OSNodeCreateValue( htitmp, 4, "QMatrix: " + ToHexString( nHigh << 32 | nLow ) );
					}
				}
				break; }
			case 0x04: {
				m_pParser->OSNodeCreateValue( htitmp, 2, "Extension Type: " + ToString( b ) + " (Copyright Extension)" );
				Field( 2, "copyright_flag", 1 );
				Field( 2, "copyright_identifier", 8 );
				m_pParser->OSNodeCreateValue( htitmp, 2, Bits( 1 ) ? "original_or_copy: 1 (original)" : "original_or_copy: 0 (copy)" );
				Field( 4, "reserved", 7 );
				Marker();
				QWORD nNumber = Bits( 20 );
				Marker();
				nNumber = nNumber << 22 | Bits( 22 );
				Marker();
				nNumber = nNumber << 22 | Bits( 22 );
				if ( !bShort )
					m_pParser->OSNodeCreateValue( htitmp, 2, "copyright_number: 0x" + ToHexString( nNumber ) );
				break; }
			case 0x05: {
				m_pParser->OSNodeCreateValue( htitmp, 2, "Extension Type: " + ToString( b ) + " (Sequence Scalable Extension)" );
				static constexpr const char* s_aMode[] = { "data partitioning", "spatial scalability", "SNR scalability", "temporal scalability" };
				const DWORD nMode = Bits( 2 );
				m_pParser->OSNodeCreateValue( htitmp, 3, "scalable_mode: " + ToString( nMode ) + " (" + s_aMode[nMode] + ")" );
				Field( 3, "layer_id", 4 );
				if ( nMode == 1 ) {
					Field( 3, "lower_layer_prediction_horizontal_size", 14 );
					Marker();
					Field( 3, "lower_layer_prediction_vertical_size", 14 );
					Field( 3, "horizontal_subsampling_factor_m", 5 );
					Field( 3, "horizontal_subsampling_factor_n", 5 );
					Field( 3, "vertical_subsampling_factor_m", 5 );
					Field( 3, "vertical_subsampling_factor_n", 5 );
				} else if ( nMode == 3 ) {
					const DWORD nMux = Bits( 1 );
					m_pParser->OSNodeCreateValue( htitmp, 3, "picture_mux_enable: " + ToString( nMux ) );
					if ( nMux )
						Field( 3, "mux_to_progressive_sequence", 1 );
					Field( 3, "picture_mux_order", 3 );
					Field( 3, "picture_mux_factor", 3 );
				}
				break; }
			case 0x07: {
				m_pParser->OSNodeCreateValue( htitmp, 2, "Extension Type: " + ToString( b ) + " (Picture Display Extension)" );
				for ( int i = 1; i <= 3 && nLeft >= 34; ++i ) { // 1 to 3 offsets, depending on the field structure of the picture
					const int nHorizontal = Signed( 16 );
					Marker();
					const int nVertical = Signed( 16 );
					Marker();
					m_pParser->OSNodeCreateValue( htitmp, 3, "frame_centre_offset #" + ToString( i ) + " (1/16 pixel): horizontal " + ToString( nHorizontal ) + ", vertical " + ToString( nVertical ) );
				}
				break; }
			case 0x08: { // MPEG-2
				if ( !Bitstream.Announce( 4 * 8 ) )
					return false;
				m_pParser->OSNodeCreateValue( htitmp, 2, "Extension Type: " + ToString( b ) + " (Picture Coding Extension)" );
				m_pParser->OSNodeCreateValue( htitmp, 4, "f_code[0][0] (forward horizontal): " + ToString( Bitstream.GetAnnouncedBits<BYTE>( 4 ) ) );
				m_pParser->OSNodeCreateValue( htitmp, 4, "f_code[0][1] (forward vertical): " + ToString( Bitstream.GetAnnouncedBits<BYTE>( 4 ) ) );
				m_pParser->OSNodeCreateValue( htitmp, 4, "f_code[1][0] (backward horizontal): " + ToString( Bitstream.GetAnnouncedBits<BYTE>( 4 ) ) );
				m_pParser->OSNodeCreateValue( htitmp, 4, "f_code[1][1] (backward vertical): " + ToString( Bitstream.GetAnnouncedBits<BYTE>( 4 ) ) );
				m_pParser->OSNodeCreateValue( htitmp, 4, "intra_DC_precision: " + ToString( Bitstream.GetAnnouncedBits<BYTE>( 2 ) ) );
				m_pParser->OSNodeCreateValue( htitmp, 4, "picture_structure: " + ToString( Bitstream.GetAnnouncedBits<BYTE>( 2 ) ) );
				m_pParser->OSNodeCreateValue( htitmp, 3, "Top_Field_First: " + ToString( Bitstream.GetAnnouncedBits<bool>() ) );
				m_pParser->OSNodeCreateValue( htitmp, 4, "frame_pred_frame_dct: " + ToString( Bitstream.GetAnnouncedBits<bool>() ) );
				m_pParser->OSNodeCreateValue( htitmp, 4, "concealment_motion_vectors: " + ToString( Bitstream.GetAnnouncedBits<bool>() ) );
				m_pParser->OSNodeCreateValue( htitmp, 4, "q_scale_type: " + ToString( Bitstream.GetAnnouncedBits<bool>() ) );
				m_pParser->OSNodeCreateValue( htitmp, 4, "intra_vlc_format: " + ToString( Bitstream.GetAnnouncedBits<bool>() ) );
				m_pParser->OSNodeCreateValue( htitmp, 4, "alternate_scan: " + ToString( Bitstream.GetAnnouncedBits<bool>() ) );
				m_pParser->OSNodeCreateValue( htitmp, 3, "Repeat_First_Field: " + ToString( Bitstream.GetAnnouncedBits<bool>() ) );
				m_pParser->OSNodeCreateValue( htitmp, 4, "chroma_420_type: " + ToString( Bitstream.GetAnnouncedBits<bool>() ) );
				m_pParser->OSNodeCreateValue( htitmp, 3, "progressive_frame: " + ToString( Bitstream.GetAnnouncedBits<bool>() ) );
				bool bFlag = Bitstream.GetAnnouncedBits<bool>();
				m_pParser->OSNodeCreateValue( htitmp, 4, "composite_display: " + ToString( bFlag ) );
				if ( bFlag ) {
					if ( !Bitstream.Announce( 2 * 8 ) )
						return false;
					m_pParser->OSNodeCreateValue( htitmp, 4, "v_axis: " + ToString( Bitstream.GetAnnouncedBits<bool>() ) );
					m_pParser->OSNodeCreateValue( htitmp, 4, "field_sequence: " + ToString( Bitstream.GetAnnouncedBits<BYTE>( 3 ) ) );
					m_pParser->OSNodeCreateValue( htitmp, 4, "sub_carrier: " + ToString( Bitstream.GetAnnouncedBits<bool>( 1 ) ) );
					m_pParser->OSNodeCreateValue( htitmp, 4, "burst_amplitude: " + ToString( Bitstream.GetAnnouncedBits<BYTE>( 7 ) ) );
					m_pParser->OSNodeCreateValue( htitmp, 4, "sub_carrier_phase: " + ToString( Bitstream.GetAnnouncedBits<BYTE>( 8 ) ) );
					if ( Bitstream.GetAnnouncedBits<BYTE>( 2 ) != 0 )
						m_pParser->OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_WARNING, "Wrong marker, expected 00" );
				} else {
					if ( Bitstream.GetAnnouncedBits<BYTE>( 6 ) != 0 )
						m_pParser->OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_WARNING, "Wrong marker, expected 000000" );
				}
				break; }
			case 0x09: {
				m_pParser->OSNodeCreateValue( htitmp, 2, "Extension Type: " + ToString( b ) + " (Picture Spatial Scalable Extension)" );
				Field( 3, "lower_layer_temporal_reference", 10 );
				Marker();
				SignedField( 3, "lower_layer_horizontal_offset", 15 );
				Marker();
				SignedField( 3, "lower_layer_vertical_offset", 15 );
				Field( 3, "spatial_temporal_weight_code_table_index", 2 );
				Field( 3, "lower_layer_progressive_frame", 1 );
				Field( 3, "lower_layer_deinterlaced_field_select", 1 );
				break; }
			case 0x0a: {
				m_pParser->OSNodeCreateValue( htitmp, 2, "Extension Type: " + ToString( b ) + " (Picture Temporal Scalable Extension)" );
				Field( 3, "reference_select_code", 2 );
				Field( 3, "forward_temporal_reference", 10 );
				Marker();
				Field( 3, "backward_temporal_reference", 10 );
				break; }
			default: // 0, 6, B to F reserved 
				m_pParser->OSNodeCreateValue( htitmp, 2, "Extension Type: " + ToString( b ) + " (unknown)" );
				m_pParser->OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Unexpected Extension Type: " + ToString( b ) );
				TRACE3( "%s (%s): Reserved Extension Type %x.\n", __FUNCTION__, m_pParser->m_sIFilename.c_str(), b );
				break;
			}
			if ( bShort )
				m_pParser->OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_ERROR, "Extension too short, data missing!" );
			Bitstream.Align();
			nSize += n;
			Bitstream.FindMarker( true );
			break; }
		case 0xb7: 
			htitmp = m_pParser->OSNodeCreate( hti, m_pParser->GetReadPos() - 4, "Sequence End Code", "0xb7", 4 );
			break;
		case 0xb8: {
			htitmp = m_pParser->OSNodeCreate( hti, m_pParser->GetReadPos() - 4, "GOP Start Code", "0xb8", 4 + 4 ); 
			if ( !Bitstream.Announce( 4 * 8 ) )
				return false;
			m_pParser->OSNodeCreateValue( htitmp, 3, "Drop Frame Flag: " + ToString( Bitstream.GetAnnouncedBits<BYTE>( 1 ) ) );
			std::string s = ToString( Bitstream.GetAnnouncedBits<BYTE>( 5 ) ) + ":" + ToString( Bitstream.GetAnnouncedBits<BYTE>( 6 ) ) + ":";
			if ( !Bitstream.GetAnnouncedBits<bool>() ) // skip 1 bit
				m_pParser->OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_WARNING, "Wrong marker, expected 1" );
			s += ToString( Bitstream.GetAnnouncedBits<BYTE>( 6 ) ) + ":" + ToString( Bitstream.GetAnnouncedBits<BYTE>( 6 ) );
			m_pParser->OSNodeCreateValue( htitmp, 3, "Timecode: " + s );
			m_pParser->OSNodeCreateValue( htitmp, 2, "Closed GOP Flag: " + ToString( Bitstream.GetAnnouncedBits<BYTE>( 1 ) ) );
			m_pParser->OSNodeCreateValue( htitmp, 2, "Broken GOP Flag: " + ToString( Bitstream.GetAnnouncedBits<BYTE>( 1 ) ) );
			Bitstream.Align();
			nSize += 4;
			break; }
		// Stream Ids
		case 0xb9: // program end code
			htitmp = m_pParser->OSNodeCreate( hti, m_pParser->GetReadPos() - 4, "Program End Code", "0xb9", 4 );
			TRACE3( "%s (%s): Programm End Code Header %x.\n", __FUNCTION__, m_pParser->m_sIFilename.c_str(), header[3] );
			return true;
		default:
			if ( header[3] < 0xb0 ) { // = Slice Vertical Position
				// Video Slice
				DWORD n = Bitstream.FindMarker( false );
				htitmp = m_pParser->OSNodeCreate( hti, m_pParser->GetReadPos() - 4, "Video Slice", "0x" + ToHexString( header[3] ), n + 4 );
				if ( !Bitstream.Announce( 2 * 8 ) )
					return false;
				m_pParser->OSNodeCreateValue( htitmp, 4, "Slice Vertical Position: " + ToString( header[3] ) );
				m_pParser->OSNodeCreateValue( htitmp, 4, "Priority Breakpoint: " + ToString( Bitstream.GetAnnouncedBits<BYTE>( 7 ) ) );
				m_pParser->OSNodeCreateValue( htitmp, 4, "quantiser_scale_code: " + ToString( Bitstream.GetAnnouncedBits<BYTE>( 5 ) ) );
				bool bFlag = Bitstream.GetAnnouncedBits<bool>();
				m_pParser->OSNodeCreateValue( htitmp, 4, "Intra Slice Flag: " + ToString( bFlag ) );
				if ( bFlag ) {
					if ( !Bitstream.Announce( 1 * 8 ) )
						return false;
					m_pParser->OSNodeCreateValue( htitmp, 4, "Intra Slice: " + ToString( Bitstream.GetAnnouncedBits<bool>() ) );
					m_pParser->OSNodeCreateValue( htitmp, 4, "Reserved Bits: " + ToString( Bitstream.GetAnnouncedBits<BYTE>( 7 ) ) ); // TODO 0
				}
				bFlag = Bitstream.GetAnnouncedBits<bool>();
				m_pParser->OSNodeCreateValue( htitmp, 4, "Extra Bit Slice: " + ToString( bFlag ) );
				if ( bFlag ) { // TODO size of 8 bits may be wrong???
					// ASSERT( false );
					if ( !Bitstream.Announce( 1 * 8 ) )
						return false;
					m_pParser->OSNodeCreateValue( htitmp, 4, "Extra Information Slice: " + ToString( Bitstream.GetAnnouncedBits<BYTE>( 8 ) ) ); // TODO 0
				}
				Bitstream.Align();
				// TODO Skip  Makroblocks
				nSize += n;
				Bitstream.FindMarker( true );
			} else { 
				DWORD n = Bitstream.FindMarker( false );
				htitmp = m_pParser->OSNodeCreate( hti, m_pParser->GetReadPos() - 4, "Header", "0x" + ToHexString( header[3] ), n + 4 );
				m_pParser->OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_ERROR, "Unknown Marker in ES Packet" );
				TRACE3( "%s (%s): Undefined Marker in ES Packet %x.\n", __FUNCTION__, m_pParser->m_sIFilename.c_str(), header[3] );
				nSize += n;
				if ( !m_pParser->ReadSeekFwdDump( n, (m_pParser->Settings.nVerbosity > 3 ? htitmp : 0) ) )  
					return false;
			} 
		}
	}
	return true;
}


bool CMPGParser::SkipPacket( int hti, const std::string& sTitle, BYTE bType, bool bHasExtension )
{
	WORD nPacketLen;
	if ( !Bitstream.GetFlippedWord( nPacketLen ) )
		return false;
	// with an empty Bitstream the file position is the logical position: the PES packet can be read directly
	const bool bClean = Bitstream.IsDry() && Bitstream.IsAligned() && Bitstream.IsBufferEmpty();
	const QWORD nPESStart = GetReadPos() - 6;
	const WORD nOrigLen = nPacketLen;
	int htitmp = OSNodeCreate( hti, nPESStart, sTitle, "0x" + ToHexString( bType ), nPacketLen + 6 );
	MPGPESHeader h;
	bool bHdr = false;
	if ( bClean && nOrigLen > 0 ) {
		BYTE ab[64];
		const QWORD nFileSize = GetReadFileSize();
		const DWORD n = (DWORD)std::min<QWORD>( std::min<QWORD>( 64, 6ull + nOrigLen ), nFileSize > nPESStart ? nFileSize - nPESStart : 0 );
		if ( n >= 6 && SetReadPos( nPESStart ) && ReadN( ab, n ) )
			bHdr = MPGParsePESHeader( ab, n, h );
		SetReadPos( nPESStart + 6 );
	}
	if ( bClean && nOrigLen > 0 && PSWantsPayload( bType ) ) {
		if ( bHdr && bHasExtension )
			OSNodeCreateValue( htitmp, 3, "PES header: " + std::string( h.bMPEG2 ? "MPEG-2" : "MPEG-1" ) + ", header size " + ToString( h.nHeaderSize )
				+ (h.bPTS ? ", PTS " + MPGPTSString( h.nPTS ) : "") + (h.bDTS ? ", DTS " + MPGPTSString( h.nDTS ) : "") );
		if ( bHdr && (h.bMarkerError || h.bFlagsError) )
			OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_WARNING, "PES header: wrong marker bits or PTS_DTS_flags" );
		return PSPayloadPacket( htitmp, bType, nOrigLen, nPESStart, bHdr ? &h : nullptr );
	}
	PSNotePES( bType, nPESStart, (bHdr && bHasExtension) ? &h : nullptr, (DWORD)nOrigLen + 6 );
	WORD nPESLen = 0;
	if ( bHasExtension )
		nPESLen = DumpPESExtension( htitmp );
	if ( nPacketLen > 0 )
		nPacketLen = ( nPacketLen > nPESLen ) ? (WORD)(nPacketLen - nPESLen) : (WORD)0;
	else
		nPacketLen = Bitstream.FindMarker( false );

	return ParserFactory.GetParser( bType )->Parse( htitmp, bType, (DWORD)nPacketLen, true );
}


WORD CMPGParser::DumpPESExtension( int hti )
{
	WORD nSize = Bitstream.SkipPadding();
//	ASSERT( nSize == 0 );
	if ( !Bitstream.Announce( 1 * 8 ) )
		return false;
	BYTE bType = Bitstream.GetAnnouncedBits<BYTE>( 2 );
	if ( bType == 0x02 ) { // MPEG2
		if ( m_eMPEG_TYPE == CMPGParser::MPEG_TYPE::MT_UNKNOWN )
			m_eMPEG_TYPE = CMPGParser::MPEG_TYPE::MT_PES2;
		hti = OSNodeCreateValue( hti, 2, "MPEG-2 PES Header: " + ToString( bType ) );
		nSize += 3;
		if ( !Bitstream.Announce( 2 * 8 ) )
			return false;
		OSNodeCreateValue( hti, 3, "PES Scrambling Control: " + ToString( Bitstream.GetAnnouncedBits<BYTE>( 2 ) ) );
		OSNodeCreateValue( hti, 4, "PES Priority: " + ToString( Bitstream.GetAnnouncedBits<BYTE>( 1 ) ) );
		OSNodeCreateValue( hti, 4, "Data Alignment Indicator: " + ToString( Bitstream.GetAnnouncedBits<BYTE>( 1 ) ) );
		OSNodeCreateValue( hti, 4, "copyright: " + ToString( Bitstream.GetAnnouncedBits<BYTE>( 1 ) ) );
		OSNodeCreateValue( hti, 4, "Original or Copy: " + ToString( Bitstream.GetAnnouncedBits<BYTE>( 1 ) ) );

		BYTE bPTSDTSFlags = Bitstream.GetAnnouncedBits<BYTE>( 2 );
		OSNodeCreateValue( hti, 3, "PTS DTS flags: " + ToString( bPTSDTSFlags ) );
		bool bESCRFlag = Bitstream.GetAnnouncedBits<bool>();
		OSNodeCreateValue( hti, 4, "ESCR flag: " + ToString( bESCRFlag ) );
		bool bESRateFlag = Bitstream.GetAnnouncedBits<bool>();
		OSNodeCreateValue( hti, 4, "ES rate flag: " + ToString( bESRateFlag ) );
		bool bDSMTrickModeFlag = Bitstream.GetAnnouncedBits<bool>();
		OSNodeCreateValue( hti, 4, "DSM trick mode flag: " + ToString( bDSMTrickModeFlag ) );
		bool bAdditionalCopyInfoFlag = Bitstream.GetAnnouncedBits<bool>();
		OSNodeCreateValue( hti, 4, "additional copy info flag: " + ToString( bAdditionalCopyInfoFlag ) );
		bool bPESCRCFlag = Bitstream.GetAnnouncedBits<bool>();
		OSNodeCreateValue( hti, 4, "PES CRC flag: " + ToString( bPESCRCFlag ) );
		bool bPESExtensionFlag = Bitstream.GetAnnouncedBits<bool>();
		OSNodeCreateValue( hti, 4, "PES extension flag: " + ToString( bPESExtensionFlag ) );
		WORD nPESDataLength = Bitstream.GetAnnouncedBits<BYTE>( 8 );
		OSNodeCreateValue( hti, 4, "PES header data length: " + ToString( nPESDataLength ) );
		nPESDataLength = (WORD)(nPESDataLength + nSize);
		if ( bPTSDTSFlags == 0x00 ) {
			// nothing appended
		} else if ( bPTSDTSFlags == 0x01 ) {
			OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_WARNING, "PTS_DTS_flags '01' is forbidden!" );
			ReadDumpErrorContext( 0x100, hti );
//			Bitstream.Align();
		} else if ( bPTSDTSFlags == 0x02 ) {
			nSize += 5;
			if ( !Bitstream.Announce( 5 * 8 ) )
				return false;
			if ( Bitstream.GetAnnouncedBits<BYTE>( 4 ) != 0x02 )
				OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_WARNING, "Wrong marker, expected 0010" );
			QWORD pts;
			if ( !ReadPSTimestamp( hti, false, pts ) )
				goto e;
			OSNodeCreateValue( hti, 3, "--> PTS (90kHz): " + ToString( pts ) );
		} else if ( bPTSDTSFlags == 0x03 ) {
			nSize += 10; 
			if ( !Bitstream.Announce( 10 * 8 ) )
				return false;
			if ( Bitstream.GetAnnouncedBits<BYTE>( 4 ) != 0x03 )
				OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_WARNING, "Wrong marker, expected 0011" );
			QWORD pts, dts;
			if ( !ReadPSTimestamp( hti, false, pts ) )
				goto e;
			OSNodeCreateValue( hti, 3, "--> PTS (90kHz): " + ToString( pts ) );
			if ( Bitstream.GetAnnouncedBits<BYTE>( 4 ) != 0x01 )
				OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_WARNING, "Wrong marker, expected 0001" );
			if ( !ReadPSTimestamp( hti, false, dts ) )
				goto e;
			OSNodeCreateValue( hti, 3, "--> DTS (90kHz): " + ToString( dts ) );
		}
		if ( bESCRFlag ) {
			nSize += 6; 
			if ( !Bitstream.Announce( 6 * 8 ) )
				return false;
			if ( Bitstream.GetAnnouncedBits<BYTE>( 2 ) != 0x00 )
				OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_WARNING, "Wrong marker, expected 00" );
			QWORD escr = 0; 
			if ( !ReadPSTimestamp( hti, true, escr ) )
					goto e;
			OSNodeCreateValue( hti, 3, "--> ESCR (27Mhz): " + ToString( escr ) );
		}
		if ( bESRateFlag ) {
			nSize += 3; 
			if ( !Bitstream.Announce( 3 * 8 ) )
				return false;
			if ( !Bitstream.GetAnnouncedBits<bool>() )
				OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_WARNING, "Wrong marker, expected 1" );
			OSNodeCreateValue( hti, 3, "ES Rate: " + ToString( Bitstream.GetAnnouncedFlippedBits<DWORD>( 22 ) ) );
			if ( !Bitstream.GetAnnouncedBits<bool>() )
				OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_WARNING, "Wrong marker, expected 1" );
		}
		if ( bDSMTrickModeFlag ) {
			nSize += 1; 
			if ( !Bitstream.Announce( 1 * 8 ) )
				return false;
			static constexpr const char* s_aMode[] = { "fast forward", "slow motion", "freeze frame", "fast reverse", "slow reverse", "reserved", "reserved", "reserved" };
			const BYTE nMode = Bitstream.GetAnnouncedBits<BYTE>( 3 );
			const int htitrick = OSNodeCreateValue( hti, 3, "Trick Mode: " + ToString( nMode ) + " (" + s_aMode[nMode] + ")" );
			if ( nMode == 0 || nMode == 3 ) {
				OSNodeCreateValue( htitrick, 4, "field_id: " + ToString( Bitstream.GetAnnouncedBits<BYTE>( 2 ) ) );
				OSNodeCreateValue( htitrick, 4, "intra_slice_refresh: " + ToString( Bitstream.GetAnnouncedBits<bool>() ) );
				OSNodeCreateValue( htitrick, 4, "frequency_truncation: " + ToString( Bitstream.GetAnnouncedBits<BYTE>( 2 ) ) );
			} else if ( nMode == 1 || nMode == 4 )
				OSNodeCreateValue( htitrick, 4, "rep_cntrl: " + ToString( Bitstream.GetAnnouncedBits<BYTE>( 5 ) ) );
			else if ( nMode == 2 ) {
				OSNodeCreateValue( htitrick, 4, "field_id: " + ToString( Bitstream.GetAnnouncedBits<BYTE>( 2 ) ) );
				OSNodeCreateValue( htitrick, 4, "reserved: " + ToString( Bitstream.GetAnnouncedBits<BYTE>( 3 ) ) );
			} else
				OSNodeCreateValue( htitrick, 4, "reserved: " + ToString( Bitstream.GetAnnouncedBits<BYTE>( 5 ) ) );
		}
		if ( bAdditionalCopyInfoFlag ) {
			nSize += 1; 
			if ( !Bitstream.Announce( 1 * 8 ) )
				return false;
			if ( !Bitstream.GetAnnouncedBits<bool>() )
				OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_WARNING, "Wrong marker, expected 1" );
			OSNodeCreateValue( hti, 4, "additional copy info: " + ToString( Bitstream.GetAnnouncedBits<BYTE>( 7 ) ) );
		}
		if ( bPESCRCFlag ) {
			nSize += 2; 
			if ( !Bitstream.Announce( 2 * 8 ) )
				return false;
			OSNodeCreateValue( hti, 4, "previous PES packet CRC: " + ToString( Bitstream.GetAnnouncedBits<WORD>( 16 ) ) );
		}
		if ( bPESExtensionFlag ) {
			nSize += 1; 
			if ( !Bitstream.Announce( 1 * 8 ) )
				return false;
			bool bPESPrivateDataFlag =  Bitstream.GetAnnouncedBits<bool>();
			OSNodeCreateValue( hti, 4, "PES private data flag: " + ToString( bPESPrivateDataFlag ) );
			bool bPackHeaderFieldFlag =  Bitstream.GetAnnouncedBits<bool>();
			OSNodeCreateValue( hti, 4, "pack header field flag: " + ToString( bPackHeaderFieldFlag ) );
			bool bProgramPacketSequenceCounterFlag =  Bitstream.GetAnnouncedBits<bool>();
			OSNodeCreateValue( hti, 4, "program packet sequence counter flag: " + ToString( bProgramPacketSequenceCounterFlag ) );
			bool bPStdBufferFlag =  Bitstream.GetAnnouncedBits<bool>();
			OSNodeCreateValue( hti, 4, "P-STD buffer flag: " + ToString( bPStdBufferFlag ) );
			if ( Bitstream.GetAnnouncedBits<BYTE>( 3 ) != 0x07 )
				OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_WARNING, "Wrong marker, expected 111" );
			bool bPESExtensionFlag2 =  Bitstream.GetAnnouncedBits<bool>();
			OSNodeCreateValue( hti, 4, "PES extension flag 2: " + ToString( bPESExtensionFlag2 ) );
			if ( bPESPrivateDataFlag  ) {
				nSize += 16; 
				BYTE b[16];
				if ( !Bitstream.GetBytes( b, 16 ) ) // reads directly, no Announce (would consume another 16 bytes)
					return false;
				if ( Settings.nVerbosity >= 4 )
					DumpBytes( b, 16, hti ); // TODO....
			}
			if ( bPackHeaderFieldFlag ) {
				nSize += 1; 
				if ( !Bitstream.Announce( 1 * 8 ) )
					return false;
				OSNodeCreateValue( hti, 3, "Pack Header Field: " + ToString( Bitstream.GetAnnouncedBits<BYTE>( 8 ) ) );
			}
			if ( bProgramPacketSequenceCounterFlag ) {
				nSize += 2; 
				if ( !Bitstream.Announce( 2 * 8 ) )
					return false;
				if ( !Bitstream.GetAnnouncedBits<bool>() )
					OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_WARNING, "Wrong marker, expected 1" );
				OSNodeCreateValue( hti, 4, "Packet Sequence Counter: " + ToString( Bitstream.GetAnnouncedBits<BYTE>( 7 ) ) );
				if ( !Bitstream.GetAnnouncedBits<bool>() )
					OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_WARNING, "Wrong marker, expected 1" );
				OSNodeCreateValue( hti, 2, "MPEG1_MPEG2 identifier: " + ToString( Bitstream.GetAnnouncedBits<BYTE>( 1 ) ) );
				OSNodeCreateValue( hti, 4, "original stuffing length: " + ToString( Bitstream.GetAnnouncedBits<BYTE>( 6 ) ) );
			}
			if ( bPStdBufferFlag ) {
				nSize += 2; 
				if ( !Bitstream.Announce( 2 * 8 ) )
					return false;
				if ( Bitstream.GetAnnouncedBits<BYTE>( 2 ) != 0x01 )
					OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_WARNING, "Wrong marker, expected 01" );
				OSNodeCreateValue( hti, 4, "P-STD buffer scale (0 = 128 bytes, 1 = 1024 bytes): " + ToString( Bitstream.GetAnnouncedBits<BYTE>( 1 ) ) );
				OSNodeCreateValue( hti, 4, "P-STD buffer size: " + ToString( Bitstream.GetAnnouncedFlippedBits<WORD>( 13 ) ) );
			}
			if ( bPESExtensionFlag2 ) {
				nSize += 2; 
				if ( !Bitstream.Announce( 2 * 8 ) )
					return false;
				if ( !Bitstream.GetAnnouncedBits<bool>() )
					OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_WARNING, "Wrong marker, expected 1" );
				OSNodeCreateValue( hti, 4, "PES extension field length: " + ToString( Bitstream.GetAnnouncedBits<BYTE>( 7 ) ) );
				OSNodeCreateValue( hti, 5, "Reserved: " + ToString( Bitstream.GetAnnouncedBits<BYTE>( 8 ) ) );
			}
		}
		// hier folgt optional Stuffing Bytes 0xff, das erste Byte Payload ist die sub-Streamnr
		if ( nSize < nPESDataLength ) {
			WORD n = (WORD)(nPESDataLength - nSize);
			int htitmp = OSNodeCreateValue( hti, 4, "Stuffing: " + ToString( n ) );
			BYTE* p = new BYTE[n];
			Bitstream.GetBytes( p, n );
			if ( Settings.nVerbosity >= 4 )
				DumpBytes( p, n, htitmp ); 
			delete[] p;
			nSize = nPESDataLength;
		}
	} else if ( bType == 0x00 || bType == 0x01 ) { // MPEG1
		if ( m_eMPEG_TYPE == CMPGParser::MPEG_TYPE::MT_UNKNOWN )
			m_eMPEG_TYPE = CMPGParser::MPEG_TYPE::MT_PES1;

		if ( bType == 0x01 ) { 
			hti = OSNodeCreateValue( hti, 2, "MPEG-1 PES Header Buffer: " + ToString( bType ) );
			nSize += 2;
			if ( !Bitstream.Announce( 2 * 8 ) )
				return false;
			OSNodeCreateValue( hti, 4, "std_buffer_scale (0 = 128 bytes, 1 = 1024 bytes): " + ToString( Bitstream.GetAnnouncedBits<BYTE>( 1 ) ) );
			OSNodeCreateValue( hti, 4, "std_buffer_size: " + ToString( Bitstream.GetAnnouncedFlippedBits<WORD>( 13 ) ) );
			if ( Bitstream.GetAnnouncedBits<BYTE>( 2 ) != 0x00 )
				OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_WARNING, "Wrong marker, expected 00" );
		} else
			hti = OSNodeCreateValue( hti, 2, "MPEG-1 PES Header without Buffer: " + ToString( bType ) );

		BYTE bPTSDTSFlags = Bitstream.GetAnnouncedBits<BYTE>( 2 ); 
		if ( bPTSDTSFlags == 0x00 ) {
			nSize += 1;
			if ( Bitstream.GetAnnouncedBits<BYTE>( 4 ) != 0x0f )
				OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_WARNING, "Wrong marker, expected 1111" );
			// nothing appended
		} else if ( bPTSDTSFlags == 0x01 ) {
			OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_WARNING, "PTS/DTS flags '01' are not allowed in MPEG-1 Packet Header!" );
			nSize += 5;
			if ( !Bitstream.Announce( 4 * 8 ) )
				return false;
			QWORD dts;
			if ( !ReadPSTimestamp( hti, false, dts ) )
				goto e;
			OSNodeCreateValue( hti, 3, "--> DTS (90kHz): " + ToString( dts ) );
		} else if ( bPTSDTSFlags == 0x02 ) {
			nSize += 5;
			if ( !Bitstream.Announce( 4 * 8 ) )
				return false;
			QWORD pts; 
			if ( !ReadPSTimestamp( hti, false, pts ) )
				goto e;
			OSNodeCreateValue( hti, 3, "--> PTS (90kHz): " + ToString( pts ) );
		} else if ( bPTSDTSFlags == 0x03 ) {
			nSize += 10; 
			if ( !Bitstream.Announce( 9 * 8 ) )
				return false;
			QWORD pts, dts;
			if ( !ReadPSTimestamp( hti, false, pts ) )
				goto e;
			OSNodeCreateValue( hti, 3, "--> PTS (90kHz): " + ToString( pts ) );
			if ( Bitstream.GetAnnouncedBits<BYTE>( 4 ) != 0x01 )
				OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_WARNING, "Wrong marker, expected 0001" );
			if ( !ReadPSTimestamp( hti, false, dts ) )
				goto e;
			OSNodeCreateValue( hti, 3, "--> DTS (90kHz): " + ToString( dts ) );
		}
	} else {
		OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Unknown PES Header Type: " + ToString( bType ) );
		ReadDumpErrorContext( 0x100, hti );
e:		Bitstream.Align();
	}

	return nSize;
}

//////////////////////////////////////////////////////////////////////////////
// MPEG audio frames: CRC, Layer III side info, Xing/Info tag with LAME extension, VBRI header
// Raw audio files (MPEG audio, AAC ADTS, AAC LOAS/LATM): frame trace, quiet scan of the whole file, statistics
// All functions work on bounded memory buffers, file data never triggers ASSERTs.

static const int MPG_RAW_MPA = 1;
static const int MPG_RAW_ADTS = 2;
static const int MPG_RAW_LATM = 3;
static const DWORD MPG_MPA_FREE_MAX = 8192;   // free format: largest frame size searched
static const DWORD MPG_MPA_FREE_SEARCHES = 16; // free format: frame size searches per file

static bool MPGSameMPAStream( const MPGMPAFrame& a, const MPGMPAFrame& b )
{
	return a.nVerBits == b.nVerBits && a.nLayerBits == b.nLayerBits && a.nSrIdx == b.nSrIdx && a.bFree == b.bFree;
}

static std::string MPGMPAVersionName( const MPGMPAFrame& h ) { return codec::MpaVersionName( h.nVersion ); }

static const char* MPGMPALayerName( DWORD n )
{
	return n == 1 ? "Layer I" : (n == 2 ? "Layer II" : "Layer III");
}

static const char* MPGMPAModeName( DWORD n )
{
	static constexpr const char* as[] = { "Stereo", "Joint Stereo", "Dual Channel", "Single Channel" };
	return as[n & 3];
}

// free format: bitrate derived from the frame size
static double MPGMPAFreeBitrate( const MPGMPAFrame& h )
{
	const DWORD nPad = h.bPadding ? h.nSlot : 0u;
	if ( h.nFrameSize <= nPad || h.nSamples == 0 )
		return 0;
	return (double)(h.nFrameSize - nPad) * h.nSampleRate * 8.0 / h.nSamples / 1000.0;
}

static std::string MPGSeconds( double f )
{
	if ( !(f > 0) )
		f = 0;
	if ( f > 1e12 )
		f = 1e12;
	return MPGTime90( (QWORD)(f * 1000.0 + 0.5) * 90 ) + " (" + MPGFixed( f, 3 ) + " s)";
}

static void MPGNotePos( std::vector<QWORD>& v, QWORD nPos )
{
	if ( v.size() < MPG_MAX_POSITIONS )
		v.push_back( nPos );
}


// frame CRC (header bytes 2-3 + Layer III side info / Layer I bit allocation)
// returns 0: no CRC, 1: OK, 2: mismatch, 3: not checked (Layer II needs the bit allocation tables)
static int MPGCheckMPACRC( const BYTE* f, DWORD n, const MPGMPAFrame& h, WORD& nStored, WORD& nCalc ) { return codec::CheckMpaCrc( f, n, h, nStored, nCalc ); }

struct MPGL3SideInfo { DWORD nMainDataBegin = 0, nPrivate = 0, nPart23 = 0, nReserved = 0, nBigValues = 0; QWORD anBlock[4] = {}, nMixed = 0; };

// Layer III side info (p: behind header and CRC)
static bool MPGParseL3SideInfo( const BYTE* p, DWORD n, const MPGMPAFrame& h, MPGL3SideInfo& s )
{
	if ( h.nLayer != 3 || n < h.nSideInfo )
		return false;
	MPGBitReader br( p, h.nSideInfo );
	const bool b1 = h.nVersion == 10;
	s.nMainDataBegin = br.Bits( b1 ? 9 : 8 );
	s.nPrivate = br.Bits( b1 ? (h.nChannels == 1 ? 5 : 3) : (h.nChannels == 1 ? 1 : 2) );
	if ( b1 )
		br.Skip( 4 * h.nChannels ); // scfsi
	for ( DWORD gr = 0; gr < (b1 ? 2u : 1u); ++gr ) {
		for ( DWORD ch = 0; ch < h.nChannels; ++ch ) {
			s.nPart23 += br.Bits( 12 );
			if ( br.Bits( 9 ) > 288 ) // big_values
				++s.nBigValues;
			br.Skip( b1 ? 8 + 4 : 8 + 9 ); // global_gain, scalefac_compress
			if ( br.Bit() ) { // window_switching_flag
				const DWORD nType = br.Bits( 2 );
				if ( nType == 0 )
					++s.nReserved;
				else
					++s.anBlock[nType];
				if ( br.Bit() ) // mixed_block_flag
					++s.nMixed;
				br.Skip( 2 * 5 + 3 * 3 ); // table_select, subblock_gain
			} else {
				++s.anBlock[0];
				br.Skip( 3 * 5 + 4 + 3 ); // table_select, region0_count, region1_count
			}
			br.Skip( b1 ? 3 : 2 ); // preflag (MPEG-1), scalefac_scale, count1table_select
		}
	}
	return !br.Overrun();
}

static std::string MPGBlockTypes( const QWORD an[4], QWORD nMixed )
{
	return "normal " + ToString( an[0] ) + ", start " + ToString( an[1] ) + ", short " + ToString( an[2] ) + ", stop " + ToString( an[3] ) + (nMixed ? " (mixed " + ToString( nMixed ) + ")" : std::string());
}

struct MPGMPATag {
	bool bXing = false, bInfo = false, bVBRI = false, bLAME = false, bFrames = false, bBytes = false;
	DWORD nFrames = 0, nBytes = 0, nDelay = 0, nPadding = 0, nMusicLength = 0, nVBRIFrames = 0, nVBRIBytes = 0;
	WORD nMusicCRC = 0;
};

static std::string MPGReplayGain( WORD w, DWORD nExpectedName, bool& bWrongName )
{
	static constexpr const char* asOrig[] = { "originator not set", "set by artist", "set by user", "set automatically", "RMS average" };
	const DWORD nName = (DWORD)(w >> 13), nOrig = (DWORD)((w >> 10) & 7), nVal = (DWORD)(w & 0x1FF);
	bWrongName = false;
	if ( nName == 0 )
		return w == 0 ? std::string( "not set" ) : "not set (raw " + MPGHex( w, 4 ) + ")";
	bWrongName = nName != nExpectedName;
	return (nName == 1 ? std::string( "radio" ) : (nName == 2 ? std::string( "audiophile" ) : "name code " + ToString( nName )))
		+ ", " + (nOrig < 5 ? std::string( asOrig[nOrig] ) : "originator " + ToString( nOrig ))
		+ ", " + ((w & 0x200) ? "-" : "+") + MPGFixed( nVal / 10.0, 1 ) + " dB";
}

static std::string MPGLAMEPreset( DWORD n )
{
	if ( n == 0 )
		return "none / unknown";
	if ( n >= 8 && n <= 320 )
		return "ABR " + ToString( n );
	if ( n >= 410 && n <= 500 && n % 10 == 0 )
		return "V" + ToString( (500 - n) / 10 );
	switch ( n ) {
	case 1000: return "r3mix";
	case 1001: return "standard";
	case 1002: return "extreme";
	case 1003: return "insane";
	case 1004: return "standard/fast";
	case 1005: return "extreme/fast";
	case 1006: return "medium";
	case 1007: return "medium/fast";
	default: return "unknown (" + ToString( n ) + ")";
	}
}

static std::string MPGLAMEVBRMethod( DWORD n )
{
	switch ( n ) {
	case 0: return "unknown";
	case 1: return "CBR";
	case 2: return "ABR";
	case 3: return "VBR method 1, vbr-old / rh";
	case 4: return "VBR method 2, vbr-new / mtrh";
	case 5: return "VBR method 3, mt";
	case 6: return "VBR method 4";
	case 8: return "CBR 2-pass";
	case 9: return "ABR 2-pass";
	default: return "reserved";
	}
}

// LAME/Lavc extension of the Xing/Info tag (36 bytes at frame offset k)
static void MPGDecodeLAMETag( const BYTE* f, DWORD n, DWORD k, const MPGMPAFrame& h, MPGMPATag& t, CMPGParser::LINES& v )
{
	if ( k + 9 > n )
		return;
	const BYTE* L = f + k;
	DWORD nPrint = 0;
	while ( nPrint < 9 && L[nPrint] >= 0x20 && L[nPrint] < 0x7F )
		++nPrint;
	if ( nPrint < 4 || !((L[0] >= 'A' && L[0] <= 'Z') || (L[0] >= 'a' && L[0] <= 'z')) )
		return; // no encoder string
	MPGAdd( v, 2, "Encoder: " + MPGPrintable( L, nPrint ) );
	const bool bKnown = memcmp( L, "LAME", 4 ) == 0 || memcmp( L, "Lavf", 4 ) == 0 || memcmp( L, "Lavc", 4 ) == 0 || memcmp( L, "L3.99", 5 ) == 0;
	if ( !bKnown || k + 36 > n )
		return;
	t.bLAME = true;
	const DWORD nRev = L[9] >> 4, nMethod = L[9] & 0x0Fu;
	MPGAdd( v, 3, "Info tag revision " + ToString( nRev ) + ", VBR method " + ToString( nMethod ) + " (" + MPGLAMEVBRMethod( nMethod ) + ")" );
	MPGAdd( v, 3, "Lowpass: " + (L[10] ? ToString( L[10] * 100u ) + " Hz" : std::string( "unknown" )) );
	const DWORD nPeak = MPGBE32( L + 11 );
	MPGAdd( v, 3, "Peak signal amplitude: " + (nPeak ? MPGFixed( nPeak / 8388608.0, 6 ) + " (raw " + MPGHex( nPeak, 8 ) + ", fixed point 1.0 = 2^23)" : std::string( "unknown" )) );
	bool bWrong = false;
	MPGAdd( v, 3, "Radio replay gain: " + MPGReplayGain( MPGBE16( L + 15 ), 1, bWrong ) );
	if ( bWrong )
		MPGAdd( v, 0, "Radio replay gain field with a wrong name code" );
	MPGAdd( v, 3, "Audiophile replay gain: " + MPGReplayGain( MPGBE16( L + 17 ), 2, bWrong ) );
	if ( bWrong )
		MPGAdd( v, 0, "Audiophile replay gain field with a wrong name code" );
	const BYTE nFlags = L[19];
	std::string s = "Encoding flags: " + MPGHex( (QWORD)(nFlags >> 4), 1 );
	if ( nFlags & 0x10 )
		s += " nspsytune";
	if ( nFlags & 0x20 )
		s += " nssafejoint";
	if ( nFlags & 0x40 )
		s += " nogap(next)";
	if ( nFlags & 0x80 )
		s += " nogap(previous)";
	MPGAdd( v, 3, s + ", ATH type " + ToString( nFlags & 0x0Fu ) );
	const char* pBr = (nMethod == 2 || nMethod == 9) ? "ABR bitrate" : ((nMethod == 1 || nMethod == 8) ? "CBR bitrate" : "Minimal bitrate");
	MPGAdd( v, 3, std::string( pBr ) + ": " + (L[20] == 255 ? std::string( "255 kbit/s or more" ) : (L[20] ? ToString( (int)L[20] ) + " kbit/s" : std::string( "unknown" ))) );
	t.nDelay = ((DWORD)L[21] << 4) | (DWORD)(L[22] >> 4);
	t.nPadding = ((DWORD)(L[22] & 0x0F) << 8) | (DWORD)L[23];
	MPGAdd( v, 2, "Encoder delay: " + ToString( t.nDelay ) + " samples, padding: " + ToString( t.nPadding ) + " samples" );
	static constexpr const char* asStereo[] = { "mono", "stereo", "dual", "joint", "force", "auto", "intensity", "undefined" };
	static constexpr const char* asFreq[] = { "32 kHz or lower", "44.1 kHz", "48 kHz", "higher than 48 kHz" };
	const BYTE m = L[24];
	MPGAdd( v, 3, "Misc: noise shaping " + ToString( m & 3u ) + ", stereo mode " + asStereo[(m >> 2) & 7] + ", unwise settings " + ((m & 0x20) ? "yes" : "no")
		+ ", source sample frequency " + asFreq[m >> 6] );
	const int nGain = (int)(signed char)L[25];
	MPGAdd( v, 3, "MP3 gain: " + ToString( nGain ) + " (" + MPGFixed( nGain * 1.5, 1 ) + " dB)" );
	static constexpr const char* asSurround[] = { "none", "DPL", "DPL2", "Ambisonic" };
	const DWORD nPreset = MPGBE16( L + 26 ), nSur = (nPreset >> 11) & 7;
	MPGAdd( v, 3, "Preset: " + MPGLAMEPreset( nPreset & 0x7FF ) + ", surround " + (nSur < 4 ? std::string( asSurround[nSur] ) : "reserved (" + ToString( nSur ) + ")") );
	t.nMusicLength = MPGBE32( L + 28 );
	t.nMusicCRC = MPGBE16( L + 32 );
	MPGAdd( v, 3, "Music length: " + ToString( t.nMusicLength ) + " bytes, music CRC " + MPGHex( t.nMusicCRC, 4 ) );
	const WORD nTagCRC = MPGBE16( L + 34 ), nCalc = codec::Crc16Arc( f, k + 34, 0 );
	if ( nTagCRC == nCalc )
		MPGAdd( v, 3, "Info tag CRC: " + MPGHex( nTagCRC, 4 ) + " (OK)" );
	else
		MPGAdd( v, 0, "Info tag CRC mismatch: stored " + MPGHex( nTagCRC, 4 ) + ", calculated " + MPGHex( nCalc, 4 ) );
	if ( t.bFrames ) {
		const long long nTotal = (long long)t.nFrames * h.nSamples - (long long)t.nDelay - (long long)t.nPadding;
		if ( nTotal < 0 )
			MPGAdd( v, 0, "Encoder delay + padding exceed the stream length" );
		else
			MPGAdd( v, 2, "Gapless length: " + ToString( nTotal ) + " samples (frames * " + ToString( h.nSamples ) + " - delay - padding) = " + MPGSeconds( (double)nTotal / h.nSampleRate ) );
	}
}

// Xing/Info tag (with LAME extension) and VBRI header in the first frame of a Layer III stream
static bool MPGDecodeMPATags( const BYTE* f, DWORD n, const MPGMPAFrame& h, MPGMPATag& t, CMPGParser::LINES& v )
{
	if ( h.nLayer != 3 )
		return false;
	// Xing/Info: behind the side info, LAME places it behind the CRC in protected streams
	DWORD o = 0;
	for ( DWORD k = 4u + h.nSideInfo; k <= 6u + h.nSideInfo; k += 2 ) {
		if ( k + 8 <= n && (memcmp( f + k, "Xing", 4 ) == 0 || memcmp( f + k, "Info", 4 ) == 0) ) {
			o = k;
			break;
		}
		if ( !h.bCRC )
			break;
	}
	if ( o ) {
		t.bXing = f[o] == 'X';
		t.bInfo = !t.bXing;
		const DWORD nFlags = MPGBE32( f + o + 4 );
		MPGAdd( v, 2, std::string( t.bXing ? "Xing" : "Info" ) + " tag (" + (t.bXing ? "VBR" : "CBR") + ") at frame offset " + ToString( o ) + ", flags " + MPGHex( nFlags, 8 ) );
		DWORD k = o + 8;
		const DWORD nNeed = k + ((nFlags & 1) ? 4u : 0u) + ((nFlags & 2) ? 4u : 0u) + ((nFlags & 4) ? 100u : 0u) + ((nFlags & 8) ? 4u : 0u);
		if ( nNeed > n ) {
			MPGAdd( v, 0, "Xing/Info tag exceeds the frame (" + ToString( nNeed ) + " > " + ToString( n ) + " bytes)" );
			return true;
		}
		if ( nFlags & ~0x0Fu )
			MPGAdd( v, 3, "Unknown Xing flags: " + MPGHex( nFlags & ~0x0Fu, 8 ) );
		if ( nFlags & 1 ) {
			t.bFrames = true;
			t.nFrames = MPGBE32( f + k );
			k += 4;
			MPGAdd( v, 2, "Frames: " + ToString( t.nFrames ) );
			if ( t.nFrames == 0 )
				MPGAdd( v, 0, "Xing/Info frame count is 0" );
		}
		if ( nFlags & 2 ) {
			t.bBytes = true;
			t.nBytes = MPGBE32( f + k );
			k += 4;
			MPGAdd( v, 2, "Bytes: " + ToString( t.nBytes ) );
		}
		if ( nFlags & 4 ) {
			std::string s;
			bool bMonotonic = true;
			for ( DWORD i = 0; i < 100; ++i ) {
				if ( i > 0 && f[k + i] < f[k + i - 1] )
					bMonotonic = false;
				if ( i < 10 )
					s += (i ? " " : "") + ToString( (int)f[k + i] );
			}
			MPGAdd( v, 3, "TOC (100 entries, 1/256 of the file): " + s + " ..." );
			if ( !bMonotonic )
				MPGAdd( v, 0, "Xing TOC is not monotonic" );
			k += 100;
		}
		if ( nFlags & 8 ) {
			MPGAdd( v, 3, "Quality indicator: " + ToString( MPGBE32( f + k ) ) );
			k += 4;
		}
		MPGDecodeLAMETag( f, n, k, h, t, v );
	}
	// VBRI (Fraunhofer): always 32 bytes behind the header
	if ( 36u + 26u <= n && memcmp( f + 36, "VBRI", 4 ) == 0 ) {
		const BYTE* q = f + 36;
		t.bVBRI = true;
		t.nVBRIBytes = MPGBE32( q + 10 );
		t.nVBRIFrames = MPGBE32( q + 14 );
		const DWORD nEntries = MPGBE16( q + 18 ), nScale = MPGBE16( q + 20 ), nEntrySize = MPGBE16( q + 22 ), nPerEntry = MPGBE16( q + 24 );
		MPGAdd( v, 2, "VBRI header (Fraunhofer): version " + ToString( MPGBE16( q + 4 ) ) + ", delay " + ToString( MPGBE16( q + 6 ) ) + ", quality " + ToString( MPGBE16( q + 8 ) ) );
		MPGAdd( v, 2, "Frames: " + ToString( t.nVBRIFrames ) + ", bytes: " + ToString( t.nVBRIBytes ) );
		MPGAdd( v, 3, "TOC: " + ToString( nEntries ) + " entries, scale factor " + ToString( nScale ) + ", entry size " + ToString( nEntrySize ) + ", frames per entry " + ToString( nPerEntry ) );
		if ( nEntrySize < 1 || nEntrySize > 4 )
			MPGAdd( v, 0, "VBRI TOC entry size invalid: " + ToString( nEntrySize ) );
		else if ( 36u + 26u + nEntries * nEntrySize > n )
			MPGAdd( v, 0, "VBRI TOC exceeds the frame (" + ToString( nEntries ) + " entries of " + ToString( nEntrySize ) + " bytes)" );
		else if ( nEntries > 0 ) {
			std::string s;
			for ( DWORD i = 0; i < nEntries && i < 8; ++i ) {
				DWORD e = 0;
				for ( DWORD j = 0; j < nEntrySize; ++j )
					e = (e << 8) | q[26 + i * nEntrySize + j];
				s += (i ? ", " : "") + ToString( (QWORD)e * nScale );
			}
			MPGAdd( v, 3, "TOC entries (bytes): " + s + (nEntries > 8 ? ", ..." : "") );
		}
	}
	return t.bXing || t.bInfo || t.bVBRI;
}

static void MPGDescribeMPAFrame( const MPGMPAFrame& h, CMPGParser::LINES& v )
{
	static constexpr const char* asEmphasis[] = { "none", "50/15 ms", "reserved", "CCITT J.17" };
	MPGAdd( v, 2, "Audio Version: " + std::string( h.nVersion == 10 ? "Version 1" : (h.nVersion == 20 ? "Version 2" : "Version 2.5") ) );
	MPGAdd( v, 2, "Layer Description: " + std::string( MPGMPALayerName( h.nLayer ) ) );
	if ( h.bFree )
		MPGAdd( v, 3, "Bitrate: free format" + (h.nFrameSize ? " (" + MPGFixed( MPGMPAFreeBitrate( h ), 1 ) + " kbit/s derived from the frame size)" : std::string()) );
	else
		MPGAdd( v, 3, "Bitrate: " + ToString( h.nBitrate ) );
	MPGAdd( v, 3, "Sample Rate: " + ToString( h.nSampleRate ) );
	MPGAdd( v, 4, "Padding (Bytes): " + ToString( h.bPadding ? h.nSlot : 0u ) );
	MPGAdd( v, 2, "Channel Mode: " + ToString( (int)h.nMode ) + " (" + MPGMPAModeName( h.nMode ) + ")" );
	MPGAdd( v, 3, "Emphasis: " + ToString( (int)h.nEmphasis ) + " (" + asEmphasis[h.nEmphasis & 3] + ")" );
	std::string s = "Mode Extensions: " + ToString( (int)h.nModeExt );
	if ( h.nMode == 1 && h.nLayer == 3 )
		s += std::string( " (MS " ) + ((h.nModeExt & 2) ? "on" : "off") + ", IS " + ((h.nModeExt & 1) ? "on" : "off") + ")";
	else if ( h.nMode == 1 )
		s += " (intensity stereo from subband " + ToString( (h.nModeExt + 1u) * 4u ) + ")";
	MPGAdd( v, 3, s );
	MPGAdd( v, 4, "Original: " + ToString( h.bOriginal ? 1 : 0 ) );
	MPGAdd( v, 4, "Copyright: " + ToString( h.bCopyright ? 1 : 0 ) );
	MPGAdd( v, 4, "Private Bit: " + ToString( h.bPrivate ? 1 : 0 ) );
	MPGAdd( v, 4, "Protection Bit: " + ToString( h.bCRC ? 0 : 1 ) + (h.bCRC ? " (16 Bit CRC)" : " (no CRC)") );
	MPGAdd( v, 3, "Frame Size: " + ToString( h.nFrameSize ) + " (incl. header)" );
}

// statistics of a raw audio file (MPEG audio, ADTS, LATM)
struct MPGAudioStats {
	QWORD nFrames = 0, nBytes = 0, nSamples = 0, nPadded = 0;
	double fDuration = 0, fBrMin = 0, fBrMax = 0;
	std::map<DWORD, QWORD> mBitrate; // kbit/s -> frames (MPEG audio)
	QWORD nJunk = 0, nJunkBytes = 0, nZeroBytes = 0;
	std::vector<QWORD> vJunkPos;
	QWORD nChanges = 0, nModeChanges = 0;
	std::vector<QWORD> vChangePos, vModePos;
	bool bTrunc = false, bFastStop = false, bFirst = false;
	QWORD nTruncPos = 0, nTruncHave = 0, nTruncNeed = 0;
	// MPEG audio
	QWORD nCRCOK = 0, nCRCErr = 0, nCRCUnchecked = 0;
	std::vector<QWORD> vCRCPos;
	QWORD anBlock[4] = {}, nMixed = 0, nReservedBlock = 0, nBigValues = 0, nReservoirErr = 0, nMainOverflow = 0;
	std::vector<QWORD> vReservoirPos, vOverflowPos;
	bool bFirstMDB = false;
	DWORD nFirstMDB = 0, nFreeSize = 0;
	double fFreeBitrate = 0;
	// AAC
	QWORD nRawBlocks = 0, nVBRFullness = 0;
};

static void MPGAudioCommonLines( const MPGAudioStats& s, const char* pUnit, CMPGParser::LINES& v )
{
	if ( s.nZeroBytes > 0 )
		MPGAdd( v, 2, "Zero padding before the first / behind the last frame: " + ToString( s.nZeroBytes ) + " bytes" );
	if ( s.nJunk > 0 )
		MPGAdd( v, 0, "Sync losses (data that is no valid " + std::string( pUnit ) + "): " + ToString( s.nJunk ) + ", " + ToString( s.nJunkBytes ) + " bytes skipped" + MPGPositions( s.vJunkPos, s.nJunk ) );
	if ( s.nChanges > 0 )
		MPGAdd( v, 0, "Stream parameter changes (version, layer/profile, sampling rate, channels): " + ToString( s.nChanges ) + MPGPositions( s.vChangePos, s.nChanges ) );
	if ( s.nModeChanges > 0 )
		MPGAdd( v, 2, "Channel mode changes (e.g. stereo / joint stereo): " + ToString( s.nModeChanges ) + MPGPositions( s.vModePos, s.nModeChanges ) );
	if ( s.bTrunc )
		MPGAdd( v, 0, "Last " + std::string( pUnit ) + " truncated at " + ToString( s.nTruncPos ) + ": " + ToString( s.nTruncHave ) + " of " + ToString( s.nTruncNeed ) + " bytes" );
}

// compares a byte count from a header with the scanned stream (with/without the tag frame) and the audio data size
static void MPGCompareBytes( CMPGParser::LINES& v, const std::string& sWhat, QWORD nTag, QWORD nStream, QWORD nRegion, QWORD nTolerance )
{
	const QWORD d1 = nTag > nStream ? nTag - nStream : nStream - nTag, d2 = nTag > nRegion ? nTag - nRegion : nRegion - nTag;
	const QWORD d = std::min( d1, d2 ), nTol = std::max<QWORD>( nTag / 100, nTolerance );
	if ( d > nTol )
		MPGAdd( v, 0, sWhat + " " + ToString( nTag ) + " differs from the audio data (" + ToString( nStream ) + " bytes in frames, " + ToString( nRegion ) + " bytes between the tags)" );
	else
		MPGAdd( v, 2, sWhat + " " + ToString( nTag ) + " matches the audio data" );
}

static void MPGCompareFrames( CMPGParser::LINES& v, const std::string& sWhat, QWORD nTag, QWORD nScanned )
{
	if ( nTag + 1 < nScanned || nScanned + 1 < nTag )
		MPGAdd( v, 0, sWhat + " " + ToString( nTag ) + " differs from the scanned audio frames (" + ToString( nScanned ) + ")" );
	else
		MPGAdd( v, 2, sWhat + " " + ToString( nTag ) + " matches the scanned audio frames (" + ToString( nScanned ) + ")" );
}

// nCount consecutive frames of the same stream at nPos (fewer if the audio data ends behind a complete frame,
// a truncated frame after the first one is accepted)
bool CMPGParser::RawValidAt( int nFormat, BLOCK& b, QWORD nPos, QWORD nEnd, DWORD nFree, DWORD nCount ) const
{
	MPGMPAFrame m0;
	MPGADTSFrame a0;
	const DWORD nHeader = nFormat == MPG_RAW_ADTS ? 7u : (nFormat == MPG_RAW_LATM ? 3u : 4u);
	for ( DWORD i = 0; i < nCount; ++i ) {
		if ( i > 0 && nPos == nEnd )
			return true;
		if ( nPos + nHeader > nEnd )
			return false;
		const BYTE* p = BlockGet( b, nPos, nHeader );
		if ( !p )
			return false;
		DWORD nSize = 0;
		if ( nFormat == MPG_RAW_MPA ) {
			MPGMPAFrame h;
			if ( !MPGParseMPAFrame( p, h, nFree ) || h.nFrameSize < 4u + (h.bCRC ? 2u : 0u) + h.nSideInfo || (i > 0 && !MPGSameMPAStream( h, m0 )) )
				return false;
			if ( i == 0 )
				m0 = h;
			nSize = h.nFrameSize;
		} else if ( nFormat == MPG_RAW_ADTS ) {
			MPGADTSFrame h;
			if ( !MPGParseADTSFrame( p, h ) || (i > 0 && !MPGSameADTSStream( h, a0 )) )
				return false;
			if ( i == 0 )
				a0 = h;
			nSize = h.nLength;
		} else {
			if ( p[0] != 0x56 || (p[1] & 0xE0) != 0xE0 )
				return false;
			nSize = 3u + (((DWORD)(p[1] & 0x1F) << 8) | p[2]);
		}
		nPos += nSize;
		if ( nPos > nEnd )
			return i > 0;
	}
	return true;
}

// next position >= nFrom with a frame confirmed by the following one, nEnd if there is none
QWORD CMPGParser::RawResync( int nFormat, BLOCK& b, BLOCK& b2, QWORD nFrom, QWORD nEnd, DWORD nFree )
{
	const BYTE nSync = nFormat == MPG_RAW_LATM ? 0x56 : 0xFF;
	const BYTE nMask = nFormat == MPG_RAW_ADTS ? 0xF6 : 0xE0;
	const BYTE nValue = nFormat == MPG_RAW_ADTS ? 0xF0 : 0xE0;
	for ( QWORD nBase = nFrom; nBase + 4 <= nEnd; ) {
		const DWORD n = (DWORD)std::min<QWORD>( 65536, nEnd - nBase );
		const BYTE* p = BlockGet( b, nBase, n );
		if ( !p )
			break;
		for ( DWORD i = 0; i + 4 <= n; ++i ) {
			if ( p[i] == nSync && (p[i + 1] & nMask) == nValue && RawValidAt( nFormat, b2, nBase + i, nEnd, nFree, 2 ) )
				return nBase + i;
		}
		nBase += n - 3;
	}
	return nEnd;
}

bool CMPGParser::RawProbeLATM( QWORD nPos )
{
	BLOCK b;
	b.v.resize( 32 * 1024 );
	return RawValidAt( MPG_RAW_LATM, b, nPos, GetReadFileSize(), 0, 3 );
}

// skipped data between frames: zero padding at the start or the end of the audio data, otherwise junk
void CMPGParser::RawNoteJunk( int hti, BLOCK& b, MPGAudioStats& s, QWORD nFrom, QWORD nTo, QWORD nStart, QWORD nEnd, bool bTrace ) const
{
	if ( nTo <= nFrom )
		return;
	bool bZero = (nFrom == nStart || nTo == nEnd);
	for ( QWORD n = nFrom; bZero && n < nTo; ) {
		const DWORD k = (DWORD)std::min<QWORD>( 65536, nTo - n );
		const BYTE* p = BlockGet( b, n, k );
		if ( !p ) {
			bZero = false;
			break;
		}
		for ( DWORD i = 0; i < k && bZero; ++i )
			bZero = p[i] == 0;
		n += k;
	}
	if ( bZero )
		s.nZeroBytes += nTo - nFrom;
	else {
		++s.nJunk;
		s.nJunkBytes += nTo - nFrom;
		MPGNotePos( s.vJunkPos, nFrom );
	}
	if ( bTrace ) {
		const int h = OSNodeCreate( hti, nFrom, bZero ? "Zero padding" : "Junk (no frame sync)", "", nTo - nFrom );
		if ( !bZero )
			OSNodeCreateAlert( h, CIOService::EPRIORITY::EP_WARNING, "No valid frame header, " + ToString( nTo - nFrom ) + " bytes skipped" );
		if ( Settings.nVerbosity > 4 ) {
			const DWORD k = (DWORD)std::min<QWORD>( 256, nTo - nFrom );
			const BYTE* p = BlockGet( b, nFrom, k );
			if ( p )
				DumpBytes( p, k, h );
		}
	}
}

// free format: distance to the next header with the same fixed fields, confirmed by a third frame; 0 if not found
DWORD CMPGParser::MPAFreeFormatSize( BLOCK& b, QWORD nPos, QWORD nEnd, const MPGMPAFrame& h ) const
{
	const DWORD nLen = (DWORD)std::min<QWORD>( 2 * MPG_MPA_FREE_MAX + 16, nEnd - nPos );
	const BYTE* p = BlockGet( b, nPos, nLen );
	if ( !p || nLen < 8 )
		return 0;
	const DWORD nPad = h.bPadding ? h.nSlot : 0u;
	const DWORD nMin = 4u + (h.bCRC ? 2u : 0u) + h.nSideInfo + nPad + 1u;
	for ( DWORD d = nMin; d <= MPG_MPA_FREE_MAX && d + 4 <= nLen; ++d ) {
		const BYTE* q = p + d;
		if ( q[0] != 0xFF || q[1] != p[1] || (q[2] & 0xFD) != (p[2] & 0xFD) || (q[3] & 0xCF) != (p[3] & 0xCF) )
			continue;
		const DWORD nBase = d - nPad;
		MPGMPAFrame h2;
		if ( !MPGParseMPAFrame( q, h2, nBase ) )
			continue;
		const QWORD n3 = (QWORD)d + h2.nFrameSize;
		if ( nPos + n3 == nEnd )
			return nBase;
		if ( n3 + 4 <= nLen ) {
			const BYTE* r = p + n3;
			if ( r[0] == 0xFF && r[1] == p[1] && (r[2] & 0xFD) == (p[2] & 0xFD) )
				return nBase;
		}
	}
	return 0;
}

// raw MPEG audio / AAC file: audio data from nStart up to the trailing tags (ID3v1, APE, Lyrics3)
// raw AC-3/E-AC-3, DTS, TrueHD/MLP elementary stream: first frame and the whole stream by the codec module
bool CMPGParser::SyncAudioFile( int hti, codec::EAudio e, QWORD nStart, QWORD nEnd )
{
	std::unique_ptr<codec::CAudioStream> s = codec::CreateAudioStream( e );
	if ( !s || !SetReadPos( nStart ) )
		return false;
	if ( m_eMPEG_TYPE == CMPGParser::MPEG_TYPE::MT_UNKNOWN )
		m_eMPEG_TYPE = CMPGParser::MPEG_TYPE::MT_AUDIO;
	std::vector<BYTE> v( 256 * 1024 );
	bool bFirst = true;
	for ( QWORD nPos = nStart; nPos < nEnd; ) {
		if ( Settings.nFastmodeCount > 0 && s->Frames() > Settings.nFastmodeCount )
			break;
		const DWORD n = (DWORD)std::min<QWORD>( v.size(), nEnd - nPos );
		if ( !ReadBytes( v.data(), n, hti ) )
			return false;
		if ( bFirst ) {
			codec::CCodecOutput out;
			codec::DecodeAudioFrames( e, std::span<const BYTE>( v.data(), n ), out );
			EmitCodecOutput( OSNodeCreate( hti, nPos, std::string( codec::AudioName( e ) ) + " elementary stream" ), out );
			bFirst = false;
		}
		s->Stream( std::span<const BYTE>( v.data(), n ) );
		nPos += n;
		OSStatsSet( nPos );
	}
	s->StreamEnd();
	const int hc = OSNodeCreateValue( hti, 1, std::string( codec::AudioName( e ) ) + " analysis: " + s->SummaryLine() );
	codec::CCodecOutput out;
	s->Summary( out );
	EmitCodecOutput( hc, out );
	return true;
}

bool CMPGParser::RawAudioFile( int hti, QWORD nStart )
{
	CID3Parser id3( io );
	const QWORD nFileSize = GetReadFileSize();
	const QWORD nTagStart = id3.ProbeTrailingTags( nStart, nFileSize );
	const QWORD nEnd = std::max( nStart, std::min( nTagStart, nFileSize ) );
	bool bOk = RawAudio( hti, nStart, nEnd );
	if ( nTagStart < nFileSize && !id3.ReadTrailingTags( hti ) )
		bOk = false;
	return bOk;
}

// detects MPEG audio, ADTS or LOAS/LATM (three consecutive frames) and analyses the audio data
bool CMPGParser::RawAudio( int hti, QWORD nStart, QWORD nEnd )
{
	if ( nStart >= nEnd ) {
		OSNodeCreateValue( hti, 2, "No audio data" );
		return true;
	}
	BLOCK b, b2;
	b.v.resize( 64 * 1024 );
	b2.v.resize( 32 * 1024 );
	const QWORD nScan = std::min<QWORD>( nEnd, nStart + 64 * 1024 );
	for ( QWORD nPos = nStart; nPos + 4 <= nScan; ++nPos ) {
		const BYTE* p = BlockGet( b, nPos, 4 );
		if ( !p )
			break;
		if ( nPos == nStart && memcmp( p, "fLaC", 4 ) == 0 ) {
			OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_WARNING, "FLAC stream behind the ID3v2 tag, not analysed by the MPEG parser" );
			return false;
		}
		if ( p[0] == 0xFF && (p[1] & 0xF6) == 0xF0 && RawValidAt( MPG_RAW_ADTS, b2, nPos, nEnd, 0, 3 ) )
			return ADTSFile( hti, nStart, nEnd );
		if ( p[0] == 0x56 && (p[1] & 0xE0) == 0xE0 && RawValidAt( MPG_RAW_LATM, b2, nPos, nEnd, 0, 3 ) )
			return LATMFile( hti, nStart, nEnd );
		if ( p[0] == 0xFF && (p[1] & 0xE0) == 0xE0 && RawValidAt( MPG_RAW_MPA, b2, nPos, nEnd, 0, 3 ) )
			break;
	}
	return MPAFile( hti, nStart, nEnd );
}

bool CMPGParser::MPAFile( int hti, QWORD nStart, QWORD nEnd )
{
	MPGAudioStats s;
	BLOCK b, b2;
	b.v.resize( 256 * 1024 );
	b2.v.resize( 40 * 1024 );
	const QWORD nTrace = Settings.nTraceMoviEntries;
	QWORD nPos = nStart, nFrame = 0, nReservoir = 0, nTagStart = 0, nTagEnd = 0;
	DWORD nFree = 0, nFreeSearches = 0;
	MPGMPAFrame ref, first;
	bool bRef = false, bTag = false;
	MPGMPATag tag;
	int hq = 0;
	while ( nPos < nEnd ) {
		if ( nFrame > nTrace && Settings.nFastmodeCount > 0 && nFrame > Settings.nFastmodeCount ) {
			s.bFastStop = true;
			break;
		}
		if ( (nFrame & 0x3FF) == 0 )
			OSStatsSet( nPos );
		const bool bTrace = nFrame <= nTrace;
		MPGMPAFrame h;
		bool bOk = false;
		if ( nPos + 4 <= nEnd ) {
			const BYTE* p = BlockGet( b, nPos, 4 );
			if ( !p )
				break;
			BYTE ab[4];
			memcpy( ab, p, 4 );
			bOk = MPGParseMPAFrame( ab, h, nFree );
			if ( bOk && h.bFree && (h.nFrameSize == 0 || !bRef || !MPGSameMPAStream( h, ref )) ) { // free format: frame size from the distance to the next frame
				const DWORD n = nFreeSearches < MPG_MPA_FREE_SEARCHES ? MPAFreeFormatSize( b2, nPos, nEnd, h ) : 0u;
				++nFreeSearches;
				if ( n )
					nFree = n;
				bOk = n > 0 && MPGParseMPAFrame( ab, h, n );
			}
			if ( bOk )
				bOk = h.nFrameSize >= 4u + (h.bCRC ? 2u : 0u) + h.nSideInfo;
			if ( bOk && (!bRef || !MPGSameMPAStream( h, ref )) ) { // first frame or changed parameters: confirm by the next frame
				if ( nPos + h.nFrameSize <= nEnd )
					bOk = RawValidAt( MPG_RAW_MPA, b2, nPos, nEnd, nFree, 2 );
				else
					bOk = !bRef && nPos == nStart; // a single truncated frame
			}
		}
		if ( !bOk ) {
			const QWORD nNext = RawResync( MPG_RAW_MPA, b, b2, nPos + 1, nEnd, nFree );
			RawNoteJunk( hti, b, s, nPos, nNext, nStart, nEnd, bTrace );
			nPos = nNext;
			continue;
		}
		const DWORD nSize = h.nFrameSize;
		if ( !s.bFirst ) {
			s.bFirst = true;
			first = h;
		}
		if ( nPos + nSize > nEnd ) {
			s.bTrunc = true;
			s.nTruncPos = nPos;
			s.nTruncHave = nEnd - nPos;
			s.nTruncNeed = nSize;
			if ( bTrace ) {
				const int ht = OSNodeCreate( hti, nPos, "Audio Frame #" + ToString( nFrame ) + " (truncated)", "0xfff#", nEnd - nPos );
				LINES v;
				MPGDescribeMPAFrame( h, v );
				MPGAdd( v, 0, "Frame truncated: " + ToString( nEnd - nPos ) + " of " + ToString( nSize ) + " bytes" );
				PrintLines( ht, v, 0 );
			}
			nPos = nEnd;
			break;
		}
		const BYTE* f = BlockGet( b, nPos, nSize );
		if ( !f )
			break;
		LINES vTag;
		bool bTagFrame = false;
		if ( nFrame == 0 && MPGDecodeMPATags( f, nSize, h, tag, vTag ) ) {
			bTagFrame = bTag = true;
			nTagStart = nPos;
			nTagEnd = nPos + nSize;
		}
		if ( bRef ) {
			if ( !MPGSameMPAStream( h, ref ) || h.nChannels != ref.nChannels ) {
				++s.nChanges;
				MPGNotePos( s.vChangePos, nPos );
			} else if ( h.nMode != ref.nMode ) {
				++s.nModeChanges;
				MPGNotePos( s.vModePos, nPos );
			}
		}
		WORD nStored = 0, nCalc = 0;
		const int nCRC = bTagFrame ? 0 : MPGCheckMPACRC( f, nSize, h, nStored, nCalc );
		if ( nCRC == 1 )
			++s.nCRCOK;
		else if ( nCRC == 2 ) {
			++s.nCRCErr;
			MPGNotePos( s.vCRCPos, nPos );
		} else if ( nCRC == 3 )
			++s.nCRCUnchecked;
		MPGL3SideInfo si;
		bool bSI = false, bResErr = false;
		if ( h.nLayer == 3 && !bTagFrame ) {
			const DWORD o = 4u + (h.bCRC ? 2u : 0u);
			bSI = MPGParseL3SideInfo( f + o, nSize - o, h, si );
			if ( bSI ) {
				for ( int i = 0; i < 4; ++i )
					s.anBlock[i] += si.anBlock[i];
				s.nMixed += si.nMixed;
				s.nReservedBlock += si.nReserved;
				s.nBigValues += si.nBigValues;
				if ( !s.bFirstMDB ) {
					s.bFirstMDB = true;
					s.nFirstMDB = si.nMainDataBegin;
				}
				if ( si.nMainDataBegin > nReservoir ) { // the bit reservoir would need data before the first frame
					bResErr = true;
					++s.nReservoirErr;
					MPGNotePos( s.vReservoirPos, nPos );
				}
				const DWORD nMain = nSize - o - h.nSideInfo;
				if ( (QWORD)si.nPart23 > ((QWORD)si.nMainDataBegin + nMain) * 8u ) {
					++s.nMainOverflow;
					MPGNotePos( s.vOverflowPos, nPos );
				}
				nReservoir = std::min<QWORD>( nReservoir + nMain, 4096 );
			}
		}
		if ( bTrace ) {
			const int ht = OSNodeCreate( hti, nPos, "Audio Frame #" + ToString( nFrame ), "0xfff#", nSize );
			LINES v;
			MPGDescribeMPAFrame( h, v );
			if ( nCRC == 1 )
				MPGAdd( v, 3, "CRC: " + MPGHex( nStored, 4 ) + " (OK)" );
			else if ( nCRC == 2 )
				MPGAdd( v, 0, "CRC mismatch: stored " + MPGHex( nStored, 4 ) + ", calculated " + MPGHex( nCalc, 4 ) );
			else if ( h.bCRC && nSize >= 6 )
				MPGAdd( v, 3, "CRC: " + MPGHex( MPGBE16( f + 4 ), 4 ) + (bTagFrame ? " (not checked in the tag frame)" : " (not checked for Layer II)") );
			if ( bSI )
				MPGAdd( v, 4, "Side info: main_data_begin " + ToString( si.nMainDataBegin ) + ", private bits " + ToString( si.nPrivate ) + ", part2_3_length " + ToString( si.nPart23 ) + " bits, block types "
					+ MPGBlockTypes( si.anBlock, si.nMixed ) );
			if ( bResErr )
				MPGAdd( v, 0, "main_data_begin " + ToString( si.nMainDataBegin ) + " references data before the first frame (bit reservoir, cut file?)" );
			v.insert( v.end(), vTag.begin(), vTag.end() );
			PrintLines( ht, v, 0 );
			if ( Settings.nVerbosity > 4 )
				DumpBytes( f + 4, nSize - 4, ht );
		} else if ( !hq )
			hq = OSNodeCreateValue( hti, 3, "Quiet analysis of the remaining frames from " + ToString( nPos ) );
		if ( !bTagFrame ) {
			++s.nFrames;
			s.nBytes += nSize;
			s.nSamples += h.nSamples;
			s.fDuration += (double)h.nSamples / h.nSampleRate;
			if ( h.bPadding )
				++s.nPadded;
			const DWORD nBr = h.bFree ? (DWORD)(MPGMPAFreeBitrate( h ) + 0.5) : h.nBitrate;
			++s.mBitrate[nBr];
		}
		if ( h.bFree && s.nFreeSize == 0 ) {
			s.nFreeSize = nSize - (h.bPadding ? h.nSlot : 0u);
			s.fFreeBitrate = MPGMPAFreeBitrate( h );
		}
		ref = h;
		bRef = true;
		nPos += nSize;
		++nFrame;
	}
	if ( s.bFirst && m_eMPEG_TYPE == CMPGParser::MPEG_TYPE::MT_UNKNOWN )
		m_eMPEG_TYPE = CMPGParser::MPEG_TYPE::MT_AUDIO;

	// summary
	const int hs = OSNodeCreateValue( hti, 1, "MPEG audio summary: " + (s.bFirst ? MPGMPAVersionName( first ) + " " + MPGMPALayerName( first.nLayer ) + ", " + ToString( first.nSampleRate ) + " Hz, "
		+ MPGMPAModeName( first.nMode ) : std::string( "no valid frame found" )) );
	LINES v;
	if ( s.bFastStop )
		MPGAdd( v, 1, "Fast mode: analysis stopped early, the statistics cover only a part of the file" );
	MPGAdd( v, 1, "Audio frames: " + ToString( s.nFrames ) + (bTag ? " (plus the tag frame)" : "") + ", " + ToString( s.nBytes ) + " bytes, duration " + MPGSeconds( s.fDuration ) );
	if ( !s.mBitrate.empty() && s.fDuration > 0 ) {
		const double fAvg = (double)s.nBytes * 8.0 / s.fDuration / 1000.0;
		if ( s.mBitrate.size() == 1 )
			MPGAdd( v, 1, "Bitrate: constant " + ToString( s.mBitrate.begin()->first ) + " kbit/s (CBR)" );
		else {
			MPGAdd( v, 1, "Bitrate: variable (VBR), min/avg/max " + ToString( s.mBitrate.begin()->first ) + "/" + MPGFixed( fAvg, 1 ) + "/" + ToString( s.mBitrate.rbegin()->first ) + " kbit/s" );
			std::string sH;
			for ( std::map<DWORD, QWORD>::const_iterator it = s.mBitrate.begin(); it != s.mBitrate.end(); ++it )
				sH += (sH.empty() ? "" : ", ") + ToString( it->first ) + ": " + ToString( it->second );
			MPGAdd( v, 2, "Frames per bitrate (kbit/s): " + sH );
		}
		if ( bTag && tag.bInfo && s.mBitrate.size() > 1 )
			MPGAdd( v, 2, "Note: Info tag (CBR) in a stream with variable bitrate" );
	}
	if ( s.nPadded > 0 )
		MPGAdd( v, 2, "Frames with padding: " + ToString( s.nPadded ) );
	if ( s.nFreeSize > 0 )
		MPGAdd( v, 1, "Free format: frame size " + ToString( s.nFreeSize ) + " bytes (without padding), derived bitrate " + MPGFixed( s.fFreeBitrate, 1 ) + " kbit/s" );
	if ( s.nCRCOK + s.nCRCErr + s.nCRCUnchecked > 0 ) {
		MPGAdd( v, 1, "CRC protected frames: " + ToString( s.nCRCOK + s.nCRCErr + s.nCRCUnchecked ) + ", OK: " + ToString( s.nCRCOK )
			+ (s.nCRCUnchecked ? ", not checked: " + ToString( s.nCRCUnchecked ) + " (Layer II: needs the bit allocation tables)" : std::string()) );
		if ( s.nCRCErr > 0 )
			MPGAdd( v, 0, "CRC errors: " + ToString( s.nCRCErr ) + MPGPositions( s.vCRCPos, s.nCRCErr ) );
	}
	if ( s.bFirst && first.nLayer == 3 && s.nFrames > 0 ) {
		MPGAdd( v, 2, "Layer III block types (granules x channels): " + MPGBlockTypes( s.anBlock, s.nMixed ) );
		if ( s.bFirstMDB )
			MPGAdd( v, 2, "main_data_begin of the first audio frame: " + ToString( s.nFirstMDB ) );
		if ( s.nReservoirErr > 0 )
			MPGAdd( v, 0, "Bit reservoir references data before the first frame (cut file?): " + ToString( s.nReservoirErr ) + " frames" + MPGPositions( s.vReservoirPos, s.nReservoirErr ) );
		if ( s.nMainOverflow > 0 )
			MPGAdd( v, 0, "part2_3_length exceeds the available main data: " + ToString( s.nMainOverflow ) + " frames" + MPGPositions( s.vOverflowPos, s.nMainOverflow ) );
		if ( s.nReservedBlock > 0 )
			MPGAdd( v, 0, "Reserved block_type 0 with window_switching_flag: " + ToString( s.nReservedBlock ) );
		if ( s.nBigValues > 0 )
			MPGAdd( v, 0, "big_values > 288: " + ToString( s.nBigValues ) );
	}
	MPGAudioCommonLines( s, "MPEG audio frame", v );
	if ( bTag && !s.bFastStop && s.bFirst ) { // header values vs. the scanned stream
		const QWORD nTagSize = nTagEnd - nTagStart, nStream = s.nBytes + nTagSize, nRegion = nEnd - nStart;
		if ( tag.bFrames ) {
			MPGCompareFrames( v, "Xing/Info frame count", tag.nFrames, s.nFrames );
			const double fTag = (double)tag.nFrames * first.nSamples / first.nSampleRate;
			const std::string sDur = "Duration from the Xing/Info frame count: " + MPGSeconds( fTag ) + ", scanned: " + MPGSeconds( s.fDuration );
			const double fDiff = fTag > s.fDuration ? fTag - s.fDuration : s.fDuration - fTag;
			if ( fDiff > std::max( s.fDuration / 100.0, 1.5 * first.nSamples / first.nSampleRate ) )
				MPGAdd( v, 0, sDur );
			else
				MPGAdd( v, 2, sDur );
		}
		if ( tag.bBytes )
			MPGCompareBytes( v, "Xing/Info byte count", tag.nBytes, nStream, nRegion, nTagSize );
		if ( tag.bLAME ) {
			if ( tag.nMusicLength > 0 )
				MPGCompareBytes( v, "LAME music length", tag.nMusicLength, nStream, nRegion, nTagSize );
			const long long nGapless = (long long)s.nSamples - (long long)tag.nDelay - (long long)tag.nPadding;
			if ( nGapless >= 0 )
				MPGAdd( v, 1, "Gapless duration (scanned samples - encoder delay - padding): " + MPGSeconds( (double)nGapless / first.nSampleRate ) );
			// music CRC: CRC-16/ARC of the audio data behind the tag frame; checked for a music length with and without the tag frame
			if ( tag.nMusicLength > nTagSize ) {
				const QWORD nTo1 = nTagStart + tag.nMusicLength, nTo2 = nTagEnd + tag.nMusicLength;
				WORD crc = 0, crc1 = 0;
				bool b1 = false, b2Ok = false;
				for ( QWORD n = nTagEnd; n < std::min( nTo2, nEnd ); ) {
					const QWORD nStop = n < nTo1 ? std::min( nTo1, nEnd ) : std::min( nTo2, nEnd );
					const DWORD k = (DWORD)std::min<QWORD>( 65536, nStop - n );
					const BYTE* p = BlockGet( b, n, k );
					if ( !p )
						break;
					crc = codec::Crc16Arc( p, k, crc );
					n += k;
					if ( n == nTo1 ) {
						crc1 = crc;
						b1 = true;
					}
					if ( n == nTo2 )
						b2Ok = true;
				}
				if ( b1 && crc1 == tag.nMusicCRC )
					MPGAdd( v, 2, "LAME music CRC " + MPGHex( tag.nMusicCRC, 4 ) + " (OK)" );
				else if ( b2Ok && crc == tag.nMusicCRC )
					MPGAdd( v, 2, "LAME music CRC " + MPGHex( tag.nMusicCRC, 4 ) + " (OK, music length without the tag frame)" );
				else if ( b1 || b2Ok )
					MPGAdd( v, 0, "LAME music CRC mismatch: stored " + MPGHex( tag.nMusicCRC, 4 ) + ", calculated " + MPGHex( b1 ? crc1 : crc, 4 ) );
			}
		}
		if ( tag.bVBRI ) {
			MPGCompareFrames( v, "VBRI frame count", tag.nVBRIFrames, s.nFrames );
			MPGCompareBytes( v, "VBRI byte count", tag.nVBRIBytes, nStream, nRegion, nTagSize );
		}
	}
	PrintLines( hs, v, 0 );
	CMPGESParser* pES = ParserFactory.GetParser( 0xc0 );
	++pES->nCountChunks;
	pES->nCountPackets += (DWORD)std::min<QWORD>( nFrame, 0xFFFFFFFFu );
	return s.bFirst;
}

bool CMPGParser::ADTSFile( int hti, QWORD nStart, QWORD nEnd )
{
	static constexpr const char* asProfile[] = { "Main", "LC", "SSR", "LTP" };
	static constexpr const char* asChannels[] = { "defined in the bitstream", "mono", "stereo", "3.0", "4.0", "5.0", "5.1", "7.1" };
	MPGAudioStats s;
	BLOCK b, b2;
	b.v.resize( 256 * 1024 );
	b2.v.resize( 32 * 1024 );
	const QWORD nTrace = Settings.nTraceMoviEntries;
	QWORD nPos = nStart, nFrame = 0;
	MPGADTSFrame ref, first;
	bool bRef = false;
	int hq = 0;
	if ( m_eMPEG_TYPE == CMPGParser::MPEG_TYPE::MT_UNKNOWN )
		m_eMPEG_TYPE = CMPGParser::MPEG_TYPE::MT_ADTS;
	while ( nPos < nEnd ) {
		if ( nFrame > nTrace && Settings.nFastmodeCount > 0 && nFrame > Settings.nFastmodeCount ) {
			s.bFastStop = true;
			break;
		}
		if ( (nFrame & 0x3FF) == 0 )
			OSStatsSet( nPos );
		const bool bTrace = nFrame <= nTrace;
		MPGADTSFrame h;
		bool bOk = false;
		if ( nPos + 7 <= nEnd ) {
			const BYTE* p = BlockGet( b, nPos, 7 );
			if ( !p )
				break;
			bOk = MPGParseADTSFrame( p, h );
			if ( bOk && (!bRef || !MPGSameADTSStream( h, ref )) ) {
				if ( nPos + h.nLength <= nEnd )
					bOk = RawValidAt( MPG_RAW_ADTS, b2, nPos, nEnd, 0, 2 );
				else
					bOk = !bRef && nPos == nStart;
			}
		}
		if ( !bOk ) {
			const QWORD nNext = RawResync( MPG_RAW_ADTS, b, b2, nPos + 1, nEnd, 0 );
			RawNoteJunk( hti, b, s, nPos, nNext, nStart, nEnd, bTrace );
			nPos = nNext;
			continue;
		}
		if ( !s.bFirst ) {
			s.bFirst = true;
			first = h;
		}
		if ( nPos + h.nLength > nEnd ) {
			s.bTrunc = true;
			s.nTruncPos = nPos;
			s.nTruncHave = nEnd - nPos;
			s.nTruncNeed = h.nLength;
			if ( bTrace ) {
				const int ht = OSNodeCreate( hti, nPos, "ADTS Frame #" + ToString( nFrame ) + " (truncated)", "0xfff#", nEnd - nPos );
				OSNodeCreateAlert( ht, CIOService::EPRIORITY::EP_WARNING, "Frame truncated: " + ToString( nEnd - nPos ) + " of " + ToString( h.nLength ) + " bytes" );
			}
			nPos = nEnd;
			break;
		}
		if ( bRef && !MPGSameADTSStream( h, ref ) ) {
			++s.nChanges;
			MPGNotePos( s.vChangePos, nPos );
		}
		if ( bTrace ) {
			const int ht = OSNodeCreate( hti, nPos, "ADTS Frame #" + ToString( nFrame ), "0xfff#", h.nLength );
			LINES v;
			MPGAdd( v, 2, "ID: " + ToString( (int)h.nID ) + (h.nID ? " (MPEG-2)" : " (MPEG-4)") );
			MPGAdd( v, 2, "Profile: " + ToString( (int)h.nProfile ) + " (" + asProfile[h.nProfile & 3] + ", audio object type " + ToString( h.nProfile + 1 ) + ")" );
			MPGAdd( v, 2, "Sampling frequency index: " + ToString( (int)h.nSFI ) + " (" + ToString( h.nSampleRate ) + " Hz)" );
			MPGAdd( v, 2, "Channel configuration: " + ToString( (int)h.nChannels ) + " (" + asChannels[h.nChannels & 7] + ")" );
			MPGAdd( v, 4, "Private bit: " + ToString( h.bPrivate ? 1 : 0 ) + ", original/copy: " + ToString( h.bOriginal ? 1 : 0 ) + ", home: " + ToString( h.bHome ? 1 : 0 )
				+ ", copyright id bit: " + ToString( h.bCopyrightBit ? 1 : 0 ) + ", copyright id start: " + ToString( h.bCopyrightStart ? 1 : 0 ) );
			MPGAdd( v, 3, "Frame length: " + ToString( h.nLength ) + " (incl. header)" );
			MPGAdd( v, 3, "Buffer fullness: " + MPGHex( h.nFullness, 3 ) + (h.nFullness == 0x7FF ? " (VBR)" : "") );
			MPGAdd( v, 3, "Raw data blocks: " + ToString( (int)h.nBlocks ) );
			if ( h.bCRC ) {
				const BYTE* p = BlockGet( b, nPos, h.nHeader );
				if ( p )
					MPGAdd( v, 3, "CRC: " + MPGHex( MPGBE16( p + h.nHeader - 2 ), 4 ) + " (not verified)" );
			} else
				MPGAdd( v, 4, "Protection absent: 1 (no CRC)" );
			PrintLines( ht, v, 0 );
			if ( Settings.nVerbosity > 4 ) {
				const BYTE* p = BlockGet( b, nPos, h.nLength );
				if ( p )
					DumpBytes( p + 7, h.nLength - 7, ht );
			}
		} else if ( !hq )
			hq = OSNodeCreateValue( hti, 3, "Quiet analysis of the remaining frames from " + ToString( nPos ) );
		++s.nFrames;
		s.nBytes += h.nLength;
		s.nRawBlocks += h.nBlocks;
		s.nSamples += 1024u * h.nBlocks;
		s.fDuration += 1024.0 * h.nBlocks / h.nSampleRate;
		const double fBr = h.nLength * 8.0 * h.nSampleRate / (1024.0 * h.nBlocks) / 1000.0;
		if ( s.nFrames == 1 || fBr < s.fBrMin )
			s.fBrMin = fBr;
		if ( s.nFrames == 1 || fBr > s.fBrMax )
			s.fBrMax = fBr;
		if ( h.nFullness == 0x7FF )
			++s.nVBRFullness;
		ref = h;
		bRef = true;
		nPos += h.nLength;
		++nFrame;
	}
	const int hs = OSNodeCreateValue( hti, 1, "AAC ADTS summary: " + (s.bFirst ? std::string( first.nID ? "MPEG-2" : "MPEG-4" ) + " AAC " + asProfile[first.nProfile & 3] + ", "
		+ ToString( first.nSampleRate ) + " Hz, channel configuration " + ToString( (int)first.nChannels ) + " (" + asChannels[first.nChannels & 7] + ")" : std::string( "no valid frame found" )) );
	LINES v;
	if ( s.bFastStop )
		MPGAdd( v, 1, "Fast mode: analysis stopped early, the statistics cover only a part of the file" );
	MPGAdd( v, 1, "Frames: " + ToString( s.nFrames ) + " (raw data blocks: " + ToString( s.nRawBlocks ) + "), " + ToString( s.nBytes ) + " bytes, duration " + MPGSeconds( s.fDuration ) );
	if ( s.nFrames > 0 && s.fDuration > 0 ) {
		MPGAdd( v, 1, "Bitrate min/avg/max: " + MPGFixed( s.fBrMin, 1 ) + "/" + MPGFixed( (double)s.nBytes * 8.0 / s.fDuration / 1000.0, 1 ) + "/" + MPGFixed( s.fBrMax, 1 ) + " kbit/s" );
		if ( s.nVBRFullness == s.nFrames )
			MPGAdd( v, 1, "Buffer fullness 0x7FF in all frames (VBR)" );
		else
			MPGAdd( v, 1, "Buffer fullness signalled (CBR) in " + ToString( s.nFrames - s.nVBRFullness ) + " of " + ToString( s.nFrames ) + " frames" );
	}
	MPGAudioCommonLines( s, "ADTS frame", v );
	PrintLines( hs, v, 0 );
	CMPGESParser* pES = ParserFactory.GetParser( 0xc0 );
	++pES->nCountChunks;
	pES->nCountPackets += (DWORD)std::min<QWORD>( nFrame, 0xFFFFFFFFu );
	return s.bFirst;
}

bool CMPGParser::LATMFile( int hti, QWORD nStart, QWORD nEnd )
{
	MPGAudioStats s;
	BLOCK b, b2;
	b.v.resize( 256 * 1024 );
	b2.v.resize( 32 * 1024 );
	const QWORD nTrace = Settings.nTraceMoviEntries;
	QWORD nPos = nStart, nFrame = 0, nConfigs = 0;
	DWORD nConfigTries = 0;
	MPGLATMConfig cfg;
	bool bRef = false;
	int hq = 0;
	if ( m_eMPEG_TYPE == CMPGParser::MPEG_TYPE::MT_UNKNOWN )
		m_eMPEG_TYPE = CMPGParser::MPEG_TYPE::MT_LATM;
	while ( nPos < nEnd ) {
		if ( nFrame > nTrace && Settings.nFastmodeCount > 0 && nFrame > Settings.nFastmodeCount ) {
			s.bFastStop = true;
			break;
		}
		if ( (nFrame & 0x3FF) == 0 )
			OSStatsSet( nPos );
		const bool bTrace = nFrame <= nTrace;
		DWORD nSize = 0;
		bool bOk = false;
		if ( nPos + 3 <= nEnd ) {
			const BYTE* p = BlockGet( b, nPos, 3 );
			if ( !p )
				break;
			bOk = p[0] == 0x56 && (p[1] & 0xE0) == 0xE0;
			nSize = 3u + (((DWORD)(p[1] & 0x1F) << 8) | p[2]);
			if ( bOk && !bRef ) {
				if ( nPos + nSize <= nEnd )
					bOk = RawValidAt( MPG_RAW_LATM, b2, nPos, nEnd, 0, 2 );
				else
					bOk = nPos == nStart;
			}
		}
		if ( !bOk ) {
			const QWORD nNext = RawResync( MPG_RAW_LATM, b, b2, nPos + 1, nEnd, 0 );
			RawNoteJunk( hti, b, s, nPos, nNext, nStart, nEnd, bTrace );
			nPos = nNext;
			bRef = false;
			continue;
		}
		s.bFirst = true;
		if ( nPos + nSize > nEnd ) {
			s.bTrunc = true;
			s.nTruncPos = nPos;
			s.nTruncHave = nEnd - nPos;
			s.nTruncNeed = nSize;
			if ( bTrace ) {
				const int ht = OSNodeCreate( hti, nPos, "LOAS Frame #" + ToString( nFrame ) + " (truncated)", "0x2b7", nEnd - nPos );
				OSNodeCreateAlert( ht, CIOService::EPRIORITY::EP_WARNING, "Frame truncated: " + ToString( nEnd - nPos ) + " of " + ToString( nSize ) + " bytes" );
			}
			nPos = nEnd;
			break;
		}
		const BYTE* f = BlockGet( b, nPos, nSize );
		if ( !f )
			break;
		LINES v;
		const bool bSameMux = nSize > 3 && (f[3] & 0x80) != 0;
		if ( nSize > 3 && !bSameMux ) {
			++nConfigs;
			if ( !cfg.bValid && nConfigTries++ < 16 ) {
				MPGLATMConfig c;
				if ( MPGDecodeLATMConfig( f + 3, nSize - 3, c, v ) )
					cfg = c;
			}
		}
		if ( bTrace ) {
			const int ht = OSNodeCreate( hti, nPos, "LOAS Frame #" + ToString( nFrame ), "0x2b7", nSize );
			MPGAdd( v, 3, "audioMuxLengthBytes: " + ToString( nSize - 3 ) + (nSize > 3 ? ", useSameStreamMux: " + ToString( bSameMux ? 1 : 0 ) : std::string()) );
			std::rotate( v.begin(), v.end() - 1, v.end() );
			PrintLines( ht, v, 0 );
			if ( Settings.nVerbosity > 4 )
				DumpBytes( f + 3, nSize - 3, ht );
		} else {
			if ( !hq )
				hq = OSNodeCreateValue( hti, 3, "Quiet analysis of the remaining frames from " + ToString( nPos ) );
			PrintLines( hq, v, 0 );
		}
		++s.nFrames;
		s.nBytes += nSize;
		if ( cfg.bValid ) {
			s.nSamples += (QWORD)cfg.nSubFrames * cfg.nSamples;
			s.fDuration += (double)cfg.nSubFrames * cfg.nSamples / cfg.nSampleRate;
		}
		bRef = true;
		nPos += nSize;
		++nFrame;
	}
	const int hs = OSNodeCreateValue( hti, 1, "AAC LOAS/LATM summary: " + (cfg.bValid ? MPGAACObjectTypeName( cfg.nAOT ) + ", " + ToString( cfg.nSampleRate ) + " Hz, channel configuration " + ToString( cfg.nChannels )
		: std::string( s.bFirst ? "no decodable StreamMuxConfig" : "no valid frame found" )) );
	LINES v;
	if ( s.bFastStop )
		MPGAdd( v, 1, "Fast mode: analysis stopped early, the statistics cover only a part of the file" );
	MPGAdd( v, 1, "Frames: " + ToString( s.nFrames ) + ", " + ToString( s.nBytes ) + " bytes, frames with StreamMuxConfig: " + ToString( nConfigs ) );
	if ( cfg.bValid && s.fDuration > 0 )
		MPGAdd( v, 1, "Duration (" + ToString( cfg.nSubFrames ) + " x " + ToString( cfg.nSamples ) + " samples per frame): " + MPGSeconds( s.fDuration ) + ", average bitrate " + MPGFixed( (double)s.nBytes * 8.0 / s.fDuration / 1000.0, 1 ) + " kbit/s" );
	MPGAudioCommonLines( s, "LOAS frame", v );
	PrintLines( hs, v, 0 );
	CMPGESParser* pES = ParserFactory.GetParser( 0xc0 );
	++pES->nCountChunks;
	pES->nCountPackets += (DWORD)std::min<QWORD>( nFrame, 0xFFFFFFFFu );
	return s.bFirst;
}

bool CMPGParser::CMPGESAudioParser::Parse( int hti, BYTE nStreamId, DWORD nChunkSize, bool bChunk )
{
	++nCountChunks;
	DWORD nCount = 0;
	while ( nChunkSize > 0 ) {
		++nCountPackets;
		if ( nCount > m_pParser->Settings.nTraceMoviEntries && !bChunk ) {
			int htitmp = m_pParser->OSNodeCreate( hti, m_pParser->GetReadPos(), "Skipping", "", nChunkSize - 4 ); 
			return m_pParser->ReadSeekFwdDump( nChunkSize - 4, (m_pParser->Settings.nVerbosity > 4 ? htitmp : 0) );
		}
		DWORD nSize = nChunkSize;
		int htitmp = m_pParser->OSNodeCreate( hti, m_pParser->GetReadPos(), "Audio Frame #" + ToString( nCount++ ), "0xfff#" ); 
		m_pParser->OSStatsSet( m_pParser->GetReadPos() );
		if ( !ParseAudioFrame( htitmp, nStreamId, nSize ) )
			return false;
		m_pParser->OSNodeAppendSize( hti, nSize );
		nChunkSize -= nSize;
	}
	return true;
}

bool CMPGParser::CMPGESAudioParser::ParseAudioFrame( int hti, BYTE /*nStreamId*/, DWORD& nMaxSize )
{
	DWORD nSizeCorr = nBufferSize;

	if ( pBuffer ) {
		/*int htitmp =*/ m_pParser->OSNodeCreate( hti, m_pParser->GetReadPos(), "Buffered", "", nBufferSize ); 
		if ( !Bitstream.SetBuffer( pBuffer, nBufferSize ) )
			return false;
//		nMaxSize += nBufferSize;
		nBufferSize = 0;
		pBuffer = nullptr;
	}

	BYTE fh[4] = {};

	if ( nMaxSize < sizeof( fh ) ) {
		nBufferSize = nMaxSize;
		int htitmp = m_pParser->OSNodeCreate( hti, m_pParser->GetReadPos(), "Buffering", "", nBufferSize );
		pBuffer = new BYTE[nBufferSize];
		if ( !m_pParser->ReadBytes( pBuffer, nBufferSize, htitmp ) )
			return false;
		if ( m_pParser->Settings.nVerbosity > 4 )
			m_pParser->DumpBytes( pBuffer, nBufferSize, htitmp );
		return true;
	}

	if ( !Bitstream.GetBytes( fh, sizeof( fh ) ) )
		return false;
	if ( fh[0] != 0xFF || (fh[1] & 0xE0) != 0xE0 ) {
		m_pParser->OSNodeCreate( hti, m_pParser->GetReadPos(), "Skipping", "", nMaxSize );
		m_pParser->OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_WARNING, "No Audio Frame Header found" );
		return m_pParser->ReadSeekFwdDump( nMaxSize - 4, (m_pParser->Settings.nVerbosity >= 4 ? hti : 0) );
	}

	if (m_pParser->m_eMPEG_TYPE == CMPGParser::MPEG_TYPE::MT_UNKNOWN)
		m_pParser->m_eMPEG_TYPE = CMPGParser::MPEG_TYPE::MT_AUDIO;
	const BYTE nVer = (BYTE)((fh[1] >> 3) & 3), nLay = (BYTE)((fh[1] >> 1) & 3), nBr = (BYTE)(fh[2] >> 4);
	if ( nVer == 1 ) {
		m_pParser->OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_WARNING, "Unexpected Audio Version Token!" );
		return false;
	}
	m_pParser->OSNodeCreateValue( hti, 2, "Audio Version: " + std::string( nVer == 3 ? "Version 1" : (nVer == 2 ? "Version 2" : "Version 2.5") ) );
	if ( nLay == 0 ) {
		m_pParser->OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_WARNING, "Unexpected Audio Layer Token!" );
		return false;
	}
	m_pParser->OSNodeCreateValue( hti, 2, "Layer Description: " + std::string( nLay == 1 ? "Layer III" : (nLay == 2 ? "Layer II" : "Layer I") ) );
	codec::MpaHeader h0; // frame header (CodecAudio.h)
	const bool bHeader = codec::ParseMpaHeader( fh, h0 ) && !h0.bFree;
	m_pParser->OSNodeCreateValue( hti, 3, "Bitrate: " + (nBr == 0 || nBr == 15 ? std::string( "-1" ) : ToString( h0.nBitrate )) );
	if ( nBr == 0 || nBr == 15 )
		return false;
	m_pParser->OSNodeCreateValue( hti, 3, "Sample Rate: " + (bHeader ? ToString( h0.nSampleRate ) : std::string( "-1" )) );
	if ( !bHeader ) {
		m_pParser->OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_WARNING, "Unexpected Audio Samplerate Token!" );
		return false;
	}
	m_pParser->OSNodeCreateValue( hti, 4, "Padding (Bytes): " + ToString( h0.bPadding ? h0.nSlot : 0u ) );
	static constexpr const char* asMode[4] = { " (Stereo)", " (Joint Stereo)", " (Dual Channel)", " (Single Channel)" };
	m_pParser->OSNodeCreateValue( hti, 2, "Channel Mode: " + ToString( (DWORD)h0.nMode ) + asMode[h0.nMode & 3] );
	m_pParser->OSNodeCreateValue( hti, 3, "Emphasis: " + ToString( (DWORD)h0.nEmphasis ) );
	m_pParser->OSNodeCreateValue( hti, 3, "Mode Extensions: " + ToString( (DWORD)h0.nModeExt ) );
	m_pParser->OSNodeCreateValue( hti, 4, "Original: " + ToString( (DWORD)h0.bOriginal ) );
	m_pParser->OSNodeCreateValue( hti, 4, "Copyright: " + ToString( (DWORD)h0.bCopyright ) );
	m_pParser->OSNodeCreateValue( hti, 4, "Private Bit: " + ToString( (DWORD)h0.bPrivate ) );
	m_pParser->OSNodeCreateValue( hti, 4, "Protection Bit: " + ToString( h0.bCRC ? 0u : 1u ) + (h0.bCRC ? " (16 Bit CRC)" : " (no CRC)" ) );

	const DWORD nSize = h0.nFrameSize;
	if ( nSize > nMaxSize + nSizeCorr ) {
		nBufferSize = nMaxSize + nSizeCorr;
		m_pParser->OSNodeCreateValue( hti, 3, "Frame Size (remaining): " + ToString( nSize ) + "/" + ToString( nMaxSize ) + " (incl. header)" );
		m_pParser->ReadSeek( -(int)sizeof( fh ) );
		int htitmp = m_pParser->OSNodeCreate( hti, m_pParser->GetReadPos(), "Buffering", "", nBufferSize ); // TODO???
		pBuffer = new BYTE[nBufferSize];
		if ( !m_pParser->ReadBytes( pBuffer, nBufferSize, htitmp ) )
			return false;
		if ( m_pParser->Settings.nVerbosity > 4 )
			m_pParser->DumpBytes( pBuffer, nBufferSize, htitmp );
		return true;
	} else
		m_pParser->OSNodeCreateValue( hti, 3, "Frame Size: " + ToString( nSize + nSizeCorr ) + " (incl. header)" );
	nMaxSize = nSize - nSizeCorr;

	// rest of the frame: the CRC follows the header directly, then side info / bit allocation and the audio data
	if ( nSize < sizeof( fh ) ) {
		Bitstream.ClearBuffer();
		return true;
	}
	std::vector<BYTE> vFrame( nSize );
	memcpy( vFrame.data(), fh, sizeof( fh ) );
	if ( !Bitstream.GetBytes( vFrame.data() + sizeof( fh ), nSize - (DWORD)sizeof( fh ) ) )
		return false;
	MPGMPAFrame h;
	if ( MPGParseMPAFrame( vFrame.data(), h, 0 ) && h.nFrameSize == nSize ) {
		LINES v;
		MPGMPATag t;
		const bool bTag = MPGDecodeMPATags( vFrame.data(), nSize, h, t, v );
		WORD nStored = 0, nCalc = 0;
		const int nCRC = bTag ? 0 : MPGCheckMPACRC( vFrame.data(), nSize, h, nStored, nCalc );
		if ( nCRC == 1 )
			MPGAdd( v, 4, "CRC: " + MPGHex( nStored, 4 ) + " (OK)" );
		else if ( nCRC == 2 )
			MPGAdd( v, 0, "CRC mismatch: stored " + MPGHex( nStored, 4 ) + ", calculated " + MPGHex( nCalc, 4 ) );
		else if ( h.bCRC && nSize >= 6 )
			MPGAdd( v, 4, "CRC: " + MPGHex( MPGBE16( vFrame.data() + 4 ), 4 ) + " (not checked)" );
		m_pParser->PrintLines( hti, v, 0 );
	}
	if ( m_pParser->Settings.nVerbosity > 4 )
		m_pParser->DumpBytes( vFrame.data() + sizeof( fh ), nSize - (DWORD)sizeof( fh ), hti );
	Bitstream.ClearBuffer();

	return true;
}


/*static*/ bool CMPGParser::Probe( BYTE buffer[12] )
{
	DWORD* fcc = reinterpret_cast<DWORD*>( buffer ); 
	// MPEG2 TS, mux, MPEG Video, MP3
	return ((buffer[0] == TRANSPORT_SYNC_BYTE  && buffer[4] != TRANSPORT_SYNC_BYTE)
		|| (buffer[0] != TRANSPORT_SYNC_BYTE  && buffer[4] == TRANSPORT_SYNC_BYTE) // M2TS 192 Bytes
		|| (buffer[0] == 0xff && (buffer[1] & 0xf0) == 0xf0) // MPEG Audio, AAC ADTS
		|| (buffer[0] == 0x56 && (buffer[1] & 0xe0) == 0xe0) // AAC LOAS/LATM (verified in ReadChunk)
		|| MPGRawSyncAudio( buffer ) != codec::EAudio::Unknown // AC-3/E-AC-3, DTS, TrueHD/MLP elementary stream
		|| fcc[0] == 0xba010000 
		|| fcc[0] == 0xb3010000 
		|| fcc[0] == 0xb0010000 // MPEG-4 Visual elementary stream (VOS)
		|| fcc[0] == 0x0f010000 // VC-1 advanced profile elementary stream (sequence header)
		|| fcc[0] == 0x01334449
		|| fcc[0] == 0x02334449
		|| fcc[0] == 0x03334449
		|| fcc[0] == 0x04334449
		|| fcc[0] == 0x05334449); // MP3 (ID3)
}

bool CMPGParser::ProbeTransportPaket(int hti, CMPGParser::MPEG_TYPE eType) const
{
	int nPaketSize;
	if (eType == CMPGParser::MPEG_TYPE::MT_TS)
		nPaketSize = 188;
	else if (eType == CMPGParser::MPEG_TYPE::MT_TS_M2TS)
		nPaketSize = 188 + 4;
	else if (eType == CMPGParser::MPEG_TYPE::MT_TS_DVB)
		nPaketSize = 188 + 16;
	else if (eType == CMPGParser::MPEG_TYPE::MT_TS_ATSC)
		nPaketSize = 188 + 20;
	else {
		ASSERT(false);
		return false;
	}

	for (DWORD i = 0; i < 255 && i < nPaketSize; i++) {
		BYTE b;
		if (!ReadBytes(&b, 1, hti))
			return false;
		if (b == TRANSPORT_SYNC_BYTE) {
			if (!ReadSeek(nPaketSize - 1))
				return false;
			if (!ReadBytes(&b, 1, hti))
				return false;
			ReadSeek(-(nPaketSize + 1 - 1));
			if (b != TRANSPORT_SYNC_BYTE)
				continue;
			ReadSeek(-1);
			return true;
		}
	}
	return false;
}

bool CMPGParser::ReadPSTimestamp( int hti, bool bWithExtension, QWORD& r ) // ProgramStream
{
	WORD w = Bitstream.GetAnnouncedBits<BYTE>( 3 );
	OSNodeCreateValue( hti, 4, "32..30: " + ToString( w ) );
	r = (QWORD)w << 30;
	if ( !Bitstream.GetAnnouncedBits<bool>() )
		goto e;
	w = Bitstream.GetAnnouncedBits<WORD>( 15 );
	OSNodeCreateValue( hti, 4, "29..15: " + ToString( w ) );
	r |= (QWORD)w << 15;
	if ( !Bitstream.GetAnnouncedBits<bool>() )
		goto e;
	w = Bitstream.GetAnnouncedBits<WORD>( 15 );
	OSNodeCreateValue( hti, 4, "14..00: " + ToString( w ) );
	r |= w;
	if ( bWithExtension ) {
		if ( !Bitstream.GetAnnouncedBits<bool>() )
			goto e;
		w = Bitstream.GetAnnouncedBits<WORD>( 9 );
		OSNodeCreateValue( hti, 4, "ext: " + ToString( w ) );
		r *= 300; r += w;
	}
	if ( !Bitstream.GetAnnouncedBits<bool>() )
		goto e;
	return true;

e: 	OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_WARNING, "Wrong marker, expected 1" );
	TRACE2( "%s (%s): Wrong Marker.\n", __FUNCTION__, m_sIFilename.c_str() );
	return false;
}

bool CMPGParser::ReadTSTimestamp( int hti, QWORD& r ) // Transport Stream PCR, OPCR
{
	WORD w = Bitstream.GetAnnouncedBits<BYTE>( 3 );
	OSNodeCreateValue( hti, 4, "32..30: " + ToString( w ) );
	r = (QWORD)w << 30;
	w = Bitstream.GetAnnouncedBits<WORD>( 15 );
	OSNodeCreateValue( hti, 4, "29..15: " + ToString( w ) );
	r |= (QWORD)w << 15;
	w = Bitstream.GetAnnouncedBits<WORD>( 15 );
	OSNodeCreateValue( hti, 4, "14..00: " + ToString( w ) );
	r |= w;
	Bitstream.GetAnnouncedBits<BYTE>( 6 ); // reserved, 0x16?
	w = Bitstream.GetAnnouncedBits<WORD>( 9 );
	OSNodeCreateValue( hti, 4, "ext: " + ToString( w ) );
	r *= 300; r += w;
	return true;
}

bool CMPGParser::ReadTSTimestampMarker( int hti, QWORD& r ) 
{
	WORD w = Bitstream.GetAnnouncedBits<BYTE>( 3 );
	OSNodeCreateValue( hti, 4, "32..30: " + ToString( w ) );
	r = (QWORD)w << 30;
	Bitstream.GetAnnouncedBits<bool>(); // Marker 0?
	w = Bitstream.GetAnnouncedBits<WORD>( 15 );
	OSNodeCreateValue( hti, 4, "29..15: " + ToString( w ) );
	r |= (QWORD)w << 15;
	Bitstream.GetAnnouncedBits<bool>(); //Marker 1?
	w = Bitstream.GetAnnouncedBits<WORD>( 15 );
	OSNodeCreateValue( hti, 4, "14..00: " + ToString( w ) );
	r |= w;
	Bitstream.GetAnnouncedBits<bool>(); // Marker 0?
	return true;
}

CMPGParser::CMPGESParser* CMPGParser::ParserFactory::GetParser(BYTE nStreamId)
{
	if ( m_vESParser[nStreamId] == nullptr ) {
		if ( (nStreamId & 0xe0) == 0xc0 ) // c0-df PES complex Audio Stream
			m_vESParser[nStreamId] = new CMPGESAudioParser( m_pParser );
		else if ( (nStreamId & 0xf0) == 0xe0 ) // e0-ef PES complex Video Stream
			m_vESParser[nStreamId] = new CMPGESVideoParser( m_pParser );
		else
			m_vESParser[nStreamId] = new CMPGESGenericParser( m_pParser );
	}
	return m_vESParser[nStreamId];
}

void CMPGParser::ParserFactory::Statistics( int hti ) const
{
	for ( size_t i = 0; i < m_vESParser.size(); ++i ) {
		if ( m_vESParser[i] ) {
			int htitmp = m_pParser->OSNodeCreateValue( hti, 1, "Stream: 0x" + ToHexString( (BYTE)i ) + " Chunks: " + ToString( m_vESParser[i]->nCountChunks ) + " Packets: " + ToString( m_vESParser[i]->nCountPackets ) );
			if ( m_vESParser[i]->m_sGOP.length() > 0 )
				m_pParser->OSNodeCreateValue( htitmp, 1, "GOP:" + m_vESParser[i]->m_sGOP );
		}
	}
}
// raw video elementary stream without PS/PES packets (.m2v, .m1v, .m4v, .vc1): the file has to start with a sequence header
// (MPEG-1/2 0xB3, MPEG-4 Visual VOS 0xB0 or VOL 0x20..0x2F, VC-1 advanced profile 0x0F); the whole stream goes through the codec module
bool CMPGParser::ESVideoAnalysis(int hti) const
{
	BYTE h[4096];
	const DWORD nHead = (DWORD)std::min<QWORD>(sizeof(h), GetReadFileSize());
	if (nHead < 8 || !SetReadPos(0) || !ReadBytes(h, nHead, 0, false))
		return false;
	DWORD o = 0;
	while (o < 8 && o + 4 < nHead && h[o] == 0)
		++o;
	if (o < 2 || h[o] != 1 || o + 1 >= nHead)
		return false;
	const BYTE c = h[o + 1];
	codec::EVideo e = codec::EVideo::Unknown;
	if (c == 0xB3) {
		e = codec::EVideo::Mpeg1;
		for (DWORD i = o; i + 4 <= nHead; ++i)
			if (h[i] == 0 && h[i + 1] == 0 && h[i + 2] == 1 && h[i + 3] == 0xB5) {
				e = codec::EVideo::Mpeg2;
				break;
			}
	} else if (c == 0xB0 || (c >= 0x20 && c <= 0x2F) || (c <= 0x1F && o + 5 < nHead && h[o + 2] == 0 && h[o + 3] == 0 && h[o + 4] == 1 && h[o + 5] >= 0x20 && h[o + 5] <= 0x2F))
		e = codec::EVideo::Mpeg4;
	else if (c == 0x0F)
		e = codec::EVideo::Vc1Adv;
	else
		return false;
	const std::unique_ptr<codec::CVideoStream> pVideo = codec::CreateVideoStream(e);
	if (!pVideo)
		return false;
	const QWORD nTotal = (Settings.nFastmodeCount > 0 ? std::min<QWORD>(GetReadFileSize(), 64 * 1024 * 1024) : GetReadFileSize());
	std::vector<BYTE> vBlock(1024 * 1024);
	for (QWORD nDone = 0; nDone < nTotal; ) {
		const DWORD nRead = (DWORD)std::min<QWORD>(vBlock.size(), nTotal - nDone);
		if (!SetReadPos(nDone) || !ReadBytes(vBlock.data(), nRead, 0, false))
			break;
		pVideo->Stream(std::span<const BYTE>(vBlock.data(), nRead));
		nDone += nRead;
	}
	pVideo->StreamEnd();
	if (pVideo->Pictures() == 0 && !pVideo->HasHeader())
		return false;
	const int hc = OSNodeCreateValue(hti, 1, std::string(codec::VideoName(e)) + " analysis: " + pVideo->SummaryLine());
	codec::CCodecOutput out;
	pVideo->Summary(out);
	EmitCodecOutput(hc, out);
	if (nTotal < GetReadFileSize())
		OSNodeCreateValue(hc, 2, "Fast mode: only the first " + ToString(nTotal) + " of " + ToString(GetReadFileSize()) + " bytes analysed");
	return true;
}
