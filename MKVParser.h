#pragma once

#include "Parser.h"
#include "CodecH26x.h"
#include "CodecVideo.h"
#include "CodecAudio.h"
#include <memory>

class CMKVParser final : public CParser
{
public:
	explicit CMKVParser( CIOService& ioservice );

	static bool Probe( const BYTE buffer[12] );

protected:
	bool ReadFile(int hti) override;
	bool ReadChunk(int hti, QWORD nChunkSize) override;
	//bool ReadMKVChunk(int hti, DWORD nChunkSize, WORD nVersion);
	bool ReadEBMLHeader(int hti, QWORD nChunkSize);
	bool ReadEBMLSegment(int hti, QWORD nChunkSize, bool bUnknownSize = false);
	bool ReadEBMLSegmentElements(int hti, QWORD nChunkSize, bool bUnknownSize = false);
	bool ReadEBMLSeek(int hti, QWORD nChunkSize);
	bool ReadEBMLSegmentInfo(int hti, QWORD nChunkSize);
	bool ReadEBMLTracks(int hti, QWORD nChunkSize);
	bool ReadEBMLTags(int hti, QWORD nChunkSize);
	bool ReadEBMLChapters(int hti, QWORD nChunkSize);
	bool ReadEBMLAttachments(int hti, QWORD nChunkSize);
	bool ReadEBMLCues(int hti, QWORD nChunkSize);
	bool ReadEBMLCluster(int hti, QWORD nChunkSize);
	bool ReadEBMLCommon(int hti, DWORD nID, WORD nLength, QWORD nChunkSize);

	DWORD ParserCallback( const std::string& sGuid, DWORD nSize, const BYTE *buffer, DWORD pos, int hti, const VALUE_STACK& vstack, DWORD nField ) const override;

	bool GetSize( int hti, QWORD& nSize, WORD& nLength ) const;
	bool GetID(int hti, DWORD& nID, WORD& nLength) const;
	bool GetIDSize(int hti, DWORD& nID, QWORD& nSize, WORD& nLength) const { return GetID(hti, nID, nLength) && GetSize(hti, nSize, nLength); }
	QWORD GetInt(int hti, QWORD n) const;
	__int64 GetSInt(int hti, QWORD n);
	bool GetFloat(int hti, QWORD nSize, double& f) const; // f is NaN for invalid sizes, false only if reading failed
	bool GetIDSizeChecked(int hti, DWORD& nID, QWORD& nSize, WORD& nLength, QWORD& nChunkSize);
	bool ReadUTF8String(int hti, QWORD nSize, std::string& s) const;
	bool ReadBinary(int hti, QWORD nSize, QWORD nMax, std::vector<BYTE>& v, bool& bRead); // bRead false: skipped (too large or beyond end of file)
	bool ReadBinaryHead(int hti, QWORD nSize, size_t nMax, std::vector<BYTE>& v); // reads at most nMax bytes, skips the rest

	// element node helpers (node text: name + value)
	QWORD ReadUIntNode(int hti, DWORD nID, WORD nLength, QWORD nSize, const char* sName, const char* const* pNames = nullptr, size_t nNames = 0);
	bool ReadFloatNode(int hti, DWORD nID, WORD nLength, QWORD nSize, const char* sName, double* pValue = nullptr);
	bool ReadStringNode(int hti, DWORD nID, WORD nLength, QWORD nSize, const char* sName, std::string* pValue = nullptr);

	// unknown sizes, nesting depth, CRC-32
	bool IsLastCluster(QWORD nPos, QWORD nMax) const; // no further Cluster in the nMax bytes of the Segment from nPos on
	QWORD FindUnknownSizeEnd(DWORD nID, QWORD nStart, QWORD nMax, int nDepth); // size of an unknown-size master element
	static bool IsMasterID(DWORD nID);
	static bool IsTopLevelID(DWORD nID);
	static bool IsValidChild(DWORD nMaster, DWORD nChild);
	static std::string ElementName(DWORD nID);
	bool SkipTooDeep(int hti, QWORD nChunkSize);
	bool ReadCRC32(int hti, QWORD nElemPos, QWORD nSize);
	void CRCFinish(int hti);

	// blocks, statistics and plausibility checks
	bool ReadBlock(int hti, QWORD nSize, bool bSimpleBlock); // hti == 0: statistics only, reads just the block header
	void DecodeLacing(int hti, const BYTE* p, size_t nRead, size_t pos, QWORD nSize, DWORD nFrames, BYTE nLacing) const;
	bool ScanSilent(QWORD nChunkSize, int nMode); // statistics only, no output
	void BlockGroupBegin();
	void BlockGroupEnd();
	void BlockMoreBegin();
	void BlockMoreEnd(int hti);
	void SegmentFinish(int hti, bool bComplete);
	void ContentEncodingEnd(int hti);
	void TargetsEnd(int hti) const;
	void SimpleTagEnd();
	void TagsEnd(int hti);
	void AttachedFileEnd(int hti) const;
	void StatTagsCheck(int hti);

	// CodecPrivate and extra data decoders
	void DecodeCodecPrivate(int hti, const std::string& sCodecID, const std::vector<BYTE>& v);
	void DecodeAudioSpecificConfig(int hti, const BYTE* p, size_t n) const;
	void DecodeOpusHead(int hti, const BYTE* p, size_t n) const;
	void DecodeXiphHeaders(int hti, const BYTE* p, size_t n, bool bTheora) const;
	void DecodeVorbisComments(int hti, const BYTE* p, size_t n) const;
	void DecodeFLAC(int hti, const BYTE* p, size_t n) const;
	void DecodeBitmapInfoHeader(int hti, const BYTE* p, size_t n) const;
	void DecodeWaveFormatEx(int hti, const BYTE* p, size_t n) const;
	void DecodeTextHeader(int hti, const BYTE* p, size_t n) const;
	void DecodeDolbyVisionConfig(int hti, const BYTE* p, size_t n) const;

	static std::string IDToString(DWORD nID);
	static std::string TopLevelName(DWORD nID);

	using CBitReader = codec::CBitReader; // MSB first, bounds checked (CodecCommon.h)

	struct MKVTrack {
		QWORD nNumber = 0;
		QWORD nType = 0;
		QWORD nDefaultDuration = 0;
		QWORD nUID = 0;
		std::string sCodecID;
		std::vector<BYTE> vPendingPrivate; // CodecPrivate seen before CodecID
		bool bPendingPrivate = false;
		bool bCompressed = false; // ContentCompression for frames
		QWORD nCompAlgo = 0;
		std::vector<BYTE> vStripped; // header stripping (ContentCompAlgo 3) bytes
		bool bEncrypted = false; // ContentEncryption for frames
		QWORD nEncAlgo = 0;
		QWORD nCipherMode = 0;
		unsigned nNALLengthSize = 0; // from avcC/hvcC/vvcC
		std::vector<BYTE> vH26xConfig; // CodecPrivate of H.264/H.265/H.266 tracks for the frame analysis
		bool bDv = false; // Dolby Vision configuration (BlockAdditionMapping dvcC/dvvC)
		unsigned nDvProfile = 0;
		bool bDvRpu = false, bDvEl = false, bDvBl = false;
		std::vector<std::pair<QWORD, QWORD>> vBlockAddMap; // BlockAddIDValue, BlockAddIDType
		codec::EVideo eVideo = codec::EVideo::Unknown; // other video codecs analysed by the shared codec module (AV1, VP8/VP9, MPEG-1/2/4, VC-1, ...)
		codec::EAudio eAudio = codec::EAudio::Unknown; // audio codecs analysed by the shared codec module (CodecAudio.h)
		std::vector<BYTE> vAudioConfig; // their codec private data
		std::vector<BYTE> vVideoConfig; // their codec private data (V_MS/VFW/FOURCC: the extra data after the BITMAPINFOHEADER)
	};
	struct MKVTrackStats {
		QWORD nBlocks = 0;
		QWORD nFrames = 0;
		QWORD nKeyframes = 0;
		QWORD nInvisible = 0;
		QWORD nDiscardable = 0;
		QWORD nLacing[4] = {};
		bool bHaveTC = false;
		__int64 nFirstTC = 0;
		__int64 nLastTC = 0;
		__int64 nMinTC = 0;
		__int64 nMaxTC = 0;
		bool bHaveKey = false;
		__int64 nLastKeyTC = 0;
		QWORD nBackwards = 0;
		__int64 nBackFrom = 0;
		__int64 nBackTo = 0;
		double fMaxEndNs = 0.0;
		bool bEndUnknown = false; // the block ending at fMaxEndNs has no BlockDuration and the track no DefaultDuration
		double fPrevStartNs = 0.0;
		double fMaxStepNs = 0.0; // largest step between the start times of consecutive blocks
		QWORD nBytes = 0; // frame data bytes (without block and lace headers)
		QWORD nEncrypted = 0; // WebM encryption: frames with signal byte bit 0 set
		QWORD nClear = 0;
		QWORD nPartitioned = 0;
		QWORD nEncErrors = 0;
		std::string sEncError;
		QWORD nBlockAdditions = 0;
		std::map<QWORD, QWORD> mBlockAddIDs; // BlockAddID -> count
		std::vector<std::string> vBlockAddDecoded; // first decoded BlockAdditions
		std::vector<std::string> vSubtitles; // first subtitle texts
		std::string sPGSFirst; // segment types of the first PGS block
		std::shared_ptr<codec::CH26xStream> pH26x; // H.264/H.265/H.266 frame analysis (shared codec module)
		std::shared_ptr<codec::CVideoStream> pVideo; // frame analysis of the other video codecs (shared codec module)
		QWORD nVideoRead = 0; // video frame bytes read for the analysis (m_nVideoReadBudget)
		std::shared_ptr<codec::CAudioStream> pAudio; // audio frame analysis (shared codec module)
		QWORD nAudioRead = 0; // audio frame bytes read for the analysis (m_nAudioReadBudget)
	};
	struct MKVPendingBlock {
		bool bValid = false;
		QWORD nTrack = 0;
		__int64 nTimecode = 0;
		DWORD nFrames = 0;
		BYTE nLacing = 0;
		bool bInvisible = false;
		QWORD nBytes = 0;
		bool bText = false; // subtitle text captured
		std::string sText;
	};
	struct MKVEncoding { // ContentEncoding being parsed
		QWORD nScope = 1;
		QWORD nType = 0;
		bool bComp = false;
		QWORD nCompAlgo = 0;
		std::vector<BYTE> vSettings;
		bool bEnc = false;
		QWORD nEncAlgo = 0;
		QWORD nCipherMode = 0;
	};
	struct MKVStatTags { // mkvmerge statistics tags of one track
		std::string sBPS, sDuration, sFrames, sBytes;
	};
	struct MKVMaster { // master element being parsed (for CRC-32 and the nesting depth)
		DWORD nID;
		QWORD nElemPos;
		QWORD nStart;
		QWORD nEnd;
		bool bClamped; // declared size exceeded the parent (or the file) and was cut
	};
	class CMasterScope {
	public:
		CMasterScope(CMKVParser& parser, QWORD nChunkSize) : m_parser(parser) { const QWORD nPos = parser.GetReadPos(); parser.m_vMasters.push_back({ parser.m_nLastID, parser.m_nLastElemPos, nPos, nPos + nChunkSize, parser.m_bLastClamped }); parser.m_bLastClamped = false; }
		~CMasterScope() { m_parser.m_vMasters.pop_back(); }
		bool TooDeep() const { return m_parser.m_vMasters.size() > m_nMaxDepth; }
	private:
		CMKVParser& m_parser;
	};
	friend class CMasterScope;
	void CommitBlock(const MKVPendingBlock& b, bool bKeyframe, bool bDiscardable, bool bHaveDuration, QWORD nDuration);
	void AnalyseFrame(int hti, MKVPendingBlock& b, const MKVTrack& t, MKVTrackStats& s, const BYTE* p, size_t nAvail, QWORD nFrameSize, bool bFirst, bool bSimpleBlock, bool bKeyflag);
	void InspectFrame(int hti, const MKVTrack& t, const BYTE* p, size_t n) const;
	const MKVTrack* FindTrack(QWORD nNumber) const;
	MKVTrackStats* GetStats(QWORD nTrack); // nullptr for undefined tracks

	std::string m_sDocType;
	QWORD m_nSegmentDataStart = 0;
	QWORD m_nTimestampScale = 1000000;
	double m_fDuration = -1.0;
	bool m_bTruncated = false;
	bool m_bEOFReported = false; // an element exceeding the end of the file was reported, nested ones are cut silently
	bool m_bClustersSkipped = false;
	bool m_bPositionsCapped = false;
	bool m_bHaveTracks = false;
	std::vector<MKVTrack> m_vTracks;
	size_t m_nCurTrack = (size_t)-1; // index into m_vTracks while a TrackEntry is parsed
	std::map<QWORD, MKVTrackStats> m_mStats;
	QWORD m_nUnknownTrackBlocks = 0;
	QWORD m_nInvalidBlocks = 0;
	QWORD m_nClusterTimecode = 0;
	MKVPendingBlock m_PendingBlock;
	bool m_bInBlockGroup = false;
	DWORD m_nGroupReferences = 0;
	bool m_bGroupDuration = false;
	QWORD m_nGroupDuration = 0;
	std::set<QWORD> m_sClusterPos; // relative to segment data start
	std::map<QWORD, DWORD> m_mTopLevel; // start position (relative to segment data start) -> ID
	std::vector<std::pair<DWORD, QWORD>> m_vSeekEntries; // SeekID, SeekPosition
	DWORD m_nSeekID = 0;
	bool m_bSeekID = false;
	QWORD m_nSeekPos = 0;
	bool m_bSeekPos = false;
	std::vector<QWORD> m_vCuePos; // CueClusterPosition values
	QWORD m_nBlockAddIDType = 0;
	QWORD m_nBlockAddIDValue = 0;
	std::vector<BYTE> m_vBlockAddExtra;
	bool m_bBlockAddExtra = false;
	std::vector<BYTE> m_vBlockBuffer;
	std::vector<BYTE> m_vFrameTail; // end of the (only) video frame of the current block if it was not read completely

	// unknown sizes and nesting
	DWORD m_nLastID = 0; // last element header read by GetIDSizeChecked
	QWORD m_nLastElemPos = 0;
	bool m_bLastUnknownSize = false;
	bool m_bLastClamped = false;
	QWORD m_nLastUnknownEnd = 0;
	bool m_bSegmentUnknownSize = false;
	QWORD m_nUnknownSizeClusters = 0;
	bool m_bHaveSeekHead = false;
	bool m_bHaveCues = false;
	std::vector<MKVMaster> m_vMasters;
	QWORD m_nTooDeep = 0;

	// CRC-32
	QWORD m_nCRCOk = 0;
	QWORD m_nCRCBad = 0;
	QWORD m_nCRCSkipped = 0;
	QWORD m_nCRCNotFirst = 0;
	std::vector<std::string> m_vCRCBad; // first mismatching parents

	// content encodings, block additions
	MKVEncoding m_Enc;
	QWORD m_nBlockAddID = 1;
	bool m_bBlockAdditional = false;
	QWORD m_nBlockAdditionalSize = 0;
	std::vector<BYTE> m_vBlockAdditional;
	QWORD m_nOrphanBlockAdditions = 0;

	// tags and attachments
	QWORD m_nTargetTypeValue = 50;
	bool m_bTargetTypeValue = false;
	std::string m_sTargetType;
	std::vector<QWORD> m_vTagTrackUIDs;
	int m_nSimpleTagDepth = 0;
	std::string m_sSimpleTagName;
	std::string m_sSimpleTagString;
	QWORD m_nUnofficialTags = 0;
	QWORD m_nUnofficialNames = 0; // distinct names in m_sUnofficialTags
	std::string m_sUnofficialTags;
	std::map<QWORD, MKVStatTags> m_mStatTags; // TrackUID -> statistics tags
	std::string m_sAttName;
	std::string m_sAttMime;
	std::string m_sAttKind; // detected format of FileData
	std::string m_sAttFormat;
	DWORD m_nAttWidth = 0;
	DWORD m_nAttHeight = 0;

	static constexpr QWORD m_nUnknownSize = (QWORD)-1; // EBML size field with all value bits set
	static constexpr QWORD m_nMaxStringSize = 65536; // longer string elements are skipped
	static constexpr QWORD m_nMaxCodecPrivate = 16 * 1024 * 1024; // larger CodecPrivate elements are not decoded
	static constexpr DWORD m_nMaxBlockHeader = 65536; // bytes read from a traced block for header and lacing decode
	static constexpr DWORD m_nH26xFrameRead = 4096; // bytes read from each video frame for the analysis once m_nVideoReadBudget is used up
	static constexpr QWORD m_nAudioReadBudget = 32 * 1024 * 1024; // per track: audio frames are read completely until this many bytes were read
	static constexpr QWORD m_nVideoReadBudget = 256 * 1024 * 1024; // per track: frames are read completely (up to codec::VIDEO_FRAME_FULL, else head and tail) until this many bytes were read
	static constexpr size_t m_nMaxPositions = 1000000; // cap for recorded positions (clusters, cues, top level elements)
	static constexpr size_t m_nMaxDepth = 32; // maximum nesting of master elements
	static constexpr QWORD m_nMaxCRCSize = 64 * 1024 * 1024; // larger CRC-32 parents are not verified
	static constexpr size_t m_nMaxSubtitles = 10; // subtitle texts shown per track
	static constexpr size_t m_nMaxBlockAddDecoded = 3; // decoded BlockAdditions shown per track

public:
	static constexpr WORD m_nMinHeaderSize = static_cast<WORD>(sizeof(DWORD) + sizeof(DWORD) + sizeof(WORD));
};
