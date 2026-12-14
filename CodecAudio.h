#pragma once

// =========================================================================================================================
// Shared codec module, part 5: audio codecs (stage 4 of the codec module, see CodecCommon.h)
//
// Files
//   CodecAudio.h        this file: all audio declarations
//   CodecAudio.cpp      codec identification (WAVE format tag, ISO sample entry, Matroska CodecID, MP4
//                       objectTypeIndication, MPEG-2 stream_type, FLV SoundFormat), channel masks, AudioInfo, the stream
//                       interface CAudioStream (frames, duration, bit rate, CRC, sync losses, parameter changes, the same
//                       summary for every container), WAVEFORMATEX extra data, LPCM headers (DVD, Blu-ray, SMPTE 302M),
//                       ALAC magic cookie
//   CodecAAC.cpp        AAC: AudioSpecificConfig (explicit and backward compatible SBR/PS, GASpecificConfig, ELD, USAC
//                       hints), ADTS, LOAS/LATM StreamMuxConfig
//   CodecAacRaw.cpp     AAC raw_data_block: frame length from a complete parse (repair of MP4 files without moov)
//   CodecMPA.cpp        MPEG-1/2/2.5 audio Layer I/II/III frame header, frame CRC
//   CodecAC3.cpp        AC-3, E-AC-3 (frame header, dac3, dec3 incl. JOC/Atmos), Dolby TrueHD / MLP (major sync, dmlp)
//   CodecDTS.cpp        DTS core header, sync word variants (14/16 bit, LE/BE), DTS-HD extension substream, ddts
//   CodecXiph.cpp       Opus (OpusHead/dOps, TOC), Vorbis identification header, FLAC (STREAMINFO, dfLa, frame header)
//
// Usage
//   std::unique_ptr<codec::CAudioStream> p = codec::CreateAudioStream( codec::AudioFromIsoEntry( fcc ) );
//   p->Config( decoderConfig, &out );               // AudioSpecificConfig, dac3, dOps, STREAMINFO, ...
//   p->Frame( sample );                             // per container sample (MP4, MKV, FLV, Ogg packet, ASF object)
//   p->Stream( piece ); ... p->StreamEnd();         // byte streams (MPEG-PS/TS payload, AVI chunks, raw files)
//   p->Summary( out ); p->SummaryLine(); p->Info();  // the containers compare Info() with their own header
// =========================================================================================================================

#include "CodecCommon.h"
#include <map>
#include <memory>
#include <string_view>

namespace codec {

enum class EAudio : BYTE {
	Unknown,
	Aac,        // raw AAC access units + AudioSpecificConfig (MP4, MKV, FLV, ASF, AVI 0x00FF)
	AacAdts,    // AAC in ADTS frames (MPEG-2 TS stream_type 0x0F, *.aac, WAVE 0x1600)
	AacLatm,    // AAC in LOAS/LATM (MPEG-2 TS stream_type 0x11)
	Mpa,        // MPEG-1/2/2.5 audio Layer I, II, III
	Ac3,        // Dolby AC-3 (A/52)
	Eac3,       // Dolby E-AC-3 (A/52 Annex E)
	Dts,        // DTS core, DTS-HD
	TrueHd,     // Dolby TrueHD / MLP
	Opus,
	Vorbis,
	Flac,
	Alac,
	Pcm,        // PCM without frame structure (WAVE, AIFF, MOV 'sowt'/'twos'/'lpcm', MKV A_PCM)
	Count
};

const char* AudioName( EAudio e );
EAudio AudioFromWaveTag( DWORD nTag );                     // WAVEFORMATEX.wFormatTag
EAudio AudioFromIsoEntry( FOURCC fcc );                    // ISO base media sample entry, Enhanced FLV FourCC
EAudio AudioFromMatroska( std::string_view sCodecId );     // Matroska CodecID
EAudio AudioFromMp4ObjectType( unsigned nObjectType );     // esds objectTypeIndication
EAudio AudioFromStreamType( unsigned nStreamType );        // MPEG-2 systems stream_type (without descriptors)
EAudio AudioFromFlvSoundFormat( unsigned nFormat );        // FLV SoundFormat
bool IsSyncAudio( EAudio e );                              // frames with sync words (byte stream framing possible)

// -------------------------------------------------------------------------------------------------------------------------
// channels

std::string ChannelMaskText( DWORD nMask );                   // WAVEFORMATEXTENSIBLE dwChannelMask: "FL FR FC LFE BL BR"
unsigned ChannelMaskCount( DWORD nMask );
std::string ChannelsText( unsigned nChannels );               // "1 (mono)", "2 (stereo)", "6 (5.1)", ...

// -------------------------------------------------------------------------------------------------------------------------
// stream info: the values the containers check, and what an MP4 writer needs for the sample entry

struct AudioInfo {
	EAudio eCodec = EAudio::Unknown;
	bool bHeader = false;              // a configuration or frame header was decoded
	DWORD nSampleRate = 0;             // output sample rate (HE-AAC: with SBR)
	DWORD nCoreSampleRate = 0;         // AAC core rate without SBR (0: same as nSampleRate)
	unsigned nChannels = 0;            // incl. LFE
	DWORD nChannelMask = 0;            // SPEAKER_* bits, 0 = unknown
	unsigned nBitsPerSample = 0;       // PCM, FLAC, ALAC, TrueHD, DTS PCM depth
	unsigned nFrameSamples = 0;        // samples per frame and channel, 0 = variable/unknown
	DWORD nBitrate = 0;                // nominal bit rate (bit/s) from the bitstream
	DWORD nFrameSize = 0;              // bytes of the first frame (CBR codecs)
	unsigned nObjectType = 0;          // AAC audio object type, MPEG audio layer, AC-3 bsid
	std::string sProfile;                 // "AAC LC", "HE-AAC v2", "MPEG-1 Layer III", "E-AC-3 + JOC (Atmos)"
	std::string sLayout;                  // "3/2 + LFE", "L R C LFE Ls Rs"
	bool bSbr = false, bPs = false, bAtmos = false;
	unsigned nPreSkip = 0;             // Opus pre-skip
	QWORD nTotalSamples = 0;           // FLAC STREAMINFO, 0 = unknown
	// decoder configuration in the form of the ISO base media sample entry child box fccConfigBox ('esds' = the
	// AudioSpecificConfig only, 'dac3', 'dec3', 'dOps', 'dfLa' = metadata blocks, 'ddts', 'dmlp', 'alac' = cookie);
	// built from the first frame header where the container has none (ADTS -> ASC, AC-3 -> dac3, E-AC-3 -> dec3)
	FOURCC fccConfigBox = 0;
	std::vector<BYTE> vConfig;
	std::string Short() const;            // "AAC LC, 48000 Hz, 2 channels, 128 kbit/s"
};

// -------------------------------------------------------------------------------------------------------------------------
// frame headers of the sync word based codecs (common form)

struct AudioFrameHeader {
	EAudio eCodec = EAudio::Unknown;
	size_t nSize = 0;                  // frame size in bytes, 0 = unknown (free format)
	unsigned nSamples = 0;             // samples per channel, 0 for frames without own samples (dependent substreams)
	DWORD nSampleRate = 0;
	unsigned nChannels = 0;            // incl. LFE, 0 = unknown
	DWORD nBitrate = 0;                // bit/s from the header, 0 = free format/variable/unknown
	DWORD nParams = 0;                 // codec parameters that must not change within a stream (comparison only)
	DWORD nMode = 0;                   // minor parameters that may change (MPEG audio channel mode, AC-3 bsmod, ...)
	int nCrc = -1;                     // -1 no CRC, 0 mismatch, 1 OK, 2 present but not checked
	bool bExtension = false;           // E-AC-3 dependent substream, DTS-HD substream, AC-3 core inside TrueHD
	std::string sDesc;                    // one line description (only with bDesc)
};

// frame header of codec e at p (n bytes available); bDesc: fill sDesc; the CRC is checked if the whole frame is available
bool ParseAudioFrame( EAudio e, const BYTE* p, size_t n, AudioFrameHeader& h, bool bDesc = false );
// first frame header in p (searched in the first nSearch bytes) whose successor (if inside p) is a frame header as well;
// returns the offset or (size_t)-1
size_t FindAudioFrame( EAudio e, const BYTE* p, size_t n, size_t nSearch, AudioFrameHeader& h, bool bDesc = false );

// -------------------------------------------------------------------------------------------------------------------------
// first frame of a PES payload / container sample as text (MPEG-PS/TS, AVI, WAV): sync search + confirmation
bool DecodeAudioFrames( EAudio e, std::span<const BYTE> data, CCodecOutput& out, AudioInfo* pInfo = nullptr );

// -------------------------------------------------------------------------------------------------------------------------
// stream statistics

struct CAudioStats {
	QWORD nSamples = 0;                // container samples (Frame) / frames (Stream)
	QWORD nFrames = 0;                 // codec frames
	QWORD nExtFrames = 0;              // extension frames (E-AC-3 dependent, DTS-HD substream, AC-3 core in TrueHD)
	QWORD nBytes = 0;
	QWORD nPcmSamples = 0;             // samples per channel
	double fDuration = 0;              // seconds
	QWORD nSizeMin = 0, nSizeMax = 0;
	std::map<DWORD, QWORD> mBitrate;   // header bit rate (kbit/s) -> frames
	QWORD nNoSync = 0;
	QWORD nCrcOk = 0, nCrcErr = 0, nCrcUnchecked = 0;
	QWORD nChanges = 0, nModeChanges = 0;
	QWORD nIncomplete = 0;
	QWORD nMultiFrame = 0;
	QWORD nJunk = 0, nJunkBytes = 0;
	QWORD nLeadingJunk = 0;            // bytes before the first frame of a stream (cut recording, PES starting inside a frame)
	QWORD nTruncated = 0;
	QWORD nHeaderPackets = 0;          // Vorbis/Opus header packets inside the stream
	std::vector<QWORD> vNoSyncPos, vCrcPos, vChangePos, vJunkPos;
};

class CAudioStream
{
public:
	explicit CAudioStream( EAudio e );
	CAudioStream( const CAudioStream& ) = delete;
	CAudioStream& operator=( const CAudioStream& ) = delete;

	EAudio Codec() const { return m_e; }
	// decoder configuration (AudioSpecificConfig, dac3, dec3, dOps/OpusHead, STREAMINFO/dfLa, ddts, dmlp, Vorbis
	// identification header, alac cookie); pOut: decoded output (nullptr: info only); false if not decodable
	bool Config( std::span<const BYTE> rec, CCodecOutput* pOut );
	// one container sample; pTrace: one line per sample; nFullSize: size of the sample if data is only its beginning
	AudioFrameHeader Frame( std::span<const BYTE> data, CCodecOutput* pTrace = nullptr, QWORD nFullSize = 0 );
	// byte stream (sync word based codecs): consecutive pieces, frames are found from the sync words
	void Stream( std::span<const BYTE> data );
	void StreamEnd();
	void Summary( CCodecOutput& out ) const;
	std::string SummaryLine() const;
	const AudioInfo& Info() const { return m_info; }
	const CAudioStats& Stats() const { return m_st; }
	QWORD Samples() const { return m_st.nSamples; }
	QWORD Frames() const { return m_st.nFrames; }
	bool HasHeader() const { return m_info.bHeader; }
	void SetPos( QWORD nPos ) { m_nPos = nPos; m_bPos = true; } // file offset of the next sample (positions in the summary)
	void SetUnit( const char* s ) { m_sUnit = s; }            // "sample", "PES payload", "chunk"
	void SetShowFormat() { m_bShowFormat = true; }                // the summary names the format (containers without own audio header: MPEG-TS Opus)
private:
	void CountFrame( const AudioFrameHeader& h, QWORD nSize );
	void NoteFirst( const AudioFrameHeader& h, const BYTE* p, size_t n );
	static void Note( std::vector<QWORD>& v, QWORD nPos );
	static std::string Positions( const std::vector<QWORD>& v, QWORD nTotal );
	void FlushJunk();
	void StreamFrame( const AudioFrameHeader& h, const BYTE* p, size_t nAvail ); // frame at the stream buffer position
	size_t NextCandidate( size_t nFrom ) const;

	EAudio m_e;
	AudioInfo m_info;
	CAudioStats m_st;
	QWORD m_nPos = 0;
	bool m_bPos = false;
	const char* m_sUnit = "sample";
	bool m_bFirst = true;
	bool m_bShowFormat = false;
	DWORD m_nRefParams = 0, m_nRefMode = 0;
	// Stream() state
	std::vector<BYTE> m_vBuf;
	size_t m_nBufPos = 0;
	QWORD m_nStreamPos = 0;            // stream offset of m_vBuf[m_nBufPos]
	bool m_bInSync = false;
	bool m_bStream = false;
	QWORD m_nJunkStart = 0, m_nJunkLen = 0;
};

std::unique_ptr<CAudioStream> CreateAudioStream( EAudio e ); // nullptr for EAudio::Unknown
// decoder configuration of codec e (as CAudioStream::Config), e.g. for container extra data
bool DecodeAudioConfig( EAudio e, std::span<const BYTE> rec, CCodecOutput& out, AudioInfo* pInfo = nullptr );

// -------------------------------------------------------------------------------------------------------------------------
// AAC

DWORD AacSampleRate( unsigned nIndex );                    // sampling_frequency_index, 0 if invalid
unsigned AacRateIndex( DWORD nRate );                      // 15 if not in the table
const char* AacObjectTypeName( unsigned nAot );          // "AAC LC", "SBR (HE-AAC)", ...
const char* AacChannelConfigName( unsigned nConfig );    // "defined in PCE", "1 (mono)", ...

struct AacConfig {
	bool bValid = false;
	unsigned nAot = 0, nExtAot = 0;    // core object type, 5 SBR / 29 PS (explicit or backward compatible)
	DWORD nSampleRate = 0, nExtSampleRate = 0;
	unsigned nChannelConfig = 0, nChannels = 0;
	unsigned nFrameLength = 1024;      // 960 with frameLengthFlag, 512/480 for LD/ELD
	bool bSbr = false, bPs = false;
};
// AudioSpecificConfig (esds DecoderSpecificInfo, MKV A_AAC CodecPrivate, FLV AACPacketType 0, HEAACWAVEINFO tail)
bool DecodeAudioSpecificConfig( std::span<const BYTE> asc, CCodecOutput& out, AudioInfo* pInfo = nullptr, AacConfig* pConfig = nullptr );
// AudioSpecificConfig from a CBitReader (LATM StreamMuxConfig); pOut may be nullptr; nBits: bits available for the ASC
bool ParseAudioSpecificConfig( CBitReader& br, AacConfig& c, CCodecOutput* pOut, size_t nBits );
std::vector<BYTE> MakeAudioSpecificConfig( unsigned nAot, DWORD nSampleRate, unsigned nChannelConfig );

// raw AAC frame without a header (MP4/MOV sample, CodecAacRaw.cpp): its length from a complete parse of the raw_data_block
// (AAC LC, also the core of HE-AAC), 0 if the data is no valid frame. pElements: the channel elements found
struct AacRawParams {
	unsigned nSfIndex = 3;                  // sampling_frequency_index of the core: the scalefactor band tables
	std::vector<BYTE> vElements;            // expected channel elements in order (0 SCE, 1 CPE, 3 LFE), empty: any
};
constexpr size_t AAC_RAW_MAX_FRAME = 6144; // 6144 bits per channel, 8 channels
size_t AacRawFrameSize( const BYTE* p, size_t n, const AacRawParams& c, std::vector<BYTE>* pElements = nullptr );
bool AacRawTablesOk();                      // the Huffman tables are complete prefix codes
unsigned AacSfIndexForRate( DWORD nRate );  // sampling_frequency_index for any rate (ISO/IEC 14496-3 Table 4.82)
unsigned AacSwbGroup( unsigned nSfIndex );   // the lowest sampling_frequency_index with the same scalefactor band tables
std::vector<BYTE> AacElementsForConfig( unsigned nChannelConfig ); // channel elements of channelConfiguration 1..7
unsigned AacConfigForElements( const std::vector<BYTE>& v );     // 0: none

struct AdtsHeader {
	BYTE nID = 0, nProfile = 0, nSFI = 0, nChannels = 0, nBlocks = 0;
	bool bCRC = false, bPrivate = false, bOriginal = false, bHome = false, bCopyrightBit = false, bCopyrightStart = false;
	DWORD nLength = 0, nFullness = 0, nSampleRate = 0, nHeader = 7;
};
bool ParseAdtsHeader( const BYTE* p, size_t n, AdtsHeader& h ); // 7 bytes
// StreamMuxConfig behind the 3 byte LOAS header (first program/layer); false if useSameStreamMux or not decodable
bool DecodeLatmConfig( std::span<const BYTE> p, CCodecOutput& out, AacConfig& c, unsigned& nSubFrames );

// -------------------------------------------------------------------------------------------------------------------------
// MPEG audio

struct MpaHeader {
	BYTE nVerBits = 0, nLayerBits = 0, nBrIdx = 0, nSrIdx = 0, nMode = 0, nModeExt = 0, nEmphasis = 0;
	bool bCRC = false, bPadding = false, bPrivate = false, bCopyright = false, bOriginal = false, bFree = false;
	DWORD nVersion = 0, nLayer = 0, nBitrate = 0, nSampleRate = 0, nSamples = 0, nChannels = 0, nSideInfo = 0, nSlot = 1, nFrameSize = 0;
};
// 4 byte header; free format (bitrate_index 0): nFreeSize = frame size without padding, 0 if unknown (nFrameSize 0 then)
bool ParseMpaHeader( const BYTE* p, MpaHeader& h, DWORD nFreeSize = 0 );
const char* MpaVersionName( DWORD nVersion );            // 10 -> "MPEG-1", 20 -> "MPEG-2", 25 -> "MPEG-2.5"
const char* MpaModeName( unsigned nMode );               // "stereo", "joint stereo", "dual channel", "mono"
// frame CRC (header bytes 2-3 + Layer III side info / Layer I bit allocation): 0 no CRC, 1 OK, 2 mismatch, 3 not checked
int CheckMpaCrc( const BYTE* f, size_t n, const MpaHeader& h, WORD& nStored, WORD& nCalc );

// -------------------------------------------------------------------------------------------------------------------------
// AC-3, E-AC-3, TrueHD/MLP

struct Ac3Header {
	bool bEac3 = false;
	unsigned nBsid = 0, nFscod = 0, nFrmsizecod = 0, nBsmod = 0, nAcmod = 0, nDsurmod = 0, nStrmtyp = 0, nSubstreamId = 0, nBlocks = 6;
	bool bLfe = false;
	DWORD nSampleRate = 0, nBitrateKbps = 0, nFrameSize = 0;
	unsigned nChannels = 0;
};
bool ParseAc3Header( const BYTE* p, size_t n, Ac3Header& h ); // >= 8 bytes
std::string Ac3ModeName( unsigned nAcmod, bool bLfe );        // "3/2 (L C R SL SR) + LFE"
const char* Ac3BsmodName( unsigned nBsmod );
bool DecodeDac3( std::span<const BYTE> p, CCodecOutput& out, AudioInfo* pInfo = nullptr );
bool DecodeDec3( std::span<const BYTE> p, CCodecOutput& out, AudioInfo* pInfo = nullptr );
bool DecodeDmlp( std::span<const BYTE> p, CCodecOutput& out, AudioInfo* pInfo = nullptr );
DWORD TrueHdRate( unsigned nCode );                        // audio_sampling_frequency code of the major sync

// -------------------------------------------------------------------------------------------------------------------------
// DTS

struct DtsHeader {
	bool bNormal = false, bCrc = false, bExt = false;
	unsigned nDeficit = 0, nBlocks = 0, nAmode = 0, nSfreq = 0, nRate = 0, nExtId = 0, nLff = 0;
	DWORD nSampleRate = 0, nBitrate = 0, nFrameSize = 0, nSamples = 0;
	unsigned nChannels = 0;
};
bool ParseDtsHeader( const BYTE* p, size_t n, DtsHeader& h ); // 16 bit big endian core header, >= 12 bytes
// sync word variant at p: 0 16 bit BE, 1 16 bit LE, 2 14 bit BE, 3 14 bit LE, -1 none
int DtsSyncKind( const BYTE* p, size_t n );
const char* DtsSyncKindName( int nKind );
// converts the start of a DTS stream of the given kind into 16 bit big endian (at most nMax bytes)
void DtsNormalize( const BYTE* p, size_t n, int nKind, std::vector<BYTE>& v, size_t nMax = 96 );
// ddts box payload; pUsed: bytes used (child boxes may follow)
bool DecodeDdts( std::span<const BYTE> p, CCodecOutput& out, AudioInfo* pInfo = nullptr, size_t* pUsed = nullptr );

// -------------------------------------------------------------------------------------------------------------------------
// Opus, Vorbis, FLAC

// OpusHead (with "OpusHead" magic, Ogg/MKV/FLV/CAF, little endian) or dOps (MP4, without magic, big endian)
bool DecodeOpusHead( std::span<const BYTE> p, CCodecOutput& out, AudioInfo* pInfo = nullptr );
bool DecodeDOps( std::span<const BYTE> p, CCodecOutput& out, AudioInfo* pInfo = nullptr );
unsigned OpusPacketSamples( const BYTE* p, size_t n );     // 48 kHz samples of a packet (TOC), 0 if invalid
// Vorbis identification header (packet type 1 incl. "\x01vorbis")
bool DecodeVorbisIdent( std::span<const BYTE> p, CCodecOutput& out, AudioInfo* pInfo = nullptr );

struct FlacFrameHeader {
	bool bVariable = false;
	BYTE nBlockSizeCode = 0, nSampleRateCode = 0, nChannelAssignment = 0, nSampleSizeCode = 0;
	DWORD nBlockSize = 0;
	DWORD nSampleRate = 0; // 0: from STREAMINFO
	DWORD nChannels = 0;
	DWORD nBits = 0; // 0: from STREAMINFO
	QWORD nNumber = 0; // frame number (fixed) or sample number (variable)
	DWORD nHeaderSize = 0; // incl. CRC-8
	BYTE nCRC8 = 0;
	bool bCRC8Ok = false;
};
// structural check of a frame header candidate at p (n bytes available), CRC-8 is checked as well (bCRC8Ok)
bool ParseFlacFrameHeader( const BYTE* p, size_t n, FlacFrameHeader& h );
// STREAMINFO (34 bytes)
bool DecodeFlacStreamInfo( std::span<const BYTE> p, CCodecOutput& out, AudioInfo* pInfo = nullptr );
// dfLa (without FullBox header) / Matroska A_FLAC CodecPrivate ("fLaC" + blocks) / plain metadata blocks: STREAMINFO
// decoded, other blocks listed
bool DecodeFlacMetadata( std::span<const BYTE> p, CCodecOutput& out, AudioInfo* pInfo = nullptr );

// -------------------------------------------------------------------------------------------------------------------------
// WAVEFORMATEX extra data, LPCM, ALAC

// cbSize bytes behind WAVEFORMATEX: WMA 1/2/9 Pro/Lossless, MPEGLAYER3WAVEFORMAT, WAVEFORMATEXTENSIBLE, HEAACWAVEINFO;
// false if the format has no known extra data structure (nothing written then)
bool DecodeWaveFormatExtra( DWORD nTag, std::span<const BYTE> extra, CCodecOutput& out, AudioInfo* pInfo = nullptr );

struct LpcmInfo {
	DWORD nSampleRate = 0;
	unsigned nChannels = 0;
	unsigned nBits = 0;
	DWORD nPayload = 0;
	bool bValid = false;
};
bool DecodeDvdLpcmHeader( std::span<const BYTE> h, CCodecOutput& out, LpcmInfo* pInfo = nullptr ); // behind the sub stream id, >= 6 bytes
bool DecodeBdLpcmHeader( std::span<const BYTE> h, CCodecOutput& out, LpcmInfo* pInfo = nullptr );  // 4 bytes
bool DecodeAes3Header( std::span<const BYTE> h, CCodecOutput& out, LpcmInfo* pInfo = nullptr );    // SMPTE 302M, 4 bytes

// ALACSpecificConfig (24 bytes, optionally behind a 4 byte FullBox header)
bool DecodeAlacConfig( std::span<const BYTE> p, CCodecOutput& out, AudioInfo* pInfo = nullptr );

} // namespace codec
