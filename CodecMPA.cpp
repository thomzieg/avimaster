#include "Helper.h"
#include "CodecAudioImpl.h"

// MPEG-1/2/2.5 audio Layer I/II/III (ISO/IEC 11172-3, 13818-3), see CodecAudio.h

namespace codec {

bool ParseMpaHeader( const BYTE* p, MpaHeader& h, DWORD nFreeSize )
{
	static constexpr WORD s_anBitrates[2][3][15] = {
		{ { 0, 32, 64, 96, 128, 160, 192, 224, 256, 288, 320, 352, 384, 416, 448 },
			{ 0, 32, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 384 },
			{ 0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320 } },
		{ { 0, 32, 48, 56, 64, 80, 96, 112, 128, 144, 160, 176, 192, 224, 256 },
			{ 0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160 },
			{ 0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160 } } };
	static constexpr DWORD s_anSampleRates[3] = { 44100, 48000, 32000 };
	if ( p[0] != 0xFF || (p[1] & 0xE0) != 0xE0 )
		return false;
	h.nVerBits = (BYTE)((p[1] >> 3) & 0x03);
	h.nLayerBits = (BYTE)((p[1] >> 1) & 0x03);
	h.nBrIdx = (BYTE)(p[2] >> 4);
	h.nSrIdx = (BYTE)((p[2] >> 2) & 0x03);
	if ( h.nVerBits == 1 || h.nLayerBits == 0 || h.nBrIdx == 15 || h.nSrIdx == 3 )
		return false;
	h.bCRC = (p[1] & 0x01) == 0;
	h.bPadding = (p[2] & 0x02) != 0;
	h.bPrivate = (p[2] & 0x01) != 0;
	h.nMode = (BYTE)(p[3] >> 6);
	h.nModeExt = (BYTE)((p[3] >> 4) & 0x03);
	h.bCopyright = (p[3] & 0x08) != 0;
	h.bOriginal = (p[3] & 0x04) != 0;
	h.nEmphasis = (BYTE)(p[3] & 0x03);
	h.nVersion = (h.nVerBits == 3 ? 10u : (h.nVerBits == 2 ? 20u : 25u));
	h.nLayer = 4u - h.nLayerBits;
	h.nSampleRate = s_anSampleRates[h.nSrIdx] / (h.nVerBits == 3 ? 1u : (h.nVerBits == 2 ? 2u : 4u));
	h.nBitrate = s_anBitrates[h.nVerBits == 3 ? 0 : 1][h.nLayer - 1][h.nBrIdx];
	h.bFree = h.nBrIdx == 0;
	h.nChannels = h.nMode == 3 ? 1u : 2u;
	h.nSlot = h.nLayer == 1 ? 4u : 1u;
	h.nSamples = h.nLayer == 1 ? 384u : ((h.nLayer == 3 && h.nVersion != 10) ? 576u : 1152u);
	h.nSideInfo = h.nLayer != 3 ? 0u : (h.nVersion == 10 ? (h.nChannels == 1 ? 17u : 32u) : (h.nChannels == 1 ? 9u : 17u));
	const DWORD nPad = h.bPadding ? h.nSlot : 0u;
	if ( h.bFree )
		h.nFrameSize = nFreeSize ? nFreeSize + nPad : 0u;
	else if ( h.nLayer == 1 )
		h.nFrameSize = (12u * h.nBitrate * 1000u / h.nSampleRate) * 4u + nPad;
	else
		h.nFrameSize = h.nSamples / 8u * h.nBitrate * 1000u / h.nSampleRate + nPad;
	return true;
}

const char* MpaVersionName( DWORD nVersion )
{
	return nVersion == 10 ? "MPEG-1" : nVersion == 20 ? "MPEG-2" : "MPEG-2.5";
}

const char* MpaModeName( unsigned nMode )
{
	static constexpr const char* s_a[] = { "stereo", "joint stereo", "dual channel", "mono" };
	return s_a[nMode & 3];
}

int CheckMpaCrc( const BYTE* f, size_t n, const MpaHeader& h, WORD& nStored, WORD& nCalc )
{
	if ( !h.bCRC )
		return 0;
	if ( n < 6 )
		return 3;
	nStored = BE16( f + 4 );
	size_t nBits = 0;
	if ( h.nLayer == 3 )
		nBits = h.nSideInfo * 8u;
	else if ( h.nLayer == 1 ) { // 4 bit allocation per subband and channel, joint stereo: shared above the bound
		const size_t nBound = h.nMode == 1 ? (h.nModeExt + 1u) * 4u : 32u;
		nBits = (h.nChannels == 1 ? 32u : 32u + nBound) * 4u;
	} else
		return 3;
	if ( 6u + (nBits + 7u) / 8u > n )
		return 3;
	WORD crc = Crc16Bits( f + 2, 16, 0xFFFF );
	crc = Crc16Bits( f + 6, nBits, crc );
	nCalc = crc;
	return crc == nStored ? 1 : 2;
}

static std::string MpaDesc( const MpaHeader& h )
{
	return std::string( MpaVersionName( h.nVersion ) ) + " Audio Layer " + AudioNum( h.nLayer ) + ": " + (h.bFree ? std::string( "free format" ) : AudioNum( h.nBitrate ) + " kbit/s")
		+ ", " + AudioNum( h.nSampleRate ) + " Hz, " + MpaModeName( h.nMode ) + (h.nFrameSize ? ", frame size " + AudioNum( h.nFrameSize ) + " bytes" : std::string()) + (h.bCRC ? ", CRC" : "");
}

bool MpaFrame( const BYTE* p, size_t n, AudioFrameHeader& h, bool bDesc )
{
	MpaHeader m;
	if ( n < 4 || !ParseMpaHeader( p, m ) )
		return false;
	h = AudioFrameHeader();
	h.eCodec = EAudio::Mpa;
	h.nSize = m.nFrameSize;
	h.nSamples = m.nSamples;
	h.nSampleRate = m.nSampleRate;
	h.nChannels = m.nChannels;
	h.nBitrate = m.nBitrate * 1000u;
	h.nParams = ((DWORD)m.nVerBits << 8) | ((DWORD)m.nLayerBits << 4) | m.nSrIdx | (m.bFree ? 0x1000u : 0u);
	h.nMode = m.nMode;
	if ( m.bCRC ) {
		WORD nStored = 0, nCalc = 0;
		const int r = CheckMpaCrc( p, n, m, nStored, nCalc );
		h.nCrc = r == 1 ? 1 : r == 2 ? 0 : 2;
	}
	if ( bDesc )
		h.sDesc = MpaDesc( m );
	return true;
}

void MpaInfo( const BYTE* p, size_t n, AudioInfo& inf )
{
	MpaHeader m;
	if ( n < 4 || !ParseMpaHeader( p, m ) )
		return;
	inf.bHeader = true;
	inf.nSampleRate = m.nSampleRate;
	inf.nChannels = m.nChannels;
	inf.nFrameSamples = m.nSamples;
	inf.nBitrate = m.nBitrate * 1000u;
	inf.nFrameSize = m.nFrameSize;
	inf.nObjectType = m.nLayer;
	inf.sProfile = std::string( MpaVersionName( m.nVersion ) ) + " Layer " + (m.nLayer == 1 ? "I" : m.nLayer == 2 ? "II" : "III");
	inf.sLayout = MpaModeName( m.nMode );
}

bool DecodeMpaFrames( const BYTE* p, size_t n, CCodecOutput& out, AudioInfo* pInfo )
{
	for ( size_t i = 0; i + 4 <= n && i < AUDIO_SYNC_SEARCH; ++i ) {
		MpaHeader h;
		if ( p[i] != 0xFF || !ParseMpaHeader( p + i, h ) || h.bFree )
			continue;
		if ( i + h.nFrameSize + 2 <= n && !(p[i + h.nFrameSize] == 0xFF && (p[i + h.nFrameSize + 1] & 0xE0) == 0xE0) )
			continue; // no second frame where expected
		out.Value( 2, MpaDesc( h ) );
		if ( i > 0 )
			out.Value( 3, "Frame sync found at payload offset " + AudioNum( i ) );
		if ( pInfo )
			MpaInfo( p + i, n - i, *pInfo );
		return true;
	}
	return false;
}

} // namespace codec
