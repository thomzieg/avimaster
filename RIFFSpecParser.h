#pragma once

#include "RIFFParser.h"

class CRIFFSpecParser final : public CRIFFParser
{
protected:

#pragma pack(push,1)

	// **************** WAVE ****************************

	struct RIFFMidiMthdChunk { // http://www.borg.com/~jglatt/tech/midifile/mthd.htm
		WORD Format;
		enum {
			MIDI_TYPE_0 = 0,
			MIDI_TYPE_1 = 1,
			MIDI_TYPE_2 = 2
		};
		WORD NumTracks; // Format 0 --> 1
		union {
		WORD wDivision; // PPQN (Pulses Per Quarter Note)
		BYTE bDivision[2]; // [0] negativ oder positiv ...
		};
	};

#pragma pack(pop)

public:
	explicit CRIFFSpecParser( CIOService& ioservice );

	static bool Probe( const BYTE buffer[12] );

protected:
		std::string m_sType;

		// RF64/BW64 (EBU Tech 3306, ITU-R BS.2088): 'ds64' chunk values
		bool m_bRF64 = false;
		bool m_bDs64 = false;
		QWORD m_nDs64RiffSize = 0;
		QWORD m_nDs64DataSize = 0;
		QWORD m_nDs64SampleCount = 0;
		std::map<FOURCC, QWORD> m_mDs64Table;

		enum { MAX_CHUNK_READ = 16 * 1024 * 1024 }; // larger chunks are skipped instead of decoded

		// sample layout for the level statistics
		struct PCMFMT {
			WORD nChannels = 0;
			WORD nBytes = 0; // container bytes per sample
			WORD nBits = 0; // valid bits
			bool bFloat = false;
			bool bBigEndian = false;
			bool bUnsigned = false;
			double fRate = 0.0;
		};
		// aggregated finding: one alert per text, up to 5 examples
		struct ISSUE {
			std::string sText;
			CIOService::EPRIORITY ePriority = CIOService::EPRIORITY::EP_INFO;
			DWORD nCount = 0;
			std::vector<std::string> vExamples;
		};
		struct CUEPOINT { DWORD nId = 0; DWORD nPosition = 0; FOURCC fccChunk = 0; DWORD nSampleOffset = 0; };
		struct LOOPPOINT { DWORD nId = 0; DWORD nStart = 0; DWORD nEnd = 0; };
		// WAVE/Wave64 values collected for the consistency checks
		struct WAVSTATE {
			bool bFmt = false;
			WORD nTag = 0; // WAVE_FORMAT_EXTENSIBLE resolved to the sub format
			WORD nChannels = 0;
			DWORD nSamplesPerSec = 0;
			DWORD nAvgBytesPerSec = 0;
			WORD nBlockAlign = 0;
			WORD nBitsPerSample = 0;
			WORD nValidBits = 0;
			WORD nMpegLayer = 0; // MPEG1WAVEFORMAT fwHeadLayer
			DWORD nDataCount = 0;
			QWORD nDataPos = 0;
			QWORD nDataSize = 0;
			bool bFact = false;
			QWORD nFactSamples = 0;
			bool bMext = false;
			WORD nMextInfo = 0;
			WORD nMextFrameSize = 0;
			std::vector<CUEPOINT> vCue;
			std::vector<LOOPPOINT> vLoops;
			std::vector<std::pair<DWORD, DWORD>> vLtxt; // cue id, sample length
			bool bPrevOdd = false;
			FOURCC fccPrev = 0;
			QWORD nPrevPos = 0;
		};
		// AIFF/AIFC values collected for the consistency checks
		struct AIFFSTATE {
			bool bAIFC = false;
			bool bComm = false;
			bool bFver = false;
			WORD nChannels = 0;
			DWORD nFrames = 0;
			WORD nBits = 0;
			double fRate = 0.0;
			FOURCC fccComp = 0;
			bool bSsnd = false;
			QWORD nDataPos = 0;
			QWORD nDataSize = 0;
			std::vector<std::pair<WORD, DWORD>> vMarkers; // id, position
			bool bInst = false;
			WORD nLoop[2][3] = {}; // sustain/release: play mode, begin marker, end marker
		};
		// CAF values collected for the consistency checks
		struct CAFSTATE {
			DWORD nChunks = 0;
			bool bDesc = false;
			double fRate = 0.0;
			FOURCC fccFormat = 0;
			DWORD nFormatFlags = 0;
			DWORD nBytesPerPacket = 0;
			DWORD nFramesPerPacket = 0;
			DWORD nChannels = 0;
			DWORD nBits = 0;
			bool bData = false;
			QWORD nDataPos = 0;
			QWORD nDataSize = 0;
			bool bPakt = false;
			QWORD nPackets = 0;
			QWORD nValidFrames = 0;
			long nPriming = 0;
			long nRemainder = 0;
			QWORD nTableEntries = 0;
			QWORD nTableBytes = 0;
			QWORD nTableFrames = 0;
			bool bTableComplete = false;
			std::vector<double> vMarkers;
		};
		WAVSTATE m_w;
		AIFFSTATE m_a;
		CAFSTATE m_c;
		std::vector<ISSUE> m_vIssues;
		QWORD m_nFormEnd = 0; // end of the first top level form, for the trailing data check
		bool m_bCAF = false;

protected:
	bool ReadFile(int hti) override;
	//bool ReadChunk(int hti, QWORD nChunkSize) override;

	ERET RIFFReadRiffChunk( int hti, DWORD nChunkSize, FOURCC fcc, WORD& nSegmentCount );
	ERET RIFFReadRF64Chunk( int hti, DWORD nChunkSize, FOURCC fcc, WORD& nSegmentCount );

	ERET RIFFReadWaveChunk( int hti, QWORD nChunkSize, WORD nSegmentCount );
	ERET RIFFReadWaveAdtlChunk( int hti, DWORD nChunkSize );
	ERET RIFFReadWaveWavlChunk( int hti, DWORD nChunkSize );
	ERET RIFFReadWaveExtChunks( int hti, DWORD nSize, FOURCC fcc ); // chunks shared by WAVE and AIFF, ER_NOTCONSUMED if unknown

	ERET RIFFReadAiffChunk( int hti, DWORD nChunkSize, WORD nSegmentCount );
	ERET RIFFReadMidiChunk( int hti, DWORD nChunkSize, WORD nSegmentCount );

	bool RIFFReadTypeSize64( FOURCC& fcc, DWORD& nSize, int hti );
	QWORD RIFFGetSize64( int hti, FOURCC fcc, DWORD nSize );
	QWORD Aligned64( QWORD n ) const { return (IsAligned() ? n + (n & 1) : n); }
	bool ReadChunkData( int hti, DWORD nSize, std::vector<BYTE>& v ) const;

	bool RIFFDumpAiffApplChunk( int hti, DWORD nSize );
	bool RIFFDumpAiffFverChunk( int hti, DWORD nSize );
	bool RIFFDumpAiffCommChunk( int hti, DWORD nSize );

	bool RIFFDumpWaveSmplChunk( int hti, DWORD nSize );
	bool RIFFDumpWavePlstChunk( int hti, DWORD nSize );
	bool RIFFDumpWaveInstChunk( int hti, DWORD nSize );
	bool RIFFDumpWaveCue_Chunk( int hti, DWORD nSize );
	bool RIFFDumpWaveLtxtChunk( int hti, DWORD nSize );
	bool RIFFDumpWaveLablChunk( int hti, DWORD nSize );
	bool RIFFDumpWaveNoteChunk( int hti, DWORD nSize );
	bool RIFFDumpWaveWsmpChunk( int hti, DWORD nSize );
	bool RIFFDumpWaveFileChunk( int hti, DWORD nSize );
	bool RIFFDumpWaveWavhChunk( int hti, DWORD nSize );
	bool RIFFDumpWaveMarkChunk( int hti, DWORD nSize );
	bool RIFFDumpWaveCartChunk( int hti, DWORD nSize );
	bool RIFFDumpWaveBextChunk( int hti, DWORD nSize );
	bool RIFFDumpWaveFactChunk( int hti, DWORD nSize );
	bool RIFFDumpWaveSlntChunk( int hti, DWORD nSize );

	bool RIFFParseDs64( const BYTE* p, DWORD nSize );
	void RIFFDumpWaveDs64Chunk( int htiNode, const BYTE* p, DWORD nSize ) const; // dumps the values into the existing node
	bool RIFFDumpID3Chunk( int hti, DWORD nSize, FOURCC fcc ) const;
	bool RIFFDumpWaveXMLChunk( int hti, DWORD nSize, FOURCC fcc );
	bool RIFFDumpWaveAcidChunk( int hti, DWORD nSize );
	bool RIFFDumpWaveLevlChunk( int hti, DWORD nSize );
	bool RIFFDumpWavePeakChunk( int hti, DWORD nSize );
	bool RIFFDumpWaveChnaChunk( int hti, DWORD nSize );
	bool RIFFDumpNamedChunk( int hti, DWORD nSize, FOURCC fcc, const char* sName ) const;

	bool RIFFDumpMidiMthdChunk( int hti, DWORD nSize ) const;

	void RIFFDumpAvi_StrfAudsHeader( int hti, const WAVEFORMATEX* wf, DWORD nSize ) const;

	// Wave64 (Sony), CAF (Apple), AIFF-C details, WAVE consistency checks, payload analysis
	bool PeekData( QWORD nPos, void* p, DWORD nSize ) const; // read without changing the position and the byte counter
	void DumpPayload( int hti, const BYTE* p, DWORD nSize ) const;
	void IssueAdd( const std::string& sText, CIOService::EPRIORITY ePriority, const std::string& sExample );
	void IssuesFlush( int hti );

	bool W64IsHeader();
	bool W64ReadFile( int hti );
	bool W64ReadChunks( int hti, QWORD nEnd );

	bool CAFReadFile( int hti );
	void CAFDumpChunk( int hti, FOURCC fcc, const BYTE* p, DWORD n );
	void CAFDumpDesc( int hti, const BYTE* p, DWORD n );
	void CAFDumpChan( int hti, const BYTE* p, DWORD n ) const;
	void CAFDumpKuki( int hti, const BYTE* p, DWORD n );
	void CAFDumpPakt( int hti, const BYTE* p, DWORD n );
	void CAFFinish( int hti );
	void DumpESDS( int hti, const BYTE* p, DWORD n ) const;
	void DumpAudioSpecificConfig( int hti, const BYTE* p, DWORD n ) const;

	bool RIFFDumpAiffSsndChunk( int hti, DWORD nSize );
	bool RIFFDumpAiffMarkChunk( int hti, DWORD nSize );
	bool RIFFDumpAiffInstChunk( int hti, DWORD nSize );
	void AiffFinish( int hti );

	void WaveStoreFmt( const BYTE* p, DWORD nSize );
	void WaveNoteData( QWORD nPos, QWORD nSize );
	void WavePeekChunk( FOURCC fcc, DWORD nSize );
	bool WaveCheckMissingPad();
	void WaveFinish( int hti );
	bool RIFFDumpWaveMextChunk( int hti, DWORD nSize );
	bool RIFFDumpWaveDbmdChunk( int hti, DWORD nSize );

	void AnalyzeLevels( int hti, QWORD nPos, QWORD nSize, const PCMFMT& f );
	bool AnalyzeNonPCM( int hti, QWORD nPos, QWORD nSize, WORD nChannels, WORD nBytes, DWORD nRate );
	void AnalyzeCompressed( int hti, QWORD nPos, QWORD nSize, WORD nTag );
};
