#pragma once

#include "Parser.h"
#include "Bitstream.h"
#include "CodecH26x.h"
#include "CodecVideo.h"
#include "CodecAudio.h"
#include <memory>

struct MPGPESHeader;
struct MPGAudioStats;

class CMPGParser final : public CParser
{
public:
	explicit CMPGParser( CIOService& ioservice );
	~CMPGParser() override;

	bool ReadFile(int hti) override;
	bool ReadChunk(int hti, QWORD nChunkSize) override;
	bool ESVideoAnalysis(int hti) const; // raw MPEG-1/2 video, MPEG-4 Visual or VC-1 elementary stream: whole stream through the codec module
	static bool Probe( const BYTE buffer[12] );
	bool ParseMuxFrame( int hti, DWORD& nSize );

protected:
	enum class MPEG_TYPE {
		MT_UNKNOWN,
		MT_ESV,
		MT_ESA,
		MT_PES1,
		MT_PES2,
		MT_PS1,
		MT_PS2,
		MT_TS,
		MT_TS_M2TS,
		MT_TS_DVB,
		MT_TS_ATSC,
		MT_AUDIO,
		MT_ADTS,
		MT_LATM,
	};
	MPEG_TYPE m_eMPEG_TYPE;
	bool ProbeTransportPaket(int hti, enum MPEG_TYPE eType) const;

	class CMPGESParser
	{
	public:
		explicit CMPGESParser( CMPGParser* pParser ) : Bitstream( pParser->Bitstream ) { m_pParser = pParser; nCountPackets = 0; nCountChunks = 0; pBuffer = nullptr; nBufferSize = 0; m_nIFrameSeen = 0; m_nGOPSize = 0; }
		virtual ~CMPGESParser() { delete[] pBuffer; }

		DWORD nCountPackets, nCountChunks;

		virtual bool Parse(int hti, BYTE nStreamId, DWORD nChunkSize, bool bChunk) = 0;
		BYTE* pBuffer;
		DWORD nBufferSize;
		std::string m_sGOP; WORD m_nGOPSize; int m_nIFrameSeen;
		CMPGParser* m_pParser;
		class Bitstream& Bitstream; // class: the member has the name of its type
	};

	class CMPGESVideoParser final : public CMPGESParser
	{
	public:
		explicit CMPGESVideoParser( CMPGParser* pParser ) : CMPGESParser( pParser ) {};
		~CMPGESVideoParser() override {}

		bool Parse( int hti, BYTE nStreamId, DWORD nChunkSize, bool bChunk ) override;

	protected:
		bool ParseSliceHeader( int hti, BYTE nStartCode, DWORD nBytes ) const;

		// the syntax of the slice header depends on them
		bool m_bMPEG2 = false; // sequence or picture coding extension found
		bool m_bDataPartitioning = false; // scalable_mode of the sequence scalable extension
		DWORD m_nVerticalSize = 0;
	};

	class CMPGESAudioParser final : public CMPGESParser
	{
	public:
		explicit CMPGESAudioParser( CMPGParser* pParser ) : CMPGESParser( pParser ) {};
		~CMPGESAudioParser() override {}

		bool Parse( int hti, BYTE nStreamId, DWORD nChunkSize, bool bChunk ) override;
		bool ParseAudioFrame( int hti, BYTE nStreamId, DWORD& nSize );

	protected:

	#pragma pack(push,1)
		struct MPEGAUDIOTAGID3V1 {
			char tag[3]; // "GAT"
			char title[30];
			char artist[30];
			char album[30];
			char year[4];
			char comment[30];
			BYTE genre[1];
		};

		struct MPEGAUDIOTAGID3V11 {
			char tag[3]; // "GAT"
			char title[30];
			char artist[30];
			char album[30];
			char year[4];
			char comment[29];
			BYTE trackno;
			BYTE genre;
		};

	#pragma pack(pop)
	};

	class CMPGESGenericParser final : public CMPGESParser
	{
	public:
		explicit CMPGESGenericParser( CMPGParser* pParser ) : CMPGESParser( pParser ) {};
		~CMPGESGenericParser() override {};

		bool Parse(int hti, BYTE /*nStreamId*/, DWORD nChunkSize, bool /*bChunk*/) override { ++nCountPackets; ++nCountChunks; if (m_pParser->Settings.nVerbosity > 4) { BYTE* p = new BYTE[nChunkSize]; if (!m_pParser->Bitstream.GetBytes(p, nChunkSize)) { delete [] p; return false; } m_pParser->DumpBytes(p, nChunkSize, hti); delete [] p; return true; } else return m_pParser->Bitstream.SkipBytes(nChunkSize); }
	};

	bool ParseTransportDump( int hti );
	bool SkipPacket( int hti, const std::string& sTitle, BYTE bType, bool bHasExtension = false );
	WORD DumpPESExtension( int hti );
	bool ReadPSTimestamp( int hti, bool bWithExtension, QWORD& r ); // ProgramStream

	class ParserFactory {
	public:
		explicit ParserFactory( CMPGParser* pParser ) { m_pParser = pParser; m_vESParser.resize( 256, nullptr ); }
		~ParserFactory() { for ( size_t i = 0; i < m_vESParser.size(); ++i ) delete m_vESParser[i]; }
		CMPGESParser* GetParser( BYTE nStreamId );
		void Statistics( int hti ) const;
	protected:
		typedef std::vector<CMPGESParser*> VESPARSER;
		VESPARSER m_vESParser;
		CMPGParser* m_pParser;
	} ParserFactory;

	Bitstream Bitstream;

public:
	// Elementary stream codecs, taken from the PMT/PSM or detected in the PES payload
	enum class ECODEC : BYTE { EC_UNKNOWN, EC_PRIVATE, EC_MPEG1V, EC_MPEG2V, EC_MPEG4V, EC_H264, EC_HEVC, EC_VVC, EC_VC1, EC_JPEG2000,
		EC_MPEGA, EC_AAC_ADTS, EC_AAC_LATM, EC_AC3, EC_EAC3, EC_AC4, EC_DTS, EC_TRUEHD, EC_LPCM, EC_SMPTE302M, EC_OPUS,
		EC_DVBSUB, EC_TELETEXT, EC_PGS, EC_SUBPIC, EC_SCTE27, EC_SCTE35, EC_METADATA, EC_AV1 };
	typedef std::vector<std::pair<int, std::string>> LINES; // verbosity level and text (level 0: warning, -1: error)
	struct ESDESC { // facts collected from the descriptors of a program or elementary stream
		DWORD nRegistration = 0;
		bool bAC3 = false, bEAC3 = false, bDTS = false, bAAC = false, bDVBSub = false, bTeletext = false, bCUEI = false, bHDMV = false;
		std::string sLang;
	};

protected:
	struct ESSTATE { DWORD nDecoded = 0; bool bOK = false; bool bWarned = false; ECODEC eDetected = ECODEC::EC_UNKNOWN; }; // eDetected: codec of a private/unknown stream type from the payload
	struct MPGTIMELINE { // PTS/DTS of one PES stream
		QWORD nPES = 0, nPTS = 0, nDTS = 0;
		bool bHave = false, bHaveDecode = false;
		QWORD nFirstRaw = 0, nLastRaw = 0, nLastDecodeRaw = 0;
		long long nLast = 0, nMin = 0, nMax = 0; // unwrapped, relative to the first PTS
		QWORD nGaps = 0, nBackwards = 0, nDTSAfterPTS = 0;
		std::vector<QWORD> vGapPos, vBackPos, vDTSPos;
	};
	struct PCRSAMPLE { double x; double y; DWORD nSeg; };
	struct TSPID {
		BYTE nKind = 0; BYTE nStreamType = 0; WORD nProgram = 0; ECODEC eCodec = ECODEC::EC_UNKNOWN; std::string sLabel; bool bPCRPID = false;
		QWORD nPackets = 0, nPayloadBytes = 0, nFirstPos = 0;
		int nLastCC = -1; bool bLastDup = false; QWORD nCCErrors = 0, nDuplicates = 0, nTEI = 0, nScrambled = 0; std::vector<QWORD> vCCErrPos;
		QWORD nPCR = 0; bool bLastPCR = false; QWORD nLastPCR = 0, nLastPCRPacket = 0; double fPCRUnwrapped = 0;
		double fIntMin = 0, fIntMax = 0, fIntSum = 0; QWORD nInt = 0, nIntGT40 = 0, nIntGT100 = 0, nIntPackets = 0, nPCRDiscFlag = 0, nPCRJumps = 0; DWORD nPCRSeg = 0;
		std::vector<QWORD> vPCRGT40Pos, vPCRJumpPos; std::vector<PCRSAMPLE> vPCR;
		std::vector<BYTE> vSection; bool bSection = false; QWORD nSectionPos = 0; DWORD nSectionErrors = 0;
		std::vector<BYTE> vPES; bool bPES = false, bPESBroken = false; QWORD nPESPos = 0, nPESTotal = 0, nPESStarts = 0, nPESLenErrors = 0; WORD nPESLength = 0; DWORD nPESErrors = 0; bool bPESHeaderDone = false, bPESDecoded = false;
		ESSTATE es; MPGTIMELINE tl;
		std::shared_ptr<codec::CH26xStream> pH26x; bool bH26xSkip = false; // H.264/HEVC/VVC: whole stream analysis
		std::shared_ptr<codec::CVideoStream> pVideo; // MPEG-1/2 video, MPEG-4 Visual, VC-1: whole stream analysis (CodecVideo.h)
		std::shared_ptr<codec::CAudioStream> pAudio; // sync word based audio: whole stream analysis (CodecAudio.h)
		std::vector<BYTE> vOpus; QWORD nOpusSkipped = 0; // Opus: access units behind an opus_control_header (Opus in MPEG-2 TS mapping), bytes skipped while searching it
	};
	struct TSTABLE { bool bHave = false, bWarnedChange = false; BYTE nVersion = 0; DWORD nCRC = 0; QWORD nSeen = 0, nShown = 0, nCRCErrors = 0; };
	struct PSSTREAM { QWORD nPackets = 0, nBytes = 0; ESSTATE es; MPGTIMELINE tl; std::shared_ptr<codec::CVideoStream> pVideo; bool bVideoInit = false; std::shared_ptr<codec::CAudioStream> pAudio; QWORD nCodecFrom = 0; }; // pVideo/pAudio: whole stream analysis (CodecVideo.h, CodecAudio.h), nCodecFrom: file position of its first PES packet
	struct BLOCK { std::vector<BYTE> v; QWORD nPos = 0; DWORD nLen = 0; };

	// Transport Stream state
	int m_htiTS = 0;
	bool m_bTSBluRay = false, m_bTSFastStop = false, m_bTSHaveATS = false;
	DWORD m_nTSPaketSize = 188, m_nTSLastATS = 0;
	QWORD m_nTSPackets = 0, m_nTSSyncLoss = 0, m_nTSSyncSkipped = 0, m_nTSCRCErrors = 0, m_nTSEITSchedule = 0, m_nTSATS = 0, m_nTSAFErrors = 0, m_nTSSectionErrors = 0;
	std::string m_sTSUTC;
	std::map<WORD, TSPID> m_mTSPID;
	std::map<QWORD, TSTABLE> m_mTSTable;
	// Program Stream state
	std::map<WORD, PSSTREAM> m_mPSStream; // stream_id, private stream 1: 0xBD00 | substream_id
	BYTE m_anPSMStreamType[256] = {};
	bool m_bPSM = false, m_bPSHaveSCR = false, m_bPSRateBound = false, m_bPSFastStop = false;
	BYTE m_nPSMVersion = 0;
	QWORD m_nPSMRepeats = 0, m_nPSQuietStart = (QWORD)-1, m_nPSPacks = 0, m_nPSResync = 0, m_nPSZeroGaps = 0, m_nPSZeroBytes = 0, m_nPSQuietUnits = 0;
	QWORD m_nPSLastSCR = 0, m_nPSLastSCRPos = 0, m_nPSInt = 0, m_nPSIntGT700 = 0, m_nPSSCRJumps = 0, m_nPSRateBytes = 0;
	double m_fPSIntMin = 0, m_fPSIntMax = 0, m_fPSIntSum = 0, m_fPSRateSec = 0;
	std::vector<QWORD> m_vPSSCRPos;
	DWORD m_nPSMuxMin = 0, m_nPSMuxMax = 0, m_nPSRateBound = 0;

	const BYTE* BlockGet( BLOCK& b, QWORD nPos, DWORD n ) const;
	void PSVideoPES( BLOCK& b, BYTE code, QWORD nPos, DWORD nLen, DWORD nHeaderSize );
	void PSAudioPES( BLOCK& b, BYTE code, WORD nKey, QWORD nPos, DWORD nLen, DWORD nHeaderSize );
	QWORD BlockFindStartCode( BLOCK& b, QWORD nFrom, BYTE nCode ) const;
	QWORD BlockSkipZeros( BLOCK& b, QWORD nPos ) const;
	QWORD TSResync( BLOCK& b, QWORD nFrom, DWORD nPaketSize, DWORD nPrefix ) const;
	void TSPacket( int hti, const BYTE* p, QWORD nPos, bool bTrace, QWORD nIndex, const BYTE* pPrefix );
	TSPID& TSGetPID( WORD pid );
	void TSRegisterPSI( WORD pid, BYTE nKind, WORD nProgram );
	std::string TSPIDLabel( WORD pid );
	void TSNotePCR( TSPID& t, QWORD nPCR, QWORD nPos, bool bDisc ) const;
	void TSFeedPSI( TSPID& t, WORD pid, const BYTE* p, DWORD n, bool bPUSI, QWORD nPos, int htipl, bool bCCError );
	void TSSectionBytes( TSPID& t, WORD pid, const BYTE* p, DWORD n, bool bAllowStart, QWORD nPos );
	void TSSection( WORD pid, const BYTE* p, DWORD n, QWORD nPos );
	void TSPAT( int hti, const BYTE* p, DWORD n );
	void TSPMT( int hti, const BYTE* p, DWORD n );
	void TSNIT( int hti, const BYTE* p, DWORD n );
	void TSSDT( int hti, const BYTE* p, DWORD n );
	void TSEIT( int hti, const BYTE* p, DWORD n );
	void TSTOT( int hti, const BYTE* p, DWORD n );
	void TSSCTE35( int hti, const BYTE* p, DWORD n ) const;
	void Descriptors( int hti, const BYTE* p, DWORD n, int nContext, ESDESC* pInfo, BYTE nStreamType );
	static void TSOpusAccessUnits( TSPID& t );
	void TSFeedPES( TSPID& t, WORD pid, const BYTE* p, DWORD n, bool bPUSI, QWORD nPos, int htipl, bool bCCError, bool bTrace );
	void TSDecodePES( TSPID& t, WORD pid );
	void TSFinishPES( TSPID& t, WORD pid, bool bEOF );
	void TSSummary( int hti );
	void ESDecode( int hti, ECODEC eExpected, BYTE nStreamId, const BYTE* p, DWORD n, ESSTATE& es ) const;
	void PrintLines( int hti, const LINES& v, int nLevelOffset ) const;
	static void TimelineNote( MPGTIMELINE& t, QWORD nPos, bool bPTS, QWORD nPTS, bool bDTS, QWORD nDTS, bool bCheckOrder );
	void TimelinePrint( int hti, const MPGTIMELINE& t, bool bSparse ) const; // bSparse: subtitles etc., gaps are normal
	bool ParseMuxFrameTrace( int hti, DWORD& nSize );
	void PSReset();
	void PSNoteSCR( QWORD nPos, QWORD nSCR, DWORD nMuxRate );
	void PSNoteRateBound( DWORD n ) { if ( !m_bPSRateBound || n > m_nPSRateBound ) m_nPSRateBound = n; m_bPSRateBound = true; }
	void PSNotePES( WORD nKey, QWORD nPos, const MPGPESHeader* pHdr, DWORD nSize );
	bool PSWantsPayload( BYTE bType ) const;
	bool PSPayloadPacket( int hti, BYTE bType, DWORD nLen, QWORD nPESStart, const MPGPESHeader* pHdr );
	void PSMap( int hti, const BYTE* p, DWORD n );
	void PSNav( int hti, const BYTE* p, DWORD n ) const;
	bool PSQuietScan( int hti, QWORD nPos );
	void PSSummary( int hti );
	// raw audio files: MPEG audio (Layer I/II/III), AAC ADTS, AAC LOAS/LATM
	bool RawAudioFile( int hti, QWORD nStart ); // audio data from nStart up to the trailing tags (ID3v1, APE, Lyrics3)
	bool RawAudio( int hti, QWORD nStart, QWORD nEnd );
	bool SyncAudioFile( int hti, codec::EAudio e, QWORD nStart, QWORD nEnd ); // raw AC-3/E-AC-3, DTS, TrueHD/MLP elementary stream (CodecAudio.h)
	bool RawValidAt( int nFormat, BLOCK& b, QWORD nPos, QWORD nEnd, DWORD nFree, DWORD nCount ) const;
	QWORD RawResync( int nFormat, BLOCK& b, BLOCK& b2, QWORD nFrom, QWORD nEnd, DWORD nFree );
	bool RawProbeLATM( QWORD nPos );
	void RawNoteJunk( int hti, BLOCK& b, MPGAudioStats& s, QWORD nFrom, QWORD nTo, QWORD nStart, QWORD nEnd, bool bTrace ) const;
	DWORD MPAFreeFormatSize( BLOCK& b, QWORD nPos, QWORD nEnd, const codec::MpaHeader& h ) const;
	bool MPAFile( int hti, QWORD nStart, QWORD nEnd );
	bool ADTSFile( int hti, QWORD nStart, QWORD nEnd );
	bool LATMFile( int hti, QWORD nStart, QWORD nEnd );

public:
	static constexpr WORD m_nMinHeaderSize = 4;
};
