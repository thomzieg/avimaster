#include "Helper.h"
#include "MXFParser.h"
#include "CodecMpegVideo.h"
#include "FLACParser.h"

// MXF, SMPTE ST 377-1 (2004/2009/2011/2019), with the essence mappings ST 379 (generic container), 381 (MPEG/AVC), 382 (AES3/BWF),
// 386 (D-10), 422 (JPEG 2000), 2019-4 (VC-3), RDD 44 (ProRes), ST 436 (VBI/ANC), ST 377-4 (MCA labels)

static constexpr BYTE s_aULPrefix[4] = { 0x06, 0x0e, 0x2b, 0x34 };
static constexpr BYTE s_aPartitionKey[13] = { 0x06, 0x0e, 0x2b, 0x34, 0x02, 0x05, 0x01, 0x01, 0x0d, 0x01, 0x02, 0x01, 0x01 }; // + kind, status, 00
static constexpr BYTE s_aPrimerKey[16] = { 0x06, 0x0e, 0x2b, 0x34, 0x02, 0x05, 0x01, 0x01, 0x0d, 0x01, 0x02, 0x01, 0x01, 0x05, 0x01, 0x00 };
static constexpr BYTE s_aRIPKey[16] = { 0x06, 0x0e, 0x2b, 0x34, 0x02, 0x05, 0x01, 0x01, 0x0d, 0x01, 0x02, 0x01, 0x01, 0x11, 0x01, 0x00 };
static constexpr BYTE s_aIndexKey[16] = { 0x06, 0x0e, 0x2b, 0x34, 0x02, 0x53, 0x01, 0x01, 0x0d, 0x01, 0x02, 0x01, 0x01, 0x10, 0x01, 0x00 };
static constexpr BYTE s_aFillKey[16] = { 0x06, 0x0e, 0x2b, 0x34, 0x01, 0x01, 0x01, 0x01, 0x03, 0x01, 0x02, 0x10, 0x01, 0x00, 0x00, 0x00 };
static constexpr BYTE s_aSetKey[14] = { 0x06, 0x0e, 0x2b, 0x34, 0x02, 0x53, 0x01, 0x01, 0x0d, 0x01, 0x01, 0x01, 0x01, 0x01 }; // + set, 00
static constexpr BYTE s_aEncryptedKey[16] = { 0x06, 0x0e, 0x2b, 0x34, 0x02, 0x04, 0x01, 0x07, 0x0d, 0x01, 0x03, 0x01, 0x02, 0x7e, 0x01, 0x00 };

static DWORD MXFBE16(const BYTE* p) { return CFLACParser::BE16(p); }
static DWORD MXFBE32(const BYTE* p) { return CFLACParser::BE32(p); }
static QWORD MXFBE64(const BYTE* p) { return CFLACParser::BE64(p); }

CMXFParser::CMXFParser(CIOService& ioservice) : CParser(ioservice)
{
}

/*static*/ bool CMXFParser::Probe(BYTE buffer[12], const std::string& sFilename)
{
	const bool bStart = (memcmp(buffer, s_aPartitionKey, 12) == 0);
	ior r;
	if (!r.Open(sFilename))
		return false;
	const QWORD nFileSize = r.GetFileSize();
	bool bFound = false;
	if (bStart) {
		BYTE k[17];
		if (nFileSize >= sizeof(k) && r.SetPos(0) && r.ReadN(k, sizeof(k)))
			bFound = (k[12] == 0x01 && k[13] >= 0x02 && k[13] <= 0x04 && k[14] >= 0x01 && k[14] <= 0x04 && k[15] == 0x00);
	} else if (nFileSize > 16 + 88) {
		// run-in: the header partition pack key must follow within the first 64 KB
		const DWORD n = (DWORD)std::min<QWORD>(nFileSize, m_nMaxRunIn + 17);
		std::vector<BYTE> v(n);
		if (r.SetPos(0) && r.ReadN(v.data(), n)) {
			for (DWORD i = 1; i + 17 <= n && !bFound; ++i) {
				if (v[i] != 0x06 || memcmp(v.data() + i, s_aPartitionKey, 13) != 0 || v[i + 13] != 0x02 || v[i + 14] < 1 || v[i + 14] > 4 || v[i + 15] != 0)
					continue;
				const BYTE b = v[i + 16]; // plausible BER length of a partition pack (>= 88 bytes)
				bFound = (b >= 0x58 && b < 0x80) || (b > 0x80 && b <= 0x88);
			}
		}
	}
	r.Close();
	return bFound;
}

// -------------------------------------------------------------------------------------------------------------------------
// file access

bool CMXFParser::ReadAt(QWORD nPos, void* p, DWORD n)
{
	const QWORD nFileSize = GetReadFileSize();
	if (nPos > nFileSize || n > nFileSize - nPos)
		return false;
	if (n == 0)
		return true;
	if (nPos >= m_nWinPos && nPos + n <= m_nWinPos + m_nWinLen) {
		memcpy(p, m_vWin.data() + (size_t)(nPos - m_nWinPos), n);
		return true;
	}
	if (n > m_nWindowSize / 2) {
		if (!SetReadPos(nPos))
			return false;
		return ReadBytes(p, n, 0, false);
	}
	if (m_vWin.size() < m_nWindowSize)
		m_vWin.resize(m_nWindowSize);
	m_nWinPos = nPos;
	m_nWinLen = (DWORD)std::min<QWORD>(std::max<DWORD>(m_nWinLoad, n), nFileSize - m_nWinPos);
	if (!SetReadPos(m_nWinPos) || !ReadBytes(m_vWin.data(), m_nWinLen, 0, false)) {
		m_nWinLen = 0;
		return false;
	}
	memcpy(p, m_vWin.data(), n);
	return true;
}

CMXFParser::EKLV CMXFParser::ReadKLV(QWORD nPos, KLV& k, std::string& sError)
{
	const QWORD nFileSize = GetReadFileSize();
	k = KLV();
	k.nPos = nPos;
	if (nPos >= nFileSize || nFileSize - nPos < 17)
		return EKLV::END;
	BYTE h[25] = {};
	const DWORD n = (DWORD)std::min<QWORD>(sizeof(h), nFileSize - nPos);
	if (!ReadAt(nPos, h, n))
		return EKLV::END;
	const bool bKey = (memcmp(h, s_aULPrefix, 4) == 0);
	memcpy(k.key.data(), h, 16);
	const BYTE b = h[16];
	if (!bKey) {
		// no SMPTE UL: still decode a plausible BER length, the caller may accept a foreign (AUID) key if a valid KLV follows
		const DWORD nBytes = (b > 0x80 ? b & 0x7fu : 0);
		if (b == 0x80 || nBytes > 8 || 17 + nBytes > n)
			return EKLV::NOKEY;
		if (b < 0x80)
			k.nLen = b;
		for (DWORD i = 0; i < nBytes; ++i)
			k.nLen = (k.nLen << 8) | h[17 + i];
		k.nLenBytes = (BYTE)(1 + nBytes);
		k.nValuePos = nPos + 16 + k.nLenBytes;
		k.nAvail = std::min<QWORD>(k.nLen, nFileSize - k.nValuePos);
		k.bTruncated = (k.nLen > nFileSize - k.nValuePos);
		return EKLV::NOKEY;
	}
	if (b < 0x80) {
		k.nLen = b;
		k.nLenBytes = 1;
	} else if (b == 0x80) {
		sError = "BER length with indefinite form (0x80) is not allowed in MXF";
		return EKLV::BADBER;
	} else {
		const DWORD nBytes = b & 0x7fu;
		if (nBytes > 8) {
			sError = "BER length with " + ToString(nBytes) + " length bytes (max. 8)";
			return EKLV::BADBER;
		}
		if (17 + nBytes > n) {
			sError = "BER length beyond the end of the file";
			return EKLV::BADBER;
		}
		for (DWORD i = 0; i < nBytes; ++i)
			k.nLen = (k.nLen << 8) | h[17 + i];
		k.nLenBytes = (BYTE)(1 + nBytes);
	}
	k.nValuePos = nPos + 16 + k.nLenBytes;
	const QWORD nRest = nFileSize - k.nValuePos;
	k.nAvail = std::min<QWORD>(k.nLen, nRest);
	k.bTruncated = (k.nLen > nRest);
	return EKLV::OK;
}

bool CMXFParser::FindKey(QWORD nFrom, QWORD& nFound)
{
	const QWORD nFileSize = GetReadFileSize();
	const QWORD nEnd = std::min<QWORD>(nFileSize, nFrom + m_nMaxResync);
	BYTE b[4096 + 3];
	for (QWORD nPos = nFrom; nPos + 17 <= nEnd; nPos += 4096) {
		const DWORD n = (DWORD)std::min<QWORD>(sizeof(b), nFileSize - nPos);
		if (n < 4 || !ReadAt(nPos, b, n))
			return false;
		for (DWORD i = 0; i + 4 <= n; ++i) {
			if (b[i] == 0x06 && memcmp(b + i, s_aULPrefix, 4) == 0 && nPos + i + 17 <= nFileSize) {
				nFound = nPos + i;
				return true;
			}
		}
	}
	return false;
}

bool CMXFParser::ReadValue(const KLV& k, std::vector<BYTE>& v, QWORD nMax)
{
	const DWORD n = (DWORD)std::min<QWORD>(k.nAvail, nMax);
	v.resize(n);
	return n == 0 || ReadAt(k.nValuePos, v.data(), n);
}

void CMXFParser::Issue(int hti, CIOService::EPRIORITY e, EISSUE k, const std::string& s)
{
	if (m_aIssues[k]++ < m_nMaxExamples)
		OSNodeCreateAlert(hti, e, s);
}

// -------------------------------------------------------------------------------------------------------------------------
// formatting

/*static*/ bool CMXFParser::ULMatch(const BYTE* a, const BYTE* b, size_t n)
{
	for (size_t i = 0; i < n; ++i)
		if (i != 7 && a[i] != b[i])
			return false;
	return true;
}

/*static*/ std::string CMXFParser::Hex(const BYTE* p, size_t n, size_t nMax)
{
	static constexpr char s_aHex[] = "0123456789abcdef";
	std::string s;
	const size_t m = std::min<size_t>(n, nMax);
	s.reserve(m * 3);
	for (size_t i = 0; i < m; ++i) {
		if (i)
			s += ' ';
		s += s_aHex[p[i] >> 4];
		s += s_aHex[p[i] & 15];
	}
	if (n > m)
		s += " ...";
	return s;
}

/*static*/ std::string CMXFParser::Hex32(DWORD n)
{
	return "0x" + ToHexString(n);
}

/*static*/ std::string CMXFParser::ULToString(const BYTE* p)
{
	static constexpr char s_aHex[] = "0123456789abcdef";
	std::string s;
	s.reserve(47);
	for (int i = 0; i < 16; ++i) {
		if (i)
			s += '.';
		s += s_aHex[p[i] >> 4];
		s += s_aHex[p[i] & 15];
	}
	return s;
}

/*static*/ std::string CMXFParser::UUIDToString(const BYTE* p)
{
	if (memcmp(p, s_aULPrefix, 4) == 0)
		return ULToString(p); // UL used as UID
	static constexpr char s_aHex[] = "0123456789abcdef";
	std::string s;
	s.reserve(36);
	for (int i = 0; i < 16; ++i) {
		if (i == 4 || i == 6 || i == 8 || i == 10)
			s += '-';
		s += s_aHex[p[i] >> 4];
		s += s_aHex[p[i] & 15];
	}
	return s;
}

/*static*/ std::string CMXFParser::UMIDToString(const BYTE* p)
{
	bool bZero = true;
	for (int i = 0; i < 32 && bZero; ++i)
		bZero = (p[i] == 0);
	if (bZero)
		return "(zero UMID)";
	std::string s = Hex(p, 12, 12) + " | " + Hex(p + 12, 4, 4) + " | " + UUIDToString(p + 16);
	if (memcmp(p, "\x06\x0a\x2b\x34\x01\x01\x01", 7) == 0) {
		const char* sType = nullptr;
		switch (p[10]) {
		case 0x01: sType = "picture"; break;
		case 0x02: sType = "audio"; break;
		case 0x03: sType = "data"; break;
		case 0x04: sType = "other"; break;
		case 0x05: sType = "single picture"; break;
		case 0x06: sType = "two-channel audio"; break;
		case 0x08: sType = "single audio"; break;
		case 0x0b: sType = "group of pictures"; break;
		case 0x0c: sType = "group of audio"; break;
		case 0x0d: sType = "group, mixed"; break;
		case 0x0f: sType = "not identified"; break;
		default: break;
		}
		if (sType)
			s += " (" + std::string(sType) + ")";
	} else
		s += " (not a SMPTE UMID label)";
	return s;
}

/*static*/ std::string CMXFParser::ULCategory(const BYTE* p)
{
	std::string s;
	switch (p[4]) {
	case 0x01: s = "dictionary"; break;
	case 0x02: {
		s = "groups";
		switch (p[5] & 0x07) {
		case 1: s += ", universal set"; break;
		case 2: s += ", global set"; break;
		case 3: s += ", local set"; break;
		case 4: s += ", variable-length pack"; break;
		case 5: s += ", defined-length pack"; break;
		default: break;
		}
		break;
	}
	case 0x03: s = "wrappers and containers"; break;
	case 0x04: s = "labels"; break;
	default: s = "registry " + ToString((unsigned)p[4]); break;
	}
	if (p[8] == 0x0e)
		s += ", organizationally registered (private, org " + ToString((unsigned)p[9]) + ")";
	else if (p[8] == 0x0f)
		s += ", experimental";
	return s;
}

/*static*/ std::string CMXFParser::Utf16BE(const BYTE* p, size_t n)
{
	std::vector<char16_t> v;
	v.reserve(n / 2 + 1);
	for (size_t i = 0; i + 1 < n; i += 2) {
		char16_t c = (char16_t)((p[i] << 8) | p[i + 1]);
		if (c == 0)
			break;
		if (c < 0x20 || c == 0x7f)
			c = u'.';
		v.push_back(c);
	}
	v.push_back(0);
	return ToStringFromUTF16(v.data(), v.size() - 1);
}

/*static*/ std::string CMXFParser::Ascii(const BYTE* p, size_t n)
{
	std::string s;
	for (size_t i = 0; i < n && p[i]; ++i)
		s += (p[i] >= 0x20 && p[i] < 0x7f) ? (char)p[i] : '.';
	return s;
}

/*static*/ std::string CMXFParser::Timestamp(const BYTE* p)
{
	const DWORD nYear = MXFBE16(p);
	if (nYear == 0 && p[2] == 0 && p[3] == 0)
		return "(zero)";
	std::stringstream s;
	s.fill('0');
	s << nYear << '-' << std::setw(2) << (unsigned)p[2] << '-' << std::setw(2) << (unsigned)p[3] << ' ' << std::setw(2) << (unsigned)p[4] << ':'
		<< std::setw(2) << (unsigned)p[5] << ':' << std::setw(2) << (unsigned)p[6] << '.' << std::setw(3) << (unsigned)p[7] * 4;
	if (p[2] < 1 || p[2] > 12 || p[3] < 1 || p[3] > 31 || p[4] > 23 || p[5] > 59 || p[6] > 60 || p[7] > 249)
		s << " (invalid)";
	return s.str();
}

/*static*/ std::string CMXFParser::Version(const BYTE* p)
{
	static constexpr const char* s_aRelease[] = { "unknown", "released", "debug", "patched", "beta", "private build" };
	const DWORD nRelease = MXFBE16(p + 8);
	return ToString(MXFBE16(p)) + "." + ToString(MXFBE16(p + 2)) + "." + ToString(MXFBE16(p + 4)) + "." + ToString(MXFBE16(p + 6))
		+ " (" + (nRelease < 6 ? std::string(s_aRelease[nRelease]) : "release type " + ToString(nRelease)) + ")";
}

/*static*/ std::string CMXFParser::Rational(DWORD nNum, DWORD nDen)
{
	std::string s = ToString(nNum) + "/" + ToString(nDen);
	if (nDen > 1 && nNum % nDen != 0)
		s += " (" + CFLACParser::Fixed((double)nNum / nDen, 3) + ")";
	return s;
}

/*static*/ std::string CMXFParser::Timecode(long long nFrames, DWORD nBase, bool bDrop)
{
	if (nBase == 0)
		return "(rounded timecode base 0)";
	std::string sSign;
	if (nFrames < 0) {
		sSign = "-";
		nFrames = (nFrames == LLONG_MIN ? LLONG_MAX : -nFrames);
	}
	if (bDrop && (nBase == 30 || nBase == 60)) {
		// drop frame: frame numbers 0,1 (0..3 at 60) are skipped every minute except every tenth minute
		const long long nDrop = (nBase == 30 ? 2 : 4);
		const long long nPer10 = (long long)nBase * 600 - nDrop * 9;
		const long long nPerMin = (long long)nBase * 60 - nDrop;
		const long long d = nFrames / nPer10, m = nFrames % nPer10;
		nFrames += nDrop * 9 * d + (m > nDrop ? nDrop * ((m - nDrop) / nPerMin) : 0);
	}
	const long long ff = nFrames % nBase, ss = (nFrames / nBase) % 60, mm = (nFrames / nBase / 60) % 60, hh = nFrames / nBase / 3600;
	std::stringstream s;
	s.fill('0');
	s << sSign << std::setw(2) << hh << ':' << std::setw(2) << mm << ':' << std::setw(2) << ss << (bDrop ? ';' : ':') << std::setw(2) << ff;
	return s.str();
}

/*static*/ std::string CMXFParser::OPName(const BYTE* p)
{
	static constexpr BYTE s_aOP[12] = { 0x06, 0x0e, 0x2b, 0x34, 0x04, 0x01, 0x01, 0x01, 0x0d, 0x01, 0x02, 0x01 };
	if (!ULMatch(p, s_aOP, 12))
		return std::string();
	if (p[12] == 0x10)
		return "OP-Atom";
	if (p[12] >= 1 && p[12] <= 3 && p[13] >= 1 && p[13] <= 3) {
		std::string s = "OP" + ToString((unsigned)p[12]) + (char)('a' + p[13] - 1);
		const BYTE q = p[14];
		if (q & 0x01) // qualifier bits are valid
			s += std::string(" (") + ((q & 0x02) ? "external" : "internal") + " essence, " + ((q & 0x04) ? "non-stream" : "stream") + " file, "
				+ ((q & 0x08) ? "multi-track" : "uni-track") + ")";
		return s;
	}
	return std::string();
}

/*static*/ std::string CMXFParser::EssenceContainerName(const BYTE* p)
{
	static constexpr BYTE s_aGC[12] = { 0x06, 0x0e, 0x2b, 0x34, 0x04, 0x01, 0x01, 0x01, 0x0d, 0x01, 0x03, 0x01 };
	if (ULMatch(p, s_aGC, 12) && p[12] == 0x02) {
		const BYTE m = p[13], b14 = p[14], b15 = p[15];
		auto Wrap = [b15]() { return b15 == 0x01 ? std::string(", frame-wrapped") : b15 == 0x02 ? std::string(", clip-wrapped") : b15 == 0x03 ? std::string(", custom-wrapped") : std::string(); };
		switch (m) {
		case 0x01: {
			static constexpr const char* s_aD10[] = { "50 Mbit/s 625/50", "50 Mbit/s 525/59.94", "40 Mbit/s 625/50", "40 Mbit/s 525/59.94", "30 Mbit/s 625/50", "30 Mbit/s 525/59.94" };
			return "D-10 (IMX) " + (b14 >= 1 && b14 <= 6 ? std::string(s_aD10[b14 - 1]) : "mapping " + ToString((unsigned)b14)) + (b15 == 0x7f ? ", extended template" : ", defined template");
		}
		case 0x02: return "DV-DIF" + Wrap();
		case 0x03: return "D-11 (HDCAM)" + Wrap();
		case 0x04: return "MPEG elementary stream (stream id 0x" + ToHexString(b14) + ")" + Wrap();
		case 0x05: return "uncompressed picture" + std::string(b15 == 0x01 ? ", frame-wrapped" : b15 == 0x02 ? ", clip-wrapped" : b15 == 0x03 ? ", line-wrapped" : "");
		case 0x06: {
			static constexpr const char* s_aAES[] = { "BWF frame-wrapped", "BWF clip-wrapped", "AES3 frame-wrapped", "AES3 clip-wrapped", nullptr, nullptr, nullptr, "BWF custom-wrapped", "AES3 custom-wrapped" };
			return "AES3/BWF audio, " + (b14 >= 1 && b14 <= 9 && s_aAES[b14 - 1] ? std::string(s_aAES[b14 - 1]) : "mapping " + ToString((unsigned)b14));
		}
		case 0x07: return "MPEG PES (stream id 0x" + ToHexString(b14) + ")" + Wrap();
		case 0x08: return "MPEG PS" + Wrap();
		case 0x09: return "MPEG TS" + Wrap();
		case 0x0a: return "A-law audio" + Wrap();
		case 0x0b: return "encrypted essence (SMPTE 429-6)";
		case 0x0c: return "JPEG 2000" + std::string(b14 == 0x01 ? ", frame-wrapped" : b14 == 0x02 ? ", clip-wrapped" : "");
		case 0x0d: return "VBI data (SMPTE 436)";
		case 0x0e: return "ANC data (SMPTE 436)";
		case 0x0f: return "AVC NAL unit stream" + Wrap();
		case 0x10: return "AVC byte stream (stream id 0x" + ToHexString(b14) + ")" + Wrap();
		case 0x11: return "VC-3 (DNxHD/DNxHR)" + std::string(b14 == 0x01 ? ", frame-wrapped" : b14 == 0x02 ? ", clip-wrapped" : "");
		case 0x12: return "VC-1" + std::string(b14 == 0x01 ? ", frame-wrapped" : b14 == 0x02 ? ", clip-wrapped" : "");
		case 0x13: return "Timed Text";
		case 0x1c: return "Apple ProRes (RDD 44)" + std::string(b14 == 0x01 ? ", frame-wrapped" : b14 == 0x02 ? ", clip-wrapped" : "");
		case 0x7f: return "generic container, multiple wrappings";
		default: return "generic container mapping 0x" + ToHexString(m);
		}
	}
	if (memcmp(p, s_aULPrefix, 4) == 0 && p[4] == 0x04 && p[8] == 0x0e && p[10] == 0x03)
		return "private essence container (org " + ToString((unsigned)p[9]) + ")";
	return std::string();
}

/*static*/ std::string CMXFParser::CodingName(const BYTE* p)
{
	if (memcmp(p, s_aULPrefix, 4) != 0 || p[4] != 0x04)
		return std::string();
	if (p[8] == 0x04 && p[9] == 0x01 && p[10] == 0x02 && p[11] == 0x02) { // compressed picture coding
		if (p[12] == 0x01 && p[13] == 0x02 && p[14] == 0x01) {
			static constexpr const char* s_aD10[] = { "50 Mbit/s 625/50", "50 Mbit/s 525/59.94", "40 Mbit/s 625/50", "40 Mbit/s 525/59.94", "30 Mbit/s 625/50", "30 Mbit/s 525/59.94" };
			return "MPEG-2 D-10 (IMX) " + (p[15] >= 1 && p[15] <= 6 ? std::string(s_aD10[p[15] - 1]) : "variant " + ToString((unsigned)p[15]));
		}
		if (p[12] == 0x01 && p[13] >= 0x01 && p[13] <= 0x05) {
			static constexpr const char* s_aPL[] = { "MP@ML", "422P@ML", "MP@HL", "422P@HL", "MP@H-14" };
			std::string s = "MPEG-2 " + std::string(s_aPL[p[13] - 1]);
			const BYTE g = p[14];
			if (p[13] == 0x01)
				s += (g == 0x10 ? " I-frame" : g == 0x11 ? " long GOP" : "");
			else
				s += (g == 0x02 ? " I-frame" : g == 0x03 ? " long GOP" : "");
			return s;
		}
		if (p[12] == 0x01 && p[13] == 0x20)
			return "MPEG-4 Visual";
		if (p[12] == 0x01 && (p[13] == 0x31 || p[13] == 0x32)) {
			std::string s = "H.264/AVC";
			if ((p[14] & 0xf0) == 0x20)
				s += " High 10 Intra (AVC-Intra 50 class)";
			else if ((p[14] & 0xf0) == 0x30)
				s += " High 4:2:2 Intra (AVC-Intra 100/200 class)";
			else if (p[14])
				s += " (variant 0x" + ToHexString(p[14]) + ")";
			return s;
		}
		if (p[12] == 0x02)
			return (p[13] == 0x01 ? "DV (IEC 61834)" : p[13] == 0x02 ? "DV-based (SMPTE 314M, DVCPRO)" : "DV family");
		if (p[12] == 0x03 && p[13] == 0x01)
			return "JPEG 2000" + std::string(p[15] == 0x03 ? " (2K digital cinema)" : p[15] == 0x04 ? " (4K digital cinema)" : "");
		if (p[12] == 0x03 && p[13] == 0x06) {
			static constexpr const char* s_aPR[] = { "422 Proxy", "422 LT", "422", "422 HQ", "4444", "4444 XQ" };
			return "Apple ProRes " + (p[14] >= 1 && p[14] <= 6 ? std::string(s_aPR[p[14] - 1]) : "variant " + ToString((unsigned)p[14]));
		}
		if (p[12] == 0x71)
			return "VC-3 (DNxHD/DNxHR), variant " + ToString((unsigned)p[13]);
		return "compressed picture coding";
	}
	if (p[8] == 0x04 && p[9] == 0x01 && p[10] == 0x02 && p[11] == 0x01)
		return "uncompressed picture coding";
	if (p[8] == 0x04 && p[9] == 0x02 && p[10] == 0x02 && p[11] == 0x01)
		return "uncompressed PCM sound";
	if (p[8] == 0x04 && p[9] == 0x02 && p[10] == 0x02 && p[11] == 0x02) {
		if (p[12] == 0x03 && p[13] == 0x01)
			return "A-law / companded audio";
		if (p[12] == 0x03 && p[13] == 0x02)
			return "compressed audio (MPEG/Dolby, variant 0x" + ToHexString(p[14]) + ")";
		return "compressed sound coding";
	}
	if (p[8] == 0x04 && p[9] == 0x01 && p[10] == 0x01 && p[11] == 0x01) {
		if (p[12] == 0x01) {
			static constexpr const char* s_aTC[] = { "BT.470", "BT.709", "SMPTE 240M", "SMPTE 274M/296M", "BT.1361", "linear", "SMPTE DC28 (DCDM)",
				"IEC 61966-2-4 (xvYCC)", "BT.2020", "SMPTE ST 2084 (PQ)", "BT.2100 HLG", "gamma 2.6", "sRGB/sYCC" };
			return "transfer characteristic " + (p[13] >= 1 && p[13] <= 13 ? std::string(s_aTC[p[13] - 1]) : ToString((unsigned)p[13]));
		}
		if (p[12] == 0x02) {
			static constexpr const char* s_aCE[] = { "BT.601", "BT.709", "SMPTE 240M", "YCgCo", "GBR", "BT.2020 non-constant luminance", "BT.2020 constant luminance" };
			return "coding equations " + (p[13] >= 1 && p[13] <= 7 ? std::string(s_aCE[p[13] - 1]) : ToString((unsigned)p[13]));
		}
		if (p[12] == 0x03) {
			static constexpr const char* s_aCP[] = { "SMPTE 170M", "BT.470 625", "BT.709", "BT.2020", "DCI-P3", "P3 D65" };
			return "color primaries " + (p[13] >= 1 && p[13] <= 6 ? std::string(s_aCP[p[13] - 1]) : ToString((unsigned)p[13]));
		}
	}
	if (p[8] == 0x04 && p[9] == 0x02 && p[10] == 0x02 && p[11] == 0x10) {
		if (p[12] == 0x04 && p[13] == 0x01)
			return "channel assignment: MCA labels (SMPTE ST 377-4)";
		return "channel assignment " + Hex(p + 12, 4, 4);
	}
	if (p[8] == 0x0d && p[9] == 0x01 && p[10] == 0x04)
		return "descriptive metadata scheme (SMPTE, " + Hex(p + 11, 5, 5) + ")";
	if (p[8] == 0x0d && p[9] == 0x01 && p[10] == 0x07 && p[11] == 0x01)
		return "AMWA descriptive metadata scheme (" + Hex(p + 12, 4, 4) + (p[12] == 0x0b ? ", AS-11" : "") + ")";
	if (p[8] == 0x0e)
		return "private label (org " + ToString((unsigned)p[9]) + ")";
	return std::string();
}

/*static*/ int CMXFParser::DataDefKind(const UL& ul)
{
	const BYTE* p = ul.data();
	// legacy AAF data definition AUIDs (Avid), stored byte-swapped: 80 7d/7f 00 60 08 14 3e 6f | Data1 Data2 Data3
	static constexpr BYTE s_aAAF[6] = { 0x00, 0x60, 0x08, 0x14, 0x3e, 0x6f };
	if (p[0] == 0x80 && (p[1] == 0x7d || p[1] == 0x7f) && memcmp(p + 2, s_aAAF, 6) == 0) {
		const DWORD nData1 = MXFBE32(p + 8);
		return nData1 == 0x6f3c8ce1 ? 1 : nData1 == 0x78e1ebe1 ? 2 : nData1 == 0x7f275e81 ? 4 : 0; // DDEF_Picture, DDEF_Sound, DDEF_Timecode
	}
	if (memcmp(p, s_aULPrefix, 4) != 0 || p[8] != 0x01 || p[9] != 0x03 || p[10] != 0x02)
		return 0;
	if (p[11] == 0x02 && p[12] >= 0x01 && p[12] <= 0x03)
		return p[12]; // picture, sound, data
	if (p[11] == 0x01 && p[12] >= 0x01 && p[12] <= 0x03)
		return 4; // timecode (12M, 12M with user bits, 309M)
	if (p[11] == 0x01 && p[12] == 0x10)
		return 5;
	return 0;
}

/*static*/ std::string CMXFParser::KindName(int nKind)
{
	switch (nKind) {
	case 1: return "Picture";
	case 2: return "Sound";
	case 3: return "Data";
	case 4: return "Timecode";
	case 5: return "Descriptive Metadata";
	default: return "Unknown";
	}
}

/*static*/ std::string CMXFParser::DataDefName(const BYTE* p)
{
	UL ul;
	memcpy(ul.data(), p, 16);
	const int n = DataDefKind(ul);
	return n ? KindName(n) : std::string();
}

/*static*/ std::string CMXFParser::ULName(const UL& ul)
{
	const BYTE* p = ul.data();
	std::string s = OPName(p);
	if (s.empty())
		s = EssenceContainerName(p);
	if (s.empty())
		s = CodingName(p);
	if (s.empty())
		s = DataDefName(p);
	return s;
}

/*static*/ std::string CMXFParser::ULWithName(const UL& ul)
{
	const std::string s = ULName(ul);
	return ULToString(ul.data()) + (s.empty() ? "" : " (" + s + ")");
}

/*static*/ std::string CMXFParser::AVCProfileName(DWORD n)
{
	switch (n) {
	case 66: return "Baseline";
	case 77: return "Main";
	case 88: return "Extended";
	case 100: return "High";
	case 110: return "High 10";
	case 122: return "High 4:2:2";
	case 244: return "High 4:4:4 Predictive";
	case 44: return "CAVLC 4:4:4 Intra";
	default: {
		const char* s = codec::AvcProfileName(n);
		return s ? std::string(s) : "profile " + ToString(n);
		}
	}
}

/*static*/ std::string CMXFParser::RsizName(DWORD n)
{
	switch (n) {
	case 0: return "JPEG 2000 Part 1";
	case 1: return "Profile 0";
	case 2: return "Profile 1";
	case 3: return "DCI 2K";
	case 4: return "DCI 4K";
	default: break;
	}
	if ((n & 0xff00) == 0x0100)
		return "broadcast contribution profile, level " + ToString(n & 0x0f);
	if ((n & 0xff00) == 0x0400)
		return "IMF profile";
	if ((n & 0xff00) == 0x0500)
		return "IMF profile";
	return "Rsiz 0x" + ToHexString((WORD)n);
}

/*static*/ std::string CMXFParser::DNxCIDName(DWORD n)
{
	switch (n) {
	case 1235: return "DNxHD 1080p 10 bit 220x/175x/185x/365x";
	case 1237: return "DNxHD 1080p 8 bit 115/120/145";
	case 1238: return "DNxHD 1080p 8 bit 175/185/220";
	case 1241: return "DNxHD 1080i 10 bit 185x/220x";
	case 1242: return "DNxHD 1080i 8 bit 120/145";
	case 1243: return "DNxHD 1080i 8 bit 185/220";
	case 1244: return "DNxHD 1080i 1440 8 bit 120/145";
	case 1250: return "DNxHD 720p 10 bit 90x/180x/220x";
	case 1251: return "DNxHD 720p 8 bit 90/180/220";
	case 1252: return "DNxHD 720p 8 bit 60/75/110";
	case 1253: return "DNxHD 1080p 8 bit 36/45";
	case 1256: return "DNxHD 1080p 4:4:4 10 bit 350x/440x";
	case 1258: return "DNxHD 720p 8 bit 45/60";
	case 1259: return "DNxHD 1080p 1440 8 bit 63/85";
	case 1260: return "DNxHD 1080i 1440 8 bit 80/100";
	case 1270: return "DNxHR 444";
	case 1271: return "DNxHR HQX";
	case 1272: return "DNxHR HQ";
	case 1273: return "DNxHR SQ";
	case 1274: return "DNxHR LB";
	default: return "CID " + ToString(n);
	}
}

/*static*/ std::string CMXFParser::ElementName(const BYTE* k)
{
	const BYTE nItem = k[12], nType = k[14];
	std::string sItem;
	switch (nItem) {
	case 0x04: sItem = "CP system item"; break;
	case 0x05: sItem = "CP picture"; break;
	case 0x06: sItem = "CP sound"; break;
	case 0x07: sItem = "CP data"; break;
	case 0x14: sItem = "GC system item"; break;
	case 0x15: sItem = "GC picture"; break;
	case 0x16: sItem = "GC sound"; break;
	case 0x17: sItem = "GC data"; break;
	case 0x18: sItem = "GC compound"; break;
	default: sItem = "item type 0x" + ToHexString(nItem); break;
	}
	const char* s = nullptr;
	if (nItem == 0x05 && nType == 0x01)
		s = "D-10 MPEG-2 picture";
	else if (nItem == 0x06 && nType == 0x10)
		s = "D-10 8-channel AES3";
	else if (nItem == 0x07 && nType == 0x01)
		s = "VBI/ANC data";
	else if (nItem == 0x15) {
		switch (nType) {
		case 0x02: s = "uncompressed, frame-wrapped"; break;
		case 0x03: s = "uncompressed, clip-wrapped"; break;
		case 0x04: s = "uncompressed, line-wrapped"; break;
		case 0x05: s = "MPEG/AVC, frame-wrapped"; break;
		case 0x06: s = "MPEG/AVC, clip-wrapped"; break;
		case 0x07: s = "MPEG/AVC, custom-wrapped"; break;
		case 0x08: s = "JPEG 2000, frame-wrapped"; break;
		case 0x09: s = "JPEG 2000, clip-wrapped"; break;
		case 0x0c: s = "VC-3, frame-wrapped"; break;
		case 0x0d: s = "VC-3, clip-wrapped"; break;
		case 0x17: s = "ProRes, frame-wrapped"; break;
		default: break;
		}
	} else if (nItem == 0x16) {
		switch (nType) {
		case 0x01: s = "BWF, frame-wrapped"; break;
		case 0x02: s = "BWF, clip-wrapped"; break;
		case 0x03: s = "AES3, frame-wrapped"; break;
		case 0x04: s = "AES3, clip-wrapped"; break;
		case 0x05: s = "MPEG audio, frame-wrapped"; break;
		case 0x0b: s = "BWF, custom-wrapped"; break;
		case 0x0c: s = "AES3, custom-wrapped"; break;
		case 0x0d: s = "A-law, frame-wrapped"; break;
		case 0x0e: s = "A-law, clip-wrapped"; break;
		default: break;
		}
	} else if (nItem == 0x17) {
		switch (nType) {
		case 0x01: s = "VBI (SMPTE 436), frame-wrapped"; break;
		case 0x02: s = "ANC (SMPTE 436), frame-wrapped"; break;
		default: break;
		}
	} else if (nItem == 0x18) {
		switch (nType) {
		case 0x01: s = "DV, frame-wrapped"; break;
		case 0x02: s = "DV, clip-wrapped"; break;
		default: break;
		}
	}
	return sItem + " " + (s ? std::string(s) : "element type 0x" + ToHexString(nType)) + ", track " + Hex32(MXFBE32(k + 12));
}

// -------------------------------------------------------------------------------------------------------------------------
// dictionaries

/*static*/ const CMXFParser::ITEMDEF* CMXFParser::FindItemDef(DWORD nId)
{
	using enum EITEM;
	static constexpr ITEMDEF s_aItems[] = {
		{ T_InstanceUID, UUID, "InstanceUID" }, { T_GenerationUID, UUID, "GenerationUID" }, { T_ObjectClass, EITEM::UL, "ObjectClass" },
		{ T_LastModifiedDate, TIMESTAMP, "LastModifiedDate" }, { T_Version, U16, "Version" }, { T_ObjectModelVersion, U32, "ObjectModelVersion" },
		{ T_PrimaryPackage, WEAKREF, "PrimaryPackage" }, { T_Identifications, STRONGREFARRAY, "Identifications" }, { T_ContentStorage, STRONGREF, "ContentStorage" },
		{ T_OperationalPattern, EITEM::UL, "OperationalPattern" }, { T_EssenceContainers, ULBATCH, "EssenceContainers" }, { T_DMSchemes, ULBATCH, "DMSchemes" },
		{ T_ThisGenerationUID, UUID, "ThisGenerationUID" }, { T_CompanyName, UTF16, "CompanyName" }, { T_ProductName, UTF16, "ProductName" },
		{ T_ProductVersion, VERSION, "ProductVersion" }, { T_VersionString, UTF16, "VersionString" }, { T_ProductUID, UUID, "ProductUID" },
		{ T_ModificationDate, TIMESTAMP, "ModificationDate" }, { T_ToolkitVersion, VERSION, "ToolkitVersion" }, { T_Platform, UTF16, "Platform" },
		{ T_Packages, STRONGREFARRAY, "Packages" }, { T_EssenceContainerData, STRONGREFARRAY, "EssenceContainerData" },
		{ T_LinkedPackageUID, UMID, "LinkedPackageUID" }, { T_IndexSID, U32, "IndexSID" }, { T_BodySID, U32, "BodySID" },
		{ T_PackageUID, UMID, "PackageUID" }, { T_PackageName, UTF16, "Name" }, { T_Tracks, STRONGREFARRAY, "Tracks" },
		{ T_PackageModifiedDate, TIMESTAMP, "PackageModifiedDate" }, { T_PackageCreationDate, TIMESTAMP, "PackageCreationDate" },
		{ T_UserComments, STRONGREFARRAY, "UserComments" }, { T_Descriptor, STRONGREF, "Descriptor" },
		{ T_TrackID, U32, "TrackID" }, { T_TrackName, UTF16, "TrackName" }, { T_Sequence, STRONGREF, "Sequence" }, { T_TrackNumber, U32, "TrackNumber" },
		{ T_EditRate, RATIONAL, "EditRate" }, { T_Origin, I64, "Origin" }, { T_EventEditRate, RATIONAL, "EventEditRate" }, { T_EventOrigin, I64, "EventOrigin" },
		{ T_DataDefinition, EITEM::UL, "DataDefinition" }, { T_Duration, I64, "Duration" }, { T_StructuralComponents, STRONGREFARRAY, "StructuralComponents" },
		{ T_StartPosition, I64, "StartPosition" }, { T_SourcePackageID, UMID, "SourcePackageID" }, { T_SourceTrackID, U32, "SourceTrackID" },
		{ T_StartTimecode, I64, "StartTimecode" }, { T_RoundedTimecodeBase, U16, "RoundedTimecodeBase" }, { T_DropFrame, BOOL, "DropFrame" },
		{ T_EventStartPosition, I64, "EventStartPosition" }, { T_EventComment, UTF16, "EventComment" }, { T_TrackIDs, U32BATCH, "TrackIDs" },
		{ T_DMFramework, STRONGREF, "DMFramework" }, { T_Choices, STRONGREFARRAY, "Choices" }, { T_StillFrame, STRONGREF, "StillFrame" },
		{ T_Locators, STRONGREFARRAY, "Locators" }, { T_LinkedTrackID, U32, "LinkedTrackID" }, { T_SampleRate, RATIONAL, "SampleRate" },
		{ T_ContainerDuration, I64, "ContainerDuration" }, { T_EssenceContainer, EITEM::UL, "EssenceContainer" }, { T_Codec, EITEM::UL, "Codec" },
		{ T_SignalStandard, U8, "SignalStandard" }, { T_FrameLayout, U8, "FrameLayout" }, { T_StoredWidth, U32, "StoredWidth" }, { T_StoredHeight, U32, "StoredHeight" },
		{ T_StoredF2Offset, I32, "StoredF2Offset" }, { T_SampledWidth, U32, "SampledWidth" }, { T_SampledHeight, U32, "SampledHeight" },
		{ T_SampledXOffset, I32, "SampledXOffset" }, { T_SampledYOffset, I32, "SampledYOffset" }, { T_DisplayHeight, U32, "DisplayHeight" },
		{ T_DisplayWidth, U32, "DisplayWidth" }, { T_DisplayXOffset, I32, "DisplayXOffset" }, { T_DisplayYOffset, I32, "DisplayYOffset" },
		{ T_DisplayF2Offset, I32, "DisplayF2Offset" }, { T_AspectRatio, RATIONAL, "AspectRatio" }, { T_ActiveFormatDescriptor, U8, "ActiveFormatDescriptor" },
		{ T_VideoLineMap, I32ARRAY, "VideoLineMap" }, { T_AlphaTransparency, U8, "AlphaTransparency" }, { T_TransferCharacteristic, EITEM::UL, "TransferCharacteristic" },
		{ T_ImageAlignmentOffset, U32, "ImageAlignmentOffset" }, { T_ImageStartOffset, U32, "ImageStartOffset" }, { T_ImageEndOffset, U32, "ImageEndOffset" },
		{ T_FieldDominance, U8, "FieldDominance" }, { T_PictureEssenceCoding, EITEM::UL, "PictureEssenceCoding" }, { T_CodingEquations, EITEM::UL, "CodingEquations" },
		{ T_ColorPrimaries, EITEM::UL, "ColorPrimaries" },
		{ T_ComponentDepth, U32, "ComponentDepth" }, { T_HorizontalSubsampling, U32, "HorizontalSubsampling" }, { T_VerticalSubsampling, U32, "VerticalSubsampling" },
		{ T_ColorSiting, U8, "ColorSiting" }, { T_ReversedByteOrder, BOOL, "ReversedByteOrder" }, { T_PaddingBits, I16, "PaddingBits" },
		{ T_AlphaSampleDepth, U32, "AlphaSampleDepth" }, { T_BlackRefLevel, U32, "BlackRefLevel" }, { T_WhiteRefLevel, U32, "WhiteRefLevel" }, { T_ColorRange, U32, "ColorRange" },
		{ T_ComponentMaxRef, U32, "ComponentMaxRef" }, { T_ComponentMinRef, U32, "ComponentMinRef" }, { T_AlphaMaxRef, U32, "AlphaMaxRef" }, { T_AlphaMinRef, U32, "AlphaMinRef" },
		{ T_ScanningDirection, U8, "ScanningDirection" }, { T_PixelLayout, RGBALAYOUT, "PixelLayout" }, { T_Palette, BYTES, "Palette" }, { T_PaletteLayout, RGBALAYOUT, "PaletteLayout" },
		{ T_AudioSamplingRate, RATIONAL, "AudioSamplingRate" }, { T_Locked, BOOL, "Locked" }, { T_AudioRefLevel, I8, "AudioRefLevel" },
		{ T_ElectroSpatialFormulation, U8, "ElectroSpatialFormulation" }, { T_ChannelCount, U32, "ChannelCount" }, { T_QuantizationBits, U32, "QuantizationBits" },
		{ T_DialNorm, I8, "DialNorm" }, { T_SoundEssenceCoding, EITEM::UL, "SoundEssenceCoding" }, { T_BlockAlign, U16, "BlockAlign" },
		{ T_SequenceOffset, U8, "SequenceOffset" }, { T_AvgBps, U32, "AvgBps" }, { T_ChannelAssignment, EITEM::UL, "ChannelAssignment" },
		{ T_Emphasis, U8, "Emphasis" }, { T_BlockStartOffset, U16, "BlockStartOffset" }, { T_AuxBitsMode, U8, "AuxBitsMode" },
		{ T_ChannelStatusMode, BYTES, "ChannelStatusMode" }, { T_FixedChannelStatusData, BYTES, "FixedChannelStatusData" }, { T_UserDataMode, BYTES, "UserDataMode" },
		{ T_FixedUserData, BYTES, "FixedUserData" }, { T_DataEssenceCoding, EITEM::UL, "DataEssenceCoding" }, { T_SubDescriptorUIDs, STRONGREFARRAY, "SubDescriptorUIDs" },
		{ T_URLString, UTF16, "URLString" }, { T_LocatorName, UTF16, "LocatorName" },
		{ T_IndexEditRate, RATIONAL, "IndexEditRate" }, { T_IndexStartPosition, I64, "IndexStartPosition" }, { T_IndexDuration, I64, "IndexDuration" },
		{ T_EditUnitByteCount, U32, "EditUnitByteCount" }, { T_SliceCount, U8, "SliceCount" }, { T_PosTableCount, U8, "PosTableCount" },
		{ T_DeltaEntryArray, BYTES, "DeltaEntryArray" }, { T_IndexEntryArray, BYTES, "IndexEntryArray" }, { T_ExtStartOffset, U64, "ExtStartOffset" },
		{ T_VBEByteCount, U64, "VBEByteCount" }, { T_SingleIndexLocation, U8, "SingleIndexLocation" }, { T_SingleEssenceLocation, U8, "SingleEssenceLocation" },
		{ T_ForwardIndexDirection, BOOL, "ForwardIndexDirection" },
		{ D_SubDescriptors, STRONGREFARRAY, "SubDescriptors" },
		{ D_MPEGSingleSequence, BOOL, "SingleSequence" }, { D_MPEGConstantBFrames, BOOL, "ConstantBFrames" }, { D_MPEGCodedContentType, U8, "CodedContentType" },
		{ D_MPEGLowDelay, BOOL, "LowDelay" }, { D_MPEGClosedGOP, BOOL, "ClosedGOP" }, { D_MPEGIdenticalGOP, BOOL, "IdenticalGOP" }, { D_MPEGMaxGOP, U16, "MaxGOP" },
		{ D_MPEGBPictureCount, U16, "BPictureCount" }, { D_MPEGProfileAndLevel, U8, "ProfileAndLevel" }, { D_MPEGBitRate, U32, "BitRate" },
		{ D_AVCDecodingDelay, U8, "AVCDecodingDelay" }, { D_AVCProfile, U8, "AVCProfile" }, { D_AVCProfileConstraint, U8, "AVCProfileConstraint" }, { D_AVCLevel, U8, "AVCLevel" },
		{ D_MCALabelDictionaryID, EITEM::UL, "MCALabelDictionaryID" }, { D_MCATagSymbol, UTF16, "MCATagSymbol" }, { D_MCATagName, UTF16, "MCATagName" },
		{ D_GroupOfSoundfieldGroupsLinkID, ULBATCH, "GroupOfSoundfieldGroupsLinkID" }, { D_MCALinkID, UUID, "MCALinkID" },
		{ D_SoundfieldGroupLinkID, UUID, "SoundfieldGroupLinkID" }, { D_MCAChannelID, U32, "MCAChannelID" }, { D_RFC5646SpokenLanguage, ASCII, "RFC5646SpokenLanguage" },
		{ D_J2KRsiz, U16, "Rsiz" }, { D_J2KXsiz, U32, "Xsiz" }, { D_J2KYsiz, U32, "Ysiz" }, { D_J2KXOsiz, U32, "XOsiz" }, { D_J2KYOsiz, U32, "YOsiz" },
		{ D_J2KXTsiz, U32, "XTsiz" }, { D_J2KYTsiz, U32, "YTsiz" }, { D_J2KXTOsiz, U32, "XTOsiz" }, { D_J2KYTOsiz, U32, "YTOsiz" }, { D_J2KCsiz, U16, "Csiz" },
		{ D_J2KPictureComponentSizing, J2KCOMPONENTS, "PictureComponentSizing" }, { D_J2KCodingStyleDefault, BYTES, "CodingStyleDefault" },
		{ D_J2KQuantizationDefault, BYTES, "QuantizationDefault" },
		{ D_MasteringDisplayPrimaries, PRIMARIES, "MasteringDisplayPrimaries" }, { D_MasteringDisplayWhitePoint, WHITEPOINT, "MasteringDisplayWhitePointChromaticity" },
		{ D_MasteringDisplayMaxLuminance, U32, "MasteringDisplayMaximumLuminance" }, { D_MasteringDisplayMinLuminance, U32, "MasteringDisplayMinimumLuminance" },
	};
	for (const ITEMDEF& d : s_aItems)
		if (d.nId == nId)
			return &d;
	return nullptr;
}

/*static*/ const CMXFParser::DYNDEF* CMXFParser::FindDynDef(const UL& ul)
{
	using enum EITEM;
	static constexpr DYNDEF s_aDyn[] = {
		{ { 0x06, 0x0e, 0x2b, 0x34, 0x01, 0x01, 0x01, 0x09, 0x06, 0x01, 0x01, 0x04, 0x06, 0x10, 0x00, 0x00 }, D_SubDescriptors, STRONGREFARRAY, nullptr },
		{ { 0x06, 0x0e, 0x2b, 0x34, 0x01, 0x01, 0x01, 0x05, 0x04, 0x01, 0x06, 0x02, 0x01, 0x02, 0x00, 0x00 }, D_MPEGSingleSequence, BOOL, nullptr },
		{ { 0x06, 0x0e, 0x2b, 0x34, 0x01, 0x01, 0x01, 0x05, 0x04, 0x01, 0x06, 0x02, 0x01, 0x03, 0x00, 0x00 }, D_MPEGConstantBFrames, BOOL, nullptr },
		{ { 0x06, 0x0e, 0x2b, 0x34, 0x01, 0x01, 0x01, 0x05, 0x04, 0x01, 0x06, 0x02, 0x01, 0x04, 0x00, 0x00 }, D_MPEGCodedContentType, U8, nullptr },
		{ { 0x06, 0x0e, 0x2b, 0x34, 0x01, 0x01, 0x01, 0x05, 0x04, 0x01, 0x06, 0x02, 0x01, 0x05, 0x00, 0x00 }, D_MPEGLowDelay, BOOL, nullptr },
		{ { 0x06, 0x0e, 0x2b, 0x34, 0x01, 0x01, 0x01, 0x05, 0x04, 0x01, 0x06, 0x02, 0x01, 0x06, 0x00, 0x00 }, D_MPEGClosedGOP, BOOL, nullptr },
		{ { 0x06, 0x0e, 0x2b, 0x34, 0x01, 0x01, 0x01, 0x05, 0x04, 0x01, 0x06, 0x02, 0x01, 0x07, 0x00, 0x00 }, D_MPEGIdenticalGOP, BOOL, nullptr },
		{ { 0x06, 0x0e, 0x2b, 0x34, 0x01, 0x01, 0x01, 0x05, 0x04, 0x01, 0x06, 0x02, 0x01, 0x08, 0x00, 0x00 }, D_MPEGMaxGOP, U16, nullptr },
		{ { 0x06, 0x0e, 0x2b, 0x34, 0x01, 0x01, 0x01, 0x05, 0x04, 0x01, 0x06, 0x02, 0x01, 0x09, 0x00, 0x00 }, D_MPEGBPictureCount, U16, nullptr },
		{ { 0x06, 0x0e, 0x2b, 0x34, 0x01, 0x01, 0x01, 0x05, 0x04, 0x01, 0x06, 0x02, 0x01, 0x0a, 0x00, 0x00 }, D_MPEGProfileAndLevel, U8, nullptr },
		{ { 0x06, 0x0e, 0x2b, 0x34, 0x01, 0x01, 0x01, 0x05, 0x04, 0x01, 0x06, 0x02, 0x01, 0x0b, 0x00, 0x00 }, D_MPEGBitRate, U32, nullptr },
		{ { 0x06, 0x0e, 0x2b, 0x34, 0x01, 0x01, 0x01, 0x0e, 0x04, 0x01, 0x06, 0x06, 0x01, 0x0e, 0x00, 0x00 }, D_AVCDecodingDelay, U8, nullptr },
		{ { 0x06, 0x0e, 0x2b, 0x34, 0x01, 0x01, 0x01, 0x0e, 0x04, 0x01, 0x06, 0x06, 0x01, 0x0a, 0x00, 0x00 }, D_AVCProfile, U8, nullptr },
		{ { 0x06, 0x0e, 0x2b, 0x34, 0x01, 0x01, 0x01, 0x0e, 0x04, 0x01, 0x06, 0x06, 0x01, 0x0b, 0x00, 0x00 }, D_AVCProfileConstraint, U8, nullptr },
		{ { 0x06, 0x0e, 0x2b, 0x34, 0x01, 0x01, 0x01, 0x0e, 0x04, 0x01, 0x06, 0x06, 0x01, 0x0d, 0x00, 0x00 }, D_AVCLevel, U8, nullptr },
		{ { 0x06, 0x0e, 0x2b, 0x34, 0x01, 0x01, 0x01, 0x0e, 0x01, 0x03, 0x07, 0x01, 0x01, 0x00, 0x00, 0x00 }, D_MCALabelDictionaryID, EITEM::UL, nullptr },
		{ { 0x06, 0x0e, 0x2b, 0x34, 0x01, 0x01, 0x01, 0x0e, 0x01, 0x03, 0x07, 0x01, 0x02, 0x00, 0x00, 0x00 }, D_MCATagSymbol, UTF16, nullptr },
		{ { 0x06, 0x0e, 0x2b, 0x34, 0x01, 0x01, 0x01, 0x0e, 0x01, 0x03, 0x07, 0x01, 0x03, 0x00, 0x00, 0x00 }, D_MCATagName, UTF16, nullptr },
		{ { 0x06, 0x0e, 0x2b, 0x34, 0x01, 0x01, 0x01, 0x0e, 0x01, 0x03, 0x07, 0x01, 0x04, 0x00, 0x00, 0x00 }, D_GroupOfSoundfieldGroupsLinkID, ULBATCH, nullptr },
		{ { 0x06, 0x0e, 0x2b, 0x34, 0x01, 0x01, 0x01, 0x0e, 0x01, 0x03, 0x07, 0x01, 0x05, 0x00, 0x00, 0x00 }, D_MCALinkID, UUID, nullptr },
		{ { 0x06, 0x0e, 0x2b, 0x34, 0x01, 0x01, 0x01, 0x0e, 0x01, 0x03, 0x07, 0x01, 0x06, 0x00, 0x00, 0x00 }, D_SoundfieldGroupLinkID, UUID, nullptr },
		{ { 0x06, 0x0e, 0x2b, 0x34, 0x01, 0x01, 0x01, 0x0e, 0x01, 0x03, 0x04, 0x0a, 0x00, 0x00, 0x00, 0x00 }, D_MCAChannelID, U32, nullptr },
		{ { 0x06, 0x0e, 0x2b, 0x34, 0x01, 0x01, 0x01, 0x0d, 0x03, 0x01, 0x01, 0x02, 0x03, 0x15, 0x00, 0x00 }, D_RFC5646SpokenLanguage, ASCII, nullptr },
		{ { 0x06, 0x0e, 0x2b, 0x34, 0x01, 0x01, 0x01, 0x0a, 0x04, 0x01, 0x06, 0x03, 0x01, 0x00, 0x00, 0x00 }, D_J2KRsiz, U16, nullptr },
		{ { 0x06, 0x0e, 0x2b, 0x34, 0x01, 0x01, 0x01, 0x0a, 0x04, 0x01, 0x06, 0x03, 0x02, 0x00, 0x00, 0x00 }, D_J2KXsiz, U32, nullptr },
		{ { 0x06, 0x0e, 0x2b, 0x34, 0x01, 0x01, 0x01, 0x0a, 0x04, 0x01, 0x06, 0x03, 0x03, 0x00, 0x00, 0x00 }, D_J2KYsiz, U32, nullptr },
		{ { 0x06, 0x0e, 0x2b, 0x34, 0x01, 0x01, 0x01, 0x0a, 0x04, 0x01, 0x06, 0x03, 0x04, 0x00, 0x00, 0x00 }, D_J2KXOsiz, U32, nullptr },
		{ { 0x06, 0x0e, 0x2b, 0x34, 0x01, 0x01, 0x01, 0x0a, 0x04, 0x01, 0x06, 0x03, 0x05, 0x00, 0x00, 0x00 }, D_J2KYOsiz, U32, nullptr },
		{ { 0x06, 0x0e, 0x2b, 0x34, 0x01, 0x01, 0x01, 0x0a, 0x04, 0x01, 0x06, 0x03, 0x06, 0x00, 0x00, 0x00 }, D_J2KXTsiz, U32, nullptr },
		{ { 0x06, 0x0e, 0x2b, 0x34, 0x01, 0x01, 0x01, 0x0a, 0x04, 0x01, 0x06, 0x03, 0x07, 0x00, 0x00, 0x00 }, D_J2KYTsiz, U32, nullptr },
		{ { 0x06, 0x0e, 0x2b, 0x34, 0x01, 0x01, 0x01, 0x0a, 0x04, 0x01, 0x06, 0x03, 0x08, 0x00, 0x00, 0x00 }, D_J2KXTOsiz, U32, nullptr },
		{ { 0x06, 0x0e, 0x2b, 0x34, 0x01, 0x01, 0x01, 0x0a, 0x04, 0x01, 0x06, 0x03, 0x09, 0x00, 0x00, 0x00 }, D_J2KYTOsiz, U32, nullptr },
		{ { 0x06, 0x0e, 0x2b, 0x34, 0x01, 0x01, 0x01, 0x0a, 0x04, 0x01, 0x06, 0x03, 0x0a, 0x00, 0x00, 0x00 }, D_J2KCsiz, U16, nullptr },
		{ { 0x06, 0x0e, 0x2b, 0x34, 0x01, 0x01, 0x01, 0x0a, 0x04, 0x01, 0x06, 0x03, 0x0b, 0x00, 0x00, 0x00 }, D_J2KPictureComponentSizing, J2KCOMPONENTS, nullptr },
		{ { 0x06, 0x0e, 0x2b, 0x34, 0x01, 0x01, 0x01, 0x0a, 0x04, 0x01, 0x06, 0x03, 0x0c, 0x00, 0x00, 0x00 }, D_J2KCodingStyleDefault, BYTES, nullptr },
		{ { 0x06, 0x0e, 0x2b, 0x34, 0x01, 0x01, 0x01, 0x0a, 0x04, 0x01, 0x06, 0x03, 0x0d, 0x00, 0x00, 0x00 }, D_J2KQuantizationDefault, BYTES, nullptr },
		{ { 0x06, 0x0e, 0x2b, 0x34, 0x01, 0x01, 0x01, 0x0e, 0x04, 0x20, 0x04, 0x01, 0x01, 0x01, 0x00, 0x00 }, D_MasteringDisplayPrimaries, PRIMARIES, nullptr },
		{ { 0x06, 0x0e, 0x2b, 0x34, 0x01, 0x01, 0x01, 0x0e, 0x04, 0x20, 0x04, 0x01, 0x01, 0x02, 0x00, 0x00 }, D_MasteringDisplayWhitePoint, WHITEPOINT, nullptr },
		{ { 0x06, 0x0e, 0x2b, 0x34, 0x01, 0x01, 0x01, 0x0e, 0x04, 0x20, 0x04, 0x01, 0x01, 0x03, 0x00, 0x00 }, D_MasteringDisplayMaxLuminance, U32, nullptr },
		{ { 0x06, 0x0e, 0x2b, 0x34, 0x01, 0x01, 0x01, 0x0e, 0x04, 0x20, 0x04, 0x01, 0x01, 0x04, 0x00, 0x00 }, D_MasteringDisplayMinLuminance, U32, nullptr },
	};
	for (const DYNDEF& d : s_aDyn)
		if (ULMatch(d.ul, ul.data(), 16))
			return &d;
	return nullptr;
}

/*static*/ std::string CMXFParser::SetTypeName(const UL& key, ESET& e)
{
	static constexpr SETDEF s_aSets[] = {
		{ 0x2f, ESET::PREFACE, "Preface" }, { 0x30, ESET::IDENTIFICATION, "Identification" }, { 0x18, ESET::CONTENTSTORAGE, "ContentStorage" },
		{ 0x23, ESET::ESSENCECONTAINERDATA, "EssenceContainerData" }, { 0x36, ESET::MATERIALPACKAGE, "MaterialPackage" }, { 0x37, ESET::SOURCEPACKAGE, "SourcePackage" },
		{ 0x3b, ESET::TRACK, "TimelineTrack" }, { 0x39, ESET::EVENTTRACK, "EventTrack" }, { 0x3a, ESET::STATICTRACK, "StaticTrack" },
		{ 0x0f, ESET::SEQUENCE, "Sequence" }, { 0x11, ESET::SOURCECLIP, "SourceClip" }, { 0x14, ESET::TIMECODE, "TimecodeComponent" },
		{ 0x41, ESET::DMSEGMENT, "DMSegment" }, { 0x45, ESET::DMSOURCECLIP, "DMSourceClip" }, { 0x09, ESET::FILLER, "Filler" },
		{ 0x05, ESET::ESSENCEGROUP, "EssenceGroup" }, { 0x25, ESET::FILEDESCRIPTOR, "FileDescriptor" },
		{ 0x27, ESET::PICTUREDESCRIPTOR, "GenericPictureEssenceDescriptor" }, { 0x28, ESET::CDCIDESCRIPTOR, "CDCIEssenceDescriptor" },
		{ 0x29, ESET::RGBADESCRIPTOR, "RGBAEssenceDescriptor" }, { 0x42, ESET::SOUNDDESCRIPTOR, "GenericSoundEssenceDescriptor" },
		{ 0x43, ESET::DATADESCRIPTOR, "GenericDataEssenceDescriptor" }, { 0x44, ESET::MULTIPLEDESCRIPTOR, "MultipleDescriptor" },
		{ 0x32, ESET::NETWORKLOCATOR, "NetworkLocator" }, { 0x33, ESET::TEXTLOCATOR, "TextLocator" }, { 0x47, ESET::AES3DESCRIPTOR, "AES3PCMDescriptor" },
		{ 0x48, ESET::WAVEDESCRIPTOR, "WaveAudioDescriptor" }, { 0x51, ESET::MPEG2VIDEODESCRIPTOR, "MPEG2VideoDescriptor" },
		{ 0x5b, ESET::VBIDESCRIPTOR, "VBIDataDescriptor" }, { 0x5c, ESET::ANCDESCRIPTOR, "ANCDataDescriptor" },
		{ 0x5a, ESET::J2KSUBDESCRIPTOR, "JPEG2000PictureSubDescriptor" }, { 0x6b, ESET::MCACHANNEL, "AudioChannelLabelSubDescriptor" },
		{ 0x6c, ESET::MCASOUNDFIELD, "SoundfieldGroupLabelSubDescriptor" }, { 0x6d, ESET::MCAGROUP, "GroupOfSoundfieldGroupsLabelSubDescriptor" },
		{ 0x6e, ESET::AVCSUBDESCRIPTOR, "AVCSubDescriptor" }, { 0x3f, ESET::UNKNOWN, "TaggedValue" }, { 0x2e, ESET::OTHERDESCRIPTOR, "TapeDescriptor" },
		{ 0x67, ESET::OTHERDESCRIPTOR, "ContainerConstraintsSubDescriptor" },
		// AAF dictionary objects (Avid), referenced from Preface.Dictionary
		{ 0x1b, ESET::UNKNOWN, "DataDefinition" }, { 0x1c, ESET::UNKNOWN, "OperationDefinition" }, { 0x1d, ESET::UNKNOWN, "ParameterDefinition" },
		{ 0x1e, ESET::UNKNOWN, "PluginDefinition" }, { 0x1f, ESET::UNKNOWN, "CodecDefinition" }, { 0x20, ESET::UNKNOWN, "ContainerDefinition" },
		{ 0x21, ESET::UNKNOWN, "InterpolationDefinition" }, { 0x22, ESET::UNKNOWN, "Dictionary" }, { 0x4c, ESET::UNKNOWN, "TaggedValueDefinition" },
		{ 0x4d, ESET::UNKNOWN, "KLVDataDefinition" },
	};
	e = ESET::UNKNOWN;
	if (ULMatch(key.data(), s_aSetKey, 14) && key[15] == 0x00) {
		for (const SETDEF& d : s_aSets)
			if (d.nKey14 == key[14]) {
				e = d.eSet;
				return d.sName;
			}
		return "structural set 0x" + ToHexString(key[14]);
	}
	if (memcmp(key.data(), s_aULPrefix, 4) == 0 && key[8] == 0x0d && key[9] == 0x01 && (key[10] == 0x04 || key[10] == 0x07)) {
		e = ESET::DM;
		if (key[10] == 0x07 && key[11] == 0x01 && key[12] == 0x0b)
			return "AMWA AS-11 DM set " + Hex(key.data() + 13, 2, 2);
		if (key[10] == 0x07)
			return "AMWA DM set " + Hex(key.data() + 11, 4, 4);
		return "descriptive metadata set " + Hex(key.data() + 11, 4, 4);
	}
	return "unknown set";
}

// -------------------------------------------------------------------------------------------------------------------------
// local set access

/*static*/ const CMXFParser::PROP* CMXFParser::FindProp(const SET& s, DWORD nId)
{
	for (const PROP& p : s.vProps)
		if (p.nId == nId)
			return &p;
	return nullptr;
}

/*static*/ bool CMXFParser::GetUInt(const SET& s, DWORD nId, QWORD& n)
{
	const PROP* p = FindProp(s, nId);
	if (!p)
		return false;
	const BYTE* b = s.v.data() + p->nOffset;
	switch (p->nLen) {
	case 1: n = b[0]; return true;
	case 2: n = MXFBE16(b); return true;
	case 4: n = MXFBE32(b); return true;
	case 8: n = MXFBE64(b); return true;
	default: return false;
	}
}

/*static*/ bool CMXFParser::GetInt(const SET& s, DWORD nId, long long& n)
{
	const PROP* p = FindProp(s, nId);
	if (!p)
		return false;
	const BYTE* b = s.v.data() + p->nOffset;
	switch (p->nLen) {
	case 1: n = (signed char)b[0]; return true;
	case 2: n = (short)MXFBE16(b); return true;
	case 4: n = (int)MXFBE32(b); return true;
	case 8: n = (long long)MXFBE64(b); return true;
	default: return false;
	}
}

/*static*/ bool CMXFParser::GetRational(const SET& s, DWORD nId, DWORD& nNum, DWORD& nDen)
{
	const PROP* p = FindProp(s, nId);
	if (!p || p->nLen != 8)
		return false;
	nNum = MXFBE32(s.v.data() + p->nOffset);
	nDen = MXFBE32(s.v.data() + p->nOffset + 4);
	return true;
}

/*static*/ bool CMXFParser::GetUL(const SET& s, DWORD nId, UL& ul)
{
	const PROP* p = FindProp(s, nId);
	if (!p || p->nLen != 16)
		return false;
	memcpy(ul.data(), s.v.data() + p->nOffset, 16);
	return true;
}

/*static*/ bool CMXFParser::GetUMID(const SET& s, DWORD nId, std::array<BYTE, 32>& umid)
{
	const PROP* p = FindProp(s, nId);
	if (!p || p->nLen != 32)
		return false;
	memcpy(umid.data(), s.v.data() + p->nOffset, 32);
	return true;
}

/*static*/ bool CMXFParser::GetString(const SET& s, DWORD nId, std::string& str)
{
	const PROP* p = FindProp(s, nId);
	if (!p)
		return false;
	str = Utf16BE(s.v.data() + p->nOffset, p->nLen);
	return true;
}

/*static*/ void CMXFParser::GetRefs(const SET& s, DWORD nId, std::vector<UL>& v)
{
	v.clear();
	const PROP* p = FindProp(s, nId);
	if (!p)
		return;
	const BYTE* b = s.v.data() + p->nOffset;
	if (p->nLen == 16) {
		UL ul;
		memcpy(ul.data(), b, 16);
		v.push_back(ul);
		return;
	}
	if (p->nLen < 8)
		return;
	const DWORD nCount = MXFBE32(b), nSize = MXFBE32(b + 4);
	if (nSize != 16)
		return;
	for (DWORD i = 0; i < nCount && 8 + (QWORD)(i + 1) * 16 <= p->nLen; ++i) {
		UL ul;
		memcpy(ul.data(), b + 8 + (size_t)i * 16, 16);
		v.push_back(ul);
	}
}

std::string CMXFParser::FormatValue(DWORD nId, EITEM e, const BYTE* p, DWORD n) const
{
	auto Bad = [&]() { return "(unexpected size " + ToString(n) + ") " + Hex(p, n, 32); };
	switch (e) {
	case EITEM::U8: case EITEM::I8: case EITEM::BOOL: {
		if (n != 1)
			return Bad();
		const DWORD v = p[0];
		if (e == EITEM::BOOL)
			return v ? "true" : "false";
		if (e == EITEM::I8)
			return ToString((int)(signed char)p[0]);
		std::string s = ToString(v);
		switch (nId) {
		case T_FrameLayout: {
			static constexpr const char* s_a[] = { "full frame", "separate fields", "single field", "mixed fields", "segmented frame" };
			s += " (" + (v < 5 ? std::string(s_a[v]) : std::string("reserved")) + ")";
			break;
		}
		case T_ColorSiting: {
			static constexpr const char* s_a[] = { "co-siting", "mid-point", "three-tap", "quincunx", "Rec. 601", "line alternating", "vertical mid-point" };
			s += " (" + (v < 7 ? std::string(s_a[v]) : v == 0xff ? std::string("unknown") : std::string("reserved")) + ")";
			break;
		}
		case T_SignalStandard: {
			static constexpr const char* s_a[] = { "none", "ITU-R BT.601", "ITU-R BT.1358", "SMPTE 347M", "SMPTE 274M", "SMPTE 296M", "SMPTE 349M", "SMPTE 428-1" };
			s += " (" + (v < 8 ? std::string(s_a[v]) : std::string("reserved")) + ")";
			break;
		}
		case D_MPEGCodedContentType: {
			static constexpr const char* s_a[] = { "unknown", "progressive", "interlaced", "mixed" };
			s += " (" + (v < 4 ? std::string(s_a[v]) : std::string("reserved")) + ")";
			break;
		}
		case D_MPEGProfileAndLevel:
			s = "0x" + ToHexString(p[0]) + " (" + codec::Mpeg2ProfileLevel(v) + ")";
			break;
		case D_AVCProfile:
			s += " (" + AVCProfileName(v) + ")";
			break;
		case D_AVCLevel:
			s += " (" + ToString(v / 10) + "." + ToString(v % 10) + ")";
			break;
		case D_AVCProfileConstraint:
			s = "0x" + ToHexString(p[0]);
			break;
		case T_ScanningDirection:
			s += (v == 0 ? " (left to right, top to bottom)" : "");
			break;
		default:
			break;
		}
		return s;
	}
	case EITEM::U16: case EITEM::I16:
		if (n != 2)
			return Bad();
		if (nId == D_J2KRsiz)
			return ToString(MXFBE16(p)) + " (" + RsizName(MXFBE16(p)) + ")";
		return e == EITEM::I16 ? ToString((int)(short)MXFBE16(p)) : ToString(MXFBE16(p));
	case EITEM::U32: case EITEM::I32:
		if (n != 4)
			return Bad();
		if (nId == T_TrackNumber)
			return Hex32(MXFBE32(p));
		if (nId == D_MasteringDisplayMaxLuminance || nId == D_MasteringDisplayMinLuminance)
			return ToString(MXFBE32(p)) + " (" + CFLACParser::Fixed(MXFBE32(p) / 10000.0, 4) + " cd/m2)";
		return e == EITEM::I32 ? ToString((int)MXFBE32(p)) : ToString(MXFBE32(p));
	case EITEM::U64: case EITEM::I64:
		if (n != 8)
			return Bad();
		return e == EITEM::I64 ? ToString((long long)MXFBE64(p)) : ToString(MXFBE64(p));
	case EITEM::RATIONAL:
		if (n != 8)
			return Bad();
		return Rational(MXFBE32(p), MXFBE32(p + 4));
	case EITEM::UL:
		if (n != 16)
			return Bad();
		{
			UL ul;
			memcpy(ul.data(), p, 16);
			return ULWithName(ul);
		}
	case EITEM::UUID: case EITEM::STRONGREF: case EITEM::WEAKREF:
		if (n != 16)
			return Bad();
		return UUIDToString(p);
	case EITEM::UMID:
		if (n != 32)
			return Bad();
		return UMIDToString(p);
	case EITEM::UTF16:
		return "\"" + Utf16BE(p, std::min<DWORD>(n, 2048)) + "\"";
	case EITEM::ASCII:
		return "\"" + Ascii(p, std::min<DWORD>(n, 1024)) + "\"";
	case EITEM::TIMESTAMP:
		if (n != 8)
			return Bad();
		return Timestamp(p);
	case EITEM::VERSION:
		if (n != 10)
			return Bad();
		return Version(p);
	case EITEM::STRONGREFARRAY: case EITEM::ULBATCH: case EITEM::U32BATCH: case EITEM::I32ARRAY: case EITEM::J2KCOMPONENTS: {
		if (n < 8)
			return Bad();
		const DWORD nCount = MXFBE32(p), nSize = MXFBE32(p + 4);
		const DWORD nExpected = (e == EITEM::U32BATCH || e == EITEM::I32ARRAY) ? 4u : e == EITEM::J2KCOMPONENTS ? 3u : 16u;
		if (nSize != nExpected || (QWORD)nCount * nSize != n - 8)
			return "(count " + ToString(nCount) + ", item size " + ToString(nSize) + " do not match the length " + ToString(n) + ") " + Hex(p, n, 32);
		std::string s = "[" + ToString(nCount) + "]";
		const DWORD nShow = (Settings.nVerbosity >= 4 ? 1000u : 16u);
		for (DWORD i = 0; i < nCount && i < nShow; ++i) {
			const BYTE* q = p + 8 + (size_t)i * nSize;
			s += (i ? ", " : " ");
			if (e == EITEM::U32BATCH)
				s += ToString(MXFBE32(q));
			else if (e == EITEM::I32ARRAY)
				s += ToString((int)MXFBE32(q));
			else if (e == EITEM::J2KCOMPONENTS)
				s += "(" + ToString((q[0] & 0x7f) + 1u) + " bit" + ((q[0] & 0x80) ? " signed" : "") + ", " + ToString((unsigned)q[1]) + "x" + ToString((unsigned)q[2]) + ")";
			else if (e == EITEM::ULBATCH) {
				UL ul;
				memcpy(ul.data(), q, 16);
				s += ULWithName(ul);
			} else
				s += UUIDToString(q);
		}
		if (nCount > nShow)
			s += ", ...";
		return s;
	}
	case EITEM::RGBALAYOUT: {
		std::string s;
		for (DWORD i = 0; i + 1 < n && p[i]; i += 2)
			s += (char)(p[i] >= 0x20 && p[i] < 0x7f ? p[i] : '?') + ToString((unsigned)p[i + 1]);
		return s.empty() ? std::string("(empty)") : s;
	}
	case EITEM::PRIMARIES:
		if (n != 12)
			return Bad();
		return "G(" + CFLACParser::Fixed(MXFBE16(p) / 50000.0, 4) + ", " + CFLACParser::Fixed(MXFBE16(p + 2) / 50000.0, 4) + ") B(" + CFLACParser::Fixed(MXFBE16(p + 4) / 50000.0, 4) + ", "
			+ CFLACParser::Fixed(MXFBE16(p + 6) / 50000.0, 4) + ") R(" + CFLACParser::Fixed(MXFBE16(p + 8) / 50000.0, 4) + ", " + CFLACParser::Fixed(MXFBE16(p + 10) / 50000.0, 4) + ")";
	case EITEM::WHITEPOINT:
		if (n != 4)
			return Bad();
		return "(" + CFLACParser::Fixed(MXFBE16(p) / 50000.0, 4) + ", " + CFLACParser::Fixed(MXFBE16(p + 2) / 50000.0, 4) + ")";
	case EITEM::BYTES:
	default:
		return ToString(n) + " bytes: " + Hex(p, n, Settings.nVerbosity >= 4 ? 256u : 32u);
	}
}

std::string CMXFParser::FormatItem(const SET& s, const PROP& p) const
{
	const ITEMDEF* d = FindItemDef(p.nId);
	const BYTE* b = s.v.data() + p.nOffset;
	if (d)
		return std::string(d->sName) + ": " + FormatValue(p.nId, d->eType, b, p.nLen);
	std::string sName = "Tag 0x" + ToHexString((WORD)p.nTag);
	return sName + ": " + ToString((unsigned)p.nLen) + " bytes: " + Hex(b, p.nLen, Settings.nVerbosity >= 4 ? 256u : 32u);
}

// -------------------------------------------------------------------------------------------------------------------------
// partitions, primer, random index pack

/*static*/ std::string CMXFParser::PartitionName(BYTE nKind, BYTE nStatus)
{
	std::string s = (nKind == 2 ? "Header" : nKind == 3 ? "Body" : nKind == 4 ? "Footer" : nKind == 0x11 ? "Generic Stream" : "Unknown");
	s += " Partition";
	switch (nStatus) {
	case 1: s += " (open incomplete)"; break;
	case 2: s += " (closed incomplete)"; break;
	case 3: s += " (open complete)"; break;
	case 4: s += " (closed complete)"; break;
	default: break;
	}
	return s;
}

void CMXFParser::ReadPartitionPack(int hti, const KLV& k)
{
	PARTITION pt;
	pt.nPos = k.nPos;
	pt.nPackEnd = k.nValuePos + k.nAvail;
	pt.nKind = k.key[13];
	pt.nStatus = k.key[14];
	if (pt.nKind == 3 && pt.nStatus == 0x11) {
		pt.nKind = 0x11;
		pt.nStatus = 0;
	}
	const size_t nIndex = m_vPartitions.size();
	std::vector<BYTE> v;
	ReadValue(k, v, 80 + 8 + 16 * 4096);
	const QWORD nRel = k.nPos - m_nRunIn;
	std::string sText;
	if (v.size() >= 80) {
		const BYTE* p = v.data();
		pt.nMajor = (WORD)MXFBE16(p);
		pt.nMinor = (WORD)MXFBE16(p + 2);
		pt.nKAG = MXFBE32(p + 4);
		pt.nThis = MXFBE64(p + 8);
		pt.nPrev = MXFBE64(p + 16);
		pt.nFooter = MXFBE64(p + 24);
		pt.nHeaderBytes = MXFBE64(p + 32);
		pt.nIndexBytes = MXFBE64(p + 40);
		pt.nIndexSID = MXFBE32(p + 48);
		pt.nBodyOffset = MXFBE64(p + 52);
		pt.nBodySID = MXFBE32(p + 60);
		memcpy(pt.op.data(), p + 64, 16);
		pt.bValid = true;
		const std::string sOP = OPName(pt.op.data());
		sText = (sOP.empty() ? "unknown OP" : sOP) + ", BodySID " + ToString(pt.nBodySID) + ", IndexSID " + ToString(pt.nIndexSID);
	}
	pt.hti = OSNodeCreate(hti, k.nPos, sText, PartitionName(pt.nKind, pt.nStatus) + " Pack", k.nValuePos - k.nPos + k.nAvail);
	const int h = pt.hti;
	if (!pt.bValid) {
		OSNodeCreateAlert(h, CIOService::EPRIORITY::EP_ERROR, "Partition pack too short: " + ToString(v.size()) + " bytes, at least 80 expected!");
		m_vPartitions.push_back(pt);
		return;
	}
	const BYTE* p = v.data();
	OSNodeCreateValue(h, 2, "Version " + ToString(pt.nMajor) + "." + ToString(pt.nMinor) + ", KAGSize " + ToString(pt.nKAG));
	OSNodeCreateValue(h, 2, "ThisPartition " + ToString(pt.nThis) + ", PreviousPartition " + ToString(pt.nPrev) + ", FooterPartition " + ToString(pt.nFooter));
	OSNodeCreateValue(h, 2, "HeaderByteCount " + ToString(pt.nHeaderBytes) + ", IndexByteCount " + ToString(pt.nIndexBytes) + ", IndexSID " + ToString(pt.nIndexSID)
		+ ", BodyOffset " + ToString(pt.nBodyOffset) + ", BodySID " + ToString(pt.nBodySID));
	OSNodeCreateValue(h, 2, "OperationalPattern " + ULWithName(pt.op));
	if (v.size() >= 88) {
		const DWORD nCount = MXFBE32(p + 80), nSize = MXFBE32(p + 84);
		if (nSize != 16 || 88 + (QWORD)nCount * 16 != k.nLen)
			OSNodeCreateAlert(h, CIOService::EPRIORITY::EP_ERROR, "EssenceContainers batch: count " + ToString(nCount) + ", item size " + ToString(nSize) + " do not match the pack length " + ToString(k.nLen) + "!");
		if (nSize == 16) {
			for (DWORD i = 0; i < nCount && 88 + (size_t)(i + 1) * 16 <= v.size(); ++i) {
				UL ul;
				memcpy(ul.data(), p + 88 + (size_t)i * 16, 16);
				pt.vEC.push_back(ul);
			}
		}
		OSNodeCreateValue(h, 2, "EssenceContainers: " + ToString(nCount));
		for (const UL& ul : pt.vEC)
			OSNodeCreateValue(h + 1, 2, ULWithName(ul));
	} else
		OSNodeCreateAlert(h, CIOService::EPRIORITY::EP_ERROR, "Partition pack without EssenceContainers batch!");
	// checks that need only this pack and the previous ones
	if (pt.nMajor != 1)
		OSNodeCreateAlert(h, CIOService::EPRIORITY::EP_WARNING, "Major version " + ToString(pt.nMajor) + " (1 expected)!");
	else if (pt.nMinor < 2 || pt.nMinor > 3)
		OSNodeCreateAlert(h, CIOService::EPRIORITY::EP_INFO, "Minor version " + ToString(pt.nMinor) + " (2 or 3 expected).");
	if (pt.nKAG == 0)
		OSNodeCreateAlert(h, CIOService::EPRIORITY::EP_WARNING, "KAGSize 0 (at least 1 expected)!");
	if (pt.nThis != nRel)
		OSNodeCreateAlert(h, CIOService::EPRIORITY::EP_ERROR, "ThisPartition " + ToString(pt.nThis) + " does not match the actual offset " + ToString(nRel) + "!");
	const QWORD nPrevExpected = (nIndex > 0 ? m_vPartitions.back().nPos - m_nRunIn : 0);
	if (pt.nPrev != nPrevExpected && !(m_bFast && nIndex > 0))
		OSNodeCreateAlert(h, CIOService::EPRIORITY::EP_ERROR, "PreviousPartition " + ToString(pt.nPrev) + " does not match the previous partition at " + ToString(nPrevExpected) + "!");
	else if (m_bFast && nIndex > 0 && pt.nPrev >= nRel)
		OSNodeCreateAlert(h, CIOService::EPRIORITY::EP_ERROR, "PreviousPartition " + ToString(pt.nPrev) + " does not point backwards!");
	if (nIndex == 0 && pt.nKind != 2)
		OSNodeCreateAlert(h, CIOService::EPRIORITY::EP_ERROR, "The first partition is no header partition!");
	if (nIndex > 0 && pt.nKind == 2)
		OSNodeCreateAlert(h, CIOService::EPRIORITY::EP_ERROR, "Header partition pack after the first partition!");
	if (pt.nKind == 4 && (pt.nStatus == 1 || pt.nStatus == 3))
		OSNodeCreateAlert(h, CIOService::EPRIORITY::EP_ERROR, "The footer partition must be closed!");
	if (pt.nKind == 4 && pt.nFooter != nRel)
		OSNodeCreateAlert(h, CIOService::EPRIORITY::EP_ERROR, "FooterPartition " + ToString(pt.nFooter) + " of the footer partition does not point to itself (" + ToString(nRel) + ")!");
	if (pt.nKind == 4 && pt.nBodySID != 0)
		OSNodeCreateAlert(h, CIOService::EPRIORITY::EP_WARNING, "Footer partition with BodySID " + ToString(pt.nBodySID) + " (no essence allowed)!");
	if (OPName(pt.op.data()).empty() && pt.op[8] == 0x0e)
		OSNodeCreateAlert(h, CIOService::EPRIORITY::EP_INFO, "Private operational pattern label " + ULToString(pt.op.data()) + " (not SMPTE ST 378/390/391).");
	else if (OPName(pt.op.data()).empty())
		OSNodeCreateAlert(h, CIOService::EPRIORITY::EP_WARNING, "Unknown operational pattern " + ULToString(pt.op.data()) + "!");
	if (pt.nKind == 2 && (pt.nStatus == 1 || pt.nStatus == 3))
		OSNodeCreateAlert(h, CIOService::EPRIORITY::EP_INFO, "Open header partition: the header metadata may not be final.");
	m_vPartitions.push_back(pt);
	m_eRegion = EREGION::PACK;
}

void CMXFParser::EndRegion(QWORD nPos)
{
	if (m_vPartitions.empty())
		return;
	PARTITION& pt = m_vPartitions.back();
	if (m_eRegion == EREGION::METADATA) {
		pt.nHeaderEnd = nPos;
		if (pt.nMetadata < m_vMetadata.size() && !m_vMetadata[pt.nMetadata].bFinished)
			FinishMetadata(m_vMetadata[pt.nMetadata]);
	} else if (m_eRegion == EREGION::INDEX)
		pt.nIndexEnd = nPos;
}

void CMXFParser::EndPartition(QWORD nPos)
{
	if (m_vPartitions.empty())
		return;
	EndRegion(nPos);
	PARTITION& pt = m_vPartitions.back();
	if (pt.nEnd != 0)
		return;
	pt.nEnd = nPos;
	if (pt.nEssencePos) {
		BODY& b = m_mBody[pt.nBodySID];
		if (!b.vSeg.empty() && b.vSeg.back().nPartition == m_vPartitions.size() - 1) {
			b.vSeg.back().nLen = nPos - pt.nEssencePos;
			b.nStreamLen = b.vSeg.back().nBodyOffset + b.vSeg.back().nLen;
		}
	}
}

void CMXFParser::ReadPrimer(int hti, const KLV& k)
{
	std::vector<BYTE> v;
	ReadValue(k, v, 8 + 18 * 65536);
	METADATA md;
	md.nPartition = m_vPartitions.size() - 1;
	md.bPrimer = true;
	DWORD nCount = 0, nSize = 0;
	if (v.size() >= 8) {
		nCount = MXFBE32(v.data());
		nSize = MXFBE32(v.data() + 4);
	}
	const int h = OSNodeCreate(hti, k.nPos, ToString(nCount) + " local tag entries", "Primer Pack", k.nValuePos - k.nPos + k.nAvail);
	if (v.size() < 8 || nSize != 18 || 8 + (QWORD)nCount * 18 != k.nLen)
		OSNodeCreateAlert(h, CIOService::EPRIORITY::EP_ERROR, "Primer pack batch: count " + ToString(nCount) + ", item size " + ToString(nSize) + " do not match the length " + ToString(k.nLen) + "!");
	QWORD nDup = 0;
	const DWORD nShow = (Settings.nVerbosity >= 4 ? 0xffffffffu : m_nMaxSetsShown);
	if (nSize == 18) {
		for (DWORD i = 0; i < nCount && 8 + (size_t)(i + 1) * 18 <= v.size(); ++i) {
			const BYTE* p = v.data() + 8 + (size_t)i * 18;
			const WORD nTag = (WORD)MXFBE16(p);
			UL ul;
			memcpy(ul.data(), p + 2, 16);
			if (!md.mPrimer.emplace(nTag, ul).second)
				++nDup;
			if (Settings.nVerbosity >= 3 && i < nShow) {
				const ITEMDEF* d = nullptr;
				if (nTag >= 0x8000) {
					const DYNDEF* dd = FindDynDef(ul);
					d = dd ? FindItemDef(dd->nId) : nullptr;
				} else
					d = FindItemDef(nTag);
				OSNodeCreateValue(h, "0x" + ToHexString(nTag) + " -> " + ULToString(ul.data()) + (d ? " (" + std::string(d->sName) + ")" : ""));
			} else if (Settings.nVerbosity >= 3 && i == nShow)
				OSNodeCreateValue(h, "... " + ToString(nCount - nShow) + " more entries (use -v4)");
		}
	}
	if (nDup)
		OSNodeCreateAlert(h, CIOService::EPRIORITY::EP_ERROR, ToString(nDup) + " duplicate local tags in the primer pack!");
	PARTITION& pt = m_vPartitions.back();
	if (pt.nMetadata != (size_t)-1)
		OSNodeCreateAlert(h, CIOService::EPRIORITY::EP_WARNING, "Second primer pack in this partition!");
	if (m_eRegion != EREGION::PACK)
		OSNodeCreateAlert(h, CIOService::EPRIORITY::EP_WARNING, "Primer pack not directly after the partition pack!");
	if (!OnKAG(k.nPos, pt))
		OSNodeCreateAlert(h, CIOService::EPRIORITY::EP_WARNING, "Header metadata does not start on the KAG grid (KAGSize " + ToString(pt.nKAG) + ")!");
	pt.nMetadata = m_vMetadata.size();
	pt.nPrimerPos = k.nPos;
	m_vMetadata.push_back(std::move(md));
	m_eRegion = EREGION::METADATA;
}

void CMXFParser::ReadRIP(QWORD nFileSize)
{
	if (nFileSize < m_nRunIn + 16 + 1 + 4)
		return;
	BYTE b[4];
	if (!ReadAt(nFileSize - 4, b, 4))
		return;
	const QWORD nLen = MXFBE32(b);
	if (nLen < 21 || nLen > nFileSize - m_nRunIn)
		return;
	KLV k;
	std::string sError;
	if (ReadKLV(nFileSize - nLen, k, sError) != EKLV::OK || !ULMatch(k.key.data(), s_aRIPKey, 16) || k.bTruncated || k.nValuePos + k.nLen != nFileSize)
		return;
	std::vector<BYTE> v;
	ReadValue(k, v, 12ull * 1000000 + 4);
	m_vRIP.clear();
	for (size_t i = 0; i + 12 + 4 <= v.size(); i += 12)
		m_vRIP.push_back({ MXFBE32(v.data() + i), MXFBE64(v.data() + i + 4) });
	m_nRIPPos = k.nPos;
	m_nWinLen = 0; // the window was loaded at the end of the file
}

void CMXFParser::ShowRIP(int hti, const KLV& k)
{
	m_bRIPShown = true;
	std::vector<BYTE> v;
	ReadValue(k, v, 12ull * 1000000 + 4);
	const QWORD nEntries = (k.nLen >= 4 ? (k.nLen - 4) / 12 : 0);
	const int h = OSNodeCreate(hti, k.nPos, ToString(nEntries) + " entries", "Random Index Pack", k.nValuePos - k.nPos + k.nAvail);
	if (k.nLen < 4 || (k.nLen - 4) % 12 != 0)
		OSNodeCreateAlert(h, CIOService::EPRIORITY::EP_ERROR, "RIP length " + ToString(k.nLen) + " is not 12 * n + 4!");
	if (v.size() >= 4 && v.size() == k.nLen) {
		const QWORD nOverall = MXFBE32(v.data() + v.size() - 4), nActual = k.nValuePos - k.nPos + k.nLen;
		if (nOverall != nActual)
			OSNodeCreateAlert(h, CIOService::EPRIORITY::EP_ERROR, "RIP overall length " + ToString(nOverall) + " does not match the pack size " + ToString(nActual) + "!");
	}
	if (k.nPos != m_nRIPPos) {
		if (m_nRIPPos != 0)
			OSNodeCreateAlert(h, CIOService::EPRIORITY::EP_ERROR, "Second RIP, the one at the end of the file is at " + ToString(m_nRIPPos) + "!");
		else {
			if (k.nValuePos + k.nAvail != GetReadFileSize())
				OSNodeCreateAlert(h, CIOService::EPRIORITY::EP_WARNING, "The RIP is not at the end of the file!");
			m_vRIP.clear();
			for (size_t i = 0; i + 12 + 4 <= v.size(); i += 12)
				m_vRIP.push_back({ MXFBE32(v.data() + i), MXFBE64(v.data() + i + 4) });
			m_nRIPPos = k.nPos;
		}
	}
	const size_t nShow = (Settings.nVerbosity >= 4 ? m_vRIP.size() : std::min<size_t>(m_vRIP.size(), std::max<DWORD>(Settings.nTraceIndxEntries, 16)));
	for (size_t i = 0; i < nShow; ++i) {
		const QWORD nAbs = m_nRunIn + m_vRIP[i].nOffset;
		std::string s = "BodySID " + ToString(m_vRIP[i].nBodySID) + ", ByteOffset " + ToString(m_vRIP[i].nOffset);
		for (const PARTITION& pt : m_vPartitions)
			if (pt.nPos == nAbs)
				s += " -> " + PartitionName(pt.nKind, pt.nStatus);
		OSNodeCreateValue(h, 2, s);
	}
	if (nShow < m_vRIP.size())
		OSNodeCreateValue(h, 2, "... " + ToString(m_vRIP.size() - nShow) + " more entries");
}

// -------------------------------------------------------------------------------------------------------------------------
// header metadata

void CMXFParser::ReadLocalSet(int hti, const KLV& k)
{
	PARTITION& pt = m_vPartitions.back();
	if (pt.nMetadata == (size_t)-1) {
		Issue(hti, CIOService::EPRIORITY::EP_ERROR, I_OUTSIDE, "Local set at " + ToString(k.nPos) + " without a preceding primer pack!");
		METADATA md;
		md.nPartition = m_vPartitions.size() - 1;
		pt.nMetadata = m_vMetadata.size();
		m_vMetadata.push_back(std::move(md));
	}
	METADATA& md = m_vMetadata[pt.nMetadata];
	md.nBytes += k.nValuePos - k.nPos + k.nAvail;
	if (md.vSets.size() >= m_nMaxSets) {
		if (md.nSkippedSets++ == 0)
			OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_WARNING, "More than " + ToString(m_nMaxSets) + " sets, further sets are not decoded!");
		return;
	}
	if (k.nAvail > m_nMaxSetSize) {
		Issue(hti, CIOService::EPRIORITY::EP_WARNING, I_SET, "Local set at " + ToString(k.nPos) + " with " + ToString(k.nAvail) + " bytes is too large, not decoded!");
		++md.nSkippedSets;
		return;
	}
	SET s;
	s.key = k.key;
	s.nPos = k.nPos;
	s.nSize = k.nValuePos - k.nPos + k.nAvail;
	s.sName = SetTypeName(k.key, s.eSet);
	if (!ReadValue(k, s.v, m_nMaxSetSize))
		return;
	const size_t n = s.v.size();
	size_t pos = 0;
	bool bBad = false;
	while (pos + 4 <= n) {
		const WORD nTag = (WORD)MXFBE16(s.v.data() + pos), nLen = (WORD)MXFBE16(s.v.data() + pos + 2);
		if (pos + 4 + nLen > n) {
			Issue(hti, CIOService::EPRIORITY::EP_ERROR, I_LOCALITEM, s.sName + " at " + ToString(k.nPos) + ": local item 0x" + ToHexString(nTag) + " with length " + ToString(nLen)
				+ " exceeds the set (" + ToString(n - pos - 4) + " bytes left)!");
			bBad = true;
			break;
		}
		PROP p;
		p.nTag = nTag;
		p.nId = nTag;
		p.nLen = nLen;
		p.nOffset = (DWORD)(pos + 4);
		const auto it = md.mPrimer.find(nTag);
		if (it != md.mPrimer.end()) {
			if (nTag >= 0x8000) {
				const DYNDEF* d = FindDynDef(it->second);
				if (d)
					p.nId = d->nId;
			}
		} else if (md.bPrimer)
			Issue(hti, s.sName == "unknown set" ? CIOService::EPRIORITY::EP_INFO : CIOService::EPRIORITY::EP_WARNING, I_TAGPRIMER, s.sName + " at " + ToString(k.nPos) + ": local tag 0x" + ToHexString(nTag) + " is not in the primer pack!");
		s.vProps.push_back(p);
		pos += 4 + (size_t)nLen;
	}
	if (!bBad && pos != n)
		Issue(hti, CIOService::EPRIORITY::EP_ERROR, I_LOCALITEM, s.sName + " at " + ToString(k.nPos) + ": " + ToString(n - pos) + " trailing bytes are no complete local item!");
	const PROP* pUID = FindProp(s, T_InstanceUID);
	if (pUID && pUID->nLen == 16) {
		memcpy(s.uid.data(), s.v.data() + pUID->nOffset, 16);
		s.bUID = true;
	} else if (s.eSet != ESET::UNKNOWN || s.sName != "unknown set")
		Issue(hti, CIOService::EPRIORITY::EP_ERROR, I_SET, s.sName + " at " + ToString(k.nPos) + " without InstanceUID!");
	if (s.bUID) {
		const auto r = md.mUID.emplace(s.uid, md.vSets.size());
		if (!r.second)
			Issue(hti, CIOService::EPRIORITY::EP_ERROR, I_DUPUID, s.sName + " at " + ToString(k.nPos) + ": duplicate InstanceUID " + UUIDToString(s.uid.data()) + " (first used by "
				+ md.vSets[r.first->second].sName + " at " + ToString(md.vSets[r.first->second].nPos) + ")!");
	}
	const DWORD nShow = (Settings.nVerbosity >= 4 ? 100000u : m_nMaxSetsShown);
	if (Settings.nVerbosity >= 2 && (pt.nMetadata == 0 || Settings.nVerbosity >= 4)) {
		if (m_nSetsShown < nShow)
			ShowSet(hti, md, s, Settings.nVerbosity >= 3);
		else if (m_nSetsShown == nShow)
			OSNodeCreateValue(hti, "... further sets not listed");
		++m_nSetsShown;
	}
	md.vSets.push_back(std::move(s));
}

void CMXFParser::ShowSet(int hti, const METADATA& md, const SET& s, bool bProps) const
{
	const int h = OSNodeCreate(hti, s.nPos, SetSummary(md, s), s.sName, s.nSize);
	if (s.eSet == ESET::UNKNOWN || s.eSet == ESET::DM)
		OSNodeCreateValue(h, 2, "Key " + ULToString(s.key.data()) + " (" + ULCategory(s.key.data()) + ")");
	if (!bProps)
		return;
	const size_t nMaxProps = (Settings.nVerbosity >= 4 ? 5000u : 200u);
	size_t nProp = 0;
	for (const PROP& p : s.vProps) {
		if (nProp++ == nMaxProps) {
			OSNodeCreateValue(h, "... " + ToString(s.vProps.size() - nMaxProps) + " more local items not listed");
			break;
		}
		if (p.nId >= 0x8000 && p.nId < 0x10000) { // unresolved dynamic tag
			const auto it = md.mPrimer.find(p.nTag);
			OSNodeCreateValue(h, "Tag 0x" + ToHexString(p.nTag) + (it != md.mPrimer.end() ? " (" + ULToString(it->second.data()) + ")" : std::string(" (not in primer)"))
				+ ": " + ToString(p.nLen) + " bytes: " + Hex(s.v.data() + p.nOffset, p.nLen, Settings.nVerbosity >= 4 ? 256u : 32u));
		} else
			OSNodeCreateValue(h, FormatItem(s, p));
	}
}

void CMXFParser::FinishMetadata(METADATA& md)
{
	md.bFinished = true;
	if (m_nTrackMapMetadata == (size_t)-1 && !md.vSets.empty()) {
		m_nTrackMapMetadata = (size_t)(&md - m_vMetadata.data());
		BuildTrackMap(md);
	}
	if (md.nPartition < m_vPartitions.size() && &md != m_vMetadata.data()) {
		const int h = m_vPartitions[md.nPartition].hti;
		OSNodeCreateValue(h, 2, "Header metadata: " + ToString(md.vSets.size()) + " sets, " + ToString(md.nBytes) + " bytes"
			+ (Settings.nVerbosity < 4 ? " (repeated header metadata, use -v4 to list the sets)" : ""));
	}
}

// -------------------------------------------------------------------------------------------------------------------------
// index table segments

static std::string MXFIndexFlags(BYTE f)
{
	std::string s = "0x" + ToHexString(f);
	std::string t;
	if (f & 0x80)
		t += "random access";
	if (f & 0x40)
		t += (t.empty() ? "" : ", ") + std::string("sequence header");
	const BYTE p = (BYTE)(f & 0x30);
	t += (t.empty() ? "" : ", ") + std::string(p == 0x00 ? "I" : p == 0x20 ? "P" : p == 0x30 ? "B" : "B (backward)");
	return s + " (" + t + ")";
}

void CMXFParser::ReadIndexSegment(int hti, const KLV& k)
{
	PARTITION& pt = m_vPartitions.back();
	++pt.nIndexSegments;
	if (k.nAvail > m_nMaxIndexSize) {
		OSNodeCreate(hti, k.nPos, "too large, not decoded", "Index Table Segment", k.nValuePos - k.nPos + k.nAvail);
		Issue(hti, CIOService::EPRIORITY::EP_WARNING, I_INDEX, "Index table segment with " + ToString(k.nAvail) + " bytes is not decoded!");
		return;
	}
	std::vector<BYTE> v;
	if (!ReadValue(k, v, m_nMaxIndexSize))
		return;
	INDEXSEGMENT seg;
	seg.nPos = k.nPos;
	seg.nPartition = m_vPartitions.size() - 1;
	const BYTE* pDelta = nullptr;
	const BYTE* pEntries = nullptr;
	DWORD nDeltaLen = 0, nEntriesLen = 0;
	std::string sItemError;
	bool bRate = false, bDuration = false;
	std::vector<std::string> vOther;
	for (size_t pos = 0; pos + 4 <= v.size();) {
		const WORD nTag = (WORD)MXFBE16(v.data() + pos), nLen = (WORD)MXFBE16(v.data() + pos + 2);
		const BYTE* p = v.data() + pos + 4;
		if (pos + 4 + nLen > v.size()) {
			sItemError = "local item 0x" + ToHexString(nTag) + " with length " + ToString(nLen) + " exceeds the segment";
			break;
		}
		pos += 4 + (size_t)nLen;
		switch (nTag) {
		case T_IndexEditRate: if (nLen == 8) { seg.nRateNum = MXFBE32(p); seg.nRateDen = MXFBE32(p + 4); bRate = true; } break;
		case T_IndexStartPosition: if (nLen == 8) seg.nStart = (long long)MXFBE64(p); break;
		case T_IndexDuration: if (nLen == 8) { seg.nDuration = (long long)MXFBE64(p); bDuration = true; } break;
		case T_EditUnitByteCount: if (nLen == 4) seg.nEUBC = MXFBE32(p); break;
		case T_IndexSID: if (nLen == 4) seg.nIndexSID = MXFBE32(p); break;
		case T_BodySID: if (nLen == 4) seg.nBodySID = MXFBE32(p); break;
		case T_SliceCount: if (nLen == 1) seg.nSlices = p[0]; break;
		case T_PosTableCount: if (nLen == 1) seg.nPosTables = p[0]; break;
		case T_DeltaEntryArray: pDelta = p; nDeltaLen = nLen; break;
		case T_IndexEntryArray: pEntries = p; nEntriesLen = nLen; break;
		case T_InstanceUID: break;
		default:
			if (FindItemDef(nTag))
				vOther.push_back(FormatValue(nTag, FindItemDef(nTag)->eType, p, nLen).insert(0, std::string(FindItemDef(nTag)->sName) + ": "));
			else
				vOther.push_back("Tag 0x" + ToHexString(nTag) + ": " + Hex(p, nLen, 32));
			break;
		}
	}
	// delta entries
	if (pDelta && nDeltaLen >= 8) {
		const DWORD nCount = MXFBE32(pDelta), nSize = MXFBE32(pDelta + 4);
		if (nSize == 6 && 8 + (QWORD)nCount * 6 == nDeltaLen) {
			seg.nDeltas = nCount;
			for (DWORD i = 0; i < nCount; ++i)
				seg.vDeltas.push_back(MXFBE32(pDelta + 8 + (size_t)i * 6 + 2));
		} else
			sItemError = "DeltaEntryArray count " + ToString(nCount) + ", size " + ToString(nSize) + " do not match the length " + ToString(nDeltaLen);
	}
	// index entries
	DWORD nEntrySize = 0;
	if (pEntries && nEntriesLen >= 8) {
		const DWORD nCount = MXFBE32(pEntries);
		nEntrySize = MXFBE32(pEntries + 4);
		const DWORD nExpected = 11 + 4u * seg.nSlices + 8u * seg.nPosTables;
		seg.bEntries = (nCount > 0);
		seg.nEntries = nCount;
		if (nCount > 0 && nEntrySize != nExpected)
			sItemError = "IndexEntryArray item size " + ToString(nEntrySize) + ", but " + ToString(nExpected) + " expected (11 + 4 * SliceCount + 8 * PosTableCount)";
		if (nEntrySize >= 11 && 8 + (QWORD)nCount * nEntrySize != nEntriesLen)
			sItemError = "IndexEntryArray count " + ToString(nCount) + " * size " + ToString(nEntrySize) + " does not match the length " + ToString(nEntriesLen);
		if (nEntrySize >= 11) {
			seg.nFirst = m_vIndexEntries.size();
			for (DWORD i = 0; i < nCount && 8 + (QWORD)(i + 1) * nEntrySize <= nEntriesLen; ++i) {
				if (m_vIndexEntries.size() >= m_nMaxIndexEntries) {
					m_bIndexCapped = true;
					break;
				}
				const BYTE* e = pEntries + 8 + (size_t)i * nEntrySize;
				INDEXENTRY ie;
				ie.nTemporal = (signed char)e[0];
				ie.nKeyFrame = (signed char)e[1];
				ie.nFlags = e[2];
				ie.nStreamOffset = MXFBE64(e + 3);
				m_vIndexEntries.push_back(ie);
				++seg.nStored;
			}
		}
	}
	// repeated segment (e.g. in the footer)?
	for (const INDEXSEGMENT& o : m_vSegments)
		if (!o.bDuplicate && o.nIndexSID == seg.nIndexSID && o.nStart == seg.nStart && o.nDuration == seg.nDuration && o.nEUBC == seg.nEUBC && o.nEntries == seg.nEntries && o.bEntries == seg.bEntries) {
			seg.bDuplicate = true;
			break;
		}
	std::string sText = "IndexSID " + ToString(seg.nIndexSID) + ", BodySID " + ToString(seg.nBodySID) + ", start " + ToString(seg.nStart) + ", duration " + ToString(seg.nDuration)
		+ (seg.nEUBC ? ", CBE " + ToString(seg.nEUBC) + " bytes per edit unit" : std::string()) + (seg.bEntries ? ", " + ToString(seg.nEntries) + " entries" : std::string())
		+ (seg.bDuplicate ? " (repeated)" : "");
	const int h = OSNodeCreate(hti, k.nPos, sText, "Index Table Segment", k.nValuePos - k.nPos + k.nAvail);
	OSNodeCreateValue(h, 2, "IndexEditRate " + Rational(seg.nRateNum, seg.nRateDen) + ", SliceCount " + ToString((unsigned)seg.nSlices) + ", PosTableCount " + ToString((unsigned)seg.nPosTables)
		+ ", DeltaEntries " + ToString(seg.nDeltas));
	for (const std::string& s : vOther)
		OSNodeCreateValue(h, 3, s);
	if (!sItemError.empty())
		Issue(h, CIOService::EPRIORITY::EP_ERROR, I_INDEX, "Index table segment: " + sItemError + "!");
	if (!bRate || !bDuration)
		Issue(h, CIOService::EPRIORITY::EP_ERROR, I_INDEX, "Index table segment without IndexEditRate or IndexDuration!");
	if (seg.nIndexSID == 0)
		Issue(h, CIOService::EPRIORITY::EP_ERROR, I_INDEX, "Index table segment with IndexSID 0!");
	else if (pt.nIndexSID != seg.nIndexSID)
		Issue(h, CIOService::EPRIORITY::EP_ERROR, I_INDEX, "IndexSID " + ToString(seg.nIndexSID) + " differs from the partition's IndexSID " + ToString(pt.nIndexSID) + "!");
	if (seg.nDuration < 0 || seg.nStart < 0)
		Issue(h, CIOService::EPRIORITY::EP_ERROR, I_INDEX, "Negative IndexStartPosition or IndexDuration!");
	if (seg.bEntries && seg.nEUBC != 0)
		Issue(h, CIOService::EPRIORITY::EP_WARNING, I_INDEX, "EditUnitByteCount " + ToString(seg.nEUBC) + " and an IndexEntryArray (CBE and VBE mixed)!");
	if (seg.bEntries && seg.nDuration >= 0 && seg.nEntries != (QWORD)seg.nDuration && seg.nDuration != 0)
		Issue(h, CIOService::EPRIORITY::EP_WARNING, I_INDEX, ToString(seg.nEntries) + " index entries, but IndexDuration " + ToString(seg.nDuration) + "!");
	if (!seg.bEntries && seg.nEUBC == 0 && seg.nDuration > 0)
		Issue(h, CIOService::EPRIORITY::EP_WARNING, I_INDEX, "Neither EditUnitByteCount nor IndexEntryArray!");
	if (seg.nSlices > 0 && seg.nDeltas == 0)
		Issue(h, CIOService::EPRIORITY::EP_WARNING, I_INDEX, "SliceCount " + ToString((unsigned)seg.nSlices) + " without DeltaEntryArray!");
	if (Settings.nVerbosity >= 3 && seg.nDeltas) {
		const int hd = OSNodeCreateValue(h, "DeltaEntryArray: " + ToString(seg.nDeltas) + " entries");
		for (DWORD i = 0; i < seg.nDeltas && (i < 32 || Settings.nVerbosity >= 4); ++i)
			OSNodeCreateValue(hd, "#" + ToString(i) + ": PosTableIndex " + ToString((int)(signed char)pDelta[8 + (size_t)i * 6]) + ", Slice " + ToString((unsigned)pDelta[8 + (size_t)i * 6 + 1])
				+ ", ElementDelta " + ToString(seg.vDeltas[i]));
	}
	for (size_t i = 1; i < seg.vDeltas.size(); ++i)
		if (seg.vDeltas[i] < seg.vDeltas[i - 1] && pDelta[8 + i * 6 + 1] == pDelta[8 + (i - 1) * 6 + 1]) { // the deltas restart in each slice
			Issue(h, CIOService::EPRIORITY::EP_WARNING, I_INDEX, "DeltaEntryArray element deltas are not ascending!");
			break;
		}
	if (seg.nEUBC && !seg.vDeltas.empty() && seg.vDeltas.back() >= seg.nEUBC)
		Issue(h, CIOService::EPRIORITY::EP_ERROR, I_INDEX, "Element delta " + ToString(seg.vDeltas.back()) + " is not inside the edit unit of " + ToString(seg.nEUBC) + " bytes!");
	if (seg.nStored) {
		QWORD nBack = 0;
		for (size_t i = 1; i < seg.nStored; ++i)
			if (m_vIndexEntries[seg.nFirst + i].nStreamOffset < m_vIndexEntries[seg.nFirst + i - 1].nStreamOffset)
				++nBack;
		if (nBack)
			Issue(h, CIOService::EPRIORITY::EP_ERROR, I_INDEX, ToString(nBack) + " index entries with a StreamOffset smaller than the previous entry!");
		if (Settings.nVerbosity >= 3) {
			const size_t nShow = (Settings.nVerbosity >= 4 ? seg.nStored : std::min<size_t>(seg.nStored, Settings.nTraceIdx1Entries));
			for (size_t i = 0; i < nShow; ++i) {
				const INDEXENTRY& e = m_vIndexEntries[seg.nFirst + i];
				OSNodeCreateValue(h, "#" + ToString(seg.nStart + (long long)i) + ": StreamOffset " + ToString(e.nStreamOffset) + ", TemporalOffset " + ToString((int)e.nTemporal)
					+ ", KeyFrameOffset " + ToString((int)e.nKeyFrame) + ", Flags " + MXFIndexFlags(e.nFlags));
			}
			if (nShow < seg.nStored)
				OSNodeCreateValue(h, "... " + ToString(seg.nStored - nShow) + " more entries (use -v4 or -tx####)");
		}
	}
	m_vSegments.push_back(std::move(seg));
}

// -------------------------------------------------------------------------------------------------------------------------
// essence

void CMXFParser::BuildTrackMap(const METADATA& md)
{
	m_mTrackMap.clear();
	auto Lookup = [&md](const UL& uid) -> size_t { const auto it = md.mUID.find(uid); return it == md.mUID.end() ? (size_t)-1 : it->second; };
	std::vector<UL> vTracks, vRefs, vSubs;
	// file packages with essence in this file (EssenceContainerData), other source packages (tape, import) describe external material
	std::set<std::array<BYTE, 32>> sLinked;
	std::array<BYTE, 32> umid;
	for (const SET& s : md.vSets)
		if (s.eSet == ESET::ESSENCECONTAINERDATA && GetUMID(s, T_LinkedPackageUID, umid))
			sLinked.insert(umid);
	for (size_t i = 0; i < md.vSets.size(); ++i) {
		const SET& pkg = md.vSets[i];
		if (pkg.eSet != ESET::SOURCEPACKAGE)
			continue;
		if (!sLinked.empty() && (!GetUMID(pkg, T_PackageUID, umid) || !sLinked.contains(umid)))
			continue;
		std::vector<UL> vDesc;
		GetRefs(pkg, T_Descriptor, vDesc);
		const size_t nDesc = vDesc.empty() ? (size_t)-1 : Lookup(vDesc[0]);
		GetRefs(pkg, T_Tracks, vTracks);
		for (const UL& uidTrack : vTracks) {
			const size_t nTrack = Lookup(uidTrack);
			if (nTrack == (size_t)-1)
				continue;
			const SET& t = md.vSets[nTrack];
			QWORD nNumber = 0, nID = 0;
			if (!GetUInt(t, T_TrackNumber, nNumber) || nNumber == 0)
				continue;
			GetUInt(t, T_TrackID, nID);
			TRACKREF r;
			r.nTrackID = (DWORD)nID;
			r.nPackage = i;
			GetRational(t, T_EditRate, r.nEditNum, r.nEditDen);
			GetRefs(t, T_Sequence, vRefs);
			if (!vRefs.empty()) {
				const size_t nSeq = Lookup(vRefs[0]);
				UL dd;
				if (nSeq != (size_t)-1 && GetUL(md.vSets[nSeq], T_DataDefinition, dd))
					r.nKind = DataDefKind(dd);
				if (nSeq != (size_t)-1)
					GetInt(md.vSets[nSeq], T_Duration, r.nDuration);
			}
			if (nDesc != (size_t)-1) {
				const SET& d = md.vSets[nDesc];
				if (d.eSet == ESET::MULTIPLEDESCRIPTOR) {
					GetRefs(d, T_SubDescriptorUIDs, vSubs);
					for (const UL& u : vSubs) {
						const size_t nSub = Lookup(u);
						QWORD nLinked = 0;
						if (nSub != (size_t)-1 && GetUInt(md.vSets[nSub], T_LinkedTrackID, nLinked) && nLinked == nID) {
							r.nDescriptor = nSub;
							break;
						}
					}
				} else {
					QWORD nLinked = 0;
					if (!GetUInt(d, T_LinkedTrackID, nLinked) || nLinked == nID)
						r.nDescriptor = nDesc;
				}
			}
			m_mTrackMap.emplace((DWORD)nNumber, r);
		}
	}
}

const CMXFParser::SET* CMXFParser::Descriptor(const METADATA& md, DWORD nTrackNumber) const
{
	const auto it = m_mTrackMap.find(nTrackNumber);
	if (it == m_mTrackMap.end() || it->second.nDescriptor >= md.vSets.size())
		return nullptr;
	return &md.vSets[it->second.nDescriptor];
}

void CMXFParser::ReadEssence(int hti, const KLV& k, bool bTrace)
{
	const BYTE* key = k.key.data();
	const size_t nPartition = m_vPartitions.size() - 1;
	PARTITION& pt = m_vPartitions.back();
	const bool bEncrypted = ULMatch(key, s_aEncryptedKey, 16);
	const bool bSystem = (key[4] == 0x02 && (key[12] == 0x04 || key[12] == 0x14));
	const DWORD nTrack = bEncrypted ? 0xffffffffu : MXFBE32(key + 12);
	BODY& b = m_mBody[pt.nBodySID];
	if (pt.nEssencePos == 0) {
		pt.nEssencePos = k.nPos;
		BODYSEGMENT seg;
		seg.nBodyOffset = b.nStreamLen;
		seg.nFilePos = k.nPos;
		seg.nFirstValuePos = k.nValuePos;
		seg.nFirstValueLen = k.nAvail;
		seg.nPartition = nPartition;
		b.vSeg.push_back(seg);
		pt.nStreamOffset = b.nStreamLen;
		if (pt.nBodySID == 0)
			OSNodeCreateAlert(pt.hti, CIOService::EPRIORITY::EP_ERROR, "Essence in a partition with BodySID 0!");
	}
	++pt.nEssenceKLVs;
	++b.nElements;
	BODYSEGMENT& seg = b.vSeg.back();
	++seg.nElements;
	const QWORD nStreamOffset = seg.nBodyOffset + (k.nPos - seg.nFilePos);
	if (!b.bFirst) {
		b.bFirst = true;
		b.nFirstTrack = nTrack;
	}
	if (nTrack == b.nFirstTrack) {
		if (b.vEUStart.size() < m_nMaxEUStarts)
			b.vEUStart.push_back(nStreamOffset);
		else
			b.bCapped = true;
		if (!OnKAG(k.nPos, pt) && !OnKAG(k.nValuePos, pt)) // Avid aligns the value, not the key
			++m_aIssues[I_KAG];
	}
	if (bEncrypted)
		++m_nEncrypted;
	const auto r = m_mEssence.try_emplace(nTrack);
	ESSTRACK& t = r.first->second;
	if (r.second) {
		t.nTrackNumber = nTrack;
		t.nItem = key[12];
		t.nElement = key[14];
		t.bSystem = bSystem;
		t.bPrivate = (key[8] == 0x0e);
		t.nBodySID = pt.nBodySID;
		t.nFirstPos = k.nPos;
	}
	++t.nCount;
	t.nBytes += k.nAvail;
	t.nMinSize = std::min<QWORD>(t.nMinSize, k.nLen);
	t.nMaxSize = std::max<QWORD>(t.nMaxSize, k.nLen);
	const std::string sName = bEncrypted ? std::string("Encrypted triplet (SMPTE 429-6)") : bSystem ? "System item, track " + Hex32(nTrack) : ElementName(key);
	const bool bPicture = !bSystem && !bEncrypted && (t.nItem == 0x05 || t.nItem == 0x15 || t.nItem == 0x18 || (t.bPrivate && t.nItem == 0x15));
	const bool bSound = !bSystem && !bEncrypted && (t.nItem == 0x06 || t.nItem == 0x16);
	int h = hti;
	if (bTrace || (bPicture && !t.bDecoded))
		h = OSNodeCreate(hti, k.nPos, sName, "Essence Element", k.nValuePos - k.nPos + k.nAvail);
	if (r.second && !bSystem && !bEncrypted && m_nTrackMapMetadata != (size_t)-1 && !m_mTrackMap.contains(nTrack))
		Issue(h, CIOService::EPRIORITY::EP_WARNING, I_NOTRACK, "Essence element track number " + Hex32(nTrack) + " does not match the TrackNumber of a file package track!");
	const bool bFirst = bPicture && !t.bDecoded;
	if (bFirst)
		DecodeFirstFrame(h, t, k);
	if (bPicture && ((t.bMPEG2 && t.vPicTypes.size() < m_nMaxPicTypes) || (t.pVideo && t.pVideo->Samples() < m_nMaxH26xFrames)
		|| (!bFirst && t.pH26x && t.pH26x->AccessUnits() < m_nMaxH26xFrames)))
		ScanPictureType(t, k, bFirst);
	if (bSound)
		CheckSoundElement(t, k);
}

void CMXFParser::DecodeFirstFrame(int hti, ESSTRACK& t, const KLV& k)
{
	t.bDecoded = true;
	const DWORD n = (DWORD)std::min<QWORD>(k.nAvail, m_nMaxFirstFrame);
	std::vector<BYTE> v((size_t)n + 16, 0);
	if (n == 0 || !ReadAt(k.nValuePos, v.data(), n)) {
		OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_WARNING, "Empty or unreadable picture element!");
		return;
	}
	const BYTE* p = v.data();
	// MPEG-4 Visual uses the same start code prefix (0xb3 is a GOV header there): check the descriptor's coding label first
	bool bMPEG4 = false;
	if (const auto it = m_mTrackMap.find(t.nTrackNumber); it != m_mTrackMap.end() && m_nTrackMapMetadata < m_vMetadata.size() && it->second.nDescriptor < m_vMetadata[m_nTrackMapMetadata].vSets.size()) {
		UL ul;
		bMPEG4 = GetUL(m_vMetadata[m_nTrackMapMetadata].vSets[it->second.nDescriptor], T_PictureEssenceCoding, ul) && ul[8] == 0x04 && ul[9] == 0x01 && ul[10] == 0x02 && ul[11] == 0x02 && ul[12] == 0x01 && ul[13] == 0x20;
	}
	if (bMPEG4) {
		t.sCodec = "MPEG-4 Visual";
		t.pVideo = codec::CreateVideoStream(codec::EVideo::Mpeg4);
		codec::CCodecOutput out;
		t.pVideo->Config(std::span<const BYTE>(p, n), &out);
		const codec::VideoInfo& inf = t.pVideo->Info();
		t.nWidth = inf.nWidth;
		t.nHeight = inf.nHeight;
		t.sCodecDetail = "MPEG-4 Visual: " + inf.Short();
		EmitCodecOutput(OSNodeCreateValue(hti, 1, t.sCodecDetail), out);
	} else if (n >= 4 && p[0] == 0 && p[1] == 0 && p[2] == 1 && (p[3] == 0xb3 || p[3] == 0xb8 || p[3] == 0x00 || p[3] == 0xb5))
		DecodeMPEG2(hti, t, p, n);
	else if (n >= 5 && p[0] == 0 && p[1] == 0 && p[2] == 2 && p[3] == 0x80 && p[4] >= 1 && p[4] <= 3)
		DecodeDNx(hti, t, p, n);
	else if (n >= 8 && memcmp(p + 4, "icpf", 4) == 0)
		DecodeProRes(hti, t, p, n);
	else if (n >= 4 && p[0] == 0xff && p[1] == 0x4f && p[2] == 0xff && p[3] == 0x51)
		DecodeJ2K(hti, t, p, n);
	else if (n >= 5 && p[0] == 0 && p[1] == 0 && ((p[2] == 1 && (p[3] & 0x80) == 0) || (p[2] == 0 && p[3] == 1 && (p[4] & 0x80) == 0)))
		DecodeAVC(hti, t, p, n);
	else if (n >= 80 && p[0] == 0x1f && (p[1] & 0x0f) == 0x07)
		DecodeDV(hti, t, p, n);
	else {
		t.sCodec = "unknown/uncompressed";
		OSNodeCreateValue(hti, 2, "First frame: no known codec signature, first bytes " + Hex(p, n, 16));
	}
}

/*static*/ int CMXFParser::MPEG2PictureType(const BYTE* p, DWORD n, bool* pSeq, bool* pGOP, bool* pClosed)
{
	for (DWORD i = 0; i + 6 <= n; ++i) {
		if (p[i] != 0 || p[i + 1] != 0 || p[i + 2] != 1)
			continue;
		const BYTE c = p[i + 3];
		if (c == 0xb3 && pSeq)
			*pSeq = true;
		else if (c == 0xb8 && i + 8 <= n) {
			if (pGOP)
				*pGOP = true;
			if (pClosed)
				*pClosed = ((p[i + 7] >> 6) & 1) != 0;
		} else if (c == 0x00)
			return (p[i + 5] >> 3) & 7;
		else if (c >= 0x01 && c <= 0xaf)
			return 0; // slice before a picture header
		i += 2;
	}
	return 0;
}

// picture element: the whole element up to codec::VIDEO_FRAME_FULL, else its head and tail, for the codec module streams;
// bFirst: the first element (H.264: already analysed by DecodeAVC())
void CMXFParser::ScanPictureType(ESSTRACK& t, const KLV& k, bool bFirst)
{
	const QWORD nAvail = k.nAvail;
	const DWORD n = (DWORD)std::min<QWORD>(nAvail, nAvail <= codec::VIDEO_FRAME_FULL ? codec::VIDEO_FRAME_FULL : codec::VIDEO_FRAME_HEAD);
	std::vector<BYTE> v(n);
	if (n == 0 || !ReadAt(k.nValuePos, v.data(), n))
		return;
	std::vector<BYTE> vTail;
	if (nAvail > n && t.pVideo) {
		vTail.resize((size_t)std::min<QWORD>(codec::VIDEO_FRAME_TAIL, nAvail - n));
		if (!ReadAt(k.nValuePos + nAvail - vTail.size(), vTail.data(), (DWORD)vTail.size()))
			vTail.clear();
	}
	const QWORD nFull = std::max<QWORD>(k.nLen, n);
	if (t.pVideo && t.pVideo->Samples() < m_nMaxH26xFrames)
		t.pVideo->Frame(v, -1, nullptr, nFull > n ? nFull : 0, vTail);
	if (t.pH26x) {
		if (!bFirst && t.pH26x->AccessUnits() < m_nMaxH26xFrames)
			t.pH26x->Frame(v, -1, nullptr, (QWORD)n >= k.nLen);
		return;
	}
	if (!t.bMPEG2 || t.vPicTypes.size() >= m_nMaxPicTypes)
		return;
	bool bSeq = false, bGOP = false, bClosed = false;
	t.vPicTypes.push_back((BYTE)MPEG2PictureType(v.data(), std::min<DWORD>(n, 16 * 1024), &bSeq, &bGOP, &bClosed));
	if (bSeq)
		++t.nSeqHeaders;
	if (bGOP) {
		++t.nGOPs;
		if (bClosed)
			++t.nClosedGOPs;
	}
}

// MPEG-2 video first frame: sequence header and extensions by the shared codec module (CodecMpegVideo.h), the frames are
// analysed by ScanPictureType()
// TODO move the VC-3/ProRes/JPEG 2000/DV header decoders to the shared codec module (also used by the MOV and MKV parsers)
void CMXFParser::DecodeMPEG2(int hti, ESSTRACK& t, const BYTE* p, DWORD n) const
{
	t.bMPEG2 = true;
	t.pVideo = codec::CreateVideoStream(codec::EVideo::Mpeg2);
	codec::CCodecOutput out;
	const bool bSeq = t.pVideo->Config(std::span<const BYTE>(p, n), &out);
	if (!bSeq) {
		t.sCodec = "MPEG-2 video";
		OSNodeCreateValue(hti, 1, "MPEG-2 video: first frame without sequence header");
		return;
	}
	const codec::VideoInfo& inf = t.pVideo->Info();
	t.nWidth = inf.nWidth;
	t.nHeight = inf.nHeight;
	t.nProfileLevel = inf.nProfileLevel;
	t.nChroma = inf.nChroma;
	t.nBitRate = (DWORD)std::min<QWORD>(inf.nBitrate / 400, 0x3fffffff);
	t.sCodec = "MPEG-2 " + (inf.nProfileLevel ? codec::Mpeg2ProfileLevel(inf.nProfileLevel) : std::string("(MPEG-1 sequence)"));
	t.sCodecDetail = "MPEG-2 video: " + inf.Short();
	EmitCodecOutput(OSNodeCreateValue(hti, 1, t.sCodecDetail), out);
	if (inf.nWidth == 0 || inf.nHeight == 0)
		OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_WARNING, "MPEG-2 sequence header with size 0!");
}

void CMXFParser::DecodeAVC(int hti, ESSTRACK& t, const BYTE* p, DWORD n) const
{
	t.bAVC = true;
	t.sCodec = "H.264/AVC";
	if (!t.pH26x)
		t.pH26x = std::make_shared<codec::CH26xStream>(codec::EH26x::Avc);
	// parameter sets and SEI of the first frame, decoded by the shared codec module (CodecH26x.h)
	codec::CCodecOutput out;
	DWORD nNALs = 0;
	for (DWORD i = (DWORD)codec::FindStartCode(p, n, 0); i + 3 < n && nNALs < 64; ++nNALs) {
		const DWORD j = (DWORD)codec::FindStartCode(p, n, i + 3);
		DWORD e = j;
		if (j < n)
			while (e > i + 4 && p[e - 1] == 0) // zero byte of a following 4 byte start code
				--e;
		const unsigned nType = p[i + 3] & 0x1f;
		if (nType == 6 || nType == 7 || nType == 8 || nType == 13 || nType == 15)
			t.pH26x->DecodeNal(std::span<const BYTE>(p + i + 3, e - i - 3), out);
		i = j;
	}
	EmitCodecOutput(hti, out);
	codec::CCodecOutput tr;
	t.pH26x->Frame(std::span<const BYTE>(p, n), -1, &tr, false);
	for (const auto& l : tr.Lines())
		OSNodeCreateValue(hti, 2, "H.264/AVC access unit: " + l.sText);
	if (!t.pH26x->HasSps()) {
		OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_INFO, "No SPS in the first frame.");
		return;
	}
	const codec::H26xInfo& inf = t.pH26x->Info();
	t.nAVCProfile = inf.nProfile;
	t.nAVCLevel = inf.nLevel;
	t.nAVCConstraints = inf.nConstraints;
	t.nChroma = inf.nChromaFormat;
	t.bIntraOnly = (inf.nConstraints & 0x10) != 0 && (inf.nProfile == 110 || inf.nProfile == 122 || inf.nProfile == 244);
	t.sCodec = "H.264/AVC " + inf.ProfileLevel();
	if (inf.nWidth > 0 && inf.nHeight > 0) {
		t.nWidth = inf.nWidth;
		t.nHeight = inf.nHeight;
	}
	t.sCodecDetail = "SPS: " + inf.Short();
	OSNodeCreateValue(hti, 1, t.sCodecDetail);
}

void CMXFParser::DecodeDNx(int hti, ESSTRACK& t, const BYTE* p, DWORD n) const
{
	t.sCodec = "VC-3 (DNxHD/DNxHR)";
	if (n < 0x2c) {
		OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_WARNING, "VC-3 frame header truncated!");
		return;
	}
	const DWORD nHeight = MXFBE16(p + 0x18), nWidth = MXFBE16(p + 0x1a), nCID = MXFBE32(p + 0x28);
	const DWORD nBits = (p[0x21] >> 5) & 3;
	const bool bInterlaced = (p[5] & 0x02) != 0;
	t.nWidth = nWidth;
	t.nHeight = nHeight;
	t.sCodec = DNxCIDName(nCID);
	t.bIntraOnly = true;
	t.sCodecDetail = "VC-3 frame: header prefix " + Hex(p, 5, 5) + ", " + DNxCIDName(nCID) + " (CID " + ToString(nCID) + "), " + ToString(nWidth) + "x" + ToString(nHeight)
		+ (bInterlaced ? " per field, interlaced" : ", progressive") + ", " + (nBits == 1 ? "8 bit" : nBits == 2 ? "10 bit" : nBits == 3 ? "12 bit" : "bit depth ?");
	OSNodeCreateValue(hti, 1, t.sCodecDetail);
}

void CMXFParser::DecodeProRes(int hti, ESSTRACK& t, const BYTE* p, DWORD n) const
{
	t.sCodec = "Apple ProRes";
	t.bIntraOnly = true;
	if (n < 28) {
		OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_WARNING, "ProRes frame header truncated!");
		return;
	}
	const DWORD nFrameSize = MXFBE32(p), nHeaderSize = MXFBE16(p + 8), nWidth = MXFBE16(p + 16), nHeight = MXFBE16(p + 18);
	const DWORD nChroma = p[20] >> 6, nInterlace = (p[20] >> 2) & 3, nAlpha = p[25] & 15;
	std::string sCreator;
	for (int i = 12; i < 16; ++i)
		sCreator += (p[i] >= 0x20 && p[i] < 0x7f) ? (char)p[i] : '.';
	t.nWidth = nWidth;
	t.nHeight = nHeight;
	t.nChroma = (nChroma == 2 ? 2u : nChroma == 3 ? 3u : 0u);
	t.sCodecDetail = "ProRes frame: size " + ToString(nFrameSize) + ", header " + ToString(nHeaderSize) + ", version " + ToString(MXFBE16(p + 10)) + ", creator '" + sCreator + "', "
		+ ToString(nWidth) + "x" + ToString(nHeight) + ", " + (nChroma == 2 ? "4:2:2" : nChroma == 3 ? "4:4:4" : "chroma ?")
		+ (nInterlace == 0 ? ", progressive" : nInterlace == 1 ? ", interlaced, top field first" : nInterlace == 2 ? ", interlaced, bottom field first" : ", interlace mode 3")
		+ ", primaries " + ToString((unsigned)p[22]) + ", transfer " + ToString((unsigned)p[23]) + ", matrix " + ToString((unsigned)p[24]) + (nAlpha ? ", alpha" : "");
	OSNodeCreateValue(hti, 1, t.sCodecDetail);
}

void CMXFParser::DecodeJ2K(int hti, ESSTRACK& t, const BYTE* p, DWORD n) const
{
	t.sCodec = "JPEG 2000";
	t.bIntraOnly = true;
	if (n < 4 + 38) {
		OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_WARNING, "JPEG 2000 SIZ marker truncated!");
		return;
	}
	const BYTE* s = p + 4;
	const DWORD nLsiz = MXFBE16(s), nRsiz = MXFBE16(s + 2), nX = MXFBE32(s + 4), nY = MXFBE32(s + 8), nXO = MXFBE32(s + 12), nYO = MXFBE32(s + 16);
	const DWORD nXT = MXFBE32(s + 20), nYT = MXFBE32(s + 24), nC = MXFBE16(s + 36);
	t.nWidth = nX > nXO ? nX - nXO : 0;
	t.nHeight = nY > nYO ? nY - nYO : 0;
	std::string sComp;
	for (DWORD i = 0; i < nC && i < 4 && 4 + 38 + (size_t)(i + 1) * 3 <= n; ++i) {
		const BYTE* c = s + 38 + (size_t)i * 3;
		sComp += (i ? ", " : "") + ToString((c[0] & 0x7f) + 1u) + " bit " + ToString((unsigned)c[1]) + "x" + ToString((unsigned)c[2]);
	}
	t.sCodec = "JPEG 2000 " + RsizName(nRsiz);
	t.sCodecDetail = "JPEG 2000 codestream: Rsiz " + ToString(nRsiz) + " (" + RsizName(nRsiz) + "), " + ToString(t.nWidth) + "x" + ToString(t.nHeight) + ", tiles " + ToString(nXT) + "x"
		+ ToString(nYT) + ", " + ToString(nC) + " components (" + sComp + ")";
	OSNodeCreateValue(hti, 1, t.sCodecDetail);
	if (nLsiz != 38 + 3 * nC)
		OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_WARNING, "SIZ length " + ToString(nLsiz) + " does not match " + ToString(nC) + " components!");
}

void CMXFParser::DecodeDV(int hti, ESSTRACK& t, const BYTE* p, DWORD n) const
{
	t.sCodec = "DV";
	t.bIntraOnly = true;
	const bool b625 = (p[3] & 0x80) != 0;
	t.nHeight = b625 ? 576u : 480u;
	t.nWidth = 720;
	t.sCodecDetail = "DV frame: " + std::string(b625 ? "625/50" : "525/59.94") + ", APT " + ToString(p[4] & 7u) + ", " + ToString(n) + " bytes read";
	OSNodeCreateValue(hti, 1, t.sCodecDetail);
}

void CMXFParser::CheckSoundElement(ESSTRACK& t, const KLV& k)
{
	if (!t.bSoundChecked) {
		t.bSoundChecked = true;
		t.bD10Sound = (t.nItem == 0x06 && t.nElement == 0x10);
		if (m_nTrackMapMetadata < m_vMetadata.size()) {
			const METADATA& md = m_vMetadata[m_nTrackMapMetadata];
			const SET* d = Descriptor(md, t.nTrackNumber);
			if (d) {
				QWORD u = 0;
				if (GetUInt(*d, T_BlockAlign, u))
					t.nBlockAlign = (DWORD)u;
				if (GetUInt(*d, T_ChannelCount, u))
					t.nChannels = (DWORD)u;
				if (GetUInt(*d, T_QuantizationBits, u))
					t.nBits = (DWORD)u;
				GetRational(*d, T_AudioSamplingRate, t.nAudioNum, t.nAudioDen);
				if (!GetRational(*d, T_SampleRate, t.nEditNum, t.nEditDen)) {
					const auto it = m_mTrackMap.find(t.nTrackNumber);
					if (it != m_mTrackMap.end()) {
						t.nEditNum = it->second.nEditNum;
						t.nEditDen = it->second.nEditDen;
					}
				}
			}
		}
	}
	QWORD nSamples = 0;
	if (t.bD10Sound) {
		BYTE h[4];
		if (k.nAvail < 4 || !ReadAt(k.nValuePos, h, 4)) {
			++t.nSizeErrors;
			return;
		}
		const DWORD nLE = h[1] | ((DWORD)h[2] << 8);
		const DWORD nCh = 8;
		if (4 + (QWORD)nLE * nCh * 4 == k.nLen)
			nSamples = nLE;
		else {
			if (t.nSizeErrors++ == 0)
				t.sSizeExample = "element at " + ToString(k.nPos) + ": " + ToString(k.nLen) + " bytes, but the AES3 element header says " + ToString(nLE) + " samples ("
					+ ToString(4 + (QWORD)nLE * nCh * 4) + " bytes)";
			return;
		}
	} else {
		if (t.nBlockAlign == 0)
			return;
		if (k.nLen % t.nBlockAlign != 0 && t.nSizeErrors++ == 0)
			t.sSizeExample = "element at " + ToString(k.nPos) + ": " + ToString(k.nLen) + " bytes is no multiple of BlockAlign " + ToString(t.nBlockAlign);
		nSamples = k.nLen / t.nBlockAlign;
	}
	if (t.vFirstCounts.size() < 10)
		t.vFirstCounts.push_back((DWORD)std::min<QWORD>(nSamples, 0xffffffffu));
	const QWORD nIndex = t.nCount; // 1-based element number
	t.nSamples += nSamples;
	if (t.nAudioNum == 0 || t.nAudioDen == 0 || t.nEditNum == 0 || t.nEditDen == 0)
		return;
	// samples per edit unit = audio rate / edit rate, e.g. 48000 at 30000/1001: 1602, 1601, 1602, 1601, 1602
	const double fPerEU = (double)t.nAudioNum * t.nEditDen / ((double)t.nAudioDen * t.nEditNum);
	if (fPerEU <= 1.0 || (double)nSamples > fPerEU * 4 + 2)
		return; // clip wrapped or edit rate = sample rate
	const double fLo = floor(fPerEU), fHi = ceil(fPerEU);
	if (((double)nSamples < fLo || (double)nSamples > fHi) && t.nCountErrors++ == 0)
		t.sCumExample = "element #" + ToString(nIndex) + " at " + ToString(k.nPos) + ": " + ToString(nSamples) + " samples, " + CFLACParser::Fixed(fPerEU, 2) + " per edit unit expected";
	const double fExpected = fPerEU * (double)nIndex;
	if (fabs((double)t.nSamples - fExpected) > 1.0 && t.nCumErrors++ == 0 && t.nCountErrors == 0)
		t.sCumExample = "after element #" + ToString(nIndex) + ": " + ToString(t.nSamples) + " samples, " + CFLACParser::Fixed(fExpected, 1) + " expected";
}

// -------------------------------------------------------------------------------------------------------------------------
// main walk

QWORD CMXFParser::NextPartitionPos(QWORD nFrom) const
{
	QWORD n = GetReadFileSize();
	for (const RIPENTRY& r : m_vRIP) {
		const QWORD nAbs = m_nRunIn + r.nOffset;
		if (r.nOffset < n && nAbs > nFrom && nAbs < n)
			n = nAbs;
	}
	if (m_nRIPPos > nFrom && m_nRIPPos < n)
		n = m_nRIPPos;
	for (const PARTITION& pt : m_vPartitions) {
		const QWORD nAbs = m_nRunIn + pt.nFooter;
		if (pt.nFooter != 0 && pt.nFooter < n && nAbs > nFrom && nAbs < n)
			n = nAbs;
	}
	return n;
}

bool CMXFParser::ReadFile(int hti)
{
	m_htiFile = hti;
	const QWORD nFileSize = GetReadFileSize();
	m_bFast = (Settings.nFastmodeCount > 0);
	{
		const DWORD n = (DWORD)std::min<QWORD>(nFileSize, m_nMaxRunIn + 17);
		std::vector<BYTE> v(n);
		if (n < 17 || !ReadAt(0, v.data(), n)) {
			OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_ERROR, "File too short for a MXF partition pack!");
			m_sSummary = "This might not be a valid MXF file.";
			return true;
		}
		bool bFound = false;
		for (DWORD i = 0; i + 17 <= n && !bFound; ++i) {
			if (v[i] != 0x06 || memcmp(v.data() + i, s_aPartitionKey, 13) != 0 || v[i + 13] < 2 || v[i + 13] > 4 || v[i + 15] != 0 || (i > 0 && v[i + 13] != 2))
				continue;
			m_nRunIn = i;
			bFound = true;
		}
		if (!bFound) {
			OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_ERROR, "No MXF partition pack in the first 64 KB!");
			m_sSummary = "This might not be a valid MXF file.";
			return true;
		}
		if (m_nRunIn) {
			const int h = OSNodeCreate(hti, 0, "data before the header partition pack", "Run-In", m_nRunIn);
			OSNodeCreateValue(h, 2, Hex(v.data(), (size_t)m_nRunIn, 32));
			OSNodeCreateAlert(h, CIOService::EPRIORITY::EP_INFO, "Run-in of " + ToString(m_nRunIn) + " bytes, the partition offsets are relative to the header partition pack.");
		}
	}
	m_nWinLen = 0;
	ReadRIP(nFileSize);
	QWORD nPos = m_nRunIn;
	while (nPos < nFileSize) {
		const int htiPart = m_vPartitions.empty() ? hti : m_vPartitions.back().hti;
		m_nWinLoad = (m_eRegion == EREGION::ESSENCE ? m_nEssenceWindow : m_nWindowSize);
		KLV k;
		std::string sError;
		const EKLV e = ReadKLV(nPos, k, sError);
		if (e == EKLV::END) {
			m_nTrailing = nFileSize - nPos;
			if (m_nTrailing)
				OSNodeCreateAlert(htiPart, CIOService::EPRIORITY::EP_WARNING, ToString(m_nTrailing) + " bytes at the end of the file are no complete KLV!");
			break;
		}
		if (e == EKLV::NOKEY && k.nLenBytes && !k.bTruncated && !m_vPartitions.empty() && (m_eRegion == EREGION::METADATA || m_eRegion == EREGION::PACK)) {
			// foreign key (e.g. Avid AUID keys for meta dictionary objects): accept it if the next KLV starts with a SMPTE UL or the file ends
			const QWORD nAfter = k.nValuePos + k.nAvail;
			BYTE next[4] = {};
			if (k.nLen > 0 && (nAfter == nFileSize || (ReadAt(nAfter, next, 4) && memcmp(next, s_aULPrefix, 4) == 0))) {
				const int htiP = m_vPartitions.back().hti;
				++m_nKLVs;
				++m_nForeign;
				if (m_nForeign == 1)
					OSNodeCreateAlert(htiP, CIOService::EPRIORITY::EP_INFO, "KLV with a non-SMPTE key at " + ToString(nPos) + " (e.g. Avid meta dictionary objects), not decoded.");
				if (Settings.nVerbosity >= 4 || m_nForeign <= 5)
					OSNodeCreate(htiP, k.nPos, ULToString(k.key.data()), "Foreign KLV", nAfter - k.nPos);
				if (m_vPartitions.back().nMetadata < m_vMetadata.size())
					m_vMetadata[m_vPartitions.back().nMetadata].nBytes += nAfter - k.nPos;
				nPos = nAfter;
				continue;
			}
		}
		if (e != EKLV::OK) {
			const std::string s = (e == EKLV::NOKEY ? "No KLV key (06.0e.2b.34) at " + ToString(nPos) : "Invalid KLV at " + ToString(nPos) + ": " + sError);
			const EISSUE eIssue = (e == EKLV::NOKEY ? I_RESYNC : I_BER);
			QWORD nFound = 0;
			if (FindKey(nPos + (e == EKLV::BADBER ? 16 : 1), nFound)) {
				m_nSkippedBytes += nFound - nPos;
				Issue(htiPart, CIOService::EPRIORITY::EP_ERROR, eIssue, s + ", next key at " + ToString(nFound) + " (" + ToString(nFound - nPos) + " bytes skipped)!");
				nPos = nFound;
				continue;
			}
			m_nSkippedBytes += nFileSize - nPos;
			Issue(htiPart, CIOService::EPRIORITY::EP_ERROR, eIssue, s + ", no further key found, parsing stopped!");
			break;
		}
		++m_nKLVs;
		const BYTE* key = k.key.data();
		const QWORD nTotal = k.nValuePos - k.nPos + k.nAvail;
		QWORD nNext = k.nValuePos + k.nAvail;
		const bool bPartition = ULMatch(key, s_aPartitionKey, 13) && key[15] == 0 && key[13] >= 2 && key[13] <= 4 && ((key[14] >= 1 && key[14] <= 4) || (key[13] == 3 && key[14] == 0x11));
		const bool bSMPTEEssence = (key[8] == 0x0d && key[9] == 0x01 && key[10] == 0x03 && key[11] == 0x01);
		const bool bEssence = ULMatch(key, s_aEncryptedKey, 16) || (key[4] == 0x01 && bSMPTEEssence) || (key[4] == 0x02 && bSMPTEEssence && (key[12] == 0x04 || key[12] == 0x14))
			|| (key[4] == 0x01 && key[8] == 0x0e && key[10] == 0x03 && key[11] == 0x01);
		if (bPartition) {
			EndPartition(k.nPos);
			ReadPartitionPack(hti, k);
		} else if (ULMatch(key, s_aRIPKey, 16)) {
			EndPartition(k.nPos);
			m_eRegion = EREGION::NONE;
			ShowRIP(hti, k);
		} else if (m_vPartitions.empty()) {
			Issue(hti, CIOService::EPRIORITY::EP_ERROR, I_OUTSIDE, "KLV " + ULToString(key) + " before the first partition pack!");
		} else if (ULMatch(key, s_aFillKey, 16)) {
			++m_nFills;
			m_nFillBytes += nTotal;
			if (Settings.nVerbosity >= 3 && m_nTraced < Settings.nTraceMoviEntries) {
				++m_nTraced;
				OSNodeCreate(htiPart, k.nPos, "", "KLV Fill", nTotal);
			}
		} else if (ULMatch(key, s_aPrimerKey, 16)) {
			if (m_eRegion != EREGION::PACK)
				EndRegion(k.nPos);
			ReadPrimer(htiPart, k);
		} else if (ULMatch(key, s_aIndexKey, 16)) {
			PARTITION& pt = m_vPartitions.back();
			if (m_eRegion == EREGION::METADATA)
				EndRegion(k.nPos);
			if (m_eRegion != EREGION::INDEX) {
				if (pt.nEssencePos)
					OSNodeCreateAlert(htiPart, CIOService::EPRIORITY::EP_WARNING, "Index table segment after essence in the same partition!");
				m_eRegion = EREGION::INDEX;
				if (!pt.nIndexPos)
					pt.nIndexPos = k.nPos;
				if (!OnKAG(k.nPos, pt))
					OSNodeCreateAlert(htiPart, CIOService::EPRIORITY::EP_WARNING, "Index table does not start on the KAG grid (KAGSize " + ToString(pt.nKAG) + ")!");
			}
			if (m_bFast) {
				EndPartition(k.nPos);
				nNext = NextPartitionPos(k.nPos);
				m_bStoppedFast = true;
			} else
				ReadIndexSegment(htiPart, k);
		} else if (key[4] == 0x02 && (key[5] & 0x07) == 0x03 && !bEssence) {
			if (m_eRegion == EREGION::INDEX || m_eRegion == EREGION::ESSENCE)
				Issue(htiPart, CIOService::EPRIORITY::EP_WARNING, I_OUTSIDE, "Local set " + ULToString(key) + " at " + ToString(k.nPos) + " after index table/essence!");
			if (key[5] != 0x53) {
				++m_nDark;
				Issue(htiPart, CIOService::EPRIORITY::EP_INFO, I_DARK, "Local set " + ULToString(key) + " at " + ToString(k.nPos) + " with unsupported tag/length coding 0x" + ToHexString(key[5]) + ", not decoded.");
			} else {
				if (m_eRegion == EREGION::PACK)
					m_eRegion = EREGION::METADATA;
				ReadLocalSet(htiPart, k);
			}
		} else if (bEssence) {
			if (m_eRegion == EREGION::METADATA || m_eRegion == EREGION::INDEX)
				EndRegion(k.nPos);
			m_eRegion = EREGION::ESSENCE;
			if (m_bFast) {
				EndPartition(k.nPos);
				nNext = NextPartitionPos(k.nPos);
				m_bStoppedFast = true;
			} else {
				const bool bTrace = (Settings.nVerbosity >= 2 && m_nTraced < Settings.nTraceMoviEntries);
				if (bTrace)
					++m_nTraced;
				ReadEssence(htiPart, k, bTrace);
			}
		} else {
			++m_nDark;
			if (m_nDark <= 20 || Settings.nVerbosity >= 4)
				OSNodeCreate(htiPart, k.nPos, ULToString(key) + " (" + ULCategory(key) + ")", "Unknown KLV", nTotal);
			else if (m_nDark == 21)
				OSNodeCreateValue(htiPart, "... further unknown KLVs not listed");
		}
		if (k.bTruncated) {
			m_bTruncated = true;
			OSNodeCreateAlert(htiPart, CIOService::EPRIORITY::EP_ERROR, "KLV at " + ToString(k.nPos) + " (" + ULToString(key) + ") exceeds the end of the file: " + ToString(k.nAvail) + " of "
				+ ToString(k.nLen) + " bytes available!");
			nPos = nFileSize;
			break;
		}
		nPos = nNext;
		OSStatsSet(nPos);
	}
	EndPartition(std::min<QWORD>(nPos, nFileSize));
	if (m_eRegion == EREGION::ESSENCE && m_nTraced >= Settings.nTraceMoviEntries && m_nKLVs > m_nTraced && Settings.nVerbosity >= 2)
		OSNodeCreateValue(m_vPartitions.empty() ? hti : m_vPartitions.back().hti, "... essence elements beyond the first " + ToString(Settings.nTraceMoviEntries) + " were not traced (-t####)");

	const size_t nMD = ChooseMetadata();
	if (nMD < m_vMetadata.size()) {
		BuildTrackMap(m_vMetadata[nMD]);
		m_nTrackMapMetadata = nMD;
		AnalyseMetadata(hti, m_vMetadata[nMD]);
	} else
		OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_ERROR, "No header metadata found!");
	if (!m_bFast)
		ShowEssence(hti);
	CheckIndex(hti);
	CheckPartitions(hti);
	Summary();
	return true;
}

size_t CMXFParser::ChooseMetadata() const
{
	size_t nBest = (size_t)-1;
	int nBestScore = -1;
	for (size_t i = 0; i < m_vMetadata.size(); ++i) {
		const METADATA& md = m_vMetadata[i];
		if (md.vSets.empty() || md.nPartition >= m_vPartitions.size())
			continue;
		const BYTE nStatus = m_vPartitions[md.nPartition].nStatus;
		const int nScore = (nStatus == 4 ? 4 : nStatus == 2 ? 3 : nStatus == 3 ? 2 : 1);
		if (nScore > nBestScore) {
			nBest = i;
			nBestScore = nScore;
		}
	}
	return nBest;
}

// -------------------------------------------------------------------------------------------------------------------------
// structural metadata

std::string CMXFParser::PackageName(const METADATA& md, const BYTE* umid) const
{
	bool bZero = true;
	for (int i = 0; i < 32 && bZero; ++i)
		bZero = (umid[i] == 0);
	if (bZero)
		return "(zero, end of the reference chain)";
	if (m_pPackagesMD == &md) {
		std::array<BYTE, 32> a;
		memcpy(a.data(), umid, 32);
		const auto it = m_mPackages.find(a);
		if (it != m_mPackages.end()) {
			const SET& p = md.vSets[it->second];
			std::string sName;
			GetString(p, T_PackageName, sName);
			return p.sName + (sName.empty() ? "" : " '" + sName + "'");
		}
		return "external package " + UUIDToString(umid + 16);
	}
	return "package " + UUIDToString(umid + 16);
}

std::string CMXFParser::SetSummary(const METADATA& md, const SET& s) const
{
	std::string r;
	QWORD u = 0, u2 = 0;
	long long i = 0;
	DWORD nNum = 0, nDen = 0;
	UL ul;
	std::string str;
	std::vector<UL> v;
	std::array<BYTE, 32> umid;
	auto Add = [&r](const std::string& s2) { if (!s2.empty()) r += (r.empty() ? "" : ", ") + s2; };
	auto Kind = [&](const SET& x) -> int {
		UL dd;
		if (GetUL(x, T_DataDefinition, dd))
			return DataDefKind(dd);
		return -1;
	};
	auto SeqOf = [&](const SET& t) -> const SET* {
		std::vector<UL> vs;
		GetRefs(t, T_Sequence, vs);
		if (vs.empty())
			return nullptr;
		const auto it = md.mUID.find(vs[0]);
		return it == md.mUID.end() ? nullptr : &md.vSets[it->second];
	};
	switch (s.eSet) {
	case ESET::PREFACE:
		if (GetUL(s, T_OperationalPattern, ul))
			Add(OPName(ul.data()).empty() ? "OP " + ULToString(ul.data()) : OPName(ul.data()));
		if (GetUInt(s, T_Version, u))
			Add("version " + ToString(u >> 8) + "." + ToString(u & 0xff));
		GetRefs(s, T_Identifications, v);
		Add(ToString(v.size()) + " identifications");
		GetRefs(s, T_EssenceContainers, v);
		Add(ToString(v.size()) + " essence containers");
		GetRefs(s, T_DMSchemes, v);
		if (!v.empty())
			Add(ToString(v.size()) + " DM schemes");
		if (const PROP* p = FindProp(s, T_LastModifiedDate); p && p->nLen == 8)
			Add("modified " + Timestamp(s.v.data() + p->nOffset));
		break;
	case ESET::IDENTIFICATION: {
		std::string sCompany, sProduct, sVersion, sPlatform;
		GetString(s, T_CompanyName, sCompany);
		GetString(s, T_ProductName, sProduct);
		GetString(s, T_VersionString, sVersion);
		GetString(s, T_Platform, sPlatform);
		Add("'" + sCompany + "' '" + sProduct + "' '" + sVersion + "'");
		if (const PROP* p = FindProp(s, T_ProductVersion); p && p->nLen == 10)
			Add("product version " + Version(s.v.data() + p->nOffset));
		if (const PROP* p = FindProp(s, T_ToolkitVersion); p && p->nLen == 10)
			Add("toolkit " + Version(s.v.data() + p->nOffset));
		if (!sPlatform.empty())
			Add("platform '" + sPlatform + "'");
		if (const PROP* p = FindProp(s, T_ModificationDate); p && p->nLen == 8)
			Add("modified " + Timestamp(s.v.data() + p->nOffset));
		break;
	}
	case ESET::CONTENTSTORAGE:
		GetRefs(s, T_Packages, v);
		Add(ToString(v.size()) + " packages");
		GetRefs(s, T_EssenceContainerData, v);
		Add(ToString(v.size()) + " essence container data");
		break;
	case ESET::ESSENCECONTAINERDATA:
		if (GetUMID(s, T_LinkedPackageUID, umid))
			Add("-> " + PackageName(md, umid.data()));
		if (GetUInt(s, T_IndexSID, u))
			Add("IndexSID " + ToString(u));
		if (GetUInt(s, T_BodySID, u))
			Add("BodySID " + ToString(u));
		break;
	case ESET::MATERIALPACKAGE: case ESET::SOURCEPACKAGE: {
		if (GetString(s, T_PackageName, str))
			Add("'" + str + "'");
		GetRefs(s, T_Tracks, v);
		Add(ToString(v.size()) + " tracks");
		if (s.eSet == ESET::SOURCEPACKAGE) {
			GetRefs(s, T_Descriptor, v);
			const auto it = v.empty() ? md.mUID.end() : md.mUID.find(v[0]);
			if (it != md.mUID.end()) {
				const ESET e = md.vSets[it->second].eSet;
				Add(e == ESET::OTHERDESCRIPTOR || e == ESET::UNKNOWN ? "physical/other source package (" + md.vSets[it->second].sName + ")" : std::string("file package"));
			} else if (v.empty())
				Add("no descriptor");
		}
		if (GetUMID(s, T_PackageUID, umid))
			Add("UMID " + UMIDToString(umid.data()));
		break;
	}
	case ESET::TRACK: case ESET::STATICTRACK: case ESET::EVENTTRACK: {
		if (GetUInt(s, T_TrackID, u))
			Add("TrackID " + ToString(u));
		if (GetUInt(s, T_TrackNumber, u))
			Add("TrackNumber " + Hex32((DWORD)u));
		if (GetString(s, T_TrackName, str) && !str.empty())
			Add("'" + str + "'");
		const SET* pSeq = SeqOf(s);
		if (pSeq) {
			const int k = Kind(*pSeq);
			if (k >= 0)
				Add(KindName(k));
		}
		if (GetRational(s, T_EditRate, nNum, nDen) || GetRational(s, T_EventEditRate, nNum, nDen))
			Add("EditRate " + Rational(nNum, nDen));
		if (GetInt(s, T_Origin, i))
			Add("Origin " + ToString(i));
		break;
	}
	case ESET::SEQUENCE: case ESET::SOURCECLIP: case ESET::TIMECODE: case ESET::FILLER: case ESET::DMSEGMENT: case ESET::DMSOURCECLIP: case ESET::ESSENCEGROUP: {
		const int k = Kind(s);
		if (k >= 0)
			Add(KindName(k));
		if (GetInt(s, T_Duration, i))
			Add("duration " + (i < 0 ? std::string("unknown") : ToString(i)));
		if (s.eSet == ESET::SEQUENCE) {
			GetRefs(s, T_StructuralComponents, v);
			Add(ToString(v.size()) + " components");
		} else if (s.eSet == ESET::SOURCECLIP || s.eSet == ESET::DMSOURCECLIP) {
			if (GetInt(s, T_StartPosition, i))
				Add("start " + ToString(i));
			if (GetUMID(s, T_SourcePackageID, umid))
				Add("-> " + PackageName(md, umid.data()));
			if (GetUInt(s, T_SourceTrackID, u))
				Add("track " + ToString(u));
		} else if (s.eSet == ESET::TIMECODE) {
			const bool bDrop = GetUInt(s, T_DropFrame, u2) && u2 != 0;
			if (GetUInt(s, T_RoundedTimecodeBase, u) && GetInt(s, T_StartTimecode, i))
				Add("start " + Timecode(i, (DWORD)u, bDrop) + " (" + ToString(i) + " frames), base " + ToString(u) + (bDrop ? ", drop frame" : ", non-drop frame"));
		} else if (s.eSet == ESET::DMSEGMENT) {
			if (GetInt(s, T_EventStartPosition, i))
				Add("event start " + ToString(i));
			if (GetString(s, T_EventComment, str) && !str.empty())
				Add("'" + str + "'");
		} else if (s.eSet == ESET::ESSENCEGROUP) {
			GetRefs(s, T_Choices, v);
			Add(ToString(v.size()) + " choices");
		}
		break;
	}
	case ESET::FILEDESCRIPTOR: case ESET::PICTUREDESCRIPTOR: case ESET::CDCIDESCRIPTOR: case ESET::RGBADESCRIPTOR: case ESET::MPEG2VIDEODESCRIPTOR:
	case ESET::SOUNDDESCRIPTOR: case ESET::WAVEDESCRIPTOR: case ESET::AES3DESCRIPTOR: case ESET::DATADESCRIPTOR: case ESET::ANCDESCRIPTOR: case ESET::VBIDESCRIPTOR:
	case ESET::MULTIPLEDESCRIPTOR: {
		if (GetUL(s, T_PictureEssenceCoding, ul))
			Add(CodingName(ul.data()).empty() ? "coding " + ULToString(ul.data()) : CodingName(ul.data()));
		if (GetUInt(s, T_StoredWidth, u) && GetUInt(s, T_StoredHeight, u2))
			Add("stored " + ToString(u) + "x" + ToString(u2));
		if (GetUInt(s, T_DisplayWidth, u) && GetUInt(s, T_DisplayHeight, u2))
			Add("display " + ToString(u) + "x" + ToString(u2));
		if (GetRational(s, T_AspectRatio, nNum, nDen))
			Add("aspect " + ToString(nNum) + ":" + ToString(nDen));
		if (GetUInt(s, T_FrameLayout, u)) {
			static constexpr const char* s_a[] = { "full frame", "separate fields", "single field", "mixed fields", "segmented frame" };
			Add(u < 5 ? std::string(s_a[u]) : "frame layout " + ToString(u));
		}
		if (GetUInt(s, T_ComponentDepth, u))
			Add(ToString(u) + " bit");
		if (GetUInt(s, T_HorizontalSubsampling, u)) {
			QWORD nV = 1;
			GetUInt(s, T_VerticalSubsampling, nV);
			Add(u == 1 && nV == 1 ? std::string("4:4:4") : u == 2 && nV == 1 ? std::string("4:2:2") : u == 2 && nV == 2 ? std::string("4:2:0") : u == 4 && nV == 1 ? std::string("4:1:1")
				: "subsampling " + ToString(u) + "/" + ToString(nV));
		}
		if (GetUInt(s, D_MPEGProfileAndLevel, u))
			Add(codec::Mpeg2ProfileLevel((DWORD)u));
		if (GetUInt(s, D_MPEGBitRate, u))
			Add(CFLACParser::Fixed((double)u / 1000000.0, 3) + " Mbit/s");
		if (GetUInt(s, D_MPEGMaxGOP, u))
			Add("max GOP " + ToString(u));
		if (GetUL(s, T_SoundEssenceCoding, ul) && !CodingName(ul.data()).empty())
			Add(CodingName(ul.data()));
		if (GetRational(s, T_AudioSamplingRate, nNum, nDen))
			Add(Rational(nNum, nDen) + " Hz");
		if (GetUInt(s, T_ChannelCount, u))
			Add(ToString(u) + " channels");
		if (GetUInt(s, T_QuantizationBits, u))
			Add(ToString(u) + " bit");
		if (GetUInt(s, T_BlockAlign, u))
			Add("BlockAlign " + ToString(u));
		if (GetUL(s, T_DataEssenceCoding, ul))
			Add("data coding " + ULToString(ul.data()));
		if (s.eSet == ESET::MULTIPLEDESCRIPTOR) {
			GetRefs(s, T_SubDescriptorUIDs, v);
			Add(ToString(v.size()) + " sub descriptors");
		}
		if (GetUInt(s, T_LinkedTrackID, u))
			Add("LinkedTrackID " + ToString(u));
		if (GetRational(s, T_SampleRate, nNum, nDen))
			Add("SampleRate " + Rational(nNum, nDen));
		if (GetInt(s, T_ContainerDuration, i))
			Add("ContainerDuration " + ToString(i));
		if (GetUL(s, T_EssenceContainer, ul))
			Add(EssenceContainerName(ul.data()).empty() ? "container " + ULToString(ul.data()) : EssenceContainerName(ul.data()));
		break;
	}
	case ESET::J2KSUBDESCRIPTOR:
		if (GetUInt(s, D_J2KRsiz, u))
			Add(RsizName((DWORD)u));
		if (GetUInt(s, D_J2KXsiz, u) && GetUInt(s, D_J2KYsiz, u2))
			Add(ToString(u) + "x" + ToString(u2));
		if (GetUInt(s, D_J2KCsiz, u))
			Add(ToString(u) + " components");
		break;
	case ESET::AVCSUBDESCRIPTOR:
		if (GetUInt(s, D_AVCProfile, u))
			Add(AVCProfileName((DWORD)u));
		if (GetUInt(s, D_AVCLevel, u))
			Add("level " + ToString(u / 10) + "." + ToString(u % 10));
		break;
	case ESET::MCACHANNEL: case ESET::MCASOUNDFIELD: case ESET::MCAGROUP:
		if (GetString(s, D_MCATagSymbol, str))
			Add(str);
		if (GetString(s, D_MCATagName, str))
			Add("'" + str + "'");
		if (GetUInt(s, D_MCAChannelID, u))
			Add("channel " + ToString(u));
		if (const PROP* p = FindProp(s, D_RFC5646SpokenLanguage))
			Add("language " + Ascii(s.v.data() + p->nOffset, p->nLen));
		break;
	case ESET::NETWORKLOCATOR:
		if (GetString(s, T_URLString, str))
			Add("'" + str + "'");
		break;
	case ESET::TEXTLOCATOR:
		if (GetString(s, T_LocatorName, str))
			Add("'" + str + "'");
		break;
	default:
		Add(ToString(s.vProps.size()) + " items");
		break;
	}
	return r;
}

void CMXFParser::ShowTree(int hti, const METADATA& md, size_t nSet, DWORD nDepth, std::vector<size_t>& vPath, std::vector<bool>& vShown, DWORD& nNodes)
{
	if (nNodes >= m_nMaxTreeNodes) {
		if (nNodes++ == m_nMaxTreeNodes)
			OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_INFO, "Tree output stopped after " + ToString(m_nMaxTreeNodes) + " sets.");
		return;
	}
	++nNodes;
	const SET& s = md.vSets[nSet];
	const bool bShown = vShown[nSet];
	const std::string sSummary = SetSummary(md, s);
	const int h = OSNodeCreateValue(hti, 1, s.sName + (sSummary.empty() ? "" : ": " + sSummary) + (bShown ? " (see above)" : ""));
	if (bShown)
		return;
	vShown[nSet] = true;
	if (nDepth >= m_nMaxTreeDepth) {
		Issue(h, CIOService::EPRIORITY::EP_ERROR, I_CIRCULAR, "Strong references nested deeper than " + ToString(m_nMaxTreeDepth) + " levels, not followed!");
		return;
	}
	vPath.push_back(nSet);
	std::vector<UL> v;
	for (const PROP& p : s.vProps) {
		const ITEMDEF* d = FindItemDef(p.nId);
		if (!d || !IsRefType(d->eType))
			continue;
		GetRefs(s, p.nId, v);
		for (const UL& uid : v) {
			const auto it = md.mUID.find(uid);
			if (it == md.mUID.end()) {
				Issue(h, CIOService::EPRIORITY::EP_ERROR, I_DANGLING, "Dangling strong reference " + std::string(d->sName) + " -> " + UUIDToString(uid.data()) + "!");
				continue;
			}
			if (std::find(vPath.begin(), vPath.end(), it->second) != vPath.end()) {
				Issue(h, CIOService::EPRIORITY::EP_ERROR, I_CIRCULAR, "Circular strong reference " + std::string(d->sName) + " -> " + md.vSets[it->second].sName + " " + UUIDToString(uid.data()) + "!");
				continue;
			}
			ShowTree(h, md, it->second, nDepth + 1, vPath, vShown, nNodes);
		}
	}
	vPath.pop_back();
}

/*static*/ void CMXFParser::Reachable(const METADATA& md, size_t nStart, std::vector<bool>& vReached)
{
	vReached.assign(md.vSets.size(), false);
	std::vector<size_t> vTodo{ nStart };
	vReached[nStart] = true;
	std::vector<UL> v;
	const auto Visit = [&](const BYTE* p) {
		UL uid;
		memcpy(uid.data(), p, 16);
		const auto it = md.mUID.find(uid);
		if (it != md.mUID.end() && !vReached[it->second]) {
			vReached[it->second] = true;
			vTodo.push_back(it->second);
		}
	};
	while (!vTodo.empty()) {
		const SET& s = md.vSets[vTodo.back()];
		vTodo.pop_back();
		for (const PROP& p : s.vProps) {
			if (p.nTag == T_InstanceUID)
				continue;
			const ITEMDEF* d = FindItemDef(p.nId);
			if (d && IsRefType(d->eType)) {
				GetRefs(s, p.nId, v);
				for (const UL& uid : v)
					Visit(uid.data());
				continue;
			}
			// unknown or non-reference item: a single UUID or a batch of UUIDs that name existing sets
			const BYTE* q = s.v.data() + p.nOffset;
			if (p.nLen == 16)
				Visit(q);
			else if (p.nLen >= 8 && MXFBE32(q + 4) == 16 && 8 + (QWORD)MXFBE32(q) * 16 == p.nLen)
				for (DWORD i = 0; i < MXFBE32(q); ++i)
					Visit(q + 8 + (size_t)i * 16);
		}
	}
}

void CMXFParser::AnalyseMetadata(int hti, const METADATA& md)
{
	const PARTITION& part = m_vPartitions[md.nPartition];
	const int h = OSNodeCreate(hti, "Structural Metadata (from the " + PartitionName(part.nKind, part.nStatus) + " at " + ToString(part.nPos) + ", " + ToString(md.vSets.size()) + " sets)");
	const size_t n = md.vSets.size();
	m_mPackages.clear();
	m_pPackagesMD = &md;
	std::array<BYTE, 32> umid;
	for (size_t i = 0; i < n; ++i) {
		const SET& s = md.vSets[i];
		if ((s.eSet == ESET::MATERIALPACKAGE || s.eSet == ESET::SOURCEPACKAGE) && GetUMID(s, T_PackageUID, umid) && !m_mPackages.emplace(umid, i).second)
			OSNodeCreateAlert(h, CIOService::EPRIORITY::EP_ERROR, "Duplicate PackageUID " + UMIDToString(umid.data()) + "!");
	}
	// reference counts and set types
	std::vector<DWORD> vRefs(n);
	std::vector<UL> v;
	size_t nPreface = 0, iPreface = (size_t)-1, nIdent = 0, nCS = 0, nMP = 0, nSP = 0, nECD = 0;
	for (size_t i = 0; i < n; ++i) {
		const SET& s = md.vSets[i];
		for (const PROP& p : s.vProps) {
			const ITEMDEF* d = FindItemDef(p.nId);
			if (!d || !IsRefType(d->eType))
				continue;
			GetRefs(s, p.nId, v);
			for (const UL& uid : v) {
				const auto it = md.mUID.find(uid);
				if (it != md.mUID.end())
					++vRefs[it->second];
			}
		}
		switch (s.eSet) {
		case ESET::PREFACE: if (nPreface++ == 0) iPreface = i; break;
		case ESET::IDENTIFICATION: ++nIdent; break;
		case ESET::CONTENTSTORAGE: ++nCS; break;
		case ESET::MATERIALPACKAGE: ++nMP; break;
		case ESET::SOURCEPACKAGE: ++nSP; break;
		case ESET::ESSENCECONTAINERDATA: ++nECD; break;
		default: break;
		}
	}
	if (nPreface == 0)
		OSNodeCreateAlert(h, CIOService::EPRIORITY::EP_ERROR, "No Preface set!");
	else if (nPreface > 1)
		OSNodeCreateAlert(h, CIOService::EPRIORITY::EP_ERROR, ToString(nPreface) + " Preface sets (exactly one expected)!");
	if (nIdent == 0)
		OSNodeCreateAlert(h, CIOService::EPRIORITY::EP_WARNING, "No Identification set!");
	if (nCS == 0)
		OSNodeCreateAlert(h, CIOService::EPRIORITY::EP_ERROR, "No ContentStorage set!");
	if (nMP == 0)
		OSNodeCreateAlert(h, CIOService::EPRIORITY::EP_ERROR, "No MaterialPackage!");
	if (nSP == 0)
		OSNodeCreateAlert(h, CIOService::EPRIORITY::EP_ERROR, "No SourcePackage!");
	if (nECD == 0 && !m_mBody.empty())
		OSNodeCreateAlert(h, CIOService::EPRIORITY::EP_WARNING, "Essence in the file, but no EssenceContainerData set!");
	if (nMP > 1 && (m_sOP.empty() || OPName(part.op.data()).substr(0, 3) == "OP1" || OPName(part.op.data()) == "OP-Atom"))
		OSNodeCreateAlert(h, CIOService::EPRIORITY::EP_WARNING, ToString(nMP) + " material packages (one expected for OP1x/OP-Atom)!");
	// tree
	if (iPreface != (size_t)-1) {
		std::vector<size_t> vPath;
		std::vector<bool> vShown(n);
		DWORD nNodes = 0;
		ShowTree(h, md, iPreface, 0, vPath, vShown, nNodes);
		{
			std::vector<bool> vReached;
			Reachable(md, iPreface, vReached);
			std::map<std::string, DWORD> mOrphans;
			bool bStructural = false;
			for (size_t i = 0; i < n; ++i)
				if (!vReached[i]) {
					++mOrphans[md.vSets[i].sName];
					bStructural |= (md.vSets[i].eSet != ESET::UNKNOWN && md.vSets[i].eSet != ESET::DM);
				}
			if (!mOrphans.empty()) {
				std::string s;
				size_t nCount = 0;
				for (const auto& o : mOrphans) {
					nCount += o.second;
					if (s.size() < 400)
						s += (s.empty() ? "" : ", ") + ToString(o.second) + " x " + o.first;
				}
				OSNodeCreateAlert(h, bStructural ? CIOService::EPRIORITY::EP_WARNING : CIOService::EPRIORITY::EP_INFO, ToString(nCount) + " sets are not reachable from the Preface: " + s + (bStructural ? "!" : "."));
			}
		}
	}
	{
		DWORD nMulti = 0;
		for (size_t i = 0; i < n; ++i)
			if (vRefs[i] > 1 && nMulti++ < m_nMaxExamples)
				OSNodeCreateAlert(h, CIOService::EPRIORITY::EP_WARNING, md.vSets[i].sName + " at " + ToString(md.vSets[i].nPos) + " is strongly referenced " + ToString(vRefs[i]) + " times!");
		if (nMulti > m_nMaxExamples)
			OSNodeCreateAlert(h, CIOService::EPRIORITY::EP_WARNING, ToString(nMulti) + " sets are strongly referenced more than once!");
	}
	auto Lookup = [&md](const UL& uid) -> const SET* { const auto it = md.mUID.find(uid); return it == md.mUID.end() ? nullptr : &md.vSets[it->second]; };
	// Preface
	const SET* pPreface = (iPreface != (size_t)-1 ? &md.vSets[iPreface] : nullptr);
	if (pPreface) {
		UL op;
		if (GetUL(*pPreface, T_OperationalPattern, op)) {
			m_sOP = OPName(op.data());
			m_bOPAtom = (op[12] == 0x10);
			if (!m_vPartitions.empty() && m_vPartitions[0].bValid && !ULMatch(op.data(), m_vPartitions[0].op.data(), 16))
				OSNodeCreateAlert(h, CIOService::EPRIORITY::EP_WARNING, "Preface OperationalPattern " + ULWithName(op) + " differs from the header partition pack " + ULWithName(m_vPartitions[0].op) + "!");
		} else
			OSNodeCreateAlert(h, CIOService::EPRIORITY::EP_ERROR, "Preface without OperationalPattern!");
		GetRefs(*pPreface, T_EssenceContainers, v);
		if (!m_vPartitions.empty() && m_vPartitions[0].bValid) {
			const std::vector<UL>& vP = m_vPartitions[0].vEC;
			auto Has = [](const std::vector<UL>& a, const UL& x) { for (const UL& y : a) if (ULMatch(x.data(), y.data(), 16)) return true; return false; };
			for (const UL& x : v)
				if (!Has(vP, x))
					OSNodeCreateAlert(h, CIOService::EPRIORITY::EP_WARNING, "Preface EssenceContainers " + ULWithName(x) + " is not in the header partition pack!");
			for (const UL& x : vP)
				if (!Has(v, x))
					OSNodeCreateAlert(h, CIOService::EPRIORITY::EP_WARNING, "Header partition EssenceContainers " + ULWithName(x) + " is not in the Preface!");
		}
		if (const PROP* p = FindProp(*pPreface, T_PrimaryPackage); p && p->nLen == 16) {
			UL uid;
			memcpy(uid.data(), pPreface->v.data() + p->nOffset, 16);
			const SET* pp = Lookup(uid);
			if (!pp || (pp->eSet != ESET::MATERIALPACKAGE && pp->eSet != ESET::SOURCEPACKAGE))
				OSNodeCreateAlert(h, CIOService::EPRIORITY::EP_WARNING, "Preface PrimaryPackage " + UUIDToString(uid.data()) + " does not reference a package!");
		}
		GetRefs(*pPreface, T_DMSchemes, v);
		for (const UL& x : v)
			if (x[8] == 0x0d && x[9] == 0x01 && x[10] == 0x07 && x[11] == 0x01 && x[12] == 0x0b)
				m_sFlavour += (m_sFlavour.empty() ? "" : ", ") + std::string("AS-11 DM scheme");
	}
	for (const SET& s : md.vSets) {
		if (s.eSet == ESET::IDENTIFICATION && m_sCompany.empty()) {
			std::string sProduct;
			GetString(s, T_CompanyName, m_sCompany);
			GetString(s, T_ProductName, sProduct);
			if (!sProduct.empty())
				m_sCompany += " " + sProduct;
		}
		if (s.eSet == ESET::DM && s.sName.find("AS-11") != std::string::npos && m_sFlavour.find("AS-11") == std::string::npos)
			m_sFlavour += (m_sFlavour.empty() ? "" : ", ") + std::string("AS-11 DM sets");
	}
	// sequences, source clips, essence container data
	QWORD nExternal = 0;
	const bool bExternalOP = !m_vPartitions.empty() && m_vPartitions[0].bValid && (m_vPartitions[0].op[12] == 0x10 || ((m_vPartitions[0].op[14] & 0x03) == 0x03));
	std::set<DWORD> sBodySIDs;
	for (const PARTITION& pt : m_vPartitions)
		if (pt.bValid && pt.nBodySID)
			sBodySIDs.insert(pt.nBodySID);
	std::set<DWORD> sECDBodySIDs;
	for (const SET& s : md.vSets) {
		if (s.eSet == ESET::SEQUENCE) {
			long long nDur = 0, nSum = 0;
			bool bAll = GetInt(s, T_Duration, nDur);
			GetRefs(s, T_StructuralComponents, v);
			if (v.empty())
				Issue(h, CIOService::EPRIORITY::EP_WARNING, I_SET, "Sequence at " + ToString(s.nPos) + " without components!");
			for (const UL& uid : v) {
				const SET* c = Lookup(uid);
				long long d = 0;
				if (!c || !GetInt(*c, T_Duration, d) || d < 0)
					bAll = false;
				else
					nSum += d;
				UL dd1, dd2;
				if (c && GetUL(s, T_DataDefinition, dd1) && GetUL(*c, T_DataDefinition, dd2) && DataDefKind(dd1) != DataDefKind(dd2) && DataDefKind(dd1) && DataDefKind(dd2))
					Issue(h, CIOService::EPRIORITY::EP_WARNING, I_SET, "Sequence at " + ToString(s.nPos) + " (" + DataDefName(dd1.data()) + ") contains a " + DataDefName(dd2.data()) + " component!");
			}
			if (bAll && nDur >= 0 && nSum != nDur && !v.empty())
				Issue(h, CIOService::EPRIORITY::EP_WARNING, I_SET, "Sequence at " + ToString(s.nPos) + ": duration " + ToString(nDur) + ", but the components sum up to " + ToString(nSum) + "!");
		} else if (s.eSet == ESET::SOURCECLIP) {
			if (!GetUMID(s, T_SourcePackageID, umid))
				continue;
			bool bZero = true;
			for (BYTE b : umid)
				bZero &= (b == 0);
			if (bZero)
				continue;
			const auto it = m_mPackages.find(umid);
			if (it == m_mPackages.end()) {
				if (bExternalOP)
					++nExternal;
				else
					Issue(h, CIOService::EPRIORITY::EP_WARNING, I_DANGLING, "SourceClip at " + ToString(s.nPos) + " references package " + UMIDToString(umid.data()) + ", which is not in this file!");
				continue;
			}
			QWORD nTrackID = 0;
			if (GetUInt(s, T_SourceTrackID, nTrackID)) {
				GetRefs(md.vSets[it->second], T_Tracks, v);
				bool bFound = false;
				for (const UL& uid : v) {
					const SET* t = Lookup(uid);
					QWORD nID = 0;
					bFound |= (t && GetUInt(*t, T_TrackID, nID) && nID == nTrackID);
				}
				if (!bFound)
					Issue(h, CIOService::EPRIORITY::EP_WARNING, I_DANGLING, "SourceClip at " + ToString(s.nPos) + " references track " + ToString(nTrackID) + ", which is not in " + md.vSets[it->second].sName + "!");
			}
		} else if (s.eSet == ESET::ESSENCECONTAINERDATA) {
			if (GetUMID(s, T_LinkedPackageUID, umid)) {
				const auto it = m_mPackages.find(umid);
				if (it == m_mPackages.end() || md.vSets[it->second].eSet != ESET::SOURCEPACKAGE)
					OSNodeCreateAlert(h, CIOService::EPRIORITY::EP_ERROR, "EssenceContainerData LinkedPackageUID " + UMIDToString(umid.data()) + " is no source package in this file!");
			}
			QWORD nBodySID = 0, nIndexSID = 0;
			if (GetUInt(s, T_BodySID, nBodySID)) {
				sECDBodySIDs.insert((DWORD)nBodySID);
				if (nBodySID && !sBodySIDs.contains((DWORD)nBodySID) && !m_bFast)
					OSNodeCreateAlert(h, CIOService::EPRIORITY::EP_WARNING, "EssenceContainerData BodySID " + ToString(nBodySID) + " has no partition!");
			}
			if (GetUInt(s, T_IndexSID, nIndexSID) && nIndexSID && !m_bFast) {
				bool bFound = false;
				for (const INDEXSEGMENT& seg : m_vSegments)
					bFound |= (seg.nIndexSID == nIndexSID);
				if (!bFound)
					OSNodeCreateAlert(h, CIOService::EPRIORITY::EP_WARNING, "EssenceContainerData IndexSID " + ToString(nIndexSID) + " has no index table segments!");
			}
		}
	}
	for (const DWORD nSID : sBodySIDs)
		if (!sECDBodySIDs.contains(nSID) && nECD > 0)
			OSNodeCreateAlert(h, CIOService::EPRIORITY::EP_WARNING, "BodySID " + ToString(nSID) + " of the partitions has no EssenceContainerData set!");
	if (nExternal)
		OSNodeCreateAlert(h, CIOService::EPRIORITY::EP_INFO, ToString(nExternal) + " SourceClips reference packages in other files (external essence).");
	// file package tracks: descriptors, track numbers
	{
		std::map<DWORD, DWORD> mNumbers;
		for (const SET& pkg : md.vSets) {
			if (pkg.eSet != ESET::SOURCEPACKAGE)
				continue;
			GetRefs(pkg, T_Descriptor, v);
			const SET* pDesc = v.empty() ? nullptr : Lookup(v[0]);
			if (!pDesc || pDesc->eSet == ESET::OTHERDESCRIPTOR || pDesc->eSet == ESET::UNKNOWN)
				continue; // physical source package
			GetRefs(pkg, T_Tracks, v);
			std::set<QWORD> sIDs;
			for (const UL& uid : v) {
				const SET* t = Lookup(uid);
				QWORD nID = 0, nNumber = 0;
				if (!t || !GetUInt(*t, T_TrackID, nID))
					continue;
				sIDs.insert(nID);
				if (GetUInt(*t, T_TrackNumber, nNumber) && nNumber)
					++mNumbers[(DWORD)nNumber];
			}
			std::vector<UL> vSubs;
			if (pDesc->eSet == ESET::MULTIPLEDESCRIPTOR)
				GetRefs(*pDesc, T_SubDescriptorUIDs, vSubs);
			else {
				vSubs.resize(1);
				vSubs[0] = pDesc->uid;
			}
			for (const UL& uid : vSubs) {
				const SET* d = Lookup(uid);
				QWORD nLinked = 0;
				if (d && GetUInt(*d, T_LinkedTrackID, nLinked) && !sIDs.contains(nLinked))
					OSNodeCreateAlert(h, CIOService::EPRIORITY::EP_WARNING, d->sName + " LinkedTrackID " + ToString(nLinked) + " does not match a track of the file package!");
			}
		}
		for (const auto& x : mNumbers)
			if (x.second > 1)
				OSNodeCreateAlert(h, CIOService::EPRIORITY::EP_WARNING, "TrackNumber " + Hex32(x.first) + " is used by " + ToString(x.second) + " file package tracks!");
		for (const auto& x : m_mTrackMap)
			if (x.second.nDescriptor == (size_t)-1 && x.second.nKind >= 1 && x.second.nKind <= 3)
				OSNodeCreateAlert(h, CIOService::EPRIORITY::EP_WARNING, "File package track " + ToString(x.second.nTrackID) + " (" + KindName(x.second.nKind) + ") has no essence descriptor!");
	}
	// material package: duration and start timecode
	const SET* pMP = nullptr;
	if (pPreface) {
		if (const PROP* p = FindProp(*pPreface, T_PrimaryPackage); p && p->nLen == 16) {
			UL uid;
			memcpy(uid.data(), pPreface->v.data() + p->nOffset, 16);
			pMP = Lookup(uid);
			if (pMP && pMP->eSet != ESET::MATERIALPACKAGE)
				pMP = nullptr;
		}
	}
	for (size_t i = 0; i < n && !pMP; ++i)
		if (md.vSets[i].eSet == ESET::MATERIALPACKAGE)
			pMP = &md.vSets[i];
	if (pMP) {
		GetRefs(*pMP, T_Tracks, v);
		long long nBestDur = -1;
		DWORD nBestNum = 0, nBestDen = 0;
		int nBestKind = 0;
		std::vector<UL> vSeq, vComp;
		for (const UL& uid : v) {
			const SET* t = Lookup(uid);
			if (!t || t->eSet != ESET::TRACK)
				continue;
			DWORD nNum = 0, nDen = 0;
			GetRational(*t, T_EditRate, nNum, nDen);
			GetRefs(*t, T_Sequence, vSeq);
			const SET* seq = vSeq.empty() ? nullptr : Lookup(vSeq[0]);
			if (!seq)
				continue;
			UL dd;
			const int nKind = GetUL(*seq, T_DataDefinition, dd) ? DataDefKind(dd) : 0;
			long long nDur = -1;
			GetInt(*seq, T_Duration, nDur);
			if (nKind == 4 && m_sTimecode.empty()) {
				const SET* tc = (seq->eSet == ESET::TIMECODE ? seq : nullptr);
				if (!tc) {
					GetRefs(*seq, T_StructuralComponents, vComp);
					for (const UL& c : vComp) {
						const SET* x = Lookup(c);
						if (x && x->eSet == ESET::TIMECODE) {
							tc = x;
							break;
						}
					}
				}
				QWORD nBase = 0, nDrop = 0;
				long long nStart = 0;
				if (tc && GetUInt(*tc, T_RoundedTimecodeBase, nBase) && GetInt(*tc, T_StartTimecode, nStart)) {
					GetUInt(*tc, T_DropFrame, nDrop);
					m_sTimecode = Timecode(nStart, (DWORD)nBase, nDrop != 0) + (nDrop ? " DF" : "");
				}
			}
			if ((nKind == 1 && (nBestKind != 1 || nDur > nBestDur)) || (nKind == 2 && nBestKind != 1 && nDur > nBestDur)) {
				nBestDur = nDur;
				nBestNum = nNum;
				nBestDen = nDen;
				nBestKind = nKind;
			}
		}
		if (nBestDur >= 0 && nBestNum && nBestDen) {
			const double fSec = (double)nBestDur * nBestDen / nBestNum;
			const DWORD nBase = (DWORD)((nBestNum + nBestDen / 2) / nBestDen);
			m_sDuration = ToString(nBestDur) + " x " + Rational(nBestNum, nBestDen) + " = " + (nBase > 0 && nBase < 1000 && nBestKind == 1 ? Timecode(nBestDur, nBase, false) + ", " : std::string())
				+ CFLACParser::Fixed(fSec, 3) + " s";
		}
	}
	if (!m_sDuration.empty() || !m_sTimecode.empty())
		OSNodeCreateValue(h, 1, "Material package: duration " + (m_sDuration.empty() ? std::string("unknown") : m_sDuration) + (m_sTimecode.empty() ? "" : ", start timecode " + m_sTimecode));
}

// -------------------------------------------------------------------------------------------------------------------------
// essence statistics, index and partition checks

void CMXFParser::ShowEssence(int hti)
{
	if (m_mEssence.empty()) {
		if (!m_mTrackMap.empty())
			OSNodeCreateAlert(hti, m_bOPAtom ? CIOService::EPRIORITY::EP_INFO : CIOService::EPRIORITY::EP_WARNING, "No essence elements in this file.");
		return;
	}
	const int h = OSNodeCreate(hti, "Essence");
	const METADATA* pMD = (m_nTrackMapMetadata < m_vMetadata.size() ? &m_vMetadata[m_nTrackMapMetadata] : nullptr);
	for (const auto& x : m_mBody) {
		const BODY& b = x.second;
		const bool bClip = (b.nElements == b.vSeg.size());
		OSNodeCreateValue(h, 1, "BodySID " + ToString(x.first) + ": " + ToString(b.nElements) + " KLVs in " + ToString(b.vSeg.size()) + " partitions, " + ToString(b.vEUStart.size())
			+ (b.bCapped ? "+" : "") + " content packages, stream length " + ToString(b.nStreamLen) + (bClip ? ", one KLV per partition (clip-wrapped?)" : ", frame/content package interleaved"));
	}
	QWORD nFirstCount = 0;
	std::map<std::pair<QWORD, QWORD>, DWORD> mDurationMismatch; // (elements, track duration) -> tracks
	for (const auto& x : m_mEssence) {
		const ESSTRACK& t = x.second;
		const auto it = m_mTrackMap.find(t.nTrackNumber);
		const TRACKREF* tr = (it != m_mTrackMap.end() ? &it->second : nullptr);
		std::string s = (t.bSystem ? "System items " + Hex32(t.nTrackNumber) : t.nTrackNumber == 0xffffffffu ? std::string("Encrypted triplets") : "Track " + Hex32(t.nTrackNumber))
			+ ": " + ToString(t.nCount) + " elements, " + ToString(t.nBytes) + " bytes";
		if (t.nCount)
			s += ", size " + ToString(t.nMinSize) + (t.nMaxSize != t.nMinSize ? ".." + ToString(t.nMaxSize) : std::string());
		if (tr)
			s += ", file package TrackID " + ToString(tr->nTrackID) + " (" + KindName(tr->nKind) + ")";
		if (tr && tr->nEditNum && tr->nEditDen && t.nCount > 1 && tr->nKind == 1) {
			const double f = (double)t.nBytes / (double)t.nCount * 8.0 * tr->nEditNum / tr->nEditDen / 1000000.0;
			s += ", " + CFLACParser::Fixed(f, 3) + " Mbit/s";
		}
		if (tr && tr->nKind == 1 && t.nCount > 0) { // frame-wrapped picture essence: one element per frame
			const auto bit = m_mBody.find(t.nBodySID);
			if (bit != m_mBody.end() && bit->second.nElements != bit->second.vSeg.size())
				s += ", " + ToString(t.nCount) + " frames";
		}
		if (!t.sCodec.empty())
			s += ", " + t.sCodec;
		const int ht = OSNodeCreateValue(h, 1, s);
		if (!t.bSystem && x.first != 0xffffffffu && nFirstCount == 0)
			nFirstCount = t.nCount;
		if (t.bMPEG2 && !t.vPicTypes.empty()) {
			std::string sTypes;
			size_t nI = 0, nOther = 0, nFirstGOP = 0;
			for (size_t i = 0; i < t.vPicTypes.size(); ++i) {
				const BYTE p = t.vPicTypes[i];
				if (i < 48)
					sTypes += (p == 1 ? 'I' : p == 2 ? 'P' : p == 3 ? 'B' : '?');
				if (p == 1 && ++nI == 2)
					nFirstGOP = i;
				if (p == 2 || p == 3)
					++nOther;
			}
			OSNodeCreateValue(ht, 1, "Picture types of the first " + ToString(t.vPicTypes.size()) + " frames: " + sTypes + (nOther == 0 ? " (I-frame only)" : nFirstGOP ? " (GOP length " + ToString(nFirstGOP) + ")" : std::string(" (long GOP)"))
				+ ", " + ToString(t.nSeqHeaders) + " sequence headers, " + ToString(t.nClosedGOPs) + " of " + ToString(t.nGOPs) + " GOPs closed");
		}
		if (t.pH26x) {
			const int hc = OSNodeCreateValue(ht, 1, std::string(codec::H26xName(t.pH26x->Codec())) + " analysis" + (t.pH26x->AccessUnits() >= m_nMaxH26xFrames ? " (first " + ToString(m_nMaxH26xFrames) + " frames)" : std::string()) + ": " + t.pH26x->SummaryLine());
			codec::CCodecOutput out;
			t.pH26x->Summary(out);
			EmitCodecOutput(hc, out);
		}
		if (t.pVideo && t.pVideo->Samples() > 0) {
			const int hc = OSNodeCreateValue(ht, 1, std::string(codec::VideoName(t.pVideo->Codec())) + " analysis" + (t.pVideo->Samples() >= m_nMaxH26xFrames ? " (first " + ToString(m_nMaxH26xFrames) + " frames)" : std::string()) + ": " + t.pVideo->SummaryLine());
			codec::CCodecOutput out;
			t.pVideo->Summary(out);
			EmitCodecOutput(hc, out);
		}
		if (!t.vFirstCounts.empty()) {
			std::string sc;
			for (const DWORD c : t.vFirstCounts)
				sc += (sc.empty() ? "" : " ") + ToString(c);
			OSNodeCreateValue(ht, 1, "Audio: " + ToString(t.nSamples) + " samples" + (t.nAudioNum && t.nAudioDen ? " (" + CFLACParser::Fixed((double)t.nSamples * t.nAudioDen / t.nAudioNum, 3) + " s)" : std::string())
				+ ", samples per element: " + sc + (t.nCount > t.vFirstCounts.size() ? " ..." : "") + (t.bD10Sound ? " (D-10 AES3 element headers)" : ""));
		}
		if (t.nSizeErrors)
			OSNodeCreateAlert(ht, CIOService::EPRIORITY::EP_ERROR, ToString(t.nSizeErrors) + " sound elements with inconsistent size, first " + t.sSizeExample + "!");
		if (t.nCountErrors || t.nCumErrors)
			OSNodeCreateAlert(ht, CIOService::EPRIORITY::EP_WARNING, ToString(t.nCountErrors) + " sound elements with an unexpected sample count, " + ToString(t.nCumErrors)
				+ " times the sum deviates more than 1 sample from the edit rate, first " + t.sCumExample + "!");
		if (!t.bSystem && pMD && tr) {
			const auto bit = m_mBody.find(t.nBodySID);
			const bool bClip = (bit != m_mBody.end() && bit->second.nElements == bit->second.vSeg.size());
			if (!bClip && tr->nDuration >= 0 && (QWORD)tr->nDuration != t.nCount && !m_bTruncated)
				++mDurationMismatch[std::make_pair(t.nCount, (QWORD)tr->nDuration)];
		}
	}
	for (const auto& d : mDurationMismatch)
		OSNodeCreateAlert(h, CIOService::EPRIORITY::EP_WARNING, ToString(d.second) + (d.second == 1 ? " track: " : " tracks: ") + ToString(d.first.first) + " elements, but the file package track duration is "
			+ ToString(d.first.second) + " edit units!");
	for (const auto& x : m_mTrackMap)
		if (x.second.nKind >= 1 && x.second.nKind <= 3 && !m_mEssence.contains(x.first))
			OSNodeCreateAlert(h, CIOService::EPRIORITY::EP_WARNING, "File package track " + ToString(x.second.nTrackID) + " (TrackNumber " + Hex32(x.first) + ") has no essence elements!");
	if (m_aIssues[I_KAG])
		OSNodeCreateAlert(h, CIOService::EPRIORITY::EP_WARNING, ToString(m_aIssues[I_KAG]) + " content packages do not start on the KAG grid!");
	if (m_nEncrypted)
		OSNodeCreateAlert(h, CIOService::EPRIORITY::EP_INFO, ToString(m_nEncrypted) + " encrypted triplets, the essence is not decoded.");
}

void CMXFParser::CheckIndex(int hti)
{
	std::set<DWORD> sIndexSIDs;
	for (const INDEXSEGMENT& seg : m_vSegments)
		sIndexSIDs.insert(seg.nIndexSID);
	if (m_vSegments.empty()) {
		if (!m_bFast && !m_mBody.empty())
			OSNodeCreateAlert(hti, m_bOPAtom ? CIOService::EPRIORITY::EP_WARNING : CIOService::EPRIORITY::EP_INFO, m_bOPAtom ? "No index table (required for OP-Atom)!" : "No index table.");
		return;
	}
	const int h = OSNodeCreate(hti, "Index Tables");
	for (const DWORD nSID : sIndexSIDs) {
		std::vector<const INDEXSEGMENT*> v;
		QWORD nDuplicates = 0;
		for (const INDEXSEGMENT& seg : m_vSegments)
			if (seg.nIndexSID == nSID) {
				if (seg.bDuplicate)
					++nDuplicates;
				else
					v.push_back(&seg);
			}
		std::stable_sort(v.begin(), v.end(), [](const INDEXSEGMENT* a, const INDEXSEGMENT* b) { return a->nStart < b->nStart; });
		long long nTotal = 0;
		QWORD nGaps = 0, nEntries = 0;
		const DWORD nBodySID = v.empty() ? 0 : v[0]->nBodySID;
		bool bCBE = false, bVBE = false;
		for (size_t i = 0; i < v.size(); ++i) {
			nTotal += std::max<long long>(v[i]->nDuration, 0);
			nEntries += v[i]->nStored;
			bCBE |= (v[i]->nEUBC != 0 && !v[i]->bEntries);
			bVBE |= v[i]->bEntries;
			if (i > 0 && v[i]->nStart != v[i - 1]->nStart + v[i - 1]->nDuration)
				++nGaps;
			if (v[i]->nBodySID != nBodySID || v[i]->nRateNum != v[0]->nRateNum || v[i]->nRateDen != v[0]->nRateDen)
				Issue(h, CIOService::EPRIORITY::EP_WARNING, I_INDEX, "IndexSID " + ToString(nSID) + ": segments with different BodySID or IndexEditRate!");
		}
		const int hs = OSNodeCreateValue(h, 1, "IndexSID " + ToString(nSID) + " (BodySID " + ToString(nBodySID) + "): " + ToString(v.size()) + " segments" + (nDuplicates ? " (+" + ToString(nDuplicates) + " repeated)" : std::string())
			+ ", duration " + ToString(nTotal) + (v.empty() ? std::string() : " x " + Rational(v[0]->nRateNum, v[0]->nRateDen)) + (bCBE ? ", CBE" : "") + (bVBE ? ", VBE " + ToString(nEntries) + " entries" : std::string()));
		if (nGaps)
			OSNodeCreateAlert(hs, CIOService::EPRIORITY::EP_WARNING, ToString(nGaps) + " gaps or overlaps between the index table segments!");
		if (m_bFast || nBodySID == 0)
			continue;
		const auto bit = m_mBody.find(nBodySID);
		if (bit == m_mBody.end()) {
			OSNodeCreateAlert(hs, CIOService::EPRIORITY::EP_WARNING, "No essence with BodySID " + ToString(nBodySID) + "!");
			continue;
		}
		const BODY& b = bit->second;
		const bool bClip = (b.nElements == b.vSeg.size() && (QWORD)nTotal > b.nElements);
		QWORD nClipLen = 0;
		for (const BODYSEGMENT& s : b.vSeg)
			nClipLen += s.nFirstValueLen;
		const QWORD nStreamLen = bClip ? nClipLen : b.nStreamLen;
		OSNodeCreateValue(hs, 2, std::string(bClip ? "Clip-wrapped essence, " : "Frame-wrapped essence, ") + ToString(bClip ? b.nElements : (QWORD)b.vEUStart.size()) + (bClip ? " clip KLVs, " : " content packages, ")
			+ "essence stream length " + ToString(nStreamLen));
		if (bCBE && !bVBE && nTotal == 0)
			OSNodeCreateValue(hs, 2, "IndexDuration 0: the CBE index covers the whole essence stream.");
		else if (!bClip && !b.bCapped && (QWORD)nTotal != b.vEUStart.size() && !m_bTruncated)
			OSNodeCreateAlert(hs, CIOService::EPRIORITY::EP_WARNING, "Index duration " + ToString(nTotal) + " does not match the " + ToString(b.vEUStart.size()) + " content packages in the body!");
		// CBE
		for (const INDEXSEGMENT* seg : v) {
			if (seg->bEntries || seg->nEUBC == 0)
				continue;
			const QWORD nExpected = (QWORD)seg->nEUBC * (QWORD)std::max<long long>(seg->nDuration, 0);
			if (v.size() == 1 && seg->nDuration > 0 && nExpected != nStreamLen && nExpected != nClipLen && !m_bTruncated)
				OSNodeCreateAlert(hs, CIOService::EPRIORITY::EP_WARNING, "EditUnitByteCount " + ToString(seg->nEUBC) + " * duration " + ToString(seg->nDuration) + " = " + ToString(nExpected)
					+ ", but the essence stream has " + ToString(nStreamLen) + " bytes!");
			if (!bClip) {
				QWORD nBad = 0;
				for (size_t i = 1; i < b.vEUStart.size(); ++i)
					if (b.vEUStart[i] - b.vEUStart[i - 1] != seg->nEUBC)
						++nBad;
				if (nBad)
					OSNodeCreateAlert(hs, CIOService::EPRIORITY::EP_ERROR, ToString(nBad) + " content packages do not have the constant size EditUnitByteCount " + ToString(seg->nEUBC) + "!");
			}
		}
		// VBE
		const ESSTRACK* pPic = nullptr;
		for (const auto& x : m_mEssence)
			if (x.second.nBodySID == nBodySID && x.second.bMPEG2 && !x.second.vPicTypes.empty()) {
				pPic = &x.second;
				break;
			}
		QWORD nOffsetErr = 0, nRange = 0, nTemporal = 0, nKeyFrame = 0, nTypes = 0, nBack = 0, nChecked = 0;
		std::string sOffsetEx, sTypeEx, sKeyEx;
		QWORD nPrev = 0;
		bool bFirst = true, bEndEntry = false;
		for (const INDEXSEGMENT* seg : v) {
			if (!seg->bEntries)
				continue;
			std::vector<bool> vTarget(seg->nStored);
			for (size_t i = 0; i < seg->nStored; ++i) {
				const INDEXENTRY& e = m_vIndexEntries[seg->nFirst + i];
				const long long nEU = seg->nStart + (long long)i;
				++nChecked;
				if (!bFirst && e.nStreamOffset < nPrev)
					++nBack;
				bFirst = false;
				nPrev = e.nStreamOffset;
				if (bClip) {
					if (e.nStreamOffset == nStreamLen && i + 1 == seg->nStored && seg == v.back())
						bEndEntry = true; // Avid: an extra entry with the end of the essence
					else if (e.nStreamOffset >= nStreamLen)
						++nRange;
				} else if (!b.bCapped && nEU >= 0 && (QWORD)nEU < b.vEUStart.size()) {
					if (e.nStreamOffset != b.vEUStart[(size_t)nEU] && nOffsetErr++ == 0)
						sOffsetEx = "edit unit " + ToString(nEU) + ": StreamOffset " + ToString(e.nStreamOffset) + ", content package at " + ToString(b.vEUStart[(size_t)nEU]);
				} else if (e.nStreamOffset >= nStreamLen && !m_bTruncated)
					++nRange;
				const long long nT = (long long)i + e.nTemporal;
				if (nT < 0 || nT >= (long long)seg->nStored || vTarget[(size_t)nT])
					++nTemporal;
				else
					vTarget[(size_t)nT] = true;
				const long long nK = (long long)i + e.nKeyFrame;
				// the key frame must be an I picture (open GOP I pictures need not have the random access flag)
				if (e.nKeyFrame > 0 || (nK >= 0 && nK < (long long)seg->nStored && !(m_vIndexEntries[seg->nFirst + (size_t)nK].nFlags & 0x80) && (m_vIndexEntries[seg->nFirst + (size_t)nK].nFlags & 0x30) != 0)) {
					if (nKeyFrame++ == 0)
						sKeyEx = "edit unit " + ToString(nEU) + ": KeyFrameOffset " + ToString((int)e.nKeyFrame);
				}
				if (pPic && nEU >= 0 && (QWORD)nEU < pPic->vPicTypes.size()) {
					const BYTE nType = pPic->vPicTypes[(size_t)nEU];
					const BYTE f = (BYTE)(e.nFlags & 0x30);
					const bool bOk = (nType == 1 && f == 0x00) || (nType == 2 && f == 0x20) || (nType == 3 && (f == 0x30 || f == 0x10)) || nType == 0 || nType > 3;
					const bool bRandom = (nType != 1 && (e.nFlags & 0x80));
					if ((!bOk || bRandom) && nTypes++ == 0)
						sTypeEx = "edit unit " + ToString(nEU) + ": flags " + MXFIndexFlags(e.nFlags) + ", but the picture is " + (nType == 1 ? "I" : nType == 2 ? "P" : "B");
				}
			}
		}
		if (nChecked) {
			if (nBack)
				OSNodeCreateAlert(hs, CIOService::EPRIORITY::EP_ERROR, ToString(nBack) + " index entries are not ascending!");
			if (nOffsetErr)
				OSNodeCreateAlert(hs, CIOService::EPRIORITY::EP_ERROR, ToString(nOffsetErr) + " index entries do not point to the start of their content package, first " + sOffsetEx + "!");
			if (nRange)
				OSNodeCreateAlert(hs, CIOService::EPRIORITY::EP_ERROR, ToString(nRange) + " index entries point beyond the essence stream (" + ToString(nStreamLen) + " bytes)!");
			if (nTemporal)
				OSNodeCreateAlert(hs, CIOService::EPRIORITY::EP_WARNING, ToString(nTemporal) + " TemporalOffsets point outside the segment or to an already used edit unit!");
			if (nKeyFrame)
				OSNodeCreateAlert(hs, CIOService::EPRIORITY::EP_WARNING, ToString(nKeyFrame) + " KeyFrameOffsets do not point to an I picture or random access entry, first " + sKeyEx + "!");
			if (nTypes)
				OSNodeCreateAlert(hs, CIOService::EPRIORITY::EP_WARNING, ToString(nTypes) + " index entry flags do not match the MPEG-2 picture types, first " + sTypeEx + "!");
			if (bEndEntry)
				OSNodeCreateAlert(hs, CIOService::EPRIORITY::EP_INFO, "The last index entry points to the end of the clip-wrapped essence (extra end entry, Avid style).");
			if (!nBack && !nOffsetErr && !nRange)
				OSNodeCreateValue(hs, 1, ToString(nChecked) + " index entries checked" + (pPic ? " (flags against " + ToString(pPic->vPicTypes.size()) + " MPEG-2 picture types)" : std::string()) + ", the stream offsets are consistent.");
		}
		if (m_bIndexCapped)
			OSNodeCreateAlert(hs, CIOService::EPRIORITY::EP_INFO, "More than " + ToString(m_nMaxIndexEntries) + " index entries, the rest is not checked.");
	}
}

void CMXFParser::CheckPartitions(int hti) const
{
	const int h = OSNodeCreate(hti, "Plausibility checks");
	OSNodeCreateValue(h, 1, ToString(m_vPartitions.size()) + " partitions, " + ToString(m_nKLVs) + " KLVs, " + ToString(m_nFills) + " fill items (" + ToString(m_nFillBytes) + " bytes)"
		+ (m_nDark ? ", " + ToString(m_nDark) + " unknown KLVs" : std::string()) + (m_nRunIn ? ", run-in " + ToString(m_nRunIn) + " bytes" : std::string()));
	if (m_vPartitions.empty())
		return;
	QWORD nFooter = 0;
	size_t nFooters = 0;
	for (size_t i = 0; i < m_vPartitions.size(); ++i)
		if (m_vPartitions[i].nKind == 4) {
			if (nFooters++ == 0)
				nFooter = m_vPartitions[i].nPos - m_nRunIn;
			if (i + 1 != m_vPartitions.size())
				OSNodeCreateAlert(h, CIOService::EPRIORITY::EP_ERROR, "Footer partition at " + ToString(m_vPartitions[i].nPos) + " is not the last partition!");
		}
	if (nFooters > 1)
		OSNodeCreateAlert(h, CIOService::EPRIORITY::EP_ERROR, ToString(nFooters) + " footer partitions!");
	if (nFooters == 0) {
		if (m_bTruncated)
			OSNodeCreateAlert(h, CIOService::EPRIORITY::EP_ERROR, "No footer partition: the file is truncated!");
		else if (!m_bStoppedFast || m_nRIPPos)
			OSNodeCreateAlert(h, CIOService::EPRIORITY::EP_WARNING, "No footer partition (file incomplete or still being written?)!");
		else
			OSNodeCreateAlert(h, CIOService::EPRIORITY::EP_INFO, "Fast mode: no footer partition located (no RIP, no FooterPartition offset).");
	} else if (m_vPartitions[0].nStatus == 1 && m_vPartitions.back().nKind == 4 && m_vPartitions.back().nMetadata == (size_t)-1)
		OSNodeCreateAlert(h, CIOService::EPRIORITY::EP_WARNING, "Open incomplete header partition and no header metadata in the footer!");
	const PARTITION& hdr = m_vPartitions[0];
	for (size_t i = 0; i < m_vPartitions.size(); ++i) {
		const PARTITION& pt = m_vPartitions[i];
		if (!pt.bValid)
			continue;
		const std::string sName = PartitionName(pt.nKind, pt.nStatus) + " at " + ToString(pt.nPos);
		if (nFooters && pt.nFooter != 0 && pt.nFooter != nFooter)
			OSNodeCreateAlert(h, CIOService::EPRIORITY::EP_ERROR, sName + ": FooterPartition " + ToString(pt.nFooter) + " does not point to the footer partition at " + ToString(nFooter) + "!");
		if (nFooters && pt.nFooter == 0 && pt.nKind == 2 && (pt.nStatus == 2 || pt.nStatus == 4)) // body partitions are often written before the footer position is known
			OSNodeCreateAlert(h, CIOService::EPRIORITY::EP_WARNING, sName + ": closed partition with FooterPartition 0!");
		if (!nFooters && pt.nFooter != 0)
			OSNodeCreateAlert(h, m_bStoppedFast ? CIOService::EPRIORITY::EP_WARNING : CIOService::EPRIORITY::EP_ERROR, sName + ": FooterPartition " + ToString(pt.nFooter) + ", but there is no footer partition there!");
		// header metadata
		if (pt.nHeaderBytes > 0 && pt.nMetadata == (size_t)-1)
			OSNodeCreateAlert(h, CIOService::EPRIORITY::EP_ERROR, sName + ": HeaderByteCount " + ToString(pt.nHeaderBytes) + ", but no header metadata!");
		if (pt.nHeaderBytes == 0 && pt.nMetadata != (size_t)-1)
			OSNodeCreateAlert(h, CIOService::EPRIORITY::EP_ERROR, sName + ": header metadata, but HeaderByteCount 0!");
		if (pt.nHeaderBytes > 0 && pt.nMetadata != (size_t)-1 && pt.nHeaderEnd) {
			const QWORD nA = pt.nHeaderEnd - pt.nPackEnd, nB = pt.nHeaderEnd - (pt.nPrimerPos ? pt.nPrimerPos : pt.nPackEnd);
			if (pt.nHeaderBytes != nA && pt.nHeaderBytes != nB)
				OSNodeCreateAlert(h, CIOService::EPRIORITY::EP_ERROR, sName + ": HeaderByteCount " + ToString(pt.nHeaderBytes) + ", but the header metadata has " + ToString(nA) + " bytes!");
		}
		// index
		if (pt.nIndexBytes > 0 && pt.nIndexSegments == 0 && !m_bFast)
			OSNodeCreateAlert(h, CIOService::EPRIORITY::EP_ERROR, sName + ": IndexByteCount " + ToString(pt.nIndexBytes) + ", but no index table segment!");
		if (pt.nIndexBytes == 0 && pt.nIndexSegments > 0)
			OSNodeCreateAlert(h, CIOService::EPRIORITY::EP_ERROR, sName + ": index table segments, but IndexByteCount 0!");
		if (pt.nIndexBytes > 0 && pt.nIndexSegments > 0 && pt.nIndexEnd && !m_bFast) {
			const QWORD nA = pt.nIndexEnd - pt.nIndexPos, nB = pt.nIndexEnd - (pt.nHeaderEnd ? pt.nHeaderEnd : pt.nPackEnd);
			if (pt.nIndexBytes != nA && pt.nIndexBytes != nB)
				OSNodeCreateAlert(h, CIOService::EPRIORITY::EP_ERROR, sName + ": IndexByteCount " + ToString(pt.nIndexBytes) + ", but the index table has " + ToString(nA) + " bytes!");
		}
		if (pt.nIndexSID != 0 && pt.nIndexSegments == 0 && !m_bFast)
			OSNodeCreateAlert(h, CIOService::EPRIORITY::EP_WARNING, sName + ": IndexSID " + ToString(pt.nIndexSID) + ", but no index table segment!");
		// essence
		if (!m_bFast && pt.nBodySID != 0 && pt.nEssenceKLVs > 0 && pt.nBodyOffset != pt.nStreamOffset)
			OSNodeCreateAlert(h, CIOService::EPRIORITY::EP_ERROR, sName + ": BodyOffset " + ToString(pt.nBodyOffset) + ", but " + ToString(pt.nStreamOffset) + " essence bytes of BodySID "
				+ ToString(pt.nBodySID) + " precede!");
		if (!m_bFast && pt.nBodySID != 0 && pt.nEssenceKLVs == 0 && pt.nKind != 0x11)
			OSNodeCreateAlert(h, CIOService::EPRIORITY::EP_INFO, sName + ": BodySID " + ToString(pt.nBodySID) + ", but no essence.");
		if (i > 0 && hdr.bValid && !ULMatch(pt.op.data(), hdr.op.data(), 16))
			OSNodeCreateAlert(h, CIOService::EPRIORITY::EP_WARNING, sName + ": OperationalPattern differs from the header partition!");
		if (i > 0 && hdr.bValid && (pt.nStatus == 2 || pt.nStatus == 4) && (hdr.nStatus == 2 || hdr.nStatus == 4) && pt.vEC.size() != hdr.vEC.size())
			OSNodeCreateAlert(h, CIOService::EPRIORITY::EP_WARNING, sName + ": " + ToString(pt.vEC.size()) + " EssenceContainers, the header partition has " + ToString(hdr.vEC.size()) + "!");
	}
	// random index pack
	if (m_nRIPPos == 0)
		OSNodeCreateAlert(h, CIOService::EPRIORITY::EP_INFO, "No random index pack.");
	else {
		QWORD nBad = 0, nPrev = 0;
		bool bOrder = true;
		for (size_t i = 0; i < m_vRIP.size(); ++i) {
			const RIPENTRY& r = m_vRIP[i];
			if (i > 0 && r.nOffset <= nPrev)
				bOrder = false;
			nPrev = r.nOffset;
			const PARTITION* p = nullptr;
			for (const PARTITION& pt : m_vPartitions)
				if (pt.nPos - m_nRunIn == r.nOffset)
					p = &pt;
			if (!p) {
				if (nBad++ < m_nMaxExamples)
					OSNodeCreateAlert(h, CIOService::EPRIORITY::EP_ERROR, "RIP entry " + ToString(i) + ": ByteOffset " + ToString(r.nOffset) + " does not point to a partition pack!");
			} else if (p->bValid && p->nBodySID != r.nBodySID)
				OSNodeCreateAlert(h, CIOService::EPRIORITY::EP_ERROR, "RIP entry " + ToString(i) + ": BodySID " + ToString(r.nBodySID) + ", but the partition has BodySID " + ToString(p->nBodySID) + "!");
		}
		if (nBad > m_nMaxExamples)
			OSNodeCreateAlert(h, CIOService::EPRIORITY::EP_ERROR, ToString(nBad) + " RIP entries do not point to a partition pack!");
		if (!bOrder)
			OSNodeCreateAlert(h, CIOService::EPRIORITY::EP_WARNING, "RIP entries are not in ascending order!");
		if (m_vRIP.size() != m_vPartitions.size() && !m_bStoppedFast)
			OSNodeCreateAlert(h, CIOService::EPRIORITY::EP_WARNING, "The RIP lists " + ToString(m_vRIP.size()) + " partitions, the file has " + ToString(m_vPartitions.size()) + "!");
		if (!m_bRIPShown)
			OSNodeCreateAlert(h, CIOService::EPRIORITY::EP_WARNING, "The RIP at " + ToString(m_nRIPPos) + " was not reached by the KLV walk!");
		else if (nBad == 0 && bOrder)
			OSNodeCreateValue(h, 1, "All " + ToString(m_vRIP.size()) + " RIP entries point to partition packs.");
	}
	if (m_bTruncated)
		OSNodeCreateAlert(h, CIOService::EPRIORITY::EP_ERROR, "The file is truncated!");
	if (m_nSkippedBytes)
		OSNodeCreateAlert(h, CIOService::EPRIORITY::EP_ERROR, ToString(m_nSkippedBytes) + " bytes skipped (no valid KLV)!");
	if (m_bFast)
		OSNodeCreateAlert(h, CIOService::EPRIORITY::EP_INFO, "Fast mode: only partition packs and header metadata were parsed, index tables and essence were skipped.");
	static constexpr const char* s_aNames[I_COUNT] = { "resync", "BER length", "local item", "primer", "dangling reference", "duplicate InstanceUID", "KAG",
		"track number", "sound", "index", "circular reference", "set outside header metadata", "dark local set", "set" };
	for (int i = 0; i < I_COUNT; ++i)
		if (i != I_KAG && m_aIssues[i] > m_nMaxExamples)
			OSNodeCreateAlert(h, CIOService::EPRIORITY::EP_INFO, ToString(m_aIssues[i] - m_nMaxExamples) + " more '" + s_aNames[i] + "' alerts were not shown.");
}

// -------------------------------------------------------------------------------------------------------------------------
// summary and broadcast flavour

void CMXFParser::Summary()
{
	if (m_vPartitions.empty()) {
		m_sSummary = "This might not be a valid MXF file.";
		return;
	}
	const METADATA* pMD = (m_nTrackMapMetadata < m_vMetadata.size() ? &m_vMetadata[m_nTrackMapMetadata] : nullptr);
	const PARTITION& hdr = m_vPartitions[0];
	if (m_sOP.empty() && hdr.bValid)
		m_sOP = OPName(hdr.op.data());
	if (hdr.bValid && hdr.op[12] == 0x10)
		m_bOPAtom = true;
	// container labels
	bool bD10 = false;
	BYTE nD10 = 0;
	for (const UL& ec : hdr.vEC) {
		const std::string s = EssenceContainerName(ec.data());
		if (s.substr(0, 4) == "D-10") {
			bD10 = true;
			nD10 = ec[14];
		}
	}
	// video
	std::string sVideo, sAudio;
	const ESSTRACK* pPic = nullptr;
	DWORD nSoundTracks = 0, nChannels = 0, nRate = 0, nBits = 0;
	std::string sSoundCoding;
	bool bSameAudio = true;
	for (const auto& x : m_mTrackMap) {
		const TRACKREF& tr = x.second;
		const SET* d = (pMD && tr.nDescriptor < pMD->vSets.size()) ? &pMD->vSets[tr.nDescriptor] : nullptr;
		const auto it = m_mEssence.find(x.first);
		const ESSTRACK* t = (it != m_mEssence.end() ? &it->second : nullptr);
		if (tr.nKind == 1 && sVideo.empty()) {
			pPic = t;
			UL ul;
			QWORD w = 0, hh = 0;
			std::string sCoding = (d && GetUL(*d, T_PictureEssenceCoding, ul)) ? CodingName(ul.data()) : std::string();
			if (d && GetUL(*d, T_PictureEssenceCoding, ul) && ul[13] == 0x02 && ul[14] == 0x01 && ul[12] == 0x01 && ul[11] == 0x02) {
				bD10 = true;
				nD10 = ul[15];
			}
			sVideo = (t && !t->sCodec.empty() && t->sCodec != "unknown/uncompressed") ? t->sCodec : sCoding.empty() ? std::string("picture") : sCoding;
			if (t && t->nWidth)
				sVideo += " " + ToString(t->nWidth) + "x" + ToString(t->nHeight);
			QWORD nLayout = 0;
			const bool bLayout = d && GetUInt(*d, T_FrameLayout, nLayout);
			if (!(t && t->nWidth) && d && GetUInt(*d, T_StoredWidth, w) && GetUInt(*d, T_StoredHeight, hh))
				sVideo += " " + ToString(w) + "x" + ToString(bLayout && nLayout == 1 ? hh * 2 : hh); // separate fields: StoredHeight is the field height
			if (bLayout)
				sVideo += (nLayout == 0 ? " progressive" : nLayout == 1 || nLayout == 3 ? " interlaced" : nLayout == 4 ? " PsF" : "");
			if (tr.nEditNum && tr.nEditDen)
				sVideo += " @ " + (tr.nEditNum % tr.nEditDen == 0 ? ToString(tr.nEditNum / tr.nEditDen) : CFLACParser::Fixed((double)tr.nEditNum / tr.nEditDen, 3)) + " fps";
		} else if (tr.nKind == 2) {
			++nSoundTracks;
			QWORD c = 0, b = 0;
			DWORD nNum = 0, nDen = 0;
			if (d && GetUInt(*d, T_ChannelCount, c))
				nChannels += (DWORD)c;
			if (d && GetUInt(*d, T_QuantizationBits, b)) {
				bSameAudio &= (nBits == 0 || nBits == b);
				nBits = (DWORD)b;
			}
			if (d && GetRational(*d, T_AudioSamplingRate, nNum, nDen) && nDen) {
				bSameAudio &= (nRate == 0 || nRate == nNum / nDen);
				nRate = nNum / nDen;
			}
			if (d && sSoundCoding.empty()) {
				UL ul;
				const std::string sCoding = GetUL(*d, T_SoundEssenceCoding, ul) ? CodingName(ul.data()) : std::string();
				sSoundCoding = (d->eSet == ESET::AES3DESCRIPTOR ? "AES3" : d->eSet == ESET::WAVEDESCRIPTOR ? "BWF/PCM" : !sCoding.empty() ? sCoding : d->eSet == ESET::SOUNDDESCRIPTOR ? "PCM" : d->sName); // no SoundEssenceCoding: uncompressed
			}
		}
	}
	if (sVideo.empty())
		for (const auto& x : m_mEssence)
			if (!x.second.sCodec.empty() && x.second.sCodec != "unknown/uncompressed") {
				pPic = &x.second;
				sVideo = x.second.sCodec + (x.second.nWidth ? " " + ToString(x.second.nWidth) + "x" + ToString(x.second.nHeight) : std::string());
				break;
			}
	if (nSoundTracks)
		sAudio = (nSoundTracks > 1 ? ToString(nSoundTracks) + " tracks " : std::string()) + sSoundCoding + " " + ToString(nChannels) + " ch" + (bSameAudio && nBits ? " " + ToString(nBits) + " bit" : std::string())
			+ (bSameAudio && nRate ? " " + ToString(nRate) + " Hz" : std::string());
	// broadcast flavour
	std::string sFlavour;
	const bool bLongGOP = pPic && pPic->bMPEG2 && std::any_of(pPic->vPicTypes.begin(), pPic->vPicTypes.end(), [](BYTE b) { return b == 2 || b == 3; });
	if (bD10) {
		static constexpr const char* s_aD10[] = { "50 Mbit/s 625/50", "50 Mbit/s 525/59.94", "40 Mbit/s 625/50", "40 Mbit/s 525/59.94", "30 Mbit/s 625/50", "30 Mbit/s 525/59.94" };
		sFlavour = "D-10/IMX " + (nD10 >= 1 && nD10 <= 6 ? std::string(s_aD10[nD10 - 1]) : std::string());
		std::string sDev;
		if (pPic && pPic->bMPEG2 && pPic->nProfileLevel != 0x85)
			sDev += ", not 422P@ML";
		if (bLongGOP)
			sDev += ", not I-frame only";
		if (m_sOP.substr(0, 4) != "OP1a")
			sDev += ", not OP1a";
		if (nSoundTracks && nChannels != 8 && nChannels != 4)
			sDev += ", " + ToString(nChannels) + " audio channels";
		if (!sDev.empty())
			sFlavour += " (deviations" + sDev + ")";
	} else if (pPic && pPic->bMPEG2 && bLongGOP && (pPic->nProfileLevel == 0x44 || pPic->nProfileLevel == 0x46))
		sFlavour = "XDCAM HD (MPEG-2 " + codec::Mpeg2ProfileLevel(pPic->nProfileLevel) + " long GOP)";
	else if (pPic && pPic->bMPEG2 && bLongGOP && pPic->nProfileLevel == 0x82)
		sFlavour = "XDCAM HD422 (MPEG-2 422P@HL long GOP)";
	else if (pPic && pPic->bAVC && pPic->bIntraOnly)
		sFlavour = (pPic->nAVCProfile == 110 ? "AVC-Intra 50 class (High 10 Intra)" : "AVC-Intra 100/200 class (" + AVCProfileName(pPic->nAVCProfile) + " Intra)");
	else if (pPic && pPic->bAVC && pPic->nAVCProfile == 122)
		sFlavour = "AVC long GOP High 4:2:2 (XAVC-like)";
	else if (pPic && pPic->sCodec.substr(0, 9) == "JPEG 2000" && (pPic->sCodec.find("DCI") != std::string::npos))
		sFlavour = "DCP-like JPEG 2000 (" + pPic->sCodec.substr(10) + ")";
	if (m_bOPAtom && m_sCompany.find("Avid") != std::string::npos)
		sFlavour += (sFlavour.empty() ? "" : ", ") + std::string("Avid OP-Atom");
	if (!m_sFlavour.empty())
		sFlavour += (sFlavour.empty() ? "" : ", ") + m_sFlavour;
	std::string s = !m_sOP.empty() ? m_sOP : hdr.bValid && hdr.op[8] == 0x0e ? std::string("private OP label") : std::string("unknown OP");
	if (!sFlavour.empty())
		s += ", " + sFlavour;
	if (!m_sDuration.empty())
		s += ", duration " + m_sDuration;
	if (!m_sTimecode.empty())
		s += ", TC " + m_sTimecode;
	if (!sVideo.empty())
		s += ", video " + sVideo;
	if (!sAudio.empty())
		s += ", audio " + sAudio;
	if (m_bTruncated)
		s += ", TRUNCATED";
	m_sSummary = "This is a MXF file (" + s + ").";
}
