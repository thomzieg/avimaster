#include "Helper.h"
#include "MKVParser.h"
#include "CodecNames.h"
#include "CodecVPx.h"
#include "FLACParser.h"
#include <limits>
//#include "AVIParser.h"

#if (defined(_WIN32) || defined(_WIN64)) && defined(_DEBUG)
#ifdef _CONSOLE
//#define new _NEW_CRT
#else
#define new DEBUG_NEW
#endif
#endif



/*static*/ const WORD CMKVParser::m_nMinHeaderSize = static_cast<WORD>(sizeof(DWORD) + sizeof(DWORD) + sizeof(WORD));

// -------------------------------------------------------------------------------------------------------------------------
// Helpers for blocks, CodecPrivate decoding and plausibility checks

static DWORD MKVBE16(const BYTE* p) { return ((DWORD)p[0] << 8) | p[1]; }
static DWORD MKVBE24(const BYTE* p) { return ((DWORD)p[0] << 16) | ((DWORD)p[1] << 8) | p[2]; }
static DWORD MKVLE16(const BYTE* p) { return ((DWORD)p[1] << 8) | p[0]; }
static DWORD MKVLE32(const BYTE* p) { return ((DWORD)p[3] << 24) | ((DWORD)p[2] << 16) | ((DWORD)p[1] << 8) | p[0]; }
static bool MKVIsNaN(double f) { return std::isnan(f); }
static std::string MKVAscii(const std::string& s) { std::string r; for (const auto ch : s) r += (ch != 0 && (unsigned)ch < 128) ? (char)ch : '?'; return r; }

// "n (name)" if a name is known
static std::string MKVNamed(QWORD n, const char* const* pNames, size_t nNames)
{
	std::string s = ToString(n);
	if (pNames && n < nNames && pNames[n] && pNames[n][0])
		s += std::string(" (") + pNames[n] + ")";
	return s;
}
#define MKV_TABLE(a) a, sizeof(a) / sizeof((a)[0])

// token as used by the existing nodes (byte reversed ID in hex)
static std::string MKVToken(DWORD nID)
{
	if (nID <= 0xff)
		return ToHexString((BYTE)nID);
	if (nID <= 0xffff)
		return ToHexString((WORD)nID);
	return ToHexString(nID);
}

static std::string MKVSeconds(double fNs)
{
	std::stringstream s;
	s << std::fixed << std::setprecision(3) << fNs / 1000000000.0;
	return s.str();
}

// codec of a H.264/H.265/H.266 CodecID (codec::EH26x), -1 for other codecs
static int MKVH26xCodec(const std::string& s)
{
	if (s == "V_MPEG4/ISO/AVC")
		return (int)codec::EH26x::Avc;
	if (s == "V_MPEGH/ISO/HEVC")
		return (int)codec::EH26x::Hevc;
	if (s == "V_MPEGI/ISO/VVC")
		return (int)codec::EH26x::Vvc;
	return -1;
}

// video codecs analysed by the shared codec module apart from H.264/H.265/H.266 (Unknown: not analysed)
static codec::EVideo MKVVideoCodec(const std::string& sCodecID, const BYTE* p, size_t n)
{
	codec::EVideo e = codec::VideoFromMatroska(sCodecID);
	if (sCodecID == "V_MS/VFW/FOURCC")
		e = n >= 40 ? codec::VideoFromVfwFourCC(codec::LE32(p + 16)) : codec::EVideo::Unknown;
	else if (sCodecID == "V_QUICKTIME" && n >= 8) // QuickTime sample description: size, data format (ProRes, DNxHD/DNxHR)
		e = codec::VideoFromIsoEntry(codec::LE32(p + 4));
	return codec::IsH26x(e) ? codec::EVideo::Unknown : e;
}

static std::string MKVUTF8(const BYTE* p, size_t n, size_t nMax)
{
	std::string s = ToStringFromUTF8((const char*)p, std::min<size_t>(n, nMax));
	if (n > nMax)
		s += "...";
	return s;
}

// EBML variable size integer from a buffer, returns its length (1..8) or 0 if invalid/truncated
static int MKVParseVint(const BYTE* p, size_t n, size_t& pos, QWORD& v)
{
	if (pos >= n || p[pos] == 0)
		return 0;
	int nLen = 1;
	BYTE nMask = 0x80;
	while (!(p[pos] & nMask)) {
		nMask >>= 1;
		++nLen;
	}
	if (pos + nLen > n)
		return 0;
	v = p[pos] & (BYTE)(nMask - 1);
	for (int i = 1; i < nLen; ++i)
		v = (v << 8) | p[pos + i];
	pos += nLen;
	return nLen;
}

static constexpr const char* s_aMKVTrackType[] = { nullptr, "video", "audio", "complex", nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr,
	"logo", "subtitle", "buttons", nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr,
	"control", "metadata" };
static constexpr const char* s_aMKVRange[] = { "unspecified", "broadcast range", "full range", "defined by MatrixCoefficients/TransferCharacteristics" };
static constexpr const char* s_aMKVSitingHorz[] = { "unspecified", "left collocated", "half" };
static constexpr const char* s_aMKVSitingVert[] = { "unspecified", "top collocated", "half" };
static constexpr const char* s_aMKVFieldOrder[] = { "progressive", "top field first", "undetermined", nullptr, nullptr, nullptr, "bottom field first", nullptr,
	nullptr, "bottom field first, swapped", nullptr, nullptr, nullptr, nullptr, "top field first, swapped" };
static constexpr const char* s_aMKVInterlaced[] = { "undetermined", "interlaced", "progressive" };
static constexpr const char* s_aMKVProjection[] = { "rectangular", "equirectangular", "cubemap", "mesh" };
static constexpr const char* s_aMKVEmphasis[] = { "no emphasis", "CD audio", "reserved", "CCITT J.17", "FM 50", "FM 75", nullptr, nullptr,
	nullptr, nullptr, "phono RIAA", "phono IEC N78", "phono TELDEC", "phono EMI", "phono Columbia LP", "phono LONDON", "phono NARTB" };
static constexpr const char* s_aMKVSkipType[] = { "no skipping", "opening credits", "end credits", "recap", "next preview", "preview", "advertisement", "intermission" };
static constexpr const char* s_aMKVCipherMode[] = { nullptr, "AES-CTR", "AES-CBC" };
static constexpr const char* s_aMKVEncAlgo[] = { "not encrypted", "DES", "3DES", "Twofish", "Blowfish", "AES" };
static constexpr const char* s_aMKVCompAlgo[] = { "zlib", "bzlib", "lzo1x", "header stripping" };
static constexpr const char* s_aMKVEncodingType[] = { "compression", "encryption" };
static constexpr const char* s_aMKVLacing[] = { "none", "Xiph", "fixed-size", "EBML" };
static_assert(sizeof(s_aMKVTrackType) / sizeof(s_aMKVTrackType[0]) == 0x22, "track type table");
static_assert(sizeof(s_aMKVFieldOrder) / sizeof(s_aMKVFieldOrder[0]) == 15, "field order table");
static_assert(sizeof(s_aMKVEmphasis) / sizeof(s_aMKVEmphasis[0]) == 17, "emphasis table");

/*static*/ std::string CMKVParser::IDToString(DWORD nID)
{
	const BYTE b0 = (BYTE)(nID & 0xff);
	const int nLen = (b0 & 0x80) ? 1 : (b0 & 0x40) ? 2 : (b0 & 0x20) ? 3 : 4;
	std::stringstream s;
	s << std::hex << std::uppercase << std::setfill('0');
	for (int i = 0; i < nLen; ++i)
		s << std::setw(2) << ((nID >> (8 * i)) & 0xff);
	return s.str();
}

/*static*/ std::string CMKVParser::TopLevelName(DWORD nID)
{
	switch (nID) {
	case 0x749b4d11: return "SeekHead";
	case 0x66A94915: return "Info";
	case 0x75B6431F: return "Cluster";
	case 0x6BAE5416: return "Tracks";
	case 0x6Bbb531C: return "Cues";
	case 0x69a44119: return "Attachments";
	case 0x70a74310: return "Chapters";
	case 0x67c35412: return "Tags";
	case 0xec: return "Void";
	case 0xbf: return "CRC-32";
	default: return "unknown";
	}
}

const CMKVParser::MKVTrack* CMKVParser::FindTrack(QWORD nNumber) const
{
	for (const MKVTrack& t : m_vTracks)
		if (t.nNumber == nNumber)
			return &t;
	return nullptr;
}

long long CMKVParser::GetSInt(int hti, QWORD n)
{
	QWORD v = GetInt(hti, n);
	if (n > 0 && n < 8 && (v >> (8 * n - 1)) & 1)
		v |= ~(QWORD)0 << (8 * n);
	return (long long)v;
}

bool CMKVParser::GetFloat(int hti, QWORD nSize, double& f) const
{
	f = 0.0;
	if (nSize == 0)
		return true;
	if (nSize != 4 && nSize != 8) {
		f = std::numeric_limits<double>::quiet_NaN();
		OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_ERROR, "Float element with invalid size " + ToString(nSize) + "!");
		return ReadSeekFwdDump(nSize, hti);
	}
	BYTE b[8];
	if (!ReadBytes(b, (DWORD)nSize, hti))
		return false;
	QWORD n = 0;
	for (QWORD i = 0; i < nSize; ++i)
		n = (n << 8) | b[i];
	if (nSize == 4) {
		const DWORD n32 = (DWORD)n;
		float x;
		memcpy(&x, &n32, sizeof(x));
		f = x;
	}
	else
		memcpy(&f, &n, sizeof(f));
	return true;
}

bool CMKVParser::ReadBinary(int hti, QWORD nSize, QWORD nMax, std::vector<BYTE>& v, bool& bRead)
{
	bRead = false;
	v.clear();
	const QWORD nAvail = (GetReadFileSize() > GetReadPos() ? GetReadFileSize() - GetReadPos() : 0);
	if (nSize > nMax) {
		OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_WARNING, "Element too large (" + ToString(nSize) + " bytes), not decoded!");
		return ReadSeekFwdDump(nSize, hti);
	}
	if (nSize > nAvail) {
		m_bTruncated = true;
		OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_ERROR, "Element exceeds end of file, not decoded!");
		return ReadSeekFwdDump(nSize, hti);
	}
	v.resize((size_t)nSize);
	if (nSize > 0 && !ReadBytes(v.data(), (DWORD)nSize, hti))
		return false;
	bRead = true;
	return true;
}

QWORD CMKVParser::ReadUIntNode(int hti, DWORD nID, WORD nLength, QWORD nSize, const char* sName, const char* const* pNames, size_t nNames)
{
	const QWORD nPos = GetReadPos() - nLength;
	const QWORD n = GetInt(hti, nSize);
	OSNodeCreate(hti, nPos, std::string(sName) + " " + MKVNamed(n, pNames, nNames), MKVToken(nID), nSize);
	return n;
}

bool CMKVParser::ReadFloatNode(int hti, DWORD nID, WORD nLength, QWORD nSize, const char* sName, double* pValue)
{
	const QWORD nPos = GetReadPos() - nLength;
	double f = 0.0;
	if (!GetFloat(hti, nSize, f))
		return false;
	if (pValue)
		*pValue = f;
	OSNodeCreate(hti, nPos, std::string(sName) + " " + (MKVIsNaN(f) ? std::string("(invalid)") : ToString(f)), MKVToken(nID), nSize);
	return true;
}

bool CMKVParser::ReadStringNode(int hti, DWORD nID, WORD nLength, QWORD nSize, const char* sName, std::string* pValue)
{
	const QWORD nPos = GetReadPos() - nLength;
	std::string s;
	if (!ReadUTF8String(hti, nSize, s))
		return false;
	OSNodeCreate(hti, nPos, std::string(sName) + ": " + s, MKVToken(nID), nSize);
	if (pValue)
		*pValue = s;
	return true;
}

// -------------------------------------------------------------------------------------------------------------------------
// Helpers for unknown sizes, CRC-32, frame payloads, tags and attachments

// EBML element ID from a buffer, in the byte order used by GetID (first byte in the low byte), false if invalid or truncated
static bool MKVParseID(const BYTE* p, size_t n, size_t& pos, DWORD& nID)
{
	if (pos >= n)
		return false;
	const BYTE b = p[pos];
	const size_t nLen = (b & 0x80) ? 1 : (b & 0x40) ? 2 : (b & 0x20) ? 3 : (b & 0x10) ? 4 : 0;
	if (nLen == 0 || pos + nLen > n)
		return false;
	nID = 0;
	for (size_t i = 0; i < nLen; ++i)
		nID |= (DWORD)p[pos + i] << (8 * i);
	pos += nLen;
	return true;
}

static std::string MKVHex(const BYTE* p, size_t n, size_t nMax)
{
	std::string s;
	for (size_t i = 0; i < n && i < nMax; ++i)
		s += (i ? " " : "") + ToHexString(p[i]);
	if (n > nMax)
		s += " ...";
	return s;
}

static std::string MKVTime(double fNs) // h:mm:ss.mmm
{
	if (!(fNs > -1e18 && fNs < 1e18))
		return "(out of range)";
	const bool bNeg = fNs < 0.0;
	const QWORD nMs = (QWORD)((bNeg ? -fNs : fNs) / 1000000.0 + 0.5);
	std::stringstream s;
	s << (bNeg ? "-" : "") << nMs / 3600000 << ":" << std::setfill('0') << std::setw(2) << (nMs / 60000) % 60 << ":" << std::setw(2) << (nMs / 1000) % 60
		<< "." << std::setw(3) << nMs % 1000;
	return s.str();
}

static std::string MKVUpper(const std::string& s)
{
	std::string r(s);
	for (auto& c : r)
		if (c >= 'a' && c <= 'z')
			c = (char)(c - 'a' + 'A');
	return r;
}

static std::string MKVLower(const std::string& s)
{
	std::string r(s);
	for (auto& c : r)
		if (c >= 'A' && c <= 'Z')
			c = (char)(c - 'A' + 'a');
	return r;
}

static std::string MKVFourCCType(QWORD n) // BlockAddIDType: number, as FourCC if it looks like one
{
	std::string s = ToString(n);
	if (n > 0xffffff && n <= 0xffffffff) {
		const DWORD d = (DWORD)n;
		const FOURCC fcc = ((d >> 24) & 0xff) | ((d >> 8) & 0xff00) | ((d << 8) & 0xff0000) | ((d << 24) & 0xff000000);
		s += " (" + FCCToString(fcc) + ")";
	}
	return s;
}

static bool MKVParseUInt(const std::string& s, QWORD& n)
{
	n = 0;
	if (s.empty() || s.size() > 19)
		return false;
	for (const char c : s) {
		if (c < '0' || c > '9')
			return false;
		n = n * 10 + (QWORD)(c - '0');
	}
	return true;
}

static bool MKVParseDuration(const std::string& s, double& fNs) // HH:MM:SS.nnnnnnnnn (mkvmerge DURATION tag)
{
	const size_t c1 = s.find(':');
	const size_t c2 = (c1 == std::string::npos ? std::string::npos : s.find(':', c1 + 1));
	if (c2 == std::string::npos)
		return false;
	const size_t d = s.find('.', c2 + 1);
	QWORD h = 0, m = 0, sec = 0, frac = 0;
	if (!MKVParseUInt(s.substr(0, c1), h) || !MKVParseUInt(s.substr(c1 + 1, c2 - c1 - 1), m) || !MKVParseUInt(s.substr(c2 + 1, d == std::string::npos ? std::string::npos : d - c2 - 1), sec))
		return false;
	double fFrac = 0.0;
	if (d != std::string::npos) {
		const std::string f = s.substr(d + 1, 9);
		if (!f.empty() && !MKVParseUInt(f, frac))
			return false;
		fFrac = (double)frac;
		for (size_t i = f.size(); i < 9; ++i)
			fFrac *= 10.0;
	}
	fNs = (((double)h * 60.0 + (double)m) * 60.0 + (double)sec) * 1000000000.0 + fFrac;
	return true;
}

static bool MKVIsTextSubtitle(const std::string& c)
{
	return c == "S_TEXT/UTF8" || c == "S_TEXT/ASCII" || c == "S_TEXT/ASS" || c == "S_TEXT/SSA" || c == "S_ASS" || c == "S_SSA" || c == "S_TEXT/WEBVTT" || c == "S_TEXT/USF"
		|| c.compare(0, 9, "D_WEBVTT/") == 0;
}

// text of a subtitle frame: ASS/SSA without the leading fields (ReadOrder, Layer, Style, Name, MarginL, MarginR, MarginV, Effect)
// and override tags, D_WEBVTT without the cue identifier and settings lines; line breaks shown as " / ", capped to 200 characters
static std::string MKVSubtitleText(const std::string& sCodecID, const BYTE* p, size_t n)
{
	const bool bAss = (sCodecID == "S_TEXT/ASS" || sCodecID == "S_TEXT/SSA" || sCodecID == "S_ASS" || sCodecID == "S_SSA");
	size_t pos = 0;
	if (bAss) {
		int nCommas = 0;
		while (pos < n && nCommas < 8)
			if (p[pos++] == ',')
				++nCommas;
		if (nCommas < 8)
			pos = 0; // not the Matroska ASS block layout, show everything
	}
	else if (sCodecID.compare(0, 9, "D_WEBVTT/") == 0) {
		int nLines = 0;
		while (pos < n && nLines < 2)
			if (p[pos++] == '\n')
				++nLines;
		if (nLines < 2)
			pos = 0;
	}
	std::string s;
	bool bTruncated = false;
	for (size_t i = pos; i < n; ++i) {
		const char c = (char)p[i];
		if (bAss && c == '{') {
			const BYTE* e = (const BYTE*)memchr(p + i, '}', n - i);
			if (e) {
				i = (size_t)(e - p);
				continue;
			}
		}
		if (s.size() >= 200) {
			bTruncated = true;
			break;
		}
		if (bAss && c == '\\' && i + 1 < n && (p[i + 1] == 'N' || p[i + 1] == 'n')) {
			s += " / ";
			++i;
		}
		else if (c == '\n')
			s += " / ";
		else if (c == 0)
			break;
		else if (c == '\t')
			s += ' ';
		else if (c != '\r')
			s += ((BYTE)c < 0x20 || c == 0x7f) ? '?' : c;
	}
	if (bTruncated) {
		while (!s.empty() && ((BYTE)s.back() & 0x80) != 0) // no incomplete UTF-8 sequence at the end
			s.pop_back();
		s += "...";
	}
	return ToStringFromUTF8(s.c_str(), s.size());
}

static std::string MKVPGSSegments(const BYTE* p, size_t n)
{
	std::string s;
	size_t pos = 0;
	int nCount = 0;
	while (pos + 3 <= n && nCount < 32) {
		const BYTE t = p[pos];
		const size_t l = MKVBE16(p + pos + 1);
		const char* sName = (t == 0x14 ? "PDS (palette)" : t == 0x15 ? "ODS (object)" : t == 0x16 ? "PCS (presentation composition)" : t == 0x17 ? "WDS (window)" : t == 0x80 ? "END" : nullptr);
		s += (nCount ? ", " : "") + (sName ? std::string(sName) : "type 0x" + ToHexString(t)) + " " + ToString(l) + " bytes";
		pos += 3 + l;
		++nCount;
	}
	if (pos > n)
		s += " (last segment truncated)";
	else if (pos < n)
		s += ", " + ToString(n - pos) + " more bytes";
	return s.empty() ? std::string("no segment") : s;
}

// frame sizes of a (laced) block without output, pos: start of the lace header, set to the start of the frame data
static bool MKVLaceLayout(const BYTE* p, size_t nRead, size_t& pos, QWORD nSize, DWORD nFrames, BYTE nLacing, std::vector<QWORD>& v)
{
	v.clear();
	QWORD nSum = 0;
	if (nLacing == 1) { // Xiph
		for (DWORD i = 0; i + 1 < nFrames; ++i) {
			QWORD n = 0;
			BYTE b = 0;
			do {
				if (pos >= nRead)
					return false;
				b = p[pos++];
				n += b;
			} while (b == 255);
			v.push_back(n);
			nSum += n;
			if (nSum > nSize)
				return false;
		}
	}
	else if (nLacing == 3 && nFrames > 1) { // EBML
		QWORD n = 0;
		if (MKVParseVint(p, nRead, pos, n) == 0)
			return false;
		v.push_back(n);
		nSum = n;
		long long nPrev = (long long)n;
		for (DWORD i = 1; i + 1 < nFrames; ++i) {
			QWORD r = 0;
			const int nLen = MKVParseVint(p, nRead, pos, r);
			if (nLen == 0)
				return false;
			const long long nCur = nPrev + ((long long)r - ((((long long)1) << (7 * nLen - 1)) - 1));
			if (nCur < 0)
				return false;
			v.push_back((QWORD)nCur);
			nSum += (QWORD)nCur;
			nPrev = nCur;
			if (nSum > nSize)
				return false;
		}
	}
	const QWORD nData = (nSize > pos ? nSize - pos : 0);
	if (nLacing == 2)
		v.assign(nFrames, nData / nFrames);
	else {
		if (nSum > nData)
			return false;
		v.push_back(nData - nSum);
	}
	return true;
}

// format of attachment data from its first bytes: kind for the MIME type check ("jpeg", "png", "font", ...) and a description
static void MKVDetectFile(const BYTE* p, size_t n, std::string& sKind, std::string& sFormat, DWORD& nWidth, DWORD& nHeight)
{
	sKind.clear();
	sFormat.clear();
	nWidth = nHeight = 0;
	auto Starts = [p, n](const char* s, size_t nOff) { const size_t l = strlen(s); return n >= nOff + l && memcmp(p + nOff, s, l) == 0; };
	if (n >= 3 && p[0] == 0xFF && p[1] == 0xD8 && p[2] == 0xFF) {
		sKind = "jpeg";
		sFormat = "JPEG image";
		size_t pos = 2;
		for (int nMarkers = 0; nMarkers < 4096 && pos + 4 <= n; ++nMarkers) {
			if (p[pos] != 0xFF)
				break;
			const BYTE m = p[pos + 1];
			if (m == 0xFF) { // fill byte
				++pos;
				continue;
			}
			if (m == 0x01 || (m >= 0xD0 && m <= 0xD8)) { // markers without length
				pos += 2;
				continue;
			}
			if (m == 0xD9 || m == 0xDA) // EOI, SOS
				break;
			const size_t nLen = MKVBE16(p + pos + 2);
			if (nLen < 2)
				break;
			if (m >= 0xC0 && m <= 0xCF && m != 0xC4 && m != 0xC8 && m != 0xCC) { // SOFn
				if (pos + 9 <= n) {
					nHeight = MKVBE16(p + pos + 5);
					nWidth = MKVBE16(p + pos + 7);
				}
				break;
			}
			pos += 2 + nLen;
		}
	}
	else if (n >= 8 && memcmp(p, "\x89PNG\r\n\x1a\n", 8) == 0) {
		sKind = "png";
		sFormat = "PNG image";
		if (n >= 24 && Starts("IHDR", 12)) {
			nWidth = ((DWORD)p[16] << 24) | MKVBE24(p + 17);
			nHeight = ((DWORD)p[20] << 24) | MKVBE24(p + 21);
		}
	}
	else if (Starts("GIF87a", 0) || Starts("GIF89a", 0)) {
		sKind = "gif";
		sFormat = "GIF image";
		if (n >= 10) {
			nWidth = MKVLE16(p + 6);
			nHeight = MKVLE16(p + 8);
		}
	}
	else if (Starts("RIFF", 0) && Starts("WEBP", 8)) {
		sKind = "webp";
		sFormat = "WebP image";
	}
	else if (n >= 26 && Starts("BM", 0) && (MKVLE32(p + 14) == 12 || MKVLE32(p + 14) == 40 || MKVLE32(p + 14) == 56 || MKVLE32(p + 14) == 108 || MKVLE32(p + 14) == 124)) {
		sKind = "bmp";
		sFormat = "BMP image";
	}
	else if (n >= 4 && ((p[0] == 0 && p[1] == 1 && p[2] == 0 && p[3] == 0) || Starts("true", 0))) {
		sKind = "font";
		sFormat = "TrueType font";
	}
	else if (Starts("OTTO", 0)) {
		sKind = "font";
		sFormat = "OpenType font (CFF)";
	}
	else if (Starts("ttcf", 0)) {
		sKind = "font";
		sFormat = "TrueType/OpenType font collection";
	}
	else if (Starts("wOFF", 0)) {
		sKind = "font";
		sFormat = "WOFF font";
	}
	else if (Starts("wOF2", 0)) {
		sKind = "font";
		sFormat = "WOFF2 font";
	}
	else if (Starts("%PDF-", 0)) {
		sKind = "pdf";
		sFormat = "PDF document";
	}
	else if (Starts("PK\x03\x04", 0)) {
		sKind = "zip";
		sFormat = "ZIP archive";
	}
	else if (Starts("<?xml", 0) || Starts("\xEF\xBB\xBF<?xml", 0)) {
		sKind = "xml";
		sFormat = "XML";
	}
	else if (n > 0) { // text: no control characters, valid UTF-8 in the first bytes
		const size_t nCheck = std::min<size_t>(n, 512);
		bool bText = true;
		for (size_t i = 0; i < nCheck && bText; ) {
			const BYTE b = p[i];
			if (b < 0x80) {
				bText = (b >= 0x20 && b != 0x7f) || b == '\t' || b == '\r' || b == '\n';
				++i;
				continue;
			}
			const size_t l = (b & 0xE0) == 0xC0 ? 2 : (b & 0xF0) == 0xE0 ? 3 : (b & 0xF8) == 0xF0 ? 4 : 0;
			if (l == 0) {
				bText = false;
				break;
			}
			for (size_t k = 1; k < l && bText; ++k)
				bText = (i + k >= nCheck) || (p[i + k] & 0xC0) == 0x80; // a sequence cut at the check limit is accepted
			i += l;
		}
		if (bText) {
			sKind = "text";
			sFormat = "text";
		}
	}
}

static bool MKVMimeMatches(const std::string& sKind, const std::string& sMimeType)
{
	const std::string sMime = MKVLower(sMimeType);
	auto Is = [&sMime](const char* s) { return sMime == s; };
	auto Starts = [&sMime](const char* s) { return sMime.compare(0, strlen(s), s) == 0; };
	auto Has = [&sMime](const char* s) { return sMime.find(s) != std::string::npos; };
	if (sKind == "jpeg")
		return Is("image/jpeg") || Is("image/jpg") || Is("image/pjpeg");
	if (sKind == "png")
		return Is("image/png");
	if (sKind == "gif")
		return Is("image/gif");
	if (sKind == "webp")
		return Is("image/webp");
	if (sKind == "bmp")
		return Is("image/bmp") || Is("image/x-bmp") || Is("image/x-ms-bmp");
	if (sKind == "font")
		return Starts("font/") || Starts("application/x-truetype-font") || Starts("application/x-font") || Starts("application/font-") || Is("application/vnd.ms-opentype");
	if (sKind == "pdf")
		return Is("application/pdf");
	if (sKind == "zip")
		return Has("zip");
	if (sKind == "xml")
		return Has("xml") || Starts("text/");
	if (sKind == "text") // XPM/XBM images and SVG are text files
		return !(Starts("image/") || Starts("font/") || Starts("audio/") || Starts("video/")) || Is("image/x-xpixmap") || Is("image/x-xpm") || Is("image/x-xbitmap") || Is("image/svg+xml");
	return true;
}

// official tag names of the Matroska tagging specification and the mkvmerge statistics tags
static bool MKVIsOfficialTagName(const std::string& s)
{
	static constexpr const char* s_aNames[] = {
		"ORIGINAL", "SAMPLE", "COUNTRY", "TOTAL_PARTS", "PART_NUMBER", "PART_OFFSET", "TITLE", "SUBTITLE", "URL", "SORT_WITH", "INSTRUMENTS", "EMAIL", "ADDRESS", "FAX", "PHONE",
		"ARTIST", "LEAD_PERFORMER", "ACCOMPANIMENT", "COMPOSER", "ARRANGER", "LYRICS", "LYRICIST", "CONDUCTOR", "DIRECTOR", "ASSISTANT_DIRECTOR", "DIRECTOR_OF_PHOTOGRAPHY",
		"SOUND_ENGINEER", "ART_DIRECTOR", "PRODUCTION_DESIGNER", "CHOREGRAPHER", "COSTUME_DESIGNER", "ACTOR", "CHARACTER", "WRITTEN_BY", "SCREENPLAY_BY", "EDITED_BY", "PRODUCER",
		"COPRODUCER", "EXECUTIVE_PRODUCER", "DISTRIBUTED_BY", "MASTERED_BY", "ENCODED_BY", "MIXED_BY", "REMIXED_BY", "PRODUCTION_STUDIO", "THANKS_TO", "PUBLISHER", "LABEL",
		"GENRE", "MOOD", "ORIGINAL_MEDIA_TYPE", "CONTENT_TYPE", "SUBJECT", "DESCRIPTION", "KEYWORDS", "SUMMARY", "SYNOPSIS", "INITIAL_KEY", "PERIOD", "LAW_RATING",
		"DATE_RELEASED", "DATE_RECORDED", "DATE_ENCODED", "DATE_TAGGED", "DATE_DIGITIZED", "DATE_WRITTEN", "DATE_PURCHASED", "RECORDING_LOCATION", "COMPOSITION_LOCATION",
		"COMPOSER_NATIONALITY", "COMMENT", "PLAY_COUNTER", "RATING", "ENCODER", "ENCODER_SETTINGS", "BPS", "FPS", "BPM", "MEASURE", "TUNING", "REPLAYGAIN_GAIN", "REPLAYGAIN_PEAK",
		"ISRC", "MCDI", "ISBN", "BARCODE", "CATALOG_NUMBER", "LABEL_CODE", "LCCN", "IMDB", "TMDB", "TVDB", "TVDB2", "PURCHASE_ITEM", "PURCHASE_INFO", "PURCHASE_OWNER",
		"PURCHASE_PRICE", "PURCHASE_CURRENCY", "COPYRIGHT", "PRODUCTION_COPYRIGHT", "LICENSE", "TERMS_OF_USE",
		"DURATION", "NUMBER_OF_FRAMES", "NUMBER_OF_BYTES", "_STATISTICS_TAGS", "_STATISTICS_WRITING_APP", "_STATISTICS_WRITING_DATE_UTC" };
	for (const char* n : s_aNames)
		if (s == n)
			return true;
	return false;
}

static const char* MKVTargetTypes(QWORD n) // official TargetType names of a TargetTypeValue
{
	switch (n) {
	case 70: return "COLLECTION";
	case 60: return "EDITION ISSUE VOLUME OPUS SEASON SEQUEL";
	case 50: return "ALBUM OPERA CONCERT MOVIE EPISODE";
	case 40: return "PART SESSION";
	case 30: return "TRACK SONG CHAPTER";
	case 20: return "SUBTRACK MOVEMENT SCENE";
	case 10: return "SHOT";
	}
	return nullptr;
}

static bool MKVWordIn(const char* sList, const std::string& s)
{
	if (!sList || s.empty())
		return false;
	const std::string l = std::string(" ") + sList + " ";
	return l.find(" " + s + " ") != std::string::npos;
}

// -------------------------------------------------------------------------------------------------------------------------
// Blocks and statistics

bool CMKVParser::ReadBlock(int hti, QWORD nSize, bool bSimpleBlock)
{
	const QWORD nFileSize = GetReadFileSize();
	const QWORD nAvail = std::min<QWORD>(nSize, nFileSize > GetReadPos() ? nFileSize - GetReadPos() : 0);
	DWORD nRead = (DWORD)std::min<QWORD>(nAvail, hti ? m_nMaxBlockHeader : 16); // silent: track (max. 8) + timecode + flags + lace count, more below if the payload is analysed
	if (m_vBlockBuffer.size() < (size_t)m_nMaxBlockHeader + codec::VIDEO_FRAME_FULL + 1)
		m_vBlockBuffer.resize((size_t)m_nMaxBlockHeader + codec::VIDEO_FRAME_FULL + 1);
	BYTE* p = m_vBlockBuffer.data();
	if (nRead > 0 && !ReadBytes(p, nRead, hti))
		return false;

	size_t pos = 0;
	QWORD nTrack = 0;
	if (MKVParseVint(p, nRead, pos, nTrack) == 0 || pos + 3 > nRead) {
		++m_nInvalidBlocks;
		if (hti)
			OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_ERROR, "Block header truncated or invalid!");
	}
	else {
		const short nRelative = (short)(WORD)((p[pos] << 8) | p[pos + 1]);
		const BYTE nFlags = p[pos + 2];
		pos += 3;
		const BYTE nLacing = (BYTE)((nFlags >> 1) & 0x03);
		DWORD nFrames = 1;
		bool bOk = true;
		if (nLacing != 0) {
			if (pos >= nRead)
				bOk = false;
			else
				nFrames = (DWORD)p[pos++] + 1;
		}
		const long long nTimecode = (long long)m_nClusterTimecode + nRelative;
		const MKVTrack* pTrack = FindTrack(nTrack);
		MKVTrackStats* pStats = (bOk && pTrack ? GetStats(nTrack) : nullptr);
		if (!hti && pStats && nAvail > nRead) { // silent: read more of the block if the lace header or the payload is analysed
			DWORD nNeed = (nLacing != 0 ? 1024 : 0);
			if (pTrack->bEncrypted)
				nNeed = std::max<DWORD>(nNeed, 1100); // signal byte, IV, partition table
			if ((MKVIsTextSubtitle(pTrack->sCodecID) && pStats->vSubtitles.size() < m_nMaxSubtitles) || (pTrack->sCodecID == "S_HDMV/PGS" && pStats->sPGSFirst.empty()))
				nNeed = 4096;
			const DWORD nMore = (DWORD)std::min<QWORD>(nAvail, nNeed);
			if (nMore > nRead) {
				if (!ReadBytes(p + nRead, nMore - nRead, hti))
					return false;
				nRead = nMore;
			}
		}
		m_vFrameTail.clear();
		if (pStats && (MKVH26xCodec(pTrack->sCodecID) >= 0 || pTrack->eVideo != codec::EVideo::Unknown)) { // video frame analysis: the whole frame or its head and tail
			const QWORD nFrame = nAvail - std::min<QWORD>(nAvail, pos);
			const QWORD nHead = pStats->nVideoRead >= m_nVideoReadBudget ? m_nH26xFrameRead : nFrame <= codec::VIDEO_FRAME_FULL ? nFrame : codec::VIDEO_FRAME_HEAD;
			const DWORD nMore = (DWORD)std::min<QWORD>(nAvail, pos + nHead);
			if (nMore > nRead) {
				if (!ReadBytes(p + nRead, nMore - nRead, hti))
					return false;
				nRead = nMore;
			}
			if (nLacing == 0 && nAvail > nRead) {
				const DWORD nTail = (DWORD)std::min<QWORD>(codec::VIDEO_FRAME_TAIL, nAvail - nRead);
				const QWORD nBack = GetReadPos();
				m_vFrameTail.resize(nTail);
				if (!SetReadPos(nBack + (nAvail - nRead) - nTail) || !ReadBytes(m_vFrameTail.data(), nTail, 0, false) || !SetReadPos(nBack))
					return false;
			}
			pStats->nVideoRead += nRead + m_vFrameTail.size();
		}
		if (pStats && pTrack->eAudio != codec::EAudio::Unknown && pStats->nAudioRead < m_nAudioReadBudget) { // audio frame analysis: the whole block
			const DWORD nMore = (DWORD)std::min<QWORD>(nAvail, m_vBlockBuffer.size() - 1);
			if (nMore > nRead) {
				if (!ReadBytes(p + nRead, nMore - nRead, hti))
					return false;
				nRead = nMore;
			}
		}
		if (hti) {
			std::string s = "Track " + ToString(nTrack) + ", Timecode " + ToString(nRelative) + " (absolute " + ToString(nTimecode) + "), Flags 0x" + ToHexString(nFlags) + ":";
			if (bSimpleBlock && (nFlags & 0x80))
				s += " keyframe";
			if (nFlags & 0x08)
				s += " invisible";
			if (bSimpleBlock && (nFlags & 0x01))
				s += " discardable";
			s += std::string(" lacing ") + s_aMKVLacing[nLacing];
			if (!bSimpleBlock && (nFlags & 0xf1))
				s += " (reserved bits set)";
			OSNodeCreateValue(hti, s);
			if (!bOk)
				OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_ERROR, "Lace count missing!");
			else if (nLacing != 0)
				DecodeLacing(hti, p, nRead, pos, nSize, nFrames, nLacing);
			if (Settings.nVerbosity > 3 && nRead > pos)
				DumpBytes(p + pos, (DWORD)std::min<size_t>(nRead - pos, Settings.nDumpJunkCount), hti);
		}
		MKVPendingBlock blk;
		blk.bValid = true;
		blk.nTrack = nTrack;
		blk.nTimecode = nTimecode;
		blk.nFrames = nFrames;
		blk.nLacing = nLacing;
		blk.bInvisible = (nFlags & 0x08) != 0;
		if (bOk) {
			size_t nDataPos = pos;
			std::vector<QWORD> vFrames;
			const bool bLayout = MKVLaceLayout(p, nRead, nDataPos, nSize, nFrames, nLacing, vFrames);
			blk.nBytes = nSize - (bLayout ? nDataPos : pos);
			if (bLayout && pTrack && pStats) { // frame payloads (only the part read from the block)
				QWORD nOff = nDataPos;
				for (size_t i = 0; i < vFrames.size() && i < 256 && nOff <= nRead; ++i) {
					const size_t nInBuffer = (size_t)std::min<QWORD>(nRead - nOff, vFrames[i]);
					if (i > 0 && nInBuffer == 0 && vFrames[i] > 0)
						break;
					AnalyseFrame(hti, blk, *pTrack, *pStats, p + nOff, nInBuffer, vFrames[i], i == 0, bSimpleBlock, (nFlags & 0x80) != 0);
					nOff += vFrames[i];
				}
			}
		}
		if (!bOk)
			++m_nInvalidBlocks;
		else if (bSimpleBlock)
			CommitBlock(blk, (nFlags & 0x80) != 0, (nFlags & 0x01) != 0, false, 0);
		else if (m_bInBlockGroup)
			m_PendingBlock = blk;
		else
			CommitBlock(blk, false, false, false, 0);
	}
	if (nAvail < nSize) {
		m_bTruncated = true;
		OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_ERROR, "Block exceeds end of file!");
	}
	if (nAvail > nRead && !ReadSeek((long long)(nAvail - nRead)))
		return false;
	return true;
}

void CMKVParser::DecodeLacing(int hti, const BYTE* p, size_t nRead, size_t pos, QWORD nSize, DWORD nFrames, BYTE nLacing) const
{
	const size_t nHeaderStart = pos;
	std::vector<QWORD> v;
	QWORD nSum = 0;
	bool bOk = true;
	std::string sError = "Lace header truncated or invalid!";
	if (nLacing == 1) { // Xiph
		for (DWORD i = 0; i + 1 < nFrames && bOk; ++i) {
			QWORD n = 0;
			BYTE b = 0;
			do {
				if (pos >= nRead) {
					bOk = false;
					break;
				}
				b = p[pos++];
				n += b;
			} while (b == 255);
			v.push_back(n);
			nSum += n;
			if (nSum > nSize) {
				bOk = false;
				sError = "Lace sizes exceed block size!";
			}
		}
	}
	else if (nLacing == 3 && nFrames > 1) { // EBML
		QWORD n = 0;
		if (MKVParseVint(p, nRead, pos, n) == 0)
			bOk = false;
		else {
			v.push_back(n);
			nSum = n;
			long long nPrev = (long long)n;
			if (nSum > nSize) {
				bOk = false;
				sError = "Lace sizes exceed block size!";
			}
			for (DWORD i = 1; i + 1 < nFrames && bOk; ++i) {
				QWORD r = 0;
				const int nLen = MKVParseVint(p, nRead, pos, r);
				if (nLen == 0) {
					bOk = false;
					break;
				}
				const long long nDelta = (long long)r - ((((long long)1) << (7 * nLen - 1)) - 1);
				const long long nCur = nPrev + nDelta;
				if (nCur < 0) {
					bOk = false;
					sError = "Negative EBML lace size (frame " + ToString(i + 1) + ", delta " + ToString(nDelta) + ")!";
					break;
				}
				v.push_back((QWORD)nCur);
				nSum += (QWORD)nCur;
				nPrev = nCur;
				if (nSum > nSize) {
					bOk = false;
					sError = "Lace sizes exceed block size!";
				}
			}
		}
	}
	if (!bOk) {
		OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_ERROR, sError);
		return;
	}
	const QWORD nData = (nSize > pos ? nSize - pos : 0);
	if (nLacing == 2) { // fixed-size
		if (nData % nFrames != 0)
			OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_ERROR, "Fixed-size lacing: data size " + ToString(nData) + " is not a multiple of the frame count " + ToString(nFrames) + "!");
		v.assign(nFrames, nData / nFrames);
	}
	else {
		if (nSum > nData) {
			OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_ERROR, "Lace sizes exceed block size!");
			return;
		}
		v.push_back(nData - nSum);
	}
	std::string s = "Lacing " + std::string(s_aMKVLacing[nLacing]) + ": " + ToString(nFrames) + " frames, lace header " + ToString(pos - nHeaderStart + 1) + " bytes, frame sizes ";
	const size_t nShow = 16;
	for (size_t i = 0; i < v.size() && i < nShow; ++i)
		s += (i ? ", " : "") + ToString(v[i]);
	if (v.size() > nShow)
		s += ", ... (" + ToString(v.size() - nShow) + " more)";
	OSNodeCreateValue(hti, s);
	for (size_t i = 0; i < v.size(); ++i) {
		if (v[i] == 0) {
			OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_WARNING, "Laced frame with size 0!");
			break;
		}
	}
}

// statistics only: nMode 0 Cluster, 1 BlockGroup, 3 CuePoint, 4 CueTrackPositions, 5 BlockAdditions, 6 BlockMore
bool CMKVParser::ScanSilent(QWORD nChunkSize, int nMode)
{
	CMasterScope scope(*this, nChunkSize);
	if (scope.TooDeep())
		return SkipTooDeep(0, nChunkSize);
	while (nChunkSize >= 2) {
		DWORD nID;
		QWORD nSize;
		WORD nLength = 0;
		if (!GetIDSizeChecked(0, nID, nSize, nLength, nChunkSize))
			return false;
		const QWORD nElemPos = GetReadPos() - nLength;
		bool bDone = true;
		if (nID == 0xbf) { // CRC-32
			if (!ReadCRC32(0, nElemPos, nSize))
				return false;
		}
		else if (nMode == 0 && nID == 0xe7) // Timecode
			m_nClusterTimecode = GetInt(0, nSize);
		else if (nMode == 0 && nID == 0xA3) { // SimpleBlock
			if (!ReadBlock(0, nSize, true))
				return false;
		}
		else if (nMode == 0 && nID == 0xa0) { // BlockGroup
			BlockGroupBegin();
			const bool b = ScanSilent(nSize, 1);
			BlockGroupEnd();
			if (!b)
				return false;
		}
		else if (nMode == 1 && nID == 0xA1) { // Block
			if (!ReadBlock(0, nSize, false))
				return false;
		}
		else if (nMode == 1 && nID == 0xfb) { // ReferenceBlock
			++m_nGroupReferences;
			bDone = false;
		}
		else if (nMode == 1 && nID == 0x9b) { // BlockDuration
			m_bGroupDuration = true;
			m_nGroupDuration = GetInt(0, nSize);
		}
		else if (nMode == 1 && nID == 0xa175) { // BlockAdditions
			if (!ScanSilent(nSize, 5))
				return false;
		}
		else if (nMode == 5 && nID == 0xa6) { // BlockMore
			BlockMoreBegin();
			const bool b = ScanSilent(nSize, 6);
			BlockMoreEnd(0);
			if (!b)
				return false;
		}
		else if (nMode == 6 && nID == 0xee) // BlockAddID
			m_nBlockAddID = GetInt(0, nSize);
		else if (nMode == 6 && nID == 0xa5) { // BlockAdditional
			if (!ReadBinaryHead(0, nSize, 4096, m_vBlockAdditional))
				return false;
			m_bBlockAdditional = true;
			m_nBlockAdditionalSize = nSize;
		}
		else if (nMode == 3 && nID == 0xb7) { // CueTrackPositions
			if (!ScanSilent(nSize, 4))
				return false;
		}
		else if (nMode == 4 && nID == 0xf1) { // CueClusterPosition
			const QWORD n = GetInt(0, nSize);
			if (m_vCuePos.size() < m_nMaxPositions)
				m_vCuePos.push_back(n);
			else
				m_bPositionsCapped = true;
		}
		else
			bDone = false;
		if (!bDone && !ReadSeekFwdDump(nSize))
			return false;
	}
	if (nChunkSize > 0 && !ReadSeekFwdDump(nChunkSize))
		return false;
	return true;
}

void CMKVParser::BlockGroupBegin()
{
	m_bInBlockGroup = true;
	m_PendingBlock = MKVPendingBlock();
	m_nGroupReferences = 0;
	m_bGroupDuration = false;
	m_nGroupDuration = 0;
}

void CMKVParser::BlockGroupEnd()
{
	if (m_PendingBlock.bValid)
		CommitBlock(m_PendingBlock, m_nGroupReferences == 0, false, m_bGroupDuration, m_nGroupDuration);
	m_PendingBlock = MKVPendingBlock();
	m_bInBlockGroup = false;
}

void CMKVParser::BlockMoreBegin()
{
	m_nBlockAddID = 1; // default
	m_bBlockAdditional = false;
	m_nBlockAdditionalSize = 0;
	m_vBlockAdditional.clear();
}

void CMKVParser::BlockMoreEnd(int hti)
{
	if (!m_bBlockAdditional) {
		if (hti)
			OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_WARNING, "BlockMore without BlockAdditional!");
		return;
	}
	if (!m_bInBlockGroup || !m_PendingBlock.bValid) {
		++m_nOrphanBlockAdditions;
		if (hti)
			OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_INFO, "BlockAdditions before the Block, not assigned to a track.");
		return;
	}
	MKVTrackStats* pStats = GetStats(m_PendingBlock.nTrack);
	const MKVTrack* pTrack = FindTrack(m_PendingBlock.nTrack);
	if (!pStats)
		return;
	++pStats->nBlockAdditions;
	if (pStats->mBlockAddIDs.size() < 64 || pStats->mBlockAddIDs.contains(m_nBlockAddID))
		++pStats->mBlockAddIDs[m_nBlockAddID];
	bool bMapped = false;
	QWORD nType = 0;
	if (pTrack) {
		for (const auto& m : pTrack->vBlockAddMap) {
			if (m.first == m_nBlockAddID) {
				bMapped = true;
				nType = m.second;
				break;
			}
		}
	}
	std::string sType;
	bool bT35 = false;
	if (bMapped) {
		switch (nType) {
		case 0: sType = "BlockAddIDType 0, codec specific"; break;
		case 1: sType = "BlockAddIDType 1, opaque"; break;
		case 4: sType = "BlockAddIDType 4, ITU-T T.35 metadata"; bT35 = true; break;
		case 0x64766343: case 0x64767643: case 0x64767743: sType = "BlockAddIDType " + MKVFourCCType(nType) + ", Dolby Vision configuration"; break;
		default: sType = "BlockAddIDType " + MKVFourCCType(nType); break;
		}
	}
	else if (m_nBlockAddID == 1)
		sType = "no BlockAdditionMapping, codec specific (e.g. VP8/VP9 alpha)";
	else if (m_nBlockAddID == 4) {
		sType = "no BlockAdditionMapping, ITU-T T.35 metadata by WebM convention";
		bT35 = true;
	}
	else
		sType = "no BlockAdditionMapping";
	std::string s = "BlockAddID " + ToString(m_nBlockAddID) + " (" + sType + "), " + ToString(m_nBlockAdditionalSize) + " bytes";
	if (pStats->vBlockAddDecoded.size() < m_nMaxBlockAddDecoded) {
		if (bT35) {
			bool bHDR10Plus = false;
			s += ": " + codec::DecodeT35(std::span<const BYTE>(m_vBlockAdditional.data(), m_vBlockAdditional.size()), &bHDR10Plus);
		}
		else if (m_nBlockAddID == 1 && pTrack && (pTrack->sCodecID == "V_VP8" || pTrack->sCodecID == "V_VP9") && (!bMapped || nType == 0) && !m_vBlockAdditional.empty()) { // WebM alpha channel
			const std::span<const BYTE> a(m_vBlockAdditional.data(), m_vBlockAdditional.size());
			s += ": alpha channel " + (pTrack->sCodecID == "V_VP8" ? codec::DescribeVp8Frame(a) : codec::DescribeVp9Frame(a));
		}
		pStats->vBlockAddDecoded.push_back("Timecode " + ToString(m_PendingBlock.nTimecode) + ": " + s);
	}
	if (hti)
		OSNodeCreateValue(hti, s);
}

CMKVParser::MKVTrackStats* CMKVParser::GetStats(QWORD nTrack)
{
	if (m_bHaveTracks && !FindTrack(nTrack))
		return nullptr;
	auto it = m_mStats.find(nTrack);
	if (it == m_mStats.end()) {
		if (m_mStats.size() >= 256)
			return nullptr;
		it = m_mStats.emplace(nTrack, MKVTrackStats()).first;
	}
	return &it->second;
}

// Heuristic for timecodes going backwards: B-frames reorder video, so for video (and unknown) tracks only keyframes
// are checked (a keyframe earlier than the previous keyframe), for audio and subtitle tracks every block is checked.
void CMKVParser::CommitBlock(const MKVPendingBlock& b, bool bKeyframe, bool bDiscardable, bool bHaveDuration, QWORD nDuration)
{
	const QWORD nTrack = b.nTrack;
	const long long nTimecode = (long long)b.nTimecode;
	const DWORD nFrames = b.nFrames;
	const MKVTrack* pTrack = FindTrack(nTrack);
	MKVTrackStats* pStats = GetStats(nTrack);
	if (!pStats) {
		++m_nUnknownTrackBlocks;
		return;
	}
	MKVTrackStats& s = *pStats;
	++s.nBlocks;
	s.nFrames += nFrames;
	s.nBytes += b.nBytes;
	if (bKeyframe)
		++s.nKeyframes;
	if (b.bInvisible)
		++s.nInvisible;
	if (bDiscardable)
		++s.nDiscardable;
	++s.nLacing[b.nLacing & 0x03];
	const bool bStrict = pTrack && (pTrack->nType == 2 || pTrack->nType == 0x11);
	const bool bKnownEnd = bHaveDuration || (pTrack && pTrack->nDefaultDuration > 0);
	const double fStart = (double)nTimecode * (double)m_nTimestampScale;
	double fEnd = fStart;
	if (bHaveDuration)
		fEnd += (double)nDuration * (double)m_nTimestampScale;
	else if (pTrack && pTrack->nDefaultDuration > 0)
		fEnd += (double)pTrack->nDefaultDuration * nFrames;
	if (b.bText && s.vSubtitles.size() < m_nMaxSubtitles)
		s.vSubtitles.push_back(MKVTime(fStart) + " -> " + (fEnd > fStart ? MKVTime(fEnd) : std::string("?")) + ": " + b.sText);
	if (!s.bHaveTC) {
		s.bHaveTC = true;
		s.nFirstTC = s.nMinTC = s.nMaxTC = nTimecode;
		s.fMaxEndNs = fEnd;
		s.bEndUnknown = !bKnownEnd;
	}
	else {
		bool bBack = false;
		long long nFrom = 0;
		if (bStrict && nTimecode < s.nLastTC) {
			bBack = true;
			nFrom = s.nLastTC;
		}
		else if (!bStrict && bKeyframe && s.bHaveKey && nTimecode < s.nLastKeyTC) {
			bBack = true;
			nFrom = s.nLastKeyTC;
		}
		if (bBack && s.nBackwards++ == 0) {
			s.nBackFrom = nFrom;
			s.nBackTo = nTimecode;
		}
		s.nMinTC = std::min<long long>(s.nMinTC, nTimecode);
		s.nMaxTC = std::max<long long>(s.nMaxTC, nTimecode);
		if (fStart > s.fPrevStartNs && fStart - s.fPrevStartNs > s.fMaxStepNs)
			s.fMaxStepNs = fStart - s.fPrevStartNs;
		if (fEnd > s.fMaxEndNs) {
			s.fMaxEndNs = fEnd;
			s.bEndUnknown = !bKnownEnd;
		}
	}
	s.fPrevStartNs = fStart;
	s.nLastTC = nTimecode;
	if (bKeyframe) {
		s.bHaveKey = true;
		s.nLastKeyTC = nTimecode;
	}
}

void CMKVParser::SegmentFinish(int hti, bool bComplete)
{
	if (!m_mStats.empty() || m_nUnknownTrackBlocks > 0 || m_nInvalidBlocks > 0) {
		const int htiStats = OSNodeCreate(hti, "Track statistics (TimestampScale " + ToString(m_nTimestampScale) + " ns)");
		for (const auto& e : m_mStats) {
			const MKVTrackStats& s = e.second;
			const MKVTrack* pTrack = FindTrack(e.first);
			std::string sHead = "Track " + ToString(e.first);
			if (pTrack)
				sHead += " (" + (pTrack->nType < sizeof(s_aMKVTrackType) / sizeof(s_aMKVTrackType[0]) && s_aMKVTrackType[pTrack->nType] ? std::string(s_aMKVTrackType[pTrack->nType]) : "type " + ToString(pTrack->nType)) + ", " + ToStringFromMBCS(pTrack->sCodecID.c_str(), pTrack->sCodecID.size()) + ")";
			sHead += ": " + ToString(s.nBlocks) + " blocks, " + ToString(s.nFrames) + " frames, " + ToString(s.nKeyframes) + " keyframes";
			if (s.nInvisible)
				sHead += ", " + ToString(s.nInvisible) + " invisible";
			if (s.nDiscardable)
				sHead += ", " + ToString(s.nDiscardable) + " discardable";
			const int h = OSNodeCreateValue(htiStats, sHead);
			OSNodeCreateValue(h, "Timecodes: first " + ToString(s.nFirstTC) + ", last " + ToString(s.nLastTC) + ", min " + ToString(s.nMinTC) + ", max " + ToString(s.nMaxTC)
				+ " (" + MKVSeconds((double)s.nMinTC * (double)m_nTimestampScale) + " s - " + MKVSeconds(s.fMaxEndNs) + " s incl. duration)");
			OSNodeCreateValue(h, "Lacing: none " + ToString(s.nLacing[0]) + ", Xiph " + ToString(s.nLacing[1]) + ", fixed-size " + ToString(s.nLacing[2]) + ", EBML " + ToString(s.nLacing[3]));
			OSNodeCreateValue(h, "Frame data: " + ToString(s.nBytes) + " bytes (without block and lace headers)");
			if (pTrack && pTrack->bCompressed)
				OSNodeCreateValue(h, pTrack->nCompAlgo == 3 ? "Header stripping: " + ToString(pTrack->vStripped.size()) + " bytes " + MKVHex(pTrack->vStripped.data(), pTrack->vStripped.size(), 16)
					: "Compressed frames (" + (pTrack->nCompAlgo < 3 ? std::string(s_aMKVCompAlgo[pTrack->nCompAlgo]) : "algorithm " + ToString(pTrack->nCompAlgo)) + "), payload not analysed");
			if (pTrack && pTrack->bEncrypted) {
				if (pTrack->nEncAlgo == 5 && pTrack->nCipherMode == 1)
					OSNodeCreateValue(h, "WebM encryption: " + ToString(s.nEncrypted) + " encrypted frames (" + ToString(s.nPartitioned) + " partitioned), " + ToString(s.nClear) + " clear frames");
				else
					OSNodeCreateValue(h, "Encrypted frames, payload not analysed");
				if (s.nEncErrors > 0)
					OSNodeCreateAlert(h, CIOService::EPRIORITY::EP_ERROR, ToString(s.nEncErrors) + " malformed encrypted frames, first: " + s.sEncError + "!");
			}
			if (s.nBlockAdditions > 0) {
				std::string sIDs;
				for (const auto& a : s.mBlockAddIDs)
					sIDs += (sIDs.empty() ? "" : ", ") + std::string("BlockAddID ") + ToString(a.first) + ": " + ToString(a.second);
				const int h2 = OSNodeCreateValue(h, ToString(s.nBlockAdditions) + " BlockAdditions (" + sIDs + "), first:");
				for (const std::string& x : s.vBlockAddDecoded)
					OSNodeCreateValue(h2, x);
			}
			if (!s.vSubtitles.empty()) {
				const int h2 = OSNodeCreateValue(h, "Subtitle text of the first " + ToString(s.vSubtitles.size()) + " blocks:");
				for (const std::string& x : s.vSubtitles)
					OSNodeCreateValue(h2, x);
			}
			if (!s.sPGSFirst.empty())
				OSNodeCreateValue(h, "PGS segments of the first block: " + s.sPGSFirst);
			if (s.pH26x) {
				if (pTrack && pTrack->bDv)
					s.pH26x->SetDolbyVision(pTrack->nDvProfile, pTrack->bDvRpu, pTrack->bDvEl, pTrack->bDvBl);
				codec::CCodecOutput out;
				s.pH26x->Summary(out);
				const int h2 = OSNodeCreateValue(h, std::string(codec::H26xName(s.pH26x->Codec())) + " analysis: " + s.pH26x->SummaryLine());
				EmitCodecOutput(h2, out);
			}
			if (s.pVideo) {
				codec::CCodecOutput out;
				s.pVideo->Summary(out);
				const int h2 = OSNodeCreateValue(h, std::string(codec::VideoName(s.pVideo->Codec())) + " analysis: " + s.pVideo->SummaryLine());
				EmitCodecOutput(h2, out);
			}
			if (s.pAudio && s.pAudio->Samples()) {
				codec::CCodecOutput out;
				s.pAudio->Summary(out);
				const int h2 = OSNodeCreateValue(h, std::string(codec::AudioName(s.pAudio->Codec())) + " analysis" + (s.nAudioRead >= m_nAudioReadBudget ? " (first " + ToString(s.nAudioRead) + " bytes)" : std::string()) + ": " + s.pAudio->SummaryLine());
				EmitCodecOutput(h2, out);
			}

			if (s.nBackwards > 0) {
				const bool bStrict = pTrack && (pTrack->nType == 2 || pTrack->nType == 0x11);
				OSNodeCreateAlert(h, CIOService::EPRIORITY::EP_WARNING, "Timecodes go backwards " + ToString(s.nBackwards) + (bStrict ? " times (audio/subtitle track), first " : " times for keyframes, first ")
					+ ToString(s.nBackFrom) + " -> " + ToString(s.nBackTo) + "!");
			}
		}
		if (m_nUnknownTrackBlocks > 0)
			OSNodeCreateAlert(htiStats, CIOService::EPRIORITY::EP_WARNING, ToString(m_nUnknownTrackBlocks) + " blocks reference a track number not defined in Tracks!");
		if (m_nInvalidBlocks > 0)
			OSNodeCreateAlert(htiStats, CIOService::EPRIORITY::EP_ERROR, ToString(m_nInvalidBlocks) + " blocks with truncated or invalid header!");
		if (m_nOrphanBlockAdditions > 0)
			OSNodeCreateAlert(htiStats, CIOService::EPRIORITY::EP_INFO, ToString(m_nOrphanBlockAdditions) + " BlockAdditions before the Block of their BlockGroup, not assigned to a track.");
	}

	const int htiChecks = OSNodeCreate(hti, "Plausibility checks");
	if (m_bSegmentUnknownSize || m_nUnknownSizeClusters > 0) {
		std::string sMissing;
		if (!m_bHaveCues)
			sMissing += "Cues";
		if (!m_bHaveSeekHead)
			sMissing += (sMissing.empty() ? "" : ", ") + std::string("SeekHead");
		if (m_fDuration < 0.0)
			sMissing += (sMissing.empty() ? "" : ", ") + std::string("Duration");
		std::string s = "Live/streamed file: ";
		if (m_bSegmentUnknownSize)
			s += "Segment" + std::string(m_nUnknownSizeClusters > 0 ? " and " : "");
		if (m_nUnknownSizeClusters > 0)
			s += ToString(m_nUnknownSizeClusters) + " Clusters";
		s += " with unknown size";
		OSNodeCreateAlert(htiChecks, CIOService::EPRIORITY::EP_INFO, s + (sMissing.empty() ? std::string(".") : ", no " + sMissing + " (normal for live recordings)."));
	}
	CRCFinish(htiChecks);
	if (m_nTooDeep > 0) {
		OSNodeCreateAlert(htiChecks, CIOService::EPRIORITY::EP_ERROR, ToString(m_nTooDeep) + " master elements nested deeper than " + ToString(m_nMaxDepth) + " levels skipped!");
		m_nTooDeep = 0;
	}
	if (m_sDocType == "webm" && m_bHaveTracks) {
		size_t nBad = 0;
		std::string sExamples;
		for (const MKVTrack& t : m_vTracks) {
			const std::string& c = t.sCodecID;
			if (c == "V_VP8" || c == "V_VP9" || c == "V_AV1" || c == "A_VORBIS" || c == "A_OPUS" || c == "S_TEXT/WEBVTT" || c.compare(0, 9, "D_WEBVTT/") == 0)
				continue;
			if (nBad++ < 5)
				sExamples += std::string(sExamples.empty() ? "" : ", ") + "track " + ToString(t.nNumber) + " '" + ToStringFromMBCS(c.c_str(), c.size()) + "'";
		}
		if (nBad > 0)
			OSNodeCreateAlert(htiChecks, CIOService::EPRIORITY::EP_WARNING, ToString(nBad) + " CodecIDs not allowed in WebM: " + sExamples + "!");
		else
			OSNodeCreateValue(htiChecks, "WebM: all CodecIDs allowed.");
	}
	if (!bComplete || m_bTruncated) {
		OSNodeCreateAlert(htiChecks, CIOService::EPRIORITY::EP_INFO, "Segment not completely parsed (truncated or damaged), position and duration checks skipped.");
		return;
	}
	if (m_bPositionsCapped) {
		OSNodeCreateAlert(htiChecks, CIOService::EPRIORITY::EP_INFO, "Too many elements to record positions, position checks skipped.");
	}
	else {
		if (!m_vSeekEntries.empty()) {
			size_t nBad = 0;
			std::vector<std::string> vExamples;
			for (const auto& e : m_vSeekEntries) {
				const auto it = m_mTopLevel.find(e.second);
				if (it != m_mTopLevel.end() && it->second == e.first)
					continue;
				if (nBad++ < 5)
					vExamples.push_back("SeekID " + IDToString(e.first) + " (" + TopLevelName(e.first) + ") -> position " + ToString(e.second) + ": "
						+ (it == m_mTopLevel.end() ? std::string("no top level element starts there") : "found " + IDToString(it->second) + " (" + TopLevelName(it->second) + ")"));
			}
			if (nBad > 0) {
				const int h = OSNodeCreateAlert(htiChecks, CIOService::EPRIORITY::EP_WARNING, ToString(nBad) + " of " + ToString(m_vSeekEntries.size()) + " SeekHead entries do not point to an element with the referenced ID!");
				for (const std::string& s : vExamples)
					OSNodeCreateValue(h, s);
			}
			else
				OSNodeCreateValue(htiChecks, "SeekHead: all " + ToString(m_vSeekEntries.size()) + " entries point to the referenced elements.");
		}
		if (!m_vCuePos.empty()) {
			size_t nBad = 0;
			std::vector<std::string> vExamples;
			for (const QWORD n : m_vCuePos) {
				if (m_sClusterPos.contains(n))
					continue;
				if (nBad++ < 5) {
					const auto it = m_mTopLevel.find(n);
					vExamples.push_back("CueClusterPosition " + ToString(n) + ": " + (it == m_mTopLevel.end() ? std::string("no top level element starts there") : "found " + IDToString(it->second) + " (" + TopLevelName(it->second) + ")"));
				}
			}
			if (nBad > 0) {
				const int h = OSNodeCreateAlert(htiChecks, CIOService::EPRIORITY::EP_WARNING, ToString(nBad) + " of " + ToString(m_vCuePos.size()) + " CueClusterPositions do not point to a Cluster!");
				for (const std::string& s : vExamples)
					OSNodeCreateValue(h, s);
			}
			else
				OSNodeCreateValue(htiChecks, "Cues: all " + ToString(m_vCuePos.size()) + " CueClusterPositions point to a Cluster.");
		}
	}
	if (m_bClustersSkipped)
		OSNodeCreateAlert(htiChecks, CIOService::EPRIORITY::EP_INFO, "Fast mode: Clusters skipped, duration check skipped.");
	else if (m_fDuration >= 0.0 && !m_mStats.empty()) {
		double fLast = 0.0;
		double fLastMax = 0.0; // including an unknown duration of the last block of a track (up to one block step)
		for (const auto& e : m_mStats) {
			fLast = std::max<double>(fLast, e.second.fMaxEndNs);
			fLastMax = std::max<double>(fLastMax, e.second.fMaxEndNs + (e.second.bEndUnknown ? 1.05 * e.second.fMaxStepNs : 0.0));
		}
		const double fSegment = m_fDuration * (double)m_nTimestampScale;
		const double fTol = std::max<double>(1000000000.0, 0.01 * fSegment);
		if (fSegment < fLast - fTol || fSegment > std::max<double>(fLast, fLastMax) + fTol)
			OSNodeCreateAlert(htiChecks, CIOService::EPRIORITY::EP_WARNING, "Segment Duration " + MKVSeconds(fSegment) + " s differs from the end of the last block " + MKVSeconds(fLast) + " s!");
		else if (fSegment > fLast + fTol)
			OSNodeCreateValue(htiChecks, "Segment Duration " + MKVSeconds(fSegment) + " s matches the end of the last block " + MKVSeconds(fLast) + " s plus its unknown duration.");
		else
			OSNodeCreateValue(htiChecks, "Segment Duration " + MKVSeconds(fSegment) + " s matches the end of the last block " + MKVSeconds(fLast) + " s.");
	}
	if (!m_bClustersSkipped)
		StatTagsCheck(htiChecks);
}

// -------------------------------------------------------------------------------------------------------------------------
// CodecPrivate decoders

void CMKVParser::DecodeCodecPrivate(int hti, const std::string& sCodecID, const std::vector<BYTE>& v)
{
	const BYTE* p = v.data();
	const size_t n = v.size();
	if (n == 0)
		return;
	auto Is = [&sCodecID](const char* s) { return sCodecID == s; };
	if (m_nCurTrack != (size_t)-1 && m_vTracks[m_nCurTrack].eAudio != codec::EAudio::Unknown) // for the frame analysis
		m_vTracks[m_nCurTrack].vAudioConfig = v;
	if (const int nH26x = MKVH26xCodec(sCodecID); nH26x >= 0) { // avcC/hvcC/vvcC by the shared codec module
		codec::CH26xStream st((codec::EH26x)nH26x);
		codec::CCodecOutput out;
		st.Config(std::span<const BYTE>(p, n), &out);
		EmitCodecOutput(hti, out);
		if (m_nCurTrack != (size_t)-1) { // NAL length size and parameter sets for the frame analysis
			m_vTracks[m_nCurTrack].nNALLengthSize = st.NalLengthSize();
			m_vTracks[m_nCurTrack].vH26xConfig = v;
		}
	}
	else if (const codec::EVideo e = MKVVideoCodec(sCodecID, p, n); e != codec::EVideo::Unknown) { // AV1, VP9, MPEG-1/2/4, VC-1, WMV, ... by the shared codec module
		const size_t nSkip = Is("V_MS/VFW/FOURCC") ? 40 : 0;
		if (nSkip)
			DecodeBitmapInfoHeader(hti, p, n);
		std::unique_ptr<codec::CVideoStream> st = codec::CreateVideoStream(e);
		codec::CCodecOutput out;
		if (st && n > nSkip)
			st->Config(std::span<const BYTE>(p + nSkip, n - nSkip), &out);
		EmitCodecOutput(hti, out);
		if (m_nCurTrack != (size_t)-1) {
			m_vTracks[m_nCurTrack].eVideo = e;
			m_vTracks[m_nCurTrack].vVideoConfig.assign(p + nSkip, p + n);
		}
	}
	else if (sCodecID.compare(0, 5, "A_AAC") == 0)
		DecodeAudioSpecificConfig(hti, p, n);
	else if (Is("A_OPUS"))
		DecodeOpusHead(hti, p, n);
	else if (Is("A_VORBIS"))
		DecodeXiphHeaders(hti, p, n, false);
	else if (Is("V_THEORA") || Is("A_THEORA"))
		DecodeXiphHeaders(hti, p, n, true);
	else if (Is("A_FLAC"))
		DecodeFLAC(hti, p, n);
	else if (Is("V_MS/VFW/FOURCC"))
		DecodeBitmapInfoHeader(hti, p, n);
	else if (Is("A_MS/ACM"))
		DecodeWaveFormatEx(hti, p, n);
	else if (Is("S_TEXT/ASS") || Is("S_TEXT/SSA") || Is("S_ASS") || Is("S_SSA"))
		DecodeTextHeader(hti, p, n);
}

void CMKVParser::DecodeAudioSpecificConfig(int hti, const BYTE* p, size_t n) const
{
	codec::CCodecOutput out;
	codec::DecodeAudioSpecificConfig(std::span<const BYTE>(p, n), out);
	EmitCodecOutput(hti, out);
}

void CMKVParser::DecodeOpusHead(int hti, const BYTE* p, size_t n) const
{
	if (n < 19 || memcmp(p, "OpusHead", 8) != 0) {
		OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_ERROR, "No valid OpusHead!");
		return;
	}
	codec::CCodecOutput out;
	codec::DecodeOpusHead(std::span<const BYTE>(p, n), out);
	EmitCodecOutput(hti, out);
}
void CMKVParser::DecodeXiphHeaders(int hti, const BYTE* p, size_t n, bool bTheora) const
{
	const DWORD nPackets = (DWORD)p[0] + 1;
	size_t pos = 1;
	std::vector<size_t> v;
	size_t nSum = 0;
	for (DWORD i = 0; i + 1 < nPackets; ++i) {
		size_t nLen = 0;
		BYTE b = 0;
		do {
			if (pos >= n) {
				OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_ERROR, "Xiph lacing truncated!");
				return;
			}
			b = p[pos++];
			nLen += b;
		} while (b == 255);
		v.push_back(nLen);
		nSum += nLen;
		if (nSum > n) {
			OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_ERROR, "Xiph lace sizes exceed CodecPrivate size!");
			return;
		}
	}
	if (pos + nSum > n) {
		OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_ERROR, "Xiph lace sizes exceed CodecPrivate size!");
		return;
	}
	v.push_back(n - pos - nSum);
	std::string s;
	for (size_t i = 0; i < v.size() && i < 8; ++i)
		s += (i ? ", " : "") + ToString(v[i]);
	OSNodeCreateValue(hti, "Xiph laced headers: " + ToString(nPackets) + " packets, sizes " + s + (v.size() > 8 ? ", ..." : ""));
	if (nPackets != 3)
		OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_WARNING, "Expected 3 header packets!");
	const char* sMagic = bTheora ? "theora" : "vorbis";
	for (size_t i = 0; i < v.size() && i < 3; ++i) {
		const BYTE* q = p + pos;
		const size_t nLen = v[i];
		pos += nLen;
		if (nLen < 7 || memcmp(q + 1, sMagic, 6) != 0) {
			OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_WARNING, "Header packet #" + ToString(i) + " has no '" + ToString(sMagic) + "' signature!");
			continue;
		}
		const BYTE nType = q[0];
		if (!bTheora && nType == 1) {
			codec::CCodecOutput out;
			codec::DecodeVorbisIdent(std::span<const BYTE>(q, nLen), out);
			EmitCodecOutput(hti, out);
		}		else if (bTheora && nType == 0x80) {
			if (nLen < 42) {
				OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_ERROR, "Theora identification header truncated!");
				continue;
			}
			CBitReader br(q + 7, nLen - 7);
			const unsigned nMaj = (unsigned)br.Get(8), nMin = (unsigned)br.Get(8), nRev = (unsigned)br.Get(8);
			const unsigned nFMBW = (unsigned)br.Get(16), nFMBH = (unsigned)br.Get(16);
			const unsigned nPicW = (unsigned)br.Get(24), nPicH = (unsigned)br.Get(24), nPicX = (unsigned)br.Get(8), nPicY = (unsigned)br.Get(8);
			const DWORD nFRN = (DWORD)br.Get(32), nFRD = (DWORD)br.Get(32);
			const unsigned nPARN = (unsigned)br.Get(24), nPARD = (unsigned)br.Get(24);
			const unsigned nCS = (unsigned)br.Get(8);
			const unsigned nBitrate = (unsigned)br.Get(24);
			const unsigned nQuality = (unsigned)br.Get(6);
			const unsigned nShift = (unsigned)br.Get(5);
			const unsigned nPF = (unsigned)br.Get(2);
			static constexpr const char* s_aPF[] = { "4:2:0", "reserved", "4:2:2", "4:4:4" };
			OSNodeCreateValue(hti, "Theora identification header: version " + ToString(nMaj) + "." + ToString(nMin) + "." + ToString(nRev) + ", frame " + ToString(nFMBW * 16) + "x" + ToString(nFMBH * 16)
				+ ", picture " + ToString(nPicW) + "x" + ToString(nPicH) + " at " + ToString(nPicX) + "," + ToString(nPicY) + ", frame rate " + ToString(nFRN) + "/" + ToString(nFRD)
				+ (nFRD ? " (" + ToString((double)nFRN / nFRD) + " fps)" : std::string()) + ", pixel aspect " + ToString(nPARN) + ":" + ToString(nPARD) + ", colour space " + ToString(nCS)
				+ ", bitrate " + ToString(nBitrate) + ", quality " + ToString(nQuality) + ", keyframe granule shift " + ToString(nShift) + ", pixel format " + MKVNamed(nPF, MKV_TABLE(s_aPF)));
		}
		else if ((!bTheora && nType == 3) || (bTheora && nType == 0x81)) {
			const int h = OSNodeCreateValue(hti, "Comment header: " + ToString(nLen) + " bytes");
			DecodeVorbisComments(h, q + 7, nLen - 7);
		}
		else if ((!bTheora && nType == 5) || (bTheora && nType == 0x82))
			OSNodeCreateValue(hti, "Setup header: " + ToString(nLen) + " bytes");
		else
			OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_WARNING, "Header packet #" + ToString(i) + " has unexpected type " + ToString((unsigned)nType) + "!");
	}
}

void CMKVParser::DecodeVorbisComments(int hti, const BYTE* p, size_t n) const
{
	CFLACParser flac(io);
	flac.DecodeVorbisComment(hti, p, (DWORD)n);
}

void CMKVParser::DecodeFLAC(int hti, const BYTE* p, size_t n) const
{
	if (n < 4 || memcmp(p, "fLaC", 4) != 0) {
		OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_ERROR, "No fLaC signature!");
		return;
	}
	CFLACParser flac(io); // metadata blocks as in a FLAC file
	size_t pos = 4;
	bool bLast = false;
	while (!bLast && pos + 4 <= n) {
		bLast = (p[pos] & 0x80) != 0;
		const BYTE nType = (BYTE)(p[pos] & 0x7f);
		const size_t nLen = MKVBE24(p + pos + 1);
		pos += 4;
		if (nLen > n - pos) {
			OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_ERROR, "FLAC metadata block truncated!");
			return;
		}
		const int h = OSNodeCreateValue(hti, CFLACParser::BlockTypeName(nType) + " metadata block, " + ToString(nLen) + " bytes" + (bLast ? ", last" : ""));
		flac.DecodeMetadataBlock(h, nType, p + pos, (DWORD)nLen);
		pos += nLen;
	}
	if (pos < n)
		OSNodeCreateValue(hti, ToString(n - pos) + " trailing bytes");
}
void CMKVParser::DecodeBitmapInfoHeader(int hti, const BYTE* p, size_t n) const
{
	if (n < 40) {
		OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_ERROR, "BITMAPINFOHEADER too short!");
		return;
	}
	const DWORD nCompression = MKVLE32(p + 16);
	OSNodeCreateValue(hti, "BITMAPINFOHEADER: size " + ToString(MKVLE32(p)) + ", " + ToString((long)MKVLE32(p + 4)) + "x" + ToString((long)MKVLE32(p + 8)) + ", planes " + ToString(MKVLE16(p + 12))
		+ ", bit count " + ToString(MKVLE16(p + 14)) + ", compression " + (nCompression == 0 ? std::string("BI_RGB") : FCCToString(nCompression)) + " (0x" + ToHexString(nCompression)
		+ (codec::BitmapCompressionName(nCompression) ? ", " + std::string(codec::BitmapCompressionName(nCompression)) : std::string()) + ")"
		+ ", image size " + ToString(MKVLE32(p + 20)) + ", colours used " + ToString(MKVLE32(p + 32)));
	if (MKVLE32(p) != n && MKVLE32(p) != 40)
		OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_WARNING, "biSize " + ToString(MKVLE32(p)) + " does not match the CodecPrivate size " + ToString(n) + "!");
	if (n > 40)
		OSNodeCreateValue(hti, "Extra data: " + ToString(n - 40) + " bytes");
}

void CMKVParser::DecodeWaveFormatEx(int hti, const BYTE* p, size_t n) const
{
	if (n < 16) {
		OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_ERROR, "WAVEFORMATEX too short!");
		return;
	}
	const DWORD nTag = MKVLE16(p);
	const char* sTag = codec::WaveFormatTagName(nTag); // shared table (CodecNames.h)
	OSNodeCreateValue(hti, "WAVEFORMATEX: format tag 0x" + ToHexString((WORD)nTag) + (sTag ? std::string(" (") + sTag + ")" : std::string()) + ", channels " + ToString(MKVLE16(p + 2)) + ", "
		+ ToString(MKVLE32(p + 4)) + " Hz, " + ToString(MKVLE32(p + 8)) + " bytes/s, block align " + ToString(MKVLE16(p + 12)) + ", bits per sample " + ToString(MKVLE16(p + 14))
		+ (n >= 18 ? ", cbSize " + ToString(MKVLE16(p + 16)) : std::string()));
	if (nTag == 0xFFFE && n >= 40) {
		GUID g;
		memcpy(&g, p + 24, sizeof(g));
		OSNodeCreateValue(hti, "Extensible: valid bits " + ToString(MKVLE16(p + 18)) + ", channel mask 0x" + ToHexString(MKVLE32(p + 20)) + ", sub format " + ToString(g));
	}
	if (n >= 18 && (size_t)18 + MKVLE16(p + 16) > n)
		OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_WARNING, "cbSize exceeds the CodecPrivate size!");
}

void CMKVParser::DecodeTextHeader(int hti, const BYTE* p, size_t n) const
{
	const size_t nMax = std::min<size_t>(n, 4096);
	size_t pos = 0;
	if (nMax >= 3 && p[0] == 0xEF && p[1] == 0xBB && p[2] == 0xBF)
		pos = 3;
	DWORD nLines = 0;
	while (pos < nMax && nLines < 40) {
		size_t e = pos;
		while (e < nMax && p[e] != '\n')
			++e;
		size_t l = e;
		if (l > pos && p[l - 1] == '\r')
			--l;
		if (l > pos) {
			OSNodeCreateValue(hti, MKVUTF8(p + pos, l - pos, 256));
			++nLines;
		}
		pos = e + 1;
	}
	if (pos < n)
		OSNodeCreateValue(hti, "... (" + ToString(n) + " bytes total)");
}

void CMKVParser::DecodeDolbyVisionConfig(int hti, const BYTE* p, size_t n) const
{
	if (n < 5) {
		OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_ERROR, "Dolby Vision configuration too short!");
		return;
	}
	static constexpr const char* s_aCompat[] = { "none", "HDR10", "SDR", nullptr, "HLG" };
	const unsigned nProfile = p[2] >> 1;
	const unsigned nLevel = ((unsigned)(p[2] & 1) << 5) | (p[3] >> 3);
	OSNodeCreateValue(hti, "Dolby Vision configuration: version " + ToString((unsigned)p[0]) + "." + ToString((unsigned)p[1]) + ", profile " + ToString(nProfile) + ", level " + ToString(nLevel)
		+ ", RPU present " + ToString((unsigned)((p[3] >> 2) & 1)) + ", EL present " + ToString((unsigned)((p[3] >> 1) & 1)) + ", BL present " + ToString((unsigned)(p[3] & 1))
		+ ", BL signal compatibility ID " + MKVNamed(p[4] >> 4, MKV_TABLE(s_aCompat)));
}


// -------------------------------------------------------------------------------------------------------------------------
// Unknown sizes, nesting depth, CRC-32

struct MKVElementInfo {
	DWORD nID; // byte order as returned by GetID
	const char* sName;
	bool bMaster;
};
static const MKVElementInfo s_aMKVElements[] = {
	{ 0xa3df451a, "EBML header", true }, { 0x67805318, "Segment", true }, { 0x749b4d11, "SeekHead", true }, { 0xbb4d, "Seek", true },
	{ 0x66a94915, "Info", true }, { 0x2469, "ChapterTranslate", true }, { 0x75b6431f, "Cluster", true }, { 0x5458, "SilentTracks", true },
	{ 0xa0, "BlockGroup", true }, { 0xa175, "BlockAdditions", true }, { 0xa6, "BlockMore", true }, { 0x8e, "Slices", true },
	{ 0xe8, "TimeSlice", true }, { 0xc8, "ReferenceFrame", true }, { 0x6bae5416, "Tracks", true }, { 0xae, "TrackEntry", true },
	{ 0xe0, "Video", true }, { 0xe1, "Audio", true }, { 0xe2, "TrackOperation", true }, { 0xe3, "TrackCombinePlanes", true },
	{ 0xe4, "TrackPlane", true }, { 0xe9, "TrackJoinBlocks", true }, { 0xb055, "Colour", true }, { 0xd055, "MasteringMetadata", true },
	{ 0x7076, "Projection", true }, { 0x806d, "ContentEncodings", true }, { 0x4062, "ContentEncoding", true }, { 0x3450, "ContentCompression", true },
	{ 0x3550, "ContentEncryption", true }, { 0xe747, "ContentEncAESSettings", true }, { 0xe441, "BlockAdditionMapping", true }, { 0x2466, "TrackTranslate", true },
	{ 0x6bbb531c, "Cues", true }, { 0xbb, "CuePoint", true }, { 0xb7, "CueTrackPositions", true }, { 0xdb, "CueReference", true },
	{ 0x69a44119, "Attachments", true }, { 0xa761, "AttachedFile", true }, { 0x70a74310, "Chapters", true }, { 0xb945, "EditionEntry", true },
	{ 0xb6, "ChapterAtom", true }, { 0x8f, "ChapterTrack", true }, { 0x80, "ChapterDisplay", true }, { 0x4469, "ChapProcess", true },
	{ 0x1169, "ChapProcessCommand", true }, { 0x2045, "EditionDisplay", true }, { 0x67c35412, "Tags", true }, { 0x7373, "Tag", true },
	{ 0xc063, "Targets", true }, { 0xc867, "SimpleTag", true }, { 0x6786531b, "SignatureSlot", true }, { 0x5b7e, "SignatureElements", true },
	{ 0x7b7e, "SignatureElementList", true },
	{ 0xa3, "SimpleBlock", false }, { 0xa1, "Block", false }, { 0xe7, "Timecode", false }, { 0xec, "Void", false }, { 0xbf, "CRC-32", false },
	{ 0xaf, "EncryptedBlock", false }, { 0xa5, "BlockAdditional", false }, { 0xa2, "BlockVirtual", false } };

/*static*/ bool CMKVParser::IsMasterID(DWORD nID)
{
	for (const MKVElementInfo& e : s_aMKVElements)
		if (e.nID == nID)
			return e.bMaster;
	return false;
}

/*static*/ bool CMKVParser::IsTopLevelID(DWORD nID)
{
	return nID == 0x749b4d11 || nID == 0x66a94915 || nID == 0x75b6431f || nID == 0x6bae5416 || nID == 0x6bbb531c || nID == 0x69a44119 || nID == 0x70a74310 || nID == 0x67c35412;
}

// an unknown-size master element ends at the first element that is not a valid child of it
/*static*/ bool CMKVParser::IsValidChild(DWORD nMaster, DWORD nChild)
{
	if (nChild == 0xa3df451a || nChild == 0x67805318) // EBML header (chained segment), Segment
		return false;
	if (IsTopLevelID(nChild))
		return nMaster == 0x67805318;
	if (nMaster == 0x67805318 || nChild == 0xec || nChild == 0xbf) // Void and CRC-32 everywhere
		return true;
	if (nMaster == 0x75b6431f) // Cluster: everything up to the next top level element
		return true;
	if (nMaster == 0xa0) { // BlockGroup
		switch (nChild) {
		case 0xa1: case 0xa2: case 0xa175: case 0x9b: case 0xfa: case 0xfb: case 0xfd: case 0xa4: case 0xa275: case 0x8e: case 0xc8: case 0xaf:
			return true;
		}
		return false;
	}
	return nChild != nMaster; // other masters: a sibling with the same ID ends the element
}

/*static*/ std::string CMKVParser::ElementName(DWORD nID)
{
	for (const MKVElementInfo& e : s_aMKVElements)
		if (e.nID == nID)
			return e.sName;
	return "element " + IDToString(nID);
}

bool CMKVParser::PeekBytes(QWORD nPos, BYTE* p, DWORD n) const
{
	const QWORD nFileSize = GetReadFileSize();
	if (nPos > nFileSize || n > nFileSize - nPos)
		return false;
	if (n == 0)
		return true;
	const QWORD nCur = GetReadPos();
	if (!ReadSeek((long long)(nPos - nCur), false))
		return false;
	const bool b = ReadBytes(p, n, 0, false);
	if (!ReadSeek((long long)(nCur - GetReadPos()), false))
		return false;
	return b;
}

// Size of an unknown-size master element starting at nStart (data start), at most nMax (rest of the parent): the element ends at the
// first child element that is not valid for it (e.g. the next Cluster or another top level element) or at the end of the parent.
QWORD CMKVParser::FindUnknownSizeEnd(DWORD nID, QWORD nStart, QWORD nMax, int nDepth)
{
	const QWORD nFileSize = GetReadFileSize();
	QWORD pos = 0;
	while (nMax - pos >= 2) {
		const QWORD nAbs = nStart + pos;
		if (nAbs >= nFileSize)
			return nMax;
		BYTE b[12];
		const DWORD n = (DWORD)std::min<QWORD>(std::min<QWORD>(sizeof(b), nMax - pos), nFileSize - nAbs);
		if (!PeekBytes(nAbs, b, n))
			return nMax;
		size_t i = 0;
		DWORD nChild = 0;
		if (!MKVParseID(b, n, i, nChild))
			return nMax; // invalid data, left to the parser
		if (!IsValidChild(nID, nChild))
			return pos;
		QWORD nChildSize = 0;
		const int nLen = MKVParseVint(b, n, i, nChildSize);
		if (nLen == 0)
			return nMax;
		if (nChildSize == (((QWORD)1) << (7 * nLen)) - 1) { // unknown-size child
			if (!IsMasterID(nChild))
				return nMax;
			if (nDepth >= (int)m_nMaxDepth) { // too deep: scan the content of the child as if it were ours (bounded, no recursion)
				pos += i;
				continue;
			}
			nChildSize = FindUnknownSizeEnd(nChild, nAbs + i, nMax - pos - i, nDepth + 1);
		}
		if (nChildSize > nMax - pos - i)
			return nMax;
		pos += i + nChildSize;
	}
	return nMax;
}

bool CMKVParser::SkipTooDeep(int hti, QWORD nChunkSize)
{
	if (hti)
		OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_ERROR, "Master elements nested deeper than " + ToString(m_nMaxDepth) + " levels, content skipped!");
	++m_nTooDeep;
	return ReadSeekFwdDump(nChunkSize, hti);
}

bool CMKVParser::ReadBinaryHead(int hti, QWORD nSize, size_t nMax, std::vector<BYTE>& v)
{
	v.clear();
	const QWORD nAvail = (GetReadFileSize() > GetReadPos() ? GetReadFileSize() - GetReadPos() : 0);
	const size_t nRead = (size_t)std::min<QWORD>(std::min<QWORD>(nSize, nMax), nAvail);
	v.resize(nRead);
	if (nRead > 0 && !ReadBytes(v.data(), (DWORD)nRead, hti))
		return false;
	if (nSize > nRead) {
		if (nSize > nAvail)
			m_bTruncated = true;
		return ReadSeekFwdDump(nSize - nRead, nSize > nAvail ? hti : 0);
	}
	return true;
}

// CRC-32 element: little-endian CRC over the rest of the parent (from the end of the CRC-32 element to the end of the parent)
bool CMKVParser::ReadCRC32(int hti, QWORD nElemPos, QWORD nSize)
{
	if (nSize != 4) {
		if (hti)
			OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_ERROR, "CRC-32 element with invalid size " + ToString(nSize) + "!");
		++m_nCRCSkipped;
		return ReadSeekFwdDump(nSize, hti);
	}
	BYTE b[4];
	if (!ReadBytes(b, 4, hti))
		return false;
	const DWORD nStored = MKVLE32(b);
	const std::string sStored = "0x" + ToHexString(nStored);
	if (m_vMasters.empty()) {
		++m_nCRCSkipped;
		if (hti)
			OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_INFO, "CRC-32 " + sStored + " outside of a master element, not verified.");
		return true;
	}
	const MKVMaster& m = m_vMasters.back();
	const std::string sParent = ElementName(m.nID) + " at " + ToString(m.nElemPos);
	if (nElemPos != m.nStart) {
		++m_nCRCNotFirst;
		if (hti)
			OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_INFO, "CRC-32 " + sStored + " is not the first child element of " + sParent + ", not verified.");
		return true;
	}
	const QWORD nFrom = GetReadPos();
	if (m.bClamped) {
		++m_nCRCSkipped;
		if (hti)
			OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_INFO, "CRC-32 " + sStored + ": the size of " + sParent + " exceeds its parent or the file, not verified.");
		return true;
	}
	if (m.nEnd > GetReadFileSize() || m.nEnd < nFrom) {
		++m_nCRCSkipped;
		if (hti)
			OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_INFO, "CRC-32 " + sStored + ": " + sParent + " extends beyond the end of the file, not verified.");
		return true;
	}
	const QWORD nLen = m.nEnd - nFrom;
	if (nLen > m_nMaxCRCSize) {
		++m_nCRCSkipped;
		if (hti)
			OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_INFO, "CRC-32 " + sStored + " of " + sParent + " not verified (" + ToString(nLen) + " bytes, more than " + ToString(m_nMaxCRCSize / (1024 * 1024)) + " MB).");
		return true;
	}
	DWORD nCRC = 0xFFFFFFFF;
	std::vector<BYTE> v((size_t)std::min<QWORD>(nLen, 1024 * 1024));
	for (QWORD nDone = 0; nDone < nLen; ) {
		const DWORD n = (DWORD)std::min<QWORD>(nLen - nDone, v.size());
		if (!PeekBytes(nFrom + nDone, v.data(), n)) {
			++m_nCRCSkipped;
			if (hti)
				OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_INFO, "CRC-32 " + sStored + ": read error, not verified.");
			return true;
		}
		nCRC = codec::Crc32IeeeUpdate(nCRC, v.data(), n);
		nDone += n;
	}
	nCRC ^= 0xFFFFFFFF;
	if (nCRC == nStored) {
		++m_nCRCOk;
		if (hti)
			OSNodeCreateValue(hti, "CRC-32 " + sStored + " OK (" + ToString(nLen) + " bytes of " + sParent + ")");
	}
	else {
		++m_nCRCBad;
		if (m_vCRCBad.size() < 5)
			m_vCRCBad.push_back(sParent + ": stored " + sStored + ", computed 0x" + ToHexString(nCRC));
		if (hti)
			OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_ERROR, "CRC-32 mismatch: stored " + sStored + ", computed 0x" + ToHexString(nCRC) + " over " + ToString(nLen) + " bytes of " + sParent + "!");
	}
	return true;
}

void CMKVParser::CRCFinish(int hti)
{
	if (m_nCRCOk + m_nCRCBad + m_nCRCSkipped + m_nCRCNotFirst == 0)
		return;
	if (m_nCRCBad > 0) {
		const int h = OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_ERROR, ToString(m_nCRCBad) + " of " + ToString(m_nCRCOk + m_nCRCBad) + " verified CRC-32 elements do not match!");
		for (const std::string& s : m_vCRCBad)
			OSNodeCreateValue(h, s);
	}
	else if (m_nCRCOk > 0)
		OSNodeCreateValue(hti, "CRC-32: all " + ToString(m_nCRCOk) + " verified elements match.");
	if (m_nCRCSkipped + m_nCRCNotFirst > 0)
		OSNodeCreateValue(hti, "CRC-32: " + ToString(m_nCRCSkipped) + " not verified (invalid size, parent too large or beyond the end of the file), " + ToString(m_nCRCNotFirst) + " not the first child element.");
	m_nCRCOk = m_nCRCBad = m_nCRCSkipped = m_nCRCNotFirst = 0;
	m_vCRCBad.clear();
}

// -------------------------------------------------------------------------------------------------------------------------
// Content encodings and frame payloads

void CMKVParser::ContentEncodingEnd(int hti)
{
	QWORD nType = m_Enc.nType;
	if (m_Enc.bComp != m_Enc.bEnc) { // the sub element decides
		const QWORD n = (m_Enc.bEnc ? 1 : 0);
		if (n != nType)
			OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_WARNING, "ContentEncodingType " + ToString(nType) + " does not match the " + (m_Enc.bEnc ? "ContentEncryption" : "ContentCompression") + " element!");
		nType = n;
	}
	const bool bFrames = (m_Enc.nScope & 1) != 0;
	MKVTrack* pTrack = (m_nCurTrack != (size_t)-1 ? &m_vTracks[m_nCurTrack] : nullptr);
	std::string s;
	if (nType == 0) {
		const QWORD a = m_Enc.nCompAlgo;
		if (a == 3) {
			s = "Header stripping: " + ToString(m_Enc.vSettings.size()) + " bytes " + MKVHex(m_Enc.vSettings.data(), m_Enc.vSettings.size(), 16);
			if (m_Enc.vSettings.empty())
				OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_WARNING, "Header stripping without ContentCompSettings!");
		}
		else
			s = "Compressed frames (" + (a < 3 ? std::string(s_aMKVCompAlgo[a]) : "algorithm " + ToString(a)) + "), payload not analysed";
		if (pTrack && bFrames) {
			pTrack->bCompressed = true;
			pTrack->nCompAlgo = a;
			pTrack->vStripped = (a == 3 ? m_Enc.vSettings : std::vector<BYTE>());
		}
	}
	else if (nType == 1) {
		const bool bWebM = (m_Enc.nEncAlgo == 5 && m_Enc.nCipherMode == 1);
		s = "Encrypted frames (" + MKVNamed(m_Enc.nEncAlgo, MKV_TABLE(s_aMKVEncAlgo)) + (m_Enc.nCipherMode ? ", " + MKVNamed(m_Enc.nCipherMode, MKV_TABLE(s_aMKVCipherMode)) : std::string()) + ")"
			+ (bWebM ? ", WebM encryption layout (signal byte, IV, partitions)" : ", payload not analysed");
		if (pTrack && bFrames) {
			pTrack->bEncrypted = true;
			pTrack->nEncAlgo = m_Enc.nEncAlgo;
			pTrack->nCipherMode = m_Enc.nCipherMode;
		}
	}
	else
		s = "Unknown ContentEncodingType " + ToString(nType);
	OSNodeCreateValue(hti, s + (bFrames ? "" : " (scope does not include the frames)"));
}

// one frame of a block: WebM encryption, header stripping, subtitle text, PGS segments and frame header inspection (traced blocks)
void CMKVParser::AnalyseFrame(int hti, MKVPendingBlock& b, const MKVTrack& t, MKVTrackStats& s, const BYTE* p, size_t nAvail, QWORD nFrameSize, bool bFirst, bool bSimpleBlock, bool bKeyflag)
{
	if (t.bEncrypted) {
		if (t.nEncAlgo != 5 || t.nCipherMode != 1)
			return; // not the WebM layout
		bool bErrorCounted = false; // count each malformed frame once
		auto Error = [&](const std::string& sError) {
			if (!bErrorCounted)
				++s.nEncErrors;
			bErrorCounted = true;
			if (s.sEncError.empty())
				s.sEncError = sError + " (timecode " + ToString(b.nTimecode) + ")";
			if (hti)
				OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_ERROR, "Encrypted frame: " + sError + "!");
		};
		if (nFrameSize == 0 || nAvail == 0) {
			Error("empty frame without signal byte");
			return;
		}
		const BYTE nSignal = p[0];
		std::string sInfo = "WebM encryption: signal byte 0x" + ToHexString(nSignal);
		if (nSignal & 0xfc)
			Error("reserved bits set in the signal byte 0x" + ToHexString(nSignal));
		if (!(nSignal & 0x01)) {
			++s.nClear;
			if (nSignal & 0x02)
				Error("partitioned bit set without encrypted bit");
			if (hti)
				OSNodeCreateValue(hti, sInfo + " (clear frame)");
			p += 1; // the clear frame follows the signal byte
			nAvail -= 1;
			nFrameSize -= 1;
		}
		else {
			++s.nEncrypted;
			sInfo += (nSignal & 0x02) ? " (encrypted, partitioned)" : " (encrypted)";
			if (nFrameSize < 9 || nAvail < 9) {
				Error(nFrameSize < 9 ? "frame too short for the 8 byte IV" : "IV not read");
				return;
			}
			sInfo += ", IV " + MKVHex(p + 1, 8, 8);
			if (nSignal & 0x02) {
				++s.nPartitioned;
				if (nFrameSize < 10 || nAvail < 10) {
					Error("partition count missing");
					return;
				}
				const DWORD nPartitions = p[9];
				const QWORD nHeader = 10 + 4 * (QWORD)nPartitions;
				if (nHeader > nFrameSize) {
					Error("partition table (" + ToString(nPartitions) + " offsets) exceeds the frame size " + ToString(nFrameSize));
					return;
				}
				if (nHeader > nAvail) {
					if (hti)
						OSNodeCreateValue(hti, sInfo + ", " + ToString(nPartitions) + " partitions (offsets not read)");
					return;
				}
				const QWORD nData = nFrameSize - nHeader;
				std::string sOffsets;
				DWORD nPrev = 0;
				for (DWORD i = 0; i < nPartitions; ++i) {
					const DWORD nOffset = ((DWORD)p[10 + 4 * i] << 24) | MKVBE24(p + 11 + 4 * i);
					if (i < 8)
						sOffsets += (i ? ", " : " at ") + ToString(nOffset);
					if (nOffset > nData) {
						Error("partition offset " + ToString(nOffset) + " beyond the frame data size " + ToString(nData));
						break;
					}
					if (nOffset < nPrev) {
						Error("partition offsets not ascending (" + ToString(nPrev) + " -> " + ToString(nOffset) + ")");
						break;
					}
					nPrev = nOffset;
				}
				sInfo += ", " + ToString(nPartitions) + " partitions" + sOffsets + (nPartitions > 8 ? ", ..." : "");
			}
			if (hti)
				OSNodeCreateValue(hti, sInfo);
			return; // encrypted payload is not analysed
		}
	}
	if (t.bCompressed && t.nCompAlgo != 3)
		return; // compressed payload is not analysed
	if (!bFirst)
		return; // subtitles, PGS and the frame inspection use only the first frame of a block
	const BYTE* q = p;
	size_t n = nAvail;
	std::vector<BYTE> v;
	if (t.bCompressed && !t.vStripped.empty()) { // header stripping: analyse the stripped bytes + payload
		v.reserve(t.vStripped.size() + nAvail);
		v.assign(t.vStripped.begin(), t.vStripped.end());
		v.insert(v.end(), p, p + nAvail);
		q = v.data();
		n = v.size();
	}
	if (MKVIsTextSubtitle(t.sCodecID) && s.vSubtitles.size() < m_nMaxSubtitles) {
		b.bText = true;
		b.sText = MKVSubtitleText(t.sCodecID, q, n) + (nAvail < nFrameSize ? " (not completely read)" : "");
	}
	if (t.sCodecID == "S_HDMV/PGS" && s.sPGSFirst.empty())
		s.sPGSFirst = MKVPGSSegments(q, n) + (nAvail < nFrameSize ? " (not completely read)" : "");
	if (const int nH26x = MKVH26xCodec(t.sCodecID); nH26x >= 0) { // H.264/H.265/H.266 access unit analysis
		if (!s.pH26x) {
			s.pH26x = std::make_shared<codec::CH26xStream>((codec::EH26x)nH26x);
			if (!t.vH26xConfig.empty())
				s.pH26x->Config(t.vH26xConfig, nullptr);
			if (s.pH26x->NalLengthSize() == 0)
				s.pH26x->SetNalLengthSize(4);
			s.pH26x->SetContainerKeyName("SimpleBlock keyframe flag");
		}
		codec::CCodecOutput trace;
		std::span<const BYTE> au(q, n);
		bool bComplete = nAvail >= nFrameSize;
		std::vector<BYTE> vJoined;
		if (!bComplete && !m_vFrameTail.empty() && v.empty()) { // head and tail: the complete NAL units at the end (e.g. the Dolby Vision RPU) are analysed too
			bComplete = codec::JoinLengthPrefixed(au, std::span<const BYTE>(m_vFrameTail.data(), m_vFrameTail.size()), nFrameSize, s.pH26x->NalLengthSize(), vJoined);
			au = std::span<const BYTE>(vJoined.data(), vJoined.size());
		}
		s.pH26x->Frame(au, bSimpleBlock ? (bKeyflag ? 1 : 0) : -1, hti ? &trace : nullptr, bComplete);
		if (hti && !trace.Empty())
			OSNodeCreateValue(hti, "Frame data" + (t.bCompressed && !t.vStripped.empty() ? " (incl. " + ToString(t.vStripped.size()) + " stripped header bytes)" : std::string()) + ": "
				+ trace.Lines().front().sText);
	}
	else if (t.eVideo != codec::EVideo::Unknown) { // AV1, VP8/VP9, MPEG-1/2/4, VC-1, ... frame analysis
		if (!s.pVideo) {
			s.pVideo = codec::CreateVideoStream(t.eVideo);
			if (s.pVideo) {
				if (!t.vVideoConfig.empty())
					s.pVideo->Config(t.vVideoConfig, nullptr);
				s.pVideo->SetContainerKeyName("SimpleBlock keyframe flag");
			}
		}
		if (s.pVideo) {
			codec::CCodecOutput trace;
			const QWORD nFull = nFrameSize + (n - nAvail);
			s.pVideo->Frame(std::span<const BYTE>(q, n), bSimpleBlock ? (bKeyflag ? 1 : 0) : -1, hti ? &trace : nullptr, n < nFull ? nFull : 0,
				v.empty() ? std::span<const BYTE>(m_vFrameTail.data(), m_vFrameTail.size()) : std::span<const BYTE>());
			if (hti && !trace.Empty())
				OSNodeCreateValue(hti, "Frame data" + (t.bCompressed && !t.vStripped.empty() ? " (incl. " + ToString(t.vStripped.size()) + " stripped header bytes)" : std::string()) + ": "
					+ trace.Lines().front().sText);
		}
	}
	else if (t.eAudio != codec::EAudio::Unknown && s.nAudioRead < m_nAudioReadBudget) { // audio frame analysis
		if (!s.pAudio) {
			s.pAudio = codec::CreateAudioStream(t.eAudio);
			if (s.pAudio && !t.vAudioConfig.empty())
				s.pAudio->Config(t.vAudioConfig, nullptr);
		}
		if (s.pAudio) {
			codec::CCodecOutput trace;
			const QWORD nFull = nFrameSize + (n - nAvail);
			s.pAudio->Frame(std::span<const BYTE>(q, n), hti ? &trace : nullptr, n < nFull ? (size_t)nFull : 0);
			s.nAudioRead += n;
			if (hti && !trace.Empty()) {
				OSNodeCreateValue(hti, "Frame data" + (t.bCompressed && !t.vStripped.empty() ? " (incl. " + ToString(t.vStripped.size()) + " stripped header bytes)" : std::string()) + ": "
					+ trace.Lines().front().sText);
				return;
			}
		}
	}
	if (hti)
		InspectFrame(hti, t, q, n);
}

// frame header inspection without CodecPrivate (the NAL length size of avcC/hvcC is used if known)
void CMKVParser::InspectFrame(int hti, const MKVTrack& t, const BYTE* p, size_t n) const
// n bytes read of the frame
{
	std::string sInfo;
	if (codec::IsSyncAudio(t.eAudio) || t.eAudio == codec::EAudio::Flac) { // CodecAudio.h
		codec::AudioFrameHeader h;
		if (codec::ParseAudioFrame(t.eAudio, p, n, h, true))
			sInfo = h.sDesc;
		else
			sInfo = "no " + std::string(codec::AudioName(t.eAudio)) + " sync at the frame start (" + MKVHex(p, n, 4) + ")";
	}	else if (t.eAudio == codec::EAudio::Opus) {
		if (n >= 1) {
			const unsigned nConfig = p[0] >> 3;
			sInfo = "Opus TOC: config " + ToString(nConfig) + (nConfig < 12 ? " (SILK)" : nConfig < 16 ? " (hybrid)" : " (CELT)") + ((p[0] & 4) ? ", stereo" : ", mono")
				+ ", frame count code " + ToString((unsigned)(p[0] & 3));
		}
	}
	if (sInfo.empty())
		return;
	const std::string sStrip = (t.bCompressed && !t.vStripped.empty() ? " (incl. " + ToString(t.vStripped.size()) + " stripped header bytes)" : std::string());
	OSNodeCreateValue(hti, "Frame data" + sStrip + ": " + sInfo);
}

// -------------------------------------------------------------------------------------------------------------------------
// Tags and attachments

void CMKVParser::TargetsEnd(int hti) const
{
	const char* sList = MKVTargetTypes(m_nTargetTypeValue);
	if (!sList)
		OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_INFO, "TargetTypeValue " + ToString(m_nTargetTypeValue) + " is not an official value (70, 60, 50, 40, 30, 20, 10).");
	if (m_sTargetType.empty())
		return;
	const std::string s = MKVUpper(MKVAscii(m_sTargetType));
	if (MKVWordIn(sList, s)) {
		OSNodeCreateValue(hti, "TargetType " + m_sTargetType + " matches TargetTypeValue " + ToString(m_nTargetTypeValue) + (m_bTargetTypeValue ? "" : " (default)"));
		return;
	}
	for (QWORD n = 10; n <= 70; n += 10) {
		if (MKVWordIn(MKVTargetTypes(n), s)) {
			OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_WARNING, "TargetType " + m_sTargetType + " belongs to TargetTypeValue " + ToString(n) + ", but TargetTypeValue is " + ToString(m_nTargetTypeValue)
				+ (m_bTargetTypeValue ? "" : " (default)") + "!");
			return;
		}
	}
	OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_INFO, "TargetType " + m_sTargetType + " is not an official target type name.");
}

void CMKVParser::SimpleTagEnd()
{
	if (m_nSimpleTagDepth != 1 || m_vTagTrackUIDs.empty())
		return;
	const std::string sName = MKVAscii(m_sSimpleTagName);
	if (sName != "BPS" && sName != "DURATION" && sName != "NUMBER_OF_FRAMES" && sName != "NUMBER_OF_BYTES")
		return;
	for (const QWORD nUID : m_vTagTrackUIDs) {
		if (m_mStatTags.size() >= 256 && !m_mStatTags.contains(nUID))
			break;
		MKVStatTags& t = m_mStatTags[nUID];
		(sName == "BPS" ? t.sBPS : sName == "DURATION" ? t.sDuration : sName == "NUMBER_OF_FRAMES" ? t.sFrames : t.sBytes) = m_sSimpleTagString;
	}
}

void CMKVParser::TagsEnd(int hti)
{
	if (m_nUnofficialTags > 0)
		OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_INFO, ToString(m_nUnofficialTags) + " SimpleTag names are not official Matroska tag names: " + m_sUnofficialTags + (m_nUnofficialTags > m_nUnofficialNames ? ", ..." : ""));
	m_nUnofficialTags = 0;
	m_nUnofficialNames = 0;
	m_sUnofficialTags.clear();
}

void CMKVParser::AttachedFileEnd(int hti) const
{
	if (!m_sAttKind.empty() && !m_sAttMime.empty() && !MKVMimeMatches(m_sAttKind, m_sAttMime))
		OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_INFO, "FileMimeType " + ToStringFromMBCS(m_sAttMime.c_str(), m_sAttMime.size()) + " does not match the file data (" + m_sAttFormat + ").");
	const std::string sName = MKVLower(MKVAscii(m_sAttName));
	const size_t nDot = sName.rfind('.');
	const std::string sBase = sName.substr(0, nDot);
	const std::string sExt = (nDot == std::string::npos ? std::string() : sName.substr(nDot + 1));
	if (sBase != "cover" && sBase != "small_cover" && sBase != "cover_land" && sBase != "small_cover_land")
		return;
	const bool bLand = sBase.find("land") != std::string::npos;
	const bool bSmall = sBase.compare(0, 6, "small_") == 0;
	OSNodeCreateValue(hti, "Cover art (Matroska attachment convention): " + std::string(bSmall ? "small, " : "") + (bLand ? "landscape" : "portrait"));
	if (sExt != "jpg" && sExt != "jpeg" && sExt != "png")
		OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_INFO, "Cover art should be a JPEG (.jpg) or PNG (.png) file.");
	else if (!m_sAttKind.empty() && ((sExt == "png") != (m_sAttKind == "png") || (sExt != "png" && m_sAttKind != "jpeg")))
		OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_INFO, "File name extension does not match the file data (" + m_sAttFormat + ").");
	if (m_nAttWidth && m_nAttHeight && ((bLand && m_nAttWidth < m_nAttHeight) || (!bLand && m_nAttWidth > m_nAttHeight)))
		OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_INFO, "Cover art orientation (" + ToString(m_nAttWidth) + "x" + ToString(m_nAttHeight) + ") does not match the name.");
}

// mkvmerge statistics tags (per track via TagTrackUID) compared with the block scan
void CMKVParser::StatTagsCheck(int hti)
{
	for (const auto& e : m_mStatTags) {
		const MKVTrack* pTrack = nullptr;
		for (const MKVTrack& t : m_vTracks)
			if (t.nUID == e.first)
				pTrack = &t;
		if (!pTrack) {
			OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_INFO, "Statistics tags for TagTrackUID " + ToString(e.first) + ": no track with this TrackUID.");
			continue;
		}
		const auto it = m_mStats.find(pTrack->nNumber);
		const MKVTrackStats s = (it != m_mStats.end() ? it->second : MKVTrackStats());
		const MKVStatTags& tags = e.second;
		const double fDur = (s.bHaveTC ? s.fMaxEndNs - (double)s.nMinTC * (double)m_nTimestampScale : 0.0);
		const bool bCompressed = pTrack->bCompressed && pTrack->nCompAlgo != 3; // mkvmerge counts the uncompressed frame sizes
		std::vector<std::string> vBad;
		std::string sOk;
		QWORD n = 0;
		if (!tags.sFrames.empty()) {
			if (!MKVParseUInt(MKVAscii(tags.sFrames), n))
				vBad.push_back("NUMBER_OF_FRAMES '" + tags.sFrames + "' is not a number");
			else if (n != s.nFrames && n != s.nBlocks)
				vBad.push_back("NUMBER_OF_FRAMES " + ToString(n) + ", measured " + ToString(s.nFrames));
			else
				sOk += " NUMBER_OF_FRAMES";
		}
		if (!tags.sBytes.empty() && !bCompressed) {
			const QWORD nStripped = s.nBytes + s.nFrames * pTrack->vStripped.size();
			auto Near = [](QWORD a, QWORD b) { const QWORD d = (a > b ? a - b : b - a); return d <= std::max<QWORD>(16, b / 100); };
			if (!MKVParseUInt(MKVAscii(tags.sBytes), n))
				vBad.push_back("NUMBER_OF_BYTES '" + tags.sBytes + "' is not a number");
			else if (!Near(n, s.nBytes) && !Near(n, nStripped))
				vBad.push_back("NUMBER_OF_BYTES " + ToString(n) + ", measured " + ToString(s.nBytes));
			else
				sOk += " NUMBER_OF_BYTES";
		}
		if (!tags.sDuration.empty()) {
			double f = 0.0;
			// mkvmerge: duration from the first timestamp, FFmpeg: end time of the track; an unknown duration of the last block may be up to one block step
			const double fExtra = (s.bEndUnknown ? 1.05 * s.fMaxStepNs : 0.0);
			auto NearDur = [fExtra](double fTag, double fMeasured) { const double fTol = std::max<double>(1000000000.0, 0.02 * fMeasured); return fTag >= fMeasured - fTol && fTag <= fMeasured + fExtra + fTol; };
			if (!MKVParseDuration(MKVAscii(tags.sDuration), f))
				vBad.push_back("DURATION '" + tags.sDuration + "' has an invalid format");
			else if (!NearDur(f, fDur) && !(s.bHaveTC && NearDur(f, s.fMaxEndNs)))
				vBad.push_back("DURATION " + tags.sDuration + ", measured " + MKVTime(fDur) + (s.bHaveTC && s.nMinTC != 0 ? " (end " + MKVTime(s.fMaxEndNs) + ")" : std::string())
					+ (s.bEndUnknown ? ", duration of the last block unknown" : ""));
			else
				sOk += " DURATION";
		}
		if (bCompressed && (!tags.sBytes.empty() || !tags.sBPS.empty()))
			OSNodeCreateValue(hti, "Statistics tags of track " + ToString(pTrack->nNumber) + ": NUMBER_OF_BYTES and BPS not verified, they count the uncompressed frame sizes (ContentCompression).");
		if (!tags.sBPS.empty() && fDur >= 1000000000.0 && !bCompressed) {
			const double fBPS = (double)s.nBytes * 8.0 * 1000000000.0 / fDur;
			if (!MKVParseUInt(MKVAscii(tags.sBPS), n))
				vBad.push_back("BPS '" + tags.sBPS + "' is not a number");
			else if (fabs((double)n - fBPS) > std::max<double>(1000.0, 0.05 * fBPS))
				vBad.push_back("BPS " + ToString(n) + ", measured " + ToString((QWORD)(fBPS + 0.5)));
			else
				sOk += " BPS";
		}
		if (!vBad.empty()) {
			const int h = OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_WARNING, "Statistics tags of track " + ToString(pTrack->nNumber) + " do not match the measured values!");
			for (const std::string& x : vBad)
				OSNodeCreateValue(h, x);
		}
		if (!sOk.empty())
			OSNodeCreateValue(hti, "Statistics tags of track " + ToString(pTrack->nNumber) + " match the measured values:" + sOk);
	}
}

CMKVParser::CMKVParser( CIOService& ioservice ) : CParser( ioservice )
{
//	SetParams( false, true );
}

bool CMKVParser::ReadFile(int hti )
{ 
	m_bTruncated = false;
	m_bEOFReported = false;
	m_sDocType.clear();
	m_vMasters.clear();
	m_nTooDeep = 0;
	m_nCRCOk = m_nCRCBad = m_nCRCSkipped = m_nCRCNotFirst = 0;
	m_vCRCBad.clear();
	if ( ReadChunk( hti, GetReadFileSize()) )
		m_sSummary = (m_sDocType == "webm" ? "This is a WebM Media file." : "This is a Matroska Media file."); 
	else
		m_sSummary = "This might not be a valid Matroska Media file.";
	return true; // all done
}

// TODO Positionen kontrollieren, ChunkSize Modus Parent gibt vor oder wie Subelemente...
// TODO Level prüfen

bool CMKVParser::ReadChunk(int hti, QWORD nParentSize)
{
int htitmp;
	// TODO der master-Header kann mehrfach in einem File vorkommen (wenn konkateniert wurde)
	while (nParentSize >= 6) {
		DWORD nID;
		QWORD nSize;
		WORD nLength = 0;
		if (!GetIDSizeChecked(hti, nID, nSize, nLength, nParentSize))
			return false;
		const QWORD nElemPos = GetReadPos() - nLength;
		switch (nID)
		{
		case 0xa3df451a: // Header
			htitmp = OSNodeCreate(hti, nElemPos, "EBMLHeader", ToHexString(nID), nSize);
			if (!ReadEBMLHeader(htitmp, nSize))
				return false;
			break;
		case 0x67805318: { // Segment
			const bool bUnknown = m_bLastUnknownSize;
			htitmp = OSNodeCreate(hti, nElemPos, bUnknown ? "EBMLSegment (unknown size)" : "EBMLSegment", ToHexString(nID), nSize);
			const QWORD nStart = GetReadPos();
			if (!ReadEBMLSegment(htitmp, nSize, bUnknown))
				return false;
			const QWORD nUsed = GetReadPos() - nStart;
			if (bUnknown && nUsed < nSize) // the unknown-size Segment ended before the end of the parent (chained segment)
				nParentSize += nSize - nUsed;
			break; }
		default: // unknown
			htitmp = OSNodeCreate(hti, nElemPos, "EBML master header Chunk", ToHexString(nID), nSize);
			OSNodeCreateAlert(htitmp, CIOService::EPRIORITY::EP_ERROR, "Unexpected Token!");
			if (!ReadSeekFwdDump(nSize, htitmp))
				return false;
			break;
		}
	}
	if ( nParentSize > 0 ) {
		hti = OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Chunk Size mismatch!" );
		if ( !Settings.bForceChunkSize && !ReadSeekFwdDump( nParentSize, hti ) )
			return false;
	}
	return true;
}

bool CMKVParser::ReadEBMLHeader(int hti, QWORD nChunkSize)
{
	CMasterScope scope(*this, nChunkSize);
	if (scope.TooDeep())
		return SkipTooDeep(hti, nChunkSize);
	while (nChunkSize >= 2) { // smallest element: 1 byte ID + 1 byte size
		DWORD nID;
		QWORD nSize;
		WORD nLength = 0;
		QWORD n;
		if (!GetIDSizeChecked(hti, nID, nSize, nLength, nChunkSize))
			return false;
		const QWORD nElemPos = GetReadPos() - nLength;
		switch (nID)
		{
		case 0x8642: // EBMLVersion, 1
			n = GetInt(hti, nSize);
			if (n != 1)
				OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_WARNING, "Unexpected EBMLVersion " + ToString(n) + " (expected 1)!");
			OSNodeCreate(hti, nElemPos, "EBMLVersion " + ToString(n), ToHexString((WORD) nID), nSize);
			break;
		case 0xF742: // EBMLREADVERSION, 1
			n = GetInt(hti, nSize);
			if (n != 1)
				OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_WARNING, "Unsupported EBMLReadVersion " + ToString(n) + " (expected 1)!");
			OSNodeCreate(hti, nElemPos, "EBMLREADVERSION " + ToString(n), ToHexString((WORD) nID), nSize);
			break;
		case 0xF242: // EBMLMAXIDLENGTH, 4
			n = GetInt(hti, nSize);
			if (n > 4)
				OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_WARNING, "EBMLMaxIDLength " + ToString(n) + " > 4 is not supported by this parser!");
			OSNodeCreate(hti, nElemPos, "EBMLMAXIDLENGTH " + ToString(n), ToHexString((WORD) nID), nSize);
			break;
		case 0xF342: // EBMLMAXSIZELENGTH, 8
			n = GetInt(hti, nSize);
			if (n > 8)
				OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_WARNING, "EBMLMaxSizeLength " + ToString(n) + " > 8 is not supported by this parser!");
			OSNodeCreate(hti, nElemPos, "EBMLMAXSIZELENGTH " + ToString(n), ToHexString((WORD) nID), nSize);
			break;
		case 0x8242: { // DOCTYPE (matroska)
			BYTE buff[12] = {};
			DWORD nRead = (DWORD)std::min<QWORD>(nSize, sizeof(buff) - 1);
			if (nRead > 0 && !ReadBytes(buff, nRead, hti))
				return false;
			if (nSize > nRead && !ReadSeekFwdDump(nSize - nRead, hti))
				return false;
			OSNodeCreate(hti, nElemPos, "DOCTYPE " + ToStringFromMBCS((const char*) buff, nRead), ToHexString((WORD) nID), nSize); // TODO UTF-8?
			m_sDocType.assign((const char*)buff, strnlen((const char*)buff, nRead));
			break; }
		case 0x8742: // DOCTYPEVERSION, 1
			n = GetInt(hti, nSize);
			if (n > 4)
				OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_WARNING, "Unknown DocTypeVersion " + ToString(n) + "!");
			OSNodeCreate(hti, nElemPos, "DOCTYPEVERSION " + ToString(n), ToHexString((WORD) nID), nSize);
			break;
		case 0x8542: // DOCTYPEREADVERSION, 1
			n = GetInt(hti, nSize);
			if (n > 4)
				OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_WARNING, "Unsupported DocTypeReadVersion " + ToString(n) + "!");
			OSNodeCreate(hti, nElemPos, "DOCTYPEREADVERSION " + ToString(n), ToHexString((WORD) nID), nSize);
			break;
		default: // unknown
			if (!ReadEBMLCommon(hti, nID, nLength, nSize))
				return false;
			break;
		}
	}
	if (nChunkSize > 0) {
		int htitmp = OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_ERROR, "Chunk Size mismatch!");
		if (!Settings.bForceChunkSize && !ReadSeekFwdDump(nChunkSize, htitmp))
			return false;
	}
	return true;
}

bool CMKVParser::ReadEBMLSegment(int hti, QWORD nChunkSize, bool bUnknownSize)
{
	// per segment state for statistics and plausibility checks
	m_nSegmentDataStart = GetReadPos();
	m_nTimestampScale = 1000000;
	m_fDuration = -1.0;
	m_bClustersSkipped = false;
	m_bPositionsCapped = false;
	m_bHaveTracks = false;
	m_vTracks.clear();
	m_nCurTrack = (size_t)-1;
	m_mStats.clear();
	m_nUnknownTrackBlocks = 0;
	m_nInvalidBlocks = 0;
	m_nClusterTimecode = 0;
	m_PendingBlock = MKVPendingBlock();
	m_bInBlockGroup = false;
	m_sClusterPos.clear();
	m_mTopLevel.clear();
	m_vSeekEntries.clear();
	m_vCuePos.clear();
	m_bSegmentUnknownSize = bUnknownSize;
	m_nUnknownSizeClusters = 0;
	m_bHaveSeekHead = false;
	m_bHaveCues = false;
	m_mStatTags.clear();
	m_nOrphanBlockAdditions = 0;
	m_nUnofficialTags = 0;
	m_nUnofficialNames = 0;
	m_sUnofficialTags.clear();
	const bool b = ReadEBMLSegmentElements(hti, nChunkSize, bUnknownSize);
	if (!b)
		m_bTruncated = true;
	else if (bUnknownSize)
		OSNodeCreateValue(hti, "Segment with unknown size ends at " + ToString(GetReadPos()));
	SegmentFinish(hti, b);
	return b;
}

bool CMKVParser::ReadEBMLSegmentElements(int hti, QWORD nChunkSize, bool bUnknownSize)
{
	CMasterScope scope(*this, nChunkSize);
	if (scope.TooDeep())
		return SkipTooDeep(hti, nChunkSize);
	int htitmp;
	DWORD nCount = 0;

	while (nChunkSize >= 2) { // smallest element: 1 byte ID + 1 byte size
		if (bUnknownSize) { // an unknown-size Segment ends at the EBML header of a chained segment
			const QWORD nPos = GetReadPos();
			const DWORD n = (DWORD)std::min<QWORD>(std::min<QWORD>(4, nChunkSize), GetReadFileSize() > nPos ? GetReadFileSize() - nPos : 0);
			BYTE b[4] = {};
			size_t i = 0;
			DWORD nNext = 0;
			if (PeekBytes(nPos, b, n) && MKVParseID(b, n, i, nNext) && (nNext == 0xa3df451a || nNext == 0x67805318))
				return true;
		}
		DWORD nID;
		QWORD nSize;
		WORD nLength = 0;
		if (!GetIDSizeChecked(hti, nID, nSize, nLength, nChunkSize))
			return false;
		const QWORD nElemPos = GetReadPos() - nLength;
		if (m_mTopLevel.size() < m_nMaxPositions)
			m_mTopLevel[nElemPos - m_nSegmentDataStart] = nID;
		else
			m_bPositionsCapped = true;
		switch (nID) // Hier sind alle IDs 4-stellig
		{
		case 0x749b4d11: // SeekHead
			m_bHaveSeekHead = true;
			//ASSERT(nSize == 35);
			htitmp = OSNodeCreate(hti, nElemPos, "SeekHead", ToHexString(nID), nSize);
			if (!ReadEBMLSeek(htitmp, nSize))
				return false;
			break;
		case 0x66A94915: // Segment Info
			htitmp = OSNodeCreate(hti, nElemPos, "Segment Info", ToHexString(nID), nSize);
			if (!ReadEBMLSegmentInfo(htitmp, nSize))
				return false;
			break;
		case 0x75B6431F: // Cluster
			if (m_sClusterPos.size() < m_nMaxPositions)
				m_sClusterPos.insert(nElemPos - m_nSegmentDataStart);
			else
				m_bPositionsCapped = true;
			m_nClusterTimecode = 0;
			if (nCount > Settings.nTraceMoviEntries && nCount > 25 && nChunkSize >= 6) { // TODO das funktioniert hier nicht den letzten Cluster anzuzeigen, da danach ja noch andere Chunks kommen, man müsste entweder zurückspulen oder vorspulen und schauen was als nächstes kommt...
				nCount++;
				if (Settings.nFastmodeCount > 0 && nCount > Settings.nFastmodeCount) { // fast mode: skip without statistics
					m_bClustersSkipped = true;
					if (!ReadSeekFwdDump(nSize))
						return false;
					break;
				}
				if (!ScanSilent(nSize, 0)) // not traced, statistics only
					return false;
				break;
			}
			htitmp = OSNodeCreate(hti, nElemPos, "Cluster #" + ToString(nCount++) + (m_bLastUnknownSize ? " (unknown size, ends at " + ToString(m_nLastUnknownEnd) + ")" : std::string()), ToHexString(nID), nSize);
			if (!ReadEBMLCluster(htitmp, nSize))
				return false;
			break;
		case 0x6BAE5416: // Tracks
			htitmp = OSNodeCreate(hti, nElemPos, "Tracks", ToHexString(nID), nSize);
			if (!ReadEBMLTracks(htitmp, nSize))
				return false;
			break;
		case 0x6Bbb531C: // Cues
			m_bHaveCues = true;
			htitmp = OSNodeCreate(hti, nElemPos, "Cues", ToHexString(nID), nSize);
			if (!ReadEBMLCues(htitmp, nSize))
				return false;
			break;
		case 0x69a44119: // Attachments
			htitmp = OSNodeCreate(hti, nElemPos, "Attachments", ToHexString(nID), nSize);
			if (!ReadEBMLAttachments(htitmp, nSize))
				return false;
			break;
		case 0x70a74310: // Chapters
			htitmp = OSNodeCreate(hti, nElemPos, "Chapters", ToHexString(nID), nSize);
			if (!ReadEBMLChapters(htitmp, nSize))
				return false;
			break;
		case 0x67c35412: // Tags
			htitmp = OSNodeCreate(hti, nElemPos, "Tags", ToHexString(nID), nSize);
			if (!ReadEBMLTags(htitmp, nSize))
				return false;
			TagsEnd(htitmp);
			break;
		default: // unknown
			if (!ReadEBMLCommon(hti, nID, nLength, nSize))
				return false;
			break;
		}
	}
	if (nChunkSize > 0) {
		htitmp = OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_ERROR, "Chunk Size mismatch!");
		if (!Settings.bForceChunkSize && !ReadSeekFwdDump(nChunkSize, htitmp))
			return false;
	}
	return true;
}
bool CMKVParser::ReadEBMLSeek(int hti, QWORD nChunkSize)
{
	CMasterScope scope(*this, nChunkSize);
	if (scope.TooDeep())
		return SkipTooDeep(hti, nChunkSize);
	int htitmp;
	while (nChunkSize >= 2) { // smallest element: 1 byte ID + 1 byte size
		DWORD nID;
		QWORD nSize;
		WORD nLength = 0;
		if (!GetIDSizeChecked(hti, nID, nSize, nLength, nChunkSize))
			return false;
		const QWORD nElemPos = GetReadPos() - nLength;
		switch (nID)
		{
		case 0xbb4D: // Seek (Master)
			htitmp = OSNodeCreate(hti, nElemPos, "Seek", ToHexString((WORD) nID), nSize);
			m_bSeekID = m_bSeekPos = false;
			if (!ReadEBMLSeek(htitmp, nSize))
				return false;
			if (m_bSeekID && m_bSeekPos) {
				if (m_vSeekEntries.size() < m_nMaxPositions)
					m_vSeekEntries.emplace_back(m_nSeekID, m_nSeekPos);
				else
					m_bPositionsCapped = true;
			}
			m_bSeekID = m_bSeekPos = false;
			break;

		case 0xAB53: { // SeekID
			const QWORD nPos = GetReadPos() - nLength;
			if (nSize >= 1 && nSize <= 4) {
				BYTE b[4] = {};
				if (!ReadBytes(b, (DWORD)nSize, hti))
					return false;
				DWORD nSeekID = 0;
				memcpy(&nSeekID, b, (size_t)nSize); // same byte order as nID
				m_nSeekID = nSeekID;
				m_bSeekID = true;
				htitmp = OSNodeCreate(hti, nPos, "SeekID " + IDToString(nSeekID) + " (" + TopLevelName(nSeekID) + ")", ToHexString((WORD) nID), nSize);
			}
			else {
				htitmp = OSNodeCreate(hti, nPos, "SeekID", ToHexString((WORD) nID), nSize);
				OSNodeCreateAlert(htitmp, CIOService::EPRIORITY::EP_ERROR, "Invalid SeekID size!");
				if (!ReadSeekFwdDump(nSize, htitmp))
					return false;
			}
			break; }
		case 0xAC53: { // SeekPosition
			const QWORD nPos = GetReadPos() - nLength;
			m_nSeekPos = GetInt(hti, nSize);
			m_bSeekPos = true;
			htitmp = OSNodeCreate(hti, nPos, "SeekPosition " + ToString(m_nSeekPos), ToHexString((WORD) nID), nSize);
			break; }
		default: // unknown
			if (!ReadEBMLCommon(hti, nID, nLength, nSize))
				return false;
			break;
		}
	}
	if (nChunkSize > 0) {
		htitmp = OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_ERROR, "Chunk Size mismatch!");
		if (!Settings.bForceChunkSize && !ReadSeekFwdDump(nChunkSize, htitmp))
			return false;
	}
	return true;
}
bool CMKVParser::ReadEBMLSegmentInfo(int hti, QWORD nChunkSize)
{
	CMasterScope scope(*this, nChunkSize);
	if (scope.TooDeep())
		return SkipTooDeep(hti, nChunkSize);
	int htitmp;
	while (nChunkSize >= 2) { // smallest element: 1 byte ID + 1 byte size
		DWORD nID;
		QWORD nSize;
		WORD nLength = 0;
		if (!GetIDSizeChecked(hti, nID, nSize, nLength, nChunkSize))
			return false;
		const QWORD nElemPos = GetReadPos() - nLength;
		switch (nID)
		{
		case 0xa473: // SegmentUID
			htitmp = OSNodeCreate(hti, nElemPos, "SegmentUID", ToHexString((WORD) nID), nSize);
			if (!ReadSeekFwdDump(nSize, htitmp))
				return false;
			break;
		case 0x8473: { // SegmentFilename
			std::string sValue;
			if (!ReadUTF8String(hti, nSize, sValue))
				return false;
			htitmp = OSNodeCreate(hti, nElemPos, "SegmentFilename: " + sValue, ToHexString((WORD)nID), nSize);
			break; }
		case 0x23b93c: // PrevUID
			htitmp = OSNodeCreate(hti, nElemPos, "PrevUID", ToHexString(nID), nSize);
			if (!ReadSeekFwdDump(nSize, htitmp))
				return false;
			break;
		case 0xab833c: { // PrevFilename
			std::string sValue;
			if (!ReadUTF8String(hti, nSize, sValue))
				return false;
			htitmp = OSNodeCreate(hti, nElemPos, "PrevFilename: " + sValue, ToHexString(nID), nSize); // TODO UTF-8
			break; }
		case 0x23b93e: // NextUID
			htitmp = OSNodeCreate(hti, nElemPos, "NextUID", ToHexString(nID), nSize);
			if (!ReadSeekFwdDump(nSize, htitmp))
				return false;
			break;
		case 0xbb833e: { // NextFilename
			std::string sValue;
			if (!ReadUTF8String(hti, nSize, sValue))
				return false;
			htitmp = OSNodeCreate(hti, nElemPos, "NextFilename: " + sValue, ToHexString(nID), nSize); // TODO UTF-8
			break; }
		case 0x4444: // SegmentFamily
			htitmp = OSNodeCreate(hti, nElemPos, "SegmentFamily", ToHexString((WORD) nID), nSize);
			if (!ReadSeekFwdDump(nSize, htitmp))
				return false;
			break;
		case 0x2469: // ChapterTranslate (Master)
			htitmp = OSNodeCreate(hti, nElemPos, "ChapterTranslate", ToHexString((WORD) nID), nSize);
			if (!ReadEBMLSegmentInfo(htitmp, nSize))
				return false;
			break;
		case 0xfc69: // ChapterTranslateEditionUID
			htitmp = OSNodeCreate(hti, nElemPos, "ChapterTranslateEditionUID " + ToString(GetInt(hti, nSize)), ToHexString((WORD) nID), nSize);
			break;
		case 0xbf69: // ChapterTranslateCodec
			htitmp = OSNodeCreate(hti, nElemPos, "ChapterTranslateCodec " + ToString(GetInt(hti, nSize)), ToHexString((WORD) nID), nSize);
			break;
		case 0xa569: // ChapterTranslateID
			htitmp = OSNodeCreate(hti, nElemPos, "ChapterTranslateID", ToHexString((WORD) nID), nSize);
			if (!ReadSeekFwdDump(nSize, htitmp))
				return false;
			break;
		case 0xb1d72a: { // TimecodeScale
			const QWORD nPos = GetReadPos() - nLength;
			const QWORD n = GetInt(hti, nSize);
			htitmp = OSNodeCreate(hti, nPos, "TimecodeScale " + ToString(n), ToHexString(nID), nSize); // in nanoseconds
			if (n == 0)
				OSNodeCreateAlert(htitmp, CIOService::EPRIORITY::EP_ERROR, "TimecodeScale 0 is invalid!");
			else
				m_nTimestampScale = n;
			break; }
		case 0x8944: { // Duration
			const QWORD nPos = GetReadPos() - nLength;
			double f = 0.0;
			if (!GetFloat(hti, nSize, f))
				return false;
			if (MKVIsNaN(f))
				htitmp = OSNodeCreate(hti, nPos, "Duration (invalid)", ToHexString((WORD) nID), nSize);
			else {
				m_fDuration = f;
				htitmp = OSNodeCreate(hti, nPos, "Duration " + ToString(f) + " (" + MKVSeconds(f * (double)m_nTimestampScale) + " s with TimecodeScale " + ToString(m_nTimestampScale) + ")", ToHexString((WORD) nID), nSize);
				if (f < 0.0)
					OSNodeCreateAlert(htitmp, CIOService::EPRIORITY::EP_ERROR, "Negative Duration!");
			}
			break; }
		case 0x6144: // DateUTC
			htitmp = OSNodeCreate(hti, nElemPos, "DateUTC", ToHexString((WORD) nID), nSize); // TODO Date
			if (!ReadSeekFwdDump(nSize, htitmp))
				return false;
			break;
		case 0xa97b: { // Title
			std::string sValue;
			if (!ReadUTF8String(hti, nSize, sValue))
				return false;
			htitmp = OSNodeCreate(hti, nElemPos, "Title: " + sValue, ToHexString((WORD)nID), nSize); 
			break; }
		case 0x804d: { // MuxingApp
			std::string sValue;
			if (!ReadUTF8String(hti, nSize, sValue))
				return false;
			htitmp = OSNodeCreate(hti, nElemPos, "MuxingApp: " + sValue, ToHexString((WORD)nID), nSize); 
			break; }
		case 0x4157: { // WritingApp
			std::string sValue;
			if (!ReadUTF8String(hti, nSize, sValue))
				return false;
			htitmp = OSNodeCreate(hti, nElemPos, "WritingApp: " + sValue, ToHexString((WORD)nID), nSize); 
			break; }
		default: // unknown
			if (!ReadEBMLCommon(hti, nID, nLength, nSize))
				return false;
			break;
		}
	}
	if (nChunkSize > 0) {
		htitmp = OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_ERROR, "Chunk Size mismatch!");
		if (!Settings.bForceChunkSize && !ReadSeekFwdDump(nChunkSize, htitmp))
			return false;
	}
	return true;
}
bool CMKVParser::ReadEBMLTracks(int hti, QWORD nChunkSize)
{
	CMasterScope scope(*this, nChunkSize);
	if (scope.TooDeep())
		return SkipTooDeep(hti, nChunkSize);
	int htitmp;
	while (nChunkSize >= 2) { // smallest element: 1 byte ID + 1 byte size
		DWORD nID;
		QWORD nSize;
		WORD nLength = 0;
		if (!GetIDSizeChecked(hti, nID, nSize, nLength, nChunkSize))
			return false;
		const QWORD nElemPos = GetReadPos() - nLength;
		switch (nID)
		{
		case 0xae: { // TrackEntry (Master)
			htitmp = OSNodeCreate(hti, nElemPos, "TrackEntry", ToHexString((BYTE) nID), nSize);
			const size_t nPrevTrack = m_nCurTrack;
			m_bHaveTracks = true;
			if (m_vTracks.size() < 4096) {
				m_vTracks.emplace_back();
				m_nCurTrack = m_vTracks.size() - 1;
			}
			else
				m_nCurTrack = (size_t)-1;
			const bool b = ReadEBMLTracks(htitmp, nSize);
			if (m_nCurTrack != (size_t)-1 && m_vTracks[m_nCurTrack].bPendingPrivate) {
				MKVTrack& t = m_vTracks[m_nCurTrack];
				const int h = OSNodeCreateValue(htitmp, "CodecPrivate (decoded at end of TrackEntry, CodecID " + ToStringFromMBCS(t.sCodecID.c_str(), t.sCodecID.size()) + ")");
				DecodeCodecPrivate(h, t.sCodecID, t.vPendingPrivate);
				t.vPendingPrivate.clear();
				t.vPendingPrivate.shrink_to_fit();
				t.bPendingPrivate = false;
			}
			m_nCurTrack = nPrevTrack;
			if (!b)
				return false;
			break; }

		case 0xe0: // Video (Master)
			htitmp = OSNodeCreate(hti, nElemPos, "Video", ToHexString((BYTE) nID), nSize);
			if (!ReadEBMLTracks(htitmp, nSize))
				return false;
			break;
		case 0xe1: // Audio (Master)
			htitmp = OSNodeCreate(hti, nElemPos, "Audio", ToHexString((BYTE) nID), nSize);
			if (!ReadEBMLTracks(htitmp, nSize))
				return false;
			break;
		case 0xe2: // TrackOperation (Master)
			htitmp = OSNodeCreate(hti, nElemPos, "TrackOperation", ToHexString((BYTE) nID), nSize);
			if (!ReadEBMLTracks(htitmp, nSize))
				return false;
			break;
		case 0x806d: // ContentEncodings (Master)
			htitmp = OSNodeCreate(hti, nElemPos, "ContentEncodings", ToHexString((WORD) nID), nSize);
			if (!ReadEBMLTracks(htitmp, nSize))
				return false;
			break;
		case 0x4062: // ContentEncodings ContentEncoding (Master)
			htitmp = OSNodeCreate(hti, nElemPos, "ContentEncoding", ToHexString((WORD) nID), nSize);
			m_Enc = MKVEncoding();
			if (!ReadEBMLTracks(htitmp, nSize))
				return false;
			ContentEncodingEnd(htitmp);
			break;
		case 0x3450: // ContentEncodings ContentEncoding ContentCompression (Master)
			htitmp = OSNodeCreate(hti, nElemPos, "ContentCompression", ToHexString((WORD) nID), nSize);
			m_Enc.bComp = true;
			if (!ReadEBMLTracks(htitmp, nSize))
				return false;
			break;
		case 0x3550: // ContentEncodings ContentEncoding ContentEncryption (Master)
			htitmp = OSNodeCreate(hti, nElemPos, "ContentEncryption", ToHexString((WORD) nID), nSize);
			m_Enc.bEnc = true;
			if (!ReadEBMLTracks(htitmp, nSize))
				return false;
			break;
		case 0x2466: // TrackTranslate (Master)
			htitmp = OSNodeCreate(hti, nElemPos, "TrackTranslate", ToHexString((WORD) nID), nSize);
			if (!ReadEBMLTracks(htitmp, nSize))
				return false;
			break;
		case 0xe3: // TrackOperation TrackCombinePlanes (Master)
			htitmp = OSNodeCreate(hti, nElemPos, "TrackCombinePlanes", ToHexString((BYTE) nID), nSize);
			if (!ReadEBMLTracks(htitmp, nSize))
				return false;
			break;
		case 0xe4: // TrackOperation TrackCombinePlanes TrackPlane (Master)
			htitmp = OSNodeCreate(hti, nElemPos, "TrackPlane", ToHexString((BYTE) nID), nSize);
			if (!ReadEBMLTracks(htitmp, nSize))
				return false;
			break;
		case 0xe9: // TrackOperation TrackJoinBlocks (Master)
			htitmp = OSNodeCreate(hti, nElemPos, "TrackJoinBlocks", ToHexString((BYTE) nID), nSize);
			if (!ReadEBMLTracks(htitmp, nSize))
				return false;
			break;

		case 0xc0: // TrickTrackUID 
		case 0xc1: // TrickTrackSegmentUID 
		case 0xc4: // TrickMasterTrackSegmentUID 
		case 0xc6: // TrickTrackFlag 
		case 0xc7: // TrickMasterTrackUID 
			htitmp = OSNodeCreate(hti, nElemPos, "DivX Tricks", ToHexString((BYTE) nID), nSize);
			if (!ReadSeekFwdDump(nSize, htitmp))
				return false;
			break;
		case 0xd7: // TrackNumber
			{
				const QWORD nPos = GetReadPos() - nLength;
				const QWORD n = GetInt(hti, nSize);
				if (m_nCurTrack != (size_t)-1)
					m_vTracks[m_nCurTrack].nNumber = n;
				htitmp = OSNodeCreate(hti, nPos, "TrackNumber " + ToString(n), ToHexString((BYTE) nID), nSize);
			}
			break;
		case 0xc573: // TrackUID
			{
				const QWORD n = GetInt(hti, nSize);
				if (m_nCurTrack != (size_t)-1)
					m_vTracks[m_nCurTrack].nUID = n;
				htitmp = OSNodeCreate(hti, nElemPos, "TrackUID " + ToString(n), ToHexString((WORD) nID), nSize);
			}
			break;
		case 0x83: // TrackType
			// (1: video, 2: audio, 3: complex, 0x10: logo, 0x11: subtitle, 0x12: buttons, 0x20: control).
			{
				const QWORD n = ReadUIntNode(hti, nID, nLength, nSize, "TrackType", MKV_TABLE(s_aMKVTrackType));
				if (m_nCurTrack != (size_t)-1)
					m_vTracks[m_nCurTrack].nType = n;
			}
			break;
		case 0xb9: // FlagEnabled
			htitmp = OSNodeCreate(hti, nElemPos, "FlagEnabled " + ToString(GetInt(hti, nSize)), ToHexString((BYTE) nID), nSize); // TODO unsigned
			break;
		case 0x88: // FlagDefault
			htitmp = OSNodeCreate(hti, nElemPos, "FlagDefault " + ToString(GetInt(hti, nSize)), ToHexString((BYTE) nID), nSize); // TODO unsigned
			break;
		case 0xaa55: // FlagForced
			htitmp = OSNodeCreate(hti, nElemPos, "FlagForced " + ToString(GetInt(hti, nSize)), ToHexString((WORD) nID), nSize); // TODO unsigned
			break;
		case 0x9c: // FlagLacing
			htitmp = OSNodeCreate(hti, nElemPos, "FlagLacing " + ToString(GetInt(hti, nSize)), ToHexString((BYTE) nID), nSize); // TODO unsigned
			break;
		case 0xe76d: // MinCache
			htitmp = OSNodeCreate(hti, nElemPos, "MinCache " + ToString(GetInt(hti, nSize)), ToHexString((WORD) nID), nSize); // TODO unsigned
			break;
		case 0xf86d: // MaxCache
			htitmp = OSNodeCreate(hti, nElemPos, "MaxCache " + ToString(GetInt(hti, nSize)), ToHexString((WORD) nID), nSize); // TODO unsigned
			break;
		case 0x83e323: // DefaultDuration
			{
				const QWORD nPos = GetReadPos() - nLength;
				const QWORD n = GetInt(hti, nSize);
				if (m_nCurTrack != (size_t)-1)
					m_vTracks[m_nCurTrack].nDefaultDuration = n;
				htitmp = OSNodeCreate(hti, nPos, "DefaultDuration " + ToString(n) + (n > 0 ? " ns (" + ToString(1000000000.0 / (double)n) + " frames/s)" : std::string()), ToHexString(nID), nSize);
			}
			break;
		case 0x4f3123: // TrackTimecodeScale
			if (!ReadFloatNode(hti, nID, nLength, nSize, "TrackTimecodeScale (DEPRECATED)"))
				return false;
			break;
		case 0x7f53: // TrackOffset
			htitmp = OSNodeCreate(hti, nElemPos, "TrackOffset " + ToString(GetInt(hti, nSize)), ToHexString((WORD) nID), nSize); 
			break;
		case 0xee55: // MaxBlockAdditionID
			htitmp = OSNodeCreate(hti, nElemPos, "MaxBlockAdditionID " + ToString(GetInt(hti, nSize)), ToHexString((WORD) nID), nSize); // TODO unsigned
			break;
		case 0x6e53: { // Name
			std::string sValue;
			if (!ReadUTF8String(hti, nSize, sValue))
				return false;
			htitmp = OSNodeCreate(hti, nElemPos, "Name: " + sValue, ToHexString((WORD)nID), nSize); // TODO UTF-8
			break; }
		case 0x9cb522: { // Language
			std::string sValue;
			if (!ReadUTF8String(hti, nSize, sValue))
				return false;
			htitmp = OSNodeCreate(hti, nElemPos, "Language: " + sValue, ToHexString(nID), nSize); // string
			break; }
		case 0x86: { // CodecID
			std::string sValue;
			if (!ReadUTF8String(hti, nSize, sValue))
				return false;
			const char* sCodecName = codec::MatroskaCodecIdName(MKVAscii(sValue));
			htitmp = OSNodeCreate(hti, nElemPos, "CodecID: " + sValue + (sCodecName ? " (" + std::string(sCodecName) + ")" : std::string()), ToHexString((BYTE)nID), nSize); // string
			if (m_nCurTrack != (size_t)-1) {
				m_vTracks[m_nCurTrack].sCodecID = MKVAscii(sValue);
				m_vTracks[m_nCurTrack].eVideo = MKVVideoCodec(m_vTracks[m_nCurTrack].sCodecID, nullptr, 0);
				if (const codec::EAudio e = codec::AudioFromMatroska(m_vTracks[m_nCurTrack].sCodecID); e != codec::EAudio::Pcm) // PCM: nothing to analyse per frame
					m_vTracks[m_nCurTrack].eAudio = e;
			}
			break; }
		case 0xa263: // CodecPrivate
			htitmp = OSNodeCreate(hti, nElemPos, "CodecPrivate", ToHexString((WORD) nID), nSize); 
			{
				std::vector<BYTE> v;
				bool bRead = false;
				if (!ReadBinary(htitmp, nSize, m_nMaxCodecPrivate, v, bRead))
					return false;
				if (!bRead || v.empty())
					break;
				DumpBytes(v.data(), (DWORD)std::min<size_t>(v.size(), Settings.nDumpJunkCount), htitmp);
				if (m_nCurTrack != (size_t)-1 && m_vTracks[m_nCurTrack].sCodecID.empty()) {
					m_vTracks[m_nCurTrack].vPendingPrivate.swap(v);
					m_vTracks[m_nCurTrack].bPendingPrivate = true;
					OSNodeCreateValue(htitmp, "CodecID not known yet, CodecPrivate is decoded at the end of the TrackEntry");
				}
				else
					DecodeCodecPrivate(htitmp, m_nCurTrack != (size_t)-1 ? m_vTracks[m_nCurTrack].sCodecID : std::string(), v);
			}
			break;
		case 0x888625: { // CodecName
			std::string sValue;
			if (!ReadUTF8String(hti, nSize, sValue))
				return false;
			htitmp = OSNodeCreate(hti, nElemPos, "CodecName: " + sValue, ToHexString(nID), nSize); // UTF-8
			break; }
		case 0x4674: // AttachmentLink
			htitmp = OSNodeCreate(hti, nElemPos, "AttachmentLink " + ToString(GetInt(hti, nSize)), ToHexString((WORD) nID), nSize);
			break;
		case 0x97963a: { // CodecSettings
			std::string sValue;
			if (!ReadUTF8String(hti, nSize, sValue))
				return false;
			htitmp = OSNodeCreate(hti, nElemPos, "CodecSettings: " + sValue, ToHexString(nID), nSize); // UTF-8
			break; }
		case 0x40403b: { // CodecInfoURL
			std::string sValue;
			if (!ReadUTF8String(hti, nSize, sValue))
				return false;
			htitmp = OSNodeCreate(hti, nElemPos, "CodecInfoURL: " + sValue, ToHexString(nID), nSize); // string
			break; }
		case 0x40b226: { // CodecDownloadURL
			std::string sValue;
			if (!ReadUTF8String(hti, nSize, sValue))
				return false;
			htitmp = OSNodeCreate(hti, nElemPos, "CodecDownloadURL: " + sValue, ToHexString(nID), nSize); // string
			break; }
		case 0xaa: // CodecDecodeAll
			htitmp = OSNodeCreate(hti, nElemPos, "CodecDecodeAll " + ToString(GetInt(hti, nSize)), ToHexString((BYTE) nID), nSize); // TODO unsigned
			break;
		case 0xab6f: // TrackOverlay
			htitmp = OSNodeCreate(hti, nElemPos, "TrackOverlay " + ToString(GetInt(hti, nSize)), ToHexString((WORD) nID), nSize);
			break;
		case 0xaa56: // CodecDelay
			htitmp = OSNodeCreate(hti, nElemPos, "CodecDelay " + ToString(GetInt(hti, nSize)), ToHexString((WORD) nID), nSize);
			break;
		case 0xbb56: // SeekPreRoll
			htitmp = OSNodeCreate(hti, nElemPos, "SeekPreRoll " + ToString(GetInt(hti, nSize)), ToHexString((WORD) nID), nSize);
			break;
		case 0xfc66: // TrackTranslateEditionUID
			htitmp = OSNodeCreate(hti, nElemPos, "TrackTranslateEditionUID " + ToString(GetInt(hti, nSize)), ToHexString((WORD) nID), nSize);
			break;
		case 0xbf66: // TrackTranslateCodec
			htitmp = OSNodeCreate(hti, nElemPos, "TrackTranslateCodec " + ToString(GetInt(hti, nSize)), ToHexString((WORD) nID), nSize);
			break;
		case 0xa566: // TrackTranslateTrackID
			htitmp = OSNodeCreate(hti, nElemPos, "TrackTranslateTrackID", ToHexString((WORD) nID), nSize);
			if (!ReadSeekFwdDump(nSize, htitmp))
				return false;
			break;
		case 0x9a: // FlagInterlaced
			ReadUIntNode(hti, nID, nLength, nSize, "FlagInterlaced", MKV_TABLE(s_aMKVInterlaced));
			break;
		case 0xb853: // StereoMode
			htitmp = OSNodeCreate(hti, nElemPos, "StereoMode " + ToString(GetInt(hti, nSize)), ToHexString((WORD) nID), nSize);
			break;
		case 0xc053: // AlphaMode
			htitmp = OSNodeCreate(hti, nElemPos, "AlphaMode " + ToString(GetInt(hti, nSize)), ToHexString((WORD) nID), nSize);
			break;
		case 0xb953: // OldStereoMode
			htitmp = OSNodeCreate(hti, nElemPos, "OldStereoMode (DEPRECATED) " + ToString(GetInt(hti, nSize)), ToHexString((WORD) nID), nSize);
			break;
		case 0xb0: // Video PixelWidth
			htitmp = OSNodeCreate(hti, nElemPos, "PixelWidth " + ToString(GetInt(hti, nSize)), ToHexString((BYTE) nID), nSize); // TODO unsigned
			break;
		case 0xba: // Video PixelHeight
			htitmp = OSNodeCreate(hti, nElemPos, "PixelHeight " + ToString(GetInt(hti, nSize)), ToHexString((BYTE) nID), nSize); // TODO unsigned
			break;
		case 0xaa54: // Video PixelCropBottom
			htitmp = OSNodeCreate(hti, nElemPos, "PixelCropBottom " + ToString(GetInt(hti, nSize)), ToHexString((WORD) nID), nSize);
			break;
		case 0xbb54: // Video PixelCropTop
			htitmp = OSNodeCreate(hti, nElemPos, "PixelCropTop " + ToString(GetInt(hti, nSize)), ToHexString((WORD) nID), nSize);
			break;
		case 0xcc54: // Video PixelCropLeft
			htitmp = OSNodeCreate(hti, nElemPos, "PixelCropLeft " + ToString(GetInt(hti, nSize)), ToHexString((WORD) nID), nSize);
			break;
		case 0xdd54: // Video PixelCropRight
			htitmp = OSNodeCreate(hti, nElemPos, "PixelCropRight " + ToString(GetInt(hti, nSize)), ToHexString((WORD) nID), nSize);
			break;
		case 0xb054: // Video DisplayWidth
			htitmp = OSNodeCreate(hti, nElemPos, "DisplayWidth " + ToString(GetInt(hti, nSize)), ToHexString((WORD) nID), nSize);
			break;
		case 0xba54: // Video DisplayHeight
			htitmp = OSNodeCreate(hti, nElemPos, "DisplayHeight " + ToString(GetInt(hti, nSize)), ToHexString((WORD) nID), nSize);
			break;
		case 0xb254: // Video DisplayUnit
			// (0: pixels, 1: centimeters, 2: inches, 3: Display Aspect Ratio).
			htitmp = OSNodeCreate(hti, nElemPos, "DisplayUnit " + ToString(GetInt(hti, nSize)), ToHexString((WORD) nID), nSize);
			break;
		case 0xb354: // Video AspectRatioType
			// (0: free resizing, 1: keep aspect ratio, 2: fixed).
			htitmp = OSNodeCreate(hti, nElemPos, "AspectRatioType " + ToString(GetInt(hti, nSize)), ToHexString((WORD) nID), nSize);
			break;
		case 0x24b52e: { // Video UncompressedFourCC (formerly ColourSpace)
			htitmp = OSNodeCreate(hti, nElemPos, "UncompressedFourCC", ToHexString(nID), nSize);
			std::vector<BYTE> v;
			bool bRead = false;
			if (!ReadBinary(htitmp, nSize, 16, v, bRead))
				return false;
			if (bRead && v.size() == 4) {
				FOURCC fcc;
				memcpy(&fcc, v.data(), sizeof(fcc));
				OSNodeCreateValue(htitmp, "FourCC " + FCCToString(fcc));
			}
			else if (bRead && !v.empty())
				DumpBytes(v.data(), (DWORD)v.size(), htitmp);
			}
			break;		
		case 0x23b52f: // Video GammaValue, optional
			if (!ReadFloatNode(hti, nID, nLength, nSize, "GammaValue"))
				return false;
			break;		
		case 0xe38323: // Video FrameRate, optional
			if (!ReadFloatNode(hti, nID, nLength, nSize, "FrameRate"))
				return false;
			break;
		case 0xb5: // Audio SamplingFrequency
			if (!ReadFloatNode(hti, nID, nLength, nSize, "SamplingFrequency"))
				return false;
			break;
		case 0xb578: // Audio OutputSamplingFrequency
			if (!ReadFloatNode(hti, nID, nLength, nSize, "OutputSamplingFrequency"))
				return false;
			break;
		case 0x9f: // Audio Channels
			htitmp = OSNodeCreate(hti, nElemPos, "Channels " + ToString(GetInt(hti, nSize)), ToHexString((BYTE) nID), nSize); // TODO unsigned
			break;
		case 0x7b7d: // Audio ChannelPositions
			htitmp = OSNodeCreate(hti, nElemPos, "ChannelPositions", ToHexString((WORD)nID), nSize); 
			if (!ReadSeekFwdDump(nSize, htitmp))
				return false;
			break;
		case 0x6462: // Audio BitDepth
			htitmp = OSNodeCreate(hti, nElemPos, "BitDepth " + ToString(GetInt(hti, nSize)), ToHexString((WORD) nID), nSize); // TODO unsigned
			break;
		case 0xe5: // TrackOperation TrackCombinePlanes TrackPlane TrackPlaneUID
			htitmp = OSNodeCreate(hti, nElemPos, "TrackPlaneUID " + ToString(GetInt(hti, nSize)), ToHexString((BYTE) nID), nSize); // TODO unsigned
			break;
		case 0xe6: // TrackOperation TrackCombinePlanes TrackPlane TrackPlaneType
			// (0: left eye, 1: right eye, 2: background).
			htitmp = OSNodeCreate(hti, nElemPos, "TrackPlaneType " + ToString(GetInt(hti, nSize)), ToHexString((BYTE) nID), nSize); // TODO unsigned
			break;
		case 0xed: // TrackOperation TrackJoinBlocks TrackJoinUID
			htitmp = OSNodeCreate(hti, nElemPos, "TrackJoinUID " + ToString(GetInt(hti, nSize)), ToHexString((BYTE) nID), nSize); // TODO unsigned
			break;
		case 0x3150: // ContentEncodings ContentEncoding ContentEncodingOrder
			htitmp = OSNodeCreate(hti, nElemPos, "ContentEncodingOrder " + ToString(GetInt(hti, nSize)), ToHexString((WORD) nID), nSize); // TODO unsigned
			break;
		case 0x3250: // ContentEncodings ContentEncoding ContentEncodingScope
			m_Enc.nScope = ReadUIntNode(hti, nID, nLength, nSize, "ContentEncodingScope");
			break;
		case 0x3350: // ContentEncodings ContentEncoding ContentEncodingType
			m_Enc.nType = ReadUIntNode(hti, nID, nLength, nSize, "ContentEncodingType", MKV_TABLE(s_aMKVEncodingType));
			break;
		case 0x5442: // ContentEncodings ContentEncoding ContentCompression ContentCompAlgo
			m_Enc.nCompAlgo = ReadUIntNode(hti, nID, nLength, nSize, "ContentCompAlgo", MKV_TABLE(s_aMKVCompAlgo));
			break;
		case 0x5542: // ContentEncodings ContentEncoding ContentCompression ContentCompSettings
			htitmp = OSNodeCreate(hti, nElemPos, "ContentCompSettings", ToHexString((WORD) nID), nSize);
			if (!ReadBinaryHead(htitmp, nSize, 65536, m_Enc.vSettings))
				return false;
			OSNodeCreateValue(htitmp, ToString(nSize) + " bytes: " + MKVHex(m_Enc.vSettings.data(), m_Enc.vSettings.size(), 32));
			break;
		case 0xe147: // ContentEncodings ContentEncoding ContentEncryption ContentEncAlgo
			m_Enc.nEncAlgo = ReadUIntNode(hti, nID, nLength, nSize, "ContentEncAlgo", MKV_TABLE(s_aMKVEncAlgo));
			break;
		case 0xe247: // ContentEncodings ContentEncoding ContentEncryption ContentEncKeyID
			htitmp = OSNodeCreate(hti, nElemPos, "ContentEncKeyID", ToHexString((WORD) nID), nSize);
			if (!ReadSeekFwdDump(nSize, htitmp))
				return false;
			break;
		case 0xe347: // ContentEncodings ContentEncoding ContentEncryption ContentSignature
			htitmp = OSNodeCreate(hti, nElemPos, "ContentSignature", ToHexString((WORD) nID), nSize);
			if (!ReadSeekFwdDump(nSize, htitmp))
				return false;
			break;
		case 0xe447: // ContentEncodings ContentEncoding ContentEncryption ContentSigKeyID
			htitmp = OSNodeCreate(hti, nElemPos, "ContentSigKeyID", ToHexString((WORD) nID), nSize);
			if (!ReadSeekFwdDump(nSize, htitmp))
				return false;
			break;
		case 0xe547: // ContentEncodings ContentEncoding ContentEncryption ContentSigAlgo
			htitmp = OSNodeCreate(hti, nElemPos, "ContentSigAlgo " + ToString(GetInt(hti, nSize)), ToHexString((WORD) nID), nSize); // TODO unsigned
			break;
		case 0xe647: // ContentEncodings ContentEncoding ContentEncryption ContentSigHashAlgo
			htitmp = OSNodeCreate(hti, nElemPos, "ContentSigHashAlgo " + ToString(GetInt(hti, nSize)), ToHexString((WORD) nID), nSize); // TODO unsigned
			break;
		case 0xab55: // FlagHearingImpaired
			ReadUIntNode(hti, nID, nLength, nSize, "FlagHearingImpaired");
			break;
		case 0xac55: // FlagVisualImpaired
			ReadUIntNode(hti, nID, nLength, nSize, "FlagVisualImpaired");
			break;
		case 0xad55: // FlagTextDescriptions
			ReadUIntNode(hti, nID, nLength, nSize, "FlagTextDescriptions");
			break;
		case 0xae55: // FlagOriginal
			ReadUIntNode(hti, nID, nLength, nSize, "FlagOriginal");
			break;
		case 0xaf55: // FlagCommentary
			ReadUIntNode(hti, nID, nLength, nSize, "FlagCommentary");
			break;
		case 0x9db522: // LanguageBCP47
			if (!ReadStringNode(hti, nID, nLength, nSize, "LanguageBCP47"))
				return false;
			break;
		case 0x9d: // Video FieldOrder
			ReadUIntNode(hti, nID, nLength, nSize, "FieldOrder", MKV_TABLE(s_aMKVFieldOrder));
			break;
		case 0xb055: // Video Colour (Master)
			htitmp = OSNodeCreate(hti, nElemPos, "Colour", MKVToken(nID), nSize);
			if (!ReadEBMLTracks(htitmp, nSize))
				return false;
			break;
		case 0xb155: // Colour MatrixCoefficients
			ReadUIntNode(hti, nID, nLength, nSize, "MatrixCoefficients", codec::MatrixCoefficientsTable().data(), codec::MatrixCoefficientsTable().size());
			break;
		case 0xb255: // Colour BitsPerChannel
			ReadUIntNode(hti, nID, nLength, nSize, "BitsPerChannel");
			break;
		case 0xb355: // Colour ChromaSubsamplingHorz
			ReadUIntNode(hti, nID, nLength, nSize, "ChromaSubsamplingHorz");
			break;
		case 0xb455: // Colour ChromaSubsamplingVert
			ReadUIntNode(hti, nID, nLength, nSize, "ChromaSubsamplingVert");
			break;
		case 0xb555: // Colour CbSubsamplingHorz
			ReadUIntNode(hti, nID, nLength, nSize, "CbSubsamplingHorz");
			break;
		case 0xb655: // Colour CbSubsamplingVert
			ReadUIntNode(hti, nID, nLength, nSize, "CbSubsamplingVert");
			break;
		case 0xb755: // Colour ChromaSitingHorz
			ReadUIntNode(hti, nID, nLength, nSize, "ChromaSitingHorz", MKV_TABLE(s_aMKVSitingHorz));
			break;
		case 0xb855: // Colour ChromaSitingVert
			ReadUIntNode(hti, nID, nLength, nSize, "ChromaSitingVert", MKV_TABLE(s_aMKVSitingVert));
			break;
		case 0xb955: // Colour Range
			ReadUIntNode(hti, nID, nLength, nSize, "Range", MKV_TABLE(s_aMKVRange));
			break;
		case 0xba55: // Colour TransferCharacteristics
			ReadUIntNode(hti, nID, nLength, nSize, "TransferCharacteristics", codec::TransferCharacteristicsTable().data(), codec::TransferCharacteristicsTable().size());
			break;
		case 0xbb55: // Colour Primaries
			ReadUIntNode(hti, nID, nLength, nSize, "Primaries", codec::ColourPrimariesTable().data(), codec::ColourPrimariesTable().size());
			break;
		case 0xbc55: // Colour MaxCLL
			ReadUIntNode(hti, nID, nLength, nSize, "MaxCLL (cd/m2)");
			break;
		case 0xbd55: // Colour MaxFALL
			ReadUIntNode(hti, nID, nLength, nSize, "MaxFALL (cd/m2)");
			break;
		case 0xd055: // Colour MasteringMetadata (Master)
			htitmp = OSNodeCreate(hti, nElemPos, "MasteringMetadata", MKVToken(nID), nSize);
			if (!ReadEBMLTracks(htitmp, nSize))
				return false;
			break;
		case 0xd155: // MasteringMetadata PrimaryRChromaticityX
			if (!ReadFloatNode(hti, nID, nLength, nSize, "PrimaryRChromaticityX"))
				return false;
			break;
		case 0xd255: // MasteringMetadata PrimaryRChromaticityY
			if (!ReadFloatNode(hti, nID, nLength, nSize, "PrimaryRChromaticityY"))
				return false;
			break;
		case 0xd355: // MasteringMetadata PrimaryGChromaticityX
			if (!ReadFloatNode(hti, nID, nLength, nSize, "PrimaryGChromaticityX"))
				return false;
			break;
		case 0xd455: // MasteringMetadata PrimaryGChromaticityY
			if (!ReadFloatNode(hti, nID, nLength, nSize, "PrimaryGChromaticityY"))
				return false;
			break;
		case 0xd555: // MasteringMetadata PrimaryBChromaticityX
			if (!ReadFloatNode(hti, nID, nLength, nSize, "PrimaryBChromaticityX"))
				return false;
			break;
		case 0xd655: // MasteringMetadata PrimaryBChromaticityY
			if (!ReadFloatNode(hti, nID, nLength, nSize, "PrimaryBChromaticityY"))
				return false;
			break;
		case 0xd755: // MasteringMetadata WhitePointChromaticityX
			if (!ReadFloatNode(hti, nID, nLength, nSize, "WhitePointChromaticityX"))
				return false;
			break;
		case 0xd855: // MasteringMetadata WhitePointChromaticityY
			if (!ReadFloatNode(hti, nID, nLength, nSize, "WhitePointChromaticityY"))
				return false;
			break;
		case 0xd955: // MasteringMetadata LuminanceMax
			if (!ReadFloatNode(hti, nID, nLength, nSize, "LuminanceMax (cd/m2)"))
				return false;
			break;
		case 0xda55: // MasteringMetadata LuminanceMin
			if (!ReadFloatNode(hti, nID, nLength, nSize, "LuminanceMin (cd/m2)"))
				return false;
			break;
		case 0x7076: // Video Projection (Master)
			htitmp = OSNodeCreate(hti, nElemPos, "Projection", MKVToken(nID), nSize);
			if (!ReadEBMLTracks(htitmp, nSize))
				return false;
			break;
		case 0x7176: // Projection ProjectionType
			ReadUIntNode(hti, nID, nLength, nSize, "ProjectionType", MKV_TABLE(s_aMKVProjection));
			break;
		case 0x7276: // Projection ProjectionPrivate
			htitmp = OSNodeCreate(hti, nElemPos, "ProjectionPrivate", MKVToken(nID), nSize);
			if (!ReadSeekFwdDump(nSize, htitmp))
				return false;
			break;
		case 0x7376: // Projection ProjectionPoseYaw
			if (!ReadFloatNode(hti, nID, nLength, nSize, "ProjectionPoseYaw"))
				return false;
			break;
		case 0x7476: // Projection ProjectionPosePitch
			if (!ReadFloatNode(hti, nID, nLength, nSize, "ProjectionPosePitch"))
				return false;
			break;
		case 0x7576: // Projection ProjectionPoseRoll
			if (!ReadFloatNode(hti, nID, nLength, nSize, "ProjectionPoseRoll"))
				return false;
			break;
		case 0xf152: // Audio Emphasis
			ReadUIntNode(hti, nID, nLength, nSize, "Emphasis", MKV_TABLE(s_aMKVEmphasis));
			break;
		case 0xe441: { // BlockAdditionMapping (Master)
			htitmp = OSNodeCreate(hti, nElemPos, "BlockAdditionMapping", MKVToken(nID), nSize);
			m_nBlockAddIDType = 0;
			m_nBlockAddIDValue = 0;
			m_vBlockAddExtra.clear();
			m_bBlockAddExtra = false;
			if (!ReadEBMLTracks(htitmp, nSize))
				return false;
			if (m_nCurTrack != (size_t)-1 && m_vTracks[m_nCurTrack].vBlockAddMap.size() < 64)
				m_vTracks[m_nCurTrack].vBlockAddMap.emplace_back(m_nBlockAddIDValue, m_nBlockAddIDType);
			if (m_bBlockAddExtra && (m_nBlockAddIDType == 0x64766343 || m_nBlockAddIDType == 0x64767643 || m_nBlockAddIDType == 0x64767743)) // 'dvcC', 'dvvC', 'dvwC'
			{
				DecodeDolbyVisionConfig(htitmp, m_vBlockAddExtra.data(), m_vBlockAddExtra.size());
				if (m_nCurTrack != (size_t)-1 && m_vBlockAddExtra.size() >= 4) { // for the RPU/EL check of the frame analysis
					MKVTrack& t = m_vTracks[m_nCurTrack];
					t.bDv = true;
					t.nDvProfile = m_vBlockAddExtra[2] >> 1;
					t.bDvRpu = (m_vBlockAddExtra[3] & 4) != 0;
					t.bDvEl = (m_vBlockAddExtra[3] & 2) != 0;
					t.bDvBl = (m_vBlockAddExtra[3] & 1) != 0;
				}
			}
			if (m_bBlockAddExtra && m_nBlockAddIDType == 0x68766345) { // hvcE: HEVC decoder configuration of the Dolby Vision enhancement layer
				codec::CH26xStream st(codec::EH26x::Hevc);
				codec::CCodecOutput out;
				st.Config(std::span<const BYTE>(m_vBlockAddExtra.data(), m_vBlockAddExtra.size()), &out);
				const int h2 = OSNodeCreateValue(htitmp, "hvcE: HEVC decoder configuration of the enhancement layer");
				EmitCodecOutput(h2, out);
			}
			m_vBlockAddExtra.clear();
			m_bBlockAddExtra = false;
			break; }
		case 0xf041: // BlockAdditionMapping BlockAddIDValue
			m_nBlockAddIDValue = ReadUIntNode(hti, nID, nLength, nSize, "BlockAddIDValue");
			break;
		case 0xa441: // BlockAdditionMapping BlockAddIDName
			if (!ReadStringNode(hti, nID, nLength, nSize, "BlockAddIDName"))
				return false;
			break;
		case 0xe741: { // BlockAdditionMapping BlockAddIDType
			const QWORD nPos = GetReadPos() - nLength;
			m_nBlockAddIDType = GetInt(hti, nSize);
			std::string s = ToString(m_nBlockAddIDType);
			if (m_nBlockAddIDType > 0xffffff && m_nBlockAddIDType <= 0xffffffff) {
				const DWORD n = (DWORD)m_nBlockAddIDType;
				const FOURCC fcc = ((n >> 24) & 0xff) | ((n >> 8) & 0xff00) | ((n << 8) & 0xff0000) | ((n << 24) & 0xff000000);
				s += " (" + FCCToString(fcc) + ")";
			}
			htitmp = OSNodeCreate(hti, nPos, "BlockAddIDType " + s, MKVToken(nID), nSize);
			break; }
		case 0xed41: { // BlockAdditionMapping BlockAddIDExtraData
			htitmp = OSNodeCreate(hti, nElemPos, "BlockAddIDExtraData", MKVToken(nID), nSize);
			bool bRead = false;
			if (!ReadBinary(htitmp, nSize, 65536, m_vBlockAddExtra, bRead))
				return false;
			m_bBlockAddExtra = bRead;
			if (bRead && !m_vBlockAddExtra.empty())
				DumpBytes(m_vBlockAddExtra.data(), (DWORD)std::min<size_t>(m_vBlockAddExtra.size(), Settings.nDumpJunkCount), htitmp);
			break; }
		case 0xe747: // ContentEncryption ContentEncAESSettings (Master)
			htitmp = OSNodeCreate(hti, nElemPos, "ContentEncAESSettings", MKVToken(nID), nSize);
			if (!ReadEBMLTracks(htitmp, nSize))
				return false;
			break;
		case 0xe847: // ContentEncAESSettings AESSettingsCipherMode
			m_Enc.nCipherMode = ReadUIntNode(hti, nID, nLength, nSize, "AESSettingsCipherMode", MKV_TABLE(s_aMKVCipherMode));
			break;
		default: // unknown
			if (!ReadEBMLCommon(hti, nID, nLength, nSize)) // TODO chunk name mitgeben?
				return false;
			break;
		}
	}
	if (nChunkSize > 0) {
		htitmp = OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_ERROR, "Chunk Size mismatch!");
		if (!Settings.bForceChunkSize && !ReadSeekFwdDump(nChunkSize, htitmp))
			return false;
	}
	return true;
}
bool CMKVParser::ReadEBMLTags(int hti, QWORD nChunkSize)
{
	CMasterScope scope(*this, nChunkSize);
	if (scope.TooDeep())
		return SkipTooDeep(hti, nChunkSize);
	int htitmp;
	while (nChunkSize >= 2) { // smallest element: 1 byte ID + 1 byte size
		DWORD nID;
		QWORD nSize;
		WORD nLength = 0;
		if (!GetIDSizeChecked(hti, nID, nSize, nLength, nChunkSize))
			return false;
		const QWORD nElemPos = GetReadPos() - nLength;
		switch (nID)
		{
		case 0x7373: // Tag (Master)
			htitmp = OSNodeCreate(hti, nElemPos, "Tag", ToHexString((WORD) nID), nSize);
			m_vTagTrackUIDs.clear();
			if (!ReadEBMLTags(htitmp, nSize))
				return false;
			break;
		case 0xc063: // Targets (Master)
			htitmp = OSNodeCreate(hti, nElemPos, "Targets", ToHexString((WORD) nID), nSize);
			m_nTargetTypeValue = 50;
			m_bTargetTypeValue = false;
			m_sTargetType.clear();
			if (!ReadEBMLTags(htitmp, nSize))
				return false;
			TargetsEnd(htitmp);
			break;
		case 0xc867: // SimpleTag (Master)
			htitmp = OSNodeCreate(hti, nElemPos, "SimpleTag", ToHexString((WORD) nID), nSize);
			{
				const std::string sOuterName = m_sSimpleTagName, sOuterString = m_sSimpleTagString;
				m_sSimpleTagName.clear();
				m_sSimpleTagString.clear();
				++m_nSimpleTagDepth;
				const bool b = ReadEBMLTags(htitmp, nSize);
				SimpleTagEnd();
				--m_nSimpleTagDepth;
				m_sSimpleTagName = sOuterName;
				m_sSimpleTagString = sOuterString;
				if (!b)
					return false;
			}
			break;

		case 0xca68: // TargetTypeValue
			{
				m_nTargetTypeValue = GetInt(hti, nSize);
				m_bTargetTypeValue = true;
				std::string sNames;
				for (const char* s = MKVTargetTypes(m_nTargetTypeValue); s && *s; ++s)
					sNames += (*s == ' ' ? '/' : (char)*s);
				htitmp = OSNodeCreate(hti, nElemPos, "TargetTypeValue " + ToString(m_nTargetTypeValue) + (sNames.empty() ? std::string() : " (" + sNames + ")"), ToHexString((WORD) nID), nSize);
			}
			break;
		case 0xca63: { // TargetType
			std::string sValue;
			if (!ReadUTF8String(hti, nSize, sValue))
				return false;
			htitmp = OSNodeCreate(hti, nElemPos, "TargetType: " + sValue, ToHexString((WORD)nID), nSize); // string
			m_sTargetType = sValue;
			break; }
		case 0xc563: // TagTrackUID
			{
				const QWORD n = GetInt(hti, nSize);
				if (n != 0 && m_vTagTrackUIDs.size() < 64)
					m_vTagTrackUIDs.push_back(n);
				htitmp = OSNodeCreate(hti, nElemPos, "TagTrackUID " + ToString(n), ToHexString((WORD) nID), nSize);
			}
			break;
		case 0xc963: // TagEditionUID
			htitmp = OSNodeCreate(hti, nElemPos, "TagEditionUID " + ToString(GetInt(hti, nSize)), ToHexString((WORD) nID), nSize); // TODO unsigned
			break;
		case 0xc463: // TagChapterUID
			htitmp = OSNodeCreate(hti, nElemPos, "TagChapterUID " + ToString(GetInt(hti, nSize)), ToHexString((WORD) nID), nSize); // TODO unsigned
			break;
		case 0xc663: // TagAttachmentUID
			htitmp = OSNodeCreate(hti, nElemPos, "TagAttachmentUID " + ToString(GetInt(hti, nSize)), ToHexString((WORD) nID), nSize); // TODO unsigned
			break;
		case 0xA345: { // TagName
			std::string sValue;
			if (!ReadUTF8String(hti, nSize, sValue))
				return false;
			m_sSimpleTagName = sValue;
			{
				const bool bOfficial = MKVIsOfficialTagName(MKVAscii(sValue));
				if (!bOfficial && m_nUnofficialTags++ < 1000000 && m_nUnofficialNames < 5 && (", " + m_sUnofficialTags + ", ").find(", " + sValue + ", ") == std::string::npos) {
					m_sUnofficialTags += (m_sUnofficialTags.empty() ? "" : ", ") + sValue;
					++m_nUnofficialNames;
				}
				htitmp = OSNodeCreate(hti, nElemPos, "TagName: " + sValue + (bOfficial ? " (official)" : " (not an official tag name)"), ToHexString((WORD)nID), nSize);
			}
			break; }
		case 0x7a44: // TagLanguage
			if (!ReadStringNode(hti, nID, nLength, nSize, "TagLanguage"))
				return false;
			break;
		case 0x7b44: // TagLanguageBCP47
			if (!ReadStringNode(hti, nID, nLength, nSize, "TagLanguageBCP47"))
				return false;
			break;
		case 0x8444: // TagDefault
			htitmp = OSNodeCreate(hti, nElemPos, "TagDefault " + ToString(GetInt(hti, nSize)), ToHexString((WORD) nID), nSize); // TODO unsigned
			break;
		case 0x8744: { // TagString
			std::string sValue;
			if (!ReadUTF8String(hti, nSize, sValue))
				return false;
			m_sSimpleTagString = sValue;
			htitmp = OSNodeCreate(hti, nElemPos, "TagString: " + sValue, ToHexString((WORD)nID), nSize);
			break; }
		case 0x8544: { // TagBinary
			std::string sValue;
			if (!ReadUTF8String(hti, nSize, sValue))
				return false;
			htitmp = OSNodeCreate(hti, nElemPos, "TagBinary: " + sValue, ToHexString((WORD)nID), nSize); // string
			break; }
		default: // unknown
			if (!ReadEBMLCommon(hti, nID, nLength, nSize))
				return false;
			break;
		}
	}
	if (nChunkSize > 0) {
		htitmp = OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_ERROR, "Chunk Size mismatch!");
		if (!Settings.bForceChunkSize && !ReadSeekFwdDump(nChunkSize, htitmp))
			return false;
	}
	return true;
}
bool CMKVParser::ReadEBMLChapters(int hti, QWORD nChunkSize)
{
	CMasterScope scope(*this, nChunkSize);
	if (scope.TooDeep())
		return SkipTooDeep(hti, nChunkSize);
	int htitmp;
	while (nChunkSize >= 2) { // smallest element: 1 byte ID + 1 byte size
		DWORD nID;
		QWORD nSize;
		WORD nLength = 0;
		if (!GetIDSizeChecked(hti, nID, nSize, nLength, nChunkSize))
			return false;
		const QWORD nElemPos = GetReadPos() - nLength;
		switch (nID)
		{
		case 0xb945: // EditionEntry (Master)
			htitmp = OSNodeCreate(hti, nElemPos, "EditionEntry", ToHexString((WORD) nID), nSize);
			if (!ReadEBMLChapters(htitmp, nSize))
				return false;
			break;
		case 0xb6: // ChapterAtom (Master)
			htitmp = OSNodeCreate(hti, nElemPos, "ChapterAtom", ToHexString((BYTE) nID), nSize);
			if (!ReadEBMLChapters(htitmp, nSize))
				return false;
			break;
		case 0x8f: // ChapterTrack (Master)
			htitmp = OSNodeCreate(hti, nElemPos, "ChapterTrack", ToHexString((BYTE) nID), nSize);
			if (!ReadEBMLChapters(htitmp, nSize))
				return false;
			break;
		case 0x80: // ChapterDisplay (Master)
			htitmp = OSNodeCreate(hti, nElemPos, "ChapterDisplay", ToHexString((BYTE) nID), nSize);
			if (!ReadEBMLChapters(htitmp, nSize))
				return false;
			break;
		case 0x4469: // ChapProcess (Master)
			htitmp = OSNodeCreate(hti, nElemPos, "ChapProcess", ToHexString((WORD) nID), nSize);
			if (!ReadEBMLChapters(htitmp, nSize))
				return false;
			break;
		case 0x1169: // ChapProcessCommand (Master)
			htitmp = OSNodeCreate(hti, nElemPos, "ChapProcessCommand", ToHexString((WORD) nID), nSize);
			if (!ReadEBMLChapters(htitmp, nSize))
				return false;
			break;

		case 0xbc45: // EditionUID
			htitmp = OSNodeCreate(hti, nElemPos, "EditionUID " + ToString(GetInt(hti, nSize)), ToHexString((WORD) nID), nSize); // TODO unsigned
			break;
		case 0xbd45: // EditionFlagHidden
			htitmp = OSNodeCreate(hti, nElemPos, "EditionFlagHidden " + ToString(GetInt(hti, nSize)), ToHexString((WORD) nID), nSize); // TODO unsigned
			break;
		case 0xdb45: // EditionFlagDefault
			htitmp = OSNodeCreate(hti, nElemPos, "EditionFlagDefault " + ToString(GetInt(hti, nSize)), ToHexString((WORD) nID), nSize); // TODO unsigned
			break;
		case 0xdd45: // EditionFlagOrdered
			htitmp = OSNodeCreate(hti, nElemPos, "EditionFlagOrdered " + ToString(GetInt(hti, nSize)), ToHexString((WORD) nID), nSize); // TODO unsigned
			break;

		case 0xc473: // ChapterUID
			htitmp = OSNodeCreate(hti, nElemPos, "ChapterUID " + ToString(GetInt(hti, nSize)), ToHexString((WORD) nID), nSize); // TODO unsigned
			break;
		case 0x5456: { // ChapterStringUID
			std::string sValue;
			if (!ReadUTF8String(hti, nSize, sValue))
				return false;
			htitmp = OSNodeCreate(hti, nElemPos, "ChapterStringUID: " + sValue, ToHexString((WORD)nID), nSize);
			break; }
		case 0x91: // ChapterTimeStart
			htitmp = OSNodeCreate(hti, nElemPos, "ChapterTimeStart " + ToString(GetInt(hti, nSize)), ToHexString((BYTE) nID), nSize); // TODO unsigned
			break;
		case 0x92: // ChapterTimeEnd
			htitmp = OSNodeCreate(hti, nElemPos, "ChapterTimeEnd " + ToString(GetInt(hti, nSize)), ToHexString((BYTE) nID), nSize); // TODO unsigned
			break;
		case 0x98: // ChapterFlagHidden
			htitmp = OSNodeCreate(hti, nElemPos, "ChapterFlagHidden " + ToString(GetInt(hti, nSize)), ToHexString((BYTE) nID), nSize); // TODO unsigned
			break;
		case 0x9845: // ChapterFlagEnabled
			htitmp = OSNodeCreate(hti, nElemPos, "ChapterFlagEnabled " + ToString(GetInt(hti, nSize)), ToHexString((WORD) nID), nSize); // TODO unsigned
			break;
		case 0x676e: // ChapterSegmentUID
			htitmp = OSNodeCreate(hti, nElemPos, "ChapterSegmentUID", ToHexString((WORD) nID), nSize);
			if (!ReadSeekFwdDump(nSize, htitmp)) 
				return false;
			break;
		case 0xbc6e: // ChapterSegmentEditionUID
			htitmp = OSNodeCreate(hti, nElemPos, "ChapterSegmentEditionUID " + ToString(GetInt(hti, nSize)), ToHexString((WORD) nID), nSize); // TODO unsigned
			break;
		case 0xc363: // ChapterPhysicalEquiv
			htitmp = OSNodeCreate(hti, nElemPos, "ChapterPhysicalEquiv " + ToString(GetInt(hti, nSize)), ToHexString((WORD) nID), nSize); // TODO unsigned
			break;
		case 0x89: // ChapterTrackNumber
			htitmp = OSNodeCreate(hti, nElemPos, "ChapterTrackNumber " + ToString(GetInt(hti, nSize)), ToHexString((BYTE) nID), nSize); // TODO unsigned
			break;
		case 0x85: { // ChapString
			std::string sValue;
			if (!ReadUTF8String(hti, nSize, sValue))
				return false;
			htitmp = OSNodeCreate(hti, nElemPos, "ChapString: " + sValue, ToHexString((BYTE)nID), nSize);
			break; }
		case 0x7c43: { // ChapLanguage
			std::string sValue;
			if (!ReadUTF8String(hti, nSize, sValue))
				return false;
			htitmp = OSNodeCreate(hti, nElemPos, "ChapLanguage: " + sValue, ToHexString((WORD)nID), nSize); // string
			break; }
		case 0x7e43: { // ChapCountry
			std::string sValue;
			if (!ReadUTF8String(hti, nSize, sValue))
				return false;
			htitmp = OSNodeCreate(hti, nElemPos, "ChapCountry: " + sValue, ToHexString((WORD)nID), nSize); // string
			break; } 
		case 0x5569: // ChapProcessCodecID
			htitmp = OSNodeCreate(hti, nElemPos, "ChapProcessCodecID " + ToString(GetInt(hti, nSize)), ToHexString((WORD) nID), nSize); // TODO unsigned
			break;
		case 0x0d45: // ChapProcessPrivate
			htitmp = OSNodeCreate(hti, nElemPos, "ChapProcessPrivate", ToHexString((WORD) nID), nSize);
			if (!ReadSeekFwdDump(nSize, htitmp)) 
				return false;
			break;
		case 0x2269: // ChapProcessTime
			htitmp = OSNodeCreate(hti, nElemPos, "ChapProcessTime " + ToString(GetInt(hti, nSize)), ToHexString((WORD) nID), nSize); // TODO unsigned
			break;
		case 0x3369: // ChapProcessData
			htitmp = OSNodeCreate(hti, nElemPos, "ChapProcessData", ToHexString((WORD) nID), nSize);
			if (!ReadSeekFwdDump(nSize, htitmp))
				return false;
			break;
		case 0x8845: // ChapterSkipType
			ReadUIntNode(hti, nID, nLength, nSize, "ChapterSkipType", MKV_TABLE(s_aMKVSkipType));
			break;
		case 0x2045: // EditionDisplay (Master)
			htitmp = OSNodeCreate(hti, nElemPos, "EditionDisplay", MKVToken(nID), nSize);
			if (!ReadEBMLChapters(htitmp, nSize))
				return false;
			break;
		case 0x2145: // EditionDisplay EditionString
			if (!ReadStringNode(hti, nID, nLength, nSize, "EditionString"))
				return false;
			break;
		case 0xe445: // EditionDisplay EditionLanguageIETF
			if (!ReadStringNode(hti, nID, nLength, nSize, "EditionLanguageIETF"))
				return false;
			break;
		case 0x7d43: // ChapterDisplay ChapLanguageBCP47
			if (!ReadStringNode(hti, nID, nLength, nSize, "ChapLanguageBCP47"))
				return false;
			break;
		default: // unknown
			if (!ReadEBMLCommon(hti, nID, nLength, nSize))
				return false;
			break;
		}
	}
	if (nChunkSize > 0) {
		htitmp = OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_ERROR, "Chunk Size mismatch!");
		if (!Settings.bForceChunkSize && !ReadSeekFwdDump(nChunkSize, htitmp))
			return false;
	}
	return true;
}
bool CMKVParser::ReadEBMLAttachments(int hti, QWORD nChunkSize)
{
	CMasterScope scope(*this, nChunkSize);
	if (scope.TooDeep())
		return SkipTooDeep(hti, nChunkSize);
	int htitmp;
	while (nChunkSize >= 2) { // smallest element: 1 byte ID + 1 byte size
		DWORD nID;
		QWORD nSize;
		WORD nLength = 0;
		if (!GetIDSizeChecked(hti, nID, nSize, nLength, nChunkSize))
			return false;
		const QWORD nElemPos = GetReadPos() - nLength;
		switch (nID)
		{
		case 0xa761: // AttachedFile (Master)
			htitmp = OSNodeCreate(hti, nElemPos, "AttachedFile", ToHexString((WORD) nID), nSize);
			m_sAttName.clear();
			m_sAttMime.clear();
			m_sAttKind.clear();
			m_sAttFormat.clear();
			m_nAttWidth = m_nAttHeight = 0;
			if (!ReadEBMLAttachments(htitmp, nSize))
				return false;
			AttachedFileEnd(htitmp);
			break;

		case 0x7e46: { // FileDescription
			std::string sValue;
			if (!ReadUTF8String(hti, nSize, sValue))
				return false;
			htitmp = OSNodeCreate(hti, nElemPos, "FileDescription: " + sValue, ToHexString((WORD)nID), nSize);
			break; }
		case 0x6e46: { // FileName
			std::string sValue;
			if (!ReadUTF8String(hti, nSize, sValue))
				return false;
			htitmp = OSNodeCreate(hti, nElemPos, "FileName: " + sValue, ToHexString((WORD)nID), nSize);
			m_sAttName = sValue;
			break; }
		case 0x6046: { // FileMimeType
			std::string sValue;
			if (!ReadUTF8String(hti, nSize, sValue))
				return false;
			htitmp = OSNodeCreate(hti, nElemPos, "FileMimeType: " + sValue, ToHexString((WORD)nID), nSize); // string
			m_sAttMime = MKVAscii(sValue);
			break; }
		case 0x5c46: // FileData
			htitmp = OSNodeCreate(hti, nElemPos, "FileData", ToHexString((WORD) nID), nSize);
			{
				std::vector<BYTE> v;
				if (!ReadBinaryHead(htitmp, nSize, 512 * 1024, v))
					return false;
				if (!v.empty())
					DumpBytes(v.data(), (DWORD)std::min<size_t>(v.size(), Settings.nDumpJunkCount), htitmp);
				MKVDetectFile(v.data(), v.size(), m_sAttKind, m_sAttFormat, m_nAttWidth, m_nAttHeight);
				OSNodeCreateValue(htitmp, "Format: " + (m_sAttFormat.empty() ? std::string("not recognized") : m_sAttFormat) + (m_nAttWidth && m_nAttHeight ? ", " + ToString(m_nAttWidth) + "x" + ToString(m_nAttHeight) : std::string()));
			}
			break;
		case 0xAe46: // FileUID
			htitmp = OSNodeCreate(hti, nElemPos, "FileUID " + ToString(GetInt(hti, nSize)), ToHexString((WORD) nID), nSize); // TODO unsigned
			break;
		case 0x7546: // FileReferral
			htitmp = OSNodeCreate(hti, nElemPos, "FileReferral", ToHexString((WORD) nID), nSize);
			if (!ReadSeekFwdDump(nSize, htitmp))
				return false;
			break;
		case 0x6146: // FileUsedStartTime
			htitmp = OSNodeCreate(hti, nElemPos, "FileUsedStartTime " + ToString(GetInt(hti, nSize)), ToHexString((WORD) nID), nSize); // TODO unsigned
			break;
		case 0x6246: // FileUsedEndTime
			htitmp = OSNodeCreate(hti, nElemPos, "FileUsedEndTime " + ToString(GetInt(hti, nSize)), ToHexString((WORD) nID), nSize); // TODO unsigned
			break;
		default: // unknown
			if (!ReadEBMLCommon(hti, nID, nLength, nSize))
				return false;
			break;
		}
	}
	if (nChunkSize > 0) {
		htitmp = OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_ERROR, "Chunk Size mismatch!");
		if (!Settings.bForceChunkSize && !ReadSeekFwdDump(nChunkSize, htitmp))
			return false;
	}
	return true;
}
bool CMKVParser::ReadEBMLCues(int hti, QWORD nChunkSize)
{
	CMasterScope scope(*this, nChunkSize);
	if (scope.TooDeep())
		return SkipTooDeep(hti, nChunkSize);
	int htitmp;
	DWORD nCount = 0;
	while (nChunkSize >= 2) { // smallest element: 1 byte ID + 1 byte size
		DWORD nID;
		QWORD nSize;
		WORD nLength = 0;
		if (!GetIDSizeChecked(hti, nID, nSize, nLength, nChunkSize))
			return false;
		const QWORD nElemPos = GetReadPos() - nLength;
		switch (nID)
		{
		case 0xbb: // CuePoint (Master)
			if (nCount > Settings.nTraceMoviEntries && nCount > 25 && nChunkSize >= 4) {
				if (!ScanSilent(nSize, 3)) // not traced, positions only
					return false;
				nCount++;
				break;
			}
			htitmp = OSNodeCreate(hti, nElemPos, "CuePoint #" + ToString(nCount++), ToHexString((BYTE) nID), nSize);
			if (!ReadEBMLCues(htitmp, nSize))
				return false;
			break;
		case 0xb7: // CuePoint CueTrackPositions (Master)
			htitmp = OSNodeCreate(hti, nElemPos, "CueTrackPositions", ToHexString((BYTE) nID), nSize);
			if (!ReadEBMLCues(htitmp, nSize))
				return false;
			break;
		case 0xdb: // CuePoint CueTrackPositions CueReference (Master)
			htitmp = OSNodeCreate(hti, nElemPos, "CueReference", ToHexString((BYTE) nID), nSize);
			if (!ReadEBMLCues(htitmp, nSize))
				return false;
			break;

		case 0xb3: // CueTime
			htitmp = OSNodeCreate(hti, nElemPos, "CueTime " + ToString(GetInt(hti, nSize)), ToHexString((BYTE) nID), nSize);
			break;
		case 0xf7: // CueTrack
			htitmp = OSNodeCreate(hti, nElemPos, "CueTrack " + ToString(GetInt(hti, nSize)), ToHexString((BYTE) nID), nSize);
			break;
		case 0xf1: // CueClusterPosition
			{
				const QWORD nPos = GetReadPos() - nLength;
				const QWORD n = GetInt(hti, nSize);
				if (m_vCuePos.size() < m_nMaxPositions)
					m_vCuePos.push_back(n);
				else
					m_bPositionsCapped = true;
				htitmp = OSNodeCreate(hti, nPos, "CueClusterPosition " + ToString(n), ToHexString((BYTE) nID), nSize);
			}
			break;
		case 0xf0: // CueRelativePosition
			htitmp = OSNodeCreate(hti, nElemPos, "CueRelativePosition " + ToString(GetInt(hti, nSize)), ToHexString((BYTE) nID), nSize);
			break;
		case 0xb2: // CueDuration
			htitmp = OSNodeCreate(hti, nElemPos, "CueDuration " + ToString(GetInt(hti, nSize)), ToHexString((BYTE) nID), nSize);
			break;
		case 0x7853: // CueBlockNumber
			htitmp = OSNodeCreate(hti, nElemPos, "CueBlockNumber " + ToString(GetInt(hti, nSize)), ToHexString((WORD) nID), nSize); // TODO unsigned
			break;
		case 0xea: // CueCodecState
			htitmp = OSNodeCreate(hti, nElemPos, "CueCodecState " + ToString(GetInt(hti, nSize)), ToHexString((BYTE) nID), nSize);
			break;
		case 0x96: // CueRefTime
			htitmp = OSNodeCreate(hti, nElemPos, "CueRefTime " + ToString(GetInt(hti, nSize)), ToHexString((BYTE) nID), nSize);
			break;
		case 0x97: // CueRefCluster
			htitmp = OSNodeCreate(hti, nElemPos, "CueRefCluster " + ToString(GetInt(hti, nSize)), ToHexString((BYTE) nID), nSize);
			break;
		case 0x5f53: // CueRefNumber
			htitmp = OSNodeCreate(hti, nElemPos, "CueRefNumber " + ToString(GetInt(hti, nSize)), ToHexString((WORD) nID), nSize); // TODO unsigned
			break;
		case 0xeb: // CueRefCodecState
			htitmp = OSNodeCreate(hti, nElemPos, "CueRefCodecState " + ToString(GetInt(hti, nSize)), ToHexString((BYTE) nID), nSize);
			break;
		default: // unknown
			if (!ReadEBMLCommon(hti, nID, nLength, nSize))
				return false;
			break;
		}
	}
	if (nChunkSize > 0) {
		htitmp = OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_ERROR, "Chunk Size mismatch!");
		if (!Settings.bForceChunkSize && !ReadSeekFwdDump(nChunkSize, htitmp))
			return false;
	}
	return true;
}
bool CMKVParser::ReadEBMLCluster(int hti, QWORD nChunkSize)
{
	CMasterScope scope(*this, nChunkSize);
	if (scope.TooDeep())
		return SkipTooDeep(hti, nChunkSize);
	int htitmp;
	DWORD nCount = 0;
	while (nChunkSize >= 2) { // smallest element: 1 byte ID + 1 byte size
		DWORD nID;
		QWORD nSize;
		WORD nLength = 0;
		QWORD nBlock;
		if (!GetIDSizeChecked(hti, nID, nSize, nLength, nChunkSize))
			return false;
		const QWORD nElemPos = GetReadPos() - nLength;
		switch (nID)
		{
		case 0x5458: // SilentTracks (Master)
			htitmp = OSNodeCreate(hti, nElemPos, "SilentTracks", ToHexString((WORD) nID), nSize);
			if (!ReadEBMLCluster(htitmp, nSize))
				return false;
			break;
		case 0xa0: { // BlockGroup (Master)
			BlockGroupBegin();
			bool b;
			if (nCount > Settings.nTraceMoviEntries && nCount > 25 && nChunkSize >= 4)
				b = ScanSilent(nSize, 1); // not traced, statistics only
			else {
				htitmp = OSNodeCreate(hti, nElemPos, "BlockGroup #" + ToString(nCount), ToHexString((BYTE) nID), nSize);
				b = ReadEBMLCluster(htitmp, nSize);
			}
			nCount++;
			BlockGroupEnd();
			if (!b)
				return false;
			break; }
		case 0xa175: // BlockAdditions (Master)
			htitmp = OSNodeCreate(hti, nElemPos, "BlockAdditions", ToHexString((WORD) nID), nSize);
			if (!ReadEBMLCluster(htitmp, nSize))
				return false;
			break;
		case 0xa6: // BlockMore (Master)
			htitmp = OSNodeCreate(hti, nElemPos, "BlockMore", ToHexString((BYTE) nID), nSize);
			{
				BlockMoreBegin();
				const bool b = ReadEBMLCluster(htitmp, nSize);
				BlockMoreEnd(htitmp);
				if (!b)
					return false;
			}
			break;
		case 0x8e: // Slices (Master)
			htitmp = OSNodeCreate(hti, nElemPos, "Slices", ToHexString((BYTE) nID), nSize);
			if (!ReadEBMLCluster(htitmp, nSize))
				return false;
			break;
		case 0xe8: // TimeSlice (Master)
			htitmp = OSNodeCreate(hti, nElemPos, "TimeSlice", ToHexString((BYTE) nID), nSize);
			if (!ReadEBMLCluster(htitmp, nSize))
				return false;
			break;
		case 0xc8: // DivX ReferenceFrame (Master)
			htitmp = OSNodeCreate(hti, nElemPos, "DivX ReferenceFrame", ToHexString((BYTE) nID), nSize);
			if (!ReadEBMLCluster(htitmp, nSize))
				return false;
			break;

		case 0xe7: // Timecode
			{
				const QWORD nPos = GetReadPos() - nLength;
				m_nClusterTimecode = GetInt(hti, nSize);
				htitmp = OSNodeCreate(hti, nPos, "Timecode " + ToString(m_nClusterTimecode), ToHexString((BYTE) nID), nSize);
			}
			break;
		case 0xd758: // SilentTrackNumber
			htitmp = OSNodeCreate(hti, nElemPos, "SilentTrackNumber " + ToString(GetInt(hti, nSize)), ToHexString((WORD) nID), nSize); // TODO unsigned
			break;
		case 0xa7: // Position
			htitmp = OSNodeCreate(hti, nElemPos, "Position " + ToString(GetInt(hti, nSize)), ToHexString((BYTE) nID), nSize); // TODO unsigned
			break;
		case 0xab: // PrevSize
			htitmp = OSNodeCreate(hti, nElemPos, "PrevSize " + ToString(GetInt(hti, nSize)), ToHexString((BYTE) nID), nSize); // TODO unsigned
			break;
		case 0xA3: // SimpleBlock
			if (nCount > Settings.nTraceMoviEntries && nCount > 25 && nChunkSize >= 4) {
				if (!ReadBlock(0, nSize, true)) // not traced, statistics only
					return false;
				nCount++;
				break;
			}
			htitmp = OSNodeCreate(hti, nElemPos, "SimpleBlock #" + ToString(nCount++), ToHexString((BYTE) nID), nSize);
			if (!ReadBlock(htitmp, nSize, true))
				return false;
			break;
		case 0xA1: // Block
			if (nCount > Settings.nTraceMoviEntries && nCount > 25 && nChunkSize >= 4) {
				if (!ReadBlock(0, nSize, false)) // not traced, statistics only
					return false;
				nCount++;
				break;
			}
			htitmp = OSNodeCreate(hti, nElemPos, "Block #" + ToString(nCount++), ToHexString((BYTE) nID), nSize);
			if (!ReadBlock(htitmp, nSize, false))
				return false;
			break;
		case 0xA2: // BlockVirtual
			if (nCount > Settings.nTraceMoviEntries && nCount > 25 && nChunkSize >= 4) {
				if (!ReadSeekFwdDump(nSize))
					return false;
				nCount++;
				break;
			}
			htitmp = OSNodeCreate(hti, nElemPos, "BlockVirtual #" + ToString(nCount++), ToHexString((BYTE) nID), nSize);
			nBlock = std::min<QWORD>(nSize, 128);
			if (!ReadSeekFwdDump(nBlock, htitmp))
				return false;
			if (nBlock < nSize && !ReadSeek(nSize - nBlock) )
				return false;
			break;
		case 0xee: // BlockAddID
			m_nBlockAddID = GetInt(hti, nSize);
			htitmp = OSNodeCreate(hti, nElemPos, "BlockAddID " + ToString(m_nBlockAddID), ToHexString((BYTE) nID), nSize);
			break;
		case 0xA5: // BlockAdditional
			htitmp = OSNodeCreate(hti, nElemPos, "BlockAdditional", ToHexString((BYTE) nID), nSize);
			if (!ReadBinaryHead(htitmp, nSize, 4096, m_vBlockAdditional))
				return false;
			m_bBlockAdditional = true;
			m_nBlockAdditionalSize = nSize;
			if (!m_vBlockAdditional.empty())
				DumpBytes(m_vBlockAdditional.data(), (DWORD)std::min<size_t>(m_vBlockAdditional.size(), Settings.nDumpJunkCount), htitmp);
			break;
		case 0x9b: // BlockDuration
			{
				const QWORD nPos = GetReadPos() - nLength;
				m_nGroupDuration = GetInt(hti, nSize);
				m_bGroupDuration = true;
				htitmp = OSNodeCreate(hti, nPos, "BlockDuration " + ToString(m_nGroupDuration), ToHexString((BYTE) nID), nSize);
			}
			break;
		case 0xfa: // ReferencePriority
			htitmp = OSNodeCreate(hti, nElemPos, "ReferencePriority " + ToString(GetInt(hti, nSize)), ToHexString((BYTE) nID), nSize); // TODO unsigned
			break;
		case 0xfb: // ReferenceBlock
			++m_nGroupReferences;
			{
				const QWORD nPos = GetReadPos() - nLength;
				htitmp = OSNodeCreate(hti, nPos, "ReferenceBlock " + ToString(GetSInt(hti, nSize)), ToHexString((BYTE) nID), nSize);
			}
			break;
		case 0xfd: // ReferenceVirtual
			htitmp = OSNodeCreate(hti, nElemPos, "ReferenceVirtual " + ToString(GetInt(hti, nSize)), ToHexString((BYTE) nID), nSize);
			break;
		case 0xA4: // CodecState
			htitmp = OSNodeCreate(hti, nElemPos, "CodecState", ToHexString((BYTE) nID), nSize);
			if (!ReadSeekFwdDump(nSize, htitmp))
				return false;
			break;
		case 0xA275: // DiscardPadding
			{
				const QWORD nPos = GetReadPos() - nLength;
				htitmp = OSNodeCreate(hti, nPos, "DiscardPadding " + ToString(GetSInt(hti, nSize)), ToHexString((WORD) nID), nSize);
			}
			break;
		case 0xcc: // LaceNumber
			htitmp = OSNodeCreate(hti, nElemPos, "LaceNumber " + ToString(GetInt(hti, nSize)), ToHexString((BYTE) nID), nSize); // TODO unsigned
			break;
		case 0xcd: // FrameNumber
			htitmp = OSNodeCreate(hti, nElemPos, "FrameNumber " + ToString(GetInt(hti, nSize)), ToHexString((BYTE) nID), nSize); // TODO unsigned
			break;
		case 0xcb: // BlockAdditionID
			htitmp = OSNodeCreate(hti, nElemPos, "BlockAdditionID " + ToString(GetInt(hti, nSize)), ToHexString((BYTE) nID), nSize); // TODO unsigned
			break;
		case 0xce: // Delay
			htitmp = OSNodeCreate(hti, nElemPos, "Delay " + ToString(GetInt(hti, nSize)), ToHexString((BYTE) nID), nSize); // TODO unsigned
			break;
		case 0xcf: // SliceDuration
			htitmp = OSNodeCreate(hti, nElemPos, "SliceDuration " + ToString(GetInt(hti, nSize)), ToHexString((BYTE) nID), nSize); // TODO unsigned
			break;
		case 0xc9: // ReferenceOffset
			htitmp = OSNodeCreate(hti, nElemPos, "DivX ReferenceOffset " + ToString(GetInt(hti, nSize)), ToHexString((BYTE) nID), nSize); // TODO unsigned
			break;
		case 0xca: // ReferenceTimeCode
			htitmp = OSNodeCreate(hti, nElemPos, "DivX ReferenceTimeCode " + ToString(GetInt(hti, nSize)), ToHexString((BYTE) nID), nSize); // TODO unsigned
			break;
		case 0xAf: // EncryptedBlock
			htitmp = OSNodeCreate(hti, nElemPos, "EncryptedBlock", ToHexString((BYTE) nID), nSize);
			if (!ReadSeekFwdDump(nSize, htitmp))
				return false;
			break;
		default: // unknown
			if (!ReadEBMLCommon(hti, nID, nLength, nSize))
				return false;
			break;
		}
	}
	if (nChunkSize > 0) {
		htitmp = OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_ERROR, "Chunk Size mismatch!");
		if (!Settings.bForceChunkSize && !ReadSeekFwdDump(nChunkSize, htitmp))
			return false;
	}
	return true;
}

bool CMKVParser::ReadEBMLCommon(int hti, DWORD nID, WORD nLength, QWORD nSize)
{
	int htitmp;
	const QWORD nElemPos = GetReadPos() - nLength;

	// TODO der master-Header kann mehrfach in einem File vorkommen (wenn konkateniert wurde)
	switch (nID)
	{
	case 0xec: // Void
		OSNodeCreate(hti, nElemPos, "Void", ToHexString((BYTE) nID), nSize);
		if (!ReadSeekFwdDump(nSize, hti))
			return false;
		break;
	case 0xBF: // CRC-32
		htitmp = OSNodeCreate(hti, nElemPos, "CRC-32", ToHexString((BYTE) nID), nSize);
		if (!ReadCRC32(htitmp, nElemPos, nSize))
			return false;
		break;
	case 0x6786531b: // SignatureSlot
		OSNodeCreate(hti, nElemPos, "SignatureSlot", ToHexString(nID), nSize);
		if (!ReadSeekFwdDump(nSize, hti))
			return false;
		break;
	case 0x8a7e: // SignatureAlgo
		OSNodeCreate(hti, nElemPos, "SignatureAlgo", ToHexString((WORD)nID), nSize);
		// Signature algorithm used(1 = RSA, 2 = elliptic)
		if (!ReadSeekFwdDump(nSize, hti)) // TODO weglassen
			return false;
		break;
	case 0x9a7e: // SignatureHash
		OSNodeCreate(hti, nElemPos, "SignatureHash", ToHexString((WORD) nID), nSize);
		// Hash algorithm used (1=SHA1-160, 2=MD5)
		if (!ReadSeekFwdDump(nSize, hti)) // TODO weglassen
			return false;
		break;
	case 0xa57e: // SignaturePublicKey
		OSNodeCreate(hti, nElemPos, "SignaturePublicKey", ToHexString((WORD) nID), nSize);
		if (!ReadSeekFwdDump(nSize, hti)) 
			return false;
		break;
	case 0xb57e: // Signature
		OSNodeCreate(hti, nElemPos, "Signature", ToHexString((WORD) nID), nSize);
		if (!ReadSeekFwdDump(nSize, hti))
			return false;
		break;
	case 0x5b7e: // SignatureElements
		OSNodeCreate(hti, nElemPos, "SignatureElements", ToHexString((WORD) nID), nSize);
		if (!ReadSeekFwdDump(nSize, hti))
			return false;
		break;
	case 0x7b7e: // SignatureElementList
		OSNodeCreate(hti, nElemPos, "SignatureElementList", ToHexString((WORD) nID), nSize);
		if (!ReadSeekFwdDump(nSize, hti))
			return false;
		break;
	case 0x3265: // SignedElement
		OSNodeCreate(hti, nElemPos, "SignedElement", ToHexString((WORD) nID), nSize);
		if (!ReadSeekFwdDump(nSize, hti))
			return false;
		break;
	default: // unknown
		htitmp = OSNodeCreate(hti, nElemPos, "EBML common Chunk", ToHexString(nID), nSize);
		OSNodeCreateAlert(htitmp, CIOService::EPRIORITY::EP_ERROR, "Unexpected Token!");
		if (!ReadSeekFwdDump(nSize, htitmp))
			return false;
		break;
	}
	return true;
}


bool CMKVParser::GetIDSizeChecked(int hti, DWORD& nID, QWORD& nSize, WORD& nLength, QWORD& nChunkSize)
{
	if (!GetIDSize(hti, nID, nSize, nLength))
		return false;
	m_nLastID = nID;
	m_nLastElemPos = GetReadPos() - nLength;
	m_bLastUnknownSize = false;
	m_bLastClamped = false;
	if (nSize == m_nUnknownSize) {
		const QWORD nMax = (nChunkSize > nLength ? nChunkSize - nLength : 0);
		m_bLastUnknownSize = true;
		if (!IsMasterID(nID)) {
			if (hti)
				OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_ERROR, ElementName(nID) + " at " + ToString(m_nLastElemPos) + ": unknown size is only allowed for master elements, assuming it extends to the end of the parent!");
			nSize = nMax;
		}
		else if (nID == 0x67805318) // Segment: ends at the end of the parent or at the EBML header of a chained segment (checked while parsing)
			nSize = nMax;
		else {
			nSize = FindUnknownSizeEnd(nID, GetReadPos(), nMax, (int)m_vMasters.size());
			if (nID == 0x75b6431f)
				++m_nUnknownSizeClusters;
			else if (hti)
				OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_INFO, ElementName(nID) + " at " + ToString(m_nLastElemPos) + " has an unknown size, ends at " + ToString(GetReadPos() + nSize) + ".");
		}
		m_nLastUnknownEnd = GetReadPos() + nSize;
	}
	else if (nLength > nChunkSize || nSize > nChunkSize - nLength) {
		const QWORD nFileSize = GetReadFileSize();
		const QWORD nPos = GetReadPos();
		const bool bBeyondEOF = (nPos > nFileSize || nSize > nFileSize - nPos);
		// the parent is the file or was itself cut at the end of the file: the element is cut by the truncation only
		const bool bParentCut = (m_nLastElemPos + nChunkSize >= nFileSize) && (m_vMasters.empty() || m_vMasters.back().bClamped);
		if (bBeyondEOF)
			m_bTruncated = true; // element extends beyond the end of the file
		if (bBeyondEOF && bParentCut) {
			const QWORD nMissing = nSize - (nPos < nFileSize ? nFileSize - nPos : 0);
			if (!m_bEOFReported) {
				if (hti)
					m_bEOFReported = true;
				OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_ERROR, ElementName(nID) + " at " + ToString(m_nLastElemPos) + " (size " + ToString(nSize) + ") exceeds the end of the file by "
					+ ToString(nMissing) + " bytes, the file is truncated!");
			}
			else
				OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_INFO, ElementName(nID) + " at " + ToString(m_nLastElemPos) + " is cut by the end of the file (" + ToString(nMissing) + " of "
					+ ToString(nSize) + " bytes missing).");
		}
		else
			OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_ERROR, "Token Size greater Chunk Size!");
		nSize = (nChunkSize > nLength ? nChunkSize - nLength : 0);
		m_bLastClamped = true;
	}
	nChunkSize -= std::min<QWORD>(nChunkSize, nLength + nSize);
	return true;
}

bool CMKVParser::ReadUTF8String(int hti, QWORD nSize, std::string& s) const
{
	s.clear();
	if (nSize > m_nMaxStringSize) {
		OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_WARNING, "String element too large, skipped!");
		return ReadSeekFwdDump(nSize, hti);
	}
	if (nSize == 0)
		return true;
	std::vector<BYTE> buff((size_t)nSize);
	if (!ReadBytes(buff.data(), (DWORD)nSize, hti))
		return false;
	s = ToStringFromUTF8((const char08*)buff.data(), (size_t)nSize);
	return true;
}

bool CMKVParser::GetSize(int hti, QWORD& nSize, WORD& nLength) const
{
	BYTE n = 0;
	BYTE buff[sizeof(nSize)];
	*(QWORD*) buff = 0;
	if ( !ReadBytes(buff, 1, hti) )
		return false;
	if (buff[0] & 0x80) {
		n = 1;
		buff[0] &= 0x7f;
	} else if (buff[0] & 0x40) {
		n = 2;
		buff[0] &= 0x3f;
	}
	else if (buff[0] & 0x20) {
		n = 3;
		buff[0] &= 0x1f;
	}
	else if (buff[0] & 0x10) {
		n = 4;
		buff[0] &= 0x0f;
	}
	else if (buff[0] & 0x08) {
		n = 5;
		buff[0] &= 0x07;
	}
	else if (buff[0] & 0x04) {
		n = 6;
		buff[0] &= 0x03;
	}
	else if (buff[0] & 0x02) {
		n = 7;
		buff[0] &= 0x01;
	}
	else if (buff[0] & 0x01) {
		n = 8;
		buff[0] &= 0x00;
	}
	else {
		OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_ERROR, "Invalid EBML element size (leading byte 0x00)!");
		nLength += 1;
		return false;
	}
	if ( n > 1 && !ReadBytes(&buff[1], n - 1u, hti) )
		return false;
	nLength += n;
	nSize = 0;
	if (n == 1) {
		((BYTE*) &nSize)[0] = buff[0];
	}
	else if (n == 2) {
		((BYTE*) &nSize)[0] = buff[1];
		((BYTE*) &nSize)[1] = buff[0];
	}
	else if (n == 3) {
		((BYTE*) &nSize)[0] = buff[2];
		((BYTE*) &nSize)[1] = buff[1];
		((BYTE*) &nSize)[2] = buff[0];
	}
	else if (n == 4) {
		((BYTE*) &nSize)[0] = buff[3];
		((BYTE*) &nSize)[1] = buff[2];
		((BYTE*) &nSize)[2] = buff[1];
		((BYTE*) &nSize)[3] = buff[0];
	}
	else if (n == 5) {
		((BYTE*) &nSize)[0] = buff[4];
		((BYTE*) &nSize)[1] = buff[3];
		((BYTE*) &nSize)[2] = buff[2];
		((BYTE*) &nSize)[3] = buff[1];
		((BYTE*) &nSize)[4] = buff[0];
	}
	else if (n == 6) {
		((BYTE*) &nSize)[0] = buff[5];
		((BYTE*) &nSize)[1] = buff[4];
		((BYTE*) &nSize)[2] = buff[3];
		((BYTE*) &nSize)[3] = buff[2];
		((BYTE*) &nSize)[4] = buff[1];
		((BYTE*) &nSize)[5] = buff[0];
	}
	else if (n == 7) {
		((BYTE*) &nSize)[0] = buff[6];
		((BYTE*) &nSize)[1] = buff[5];
		((BYTE*) &nSize)[2] = buff[4];
		((BYTE*) &nSize)[3] = buff[3];
		((BYTE*) &nSize)[4] = buff[2];
		((BYTE*) &nSize)[5] = buff[1];
		((BYTE*) &nSize)[6] = buff[0];
	}
	else if (n == 8) {
		((BYTE*) &nSize)[0] = buff[7];
		((BYTE*) &nSize)[1] = buff[6];
		((BYTE*) &nSize)[2] = buff[5];
		((BYTE*) &nSize)[3] = buff[4];
		((BYTE*) &nSize)[4] = buff[3];
		((BYTE*) &nSize)[5] = buff[2];
		((BYTE*) &nSize)[6] = buff[1];
		((BYTE*) &nSize)[7] = buff[0];
	}
	if (nSize == (((QWORD)1) << (7 * n)) - 1) // all value bits set: unknown size
		nSize = m_nUnknownSize;
	return true;
}
QWORD CMKVParser::GetInt(int hti, QWORD n) const
{
	if (n == 0)
		return 0;
	if (n > sizeof(QWORD)) {
		OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_ERROR, "Integer element too large!");
		ReadSeekFwdDump(n, hti);
		return 0;
	}
	QWORD nSize;
	QWORD buff;
	buff = 0;
	if (!ReadBytes(&buff, (DWORD)n, hti))
		return 0;
	nSize = 0;
	if (n == 1) {
		((BYTE*) &nSize)[0] = ((BYTE*) &buff)[0];
	}
	else if (n == 2) {
		((BYTE*) &nSize)[0] = ((BYTE*) &buff)[1];
		((BYTE*) &nSize)[1] = ((BYTE*) &buff)[0];
	}
	else if (n == 3) {
		((BYTE*) &nSize)[0] = ((BYTE*) &buff)[2];
		((BYTE*) &nSize)[1] = ((BYTE*) &buff)[1];
		((BYTE*) &nSize)[2] = ((BYTE*) &buff)[0];
	}
	else if (n == 4) {
		((BYTE*) &nSize)[0] = ((BYTE*) &buff)[3];
		((BYTE*) &nSize)[1] = ((BYTE*) &buff)[2];
		((BYTE*) &nSize)[2] = ((BYTE*) &buff)[1];
		((BYTE*) &nSize)[3] = ((BYTE*) &buff)[0];
	}
	else if (n == 5) {
		((BYTE*) &nSize)[0] = ((BYTE*) &buff)[4];
		((BYTE*) &nSize)[1] = ((BYTE*) &buff)[3];
		((BYTE*) &nSize)[2] = ((BYTE*) &buff)[2];
		((BYTE*) &nSize)[3] = ((BYTE*) &buff)[1];
		((BYTE*) &nSize)[4] = ((BYTE*) &buff)[0];
	}
	else if (n == 6) {
		((BYTE*) &nSize)[0] = ((BYTE*) &buff)[5];
		((BYTE*) &nSize)[1] = ((BYTE*) &buff)[4];
		((BYTE*) &nSize)[2] = ((BYTE*) &buff)[3];
		((BYTE*) &nSize)[3] = ((BYTE*) &buff)[2];
		((BYTE*) &nSize)[4] = ((BYTE*) &buff)[1];
		((BYTE*) &nSize)[5] = ((BYTE*) &buff)[0];
	}
	else if (n == 7) {
		((BYTE*) &nSize)[0] = ((BYTE*) &buff)[6];
		((BYTE*) &nSize)[1] = ((BYTE*) &buff)[5];
		((BYTE*) &nSize)[2] = ((BYTE*) &buff)[4];
		((BYTE*) &nSize)[3] = ((BYTE*) &buff)[3];
		((BYTE*) &nSize)[4] = ((BYTE*) &buff)[2];
		((BYTE*) &nSize)[5] = ((BYTE*) &buff)[1];
		((BYTE*) &nSize)[6] = ((BYTE*) &buff)[0];
	}
	else if (n == 8) {
		((BYTE*) &nSize)[0] = ((BYTE*) &buff)[7];
		((BYTE*) &nSize)[1] = ((BYTE*) &buff)[6];
		((BYTE*) &nSize)[2] = ((BYTE*) &buff)[5];
		((BYTE*) &nSize)[3] = ((BYTE*) &buff)[4];
		((BYTE*) &nSize)[4] = ((BYTE*) &buff)[3];
		((BYTE*) &nSize)[5] = ((BYTE*) &buff)[2];
		((BYTE*) &nSize)[6] = ((BYTE*) &buff)[1];
		((BYTE*) &nSize)[7] = ((BYTE*) &buff)[0];
	}
	return nSize;
}

bool CMKVParser::GetID(int hti, DWORD& nID, WORD& nLength) const
{
	BYTE n = 0;
	BYTE buff[sizeof(nID)];
	*(DWORD*) buff = 0;
	if (!ReadBytes(buff, 1, hti))
		return false;
	if (buff[0] & 0x80) 
		n = 1;
	else if (buff[0] & 0x40) 
		n = 2;
	else if (buff[0] & 0x20) 
		n = 3;
	else if (buff[0] & 0x10) 
		n = 4;
	else {
		OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_ERROR, "Invalid EBML element ID (leading byte 0x" + ToHexString(buff[0]) + ")!");
		nLength += 1;
		return false;
	}
	if (n > 1 && !ReadBytes(&buff[1], n - 1, hti))
		return false;
	nID = *(DWORD*) buff;
	nLength += n;
	return true;
}

/*virtual*/ DWORD CMKVParser::ParserCallback(const std::string& /*sGuid*/, DWORD nSize, const BYTE * /*buffer*/, DWORD /*pos*/, int /*hti*/, const VALUE_STACK& /*vstack*/, DWORD /*nField*/) const
{
	return nSize;
}




/*static*/ bool CMKVParser::Probe(BYTE buffer[12])
{
	FOURCC* fcc = reinterpret_cast<FOURCC*>( buffer ); 
	return (fcc[0] == 0xA3DF451A);
}

