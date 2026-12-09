#include "Helper.h"
#include "CodecAudioImpl.h"

// AAC (ISO/IEC 14496-3, 13818-7): AudioSpecificConfig, ADTS, LOAS/LATM, see CodecAudio.h

namespace codec {

DWORD AacSampleRate( unsigned nIndex )
{
	static constexpr DWORD s_an[13] = { 96000, 88200, 64000, 48000, 44100, 32000, 24000, 22050, 16000, 12000, 11025, 8000, 7350 };
	return nIndex < std::size( s_an ) ? s_an[nIndex] : 0;
}

unsigned AacRateIndex( DWORD nRate )
{
	for ( unsigned i = 0; i < 13; ++i )
		if ( AacSampleRate( i ) == nRate )
			return i;
	return 15;
}

const char* AacObjectTypeName( unsigned n )
{
	switch ( n ) {
	case 1: return "AAC Main";
	case 2: return "AAC LC";
	case 3: return "AAC SSR";
	case 4: return "AAC LTP";
	case 5: return "SBR (HE-AAC)";
	case 6: return "AAC Scalable";
	case 7: return "TwinVQ";
	case 8: return "CELP";
	case 9: return "HVXC";
	case 17: return "ER AAC LC";
	case 19: return "ER AAC LTP";
	case 20: return "ER AAC Scalable";
	case 21: return "ER TwinVQ";
	case 22: return "ER BSAC";
	case 23: return "ER AAC LD";
	case 29: return "PS (HE-AAC v2)";
	case 32: return "MP1";
	case 33: return "MP2";
	case 34: return "MP3";
	case 36: return "ALS";
	case 39: return "ER AAC ELD";
	case 42: return "USAC (xHE-AAC)";
	default: return "?";
	}
}

const char* AacChannelConfigName( unsigned n )
{
	static constexpr const char* s_a[] = { "defined in PCE", "1 (mono)", "2 (stereo)", "3 (C L R)", "4 (C L R S)", "5 (C L R Ls Rs)",
		"6 (5.1)", "8 (7.1)", "2 (1+1 dual mono)", "3 (2/1)", "4 (2/2)", "7 (6.1)", "8 (7.1 rear)", "24 (22.2)", "8 (7.1 top front)" };
	return n < std::size( s_a ) ? s_a[n] : "reserved";
}

static unsigned AacConfigChannels( unsigned n )
{
	static constexpr BYTE s_a[] = { 0, 1, 2, 3, 4, 5, 6, 8, 2, 3, 4, 7, 8, 24, 8 };
	return n < std::size( s_a ) ? s_a[n] : 0;
}

static unsigned ReadAot( CBitReader& b )
{
	const unsigned n = b.Bits( 5 );
	return n == 31 ? 32u + b.Bits( 6 ) : n;
}

static DWORD ReadRate( CBitReader& b )
{
	const unsigned i = b.Bits( 4 );
	return i == 15 ? b.Bits( 24 ) : AacSampleRate( i );
}

// program_config_element: number of channels (incl. LFE)
static unsigned ParsePce( CBitReader& b, CCodecOutput* pOut )
{
	b.Skip( 4 + 2 + 4 ); // element_instance_tag, object_type, sampling_frequency_index
	const unsigned nFront = b.Bits( 4 ), nSide = b.Bits( 4 ), nBack = b.Bits( 4 ), nLfe = b.Bits( 2 ), nAssoc = b.Bits( 3 ), nCc = b.Bits( 4 );
	if ( b.Bit() ) b.Skip( 4 ); // mono_mixdown
	if ( b.Bit() ) b.Skip( 4 ); // stereo_mixdown
	if ( b.Bit() ) b.Skip( 3 ); // matrix_mixdown
	unsigned nCh = nLfe;
	for ( unsigned i = 0; i < nFront + nSide + nBack; ++i ) {
		nCh += b.Bit() ? 2u : 1u; // is_cpe
		b.Skip( 4 ); // tag_select
	}
	b.Skip( nLfe * 4 + nAssoc * 4 + nCc * 5 );
	b.AlignByte();
	b.Skip( b.Bits( 8 ) * 8 ); // comment_field
	if ( pOut )
		pOut->Value( 3, "program_config_element: front " + AudioNum( nFront ) + ", side " + AudioNum( nSide ) + ", back " + AudioNum( nBack ) + ", LFE " + AudioNum( nLfe )
			+ " -> " + AudioNum( nCh ) + " channels" );
	return nCh;
}

bool ParseAudioSpecificConfig( CBitReader& b, AacConfig& c, CCodecOutput* pOut, size_t nBits )
{
	const size_t nStart = (size_t)b.BitPos();
	c = AacConfig();
	c.nAot = ReadAot( b );
	c.nSampleRate = ReadRate( b );
	c.nChannelConfig = b.Bits( 4 );
	bool bExplicit = false;
	if ( c.nAot == 5 || c.nAot == 29 ) { // explicit hierarchical SBR/PS signalling
		bExplicit = true;
		c.nExtAot = 5;
		c.bSbr = true;
		c.bPs = c.nAot == 29;
		c.nExtSampleRate = ReadRate( b );
		c.nAot = ReadAot( b );
		if ( c.nAot == 22 )
			b.Skip( 4 ); // extensionChannelConfiguration
	}
	c.nChannels = AacConfigChannels( c.nChannelConfig );
	std::string sGa;
	switch ( c.nAot ) {
	case 1: case 2: case 3: case 4: case 6: case 7: case 17: case 19: case 20: case 21: case 22: case 23: { // GASpecificConfig
		const bool bFrameLength = b.Bit();
		c.nFrameLength = c.nAot == 23 ? (bFrameLength ? 480u : 512u) : (bFrameLength ? 960u : 1024u);
		const bool bCore = b.Bit();
		if ( bCore )
			b.Skip( 14 ); // coreCoderDelay
		const bool bExt = b.Bit();
		if ( c.nChannelConfig == 0 )
			c.nChannels = ParsePce( b, pOut );
		if ( c.nAot == 6 || c.nAot == 20 )
			b.Skip( 3 ); // layerNr
		if ( bExt ) {
			if ( c.nAot == 22 )
				b.Skip( 5 + 11 ); // numOfSubFrame, layer_length
			if ( c.nAot == 17 || c.nAot == 19 || c.nAot == 20 || c.nAot == 23 )
				b.Skip( 3 ); // aacSectionDataResilienceFlag, aacScalefactorDataResilienceFlag, aacSpectralDataResilienceFlag
			b.Skip( 1 ); // extensionFlag3
		}
		sGa = "GASpecificConfig: frame length " + AudioNum( c.nFrameLength ) + ", dependsOnCoreCoder " + AudioNum( bCore ) + ", extensionFlag " + AudioNum( bExt );
		break; }
	case 39: // ELDSpecificConfig
		c.nFrameLength = b.Bit() ? 480u : 512u;
		sGa = "ELDSpecificConfig: frame length " + AudioNum( c.nFrameLength );
		break;
	case 42: { // UsacConfig
		const unsigned nIdx = b.Bits( 5 );
		c.nSampleRate = nIdx == 0x1f ? b.Bits( 24 ) : AacSampleRate( nIdx );
		const unsigned nSbr = b.Bits( 3 ); // coreSbrFrameLengthIndex
		c.nFrameLength = nSbr == 0 ? 768u : 1024u;
		c.nChannelConfig = b.Bits( 5 );
		c.nChannels = AacConfigChannels( c.nChannelConfig );
		if ( nSbr >= 2 ) {
			c.bSbr = true;
			c.nExtAot = 5;
			c.nExtSampleRate = c.nSampleRate;
			c.nSampleRate = nSbr == 4 ? c.nSampleRate / 4 : c.nSampleRate / 2;
			c.nFrameLength = nSbr == 4 ? 4096u : 2048u;
		}
		sGa = "UsacConfig: coreSbrFrameLengthIndex " + AudioNum( nSbr ) + " (not decoded further)";
		break; }
	default:
		break;
	}
	switch ( c.nAot ) { // epConfig
	case 17: case 19: case 20: case 21: case 22: case 23: case 24: case 25: case 26: case 27: case 39:
		b.Skip( 2 );
		break;
	default:
		break;
	}
	// backward compatible SBR/PS signalling (sync extension behind the configuration)
	bool bImplicitExt = false;
	if ( !bExplicit && c.nAot != 42 && !b.Overrun() ) {
		const size_t nUsed = (size_t)b.BitPos() - nStart;
		if ( nBits >= nUsed + 16 && b.Peek( 11 ) == 0x2b7 ) {
			b.Skip( 11 );
			const unsigned nExt = ReadAot( b );
			if ( nExt == 5 && b.Bit() ) {
				c.bSbr = true;
				c.nExtAot = 5;
				c.nExtSampleRate = ReadRate( b );
				bImplicitExt = true;
				if ( nBits >= (size_t)b.BitPos() - nStart + 12 && b.Peek( 11 ) == 0x548 ) {
					b.Skip( 11 );
					c.bPs = b.Bit();
				}
			}
		}
	}
	c.bValid = !b.Overrun() && c.nSampleRate > 0;
	if ( pOut ) {
		std::string sExt;
		if ( c.bSbr )
			sExt = std::string( c.bPs ? "HE-AAC v2 (SBR+PS)" : "HE-AAC (SBR)" ) + (bImplicitExt ? ", backward compatible signalling" : "");
		pOut->Value( 2, "AudioObjectType: " + AudioNum( c.nAot ) + " (" + AacObjectTypeName( c.nAot ) + ")" + (sExt.empty() ? std::string() : ", " + sExt) );
		pOut->Value( 2, "SamplingFrequency: " + AudioNum( c.nSampleRate ) + " Hz" + (c.nExtSampleRate ? ", output " + AudioNum( c.nExtSampleRate ) + " Hz" : std::string()) );
		pOut->Value( 2, "ChannelConfiguration: " + (c.nChannelConfig == 0 && c.nChannels ? AudioNum( c.nChannels ) + " (defined in PCE)" : std::string( AacChannelConfigName( c.nChannelConfig ) )) );
		if ( !sGa.empty() && !b.Overrun() )
			pOut->Value( 3, sGa );
		if ( b.Overrun() )
			pOut->Alert( ESeverity::Warning, "AudioSpecificConfig too short!" );
	}
	return c.bValid;
}

static void AacConfigInfo( const AacConfig& c, AudioInfo& inf )
{
	inf.bHeader = true;
	inf.nCoreSampleRate = c.nSampleRate;
	inf.nSampleRate = c.nExtSampleRate ? c.nExtSampleRate : c.nSampleRate;
	inf.nChannels = c.bPs && c.nChannels == 1 ? 2u : c.nChannels;
	inf.nFrameSamples = c.bSbr && c.nAot != 42 ? c.nFrameLength * 2 : c.nFrameLength;
	inf.nObjectType = c.nAot;
	inf.bSbr = c.bSbr;
	inf.bPs = c.bPs;
	inf.sProfile = c.bPs ? "HE-AAC v2" : c.bSbr && c.nAot != 42 ? "HE-AAC" : AacObjectTypeName( c.nAot );
	inf.sLayout = AacChannelConfigName( c.nChannelConfig );
}

bool DecodeAudioSpecificConfig( std::span<const BYTE> asc, CCodecOutput& out, AudioInfo* pInfo, AacConfig* pConfig )
{
	if ( asc.empty() ) {
		out.Alert( ESeverity::Warning, "AudioSpecificConfig missing!" );
		return false;
	}
	CBitReader b( asc );
	AacConfig c;
	const bool bOK = ParseAudioSpecificConfig( b, c, &out, asc.size() * 8 );
	out.Value( 3, "AudioSpecificConfig: " + AudioHexBytes( asc.data(), asc.size(), 64 ) );
	if ( pConfig )
		*pConfig = c;
	if ( pInfo && bOK ) {
		AacConfigInfo( c, *pInfo );
		pInfo->fccConfigBox = FourCC( "esds" );
		pInfo->vConfig.assign( asc.begin(), asc.end() );
	}
	return bOK;
}

std::vector<BYTE> MakeAudioSpecificConfig( unsigned nAot, DWORD nSampleRate, unsigned nChannelConfig )
{
	const unsigned nIdx = AacRateIndex( nSampleRate );
	std::vector<BYTE> v;
	if ( nIdx == 15 || nAot == 0 || nAot >= 31 )
		return v;
	const unsigned n = (nAot << 11) | (nIdx << 7) | ((nChannelConfig & 15) << 3);
	v.push_back( (BYTE)(n >> 8) );
	v.push_back( (BYTE)n );
	return v;
}

// -------------------------------------------------------------------------------------------------------------------------
// ADTS

bool ParseAdtsHeader( const BYTE* p, size_t n, AdtsHeader& h )
{
	if ( n < 7 || p[0] != 0xFF || (p[1] & 0xF6) != 0xF0 ) // syncword, layer 00
		return false;
	h.nID = (BYTE)((p[1] >> 3) & 0x01);
	h.bCRC = (p[1] & 0x01) == 0;
	h.nProfile = (BYTE)(p[2] >> 6);
	h.nSFI = (BYTE)((p[2] >> 2) & 0x0F);
	h.bPrivate = (p[2] & 0x02) != 0;
	h.nChannels = (BYTE)(((p[2] & 0x01) << 2) | (p[3] >> 6));
	h.bOriginal = (p[3] & 0x20) != 0;
	h.bHome = (p[3] & 0x10) != 0;
	h.bCopyrightBit = (p[3] & 0x08) != 0;
	h.bCopyrightStart = (p[3] & 0x04) != 0;
	h.nLength = ((DWORD)(p[3] & 0x03) << 11) | ((DWORD)p[4] << 3) | (DWORD)(p[5] >> 5);
	h.nFullness = ((DWORD)(p[5] & 0x1F) << 6) | (DWORD)(p[6] >> 2);
	h.nBlocks = (BYTE)((p[6] & 0x03) + 1);
	h.nSampleRate = AacSampleRate( h.nSFI );
	h.nHeader = h.bCRC ? 7u + 2u * h.nBlocks : 7u;
	return h.nSampleRate > 0 && h.nLength > h.nHeader; // a raw_data_block needs at least one byte
}

static const char* AdtsProfileName( unsigned n )
{
	static constexpr const char* s_a[] = { "Main", "LC", "SSR", "LTP" };
	return s_a[n & 3];
}

static const char* AdtsChannelsName( unsigned n )
{
	static constexpr const char* s_a[] = { "defined in the bitstream", "mono", "stereo", "3.0", "4.0", "5.0", "5.1", "7.1" };
	return s_a[n & 7];
}

static std::string AdtsDesc( const AdtsHeader& h )
{
	return "AAC ADTS: " + std::string( h.nID ? "MPEG-2" : "MPEG-4" ) + ", profile " + AdtsProfileName( h.nProfile ) + ", " + AudioNum( h.nSampleRate ) + " Hz, channel configuration "
		+ AudioNum( h.nChannels ) + " (" + AdtsChannelsName( h.nChannels ) + "), frame length " + AudioNum( h.nLength ) + " bytes";
}

bool AdtsFrame( const BYTE* p, size_t n, AudioFrameHeader& h, bool bDesc )
{
	AdtsHeader a;
	if ( !ParseAdtsHeader( p, n, a ) )
		return false;
	h = AudioFrameHeader();
	h.eCodec = EAudio::AacAdts;
	h.nSize = a.nLength;
	h.nSamples = 1024u * a.nBlocks;
	h.nSampleRate = a.nSampleRate;
	h.nChannels = AacConfigChannels( a.nChannels );
	h.nBitrate = (DWORD)((QWORD)a.nLength * 8 * a.nSampleRate / h.nSamples);
	h.nParams = ((DWORD)a.nID << 12) | ((DWORD)a.nProfile << 8) | ((DWORD)a.nSFI << 4) | a.nChannels;
	h.nCrc = a.bCRC ? 2 : -1;
	if ( bDesc )
		h.sDesc = AdtsDesc( a );
	return true;
}

void AdtsInfo( const BYTE* p, size_t n, AudioInfo& inf )
{
	AdtsHeader a;
	if ( !ParseAdtsHeader( p, n, a ) )
		return;
	inf.bHeader = true;
	inf.nSampleRate = a.nSampleRate;
	inf.nChannels = AacConfigChannels( a.nChannels );
	inf.nFrameSamples = 1024;
	inf.nObjectType = a.nProfile + 1u;
	inf.sProfile = AacObjectTypeName( inf.nObjectType );
	inf.sLayout = AacChannelConfigName( a.nChannels );
	inf.fccConfigBox = FourCC( "esds" );
	inf.vConfig = MakeAudioSpecificConfig( inf.nObjectType, a.nSampleRate, a.nChannels );
}

bool DecodeAdtsFrames( const BYTE* p, size_t n, CCodecOutput& out, AudioInfo* pInfo )
{
	for ( size_t i = 0; i + 7 <= n && i < AUDIO_SYNC_SEARCH; ++i ) {
		AdtsHeader h;
		if ( p[i] != 0xFF || !ParseAdtsHeader( p + i, n - i, h ) )
			continue;
		if ( i + h.nLength + 2 <= n && !(p[i + h.nLength] == 0xFF && (p[i + h.nLength + 1] & 0xF6) == 0xF0) )
			continue;
		out.Value( 2, AdtsDesc( h ) );
		out.Value( 3, "protection_absent " + AudioNum( h.bCRC ? 0 : 1 ) + ", buffer fullness " + (h.nFullness == 0x7FF ? std::string( "VBR" ) : AudioNum( h.nFullness )) + ", raw data blocks " + AudioNum( h.nBlocks ) );
		if ( i > 0 )
			out.Value( 3, "ADTS sync found at payload offset " + AudioNum( i ) );
		if ( pInfo )
			AdtsInfo( p + i, n - i, *pInfo );
		return true;
	}
	return false;
}

// -------------------------------------------------------------------------------------------------------------------------
// LOAS/LATM

bool DecodeLatmConfig( std::span<const BYTE> p, CCodecOutput& out, AacConfig& c, unsigned& nSubFrames )
{
	CBitReader br( p );
	if ( br.Bit() ) // useSameStreamMux
		return false;
	const DWORD nVersion = br.Bits( 1 );
	const DWORD nVersionA = nVersion ? br.Bits( 1 ) : 0u;
	if ( br.Overrun() )
		return false;
	if ( nVersionA ) {
		out.Value( 3, "StreamMuxConfig: audioMuxVersionA 1 (not decoded)" );
		return false;
	}
	if ( nVersion )
		br.Skip( (br.Bits( 2 ) + 1) * 8 ); // taraBufferFullness (LatmGetValue)
	const DWORD nSame = br.Bits( 1 ), nSub = br.Bits( 6 ), nProg = br.Bits( 4 ), nLayer = br.Bits( 3 );
	if ( br.Overrun() )
		return false;
	out.Value( 3, "StreamMuxConfig: audioMuxVersion " + AudioNum( nVersion ) + ", allStreamsSameTimeFraming " + AudioNum( nSame ) + ", numSubFrames " + AudioNum( nSub + 1 )
		+ ", numProgram " + AudioNum( nProg + 1 ) + ", numLayer " + AudioNum( nLayer + 1 ) );
	nSubFrames = nSub + 1;
	size_t nAscBits = p.size() * 8;
	if ( nVersion ) {
		const unsigned nBytes = br.Bits( 2 ) + 1;
		nAscBits = br.Bits( (int)nBytes * 8 ); // ascLen
	}
	// AudioSpecificConfig of program 0, layer 0
	CCodecOutput o;
	ParseAudioSpecificConfig( br, c, &o, nAscBits );
	if ( !c.bValid )
		return false;
	std::string s = "AudioSpecificConfig: " + std::string( AacObjectTypeName( c.nAot ) ) + " (" + AudioNum( c.nAot ) + "), " + AudioNum( c.nSampleRate ) + " Hz, channel configuration " + AudioNum( c.nChannelConfig );
	if ( c.nExtAot )
		s += ", " + std::string( AacObjectTypeName( c.bPs ? 29 : 5 ) ) + " " + AudioNum( c.nExtSampleRate ) + " Hz";
	out.Value( 2, s );
	if ( c.nAot >= 1 && c.nAot <= 4 && c.nChannelConfig != 0 ) {
		const DWORD nType = br.Bits( 3 );
		const DWORD nFullness = nType == 0 ? br.Bits( 8 ) : 0u;
		if ( !br.Overrun() )
			out.Value( 3, "frameLengthType " + AudioNum( nType ) + (nType == 0 ? ", latmBufferFullness " + AudioNum( nFullness ) : std::string()) + (c.nFrameLength == 960 ? ", 960 samples per frame" : "") );
	}
	return true;
}

bool LatmFrame( const BYTE* p, size_t n, AudioFrameHeader& h, bool bDesc )
{
	if ( n < 3 || p[0] != 0x56 || (p[1] & 0xE0) != 0xE0 )
		return false;
	const size_t nLen = ((size_t)(p[1] & 0x1F) << 8) | p[2];
	if ( nLen == 0 )
		return false;
	h = AudioFrameHeader();
	h.eCodec = EAudio::AacLatm;
	h.nSize = 3 + nLen;
	h.nSamples = 1024;
	if ( n > 3 && (p[3] & 0x80) == 0 ) { // StreamMuxConfig present
		CCodecOutput o;
		AacConfig c;
		unsigned nSub = 1;
		if ( DecodeLatmConfig( std::span<const BYTE>( p + 3, std::min( nLen, n - 3 ) ), o, c, nSub ) ) {
			h.nSampleRate = c.nExtSampleRate ? c.nExtSampleRate : c.nSampleRate;
			h.nChannels = c.nChannels;
			h.nSamples = (c.bSbr ? 2u : 1u) * c.nFrameLength * nSub;
			h.nParams = (c.nAot << 24) ^ (DWORD)h.nSampleRate ^ (c.nChannelConfig << 20);
		}
	}
	if ( bDesc )
		h.sDesc = "AAC LOAS/LATM: AudioSyncStream, audioMuxLengthBytes " + AudioNum( nLen );
	return true;
}

bool DecodeLatmFrames( const BYTE* p, size_t n, CCodecOutput& out, AudioInfo* pInfo )
{
	for ( size_t i = 0; i + 3 <= n && i < AUDIO_SYNC_SEARCH; ++i ) {
		if ( p[i] != 0x56 || (p[i + 1] & 0xE0) != 0xE0 )
			continue;
		const size_t nLen = ((size_t)(p[i + 1] & 0x1F) << 8) | p[i + 2];
		if ( i + 3 + nLen + 2 <= n && !(p[i + 3 + nLen] == 0x56 && (p[i + 4 + nLen] & 0xE0) == 0xE0) )
			continue;
		out.Value( 2, "AAC LOAS/LATM: AudioSyncStream, audioMuxLengthBytes " + AudioNum( nLen ) + (i > 0 ? " (at payload offset " + AudioNum( i ) + ")" : "") );
		AacConfig c;
		unsigned nSub = 1;
		if ( DecodeLatmConfig( std::span<const BYTE>( p + i + 3, std::min( nLen, n - i - 3 ) ), out, c, nSub ) && pInfo ) {
			AacConfigInfo( c, *pInfo );
			pInfo->fccConfigBox = FourCC( "esds" );
			pInfo->vConfig = MakeAudioSpecificConfig( c.nAot, c.nSampleRate, c.nChannelConfig );
		}
		return true;
	}
	return false;
}

} // namespace codec
