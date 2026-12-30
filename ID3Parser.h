#pragma once

#include "Parser.h"

class CID3Parser final : public CParser
{
public:
	explicit CID3Parser( CIOService& ioservice );
	~CID3Parser() override;

	//bool ReadFile(int hti) override;
	bool ReadChunk(int hti, QWORD nChunkSize) override; // entry with "ID3" + major version byte already consumed
	bool ReadID3v2(int hti, QWORD nMaxSize); // entry at "ID3", at most nMaxSize bytes belong to the tag

	bool ReadMoreID3v2(int hti, QWORD& nPos); // further ID3v2 tags at nPos, nPos is set behind the last one; the read position is nPos then

	QWORD GetSize() const { return m_nSize; }

	// Tags at the end of a (MP3) file: ID3v1(.1), Enhanced TAG, APEv2, Lyrics3v2, MusicMatch, MGIX
	QWORD ProbeTrailingTags(QWORD nStart, QWORD nEnd); // returns start of the trailing tag region (nEnd if none), read position is preserved
	bool ReadTrailingTags(int hti); // parses the tags found by ProbeTrailingTags()

	// helpers, also used for RIFF/AIFF chunks
	static std::string StringFromUTF8Safe(const BYTE* p, DWORD n); // invalid UTF-8 is shown as MBCS
	static std::string StringFromLatin1(const BYTE* p, DWORD n); // stops at first NUL
	void ShowMultilineText(int hti, const std::string& sLabel, const std::string& s, size_t nMaxChars) const;
	static std::string GetImageFormat(const BYTE* p, DWORD n);

protected:
	enum { MAX_TAG_SIZE = 16 * 1024 * 1024, MAX_DEPTH = 4, MAX_DUMP = 64 };
	// flag line "<name>: 0/1", set flags always shown, cleared flags from verbosity 3
	int OSNodeCreateFlag( int hti, const char* sName, bool bSet ) const { return bSet ? OSNodeCreateValue( hti, std::string( sName ) + ": 1" ) : OSNodeCreateValue( hti, 3, std::string( sName ) + ": 0" ); }

	struct TRAILINGTAG {
		enum class ETYPE { ID3V1, ID3V1EXT, APEV2, LYRICS3V2, MUSICMATCH, MGIX } eType;
		QWORD nPos;
		QWORD nSize;
	};
	std::vector<TRAILINGTAG> m_vTrailing;

	bool ParseFrames(int hti, const BYTE* p, DWORD n, int nVersion, bool bTagUnsync, int nDepth, QWORD nPos);
	void DecodeFrame(int hti, const std::string& sId, const BYTE* p, DWORD n, int nVersion, bool bTagUnsync, int nDepth, QWORD nPos);
	void DecodeTextFrame(int hti, const std::string& sId, BYTE nEncoding, const BYTE* p, DWORD n) const; // p: text after the encoding byte
	void DecodeAPIC(int hti, const BYTE* p, DWORD n, bool bV22) const;
	void DumpLimited(int hti, const BYTE* p, DWORD n) const;

	bool ReadID3v1(int hti, const TRAILINGTAG& t) const;
	bool ReadID3v1Ext(int hti, const TRAILINGTAG& t) const;
	bool ReadAPEv2(int hti, const TRAILINGTAG& t) const;
	bool ReadLyrics3v2(int hti, const TRAILINGTAG& t) const;
	bool ReadMusicMatch(int hti, const TRAILINGTAG& t) const;
	bool ReadMGIX(int hti, const TRAILINGTAG& t) const;
	QWORD ProbeMusicMatch(QWORD nStart, QWORD nEnd) const; // size of the tag that ends at nEnd, 0 if there is none
	bool PeekBytes(QWORD nPos, void* p, DWORD n) const;

	static DWORD FindTerminator(BYTE nEncoding, const BYTE* p, DWORD n);
	static DWORD TerminatorSize(BYTE nEncoding) { return (nEncoding == 1 || nEncoding == 2) ? 2u : 1u; }
	static std::string DecodeString(BYTE nEncoding, const BYTE* p, DWORD n);
	static std::string NextString(BYTE nEncoding, const BYTE* p, DWORD n, DWORD& o); // terminated string at offset o, o is advanced behind the terminator
	static std::string EncodingName(BYTE nEncoding);
	static std::string FrameName(const std::string& sId);
	static std::string MapV22Id(const std::string& sId);
	static std::string GenreName(DWORD nGenre);
	static std::string DecodeGenre(const std::string& s);
	static bool IsValidFrameId(const BYTE* p, int nLen);
	static void RemoveUnsync(const BYTE* p, DWORD n, std::vector<BYTE>& v);
	static DWORD SyncSafe(const BYTE* p) { return ((DWORD)(p[0] & 0x7f) << 21) | ((DWORD)(p[1] & 0x7f) << 14) | ((DWORD)(p[2] & 0x7f) << 7) | (DWORD)(p[3] & 0x7f); }
	static DWORD BE32(const BYTE* p) { return ((DWORD)p[0] << 24) | ((DWORD)p[1] << 16) | ((DWORD)p[2] << 8) | (DWORD)p[3]; }
	static DWORD LE32(const BYTE* p) { return ((DWORD)p[3] << 24) | ((DWORD)p[2] << 16) | ((DWORD)p[1] << 8) | (DWORD)p[0]; }

	QWORD m_nSize;
};

