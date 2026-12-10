#include "Helper.h"
#include "CodecAudioImpl.h"
#include <cstring>

// Shared audio codec interface, see CodecAudio.h

namespace codec {

std::string AudioNum( QWORD n ) { return ToString( n ); }
void AudioAppend( std::string& s, const std::string& t, const char* sSep ) { if ( !t.empty() ) s += (s.empty() ? "" : sSep) + t; }

std::string AudioHex( QWORD n, int nDigits )
{
	std::stringstream s;
	s << "0x" << std::hex << std::uppercase << std::setfill( '0' ) << std::setw( nDigits ) << n;
	return s.str();
}

std::string AudioHexBytes( const BYTE* p, size_t n, size_t nMax )
{
	static constexpr char s_x[] = "0123456789ABCDEF";
	std::string s;
	for ( size_t i = 0; i < n && i < nMax; ++i ) {
		if ( i )
			s += ' ';
		s += s_x[p[i] >> 4];
		s += s_x[p[i] & 15];
	}
	if ( n > nMax )
		s += "...";
	return s;
}

static std::string Seconds( double f )
{
	const QWORD ms = (QWORD)(f * 1000.0 + 0.5);
	std::stringstream s;
	s << (ms / 3600000) << ":" << std::setfill( '0' ) << std::setw( 2 ) << (ms / 60000 % 60) << ":" << std::setw( 2 ) << (ms / 1000 % 60) << "." << std::setw( 3 ) << (ms % 1000);
	return s.str();
}

// -------------------------------------------------------------------------------------------------------------------------
// names and identification

const char* AudioName( EAudio e )
{
	static constexpr const char* s_a[] = { "unknown audio", "AAC", "AAC (ADTS)", "AAC (LATM)", "MPEG Audio", "AC-3", "E-AC-3", "DTS",
		"Dolby TrueHD/MLP", "Opus", "Vorbis", "FLAC", "ALAC", "PCM" };
	static_assert( std::size( s_a ) == (size_t)EAudio::Count );
	return (size_t)e < std::size( s_a ) ? s_a[(size_t)e] : s_a[0];
}

bool IsSyncAudio( EAudio e )
{
	return e == EAudio::AacAdts || e == EAudio::AacLatm || e == EAudio::Mpa || e == EAudio::Ac3 || e == EAudio::Eac3 || e == EAudio::Dts || e == EAudio::TrueHd;
}

EAudio AudioFromWaveTag( DWORD n )
{
	switch ( n ) {
	case 0x0001: case 0x0003: case 0xFFFE: return EAudio::Pcm;
	case 0x0050: case 0x0055: return EAudio::Mpa;
	case 0x00FF: case 0x1610: case 0x4143: case 0xA106: return EAudio::Aac;
	case 0x1600: return EAudio::AacAdts;
	case 0x1602: return EAudio::AacLatm;
	case 0x2000: return EAudio::Ac3;
	case 0x2001: return EAudio::Dts;
	case 0x6771: case 0x674F: case 0x6750: case 0x6751: case 0x676F: case 0x6770: return EAudio::Vorbis;
	case 0x704F: return EAudio::Opus;
	case 0xF1AC: return EAudio::Flac;
	case 0x6C61: return EAudio::Alac;
	default: return EAudio::Unknown;
	}
}

EAudio AudioFromIsoEntry( FOURCC fcc )
{
	struct Entry { FOURCC fcc; EAudio e; };
	static constexpr Entry s_a[] = {
		{ FourCC( "mp4a" ), EAudio::Aac }, { FourCC( "aacp" ), EAudio::Aac }, { FourCC( ".mp3" ), EAudio::Mpa }, { FourCC( "mp3 " ), EAudio::Mpa }, { FourCC( "mp1a" ), EAudio::Mpa },
		{ FourCC( "mp2a" ), EAudio::Mpa }, { FourCC( "ac-3" ), EAudio::Ac3 }, { FourCC( "ec-3" ), EAudio::Eac3 },
		{ FourCC( "dtsc" ), EAudio::Dts }, { FourCC( "dtsh" ), EAudio::Dts }, { FourCC( "dtsl" ), EAudio::Dts }, { FourCC( "dtse" ), EAudio::Dts }, { FourCC( "dtsx" ), EAudio::Dts },
		{ FourCC( "dts+" ), EAudio::Dts }, { FourCC( "dts-" ), EAudio::Dts }, { FourCC( "mlpa" ), EAudio::TrueHd }, { FourCC( "Opus" ), EAudio::Opus }, { FourCC( "fLaC" ), EAudio::Flac },
		{ FourCC( "alac" ), EAudio::Alac }, { FourCC( "lpcm" ), EAudio::Pcm }, { FourCC( "sowt" ), EAudio::Pcm }, { FourCC( "twos" ), EAudio::Pcm }, { FourCC( "in24" ), EAudio::Pcm },
		{ FourCC( "in32" ), EAudio::Pcm }, { FourCC( "fl32" ), EAudio::Pcm }, { FourCC( "fl64" ), EAudio::Pcm }, { FourCC( "raw " ), EAudio::Pcm }, { FourCC( "ipcm" ), EAudio::Pcm },
		{ FourCC( "fpcm" ), EAudio::Pcm }, { FourCC( "NONE" ), EAudio::Pcm } };
	for ( const Entry& x : s_a )
		if ( x.fcc == fcc )
			return x.e;
	return EAudio::Unknown;
}

EAudio AudioFromMatroska( std::string_view s )
{
	if ( s.starts_with( "A_AAC" ) )
		return EAudio::Aac;
	if ( s == "A_MPEG/L3" || s == "A_MPEG/L2" || s == "A_MPEG/L1" )
		return EAudio::Mpa;
	if ( s == "A_AC3" || s == "A_AC3/BSID9" || s == "A_AC3/BSID10" )
		return EAudio::Ac3;
	if ( s == "A_EAC3" )
		return EAudio::Eac3;
	if ( s.starts_with( "A_DTS" ) )
		return EAudio::Dts;
	if ( s == "A_TRUEHD" || s == "A_MLP" )
		return EAudio::TrueHd;
	if ( s == "A_OPUS" )
		return EAudio::Opus;
	if ( s == "A_VORBIS" )
		return EAudio::Vorbis;
	if ( s == "A_FLAC" )
		return EAudio::Flac;
	if ( s == "A_ALAC" )
		return EAudio::Alac;
	if ( s.starts_with( "A_PCM" ) )
		return EAudio::Pcm;
	return EAudio::Unknown;
}

EAudio AudioFromMp4ObjectType( unsigned n )
{
	switch ( n ) {
	case 0x40: case 0x66: case 0x67: case 0x68: return EAudio::Aac;
	case 0x69: case 0x6B: return EAudio::Mpa;
	case 0xA5: return EAudio::Ac3;
	case 0xA6: return EAudio::Eac3;
	case 0xA9: case 0xAA: case 0xAB: case 0xAC: return EAudio::Dts;
	case 0xAD: return EAudio::Opus;
	case 0xDD: return EAudio::Vorbis;
	default: return EAudio::Unknown;
	}
}

EAudio AudioFromStreamType( unsigned n )
{
	switch ( n ) {
	case 0x03: case 0x04: return EAudio::Mpa;
	case 0x0F: return EAudio::AacAdts;
	case 0x11: return EAudio::AacLatm;
	case 0x81: return EAudio::Ac3;
	case 0x82: case 0x85: case 0x86: return EAudio::Dts;
	case 0x83: return EAudio::TrueHd;
	case 0x84: case 0x87: case 0xA1: return EAudio::Eac3;
	default: return EAudio::Unknown;
	}
}

EAudio AudioFromFlvSoundFormat( unsigned n )
{
	switch ( n ) {
	case 0: case 3: return EAudio::Pcm;
	case 2: case 14: return EAudio::Mpa;
	case 10: return EAudio::Aac;
	default: return EAudio::Unknown;
	}
}

// -------------------------------------------------------------------------------------------------------------------------
// channels

static constexpr const char* s_asSpeakers[] = { "FL", "FR", "FC", "LFE", "BL", "BR", "FLC", "FRC", "BC",
	"SL", "SR", "TC", "TFL", "TFC", "TFR", "TBL", "TBC", "TBR" };

std::string ChannelMaskText( DWORD nMask )
{
	std::string s;
	for ( size_t i = 0; i < std::size( s_asSpeakers ); ++i )
		if ( nMask & (1u << i) )
			AudioAppend( s, s_asSpeakers[i], " " );
	if ( nMask & ~0x3ffffu )
		AudioAppend( s, "+reserved", " " );
	return s;
}

unsigned ChannelMaskCount( DWORD nMask )
{
	unsigned n = 0;
	for ( DWORD m = nMask & 0x3ffffu; m; m &= m - 1 )
		++n;
	return n;
}

std::string ChannelsText( unsigned n )
{
	const char* s = n == 1 ? " (mono)" : n == 2 ? " (stereo)" : n == 6 ? " (5.1)" : n == 8 ? " (7.1)" : "";
	return AudioNum( n ) + s;
}

std::string AudioInfo::Short() const
{
	std::string s = sProfile.empty() ? std::string( AudioName( eCodec ) ) : sProfile;
	if ( nSampleRate )
		AudioAppend( s, AudioNum( nSampleRate ) + " Hz" );
	if ( nChannels )
		AudioAppend( s, AudioNum( nChannels ) + (nChannels == 1 ? " channel" : " channels") );
	if ( nBitsPerSample )
		AudioAppend( s, AudioNum( nBitsPerSample ) + " bit" );
	if ( nBitrate )
		AudioAppend( s, AudioNum( (nBitrate + 500) / 1000 ) + " kbit/s" );
	return s;
}

// -------------------------------------------------------------------------------------------------------------------------
// frame headers

bool ParseAudioFrame( EAudio e, const BYTE* p, size_t n, AudioFrameHeader& h, bool bDesc )
{
	switch ( e ) {
	case EAudio::Mpa: return MpaFrame( p, n, h, bDesc );
	case EAudio::AacAdts: return AdtsFrame( p, n, h, bDesc );
	case EAudio::AacLatm: return LatmFrame( p, n, h, bDesc );
	case EAudio::Ac3: case EAudio::Eac3: return Ac3Frame( p, n, h, bDesc );
	case EAudio::Dts: return DtsFrame( p, n, h, bDesc );
	case EAudio::TrueHd: return TrueHdFrame( p, n, h, bDesc );
	case EAudio::Flac: return FlacFrame( p, n, h, bDesc );
	default: return false;
	}
}

static bool IsSyncByte( EAudio e, BYTE b )
{
	switch ( e ) {
	case EAudio::Mpa: case EAudio::AacAdts: case EAudio::Flac: return b == 0xFF;
	case EAudio::AacLatm: return b == 0x56;
	case EAudio::Ac3: case EAudio::Eac3: return b == 0x0B;
	case EAudio::Dts: return b == 0x7F || b == 0x64;
	default: return true;
	}
}

size_t FindAudioFrame( EAudio e, const BYTE* p, size_t n, size_t nSearch, AudioFrameHeader& h, bool bDesc )
{
	for ( size_t i = 0; i < n && i < nSearch; ++i ) {
		if ( e == EAudio::TrueHd ? (i + 8 > n || BE32( p + i + 4 ) >> 1 != 0xF8726FBAu >> 1) : !IsSyncByte( e, p[i] ) )
			continue;
		if ( !ParseAudioFrame( e, p + i, n - i, h, bDesc ) || h.nSize == 0 )
			continue;
		AudioFrameHeader h2;
		if ( i + h.nSize + 8 <= n && !ParseAudioFrame( e, p + i + h.nSize, n - i - h.nSize, h2, false ) )
			continue;
		return i;
	}
	return (size_t)-1;
}

bool DecodeAudioFrames( EAudio e, std::span<const BYTE> d, CCodecOutput& out, AudioInfo* pInfo )
{
	switch ( e ) {
	case EAudio::Mpa: return DecodeMpaFrames( d.data(), d.size(), out, pInfo );
	case EAudio::AacAdts: return DecodeAdtsFrames( d.data(), d.size(), out, pInfo );
	case EAudio::AacLatm: return DecodeLatmFrames( d.data(), d.size(), out, pInfo );
	case EAudio::Ac3: case EAudio::Eac3: return DecodeAc3Frames( d.data(), d.size(), out, pInfo );
	case EAudio::Dts: return DecodeDtsFrames( d.data(), d.size(), out, pInfo );
	case EAudio::TrueHd: return DecodeTrueHdFrames( d.data(), d.size(), out, pInfo );
	default: return false;
	}
}

// -------------------------------------------------------------------------------------------------------------------------
// CAudioStream

static constexpr size_t MAX_POSITIONS = 10;

CAudioStream::CAudioStream( EAudio e ) : m_e( e )
{
	m_info.eCodec = e;
}

std::unique_ptr<CAudioStream> CreateAudioStream( EAudio e )
{
	if ( e == EAudio::Unknown || e >= EAudio::Count )
		return nullptr;
	return std::make_unique<CAudioStream>( e );
}

// Xiph lacing (Matroska A_VORBIS CodecPrivate): first packet
static std::span<const BYTE> XiphFirstPacket( std::span<const BYTE> p )
{
	if ( p.size() < 3 || p[0] == 0 )
		return {};
	size_t i = 1, nLen = 0;
	for ( ; i < p.size() && p[i] == 0xFF; ++i )
		nLen += 255;
	if ( i >= p.size() )
		return {};
	nLen += p[i++];
	while ( i < p.size() && p[i] == 0xFF ) // second packet size (the first packet starts behind all sizes)
		++i;
	if ( i >= p.size() )
		return {};
	++i;
	if ( i + nLen > p.size() )
		return {};
	return p.subspan( i, nLen );
}

bool DecodeAudioConfig( EAudio e, std::span<const BYTE> rec, CCodecOutput& o, AudioInfo* pInfo )
{
	switch ( e ) {
	case EAudio::Aac: case EAudio::AacAdts: case EAudio::AacLatm: return DecodeAudioSpecificConfig( rec, o, pInfo );
	case EAudio::Ac3: return DecodeDac3( rec, o, pInfo );
	case EAudio::Eac3: return DecodeDec3( rec, o, pInfo );
	case EAudio::TrueHd: return DecodeDmlp( rec, o, pInfo );
	case EAudio::Dts: return DecodeDdts( rec, o, pInfo );
	case EAudio::Opus: return rec.size() >= 8 && memcmp( rec.data(), "OpusHead", 8 ) == 0 ? DecodeOpusHead( rec, o, pInfo ) : DecodeDOps( rec, o, pInfo );
	case EAudio::Vorbis:
		if ( rec.size() >= 7 && rec[0] == 1 && memcmp( rec.data() + 1, "vorbis", 6 ) == 0 )
			return DecodeVorbisIdent( rec, o, pInfo );
		return DecodeVorbisIdent( XiphFirstPacket( rec ), o, pInfo );
	case EAudio::Flac: return rec.size() == 34 ? DecodeFlacStreamInfo( rec, o, pInfo ) : DecodeFlacMetadata( rec, o, pInfo );
	case EAudio::Alac: return DecodeAlacConfig( rec, o, pInfo );
	default: return false;
	}
}

bool CAudioStream::Config( std::span<const BYTE> rec, CCodecOutput* pOut )
{
	CCodecOutput tmp;
	return DecodeAudioConfig( m_e, rec, pOut ? *pOut : tmp, &m_info );
}

void CAudioStream::Note( std::vector<QWORD>& v, QWORD nPos ) const
{
	if ( v.size() < MAX_POSITIONS )
		v.push_back( nPos );
}

std::string CAudioStream::Positions( const std::vector<QWORD>& v, QWORD nTotal ) const
{
	std::string s;
	for ( size_t i = 0; i < v.size(); ++i )
		s += (i ? ", " : " (at ") + AudioNum( v[i] );
	if ( !v.empty() )
		s += nTotal > v.size() ? ", ...)" : ")";
	return s;
}

void CAudioStream::NoteFirst( const AudioFrameHeader& h, const BYTE* p, size_t n )
{
	if ( !m_bFirst )
		return;
	m_bFirst = false;
	if ( m_info.bHeader )
		return;
	switch ( h.eCodec ) {
	case EAudio::Mpa: MpaInfo( p, n, m_info ); break;
	case EAudio::AacAdts: AdtsInfo( p, n, m_info ); break;
	case EAudio::Ac3: case EAudio::Eac3: Ac3Info( p, n, m_info ); break;
	case EAudio::Dts: DtsInfo( p, n, m_info ); break;
	case EAudio::TrueHd: TrueHdInfo( p, n, m_info ); break;
	case EAudio::Flac: FlacInfo( p, n, m_info ); break;
	default:
		if ( h.nSampleRate ) {
			m_info.bHeader = true;
			m_info.nSampleRate = h.nSampleRate;
			m_info.nChannels = h.nChannels;
		}
		break;
	}
}

void CAudioStream::CountFrame( const AudioFrameHeader& h, QWORD nSize )
{
	CAudioStats& s = m_st;
	const QWORD nPos = m_bStream ? m_nStreamPos : (m_bPos ? m_nPos : s.nSamples - 1);
	if ( h.nCrc == 1 )
		++s.nCrcOk;
	else if ( h.nCrc == 0 ) {
		++s.nCrcErr;
		Note( s.vCrcPos, nPos );
	} else if ( h.nCrc == 2 )
		++s.nCrcUnchecked;
	if ( nSize ) {
		if ( s.nSizeMin == 0 || nSize < s.nSizeMin )
			s.nSizeMin = nSize;
		s.nSizeMax = std::max( s.nSizeMax, nSize );
	}
	if ( h.bExtension ) {
		++s.nExtFrames;
		return;
	}
	++s.nFrames;
	const DWORD nRate = h.nSampleRate ? h.nSampleRate : m_info.nSampleRate;
	unsigned nSamples = h.nSamples;
	if ( nSamples == 0 && h.eCodec == EAudio::TrueHd )
		nSamples = nRate / 1200;
	s.nPcmSamples += nSamples;
	if ( nRate )
		s.fDuration += (double)nSamples / nRate;
	if ( h.nBitrate && (s.mBitrate.size() < 64 || s.mBitrate.count( h.nBitrate / 1000 )) )
		++s.mBitrate[h.nBitrate / 1000];
	if ( h.nParams || h.nMode || s.nFrames == 1 ) {
		if ( s.nFrames == 1 || (m_nRefParams == 0 && m_nRefMode == 0) ) {
			m_nRefParams = h.nParams;
			m_nRefMode = h.nMode;
		} else if ( h.nParams != 0 && h.nParams != m_nRefParams ) {
			++s.nChanges;
			Note( s.vChangePos, nPos );
			m_nRefParams = h.nParams;
			m_nRefMode = h.nMode;
		} else if ( h.nMode != m_nRefMode ) { // e.g. MPEG audio stereo/joint stereo switching: normal
			++s.nModeChanges;
			m_nRefMode = h.nMode;
		}
	}
}

AudioFrameHeader CAudioStream::Frame( std::span<const BYTE> data, CCodecOutput* pTrace, QWORD nFullSize )
{
	CAudioStats& s = m_st;
	const BYTE* p = data.data();
	const size_t n = data.size();
	const QWORD nSize = nFullSize > n ? nFullSize : n;
	const QWORD nSample = s.nSamples++;
	const QWORD nPos = m_bPos ? m_nPos : nSample;
	s.nBytes += nSize;
	const bool bIncomplete = nFullSize > n;
	if ( bIncomplete )
		++s.nIncomplete;
	AudioFrameHeader first;
	if ( IsSyncAudio( m_e ) ) {
		size_t i = 0;
		unsigned nFrames = 0;
		while ( i + 4 <= n ) {
			AudioFrameHeader h;
			if ( !ParseAudioFrame( m_e, p + i, n - i, h, pTrace && nFrames == 0 ) ) {
				if ( nFrames > 0 )
					break;
				++s.nNoSync;
				Note( s.vNoSyncPos, nPos );
				const size_t k = FindAudioFrame( m_e, p + i + 1, n - i - 1, AUDIO_SYNC_SEARCH, h, pTrace != nullptr );
				if ( k == (size_t)-1 )
					break;
				i += 1 + k;
				continue;
			}
			if ( nFrames == 0 ) {
				first = h;
				NoteFirst( h, p + i, n - i );
			}
			++nFrames;
			CountFrame( h, 0 );
			if ( h.nSize == 0 || i + h.nSize > n )
				break;
			i += h.nSize;
		}
		if ( nFrames > 1 )
			++s.nMultiFrame;
		if ( s.nSizeMin == 0 || nSize < s.nSizeMin )
			s.nSizeMin = nSize;
		s.nSizeMax = std::max( s.nSizeMax, nSize );
		if ( pTrace && nFrames )
			pTrace->Value( 3, first.sDesc + (nFrames > 1 ? " (" + AudioNum( nFrames ) + " frames)" : std::string()) );
		return first;
	}
	first.eCodec = m_e;
	first.nSampleRate = m_info.nSampleRate;
	first.nChannels = m_info.nChannels;
	switch ( m_e ) {
	case EAudio::Aac:
		first.nSamples = m_info.nFrameSamples ? m_info.nFrameSamples : 1024u;
		break;
	case EAudio::Opus:
		if ( n >= 8 && (memcmp( p, "OpusHead", 8 ) == 0 || memcmp( p, "OpusTags", 8 ) == 0) ) {
			++s.nHeaderPackets;
			return first;
		}
		first.nSamples = OpusPacketSamples( p, n );
		first.nSampleRate = 48000;
		if ( !first.nChannels && n > 0 )
			first.nChannels = (p[0] & 0x04) ? 2 : 1; // TOC stereo flag (without OpusHead/dOps: MPEG-TS)
		if ( first.nSamples == 0 && n > 0 ) {
			++s.nNoSync;
			Note( s.vNoSyncPos, nPos );
		}
		break;
	case EAudio::Vorbis:
		if ( n >= 7 && (p[0] & 1) && memcmp( p + 1, "vorbis", 6 ) == 0 ) {
			++s.nHeaderPackets;
			if ( p[0] == 1 && !m_info.bHeader ) {
				CCodecOutput o;
				DecodeVorbisIdent( data, o, &m_info );
			}
			return first;
		}
		if ( n && (p[0] & 1) ) {
			++s.nNoSync;
			Note( s.vNoSyncPos, nPos );
		}
		break;
	case EAudio::Flac: {
		AudioFrameHeader h;
		if ( !FlacFrame( p, n, h, pTrace != nullptr ) ) {
			++s.nNoSync;
			Note( s.vNoSyncPos, nPos );
			break;
		}
		NoteFirst( h, p, n );
		if ( !bIncomplete && n >= 4 )
			h.nCrc = Crc16( p, n ) == 0 ? 1 : 0; // CRC-16 of the frame incl. the stored CRC is 0
		first = h;
		break; }
	case EAudio::Alac:
		first.nSamples = m_info.nFrameSamples;
		break;
	case EAudio::Pcm:
		if ( m_info.nChannels && m_info.nBitsPerSample )
			first.nSamples = (unsigned)(nSize * 8 / ((QWORD)m_info.nChannels * m_info.nBitsPerSample));
		break;
	default:
		break;
	}
	if ( !m_info.bHeader )
		NoteFirst( first, p, n );
	CountFrame( first, nSize );
	if ( pTrace && !first.sDesc.empty() )
		pTrace->Value( 3, first.sDesc );
	return first;
}

size_t CAudioStream::NextCandidate( size_t nFrom ) const
{
	const size_t n = m_vBuf.size();
	if ( m_e == EAudio::TrueHd ) {
		for ( size_t i = nFrom; i + 4 < n; ++i ) {
			const void* q = memchr( m_vBuf.data() + i + 4, 0xF8, n - i - 4 );
			if ( !q )
				return n >= 8 ? n - 7 : nFrom;
			i = (size_t)((const BYTE*)q - m_vBuf.data()) - 4;
			if ( i + 8 > n || BE32( m_vBuf.data() + i + 4 ) >> 1 == 0xF8726FBAu >> 1 )
				return i;
		}
		return n >= 8 ? n - 7 : nFrom;
	}
	for ( size_t i = nFrom; i < n; ++i )
		if ( IsSyncByte( m_e, m_vBuf[i] ) )
			return i;
	return n;
}

void CAudioStream::FlushJunk()
{
	if ( m_nJunkLen == 0 )
		return;
	++m_st.nJunk;
	m_st.nJunkBytes += m_nJunkLen;
	Note( m_st.vJunkPos, m_nJunkStart );
	m_nJunkLen = 0;
}

void CAudioStream::StreamFrame( const AudioFrameHeader& h, const BYTE* p, size_t nAvail )
{
	if ( m_st.nSamples == 0 && m_nJunkStart == 0 && m_nJunkLen > 0 ) { // data before the first frame: not a sync loss
		m_st.nLeadingJunk = m_nJunkLen;
		m_nJunkLen = 0;
	}
	FlushJunk();
	++m_st.nSamples;
	m_st.nBytes += h.nSize;
	if ( !h.bExtension || m_bFirst )
		NoteFirst( h, p, nAvail );
	CountFrame( h, h.nSize );
	m_nBufPos += h.nSize;
	m_nStreamPos += h.nSize;
	m_bInSync = true;
}

void CAudioStream::Stream( std::span<const BYTE> data )
{
	if ( !IsSyncAudio( m_e ) || data.empty() )
		return;
	m_bStream = true;
	if ( m_nBufPos > 0 && (m_nBufPos >= 65536 || m_nBufPos * 2 >= m_vBuf.size()) ) {
		m_vBuf.erase( m_vBuf.begin(), m_vBuf.begin() + (ptrdiff_t)m_nBufPos );
		m_nBufPos = 0;
	}
	m_vBuf.insert( m_vBuf.end(), data.begin(), data.end() );
	for ( ;; ) {
		const size_t nAvail = m_vBuf.size() - m_nBufPos;
		if ( nAvail < 16 )
			break;
		const BYTE* p = m_vBuf.data() + m_nBufPos;
		AudioFrameHeader h;
		bool bOK = ParseAudioFrame( m_e, p, nAvail, h, false );
		if ( bOK && h.nSize == 0 && m_e == EAudio::Mpa ) { // free format: the next header with the same parameters
			size_t k = 4;
			for ( ; k + 4 <= nAvail; ++k ) {
				AudioFrameHeader h2;
				if ( p[k] == 0xFF && MpaFrame( p + k, nAvail - k, h2, false ) && h2.nParams == h.nParams )
					break;
			}
			if ( k + 4 > nAvail ) {
				if ( nAvail < 65536 )
					break; // need more data
				bOK = false;
			} else
				h.nSize = k;
		}
		if ( bOK && !m_bInSync ) { // a new sync must be confirmed by the next frame header
			if ( m_e == EAudio::TrueHd && h.nSampleRate == 0 && !h.bExtension )
				bOK = false;
			else if ( h.nSize + 8 > nAvail )
				break;
			else {
				AudioFrameHeader h2;
				bOK = ParseAudioFrame( m_e, p + h.nSize, nAvail - h.nSize, h2, false );
			}
		}
		if ( bOK && h.nSize > nAvail )
			break; // need more data
		if ( bOK ) {
			StreamFrame( h, p, nAvail );
			continue;
		}
		// no frame here: skip to the next sync word candidate
		if ( m_nJunkLen == 0 )
			m_nJunkStart = m_nStreamPos;
		const size_t nNext = std::max( NextCandidate( m_nBufPos + 1 ), m_nBufPos + 1 );
		const size_t nSkip = std::min( nNext, m_vBuf.size() ) - m_nBufPos;
		m_nJunkLen += nSkip;
		m_nBufPos += nSkip;
		m_nStreamPos += nSkip;
		m_bInSync = false;
	}
}

void CAudioStream::StreamEnd()
{
	if ( !m_bStream )
		return;
	// rest of the buffer: frames without a confirming successor count if in sync, if they end exactly at the end or their CRC is OK
	for ( size_t nAvail = m_vBuf.size() - m_nBufPos; nAvail > 0; nAvail = m_vBuf.size() - m_nBufPos ) {
		const BYTE* p = m_vBuf.data() + m_nBufPos;
		AudioFrameHeader h;
		const bool bOK = ParseAudioFrame( m_e, p, nAvail, h, false ) && h.nSize > 0;
		if ( bOK && h.nSize <= nAvail && (m_bInSync || h.nSize == nAvail || h.nCrc == 1) ) {
			StreamFrame( h, p, nAvail );
			continue;
		}
		if ( bOK && m_bInSync )
			++m_st.nTruncated;
		else {
			if ( m_nJunkLen == 0 )
				m_nJunkStart = m_nStreamPos;
			m_nJunkLen += nAvail;
		}
		break;
	}
	FlushJunk();
	m_vBuf.clear();
	m_nBufPos = 0;
	m_bInSync = false;
}

std::string CAudioStream::SummaryLine() const
{
	const CAudioStats& s = m_st;
	std::string t = AudioNum( s.nFrames ) + " frames";
	if ( s.fDuration > 0 )
		AudioAppend( t, Seconds( s.fDuration ) );
	if ( s.fDuration > 0 && s.nBytes )
		AudioAppend( t, AudioNum( (QWORD)((double)s.nBytes * 8 / s.fDuration / 1000 + 0.5) ) + " kbit/s" + (s.mBitrate.size() == 1 ? " CBR" : s.mBitrate.size() > 1 ? " VBR" : "") );
	if ( s.nCrcErr )
		AudioAppend( t, AudioNum( s.nCrcErr ) + " CRC errors" );
	if ( s.nNoSync || s.nJunk )
		AudioAppend( t, AudioNum( s.nNoSync + s.nJunk ) + " sync errors" );
	return t;
}

void CAudioStream::Summary( CCodecOutput& out ) const
{
	const CAudioStats& s = m_st;
	if ( s.nSamples == 0 )
		return;
	if ( m_info.bHeader && (m_bStream || m_bShowFormat) ) // byte streams (MPEG-PS/TS, raw files): the parameters of the first frame
		out.Value( 2, "Format: " + m_info.Short() );
	std::string t = "Frames: " + AudioNum( s.nFrames );
	if ( s.nExtFrames )
		t += ", extension frames " + AudioNum( s.nExtFrames );
	if ( s.fDuration > 0 )
		t += ", duration " + Seconds( s.fDuration ) + " (" + AudioNum( s.nPcmSamples ) + " samples)";
	out.Value( 2, t );
	if ( s.mBitrate.size() == 1 )
		out.Value( 2, "Bit rate: constant " + AudioNum( s.mBitrate.begin()->first ) + " kbit/s" );
	else if ( s.mBitrate.size() > 1 )
		out.Value( 2, "Bit rate: variable, " + AudioNum( s.mBitrate.begin()->first ) + " - " + AudioNum( s.mBitrate.rbegin()->first ) + " kbit/s (" + AudioNum( s.mBitrate.size() ) + " values)" );
	if ( s.fDuration > 0 && s.nBytes )
		out.Value( 3, "Average bit rate: " + AudioNum( (QWORD)((double)s.nBytes * 8 / s.fDuration / 1000 + 0.5) ) + " kbit/s" );
	if ( s.nSizeMax )
		out.Value( 3, std::string( m_bStream ? "Frame" : "Sample" ) + " sizes min/avg/max: " + AudioNum( s.nSizeMin ) + "/" + AudioNum( s.nBytes / std::max<QWORD>( 1, s.nSamples ) ) + "/" + AudioNum( s.nSizeMax ) + " bytes" );
	if ( s.nMultiFrame )
		out.Value( 3, AudioNum( s.nMultiFrame ) + " " + m_sUnit + "s contain more than one frame" );
	if ( s.nCrcOk || s.nCrcErr )
		out.Value( 2, "CRC: " + AudioNum( s.nCrcOk ) + " ok, " + AudioNum( s.nCrcErr ) + " errors" );
	if ( s.nCrcErr )
		out.Alert( ESeverity::Warning, AudioNum( s.nCrcErr ) + " frames with CRC errors" + Positions( s.vCrcPos, s.nCrcErr ) + "!" );
	if ( s.nCrcUnchecked )
		out.Value( 3, AudioNum( s.nCrcUnchecked ) + " frames with CRC (not checked)" );
	if ( s.nNoSync )
		out.Alert( ESeverity::Warning, AudioNum( s.nNoSync ) + " " + m_sUnit + "s do not start with a valid " + AudioName( m_e ) + " frame" + Positions( s.vNoSyncPos, s.nNoSync ) + "!" );
	if ( s.nLeadingJunk )
		out.Alert( ESeverity::Info, "The stream starts " + AudioNum( s.nLeadingJunk ) + " bytes before the first frame." );
	if ( s.nJunk )
		out.Alert( ESeverity::Warning, "Data between frames skipped "+ AudioNum( s.nJunk ) + " times, " + AudioNum( s.nJunkBytes ) + " bytes" + Positions( s.vJunkPos, s.nJunk ) );
	if ( s.nChanges )
		out.Alert( ESeverity::Warning, "Stream parameters (sample rate, channels, layer/profile) change " + AudioNum( s.nChanges ) + " times" + Positions( s.vChangePos, s.nChanges ) + "!" );
	if ( s.nModeChanges )
		out.Value( 3, "Mode changes (channel mode, bsmod, blocks, bit rate code): " + AudioNum( s.nModeChanges ) );
	if ( s.nTruncated )
		out.Alert( ESeverity::Info, "The last frame is truncated." );
	if ( s.nIncomplete )
		out.Value( 3, AudioNum( s.nIncomplete ) + " " + m_sUnit + "s were analysed partially" );
	if ( s.nHeaderPackets )
		out.Value( 3, AudioNum( s.nHeaderPackets ) + " header packets in the stream" );
}

// -------------------------------------------------------------------------------------------------------------------------
// WAVEFORMATEX extra data

static void Flag( CCodecOutput& out, const char* s, bool b )
{
	if ( b )
		out.Value( 1, "+ " + std::string( s ) );
	else
		out.Value( 3, "- " + std::string( s ) );
}

static std::string GuidText( const BYTE* p )
{
	std::stringstream s;
	s << std::hex << std::setfill( '0' ) << "{" << std::setw( 8 ) << LE32( p ) << "-" << std::setw( 4 ) << LE16( p + 4 ) << "-" << std::setw( 4 ) << LE16( p + 6 ) << "-";
	for ( int i = 8; i < 16; ++i ) {
		if ( i == 10 )
			s << "-";
		s << std::setw( 2 ) << (unsigned)p[i];
	}
	s << "}";
	return s.str();
}

bool DecodeWaveFormatExtra( DWORD nTag, std::span<const BYTE> extra, CCodecOutput& out, AudioInfo* pInfo )
{
	const BYTE* p = extra.data();
	const size_t nSize = extra.size();
	auto WmaOptions = [&out]( WORD w ) {
		out.Begin( 1, "EncodeOptions: 0x" + ToHexString( w ) );
		Flag( out, "UseExpVLC", (w & 0x0001) != 0 );
		Flag( out, "UseBitReservoir", (w & 0x0002) != 0 );
		Flag( out, "UseVariableBlockLength", (w & 0x0004) != 0 );
		out.End();
	};
	size_t nExpected = 0;
	bool bDecoded = false;
	switch ( nTag ) {
	case 0x0160: // MSAUDIO1WAVEFORMAT
		nExpected = 4;
		if ( nSize >= nExpected ) {
			out.Value( 1, "SamplesPerBlock: " + AudioNum( LE16( p ) ) );
			WmaOptions( LE16( p + 2 ) );
			bDecoded = true;
		}
		break;
	case 0x0161: // WMAUDIO2WAVEFORMAT
		nExpected = 10;
		if ( nSize >= nExpected ) {
			out.Value( 1, "SamplesPerBlock: " + AudioNum( LE32( p ) ) );
			WmaOptions( LE16( p + 4 ) );
			out.Value( 1, "SuperBlockAlign: " + AudioNum( LE32( p + 6 ) ) );
			bDecoded = true;
		}
		break;
	case 0x0162: // WMAUDIO3WAVEFORMAT (Pro)
	case 0x0163: // WMAUDIO3WAVEFORMAT (Lossless)
		nExpected = 18;
		if ( nSize >= nExpected ) {
			out.Value( 1, "ValidBitsPerSample: " + AudioNum( LE16( p ) ) );
			out.Value( 1, "ChannelMask: 0x" + ToHexString( LE32( p + 2 ) ) + " (" + ChannelMaskText( LE32( p + 2 ) ) + ")" );
			out.Value( 1, "Reserved1: 0x" + ToHexString( LE32( p + 6 ) ) );
			out.Value( 1, "Reserved2: 0x" + ToHexString( LE32( p + 10 ) ) );
			const WORD w = LE16( p + 14 );
			out.Begin( 1, "EncodeOptions: 0x" + ToHexString( w ) );
			out.Value( 1, "MaxSubframes: " + AudioNum( 1ull << ((w & 0x0038) >> 3) ) );
			Flag( out, "LengthPrefix", (w & 0x0040) != 0 );
			Flag( out, "DynamicRangeCompression", (w & 0x0080) != 0 );
			out.End();
			out.Value( 1, "Reserved3: 0x" + ToHexString( LE16( p + 16 ) ) );
			if ( pInfo )
				pInfo->nChannelMask = LE32( p + 2 );
			bDecoded = true;
		}
		break;
	case 0x0055: // MPEGLAYER3WAVEFORMAT
		nExpected = 12;
		if ( nSize >= nExpected ) {
			out.Value( 1, "ID: " + AudioNum( LE16( p ) ) + (LE16( p ) == 1 ? " (MPEGLAYER3_ID_MPEG)" : "") );
			out.Value( 1, "Flags: 0x" + ToHexString( LE32( p + 2 ) ) );
			out.Value( 1, "BlockSize: " + AudioNum( LE16( p + 6 ) ) );
			out.Value( 1, "FramesPerBlock: " + AudioNum( LE16( p + 8 ) ) );
			out.Value( 1, "CodecDelay: " + AudioNum( LE16( p + 10 ) ) );
			bDecoded = true;
		}
		break;
	case 0x0050: // MPEG1WAVEFORMAT
		nExpected = 22;
		if ( nSize >= nExpected ) {
			const WORD nLayer = LE16( p );
			out.Value( 1, "HeadLayer: 0x" + ToHexString( nLayer ) + (nLayer == 1 ? " (Layer I)" : nLayer == 2 ? " (Layer II)" : nLayer == 4 ? " (Layer III)" : "") );
			out.Value( 1, "HeadBitrate: " + AudioNum( LE32( p + 2 ) ) );
			out.Value( 1, "HeadMode: 0x" + ToHexString( LE16( p + 6 ) ) + ", HeadModeExt: 0x" + ToHexString( LE16( p + 8 ) ) + ", HeadEmphasis: " + AudioNum( LE16( p + 10 ) )
				+ ", HeadFlags: 0x" + ToHexString( LE16( p + 12 ) ) );
			bDecoded = true;
		}
		break;
	case 0x1610: // HEAACWAVEINFO + AudioSpecificConfig
		nExpected = 12;
		if ( nSize >= nExpected ) {
			static constexpr const char* s_aType[] = { "raw", "ADTS", "ADIF", "LOAS" };
			const WORD nType = LE16( p );
			out.Value( 1, "PayloadType: " + AudioNum( nType ) + (nType < 4 ? " (" + std::string( s_aType[nType] ) + ")" : std::string()) + ", AudioProfileLevelIndication: 0x" + ToHexString( LE16( p + 2 ) )
				+ ", StructType: " + AudioNum( LE16( p + 4 ) ) );
			if ( nSize > 12 && nType == 0 )
				DecodeAudioSpecificConfig( extra.subspan( 12 ), out, pInfo );
			bDecoded = true;
		}
		break;
	case 0x00FF: // raw AAC: AudioSpecificConfig
		if ( nSize >= 2 ) {
			DecodeAudioSpecificConfig( extra, out, pInfo );
			bDecoded = true;
		}
		break;
	case 0xFFFE: // WAVEFORMATEXTENSIBLE
		nExpected = 22;
		if ( nSize >= nExpected ) {
			out.Value( 1, "ValidBitsPerSample: " + AudioNum( LE16( p ) ) );
			out.Value( 1, "ChannelMask: 0x" + ToHexString( LE32( p + 2 ) ) + " (" + ChannelMaskText( LE32( p + 2 ) ) + ")" );
			const std::string sGuid = GuidText( p + 6 );
			std::string s = "SubFormat: " + sGuid;
			if ( sGuid.length() == 38 && sGuid.substr( 9 ) == "-0000-0010-8000-00aa00389b71}" )
				s += " (FormatTag 0x" + ToHexString( LE16( p + 6 ) ) + ")";
			out.Value( 1, s );
			if ( pInfo ) {
				pInfo->nChannelMask = LE32( p + 2 );
				pInfo->nBitsPerSample = LE16( p );
			}
			bDecoded = true;
		}
		break;
	default:
		break;
	}
	if ( nExpected > 0 && !bDecoded )
		out.Alert( ESeverity::Warning, "CodecSpecificData too small for this format, expected " + AudioNum( nExpected ) + " bytes!" );
	return bDecoded;
}

// -------------------------------------------------------------------------------------------------------------------------
// LPCM

bool DecodeDvdLpcmHeader( std::span<const BYTE> pl, CCodecOutput& out, LpcmInfo* pInfo )
{
	if ( pl.size() < 6 ) {
		out.Alert( ESeverity::Warning, "LPCM header too short" );
		return false;
	}
	static constexpr DWORD s_anRate[4] = { 48000, 96000, 44100, 32000 };
	const unsigned nQuant = pl[4] >> 6, nCh = (pl[4] & 7) + 1u;
	const DWORD nRate = s_anRate[(pl[4] >> 4) & 3];
	const unsigned nBits = nQuant == 0 ? 16 : (nQuant == 1 ? 20 : (nQuant == 2 ? 24 : 0));
	out.Value( 2, "LPCM: " + (nBits ? AudioNum( nBits ) + " bit" : std::string( "reserved quantization" )) + ", " + AudioNum( nRate ) + " Hz, " + AudioNum( nCh ) + " channel(s)"
		+ (nBits ? ", " + AudioNum( (QWORD)nBits * nRate * nCh / 1000 ) + " kbit/s" : std::string()) );
	out.Value( 3, "number_of_frame_headers " + AudioNum( pl[0] ) + ", first_access_unit_pointer " + AudioNum( BE16( pl.data() + 1 ) ) + ", emphasis " + AudioNum( pl[3] >> 7 ) + ", mute " + AudioNum( (pl[3] >> 6) & 1 )
		+ ", frame_number " + AudioNum( pl[3] & 0x1F ) + ", dynamic_range " + AudioHex( pl[5], 2 ) );
	const bool bValid = nQuant != 3 && nCh <= 8;
	if ( !bValid )
		out.Alert( ESeverity::Warning, "Invalid LPCM header" );
	if ( pInfo ) {
		pInfo->nSampleRate = nRate;
		pInfo->nChannels = nCh;
		pInfo->nBits = nBits;
		pInfo->bValid = bValid;
	}
	return bValid;
}

bool DecodeBdLpcmHeader( std::span<const BYTE> p, CCodecOutput& out, LpcmInfo* pInfo )
{
	if ( p.size() < 4 ) {
		out.Alert( ESeverity::Warning, "LPCM header too short" );
		return false;
	}
	static constexpr const char* s_aAssign[16] = { nullptr, "1/0 (mono)", nullptr, "2/0 (stereo)", "3/0", "2/1", "3/1", "2/2", "3/2", "3/2 + LFE", "3/4", "3/4 + LFE" };
	static constexpr BYTE s_anCh[16] = { 0, 1, 0, 2, 3, 3, 4, 4, 5, 6, 7, 8 };
	const DWORD nPayload = BE16( p.data() );
	const unsigned nAssign = p[2] >> 4, nRateCode = p[2] & 15, nBitsCode = p[3] >> 6;
	const DWORD nRate = nRateCode == 1 ? 48000 : nRateCode == 4 ? 96000 : nRateCode == 5 ? 192000 : 0;
	const unsigned nBits = nBitsCode == 1 ? 16 : nBitsCode == 2 ? 20 : nBitsCode == 3 ? 24 : 0;
	const unsigned nCh = s_anCh[nAssign];
	out.Value( 2, "Blu-ray LPCM: " + (nBits ? AudioNum( nBits ) + " bit" : std::string( "reserved bits_per_sample" )) + ", " + (nRate ? AudioNum( nRate ) + " Hz" : std::string( "reserved sampling_frequency" ))
		+ ", " + (s_aAssign[nAssign] ? std::string( s_aAssign[nAssign] ) : "reserved channel_assignment " + AudioNum( nAssign )) + ", audio_data_payload_size " + AudioNum( nPayload ) );
	const bool bValid = nRate && nBits && nCh;
	if ( !bValid )
		out.Alert( ESeverity::Warning, "Invalid Blu-ray LPCM header" );
	if ( pInfo ) {
		pInfo->nSampleRate = nRate;
		pInfo->nChannels = nCh;
		pInfo->nBits = nBits;
		pInfo->nPayload = nPayload;
		pInfo->bValid = bValid;
	}
	return bValid;
}

bool DecodeAes3Header( std::span<const BYTE> p, CCodecOutput& out, LpcmInfo* pInfo )
{
	if ( p.size() < 4 ) {
		out.Alert( ESeverity::Warning, "SMPTE 302M header too short" );
		return false;
	}
	const DWORD nSize = BE16( p.data() );
	const unsigned nCh = 2u * ((p[2] >> 6) + 1u), nId = ((p[2] & 0x3F) << 2) | (p[3] >> 6), nBitsCode = (p[3] >> 4) & 3;
	const unsigned nBits = nBitsCode == 0 ? 16 : nBitsCode == 1 ? 20 : nBitsCode == 2 ? 24 : 0;
	out.Value( 2, "SMPTE 302M: " + (nBits ? AudioNum( nBits ) + " bit" : std::string( "reserved bits_per_sample" )) + ", 48000 Hz, " + AudioNum( nCh ) + " channels, audio_packet_size " + AudioNum( nSize )
		+ ", channel_identification " + AudioNum( nId ) );
	const unsigned nGroup = nBits == 16 ? 5 : nBits == 20 ? 6 : 7; // bytes per channel pair sample
	const bool bValid = nBits != 0 && nSize % (nGroup * nCh / 2) == 0;
	if ( nBits == 0 )
		out.Alert( ESeverity::Warning, "Invalid SMPTE 302M header" );
	else if ( !bValid )
		out.Alert( ESeverity::Warning, "audio_packet_size " + AudioNum( nSize ) + " is no multiple of the sample size" );
	if ( pInfo ) {
		pInfo->nSampleRate = 48000;
		pInfo->nChannels = nCh;
		pInfo->nBits = nBits;
		pInfo->nPayload = nSize;
		pInfo->bValid = bValid;
	}
	return bValid;
}

// -------------------------------------------------------------------------------------------------------------------------
// ALAC

bool DecodeAlacConfig( std::span<const BYTE> s, CCodecOutput& out, AudioInfo* pInfo )
{
	if ( s.size() >= 12 && memcmp( s.data() + 4, "frma", 4 ) == 0 && BE32( s.data() ) >= 8 && BE32( s.data() ) <= s.size() ) // CAF/QuickTime 'wave' style: frma + alac atom
		s = s.subspan( BE32( s.data() ) );
	if ( s.size() >= 36 && memcmp( s.data() + 4, "alac", 4 ) == 0 )
		s = s.subspan( 12 );
	if ( s.size() == 28 ) // full box variant in MP4
		s = s.subspan( 4 );
	if ( s.size() < 24 ) {
		out.Alert( ESeverity::Warning, "ALACSpecificConfig too short!" );
		return false;
	}
	const BYTE* p = s.data();
	const DWORD nFrame = BE32( p ), nRate = BE32( p + 20 );
	const unsigned nBits = p[5], nCh = p[9];
	out.Value( 3, "FrameLength: " + AudioNum( nFrame ) );
	out.Value( 3, "CompatibleVersion: " + AudioNum( p[4] ) );
	if ( p[4] != 0 )
		out.Alert( ESeverity::Warning, "compatibleVersion 0 expected!" );
	out.Value( 2, "BitDepth: " + AudioNum( nBits ) );
	out.Value( 3, "RiceParameters pb/mb/kb: " + AudioNum( p[6] ) + "/" + AudioNum( p[7] ) + "/" + AudioNum( p[8] ) );
	out.Value( 2, "Channels: " + AudioNum( nCh ) );
	out.Value( 3, "MaxRun: " + AudioNum( BE16( p + 10 ) ) );
	out.Value( 3, "MaxFrameBytes: " + AudioNum( BE32( p + 12 ) ) );
	out.Value( 3, "AvgBitRate: " + AudioNum( BE32( p + 16 ) ) );
	out.Value( 2, "SampleRate: " + AudioNum( nRate ) + " Hz" );
	if ( pInfo ) {
		pInfo->bHeader = true;
		pInfo->nSampleRate = nRate;
		pInfo->nChannels = nCh;
		pInfo->nBitsPerSample = nBits;
		pInfo->nFrameSamples = nFrame;
		pInfo->nBitrate = BE32( p + 16 );
		pInfo->sProfile = "ALAC";
		pInfo->fccConfigBox = FourCC( "alac" );
		pInfo->vConfig.assign( s.begin(), s.begin() + 24 );
	}
	return true;
}

} // namespace codec
