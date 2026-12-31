#include "helper.h"
#include "ID3Parser.h"

#if (defined(_WIN32) || defined(_WIN64)) && defined(_DEBUG)
#include "new.h"
#ifdef _CONSOLE
//#define new _NEW_CRT
#else
#define new DEBUG_NEW
#endif
#endif

// ID3v2: https://id3.org/id3v2.4.0-structure, https://id3.org/id3v2.4.0-frames, https://id3.org/id3v2.3.0, https://id3.org/id3v2-00 (v2.2)
// ID3v1: https://id3.org/ID3v1, APEv2: https://wiki.hydrogenaud.io/index.php?title=APEv2_specification, Lyrics3v2: https://id3.org/Lyrics3v2

// replaces line breaks and other control characters for single line output
static std::string OneLine(const std::string& s)
{
	std::string r = s;
	for (size_t i = 0; i < r.size(); ++i) {
		if ((unsigned)r[i] < 0x20u)
			r[i] = ' ';
	}
	return r;
}

static bool IsDigits(const BYTE* p, DWORD n)
{
	for (DWORD i = 0; i < n; ++i) {
		if (p[i] < '0' || p[i] > '9')
			return false;
	}
	return n > 0;
}

static DWORD DigitsToNumber(const BYTE* p, DWORD n)
{
	DWORD r = 0;
	for (DWORD i = 0; i < n; ++i)
		r = r * 10u + (DWORD)(p[i] - '0');
	return r;
}

static std::string MillisecondsToString(DWORD n)
{
	std::stringstream s;
	s.fill('0');
	s << n / 3600000u << ":" << std::setw(2) << (n / 60000u) % 60u << ":" << std::setw(2) << (n / 1000u) % 60u << "." << std::setw(3) << n % 1000u;
	return s.str();
}

CID3Parser::CID3Parser( CIOService& ioservice ) : CParser( ioservice )
{
	m_nSize = 0;
}

CID3Parser::~CID3Parser()
{
}

bool CID3Parser::ReadChunk(int hti, QWORD nChunkSize)
{
	// entry with 4 bytes ("ID3" + major version) already consumed
	if (GetReadPos() < 4 || !ReadSeek(-4))
		return false;
	QWORD nMax = GetReadFileSize() - std::min<QWORD>(GetReadFileSize(), GetReadPos());
	if (nChunkSize != (QWORD)-1 && nChunkSize < nMax)
		nMax = nChunkSize;
	return ReadID3v2(hti, nMax);
}

bool CID3Parser::ReadID3v2(int hti, QWORD nMaxSize)
{
	const QWORD nStart = GetReadPos();
	m_nSize = 0;
	if (nMaxSize < 10) {
		int htitmp = OSNodeCreate(hti, nStart, "ID3-Tag", "'ID3 '", nMaxSize);
		OSNodeCreateAlert(htitmp, CIOService::EPRIORITY::EP_ERROR, "Too small for an ID3v2 header");
		m_nSize = nMaxSize;
		return nMaxSize == 0 || ReadSeekFwdDump(nMaxSize, htitmp);
	}
	BYTE h[10];
	if (!ReadBytes(h, sizeof(h), hti))
		return false;
	const int nVersionMajor = h[3];
	const int nVersionMinor = h[4];
	const BYTE flags = h[5];
	DWORD nTagSize = SyncSafe(h + 6);
	bool bFooter = (nVersionMajor >= 4 && (flags & 0x10) != 0);
	if (nTagSize > nMaxSize - 10) {
		nTagSize = (DWORD)std::min<QWORD>(nMaxSize - 10, 0xFFFFFFF0u);
		bFooter = false;
	} else if (bFooter && nTagSize + 10ull > nMaxSize - 10)
		bFooter = false;
	const DWORD nDeclared = SyncSafe(h + 6);
	m_nSize = 10ull + nTagSize + (bFooter ? 10u : 0u);
	int htitmp = OSNodeCreate(hti, nStart, "ID3-Tag", "'ID3 '", m_nSize);
	if (h[0] != 'I' || h[1] != 'D' || h[2] != '3') {
		OSNodeCreateAlert(htitmp, CIOService::EPRIORITY::EP_ERROR, "No ID3v2 header found");
		DumpBytes(h, sizeof(h), htitmp);
		m_nSize = nMaxSize;
		return ReadSeekFwdDump(nMaxSize - 10, htitmp);
	}
	OSNodeCreateValue(htitmp, "Id3 Version 2." + ToString(nVersionMajor) + "." + ToString(nVersionMinor));
	OSNodeCreateFlag(htitmp, "Flag Unsynchronisation", (flags & 0x80) != 0);
	if (nVersionMajor == 2)
		OSNodeCreateFlag(htitmp, "Flag Compression", (flags & 0x40) != 0);
	else {
		OSNodeCreateFlag(htitmp, "Flag Extended header", (flags & 0x40) != 0);
		OSNodeCreateFlag(htitmp, "Flag Experimental indicator", (flags & 0x20) != 0);
		if (nVersionMajor >= 4)
			OSNodeCreateFlag(htitmp, "Flag Footer present", (flags & 0x10) != 0);
	}
	if ((flags & (nVersionMajor == 2 ? 0x3f : (nVersionMajor == 3 ? 0x1f : 0x0f))) != 0)
		OSNodeCreateAlert(htitmp, CIOService::EPRIORITY::EP_WARNING, "Undefined header flags set: " + HexNumber(flags));
	if (((h[6] | h[7] | h[8] | h[9]) & 0x80) != 0)
		OSNodeCreateAlert(htitmp, CIOService::EPRIORITY::EP_WARNING, "Tag size is not a valid syncsafe integer");
	OSNodeCreateValue(htitmp, 3, "Tag size: " + ToString(nDeclared) + " (excl. header" + (bFooter ? " and footer)" : ")"));
	if (nDeclared != nTagSize)
		OSNodeCreateAlert(htitmp, CIOService::EPRIORITY::EP_ERROR, "Tag size " + ToString(nDeclared) + " exceeds available data, truncated to " + ToString(nTagSize));
	if (nVersionMajor < 2 || nVersionMajor > 4 || nVersionMinor == 0xff) {
		OSNodeCreateAlert(htitmp, CIOService::EPRIORITY::EP_WARNING, "ID3v2." + ToString(nVersionMajor) + " not supported, skipped");
		return m_nSize == 10 || ReadSeekFwdDump(m_nSize - 10, htitmp);
	}
	if (nTagSize > MAX_TAG_SIZE) {
		OSNodeCreateAlert(htitmp, CIOService::EPRIORITY::EP_WARNING, "Tag larger than " + ToString((DWORD)MAX_TAG_SIZE) + " bytes, frames not parsed");
		return ReadSeekFwdDump(m_nSize - 10, htitmp);
	}
	std::vector<BYTE> v(nTagSize + 1u); // +1: never empty
	if (nTagSize > 0 && !ReadBytes(v.data(), nTagSize, htitmp))
		return false;
	const BYTE* p = v.data();
	DWORD n = nTagSize;
	const bool bUnsync = (flags & 0x80) != 0;
	std::vector<BYTE> vu;
	if (bUnsync && nVersionMajor < 4) { // v2.2/v2.3: unsynchronisation applies to the whole tag (after the header)
		RemoveUnsync(p, n, vu);
		OSNodeCreateValue(htitmp, 3, "Unsynchronisation removed: " + ToString(n) + " -> " + ToString(vu.size()) + " bytes");
		vu.push_back(0); // never empty
		p = vu.data();
		n = (DWORD)vu.size() - 1u;
	}
	if (nVersionMajor == 2 && (flags & 0x40) != 0) {
		OSNodeCreateAlert(htitmp, CIOService::EPRIORITY::EP_WARNING, "Compressed ID3v2.2 tag, not decoded");
		DumpLimited(htitmp, p, n);
	} else {
		DWORD off = 0;
		if (nVersionMajor >= 3 && (flags & 0x40) != 0) { // Extended header
			if (nVersionMajor == 3) { // size excl. size field: flags(2), padding size(4), [CRC(4)]
				const DWORD ehs = (n >= 4 ? BE32(p) : 0);
				if (n < 4 || ehs > n - 4u || ehs < 6u) {
					OSNodeCreateAlert(htitmp, CIOService::EPRIORITY::EP_ERROR, "Invalid extended header size " + ToString(ehs));
					off = n;
				} else {
					int htitmpeh = OSNodeCreate(htitmp, nStart + 10u, "Extended header", "", ehs + 4u);
					const WORD ef = (WORD)((p[4] << 8) | p[5]);
					OSNodeCreateFlag(htitmpeh, "Flag CRC data present", (ef & 0x8000) != 0);
					OSNodeCreateValue(htitmpeh, "Padding size: " + ToString(BE32(p + 6)));
					if ((ef & 0x8000) != 0) {
						if (ehs >= 10u)
							OSNodeCreateValue(htitmpeh, "CRC: " + HexNumber(BE32(p + 10)));
						else
							OSNodeCreateAlert(htitmpeh, CIOService::EPRIORITY::EP_ERROR, "CRC data missing");
					}
					off = 4u + ehs;
				}
			} else { // v2.4: syncsafe size incl. size field, flag byte count, flags, flag data
				const DWORD ehs = (n >= 6 ? SyncSafe(p) : 0);
				if (n < 6 || ehs < 6u || ehs > n) {
					OSNodeCreateAlert(htitmp, CIOService::EPRIORITY::EP_ERROR, "Invalid extended header size " + ToString(ehs));
					off = n;
				} else {
					int htitmpeh = OSNodeCreate(htitmp, nStart + 10u, "Extended header", "", ehs);
					const BYTE nFlagBytes = p[4];
					const BYTE ef = p[5];
					OSNodeCreateValue(htitmpeh, 3, "Flag bytes: " + ToString(nFlagBytes));
					OSNodeCreateFlag(htitmpeh, "Flag Tag is an update", (ef & 0x40) != 0);
					OSNodeCreateFlag(htitmpeh, "Flag CRC data present", (ef & 0x20) != 0);
					OSNodeCreateFlag(htitmpeh, "Flag Tag restrictions", (ef & 0x10) != 0);
					DWORD o = 5u + nFlagBytes;
					static constexpr BYTE bits[3] = { 0x40, 0x20, 0x10 };
					for (int i = 0; i < 3; ++i) {
						if ((ef & bits[i]) == 0)
							continue;
						if (o >= ehs || p[o] > ehs - o - 1u) {
							OSNodeCreateAlert(htitmpeh, CIOService::EPRIORITY::EP_ERROR, "Extended header flag data missing");
							break;
						}
						const BYTE l = p[o];
						if (bits[i] == 0x20 && l == 5) {
							const QWORD crc = ((QWORD)(p[o + 1] & 0x7f) << 28) | SyncSafe(p + o + 2);
							OSNodeCreateValue(htitmpeh, "CRC: " + HexNumber(crc));
						} else if (bits[i] == 0x10 && l == 1) {
							const BYTE r = p[o + 1];
							static constexpr const char* sTagSize[4] = { "max 128 frames/1 MB", "max 64 frames/128 KB", "max 32 frames/40 KB", "max 32 frames/4 KB" };
							OSNodeCreateValue(htitmpeh, "Restrictions: " + HexNumber(r) + " (" + ToString(sTagSize[r >> 6]) + ", text encoding " + ((r & 0x20) ? "ISO-8859-1/UTF-8" : "any") + ")");
						} else if (l > 0)
							DumpBytes(p + o + 1, l, htitmpeh);
						o += 1u + l;
					}
					off = ehs;
				}
			}
		}
		ParseFrames(htitmp, p + off, n - off, nVersionMajor, bUnsync, 0, nStart + 10u + off);
	}
	if (bFooter) {
		BYTE f[10];
		if (!ReadBytes(f, sizeof(f), htitmp))
			return false;
		int htitmpf = OSNodeCreate(htitmp, nStart + 10u + nTagSize, "Footer", "'3DI'", 10);
		if (f[0] != '3' || f[1] != 'D' || f[2] != 'I' || memcmp(f + 3, h + 3, 7) != 0)
			OSNodeCreateAlert(htitmpf, CIOService::EPRIORITY::EP_WARNING, "Footer does not match header");
	}
	return true;
}

bool CID3Parser::ParseFrames(int hti, const BYTE* p, DWORD n, int nVersion, bool bTagUnsync, int nDepth, QWORD nPos)
{
	const DWORD nHdr = (nVersion == 2 ? 6u : 10u);
	const int nIdLen = (nVersion == 2 ? 3 : 4);
	DWORD off = 0;
	while (n - off >= nHdr) {
		const BYTE* f = p + off;
		if (f[0] == 0)
			break; // padding
		if (!IsValidFrameId(f, nIdLen)) {
			int htitmp = OSNodeCreate(hti, nPos + off, "Invalid Frame", "", n - off);
			OSNodeCreateAlert(htitmp, CIOService::EPRIORITY::EP_ERROR, "Invalid frame ID, rest of tag skipped");
			DumpLimited(htitmp, f, n - off);
			return false;
		}
		const std::string sId(reinterpret_cast<const char*>(f), (size_t)nIdLen);
		const DWORD nAvail = n - off - nHdr;
		DWORD nSize;
		bool bNotSyncSafe = false;
		if (nVersion == 2)
			nSize = ((DWORD)f[3] << 16) | ((DWORD)f[4] << 8) | (DWORD)f[5];
		else if (nVersion == 3)
			nSize = BE32(f + 4);
		else {
			nSize = SyncSafe(f + 4);
			const DWORD nRaw = BE32(f + 4);
			auto IsNextOk = [&](DWORD s) -> bool {
				if (s > nAvail)
					return false;
				const DWORD o = off + nHdr + s;
				return o == n || p[o] == 0 || (n - o >= nHdr && IsValidFrameId(p + o, nIdLen));
			};
			if (((f[4] | f[5] | f[6] | f[7]) & 0x80) != 0) {
				nSize = nRaw;
				bNotSyncSafe = true;
			} else if (nRaw != nSize && !IsNextOk(nSize) && IsNextOk(nRaw)) { // some writers store plain integers in v2.4
				nSize = nRaw;
				bNotSyncSafe = true;
			}
		}
		BYTE flag1 = 0, flag2 = 0;
		if (nVersion >= 3) {
			flag1 = f[8];
			flag2 = f[9];
		}
		const DWORD nData = std::min<DWORD>(nSize, nAvail);
		const std::string sId4 = (nVersion == 2 ? MapV22Id(sId) : sId);
		int htitmp = OSNodeCreate(hti, nPos + off, FrameName(sId4), "'" + ToStringFromLatin1(sId.c_str(), sId.length()) + "'", (QWORD)nSize + nHdr);
		if (bNotSyncSafe)
			OSNodeCreateAlert(htitmp, CIOService::EPRIORITY::EP_WARNING, "Frame size is not syncsafe, used as plain integer");
		if (nSize > nAvail)
			OSNodeCreateAlert(htitmp, CIOService::EPRIORITY::EP_ERROR, "Frame size exceeds tag size, truncated to " + ToString(nAvail));
		bool bCompressed = false, bEncrypted = false, bGrouping = false, bUnsync = false, bDLI = false;
		if (nVersion == 3) { // %abc00000 %ijk00000
			OSNodeCreateFlag(htitmp, "Flag Tag alter preservation", (flag1 & 0x80) != 0);
			OSNodeCreateFlag(htitmp, "Flag File alter preservation", (flag1 & 0x40) != 0);
			OSNodeCreateFlag(htitmp, "Flag Read only", (flag1 & 0x20) != 0);
			bCompressed = (flag2 & 0x80) != 0;
			bEncrypted = (flag2 & 0x40) != 0;
			bGrouping = (flag2 & 0x20) != 0;
			OSNodeCreateFlag(htitmp, "Flag Compression", bCompressed);
			OSNodeCreateFlag(htitmp, "Flag Encryption", bEncrypted);
			OSNodeCreateFlag(htitmp, "Flag Grouping identity", bGrouping);
			if ((flag1 & 0x1f) != 0 || (flag2 & 0x1f) != 0)
				OSNodeCreateAlert(htitmp, CIOService::EPRIORITY::EP_WARNING, "Undefined frame flags set");
		} else if (nVersion == 4) { // %0abc0000 %0h00kmnp
			OSNodeCreateFlag(htitmp, "Flag Tag alter preservation", (flag1 & 0x40) != 0);
			OSNodeCreateFlag(htitmp, "Flag File alter preservation", (flag1 & 0x20) != 0);
			OSNodeCreateFlag(htitmp, "Flag Read only", (flag1 & 0x10) != 0);
			bGrouping = (flag2 & 0x40) != 0;
			bCompressed = (flag2 & 0x08) != 0;
			bEncrypted = (flag2 & 0x04) != 0;
			bUnsync = (flag2 & 0x02) != 0;
			bDLI = (flag2 & 0x01) != 0;
			OSNodeCreateFlag(htitmp, "Flag Grouping identity", bGrouping);
			OSNodeCreateFlag(htitmp, "Flag Compression", bCompressed);
			OSNodeCreateFlag(htitmp, "Flag Encryption", bEncrypted);
			OSNodeCreateFlag(htitmp, "Flag Unsynchronisation", bUnsync);
			OSNodeCreateFlag(htitmp, "Flag Data length indicator", bDLI);
			if ((flag1 & 0x8f) != 0 || (flag2 & 0xb0) != 0)
				OSNodeCreateAlert(htitmp, CIOService::EPRIORITY::EP_WARNING, "Undefined frame flags set");
			bUnsync = bUnsync || bTagUnsync;
		}
		const BYTE* d = f + nHdr;
		DWORD nd = nData;
		DWORD nDLI = 0;
		bool bMissing = false;
		if (nVersion == 3) { // additional bytes in the order of the flags: decompressed size, encryption method, group id
			if (bCompressed) {
				if (nd < 4) bMissing = true; else { OSNodeCreateValue(htitmp, "Decompressed size: " + ToString(BE32(d))); d += 4; nd -= 4; }
			}
			if (bEncrypted && !bMissing) {
				if (nd < 1) bMissing = true; else { OSNodeCreateValue(htitmp, "Encryption method: " + ToString(d[0])); ++d; --nd; }
			}
			if (bGrouping && !bMissing) {
				if (nd < 1) bMissing = true; else { OSNodeCreateValue(htitmp, "Group identifier: " + ToString(d[0])); ++d; --nd; }
			}
		} else if (nVersion == 4) { // grouping id, encryption method, data length indicator
			if (bGrouping) {
				if (nd < 1) bMissing = true; else { OSNodeCreateValue(htitmp, "Group identifier: " + ToString(d[0])); ++d; --nd; }
			}
			if (bEncrypted && !bMissing) {
				if (nd < 1) bMissing = true; else { OSNodeCreateValue(htitmp, "Encryption method: " + ToString(d[0])); ++d; --nd; }
			}
			if (bDLI && !bMissing) {
				if (nd < 4) bMissing = true; else { nDLI = SyncSafe(d); OSNodeCreateValue(htitmp, "Data length indicator: " + ToString(nDLI)); d += 4; nd -= 4; }
			}
		}
		if (bMissing) {
			OSNodeCreateAlert(htitmp, CIOService::EPRIORITY::EP_ERROR, "Frame too small for the additional header data");
			nd = 0;
		}
		std::vector<BYTE> vu;
		if (bUnsync && nd > 0) {
			RemoveUnsync(d, nd, vu);
			if (vu.size() != nd)
				OSNodeCreateValue(htitmp, 3, "Unsynchronisation removed: " + ToString(nd) + " -> " + ToString(vu.size()) + " bytes");
			vu.push_back(0); // never empty
			d = vu.data();
			nd = (DWORD)vu.size() - 1u;
		}
		if (bDLI && !bCompressed && !bEncrypted && nDLI != nd)
			OSNodeCreateAlert(htitmp, CIOService::EPRIORITY::EP_WARNING, "Data length indicator differs from frame data size " + ToString(nd));
		if (bCompressed || bEncrypted) {
			OSNodeCreateValue(htitmp, bEncrypted ? "Encrypted, not decoded" : "Compressed (zlib), not decoded");
			DumpLimited(htitmp, d, nd);
		} else if (!bMissing)
			DecodeFrame(htitmp, sId4, d, nd, nVersion, bTagUnsync, nDepth, nPos + off + nHdr);
		off += nHdr + nData;
	}
	if (off < n) {
		const DWORD nPad = n - off;
		bool bZero = true;
		for (DWORD i = off; i < n && bZero; ++i)
			bZero = (p[i] == 0);
		int htitmp = OSNodeCreate(hti, nPos + off, "Padding", "", nPad);
		if (!bZero) {
			OSNodeCreateAlert(htitmp, CIOService::EPRIORITY::EP_WARNING, "Padding contains non-zero bytes");
			DumpLimited(htitmp, p + off, nPad);
		}
	}
	return true;
}

void CID3Parser::DecodeFrame(int hti, const std::string& sId, const BYTE* p, DWORD n, int nVersion, bool bTagUnsync, int nDepth, QWORD nPos)
{
	if (n == 0) {
		OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_WARNING, "Empty frame");
		return;
	}
	const size_t nMaxText = (Settings.nVerbosity >= 4 ? (size_t)-1 : 2000);
	DWORD o = 0;
	if (sId == "TXXX" || sId == "WXXX") {
		const BYTE enc = p[0];
		OSNodeCreateValue(hti, "Encoding: " + EncodingName(enc));
		o = 1;
		OSNodeCreateValue(hti, "Description: " + OneLine(NextString(enc, p, n, o)));
		if (sId == "TXXX")
			DecodeTextFrame(hti, sId, enc, p + o, n - o);
		else
			OSNodeCreateValue(hti, "URL: " + OneLine(StringFromLatin1(p + o, n - o)));
	} else if (sId[0] == 'T') {
		const BYTE enc = p[0];
		OSNodeCreateValue(hti, "Encoding: " + EncodingName(enc));
		DecodeTextFrame(hti, sId, enc, p + 1, n - 1);
	} else if (sId[0] == 'W') {
		OSNodeCreateValue(hti, "URL: " + OneLine(StringFromLatin1(p, n)));
	} else if (sId == "COMM" || sId == "USLT") {
		const BYTE enc = p[0];
		OSNodeCreateValue(hti, "Encoding: " + EncodingName(enc));
		if (n < 4) {
			OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_ERROR, "Frame too small");
			return;
		}
		OSNodeCreateValue(hti, "Language: " + OneLine(StringFromLatin1(p + 1, 3)));
		o = 4;
		OSNodeCreateValue(hti, "Description: " + OneLine(NextString(enc, p, n, o)));
		ShowMultilineText(hti, "Text", DecodeString(enc, p + o, n - o), nMaxText);
	} else if (sId == "APIC") {
		DecodeAPIC(hti, p, n, nVersion == 2);
	} else if (sId == "PRIV") {
		OSNodeCreateValue(hti, "Owner: " + OneLine(NextString(0, p, n, o)));
		OSNodeCreateValue(hti, "Data: " + ToString(n - o) + " bytes");
		DumpLimited(hti, p + o, n - o);
	} else if (sId == "UFID") {
		OSNodeCreateValue(hti, "Owner: " + OneLine(NextString(0, p, n, o)));
		OSNodeCreateValue(hti, "Identifier: " + ToString(n - o) + " bytes");
		if (n - o > 64)
			OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_WARNING, "Identifier longer than 64 bytes");
		DumpLimited(hti, p + o, n - o);
	} else if (sId == "GEOB") {
		const BYTE enc = p[0];
		OSNodeCreateValue(hti, "Encoding: " + EncodingName(enc));
		o = 1;
		OSNodeCreateValue(hti, "MIME type: " + OneLine(NextString(0, p, n, o)));
		OSNodeCreateValue(hti, "Filename: " + OneLine(NextString(enc, p, n, o)));
		OSNodeCreateValue(hti, "Description: " + OneLine(NextString(enc, p, n, o)));
		OSNodeCreateValue(hti, "Object: " + ToString(n - o) + " bytes" + (n > o ? " (" + GetImageFormat(p + o, n - o) + ")" : ""));
		if (Settings.nVerbosity > 3)
			DumpLimited(hti, p + o, n - o);
	} else if (sId == "POPM") {
		OSNodeCreateValue(hti, "Email: " + OneLine(NextString(0, p, n, o)));
		if (o < n) {
			OSNodeCreateValue(hti, "Rating: " + ToString(p[o]) + " (1..255, 0 = unknown)");
			++o;
		} else
			OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_ERROR, "Rating missing");
		if (n - o > 8) {
			OSNodeCreateValue(hti, "Counter: " + ToString(n - o) + " bytes");
			DumpLimited(hti, p + o, n - o);
		} else if (n > o) {
			QWORD c = 0;
			for (DWORD i = o; i < n; ++i)
				c = (c << 8) | p[i];
			OSNodeCreateValue(hti, "Counter: " + ToString(c));
		}
	} else if (sId == "PCNT") {
		if (n < 4)
			OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_WARNING, "Counter shorter than 4 bytes");
		if (n > 8) {
			OSNodeCreateValue(hti, "Counter: " + ToString(n) + " bytes");
			DumpLimited(hti, p, n);
		} else {
			QWORD c = 0;
			for (DWORD i = 0; i < n; ++i)
				c = (c << 8) | p[i];
			OSNodeCreateValue(hti, "Counter: " + ToString(c));
		}
	} else if (sId == "CHAP" || sId == "CTOC") {
		OSNodeCreateValue(hti, "Element ID: " + OneLine(NextString(0, p, n, o)));
		if (sId == "CHAP") {
			if (n - o < 16) {
				OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_ERROR, "Frame too small");
				return;
			}
			const DWORD nStartTime = BE32(p + o), nEndTime = BE32(p + o + 4), nStartOffset = BE32(p + o + 8), nEndOffset = BE32(p + o + 12);
			OSNodeCreateValue(hti, "Start time: " + ToString(nStartTime) + " ms (" + MillisecondsToString(nStartTime) + ")");
			OSNodeCreateValue(hti, "End time: " + ToString(nEndTime) + " ms (" + MillisecondsToString(nEndTime) + ")");
			if (nEndTime < nStartTime)
				OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_WARNING, "End time before start time");
			OSNodeCreateValue(hti, "Start offset: " + (nStartOffset == 0xFFFFFFFF ? "not used" : ToString(nStartOffset)));
			OSNodeCreateValue(hti, "End offset: " + (nEndOffset == 0xFFFFFFFF ? "not used" : ToString(nEndOffset)));
			o += 16;
		} else {
			if (n - o < 2) {
				OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_ERROR, "Frame too small");
				return;
			}
			const BYTE nFlags = p[o];
			const BYTE nCount = p[o + 1];
			OSNodeCreateValue(hti, "Flags: " + HexNumber(nFlags));
			OSNodeCreateFlag(hti, "Flag Top-level", (nFlags & 0x02) != 0);
			OSNodeCreateFlag(hti, "Flag Ordered", (nFlags & 0x01) != 0);
			OSNodeCreateValue(hti, "Entry count: " + ToString(nCount));
			o += 2;
			for (DWORD i = 0; i < nCount; ++i) {
				if (o >= n) {
					OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_ERROR, "Entry count exceeds frame size");
					break;
				}
				OSNodeCreateValue(hti, "Child element ID[" + ToString(i) + "]: " + OneLine(NextString(0, p, n, o)));
			}
		}
		if (o < n) {
			if (nDepth >= MAX_DEPTH) {
				OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_WARNING, "Embedded frames nested too deep, not parsed");
				DumpLimited(hti, p + o, n - o);
			} else {
				int htitmp = OSNodeCreate(hti, nPos + o, "Embedded Frames", "", n - o);
				ParseFrames(htitmp, p + o, n - o, nVersion, bTagUnsync, nDepth + 1, nPos + o);
			}
		}
	} else
		DumpLimited(hti, p, n);
}

void CID3Parser::DecodeTextFrame(int hti, const std::string& sId, BYTE enc, const BYTE* p, DWORD n) const
{
	if (enc > 3) {
		OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_ERROR, "Unknown text encoding");
		DumpLimited(hti, p, n);
		return;
	}
	std::vector<std::string> vs;
	DWORD o = 0;
	while (o < n) {
		const DWORD t = FindTerminator(enc, p + o, n - o);
		vs.push_back(DecodeString(enc, p + o, t));
		o += t;
		if (o >= n)
			break;
		o += std::min<DWORD>(TerminatorSize(enc), n - o);
	}
	while (vs.size() > 1 && vs.back().empty()) // terminating NUL(s)
		vs.pop_back();
	if (vs.empty())
		vs.push_back(std::string());
	const size_t nMaxValues = (Settings.nVerbosity >= 4 ? (size_t)-1 : 100);
	const std::string sLabel = (sId == "TXXX" ? "Value" : "Text");
	for (size_t i = 0; i < vs.size(); ++i) {
		if (i >= nMaxValues) {
			OSNodeCreateValue(hti, "... (" + ToString(vs.size() - i) + " more values)");
			break;
		}
		std::string s = sLabel + (vs.size() > 1 ? "[" + ToString(i) + "]: " : ": ") + OneLine(vs[i]);
		if (sId == "TCON") {
			const std::string g = DecodeGenre(vs[i]);
			if (!g.empty() && g != vs[i])
				s += " (Genre: " + g + ")";
		}
		OSNodeCreateValue(hti, s);
	}
}

void CID3Parser::DecodeAPIC(int hti, const BYTE* p, DWORD n, bool bV22) const
{
	static constexpr const char* sTypes[21] = { "Other", "32x32 pixels file icon (PNG only)", "Other file icon", "Cover (front)", "Cover (back)", "Leaflet page",
		"Media (e.g. label side of CD)", "Lead artist/lead performer/soloist", "Artist/performer", "Conductor", "Band/Orchestra", "Composer",
		"Lyricist/text writer", "Recording Location", "During recording", "During performance", "Movie/video screen capture",
		"A bright coloured fish", "Illustration", "Band/artist logotype", "Publisher/Studio logotype" };
	const BYTE enc = p[0];
	OSNodeCreateValue(hti, "Encoding: " + EncodingName(enc));
	DWORD o = 1;
	if (bV22) {
		if (n < 5) {
			OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_ERROR, "Frame too small");
			return;
		}
		OSNodeCreateValue(hti, "Image format: " + OneLine(StringFromLatin1(p + 1, 3)));
		o = 4;
	} else
		OSNodeCreateValue(hti, "MIME type: " + OneLine(NextString(0, p, n, o)));
	if (o >= n) {
		OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_ERROR, "Picture type missing");
		return;
	}
	const BYTE t = p[o++];
	OSNodeCreateValue(hti, "Picture type: " + ToString(t) + " (" + (t < 21 ? ToString(sTypes[t]) : std::string("undefined")) + ")");
	OSNodeCreateValue(hti, "Description: " + OneLine(NextString(enc, p, n, o)));
	OSNodeCreateValue(hti, "Image data: " + ToString(n - o) + " bytes" + (n > o ? " (" + GetImageFormat(p + o, n - o) + ")" : ""));
	if (Settings.nVerbosity > 3)
		DumpLimited(hti, p + o, n - o);
}

void CID3Parser::DumpLimited(int hti, const BYTE* p, DWORD n) const
{
	if (n > 0)
		DumpBytes(p, std::min<DWORD>(n, Settings.nDumpJunkCount), hti);
}

void CID3Parser::ShowMultilineText(int hti, const std::string& sLabel, const std::string& s, size_t nMaxChars) const
{
	const size_t nChars = TextLength(s);
	const bool bTruncated = nChars > nMaxChars;
	const std::string t = (bTruncated ? TextLeft(s, nMaxChars) : s);
	if (t.find('\n') == std::string::npos && t.find('\r') == std::string::npos)
		hti = OSNodeCreateValue(hti, sLabel + ": " + OneLine(t));
	else {
		hti = OSNodeCreateValue(hti, sLabel + ":");
		size_t b = 0;
		while (b < t.size()) {
			size_t e = t.find_first_of("\r\n", b);
			if (e == std::string::npos)
				e = t.size();
			const std::string sLine = t.substr(b, e - b);
			if (sLine.find_first_not_of(" \t") != std::string::npos)
				OSNodeCreateValue(hti, OneLine(sLine));
			if (e < t.size() && t[e] == '\r' && e + 1 < t.size() && t[e + 1] == '\n')
				++e;
			b = e + 1;
		}
	}
	if (bTruncated)
		OSNodeCreateValue(hti, "... (" + ToString(nChars - nMaxChars) + " more characters, use -v4 to show all)");
}

/*static*/ std::string CID3Parser::GetImageFormat(const BYTE* p, DWORD n)
{
	if (n >= 3 && p[0] == 0xFF && p[1] == 0xD8 && p[2] == 0xFF)
		return "JPEG";
	if (n >= 8 && memcmp(p, "\x89PNG\r\n\x1a\n", 8) == 0)
		return "PNG";
	if (n >= 6 && (memcmp(p, "GIF87a", 6) == 0 || memcmp(p, "GIF89a", 6) == 0))
		return "GIF";
	if (n >= 2 && p[0] == 'B' && p[1] == 'M')
		return "BMP";
	if (n >= 12 && memcmp(p, "RIFF", 4) == 0 && memcmp(p + 8, "WEBP", 4) == 0)
		return "WebP";
	if (n >= 4 && (memcmp(p, "II*\0", 4) == 0 || memcmp(p, "MM\0*", 4) == 0))
		return "TIFF";
	return "unknown format";
}

/*static*/ DWORD CID3Parser::FindTerminator(BYTE nEncoding, const BYTE* p, DWORD n)
{
	if (TerminatorSize(nEncoding) == 2) {
		for (DWORD i = 0; i + 1u < n; i += 2u) {
			if (p[i] == 0 && p[i + 1u] == 0)
				return i;
		}
		return n;
	}
	const void* z = memchr(p, 0, n);
	return (z ? (DWORD)(static_cast<const BYTE*>(z) - p) : n);
}

std::string CID3Parser::NextString(BYTE nEncoding, const BYTE* p, DWORD n, DWORD& o)
{
	if (o >= n)
		return std::string();
	const DWORD t = FindTerminator(nEncoding, p + o, n - o);
	const std::string s = DecodeString(nEncoding, p + o, t);
	o += t;
	o += std::min<DWORD>(TerminatorSize(nEncoding), n - o);
	return s;
}

/*static*/ std::string CID3Parser::DecodeString(BYTE nEncoding, const BYTE* p, DWORD n)
{
	switch (nEncoding) {
	case 0: // ISO-8859-1
		return StringFromLatin1(p, n);
	case 1: // UTF-16 with BOM
	case 2: { // UTF-16BE without BOM
		bool bBigEndian = (nEncoding == 2);
		if (n >= 2 && p[0] == 0xFF && p[1] == 0xFE) {
			bBigEndian = false;
			p += 2;
			n -= 2;
		} else if (n >= 2 && p[0] == 0xFE && p[1] == 0xFF) {
			bBigEndian = true;
			p += 2;
			n -= 2;
		}
		std::vector<char16_t> w;
		w.reserve(n / 2u + 1u);
		for (DWORD i = 0; i + 1u < n; i += 2u) {
			const char16_t c = (char16_t)(bBigEndian ? ((p[i] << 8) | p[i + 1u]) : ((p[i + 1u] << 8) | p[i]));
			if (c == 0)
				break;
			w.push_back(c);
		}
		if (w.empty())
			return std::string();
		return ToStringFromUTF16(w.data(), w.size());
	}
	case 3: // UTF-8
		return StringFromUTF8Safe(p, n);
	default:
		return "(unknown encoding)";
	}
}

/*static*/ std::string CID3Parser::StringFromLatin1(const BYTE* p, DWORD n)
{
	const void* z = memchr(p, 0, n);
	const DWORD l = (z ? (DWORD)(static_cast<const BYTE*>(z) - p) : n);
	return ToStringFromMBCS(reinterpret_cast<const char08*>(p), l);
}

/*static*/ std::string CID3Parser::StringFromUTF8Safe(const BYTE* p, DWORD n)
{
	const void* z = memchr(p, 0, n);
	DWORD l = (z ? (DWORD)(static_cast<const BYTE*>(z) - p) : n);
	if (l >= 3 && p[0] == 0xEF && p[1] == 0xBB && p[2] == 0xBF) { // BOM
		p += 3;
		l -= 3;
	}
	if (l == 0)
		return std::string();
	// strict validation, ToStringFromUTF8() does not handle replacement characters
	for (DWORD i = 0; i < l; ) {
		const BYTE c = p[i];
		DWORD k;
		DWORD cp;
		if (c < 0x80) { ++i; continue; }
		else if (c >= 0xC2 && c <= 0xDF) { k = 1; cp = c & 0x1fu; }
		else if (c >= 0xE0 && c <= 0xEF) { k = 2; cp = c & 0x0fu; }
		else if (c >= 0xF0 && c <= 0xF4) { k = 3; cp = c & 0x07u; }
		else return StringFromLatin1(p, l);
		if (l - i <= k)
			return StringFromLatin1(p, l);
		for (DWORD j = 1; j <= k; ++j) {
			if ((p[i + j] & 0xC0) != 0x80)
				return StringFromLatin1(p, l);
			cp = (cp << 6) | (p[i + j] & 0x3fu);
		}
		if ((k == 2 && cp < 0x800) || (k == 3 && (cp < 0x10000 || cp > 0x10FFFF)) || (cp >= 0xD800 && cp <= 0xDFFF))
			return StringFromLatin1(p, l);
		i += k + 1;
	}
	return ToStringFromUTF8(reinterpret_cast<const char08*>(p), l);
}

/*static*/ std::string CID3Parser::EncodingName(BYTE nEncoding)
{
	static constexpr const char* s[4] = { "ISO-8859-1", "UTF-16 with BOM", "UTF-16BE", "UTF-8" };
	return HexNumber(nEncoding) + " (" + (nEncoding < 4 ? ToString(s[nEncoding]) : std::string("undefined")) + ")";
}

/*static*/ bool CID3Parser::IsValidFrameId(const BYTE* p, int nLen)
{
	for (int i = 0; i < nLen; ++i) {
		if (!((p[i] >= 'A' && p[i] <= 'Z') || (p[i] >= '0' && p[i] <= '9')))
			return false;
	}
	return true;
}

/*static*/ void CID3Parser::RemoveUnsync(const BYTE* p, DWORD n, std::vector<BYTE>& v)
{
	v.clear();
	v.reserve(n);
	for (DWORD i = 0; i < n; ++i) {
		v.push_back(p[i]);
		if (p[i] == 0xFF && i + 1u < n && p[i + 1u] == 0x00)
			++i; // skip the inserted 0x00
	}
}

/*static*/ std::string CID3Parser::MapV22Id(const std::string& sId)
{
	static constexpr const char* map[][2] = {
		{ "BUF", "RBUF" }, { "CNT", "PCNT" }, { "COM", "COMM" }, { "CRA", "AENC" }, { "ETC", "ETCO" }, { "EQU", "EQUA" },
		{ "GEO", "GEOB" }, { "IPL", "IPLS" }, { "LNK", "LINK" }, { "MCI", "MCDI" }, { "MLL", "MLLT" }, { "PIC", "APIC" },
		{ "POP", "POPM" }, { "REV", "RVRB" }, { "RVA", "RVAD" }, { "SLT", "SYLT" }, { "STC", "SYTC" }, { "TAL", "TALB" },
		{ "TBP", "TBPM" }, { "TCM", "TCOM" }, { "TCO", "TCON" }, { "TCR", "TCOP" }, { "TDA", "TDAT" }, { "TDY", "TDLY" },
		{ "TEN", "TENC" }, { "TFT", "TFLT" }, { "TIM", "TIME" }, { "TKE", "TKEY" }, { "TLA", "TLAN" }, { "TLE", "TLEN" },
		{ "TMT", "TMED" }, { "TOA", "TOPE" }, { "TOF", "TOFN" }, { "TOL", "TOLY" }, { "TOR", "TORY" }, { "TOT", "TOAL" },
		{ "TP1", "TPE1" }, { "TP2", "TPE2" }, { "TP3", "TPE3" }, { "TP4", "TPE4" }, { "TPA", "TPOS" }, { "TPB", "TPUB" },
		{ "TRC", "TSRC" }, { "TRD", "TRDA" }, { "TRK", "TRCK" }, { "TSI", "TSIZ" }, { "TSS", "TSSE" }, { "TT1", "TIT1" },
		{ "TT2", "TIT2" }, { "TT3", "TIT3" }, { "TXT", "TEXT" }, { "TXX", "TXXX" }, { "TYE", "TYER" }, { "UFI", "UFID" },
		{ "ULT", "USLT" }, { "WAF", "WOAF" }, { "WAR", "WOAR" }, { "WAS", "WOAS" }, { "WCM", "WCOM" }, { "WCP", "WCOP" },
		{ "WPB", "WPUB" }, { "WXX", "WXXX" }, { "CRM", "CRM " },
	};
	for (const auto& m : map) {
		if (sId == m[0])
			return m[1];
	}
	return sId; // unknown v2.2 frames: 'T..'/'W..' are still decoded as text/URL frames
}

/*static*/ std::string CID3Parser::FrameName(const std::string& sId)
{
	static constexpr const char* names[][2] = {
		{ "AENC", "Audio encryption" }, { "APIC", "Attached picture" }, { "ASPI", "Audio seek point index" }, { "CHAP", "Chapter" },
		{ "COMM", "Comments" }, { "COMR", "Commercial frame" }, { "CTOC", "Table of contents" }, { "ENCR", "Encryption method registration" },
		{ "EQU2", "Equalisation (2)" }, { "EQUA", "Equalisation" }, { "ETCO", "Event timing codes" }, { "GEOB", "General encapsulated object" },
		{ "GRID", "Group identification registration" }, { "GRP1", "Grouping (iTunes)" }, { "IPLS", "Involved people list" }, { "LINK", "Linked information" },
		{ "MCDI", "Music CD identifier" }, { "MLLT", "MPEG location lookup table" }, { "MVIN", "Movement number (iTunes)" }, { "MVNM", "Movement name (iTunes)" },
		{ "OWNE", "Ownership frame" }, { "PCNT", "Play counter" }, { "POPM", "Popularimeter" }, { "POSS", "Position synchronisation frame" },
		{ "PRIV", "Private frame" }, { "RBUF", "Recommended buffer size" }, { "RVA2", "Relative volume adjustment (2)" }, { "RVAD", "Relative volume adjustment" },
		{ "RVRB", "Reverb" }, { "SEEK", "Seek frame" }, { "SIGN", "Signature frame" }, { "SYLT", "Synchronised lyrics/text" },
		{ "SYTC", "Synchronised tempo codes" }, { "TALB", "Album" }, { "TBPM", "BPM (beats per minute)" }, { "TCMP", "Compilation (iTunes)" },
		{ "TCOM", "Composer" }, { "TCON", "Genre (Content type)" }, { "TCOP", "Copyright message" }, { "TDAT", "Date (DDMM)" },
		{ "TDEN", "Encoding time" }, { "TDLY", "Playlist delay" }, { "TDOR", "Original release time" }, { "TDRC", "Recording time" },
		{ "TDRL", "Release time" }, { "TDTG", "Tagging time" }, { "TENC", "Encoded by" }, { "TEXT", "Lyricist/Text writer" },
		{ "TFLT", "File type" }, { "TIME", "Time (HHMM)" }, { "TIPL", "Involved people list" }, { "TIT1", "Content group description" },
		{ "TIT2", "Title" }, { "TIT3", "Subtitle/Description refinement" }, { "TKEY", "Initial key" }, { "TLAN", "Language(s)" },
		{ "TLEN", "Length (ms)" }, { "TMCL", "Musician credits list" }, { "TMED", "Media type" }, { "TMOO", "Mood" },
		{ "TOAL", "Original album" }, { "TOFN", "Original filename" }, { "TOLY", "Original lyricist(s)" }, { "TOPE", "Original artist(s)" },
		{ "TORY", "Original release year" }, { "TOWN", "File owner/licensee" }, { "TPE1", "Artist (Lead performer)" }, { "TPE2", "Album artist (Band/Orchestra)" },
		{ "TPE3", "Conductor" }, { "TPE4", "Remixed by" }, { "TPOS", "Part of a set (Disc)" }, { "TPRO", "Produced notice" },
		{ "TPUB", "Publisher" }, { "TRCK", "Track number" }, { "TRDA", "Recording dates" }, { "TRSN", "Internet radio station name" },
		{ "TRSO", "Internet radio station owner" }, { "TSIZ", "Size" }, { "TSO2", "Album artist sort order (iTunes)" }, { "TSOA", "Album sort order" },
		{ "TSOC", "Composer sort order (iTunes)" }, { "TSOP", "Performer sort order" }, { "TSOT", "Title sort order" }, { "TSRC", "ISRC" },
		{ "TSSE", "Encoding settings" }, { "TSST", "Set subtitle" }, { "TXXX", "User defined text" }, { "TYER", "Year" },
		{ "UFID", "Unique file identifier" }, { "USER", "Terms of use" }, { "USLT", "Unsynchronised lyrics/text" }, { "WCOM", "Commercial information" },
		{ "WCOP", "Copyright/Legal information" }, { "WOAF", "Official audio file webpage" }, { "WOAR", "Official artist/performer webpage" }, { "WOAS", "Official audio source webpage" },
		{ "WORS", "Official internet radio station homepage" }, { "WPAY", "Payment" }, { "WPUB", "Publisher's official webpage" }, { "WXXX", "User defined URL" },
		{ "CRM ", "Encrypted meta frame (v2.2)" },
	};
	for (const auto& m : names) {
		if (sId == m[0])
			return ToString(m[1]);
	}
	if (sId[0] == 'T')
		return "Text frame";
	if (sId[0] == 'W')
		return "URL frame";
	return "Frame";
}

/*static*/ std::string CID3Parser::GenreName(DWORD nGenre)
{
	// ID3v1 genres 0..79 plus Winamp extensions 80..147
	static constexpr const char* genres[148] = {
		"Blues", "Classic Rock", "Country", "Dance", "Disco", "Funk", "Grunge", "Hip-Hop", "Jazz", "Metal",
		"New Age", "Oldies", "Other", "Pop", "R&B", "Rap", "Reggae", "Rock", "Techno", "Industrial",
		"Alternative", "Ska", "Death Metal", "Pranks", "Soundtrack", "Euro-Techno", "Ambient", "Trip-Hop", "Vocal", "Jazz+Funk",
		"Fusion", "Trance", "Classical", "Instrumental", "Acid", "House", "Game", "Sound Clip", "Gospel", "Noise",
		"AlternRock", "Bass", "Soul", "Punk", "Space", "Meditative", "Instrumental Pop", "Instrumental Rock", "Ethnic", "Gothic",
		"Darkwave", "Techno-Industrial", "Electronic", "Pop-Folk", "Eurodance", "Dream", "Southern Rock", "Comedy", "Cult", "Gangsta",
		"Top 40", "Christian Rap", "Pop/Funk", "Jungle", "Native American", "Cabaret", "New Wave", "Psychadelic", "Rave", "Showtunes",
		"Trailer", "Lo-Fi", "Tribal", "Acid Punk", "Acid Jazz", "Polka", "Retro", "Musical", "Rock & Roll", "Hard Rock",
		"Folk", "Folk-Rock", "National Folk", "Swing", "Fast Fusion", "Bebob", "Latin", "Revival", "Celtic", "Bluegrass",
		"Avantgarde", "Gothic Rock", "Progressive Rock", "Psychedelic Rock", "Symphonic Rock", "Slow Rock", "Big Band", "Chorus", "Easy Listening", "Acoustic",
		"Humour", "Speech", "Chanson", "Opera", "Chamber Music", "Sonata", "Symphony", "Booty Bass", "Primus", "Porn Groove",
		"Satire", "Slow Jam", "Club", "Tango", "Samba", "Folklore", "Ballad", "Power Ballad", "Rhythmic Soul", "Freestyle",
		"Duet", "Punk Rock", "Drum Solo", "A capella", "Euro-House", "Dance Hall", "Goa", "Drum & Bass", "Club-House", "Hardcore",
		"Terror", "Indie", "BritPop", "Afro-Punk", "Polsk Punk", "Beat", "Christian Gangsta Rap", "Heavy Metal", "Black Metal", "Crossover",
		"Contemporary Christian", "Christian Rock", "Merengue", "Salsa", "Thrash Metal", "Anime", "JPop", "Synthpop",
	};
	if (nGenre < 148)
		return ToString(genres[nGenre]);
	if (nGenre == 255)
		return "(none)";
	return "(unknown genre " + ToString(nGenre) + ")";
}

/*static*/ std::string CID3Parser::DecodeGenre(const std::string& s)
{
	// "(17)", "(17)Rock", "17", "(RX)", "(CR)", "((literal"
	std::string r;
	size_t i = 0;
	while (i < s.size() && s[i] == '(' && !(i + 1 < s.size() && s[i + 1] == '(')) {
		const size_t e = s.find(')', i);
		if (e == std::string::npos)
			break;
		const std::string ref = s.substr(i + 1, e - i - 1);
		std::string g;
		if (ref == "RX")
			g = "Remix";
		else if (ref == "CR")
			g = "Cover";
		else {
			bool bNum = !ref.empty() && ref.size() <= 3;
			DWORD nNum = 0;
			for (size_t k = 0; k < ref.size() && bNum; ++k) {
				bNum = (ref[k] >= '0' && ref[k] <= '9');
				nNum = nNum * 10u + (DWORD)(ref[k] - '0');
			}
			g = (bNum ? GenreName(nNum) : "(" + ref + ")");
		}
		r += (r.empty() ? "" : ", ") + g;
		i = e + 1;
	}
	std::string rest = s.substr(i);
	if (rest.size() >= 2 && rest[0] == '(' && rest[1] == '(')
		rest = rest.substr(1);
	bool bNum = !rest.empty() && rest.size() <= 3;
	DWORD nNum = 0;
	for (size_t k = 0; k < rest.size() && bNum; ++k) {
		bNum = (rest[k] >= '0' && rest[k] <= '9');
		nNum = nNum * 10u + (DWORD)(rest[k] - '0');
	}
	if (bNum)
		rest = GenreName(nNum);
	else if (rest == "RX" && r.empty()) // ID3v2.4 multi-value: bare RX/CR
		rest = "Remix";
	else if (rest == "CR" && r.empty())
		rest = "Cover";
	if (!rest.empty() && rest != r && (r.size() < rest.size() + 2 || r.compare(r.size() - rest.size() - 2, std::string::npos, ", " + rest) != 0)) // "(17)Rock": refinement equal to the referenced genre
		r += (r.empty() ? "" : ", ") + rest;
	return r;
}

// ---------------------------------------------------------------------------------------------------------------
// Trailing tags (end of file)

bool CID3Parser::PeekBytes(QWORD nPos, void* p, DWORD n) const
{
	if (nPos > GetReadFileSize() || n > GetReadFileSize() - nPos)
		return false;
	if (!SetReadPos(nPos))
		return false;
	return ReadBytes(p, n, 0, false);
}

bool CID3Parser::ReadMoreID3v2(int hti, QWORD& nPos)
{
	const QWORD nFileSize = GetReadFileSize();
	BYTE h[10];
	while (PeekBytes(nPos, h, sizeof(h)) && memcmp(h, "ID3", 3) == 0 && h[3] >= 2 && h[3] <= 4 && h[4] != 0xff
		&& ((h[6] | h[7] | h[8] | h[9]) & 0x80) == 0 && SyncSafe(h + 6) <= nFileSize - nPos - 10) {
		OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_INFO, "Another ID3v2 tag follows, most players only read the first one");
		if (!SetReadPos(nPos) || !ReadID3v2(hti, nFileSize - nPos))
			return false;
		nPos += m_nSize;
	}
	return SetReadPos(nPos);
}

// MusicMatch Jukebox tag: [header 256], image extension 4, image size 4 + image, unused 4, version information 256, audio meta data
// (4 known sizes), section offsets 5 x 4, footer 48 ("Brava Software Inc." and version). Header and version information start
// with "18273645". The offsets are file positions at the time of writing, only their differences are used.
QWORD CID3Parser::ProbeMusicMatch(QWORD nStart, QWORD nEnd) const
{
	BYTE f[68];
	if (nEnd - nStart < 7868 + 256 + 12 + sizeof(f) || !PeekBytes(nEnd - sizeof(f), f, sizeof(f)) || memcmp(f + 20, "Brava Software Inc.", 19) != 0)
		return 0;
	for (const DWORD nMeta : { 7868u, 7936u, 8004u, 8132u }) {
		const QWORD nTail = (QWORD)nMeta + 256 + sizeof(f);
		BYTE b[8];
		if (nTail > nEnd - nStart || !PeekBytes(nEnd - nTail, b, 8) || memcmp(b, "18273645", 8) != 0)
			continue;
		const DWORD nImage = LE32(f + 12) - LE32(f); // image extension up to the version information
		QWORD nSize = nTail;
		if (nImage >= 12 && nImage <= MAX_TAG_SIZE && nSize + nImage <= nEnd - nStart)
			nSize += nImage;
		if (nSize + 256 <= nEnd - nStart && PeekBytes(nEnd - nSize - 256, b, 8) && memcmp(b, "18273645", 8) == 0)
			nSize += 256;
		return nSize;
	}
	return 0;
}

QWORD CID3Parser::ProbeTrailingTags(QWORD nStart, QWORD nEnd)
{
	m_vTrailing.clear();
	const QWORD nSave = GetReadPos();
	QWORD nPos = nEnd;
	for (int i = 0; i < 16 && nPos > nStart; ++i) {
		BYTE b[32];
		if (nPos - nStart >= 128 && PeekBytes(nPos - 128, b, 4) && memcmp(b, "TAG", 3) == 0) {
			m_vTrailing.push_back({ TRAILINGTAG::ETYPE::ID3V1, nPos - 128, 128 });
			nPos -= 128;
			if (nPos - nStart >= 227 && PeekBytes(nPos - 227, b, 4) && memcmp(b, "TAG+", 4) == 0) {
				m_vTrailing.push_back({ TRAILINGTAG::ETYPE::ID3V1EXT, nPos - 227, 227 });
				nPos -= 227;
			}
			continue;
		}
		if (nPos - nStart >= 32 && PeekBytes(nPos - 32, b, 32) && memcmp(b, "APETAGEX", 8) == 0) {
			const DWORD nSize = LE32(b + 12); // items + footer
			const DWORD nFlags = LE32(b + 20);
			const QWORD nTotal = (QWORD)nSize + ((nFlags & 0x80000000) ? 32u : 0u);
			if (nSize < 32 || nTotal > nPos - nStart)
				break;
			m_vTrailing.push_back({ TRAILINGTAG::ETYPE::APEV2, nPos - nTotal, nTotal });
			nPos -= nTotal;
			continue;
		}
		if (nPos - nStart >= 15 + 11 && PeekBytes(nPos - 15, b, 15) && memcmp(b + 6, "LYRICS200", 9) == 0 && IsDigits(b, 6)) {
			const QWORD nTotal = (QWORD)DigitsToNumber(b, 6) + 15u;
			BYTE l[11];
			if (nTotal < 15 + 11 || nTotal > nPos - nStart || !PeekBytes(nPos - nTotal, l, 11) || memcmp(l, "LYRICSBEGIN", 11) != 0)
				break;
			m_vTrailing.push_back({ TRAILINGTAG::ETYPE::LYRICS3V2, nPos - nTotal, nTotal });
			nPos -= nTotal;
			continue;
		}
		if (nPos - nStart >= 128 && PeekBytes(nPos - 128, b, 4) && memcmp(b, "MGIX", 4) == 0) {
			m_vTrailing.push_back({ TRAILINGTAG::ETYPE::MGIX, nPos - 128, 128 });
			nPos -= 128;
			continue;
		}
		if (const QWORD nMusicMatch = ProbeMusicMatch(nStart, nPos); nMusicMatch > 0) {
			m_vTrailing.push_back({ TRAILINGTAG::ETYPE::MUSICMATCH, nPos - nMusicMatch, nMusicMatch });
			nPos -= nMusicMatch;
			continue;
		}
		break;
	}
	SetReadPos(nSave);
	std::sort(m_vTrailing.begin(), m_vTrailing.end(), [](const TRAILINGTAG& a, const TRAILINGTAG& b) { return a.nPos < b.nPos; });
	return nPos;
}

bool CID3Parser::ReadTrailingTags(int hti)
{
	for (const auto& t : m_vTrailing) {
		if (GetReadPos() != t.nPos && !ReadSeek((long long)t.nPos - (long long)GetReadPos()))
			return false;
		bool b = true;
		switch (t.eType) {
		case TRAILINGTAG::ETYPE::ID3V1:
			b = ReadID3v1(hti, t);
			break;
		case TRAILINGTAG::ETYPE::ID3V1EXT:
			b = ReadID3v1Ext(hti, t);
			break;
		case TRAILINGTAG::ETYPE::APEV2:
			b = ReadAPEv2(hti, t);
			break;
		case TRAILINGTAG::ETYPE::LYRICS3V2:
			b = ReadLyrics3v2(hti, t);
			break;
		case TRAILINGTAG::ETYPE::MUSICMATCH:
			b = ReadMusicMatch(hti, t);
			break;
		case TRAILINGTAG::ETYPE::MGIX:
			b = ReadMGIX(hti, t);
			break;
		}
		if (!b)
			return false;
	}
	return true;
}

bool CID3Parser::ReadMusicMatch(int hti, const TRAILINGTAG& t) const
{
	int htitmp = OSNodeCreate(hti, t.nPos, "MusicMatch Tag", "'18273645'", t.nSize);
	BYTE f[48];
	if (!PeekBytes(t.nPos + t.nSize - sizeof(f), f, sizeof(f)) || !SetReadPos(t.nPos))
		return false;
	OSNodeCreateValue(htitmp, "Version: " + OneLine(StringFromLatin1(f + 32, 4)));
	return ReadSeekFwdDump(t.nSize, Settings.nVerbosity > 3 ? htitmp : 0);
}

bool CID3Parser::ReadMGIX(int hti, const TRAILINGTAG& t) const
{
	int htitmp = OSNodeCreate(hti, t.nPos, "MGIX Block (undocumented)", "'MGIX'", t.nSize);
	return ReadSeekFwdDump(t.nSize, Settings.nVerbosity > 3 ? htitmp : 0);
}

bool CID3Parser::ReadID3v1(int hti, const TRAILINGTAG& t) const
{
	BYTE b[128];
	int htitmp = OSNodeCreate(hti, t.nPos, "ID3v1 Tag", "'TAG'", 128);
	if (!ReadBytes(b, sizeof(b), htitmp))
		return false;
	const bool bV11 = (b[125] == 0 && b[126] != 0);
	OSNodeCreateValue(htitmp, bV11 ? "Id3 Version 1.1" : "Id3 Version 1.0");
	auto Field = [&](const char* sName, DWORD nOff, DWORD nLen) {
		std::string s = OneLine(StringFromLatin1(b + nOff, nLen));
		const size_t e = s.find_last_not_of(' ');
		s = (e == std::string::npos ? std::string() : s.substr(0, e + 1));
		OSNodeCreateValue(htitmp, std::string(sName) + ": \"" + s + "\"");
	};
	Field("Title", 3, 30);
	Field("Artist", 33, 30);
	Field("Album", 63, 30);
	Field("Year", 93, 4);
	Field("Comment", 97, bV11 ? 28u : 30u);
	if (bV11)
		OSNodeCreateValue(htitmp, "Track: " + ToString(b[126]));
	OSNodeCreateValue(htitmp, "Genre: " + ToString(b[127]) + " (" + GenreName(b[127]) + ")");
	return true;
}

bool CID3Parser::ReadID3v1Ext(int hti, const TRAILINGTAG& t) const
{
	BYTE b[227];
	int htitmp = OSNodeCreate(hti, t.nPos, "Enhanced ID3v1 Tag", "'TAG+'", 227);
	if (!ReadBytes(b, sizeof(b), htitmp))
		return false;
	auto Field = [&](const char* sName, DWORD nOff, DWORD nLen) {
		std::string s = OneLine(StringFromLatin1(b + nOff, nLen));
		const size_t e = s.find_last_not_of(' ');
		s = (e == std::string::npos ? std::string() : s.substr(0, e + 1));
		OSNodeCreateValue(htitmp, std::string(sName) + ": \"" + s + "\"");
	};
	Field("Title", 4, 60);
	Field("Artist", 64, 60);
	Field("Album", 124, 60);
	static constexpr const char* sSpeed[5] = { "unset", "slow", "medium", "fast", "hardcore" };
	OSNodeCreateValue(htitmp, "Speed: " + ToString(b[184]) + " (" + (b[184] < 5 ? ToString(sSpeed[b[184]]) : std::string("undefined")) + ")");
	Field("Genre", 185, 30);
	Field("Start time", 215, 6);
	Field("End time", 221, 6);
	return true;
}

bool CID3Parser::ReadAPEv2(int hti, const TRAILINGTAG& t) const
{
	int htitmp = OSNodeCreate(hti, t.nPos, "APE Tag", "'APETAGEX'", t.nSize);
	if (t.nSize > MAX_TAG_SIZE) {
		OSNodeCreateAlert(htitmp, CIOService::EPRIORITY::EP_WARNING, "Tag larger than " + ToString((DWORD)MAX_TAG_SIZE) + " bytes, not parsed");
		return ReadSeekFwdDump(t.nSize, htitmp);
	}
	const DWORD n = (DWORD)t.nSize;
	std::vector<BYTE> v(n);
	if (!ReadBytes(v.data(), n, htitmp))
		return false;
	const BYTE* f = v.data() + n - 32; // footer
	const DWORD nVersion = LE32(f + 8), nSize = LE32(f + 12), nCount = LE32(f + 16), nFlags = LE32(f + 20);
	const bool bHeader = (nFlags & 0x80000000) != 0;
	OSNodeCreateValue(htitmp, "Version: " + ToString(nVersion) + (nVersion == 2000 ? " (APEv2)" : (nVersion == 1000 ? " (APEv1)" : " (unknown)")));
	OSNodeCreateValue(htitmp, 3, "Size: " + ToString(nSize) + " (items + footer)");
	OSNodeCreateValue(htitmp, "Item count: " + ToString(nCount));
	OSNodeCreateValue(htitmp, 3, "Flags: " + HexNumber(nFlags));
	OSNodeCreateFlag(htitmp, "Flag Header present", bHeader);
	OSNodeCreateFlag(htitmp, "Flag Read only", (nFlags & 0x01) != 0);
	if (bHeader && (memcmp(v.data(), "APETAGEX", 8) != 0 || (LE32(v.data() + 20) & 0x20000000) == 0))
		OSNodeCreateAlert(htitmp, CIOService::EPRIORITY::EP_WARNING, "Invalid APE tag header");
	DWORD o = (bHeader ? 32u : 0u);
	const DWORD nEnd = n - 32;
	const DWORD nMaxItems = (Settings.nVerbosity >= 4 ? (DWORD)-1 : 1000);
	const size_t nMaxText = (Settings.nVerbosity >= 4 ? (size_t)-1 : 2000);
	DWORD i = 0;
	for (; i < nCount && o < nEnd; ++i) {
		if (nEnd - o < 9) {
			OSNodeCreateAlert(htitmp, CIOService::EPRIORITY::EP_ERROR, "Item " + ToString(i) + " truncated");
			break;
		}
		const DWORD nValueSize = LE32(v.data() + o), nItemFlags = LE32(v.data() + o + 4);
		const BYTE* k = v.data() + o + 8;
		const void* z = memchr(k, 0, nEnd - o - 8);
		if (!z) {
			OSNodeCreateAlert(htitmp, CIOService::EPRIORITY::EP_ERROR, "Item " + ToString(i) + " key not terminated");
			break;
		}
		const DWORD nKey = (DWORD)(static_cast<const BYTE*>(z) - k);
		const DWORD nValueOff = o + 8 + nKey + 1;
		const std::string sKey = OneLine(StringFromLatin1(k, nKey));
		if (nValueSize > nEnd - nValueOff) {
			OSNodeCreateAlert(htitmp, CIOService::EPRIORITY::EP_ERROR, "Item '" + sKey + "' value size " + ToString(nValueSize) + " exceeds tag size");
			break;
		}
		if (i < nMaxItems) {
			const BYTE* pv = v.data() + nValueOff;
			const DWORD nType = (nItemFlags >> 1) & 0x03;
			if (nKey < 2 || nKey > 255)
				OSNodeCreateAlert(htitmp, CIOService::EPRIORITY::EP_WARNING, "Item key length " + ToString(nKey) + " invalid (2..255)");
			if (nType == 1) { // binary
				std::string s = "Item '" + sKey + "': binary, " + ToString(nValueSize) + " bytes";
				const void* zf = memchr(pv, 0, nValueSize); // cover art: "filename\0data"
				if (sKey.find("Cover Art") == 0 && zf) {
					const DWORD nName = (DWORD)(static_cast<const BYTE*>(zf) - pv);
					s += ", file \"" + OneLine(StringFromLatin1(pv, nName)) + "\" (" + GetImageFormat(pv + nName + 1, nValueSize - nName - 1) + ")";
				}
				int htiitem = OSNodeCreateValue(htitmp, s);
				if (Settings.nVerbosity > 3)
					DumpLimited(htiitem, pv, nValueSize);
			} else {
				std::string s;
				DWORD nStart = 0;
				for (DWORD j = 0; j <= nValueSize; ++j) { // multiple values are NUL separated
					if (j == nValueSize || pv[j] == 0) {
						if (nStart > 0)
							s += " / ";
						s += StringFromUTF8Safe(pv + nStart, j - nStart);
						nStart = j + 1;
					}
				}
				ShowMultilineText(htitmp, "Item '" + sKey + "'" + (nType == 2 ? " (link)" : (nType == 3 ? " (reserved type)" : "")), s, nMaxText);
			}
		}
		o = nValueOff + nValueSize;
	}
	if (i > nMaxItems)
		OSNodeCreateValue(htitmp, "... (" + ToString(i - nMaxItems) + " more items)");
	if (i < nCount)
		OSNodeCreateAlert(htitmp, CIOService::EPRIORITY::EP_ERROR, "Only " + ToString(i) + " of " + ToString(nCount) + " items found");
	else if (o < nEnd)
		OSNodeCreateAlert(htitmp, CIOService::EPRIORITY::EP_WARNING, "Additional Data " + ToString(nEnd - o));
	return true;
}

bool CID3Parser::ReadLyrics3v2(int hti, const TRAILINGTAG& t) const
{
	int htitmp = OSNodeCreate(hti, t.nPos, "Lyrics3v2 Tag", "'LYRICSBEGIN'", t.nSize);
	const DWORD n = (DWORD)t.nSize; // <= 999999 + 15
	std::vector<BYTE> v(n);
	if (!ReadBytes(v.data(), n, htitmp))
		return false;
	const size_t nMaxText = (Settings.nVerbosity >= 4 ? (size_t)-1 : 2000);
	DWORD o = 11;
	const DWORD nEnd = n - 15;
	while (o < nEnd) {
		if (nEnd - o < 8 || !IsDigits(v.data() + o + 3, 5)) {
			OSNodeCreateAlert(htitmp, CIOService::EPRIORITY::EP_ERROR, "Invalid field header");
			DumpLimited(htitmp, v.data() + o, nEnd - o);
			break;
		}
		const std::string sId(reinterpret_cast<const char*>(v.data() + o), 3);
		const DWORD nSize = DigitsToNumber(v.data() + o + 3, 5);
		if (nSize > nEnd - o - 8) {
			OSNodeCreateAlert(htitmp, CIOService::EPRIORITY::EP_ERROR, "Field '" + ToStringFromLatin1(sId.c_str(), sId.length()) + "' size exceeds tag size");
			break;
		}
		const char* sName = "Unknown field";
		if (sId == "IND") sName = "Indications";
		else if (sId == "LYR") sName = "Lyrics";
		else if (sId == "INF") sName = "Additional information";
		else if (sId == "AUT") sName = "Lyrics author";
		else if (sId == "EAL") sName = "Extended album name";
		else if (sId == "EAR") sName = "Extended artist name";
		else if (sId == "ETT") sName = "Extended track title";
		else if (sId == "IMG") sName = "Image links";
		ShowMultilineText(htitmp, "'" + ToStringFromLatin1(sId.c_str(), sId.length()) + "' " + ToString(sName), StringFromLatin1(v.data() + o + 8, nSize), nMaxText);
		o += 8 + nSize;
	}
	return true;
}
