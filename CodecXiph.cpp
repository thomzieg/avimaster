#include "Helper.h"
#include "CodecAudioImpl.h"
#include <cstring>

// Opus (RFC 6716, RFC 7845, Opus in ISOBMFF), Vorbis identification header, FLAC (STREAMINFO, metadata, frame header)

namespace codec {

static std::string Fixed2( double f )
{
	std::stringstream s;
	s << std::fixed << std::setprecision( 2 ) << f;
	return s.str();
}

// -------------------------------------------------------------------------------------------------------------------------
// Opus

static bool OpusHeadFields( const BYTE* p, size_t n, bool bBigEndian, CCodecOutput& out, AudioInfo* pInfo, const char* sName )
{
	static constexpr const char* s_aFamily[] = { "mono/stereo", "Vorbis channel order", "ambisonics", "ambisonics with demixing matrix" };
	const unsigned nVersion = p[0], nChannels = p[1];
	const unsigned nPreSkip = bBigEndian ? BE16( p + 2 ) : LE16( p + 2 );
	const DWORD nRate = bBigEndian ? BE32( p + 4 ) : LE32( p + 4 );
	const short nGain = (short)(bBigEndian ? BE16( p + 8 ) : LE16( p + 8 ));
	const unsigned nFamily = p[10];
	out.Value( 1, std::string( sName ) + ": version " + AudioNum( nVersion ) + ", channels " + AudioNum( nChannels ) + ", pre-skip " + AudioNum( nPreSkip ) + " samples, input sample rate "
		+ AudioNum( nRate ) + " Hz, output gain " + Fixed2( nGain / 256.0 ) + " dB, channel mapping family " + AudioNum( nFamily )
		+ (nFamily < 4 ? std::string( " (" ) + s_aFamily[nFamily] + ")" : (nFamily == 255 ? std::string( " (undefined)" ) : std::string())) );
	if ( !bBigEndian && (nVersion & 0xf0) != 0 )
		out.Alert( ESeverity::Error, "Unsupported OpusHead major version!" );
	if ( nChannels == 0 )
		out.Alert( ESeverity::Error, "Channel count 0!" );
	if ( nFamily != 0 ) {
		const size_t nTable = 13u + nChannels; // StreamCount, CoupledCount, ChannelMapping
		if ( n < nTable ) {
			out.Alert( ESeverity::Error, std::string( sName ) + " truncated (channel mapping table)!" );
			return false;
		}
		std::string s;
		for ( unsigned i = 0; i < nChannels; ++i )
			AudioAppend( s, AudioNum( p[13 + i] ) );
		out.Value( 1, "Streams " + AudioNum( p[11] ) + ", coupled streams " + AudioNum( p[12] ) + ", channel mapping " + s );
		if ( p[12] > p[11] )
			out.Alert( ESeverity::Error, "More coupled streams than streams!" );
	} else if ( nChannels > 2 )
		out.Alert( ESeverity::Error, "Mapping family 0 allows only 1 or 2 channels!" );
	if ( pInfo ) {
		pInfo->bHeader = true;
		pInfo->nSampleRate = 48000;
		pInfo->nChannels = nChannels;
		pInfo->nPreSkip = nPreSkip;
		pInfo->sProfile = "Opus";
		pInfo->sLayout = nFamily < 4 ? s_aFamily[nFamily] : "";
		// dOps: Version 0, then the OpusHead fields big endian
		pInfo->fccConfigBox = FourCC( "dOps" );
		pInfo->vConfig = { 0, (BYTE)nChannels, (BYTE)(nPreSkip >> 8), (BYTE)nPreSkip, (BYTE)(nRate >> 24), (BYTE)(nRate >> 16), (BYTE)(nRate >> 8), (BYTE)nRate,
			(BYTE)((WORD)nGain >> 8), (BYTE)nGain, (BYTE)nFamily };
		if ( nFamily != 0 )
			pInfo->vConfig.insert( pInfo->vConfig.end(), p + 11, p + 13 + nChannels );
	}
	return true;
}

bool DecodeOpusHead( std::span<const BYTE> p, CCodecOutput& out, AudioInfo* pInfo )
{
	if ( p.size() < 19 || memcmp( p.data(), "OpusHead", 8 ) != 0 ) {
		out.Alert( ESeverity::Error, "No valid OpusHead!" );
		return false;
	}
	return OpusHeadFields( p.data() + 8, p.size() - 8, false, out, pInfo, "OpusHead" );
}

bool DecodeDOps( std::span<const BYTE> p, CCodecOutput& out, AudioInfo* pInfo )
{
	if ( p.size() < 11 ) {
		out.Alert( ESeverity::Error, "OpusSpecificBox too short!" );
		return false;
	}
	return OpusHeadFields( p.data(), p.size(), true, out, pInfo, "OpusSpecificBox" );
}

unsigned OpusPacketSamples( const BYTE* p, size_t n )
{
	if ( n < 1 )
		return 0;
	static constexpr WORD s_anSilk[4] = { 480, 960, 1920, 2880 }, s_anCelt[4] = { 120, 240, 480, 960 };
	const unsigned nConfig = p[0] >> 3;
	const unsigned nFrame = nConfig < 12 ? s_anSilk[nConfig & 3] : nConfig < 16 ? (nConfig & 1 ? 960u : 480u) : s_anCelt[nConfig & 3];
	unsigned nFrames = 1;
	switch ( p[0] & 3 ) {
	case 0: nFrames = 1; break;
	case 1: case 2: nFrames = 2; break;
	default:
		if ( n < 2 )
			return 0;
		nFrames = p[1] & 0x3F;
		break;
	}
	const unsigned nSamples = nFrame * nFrames;
	return nSamples <= 5760 ? nSamples : 0;
}

// -------------------------------------------------------------------------------------------------------------------------
// Vorbis

bool DecodeVorbisIdent( std::span<const BYTE> s, CCodecOutput& out, AudioInfo* pInfo )
{
	const BYTE* p = s.data();
	const size_t n = s.size();
	if ( n < 30 || p[0] != 1 || memcmp( p + 1, "vorbis", 6 ) != 0 ) {
		out.Alert( ESeverity::Error, "Vorbis identification header truncated!" );
		return false;
	}
	const unsigned nChannels = p[11];
	const DWORD nRate = LE32( p + 12 );
	const unsigned nBs0 = p[28] & 0x0f, nBs1 = p[28] >> 4;
	out.Value( 1, "Vorbis identification header: version " + AudioNum( LE32( p + 7 ) ) + ", channels " + AudioNum( nChannels ) + ", sample rate " + AudioNum( nRate ) + " Hz" );
	out.Value( 1, "Bitrate maximum " + ToString( (long)LE32( p + 16 ) ) + ", nominal " + ToString( (long)LE32( p + 20 ) ) + ", minimum " + ToString( (long)LE32( p + 24 ) )
		+ " bit/s, block sizes " + AudioNum( 1ull << nBs0 ) + "/" + AudioNum( 1ull << nBs1 ) + ", framing flag " + AudioNum( p[29] & 1 ) );
	if ( LE32( p + 7 ) != 0 )
		out.Alert( ESeverity::Error, "Vorbis version must be 0!" );
	if ( nChannels == 0 || nRate == 0 )
		out.Alert( ESeverity::Error, "Channels and sample rate must not be 0!" );
	if ( nBs0 < 6 || nBs1 > 13 || nBs0 > nBs1 )
		out.Alert( ESeverity::Error, "Invalid block sizes!" );
	if ( (p[29] & 1) == 0 )
		out.Alert( ESeverity::Error, "Framing flag not set!" );
	if ( pInfo ) {
		pInfo->bHeader = true;
		pInfo->nSampleRate = nRate;
		pInfo->nChannels = nChannels;
		pInfo->nBitrate = (long)LE32( p + 20 ) > 0 ? LE32( p + 20 ) : 0u;
		pInfo->sProfile = "Vorbis";
	}
	return true;
}

// -------------------------------------------------------------------------------------------------------------------------
// FLAC

bool ParseFlacFrameHeader( const BYTE* p, size_t n, FlacFrameHeader& h )
{
	if ( n < 6 || p[0] != 0xFF || (p[1] & 0xFE) != 0xF8 )
		return false;
	h.bVariable = (p[1] & 0x01) != 0;
	h.nBlockSizeCode = (BYTE)(p[2] >> 4);
	h.nSampleRateCode = (BYTE)(p[2] & 0x0f);
	h.nChannelAssignment = (BYTE)(p[3] >> 4);
	h.nSampleSizeCode = (BYTE)((p[3] >> 1) & 0x07);
	if ( h.nBlockSizeCode == 0 || h.nSampleRateCode == 15 || h.nChannelAssignment > 10 || h.nSampleSizeCode == 3 || (p[3] & 0x01) != 0 )
		return false;
	size_t i = 4;
	const BYTE c = p[i++];
	int nMore;
	QWORD v;
	if ( c < 0x80 ) { v = c; nMore = 0; }
	else if ( (c & 0xE0) == 0xC0 ) { v = c & 0x1fu; nMore = 1; }
	else if ( (c & 0xF0) == 0xE0 ) { v = c & 0x0fu; nMore = 2; }
	else if ( (c & 0xF8) == 0xF0 ) { v = c & 0x07u; nMore = 3; }
	else if ( (c & 0xFC) == 0xF8 ) { v = c & 0x03u; nMore = 4; }
	else if ( (c & 0xFE) == 0xFC ) { v = c & 0x01u; nMore = 5; }
	else if ( c == 0xFE ) { v = 0; nMore = 6; }
	else
		return false;
	if ( !h.bVariable && nMore > 5 )
		return false; // frame number has at most 31 bits
	for ( int j = 0; j < nMore; ++j ) {
		if ( i >= n || (p[i] & 0xC0) != 0x80 )
			return false;
		v = (v << 6) | (p[i] & 0x3fu);
		++i;
	}
	h.nNumber = v;
	switch ( h.nBlockSizeCode ) {
	case 1: h.nBlockSize = 192; break;
	case 2: case 3: case 4: case 5: h.nBlockSize = 576u << (h.nBlockSizeCode - 2); break;
	case 6:
		if ( i >= n )
			return false;
		h.nBlockSize = (DWORD)p[i++] + 1;
		break;
	case 7:
		if ( i + 2 > n )
			return false;
		h.nBlockSize = BE16( p + i ) + 1u;
		i += 2;
		break;
	default: h.nBlockSize = 256u << (h.nBlockSizeCode - 8); break;
	}
	static constexpr DWORD s_aRates[] = { 0, 88200, 176400, 192000, 8000, 16000, 22050, 24000, 32000, 44100, 48000, 96000 };
	if ( h.nSampleRateCode < 12 )
		h.nSampleRate = s_aRates[h.nSampleRateCode];
	else if ( h.nSampleRateCode == 12 ) {
		if ( i >= n )
			return false;
		h.nSampleRate = (DWORD)p[i++] * 1000;
	} else {
		if ( i + 2 > n )
			return false;
		h.nSampleRate = BE16( p + i ) * (h.nSampleRateCode == 14 ? 10u : 1u);
		i += 2;
	}
	if ( i >= n )
		return false;
	static constexpr DWORD s_aBits[] = { 0, 8, 12, 0, 16, 20, 24, 32 };
	h.nBits = s_aBits[h.nSampleSizeCode];
	h.nChannels = (h.nChannelAssignment < 8 ? h.nChannelAssignment + 1u : 2u);
	h.nCRC8 = p[i];
	h.nHeaderSize = (DWORD)(i + 1);
	h.bCRC8Ok = (Crc8( p, i ) == p[i]);
	return true;
}

bool FlacFrame( const BYTE* p, size_t n, AudioFrameHeader& h, bool bDesc )
{
	FlacFrameHeader f;
	if ( !ParseFlacFrameHeader( p, n, f ) || !f.bCRC8Ok )
		return false;
	h = AudioFrameHeader();
	h.eCodec = EAudio::Flac;
	h.nSamples = f.nBlockSize;
	h.nSampleRate = f.nSampleRate;
	h.nChannels = f.nChannels;
	h.nParams = ((DWORD)f.nSampleRateCode << 8) | ((DWORD)f.nSampleSizeCode << 4) | (f.bVariable ? 1u : 0u);
	h.nMode = f.nChannelAssignment;
	if ( bDesc )
		h.sDesc = "FLAC frame: " + std::string( f.bVariable ? "sample " : "frame " ) + AudioNum( f.nNumber ) + ", block size " + AudioNum( f.nBlockSize )
			+ (f.nSampleRate ? ", " + AudioNum( f.nSampleRate ) + " Hz" : std::string()) + ", " + AudioNum( f.nChannels ) + " channels" + (f.nBits ? ", " + AudioNum( f.nBits ) + " bit" : std::string());
	return true;
}

void FlacInfo( const BYTE* p, size_t n, AudioInfo& inf )
{
	FlacFrameHeader f;
	if ( !ParseFlacFrameHeader( p, n, f ) )
		return;
	inf.bHeader = true;
	if ( f.nSampleRate )
		inf.nSampleRate = f.nSampleRate;
	inf.nChannels = f.nChannels;
	if ( f.nBits )
		inf.nBitsPerSample = f.nBits;
	inf.sProfile = "FLAC";
}

bool DecodeFlacStreamInfo( std::span<const BYTE> s, CCodecOutput& out, AudioInfo* pInfo )
{
	if ( s.size() < 34 ) {
		out.Alert( ESeverity::Warning, "STREAMINFO too short!" );
		return false;
	}
	const BYTE* p = s.data();
	out.Value( 3, "BlockSize (min/max): " + AudioNum( BE16( p ) ) + "/" + AudioNum( BE16( p + 2 ) ) );
	out.Value( 3, "FrameSize (min/max): " + AudioNum( BE24( p + 4 ) ) + "/" + AudioNum( BE24( p + 7 ) ) );
	const QWORD x = BE64( p + 10 );
	const DWORD nRate = (DWORD)(x >> 44);
	const unsigned nChannels = (unsigned)(x >> 41 & 7) + 1, nBits = (unsigned)(x >> 36 & 31) + 1;
	const QWORD nTotal = x & 0xfffffffffULL;
	out.Value( 2, "SampleRate: " + AudioNum( nRate ) + " Hz" );
	out.Value( 2, "Channels: " + AudioNum( nChannels ) );
	out.Value( 2, "BitsPerSample: " + AudioNum( nBits ) );
	out.Value( 2, "TotalSamples: " + AudioNum( nTotal ) );
	out.Value( 3, "MD5 (16 bytes): " + AudioHexBytes( p + 18, 16 ) );
	if ( pInfo ) {
		pInfo->bHeader = true;
		pInfo->nSampleRate = nRate;
		pInfo->nChannels = nChannels;
		pInfo->nBitsPerSample = nBits;
		pInfo->nTotalSamples = nTotal;
		pInfo->nFrameSamples = BE16( p ) == BE16( p + 2 ) ? BE16( p ) : 0u;
		pInfo->sProfile = "FLAC";
	}
	return true;
}

bool DecodeFlacMetadata( std::span<const BYTE> s, CCodecOutput& out, AudioInfo* pInfo )
{
	size_t i = 0;
	if ( s.size() >= 4 && memcmp( s.data(), "fLaC", 4 ) == 0 )
		i = 4;
	bool bLast = false, bStreamInfo = false;
	std::vector<BYTE> vBlocks;
	while ( !bLast && i + 4 <= s.size() ) {
		const DWORD h = BE32( s.data() + i );
		bLast = (h & 0x80000000) != 0;
		const DWORD nType = h >> 24 & 0x7f;
		const size_t nLen = std::min<size_t>( h & 0xffffff, s.size() - i - 4 );
		const BYTE* p = s.data() + i + 4;
		if ( nType == 0 && nLen >= 34 )
			bStreamInfo = DecodeFlacStreamInfo( std::span<const BYTE>( p, nLen ), out, pInfo );
		else
			out.Value( 3, "Metadata Block Type " + AudioNum( nType ) + " (" + AudioNum( nLen ) + " bytes): " + AudioHexBytes( p, nLen ) );
		i += 4 + nLen;
	}
	if ( !bStreamInfo )
		out.Alert( ESeverity::Warning, "FLAC STREAMINFO missing!" );
	else if ( pInfo ) {
		pInfo->fccConfigBox = FourCC( "dfLa" );
		const size_t nStart = s.size() >= 4 && memcmp( s.data(), "fLaC", 4 ) == 0 ? 4 : 0;
		pInfo->vConfig.assign( s.begin() + (ptrdiff_t)nStart, s.begin() + (ptrdiff_t)std::min( i, s.size() ) );
	}
	return bStreamInfo;
}

} // namespace codec
