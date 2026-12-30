#pragma once

#include "Parser.h"
#include "CodecVideo.h"
#include "CodecAudio.h"
#include <memory>

class COGGParser final : public CParser
{
public:
	explicit COGGParser( CIOService& ioservice );

	static bool Probe(const BYTE buffer[12]); // "OggS" + version 0

	// header decoders, also used by the FLV parser
	void DecodeOpusHead(int hti, const BYTE* p, DWORD n, DWORD* pPreSkip = nullptr, DWORD* pChannels = nullptr) const;

protected:
	bool ReadFile(int hti) override;

	enum class ECODEC { UNKNOWN, VORBIS, OPUS, FLAC, THEORA, SPEEX, SKELETON, DAALA, VP8, KATE, CELT, PCM, DIRAC, OGM, NONE };
	struct STREAM {
		DWORD nSerial = 0;
		DWORD nLink = 0; // chain link
		ECODEC eCodec = ECODEC::NONE;
		std::string sCodec;
		DWORD nHeaders = 1; // number of header packets (decoded), (DWORD)-1: all packets
		// codec parameters
		DWORD nRate = 0; // samples per second
		DWORD nChannels = 0;
		DWORD nPreSkip = 0;
		DWORD nFpsNum = 0, nFpsDen = 0, nShift = 0, nVersion = 0;
		// state
		std::vector<BYTE> vPacket;
		QWORD nPacketSize = 0;
		std::shared_ptr<codec::CVideoStream> pVideo; // VP8: frame analysis of the data packets (CodecVideo.h)
		std::shared_ptr<codec::CAudioStream> pAudio; // Vorbis, Opus, FLAC: analysis of the audio packets (CodecAudio.h)
		QWORD nTheoraFrames = 0, nTheoraKey = 0, nTheoraRepeat = 0, nTheoraHeaderLike = 0; // Theora data packets: frames, intra frames, empty packets (repeated frame), packets with the header bit
		bool bPending = false;
		bool bSkipPartial = false; // continued data without a start, skip until the next packet starts
		bool bCapped = false;
		bool bBOS = false;
		bool bEOS = false;
		bool bHaveSeq = false;
		DWORD nLastSeq = 0;
		bool bHaveGranule = false;
		__int64 nFirstGranule = 0, nLastGranule = 0;
		// statistics
		QWORD nPages = 0, nPackets = 0, nBytes = 0, nMaxPacket = 0;
		QWORD nFirstPos = 0, nLastPos = 0;
		QWORD nCRCErrors = 0, nSeqGaps = 0, nGranuleBack = 0, nContinuedWithoutPacket = 0, nLostPackets = 0, nAfterEOS = 0, nBOSAgain = 0, nDecoded = 0;
	};

	enum class EPAGE { EP_OK, EP_NOPAGE, EP_STOP };
	EPAGE ReadPage(int hti, QWORD& nPos, bool bResync);
	void Packet(int hti, STREAM& s, const BYTE* p, DWORD n, QWORD nSize, QWORD nPagePos);
	void Identify(int hti, STREAM& s, const BYTE* p, DWORD n) const;
	void DecodeHeaderPacket(int hti, STREAM& s, const BYTE* p, DWORD n, QWORD nIndex) const;
	void DecodeVorbisIdent(int hti, STREAM& s, const BYTE* p, DWORD n) const;
	void DecodeTheoraIdent(int hti, STREAM& s, const BYTE* p, DWORD n) const;
	void DecodeSpeexHeader(int hti, STREAM& s, const BYTE* p, DWORD n) const;
	void DecodeFLACIdent(int hti, STREAM& s, const BYTE* p, DWORD n) const;
	void DecodeSkeleton(int hti, const BYTE* p, DWORD n) const;
	static void Example(std::vector<std::string>& v, const std::string& s) { if (v.size() < m_nMaxExamples) v.push_back(s); }
	static double Duration(const STREAM& s, bool& bValid);
	static std::string StreamName(const STREAM& s);
	void Statistics(int hti) const;

	bool ReadAt(QWORD nPos, void* p, DWORD n);

	std::vector<STREAM> m_vStreams;
	std::map<DWORD, size_t> m_mSerial; // serial -> index in m_vStreams (latest stream with this serial)
	DWORD m_nLink = 0;
	bool m_bLinkData = false; // non-BOS pages seen in the current link
	QWORD m_nPages = 0;
	QWORD m_nTracedPages = 0;
	QWORD m_nCRCErrors = 0, m_nLostSync = 0, m_nSkippedBytes = 0, m_nBadVersion = 0, m_nUnknownSerial = 0, m_nIgnoredPages = 0, m_nChainWithoutEOS = 0, m_nSerialReused = 0;
	std::vector<std::string> m_vCRCExamples, m_vSyncExamples, m_vSeqExamples, m_vGranuleExamples, m_vPacketExamples;
	bool m_bStopped = false;
	bool m_bTruncated = false;
	int m_htiFile = 0;

	std::vector<BYTE> m_vPage;
	std::vector<BYTE> m_vWin;
	QWORD m_nWinPos = 0;
	DWORD m_nWinLen = 0;

public:
	static constexpr DWORD m_nWindowSize = 1024 * 1024;
	static constexpr DWORD m_nMaxPacketStored = 16 * 1024 * 1024; // header packets larger than this are not decoded
	static constexpr DWORD m_nMaxStreams = 1024;
	static constexpr DWORD m_nMaxResync = 16 * 1024 * 1024;
	static constexpr DWORD m_nMaxExamples = 5;
	static constexpr DWORD m_nMaxDecodedPackets = 1000; // per stream, e.g. Skeleton
	static constexpr QWORD m_nMaxVideoFrames = 1000000; // VP8 data packets analysed per stream (up to codec::VIDEO_FRAME_FULL bytes of each)
	static constexpr DWORD m_nMaxShownStreams = 64; // header packets of untraced pages and statistics only for the first streams
};
