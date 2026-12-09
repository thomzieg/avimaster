#include "Helper.h"
#include "CodecAudioImpl.h"

// AC-3 (ATSC A/52), E-AC-3 (A/52 Annex E, ETSI TS 102 366), Dolby TrueHD / MLP, see CodecAudio.h

namespace codec {

static constexpr DWORD s_anAc3Rates[3] = { 48000, 44100, 32000 };
static constexpr WORD s_anAc3Kbps[19] = { 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 384, 448, 512, 576, 640 };
static constexpr BYTE s_anAcmodChannels[8] = { 2, 1, 2, 3, 3, 4, 4, 5 };

std::string Ac3ModeName( unsigned acmod, bool bLfe )
{
	static constexpr const char* s_a[] = { "1+1 (dual mono)", "1/0 (C)", "2/0 (L R)", "3/0 (L C R)", "2/1 (L R S)", "3/1 (L C R S)", "2/2 (L R SL SR)", "3/2 (L C R SL SR)" };
	return std::string( s_a[acmod & 7] ) + (bLfe ? " + LFE" : "");
}

const char* Ac3BsmodName( unsigned n )
{
	static constexpr const char* s_a[] = { "main audio, complete main", "main audio, music and effects", "associated, visually impaired", "associated, hearing impaired",
		"associated, dialogue", "associated, commentary", "associated, emergency", "associated, voice over / karaoke" };
	return s_a[n & 7];
}

bool ParseAc3Header( const BYTE* p, size_t n, Ac3Header& h )
{
	if ( n < 8 || p[0] != 0x0B || p[1] != 0x77 )
		return false;
	h = Ac3Header();
	h.nBsid = p[5] >> 3;
	if ( h.nBsid <= 10 ) {
		h.nFscod = p[4] >> 6;
		h.nFrmsizecod = p[4] & 0x3F;
		if ( h.nFscod == 3 || h.nFrmsizecod > 37 )
			return false;
		h.nBitrateKbps = s_anAc3Kbps[h.nFrmsizecod >> 1];
		h.nSampleRate = s_anAc3Rates[h.nFscod];
		DWORD nWords = h.nBitrateKbps * 96000u / h.nSampleRate;
		if ( h.nFscod == 1 )
			nWords += (h.nFrmsizecod & 1u);
		h.nFrameSize = nWords * 2;
		CBitReader br( p + 5, n - 5 );
		br.Skip( 5 );
		h.nBsmod = br.Bits( 3 );
		h.nAcmod = br.Bits( 3 );
		if ( (h.nAcmod & 1) && h.nAcmod != 1 )
			br.Skip( 2 ); // cmixlev
		if ( h.nAcmod & 4 )
			br.Skip( 2 ); // surmixlev
		if ( h.nAcmod == 2 )
			h.nDsurmod = br.Bits( 2 );
		h.bLfe = br.Bit();
		h.nChannels = s_anAcmodChannels[h.nAcmod] + (h.bLfe ? 1u : 0u);
		return true;
	}
	if ( h.nBsid > 16 )
		return false;
	h.bEac3 = true;
	CBitReader br( p + 2, n - 2 );
	h.nStrmtyp = br.Bits( 2 );
	h.nSubstreamId = br.Bits( 3 );
	const DWORD frmsiz = br.Bits( 11 );
	h.nFscod = br.Bits( 2 );
	if ( h.nFscod == 3 ) {
		static constexpr DWORD s_anHalf[3] = { 24000, 22050, 16000 };
		const unsigned fscod2 = br.Bits( 2 );
		if ( fscod2 == 3 )
			return false;
		h.nSampleRate = s_anHalf[fscod2];
	} else {
		static constexpr BYTE s_anBlocks[4] = { 1, 2, 3, 6 };
		h.nSampleRate = s_anAc3Rates[h.nFscod];
		h.nBlocks = s_anBlocks[br.Bits( 2 )];
	}
	h.nAcmod = br.Bits( 3 );
	h.bLfe = br.Bit();
	if ( h.nStrmtyp == 3 || frmsiz < 2 )
		return false;
	h.nFrameSize = (frmsiz + 1) * 2;
	h.nBitrateKbps = (DWORD)((QWORD)h.nFrameSize * 8 * h.nSampleRate / (256ull * h.nBlocks) / 1000);
	h.nChannels = s_anAcmodChannels[h.nAcmod] + (h.bLfe ? 1u : 0u);
	return true;
}

static std::string Ac3Desc( const Ac3Header& h )
{
	if ( !h.bEac3 )
		return "AC-3: " + AudioNum( h.nSampleRate ) + " Hz, " + AudioNum( h.nBitrateKbps ) + " kbit/s, " + Ac3ModeName( h.nAcmod, h.bLfe ) + ", frame size " + AudioNum( h.nFrameSize ) + " bytes";
	return "E-AC-3: " + AudioNum( h.nSampleRate ) + " Hz, " + Ac3ModeName( h.nAcmod, h.bLfe ) + ", frame size " + AudioNum( h.nFrameSize ) + " bytes, " + AudioNum( h.nBlocks ) + " blocks, ~"
		+ AudioNum( h.nBitrateKbps ) + " kbit/s";
}

static const char* Eac3StreamTypeName( unsigned n )
{
	static constexpr const char* s_a[] = { "independent", "dependent", "AC-3 converted", "reserved" };
	return s_a[n & 3];
}

bool Ac3Frame( const BYTE* p, size_t n, AudioFrameHeader& h, bool bDesc )
{
	Ac3Header a;
	if ( !ParseAc3Header( p, n, a ) )
		return false;
	h = AudioFrameHeader();
	h.eCodec = a.bEac3 ? EAudio::Eac3 : EAudio::Ac3;
	h.nSize = a.nFrameSize;
	h.bExtension = a.bEac3 && (a.nStrmtyp == 1 || a.nSubstreamId != 0);
	h.nSamples = h.bExtension ? 0u : 256u * a.nBlocks;
	h.nSampleRate = a.nSampleRate;
	h.nChannels = a.nChannels;
	h.nBitrate = a.nBitrateKbps * 1000u;
	h.nParams = ((DWORD)a.bEac3 << 16) | ((DWORD)a.nSampleRate >> 4) ^ ((DWORD)a.nAcmod << 12) ^ ((DWORD)a.bLfe << 15);
	h.nMode = a.bEac3 ? a.nBlocks : (a.nBsmod << 4) | a.nFrmsizecod;
	if ( n >= a.nFrameSize ) // crc1/crc2: the CRC over the frame without the sync word is 0
		h.nCrc = Crc16( p + 2, a.nFrameSize - 2 ) == 0 ? 1 : 0;
	if ( bDesc )
		h.sDesc = Ac3Desc( a );
	return true;
}

void Ac3Info( const BYTE* p, size_t n, AudioInfo& inf )
{
	Ac3Header a;
	if ( !ParseAc3Header( p, n, a ) )
		return;
	inf.bHeader = true;
	inf.nSampleRate = a.nSampleRate;
	inf.nChannels = a.nChannels;
	inf.nFrameSamples = 256u * a.nBlocks;
	inf.nBitrate = a.nBitrateKbps * 1000u;
	inf.nFrameSize = a.nFrameSize;
	inf.nObjectType = a.nBsid;
	inf.sProfile = a.bEac3 ? "E-AC-3" : "AC-3";
	inf.sLayout = Ac3ModeName( a.nAcmod, a.bLfe );
	inf.vConfig.clear();
	if ( !a.bEac3 ) { // dac3: fscod 2, bsid 5, bsmod 3, acmod 3, lfeon 1, bit_rate_code 5, reserved 5
		const DWORD v = ((DWORD)a.nFscod << 22) | ((DWORD)a.nBsid << 17) | ((DWORD)a.nBsmod << 14) | ((DWORD)a.nAcmod << 11) | ((DWORD)a.bLfe << 10) | ((DWORD)(a.nFrmsizecod >> 1) << 5);
		inf.fccConfigBox = FourCC( "dac3" );
		inf.vConfig = { (BYTE)(v >> 16), (BYTE)(v >> 8), (BYTE)v };
	} else { // dec3 with one independent substream: data_rate 13, num_ind_sub 3; fscod 2, bsid 5, reserved 1, asvc 1, bsmod 3, acmod 3, lfeon 1, reserved 3, num_dep_sub 4, reserved 1
		const DWORD nRate = a.nBitrateKbps;
		const DWORD w = (nRate & 0x1FFF) << 3;
		const DWORD v = ((DWORD)(a.nFscod == 3 ? 0 : a.nFscod) << 22) | ((DWORD)a.nBsid << 17) | ((DWORD)a.nAcmod << 9) | ((DWORD)a.bLfe << 8);
		inf.fccConfigBox = FourCC( "dec3" );
		inf.vConfig = { (BYTE)(w >> 8), (BYTE)w, (BYTE)(v >> 16), (BYTE)(v >> 8), (BYTE)v };
	}
}

bool DecodeAc3Frames( const BYTE* p, size_t n, CCodecOutput& out, AudioInfo* pInfo )
{
	for ( size_t i = 0; i + 8 <= n && i < AUDIO_SYNC_SEARCH; ++i ) {
		Ac3Header h;
		if ( p[i] != 0x0B || !ParseAc3Header( p + i, n - i, h ) )
			continue;
		if ( i + h.nFrameSize + 2 <= n && !(p[i + h.nFrameSize] == 0x0B && p[i + h.nFrameSize + 1] == 0x77) )
			continue;
		out.Value( 2, Ac3Desc( h ) );
		if ( !h.bEac3 )
			out.Value( 3, "bsid " + AudioNum( h.nBsid ) + ", bsmod " + AudioNum( h.nBsmod ) + " (" + Ac3BsmodName( h.nBsmod ) + ")" + (h.nAcmod == 2 ? ", dsurmod " + AudioNum( h.nDsurmod ) : std::string()) );
		else
			out.Value( 3, "strmtyp " + AudioNum( h.nStrmtyp ) + " (" + Eac3StreamTypeName( h.nStrmtyp ) + "), substreamid " + AudioNum( h.nSubstreamId ) + ", frmsiz " + AudioNum( h.nFrameSize / 2 - 1 )
				+ ", fscod " + AudioNum( h.nFscod ) + ", bsid " + AudioNum( h.nBsid ) );
		if ( i > 0 )
			out.Value( 3, "Sync frame found at payload offset " + AudioNum( i ) );
		if ( pInfo )
			Ac3Info( p + i, n - i, *pInfo );
		return true;
	}
	return false;
}

// -------------------------------------------------------------------------------------------------------------------------
// dac3, dec3 (ETSI TS 102 366 Annex F)

static const char* AcModeShort( unsigned acmod )
{
	static constexpr const char* s_a[] = { "1+1 (dual mono)", "1/0 (mono)", "2/0 (stereo)", "3/0", "2/1", "3/1", "2/2", "3/2" };
	return s_a[acmod & 7];
}

bool DecodeDac3( std::span<const BYTE> p, CCodecOutput& out, AudioInfo* pInfo )
{
	static constexpr DWORD s_anRates[] = { 48000, 44100, 32000, 0 };
	if ( p.size() < 3 ) {
		out.Alert( ESeverity::Warning, "AC3SpecificBox too short!" );
		return false;
	}
	const DWORD n = BE24( p.data() );
	const DWORD nBitrate = n >> 5 & 0x1f;
	out.Value( 2, "SampleRate: " + AudioNum( s_anRates[n >> 22] ) + " Hz" );
	out.Value( 3, "BSID/BSMod: " + AudioNum( n >> 17 & 0x1f ) + "/" + AudioNum( n >> 14 & 7 ) );
	out.Value( 2, "Channels: " + std::string( AcModeShort( n >> 11 ) ) + ((n >> 10 & 1) ? " + LFE" : "") );
	out.Value( 2, "Bitrate: " + (nBitrate < 19 ? AudioNum( s_anAc3Kbps[nBitrate] ) + " kbit/s" : std::string( "?" )) );
	if ( pInfo ) {
		pInfo->bHeader = true;
		pInfo->nSampleRate = s_anRates[n >> 22];
		pInfo->nChannels = s_anAcmodChannels[n >> 11 & 7] + (n >> 10 & 1);
		pInfo->nFrameSamples = 1536;
		pInfo->nBitrate = nBitrate < 19 ? s_anAc3Kbps[nBitrate] * 1000u : 0u;
		pInfo->nObjectType = n >> 17 & 0x1f;
		pInfo->sProfile = "AC-3";
		pInfo->sLayout = Ac3ModeName( n >> 11 & 7, (n >> 10 & 1) != 0 );
		pInfo->fccConfigBox = FourCC( "dac3" );
		pInfo->vConfig.assign( p.begin(), p.begin() + 3 );
	}
	return true;
}

bool DecodeDec3( std::span<const BYTE> p, CCodecOutput& out, AudioInfo* pInfo )
{
	static constexpr DWORD s_anRates[] = { 48000, 44100, 32000, 0 };
	CByteReader r( p );
	const WORD a = r.BE16();
	if ( r.Overrun() ) {
		out.Alert( ESeverity::Warning, "EC3SpecificBox too short!" );
		return false;
	}
	out.Value( 2, "DataRate: " + AudioNum( (DWORD)(a >> 3) ) + " kbit/s" );
	const DWORD nSubstreams = (a & 7u) + 1;
	unsigned nChannels = 0;
	for ( DWORD i = 0; i < nSubstreams && !r.Overrun(); ++i ) {
		const DWORD n = r.BE24();
		const DWORD nDep = n >> 1 & 15;
		std::string s = "Substream #" + AudioNum( i + 1 ) + ": " + AudioNum( s_anRates[n >> 22] ) + " Hz, " + AcModeShort( n >> 9 ) + ((n >> 8 & 1) ? " + LFE" : "")
			+ ", BSID " + AudioNum( n >> 17 & 0x1f ) + ", " + AudioNum( nDep ) + " dependent substreams";
		DWORD nChanLoc = 0;
		if ( nDep > 0 ) {
			nChanLoc = ((n & 1u) << 8) | r.U8();
			s += ", ChanLoc " + AudioHex( nChanLoc, 3 );
		}
		if ( r.Overrun() )
			break;
		out.Value( 2, s );
		if ( i == 0 && pInfo ) {
			static constexpr BYTE s_anLoc[9] = { 2, 2, 1, 1, 2, 2, 2, 1, 1 }; // Lc/Rc, Lrs/Rrs, Cs, Ts, Lsd/Rsd, Lw/Rw, Lvh/Rvh, Cvh, LFE2
			nChannels = s_anAcmodChannels[n >> 9 & 7] + (n >> 8 & 1);
			for ( unsigned k = 0; k < 9; ++k )
				if ( nChanLoc >> k & 1 )
					nChannels += s_anLoc[k];
			pInfo->nSampleRate = s_anRates[n >> 22];
			pInfo->nObjectType = n >> 17 & 0x1f;
			pInfo->sLayout = Ac3ModeName( n >> 9 & 7, (n >> 8 & 1) != 0 );
		}
	}
	bool bJoc = false;
	if ( r.Remaining() >= 2 ) { // optional: flag_ec3_extension_type_a, complexity_index_type_a (Atmos JOC)
		const BYTE b = r.U8();
		if ( b & 1 ) {
			bJoc = true;
			out.Value( 2, "Dolby Atmos (JOC) complexity index: " + AudioNum( r.U8() ) );
		}
	}
	if ( r.Remaining() ) {
		const std::span<const BYTE> rest = r.Bytes( r.Remaining() );
		out.Value( 3, "Reserved (" + AudioNum( rest.size() ) + " bytes): " + AudioHexBytes( rest.data(), rest.size() ) );
	}
	if ( pInfo ) {
		pInfo->bHeader = true;
		pInfo->nChannels = nChannels;
		pInfo->nFrameSamples = 1536;
		pInfo->nBitrate = (DWORD)(a >> 3) * 1000u;
		pInfo->bAtmos = bJoc;
		pInfo->sProfile = bJoc ? "E-AC-3 + JOC (Dolby Atmos)" : "E-AC-3";
		pInfo->fccConfigBox = FourCC( "dec3" );
		pInfo->vConfig.assign( p.begin(), p.end() );
	}
	return true;
}

// -------------------------------------------------------------------------------------------------------------------------
// Dolby TrueHD / MLP

DWORD TrueHdRate( unsigned r )
{
	if ( r <= 2 )
		return 48000u << r;
	if ( r >= 8 && r <= 10 )
		return 44100u << (r - 8);
	return 0;
}

bool DecodeDmlp( std::span<const BYTE> p, CCodecOutput& out, AudioInfo* pInfo )
{
	if ( p.size() < 6 ) {
		out.Alert( ESeverity::Warning, "MLPSpecificBox too short!" );
		return false;
	}
	const DWORD nFormat = BE32( p.data() );
	const DWORD nRate = TrueHdRate( nFormat >> 28 );
	out.Value( 2, "FormatInfo: " + AudioHex( nFormat, 8 ) + (nRate ? " (" + AudioNum( nRate ) + " Hz)" : std::string()) );
	const WORD w = BE16( p.data() + 4 );
	out.Value( 2, "PeakDataRate: " + AudioNum( (DWORD)(w >> 1) ) );
	if ( pInfo ) {
		pInfo->bHeader = true;
		pInfo->nSampleRate = nRate;
		pInfo->nFrameSamples = nRate / 1200;
		pInfo->sProfile = "Dolby TrueHD";
		pInfo->fccConfigBox = FourCC( "dmlp" );
		pInfo->vConfig.assign( p.begin(), p.end() );
	}
	return true;
}

static unsigned TrueHdChannels( DWORD nFormat )
{
	static constexpr BYTE s_an6[5] = { 2, 1, 1, 2, 2 };
	static constexpr BYTE s_an8[13] = { 2, 1, 1, 2, 2, 2, 2, 1, 1, 2, 2, 1, 1 };
	const unsigned n8 = nFormat & 0x1FFF, n6 = (nFormat >> 15) & 0x1F;
	unsigned nCh = 0;
	if ( n8 ) {
		for ( unsigned i = 0; i < 13; ++i )
			if ( n8 >> i & 1 )
				nCh += s_an8[i];
	} else
		for ( unsigned i = 0; i < 5; ++i )
			if ( n6 >> i & 1 )
				nCh += s_an6[i];
	return nCh;
}

// access unit: check_nibble 4, access_unit_length 12 (16 bit words), input_timing 16, optional major sync
bool TrueHdFrame( const BYTE* p, size_t n, AudioFrameHeader& h, bool bDesc )
{
	if ( n >= 2 && p[0] == 0x0B && p[1] == 0x77 ) { // AC-3 core interleaved in Blu-ray TrueHD streams
		if ( !Ac3Frame( p, n, h, bDesc ) )
			return false;
		h.bExtension = true;
		h.nSamples = 0;
		return true;
	}
	if ( n < 4 )
		return false;
	const size_t nLen = (((size_t)(p[0] & 0x0F) << 8) | p[1]) * 2;
	if ( nLen < 8 )
		return false;
	h = AudioFrameHeader();
	h.eCodec = EAudio::TrueHd;
	h.nSize = nLen;
	if ( n >= 12 && BE32( p + 4 ) >> 1 == 0xF8726FBAu >> 1 ) { // major sync (TrueHD 0xF8726FBA, MLP 0xF8726FBB)
		const bool bMlp = p[7] == 0xBB;
		const DWORD nFormat = BE32( p + 8 );
		h.nSampleRate = TrueHdRate( bMlp ? (nFormat >> 20) & 15 : nFormat >> 28 );
		h.nChannels = bMlp ? 0u : TrueHdChannels( nFormat );
		h.nSamples = h.nSampleRate / 1200;
		h.nParams = (bMlp ? 0x80000000u : 0u) | nFormat;
		if ( bDesc )
			h.sDesc = std::string( bMlp ? "MLP" : "Dolby TrueHD" ) + " major sync: " + (h.nSampleRate ? AudioNum( h.nSampleRate ) + " Hz" : std::string( "rate unknown" ))
				+ (h.nChannels ? ", " + AudioNum( h.nChannels ) + " channels" : std::string()) + ", access unit " + AudioNum( nLen ) + " bytes";
	} else if ( bDesc )
		h.sDesc = "TrueHD access unit " + AudioNum( nLen ) + " bytes";
	return true;
}

void TrueHdInfo( const BYTE* p, size_t n, AudioInfo& inf )
{
	AudioFrameHeader h;
	if ( !TrueHdFrame( p, n, h, false ) || h.nSampleRate == 0 )
		return;
	inf.bHeader = true;
	inf.nSampleRate = h.nSampleRate;
	inf.nChannels = h.nChannels;
	inf.nFrameSamples = h.nSamples;
	inf.sProfile = (h.nParams & 0x80000000u) ? "MLP" : "Dolby TrueHD";
}

bool DecodeTrueHdFrames( const BYTE* p, size_t n, CCodecOutput& out, AudioInfo* pInfo )
{
	bool bOK = false;
	for ( size_t i = 0; i + 12 <= n; ++i ) {
		if ( p[i + 4] != 0xF8 || BE32( p + i + 4 ) != 0xF8726FBA )
			continue;
		const DWORD nRate = TrueHdRate( p[i + 8] >> 4 );
		out.Value( 2, "Dolby TrueHD major sync: " + (nRate ? AudioNum( nRate ) + " Hz" : std::string( "rate unknown" )) );
		if ( pInfo )
			TrueHdInfo( p + i, n - i, *pInfo );
		bOK = true;
		break;
	}
	CCodecOutput w;
	if ( DecodeAc3Frames( p, n, w, nullptr ) ) { // Blu-ray TrueHD streams carry an AC-3 core
		out.Value( 2, "Interleaved AC-3 core:" );
		for ( const CCodecLine& l : w.Lines() )
			l.eSeverity == ESeverity::None ? out.Value( l.nLevel, l.sText ) : out.Alert( l.eSeverity, l.sText );
		bOK = true;
	}
	return bOK;
}

} // namespace codec
