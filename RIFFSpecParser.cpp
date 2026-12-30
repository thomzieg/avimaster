#include "RIFFSpecParser.h"
#include "CodecAudio.h"
#include "CodecNames.h"
#include "AVIParser.h"
#include "ID3Parser.h"
#include <cmath>
#include <iomanip>
#include <limits>

// little/big endian reads from a byte buffer
static WORD RdW( const BYTE* p, bool bBE ) { return bBE ? (WORD)((p[0] << 8) | p[1]) : (WORD)((p[1] << 8) | p[0]); }
static DWORD RdDW( const BYTE* p, bool bBE ) { return bBE ? ((DWORD)p[0] << 24) | ((DWORD)p[1] << 16) | ((DWORD)p[2] << 8) | p[3] : ((DWORD)p[3] << 24) | ((DWORD)p[2] << 16) | ((DWORD)p[1] << 8) | p[0]; }
static QWORD RdQW( const BYTE* p, bool bBE ) { return bBE ? ((QWORD)RdDW( p, true ) << 32) | RdDW( p + 4, true ) : ((QWORD)RdDW( p + 4, false ) << 32) | RdDW( p, false ); }
static float RdF( const BYTE* p, bool bBE ) { const DWORD d = RdDW( p, bBE ); float f; memcpy( &f, &d, sizeof( f ) ); return f; }
static std::string Fixed2( double d ) { std::stringstream s; s << std::fixed << std::setprecision( 2 ) << d; return s.str(); }

// ===============================================================================================================
// Wave64, CAF, AIFF-C details, WAVE consistency checks, level statistics, compressed and non-PCM payload detection
// ===============================================================================================================

static constexpr CIOService::EPRIORITY RSP_INFO = CIOService::EPRIORITY::EP_INFO;
static constexpr CIOService::EPRIORITY RSP_WARN = CIOService::EPRIORITY::EP_WARNING;
static constexpr CIOService::EPRIORITY RSP_ERR = CIOService::EPRIORITY::EP_ERROR;

static double RdD( const BYTE* p, bool bBE ) { const QWORD q = RdQW( p, bBE ); double d; memcpy( &d, &q, sizeof( d ) ); return d; }
static std::string FixedN( double d, int n ) { std::stringstream s; s << std::fixed << std::setprecision( n ) << d; return s.str(); }
static std::string DbFS( double d ) { return (d > 0.0 && std::isfinite( d )) ? Fixed2( 20.0 * log10( d ) ) : std::string( "-inf" ); }
static std::string GuidString( const BYTE* p ) { GUID g; memcpy( &g, p, sizeof( g ) ); return ToString( g ); }

// 80 bit IEEE 754 extended precision (AIFF sample rate), keeps the fractional part (ConvertExtended() truncates to an integer)
static double ExtendedToDouble( const BYTE* p )
{
	const int nExp = ((p[0] & 0x7F) << 8) | p[1];
	const QWORD nMant = RdQW( p + 2, true );
	if ( nExp == 0 && nMant == 0 )
		return 0.0;
	if ( nExp == 0x7FFF )
		return std::numeric_limits<double>::quiet_NaN();
	const double d = ldexp( (double)nMant, nExp - 16383 - 63 );
	return (p[0] & 0x80) ? -d : d;
}

static std::string FormatRate( double d )
{
	if ( !std::isfinite( d ) )
		return "invalid";
	if ( d == floor( d ) && fabs( d ) < 1e15 )
		return ToString( (long long)d );
	return FixedN( d, 6 );
}

static std::string FormatDuration( double fSec )
{
	if ( !std::isfinite( fSec ) || fSec < 0.0 || fSec > 1e10 )
		return "invalid";
	const QWORD nMs = (QWORD)(fSec * 1000.0 + 0.5);
	std::stringstream s;
	s << (nMs / 3600000) << ":" << std::setfill( '0' ) << std::setw( 2 ) << (nMs / 60000) % 60 << ":" << std::setw( 2 ) << (nMs / 1000) % 60 << "." << std::setw( 3 ) << nMs % 1000;
	return s.str();
}

// ---- audio frame headers: shared codec module (CodecAudio.h) ----

struct RSPAudioFrame {
	std::string sDesc;
	DWORD nSampleRate = 0;
	DWORD nChannels = 0; // incl. LFE
	DWORD nBitrate = 0; // bit/s, 0: free format/unknown
	DWORD nFrameSize = 0; // bytes, 0: unknown
	DWORD nSamples = 0; // samples per frame
	int nLayer = 0;
};

static bool RSPFrame( codec::EAudio e, const BYTE* p, DWORD n, RSPAudioFrame& f )
{
	codec::AudioFrameHeader h;
	if ( !codec::ParseAudioFrame( e, p, n, h, true ) )
		return false;
	f = RSPAudioFrame();
	f.sDesc = h.sDesc;
	f.nSampleRate = h.nSampleRate;
	f.nChannels = h.nChannels;
	f.nBitrate = h.nBitrate;
	f.nFrameSize = (DWORD)h.nSize;
	f.nSamples = h.nSamples;
	f.nLayer = e == codec::EAudio::Mpa ? 4 - ((p[1] >> 1) & 3) : 0;
	return true;
}

static bool RSPDecodeMPA( const BYTE* p, DWORD n, RSPAudioFrame& f ) { return RSPFrame( codec::EAudio::Mpa, p, n, f ); }
static bool RSPDecodeAC3( const BYTE* p, DWORD n, RSPAudioFrame& f ) { return RSPFrame( codec::EAudio::Ac3, p, n, f ); }
static bool RSPDecodeDTS( const BYTE* p, DWORD n, RSPAudioFrame& f ) { return n >= 4 && RdDW( p, true ) == 0x7FFE8001 && RSPFrame( codec::EAudio::Dts, p, n, f ); }

// offset of the first MPEG audio header confirmed by the following header (or the last one in the buffer), (DWORD)-1 if none
static DWORD RSPFindMPA( const BYTE* p, DWORD n, RSPAudioFrame& f )
{
	codec::AudioFrameHeader h;
	const size_t i = codec::FindAudioFrame( codec::EAudio::Mpa, p, n, n, h, false );
	if ( i == (size_t)-1 || !RSPDecodeMPA( p + i, n - (DWORD)i, f ) )
		return (DWORD)-1;
	return (DWORD)i;
}
// SMPTE 338M / IEC 61937-2 data_type names
static std::string RSPBurstTypeName( DWORD nType, bool bIEC )
{
	if ( bIEC ) {
		switch ( nType ) {
		case 0: return "Null data";
		case 1: return "AC-3";
		case 3: return "Pause";
		case 4: return "MPEG-1 Layer I";
		case 5: return "MPEG-1 Layer II/III";
		case 6: return "MPEG-2 with extension";
		case 7: return "MPEG-2 AAC";
		case 8: return "MPEG-2 Layer I LSF";
		case 9: return "MPEG-2 Layer II/III LSF";
		case 11: return "DTS Type I (512 samples)";
		case 12: return "DTS Type II (1024 samples)";
		case 13: return "DTS Type III (2048 samples)";
		case 14: return "ATRAC";
		case 15: return "ATRAC 2/3";
		case 16: return "ATRAC-X";
		case 17: return "DTS Type IV (DTS-HD)";
		case 18: return "WMA Pro";
		case 19: return "MPEG-2 AAC LSF";
		case 20: return "MPEG-4 AAC";
		case 21: return "E-AC-3";
		case 22: return "MAT (Dolby TrueHD)";
		case 23: return "MPEG-4 Audio";
		case 31: return "Extended data type";
		}
	} else {
		switch ( nType ) {
		case 0: return "Null data";
		case 1: return "AC-3";
		case 2: return "Time stamp";
		case 3: return "Pause";
		case 4: return "MPEG-1 Layer I";
		case 5: return "MPEG-1 Layer II/III";
		case 6: return "MPEG-2 with extension";
		case 7: return "MPEG-2 AAC (ADTS)";
		case 8: return "MPEG-2 Layer I LSF";
		case 9: return "MPEG-2 Layer II/III LSF";
		case 10: return "MPEG-4 AAC";
		case 11: return "MPEG-4 HE-AAC";
		case 16: return "E-AC-3";
		case 26: return "Utility data";
		case 27: return "SMPTE KLV data";
		case 28: return "Dolby E";
		case 29: return "Captioning data";
		case 30: return "User defined data";
		case 31: return "Extended data type";
		}
	}
	return "reserved data_type " + ToString( nType );
}

static const char* AIFCCompressionName( FOURCC f )
{
	switch ( f ) {
	case FCC('NONE'): return "(PCM big endian, not compressed)";
	case FCC('twos'): return "(PCM big endian, two's complement)";
	case FCC('sowt'): return "(PCM little endian, byte swapped)";
	case FCC('raw '): return "(PCM unsigned, offset binary)";
	case FCC('in24'): return "(24 bit PCM big endian)";
	case FCC('in32'): return "(32 bit PCM big endian)";
	case FCC('fl32'): case FCC('FL32'): return "(32 bit IEEE float)";
	case FCC('fl64'): case FCC('FL64'): return "(64 bit IEEE float)";
	case FCC('alaw'): case FCC('ALAW'): return "(A-Law 2:1)";
	case FCC('ulaw'): case FCC('ULAW'): return "(u-Law 2:1)";
	case FCC('ima4'): return "(IMA 4:1 ADPCM)";
	case FCC('ACE2'): return "(ACE 2:1)";
	case FCC('ACE8'): return "(ACE 8:3)";
	case FCC('MAC3'): return "(MACE 3:1)";
	case FCC('MAC6'): return "(MACE 6:1)";
	case FCC('GSM '): return "(GSM 6.10)";
	case FCC('QDMC'): return "(QDesign Music)";
	case FCC('QDM2'): return "(QDesign Music 2)";
	case FCC('Qclp'): return "(Qualcomm PureVoice)";
	case FCC('G722'): return "(G.722 ADPCM)";
	case FCC('G726'): return "(G.726 ADPCM)";
	case FCC('G728'): return "(G.728 LD-CELP)";
	case FCC('DWVW'): return "(Delta With Variable Word Width)";
	case FCC('ADP4'): return "(Intel/DVI ADPCM)";
	case FCC('alac'): return "(Apple Lossless)";
	}
	return "(unknown)";
}

static const char* CAFFormatName( FOURCC f )
{
	switch ( f ) {
	case FCC('lpcm'): return "(Linear PCM)";
	case FCC('ima4'): return "(IMA 4:1 ADPCM)";
	case FCC('aac '): return "(MPEG-4 AAC)";
	case FCC('aach'): return "(MPEG-4 HE-AAC)";
	case FCC('aacp'): return "(MPEG-4 HE-AAC v2)";
	case FCC('aacl'): return "(MPEG-4 AAC-LD)";
	case FCC('aace'): return "(MPEG-4 AAC-ELD)";
	case FCC('MAC3'): return "(MACE 3:1)";
	case FCC('MAC6'): return "(MACE 6:1)";
	case FCC('ulaw'): return "(u-Law 2:1)";
	case FCC('alaw'): return "(A-Law 2:1)";
	case FCC('.mp1'): return "(MPEG-1/2 Layer I)";
	case FCC('.mp2'): return "(MPEG-1/2 Layer II)";
	case FCC('.mp3'): return "(MPEG-1/2 Layer III)";
	case FCC('alac'): return "(Apple Lossless)";
	case FCC('flac'): return "(FLAC)";
	case FCC('opus'): return "(Opus)";
	case FCC('ac-3'): return "(AC-3)";
	case FCC('ec-3'): return "(E-AC-3)";
	case FCC('QDMC'): return "(QDesign Music)";
	case FCC('QDM2'): return "(QDesign Music 2)";
	case FCC('Qclp'): return "(Qualcomm PureVoice)";
	case FCC('ilbc'): return "(iLBC)";
	case FCC('samr'): return "(AMR Narrowband)";
	case FCC('sawb'): return "(AMR Wideband)";
	case FCC('agsm'): return "(GSM 6.10)";
	case FCC('midi'): return "(MIDI)";
	case FCC('apac'): return "(Apple Positional Audio Codec)";
	}
	return "(unknown)";
}

static const char* CAFChunkName( FOURCC fcc )
{
	switch ( fcc ) {
	case FCC('desc'): return "CAF Audio Description Chunk";
	case FCC('chan'): return "CAF Channel Layout Chunk";
	case FCC('kuki'): return "CAF Magic Cookie Chunk";
	case FCC('pakt'): return "CAF Packet Table Chunk";
	case FCC('data'): return "CAF Audio Data Chunk";
	case FCC('info'): return "CAF Information Chunk";
	case FCC('free'): return "CAF Free Chunk";
	case FCC('uuid'): return "CAF User Defined Chunk";
	case FCC('mark'): return "CAF Marker Chunk";
	case FCC('regn'): return "CAF Region Chunk";
	case FCC('lyrc'): return "CAF Lyrics Chunk";
	case FCC('umid'): return "CAF Unique Material Identifier Chunk";
	case FCC('ovvw'): return "CAF Overview Chunk";
	case FCC('peak'): return "CAF Peak Chunk";
	case FCC('edct'): return "CAF Edit Comments Chunk";
	case FCC('midi'): return "CAF MIDI Chunk";
	case FCC('inst'): return "CAF Instrument Chunk";
	case FCC('strg'): return "CAF Strings Chunk";
	}
	return "CAF Unknown Chunk";
}

// kAudioChannelLayoutTag_* (CoreAudioBaseTypes.h): layout id in the upper 16 bits, channel count in the lower 16 bits
static std::string CAFLayoutTagName( DWORD nTag )
{
	if ( nTag == 0 )
		return "Use Channel Descriptions";
	if ( nTag == 0x10000 )
		return "Use Channel Bitmap";
	if ( nTag == 0xFFFF0000 )
		return "Unknown";
	if ( (nTag >> 16) == 147 )
		return "Discrete in Order (" + ToString( nTag & 0xFFFF ) + " channels)";
	static const struct { WORD nId; const char* s; } t[] = {
		{ 100, "Mono" }, { 101, "Stereo" }, { 102, "Stereo Headphones" }, { 103, "Matrix Stereo" }, { 104, "Mid/Side" }, { 105, "XY" }, { 106, "Binaural" },
		{ 107, "Ambisonic B-Format" }, { 108, "Quadraphonic" }, { 109, "Pentagonal" }, { 110, "Hexagonal" }, { 111, "Octagonal" }, { 112, "Cube" },
		{ 113, "MPEG 3.0 A (L R C)" }, { 114, "MPEG 3.0 B (C L R)" }, { 115, "MPEG 4.0 A (L R C Cs)" }, { 116, "MPEG 4.0 B (C L R Cs)" },
		{ 117, "MPEG 5.0 A (L R C Ls Rs)" }, { 118, "MPEG 5.0 B (L R Ls Rs C)" }, { 119, "MPEG 5.0 C (L C R Ls Rs)" }, { 120, "MPEG 5.0 D (C L R Ls Rs)" },
		{ 121, "MPEG 5.1 A (L R C LFE Ls Rs)" }, { 122, "MPEG 5.1 B (L R Ls Rs C LFE)" }, { 123, "MPEG 5.1 C (L C R Ls Rs LFE)" }, { 124, "MPEG 5.1 D (C L R Ls Rs LFE)" },
		{ 125, "MPEG 6.1 A (L R C LFE Ls Rs Cs)" }, { 126, "MPEG 7.1 A (L R C LFE Ls Rs Lc Rc)" }, { 127, "MPEG 7.1 B (C Lc Rc L R Ls Rs LFE)" }, { 128, "MPEG 7.1 C (L R C LFE Ls Rs Rls Rrs)" },
		{ 129, "Emagic Default 7.1" }, { 130, "SMPTE DTV" }, { 131, "ITU 2.1 (L R Cs)" }, { 132, "ITU 2.2 (L R Ls Rs)" },
		{ 133, "DVD 4 (L R LFE)" }, { 134, "DVD 5 (L R LFE Cs)" }, { 135, "DVD 6 (L R LFE Ls Rs)" }, { 136, "DVD 10 (L R C LFE)" }, { 137, "DVD 11 (L R C LFE Cs)" }, { 138, "DVD 18 (L R Ls Rs LFE)" },
		{ 139, "AudioUnit 6.0" }, { 140, "AudioUnit 7.0" }, { 141, "AAC 6.0" }, { 142, "AAC 6.1" }, { 143, "AAC 7.0" }, { 144, "AAC Octagonal" },
		{ 145, "TMH 10.2 std" }, { 146, "TMH 10.2 full" }, { 148, "AudioUnit 7.0 Front" }, { 149, "AC-3 1.0.1" }, { 150, "AC-3 3.0" }, { 151, "AC-3 3.1" },
		{ 152, "AC-3 3.0.1" }, { 153, "AC-3 2.1.1" }, { 154, "AC-3 3.1.1" },
	};
	for ( const auto& e : t ) {
		if ( e.nId == (nTag >> 16) )
			return std::string( e.s ) + " (" + ToString( nTag & 0xFFFF ) + " channels)";
	}
	return "(unknown layout, " + ToString( nTag & 0xFFFF ) + " channels)";
}

static std::string CAFChannelLabelName( DWORD n )
{
	switch ( n ) {
	case 0: return "Unused";
	case 0xFFFFFFFF: return "Unknown";
	case 1: return "Left";
	case 2: return "Right";
	case 3: return "Center";
	case 4: return "LFE Screen";
	case 5: return "Left Surround";
	case 6: return "Right Surround";
	case 7: return "Left Center";
	case 8: return "Right Center";
	case 9: return "Center Surround";
	case 10: return "Left Surround Direct";
	case 11: return "Right Surround Direct";
	case 12: return "Top Center Surround";
	case 13: return "Vertical Height Left";
	case 14: return "Vertical Height Center";
	case 15: return "Vertical Height Right";
	case 16: return "Top Back Left";
	case 17: return "Top Back Center";
	case 18: return "Top Back Right";
	case 33: return "Rear Surround Left";
	case 34: return "Rear Surround Right";
	case 35: return "Left Wide";
	case 36: return "Right Wide";
	case 37: return "LFE 2";
	case 38: return "Left Total";
	case 39: return "Right Total";
	case 40: return "Hearing Impaired";
	case 41: return "Narration";
	case 42: return "Mono";
	case 43: return "Dialog Centric Mix";
	case 44: return "Center Surround Direct";
	case 45: return "Haptic";
	case 100: return "Use Coordinates";
	case 200: return "Ambisonic W";
	case 201: return "Ambisonic X";
	case 202: return "Ambisonic Y";
	case 203: return "Ambisonic Z";
	case 204: return "M/S Mid";
	case 205: return "M/S Side";
	case 206: return "X/Y X";
	case 207: return "X/Y Y";
	case 301: return "Headphones Left";
	case 302: return "Headphones Right";
	case 304: return "Click Track";
	case 305: return "Foreign Language";
	case 400: return "Discrete";
	}
	if ( (n >> 16) == 1 )
		return "Discrete " + ToString( n & 0xFFFF );
	return "(unknown)";
}

static const char* CAFMarkerTypeName( FOURCC f )
{
	switch ( f ) {
	case 0: return "(Generic)";
	case FCC('pbeg'): return "(Program Start)";
	case FCC('pend'): return "(Program End)";
	case FCC('tbeg'): return "(Track Start)";
	case FCC('tend'): return "(Track End)";
	case FCC('indx'): return "(Index)";
	case FCC('rbeg'): return "(Region Start)";
	case FCC('rend'): return "(Region End)";
	case FCC('rsyc'): return "(Region Sync Point)";
	case FCC('sbeg'): return "(Selection Start)";
	case FCC('send'): return "(Selection End)";
	case FCC('cbeg'): return "(Edit Source Begin)";
	case FCC('cend'): return "(Edit Source End)";
	case FCC('dbeg'): return "(Edit Destination Begin)";
	case FCC('dend'): return "(Edit Destination End)";
	case FCC('slbg'): return "(Sustain Loop Start)";
	case FCC('slen'): return "(Sustain Loop End)";
	case FCC('rlbg'): return "(Release Loop Start)";
	case FCC('rlen'): return "(Release Loop End)";
	case FCC('sply'): return "(Saved Play Position)";
	case FCC('tmpo'): return "(Tempo)";
	case FCC('tsig'): return "(Time Signature)";
	case FCC('ksig'): return "(Key Signature)";
	}
	return "";
}

static std::string UUIDString( const BYTE* p )
{
	std::stringstream s;
	s << std::hex << std::setfill( '0' );
	for ( int i = 0; i < 16; ++i ) {
		if ( i == 4 || i == 6 || i == 8 || i == 10 )
			s << "-";
		s << std::setw( 2 ) << (DWORD)p[i];
	}
	return s.str();
}

static bool IsKnownWaveChunk( FOURCC fcc )
{
	switch ( fcc ) {
	case FCC('fmt '): case FCC('data'): case FCC('fact'): case FCC('LIST'): case FCC('cue '): case FCC('smpl'): case FCC('inst'): case FCC('plst'):
	case FCC('bext'): case FCC('iXML'): case FCC('axml'): case FCC('id3 '): case FCC('ID3 '): case FCC('JUNK'): case FCC('junk'): case FCC('PAD '):
	case FCC('FLLR'): case FCC('cart'): case FCC('levl'): case FCC('PEAK'): case FCC('chna'): case FCC('acid'): case FCC('mext'): case FCC('dbmd'):
	case FCC('ds64'): case FCC('wavl'): case FCC('slnt'): case FCC('umid'): case FCC('minf'): case FCC('elm1'): case FCC('regn'): case FCC('DGDA'):
	case FCC('ResU'): case FCC('LGWV'): case FCC('Fake'): case FCC('MD5 '): case FCC('strc'): case FCC('DISP'): case FCC('afsp'): case FCC('wavh'):
	case FCC('mark'): case FCC('bxml'): case FCC('sxml'): case FCC('r64m'): case FCC('mpeg'):
		return true;
	}
	return false;
}


#if (defined(_WIN32) || defined(_WIN64)) && defined(_DEBUG)
#ifdef _CONSOLE
//#define new _NEW_CRT
#else
#define new DEBUG_NEW
#endif
#endif

// TODO AIFF PSTRING: Byte len, char string Gesamtlänge ist even, ggf folgt padding byte
// Chunk Size z.B. = 9, wenn letzter Chunk im File endet das file ohne Padding hier und die Länge des Chunks (Aligned) ist falsch

CRIFFSpecParser::CRIFFSpecParser( CIOService& ioservice ) : CRIFFParser( ioservice )
{
	m_sType = "(Unknown)";
}


CRIFFParser::ERET CRIFFSpecParser::RIFFReadRiffChunk( int hti, DWORD nChunkSize, FOURCC fcc, WORD& nSegmentCount )
{ 
FOURCC fcc2;
int htitmp;
	
	if ( nChunkSize < 4 )
		return CRIFFParser::ERET::ER_EOF;
	if ( !ReadType( fcc2, hti ) )
		return CRIFFParser::ERET::ER_EOF;

	++nSegmentCount;

	switch( fcc2 ) {
	case FCC('WAVE'):
		htitmp = OSNodeCreate( hti, GetReadPos() - 12, "RIFF WAVE Chunk", fcc, nChunkSize + RIFF_CHUNKHEADERSIZE, fcc2 );
		m_sType = ".WAV (Wave)";
		{
			m_w = WAVSTATE();
			const CRIFFParser::ERET e = RIFFReadWaveChunk( htitmp, nChunkSize - 4 /*fcc*/, nSegmentCount );
			WaveFinish( htitmp );
			return e; }
	case FCC('RMID'):
		htitmp = OSNodeCreate( hti, GetReadPos() - 12, "RIFF Midi Chunk", fcc, nChunkSize + RIFF_CHUNKHEADERSIZE, fcc2 );
		m_sType = ".MID (Midi)";
		return RIFFReadMidiChunk( htitmp, nChunkSize - 4 /*fcc*/, nSegmentCount );
	case FCC('AIFF'):
		htitmp = OSNodeCreate( hti, GetReadPos() - 12, "Audio Interchange File Format Chunk", fcc, nChunkSize + RIFF_CHUNKHEADERSIZE, fcc2 );
		m_sType = "AIFF (Audio Interchange)";
		{
			m_a = AIFFSTATE();
			const CRIFFParser::ERET e = RIFFReadAiffChunk( htitmp, nChunkSize - 4 /*fcc*/, nSegmentCount );
			AiffFinish( htitmp );
			return e; }
	case FCC('AIFC'):
		htitmp = OSNodeCreate( hti, GetReadPos() - 12, "Audio Interchange File Format - Compressed Chunk", fcc, nChunkSize + RIFF_CHUNKHEADERSIZE, fcc2 );
		m_sType = "AIFC (Audio Interchange Compressed)";
		{
			m_a = AIFFSTATE();
			m_a.bAIFC = true;
			const CRIFFParser::ERET e = RIFFReadAiffChunk( htitmp, nChunkSize - 4 /*fcc*/, nSegmentCount );
			AiffFinish( htitmp );
			return e; }
	case FCC('8SVX'):
		htitmp = OSNodeCreate( hti, GetReadPos() - 12, "Audio 8-bit Sampled Sound Format Chunk", fcc, nChunkSize + RIFF_CHUNKHEADERSIZE, fcc2 );
		m_sType = "8SVX (8-Bit Sampled Sound)";
		return RIFFReadAiffChunk( htitmp, nChunkSize - 4 /*fcc*/, nSegmentCount );
	case FCC('    '): 
		htitmp = OSNodeCreate( hti, GetReadPos() - 12, "Interchange File Format Bag Chunk", fcc, nChunkSize + RIFF_CHUNKHEADERSIZE, fcc2 );
		return RIFFReadAiffChunk( htitmp, nChunkSize - 4 /*fcc*/, nSegmentCount );
	case FCC('FORC'): // MS Force Feedback Direct Input, seltsames Format...
		htitmp = OSNodeCreate( hti, GetReadPos() - 12, "RIFF MS DirectInput Force Feedback Effect Chunk", fcc, nChunkSize + RIFF_CHUNKHEADERSIZE, fcc2 );
		OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_FATAL, "This is not a standard RIFF File Format!" );
		if ( !ReadSeekFwdDump( 16, htitmp ) ) // Skip strange bytes ???
			return CRIFFParser::ERET::ER_EOF;
		return RIFFReadGenericChunk( htitmp, nChunkSize - 4 /*fcc*/, nSegmentCount );
	default:
		htitmp = OSNodeCreate( hti, GetReadPos() - 12, "RIFF Unknown Chunk", fcc, nChunkSize + RIFF_CHUNKHEADERSIZE, fcc2 );
		return RIFFReadGenericChunk( htitmp, nChunkSize - 4 /*fcc*/, nSegmentCount );
	}
}



CRIFFParser::ERET CRIFFSpecParser::RIFFReadWaveChunk( int hti, QWORD nParentSize, WORD nSegment )
{
FOURCC fcc;
DWORD nSize;
bool bFirst = true;
int htitmp;
BYTE* p;
DWORD nBadTokens = 0; // consecutive garbage tokens (no alphanumeric FourCC) while resyncing, reported as one alert
QWORD nBadBytes = 0;
const auto FlushBadTokens = [&]() {
	if ( nBadTokens > 1 )
		OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_WARNING, "Resync: " + ToString( nBadTokens ) + " unexpected Tokens, " + ToString( nBadBytes ) + " Bytes skipped!" );
	nBadTokens = 0;
	nBadBytes = 0;
};

	while ( nParentSize >= RIFF_CHUNKHEADERSIZE ) {
		if ( GetReadTotalBytes() >= GetReadFileSize() ) {
			FlushBadTokens();
			return CRIFFParser::ERET::ER_EOF;
		}
		if ( m_w.bPrevOdd && IsAligned() && WaveCheckMissingPad() ) // odd chunk without pad byte, stepped back one byte
			++nParentSize;
		if ( !RIFFReadTypeSize64( fcc, nSize, hti ) ) {
			FlushBadTokens();
			return CRIFFParser::ERET::ER_EOF;
		}
		if ( nBadTokens > 0 && ISFCC_ALNUM( fcc ) )
			FlushBadTokens();
		QWORD nSize64 = RIFFGetSize64(hti, fcc, nSize); // RF64: 0xFFFFFFFF placeholder replaced by the 'ds64' value
		bool bFromDs64 = (nSize64 != nSize);
		m_w.bPrevOdd = (nSize64 & 1) != 0;
		m_w.fccPrev = fcc;
		m_w.nPrevPos = GetReadPos() - RIFF_CHUNKHEADERSIZE;
		if ( nSize64 > nParentSize - RIFF_CHUNKHEADERSIZE || Aligned64( nSize64 ) > nParentSize - RIFF_CHUNKHEADERSIZE ) { // nParentSize >= 8, no wrap for nSize near 0xFFFFFFFF
			// truncated file: the parent ends at the end of the file and the size was already reported as exceeding the file by ReadSize()
			const bool bTruncated = !bFromDs64 && !(m_bRF64 && nSize == 0xFFFFFFFF) && !IsNetworkByteorder() && GetReadPos() + nSize64 > GetReadFileSize() && GetReadPos() - RIFF_CHUNKHEADERSIZE + nParentSize >= GetReadFileSize();
			if ( !bTruncated )
				OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Token Size greater Chunk Size!" );
			if ( !Settings.bForceChunkSize || nSize64 > (fcc == FCC('data') ? 0xFFFFFFFFFFFFFFF0ull : 0xFFFFFFF0ull) ) // forced size must not wrap
				nSize64 = nParentSize - RIFF_CHUNKHEADERSIZE;
			else
				nParentSize = Aligned64( nSize64 ) + RIFF_CHUNKHEADERSIZE;
		}
		nParentSize -= std::min<QWORD>( nParentSize, Aligned64( nSize64 ) + RIFF_CHUNKHEADERSIZE );
		if ( fcc != FCC('data') && nSize64 > 0xFFFFFFF0ull ) { // only 'data' may exceed 32 bit (RF64)
			htitmp = OSNodeCreate( hti, GetReadPos() - RIFF_CHUNKHEADERSIZE, "", fcc, nSize64 + RIFF_CHUNKHEADERSIZE );
			OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_WARNING, "Chunk too large, skipped!" );
			if ( !ReadSeekFwdDump( Aligned64( nSize64 ), htitmp ) )
				return CRIFFParser::ERET::ER_EOF;
			continue;
		}
		nSize = (DWORD)nSize64;
		if ( bFirst && fcc == FCC('JUNK') && nSize >= 28 && !m_bRF64 ) // EBU Tech 3306: reserved space for converting to RF64
			OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_INFO, "First chunk 'JUNK' (" + ToString( nSize ) + " bytes) is probably a placeholder for an RF64 'ds64' chunk" );
		bFirst = false;
		const bool bLowerList = (fcc == FCC('list')); // Zoom recorders (H4n etc.) write a lowercase 'list' chunk id
		if ( bLowerList )
			fcc = FCC('LIST');

		switch ( fcc ) {
		case FCC('LIST'):
			if ( nSize < 4 /*fcc*/ ) {
				htitmp = OSNodeCreate( hti, GetReadPos() - RIFF_CHUNKHEADERSIZE, "", fcc, nSize + RIFF_CHUNKHEADERSIZE );
				OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_ERROR, "Token Size too small!" );
				if ( nSize > 0 && !ReadSeekFwdDump( Aligned( nSize ), htitmp ) )
					return CRIFFParser::ERET::ER_EOF;
				break;
			}
			nSize -= 4 /*fcc*/;
			if ( bLowerList ) // before the list is decoded: the decoders return at the end of the file
				OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_INFO, "Non-standard lowercase chunk id 'list' at " + ToString( GetReadPos() - RIFF_CHUNKHEADERSIZE ) + ", decoded as 'LIST'" );
			if ( !ReadType( fcc, hti ) )
				return CRIFFParser::ERET::ER_EOF;

			switch ( fcc ) {
			case FCC('wavl'): // WAVData List
				htitmp = OSNodeCreate( hti, GetReadPos() - 12, "WAVE Data List", FCC('LIST'), nSize + 12, fcc );
				if ( RIFFReadWaveWavlChunk( htitmp, nSize ) == CRIFFParser::ERET::ER_EOF )
					return CRIFFParser::ERET::ER_EOF;
				break;
			case FCC('adtl'): // Associated Data List
				htitmp = OSNodeCreate( hti, GetReadPos() - 12, "WAVE Associated Data List", FCC('LIST'), nSize + 12, fcc );
				if ( RIFFReadWaveAdtlChunk( htitmp, nSize ) == CRIFFParser::ERET::ER_EOF )
					return CRIFFParser::ERET::ER_EOF;
				break;
			case FCC('INFO'):
				htitmp = OSNodeCreate( hti, GetReadPos() - 12, "RIFF Info List", FCC('LIST'), nSize + 12, fcc );
				if ( RIFFReadInfoListChunk( htitmp, nSize ) == CRIFFParser::ERET::ER_EOF )
					return CRIFFParser::ERET::ER_EOF;
				break;
			default:
				htitmp = OSNodeCreate( hti, GetReadPos() - 12, "", FCC('LIST'), nSize + 12, fcc );
				if ( fcc == FCC('RIFF') ) {
					OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_ERROR, "Unexpected Token, recovered!" );
					return CRIFFParser::ERET::ER_TOKEN_RIFF;
				}
				OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_WARNING, "Unexpected Token!" );
				if ( RIFFReadGenericChunk( htitmp, nSize, nSegment ) == CRIFFParser::ERET::ER_EOF )
					return CRIFFParser::ERET::ER_EOF;
				if ( !ReadAlign( nSize ) )
					return CRIFFParser::ERET::ER_EOF;
				m_nJunkSize += nSize + RIFF_CHUNKHEADERSIZE;
				break;
			}
			break;
		case FCC('fmt '):
			htitmp = OSNodeCreate( hti, GetReadPos() - RIFF_CHUNKHEADERSIZE, "WAVE StreamFormat Chunk", fcc, nSize + RIFF_CHUNKHEADERSIZE );
			p = new BYTE[std::max<DWORD>( nSize, 64 /*>= largest fixed WAVEFORMAT struct*/ ) + 1](); // zero-padded: header fields beyond nSize read as 0
			if ( !ReadBytes( p, Aligned( nSize ), htitmp ) ) {
				delete[] p;
				return CRIFFParser::ERET::ER_EOF;
			}
			RIFFDumpAvi_StrfAudsHeader( htitmp, reinterpret_cast<const WAVEFORMATEX*>( p ), nSize );
			WaveStoreFmt( p, nSize );
			delete[] p;
			break;
		case FCC('wavh'): // Wave Header
			if ( !RIFFDumpWaveWavhChunk( hti, nSize ) )
				return CRIFFParser::ERET::ER_EOF;
			break;
		case FCC('cue '): // Cue Chunk
			WavePeekChunk( fcc, nSize );
			if ( !RIFFDumpWaveCue_Chunk( hti, nSize ) )
				return CRIFFParser::ERET::ER_EOF;
			break;
		case FCC('plst'): // Playlist Chunk
			if ( !RIFFDumpWavePlstChunk( hti, nSize ) )
				return CRIFFParser::ERET::ER_EOF;
			break;
		case FCC('smpl'): // Sampler Chunk
			WavePeekChunk( fcc, nSize );
			if ( !RIFFDumpWaveSmplChunk( hti, nSize ) )
				return CRIFFParser::ERET::ER_EOF;
			break;
		case FCC('inst'): // Instrument Chunk
			if ( !RIFFDumpWaveInstChunk( hti, nSize ) )
				return CRIFFParser::ERET::ER_EOF;
			break;
		case FCC('wsmp'): // wsmp
			if ( !RIFFDumpWaveWsmpChunk( hti, nSize ) )
				return CRIFFParser::ERET::ER_EOF;
			break;
		case FCC('wavu'): // ???
		case FCC('alia'): // ???
			htitmp = OSNodeCreate( hti, GetReadPos() - RIFF_CHUNKHEADERSIZE, "WAVE ??? Chunk", fcc, nSize + RIFF_CHUNKHEADERSIZE );
			if ( !ReadSeekFwdDump( Aligned( nSize ), htitmp ) )
				return CRIFFParser::ERET::ER_EOF;
			break;
		case FCC('mark'): // Marker
			if ( !RIFFDumpWaveMarkChunk( hti, nSize ) )
				return CRIFFParser::ERET::ER_EOF;
			break;
		case FCC('data'): // Data Chunk
			htitmp = OSNodeCreate( hti, GetReadPos() - RIFF_CHUNKHEADERSIZE, "WAVE Data Chunk", fcc, nSize64 + RIFF_CHUNKHEADERSIZE );
			if ( bFromDs64 )
				OSNodeCreateValue( htitmp, "Size from 'ds64': " + ToString( nSize64 ) );
			WaveNoteData( GetReadPos(), nSize64 );
			if ( !ReadSeekFwdDump( Aligned64( nSize64 ), (Settings.nVerbosity >= 5 ? htitmp : 0) ) )
				return CRIFFParser::ERET::ER_EOF;
			break;
		case FCC('bext'): // EBU BWF bext
			if ( !RIFFDumpWaveBextChunk( hti, nSize ) )
				return CRIFFParser::ERET::ER_EOF;
			break;
		case FCC('mpeg'):
			htitmp = OSNodeCreate( hti, GetReadPos() - RIFF_CHUNKHEADERSIZE, "WAVE EBU MPEG-extension data Chunk", fcc, nSize + RIFF_CHUNKHEADERSIZE );
			if ( !ReadSeekFwdDump( nSize, htitmp ) )
				return CRIFFParser::ERET::ER_EOF;
			break;
		case FCC('cart'): // EBU BWF cart
			if ( !RIFFDumpWaveCartChunk( hti, nSize ) )
				return CRIFFParser::ERET::ER_EOF;
			break;
		case FCC('fact'): // FACT Chunk
			WavePeekChunk( fcc, nSize );
			if ( !RIFFDumpWaveFactChunk( hti, nSize ) )
				return CRIFFParser::ERET::ER_EOF;
			break;
		default:
			switch ( RIFFReadWaveExtChunks( hti, nSize, fcc ) ) { // RF64, ID3, XML, broadcast and DAW chunks
			case CRIFFParser::ERET::ER_OK:
				break;
			case CRIFFParser::ERET::ER_EOF:
				return CRIFFParser::ERET::ER_EOF;
			default:
				switch( RIFFReadHandleCommonChunks( hti, nSize, fcc ) ) {
				case CRIFFParser::ERET::ER_OK:
					break;
				case CRIFFParser::ERET::ER_EOF:
					return CRIFFParser::ERET::ER_EOF;
				default:
					if ( nBadTokens > 0 && !ISFCC_ALNUM( fcc ) ) { // garbage continues, counted only
						++nBadTokens;
						nBadBytes += (QWORD)Aligned( nSize ) + RIFF_CHUNKHEADERSIZE;
						m_nJunkSize += nSize + RIFF_CHUNKHEADERSIZE;
						if ( !ReadSeekFwdDump( Aligned( nSize ) ) ) {
							FlushBadTokens();
							return CRIFFParser::ERET::ER_EOF;
						}
						break;
					}
					htitmp = OSNodeCreate( hti, GetReadPos() - RIFF_CHUNKHEADERSIZE, "", fcc, nSize + RIFF_CHUNKHEADERSIZE );
					OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_WARNING, "Unexpected Token!" );
					if ( !ISFCC_ALNUM( fcc ) ) { // garbage: following garbage tokens are aggregated
						nBadTokens = 1;
						nBadBytes = (QWORD)Aligned( nSize ) + RIFF_CHUNKHEADERSIZE;
					}
					if ( !ReadSeekFwdDump( Aligned( nSize ), htitmp ) )
						return CRIFFParser::ERET::ER_EOF;
					m_nJunkSize += nSize + RIFF_CHUNKHEADERSIZE;
				}
			}
			break;
		}
	}
	FlushBadTokens();
	if ( nParentSize > 0 ) {
		hti = OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Chunk Size mismatch!" );
		if ( !Settings.bForceChunkSize && !ReadSeekFwdDump( nParentSize, hti ) )
			return CRIFFParser::ERET::ER_EOF;
	}
	return CRIFFParser::ERET::ER_OK;
}


CRIFFParser::ERET CRIFFSpecParser::RIFFReadWaveAdtlChunk( int hti, DWORD nParentSize )
{
FOURCC fcc;
DWORD nSize;

	while ( nParentSize >= RIFF_CHUNKHEADERSIZE ) {
		if ( GetReadTotalBytes() >= GetReadFileSize() )
			return CRIFFParser::ERET::ER_EOF;
		if ( !ReadTypeSize( fcc, nSize, hti ) )
			return CRIFFParser::ERET::ER_EOF;
		if ( nSize > nParentSize - RIFF_CHUNKHEADERSIZE || Aligned( nSize ) > nParentSize - RIFF_CHUNKHEADERSIZE ) { // nParentSize >= 8, no wrap for nSize near 0xFFFFFFFF
			OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Token Size greater Chunk Size!" );
			if ( !Settings.bForceChunkSize || nSize > 0xFFFFFFF0 ) // forced size must not wrap
				nSize = nParentSize - RIFF_CHUNKHEADERSIZE;
			else 
				nParentSize = Aligned( nSize ) + RIFF_CHUNKHEADERSIZE;
		} 
		nParentSize -= std::min<DWORD>( nParentSize, Aligned( nSize ) + RIFF_CHUNKHEADERSIZE );

		switch ( fcc ) {
		case FCC('note'): // Note Chunk 
			if ( !RIFFDumpWaveNoteChunk( hti, nSize ) )
				return CRIFFParser::ERET::ER_EOF;
			break; 
		case FCC('labl'): // Label Chunk 
			if ( !RIFFDumpWaveLablChunk( hti, nSize ) )
				return CRIFFParser::ERET::ER_EOF;
			break; 
		case FCC('ltxt'): // LabelText Chunk 
			WavePeekChunk( fcc, nSize );
			if ( !RIFFDumpWaveLtxtChunk( hti, nSize ) )
				return CRIFFParser::ERET::ER_EOF;
			break; 
		case FCC('file'): // File Chunk 
			if ( !RIFFDumpWaveFileChunk( hti, nSize ) )
				return CRIFFParser::ERET::ER_EOF;
			break; 
		default:
			int htitmp = OSNodeCreate( hti, GetReadPos() - RIFF_CHUNKHEADERSIZE, "", fcc, nSize + RIFF_CHUNKHEADERSIZE );
			OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_WARNING, "Unexpected Token!" );
			if ( !ReadSeekFwdDump( Aligned( nSize ), htitmp ) )
				return CRIFFParser::ERET::ER_EOF;
			m_nJunkSize += nSize + RIFF_CHUNKHEADERSIZE;
			break;
		}
	}
	if ( nParentSize > 0 ) {
		hti = OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Chunk Size mismatch!" );
		if ( !Settings.bForceChunkSize && !ReadSeekFwdDump( nParentSize, hti ) )
			return CRIFFParser::ERET::ER_EOF;
	}
	return CRIFFParser::ERET::ER_OK;
}

CRIFFParser::ERET CRIFFSpecParser::RIFFReadWaveWavlChunk( int hti, DWORD nParentSize )
{
FOURCC fcc;
DWORD nSize;
int htitmp;

	while ( nParentSize >= RIFF_CHUNKHEADERSIZE ) {
		if ( GetReadTotalBytes() >= GetReadFileSize() )
			return CRIFFParser::ERET::ER_EOF;
		if ( !ReadTypeSize( fcc, nSize, hti ) )
			return CRIFFParser::ERET::ER_EOF;
		if ( nSize > nParentSize - RIFF_CHUNKHEADERSIZE || Aligned( nSize ) > nParentSize - RIFF_CHUNKHEADERSIZE ) { // nParentSize >= 8, no wrap for nSize near 0xFFFFFFFF
			OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Token Size greater Chunk Size!" );
			if ( !Settings.bForceChunkSize || nSize > 0xFFFFFFF0 ) // forced size must not wrap
				nSize = nParentSize - RIFF_CHUNKHEADERSIZE;
			else 
				nParentSize = Aligned( nSize ) + RIFF_CHUNKHEADERSIZE;
		} 
		nParentSize -= std::min<DWORD>( nParentSize, Aligned( nSize ) + RIFF_CHUNKHEADERSIZE );

		switch ( fcc ) {
		case FCC('data'): // Data Chunk
			htitmp = OSNodeCreate( hti, GetReadPos() - RIFF_CHUNKHEADERSIZE, "WAVE Data Chunk", fcc, nSize + RIFF_CHUNKHEADERSIZE );
			if ( !ReadSeekFwdDump( nSize /*+ (nSize & 0x01)*/, (Settings.nVerbosity >= 5 ? htitmp : 0) ) )
				return CRIFFParser::ERET::ER_EOF;
			break;
		case FCC('slnt'): // Silence Chunk 
			if ( !RIFFDumpWaveSlntChunk( hti, nSize ) )
				return CRIFFParser::ERET::ER_EOF;
			break; 
		default:
			htitmp = OSNodeCreate( hti, GetReadPos() - RIFF_CHUNKHEADERSIZE, "", fcc, nSize + RIFF_CHUNKHEADERSIZE );
			OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_WARNING, "Unexpected Token!" );
			if ( !ReadSeekFwdDump( nSize /*+ (nSize & 0x01)*/, htitmp ) )
				return CRIFFParser::ERET::ER_EOF;
			m_nJunkSize += nSize + RIFF_CHUNKHEADERSIZE;
			break;
		}
	}
	if ( nParentSize > 0 ) {
		hti = OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Chunk Size mismatch!" );
		if ( !Settings.bForceChunkSize && !ReadSeekFwdDump( nParentSize, hti ) )
			return CRIFFParser::ERET::ER_EOF;
	}
	return CRIFFParser::ERET::ER_OK;
}


CRIFFParser::ERET CRIFFSpecParser::RIFFReadAiffChunk( int hti, DWORD nParentSize, WORD nSegmentCount )
{
FOURCC fcc;
DWORD nSize;
int htitmp;
DWORD nBadTokens = 0; // consecutive garbage tokens (no alphanumeric FourCC) while resyncing, reported as one alert
QWORD nBadBytes = 0;
const auto FlushBadTokens = [&]() {
	if ( nBadTokens > 1 )
		OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_WARNING, "Resync: " + ToString( nBadTokens ) + " unexpected Tokens, " + ToString( nBadBytes ) + " Bytes skipped!" );
	nBadTokens = 0;
	nBadBytes = 0;
};
	
	while ( nParentSize >= RIFF_CHUNKHEADERSIZE ) {
		if ( GetReadTotalBytes() >= GetReadFileSize() ) {
			FlushBadTokens();
			return CRIFFParser::ERET::ER_EOF;
		}
		if ( !ReadTypeSize( fcc, nSize, hti ) ) {
			FlushBadTokens();
			return CRIFFParser::ERET::ER_EOF;
		}
		if ( nBadTokens > 0 && ISFCC_ALNUM( fcc ) )
			FlushBadTokens();
		if ( nSize > nParentSize - RIFF_CHUNKHEADERSIZE || Aligned( nSize ) > nParentSize - RIFF_CHUNKHEADERSIZE ) { // nParentSize >= 8, no wrap for nSize near 0xFFFFFFFF
			OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Token Size greater Chunk Size!" );
			if ( !Settings.bForceChunkSize || nSize > 0xFFFFFFF0 ) // forced size must not wrap
				nSize = nParentSize - RIFF_CHUNKHEADERSIZE;
			else 
				nParentSize = Aligned( nSize ) + RIFF_CHUNKHEADERSIZE;
		} 
		nParentSize -= std::min<DWORD>( nParentSize, Aligned( nSize ) + RIFF_CHUNKHEADERSIZE );

		switch ( fcc ) {
		case FCC('FORM'): // IFF 
			if ( RIFFReadRiffChunk( hti, nSize, fcc, nSegmentCount ) == CRIFFParser::ERET::ER_EOF ) // Recursion!!!
				return CRIFFParser::ERET::ER_EOF;
			break; 
		case FCC('PROP'): // IFF 
		case FCC('CAT '): // IFF 
		case FCC('LIST'): {
			FOURCC lfcc = fcc;
			if ( nSize < 4 /*fcc*/ ) {
				htitmp = OSNodeCreate( hti, GetReadPos() - RIFF_CHUNKHEADERSIZE, "", lfcc, nSize + RIFF_CHUNKHEADERSIZE );
				OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_ERROR, "Token Size too small!" );
				if ( nSize > 0 && !ReadSeekFwdDump( Aligned( nSize ), htitmp ) )
					return CRIFFParser::ERET::ER_EOF;
				break;
			}
			nSize -= 4 /*fcc*/;
			if ( !ReadType( fcc, hti ) ) 
				return CRIFFParser::ERET::ER_EOF;

			htitmp = OSNodeCreate( hti, GetReadPos() - 12, "IFF List", lfcc, nSize + 12, fcc );
			if ( RIFFReadGenericChunk( htitmp, nSize, nSegmentCount ) == CRIFFParser::ERET::ER_EOF ) // Recursion!!!
				return CRIFFParser::ERET::ER_EOF;
//			if ( !ReadAlign( nSize ) ) ???
//				return CRIFFParser::ERET::ER_EOF;
			break; }
		case FCC('COMM'): 
			if ( !RIFFDumpAiffCommChunk( hti, nSize ) )
				return CRIFFParser::ERET::ER_EOF;
			break; 
		case FCC('SSND'): 
			if ( !RIFFDumpAiffSsndChunk( hti, nSize ) )
				return CRIFFParser::ERET::ER_EOF;
			break; 
		case FCC('VHDR'): 
			htitmp = OSNodeCreate( hti, GetReadPos() - RIFF_CHUNKHEADERSIZE, "8SVX Header Chunk", fcc, nSize + RIFF_CHUNKHEADERSIZE );
			if ( !ReadSeekFwdDump( Aligned( nSize ), htitmp ) ) 
				return CRIFFParser::ERET::ER_EOF;
			break; 
		case FCC('BODY'): 
			htitmp = OSNodeCreate( hti, GetReadPos() - RIFF_CHUNKHEADERSIZE, "8SVX Body Chunk", fcc, nSize + RIFF_CHUNKHEADERSIZE );
			if ( !ReadSeekFwdDump( Aligned( nSize ), htitmp ) ) 
				return CRIFFParser::ERET::ER_EOF;
			break; 
		case FCC('MARK'):  
			if ( !RIFFDumpAiffMarkChunk( hti, nSize ) )
				return CRIFFParser::ERET::ER_EOF;
			break; 
		case FCC('INST'): 
			if ( !RIFFDumpAiffInstChunk( hti, nSize ) )
				return CRIFFParser::ERET::ER_EOF;
			break; 
		case FCC('MIDI'): 
			htitmp = OSNodeCreate( hti, GetReadPos() - RIFF_CHUNKHEADERSIZE, "AIFF Midi Data Chunk", fcc, nSize + RIFF_CHUNKHEADERSIZE );
			if ( !ReadSeekFwdDump( Aligned( nSize ), htitmp ) ) 
				return CRIFFParser::ERET::ER_EOF;
			break; 
		case FCC('AESD'):  
			htitmp = OSNodeCreate( hti, GetReadPos() - RIFF_CHUNKHEADERSIZE, "AIFF Audio Recording Chunk", fcc, nSize + 12 );
			if ( !ReadSeekFwdDump( Aligned( nSize ), htitmp ) ) 
				return CRIFFParser::ERET::ER_EOF;
			break; 
		case FCC('CHAN'): 
			htitmp = OSNodeCreate( hti, GetReadPos() - RIFF_CHUNKHEADERSIZE, "AIFF Channel Chunk", fcc, nSize + RIFF_CHUNKHEADERSIZE );
			if ( !ReadSeekFwdDump( Aligned( nSize ), htitmp ) )
				return CRIFFParser::ERET::ER_EOF;
			break; 
		case FCC('COMT'): 
			htitmp = OSNodeCreate( hti, GetReadPos() - RIFF_CHUNKHEADERSIZE, "AIFF Comment Chunk", fcc, nSize + RIFF_CHUNKHEADERSIZE );
			if ( !ReadSeekFwdDump( Aligned( nSize ), htitmp ) )
				return CRIFFParser::ERET::ER_EOF;
			break; 
		case FCC('APPL'): 
			if ( !RIFFDumpAiffApplChunk( hti, nSize ) )
				return CRIFFParser::ERET::ER_EOF;
			break; 
		case FCC('FVER'): 
			if ( nSize >= 4 ) {
				BYTE b[4];
				if ( PeekData( GetReadPos(), b, sizeof( b ) ) ) {
					m_a.bFver = true;
					if ( RdDW( b, true ) != 0xA2805140 )
						IssueAdd( "Unknown AIFC 'FVER' version, 0xA2805140 expected", CIOService::EPRIORITY::EP_WARNING, "FileVersion 0x" + ToHexString( RdDW( b, true ) ) );
				}
			}
			if ( !RIFFDumpAiffFverChunk( hti, nSize ) )
				return CRIFFParser::ERET::ER_EOF;
			break; 
		case FCC('NAME'): 
			if ( !DumpGenericMBCSTextChunk( hti, nSize, FCC('NAME'), "AIFF Name Chunk" ) )
				return CRIFFParser::ERET::ER_EOF;
			break; 
		case FCC('AUTH'): 
			if ( !DumpGenericMBCSTextChunk( hti, nSize, FCC('AUTH'), "AIFF Author Chunk" ) )
				return CRIFFParser::ERET::ER_EOF;
			break; 
		case FCC('(c) '): 
			if ( !DumpGenericMBCSTextChunk( hti, nSize, FCC('(c) '), "AIFF Copyright Chunk" ) )
				return CRIFFParser::ERET::ER_EOF;
			break; 
		case FCC('ANNO'): 
			if ( !DumpGenericMBCSTextChunk( hti, nSize, FCC('ANNO'), "AIFF Annotation Chunk" ) )
				return CRIFFParser::ERET::ER_EOF;
			break; 
		default:
			switch ( RIFFReadWaveExtChunks( hti, nSize, fcc ) ) { // ID3, PEAK and other chunks shared with WAVE
			case CRIFFParser::ERET::ER_OK:
				break;
			case CRIFFParser::ERET::ER_EOF:
				return CRIFFParser::ERET::ER_EOF;
			default:
				switch( RIFFReadHandleCommonChunks( hti, nSize, fcc ) ) {
				case CRIFFParser::ERET::ER_OK:
					break;
				case CRIFFParser::ERET::ER_EOF:
					return CRIFFParser::ERET::ER_EOF;
				default:
					if ( nBadTokens > 0 && !ISFCC_ALNUM( fcc ) ) { // garbage continues, counted only
						++nBadTokens;
						nBadBytes += (QWORD)Aligned( nSize ) + RIFF_CHUNKHEADERSIZE;
						m_nJunkSize += nSize + RIFF_CHUNKHEADERSIZE;
						if ( !ReadSeekFwdDump( Aligned( nSize ) ) ) {
							FlushBadTokens();
							return CRIFFParser::ERET::ER_EOF;
						}
						break;
					}
					htitmp = OSNodeCreate( hti, GetReadPos() - RIFF_CHUNKHEADERSIZE, "", fcc, nSize + 12 );
					OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_WARNING, "Unexpected Token!" );
					if ( !ISFCC_ALNUM( fcc ) ) { // garbage: following garbage tokens are aggregated
						nBadTokens = 1;
						nBadBytes = (QWORD)Aligned( nSize ) + RIFF_CHUNKHEADERSIZE;
					}
					if ( !ReadSeekFwdDump( Aligned( nSize ), htitmp ) )
						return CRIFFParser::ERET::ER_EOF;
					m_nJunkSize += nSize + RIFF_CHUNKHEADERSIZE;
				}
				break;
			}
			break;
		}
	}		
	FlushBadTokens();
	if ( nParentSize > 0 ) {
		hti = OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Chunk Size mismatch!" );
		if ( !Settings.bForceChunkSize && !ReadSeekFwdDump( nParentSize, hti ) )
			return CRIFFParser::ERET::ER_EOF;
	}
	return CRIFFParser::ERET::ER_OK;
}



bool CRIFFSpecParser::RIFFDumpWavePlstChunk( int hti, DWORD nSize )
{
#if 0
	struct RIFFWavePlstChunk { // PlaylistChunk
		DWORD dwSegments;
  		struct Segment {
			DWORD dwIdentifier;
			DWORD dwLength;
			DWORD dwRepeats;
		} Segments[];
	};
#endif
	static constexpr DDEF ddef = {
		5, "WAVE Playlist Chunk", "'plst'", 4, 0,
		{
			DDEF::DESC::DT_DWORD, 0, 2, "Segments", nullptr, nullptr,
			DDEF::DESC::DT_NODELOOP, -1, 3, "'plst' Entries", nullptr, nullptr,
			DDEF::DESC::DT_DWORD, DDEF::DESC::DTL_HEX, 3, "Identifier", nullptr, nullptr,
			DDEF::DESC::DT_DWORD, 0, 3, "Length", nullptr, nullptr,
			DDEF::DESC::DT_DWORD, 0, 3, "Repeats", nullptr, nullptr,
			//		DDEF::DESC::DT_LOOPEND, 0, 0, "", nullptr, nullptr,
		}
	};
	return (Dump( hti, RIFF_CHUNKHEADERSIZE, nSize + RIFF_CHUNKHEADERSIZE, &ddef ) == nSize);
}

bool CRIFFSpecParser::RIFFDumpWaveSmplChunk( int hti, DWORD nSize )
{
#if 0
	struct RIFFWaveSmplChunk { // SamplerChunk
		DWORD dwManufacturer;
		DWORD dwProduct;
		DWORD dwSamplePeriod;
		DWORD dwMIDIUnityNote;
		DWORD dwMIDIPitchFraction;
		DWORD dwSMPTEFormat;
		DWORD dwSMPTEOffset;
		DWORD cSampleLoops;
		DWORD cbSamplerData;
		struct SampleLoop {
			DWORD dwIdentifier;
			DWORD dwType;
			enum {
				SAMPLELOOP_TYPE_FORWARD = 0, // Loop forward (normal) 
				SAMPLELOOP_TYPE_ALTERNATING = 1, // Alternating loop (forward/backward) 
				SAMPLELOOP_TYPE_BACKWARD = 2 // Loop backward 
			};
			DWORD dwStart;
			DWORD dwEnd;
			DWORD dwFraction;
			DWORD dwPlayCount;
		} Loops[];
		BYTE Data[];
	};
#endif
	static constexpr DDEFV ddefv1 = {
		3, DDEFV::VDT_INFIX,
		{0, "Foward", DDEFV::DESC::VDTV_VALUE,
		1, "Alternating", DDEFV::DESC::VDTV_VALUE,
		2, "Backward", DDEFV::DESC::VDTV_VALUE,}
	};
	static constexpr DDEF ddef = {
		18, "WAVE Sampler Chunk", "'smpl'", 36, 0,
		{ 
			DDEF::DESC::DT_DWORD, DDEF::DESC::DTL_HEX, 2, "Manufacturer (www.midi.org)", nullptr, nullptr, // http://www.midi.org/about-mma/mfr_id.shtml
			DDEF::DESC::DT_DWORD, DDEF::DESC::DTL_HEX, 3, "Product", nullptr, nullptr,
			DDEF::DESC::DT_DWORD, 0, 4, "SamplePeriod", nullptr, nullptr,
			DDEF::DESC::DT_DWORD, 0, 3, "MIDIUnityNote", nullptr, nullptr,
			DDEF::DESC::DT_DWORD, 0, 3, "MIDIPitchFraction", nullptr, nullptr,
			DDEF::DESC::DT_DWORD, 0, 3, "SMPTEFormat", nullptr, nullptr,
			DDEF::DESC::DT_DWORD, 0, 3, "SMPTEOffset", nullptr, nullptr,
			DDEF::DESC::DT_DWORD, 0, 3, "SampleLoops", nullptr, nullptr,
			DDEF::DESC::DT_DWORD, 0, 3, "SamplerData", nullptr, nullptr,
			DDEF::DESC::DT_NODELOOP, -2, 3, "'smpl' Entries", nullptr, nullptr,
			DDEF::DESC::DT_DWORD, DDEF::DESC::DTL_HEX, 3, "Identifier", nullptr, nullptr,
			DDEF::DESC::DT_DWORD, 0, 3, "Type", &ddefv1, nullptr,
			DDEF::DESC::DT_DWORD, 0, 3, "Start", nullptr, nullptr,
			DDEF::DESC::DT_DWORD, 0, 3, "End", nullptr, nullptr,
			DDEF::DESC::DT_DWORD, 0, 3, "Fraction", nullptr, nullptr,
			DDEF::DESC::DT_DWORD, 0, 3, "PlayCount", nullptr, nullptr,
			DDEF::DESC::DT_LOOPEND, 0, 0, "", nullptr, nullptr,
			DDEF::DESC::DT_BYTES, -9, 3, "Data", nullptr, nullptr,
		}
	};
	return (Dump( hti, RIFF_CHUNKHEADERSIZE, nSize + RIFF_CHUNKHEADERSIZE, &ddef ) == nSize);
}

bool CRIFFSpecParser::RIFFDumpWaveInstChunk( int hti, DWORD nSize )
{
#if 0
	struct RIFFWaveInstChunk { // InstrumentChunk
		BYTE UnshiftedNote;
		char FineTune;
		char Gain;
		BYTE LowNote;
		BYTE HighNote;
		BYTE LowVelocity;
		BYTE HighVelocity;
	};
#endif
	static constexpr DDEF ddef = {
		8, "WAVE Instrument Chunk", "'inst'", 7, 7,
		{
			DDEF::DESC::DT_BYTE, 0, 2, "UnshiftedNote", nullptr, nullptr,
			DDEF::DESC::DT_BYTE, 0, 2, "FineTune", nullptr, nullptr, // TODO signed
			DDEF::DESC::DT_BYTE, 0, 2, "Gain", nullptr, nullptr, // TODO signed
			DDEF::DESC::DT_BYTE, 0, 2, "LowNote", nullptr, nullptr,
			DDEF::DESC::DT_BYTE, 0, 2, "HighNote", nullptr, nullptr,
			DDEF::DESC::DT_BYTE, 0, 2, "LowVelocity", nullptr, nullptr,
			DDEF::DESC::DT_BYTE, 0, 2, "HighVelocity", nullptr, nullptr,
		}
	};
	return (Dump( hti, RIFF_CHUNKHEADERSIZE, nSize + RIFF_CHUNKHEADERSIZE, &ddef ) == nSize);
}

bool CRIFFSpecParser::RIFFDumpWaveCue_Chunk( int hti, DWORD nSize ) 
{
#if 0
	struct RIFFWaveCue_Chunk { // CueChunk
		DWORD dwCuePoints;
		struct CuePoint {
			DWORD dwIdentifier;
			DWORD dwPosition;
			FOURCC fccChunk;
			DWORD dwChunkStart;
			DWORD dwBlockStart;
			DWORD dwSampleOffset;
		} points[];
	};
#endif
	static constexpr DDEF ddef = {
		8, "WAVE Cue Chunk", "'cue '", 4, 0,
		{
			DDEF::DESC::DT_DWORD, 0, 3, "CuePoints", nullptr, nullptr,
			DDEF::DESC::DT_NODELOOP, -1, 3, "'cue ' Entries", nullptr, nullptr,
			DDEF::DESC::DT_DWORD, DDEF::DESC::DTL_HEX, 3, "Identifier", nullptr, nullptr,
			DDEF::DESC::DT_DWORD, 0, 3, "Position", nullptr, nullptr,
			DDEF::DESC::DT_FCC, DDEF::DESC::DTL_HEX, 3, "fccChunk", nullptr, nullptr,
			DDEF::DESC::DT_DWORD, 0, 3, "ChunkStart", nullptr, nullptr,
			DDEF::DESC::DT_DWORD, 0, 3, "BlockStart", nullptr, nullptr,
			DDEF::DESC::DT_DWORD, 0, 3, "SampleOffset", nullptr, nullptr,
			//		DDEF::DESC::DT_LOOPEND, 0, 0, "", nullptr, nullptr,
		}
	};
	return (Dump( hti, RIFF_CHUNKHEADERSIZE, nSize + RIFF_CHUNKHEADERSIZE, &ddef ) == nSize);
}

bool CRIFFSpecParser::RIFFDumpWaveLtxtChunk( int hti, DWORD nSize )
{
#if 0
	struct RIFFWaveLtxtChunk { // LabelTextChunk
		DWORD dwIdentifier;
		DWORD dwSampleLength;
		DWORD dwPurpose;
		WORD wCountry;
		WORD wLanguage;
		WORD wDialect;
		WORD wCodePage;
		char dwText[];
	};
#endif
	static constexpr DDEF ddef = {
		8, "WAVE LabelText Chunk", "'ltxt'", 20, 0, // the text (incl. its terminator) may be missing
		{
			DDEF::DESC::DT_DWORD, DDEF::DESC::DTL_HEX, 3, "Identifier", nullptr, nullptr,
			DDEF::DESC::DT_DWORD, 0, 3, "SampleLength", nullptr, nullptr,
			DDEF::DESC::DT_FCC, DDEF::DESC::DTL_HEX, 3, "Purpose", nullptr, nullptr,
			DDEF::DESC::DT_WORD, 0, 3, "Country", nullptr, nullptr,
			DDEF::DESC::DT_WORD, 0, 3, "Language", nullptr, nullptr,
			DDEF::DESC::DT_WORD, 0, 3, "Dialect", nullptr, nullptr,
			DDEF::DESC::DT_WORD, 0, 3, "CodePage", nullptr, nullptr,
			DDEF::DESC::DT_MBCSSTRING, 0, 3, "Text", nullptr, nullptr,
		}
	};
	return (Dump( hti, RIFF_CHUNKHEADERSIZE, nSize + RIFF_CHUNKHEADERSIZE, &ddef ) == nSize);
}

bool CRIFFSpecParser::RIFFDumpWaveLablChunk( int hti, DWORD nSize ) 
{
#if 0
	struct RIFFWaveLablNoteChunks { // LabelNoteChunk
	DWORD dwIdentifier;
	char dwText[];
	};
#endif
	static constexpr DDEF ddef = {
		2, "WAVE Label Chunk", "'labl'", 5, 0,
		{
			DDEF::DESC::DT_DWORD, DDEF::DESC::DTL_HEX, 3, "Identifier", nullptr, nullptr,
			DDEF::DESC::DT_MBCSSTRING, 0, 3, "Text", nullptr, nullptr,
		}
	};
	return (Dump( hti, RIFF_CHUNKHEADERSIZE, nSize + RIFF_CHUNKHEADERSIZE, &ddef ) == nSize);
}

bool CRIFFSpecParser::RIFFDumpAiffFverChunk( int hti, DWORD nSize ) 
{
	static constexpr DDEFV ddefv1 = {
		1, DDEFV::VDT_INFIX,
		{0xa2805140, "Standard", DDEFV::DESC::VDTV_VALUE,}
	};
	static constexpr DDEF ddef = {
		1, "AIFC File Version Chunk", "'FVER'", 4, 4,
		{
			DDEF::DESC::DT_DWORD, DDEF::DESC::DTL_HEX, 3, "FileVersion", &ddefv1, nullptr,
		}
	};
	return (Dump( hti, RIFF_CHUNKHEADERSIZE, nSize + RIFF_CHUNKHEADERSIZE, &ddef ) == nSize);
}

bool CRIFFSpecParser::RIFFDumpAiffApplChunk( int hti, DWORD nSize ) 
{
	static constexpr DDEF ddef = {
		1, "AIFF Application Specific Chunk", "'APPL'", 4, 4,
		{
			DDEF::DESC::DT_FCC, DDEF::DESC::DTL_HEX, 3, "ApplicationSignature", nullptr, nullptr,
		}
	};
	return (Dump( hti, RIFF_CHUNKHEADERSIZE, nSize + RIFF_CHUNKHEADERSIZE, &ddef ) == nSize);
}

bool CRIFFSpecParser::RIFFDumpWaveSlntChunk( int hti, DWORD nSize ) 
{
	static constexpr DDEF ddef = {
		1, "WAVE Silence Chunk", "'slnt'", 4, 0,
		{
			DDEF::DESC::DT_DWORD, 0, 3, "Samples", nullptr, nullptr,
		}
	};
	return (Dump( hti, RIFF_CHUNKHEADERSIZE, nSize + RIFF_CHUNKHEADERSIZE, &ddef ) == nSize);
}

bool CRIFFSpecParser::RIFFDumpWaveFactChunk( int hti, DWORD nSize ) 
{
	static constexpr DDEF ddef = {
		1, "WAVE Fact Chunk", "'fact'", 4, 4,
		{
			DDEF::DESC::DT_DWORD, 0, 3, "SampleLength", nullptr, nullptr,
		}
	};
	return (Dump( hti, RIFF_CHUNKHEADERSIZE, nSize + RIFF_CHUNKHEADERSIZE, &ddef ) == nSize);
}

bool CRIFFSpecParser::RIFFDumpWaveNoteChunk( int hti, DWORD nSize ) 
{
#if 0
	struct RIFFWaveLablNoteChunks { // LabelNoteChunk
	DWORD dwIdentifier;
	char dwText[];
	};
#endif
	static constexpr DDEF ddef = {
		2, "WAVE Note Chunk", "'note'", 5, 0,
		{
			DDEF::DESC::DT_DWORD, DDEF::DESC::DTL_HEX, 3, "Identifier", nullptr, nullptr,
			DDEF::DESC::DT_MBCSSTRING, 0, 3, "Text", nullptr, nullptr,
		}
	};
	return (Dump( hti, RIFF_CHUNKHEADERSIZE, nSize + RIFF_CHUNKHEADERSIZE, &ddef ) == nSize);
}

bool CRIFFSpecParser::RIFFDumpWaveWsmpChunk( int hti, DWORD nSize ) 
{
#if 0
	struct RIFFWaveWsmpChunk { // WSMPLChunk, http://safariexamples.informit.com/0672325969/DirectX%20SDK/Include/dls1.h
		DWORD cbSize;
		WORD usUnityNote; /* MIDI Unity Playback Note */ 
		SHORT sFineTune; /* Fine Tune in log tuning */ 
		LONG lAttenuation; /* Overall Attenuation to be applied to data */ 
		DWORD fulOptions; /* Flag options */ 
		enum {
			F_WSMP_NO_TRUNCATION = 0x0001l, 
			F_WSMP_NO_COMPRESSION = 0x0002l 
		};
		DWORD cSampleLoops; /* Count of Sample loops, 0 loops is one shot */ 
		struct WLOOP {
			DWORD cbSize;
			DWORD ulType;              /* Loop Type */
			enum {
				WLOOP_TYPE_FORWARD = 0 // Not more...
			};
			DWORD ulStart;             /* Start of loop in samples */
			DWORD ulLength;            /* Length of loop in samples */
		} Loops[];
	}; 

#endif
	static constexpr DDEFV ddefv1 = {
		2, DDEFV::VDT_INFIX,
		{1, "No Truncation", DDEFV::DESC::VDTV_VALUE,
		2, "No Compression", DDEFV::DESC::VDTV_VALUE,}
	};
	static constexpr DDEFV ddefv2 = {
		1, DDEFV::VDT_INFIX,
		{0, "Forward", DDEFV::DESC::VDTV_VALUE,}
	};
	static constexpr DDEF ddef = {
		11, "WAVE WSMPL Chunk", "'wsmp'", 20, 0,
		{
			DDEF::DESC::DT_DWORD, 0, 4, "Size", nullptr, nullptr,
			DDEF::DESC::DT_WORD, 0, 3, "UnityNote", nullptr, nullptr,
			DDEF::DESC::DT_SHORT, 0, 3, "FineTune", nullptr, nullptr,
			DDEF::DESC::DT_LONG, 0, 3, "Attenuation", nullptr, nullptr,
			DDEF::DESC::DT_DWORD, 0, 3, "Options", &ddefv1, nullptr,
			DDEF::DESC::DT_DWORD, 0, 3, "SampleLoops", nullptr, nullptr,
			DDEF::DESC::DT_NODELOOP, -2, 3, "'wsmp' Entries", nullptr, nullptr,
			DDEF::DESC::DT_DWORD, 0, 3, "Size", nullptr, nullptr,
			DDEF::DESC::DT_DWORD, 0, 3, "Type", &ddefv2, nullptr,
			DDEF::DESC::DT_DWORD, 0, 3, "Start", nullptr, nullptr,
			DDEF::DESC::DT_DWORD, 0, 3, "Length", nullptr, nullptr,
			//		DDEF::DESC::DT_LOOPEND, 0, 0, "", nullptr, nullptr,
		}
	};
	return (Dump( hti, RIFF_CHUNKHEADERSIZE, nSize + RIFF_CHUNKHEADERSIZE, &ddef ) == nSize);
}

bool CRIFFSpecParser::RIFFDumpWaveFileChunk( int hti, DWORD nSize ) 
{
#if 0
	struct RIFFWaveFileChunk { // FileChunk
		DWORD dwIdentifier;
		DWORD dwMedType;
		BYTE fileData[];
	};
#endif
	static constexpr DDEF ddef = {
		3, "WAVE File Chunk", "'file'", 8, 0,
		{
			DDEF::DESC::DT_DWORD, DDEF::DESC::DTL_HEX, 3, "Identifier", nullptr, nullptr,
			DDEF::DESC::DT_FCC, DDEF::DESC::DTL_HEX, 3, "MedType", nullptr, nullptr,
			DDEF::DESC::DT_BYTES, 0, 3, "FileData", nullptr, nullptr,
		}
	};
	return (Dump( hti, RIFF_CHUNKHEADERSIZE, nSize + RIFF_CHUNKHEADERSIZE, &ddef ) == nSize);
}

bool CRIFFSpecParser::RIFFDumpWaveMarkChunk( int hti, DWORD nSize )
{
#if 0
	struct RIFFWaveMarkChunk { // MarkerChunk
		WORD  numMarkers;
		struct Marker {
			WORD id;
			DWORD  position;
			BYTE length; // Ein Pascal-String, so ein Schwachsinn??? 
			char markerName[1]; // padded to even length
		} Markers[1]; // size unknown
	};
#endif
	static constexpr DDEF ddef = {
		6, "WAVE Marker Chunk", "'mark'", 2, 0,
		{
			DDEF::DESC::DT_WORD, 0, 3, "NumMarkers", nullptr, nullptr,
			DDEF::DESC::DT_NODELOOP, -1, 3, "'mark' Entries", nullptr, nullptr,
			DDEF::DESC::DT_WORD, DDEF::DESC::DTL_HEX, 3, "Id", nullptr, nullptr,
			DDEF::DESC::DT_DWORD, 0, 3, "Position", nullptr, nullptr,
			DDEF::DESC::DT_BYTE, 0, 4, "MarkerNameLength", nullptr, nullptr,
			DDEF::DESC::DT_MBCSSTRING, -1, 3, "MarkerName", nullptr, nullptr,
			//		DDEF::DESC::DT_LOOPEND, 0, 0, "", nullptr, nullptr,
		}
	};
	return (Dump( hti, RIFF_CHUNKHEADERSIZE, nSize + RIFF_CHUNKHEADERSIZE, &ddef ) == nSize);
}

bool CRIFFSpecParser::RIFFDumpWaveWavhChunk( int hti, DWORD nSize )
{
#if 0
	typedef LONGLONG REFERENCE_TIME;
	struct DMUS_IO_WAVE_HEADER {
		REFERENCE_TIME rtReadAhead;
		DWORD     dwFlags;
		enum {
			DMUS_WAVEF_NOPREROLL = 0, // Preroll data is not downloaded with the wave. 
			DMUS_WAVEF_STREAMING = 1 // The wave is streamed.
		};
	};
#endif
	static constexpr DDEFV ddefv1 = {
		2, DDEFV::VDT_INFIX,
		{0, "DMUS_WAVEF_NOPREROLL", DDEFV::DESC::VDTV_VALUE,
		1, "DMUS_WAVEF_STREAMING", DDEFV::DESC::VDTV_VALUE,}
	};
	static constexpr DDEF ddef = {
		2, "WAVE DirectMusic Header", "'wavh'", 12, 12,
		{
			DDEF::DESC::DT_QWORD, 0, 3, "ReadAhead", nullptr, nullptr,
			DDEF::DESC::DT_DWORD, 0, 3, "Flags", &ddefv1, nullptr,
		}
	};
	return (Dump( hti, RIFF_CHUNKHEADERSIZE, nSize + RIFF_CHUNKHEADERSIZE, &ddef ) == nSize);
}

bool CRIFFSpecParser::RIFFDumpWaveBextChunk( int hti, DWORD nSize ) 
{
#if 0
	struct RIFFWaveBextChunk { // EBU BEXT Chunk
		char Description[256]; /* ASCII : «Description of the sound sequence»*/
		char Originator[32]; /* ASCII : «Name of the originator»*/
		char OriginatorReference[32]; /* ASCII : «Reference of the originator»*/
		char OriginationDate[10]; /* ASCII : «yyyy:mm:dd» */
		char OriginationTime[8]; /* ASCII : «hh:mm:ss» */
		DWORD TimeReferenceLow; /*First sample count since midnight, low word */
		DWORD TimeReferenceHigh; /*First sample count since midnight, high word */
		WORD Version; /* Version of the BWF; unsigned binary number */
		char Reserved[254] ; /* Reserved for future use, set to “nullptr” */
		char CodingHistory[]; /* ASCII : « History coding » */
	};
#endif
	// EBU Tech 3285 v2: UMID (v1+), loudness values (v2+) and Reserved[180] replace the former Reserved[254], fixed part is 602 bytes
	static constexpr DDEF ddef = {
		16, nullptr, "'bext'", 602, 0,
		{
			DDEF::DESC::DT_MBCSSTRING, 256, 3, "Description", nullptr, nullptr,
			DDEF::DESC::DT_MBCSSTRING, 32, 3, "Originator", nullptr, nullptr,
			DDEF::DESC::DT_MBCSSTRING, 32, 3, "OriginatorReference", nullptr, nullptr,
			DDEF::DESC::DT_MBCSSTRING, 10, 3, "OriginationDate", nullptr, nullptr,
			DDEF::DESC::DT_MBCSSTRING, 8, 3, "OriginationTime", nullptr, nullptr,
			DDEF::DESC::DT_DWORD, 0, 3, "TimeReferenceLow", nullptr, nullptr,
			DDEF::DESC::DT_DWORD, 0, 3, "TimeReferenceHigh", nullptr, nullptr,
			DDEF::DESC::DT_WORD, 0, 3, "Version", nullptr, nullptr,
			DDEF::DESC::DT_BYTES, 64, 3, "UMID (SMPTE 330M)", nullptr, nullptr,
			DDEF::DESC::DT_SHORT, 0, 4, "LoudnessValue", nullptr, nullptr,
			DDEF::DESC::DT_SHORT, 0, 4, "LoudnessRange", nullptr, nullptr,
			DDEF::DESC::DT_SHORT, 0, 4, "MaxTruePeakLevel", nullptr, nullptr,
			DDEF::DESC::DT_SHORT, 0, 4, "MaxMomentaryLoudness", nullptr, nullptr,
			DDEF::DESC::DT_SHORT, 0, 4, "MaxShortTermLoudness", nullptr, nullptr,
			DDEF::DESC::DT_BYTES, 180, 4, "Reserved", nullptr, nullptr,
			DDEF::DESC::DT_END, 0, 4, "", nullptr, nullptr,
		}
	};
	int htitmp = OSNodeCreate( hti, GetReadPos() - RIFF_CHUNKHEADERSIZE, "WAVE EBU BWF Chunk", FCC('bext'), nSize + RIFF_CHUNKHEADERSIZE );
	std::vector<BYTE> v;
	if ( !ReadChunkData( htitmp, nSize, v ) )
		return false;
	if ( v.size() == nSize ) {
		const BYTE* p = v.data();
		if ( nSize < 602 ) {
			OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_ERROR, "Unknown Token Size<!" );
			if ( nSize > 0 )
				DumpBytes( p, std::min<DWORD>( nSize, Settings.nDumpJunkCount ), htitmp );
		} else {
			Dump( htitmp, 602, p, 602, 602, &ddef );
			const WORD nVersion = RdW( p + 346, false );
			if ( nVersion >= 2 ) { // loudness values in 1/100, 0x7FFF: not set
				static constexpr const char* sNames[5] = { "Integrated Loudness", "Loudness Range", "Max True Peak Level", "Max Momentary Loudness", "Max Short-Term Loudness" };
				static constexpr const char* sUnits[5] = { " LUFS", " LU", " dBTP", " LUFS", " LUFS" };
				for ( DWORD i = 0; i < 5; ++i ) {
					const short n = (short)RdW( p + 412 + i * 2, false );
					OSNodeCreateValue( htitmp, 3, std::string( sNames[i] ) + ": " + (n == 0x7FFF ? std::string( "not set" ) : Fixed2( n / 100.0 ) + sUnits[i]) );
				}
			}
			if ( nSize > 602 && Settings.nVerbosity >= 3 ) {
				CID3Parser id3( io );
				id3.ShowMultilineText( htitmp, "CodingHistory", CID3Parser::StringFromLatin1( p + 602, nSize - 602 ), (Settings.nVerbosity >= 4 ? (size_t)-1 : 2000) );
			}
		}
	}
	DWORD n = nSize;
	return ReadAlign( n );
}

bool CRIFFSpecParser::RIFFDumpWaveCartChunk( int hti, DWORD nSize ) 
{
#if 0
	struct RIFFWaveCartChunk { // EBU CART Extension http://www.cartchunk.org
		char Version[4]; // Version of the data structure
		char Title[64]; // ASCII title of cart audio sequence
		char Artist[64]; // ASCII artist or creator name
		char CutID[64]; // ASCII cut number identification
		char ClientID[64]; // ASCII client identification
		char Category[64]; // ASCII Category ID, PSA, NEWS, etc
		char Classification[64]; // ASCII Classification or auxiliary key
		char OutCue[64]; // ASCII out cue text
		char StartDate[10]; // ASCII YYYY-MM-DD
		char StartTime[8]; // ASCII hh:mm:ss
		char EndDate[10]; // ASCII YYYY-MM-DD
		char EndTime[8]; // ASCII hh:mm:ss
		char ProducerAppID[64]; // Name of vendor or application
		char ProducerAppVersion[64]; // Version of producer application
		char UserDef[64]; // User defined text
		DWORD dwLevelReference; // Sample value for 0 dB reference
		struct CART_TIMER // Post timer storage unit
		{
			FOURCC dwUsage; // FOURCC timer usage ID
			DWORD dwValue; // timer value in samples from head
		} PostTimer[8]; // 8 time markers after head
		char Reserved[276]; // Reserved for future expansion
		char URL[1024]; // Uniform resource locator
		char TagText[]; // Free form text for scripts or tags
	};
#endif
	static constexpr DDEF ddef = {
		24, "WAVE EBU Cart Information Chunk", "'cart'", 2112, 0,
		{DDEF::DESC::DT_WORD, 0, 3, "VersionMajor", nullptr, nullptr,
		DDEF::DESC::DT_WORD, 0, 3, "VersionMinor", nullptr, nullptr,
		DDEF::DESC::DT_MBCSSTRING, 64, 3, "Title", nullptr, nullptr,
		DDEF::DESC::DT_MBCSSTRING, 64, 3, "Artist", nullptr, nullptr,
		DDEF::DESC::DT_MBCSSTRING, 64, 3, "Artist", nullptr, nullptr,
		DDEF::DESC::DT_MBCSSTRING, 64, 3, "CutID", nullptr, nullptr,
		DDEF::DESC::DT_MBCSSTRING, 64, 3, "Category", nullptr, nullptr,
		DDEF::DESC::DT_MBCSSTRING, 64, 3, "Classification", nullptr, nullptr,
		DDEF::DESC::DT_MBCSSTRING, 64, 3, "OutCut", nullptr, nullptr,
		DDEF::DESC::DT_MBCSSTRING, 10, 3, "StartDate", nullptr, nullptr,
		DDEF::DESC::DT_MBCSSTRING, 8, 3, "StartTime", nullptr, nullptr,
		DDEF::DESC::DT_MBCSSTRING, 10, 3, "EndDate", nullptr, nullptr,
		DDEF::DESC::DT_MBCSSTRING, 8, 3, "EndTime", nullptr, nullptr,
		DDEF::DESC::DT_MBCSSTRING, 64, 3, "ProducerAppID", nullptr, nullptr,
		DDEF::DESC::DT_MBCSSTRING, 64, 3, "ProducerAppVersion", nullptr, nullptr,
		DDEF::DESC::DT_MBCSSTRING, 64, 3, "UserDef", nullptr, nullptr,
		DDEF::DESC::DT_LONG, 0, 3, "LevelReference", nullptr, nullptr, // signed
		DDEF::DESC::DT_LOOP, 8, 3, "PostTimers", nullptr, nullptr,
		DDEF::DESC::DT_FCC, 0, 3, "Usage", nullptr, nullptr, // unbenutzt, wenn Usage oder Value == 0
		DDEF::DESC::DT_DWORD, 0, 3, "Value", nullptr, nullptr,
		DDEF::DESC::DT_LOOPEND, 0, 3, "", nullptr, nullptr,
		DDEF::DESC::DT_BYTES, 276, 4, "Reserved", nullptr, nullptr,
		DDEF::DESC::DT_MBCSSTRING, 1024, 3, "URL", nullptr, nullptr,
		DDEF::DESC::DT_MBCSSTRING, 0, 3, "TagText", nullptr, nullptr,}
	};
	return (Dump( hti, RIFF_CHUNKHEADERSIZE, nSize + RIFF_CHUNKHEADERSIZE, &ddef ) == nSize);
}

bool CRIFFSpecParser::RIFFDumpAiffCommChunk( int hti, DWORD nSize )
{
	// WORD numChannels, DWORD numSampleFrames, WORD sampleSize, 80 bit extended sampleRate, AIFC: FOURCC compressionType, pstring compressionName
	const int htitmp = OSNodeCreate( hti, GetReadPos() - RIFF_CHUNKHEADERSIZE, "AIFF Common Chunk", FCC('COMM'), nSize + RIFF_CHUNKHEADERSIZE );
	std::vector<BYTE> v;
	if ( !ReadChunkData( htitmp, nSize, v ) )
		return false;
	if ( v.size() == nSize ) {
		const BYTE* p = v.data();
		if ( nSize < 18 ) {
			OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_ERROR, "Unknown Token Size<!" );
			DumpPayload( htitmp, p, nSize );
		} else {
			const WORD nChannels = RdW( p, true ), nBits = RdW( p + 6, true );
			const DWORD nFrames = RdDW( p + 2, true );
			const double fRate = ExtendedToDouble( p + 8 );
			int htiv = OSNodeCreateValue( htitmp, "00 Channels: " + ToString( nChannels ) );
			if ( nChannels == 0 )
				OSNodeCreateAlert( htiv, CIOService::EPRIORITY::EP_ERROR, "Channels must not be 0!" );
			OSNodeCreateValue( htitmp, "02 SampleFrames: " + ToString( nFrames ) );
			htiv = OSNodeCreateValue( htitmp, "06 SampleSize: " + ToString( nBits ) );
			if ( nBits == 0 || nBits > 64 )
				OSNodeCreateAlert( htiv, CIOService::EPRIORITY::EP_WARNING, "Unusual SampleSize!" );
			htiv = OSNodeCreateValue( htitmp, "08 SampleRate: " + FormatRate( fRate ) );
			if ( !std::isfinite( fRate ) || fRate <= 0.0 )
				OSNodeCreateAlert( htiv, CIOService::EPRIORITY::EP_ERROR, "Invalid sample rate!" );
			FOURCC fccComp = 0;
			if ( m_a.bAIFC ) {
				if ( nSize < 22 )
					OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_ERROR, "AIFC 'COMM' chunk without CompressionType!" );
				else {
					memcpy( &fccComp, p + 18, 4 );
					OSNodeCreateValue( htitmp, "18 CompressionType: " + FCCToString( fccComp ) + " " + AIFCCompressionName( fccComp ) );
					if ( nSize > 22 ) {
						const DWORD nLen = p[22];
						OSNodeCreateValue( htitmp, "22 CompressionName: \"" + CID3Parser::StringFromLatin1( p + 23, std::min<DWORD>( nLen, nSize - 23 ) ) + "\"" );
						if ( 23 + nLen > nSize )
							OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_ERROR, "CompressionName exceeds the chunk size!" );
					}
				}
			} else if ( nSize > 18 )
				OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_WARNING, "Additional Data " + ToString( nSize - 18 ) );
			if ( !m_a.bComm ) {
				m_a.bComm = true;
				m_a.nChannels = nChannels;
				m_a.nFrames = nFrames;
				m_a.nBits = nBits;
				m_a.fRate = fRate;
				m_a.fccComp = fccComp;
			} else
				IssueAdd( "Multiple 'COMM' chunks, only the first one is used", CIOService::EPRIORITY::EP_WARNING, "" );
		}
	}
	DWORD n = nSize;
	return ReadAlign( n );
}

bool CRIFFSpecParser::RIFFDumpMidiMthdChunk( int hti, DWORD nSize ) const
{
	hti = OSNodeCreate( hti, GetReadPos() - RIFF_CHUNKHEADERSIZE, "Midi Header", FCC('MThd'), nSize + RIFF_CHUNKHEADERSIZE );
	BYTE* buffer = new BYTE[std::max<DWORD>( nSize, (DWORD)sizeof( RIFFMidiMthdChunk ) )](); // zero-padded if nSize < sizeof( RIFFMidiMthdChunk )
	if ( !ReadBytes( buffer, nSize /*+ (nSize & 0x01)*/, hti ) ) {
		delete[] buffer;
		return false;
	}
	const RIFFMidiMthdChunk* p = reinterpret_cast<const RIFFMidiMthdChunk*>( buffer );

	if ( nSize != sizeof( RIFFMidiMthdChunk ) )
		OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_WARNING, "Unknown Token Size!" );
	std::string s = "00 Format: " + ToString(FlipBytes(&p->Format)); 
	if ( FlipBytes( &p->Format ) == RIFFMidiMthdChunk::MIDI_TYPE_0 )
		s += " Type: 1 Track/16 Midi Channels";
	else if ( FlipBytes( &p->Format ) == RIFFMidiMthdChunk::MIDI_TYPE_1 )
		s += " Type: Simultaneous Multitrack";
	else if ( FlipBytes( &p->Format ) == RIFFMidiMthdChunk::MIDI_TYPE_2 )
		s += " Type: Sequential Multitrack";
	else
		s += " (unknown)";
	OSNodeCreateValue( hti, s );
	s = "02 Tracks: " + ToString( FlipBytes( &p->NumTracks ) );
	int htitmp = OSNodeCreateValue(hti, s);
	if ( FlipBytes( &p->Format ) == RIFFMidiMthdChunk::MIDI_TYPE_0 && FlipBytes( &p->NumTracks ) != 1 )
		OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_ERROR, "Unexpected number of Tracks for TYPE 0 Midi!" );
	if ( p->bDivision[0] >= 0x80 )
		s = "04 Division: " + ToString( (WORD)p->bDivision[0] ) + " frames per second/" + ToString( (WORD)p->bDivision[1] ) + " subframes per frame";
	else 
		s = "04 Division: " + ToString( FlipBytes( &p->wDivision ) ) + " PPQN";
	OSNodeCreateValue( hti, s );
	delete[] buffer;
	return true;
}


// Midi-File ohne Header, ungerade Bytes werden NICHT ausgeglichen
CRIFFParser::ERET CRIFFSpecParser::RIFFReadMidiChunk( int hti, DWORD nParentSize, WORD nSegmentCount )
{
FOURCC fcc;
DWORD nSize;
int htitmp;
	
	while ( nParentSize >= RIFF_CHUNKHEADERSIZE ) {
		if ( GetReadTotalBytes() >= GetReadFileSize() )
			return CRIFFParser::ERET::ER_EOF;
		if ( !ReadTypeSize( fcc, nSize, hti ) )
			return CRIFFParser::ERET::ER_EOF;
		if ( nSize /*+ (nSize & 0x01)*/ > nParentSize - RIFF_CHUNKHEADERSIZE ) { // nParentSize >= 8, no wrap for nSize near 0xFFFFFFFF
			OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Token Size greater Chunk Size!" );
			if ( !Settings.bForceChunkSize || nSize > 0xFFFFFFF0 ) // forced size must not wrap
				nSize = nParentSize - RIFF_CHUNKHEADERSIZE;
			else 
				nParentSize = Aligned( nSize ) + RIFF_CHUNKHEADERSIZE;
		} 
		nParentSize -= std::min<DWORD>( nParentSize, Aligned( nSize ) + RIFF_CHUNKHEADERSIZE );

		switch ( fcc ) {
		case FCC('data'): { // seen with 'RMID', the midi-data is network ordered packaged into 'data' chunk
			bool bAligned = IsAligned();
			bool bNetworkByteorder = IsNetworkByteorder();
			SetParams( false, true );
			htitmp = OSNodeCreate( hti, GetReadPos() - RIFF_CHUNKHEADERSIZE, "RMID Data Chunk", fcc, nSize + RIFF_CHUNKHEADERSIZE, fcc );
			if ( RIFFReadMidiChunk( htitmp, nSize, nSegmentCount ) == CRIFFParser::ERET::ER_EOF ) // Recursion!!!
				return CRIFFParser::ERET::ER_EOF;
			SetParams( bAligned, bNetworkByteorder );
			break; }
		case FCC('FORM'): // IFF 
			if ( RIFFReadRiffChunk( hti, nSize, fcc, nSegmentCount ) == CRIFFParser::ERET::ER_EOF ) // Recursion!!!
				return CRIFFParser::ERET::ER_EOF;
			break; 
		case FCC('PROP'): // IFF 
		case FCC('CAT '): // IFF 
		case FCC('LIST'): {
			FOURCC lfcc = fcc;
			if ( nSize < 4 /*fcc*/ ) {
				htitmp = OSNodeCreate( hti, GetReadPos() - RIFF_CHUNKHEADERSIZE, "", lfcc, nSize + RIFF_CHUNKHEADERSIZE );
				OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_ERROR, "Token Size too small!" );
				if ( nSize > 0 && !ReadSeekFwdDump( Aligned( nSize ), htitmp ) )
					return CRIFFParser::ERET::ER_EOF;
				break;
			}
			nSize -= 4 /*fcc*/;
			if ( !ReadType( fcc, hti ) ) 
				return CRIFFParser::ERET::ER_EOF;
			htitmp = OSNodeCreate( hti, GetReadPos() - 12, "RIFF List", lfcc, nSize + RIFF_CHUNKHEADERSIZE, fcc );
			if ( RIFFReadGenericChunk( htitmp, nSize, nSegmentCount ) == CRIFFParser::ERET::ER_EOF ) // Recursion!!!
				return CRIFFParser::ERET::ER_EOF;
//			if ( !ReadAlign( nSize ) ) ???
//				return CRIFFParser::ERET::ER_EOF;
			break; }
		case FCC('MThd'):
			if ( !RIFFDumpMidiMthdChunk( hti, nSize ) )
				return CRIFFParser::ERET::ER_EOF;
			break; 
		case FCC('MTrk'): 
			htitmp = OSNodeCreate( hti, GetReadPos() - RIFF_CHUNKHEADERSIZE, "Midi Track Chunk", fcc, nSize + RIFF_CHUNKHEADERSIZE );
			if ( !ReadSeekFwdDump( nSize /*+ (nSize & 0x01)*/, htitmp ) )
				return CRIFFParser::ERET::ER_EOF;
			break; 
		default:
			switch( RIFFReadHandleCommonChunks( hti, nSize, fcc ) ) {
			case CRIFFParser::ERET::ER_OK:
				break;
			case CRIFFParser::ERET::ER_EOF:
				return CRIFFParser::ERET::ER_EOF;
			default:
				htitmp = OSNodeCreate( hti, GetReadPos() - RIFF_CHUNKHEADERSIZE, "", fcc, nSize + RIFF_CHUNKHEADERSIZE );
				OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_WARNING, "Unexpected Token!" );
				if ( !ReadSeekFwdDump( nSize /*+ (nSize & 0x01)*/, htitmp ) )
					return CRIFFParser::ERET::ER_EOF;
				m_nJunkSize += nSize + RIFF_CHUNKHEADERSIZE;
			}
			break;
		}
	}		
	if ( nParentSize > 0 ) {
		hti = OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Chunk Size mismatch!" );
		if ( !Settings.bForceChunkSize && !ReadSeekFwdDump( nParentSize, hti ) )
			return CRIFFParser::ERET::ER_EOF;
	}
	return CRIFFParser::ERET::ER_OK;
}


/*static*/ bool CRIFFSpecParser::Probe( BYTE buffer[12] )
{
	FOURCC* fcc = reinterpret_cast<FOURCC*>( buffer ); 
	if ( fcc[0] == FCC('MThd') )
		return true;
	if ( fcc[0] == FCC('riff') && buffer[4] == 0x2E && buffer[5] == 0x91 && buffer[6] == 0xCF && buffer[7] == 0x11 ) // Sony Wave64 'riff' GUID
		return true;
	if ( fcc[0] == FCC('caff') && buffer[4] == 0x00 && buffer[5] == 0x01 ) // Apple Core Audio Format version 1
		return true;
	if ( fcc[0] != FCC('RIFF') && fcc[0] != FCC('FORM') && fcc[0] != FCC('FORC') 
			&& fcc[0] != FCC('LIST') && fcc[0] != FCC('CAT ') && fcc[0] != FCC('RIFX') && fcc[0] != FCC('RF64') && fcc[0] != FCC('BW64') )
		return false;
	if ( fcc[2] != FCC('WAVE') && fcc[2] != FCC('RMID') && fcc[2] != FCC('AIFF') && fcc[0] != FCC('FORC') 
		 && fcc[2] != FCC('AIFC') && fcc[2] != FCC('8SVX') && fcc[2] != FCC('    ') )
		return false;
	return true;
}

bool CRIFFSpecParser::ReadFile( int hti )
{ 
DWORD nSize;
DWORD fcc;
WORD nSegmentCount = 0;
int htitmp;
bool bFlagRiff = false;
bool bTrailing = false;

	while ( GetReadFileSize() > RIFF_CHUNKHEADERSIZE && GetReadTotalBytes() < GetReadFileSize() - RIFF_CHUNKHEADERSIZE ) { 
		OSStatsSet( GetReadPos() );
		if ( !bTrailing && m_nFormEnd > 0 && GetReadPos() >= m_nFormEnd && GetReadPos() < GetReadFileSize() ) { // data after the first form
			bTrailing = true;
			const QWORD nTrail = GetReadFileSize() - GetReadPos();
			BYTE t[4] = {};
			PeekData( GetReadPos(), t, (DWORD)std::min<QWORD>( nTrail, sizeof( t ) ) );
			FOURCC fccNext;
			memcpy( &fccNext, t, sizeof( fccNext ) );
			int htia = 0;
			if ( (t[0] == 'I' && t[1] == 'D' && t[2] == '3') || (t[0] == 'T' && t[1] == 'A' && t[2] == 'G') )
				htia = OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_INFO, ToString( nTrail ) + " bytes of trailing data after the RIFF form (ID3 tag)" );
			else if ( fccNext != FCC('RIFF') && fccNext != FCC('FORM') && fccNext != FCC('LIST') && fccNext != FCC('JUNK') && fccNext != FCC('RIFX') )
				htia = OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_WARNING, ToString( nTrail ) + " bytes of trailing data after the RIFF form" );
			if ( htia != 0 && !ISFCC_ALNUM( fccNext ) ) { // no chunk header: consume it here instead of the 4 byte resync below
				if ( !ReadSeekFwdDump( nTrail, htia ) )
					return false;
				continue;
			}
		}
		if ( !ReadType( fcc, hti ) ) 
			return false; // does not happen
		if ( Settings.eForce == Settings::EFORCE::EM_FORCERIFFNETWORK || (Settings.eForce == Settings::EFORCE::EM_FORCENONE && (fcc == FCC('RIFX') || fcc == FCC('MThd'))) ) 
			SetParams( true, true );
		else if ( Settings.eForce == Settings::EFORCE::EM_FORCERIFFINTEL || (Settings.eForce == Settings::EFORCE::EM_FORCENONE && fcc == FCC('RIFF')) ) 
			SetParams( true, false );

		if ( fcc == FCC('RIFF') || fcc == FCC('LIST') || fcc == FCC('CAT ') ) { 
			if ( !ReadSize( nSize, hti ) ) 
				return false; // does not happen
			if ( nSize > GetReadFileSize() - GetReadTotalBytes() ) {
				OSNodeCreateAlert( hti, IsNetworkByteorder() ? CIOService::EPRIORITY::EP_ERROR : CIOService::EPRIORITY::EP_INFO, "Wrong Size (" + ToString( nSize ) + ") exceeding File Size detected, corrected" ); // little endian: ReadSize() already reported the truncation
				nSize = (DWORD)(GetReadFileSize() - GetReadTotalBytes());
			}
			bFlagRiff = true;
			if ( m_nFormEnd == 0 )
				m_nFormEnd = GetReadPos() + nSize + (nSize & 1);
			RIFFReadRiffChunk( hti, nSize, fcc, nSegmentCount );  
		} else if ( fcc == FCC('FORM') || fcc == FCC('RIFX') ) { 
			SetParams( true, true );
			if ( !ReadSize( nSize, hti ) ) 
				return false; // does not happen
			if ( nSize > GetReadFileSize() - GetReadTotalBytes() ) {
				OSNodeCreateAlert( hti, IsNetworkByteorder() ? CIOService::EPRIORITY::EP_ERROR : CIOService::EPRIORITY::EP_INFO, "Wrong Size (" + ToString( nSize ) + ") exceeding File Size detected, corrected" ); // little endian: ReadSize() already reported the truncation
				nSize = (DWORD)(GetReadFileSize() - GetReadTotalBytes());
			}
			bFlagRiff = true;
			if ( m_nFormEnd == 0 )
				m_nFormEnd = GetReadPos() + nSize + (nSize & 1);
			RIFFReadRiffChunk( hti, nSize, fcc, nSegmentCount );  
		} else if ( fcc == FCC('RF64') || fcc == FCC('BW64') ) { // EBU Tech 3306 RF64 / ITU-R BS.2088 BW64, 64 bit sizes in 'ds64'
			SetParams( true, false );
			if ( !ReadBytes( &nSize, sizeof( nSize ), hti ) ) // 0xFFFFFFFF: size in 'ds64', no size check here
				return false; // does not happen
			bFlagRiff = true;
			RIFFReadRF64Chunk( hti, nSize, fcc, nSegmentCount );  
		} else if ( fcc == FCC('riff') && GetReadPos() == 4 && W64IsHeader() ) { // Sony Wave64
			const bool bOk = W64ReadFile( hti );
			if ( m_nFormEnd > 0 ) // header was valid
				bFlagRiff = true;
			if ( !bOk )
				break;
		} else if ( fcc == FCC('caff') && GetReadPos() == 4 ) { // Apple Core Audio Format
			if ( !CAFReadFile( hti ) )
				break;
		} else if ( fcc == FCC('MThd') ) { // Midi File without RIFF header, odd byte counts get NOT aligned
			bFlagRiff = true; // ...
			SetParams( false, IsNetworkByteorder() );
			if ( !ReadSeek( -4 ) ) // back to start
				return false; // does not happen
			RIFFReadMidiChunk( hti, (DWORD)GetReadFileSize(), nSegmentCount );  
		} else if ( ISFCC_ALNUM(fcc) ) {
			if ( !ReadSize( nSize, hti ) ) 
				return false; // does not happen
			if ( nSize > GetReadFileSize() - GetReadTotalBytes() ) {
				OSNodeCreateAlert( hti, IsNetworkByteorder() ? CIOService::EPRIORITY::EP_ERROR : CIOService::EPRIORITY::EP_INFO, "Wrong Size (" + ToString( nSize ) + ") exceeding File Size detected, corrected" ); // little endian: ReadSize() already reported the truncation
				nSize = (DWORD)(GetReadFileSize() - GetReadTotalBytes());
			}
			if ( fcc == FCC('JUNK') ) {
				m_nJunkSize += nSize + RIFF_CHUNKHEADERSIZE;
				htitmp = OSNodeCreate( hti, GetReadPos() - RIFF_CHUNKHEADERSIZE, "RIFF Junk", fcc, nSize + RIFF_CHUNKHEADERSIZE );
			} else {
				htitmp = OSNodeCreate( hti, GetReadPos() - RIFF_CHUNKHEADERSIZE, "", fcc, nSize + RIFF_CHUNKHEADERSIZE );
				OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_ERROR, "Unexpected Token!" );
				m_nJunkSize += GetReadFileSize() - GetReadTotalBytes();
			}
			if ( nSize > 0 && !ReadSeekFwdDump( Aligned( nSize ), htitmp ) ) 
				return true;
		}
	}
	if ( GetReadTotalBytes() != GetReadFileSize() )
		OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "File Size mismatch (" + ToString( GetReadFileSize() - GetReadTotalBytes() ) + ")!" );

	if ( m_bCAF )
		m_sSummary = "This is a Core Audio Format file of type " + m_sType + ".";
	if ( bFlagRiff ) {
		if ( IsNetworkByteorder() )
			m_sSummary = "This is a valid RIFF file in Network byte order of type " + m_sType + ".";
		else
			m_sSummary = "This is a valid RIFF file of type " + m_sType + ".";
	}

	return true; // all done
}


// Duplicate in CRIFFSpecParser and AVIParser
void CRIFFSpecParser::RIFFDumpAvi_StrfAudsHeader( int hti, const WAVEFORMATEX* wf, DWORD nSize ) const
{
std::string s;
int htitmp;

	if ( nSize < sizeof( WAVEFORMATEX ) && nSize != sizeof( WAVEFORMAT ) && nSize != sizeof( PCMWAVEFORMAT ) )
		OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_WARNING, "Unknown Token Size!" );

	s = "00 FormatTag: " + ToString( wf->wFormatTag ) + " ";
	s += GetAudioFormat( wf->wFormatTag );
	htitmp = OSNodeCreateValue( hti, s );
	switch ( wf->wFormatTag ) {
	case WAVE_FORMAT_PCM:
		if ( nSize != sizeof( PCMWAVEFORMAT ) && nSize != sizeof( WAVEFORMATEX ) ) // WFEX == PCMWF + Size
			OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_WARNING, "Unknown PCMWAVEFORMAT Size, expected " + ToString( sizeof( PCMWAVEFORMAT ) ) + "!" );
		break;
	case WAVE_FORMAT_MPEGLAYER3:
		if ( nSize != sizeof( MPEGLAYER3WAVEFORMAT ) || wf->cbSize != sizeof( MPEGLAYER3WAVEFORMAT ) - sizeof( WAVEFORMATEX ) )
			OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_WARNING, "Unknown MPEGLAYER3WAVEFORMAT Size, expected " + ToString( sizeof( MPEGLAYER3WAVEFORMAT ) ) + "!" );
		break;
	case WAVE_FORMAT_MPEG:
		if ( nSize != sizeof( MPEG1WAVEFORMAT ) || wf->cbSize != sizeof( MPEG1WAVEFORMAT ) - sizeof( WAVEFORMATEX ) )
			OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_WARNING, "Unknown MPEG1WAVEFORMAT Size, expected " + ToString( sizeof( MPEG1WAVEFORMAT ) ) + "!" );
		break;
	case WAVE_FORMAT_EXTENSIBLE:
		if ( nSize != sizeof ( WAVEFORMATEXTENSIBLE ) || wf->cbSize != sizeof( WAVEFORMATEXTENSIBLE ) - sizeof( WAVEFORMATEX ) )
			OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_WARNING, "Unknown WAVEFORMATEXTENSIBLE Size, expected " + ToString( sizeof( WAVEFORMATEXTENSIBLE ) ) + "!" );
		break;
	case WAVE_FORMAT_ADPCM:
		if ( nSize != sizeof( ADPCMWAVEFORMAT ) + ((ADPCMWAVEFORMAT const*)wf)->wNumCoef * sizeof( ADPCMWAVEFORMAT::ADPCMCOEFSET ) )
			OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_WARNING, "Unknown ADPCMWAVEFORMAT Size, expected " + ToString( sizeof( ADPCMWAVEFORMAT ) + ((ADPCMWAVEFORMAT const*)wf)->wNumCoef * sizeof( ADPCMWAVEFORMAT::ADPCMCOEFSET ) ) + "!" );
	}
	s = "02 Channels: " + ToString( wf->nChannels ); // number of channels (i.e. mono, stereo)
	OSNodeCreateValue( hti, s );
	s = "04 Samples/sec (fps): " + ToString( wf->nSamplesPerSec ); // sample rate
	htitmp = OSNodeCreateValue( hti, s );
	s = "08 Avg Bytes/sec: " + ToString( wf->nAvgBytesPerSec ); // for buffer estimation
	htitmp = OSNodeCreateValue( hti, s );
	if ( wf->wFormatTag == WAVE_FORMAT_PCM && wf->nAvgBytesPerSec != wf->nSamplesPerSec * wf->nBlockAlign ) // nAvgBytesPerSec should be equal to the product of nSamplesPerSec and nBlockAlign
		OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_WARNING, "PCM AvgBytesPerSec should be SamplesPerSec * BlockAlign!" );
	s = "12 BlockAlign: " + ToString( wf->nBlockAlign ); // block size of data
	htitmp = OSNodeCreateValue( hti, s );
	if ( wf->nBlockAlign == 0 )
		OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_ERROR, "Illegal BlockAlign detected." );
	if ( (wf->wFormatTag == WAVE_FORMAT_PCM || wf->wFormatTag == WAVE_FORMAT_EXTENSIBLE) && wf->nBlockAlign != wf->nChannels * wf->wBitsPerSample / 8 ) // nBlockAlign must be equal to the product of nChannels and wBitsPerSample (aufgerundet auf volle 8/16/24... bits) divided by 8 (bits per byte). 
		OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_WARNING, "PCM BlockAlign should be Channels * BitsPerSample / 8!" );
	else if ( wf->wBitsPerSample > 0 && wf->nChannels > 0 && wf->nBlockAlign % (wf->nChannels * ((wf->wBitsPerSample + 7) / 8)) != 0 ) // entschärft, ein Vielfachses davon reicht
		OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_WARNING, "BlockAlign should be a multiple of Channels * BitsPerSample / 8!" );
	// The MS imaadpcm codec sets mux_a->h.dwScale = mux_a->h.dwSampleSize = mux_a->wf->nBlockAlign, which seems to work well for mp3 and ac3 too.
	if ( nSize > sizeof( WAVEFORMAT ) ) {
		s = "14 Bits/Sample: " + ToString( wf->wBitsPerSample ); // number of bits per sample of mono data
		htitmp = OSNodeCreateValue( hti, s );
		if ( wf->wFormatTag == WAVE_FORMAT_PCM && wf->wBitsPerSample != 8 && wf->wBitsPerSample != 16 ) { // wBitsPerSample should be equal to 8 or 16
			if ( wf->wBitsPerSample > 16 && wf->wBitsPerSample % 8 == 0 ) // 24/32 bit PCM with tag 1 is common and plays fine
				OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_INFO, "WAVE_FORMAT_EXTENSIBLE recommended for > 16 bit" );
			else
				OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_WARNING, "PCM BitsPerSamples should be 8 or 16!" );
		} else if ( wf->wFormatTag == WAVE_FORMAT_EXTENSIBLE && wf->wBitsPerSample % 8 != 0 ) // wBitsPerSample should be a multiple of 8 for WAVE_FORMAT_EXTENSIBLE
			OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_WARNING, "Ext. BitsPerSamples should be a multiple of 8!" );
		if ( nSize > sizeof( PCMWAVEFORMAT ) ) {
			s = "16 Size: " + ToString( wf->cbSize ); // Size of Extra Information
			htitmp = OSNodeCreateValue( hti, s );
			if ( nSize != sizeof( WAVEFORMATEX ) + wf->cbSize ) // enthält die anderen Formate
				OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_WARNING, "Wrong size in AVIHeaderFormat, should be " + ToString( nSize - sizeof( WAVEFORMATEX ) ) + "!" );
			switch( wf->wFormatTag ) {
			case WAVE_FORMAT_ADPCM: {
				const ADPCMWAVEFORMAT* mwf = static_cast<const ADPCMWAVEFORMAT*>( wf );
				if ( nSize < sizeof( ADPCMWAVEFORMAT ) )
					break;
				s = "18 SamplesPerBlock: " + ToString( mwf->wSamplesPerBlock ); 
				OSNodeCreateValue( hti, s );
				s = "20 NumCoef: " + ToString( mwf->wNumCoef ); 
				htitmp = OSNodeCreateValue( hti, s );
				if ( mwf->wNumCoef < 7 )
					OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_ERROR, "At least 7 coefficients expected!" );
				if ( Settings.nVerbosity > 2 ) {
					std::string h;
					const DWORD nNumCoef = std::min<DWORD>( mwf->wNumCoef, (DWORD)((nSize - sizeof( ADPCMWAVEFORMAT )) / sizeof( ADPCMWAVEFORMAT::ADPCMCOEFSET )) ); // only what fits into nSize
					for ( DWORD i = 0; i < nNumCoef; ++i ) {
						s = " " + ToString( mwf->Coefficients[i].iCoef1 ) + "/" + ToString( mwf->Coefficients[i].iCoef2 );
						h += s; 
					}
					s = "22 Coefficients:" + h; 
					OSNodeCreateValue( hti, s );
				}
				break; }
			case WAVE_FORMAT_MPEGLAYER3: {
				const MPEGLAYER3WAVEFORMAT* mwf = static_cast<const MPEGLAYER3WAVEFORMAT*>( wf );
				if ( nSize < sizeof( MPEGLAYER3WAVEFORMAT ) )
					break;
				s = "18 Id: " + ToString( mwf->wID ); 
				if ( mwf->wID == MPEGLAYER3WAVEFORMAT::MPEGLAYER3_ID_UNKNOWN )
					s += " (Unknown)";
				else if ( mwf->wID == MPEGLAYER3WAVEFORMAT::MPEGLAYER3_ID_MPEG )
					s += " (MPEG)";
				else if ( mwf->wID == MPEGLAYER3WAVEFORMAT::MPEGLAYER3_ID_CONSTANTFRAMESIZE )
					s += " (ConstantFrameSize)";
				else
					s += " (unknown)";
				OSNodeCreateValue( hti, s );
				s = "20 Flags: 0x" + ToHexString( mwf->fdwFlags ); 
				if ( mwf->fdwFlags == MPEGLAYER3WAVEFORMAT::MPEGLAYER3_FLAG_PADDING_ISO )
					s += " (Padding ISO)";
				else if ( mwf->fdwFlags == MPEGLAYER3WAVEFORMAT::MPEGLAYER3_FLAG_PADDING_ON )
					s += " (Padding On)";
				else if ( mwf->fdwFlags == MPEGLAYER3WAVEFORMAT::MPEGLAYER3_FLAG_PADDING_OFF )
					s += " (Padding Off)";
				else
					s += " (unknown)";
				OSNodeCreateValue( hti, s );
				s = "24 BlockSize: " + ToString( mwf->nBlockSize ); 
				OSNodeCreateValue( hti, s );
				s = "26 FramesPerBlock: " + ToString( mwf->nFramesPerBlock ); 
				OSNodeCreateValue( hti, s );
				s = "28 CodecDelay: " + ToString( mwf->nCodecDelay ); 
				OSNodeCreateValue( hti, s );
				break; }
			case WAVE_FORMAT_MPEG: { // http://msdn.microsoft.com/library/default.asp?url=/library/en-us/directx9_c/directx/htm/mpeg1waveformat.asp
				const MPEG1WAVEFORMAT* mwf = static_cast<const MPEG1WAVEFORMAT*>( wf );
				if ( nSize < sizeof( MPEG1WAVEFORMAT ) )
					break;
				s = "18 headLayer: " + ToString( mwf->fwHeadLayer ); 
				if ( mwf->fwHeadLayer == MPEG1WAVEFORMAT::ACM_MPEG_LAYER1 )
					s += " (Layer1)";
				else if ( mwf->fwHeadLayer == MPEG1WAVEFORMAT::ACM_MPEG_LAYER2 )
					s += " (Layer2)";
				else if ( mwf->fwHeadLayer == MPEG1WAVEFORMAT::ACM_MPEG_LAYER3 )
					s += " (Layer3)";
				else
					s += " (unknown)";
				OSNodeCreateValue( hti, s );
				s = "20 HeadBitrate: " + ToString( mwf->dwHeadBitrate ); 
				if ( mwf->dwHeadBitrate == 0 )
					s += " Variable";
				OSNodeCreateValue( hti, s );
				s = "24 HeadMode: " + ToString( mwf->fwHeadMode ); // Could be or'ed if stream contains various modes
				if ( mwf->fwHeadMode == MPEG1WAVEFORMAT::ACM_MPEG_STEREO )
					s += " (Stereo)";
				else if ( mwf->fwHeadMode == MPEG1WAVEFORMAT::ACM_MPEG_JOINTSTEREO )
					s += " (JointStereo)";
				else if ( mwf->fwHeadMode == MPEG1WAVEFORMAT::ACM_MPEG_DUALCHANNEL )
					s += " (DualChannel)";
				else if ( mwf->fwHeadMode == MPEG1WAVEFORMAT::ACM_MPEG_SINGLECHANNEL )
					s += " (SingleChannel)";
				else
					s += " (unknown)";
				OSNodeCreateValue( hti, s );
				s = "26 HeadModeExt: " + ToString( mwf->fwHeadModeExt ); 
				htitmp = OSNodeCreateValue( hti, s );
				if ( mwf->fwHeadMode != MPEG1WAVEFORMAT::ACM_MPEG_JOINTSTEREO && mwf->fwHeadModeExt != 0 )
					OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_WARNING, "HeadModeExt should only be set for ACM_MPEG_JOINTSTEREO!" );
				s = "28 HeadEmphasis: " + ToString( mwf->wHeadEmphasis ); 
				if ( mwf->wHeadEmphasis == MPEG1WAVEFORMAT::ACM_HEAD_EMPHASIS_NONE )
					s += " (None)";
				else if ( mwf->wHeadEmphasis == MPEG1WAVEFORMAT::ACM_HEAD_EMPHASIS_5015MS )
					s += " (50/15 ms emphasis)";
				else if ( mwf->wHeadEmphasis == MPEG1WAVEFORMAT::ACM_HEAD_EMPHASIS_RESERVED )
					s += " (Reserved)";
				else if ( mwf->wHeadEmphasis == MPEG1WAVEFORMAT::ACM_HEAD_EMPHASIS_CCITTJ17 )
					s += " (CCITT J.17)";
				else
					s += " (unknown)";
				OSNodeCreateValue( hti, s );
				s = "30 HeadFlags: 0x" + ToHexString( mwf->fwHeadFlags ); 
				htitmp = OSNodeCreateValue( hti, s );
				OSNodeCreateValue( htitmp, "PrivateBit", (mwf->fwHeadFlags & MPEG1WAVEFORMAT::ACM_MPEG_PRIVATEBIT) != 0 );
				OSNodeCreateValue( htitmp, "Copyright", (mwf->fwHeadFlags & MPEG1WAVEFORMAT::ACM_MPEG_COPYRIGHT) != 0 );
				OSNodeCreateValue( htitmp, "OriginalHome", (mwf->fwHeadFlags & MPEG1WAVEFORMAT::ACM_MPEG_ORIGINALHOME) != 0 );
				OSNodeCreateValue( htitmp, "ProtectionBit", (mwf->fwHeadFlags & MPEG1WAVEFORMAT::ACM_MPEG_PROTECTIONBIT) != 0 );
				OSNodeCreateValue( htitmp, "ID MPEG1", (mwf->fwHeadFlags & MPEG1WAVEFORMAT::ACM_MPEG_ID_MPEG1) != 0 );
				s = "32 PTSLow: " + ToString( mwf->dwPTSLow ); 
				OSNodeCreateValue( hti, s );
				s = "36 PTSHigh: " + ToString( mwf->dwPTSHigh ); 
				OSNodeCreateValue( hti, s );
				break; }
			case WAVE_FORMAT_EXTENSIBLE: {
				const WAVEFORMATEXTENSIBLE* mwf = static_cast<const WAVEFORMATEXTENSIBLE*>( wf );
				if ( nSize < sizeof( WAVEFORMATEXTENSIBLE ) )
					break;
				if ( wf->wBitsPerSample ) {
					s = "18 ValidBitsPerSample: " + ToString( mwf->Samples.wValidBitsPerSample ); 
				} else {
					s = "18 SamplesPerBlock: " + ToString( mwf->Samples.wValidBitsPerSample ); 
					if ( mwf->Samples.wValidBitsPerSample == 0 )
						s += " (Variable)";
				}
				htitmp = OSNodeCreateValue( hti, s );
				if ( wf->wBitsPerSample && (mwf->Samples.wValidBitsPerSample > wf->wBitsPerSample || wf->wBitsPerSample % 8 != 0) )
					OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_ERROR, "ValidBitsPerSample must be less or equal BitsPerSample and BitsPerSample a multiple of 8 bits!" );
				s = "20 ChannelMask: 0x" + ToHexString( mwf->dwChannelMask ); 
				htitmp = OSNodeCreateValue( hti, s );
				if ( mwf->dwChannelMask == (DWORD)-1 )
					OSNodeCreateValue( htitmp, "All Channel Configurations supported" );
				else {
					OSNodeCreateValue( htitmp, "Speaker Front Left", (mwf->dwChannelMask & WAVEFORMATEXTENSIBLE::SPEAKER_FRONT_LEFT) != 0 );
					OSNodeCreateValue( htitmp, "Speaker Front Right", (mwf->dwChannelMask & WAVEFORMATEXTENSIBLE::SPEAKER_FRONT_RIGHT) != 0 );
					OSNodeCreateValue( htitmp, "Speaker Front Center", (mwf->dwChannelMask & WAVEFORMATEXTENSIBLE::SPEAKER_FRONT_CENTER) != 0 );
					OSNodeCreateValue( htitmp, "Speaker Low Frequency", (mwf->dwChannelMask & WAVEFORMATEXTENSIBLE::SPEAKER_LOW_FREQUENCY) != 0 );
					OSNodeCreateValue( htitmp, "Speaker Back Left", (mwf->dwChannelMask & WAVEFORMATEXTENSIBLE::SPEAKER_BACK_LEFT) != 0 );
					OSNodeCreateValue( htitmp, "Speaker Back Right", (mwf->dwChannelMask & WAVEFORMATEXTENSIBLE::SPEAKER_BACK_RIGHT) != 0 );
					OSNodeCreateValue( htitmp, "Speaker Back Center", (mwf->dwChannelMask & WAVEFORMATEXTENSIBLE::SPEAKER_BACK_CENTER) != 0 );
					if ( Settings.nVerbosity > 2 ) {
					OSNodeCreateValue( htitmp, "Speaker Front LeftOfCenter", (mwf->dwChannelMask & WAVEFORMATEXTENSIBLE::SPEAKER_FRONT_LEFT_OF_CENTER) != 0 );
					OSNodeCreateValue( htitmp, "Speaker Front RightOfCenter", (mwf->dwChannelMask & WAVEFORMATEXTENSIBLE::SPEAKER_FRONT_RIGHT_OF_CENTER) != 0 );
					OSNodeCreateValue( htitmp, "Speaker Side Left", (mwf->dwChannelMask & WAVEFORMATEXTENSIBLE::SPEAKER_SIDE_LEFT) != 0 );
					OSNodeCreateValue( htitmp, "Speaker Side Right", (mwf->dwChannelMask & WAVEFORMATEXTENSIBLE::SPEAKER_SIDE_RIGHT) != 0 );
					OSNodeCreateValue( htitmp, "Speaker Top Center", (mwf->dwChannelMask & WAVEFORMATEXTENSIBLE::SPEAKER_TOP_CENTER) != 0 );
					OSNodeCreateValue( htitmp, "Speaker Top Front Left", (mwf->dwChannelMask & WAVEFORMATEXTENSIBLE::SPEAKER_TOP_FRONT_LEFT) != 0 );
					OSNodeCreateValue( htitmp, "Speaker Top Front Center", (mwf->dwChannelMask & WAVEFORMATEXTENSIBLE::SPEAKER_TOP_FRONT_CENTER) != 0 );
					OSNodeCreateValue( htitmp, "Speaker Top Front Right", (mwf->dwChannelMask & WAVEFORMATEXTENSIBLE::SPEAKER_TOP_FRONT_RIGHT) != 0 );
					OSNodeCreateValue( htitmp, "Speaker Top Back Left", (mwf->dwChannelMask & WAVEFORMATEXTENSIBLE::SPEAKER_TOP_BACK_LEFT) != 0 );
					OSNodeCreateValue( htitmp, "Speaker Top Back Center", (mwf->dwChannelMask & WAVEFORMATEXTENSIBLE::SPEAKER_TOP_BACK_CENTER) != 0 );
					OSNodeCreateValue( htitmp, "Speaker Top Back Right", (mwf->dwChannelMask & WAVEFORMATEXTENSIBLE::SPEAKER_TOP_BACK_RIGHT) != 0 );
					}
				}
				std::string guid =  ToString( mwf->SubFormat );
				s = "24 SubFormat GUID: " + guid; 
				if ( guid == KSDATAFORMAT_SUBTYPE_PCM )
					s += " PCM";
				else if ( guid == KSDATAFORMAT_SUBTYPE_ANALOG )
					s += " Analog";
				else if ( guid == KSDATAFORMAT_SUBTYPE_IEEE_FLOAT )
					s += " IEEE FLOAT";
				else if ( guid == KSDATAFORMAT_SUBTYPE_DRM )
					s += " DRM";
				else if ( guid == KSDATAFORMAT_SUBTYPE_ALAW )
					s += " ALAW";
				else if ( guid == KSDATAFORMAT_SUBTYPE_MULAW )
					s += " MULAW";
				else if ( guid == KSDATAFORMAT_SUBTYPE_ADPCM )
					s += " ADPCM";
				else if ( guid == KSDATAFORMAT_SUBTYPE_MPEG )
					s += " MPEG";
#if 0
				else if ( guid == KSDATAFORMAT_SUBTYPE_DOLBY_AC3_SPDIF )
					s += " Dolby AC3 SPDIF";
				else if ( guid == KSDATAFORMAT_SUBTYPE_AC3_AUDIO )
					s += " Dolby AC3 SPDIF";
				else if ( guid == KSDATAFORMAT_SUBTYPE_CC )
					s += " Dolby AC3 SPDIF";
				else if ( guid == KSDATAFORMAT_SUBTYPE_DIRECTMUSIC )
					s += " Dolby AC3 SPDIF";
				else if ( guid == KSDATAFORMAT_SUBTYPE_DSS_AUDIO )
					s += " Dolby AC3 SPDIF";
				else if ( guid == KSDATAFORMAT_SUBTYPE_DTS_AUDIO )
					s += " Dolby AC3 SPDIF";
				else if ( guid == KSDATAFORMAT_SUBTYPE_LPCM_AUDIO )
					s += " Dolby AC3 SPDIF";
				else if ( guid == KSDATAFORMAT_SUBTYPE_MIDI )
					s += " Dolby AC3 SPDIF";
				else if ( guid == KSDATAFORMAT_SUBTYPE_MPEG2_AUDIO )
					s += " Dolby AC3 SPDIF";
				else if ( guid == KSDATAFORMAT_SUBTYPE_SDDS_AUDIO )
					s += " Dolby AC3 SPDIF";
				else if ( guid == KSDATAFORMAT_SUBTYPE_STANDARD_AC3_AUDIO )
					s += " Dolby AC3 SPDIF";
				else if ( guid == KSDATAFORMAT_SUBTYPE_STANDARD_MPEG1_AUDIO )
					s += " Dolby AC3 SPDIF";
				else if ( guid == KSDATAFORMAT_SUBTYPE_STANDARD_MPEG2_AUDIO )
					s += " Dolby AC3 SPDIF";
				else if ( guid == KSDATAFORMAT_SUBTYPE_RIFFWAVE )
					s += " Dolby AC3 SPDIF";
				else if ( guid == KSDATAFORMAT_SUBTYPE_RAW8 )
#endif
				else 
				{
					if ( IS_VALID_WAVEFORMATEX_GUID( &mwf->SubFormat ) ) 
						s += GetAudioFormat( EXTRACT_WAVEFORMATEX_ID( &mwf->SubFormat ) );
				}
				OSNodeCreateValue( hti, s );
				break; }
//			case WAVE_FORMAT_DIVX: // oder MS Audio V2
				//wf->cbSize == 6,10,47; am Ende steht eine GUID
//			case WAVE_FORMAT_MSAUDIO1: // oder MS Audio V1
				//wf->cbSize == 4,41; am Ende steht eine GUID
			default:
				if ( Settings.nVerbosity > 2 && nSize > sizeof( WAVEFORMATEX ) && wf->cbSize > 0 ) {
					s = "18 Bytes:"; 
					htitmp = OSNodeCreateValue( hti, s );
					DumpBytes( reinterpret_cast<const BYTE*>( wf ) + sizeof( WAVEFORMATEX ), std::min<DWORD>( wf->cbSize, nSize - sizeof( WAVEFORMATEX ) ), htitmp );
				}
				break;
			}
		}
	}
}

// ---------------------------------------------------------------------------------------------------------------
// RF64/BW64, ID3, XML and other broadcast/DAW chunks


bool CRIFFSpecParser::RIFFReadTypeSize64( FOURCC& fcc, DWORD& nSize, int hti )
{
	if ( !m_bRF64 )
		return ReadTypeSize( fcc, nSize, hti );
	if ( !ReadType( fcc, hti ) || !ReadBytes( &nSize, sizeof( nSize ), hti ) )
		return false;
	if ( nSize != 0xFFFFFFFF && GetReadTotalBytes() + nSize > GetReadFileSize() ) // 0xFFFFFFFF: placeholder for the 'ds64' value
		OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Chunk size greater File size, File may be truncated!" );
	return true;
}

QWORD CRIFFSpecParser::RIFFGetSize64( int hti, FOURCC fcc, DWORD nSize )
{
	if ( !m_bRF64 || nSize != 0xFFFFFFFF )
		return nSize;
	if ( !m_bDs64 ) {
		OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_WARNING, "Chunk " + FCCToString( fcc ) + " size 0xFFFFFFFF without 'ds64' chunk" );
		return nSize;
	}
	if ( fcc == FCC('data') )
		return m_nDs64DataSize;
	const auto it = m_mDs64Table.find( fcc );
	if ( it == m_mDs64Table.end() ) {
		OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_WARNING, "Chunk " + FCCToString( fcc ) + " size 0xFFFFFFFF without 'ds64' table entry" );
		return nSize;
	}
	OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_INFO, "Chunk " + FCCToString( fcc ) + " size taken from 'ds64' table: " + ToString( it->second ) );
	return it->second;
}

// reads the chunk body without pad byte, chunks larger than MAX_CHUNK_READ are skipped (v stays empty)
bool CRIFFSpecParser::ReadChunkData( int hti, DWORD nSize, std::vector<BYTE>& v ) const
{
	v.clear();
	if ( nSize > MAX_CHUNK_READ ) {
		OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_WARNING, "Chunk larger than " + ToString( (DWORD)MAX_CHUNK_READ ) + " bytes, not decoded" );
		return ReadSeekFwdDump( nSize, hti );
	}
	if ( nSize > GetReadFileSize() - std::min<QWORD>( GetReadFileSize(), GetReadPos() ) ) {
		OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "File ends prematurely!" );
		return ReadSeekFwdDump( nSize, hti ) && false;
	}
	v.resize( nSize );
	return nSize == 0 || ReadBytes( v.data(), nSize, hti );
}

CRIFFParser::ERET CRIFFSpecParser::RIFFReadRF64Chunk( int hti, DWORD nSizeRaw, FOURCC fcc, WORD& nSegmentCount )
{
	const QWORD nStart = GetReadPos() - RIFF_CHUNKHEADERSIZE;
	FOURCC fcc2;
	if ( !ReadType( fcc2, hti ) )
		return CRIFFParser::ERET::ER_EOF;
	++nSegmentCount;
	m_bRF64 = true;
	m_sType = (fcc == FCC('BW64') ? ".WAV (BW64, Broadcast Wave 64)" : ".WAV (RF64)");

	// 'ds64' must be the first chunk, read it before the RIFF size is known
	std::vector<BYTE> v;
	FOURCC fccDs = 0;
	DWORD nDs64Size = 0;
	QWORD nRead = 4; // form type
	if ( GetReadFileSize() - GetReadPos() >= RIFF_CHUNKHEADERSIZE ) {
		if ( !ReadType( fccDs, hti ) || !ReadBytes( &nDs64Size, sizeof( nDs64Size ), hti ) )
			return CRIFFParser::ERET::ER_EOF;
		if ( fccDs == FCC('ds64') ) {
			const DWORD nAvail = (DWORD)std::min<QWORD>( std::min<QWORD>( nDs64Size, GetReadFileSize() - GetReadPos() ), MAX_CHUNK_READ );
			v.resize( nAvail + 1u );
			if ( nAvail > 0 && !ReadBytes( v.data(), nAvail, hti ) )
				return CRIFFParser::ERET::ER_EOF;
			m_bDs64 = RIFFParseDs64( v.data(), nAvail );
			if ( nDs64Size > nAvail && !ReadSeekFwdDump( nDs64Size - nAvail ) )
				return CRIFFParser::ERET::ER_EOF;
			DWORD n = nDs64Size;
			if ( !ReadAlign( n ) )
				return CRIFFParser::ERET::ER_EOF;
			nRead += RIFF_CHUNKHEADERSIZE + Aligned64( nDs64Size );
			v.resize( nAvail );
		} else {
			ReadSeek( -RIFF_CHUNKHEADERSIZE );
			fccDs = 0;
		}
	}
	QWORD nRiffSize = nSizeRaw;
	if ( nSizeRaw == 0xFFFFFFFF && m_bDs64 )
		nRiffSize = m_nDs64RiffSize;
	int htitmp = OSNodeCreate( hti, nStart, (fcc == FCC('BW64') ? "BW64 WAVE Chunk" : "RF64 WAVE Chunk"), fcc, nRiffSize + RIFF_CHUNKHEADERSIZE, fcc2 );
	if ( nRiffSize != nSizeRaw )
		OSNodeCreateValue( htitmp, "RIFF size from 'ds64': " + ToString( nRiffSize ) );
	if ( nRiffSize > GetReadFileSize() - nStart - RIFF_CHUNKHEADERSIZE ) {
		OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_ERROR, "Wrong Size (" + ToString( nRiffSize ) + ") exceeding File Size detected, corrected!" );
		nRiffSize = GetReadFileSize() - nStart - RIFF_CHUNKHEADERSIZE;
	}
	if ( fccDs == FCC('ds64') )
		RIFFDumpWaveDs64Chunk( OSNodeCreate( htitmp, nStart + 12, "RF64 Size Chunk", FCC('ds64'), (QWORD)nDs64Size + RIFF_CHUNKHEADERSIZE ), v.data(), (DWORD)v.size() );
	else
		OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_ERROR, "Mandatory 'ds64' chunk missing!" );
	if ( nRiffSize < nRead ) {
		OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_ERROR, "RIFF size smaller than 'ds64' chunk!" );
		return CRIFFParser::ERET::ER_OK;
	}
	if ( fcc2 == FCC('WAVE') ) {
		m_w = WAVSTATE();
		const CRIFFParser::ERET e = RIFFReadWaveChunk( htitmp, nRiffSize - nRead, nSegmentCount );
		WaveFinish( htitmp );
		return e;
	}
	OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_WARNING, "Unexpected form type!" );
	return RIFFReadGenericChunk( htitmp, (DWORD)std::min<QWORD>( nRiffSize - nRead, 0xFFFFFFF0 ), nSegmentCount );
}

bool CRIFFSpecParser::RIFFParseDs64( const BYTE* p, DWORD nSize )
{
	if ( nSize < 28 )
		return false;
	m_nDs64RiffSize = RdQW( p, false );
	m_nDs64DataSize = RdQW( p + 8, false );
	m_nDs64SampleCount = RdQW( p + 16, false );
	const DWORD nCount = std::min<DWORD>( RdDW( p + 24, false ), (nSize - 28) / 12 );
	for ( DWORD i = 0; i < nCount; ++i ) {
		FOURCC id;
		memcpy( &id, p + 28 + i * 12, sizeof( id ) );
		m_mDs64Table.insert( std::make_pair( id, RdQW( p + 28 + i * 12 + 4, false ) ) ); // first entry wins
	}
	return true;
}

void CRIFFSpecParser::RIFFDumpWaveDs64Chunk( int htitmp, const BYTE* p, DWORD nSize ) const
// htitmp: the 'ds64' node
{
	if ( nSize < 28 ) {
		OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_ERROR, "Unknown Token Size<!" );
		if ( nSize > 0 )
			DumpBytes( p, nSize, htitmp );
		return;
	}
	OSNodeCreateValue( htitmp, "00 RIFF Size: " + ToString( RdQW( p, false ) ) );
	OSNodeCreateValue( htitmp, "08 Data Size: " + ToString( RdQW( p + 8, false ) ) );
	OSNodeCreateValue( htitmp, "16 Sample Count: " + ToString( RdQW( p + 16, false ) ) );
	const DWORD nTable = RdDW( p + 24, false );
	OSNodeCreateValue( htitmp, "24 Table Length: " + ToString( nTable ) );
	const DWORD nCount = std::min<DWORD>( nTable, (nSize - 28) / 12 );
	if ( nTable > nCount )
		OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_ERROR, "Table Length exceeds chunk size, " + ToString( nCount ) + " entries present" );
	const DWORD nMax = (Settings.nVerbosity >= 4 ? (DWORD)-1 : Settings.nTraceIdx1Entries);
	for ( DWORD i = 0; i < nCount && i < nMax; ++i ) {
		FOURCC id;
		memcpy( &id, p + 28 + i * 12, sizeof( id ) );
		OSNodeCreateValue( htitmp, "Table Item #" + ToString( i + 1 ) + ": " + FCCToString( id ) + " Size: " + ToString( RdQW( p + 28 + i * 12 + 4, false ) ) );
	}
	if ( nCount > nMax )
		OSNodeCreateValue( htitmp, "... (" + ToString( nCount - nMax ) + " more entries)" );
	if ( nSize > 28 + nCount * 12 && nTable <= nCount ) {
		int htitmp2 = OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_WARNING, "Additional Data " + ToString( nSize - 28 - nCount * 12 ) );
		DumpBytes( p + 28 + nCount * 12, std::min<DWORD>( nSize - 28 - nCount * 12, Settings.nDumpJunkCount ), htitmp2 );
	}
}

CRIFFParser::ERET CRIFFSpecParser::RIFFReadWaveExtChunks( int hti, DWORD nSize, FOURCC fcc )
{
	bool bOk;
	switch ( fcc ) {
	case FCC('ds64'): { // RF64 size chunk at an unexpected position (only allowed as first chunk of 'RF64'/'BW64')
		std::vector<BYTE> v;
		const QWORD nPos = GetReadPos() - RIFF_CHUNKHEADERSIZE;
		int htitmp = OSNodeCreate( hti, nPos, "RF64 Size Chunk", fcc, (QWORD)nSize + RIFF_CHUNKHEADERSIZE );
		OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_WARNING, m_bRF64 ? "'ds64' chunk is not the first chunk!" : "'ds64' chunk in a RIFF file!" );
		if ( !ReadChunkData( htitmp, nSize, v ) )
			return CRIFFParser::ERET::ER_EOF;
		if ( v.size() == nSize )
			RIFFDumpWaveDs64Chunk( htitmp, v.data(), nSize );
		DWORD n = nSize;
		bOk = ReadAlign( n );
		break; }
	case FCC('id3 '): // ID3v2 tag in WAVE
	case FCC('ID3 '): // ID3v2 tag in AIFF (and some WAVE files)
		bOk = RIFFDumpID3Chunk( hti, nSize, fcc );
		break;
	case FCC('iXML'): // http://www.gallery.co.uk/ixml/
	case FCC('axml'): // EBU Tech 3285 Suppl. 5 (aXML), ADM (EBU Tech 3364)
		bOk = RIFFDumpWaveXMLChunk( hti, nSize, fcc );
		break;
	case FCC('acid'): // Sony/Magix ACID loop information
		bOk = RIFFDumpWaveAcidChunk( hti, nSize );
		break;
	case FCC('levl'): // EBU Tech 3285 Suppl. 3 peak envelope
		bOk = RIFFDumpWaveLevlChunk( hti, nSize );
		break;
	case FCC('PEAK'): // Peak chunk (WAVE/AIFF)
		bOk = RIFFDumpWavePeakChunk( hti, nSize );
		break;
	case FCC('chna'): // ITU-R BS.2076/BS.2088 channel assignment (ADM)
		bOk = RIFFDumpWaveChnaChunk( hti, nSize );
		break;
	case FCC('strc'):
		bOk = RIFFDumpNamedChunk( hti, nSize, fcc, "Stretch Chunk (undocumented)" );
		break;
	case FCC('DGDA'):
		bOk = RIFFDumpNamedChunk( hti, nSize, fcc, "Avid/Digidesign DGDA Chunk" );
		break;
	case FCC('minf'):
		bOk = RIFFDumpNamedChunk( hti, nSize, fcc, "Pro Tools minf Chunk" );
		break;
	case FCC('elm1'):
		bOk = RIFFDumpNamedChunk( hti, nSize, fcc, "Pro Tools elm1 Chunk" );
		break;
	case FCC('regn'):
		bOk = RIFFDumpNamedChunk( hti, nSize, fcc, "Pro Tools Region Chunk" );
		break;
	case FCC('umid'):
		bOk = RIFFDumpNamedChunk( hti, nSize, fcc, "Pro Tools UMID Chunk" );
		break;
	case FCC('Fake'):
		bOk = RIFFDumpNamedChunk( hti, nSize, fcc, "Fake (Placeholder) Chunk" );
		break;
	case FCC('FLLR'):
		bOk = RIFFDumpNamedChunk( hti, nSize, fcc, "Filler Chunk (Apple)" );
		break;
	case FCC('ResU'):
		bOk = RIFFDumpNamedChunk( hti, nSize, fcc, "Logic Pro ResU Chunk" );
		break;
	case FCC('LGWV'):
		bOk = RIFFDumpNamedChunk( hti, nSize, fcc, "Logic Pro LGWV Chunk" );
		break;
	case FCC('mext'):
		bOk = RIFFDumpWaveMextChunk( hti, nSize );
		break;
	case FCC('dbmd'):
		bOk = RIFFDumpWaveDbmdChunk( hti, nSize );
		break;
	case FCC('bxml'):
		bOk = RIFFDumpNamedChunk( hti, nSize, fcc, "Compressed XML Chunk (gzip, not decoded)" );
		break;
	case FCC('sxml'):
		bOk = RIFFDumpNamedChunk( hti, nSize, fcc, "Sub-sampled XML Chunk" );
		break;
	case FCC('r64m'):
		bOk = RIFFDumpNamedChunk( hti, nSize, fcc, "RF64 Marker Chunk" );
		break;
	case FCC('MD5 '):
		bOk = RIFFDumpNamedChunk( hti, nSize, fcc, "MD5 Checksum Chunk" );
		break;
	default:
		return CRIFFParser::ERET::ER_NOTCONSUMED;
	}
	return bOk ? CRIFFParser::ERET::ER_OK : CRIFFParser::ERET::ER_EOF;
}

bool CRIFFSpecParser::RIFFDumpNamedChunk( int hti, DWORD nSize, FOURCC fcc, const char* sName ) const
{
	int htitmp = OSNodeCreate( hti, GetReadPos() - RIFF_CHUNKHEADERSIZE, sName, fcc, nSize + RIFF_CHUNKHEADERSIZE );
	return nSize == 0 || ReadSeekFwdDump( Aligned64( nSize ), htitmp );
}

bool CRIFFSpecParser::RIFFDumpID3Chunk( int hti, DWORD nSize, FOURCC fcc ) const
{
	int htitmp = OSNodeCreate( hti, GetReadPos() - RIFF_CHUNKHEADERSIZE, "ID3 Tag Chunk", fcc, nSize + RIFF_CHUNKHEADERSIZE );
	const QWORD nStart = GetReadPos();
	const QWORD nEnd = nStart + nSize;
	CID3Parser id3( io );
	if ( !id3.ReadID3v2( htitmp, std::min<QWORD>( nSize, GetReadFileSize() - std::min<QWORD>( GetReadFileSize(), nStart ) ) ) )
		return false;
	if ( GetReadPos() < nEnd ) {
		const QWORD nRest = nEnd - GetReadPos();
		int htitmp2 = OSNodeCreate( htitmp, GetReadPos(), "Additional Data", "", nRest );
		if ( !ReadSeekFwdDump( nRest, htitmp2 ) )
			return false;
	}
	DWORD n = nSize;
	return ReadAlign( n );
}

bool CRIFFSpecParser::RIFFDumpWaveXMLChunk( int hti, DWORD nSize, FOURCC fcc )
{
	int htitmp = OSNodeCreate( hti, GetReadPos() - RIFF_CHUNKHEADERSIZE, (fcc == FCC('iXML') ? "WAVE iXML Chunk" : "WAVE aXML Chunk"), fcc, nSize + RIFF_CHUNKHEADERSIZE );
	std::vector<BYTE> v;
	if ( !ReadChunkData( htitmp, nSize, v ) )
		return false;
	if ( v.size() == nSize && nSize > 0 ) {
		CID3Parser id3( io );
		id3.ShowMultilineText( htitmp, "XML", CID3Parser::StringFromUTF8Safe( v.data(), nSize ), (Settings.nVerbosity >= 4 ? (size_t)-1 : 2000) );
	}
	DWORD n = nSize;
	return ReadAlign( n );
}

bool CRIFFSpecParser::RIFFDumpWaveAcidChunk( int hti, DWORD nSize )
{
	int htitmp = OSNodeCreate( hti, GetReadPos() - RIFF_CHUNKHEADERSIZE, "WAVE ACID Loop Chunk", FCC('acid'), nSize + RIFF_CHUNKHEADERSIZE );
	std::vector<BYTE> v;
	if ( !ReadChunkData( htitmp, nSize, v ) )
		return false;
	if ( v.size() == nSize ) {
		const bool bBE = IsNetworkByteorder();
		const BYTE* p = v.data();
		if ( nSize < 24 ) {
			OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_ERROR, "Unknown Token Size<!" );
			if ( nSize > 0 )
				DumpBytes( p, nSize, htitmp );
		} else {
			static constexpr const char* sNotes[12] = { "C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B" };
			const DWORD nFlags = RdDW( p, bBE );
			int htiflags = OSNodeCreateValue( htitmp, "00 Flags: 0x" + ToHexString( nFlags ) );
			OSNodeCreateValue( htiflags, "One-Shot", (nFlags & 0x01) != 0 );
			OSNodeCreateValue( htiflags, "Root note set", (nFlags & 0x02) != 0 );
			OSNodeCreateValue( htiflags, "Stretch", (nFlags & 0x04) != 0 );
			OSNodeCreateValue( htiflags, "Disk-based", (nFlags & 0x08) != 0 );
			OSNodeCreateValue( htiflags, "High octave", (nFlags & 0x10) != 0 );
			const WORD nRoot = RdW( p + 4, bBE );
			OSNodeCreateValue( htitmp, "04 Root Note: " + ToString( nRoot ) + (nRoot < 128 ? " (" + std::string( sNotes[nRoot % 12] ) + ToString( (int)(nRoot / 12) - 1 ) + ")" : std::string()) );
			OSNodeCreateValue( htitmp, 4, "06 Unknown: " + ToString( RdW( p + 6, bBE ) ) );
			OSNodeCreateValue( htitmp, 4, "08 Unknown: " + ToString( RdF( p + 8, bBE ) ) );
			OSNodeCreateValue( htitmp, "12 Beats: " + ToString( RdDW( p + 12, bBE ) ) );
			OSNodeCreateValue( htitmp, "16 Meter: " + ToString( RdW( p + 18, bBE ) ) + "/" + ToString( RdW( p + 16, bBE ) ) );
			OSNodeCreateValue( htitmp, "20 Tempo: " + ToString( RdF( p + 20, bBE ) ) + " BPM" );
			if ( nSize > 24 ) {
				int htitmp2 = OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_WARNING, "Additional Data " + ToString( nSize - 24 ) );
				DumpBytes( p + 24, std::min<DWORD>( nSize - 24, Settings.nDumpJunkCount ), htitmp2 );
			}
		}
	}
	DWORD n = nSize;
	return ReadAlign( n );
}

bool CRIFFSpecParser::RIFFDumpWaveLevlChunk( int hti, DWORD nSize )
{
	int htitmp = OSNodeCreate( hti, GetReadPos() - RIFF_CHUNKHEADERSIZE, "WAVE Peak Envelope Chunk", FCC('levl'), nSize + RIFF_CHUNKHEADERSIZE );
	const DWORD nHeader = std::min<DWORD>( nSize, 120 ); // fixed header, OffsetToPeaks (128) counts the chunk header too
	std::vector<BYTE> v;
	if ( !ReadChunkData( htitmp, nHeader, v ) )
		return false;
	if ( nHeader < 120 ) {
		OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_ERROR, "Unknown Token Size<!" );
		if ( nHeader > 0 )
			DumpBytes( v.data(), nHeader, htitmp );
	} else {
		const bool bBE = IsNetworkByteorder();
		const BYTE* p = v.data();
		const DWORD nFormat = RdDW( p + 4, bBE ), nPoints = RdDW( p + 8, bBE ), nChannels = RdDW( p + 16, bBE ), nFrames = RdDW( p + 20, bBE ), nPeakPos = RdDW( p + 24, bBE ), nOffset = RdDW( p + 28, bBE );
		OSNodeCreateValue( htitmp, "00 Version: " + ToString( RdDW( p, bBE ) ) );
		OSNodeCreateValue( htitmp, "04 Format: " + ToString( nFormat ) + (nFormat == 1 ? " (8 bit)" : (nFormat == 2 ? " (16 bit)" : " (undefined)")) );
		OSNodeCreateValue( htitmp, "08 PointsPerValue: " + ToString( nPoints ) + (nPoints == 1 ? " (positive peak)" : (nPoints == 2 ? " (positive and negative peak)" : " (undefined)")) );
		OSNodeCreateValue( htitmp, "12 BlockSize: " + ToString( RdDW( p + 12, bBE ) ) + " frames per peak value" );
		OSNodeCreateValue( htitmp, "16 PeakChannels: " + ToString( nChannels ) );
		OSNodeCreateValue( htitmp, "20 NumPeakFrames: " + ToString( nFrames ) );
		OSNodeCreateValue( htitmp, "24 PosPeakOfPeaks: " + (nPeakPos == 0xFFFFFFFF ? "unknown" : ToString( nPeakPos )) );
		int htioff = OSNodeCreateValue( htitmp, "28 OffsetToPeaks: " + ToString( nOffset ) );
		if ( nOffset != 128 )
			OSNodeCreateAlert( htioff, CIOService::EPRIORITY::EP_WARNING, "OffsetToPeaks should be 128!" );
		OSNodeCreateValue( htitmp, "32 Timestamp: \"" + CID3Parser::StringFromLatin1( p + 32, 28 ) + "\"" );
		const QWORD nUnit = (QWORD)nPoints * (nFormat == 1 ? 1u : 2u);
		const QWORD nFrameChannels = (QWORD)nFrames * nChannels;
		const bool bOverflow = (nUnit != 0 && nFrameChannels > (QWORD)-1 / nUnit);
		if ( nFormat >= 1 && nFormat <= 2 && (bOverflow || nFrameChannels * nUnit != nSize - 120) )
			OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_WARNING, "Peak data size " + ToString( nSize - 120 ) + " differs from expected " + (bOverflow ? std::string( "(overflow)" ) : ToString( nFrameChannels * nUnit )) );
	}
	if ( nSize > nHeader ) {
		int htitmp2 = OSNodeCreate( htitmp, GetReadPos(), "Peak Envelope Data", "", nSize - nHeader );
		if ( !ReadSeekFwdDump( nSize - nHeader, htitmp2 ) )
			return false;
	}
	DWORD n = nSize;
	return ReadAlign( n );
}

bool CRIFFSpecParser::RIFFDumpWavePeakChunk( int hti, DWORD nSize )
{
	int htitmp = OSNodeCreate( hti, GetReadPos() - RIFF_CHUNKHEADERSIZE, "Peak Chunk", FCC('PEAK'), nSize + RIFF_CHUNKHEADERSIZE );
	std::vector<BYTE> v;
	if ( !ReadChunkData( htitmp, nSize, v ) )
		return false;
	if ( v.size() == nSize ) {
		const bool bBE = IsNetworkByteorder();
		const BYTE* p = v.data();
		if ( nSize < 8 ) {
			OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_ERROR, "Unknown Token Size<!" );
			if ( nSize > 0 )
				DumpBytes( p, nSize, htitmp );
		} else {
			OSNodeCreateValue( htitmp, "00 Version: " + ToString( RdDW( p, bBE ) ) );
			const DWORD nTime = RdDW( p + 4, bBE );
			OSNodeCreateValue( htitmp, "04 Timestamp: " + ToString( nTime ) + (nTime ? " (" + FormatUTCDateTime( nTime ) + " UTC)" : std::string()) );
			const DWORD nChannels = (nSize - 8) / 8;
			const DWORD nMax = (Settings.nVerbosity >= 4 ? (DWORD)-1 : 64);
			for ( DWORD i = 0; i < nChannels && i < nMax; ++i ) {
				const float f = RdF( p + 8 + i * 8, bBE );
				std::string s = "Channel " + ToString( i + 1 ) + ": Peak " + ToString( f );
				if ( f > 0.0f && f < 1.0e30f )
					s += " (" + Fixed2( 20.0 * log10( (double)f ) ) + " dBFS)";
				s += " at Frame " + ToString( RdDW( p + 12 + i * 8, bBE ) );
				OSNodeCreateValue( htitmp, s );
			}
			if ( nChannels > nMax )
				OSNodeCreateValue( htitmp, "... (" + ToString( nChannels - nMax ) + " more channels)" );
			if ( (nSize - 8) % 8 != 0 )
				OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_WARNING, "Additional Data " + ToString( (nSize - 8) % 8 ) );
		}
	}
	DWORD n = nSize;
	return ReadAlign( n );
}

bool CRIFFSpecParser::RIFFDumpWaveChnaChunk( int hti, DWORD nSize )
{
	int htitmp = OSNodeCreate( hti, GetReadPos() - RIFF_CHUNKHEADERSIZE, "WAVE Channel Assignment Chunk", FCC('chna'), nSize + RIFF_CHUNKHEADERSIZE );
	std::vector<BYTE> v;
	if ( !ReadChunkData( htitmp, nSize, v ) )
		return false;
	if ( v.size() == nSize ) {
		const BYTE* p = v.data();
		if ( nSize < 4 ) {
			OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_ERROR, "Unknown Token Size<!" );
			if ( nSize > 0 )
				DumpBytes( p, nSize, htitmp );
		} else {
			const WORD nTracks = RdW( p, false ), nUIDs = RdW( p + 2, false );
			OSNodeCreateValue( htitmp, "00 NumTracks: " + ToString( nTracks ) );
			OSNodeCreateValue( htitmp, "02 NumUIDs: " + ToString( nUIDs ) );
			const DWORD nSlots = (nSize - 4) / 40;
			if ( nUIDs > nSlots )
				OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_ERROR, "NumUIDs exceeds chunk size, " + ToString( nSlots ) + " entries present" );
			const DWORD nMax = (Settings.nVerbosity >= 4 ? (DWORD)-1 : Settings.nTraceIdx1Entries);
			const DWORD nUsed = std::min<DWORD>( nUIDs, nSlots );
			for ( DWORD i = 0; i < nUsed && i < nMax; ++i ) {
				const BYTE* e = p + 4 + i * 40;
				OSNodeCreateValue( htitmp, "Entry #" + ToString( i + 1 ) + ": TrackIndex " + ToString( RdW( e, false ) ) + ", UID \"" + CID3Parser::StringFromLatin1( e + 2, 12 )
					+ "\", TrackRef \"" + CID3Parser::StringFromLatin1( e + 14, 14 ) + "\", PackRef \"" + CID3Parser::StringFromLatin1( e + 28, 11 ) + "\"" );
			}
			if ( nUsed > nMax )
				OSNodeCreateValue( htitmp, "... (" + ToString( nUsed - nMax ) + " more entries)" );
			bool bZero = true;
			for ( DWORD i = 4 + nUsed * 40; i < nSize && bZero; ++i )
				bZero = (p[i] == 0);
			if ( nSlots > nUsed && bZero )
				OSNodeCreateValue( htitmp, 3, ToString( nSlots - nUsed ) + " unused (reserved) entries" );
			else if ( !bZero )
				OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_WARNING, "Unused entries contain data" );
			if ( (nSize - 4) % 40 != 0 )
				OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_WARNING, "Chunk size is not 4 + n * 40" );
		}
	}
	DWORD n = nSize;
	return ReadAlign( n );
}
// ---------------------------------------------------------------------------------------------------------------
// helpers

// reads without changing the read position and the byte counter
bool CRIFFSpecParser::PeekData( QWORD nPos, void* p, DWORD nSize ) const
{
	if ( nSize == 0 )
		return true;
	if ( nPos > GetReadFileSize() || nSize > GetReadFileSize() - nPos )
		return false;
	const QWORD nOld = GetReadPos();
	if ( !SetReadPos( nPos ) )
		return false;
	const bool bOk = ReadBytes( p, nSize, 0, false );
	SetReadPos( nOld );
	return bOk;
}

void CRIFFSpecParser::DumpPayload( int hti, const BYTE* p, DWORD nSize ) const
{
	if ( nSize > 0 && p )
		DumpBytes( p, std::min<DWORD>( nSize, Settings.nVerbosity >= 4 ? 4096u : Settings.nDumpJunkCount ), hti );
}

// aggregated findings: one alert per kind, up to 5 examples
void CRIFFSpecParser::IssueAdd( const std::string& sText, CIOService::EPRIORITY ePriority, const std::string& sExample )
{
	for ( auto& i : m_vIssues ) {
		if ( i.sText == sText ) {
			++i.nCount;
			if ( i.vExamples.size() < 5 && !sExample.empty() )
				i.vExamples.push_back( sExample );
			return;
		}
	}
	ISSUE i;
	i.sText = sText;
	i.ePriority = ePriority;
	i.nCount = 1;
	if ( !sExample.empty() )
		i.vExamples.push_back( sExample );
	m_vIssues.push_back( i );
}

void CRIFFSpecParser::IssuesFlush( int hti )
{
	for ( const auto& i : m_vIssues ) {
		const int htia = OSNodeCreateAlert( hti, i.ePriority, i.sText + (i.nCount > 1 ? " (" + ToString( i.nCount ) + "x)" : std::string()) );
		for ( const auto& s : i.vExamples )
			OSNodeCreateValue( htia, s );
		if ( !i.vExamples.empty() && i.nCount > i.vExamples.size() )
			OSNodeCreateValue( htia, "... (" + ToString( i.nCount - (DWORD)i.vExamples.size() ) + " more)" );
	}
	m_vIssues.clear();
}

// ---------------------------------------------------------------------------------------------------------------
// WAVE consistency checks

void CRIFFSpecParser::WaveStoreFmt( const BYTE* p, DWORD nSize )
{
	if ( m_w.bFmt || nSize < 14 ) // first 'fmt ' wins
		return;
	m_w.bFmt = true;
	m_w.nTag = RdW( p, false );
	m_w.nChannels = RdW( p + 2, false );
	m_w.nSamplesPerSec = RdDW( p + 4, false );
	m_w.nAvgBytesPerSec = RdDW( p + 8, false );
	m_w.nBlockAlign = RdW( p + 12, false );
	m_w.nBitsPerSample = (nSize >= 16 ? RdW( p + 14, false ) : 0);
	m_w.nValidBits = m_w.nBitsPerSample;
	if ( m_w.nTag == WAVE_FORMAT_EXTENSIBLE && nSize >= 40 ) {
		static const BYTE base[12] = { 0x00, 0x00, 0x10, 0x00, 0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71 }; // {xxxxxxxx-0000-0010-8000-00AA00389B71}
		if ( m_w.nBitsPerSample && RdW( p + 18, false ) != 0 )
			m_w.nValidBits = RdW( p + 18, false );
		if ( memcmp( p + 28, base, sizeof( base ) ) == 0 && RdW( p + 26, false ) == 0 )
			m_w.nTag = RdW( p + 24, false );
	}
	if ( m_w.nTag == WAVE_FORMAT_MPEG && nSize >= 20 )
		m_w.nMpegLayer = RdW( p + 18, false );
}

void CRIFFSpecParser::WaveNoteData( QWORD nPos, QWORD nSize )
{
	if ( ++m_w.nDataCount == 1 ) {
		m_w.nDataPos = nPos;
		m_w.nDataSize = nSize;
	}
}

// collects 'fact'/'cue '/'smpl'/'ltxt' values for the consistency checks, the chunk is decoded by the regular functions
void CRIFFSpecParser::WavePeekChunk( FOURCC fcc, DWORD nSize )
{
	std::vector<BYTE> v( std::min<DWORD>( nSize, 1024 * 1024 ) );
	if ( v.empty() || !PeekData( GetReadPos(), v.data(), (DWORD)v.size() ) )
		return;
	const BYTE* p = v.data();
	const DWORD n = (DWORD)v.size();
	switch ( fcc ) {
	case FCC('fact'):
		if ( n >= 4 && !m_w.bFact ) {
			m_w.bFact = true;
			m_w.nFactSamples = RdDW( p, false );
			if ( m_w.nFactSamples == 0xFFFFFFFF && m_bRF64 && m_bDs64 ) // RF64: sample count in 'ds64'
				m_w.nFactSamples = m_nDs64SampleCount;
		}
		break;
	case FCC('cue '): {
		const DWORD nCount = RdDW( p, false );
		for ( DWORD i = 0; i < nCount && 4 + (QWORD)(i + 1) * 24 <= n && m_w.vCue.size() < 10000; ++i ) {
			const BYTE* e = p + 4 + i * 24;
			CUEPOINT c;
			c.nId = RdDW( e, false );
			c.nPosition = RdDW( e + 4, false );
			memcpy( &c.fccChunk, e + 8, 4 );
			c.nSampleOffset = RdDW( e + 20, false );
			m_w.vCue.push_back( c );
		}
		break; }
	case FCC('smpl'): {
		if ( n < 36 )
			break;
		const DWORD nCount = RdDW( p + 28, false );
		for ( DWORD i = 0; i < nCount && 36 + (QWORD)(i + 1) * 24 <= n && m_w.vLoops.size() < 10000; ++i ) {
			const BYTE* e = p + 36 + i * 24;
			LOOPPOINT l;
			l.nId = RdDW( e, false );
			l.nStart = RdDW( e + 8, false );
			l.nEnd = RdDW( e + 12, false );
			m_w.vLoops.push_back( l );
		}
		break; }
	case FCC('ltxt'):
		if ( n >= 8 && m_w.vLtxt.size() < 10000 )
			m_w.vLtxt.push_back( std::make_pair( RdDW( p, false ), RdDW( p + 4, false ) ) );
		break;
	}
}

// odd-sized chunk without pad byte: the next chunk header starts one byte before the current position
bool CRIFFSpecParser::WaveCheckMissingPad()
{
	const QWORD nPos = GetReadPos();
	BYTE b[5];
	if ( nPos < 1 || !PeekData( nPos - 1, b, sizeof( b ) ) )
		return false;
	FOURCC fccBefore, fccAt;
	memcpy( &fccBefore, b, 4 );
	memcpy( &fccAt, b + 1, 4 );
	if ( !IsKnownWaveChunk( fccBefore ) || IsKnownWaveChunk( fccAt ) )
		return false;
	IssueAdd( "Odd-sized chunk without pad byte, recovered", RSP_WARN, "Chunk " + FCCToString( m_w.fccPrev ) + " at offset " + ToString( m_w.nPrevPos )
		+ ", next chunk " + FCCToString( fccBefore ) + " starts at offset " + ToString( nPos - 1 ) );
	return ReadSeek( -1 );
}

void CRIFFSpecParser::WaveFinish( int hti )
{
	const WAVSTATE& w = m_w;
	if ( !w.bFmt ) {
		if ( w.nDataCount > 0 )
			IssueAdd( "'data' chunk without 'fmt ' chunk", RSP_ERR, "" );
		IssuesFlush( hti );
		return;
	}
	const bool bLinear = (w.nTag == WAVE_FORMAT_PCM || w.nTag == 3 /*IEEE float*/);
	const bool bFramed = bLinear || w.nTag == WAVE_FORMAT_DOLBY_AC3_SPDIF; // IEC 61937 in a 16 bit stereo PCM container
	if ( w.nDataCount == 0 )
		IssueAdd( "Mandatory 'data' chunk missing", RSP_ERR, "" );
	else if ( w.nDataCount > 1 )
		IssueAdd( "Multiple 'data' chunks, only the first one is analyzed", RSP_WARN, ToString( w.nDataCount ) + " 'data' chunks" );
	QWORD nSamples = 0;
	bool bSamples = false;
	if ( w.nDataCount > 0 ) {
		if ( bFramed && w.nBlockAlign > 0 ) {
			nSamples = w.nDataSize / w.nBlockAlign;
			bSamples = true;
			if ( w.nDataSize % w.nBlockAlign != 0 )
				IssueAdd( "'data' size is not a multiple of BlockAlign", RSP_WARN, "Size " + ToString( w.nDataSize ) + ", BlockAlign " + ToString( (DWORD)w.nBlockAlign )
					+ ", remainder " + ToString( w.nDataSize % w.nBlockAlign ) );
			if ( w.bFact && w.nFactSamples != nSamples )
				IssueAdd( "'fact' sample count differs from 'data' size / BlockAlign", RSP_WARN, "'fact': " + ToString( w.nFactSamples ) + ", 'data': " + ToString( nSamples ) );
		} else if ( !bFramed ) {
			if ( w.bFact ) {
				nSamples = w.nFactSamples;
				bSamples = true;
			} else
				IssueAdd( "Compressed format without 'fact' chunk", (w.nTag == WAVE_FORMAT_ALAW || w.nTag == WAVE_FORMAT_MULAW) ? RSP_INFO : RSP_WARN,
					"FormatTag 0x" + ToHexString( w.nTag ) + " " + GetAudioFormat( w.nTag ) );
		}
		double fDuration = -1.0;
		if ( bSamples && w.nSamplesPerSec > 0 )
			fDuration = (double)nSamples / w.nSamplesPerSec;
		else if ( w.nAvgBytesPerSec > 0 )
			fDuration = (double)w.nDataSize / w.nAvgBytesPerSec;
		if ( fDuration >= 0.0 )
			OSNodeCreateValue( hti, "Duration: " + FormatDuration( fDuration ) + (bSamples ? " (" + ToString( nSamples ) + " sample frames)" : std::string( " (estimated from AvgBytesPerSec)" )) );
	}
	if ( bSamples ) {
		for ( const auto& c : w.vCue ) {
			if ( c.fccChunk != FCC('data') && c.fccChunk != 0 )
				continue; // playlist ('wavl'/'slnt') positions are not resolved
			if ( c.nSampleOffset > nSamples || c.nPosition > nSamples )
				IssueAdd( "Cue point beyond the end of the audio data", RSP_WARN, "Cue ID " + ToString( c.nId ) + ": Position " + ToString( c.nPosition ) + ", SampleOffset "
					+ ToString( c.nSampleOffset ) + ", sample frames " + ToString( nSamples ) );
		}
		for ( const auto& l : w.vLoops ) {
			if ( l.nStart > l.nEnd )
				IssueAdd( "Sampler loop start after loop end", RSP_WARN, "Loop ID " + ToString( l.nId ) + ": Start " + ToString( l.nStart ) + ", End " + ToString( l.nEnd ) );
			if ( l.nStart > nSamples || l.nEnd > nSamples )
				IssueAdd( "Sampler loop beyond the end of the audio data", RSP_WARN, "Loop ID " + ToString( l.nId ) + ": Start " + ToString( l.nStart ) + ", End " + ToString( l.nEnd )
					+ ", sample frames " + ToString( nSamples ) );
		}
		for ( const auto& t : w.vLtxt ) {
			QWORD nStart = 0;
			for ( const auto& c : w.vCue ) {
				if ( c.nId == t.first ) {
					nStart = c.nSampleOffset;
					break;
				}
			}
			if ( nStart + t.second > nSamples )
				IssueAdd( "Labeled text ('ltxt') region beyond the end of the audio data", RSP_WARN, "Cue ID " + ToString( t.first ) + ": Start " + ToString( nStart ) + ", SampleLength "
					+ ToString( t.second ) + ", sample frames " + ToString( nSamples ) );
		}
	}
	if ( w.nDataCount > 0 && w.nDataSize > 0 ) {
		bool bNonPCM = false;
		const WORD nBytes = (w.nChannels > 0 && w.nBlockAlign % w.nChannels == 0) ? (WORD)(w.nBlockAlign / w.nChannels) : 0;
		if ( (w.nTag == WAVE_FORMAT_PCM || w.nTag == WAVE_FORMAT_DOLBY_AC3_SPDIF) && (nBytes == 2 || nBytes == 3) )
			bNonPCM = AnalyzeNonPCM( hti, w.nDataPos, w.nDataSize, w.nChannels, nBytes, w.nSamplesPerSec );
		if ( w.nTag == WAVE_FORMAT_MPEG || w.nTag == WAVE_FORMAT_MPEGLAYER3 || w.nTag == WAVE_FORMAT_AC3 || w.nTag == MEDIA_SUBTYPE_DTS )
			AnalyzeCompressed( hti, w.nDataPos, w.nDataSize, w.nTag );
		if ( bLinear && !bNonPCM && nBytes > 0 ) {
			PCMFMT f;
			f.nChannels = w.nChannels;
			f.nBytes = nBytes;
			f.nBits = w.nValidBits;
			f.bFloat = (w.nTag == 3);
			f.bUnsigned = (nBytes == 1 && !f.bFloat);
			f.fRate = w.nSamplesPerSec;
			AnalyzeLevels( hti, w.nDataPos, w.nDataSize, f );
		} else if ( bLinear && bNonPCM && Settings.nVerbosity >= 2 )
			OSNodeCreateValue( OSNodeCreate( hti, "Level Statistics" ), "Skipped, the PCM data carries non-PCM bursts" );
	}
	IssuesFlush( hti );
}

bool CRIFFSpecParser::RIFFDumpWaveMextChunk( int hti, DWORD nSize )
{
	const int htitmp = OSNodeCreate( hti, GetReadPos() - RIFF_CHUNKHEADERSIZE, "WAVE MPEG Audio Extension Chunk", FCC('mext'), nSize + RIFF_CHUNKHEADERSIZE );
	std::vector<BYTE> v;
	if ( !ReadChunkData( htitmp, nSize, v ) )
		return false;
	if ( v.size() == nSize ) {
		const BYTE* p = v.data();
		if ( nSize < 12 ) {
			OSNodeCreateAlert( htitmp, RSP_ERR, "Unknown Token Size<!" );
			DumpPayload( htitmp, p, nSize );
		} else {
			const WORD nInfo = RdW( p, false ), nFrame = RdW( p + 2, false ), nAnc = RdW( p + 4, false ), nAncDef = RdW( p + 6, false );
			const int htiinfo = OSNodeCreateValue( htitmp, "00 SoundInformation: 0x" + ToHexString( nInfo ) );
			OSNodeCreateValue( htiinfo, "Homogeneous sound data", (nInfo & 1) != 0 );
			OSNodeCreateValue( htiinfo, "Padding bit not used (always 0)", (nInfo & 2) != 0 );
			OSNodeCreateValue( htiinfo, "22.05/44.1 kHz frames with padding bit 0 (variable frame size)", (nInfo & 4) != 0 );
			OSNodeCreateValue( htiinfo, "Free format", (nInfo & 8) != 0 );
			OSNodeCreateValue( htitmp, "02 FrameSize: " + ToString( (DWORD)nFrame ) + ((nInfo & 1) ? "" : " (not homogeneous, informational)") );
			OSNodeCreateValue( htitmp, "04 AncillaryDataLength: " + ToString( (DWORD)nAnc ) );
			const int htianc = OSNodeCreateValue( htitmp, "06 AncillaryDataDef: 0x" + ToHexString( nAncDef ) );
			OSNodeCreateValue( htianc, "Energy of left channel present", (nAncDef & 1) != 0 );
			OSNodeCreateValue( htianc, "Private byte free for internal use", (nAncDef & 2) != 0 );
			OSNodeCreateValue( htianc, "Energy of right channel present", (nAncDef & 4) != 0 );
			if ( RdDW( p + 8, false ) != 0 )
				OSNodeCreateAlert( htitmp, RSP_INFO, "Reserved bytes are not zero" );
			if ( nSize > 12 ) {
				const int htitmp2 = OSNodeCreateAlert( htitmp, RSP_WARN, "Additional Data " + ToString( nSize - 12 ) );
				DumpPayload( htitmp2, p + 12, nSize - 12 );
			}
			if ( !m_w.bMext ) {
				m_w.bMext = true;
				m_w.nMextInfo = nInfo;
				m_w.nMextFrameSize = nFrame;
			}
		}
	}
	DWORD n = nSize;
	return ReadAlign( n );
}

// Dolby metadata chunk (Dolby "dbmd" in BWF): version, then segments id/size/payload/checksum until id 0
bool CRIFFSpecParser::RIFFDumpWaveDbmdChunk( int hti, DWORD nSize )
{
	const int htitmp = OSNodeCreate( hti, GetReadPos() - RIFF_CHUNKHEADERSIZE, "Dolby Metadata Chunk", FCC('dbmd'), nSize + RIFF_CHUNKHEADERSIZE );
	std::vector<BYTE> v;
	if ( !ReadChunkData( htitmp, nSize, v ) )
		return false;
	if ( v.size() == nSize ) {
		const BYTE* p = v.data();
		if ( nSize < 4 ) {
			OSNodeCreateAlert( htitmp, RSP_ERR, "Unknown Token Size<!" );
			DumpPayload( htitmp, p, nSize );
		} else {
			const DWORD nVersion = RdDW( p, false );
			OSNodeCreateValue( htitmp, "00 Version: 0x" + ToHexString( nVersion ) + " (" + ToString( nVersion >> 24 ) + "." + ToString( (nVersion >> 16) & 0xFF ) + "."
				+ ToString( (nVersion >> 8) & 0xFF ) + "." + ToString( nVersion & 0xFF ) + ")" );
			DWORD o = 4, nSeg = 0;
			bool bEnd = false;
			while ( o < nSize && nSeg < 1000 ) {
				const BYTE nId = p[o];
				if ( nId == 0 ) {
					bEnd = true;
					OSNodeCreateValue( htitmp, 3, ToString( o ) + " End of metadata (ID 0)" );
					if ( o + 1 < nSize )
						OSNodeCreateAlert( htitmp, RSP_INFO, "Additional Data " + ToString( nSize - o - 1 ) + " bytes after the end marker" );
					break;
				}
				if ( o + 3 > nSize ) {
					OSNodeCreateAlert( htitmp, RSP_ERR, "Segment header truncated at offset " + ToString( o ) );
					break;
				}
				const DWORD nSegSize = RdW( p + o + 1, false );
				const char* sName = "(unknown)";
				switch ( nId ) {
				case 1: sName = "(Dolby E metadata)"; break;
				case 3: sName = "(Dolby Digital metadata)"; break;
				case 7: sName = "(Dolby Digital Plus metadata)"; break;
				case 8: sName = "(Dolby Atmos metadata)"; break;
				case 9: sName = "(Dolby Atmos supplemental metadata)"; break;
				}
				const int htiseg = OSNodeCreateValue( htitmp, ToString( o ) + " Segment ID " + ToString( (DWORD)nId ) + " " + sName + ", Size " + ToString( nSegSize )
					+ (o + 3 + nSegSize < nSize ? ", Checksum 0x" + ToHexString( p[o + 3 + nSegSize] ) : std::string()) );
				if ( o + 3 + nSegSize + 1 > nSize ) {
					OSNodeCreateAlert( htiseg, RSP_ERR, "Segment exceeds the chunk size!" );
					break;
				}
				if ( Settings.nVerbosity >= 4 )
					DumpPayload( htiseg, p + o + 3, nSegSize );
				o += 3 + nSegSize + 1;
				++nSeg;
			}
			if ( !bEnd )
				OSNodeCreateAlert( htitmp, RSP_WARN, "No end marker (segment ID 0) found" );
		}
	}
	DWORD n = nSize;
	return ReadAlign( n );
}

// ---------------------------------------------------------------------------------------------------------------
// payload analysis

void CRIFFSpecParser::AnalyzeLevels( int hti, QWORD nPos, QWORD nSize, const PCMFMT& f )
{
	if ( Settings.nVerbosity < 2 || f.nChannels == 0 )
		return;
	const bool bSupported = f.bFloat ? (f.nBytes == 4 || f.nBytes == 8) : (f.nBytes >= 1 && f.nBytes <= 4);
	if ( !bSupported )
		return;
	const int htil = OSNodeCreate( hti, "Level Statistics" );
	if ( Settings.nFastmodeCount > 0 ) {
		OSNodeCreateValue( htil, "Skipped in fast mode" );
		return;
	}
	if ( f.nChannels > 256 ) {
		OSNodeCreateValue( htil, "Skipped, too many channels" );
		return;
	}
	if ( nPos >= GetReadFileSize() ) {
		OSNodeCreateValue( htil, "No audio data present" );
		return;
	}
	const DWORD nFrameBytes = (DWORD)f.nChannels * f.nBytes;
	QWORD nAvail = std::min<QWORD>( nSize, GetReadFileSize() - nPos );
	const QWORD nCap = 4ull * 1024 * 1024 * 1024;
	const bool bCapped = (nAvail > nCap);
	if ( bCapped )
		nAvail = nCap;
	const QWORD nFrames = nAvail / nFrameBytes;
	if ( nFrames == 0 ) {
		OSNodeCreateValue( htil, "No complete sample frame present" );
		return;
	}
	struct CH {
		double fPeak = 0.0, fSum = 0.0, fSumSq = 0.0;
		QWORD nPeakPos = 0, nCount = 0, nClipRun = 0, nClipEvents = 0, nClipSamples = 0, nFirst = (QWORD)-1, nLast = 0, nNaN = 0, nInf = 0, nOver = 0;
	};
	std::vector<CH> vCh( f.nChannels );
	const DWORD nBufFrames = std::max<DWORD>( 1u, (1u << 20) / nFrameBytes );
	std::vector<BYTE> vBuf( (size_t)nBufFrames * nFrameBytes );
	std::vector<double> vVal( (size_t)nBufFrames * f.nChannels );
	const int nBits = (f.nBits > 0 && f.nBits <= f.nBytes * 8) ? f.nBits : f.nBytes * 8;
	const double fScale = ldexp( 1.0, 1 - f.nBytes * 8 );
	const double fPosFS = 1.0 - ldexp( 1.0, 1 - nBits ); // positive full scale of the valid bits
	const double fSilence = 0.001; // -60 dBFS
	const bool bBE = f.bBigEndian;
	const DWORD nCh = f.nChannels;
	QWORD nDone = 0;
	while ( nDone < nFrames ) {
		const DWORD nNow = (DWORD)std::min<QWORD>( nBufFrames, nFrames - nDone );
		const DWORD nVals = nNow * nCh;
		if ( !PeekData( nPos + nDone * nFrameBytes, vBuf.data(), nNow * nFrameBytes ) )
			break;
		const BYTE* b = vBuf.data();
		double* o = vVal.data();
		if ( f.bFloat && f.nBytes == 4 ) {
			for ( DWORD i = 0; i < nVals; ++i )
				o[i] = RdF( b + i * 4, bBE );
		} else if ( f.bFloat ) {
			for ( DWORD i = 0; i < nVals; ++i )
				o[i] = RdD( b + i * 8, bBE );
		} else if ( f.nBytes == 1 ) {
			for ( DWORD i = 0; i < nVals; ++i )
				o[i] = (f.bUnsigned ? (int)b[i] - 128 : (int)(signed char)b[i]) * fScale;
		} else if ( f.nBytes == 2 ) {
			for ( DWORD i = 0; i < nVals; ++i )
				o[i] = (short)RdW( b + i * 2, bBE ) * fScale;
		} else if ( f.nBytes == 3 ) {
			for ( DWORD i = 0; i < nVals; ++i ) {
				const BYTE* s = b + i * 3;
				int x = bBE ? (s[0] << 16) | (s[1] << 8) | s[2] : (s[2] << 16) | (s[1] << 8) | s[0];
				if ( x & 0x800000 )
					x -= 0x1000000;
				o[i] = x * fScale;
			}
		} else {
			for ( DWORD i = 0; i < nVals; ++i )
				o[i] = (int)RdDW( b + i * 4, bBE ) * fScale;
		}
		for ( DWORD fr = 0; fr < nNow; ++fr ) {
			const QWORD nFrame = nDone + fr;
			const double* x = o + (size_t)fr * nCh;
			for ( DWORD c = 0; c < nCh; ++c ) {
				CH& ch = vCh[c];
				const double d = x[c];
				if ( f.bFloat && !std::isfinite( d ) ) {
					if ( std::isnan( d ) )
						++ch.nNaN;
					else
						++ch.nInf;
					ch.nClipRun = 0;
					continue;
				}
				const double a = fabs( d );
				if ( a > ch.fPeak ) {
					ch.fPeak = a;
					ch.nPeakPos = nFrame;
				}
				ch.fSum += d;
				ch.fSumSq += d * d;
				++ch.nCount;
				if ( f.bFloat ? (a >= 1.0) : (d >= fPosFS || d <= -1.0) ) {
					if ( a > 1.0 )
						++ch.nOver;
					if ( ++ch.nClipRun == 2 ) {
						++ch.nClipEvents;
						ch.nClipSamples += 2;
					} else if ( ch.nClipRun > 2 )
						++ch.nClipSamples;
				} else
					ch.nClipRun = 0;
				if ( a >= fSilence ) {
					if ( ch.nFirst == (QWORD)-1 )
						ch.nFirst = nFrame;
					ch.nLast = nFrame;
				}
			}
		}
		nDone += nNow;
	}
	const double fRate = (f.fRate > 0.0 && std::isfinite( f.fRate )) ? f.fRate : 0.0;
	OSNodeCreateValue( htil, "Analyzed: " + ToString( nDone ) + " sample frames" + (bCapped ? " (first 4 GB of the audio data only)" : "") + (nDone < nFrames ? " (read error)" : "")
		+ ", silence threshold -60 dBFS" );
	DWORD nLoudest = 0;
	double fMax = -1.0;
	for ( DWORD c = 0; c < nCh; ++c ) {
		const CH& ch = vCh[c];
		std::string s = "Channel " + ToString( c + 1 ) + ": Peak " + DbFS( ch.fPeak ) + " dBFS";
		if ( ch.fPeak > 0.0 )
			s += " at frame " + ToString( ch.nPeakPos ) + (fRate > 0.0 ? " (" + FixedN( (double)ch.nPeakPos / fRate, 3 ) + " s)" : std::string());
		double fDC = (ch.nCount > 0 ? 100.0 * ch.fSum / (double)ch.nCount : 0.0);
		if ( fabs( fDC ) < 0.0005 )
			fDC = 0.0; // no "-0.000"
		if ( ch.nCount > 0 )
			s += ", RMS " + DbFS( sqrt( ch.fSumSq / (double)ch.nCount ) ) + " dBFS, DC offset " + FixedN( fDC, 3 ) + " %FS";
		const int htic = OSNodeCreateValue( htil, s );
		if ( ch.nFirst == (QWORD)-1 )
			OSNodeCreateValue( htic, "Silent (below -60 dBFS)" );
		else if ( fRate > 0.0 )
			OSNodeCreateValue( htic, "Silence: " + FixedN( (double)ch.nFirst * 1000.0 / fRate, 1 ) + " ms at the start, " + FixedN( (double)(nDone - 1 - ch.nLast) * 1000.0 / fRate, 1 ) + " ms at the end" );
		if ( ch.nClipEvents > 0 )
			OSNodeCreateAlert( htic, RSP_INFO, ToString( ch.nClipEvents ) + " clip events (" + ToString( ch.nClipSamples ) + " consecutive full scale samples)" );
		if ( ch.nNaN > 0 || ch.nInf > 0 )
			OSNodeCreateAlert( htic, RSP_ERR, ToString( ch.nNaN ) + " NaN and " + ToString( ch.nInf ) + " infinite float samples" );
		if ( ch.nOver > 0 )
			OSNodeCreateAlert( htic, RSP_INFO, ToString( ch.nOver ) + " float samples exceed full scale (|x| > 1.0)" );
		if ( fabs( fDC ) > 1.0 )
			OSNodeCreateAlert( htic, RSP_INFO, "DC offset above 1 %FS" );
		if ( ch.fPeak > fMax ) {
			fMax = ch.fPeak;
			nLoudest = c;
		}
	}
	if ( nCh > 1 )
		OSNodeCreateValue( htil, "Max Peak: " + DbFS( fMax ) + " dBFS (Channel " + ToString( nLoudest + 1 ) + ")" );
}

// SMPTE 337M / IEC 61937 bursts and raw DTS (DTS-WAV) in PCM data, scans about the first second
bool CRIFFSpecParser::AnalyzeNonPCM( int hti, QWORD nPos, QWORD nSize, WORD nChannels, WORD nBytes, DWORD nRate )
{
	if ( nChannels < 2 || (nBytes != 2 && nBytes != 3) || nPos >= GetReadFileSize() )
		return false;
	const DWORD nFrameBytes = (DWORD)nChannels * nBytes;
	const DWORD nRateUse = (nRate >= 8000 && nRate <= 192000) ? nRate : 48000;
	const QWORD nAvail = std::min<QWORD>( nSize, GetReadFileSize() - nPos );
	const QWORD nScan = std::min<QWORD>( nAvail, std::min<QWORD>( (QWORD)nRateUse * nFrameBytes, 8u * 1024 * 1024 ) );
	const DWORD nFrames = (DWORD)(nScan / nFrameBytes);
	if ( nFrames < 4 )
		return false;
	std::vector<BYTE> v( (size_t)nFrames * nFrameBytes );
	if ( !PeekData( nPos, v.data(), (DWORD)v.size() ) )
		return false;
	const BYTE* d = v.data();
	auto Word = [d, nFrameBytes, nBytes]( DWORD nFrame, DWORD nChannel ) -> DWORD {
		const BYTE* b = d + (size_t)nFrame * nFrameBytes + nChannel * nBytes;
		return nBytes == 2 ? (DWORD)b[0] | ((DWORD)b[1] << 8) : (DWORD)b[0] | ((DWORD)b[1] << 8) | ((DWORD)b[2] << 16);
	};
	auto Swap16 = []( DWORD w ) -> DWORD { return ((w & 0xFF) << 8) | ((w >> 8) & 0xFF); };
	struct BURST { DWORD nFrame, nPair, nPc, nPd, nBits, nShift; bool bSwap; };
	std::vector<BURST> vB;
	const DWORD nPairs = std::min<DWORD>( nChannels / 2u, 8u );
	for ( DWORD pr = 0; pr < nPairs; ++pr ) {
		DWORD nInPair = 0;
		for ( DWORD fr = 0; fr + 1 < nFrames && nInPair < 4096; ++fr ) {
			const DWORD a = Word( fr, pr * 2 ), b = Word( fr, pr * 2 + 1 );
			BURST x = { fr, pr, 0, 0, 0, 0, false };
			if ( nBytes == 2 ) {
				if ( a == 0xF872 && b == 0x4E1F )
					x.nBits = 16;
				else if ( a == 0x72F8 && b == 0x1F4E ) {
					x.nBits = 16;
					x.bSwap = true;
				}
			} else {
				if ( a == 0xF87200 && b == 0x4E1F00 ) {
					x.nBits = 16;
					x.nShift = 8;
				} else if ( a == 0x6F8720 && b == 0x54E1F0 ) {
					x.nBits = 20;
					x.nShift = 4;
				} else if ( a == 0x96F872 && b == 0xA54E1F )
					x.nBits = 24;
			}
			if ( x.nBits == 0 )
				continue;
			x.nPc = Word( fr + 1, pr * 2 ) >> x.nShift;
			x.nPd = Word( fr + 1, pr * 2 + 1 ) >> x.nShift;
			if ( x.bSwap ) {
				x.nPc = Swap16( x.nPc );
				x.nPd = Swap16( x.nPd );
			}
			vB.push_back( x );
			++nInPair;
			++fr; // Pc/Pd frame
		}
	}
	const QWORD nTotalFrames = nSize / nFrameBytes;
	bool bFound = false;
	for ( DWORD pr = 0; pr < nPairs; ++pr ) {
		std::vector<const BURST*> vp;
		for ( const auto& b : vB ) {
			if ( b.nPair == pr )
				vp.push_back( &b );
		}
		if ( vp.empty() )
			continue;
		const BURST* b0 = vp[0];
		for ( const BURST* b : vp ) {
			const DWORD t = b->nPc & 0x1F;
			if ( t != 0 && t != 3 ) {
				b0 = b;
				break;
			}
		}
		const DWORD nType = b0->nPc & 0x1F;
		if ( vp.size() < 2 && (nType == 0 || nType == 3 || b0->nPd == 0) )
			continue; // a single sync word without plausible burst info is not conclusive
		// first payload words as big endian byte stream (16 bit mode)
		std::vector<BYTE> vPay;
		const DWORD nFirstWord = (b0->nFrame + 2 < nFrames) ? (b0->bSwap ? Swap16( Word( b0->nFrame + 2, pr * 2 ) ) : Word( b0->nFrame + 2, pr * 2 ) >> b0->nShift) : 0;
		if ( b0->nBits == 16 ) {
			for ( DWORD k = 0; k < 128 && b0->nFrame + 2 + k / 2 < nFrames; ++k ) {
				DWORD w = Word( b0->nFrame + 2 + k / 2, pr * 2 + (k & 1) ) >> b0->nShift;
				if ( b0->bSwap )
					w = Swap16( w );
				vPay.push_back( (BYTE)(w >> 8) );
				vPay.push_back( (BYTE)w );
			}
		}
		RSPAudioFrame f;
		bool bDecoded = false, bIEC = false;
		if ( !vPay.empty() ) {
			switch ( nType ) {
			case 1: case 16: case 21:
				bDecoded = RSPDecodeAC3( vPay.data(), (DWORD)vPay.size(), f );
				break;
			case 4: case 5: case 6: case 8: case 9:
				bDecoded = RSPDecodeMPA( vPay.data(), (DWORD)vPay.size(), f );
				break;
			case 11: case 12: case 13: case 17:
				for ( DWORD o = 0; o + 12 <= vPay.size() && o < 64 && !bDecoded; o += 2 ) {
					if ( codec::DtsSyncKind( vPay.data() + o, (DWORD)vPay.size() - o ) == 0 )
						bDecoded = RSPDecodeDTS( vPay.data() + o, (DWORD)vPay.size() - o, f );
				}
				bIEC = bDecoded;
				break;
			}
		}
		if ( b0->nBits == 16 && (nType == 14 || nType == 15 || (nType >= 17 && nType <= 23)) )
			bIEC = true;
		const std::string sName = RSPBurstTypeName( nType, bIEC );
		const std::string sStd = (b0->nBits != 16) ? "SMPTE 337M" : (bIEC ? "IEC 61937" : ((nType == 2 || nType == 10 || nType == 11 || nType == 16 || nType >= 26) ? "SMPTE 337M" : "SMPTE 337M / IEC 61937"));
		const bool bPdBytes = bIEC && (nType == 21 || nType == 22);
		DWORD nPeriodMin = 0, nPeriodMax = 0;
		for ( size_t i = 1; i < vp.size(); ++i ) {
			const DWORD nPeriod = vp[i]->nFrame - vp[i - 1]->nFrame;
			if ( nPeriodMin == 0 || nPeriod < nPeriodMin )
				nPeriodMin = nPeriod;
			if ( nPeriod > nPeriodMax )
				nPeriodMax = nPeriod;
		}
		const int htin = OSNodeCreate( hti, "Non-PCM Payload (Channels " + ToString( pr * 2 + 1 ) + "/" + ToString( pr * 2 + 2 ) + ")" );
		OSNodeCreateAlert( htin, RSP_WARN, "PCM track carries non-PCM data: " + sName + " (" + sStd + ", " + ToString( b0->nBits ) + "-bit mode" + (b0->bSwap ? ", byte-swapped" : "") + ")" );
		std::string s = "Bursts: " + ToString( vp.size() ) + " in the first " + FixedN( nFrames * 1000.0 / nRateUse, 0 ) + " ms";
		if ( nPeriodMin > 0 )
			s += ", period " + ToString( nPeriodMin ) + (nPeriodMax != nPeriodMin ? ".." + ToString( nPeriodMax ) : std::string()) + " frames (" + FixedN( nPeriodMin * 1000.0 / nRateUse, 2 ) + " ms)";
		OSNodeCreateValue( htin, s );
		OSNodeCreateValue( htin, "First burst at frame " + ToString( b0->nFrame ) + ": Pc 0x" + ToHexString( (WORD)b0->nPc ) + " (data_type " + ToString( nType ) + ", data_mode " + ToString( (b0->nPc >> 5) & 3 )
			+ ", error_flag " + ToString( (b0->nPc >> 7) & 1 ) + ", data_type_dependent " + ToString( (b0->nPc >> 8) & 0x1F ) + ", data_stream_number " + ToString( (b0->nPc >> 13) & 7 )
			+ "), Pd " + ToString( b0->nPd ) + (bPdBytes ? " bytes" : " bits") );
		if ( 16 + 4 * ((b0->nPc >> 5) & 3) != b0->nBits && nType != 0 && !bIEC )
			IssueAdd( "SMPTE 337M data_mode differs from the sync word size", RSP_WARN, "data_mode " + ToString( (b0->nPc >> 5) & 3 ) + ", " + ToString( b0->nBits ) + "-bit sync words" );
		if ( (b0->nPc >> 7) & 1 )
			IssueAdd( "Burst error_flag set", RSP_WARN, "Burst at frame " + ToString( b0->nFrame ) );
		if ( bDecoded )
			OSNodeCreateValue( htin, "Payload: " + f.sDesc );
		if ( nType == 28 ) {
			static const DWORD tSync[3] = { 0x078E, 0x0788E, 0x07888E }; // Dolby E sync word per bit depth
			const DWORD nMode = (b0->nBits - 16) / 4;
			if ( nMode < 3 && (nFirstWord & ((1u << b0->nBits) - 1u)) == tSync[nMode] )
				OSNodeCreateValue( htin, "Dolby E sync word found" );
		}
		const QWORD nPayloadFrames = ((QWORD)b0->nPd * (bPdBytes ? 8u : 1u) + 2 * b0->nBits - 1) / (2 * b0->nBits);
		if ( nPeriodMin > 0 && nPayloadFrames + 2 > nPeriodMin )
			IssueAdd( "Burst length (Pd) exceeds the burst period", RSP_WARN, "Pd " + ToString( b0->nPd ) + " = " + ToString( nPayloadFrames ) + " frames, period " + ToString( nPeriodMin ) + " frames" );
		else if ( nPeriodMin == 0 && b0->nFrame + 2 + nPayloadFrames > nTotalFrames )
			IssueAdd( "Burst length (Pd) exceeds the audio data", RSP_WARN, "Pd " + ToString( b0->nPd ) + " = " + ToString( nPayloadFrames ) + " frames, " + ToString( nTotalFrames ) + " frames present" );
		bFound = true;
	}
	if ( bFound )
		return true;

	// raw DTS (DTS-WAV/DTS-CD): 14 or 16 bit DTS words in a 16 bit stereo PCM stream
	if ( nBytes != 2 || nChannels != 2 )
		return false;
	int nKind = -1;
	DWORD nFirst = 0, nSecond = 0, nCount = 0;
	for ( DWORD i = 0; i + 6 <= (DWORD)v.size(); i += 2 ) {
		if ( d[i] != 0x7F && d[i] != 0xFE && d[i] != 0x1F && d[i] != 0xFF )
			continue;
		const int k = codec::DtsSyncKind( d + i, (DWORD)v.size() - i );
		if ( k < 0 || (nKind >= 0 && k != nKind) )
			continue;
		if ( nKind < 0 ) {
			nKind = k;
			nFirst = i;
		} else if ( nCount == 1 )
			nSecond = i;
		++nCount;
	}
	if ( nCount < 2 )
		return false;
	const int htin = OSNodeCreate( hti, "Non-PCM Payload" );
	OSNodeCreateAlert( htin, RSP_WARN, "PCM track carries non-PCM data: DTS (raw " + std::string( codec::DtsSyncKindName( nKind ) ) + ", DTS-WAV/DTS-CD)" );
	OSNodeCreateValue( htin, "Sync words: " + ToString( nCount ) + " in the first " + ToString( (DWORD)v.size() ) + " bytes, first at offset " + ToString( nFirst ) + ", distance " + ToString( nSecond - nFirst ) + " bytes" );
	std::vector<BYTE> vCore;
	codec::DtsNormalize( d + nFirst, (DWORD)v.size() - nFirst, nKind, vCore );
	RSPAudioFrame f;
	if ( RSPDecodeDTS( vCore.data(), (DWORD)vCore.size(), f ) )
		OSNodeCreateValue( htin, "First frame: " + f.sDesc + (nKind >= 2 ? " (" + ToString( f.nFrameSize * 8 / 7 ) + " bytes in the 14-bit stream)" : std::string()) );
	return true;
}

// first frame header of compressed WAVE data (MPEG audio, AC-3, DTS) compared with 'fmt '
void CRIFFSpecParser::AnalyzeCompressed( int hti, QWORD nPos, QWORD nSize, WORD nTag )
{
	if ( nPos >= GetReadFileSize() )
		return;
	const DWORD n = (DWORD)std::min<QWORD>( std::min<QWORD>( nSize, GetReadFileSize() - nPos ), 64 * 1024 );
	if ( n < 8 )
		return;
	std::vector<BYTE> v( n );
	if ( !PeekData( nPos, v.data(), n ) )
		return;
	const BYTE* p = v.data();
	RSPAudioFrame f;
	DWORD nOffset = (DWORD)-1;
	std::string sCodec;
	codec::EAudio eAudio = codec::EAudio::Unknown; // codec for the whole stream analysis (not for byte-swapped or 14 bit data)
	if ( nTag == WAVE_FORMAT_MPEG || nTag == WAVE_FORMAT_MPEGLAYER3 ) {
		sCodec = "MPEG audio";
		nOffset = RSPFindMPA( p, n, f );
		eAudio = codec::EAudio::Mpa;
		if ( nOffset != (DWORD)-1 ) {
			if ( nTag == WAVE_FORMAT_MPEGLAYER3 && f.nLayer != 3 )
				IssueAdd( "MPEG audio layer differs from FormatTag 0x0055 (MPEG Layer 3)", RSP_WARN, "Frame header Layer " + ToString( f.nLayer ) );
			if ( nTag == WAVE_FORMAT_MPEG && m_w.nMpegLayer != 0 && m_w.nMpegLayer != (1u << (f.nLayer - 1)) )
				IssueAdd( "MPEG audio layer differs from the HeadLayer in 'fmt '", RSP_WARN, "HeadLayer " + ToString( (DWORD)m_w.nMpegLayer ) + ", frame header Layer " + ToString( f.nLayer ) );
			if ( m_w.bMext && (m_w.nMextInfo & 1) && f.nFrameSize > 0 && ((DWORD)m_w.nMextFrameSize + 1u < f.nFrameSize || (DWORD)m_w.nMextFrameSize > f.nFrameSize + 1u) )
				IssueAdd( "'mext' FrameSize differs from the first frame", RSP_WARN, "'mext' " + ToString( (DWORD)m_w.nMextFrameSize ) + ", frame " + ToString( f.nFrameSize ) );
		}
	} else if ( nTag == WAVE_FORMAT_AC3 ) {
		sCodec = "AC-3";
		for ( DWORD i = 0; i + 8 <= n && nOffset == (DWORD)-1; ++i ) {
			if ( p[i] == 0x0B && p[i + 1] == 0x77 && RSPDecodeAC3( p + i, n - i, f ) ) {
				nOffset = i;
				eAudio = codec::EAudio::Ac3;
			} else if ( p[i] == 0x77 && p[i + 1] == 0x0B && (i & 1) == 0 ) {
				std::vector<BYTE> sw;
				for ( DWORD k = i; k + 1 < n && sw.size() < 64; k += 2 ) {
					sw.push_back( p[k + 1] );
					sw.push_back( p[k] );
				}
				if ( RSPDecodeAC3( sw.data(), (DWORD)sw.size(), f ) ) {
					nOffset = i;
					IssueAdd( "AC-3 data is byte-swapped (16 bit little endian words)", RSP_INFO, "" );
				}
			}
		}
	} else if ( nTag == MEDIA_SUBTYPE_DTS ) {
		sCodec = "DTS";
		for ( DWORD i = 0; i + 12 <= n && nOffset == (DWORD)-1; ++i ) {
			const int k = codec::DtsSyncKind( p + i, n - i );
			if ( k < 0 )
				continue;
			std::vector<BYTE> vCore;
			codec::DtsNormalize( p + i, n - i, k, vCore );
			if ( RSPDecodeDTS( vCore.data(), (DWORD)vCore.size(), f ) ) {
				nOffset = i;
				if ( k == 0 )
					eAudio = codec::EAudio::Dts;
				else
					IssueAdd( "DTS stream is not 16-bit big endian", RSP_INFO, codec::DtsSyncKindName( k ) );
			}
		}
	} else
		return;
	if ( nOffset == (DWORD)-1 ) {
		IssueAdd( "No " + sCodec + " frame header found at the start of the 'data' chunk", RSP_WARN, "Searched " + ToString( n ) + " bytes" );
		return;
	}
	const int htip = OSNodeCreate( hti, "Payload Analysis" );
	OSNodeCreateValue( htip, "First frame at data offset " + ToString( nOffset ) + ": " + f.sDesc );
	if ( nOffset > 0 )
		IssueAdd( "'data' does not start with a frame header", RSP_INFO, "First " + sCodec + " frame header at offset " + ToString( nOffset ) );
	if ( f.nSampleRate != 0 && m_w.nSamplesPerSec != f.nSampleRate )
		IssueAdd( "Sample rate in 'fmt ' differs from the first frame header", RSP_WARN, "'fmt ' " + ToString( m_w.nSamplesPerSec ) + " Hz, frame " + ToString( f.nSampleRate ) + " Hz" );
	if ( f.nChannels != 0 && m_w.nChannels != f.nChannels )
		IssueAdd( "Channels in 'fmt ' differ from the first frame header", (nTag == WAVE_FORMAT_MPEG || nTag == WAVE_FORMAT_MPEGLAYER3) ? RSP_WARN : RSP_INFO,
			"'fmt ' " + ToString( (DWORD)m_w.nChannels ) + ", frame " + ToString( f.nChannels ) );
	// BlockAlign >= 960 (samples per frame) and AvgBytesPerSec 0: 'fmt ' written for VBR MP3 (e.g. by ffmpeg), the stream decides
	const bool bVbrHeader = (nTag == WAVE_FORMAT_MPEGLAYER3 && m_w.nBlockAlign >= 960);
	if ( eAudio == codec::EAudio::Unknown || Settings.nFastmodeCount > 0 ) {
		if ( bVbrHeader )
			IssueAdd( "'fmt ' is written for variable bit rate MP3 (BlockAlign " + ToString( (DWORD)m_w.nBlockAlign ) + ")", RSP_INFO, "Stream not analysed" );
		return;
	}
	// the whole 'data' chunk through the codec module: frames, duration, bit rate, CRC, sync losses
	const std::unique_ptr<codec::CAudioStream> pAudio = codec::CreateAudioStream( eAudio );
	pAudio->SetUnit( "block" );
	const QWORD nTotal = std::min<QWORD>( nSize, GetReadFileSize() - nPos );
	std::vector<BYTE> vBlock( 1024 * 1024 );
	for ( QWORD nDone = 0; nDone < nTotal; ) {
		const DWORD nRead = (DWORD)std::min<QWORD>( vBlock.size(), nTotal - nDone );
		if ( !PeekData( nPos + nDone, vBlock.data(), nRead ) )
			break;
		pAudio->Stream( std::span<const BYTE>( vBlock.data(), nRead ) );
		nDone += nRead;
	}
	pAudio->StreamEnd();
	const int hc = OSNodeCreateValue( htip, std::string( codec::AudioName( eAudio ) ) + " analysis: " + pAudio->SummaryLine() );
	codec::CCodecOutput out;
	pAudio->Summary( out );
	EmitCodecOutput( hc, out );
	if ( bVbrHeader && pAudio->SummaryLine().find( " CBR" ) != std::string::npos )
		OSNodeCreateAlert( hc, CIOService::EPRIORITY::EP_INFO, "'fmt ' is written for variable bit rate MP3 (BlockAlign " + ToString( (DWORD)m_w.nBlockAlign ) + ", AvgBytesPerSec " + ToString( m_w.nAvgBytesPerSec ) + "), the stream has a constant bit rate." );
}

// ---------------------------------------------------------------------------------------------------------------
// AIFF/AIFC

bool CRIFFSpecParser::RIFFDumpAiffSsndChunk( int hti, DWORD nSize )
{
	const int htitmp = OSNodeCreate( hti, GetReadPos() - RIFF_CHUNKHEADERSIZE, "AIFF Sound Data Chunk", FCC('SSND'), nSize + RIFF_CHUNKHEADERSIZE );
	if ( nSize < 8 ) {
		OSNodeCreateAlert( htitmp, RSP_ERR, "Unknown Token Size<!" );
		return nSize == 0 || ReadSeekFwdDump( Aligned( nSize ), htitmp );
	}
	BYTE b[8];
	if ( !ReadBytes( b, sizeof( b ), htitmp ) )
		return false;
	const DWORD nOffset = RdDW( b, true ), nBlockSize = RdDW( b + 4, true );
	int htiv = OSNodeCreateValue( htitmp, "00 Offset: " + ToString( nOffset ) );
	if ( nOffset > nSize - 8 )
		OSNodeCreateAlert( htiv, RSP_ERR, "Offset exceeds the chunk size!" );
	htiv = OSNodeCreateValue( htitmp, "04 BlockSize: " + ToString( nBlockSize ) );
	if ( nBlockSize != 0 && nOffset % nBlockSize != 0 )
		OSNodeCreateAlert( htiv, RSP_INFO, "Offset is not a multiple of BlockSize" );
	const DWORD nSkip = std::min<DWORD>( nOffset, nSize - 8 );
	if ( !m_a.bSsnd ) {
		m_a.bSsnd = true;
		m_a.nDataPos = GetReadPos() + nSkip;
		m_a.nDataSize = nSize - 8 - nSkip;
	} else
		IssueAdd( "Multiple 'SSND' chunks, only the first one is analyzed", RSP_WARN, "" );
	DWORD n = nSize - 8;
	if ( !ReadSeekFwdDump( n, htitmp ) )
		return false;
	n = nSize;
	return ReadAlign( n );
}

bool CRIFFSpecParser::RIFFDumpAiffMarkChunk( int hti, DWORD nSize )
{
	const int htitmp = OSNodeCreate( hti, GetReadPos() - RIFF_CHUNKHEADERSIZE, "AIFF Marker Chunk", FCC('MARK'), nSize + RIFF_CHUNKHEADERSIZE );
	std::vector<BYTE> v;
	if ( !ReadChunkData( htitmp, nSize, v ) )
		return false;
	if ( v.size() == nSize ) {
		const BYTE* p = v.data();
		if ( nSize < 2 ) {
			OSNodeCreateAlert( htitmp, RSP_ERR, "Unknown Token Size<!" );
			DumpPayload( htitmp, p, nSize );
		} else {
			const WORD nCount = RdW( p, true );
			OSNodeCreateValue( htitmp, "00 NumMarkers: " + ToString( (DWORD)nCount ) );
			const DWORD nMax = (Settings.nVerbosity >= 4 ? (DWORD)-1 : Settings.nTraceIdx1Entries);
			DWORD o = 2, i = 0;
			for ( ; i < nCount && o + 7 <= nSize; ++i ) {
				const WORD nId = RdW( p + o, true );
				const DWORD nPosition = RdDW( p + o + 2, true );
				const DWORD nLen = p[o + 6];
				const std::string sName = CID3Parser::StringFromLatin1( p + o + 7, std::min<DWORD>( nLen, nSize - o - 7 ) );
				if ( i < nMax )
					OSNodeCreateValue( htitmp, ToString( o ) + " Marker #" + ToString( i + 1 ) + ": ID " + ToString( (DWORD)nId ) + ", Position " + ToString( nPosition ) + ", Name \"" + sName + "\"" );
				if ( m_a.vMarkers.size() < 10000 )
					m_a.vMarkers.push_back( std::make_pair( nId, nPosition ) );
				o += 7 + nLen + ((nLen & 1) == 0 ? 1 : 0); // pstring (count byte + text) padded to an even length
			}
			if ( i > nMax )
				OSNodeCreateValue( htitmp, "... (" + ToString( i - nMax ) + " more markers)" );
			if ( i < nCount )
				OSNodeCreateAlert( htitmp, RSP_ERR, "NumMarkers exceeds the chunk size, " + ToString( i ) + " markers present" );
			else if ( o < nSize )
				OSNodeCreateAlert( htitmp, RSP_WARN, "Additional Data " + ToString( nSize - o ) );
		}
	}
	DWORD n = nSize;
	return ReadAlign( n );
}

bool CRIFFSpecParser::RIFFDumpAiffInstChunk( int hti, DWORD nSize )
{
	const int htitmp = OSNodeCreate( hti, GetReadPos() - RIFF_CHUNKHEADERSIZE, "AIFF Instrument Chunk", FCC('INST'), nSize + RIFF_CHUNKHEADERSIZE );
	std::vector<BYTE> v;
	if ( !ReadChunkData( htitmp, nSize, v ) )
		return false;
	if ( v.size() == nSize ) {
		const BYTE* p = v.data();
		if ( nSize < 20 ) {
			OSNodeCreateAlert( htitmp, RSP_ERR, "Unknown Token Size<!" );
			DumpPayload( htitmp, p, nSize );
		} else {
			static constexpr const char* sModes[3] = { "No Looping", "Forward Looping", "Forward/Backward Looping" };
			OSNodeCreateValue( htitmp, "00 BaseNote: " + ToString( (DWORD)p[0] ) );
			OSNodeCreateValue( htitmp, "01 Detune: " + ToString( (int)(signed char)p[1] ) + " cents" );
			OSNodeCreateValue( htitmp, "02 Note Range: " + ToString( (DWORD)p[2] ) + ".." + ToString( (DWORD)p[3] ) );
			OSNodeCreateValue( htitmp, "04 Velocity Range: " + ToString( (DWORD)p[4] ) + ".." + ToString( (DWORD)p[5] ) );
			OSNodeCreateValue( htitmp, "06 Gain: " + ToString( (int)(short)RdW( p + 6, true ) ) + " dB" );
			m_a.bInst = true;
			for ( int k = 0; k < 2; ++k ) {
				const WORD nMode = RdW( p + 8 + k * 6, true ), nBegin = RdW( p + 10 + k * 6, true ), nEnd = RdW( p + 12 + k * 6, true );
				OSNodeCreateValue( htitmp, (k == 0 ? "08 SustainLoop: PlayMode " : "14 ReleaseLoop: PlayMode ") + ToString( (DWORD)nMode ) + " (" + (nMode < 3 ? sModes[nMode] : "undefined")
					+ "), Begin Marker " + ToString( (DWORD)nBegin ) + ", End Marker " + ToString( (DWORD)nEnd ) );
				m_a.nLoop[k][0] = nMode;
				m_a.nLoop[k][1] = nBegin;
				m_a.nLoop[k][2] = nEnd;
			}
			if ( nSize > 20 )
				OSNodeCreateAlert( htitmp, RSP_WARN, "Additional Data " + ToString( nSize - 20 ) );
		}
	}
	DWORD n = nSize;
	return ReadAlign( n );
}

void CRIFFSpecParser::AiffFinish( int hti )
{
	const AIFFSTATE& a = m_a;
	if ( !a.bComm ) {
		if ( a.bSsnd )
			IssueAdd( "'SSND' chunk without 'COMM' chunk", RSP_ERR, "" );
		IssuesFlush( hti );
		return;
	}
	if ( a.bAIFC && !a.bFver )
		IssueAdd( "AIFC file without the mandatory 'FVER' chunk", RSP_WARN, "" );
	const FOURCC fcc = a.bAIFC ? a.fccComp : FCC('NONE');
	DWORD nBytes = 0;
	bool bPCM = false, bFloat = false, bLE = false, bUnsigned = false;
	switch ( fcc ) {
	case FCC('NONE'): case FCC('twos'): nBytes = (a.nBits + 7u) / 8u; bPCM = true; break;
	case FCC('sowt'): nBytes = (a.nBits + 7u) / 8u; bPCM = true; bLE = true; break;
	case FCC('raw '): nBytes = (a.nBits + 7u) / 8u; bPCM = true; bUnsigned = true; break;
	case FCC('in24'): nBytes = 3; bPCM = true; break;
	case FCC('in32'): nBytes = 4; bPCM = true; break;
	case FCC('fl32'): case FCC('FL32'): nBytes = 4; bPCM = true; bFloat = true; break;
	case FCC('fl64'): case FCC('FL64'): nBytes = 8; bPCM = true; bFloat = true; break;
	}
	if ( a.bSsnd ) {
		QWORD nMin = 0, nMax = 0;
		bool bCheck = (a.nBits > 0 || !bPCM);
		std::string sCalc;
		if ( bPCM ) {
			nMin = nMax = (QWORD)a.nFrames * a.nChannels * nBytes;
			sCalc = "SampleFrames " + ToString( a.nFrames ) + " * Channels " + ToString( (DWORD)a.nChannels ) + " * " + ToString( nBytes ) + " bytes = " + ToString( nMin );
		} else if ( fcc == FCC('alaw') || fcc == FCC('ALAW') || fcc == FCC('ulaw') || fcc == FCC('ULAW') ) {
			nMin = nMax = (QWORD)a.nFrames * a.nChannels;
			sCalc = "SampleFrames " + ToString( a.nFrames ) + " * Channels " + ToString( (DWORD)a.nChannels ) + " = " + ToString( nMin );
		} else if ( fcc == FCC('ima4') ) { // SampleFrames counts either packets (64 frames, 34 bytes) or sample frames
			const QWORD n1 = ((QWORD)a.nFrames + 63) / 64 * 34 * a.nChannels, n2 = (QWORD)a.nFrames * 34 * a.nChannels;
			nMin = std::min<QWORD>( n1, n2 );
			nMax = std::max<QWORD>( n1, n2 );
			sCalc = "IMA4 packets of 34 bytes: " + ToString( nMin ) + " or " + ToString( nMax );
		} else
			bCheck = false;
		if ( bCheck && a.nDataSize < nMin )
			IssueAdd( "'SSND' sound data smaller than announced by 'COMM'", RSP_ERR, sCalc + " bytes expected, " + ToString( a.nDataSize ) + " present" );
		else if ( bCheck && a.nDataSize > nMax )
			IssueAdd( "'SSND' sound data larger than announced by 'COMM'", RSP_WARN, sCalc + " bytes expected, " + ToString( a.nDataSize ) + " present" );
	} else if ( a.nFrames > 0 )
		IssueAdd( "'COMM' announces sample frames but there is no 'SSND' chunk", RSP_ERR, ToString( a.nFrames ) + " sample frames" );
	if ( a.fRate > 0.0 && std::isfinite( a.fRate ) )
		OSNodeCreateValue( hti, "Duration: " + FormatDuration( a.nFrames / a.fRate ) + " (" + ToString( a.nFrames ) + " sample frames)" );
	for ( const auto& m : a.vMarkers ) {
		if ( m.second > a.nFrames )
			IssueAdd( "Marker position beyond 'COMM' SampleFrames", RSP_WARN, "Marker ID " + ToString( (DWORD)m.first ) + ": Position " + ToString( m.second ) + ", SampleFrames " + ToString( a.nFrames ) );
	}
	if ( a.bInst ) {
		for ( int k = 0; k < 2; ++k ) {
			if ( a.nLoop[k][0] == 0 )
				continue;
			const std::string sLoop = (k == 0 ? "SustainLoop" : "ReleaseLoop");
			DWORD nPos[2] = {};
			bool bFound[2] = {};
			for ( int j = 0; j < 2; ++j ) {
				for ( const auto& m : a.vMarkers ) {
					if ( m.first == a.nLoop[k][1 + j] ) {
						bFound[j] = true;
						nPos[j] = m.second;
						break;
					}
				}
				if ( !bFound[j] )
					IssueAdd( "'INST' loop refers to a missing marker", RSP_WARN, sLoop + (j == 0 ? " Begin Marker " : " End Marker ") + ToString( (DWORD)a.nLoop[k][1 + j] ) );
			}
			if ( bFound[0] && bFound[1] && nPos[0] > nPos[1] )
				IssueAdd( "'INST' loop begin marker after the end marker", RSP_WARN, sLoop + ": " + ToString( nPos[0] ) + " > " + ToString( nPos[1] ) );
		}
	}
	if ( bPCM && a.bSsnd && nBytes > 0 && nBytes <= 8 ) {
		PCMFMT f;
		f.nChannels = a.nChannels;
		f.nBytes = (WORD)nBytes;
		f.nBits = a.nBits;
		f.bFloat = bFloat;
		f.bBigEndian = !bLE;
		f.bUnsigned = bUnsigned;
		f.fRate = a.fRate;
		AnalyzeLevels( hti, a.nDataPos, a.nDataSize, f );
	}
	IssuesFlush( hti );
}

// ---------------------------------------------------------------------------------------------------------------
// Sony Wave64: GUID chunk ids, 64 bit sizes including the 24 byte header, 8 byte alignment

static const BYTE s_W64Riff[16] = { 0x72, 0x69, 0x66, 0x66, 0x2E, 0x91, 0xCF, 0x11, 0xA5, 0xD6, 0x28, 0xDB, 0x04, 0xC1, 0x00, 0x00 };
static const BYTE s_W64List[16] = { 0x6C, 0x69, 0x73, 0x74, 0x2F, 0x91, 0xCF, 0x11, 0xA5, 0xD6, 0x28, 0xDB, 0x04, 0xC1, 0x00, 0x00 };
static const BYTE s_W64Wave[16] = { 0x77, 0x61, 0x76, 0x65, 0xF3, 0xAC, 0xD3, 0x11, 0x8C, 0xD1, 0x00, 0xC0, 0x4F, 0x8E, 0xDB, 0x8A };
static const BYTE s_W64Marker[16] = { 0x56, 0x62, 0xF7, 0xAB, 0x2D, 0x39, 0xD2, 0x11, 0x86, 0xC7, 0x00, 0xC0, 0x4F, 0x8E, 0xDB, 0x8A };
static const BYTE s_W64Summary[16] = { 0xBC, 0x94, 0x5F, 0x92, 0x5A, 0x52, 0xD2, 0x11, 0x86, 0xDC, 0x00, 0xC0, 0x4F, 0x8E, 0xDB, 0x8A };

bool CRIFFSpecParser::W64IsHeader() // 'riff' already read
{
	BYTE b[12];
	return PeekData( GetReadPos(), b, sizeof( b ) ) && memcmp( b, s_W64Riff + 4, sizeof( b ) ) == 0;
}

bool CRIFFSpecParser::W64ReadFile( int hti ) // 'riff' already read
{
	const QWORD nStart = GetReadPos() - 4;
	SetParams( false, false ); // little endian, the 8 byte alignment is handled here
	BYTE h[36]; // rest of the 'riff' GUID, size, form GUID
	if ( GetReadFileSize() - GetReadPos() < sizeof( h ) ) {
		OSNodeCreateAlert( hti, RSP_ERR, "Wave64 header truncated!" );
		ReadSeekFwdDump( GetReadFileSize() - GetReadPos(), hti );
		return false;
	}
	if ( !ReadBytes( h, sizeof( h ), hti ) )
		return false;
	QWORD nRiffSize = RdQW( h + 12, false );
	const bool bWave = (memcmp( h + 20, s_W64Wave, 16 ) == 0);
	m_sType = ".W64 (Sony Wave64)";
	const int htitmp = OSNodeCreate( hti, nStart, "Wave64 RIFF Chunk", "'riff'", nRiffSize, bWave ? std::string( "'wave'" ) : GuidString( h + 20 ) );
	OSNodeCreateValue( htitmp, 3, "RIFF GUID: " + GuidString( s_W64Riff ) );
	OSNodeCreateValue( htitmp, 3, "Form GUID: " + GuidString( h + 20 ) );
	if ( !bWave )
		OSNodeCreateAlert( htitmp, RSP_WARN, "Unexpected form type, 'wave' GUID expected!" );
	if ( nRiffSize < 40 ) {
		OSNodeCreateAlert( htitmp, RSP_ERR, "RIFF size smaller than the Wave64 header!" );
		nRiffSize = 40;
	}
	if ( nRiffSize > GetReadFileSize() - nStart ) {
		OSNodeCreateAlert( htitmp, RSP_ERR, "Wrong Size (" + ToString( nRiffSize ) + ") exceeding File Size detected, corrected!" );
		nRiffSize = GetReadFileSize() - nStart;
	}
	if ( m_nFormEnd == 0 )
		m_nFormEnd = nStart + ((nRiffSize + 7) & ~7ull);
	m_w = WAVSTATE();
	const bool bOk = W64ReadChunks( htitmp, nStart + nRiffSize );
	WaveFinish( htitmp );
	return bOk;
}

bool CRIFFSpecParser::W64ReadChunks( int hti, QWORD nEnd )
{
	static const BYTE sSuffix[12] = { 0xF3, 0xAC, 0xD3, 0x11, 0x8C, 0xD1, 0x00, 0xC0, 0x4F, 0x8E, 0xDB, 0x8A }; // -ACF3-11D3-8CD1-00C04F8EDB8A: RIFF FourCC in Data1
	while ( GetReadPos() + 24 <= nEnd ) {
		OSStatsSet( GetReadPos() );
		const QWORD nPos = GetReadPos();
		BYTE g[24];
		if ( !ReadBytes( g, sizeof( g ), hti ) )
			return false;
		QWORD nSize = RdQW( g + 16, false );
		FOURCC fcc;
		memcpy( &fcc, g, 4 );
		const bool bStd = (memcmp( g + 4, sSuffix, sizeof( sSuffix ) ) == 0);
		const bool bList = (memcmp( g, s_W64List, 16 ) == 0);
		const bool bSony = (memcmp( g, s_W64Marker, 16 ) == 0 || memcmp( g, s_W64Summary, 16 ) == 0);
		std::string sName;
		if ( bList )
			sName = "Wave64 List Chunk";
		else if ( memcmp( g, s_W64Marker, 16 ) == 0 )
			sName = "Wave64 Sony Marker Chunk";
		else if ( memcmp( g, s_W64Summary, 16 ) == 0 )
			sName = "Wave64 Sony Summary List Chunk";
		else if ( bStd )
			sName = "Wave64 " + FCCToString( fcc ) + " Chunk";
		else
			sName = "Wave64 Unknown Chunk";
		const int htitmp = OSNodeCreate( hti, nPos, sName, (bStd || bList) ? FCCToString( fcc ) : std::string( "GUID" ), nSize );
		OSNodeCreateValue( htitmp, 3, "GUID: " + GuidString( g ) );
		if ( nSize < 24 ) {
			OSNodeCreateAlert( htitmp, RSP_ERR, "Chunk size smaller than the 24 byte chunk header, parsing stopped!" );
			return ReadSeekFwdDump( nEnd - GetReadPos(), hti );
		}
		if ( nSize > nEnd - nPos ) {
			const QWORD nFileSize = GetReadFileSize();
			if ( nSize <= nFileSize - nPos && nFileSize - nPos - nSize < 8 ) { // the chunk ends at the end of the file: the RIFF size is too small
				OSNodeCreateAlert( htitmp, RSP_WARN, "Chunk extends " + ToString( nPos + nSize - nEnd ) + " bytes beyond the RIFF size up to the end of the file, the RIFF size is too small" );
				nEnd = nFileSize;
				m_nFormEnd = std::max<QWORD>( m_nFormEnd, nFileSize );
			} else {
				OSNodeCreateAlert( htitmp, RSP_ERR, "Token Size greater Chunk Size!" );
				nSize = nEnd - nPos;
			}
		}
		const QWORD nPayload = nSize - 24;
		const QWORD nNext = std::min<QWORD>( nPos + ((nSize + 7) & ~7ull), nEnd );
		bool bDumpRest = false;
		if ( bStd && fcc == FCC('data') ) {
			WaveNoteData( GetReadPos(), nPayload );
			if ( !ReadSeekFwdDump( nPayload, Settings.nVerbosity >= 5 ? htitmp : 0 ) )
				return false;
		} else if ( nPayload > 0xFFFFFFF0ull ) {
			OSNodeCreateAlert( htitmp, RSP_WARN, "Chunk too large, skipped!" );
			bDumpRest = true;
		} else if ( bStd ) {
			const DWORD n = (DWORD)nPayload;
			switch ( fcc ) {
			case FCC('fmt '): {
				std::vector<BYTE> v;
				if ( !ReadChunkData( htitmp, n, v ) )
					return false;
				if ( v.size() == n ) {
					DWORD nFmt = n; // writers like FFmpeg include the 8 byte alignment padding in the chunk size
					if ( n >= 18 && n % 8 == 0 ) {
						const DWORD nDeclared = 18 + RdW( v.data() + 16, false ); // WAVEFORMATEX + cbSize
						bool bZero = (nDeclared < n && ((nDeclared + 7) & ~7u) == n);
						for ( DWORD i = nDeclared; bZero && i < n; ++i )
							bZero = (v[i] == 0);
						if ( bZero ) {
							nFmt = nDeclared;
							OSNodeCreateValue( htitmp, 3, "Chunk size includes " + ToString( n - nFmt ) + " bytes of alignment padding" );
						}
					}
					v.resize( std::max<size_t>( n, 64 ) + 1, 0 ); // zero-padded: header fields beyond n read as 0
					RIFFDumpAvi_StrfAudsHeader( htitmp, reinterpret_cast<const WAVEFORMATEX*>( v.data() ), nFmt );
					WaveStoreFmt( v.data(), nFmt );
				}
				break; }
			case FCC('fact'): {
				std::vector<BYTE> v;
				if ( !ReadChunkData( htitmp, n, v ) )
					return false;
				if ( v.size() == n && n >= 4 ) {
					const QWORD nSamples = (n >= 8 ? RdQW( v.data(), false ) : RdDW( v.data(), false )); // Wave64: 64 bit sample count
					OSNodeCreateValue( htitmp, "00 SampleLength: " + ToString( nSamples ) );
					if ( !m_w.bFact ) {
						m_w.bFact = true;
						m_w.nFactSamples = nSamples;
					}
				} else if ( v.size() == n ) {
					OSNodeCreateAlert( htitmp, RSP_ERR, "Unknown Token Size<!" );
					DumpPayload( htitmp, v.data(), n );
				}
				break; }
			case FCC('cue '):
				WavePeekChunk( fcc, n );
				RIFFDumpWaveCue_Chunk( htitmp, n );
				break;
			case FCC('smpl'):
				WavePeekChunk( fcc, n );
				RIFFDumpWaveSmplChunk( htitmp, n );
				break;
			case FCC('inst'):
				RIFFDumpWaveInstChunk( htitmp, n );
				break;
			case FCC('plst'):
				RIFFDumpWavePlstChunk( htitmp, n );
				break;
			case FCC('bext'):
				RIFFDumpWaveBextChunk( htitmp, n );
				break;
			case FCC('cart'):
				RIFFDumpWaveCartChunk( htitmp, n );
				break;
			case FCC('mext'):
				RIFFDumpWaveMextChunk( htitmp, n );
				break;
			case FCC('junk'):
			case FCC('JUNK'):
				m_nJunkSize += nSize;
				break;
			default:
				switch ( RIFFReadWaveExtChunks( htitmp, n, fcc ) ) {
				case CRIFFParser::ERET::ER_OK:
					break;
				case CRIFFParser::ERET::ER_EOF:
					return false;
				default:
					switch ( RIFFReadHandleCommonChunks( htitmp, n, fcc ) ) {
					case CRIFFParser::ERET::ER_OK:
						break;
					case CRIFFParser::ERET::ER_EOF:
						return false;
					default:
						OSNodeCreateAlert( htitmp, RSP_WARN, "Unexpected Token!" );
						m_nJunkSize += nSize;
						bDumpRest = true;
						break;
					}
					break;
				}
				break;
			}
		} else if ( bList ) { // layout not documented: a RIFF list type ('INFO'/'adtl') with RIFF sub chunks is decoded, others are dumped
			FOURCC fccList = 0;
			if ( nPayload >= 4 && PeekData( GetReadPos(), &fccList, 4 ) && (fccList == FCC('INFO') || fccList == FCC('adtl')) ) {
				if ( !ReadType( fccList, htitmp ) )
					return false;
				OSNodeCreateValue( htitmp, "00 List Type: " + FCCToString( fccList ) );
				SetParams( true, false );
				const DWORD n = (DWORD)(nPayload - 4);
				const CRIFFParser::ERET e = (fccList == FCC('INFO') ? RIFFReadInfoListChunk( htitmp, n ) : RIFFReadWaveAdtlChunk( htitmp, n ));
				SetParams( false, false );
				if ( e == CRIFFParser::ERET::ER_EOF )
					return false;
			} else {
				OSNodeCreateValue( htitmp, 3, "List layout not decoded" );
				bDumpRest = true;
			}
		} else {
			if ( !bSony )
				OSNodeCreateAlert( htitmp, RSP_WARN, "Unknown chunk GUID!" );
			bDumpRest = true;
		}
		// continue at the next 8 byte aligned chunk, whatever the decoder consumed
		const QWORD nNow = GetReadPos();
		if ( nNow < nNext ) {
			if ( !ReadSeekFwdDump( nNext - nNow, bDumpRest ? htitmp : 0 ) )
				return false;
		} else if ( nNow > nNext ) {
			if ( !ReadSeek( -(long long)(nNow - nNext) ) )
				return false;
		}
	}
	if ( GetReadPos() < nEnd ) {
		OSNodeCreateAlert( hti, RSP_WARN, ToString( nEnd - GetReadPos() ) + " bytes left in the RIFF chunk, too small for a chunk header" );
		return ReadSeekFwdDump( nEnd - GetReadPos(), hti );
	}
	return true;
}

// ---------------------------------------------------------------------------------------------------------------
// Apple Core Audio Format: big endian, FourCC + 64 bit size chunks, no alignment

bool CRIFFSpecParser::CAFReadFile( int hti ) // 'caff' already read
{
	const QWORD nStart = GetReadPos() - 4;
	SetParams( false, true );
	m_bCAF = true;
	m_c = CAFSTATE();
	m_sType = ".CAF (Apple Core Audio Format)";
	BYTE h[4];
	if ( GetReadFileSize() - GetReadPos() < sizeof( h ) || !ReadBytes( h, sizeof( h ), hti ) )
		return false;
	const int htif = OSNodeCreate( hti, nStart, "Core Audio Format File", FCC('caff'), GetReadFileSize() - nStart );
	const WORD nVersion = RdW( h, true ), nFlags = RdW( h + 2, true );
	int htitmp = OSNodeCreateValue( htif, "04 FileVersion: " + ToString( (DWORD)nVersion ) );
	if ( nVersion != 1 )
		OSNodeCreateAlert( htitmp, RSP_ERR, "Unknown CAF version, 1 expected!" );
	htitmp = OSNodeCreateValue( htif, "06 FileFlags: 0x" + ToHexString( nFlags ) );
	if ( nFlags != 0 )
		OSNodeCreateAlert( htitmp, RSP_WARN, "FileFlags should be 0!" );
	FOURCC fccLast = 0;
	bool bLastSizeKnown = false;
	while ( GetReadFileSize() - GetReadPos() >= 12 ) {
		OSStatsSet( GetReadPos() );
		const QWORD nPos = GetReadPos();
		BYTE ch[12];
		if ( !ReadBytes( ch, sizeof( ch ), htif ) )
			return false;
		FOURCC fcc;
		memcpy( &fcc, ch, 4 );
		const long long nSizeRaw = (long long)RdQW( ch + 4, true );
		const QWORD nAvail = GetReadFileSize() - GetReadPos();
		++m_c.nChunks;
		QWORD nBody = nAvail;
		bool bStop = false;
		htitmp = OSNodeCreate( htif, nPos, CAFChunkName( fcc ), fcc, (nSizeRaw >= 0 && (QWORD)nSizeRaw <= nAvail ? (QWORD)nSizeRaw : nAvail) + 12 );
		if ( nSizeRaw == -1 ) {
			if ( fcc != FCC('data') ) {
				OSNodeCreateAlert( htitmp, RSP_ERR, "Chunk size -1 (up to the end of the file) is only allowed for the 'data' chunk, parsing stopped!" );
				bStop = true;
			} else
				OSNodeCreateValue( htitmp, "Size -1: the audio data extends to the end of the file" );
		} else if ( nSizeRaw < 0 ) {
			OSNodeCreateAlert( htitmp, RSP_ERR, "Negative chunk size, parsing stopped!" );
			bStop = true;
		} else if ( (QWORD)nSizeRaw > nAvail )
			OSNodeCreateAlert( htitmp, RSP_ERR, "Chunk size greater File size, File may be truncated!" );
		else
			nBody = (QWORD)nSizeRaw;
		if ( m_c.nChunks == 1 && fcc != FCC('desc') )
			OSNodeCreateAlert( htitmp, RSP_ERR, "The first chunk must be the 'desc' chunk!" );
		if ( bStop ) {
			if ( !ReadSeekFwdDump( nBody, htitmp ) )
				return false;
			break;
		}
		const QWORD nEnd = GetReadPos() + nBody;
		if ( fcc == FCC('data') ) {
			if ( nBody < 4 )
				OSNodeCreateAlert( htitmp, RSP_ERR, "Unknown Token Size<!" );
			else {
				BYTE e[4];
				if ( !ReadBytes( e, sizeof( e ), htitmp ) )
					return false;
				OSNodeCreateValue( htitmp, "00 EditCount: " + ToString( RdDW( e, true ) ) );
				OSNodeCreateValue( htitmp, "04 Audio Data Size: " + ToString( nBody - 4 ) );
				if ( !m_c.bData ) {
					m_c.bData = true;
					m_c.nDataPos = GetReadPos();
					m_c.nDataSize = nBody - 4;
				} else
					IssueAdd( "Multiple 'data' chunks, only the first one is analyzed", RSP_WARN, "" );
			}
		} else if ( fcc == FCC('free') ) {
			// padding
		} else if ( nBody > MAX_CHUNK_READ )
			OSNodeCreateAlert( htitmp, RSP_WARN, "Chunk larger than " + ToString( (DWORD)MAX_CHUNK_READ ) + " bytes, not decoded" );
		else {
			std::vector<BYTE> v( (size_t)nBody + 1 ); // + 1: never empty
			if ( nBody > 0 && !ReadBytes( v.data(), (DWORD)nBody, htitmp ) )
				return false;
			CAFDumpChunk( htitmp, fcc, v.data(), (DWORD)nBody );
		}
		if ( GetReadPos() < nEnd ) {
			const int htiDump = ((fcc == FCC('data') || fcc == FCC('free')) && Settings.nVerbosity < 5) ? 0 : htitmp;
			if ( !ReadSeekFwdDump( nEnd - GetReadPos(), htiDump ) )
				return false;
		}
		fccLast = fcc;
		bLastSizeKnown = (nSizeRaw >= 0);
		if ( nSizeRaw == -1 )
			break;
	}
	if ( GetReadPos() < GetReadFileSize() ) {
		const QWORD nTrail = GetReadFileSize() - GetReadPos();
		OSNodeCreateAlert( htif, RSP_WARN, ToString( nTrail ) + " trailing bytes, too small for a chunk header"
			+ (nTrail == 4 && fccLast == FCC('data') && bLastSizeKnown ? " (probably audio data: the 'data' chunk size does not include the 4 byte EditCount)" : "") );
		if ( !ReadSeekFwdDump( GetReadFileSize() - GetReadPos(), htif ) )
			return false;
	}
	CAFFinish( htif );
	return true;
}

void CRIFFSpecParser::CAFDumpChunk( int hti, FOURCC fcc, const BYTE* p, DWORD n )
{
	const DWORD nMax = (Settings.nVerbosity >= 4 ? (DWORD)-1 : Settings.nTraceIdx1Entries);
	switch ( fcc ) {
	case FCC('desc'):
		CAFDumpDesc( hti, p, n );
		break;
	case FCC('chan'):
		CAFDumpChan( hti, p, n );
		break;
	case FCC('kuki'):
		CAFDumpKuki( hti, p, n );
		break;
	case FCC('pakt'):
		CAFDumpPakt( hti, p, n );
		break;
	case FCC('info'): {
		if ( n < 4 ) {
			OSNodeCreateAlert( hti, RSP_ERR, "Unknown Token Size<!" );
			DumpPayload( hti, p, n );
			break;
		}
		const DWORD nCount = RdDW( p, true );
		OSNodeCreateValue( hti, "00 NumEntries: " + ToString( nCount ) );
		DWORD o = 4, i = 0;
		for ( ; i < nCount && o < n; ++i ) {
			DWORD lk = 0;
			while ( o + lk < n && p[o + lk] != 0 )
				++lk;
			if ( o + lk >= n )
				break;
			const DWORD ov = o + lk + 1;
			DWORD lv = 0;
			while ( ov + lv < n && p[ov + lv] != 0 )
				++lv;
			if ( i < nMax )
				OSNodeCreateValue( hti, CID3Parser::StringFromUTF8Safe( p + o, lk ) + ": " + CID3Parser::StringFromUTF8Safe( p + ov, lv ) );
			o = ov + lv + 1;
		}
		if ( i > nMax )
			OSNodeCreateValue( hti, "... (" + ToString( i - nMax ) + " more entries)" );
		if ( i < nCount )
			OSNodeCreateAlert( hti, RSP_ERR, "NumEntries exceeds the chunk data, " + ToString( i ) + " entries present" );
		break; }
	case FCC('uuid'):
		if ( n < 16 ) {
			OSNodeCreateAlert( hti, RSP_ERR, "Unknown Token Size<!" );
			DumpPayload( hti, p, n );
		} else {
			OSNodeCreateValue( hti, "00 UUID: " + UUIDString( p ) );
			DumpPayload( hti, p + 16, n - 16 );
		}
		break;
	case FCC('mark'): {
		if ( n < 8 ) {
			OSNodeCreateAlert( hti, RSP_ERR, "Unknown Token Size<!" );
			DumpPayload( hti, p, n );
			break;
		}
		const DWORD nCount = RdDW( p + 4, true );
		OSNodeCreateValue( hti, "00 SMPTE TimeType: " + ToString( RdDW( p, true ) ) );
		OSNodeCreateValue( hti, "04 NumberMarkers: " + ToString( nCount ) );
		DWORD i = 0;
		for ( ; i < nCount && 8 + (QWORD)(i + 1) * 28 <= n; ++i ) {
			const BYTE* e = p + 8 + i * 28;
			FOURCC fccType;
			memcpy( &fccType, e, 4 );
			const double fPos = RdD( e + 4, true );
			if ( i < nMax )
				OSNodeCreateValue( hti, "Marker #" + ToString( i + 1 ) + ": Type " + FCCToString( fccType ) + " " + CAFMarkerTypeName( fccType ) + ", FramePosition " + FormatRate( fPos )
					+ ", ID " + ToString( RdDW( e + 12, true ) ) + ", Channel " + ToString( RdDW( e + 24, true ) ) );
			if ( m_c.vMarkers.size() < 10000 )
				m_c.vMarkers.push_back( fPos );
		}
		if ( i > nMax )
			OSNodeCreateValue( hti, "... (" + ToString( i - nMax ) + " more markers)" );
		if ( i < nCount )
			OSNodeCreateAlert( hti, RSP_ERR, "NumberMarkers exceeds the chunk size, " + ToString( i ) + " markers present" );
		break; }
	case FCC('regn'): {
		if ( n < 8 ) {
			OSNodeCreateAlert( hti, RSP_ERR, "Unknown Token Size<!" );
			DumpPayload( hti, p, n );
			break;
		}
		const DWORD nCount = RdDW( p + 4, true );
		OSNodeCreateValue( hti, "00 SMPTE TimeType: " + ToString( RdDW( p, true ) ) );
		OSNodeCreateValue( hti, "04 NumberRegions: " + ToString( nCount ) );
		DWORD o = 8, i = 0;
		for ( ; i < nCount && o + 12 <= n; ++i ) {
			const DWORD nMarkers = RdDW( p + o + 8, true );
			if ( i < nMax )
				OSNodeCreateValue( hti, "Region #" + ToString( i + 1 ) + ": ID " + ToString( RdDW( p + o, true ) ) + ", Flags 0x" + ToHexString( RdDW( p + o + 4, true ) ) + ", Markers " + ToString( nMarkers ) );
			if ( (QWORD)nMarkers * 28 > n - o - 12 ) {
				OSNodeCreateAlert( hti, RSP_ERR, "Region markers exceed the chunk size!" );
				o = n;
				break;
			}
			o += 12 + nMarkers * 28;
		}
		if ( i > nMax )
			OSNodeCreateValue( hti, "... (" + ToString( i - nMax ) + " more regions)" );
		if ( i < nCount )
			OSNodeCreateAlert( hti, RSP_ERR, "NumberRegions exceeds the chunk size, " + ToString( i ) + " regions present" );
		break; }
	case FCC('lyrc'):
		if ( n > 0 ) {
			CID3Parser id3( io );
			id3.ShowMultilineText( hti, "Lyrics", CID3Parser::StringFromUTF8Safe( p, n ), (Settings.nVerbosity >= 4 ? (size_t)-1 : 2000) );
		}
		break;
	case FCC('umid'):
		if ( n != 64 )
			OSNodeCreateAlert( hti, RSP_WARN, "Unexpected size, 64 bytes (SMPTE 330M UMID) expected" );
		DumpPayload( hti, p, n );
		break;
	case FCC('ovvw'):
		if ( n < 8 ) {
			OSNodeCreateAlert( hti, RSP_ERR, "Unknown Token Size<!" );
			DumpPayload( hti, p, n );
		} else {
			OSNodeCreateValue( hti, "00 EditCount: " + ToString( RdDW( p, true ) ) );
			OSNodeCreateValue( hti, "04 FramesPerOverviewSample: " + ToString( RdDW( p + 4, true ) ) );
			OSNodeCreateValue( hti, "08 Overview Data: " + ToString( n - 8 ) + " bytes (min/max pairs)" );
		}
		break;
	case FCC('peak'): {
		if ( n < 4 ) {
			OSNodeCreateAlert( hti, RSP_ERR, "Unknown Token Size<!" );
			DumpPayload( hti, p, n );
			break;
		}
		OSNodeCreateValue( hti, "00 EditCount: " + ToString( RdDW( p, true ) ) );
		const DWORD nChannels = (n - 4) / 12;
		for ( DWORD i = 0; i < nChannels && i < std::max<DWORD>( nMax, 64 ); ++i ) {
			const float fPeak = RdF( p + 4 + i * 12, true );
			OSNodeCreateValue( hti, "Channel " + ToString( i + 1 ) + ": Peak " + ToString( fPeak ) + " (" + DbFS( fabs( (double)fPeak ) ) + " dBFS) at Frame " + ToString( RdQW( p + 8 + i * 12, true ) ) );
		}
		if ( m_c.bDesc && nChannels != m_c.nChannels )
			OSNodeCreateAlert( hti, RSP_WARN, "Number of peak entries differs from ChannelsPerFrame" );
		if ( (n - 4) % 12 != 0 )
			OSNodeCreateAlert( hti, RSP_WARN, "Additional Data " + ToString( (n - 4) % 12 ) );
		break; }
	case FCC('strg'): {
		if ( n < 4 ) {
			OSNodeCreateAlert( hti, RSP_ERR, "Unknown Token Size<!" );
			DumpPayload( hti, p, n );
			break;
		}
		const DWORD nCount = RdDW( p, true );
		OSNodeCreateValue( hti, "00 NumEntries: " + ToString( nCount ) );
		if ( (QWORD)nCount * 12 > n - 4 ) {
			OSNodeCreateAlert( hti, RSP_ERR, "NumEntries exceeds the chunk size!" );
			break;
		}
		const DWORD nStrings = 4 + nCount * 12;
		for ( DWORD i = 0; i < nCount && i < nMax; ++i ) {
			const QWORD nOff = RdQW( p + 4 + i * 12 + 4, true );
			std::string s = "String ID " + ToString( RdDW( p + 4 + i * 12, true ) ) + ": ";
			if ( nOff >= n - nStrings )
				s += "(offset out of range)";
			else {
				DWORD l = 0;
				while ( nStrings + nOff + l < n && p[nStrings + nOff + l] != 0 )
					++l;
				s += "\"" + CID3Parser::StringFromUTF8Safe( p + nStrings + nOff, l ) + "\"";
			}
			OSNodeCreateValue( hti, s );
		}
		break; }
	case FCC('midi'):
		OSNodeCreateValue( hti, (n >= 4 && memcmp( p, "MThd", 4 ) == 0) ? "Standard MIDI File" : "MIDI data" );
		DumpPayload( hti, p, n );
		break;
	case FCC('inst'):
		if ( n < 28 ) {
			OSNodeCreateAlert( hti, RSP_ERR, "Unknown Token Size<!" );
			DumpPayload( hti, p, n );
		} else {
			OSNodeCreateValue( hti, "00 BaseNote: " + ToString( RdF( p, true ) ) );
			OSNodeCreateValue( hti, "04 MIDI Note Range: " + ToString( (DWORD)p[4] ) + ".." + ToString( (DWORD)p[5] ) );
			OSNodeCreateValue( hti, "06 MIDI Velocity Range: " + ToString( (DWORD)p[6] ) + ".." + ToString( (DWORD)p[7] ) );
			OSNodeCreateValue( hti, "08 Gain: " + ToString( RdF( p + 8, true ) ) + " dB" );
			OSNodeCreateValue( hti, "12 Region IDs: Start " + ToString( RdDW( p + 12, true ) ) + ", Sustain " + ToString( RdDW( p + 16, true ) ) + ", Release " + ToString( RdDW( p + 20, true ) ) );
			OSNodeCreateValue( hti, "24 InstrumentID: " + ToString( RdDW( p + 24, true ) ) );
		}
		break;
	case FCC('edct'):
		OSNodeCreateValue( hti, 3, "Not decoded" );
		DumpPayload( hti, p, n );
		break;
	default:
		OSNodeCreateAlert( hti, RSP_INFO, "Unknown chunk type" );
		DumpPayload( hti, p, n );
		break;
	}
}

void CRIFFSpecParser::CAFDumpDesc( int hti, const BYTE* p, DWORD n )
{
	if ( n < 32 ) {
		OSNodeCreateAlert( hti, RSP_ERR, "Unknown Token Size<!" );
		DumpPayload( hti, p, n );
		return;
	}
	if ( n != 32 )
		OSNodeCreateAlert( hti, RSP_WARN, "Unexpected size, 32 bytes expected!" );
	if ( m_c.bDesc ) {
		IssueAdd( "Multiple 'desc' chunks, only the first one is used", RSP_WARN, "" );
		return;
	}
	CAFSTATE& c = m_c;
	c.bDesc = true;
	c.fRate = RdD( p, true );
	memcpy( &c.fccFormat, p + 8, 4 );
	c.nFormatFlags = RdDW( p + 12, true );
	c.nBytesPerPacket = RdDW( p + 16, true );
	c.nFramesPerPacket = RdDW( p + 20, true );
	c.nChannels = RdDW( p + 24, true );
	c.nBits = RdDW( p + 28, true );
	int htitmp = OSNodeCreateValue( hti, "00 SampleRate: " + FormatRate( c.fRate ) + " Hz" );
	if ( !std::isfinite( c.fRate ) || c.fRate <= 0.0 )
		OSNodeCreateAlert( htitmp, RSP_ERR, "Invalid sample rate!" );
	OSNodeCreateValue( hti, "08 FormatID: " + FCCToString( c.fccFormat ) + " " + CAFFormatName( c.fccFormat ) );
	htitmp = OSNodeCreateValue( hti, "12 FormatFlags: 0x" + ToHexString( c.nFormatFlags ) );
	const bool bPCM = (c.fccFormat == FCC('lpcm'));
	if ( bPCM ) {
		OSNodeCreateValue( htitmp, "Float", (c.nFormatFlags & 1) != 0 );
		OSNodeCreateValue( htitmp, "Little Endian", (c.nFormatFlags & 2) != 0 );
	} else if ( c.fccFormat == FCC('aac ') || c.fccFormat == FCC('aach') || c.fccFormat == FCC('aacp') || c.fccFormat == FCC('aacl') || c.fccFormat == FCC('aace') )
		OSNodeCreateValue( htitmp, "MPEG-4 Audio Object Type " + ToString( c.nFormatFlags ) );
	else if ( c.fccFormat == FCC('alac') ) {
		static constexpr const char* sDepth[5] = { "unknown", "16 bit", "20 bit", "24 bit", "32 bit" };
		OSNodeCreateValue( htitmp, "Source bit depth: " + std::string( c.nFormatFlags < 5 ? sDepth[c.nFormatFlags] : "unknown" ) );
	}
	OSNodeCreateValue( hti, "16 BytesPerPacket: " + ToString( c.nBytesPerPacket ) + (c.nBytesPerPacket == 0 ? " (variable)" : "") );
	OSNodeCreateValue( hti, "20 FramesPerPacket: " + ToString( c.nFramesPerPacket ) + (c.nFramesPerPacket == 0 ? " (variable)" : "") );
	htitmp = OSNodeCreateValue( hti, "24 ChannelsPerFrame: " + ToString( c.nChannels ) );
	if ( c.nChannels == 0 )
		OSNodeCreateAlert( htitmp, RSP_ERR, "ChannelsPerFrame must not be 0!" );
	htitmp = OSNodeCreateValue( hti, "28 BitsPerChannel: " + ToString( c.nBits ) );
	if ( bPCM ) {
		if ( c.nBits == 0 || c.nBits > 64 )
			OSNodeCreateAlert( htitmp, RSP_ERR, "Invalid BitsPerChannel for linear PCM!" );
		else if ( (c.nFormatFlags & 1) && c.nBits != 32 && c.nBits != 64 )
			OSNodeCreateAlert( htitmp, RSP_WARN, "Float samples should have 32 or 64 bits!" );
		if ( c.nFramesPerPacket != 1 )
			OSNodeCreateAlert( hti, RSP_WARN, "Linear PCM requires FramesPerPacket 1!" );
		if ( c.nChannels > 0 && (c.nBytesPerPacket % c.nChannels != 0 || c.nBytesPerPacket < c.nChannels * ((c.nBits + 7) / 8)) )
			OSNodeCreateAlert( hti, RSP_WARN, "BytesPerPacket does not match ChannelsPerFrame * BitsPerChannel!" );
	}
}

void CRIFFSpecParser::CAFDumpChan( int hti, const BYTE* p, DWORD n ) const
{
	if ( n < 12 ) {
		OSNodeCreateAlert( hti, RSP_ERR, "Unknown Token Size<!" );
		DumpPayload( hti, p, n );
		return;
	}
	const DWORD nTag = RdDW( p, true ), nBitmap = RdDW( p + 4, true ), nCount = RdDW( p + 8, true );
	int htitmp = OSNodeCreateValue( hti, "00 ChannelLayoutTag: 0x" + ToHexString( nTag ) + " " + CAFLayoutTagName( nTag ) );
	if ( m_c.bDesc && nTag != 0 && nTag != 0x10000 && nTag != 0xFFFF0000 && (nTag & 0xFFFF) != m_c.nChannels )
		OSNodeCreateAlert( htitmp, RSP_WARN, "Layout channel count differs from ChannelsPerFrame " + ToString( m_c.nChannels ) );
	htitmp = OSNodeCreateValue( hti, "04 ChannelBitmap: 0x" + ToHexString( nBitmap ) );
	if ( nTag == 0x10000 ) {
		static constexpr const char* sBits[18] = { "Left", "Right", "Center", "LFE Screen", "Left Surround", "Right Surround", "Left Center", "Right Center",
			"Center Surround", "Left Surround Direct", "Right Surround Direct", "Top Center Surround", "Vertical Height Left", "Vertical Height Center",
			"Vertical Height Right", "Top Back Left", "Top Back Center", "Top Back Right" };
		DWORD nBits = 0;
		for ( DWORD i = 0; i < 18; ++i ) {
			if ( nBitmap & (1u << i) ) {
				OSNodeCreateValue( htitmp, sBits[i] );
				++nBits;
			}
		}
		if ( m_c.bDesc && nBits != m_c.nChannels )
			OSNodeCreateAlert( htitmp, RSP_WARN, "Number of bitmap channels differs from ChannelsPerFrame " + ToString( m_c.nChannels ) );
	}
	htitmp = OSNodeCreateValue( hti, "08 NumberChannelDescriptions: " + ToString( nCount ) );
	const DWORD nAvail = (n - 12) / 20;
	if ( nCount > nAvail )
		OSNodeCreateAlert( htitmp, RSP_ERR, "NumberChannelDescriptions exceeds the chunk size, " + ToString( nAvail ) + " descriptions present" );
	if ( nTag == 0 && m_c.bDesc && nCount != m_c.nChannels )
		OSNodeCreateAlert( htitmp, RSP_WARN, "Number of channel descriptions differs from ChannelsPerFrame " + ToString( m_c.nChannels ) );
	const DWORD nMax = (Settings.nVerbosity >= 4 ? (DWORD)-1 : Settings.nTraceIdx1Entries);
	const DWORD nUsed = std::min<DWORD>( nCount, nAvail );
	for ( DWORD i = 0; i < nUsed && i < nMax; ++i ) {
		const BYTE* e = p + 12 + i * 20;
		const DWORD nLabel = RdDW( e, true ), nFlags = RdDW( e + 4, true );
		std::string s = "Description #" + ToString( i + 1 ) + ": Label " + ToString( nLabel ) + " (" + CAFChannelLabelName( nLabel ) + "), Flags 0x" + ToHexString( nFlags );
		if ( nFlags != 0 || nLabel == 100 )
			s += ", Coordinates " + ToString( RdF( e + 8, true ) ) + "/" + ToString( RdF( e + 12, true ) ) + "/" + ToString( RdF( e + 16, true ) );
		OSNodeCreateValue( hti, s );
	}
	if ( nUsed > nMax )
		OSNodeCreateValue( hti, "... (" + ToString( nUsed - nMax ) + " more descriptions)" );
	if ( n > 12 + nUsed * 20 && nCount <= nAvail )
		OSNodeCreateAlert( hti, RSP_WARN, "Additional Data " + ToString( n - 12 - nUsed * 20 ) );
}

void CRIFFSpecParser::CAFDumpKuki( int hti, const BYTE* p, DWORD n )
{
	const CAFSTATE& c = m_c;
	if ( n == 0 )
		return;
	if ( c.fccFormat == FCC('aac ') || c.fccFormat == FCC('aach') || c.fccFormat == FCC('aacp') || c.fccFormat == FCC('aacl') || c.fccFormat == FCC('aace') ) {
		DumpESDS( hti, p, n );
		return;
	}
	if ( c.fccFormat == FCC('alac') ) {
		DWORD o = 0;
		if ( n >= 12 && memcmp( p + 4, "frma", 4 ) == 0 )
			o = 12;
		if ( n >= o + 12 && memcmp( p + o + 4, "alac", 4 ) == 0 )
			o += 12;
		if ( n < o + 24 ) {
			OSNodeCreateAlert( hti, RSP_ERR, "ALACSpecificConfig truncated!" );
			DumpPayload( hti, p, n );
			return;
		}
		codec::CCodecOutput out;
		codec::AudioInfo inf;
		codec::DecodeAlacConfig( std::span<const BYTE>( p + o, 24 ), out, &inf );
		EmitCodecOutput( hti, out );
		if ( c.bDesc && c.nFramesPerPacket != 0 && inf.nFrameSamples != c.nFramesPerPacket )
			OSNodeCreateAlert( hti, RSP_WARN, "frameLength differs from FramesPerPacket " + ToString( c.nFramesPerPacket ) );
		if ( c.bDesc && inf.nChannels != c.nChannels )
			OSNodeCreateAlert( hti, RSP_WARN, "numChannels differs from ChannelsPerFrame " + ToString( c.nChannels ) );
		if ( c.bDesc && std::isfinite( c.fRate ) && (double)inf.nSampleRate != c.fRate )
			OSNodeCreateAlert( hti, RSP_WARN, "sampleRate differs from the 'desc' SampleRate" );		
		if ( n > o + 24 )
			OSNodeCreateValue( hti, 3, "Additional data: " + ToString( n - o - 24 ) + " bytes" + ((n >= o + 32 && memcmp( p + o + 28, "chan", 4 ) == 0) ? " (ALAC channel layout atom)" : "") );
		return;
	}
	if ( c.fccFormat == FCC('opus') && n >= 19 && memcmp( p, "OpusHead", 8 ) == 0 ) {
		codec::CCodecOutput out;
		codec::AudioInfo inf;
		codec::DecodeOpusHead( std::span<const BYTE>( p, n ), out, &inf );
		EmitCodecOutput( hti, out );
		if ( c.bDesc && inf.nChannels != c.nChannels )
			OSNodeCreateAlert( hti, RSP_WARN, "Channels differ from ChannelsPerFrame " + ToString( c.nChannels ) );
		return;
	}	OSNodeCreateValue( hti, 3, "Magic cookie (not decoded)" );
	DumpPayload( hti, p, n );
}

// MP4 ES_Descriptor (as in 'esds') or a raw AudioSpecificConfig
void CRIFFSpecParser::DumpESDS( int hti, const BYTE* p, DWORD n ) const
{
	auto DescLen = [p, n]( DWORD& o, DWORD& nLen ) -> bool {
		nLen = 0;
		for ( int i = 0; i < 4; ++i ) {
			if ( o >= n )
				return false;
			const BYTE b = p[o++];
			nLen = (nLen << 7) | (b & 0x7F);
			if ( !(b & 0x80) )
				break;
		}
		return true;
	};
	DWORD o = 0;
	if ( n > 4 && p[0] == 0 && p[1] == 0 && p[2] == 0 && p[3] == 0 && p[4] == 0x03 )
		o = 4; // full box version/flags
	if ( p[o] != 0x03 ) {
		DumpAudioSpecificConfig( hti, p, n );
		return;
	}
	DWORD nLen = 0;
	++o;
	if ( !DescLen( o, nLen ) || o + 3 > n ) {
		OSNodeCreateAlert( hti, RSP_ERR, "ES_Descriptor truncated!" );
		DumpPayload( hti, p, n );
		return;
	}
	const BYTE nFlags = p[o + 2];
	OSNodeCreateValue( hti, "ES_Descriptor: ES_ID " + ToString( (DWORD)RdW( p + o, true ) ) + ", Flags 0x" + ToHexString( nFlags ) );
	o += 3;
	if ( nFlags & 0x80 )
		o += 2;
	if ( (nFlags & 0x40) && o < n )
		o += 1 + p[o];
	if ( nFlags & 0x20 )
		o += 2;
	if ( o >= n || p[o] != 0x04 ) {
		OSNodeCreateAlert( hti, RSP_WARN, "DecoderConfigDescriptor missing" );
		return;
	}
	++o;
	if ( !DescLen( o, nLen ) || o + 13 > n ) {
		OSNodeCreateAlert( hti, RSP_ERR, "DecoderConfigDescriptor truncated!" );
		return;
	}
	const BYTE nOTI = p[o];
	const std::string sOTI = codec::Mp4ObjectTypeName( nOTI ) ? " (" + std::string( codec::Mp4ObjectTypeName( nOTI ) ) + ")" : std::string(); // shared table (CodecNames.h)
	OSNodeCreateValue( hti, "DecoderConfigDescriptor: ObjectTypeIndication 0x" + ToHexString( nOTI ) + sOTI + ", StreamType " + ToString( (DWORD)(p[o + 1] >> 2) )
		+ ", BufferSizeDB " + ToString( ((DWORD)p[o + 2] << 16) | ((DWORD)p[o + 3] << 8) | p[o + 4] ) + ", MaxBitrate " + ToString( RdDW( p + o + 5, true ) ) + ", AvgBitrate " + ToString( RdDW( p + o + 9, true ) ) );
	o += 13;
	if ( o >= n || p[o] != 0x05 ) {
		OSNodeCreateAlert( hti, RSP_WARN, "DecoderSpecificInfo (AudioSpecificConfig) missing" );
		return;
	}
	++o;
	if ( !DescLen( o, nLen ) || o >= n ) {
		OSNodeCreateAlert( hti, RSP_ERR, "DecoderSpecificInfo truncated!" );
		return;
	}
	DumpAudioSpecificConfig( hti, p + o, std::min<DWORD>( nLen, n - o ) );
}

void CRIFFSpecParser::DumpAudioSpecificConfig( int hti, const BYTE* p, DWORD n ) const
{
	codec::CCodecOutput out;
	codec::AacConfig a;
	const int htitmp = OSNodeCreateValue( hti, "AudioSpecificConfig (" + ToString( n ) + " bytes)" );
	codec::DecodeAudioSpecificConfig( std::span<const BYTE>( p, n ), out, nullptr, &a );
	EmitCodecOutput( htitmp, out );
	const CAFSTATE& c = m_c;
	if ( c.bDesc && a.nChannelConfig > 0 && a.nChannelConfig < 8 && a.nChannels != c.nChannels )
		OSNodeCreateAlert( htitmp, RSP_WARN, "ChannelConfiguration differs from ChannelsPerFrame " + ToString( c.nChannels ) );
	if ( c.bDesc && a.nSampleRate > 0 && std::isfinite( c.fRate ) && (double)a.nSampleRate != c.fRate && (double)a.nExtSampleRate != c.fRate && (double)a.nSampleRate * 2 != c.fRate )
		OSNodeCreateAlert( htitmp, RSP_WARN, "SamplingFrequency differs from the 'desc' SampleRate" );
}
void CRIFFSpecParser::CAFDumpPakt( int hti, const BYTE* p, DWORD n )
{
	if ( n < 24 ) {
		OSNodeCreateAlert( hti, RSP_ERR, "Unknown Token Size<!" );
		DumpPayload( hti, p, n );
		return;
	}
	CAFSTATE& c = m_c;
	if ( c.bPakt ) {
		IssueAdd( "Multiple 'pakt' chunks, only the first one is used", RSP_WARN, "" );
		return;
	}
	c.bPakt = true;
	c.nPackets = RdQW( p, true );
	c.nValidFrames = RdQW( p + 8, true );
	c.nPriming = (long)RdDW( p + 16, true );
	c.nRemainder = (long)RdDW( p + 20, true );
	OSNodeCreateValue( hti, "00 NumberPackets: " + ToString( c.nPackets ) );
	OSNodeCreateValue( hti, "08 NumberValidFrames: " + ToString( c.nValidFrames ) );
	OSNodeCreateValue( hti, "16 PrimingFrames: " + ToString( c.nPriming ) );
	OSNodeCreateValue( hti, "20 RemainderFrames: " + ToString( c.nRemainder ) );
	if ( !c.bDesc ) {
		OSNodeCreateAlert( hti, RSP_WARN, "'pakt' before 'desc', packet table not decoded" );
		return;
	}
	const DWORD nPer = (c.nBytesPerPacket == 0 ? 1u : 0u) + (c.nFramesPerPacket == 0 ? 1u : 0u); // variable length integers per packet
	if ( nPer == 0 ) {
		if ( n > 24 )
			OSNodeCreateAlert( hti, RSP_WARN, "Packet table data present although packet size and duration are constant" );
		c.bTableComplete = true;
		return;
	}
	const DWORD nMax = (Settings.nVerbosity >= 4 ? (DWORD)-1 : Settings.nTraceIdx1Entries);
	DWORD o = 24;
	QWORD i = 0;
	bool bError = false;
	while ( i < c.nPackets && o < n && !bError ) {
		QWORD v[2] = {};
		for ( DWORD k = 0; k < nPer; ++k ) {
			QWORD x = 0;
			DWORD nLen = 0;
			bool bEnd = false;
			while ( o < n ) {
				const BYTE b = p[o++];
				++nLen;
				x = (x << 7) | (b & 0x7F);
				if ( !(b & 0x80) ) {
					bEnd = true;
					break;
				}
				if ( nLen >= 9 )
					break; // more than 63 bits
			}
			if ( !bEnd ) {
				OSNodeCreateAlert( hti, RSP_ERR, (nLen >= 9 ? std::string( "Variable length integer overflow" ) : std::string( "Packet table truncated" )) + " in entry " + ToString( i ) );
				bError = true;
				break;
			}
			v[k] = x;
		}
		if ( bError )
			break;
		const QWORD nBytes = (c.nBytesPerPacket == 0 ? v[0] : c.nBytesPerPacket);
		const QWORD nFrames = (c.nFramesPerPacket == 0 ? v[nPer - 1] : c.nFramesPerPacket);
		c.nTableBytes += nBytes;
		c.nTableFrames += nFrames;
		if ( i < nMax )
			OSNodeCreateValue( hti, "Packet #" + ToString( i ) + ": " + ToString( nBytes ) + " bytes, " + ToString( nFrames ) + " frames" );
		++i;
	}
	c.nTableEntries = i;
	if ( i > nMax )
		OSNodeCreateValue( hti, "... (" + ToString( i - nMax ) + " more packets)" );
	if ( !bError && i < c.nPackets )
		OSNodeCreateAlert( hti, RSP_ERR, "Packet table contains only " + ToString( i ) + " of " + ToString( c.nPackets ) + " entries" );
	else if ( !bError && o < n )
		OSNodeCreateAlert( hti, RSP_INFO, ToString( n - o ) + " unused bytes after the packet table" );
	c.bTableComplete = !bError && i == c.nPackets;
}

void CRIFFSpecParser::CAFFinish( int hti )
{
	const CAFSTATE& c = m_c;
	if ( !c.bDesc )
		IssueAdd( "Mandatory 'desc' chunk missing", RSP_ERR, "" );
	if ( !c.bData )
		IssueAdd( "Mandatory 'data' chunk missing", RSP_ERR, "" );
	const bool bVariable = c.bDesc && (c.nBytesPerPacket == 0 || c.nFramesPerPacket == 0);
	if ( bVariable && !c.bPakt ) {
		if ( c.bData && c.nDataSize == 0 ) // no packets, nothing to describe
			IssueAdd( "Variable packet size or duration without 'pakt' chunk, the audio data is empty", RSP_INFO, "" );
		else
			IssueAdd( "Variable packet size or duration requires a 'pakt' chunk", RSP_ERR, "" );
	}
	if ( c.bDesc && c.bData ) {
		QWORD nPackets = 0, nFrames = 0;
		bool bFrames = false;
		if ( c.nBytesPerPacket > 0 ) {
			nPackets = c.nDataSize / c.nBytesPerPacket;
			if ( c.nDataSize % c.nBytesPerPacket != 0 )
				IssueAdd( "Audio data size is not a multiple of BytesPerPacket", RSP_WARN, "Size " + ToString( c.nDataSize ) + ", BytesPerPacket " + ToString( c.nBytesPerPacket ) );
		}
		if ( c.bPakt ) {
			// constant bit rate (BytesPerPacket and FramesPerPacket set): Apple writes NumberPackets 0 and no table, the 'pakt' carries only the priming and remainder frames
			const bool bCBRNoTable = (c.nBytesPerPacket > 0 && c.nFramesPerPacket > 0 && c.nPackets == 0);
			const QWORD nPaktPackets = (bCBRNoTable ? nPackets : c.nPackets);
			if ( bCBRNoTable )
				OSNodeCreateValue( hti, "'pakt' without packet table (constant bit rate), " + ToString( nPackets ) + " packets from the audio data size" );
			else if ( c.nBytesPerPacket > 0 && c.nPackets != nPackets )
				IssueAdd( "'pakt' NumberPackets differs from audio data size / BytesPerPacket", RSP_WARN, "'pakt' " + ToString( c.nPackets ) + ", 'data' " + ToString( nPackets ) );
			if ( c.nBytesPerPacket == 0 && c.bTableComplete && c.nTableBytes != c.nDataSize )
				IssueAdd( "Sum of the packet sizes differs from the audio data size", RSP_WARN, "Packet table " + ToString( c.nTableBytes ) + " bytes, 'data' " + ToString( c.nDataSize ) + " bytes" );
			if ( c.nFramesPerPacket > 0 && nPaktPackets < (1ull << 40) && c.nValidFrames < (1ull << 62) ) {
				const long long nExpected = (long long)(nPaktPackets * c.nFramesPerPacket) - c.nPriming - c.nRemainder;
				if ( nExpected != (long long)c.nValidFrames )
					IssueAdd( "'pakt' NumberValidFrames differs from NumberPackets * FramesPerPacket - PrimingFrames - RemainderFrames", RSP_WARN,
						ToString( c.nValidFrames ) + " <> " + ToString( nExpected ) );
			} else if ( c.nFramesPerPacket == 0 && c.bTableComplete && c.nValidFrames < (1ull << 62) && (long long)c.nTableFrames != (long long)c.nValidFrames + c.nPriming + c.nRemainder )
				IssueAdd( "Sum of the packet frame counts differs from NumberValidFrames + PrimingFrames + RemainderFrames", RSP_WARN,
					ToString( c.nTableFrames ) + " <> " + ToString( (long long)c.nValidFrames + c.nPriming + c.nRemainder ) );
			nFrames = c.nValidFrames;
			bFrames = true;
		} else if ( c.nBytesPerPacket > 0 && c.nFramesPerPacket > 0 ) {
			nFrames = nPackets * c.nFramesPerPacket;
			bFrames = true;
		}
		if ( bFrames && std::isfinite( c.fRate ) && c.fRate > 0.0 )
			OSNodeCreateValue( hti, "Duration: " + FormatDuration( (double)nFrames / c.fRate ) + " (" + ToString( nFrames ) + " sample frames)" );
		if ( bFrames ) {
			for ( const double f : c.vMarkers ) {
				if ( !(f >= 0.0 && f <= (double)nFrames) )
					IssueAdd( "Marker position beyond the end of the audio data", RSP_WARN, "FramePosition " + FormatRate( f ) + ", sample frames " + ToString( nFrames ) );
			}
		}
		if ( c.fccFormat == FCC('lpcm') && c.nChannels > 0 && c.nChannels <= 0xFFFF && c.nFramesPerPacket == 1 && c.nBytesPerPacket % c.nChannels == 0 ) {
			PCMFMT f;
			f.nChannels = (WORD)c.nChannels;
			f.nBytes = (WORD)std::min<DWORD>( c.nBytesPerPacket / c.nChannels, 0xFFFF );
			f.nBits = (WORD)std::min<DWORD>( c.nBits, 0xFFFF );
			f.bFloat = (c.nFormatFlags & 1) != 0;
			f.bBigEndian = (c.nFormatFlags & 2) == 0;
			f.fRate = c.fRate;
			if ( f.nBytes > 0 )
				AnalyzeLevels( hti, c.nDataPos, c.nDataSize, f );
		}
	}
	IssuesFlush( hti );
}
