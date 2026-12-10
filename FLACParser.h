#pragma once

#include "Parser.h"
#include "CodecAudio.h"

using CBitReaderMSB = codec::CBitReader; // MSB first, bounds checked (CodecCommon.h), used by the FLAC, Ogg, FLV and MXF parsers

class CFLACParser final : public CParser
{
public:
	explicit CFLACParser( CIOService& ioservice );

	static bool Probe(BYTE buffer[12]); // "fLaC"
	static bool ProbeID3(BYTE buffer[12], const std::string& sFilename); // ID3v2 tag(s) directly followed by "fLaC"
	// headerless FLAC stream starting with a frame header (confirmed by linked frames with valid CRCs),
	// or for *.flac/*.fla files also a FLAC stream ("fLaC" or frames) after up to 64 KB of leading junk
	static bool ProbeOther(BYTE buffer[12], const std::string& sFilename);

	struct STREAMINFO {
		bool bValid = false;
		DWORD nMinBlock = 0, nMaxBlock = 0, nMinFrame = 0, nMaxFrame = 0, nSampleRate = 0, nChannels = 0, nBits = 0;
		QWORD nTotalSamples = 0;
	};
	// metadata block decoders, also used for FLAC in Ogg and FLAC in (Enhanced) FLV
	void DecodeMetadataBlock(int hti, BYTE nType, const BYTE* p, DWORD n);
	void DecodeVorbisComment(int hti, const BYTE* p, DWORD n); // also used for Vorbis/Theora/Opus/Speex comment headers
	const STREAMINFO& GetStreamInfo() const { return m_StreamInfo; }
	static std::string BlockTypeName(BYTE nType);

	// small helpers shared with the Ogg and FLV parsers
	static DWORD BE16(const BYTE* p) { return ((DWORD)p[0] << 8) | p[1]; }
	static DWORD BE24(const BYTE* p) { return ((DWORD)p[0] << 16) | ((DWORD)p[1] << 8) | p[2]; }
	static DWORD BE32(const BYTE* p) { return ((DWORD)p[0] << 24) | ((DWORD)p[1] << 16) | ((DWORD)p[2] << 8) | p[3]; }
	static QWORD BE64(const BYTE* p) { return ((QWORD)BE32(p) << 32) | BE32(p + 4); }
	static DWORD LE16(const BYTE* p) { return ((DWORD)p[1] << 8) | p[0]; }
	static DWORD LE32(const BYTE* p) { return ((DWORD)p[3] << 24) | ((DWORD)p[2] << 16) | ((DWORD)p[1] << 8) | p[0]; }
	static QWORD LE64(const BYTE* p) { return ((QWORD)LE32(p + 4) << 32) | LE32(p); }
	static std::string Utf8Text(const BYTE* p, size_t n, size_t nMax); // validated UTF-8 (fallback Latin-1), control characters replaced, cut at nMax bytes
	static std::string AsciiText(const BYTE* p, size_t n); // printable ASCII, others as '.', stops at NUL
	static std::string Fixed(double f, int nDigits);
	static std::string HexBytes(const BYTE* p, size_t n);
	static std::string PictureTypeName(DWORD nType);

protected:
	bool ReadFile(int hti) override;

	using FRAMEHEADER = codec::FlacFrameHeader; // CodecAudio.h	// structural check of a frame header candidate at p (n bytes available), CRC-8 is checked as well (bCRC8Ok)
	static bool ParseFrameHeader(const BYTE* p, DWORD n, FRAMEHEADER& h);
	static std::string ChannelAssignmentName(BYTE nAssignment);
	static std::string SubframeTypeName(BYTE b);
	static bool HasFlacExtension(const std::string& sFilename);
	// searches p[0..n) for the start of a FLAC stream: "fLaC" followed by a metadata block header, or (bHeaderless) a run of
	// linked frames with valid CRC-8/CRC-16 and consecutive numbers; only offset 0 unless bAllowJunk (then up to m_nMaxJunk)
	static bool LocateStream(const BYTE* p, size_t n, bool bWholeFile, bool bAllowJunk, size_t& nStart, bool& bHeaderless);
	static bool ConfirmFrames(const BYTE* p, size_t n, size_t nStart, bool bWholeFile);

	void DecodeStreamInfo(int hti, const BYTE* p, DWORD n);
	void DecodeApplication(int hti, const BYTE* p, DWORD n) const;
	void DecodeSeekTable(int hti, const BYTE* p, DWORD n);
	void DecodeCueSheet(int hti, const BYTE* p, DWORD n) const;
	void DecodePicture(int hti, const BYTE* p, DWORD n) const;

	bool ReadMetadataBlocks(int hti, QWORD& nPos);
	bool ScanFrames(int hti, QWORD nStart, QWORD nEnd);
	void FinishFrame(int hti, QWORD nPos, QWORD nEnd, const FRAMEHEADER& h, bool bCRC16Ok, bool bLastFrame);
	void Statistics(int hti, QWORD nAudioStart, QWORD nAudioEnd);

	// buffered random access (the IO layer reads unbuffered)
	bool ReadAt(QWORD nPos, void* p, DWORD n);
	int ByteAt(QWORD nPos) { if (nPos >= m_nWinPos && nPos < m_nWinPos + m_nWinLen) return m_vWin[(size_t)(nPos - m_nWinPos)]; return ByteAtSlow(nPos); }
	int ByteAtSlow(QWORD nPos);

	struct SEEKPOINT {
		QWORD nSample;
		QWORD nOffset;
		DWORD nSamples;
	};
	struct FRAMEPOS {
		QWORD nPos;
		QWORD nFirstSample;
	};

	STREAMINFO m_StreamInfo;
	std::vector<SEEKPOINT> m_vSeekPoints;
	std::vector<FRAMEPOS> m_vFrames; // capped
	bool m_bFramesCapped = false;
	DWORD m_nMetadataBlocks = 0;
	DWORD m_nStreamInfoBlocks = 0;
	DWORD m_nSeekTableBlocks = 0;
	DWORD m_nVorbisCommentBlocks = 0;
	std::string m_sVendor;

	// frame statistics
	QWORD m_nFrames = 0;
	QWORD m_nTracedFrames = 0;
	QWORD m_nSamples = 0;
	DWORD m_nMinBlock = 0xffffffff, m_nMaxBlock = 0, m_nMinBlockNotLast = 0xffffffff;
	QWORD m_nMinFrameSize = (QWORD)-1, m_nMaxFrameSize = 0;
	QWORD m_nCRC16Errors = 0;
	QWORD m_nNumberErrors = 0;
	QWORD m_nResyncs = 0;
	QWORD m_nRateMismatch = 0, m_nChannelMismatch = 0, m_nBitsMismatch = 0, m_nStrategyChanges = 0;
	QWORD m_nNextNumber = 0;
	bool m_bHaveNext = false;
	bool m_bFirstVariable = false;
	bool m_bStopped = false;
	QWORD m_nFirstFrame = (QWORD)-1;
	std::vector<std::string> m_vExamples; // first problems found while scanning untraced frames
	// stream parameter changes: a frame parameter different from STREAMINFO is a change (warning) if the first frame
	// matched STREAMINFO for this parameter, otherwise STREAMINFO is wrong (error)
	bool m_bFirstRateOk = true, m_bFirstChannelsOk = true, m_bFirstBitsOk = true;
	QWORD m_nRateChanges = 0, m_nChannelChanges = 0, m_nBitsChanges = 0;
	double m_fDuration = 0.0, m_fPcmBits = 0.0; // sum over the frames, with the parameters of each frame
	bool m_bDurationKnown = true, m_bPcmKnown = true;
	QWORD m_nParamEvents = 0; // frames whose sample rate/channels/bits differ from the previous frame
	DWORD m_nPrevRate = 0, m_nPrevChannels = 0, m_nPrevBits = 0;
	bool m_bHeaderless = false; // no "fLaC" and no STREAMINFO, parameters from the frame headers
	FRAMEHEADER m_FirstHeader;

	std::vector<BYTE> m_vWin;
	QWORD m_nWinPos = 0;
	DWORD m_nWinLen = 0;

public:
	static constexpr DWORD m_nWindowSize = 1024 * 1024;
	static constexpr DWORD m_nMaxFramesTracked = 1000000;
	static constexpr DWORD m_nMaxComments = 100000;
	static constexpr DWORD m_nMaxShown = 20;
	static constexpr DWORD m_nMaxExamples = 5;
	static constexpr DWORD m_nMaxMetadataBlocks = 100000;
	static constexpr DWORD m_nMaxShownBlocks = 100;
	static constexpr DWORD m_nProbeSize = 4 * 1024 * 1024; // bytes read to locate a stream without "fLaC" at the start
	static constexpr DWORD m_nMaxJunk = 64 * 1024; // leading junk accepted before a FLAC stream (*.flac/*.fla only)
	static constexpr DWORD m_nMaxProbeFrame = 2 * 1024 * 1024; // largest frame length assumed while confirming frames
};
