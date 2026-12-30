#include "Helper.h"
#include "CodecAudioImpl.h"

// DTS Coherent Acoustics (ETSI TS 102 114): core frame header, sync variants, DTS-HD extension substream, ddts box

namespace codec {

static constexpr DWORD s_anDtsRates[16] = { 0, 8000, 16000, 32000, 0, 0, 11025, 22050, 44100, 0, 0, 12000, 24000, 48000, 0, 0 };
static constexpr DWORD s_anDtsBitrates[32] = { 32000, 56000, 64000, 96000, 112000, 128000, 192000, 224000, 256000, 320000, 384000, 448000, 512000, 576000, 640000, 768000,
	960000, 1024000, 1152000, 1280000, 1344000, 1408000, 1411200, 1472000, 1536000, 1920000, 2048000, 3072000, 3840000, 0, 0, 0 };
static constexpr BYTE s_anDtsChannels[16] = { 1, 2, 2, 2, 2, 3, 3, 4, 4, 5, 6, 6, 6, 7, 8, 8 };
static constexpr DWORD DTS_SYNC = 0x7FFE8001, DTS_SYNC_SUBSTREAM = 0x64582025;

bool ParseDtsHeader( const BYTE* p, size_t n, DtsHeader& h )
{
	if ( n < 12 || BE32( p ) != DTS_SYNC )
		return false;
	h = DtsHeader();
	CBitReader br( p + 4, n - 4 );
	h.bNormal = br.Bit();
	h.nDeficit = br.Bits( 5 );
	h.bCrc = br.Bit();
	h.nBlocks = br.Bits( 7 );
	const DWORD fsize = br.Bits( 14 );
	h.nAmode = br.Bits( 6 );
	h.nSfreq = br.Bits( 4 );
	h.nRate = br.Bits( 5 );
	br.Skip( 5 ); // fixed bit, DYNF, TIMEF, AUXF, HDCD
	h.nExtId = br.Bits( 3 );
	h.bExt = br.Bit();
	br.Skip( 1 ); // ASPF
	h.nLff = br.Bits( 2 );
	if ( fsize < 95 || h.nBlocks < 5 || s_anDtsRates[h.nSfreq] == 0 )
		return false;
	h.nFrameSize = fsize + 1;
	h.nSampleRate = s_anDtsRates[h.nSfreq];
	h.nBitrate = s_anDtsBitrates[h.nRate];
	h.nSamples = (h.nBlocks + 1) * 32;
	h.nChannels = (h.nAmode < 16 ? s_anDtsChannels[h.nAmode] : 0u) + (h.nLff == 1 || h.nLff == 2 ? 1u : 0u);
	return true;
}

int DtsSyncKind( const BYTE* p, size_t n )
{
	if ( n >= 4 && p[0] == 0x7F && p[1] == 0xFE && p[2] == 0x80 && p[3] == 0x01 )
		return 0;
	if ( n >= 4 && p[0] == 0xFE && p[1] == 0x7F && p[2] == 0x01 && p[3] == 0x80 )
		return 1;
	if ( n >= 6 && p[0] == 0x1F && p[1] == 0xFF && p[2] == 0xE8 && p[3] == 0x00 && p[4] == 0x07 && (p[5] & 0xF0) == 0xF0 )
		return 2;
	if ( n >= 6 && p[0] == 0xFF && p[1] == 0x1F && p[2] == 0x00 && p[3] == 0xE8 && (p[4] & 0xF0) == 0xF0 && p[5] == 0x07 )
		return 3;
	return -1;
}

const char* DtsSyncKindName( int nKind )
{
	static constexpr const char* s_a[4] = { "16-bit big endian", "16-bit little endian", "14-bit big endian", "14-bit little endian" };
	return nKind >= 0 && nKind < 4 ? s_a[nKind] : "unknown";
}

void DtsNormalize( const BYTE* p, size_t n, int nKind, std::vector<BYTE>& v, size_t nMax )
{
	v.clear();
	if ( nKind <= 1 ) {
		for ( size_t i = 0; i + 1 < n && v.size() < nMax; i += 2 ) {
			v.push_back( nKind == 0 ? p[i] : p[i + 1] );
			v.push_back( nKind == 0 ? p[i + 1] : p[i] );
		}
		return;
	}
	DWORD nAcc = 0, nBits = 0;
	for ( size_t i = 0; i + 1 < n && v.size() < nMax; i += 2 ) {
		const DWORD w = (nKind == 2 ? ((DWORD)p[i] << 8) | p[i + 1] : ((DWORD)p[i + 1] << 8) | p[i]) & 0x3FFF;
		nAcc = (nAcc << 14) | w;
		nBits += 14;
		while ( nBits >= 8 ) {
			v.push_back( (BYTE)(nAcc >> (nBits - 8)) );
			nBits -= 8;
		}
		nAcc &= (1u << nBits) - 1u;
	}
}

static const char* DtsAmodeName( unsigned n )
{
	static constexpr const char* s_a[] = { "mono", "dual mono", "stereo (L R)", "stereo (sum/difference)", "stereo (Lt Rt)", "3.0 (C L R)", "3.0 (L R S)",
		"4.0 (C L R S)", "4.0 (L R SL SR)", "5.0 (C L R SL SR)" };
	return n < std::size( s_a ) ? s_a[n] : nullptr;
}

static std::string DtsDesc( const DtsHeader& h )
{
	const char* sAmode = DtsAmodeName( h.nAmode );
	return "DTS core: " + AudioNum( h.nSampleRate ) + " Hz, " + (h.nRate < 29 ? AudioNum( h.nBitrate / 1000 ) + " kbit/s" : (h.nRate == 29 ? std::string( "open bit rate" ) : (h.nRate == 30 ? std::string( "variable bit rate" ) : std::string( "lossless" ))))
		+ ", " + (sAmode ? std::string( sAmode ) : "amode " + AudioNum( h.nAmode )) + (h.nLff == 1 || h.nLff == 2 ? " + LFE" : "") + ", frame size " + AudioNum( h.nFrameSize ) + " bytes, "
		+ AudioNum( h.nSamples ) + " samples/frame";
}

// DTS-HD extension substream header size and frame size
static bool DtsSubstream( const BYTE* p, size_t n, size_t& nSize, unsigned& nIndex )
{
	if ( n < 9 || BE32( p ) != DTS_SYNC_SUBSTREAM )
		return false;
	CBitReader br( p + 4, n - 4 );
	br.Skip( 8 ); // UserDefinedBits
	nIndex = br.Bits( 2 );
	const bool bLong = br.Bit();
	const DWORD nHeader = br.Bits( bLong ? 12 : 8 ) + 1;
	nSize = br.Bits( bLong ? 20 : 16 ) + 1;
	return nHeader >= 9 && nSize >= nHeader;
}

bool DtsFrame( const BYTE* p, size_t n, AudioFrameHeader& h, bool bDesc )
{
	size_t nSub = 0;
	unsigned nIndex = 0;
	if ( DtsSubstream( p, n, nSub, nIndex ) ) {
		h = AudioFrameHeader();
		h.eCodec = EAudio::Dts;
		h.nSize = nSub;
		h.bExtension = true;
		if ( bDesc )
			h.sDesc = "DTS-HD extension substream " + AudioNum( nIndex ) + ", " + AudioNum( nSub ) + " bytes";
		return true;
	}
	DtsHeader d;
	if ( !ParseDtsHeader( p, n, d ) )
		return false;
	h = AudioFrameHeader();
	h.eCodec = EAudio::Dts;
	h.nSize = d.nFrameSize;
	h.nSamples = d.nSamples;
	h.nSampleRate = d.nSampleRate;
	h.nChannels = d.nChannels;
	h.nBitrate = d.nBitrate;
	h.nParams = (d.nAmode << 8) | (d.nSfreq << 4) | d.nLff;
	h.nMode = d.nRate;
	h.nCrc = d.bCrc ? 2 : -1;
	if ( bDesc )
		h.sDesc = DtsDesc( d );
	return true;
}

void DtsInfo( const BYTE* p, size_t n, AudioInfo& inf )
{
	DtsHeader d;
	if ( !ParseDtsHeader( p, n, d ) )
		return;
	inf.bHeader = true;
	inf.nSampleRate = d.nSampleRate;
	inf.nChannels = d.nChannels;
	inf.nFrameSamples = d.nSamples;
	inf.nBitrate = d.nBitrate;
	inf.nFrameSize = d.nFrameSize;
	inf.sProfile = "DTS";
	const char* s = DtsAmodeName( d.nAmode );
	inf.sLayout = s ? s : "";
	if ( n >= d.nFrameSize + 4 && BE32( p + d.nFrameSize ) == DTS_SYNC_SUBSTREAM )
		inf.sProfile = "DTS-HD";
}

bool DecodeDtsFrames( const BYTE* p, size_t n, CCodecOutput& out, AudioInfo* pInfo )
{
	for ( size_t i = 0; i + 15 <= n && i < AUDIO_SYNC_SEARCH; ++i ) {
		DtsHeader h;
		if ( p[i] != 0x7F || !ParseDtsHeader( p + i, n - i, h ) )
			continue;
		if ( i + h.nFrameSize + 4 <= n && BE32( p + i + h.nFrameSize ) != DTS_SYNC && BE32( p + i + h.nFrameSize ) != DTS_SYNC_SUBSTREAM )
			continue;
		out.Value( 2, DtsDesc( h ) );
		out.Value( 3, "normal frame " + AudioNum( h.bNormal ) + ", CRC " + AudioNum( h.bCrc ) + (h.bExt ? ", extension audio (ext_audio_id " + AudioNum( h.nExtId ) + ")" : std::string()) );
		for ( size_t k = i + 4; k + 4 <= n; ++k )
			if ( p[k] == 0x64 && BE32( p + k ) == DTS_SYNC_SUBSTREAM ) {
				out.Value( 2, "DTS-HD extension substream present" );
				break;
			}
		if ( pInfo )
			DtsInfo( p + i, n - i, *pInfo );
		return true;
	}
	return false;
}

bool DecodeDdts( std::span<const BYTE> p, CCodecOutput& out, AudioInfo* pInfo, size_t* pUsed )
{
	if ( pUsed )
		*pUsed = 0;
	if ( p.size() < 20 ) {
		out.Alert( ESeverity::Warning, "DTSSpecificBox too short!" );
		return false;
	}
	const DWORD nRate = BE32( p.data() ), nMax = BE32( p.data() + 4 ), nAvg = BE32( p.data() + 8 );
	const unsigned nDepth = p[12];
	out.Value( 2, "SamplingFrequency: " + AudioNum( nRate ) + " Hz" );
	out.Value( 2, "MaxBitrate: " + AudioNum( nMax ) );
	out.Value( 2, "AvgBitrate: " + AudioNum( nAvg ) );
	out.Value( 2, "PCMSampleDepth: " + AudioNum( nDepth ) );
	CBitReader b( p.data() + 13, 7 );
	static constexpr DWORD s_anDurations[] = { 512, 1024, 2048, 4096 };
	const DWORD nDuration = s_anDurations[b.Bits( 2 ) & 3];
	out.Value( 2, "FrameDuration: " + AudioNum( nDuration ) + " samples" );
	out.Value( 3, "StreamConstruction: " + AudioNum( b.Bits( 5 ) ) );
	out.Value( 2, "CoreLFEPresent: " + AudioNum( b.Bits( 1 ) ) );
	const DWORD nCoreLayout = b.Bits( 6 );
	static constexpr const char* s_asLayouts[] = { "mono", "dual mono", "L/R", "L/R sum-difference", "Lt/Rt", "C/L/R", "L/R/S", "C/L/R/S",
		"L/R/SL/SR", "C/L/R/SL/SR" };
	out.Value( 2, "CoreLayout: " + AudioNum( nCoreLayout ) + (nCoreLayout < 10 ? " (" + std::string( s_asLayouts[nCoreLayout] ) + ")" : nCoreLayout == 31 ? std::string( " (see ChannelLayout)" ) : std::string()) );
	out.Value( 3, "CoreSize: " + AudioNum( b.Bits( 14 ) ) );
	out.Value( 3, "StereoDownmix: " + AudioNum( b.Bits( 1 ) ) );
	out.Value( 3, "RepresentationType: " + AudioNum( b.Bits( 3 ) ) );
	const DWORD nLayout = b.Bits( 16 );
	static constexpr const char* s_asSpeakers[] = { "C", "L/R", "Ls/Rs", "LFE1", "Cs", "Lh/Rh", "Lsr/Rsr", "Ch", "Oh", "Lc/Rc",
		"Lw/Rw", "Lss/Rss", "LFE2", "Lhs/Rhs", "Chr", "Lhr/Rhr" };
	std::string s;
	unsigned nChannels = 0;
	for ( unsigned i = 0; i < 16; ++i )
		if ( nLayout >> i & 1 ) {
			AudioAppend( s, s_asSpeakers[i], " " );
			nChannels += strchr( s_asSpeakers[i], '/' ) ? 2u : 1u;
		}
	out.Value( 2, "ChannelLayout: " + HexNumber( nLayout, 4 ) + (s.empty() ? std::string() : " (" + s + ", " + AudioNum( nChannels ) + " channels)") );
	out.Value( 3, "MultiAssetFlag: " + AudioNum( b.Bits( 1 ) ) );
	out.Value( 3, "LBRDurationMod: " + AudioNum( b.Bits( 1 ) ) );
	const bool bReservedBox = b.Bit();
	if ( pUsed )
		*pUsed = bReservedBox ? 20 : p.size();
	if ( pInfo ) {
		pInfo->bHeader = true;
		pInfo->nSampleRate = nRate;
		pInfo->nChannels = nChannels;
		pInfo->nBitsPerSample = nDepth;
		pInfo->nFrameSamples = nDuration;
		pInfo->nBitrate = nAvg;
		pInfo->sLayout = s;
		pInfo->sProfile = "DTS";
		pInfo->fccConfigBox = FourCC( "ddts" );
		pInfo->vConfig.assign( p.begin(), p.begin() + 20 );
	}
	return true;
}

} // namespace codec
