#pragma once

#include "Parser.h"
#include "CodecH26x.h"
#include "CodecVideo.h"
#include "CodecAudio.h"
#include <memory>
#include <map>

class CFLVParser final : public CParser
{
public:
	explicit CFLVParser( CIOService& ioservice );

	static bool Probe(BYTE buffer[12]); // "FLV" + version 1

protected:
	bool ReadFile(int hti) override;

	// AMF0 (script data)
	struct AMFVALUE {
		BYTE nType = 6; // undefined
		double f = 0.0;
		short nTimeZone = 0; // date: SI16 time zone (AMF0: reserved, should be 0)
		bool b = false;
		std::string s; // string (UTF-8), class name of a typed object
		std::vector<std::string> vKeys; // object, ECMA array, typed object
		std::vector<AMFVALUE> vValues; // values of vKeys or strict array items
	};
	bool ParseAMF(const BYTE* p, DWORD n, DWORD& pos, AMFVALUE& v, DWORD nDepth, std::string& sError);
	bool ParseAMFProperties(const BYTE* p, DWORD n, DWORD& pos, AMFVALUE& v, DWORD nDepth, std::string& sError, DWORD nExpected);
	void ShowAMF(int hti, const std::string& sName, const AMFVALUE& v, DWORD nDepth);
	static std::string AMFNumber(double f);
	static std::string AMFTypeName(BYTE nType);
	static std::string AMFString(const std::string& s);
	static const AMFVALUE* AMFFind(const AMFVALUE& v, const char* sKey);
	void DecodeScriptData(int hti, const BYTE* p, DWORD n, bool bShow);

	// codec configurations
	void DecodeAudio(int hti, const BYTE* p, DWORD n, DWORD nSize, bool bShow);
	void DecodeVideo(int hti, const BYTE* p, DWORD n, DWORD nSize, bool bShow);
	void DecodeEnhancedAudio(int hti, DWORD nType, DWORD fcc, const BYTE* q, DWORD m); // one (track) packet after the FourCC
	void DecodeEnhancedVideo(int hti, DWORD nType, DWORD fcc, const BYTE* q, DWORD m);
	void DecodeMultitrack(int hti, const BYTE* p, DWORD n, DWORD nSize, bool bVideo); // Enhanced RTMP v2 multitrack packet, p[0] is the tag header byte
	// track ids and FourCCs of a multitrack packet (tag data at nData), only the track headers are read
	void CollectMultitrack(QWORD nData, DWORD nSize, std::vector<std::pair<DWORD, DWORD>>& v);
	static DWORD NormalizeCodec(DWORD nCodec, bool bVideo); // legacy codec ids as FourCC for comparisons
	bool IsFlvHeaderAt(QWORD nPos, DWORD& nHeaderSize); // FLV header of a concatenated file
	void DecodeH26xConfig(int hti, codec::EH26x e, const BYTE* p, DWORD n); // avcC/hvcC/vvcC by the shared codec module
	static int H26xCodecOf(DWORD fcc); // codec::EH26x of a FourCC, -1 for other codecs
	void DecodeAudioSpecificConfig(int hti, const BYTE* p, DWORD n);
	bool DecodeMPAHeader(int hti, const BYTE* p, DWORD n);
	static std::string SoundFormatName(DWORD n);
	static std::string VideoCodecName(DWORD n);
	static std::string FourCCName(DWORD fcc);

	bool FindTag(QWORD nFrom, QWORD& nFound); // resync: next plausible tag header
	bool ReadAt(QWORD nPos, void* p, DWORD n);
	static void Example(std::vector<std::string>& v, const std::string& s) { if (v.size() < m_nMaxExamples) v.push_back(s); }
	void Statistics(int hti);
	void MetadataChecks(int hti);

	struct TRACK {
		QWORD nTags = 0, nBytes = 0, nKeyframes = 0, nConfigs = 0, nNonFrames = 0;
		DWORD nFirstTs = 0, nLastTs = 0, nMinTs = 0xffffffff, nMaxTs = 0;
		QWORD nBackwards = 0, nGaps = 0;
		std::string sBackwards, sGap;
		DWORD nCodec = 0xffffffff; // SoundFormat/CodecID, enhanced: FourCC (track 0 or first seen)
		QWORD nCodecChanges = 0; // per track id
		std::map<DWORD, DWORD> mCodecs; // track id -> normalized codec
		bool bSegmentStart = false; // a concatenated FLV file starts, no timestamp continuity checks for the next tag
	};
	struct TAGPOS {
		QWORD nPos;
		DWORD nTs;
		BYTE nType;
		bool bKey;
	};
	struct METADATA {
		bool bValid = false;
		const AMFVALUE* Get(const char* sKey) const { return AMFFind(v, sKey); }
		bool Number(const char* sKey, double& f) const;
		AMFVALUE v;
	};

	static void Account(TRACK& t, QWORD nPos, DWORD nTs, DWORD nSize, bool bTimeChecks);
	void ShowTrack(int hti, const std::string& sName, const TRACK& t, bool bVideo) const;

	TRACK m_Audio, m_Video, m_Script;
	std::vector<TAGPOS> m_vTags; // capped
	bool m_bTagsCapped = false;
	METADATA m_Meta;
	DWORD m_nAMFEntries = 0;
	BYTE m_nHeaderFlags = 0;
	QWORD m_nTags = 0, m_nTracedTags = 0, m_nUnknownTags = 0, m_nFiltered = 0, m_nStreamIdNotZero = 0, m_nResyncs = 0, m_nSkippedBytes = 0;
	QWORD m_nPrevSizeErrors = 0;
	std::vector<std::string> m_vPrevSizeExamples, m_vResyncExamples;
	DWORD m_nConfigShown = 0, m_nScriptShown = 0;
	bool m_bTruncated = false, m_bStopped = false;
	// from the codec configurations
	DWORD m_nWidth = 0, m_nHeight = 0; // H.264/H.265/H.266 SPS
	std::unique_ptr<codec::CH26xStream> m_pH26x; // H.264/H.265/H.266 access unit analysis of the video track
	std::unique_ptr<codec::CVideoStream> m_pVideo; // AV1, VP8/VP9, Sorenson H.263 frame analysis of the video track
	QWORD m_nVideoRead = 0; // video frame bytes read for the analysis (m_nVideoReadBudget)
	std::unique_ptr<codec::CAudioStream> m_pAudio; // AAC, MP3, Opus, FLAC, AC-3/E-AC-3 frame analysis of the audio track (CodecAudio.h)
	QWORD m_nAudioRead = 0; // audio tag bytes read for the analysis (m_nAudioReadBudget)
	static constexpr QWORD m_nAudioReadBudget = 32 * 1024 * 1024;
	DWORD m_nAudioRate = 0, m_nAudioChannels = 0; // AAC AudioSpecificConfig, OpusHead, MP3 header
	DWORD m_nSoundRate = 0, m_nSoundSize = 0, m_nSoundType = 0; // first audio tag header
	bool m_bSoundHeader = false;
	bool m_bMPAShown = false;
	DWORD m_nLastAudioFourCC = 0;
	DWORD m_nMCChannels = 0; // Enhanced audio MultichannelConfig
	bool m_bAACCore = false; // AAC object type without explicit SBR (implicit SBR possible)
	QWORD m_nConcat = 0, m_nMultitrackTags = 0;
	std::vector<std::string> m_vConcatExamples;

	std::vector<BYTE> m_vWin;
	QWORD m_nWinPos = 0;
	DWORD m_nWinLen = 0;

public:
	static constexpr DWORD m_nWindowSize = 1024 * 1024;
	static constexpr DWORD m_nH26xFrameRead = 4096; // bytes read from each video tag for the frame analysis once m_nVideoReadBudget is used up
	static constexpr QWORD m_nVideoReadBudget = 256 * 1024 * 1024; // video tags are read completely (up to codec::VIDEO_FRAME_FULL, else head and tail) until this many bytes were read
	static constexpr DWORD m_nMaxTagsTracked = 1000000;
	static constexpr DWORD m_nMaxAMFDepth = 16;
	static constexpr DWORD m_nMaxAMFEntries = 200000;
	static constexpr DWORD m_nMaxResync = 16 * 1024 * 1024;
	static constexpr DWORD m_nMaxConfigShown = 10; // sequence headers and script tags shown beyond the trace limit
	static constexpr DWORD m_nMaxExamples = 5;
	static constexpr DWORD m_nMaxArrayShown = 5;
	static constexpr DWORD m_nMaxPropertiesShown = 100;
	static constexpr DWORD m_nMaxTracks = 256; // per multitrack packet
	static constexpr DWORD m_nMaxTracksShown = 16;
	static constexpr DWORD m_nMaxMultitrackRead = 4 * 1024 * 1024; // traced multitrack tags up to this size are read completely
};
