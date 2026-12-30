#include "Helper.h"
#include "FLVParser.h"
#include "CodecNames.h"
#include "FLACParser.h"
#include "OGGParser.h"
#include <cmath>

// Flash Video (FLV version 1, Adobe Flash Video File Format Specification 10.1) incl. Enhanced RTMP/FLV (veovera, v1/v2)

static constexpr DWORD s_fccOpus = 0x4f707573; // 'Opus'
static constexpr DWORD s_fccFLAC = 0x664c6143; // 'fLaC'
static constexpr DWORD s_fccMP4A = 0x6d703461; // 'mp4a'
static constexpr DWORD s_fccMP3 = 0x2e6d7033; // '.mp3'
static constexpr DWORD s_fccAC3 = 0x61632d33; // 'ac-3'
static constexpr DWORD s_fccEAC3 = 0x65632d33; // 'ec-3'
static constexpr DWORD s_fccAVC1 = 0x61766331; // 'avc1'
static constexpr DWORD s_fccHVC1 = 0x68766331; // 'hvc1'
static constexpr DWORD s_fccVVC1 = 0x76766331; // 'vvc1'
static constexpr DWORD s_fccAV01 = 0x61763031; // 'av01'
static constexpr DWORD s_fccVP09 = 0x76703039; // 'vp09'
static constexpr DWORD s_fccVP08 = 0x76703038; // 'vp08'

static int FLVSI24(const BYTE* p)
{
	const DWORD v = CFLACParser::BE24(p);
	return (v & 0x800000) ? (int)v - 0x1000000 : (int)v;
}

CFLVParser::CFLVParser( CIOService& ioservice ) : CParser(ioservice)
{
}

/*static*/ bool CFLVParser::Probe(const BYTE buffer[12])
{
	return buffer[0] == 'F' && buffer[1] == 'L' && buffer[2] == 'V' && buffer[3] == 1;
}

bool CFLVParser::ReadAt(QWORD nPos, void* p, DWORD n)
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
	m_nWinLen = (DWORD)std::min<QWORD>(m_nWindowSize, nFileSize - m_nWinPos);
	if (!SetReadPos(m_nWinPos) || !ReadBytes(m_vWin.data(), m_nWinLen, 0, false)) {
		m_nWinLen = 0;
		return false;
	}
	memcpy(p, m_vWin.data(), n);
	return true;
}

// -------------------------------------------------------------------------------------------------------------------------
// names

/*static*/ std::string CFLVParser::SoundFormatName(DWORD n)
{
	static constexpr const char* s_aNames[] = { "Linear PCM, platform endian", "ADPCM", "MP3", "Linear PCM, little endian", "Nellymoser 16 kHz mono",
		"Nellymoser 8 kHz mono", "Nellymoser", "G.711 A-law", "G.711 mu-law", "ExHeader (Enhanced FLV)", "AAC", "Speex", "reserved", "reserved",
		"MP3 8 kHz", "Device-specific sound" };
	return ToString(n) + " (" + (n < 16 ? s_aNames[n] : "invalid") + ")";
}

/*static*/ std::string CFLVParser::VideoCodecName(DWORD n)
{
	const char* s = "reserved";
	switch (n) {
	case 1: s = "JPEG (currently unused)"; break;
	case 2: s = "Sorenson H.263"; break;
	case 3: s = "Screen video"; break;
	case 4: s = "On2 VP6"; break;
	case 5: s = "On2 VP6 with alpha channel"; break;
	case 6: s = "Screen video version 2"; break;
	case 7: s = "AVC (H.264)"; break;
	case 12: s = "HEVC (H.265, unofficial extension)"; break;
	default: break;
	}
	return ToString(n) + " (" + s + ")";
}

/*static*/ std::string CFLVParser::FourCCName(DWORD fcc)
{
	BYTE b[4] = { (BYTE)(fcc >> 24), (BYTE)(fcc >> 16), (BYTE)(fcc >> 8), (BYTE)fcc };
	const char* s = codec::IsoSampleEntryName(codec::LE32(b)); // shared table (CodecNames.h), fcc is big endian here
	if (fcc == 0x6d703461) // 'mp4a': Enhanced RTMP carries AAC only, there is no esds
		s = "AAC";
	return "'" + CFLACParser::AsciiText(b, 4) + "'" + (s ? std::string(" (") + s + ")" : std::string(" (unknown)"));
}

// -------------------------------------------------------------------------------------------------------------------------
// AMF0

/*static*/ std::string CFLVParser::AMFTypeName(BYTE nType)
{
	static constexpr const char* s_aNames[] = { "number", "boolean", "string", "object", "movieclip", "null", "undefined", "reference", "ECMA array",
		"object end", "strict array", "date", "long string", "unsupported", "recordset", "XML document", "typed object", "AMF3 switch" };
	return nType < sizeof(s_aNames) / sizeof(s_aNames[0]) ? std::string(s_aNames[nType]) : "type " + ToString((unsigned)nType);
}

/*static*/ std::string CFLVParser::AMFNumber(double f)
{
	if (std::isnan(f))
		return "NaN";
	if (f == floor(f) && fabs(f) < 1e15)
		return ToString((long long)f);
	std::string s = CFLACParser::Fixed(f, 6);
	while (!s.empty() && s.back() == '0')
		s.pop_back();
	if (!s.empty() && s.back() == '.')
		s.pop_back();
	return s;
}

/*static*/ std::string CFLVParser::AMFString(const std::string& s)
{
	return CFLACParser::Utf8Text(reinterpret_cast<const BYTE*>(s.data()), s.size(), 256);
}

/*static*/ const CFLVParser::AMFVALUE* CFLVParser::AMFFind(const AMFVALUE& v, const char* sKey)
{
	if (v.nType != 3 && v.nType != 8 && v.nType != 16)
		return nullptr;
	for (size_t i = 0; i < v.vKeys.size() && i < v.vValues.size(); ++i) {
		if (v.vKeys[i] == sKey)
			return &v.vValues[i];
	}
	return nullptr;
}

bool CFLVParser::METADATA::Number(const char* sKey, double& f) const
{
	const AMFVALUE* p = Get(sKey);
	if (!p || (p->nType != 0 && p->nType != 1))
		return false;
	f = (p->nType == 0 ? p->f : (p->b ? 1.0 : 0.0));
	return !std::isnan(f);
}

bool CFLVParser::ParseAMFProperties(const BYTE* p, DWORD n, DWORD& pos, AMFVALUE& v, DWORD nDepth, std::string& sError, DWORD nExpected)
{
	for (;;) {
		if (pos == n && nExpected != 0xffffffff && v.vKeys.size() >= nExpected)
			return true; // ECMA array without object end marker at the end of the data, tolerated
		if (n - pos < 3) {
			sError = "truncated (property name)";
			return false;
		}
		const DWORD nLen = CFLACParser::BE16(p + pos);
		if (nLen == 0 && p[pos + 2] == 9) {
			pos += 3;
			return true;
		}
		if (n - pos - 2 < nLen) {
			sError = "truncated (property name)";
			return false;
		}
		v.vKeys.push_back(std::string(reinterpret_cast<const char*>(p + pos + 2), nLen));
		pos += 2 + nLen;
		v.vValues.emplace_back();
		if (!ParseAMF(p, n, pos, v.vValues.back(), nDepth + 1, sError))
			return false;
	}
}

bool CFLVParser::ParseAMF(const BYTE* p, DWORD n, DWORD& pos, AMFVALUE& v, DWORD nDepth, std::string& sError)
{
	if (nDepth > m_nMaxAMFDepth) {
		sError = "nesting deeper than " + ToString(m_nMaxAMFDepth) + " levels";
		return false;
	}
	if (++m_nAMFEntries > m_nMaxAMFEntries) {
		sError = "more than " + ToString(m_nMaxAMFEntries) + " values";
		return false;
	}
	if (pos >= n) {
		sError = "truncated";
		return false;
	}
	v.nType = p[pos++];
	switch (v.nType) {
	case 0: { // number
		if (n - pos < 8) {
			sError = "truncated (number)";
			return false;
		}
		const QWORD q = CFLACParser::BE64(p + pos);
		memcpy(&v.f, &q, sizeof(v.f));
		pos += 8;
		return true;
	}
	case 1: // boolean
		if (n - pos < 1) {
			sError = "truncated (boolean)";
			return false;
		}
		v.b = p[pos++] != 0;
		return true;
	case 2: // string
	case 12: // long string
	case 15: { // XML document
		const DWORD nLenSize = (v.nType == 2 ? 2u : 4u);
		if (n - pos < nLenSize) {
			sError = "truncated (string length)";
			return false;
		}
		const DWORD nLen = (nLenSize == 2 ? CFLACParser::BE16(p + pos) : CFLACParser::BE32(p + pos));
		pos += nLenSize;
		if (n - pos < nLen) {
			sError = "truncated (string)";
			return false;
		}
		v.s.assign(reinterpret_cast<const char*>(p + pos), nLen);
		pos += nLen;
		return true;
	}
	case 3: // object
		return ParseAMFProperties(p, n, pos, v, nDepth, sError, 0xffffffff);
	case 5: // null
	case 6: // undefined
	case 13: // unsupported
		return true;
	case 7: // reference
		if (n - pos < 2) {
			sError = "truncated (reference)";
			return false;
		}
		v.f = CFLACParser::BE16(p + pos);
		pos += 2;
		return true;
	case 8: { // ECMA array
		if (n - pos < 4) {
			sError = "truncated (ECMA array count)";
			return false;
		}
		const DWORD nCount = CFLACParser::BE32(p + pos);
		pos += 4;
		v.f = nCount;
		return ParseAMFProperties(p, n, pos, v, nDepth, sError, nCount);
	}
	case 10: { // strict array
		if (n - pos < 4) {
			sError = "truncated (strict array count)";
			return false;
		}
		const DWORD nCount = CFLACParser::BE32(p + pos);
		pos += 4;
		if (nCount > n - pos) {
			sError = "strict array count " + ToString(nCount) + " exceeds the data";
			return false;
		}
		for (DWORD i = 0; i < nCount; ++i) {
			v.vValues.emplace_back();
			if (!ParseAMF(p, n, pos, v.vValues.back(), nDepth + 1, sError))
				return false;
		}
		return true;
	}
	case 11: // date: double (ms since 1970) + SI16 time zone
		if (n - pos < 10) {
			sError = "truncated (date)";
			return false;
		}
		{
			const QWORD q = CFLACParser::BE64(p + pos);
			memcpy(&v.f, &q, sizeof(v.f));
			v.nTimeZone = (short)CFLACParser::BE16(p + pos + 8);
		}
		pos += 10;
		return true;
	case 16: { // typed object
		if (n - pos < 2 || n - pos - 2 < CFLACParser::BE16(p + pos)) {
			sError = "truncated (class name)";
			return false;
		}
		const DWORD nLen = CFLACParser::BE16(p + pos);
		v.s.assign(reinterpret_cast<const char*>(p + pos + 2), nLen);
		pos += 2 + nLen;
		return ParseAMFProperties(p, n, pos, v, nDepth, sError, 0xffffffff);
	}
	case 17:
		sError = "AMF3 value (avmplus-object marker 0x11), not decoded";
		return false;
	default:
		sError = "unknown or reserved AMF0 type " + ToString((unsigned)v.nType);
		return false;
	}
}

void CFLVParser::ShowAMF(int hti, const std::string& sName, const AMFVALUE& v, DWORD nDepth)
{
	const std::string sPrefix = sName.empty() ? std::string() : sName + ": ";
	switch (v.nType) {
	case 0:
		OSNodeCreateValue(hti, sPrefix + AMFNumber(v.f));
		break;
	case 1:
		OSNodeCreateValue(hti, sPrefix + (v.b ? "true" : "false"));
		break;
	case 2:
	case 12:
	case 15:
		OSNodeCreateValue(hti, sPrefix + "\"" + AMFString(v.s) + "\"" + (v.nType != 2 ? " (" + AMFTypeName(v.nType) + ")" : std::string()));
		break;
	case 5:
		OSNodeCreateValue(hti, sPrefix + "null");
		break;
	case 6:
		OSNodeCreateValue(hti, sPrefix + "undefined");
		break;
	case 13:
		OSNodeCreateValue(hti, sPrefix + "unsupported");
		break;
	case 7:
		OSNodeCreateValue(hti, sPrefix + "reference #" + AMFNumber(v.f));
		break;
	case 11: {
		std::string s = sPrefix + "date " + AMFNumber(v.f) + " ms";
		if (!std::isnan(v.f) && std::fabs(v.f) < 1e16)
			s += " (" + FormatUTCDateTime((long long)std::floor(v.f / 1000.0)) + " UTC)"; // floor: dates before 1970 with a millisecond remainder
		if (v.nTimeZone != 0)
			s += ", time zone " + ToString((int)v.nTimeZone) + " min";
		const int h = OSNodeCreateValue(hti, s);
		if (v.nTimeZone != 0)
			OSNodeCreateAlert(h, CIOService::EPRIORITY::EP_INFO, "AMF0 date time zone is reserved and should be 0.");
		break;
	}
	case 10: {
		bool bSimple = true;
		for (const AMFVALUE& i : v.vValues)
			bSimple &= (i.nType == 0 || i.nType == 1 || i.nType == 2 || i.nType == 5 || i.nType == 6);
		std::string s = sPrefix + "(strict array, " + ToString(v.vValues.size()) + " entries)";
		const size_t nShow = (Settings.nVerbosity >= 4 ? 1000u : m_nMaxArrayShown);
		if (bSimple) {
			for (size_t i = 0; i < v.vValues.size() && i < nShow; ++i) {
				const AMFVALUE& e = v.vValues[i];
				s += (i ? ", " : " ") + (e.nType == 0 ? AMFNumber(e.f) : e.nType == 1 ? std::string(e.b ? "true" : "false") : e.nType == 2 ? "\"" + AMFString(e.s) + "\"" : std::string("null"));
			}
			if (v.vValues.size() > nShow)
				s += ", ...";
			OSNodeCreateValue(hti, s);
		} else {
			const int h = OSNodeCreateValue(hti, s);
			for (size_t i = 0; i < v.vValues.size() && i < nShow; ++i)
				ShowAMF(h, "[" + ToString(i) + "]", v.vValues[i], nDepth + 1);
			if (v.vValues.size() > nShow)
				OSNodeCreateValue(h, "... " + ToString(v.vValues.size() - nShow) + " more entries");
		}
		break;
	}
	case 3:
	case 8:
	case 16: {
		std::string s = sPrefix + "(" + AMFTypeName(v.nType);
		if (v.nType == 16)
			s += " '" + AMFString(v.s) + "'";
		s += ", " + ToString(v.vKeys.size()) + " properties";
		if (v.nType == 8 && (DWORD)v.f != v.vKeys.size())
			s += ", declared count " + AMFNumber(v.f);
		const int h = OSNodeCreateValue(hti, s + ")");
		const size_t nShow = (Settings.nVerbosity >= 4 ? 10000u : m_nMaxPropertiesShown);
		for (size_t i = 0; i < v.vKeys.size() && i < v.vValues.size() && i < nShow; ++i)
			ShowAMF(h, AMFString(v.vKeys[i]), v.vValues[i], nDepth + 1);
		if (v.vKeys.size() > nShow)
			OSNodeCreateValue(h, "... " + ToString(v.vKeys.size() - nShow) + " more properties");
		break;
	}
	default:
		OSNodeCreateValue(hti, sPrefix + AMFTypeName(v.nType));
		break;
	}
}

void CFLVParser::DecodeScriptData(int hti, const BYTE* p, DWORD n, bool bShow)
{
	m_nAMFEntries = 0;
	DWORD pos = 0;
	std::string sError;
	AMFVALUE vName;
	if (!ParseAMF(p, n, pos, vName, 0, sError)) {
		if (bShow)
			OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_ERROR, "Invalid script data: " + sError + "!");
		return;
	}
	if (vName.nType != 2 && bShow)
		OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_WARNING, "The first value is not a string (" + AMFTypeName(vName.nType) + ")!");
	AMFVALUE vValue;
	bool bOk = false;
	if (pos < n)
		bOk = ParseAMF(p, n, pos, vValue, 0, sError);
	else
		sError = "no value";
	if (bShow) {
		ShowAMF(hti, vName.nType == 2 ? AMFString(vName.s) : "(name)", vValue, 0);
		if (!bOk) {
			if (vValue.nType == 17 || sError.find("AMF3") != std::string::npos)
				OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_INFO, "Script data contains " + sError + ".");
			else
				OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_ERROR, "Invalid script data: " + sError + ", decoded values are shown!");
		} else if (pos < n) {
			// more name/value pairs may follow (e.g. onCuePoint), show them as well
			DWORD nMore = 0;
			while (pos < n && nMore < 16) {
				AMFVALUE v;
				if (!ParseAMF(p, n, pos, v, 0, sError)) {
					OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_WARNING, ToString(n - pos) + " bytes after the script data could not be decoded: " + sError + "!");
					break;
				}
				ShowAMF(hti, "(additional value)", v, 0);
				++nMore;
			}
		}
	}
	if (vName.nType == 2 && vName.s == "onMetaData" && !m_Meta.bValid && (vValue.nType == 8 || vValue.nType == 3)) {
		m_Meta.v = std::move(vValue);
		m_Meta.bValid = true;
	}
}

// -------------------------------------------------------------------------------------------------------------------------
// codec configurations (mostly the same as in MKVParser.cpp)

/*static*/ int CFLVParser::H26xCodecOf(DWORD fcc)
{
	if (fcc == s_fccAVC1)
		return (int)codec::EH26x::Avc;
	if (fcc == s_fccHVC1)
		return (int)codec::EH26x::Hevc;
	if (fcc == s_fccVVC1)
		return (int)codec::EH26x::Vvc;
	return -1;
}

void CFLVParser::DecodeH26xConfig(int hti, codec::EH26x e, const BYTE* p, DWORD n)
{
	codec::CCodecOutput out;
	codec::H26xInfo info;
	const std::span<const BYTE> s(p, n);
	if (e == codec::EH26x::Avc)
		codec::DecodeAvcC(s, out, &info);
	else if (e == codec::EH26x::Hevc)
		codec::DecodeHvcC(s, out, &info);
	else
		codec::DecodeVvcC(s, out, &info);
	EmitCodecOutput(hti, out);
	if (m_nWidth == 0 && info.nWidth && info.nHeight) {
		m_nWidth = info.nWidth;
		m_nHeight = info.nHeight;
	}
}

void CFLVParser::DecodeAudioSpecificConfig(int hti, const BYTE* p, DWORD n)
{
	if (n < 2) {
		OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_ERROR, "AudioSpecificConfig too short!");
		return;
	}
	codec::CCodecOutput out;
	codec::AacConfig c;
	codec::DecodeAudioSpecificConfig(std::span<const BYTE>(p, n), out, nullptr, &c);
	EmitCodecOutput(hti, out);
	if (m_nAudioRate == 0 && c.bValid) {
		m_bAACCore = (!c.bSbr && (c.nAot == 1 || c.nAot == 2 || c.nAot == 4));
		m_nAudioRate = (c.bSbr && c.nExtSampleRate ? c.nExtSampleRate : c.nSampleRate);
		m_nAudioChannels = (c.bPs && c.nChannelConfig == 1 ? 2 : c.nChannelConfig);
	}
}
bool CFLVParser::DecodeMPAHeader(int hti, const BYTE* p, DWORD n)
{
	if (n < 4 || p[0] != 0xff || (p[1] & 0xe0) != 0xe0) {
		OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_WARNING, "No MPEG audio frame header at the start of the data!");
		return false;
	}
	codec::MpaHeader h; // CodecAudio.h
	if (!codec::ParseMpaHeader(p, h)) {
		OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_WARNING, "Invalid MPEG audio frame header!");
		return false;
	}
	static constexpr const char* s_aLayer[] = { "reserved", "Layer I", "Layer II", "Layer III" };
	OSNodeCreateValue(hti, "MPEG audio frame header: " + std::string(codec::MpaVersionName(h.nVersion)) + " " + s_aLayer[h.nLayer & 3] + ", " + (h.bFree ? std::string("free format") : ToString(h.nBitrate) + " kbit/s")
		+ ", " + ToString(h.nSampleRate) + " Hz, " + codec::MpaModeName(h.nMode) + (h.bCRC ? ", CRC protected" : "") + (h.bPadding ? ", padding" : ""));
	if (m_nAudioRate == 0) {
		m_nAudioRate = h.nSampleRate;
		m_nAudioChannels = h.nChannels;
	}
	return true;
}
void CFLVParser::DecodeAudio(int hti, const BYTE* p, DWORD n, DWORD nSize, bool bShow)
{
	if (!bShow)
		return;
	if (n == 0) {
		OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_ERROR, "Empty audio tag!");
		return;
	}
	const DWORD nFormat = p[0] >> 4;
	if (nFormat == 9) { // Enhanced audio
		static constexpr const char* s_aType[] = { "SequenceStart", "CodedFrames", "SequenceEnd", "reserved", "MultichannelConfig", "Multitrack", "reserved", "ModEx",
			"reserved", "reserved", "reserved", "reserved", "reserved", "reserved", "reserved", "reserved" };
		const DWORD nType = p[0] & 0x0fu;
		std::string s = "Enhanced audio: packet type " + ToString(nType) + " (" + s_aType[nType] + ")";
		if (nType == 7) {
			OSNodeCreateValue(hti, s + ", not decoded");
			return;
		}
		if (nType == 5) {
			OSNodeCreateValue(hti, s);
			DecodeMultitrack(hti, p, n, nSize, false);
			return;
		}
		if (n < 5) {
			OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_ERROR, "Enhanced audio tag truncated!");
			return;
		}
		const DWORD fcc = CFLACParser::BE32(p + 1);
		OSNodeCreateValue(hti, s + ", FourCC " + FourCCName(fcc));
		DecodeEnhancedAudio(hti, nType, fcc, p + 5, n - 5);
		return;
	}
	static constexpr DWORD s_aRate[] = { 5512, 11025, 22050, 44100 };
	OSNodeCreateValue(hti, "Audio: sound format " + SoundFormatName(nFormat) + ", " + ToString(s_aRate[(p[0] >> 2) & 3]) + " Hz, " + ((p[0] & 2) ? "16 bit" : "8 bit") + ", " + ((p[0] & 1) ? "stereo" : "mono")
		+ ", " + ToString(nSize - 1) + " bytes of audio data");
	if (nFormat == 10) {
		if (n < 2) {
			OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_ERROR, "AAC tag truncated!");
			return;
		}
		OSNodeCreateValue(hti, "AAC packet type " + ToString((unsigned)p[1]) + (p[1] == 0 ? " (sequence header)" : p[1] == 1 ? " (raw)" : " (invalid)"));
		if (p[1] == 0)
			DecodeAudioSpecificConfig(hti, p + 2, n - 2);
		if ((p[0] & 0x0f) != 0x0f)
			OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_INFO, "For AAC rate, size and type should be 44 kHz, 16 bit, stereo (0xaf).");
	} else if ((nFormat == 2 || nFormat == 14) && !m_bMPAShown && n > 1)
		m_bMPAShown = DecodeMPAHeader(hti, p + 1, n - 1);
	else if (nFormat == 11 && (p[0] & 0x0f) != 0x06)
		OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_INFO, "For Speex rate, size and type should be 5.5 kHz, 16 bit, mono.");
}

void CFLVParser::DecodeVideo(int hti, const BYTE* p, DWORD n, DWORD nSize, bool bShow)
{
	if (!bShow)
		return;
	if (n == 0) {
		OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_ERROR, "Empty video tag!");
		return;
	}
	static constexpr const char* s_aFrameType[] = { "reserved", "keyframe", "inter frame", "disposable inter frame", "generated keyframe", "video info/command frame", "reserved", "reserved",
		"reserved", "reserved", "reserved", "reserved", "reserved", "reserved", "reserved", "reserved" };
	if (p[0] & 0x80) { // Enhanced video
		static constexpr const char* s_aType[] = { "SequenceStart", "CodedFrames", "SequenceEnd", "CodedFramesX", "Metadata", "MPEG2TSSequenceStart", "Multitrack", "ModEx",
			"reserved", "reserved", "reserved", "reserved", "reserved", "reserved", "reserved", "reserved" };
		const DWORD nFrameType = (p[0] >> 4) & 7u, nType = p[0] & 0x0fu;
		std::string s = "Enhanced video: frame type " + ToString(nFrameType) + " (" + s_aFrameType[nFrameType] + "), packet type " + ToString(nType) + " (" + s_aType[nType] + ")";
		if (nType != 4 && nFrameType == 5) {
			OSNodeCreateValue(hti, s + (n >= 2 ? ", command " + ToString((unsigned)p[1]) + (p[1] == 0 ? " (start seek)" : p[1] == 1 ? " (end seek)" : "") : std::string()));
			return;
		}
		if (nType == 7) {
			OSNodeCreateValue(hti, s + ", not decoded");
			return;
		}
		if (nType == 6) {
			OSNodeCreateValue(hti, s);
			DecodeMultitrack(hti, p, n, nSize, true);
			return;
		}
		if (n < 5) {
			OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_ERROR, "Enhanced video tag truncated!");
			return;
		}
		const DWORD fcc = CFLACParser::BE32(p + 1);
		const BYTE* q = p + 5;
		const DWORD m = n - 5;
		if (nType == 1 && (fcc == s_fccAVC1 || fcc == s_fccHVC1) && m >= 3)
			s += ", composition time offset " + ToString(FLVSI24(q)) + " ms";
		OSNodeCreateValue(hti, s + ", FourCC " + FourCCName(fcc));
		DecodeEnhancedVideo(hti, nType, fcc, q, m);
		return;
	}
	const DWORD nFrameType = p[0] >> 4, nCodec = p[0] & 0x0fu;
	std::string s = "Video: frame type " + ToString(nFrameType) + " (" + s_aFrameType[nFrameType] + "), codec " + VideoCodecName(nCodec);
	if (nFrameType == 5) {
		OSNodeCreateValue(hti, s + (n >= 2 ? ", command " + ToString((unsigned)p[1]) + (p[1] == 0 ? " (start of client-side seeking video frame sequence)" : p[1] == 1 ? " (end of client-side seeking video frame sequence)" : "") : std::string()));
		return;
	}
	if (nCodec == 7 || nCodec == 12) {
		if (n < 5) {
			OSNodeCreateValue(hti, s);
			OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_ERROR, "AVC video tag truncated!");
			return;
		}
		OSNodeCreateValue(hti, s + ", AVC packet type " + ToString((unsigned)p[1]) + (p[1] == 0 ? " (sequence header)" : p[1] == 1 ? " (NALU)" : p[1] == 2 ? " (end of sequence)" : " (invalid)")
			+ ", composition time offset " + ToString(FLVSI24(p + 2)) + " ms");
		if (p[1] == 0) {
			DecodeH26xConfig(hti, nCodec == 7 ? codec::EH26x::Avc : codec::EH26x::Hevc, p + 5, n - 5);
			if (FLVSI24(p + 2) != 0)
				OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_WARNING, "Composition time of a sequence header should be 0!");
		}
	} else if ((nCodec == 4 || nCodec == 5) && n >= 2)
		OSNodeCreateValue(hti, s + ", horizontal adjustment " + ToString((unsigned)(p[1] >> 4)) + ", vertical adjustment " + ToString((unsigned)(p[1] & 0x0f)));
	else
		OSNodeCreateValue(hti, s);
}

void CFLVParser::DecodeEnhancedAudio(int hti, DWORD nType, DWORD fcc, const BYTE* q, DWORD m)
{
	if (nType == 0) {
		if (fcc == s_fccOpus) {
			codec::CCodecOutput out;
			codec::AudioInfo inf;
			codec::DecodeOpusHead(std::span<const BYTE>(q, m), out, &inf);
			EmitCodecOutput(hti, out);
			if (m_nAudioRate == 0 && inf.nChannels) {
				m_nAudioRate = 48000;
				m_nAudioChannels = inf.nChannels;
			}
		} else if (fcc == s_fccFLAC) {
			CFLACParser flac(io);
			DWORD o = 0;
			if (m >= 4 && memcmp(q, "fLaC", 4) == 0)
				o = 4;
			if (m - o == 34) // bare STREAMINFO
				flac.DecodeMetadataBlock(hti, 0, q + o, 34);
			else {
				bool bLast = false;
				for (DWORD i = 0; !bLast && m - o >= 4 && i < 64; ++i) {
					bLast = (q[o] & 0x80) != 0;
					const BYTE nBlock = (BYTE)(q[o] & 0x7f);
					const DWORD nLen = std::min<DWORD>(CFLACParser::BE24(q + o + 1), m - o - 4);
					const int h = OSNodeCreateValue(hti, CFLACParser::BlockTypeName(nBlock) + " metadata block, " + ToString(nLen) + " bytes");
					flac.DecodeMetadataBlock(h, nBlock, q + o + 4, nLen);
					o += 4 + nLen;
				}
			}
			if (m_nAudioRate == 0 && flac.GetStreamInfo().bValid) {
				m_nAudioRate = flac.GetStreamInfo().nSampleRate;
				m_nAudioChannels = flac.GetStreamInfo().nChannels;
			}
		} else if (fcc == s_fccMP4A)
			DecodeAudioSpecificConfig(hti, q, m);
		else
			OSNodeCreateValue(hti, "Configuration: " + ToString(m) + " bytes (not decoded)");
	} else if (nType == 1 && fcc == s_fccMP3 && !m_bMPAShown)
		m_bMPAShown = DecodeMPAHeader(hti, q, m);
	else if (nType == 4 && m >= 2) {
		if (m_nMCChannels == 0)
			m_nMCChannels = q[1];
		OSNodeCreateValue(hti, "Channel order " + ToString((unsigned)q[0]) + (q[0] == 0 ? " (unspecified)" : q[0] == 1 ? " (native)" : q[0] == 2 ? " (custom)" : " (reserved)") + ", channel count " + ToString((unsigned)q[1]));
	}
}

void CFLVParser::DecodeEnhancedVideo(int hti, DWORD nType, DWORD fcc, const BYTE* q, DWORD m)
{
	if (nType == 0) {
		if (H26xCodecOf(fcc) >= 0)
			DecodeH26xConfig(hti, (codec::EH26x)H26xCodecOf(fcc), q, m);
		else if (fcc == s_fccAV01 || fcc == s_fccVP09 || fcc == s_fccVP08) { // av1C / vpcC (FFmpeg writes vpcC with the FullBox version/flags) by the shared codec module
			std::unique_ptr<codec::CVideoStream> st = codec::CreateVideoStream(fcc == s_fccAV01 ? codec::EVideo::Av1 : fcc == s_fccVP09 ? codec::EVideo::Vp9 : codec::EVideo::Vp8);
			codec::CCodecOutput out;
			st->Config(std::span<const BYTE>(q, m), &out);
			EmitCodecOutput(hti, out);
		}
		else
			OSNodeCreateValue(hti, "Configuration: " + ToString(m) + " bytes (not decoded)");
	} else if (nType == 4)
		DecodeScriptData(hti, q, m, true);
}

void CFLVParser::DecodeMultitrack(int hti, const BYTE* p, DWORD n, DWORD nSize, bool bVideo)
{
	if (n < 2) {
		OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_ERROR, "Multitrack packet truncated!");
		return;
	}
	static constexpr const char* s_aMT[] = { "OneTrack", "ManyTracks", "ManyTracksManyCodecs" };
	const DWORD nMT = p[1] >> 4, nPacket = p[1] & 0x0fu;
	if (nMT > 2) {
		OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_ERROR, "Invalid multitrack type " + ToString(nMT) + "!");
		return;
	}
	DWORD o = 2, fcc = 0;
	if (nMT != 2) {
		if (n < 6) {
			OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_ERROR, "Multitrack packet truncated!");
			return;
		}
		fcc = CFLACParser::BE32(p + 2);
		o = 6;
	}
	OSNodeCreateValue(hti, "Multitrack type " + ToString(nMT) + " (" + s_aMT[nMT] + "), packet type " + ToString(nPacket) + (nMT != 2 ? ", FourCC " + FourCCName(fcc) : std::string()));
	if (nPacket == 7 || (bVideo ? nPacket == 6 : nPacket == 5)) {
		OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_ERROR, "Invalid packet type inside a multitrack packet!");
		return;
	}
	const bool bComplete = (n >= nSize);
	DWORD k = 0;
	for (; o < n && k < m_nMaxTracks; ++k) {
		if (nMT == 2) {
			if (o + 4 > n)
				break;
			fcc = CFLACParser::BE32(p + o);
			o += 4;
		}
		if (o >= n)
			break;
		const DWORD nId = p[o++];
		DWORD nDecl = nSize - o, nLen = n - o;
		if (nMT != 0) {
			if (o + 3 > n)
				break;
			nDecl = CFLACParser::BE24(p + o);
			o += 3;
			nLen = std::min<DWORD>(nDecl, n - o);
		}
		if (k < m_nMaxTracksShown) {
			std::string s = "Track " + ToString(nId) + ": FourCC " + FourCCName(fcc) + ", " + ToString(nDecl) + " bytes";
			if (bVideo && nPacket == 1 && (fcc == s_fccAVC1 || fcc == s_fccHVC1) && nLen >= 3)
				s += ", composition time offset " + ToString(FLVSI24(p + o)) + " ms";
			const int h = OSNodeCreateValue(hti, s);
			if (bComplete && nDecl > n - o)
				OSNodeCreateAlert(h, CIOService::EPRIORITY::EP_ERROR, "Track data exceeds the tag!");
			if (bVideo)
				DecodeEnhancedVideo(h, nPacket, fcc, p + o, nLen);
			else
				DecodeEnhancedAudio(h, nPacket, fcc, p + o, nLen);
		}
		if (nMT == 0)
			break;
		if (nDecl > n - o) // further tracks were not read
			break;
		o += nDecl;
	}
	if (k > m_nMaxTracksShown)
		OSNodeCreateValue(hti, "... " + ToString(k - m_nMaxTracksShown) + " more tracks not shown");
	if (bComplete && nMT != 0 && k < m_nMaxTracks && o != n)
		OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_WARNING, "Multitrack packet: " + ToString(n > o ? n - o : 0) + " bytes after the last track!");
}

void CFLVParser::CollectMultitrack(QWORD nData, DWORD nSize, std::vector<std::pair<DWORD, DWORD>>& v)
{
	BYTE b[4];
	if (nSize < 2 || !ReadAt(nData, b, 2))
		return;
	const DWORD nMT = b[1] >> 4;
	if (nMT > 2)
		return;
	DWORD o = 2, fcc = 0;
	if (nMT != 2) {
		if (nSize < 6 || !ReadAt(nData + 2, b, 4))
			return;
		fcc = CFLACParser::BE32(b);
		o = 6;
	}
	for (DWORD k = 0; o < nSize && k < m_nMaxTracks; ++k) {
		if (nMT == 2) {
			if (o + 4 > nSize || !ReadAt(nData + o, b, 4))
				break;
			fcc = CFLACParser::BE32(b);
			o += 4;
		}
		if (o >= nSize || !ReadAt(nData + o, b, 1))
			break;
		v.push_back({ (DWORD)b[0], fcc });
		++o;
		if (nMT == 0 || o + 3 > nSize || !ReadAt(nData + o, b, 3))
			break;
		const DWORD nLen = CFLACParser::BE24(b);
		o += 3;
		if (nLen > nSize - o)
			break;
		o += nLen;
	}
}

/*static*/ DWORD CFLVParser::NormalizeCodec(DWORD nCodec, bool bVideo)
{
	if (nCodec > 0xffff)
		return nCodec;
	if (bVideo)
		return nCodec == 7 ? s_fccAVC1 : nCodec == 12 ? s_fccHVC1 : nCodec;
	return nCodec == 10 ? s_fccMP4A : (nCodec == 2 || nCodec == 14) ? s_fccMP3 : nCodec;
}

bool CFLVParser::IsFlvHeaderAt(QWORD nPos, DWORD& nHeaderSize)
{
	BYTE h[13];
	const QWORD nFileSize = GetReadFileSize();
	if (nPos + 13 > nFileSize || !ReadAt(nPos, h, 13) || h[0] != 'F' || h[1] != 'L' || h[2] != 'V' || h[3] != 1 || (h[4] & 0xfa) != 0)
		return false;
	const DWORD nOffset = CFLACParser::BE32(h + 5);
	if (nOffset < 9 || nOffset > 1024 || nPos + nOffset + 4 > nFileSize)
		return false;
	nHeaderSize = nOffset;
	return true;
}
// -------------------------------------------------------------------------------------------------------------------------
// tags

bool CFLVParser::FindTag(QWORD nFrom, QWORD& nFound)
{
	const QWORD nFileSize = GetReadFileSize();
	const QWORD nMax = std::min<QWORD>(nFileSize, nFrom + m_nMaxResync);
	BYTE h[11];
	for (QWORD q = nFrom; q + 11 <= nMax; ++q) {
		BYTE b;
		if (!ReadAt(q, &b, 1))
			return false;
		const BYTE t = (BYTE)(b & 0x1f);
		if ((b & 0xc0) != 0 || (t != 8 && t != 9 && t != 18))
			continue;
		if (!ReadAt(q, h, 11) || h[8] != 0 || h[9] != 0 || h[10] != 0)
			continue;
		const DWORD nSize = CFLACParser::BE24(h + 1);
		const QWORD nEnd = q + 11 + nSize;
		if (nEnd == nFileSize) {
			nFound = q;
			return true;
		}
		BYTE s[4];
		if (nEnd + 4 <= nFileSize && ReadAt(nEnd, s, 4) && CFLACParser::BE32(s) == 11 + nSize) {
			nFound = q;
			return true;
		}
	}
	return false;
}

void CFLVParser::Account(TRACK& t, QWORD nPos, DWORD nTs, DWORD nSize, bool bTimeChecks)
{
	if (t.nTags == 0)
		t.nFirstTs = nTs;
	else if (bTimeChecks && !t.bSegmentStart) {
		if (nTs < t.nLastTs) {
			if (t.nBackwards++ == 0)
				t.sBackwards = "tag at " + ToString(nPos) + ": " + ToString(t.nLastTs) + " -> " + ToString(nTs) + " ms";
		} else if (nTs - t.nLastTs > 1000) {
			if (t.nGaps++ == 0)
				t.sGap = "tag at " + ToString(nPos) + ": " + ToString(t.nLastTs) + " -> " + ToString(nTs) + " ms";
		}
	}
	t.bSegmentStart = false;
	t.nLastTs = nTs;
	t.nMinTs = std::min<DWORD>(t.nMinTs, nTs);
	t.nMaxTs = std::max<DWORD>(t.nMaxTs, nTs);
	++t.nTags;
	t.nBytes += nSize;
}

void CFLVParser::ShowTrack(int hti, const std::string& sName, const TRACK& t, bool bVideo) const
{
	if (t.nTags == 0)
		return;
	std::string s = sName + ": " + ToString(t.nTags) + " tags";
	if (bVideo)
		s += ", " + ToString(t.nKeyframes) + " keyframes";
	if (t.nConfigs)
		s += ", " + ToString(t.nConfigs) + " sequence headers";
	if (t.nNonFrames)
		s += ", " + ToString(t.nNonFrames) + " end of sequence/info tags";
	s += ", " + ToString(t.nBytes) + " bytes";
	if (t.nCodec != 0xffffffff)
		s += ", codec " + (t.nCodec > 0xffff ? FourCCName(t.nCodec) : (bVideo ? VideoCodecName(t.nCodec) : SoundFormatName(t.nCodec)));
	const int h = OSNodeCreateValue(hti, s);
	if (t.mCodecs.size() > 1) {
		std::string sTracks = ToString(t.mCodecs.size()) + " tracks (multitrack):";
		DWORD k = 0;
		for (const auto& tc : t.mCodecs) {
			if (k++ == m_nMaxTracksShown) {
				sTracks += " ...";
				break;
			}
			sTracks += (k > 1 ? "," : "") + std::string(" #") + ToString(tc.first) + " " + (tc.second > 0xffff ? FourCCName(tc.second) : (bVideo ? VideoCodecName(tc.second) : SoundFormatName(tc.second)));
		}
		OSNodeCreateValue(h, sTracks);
	}
	std::string sTs = "Timestamps: first " + ToString(t.nFirstTs) + ", last " + ToString(t.nLastTs) + ", min " + ToString(t.nMinTs) + ", max " + ToString(t.nMaxTs) + " ms";
	if (t.nMaxTs > t.nMinTs)
		sTs += ", bitrate " + CFLACParser::Fixed((double)t.nBytes * 8.0 / ((t.nMaxTs - t.nMinTs) / 1000.0) / 1000.0, 1) + " kbit/s";
	OSNodeCreateValue(h, sTs);
	if (t.nBackwards)
		OSNodeCreateAlert(h, CIOService::EPRIORITY::EP_ERROR, "Timestamps decrease " + ToString(t.nBackwards) + " times, first " + t.sBackwards + "!");
	if (t.nGaps)
		OSNodeCreateAlert(h, CIOService::EPRIORITY::EP_WARNING, ToString(t.nGaps) + " timestamp gaps > 1 s, first " + t.sGap + "!");
	if (t.nCodecChanges)
		OSNodeCreateAlert(h, CIOService::EPRIORITY::EP_WARNING, "Codec changes " + ToString(t.nCodecChanges) + " times within a track!");
}

void CFLVParser::MetadataChecks(int hti)
{
	if (!m_Meta.bValid) {
		OSNodeCreateValue(hti, "No onMetaData script tag.");
		return;
	}
	const bool bComplete = !m_bStopped && !m_bTruncated;
	double f = 0.0;
	if (m_nConcat)
		OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_INFO, "Concatenated file: onMetaData describes the first part only, duration and filesize are not checked.");
	const DWORD nLastTs = std::max<DWORD>(m_Audio.nTags ? m_Audio.nMaxTs : 0, m_Video.nTags ? m_Video.nMaxTs : 0);
	if (m_Meta.Number("duration", f) && bComplete && !m_nConcat && (m_Audio.nTags || m_Video.nTags)) {
		const double fLast = nLastTs / 1000.0;
		if (fabs(f - fLast) > std::max<double>(1.0, 0.05 * f))
			OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_WARNING, "onMetaData duration " + CFLACParser::Fixed(f, 3) + " s differs from the last timestamp " + CFLACParser::Fixed(fLast, 3) + " s!");
		else
			OSNodeCreateValue(hti, "onMetaData duration " + CFLACParser::Fixed(f, 3) + " s matches the last timestamp " + CFLACParser::Fixed(fLast, 3) + " s.");
	}
	if (m_Meta.Number("filesize", f) && f > 0.0 && !m_nConcat) {
		if (f >= 1.8e19 || (QWORD)f != GetReadFileSize())
			OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_WARNING, "onMetaData filesize " + AMFNumber(f) + " differs from the file size " + ToString(GetReadFileSize()) + "!");
		else
			OSNodeCreateValue(hti, "onMetaData filesize matches the file size.");
	}
	double fW = 0.0, fH = 0.0;
	if (m_nWidth && m_Meta.Number("width", fW) && m_Meta.Number("height", fH)) {
		if (fW != (double)m_nWidth || fH != (double)m_nHeight)
			OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_WARNING, "onMetaData width/height " + AMFNumber(fW) + "x" + AMFNumber(fH) + " differ from the SPS " + ToString(m_nWidth) + "x" + ToString(m_nHeight) + "!");
		else
			OSNodeCreateValue(hti, "onMetaData width/height match the SPS.");
	}
	auto Rate = [&](const char* sKey, const TRACK& t, const char* sName) {
		double fRate = 0.0;
		if (!m_Meta.Number(sKey, fRate) || fRate <= 0.0 || !bComplete || t.nMaxTs < t.nMinTs + 2000)
			return;
		const double fMeasured = (double)t.nBytes * 8.0 / ((t.nMaxTs - t.nMinTs) / 1000.0) / 1000.0;
		if (fMeasured > fRate * 1.5 || fMeasured < fRate / 1.5)
			OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_WARNING, "onMetaData " + ToString(sKey) + " " + AMFNumber(fRate) + " kbit/s differs clearly from the measured " + sName + " bitrate " + CFLACParser::Fixed(fMeasured, 1) + " kbit/s!");
		else
			OSNodeCreateValue(hti, "onMetaData " + ToString(sKey) + " " + AMFNumber(fRate) + " kbit/s is plausible (measured " + CFLACParser::Fixed(fMeasured, 1) + " kbit/s).");
	};
	Rate("videodatarate", m_Video, "video");
	Rate("audiodatarate", m_Audio, "audio");
	if (m_Meta.Number("framerate", f) && f > 0.0 && bComplete && m_Video.nMaxTs >= m_Video.nMinTs + 2000) {
		const QWORD nFrames = m_Video.nTags - m_Video.nConfigs - m_Video.nNonFrames;
		const double fMeasured = nFrames > 1 ? (double)(nFrames - 1) / ((m_Video.nMaxTs - m_Video.nMinTs) / 1000.0) : 0.0;
		if (fabs(fMeasured - f) > 0.2 * f)
			OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_WARNING, "onMetaData framerate " + AMFNumber(f) + " differs from the measured " + CFLACParser::Fixed(fMeasured, 3) + " fps!");
		else
			OSNodeCreateValue(hti, "onMetaData framerate " + AMFNumber(f) + " is plausible (measured " + CFLACParser::Fixed(fMeasured, 3) + " fps).");
	}
	auto Codec = [&](const char* sKey, const TRACK& t, bool bVideo) {
		const AMFVALUE* v = m_Meta.Get(sKey);
		if (!v || t.nCodec == 0xffffffff)
			return;
		bool bMatch = true;
		std::string sMeta;
		if (v->nType == 0) {
			sMeta = AMFNumber(v->f);
			bMatch = (v->f >= 0.0 && v->f < 4294967296.0 && NormalizeCodec((DWORD)v->f, bVideo) == NormalizeCodec(t.nCodec, bVideo));
			if (bMatch && t.nCodec > 0xffff)
				sMeta += " (" + FourCCName(t.nCodec) + ")";
		} else if (v->nType == 2 && v->s.size() == 4) {
			sMeta = "\"" + AMFString(v->s) + "\"";
			bMatch = (CFLACParser::BE32(reinterpret_cast<const BYTE*>(v->s.data())) == t.nCodec) || (t.nCodec <= 0xffff); // legacy ids are not compared with strings
		} else
			return;
		const std::string sActual = (t.nCodec > 0xffff ? FourCCName(t.nCodec) : (bVideo ? VideoCodecName(t.nCodec) : SoundFormatName(t.nCodec)));
		if (!bMatch)
			OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_WARNING, "onMetaData " + ToString(sKey) + " " + sMeta + " differs from the codec of the tags " + sActual + "!");
		else
			OSNodeCreateValue(hti, "onMetaData " + ToString(sKey) + " " + sMeta + " matches the tags.");
	};
	Codec("videocodecid", m_Video, true);
	Codec("audiocodecid", m_Audio, false);
	if (m_Audio.nTags) {
		const DWORD nRate = m_nAudioRate ? m_nAudioRate : m_nSoundRate;
		if (m_Meta.Number("audiosamplerate", f) && nRate && fabs(f - nRate) > 0.01 * nRate && !(nRate == 5512 && fabs(f - 5500.0) < 1.0)) {
			if (m_bAACCore && nRate <= 24000 && fabs(f - 2.0 * nRate) <= 0.01 * 2.0 * nRate)
				OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_INFO, "onMetaData audiosamplerate " + AMFNumber(f) + " is about twice the AAC core sample rate " + ToString(nRate) + " Hz (HE-AAC with implicit SBR signaling?).");
			else
				OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_WARNING, "onMetaData audiosamplerate " + AMFNumber(f) + " differs from the audio sample rate " + ToString(nRate) + " Hz!");
		}
		if (m_Meta.Number("audiosamplesize", f) && m_bSoundHeader && m_nAudioRate == 0 && (m_Audio.nCodec == 0 || m_Audio.nCodec == 1 || m_Audio.nCodec == 3) && f != (double)m_nSoundSize)
			OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_WARNING, "onMetaData audiosamplesize " + AMFNumber(f) + " differs from the sound size " + ToString(m_nSoundSize) + " bit!");
		const AMFVALUE* v = m_Meta.Get("stereo");
		// the SoundType bit of AAC tags is always "stereo", it says nothing about the channels; FFmpeg writes stereo = (channels == 2)
		const DWORD nChannels = m_nAudioChannels ? m_nAudioChannels : m_nMCChannels ? m_nMCChannels : (m_Audio.nCodec == 10 || m_Audio.nCodec > 0xffff ? 0u : m_nSoundType);
		if (v && v->nType == 1 && nChannels && (v->b ? nChannels < 2 : nChannels == 2))
			OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_WARNING, "onMetaData stereo " + std::string(v->b ? "true" : "false") + " differs from the audio (" + ToString(nChannels) + " channels)!");
	}
	// keyframes index (e.g. written by yamdi, flvtool2, FFmpeg -flvflags add_keyframe_index)
	const AMFVALUE* pKeys = m_Meta.Get("keyframes");
	if (pKeys) {
		const AMFVALUE* pPos = AMFFind(*pKeys, "filepositions");
		const AMFVALUE* pTimes = AMFFind(*pKeys, "times");
		if (!pPos || pPos->nType != 10) {
			OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_WARNING, "onMetaData keyframes without filepositions array!");
			return;
		}
		if (pTimes && pTimes->nType == 10 && pTimes->vValues.size() != pPos->vValues.size())
			OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_WARNING, "onMetaData keyframes: " + ToString(pPos->vValues.size()) + " filepositions, but " + ToString(pTimes->vValues.size()) + " times!");
		if (m_bTagsCapped) {
			OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_INFO, "Too many tags, keyframes check skipped.");
			return;
		}
		DWORD nBad = 0, nChecked = 0, nBeyond = 0;
		std::vector<long long> vShift; // offsets common to all bad entries
		std::vector<std::string> v;
		const QWORD nScanned = m_vTags.empty() ? 0 : m_vTags.back().nPos;
		for (size_t i = 0; i < pPos->vValues.size(); ++i) {
			const AMFVALUE& e = pPos->vValues[i];
			if (e.nType != 0 || !(e.f >= 0.0 && e.f < 1.8e19))
				continue;
			const QWORD nPos = (QWORD)e.f;
			if (!bComplete && nPos > nScanned) {
				++nBeyond;
				continue;
			}
			++nChecked;
			auto it = std::lower_bound(m_vTags.begin(), m_vTags.end(), nPos, [](const TAGPOS& t, QWORD n) { return t.nPos < n; });
			std::string sErr;
			if (it == m_vTags.end() || it->nPos != nPos)
				sErr = "no tag starts there";
			else if (it->nType != 9)
				sErr = "tag type " + ToString((unsigned)it->nType) + " is not video";
			else if (!it->bKey)
				sErr = "video tag is no keyframe";
			else if (pTimes && pTimes->nType == 10 && i < pTimes->vValues.size() && pTimes->vValues[i].nType == 0 && fabs(pTimes->vValues[i].f * 1000.0 - it->nTs) > 100.0)
				sErr = "time " + AMFNumber(pTimes->vValues[i].f) + " s, but tag timestamp " + ToString(it->nTs) + " ms";
			if (sErr.empty())
				continue;
			// a constant offset to the keyframe tags with the same time (index written before the file was changed in front)
			std::vector<long long> vDelta; // offsets to all keyframe tags with this time nearby
			if (pTimes && pTimes->nType == 10 && i < pTimes->vValues.size() && pTimes->vValues[i].nType == 0) {
				const double fMs = pTimes->vValues[i].f * 1000.0;
				auto k = std::lower_bound(m_vTags.begin(), m_vTags.end(), nPos >= 0x100000 ? nPos - 0x100000 : 0, [](const TAGPOS& t, QWORD n) { return t.nPos < n; });
				for (DWORD nLook = 0; k != m_vTags.end() && nLook < 4096 && k->nPos <= nPos + 0x100000 && vDelta.size() < 16; ++k, ++nLook) {
					if (k->nType == 9 && k->bKey && fabs(fMs - k->nTs) <= 100.0)
						vDelta.push_back((long long)k->nPos - (long long)nPos);
				}
			}
			if (nBad == 0)
				vShift = vDelta;
			else {
				std::vector<long long> vKeep;
				for (long long d : vShift) {
					if (std::find(vDelta.begin(), vDelta.end(), d) != vDelta.end())
						vKeep.push_back(d);
				}
				vShift.swap(vKeep);
			}
			if (nBad++ < m_nMaxExamples)
				v.push_back("keyframes[" + ToString(i) + "] fileposition " + ToString(nPos) + ": " + sErr);
		}
		if (nBeyond)
			OSNodeCreateValue(hti, "onMetaData keyframes: " + ToString(nBeyond) + " filepositions beyond the end of the scanned data are not checked.");
		const long long nShift = vShift.empty() ? 0 : vShift.front();
		if (nBad && nShift != 0) {
			OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_WARNING, "onMetaData keyframes: " + ToString(nBad) + " of " + ToString(nChecked) + " filepositions are off by " + (nShift > 0 ? "-" : "+") + ToString((QWORD)(nShift > 0 ? nShift : -nShift))
				+ " bytes, with this constant offset all of them point to the keyframe tags with the given times (index not updated after the data in front of it changed size, e.g. onMetaData)!");
		} else if (nBad) {
			const int h = OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_WARNING, ToString(nBad) + " of " + ToString(nChecked) + " onMetaData keyframes entries do not point to video keyframe tags!");
			for (const std::string& s : v)
				OSNodeCreateValue(h, s);
		} else
			OSNodeCreateValue(hti, "onMetaData keyframes: all " + ToString(nChecked) + " filepositions point to video keyframe tags.");
	}
}

void CFLVParser::Statistics(int hti)
{
	const int htiStat = OSNodeCreate(hti, "Statistics");
	OSNodeCreateValue(htiStat, ToString(m_nTags) + " tags" + (m_nTags > m_nTracedTags ? ", " + ToString(m_nTags - m_nTracedTags) + " not traced (only the tag headers and codec configurations were checked)" : std::string()));
	ShowTrack(htiStat, "Audio", m_Audio, false);
	ShowTrack(htiStat, "Video", m_Video, true);
	if (m_pH26x && (m_pH26x->HasSps() || m_pH26x->Pictures())) {
		codec::CCodecOutput out;
		m_pH26x->Summary(out);
		const int h = OSNodeCreateValue(htiStat, std::string(codec::H26xName(m_pH26x->Codec())) + " analysis: " + m_pH26x->SummaryLine());
		EmitCodecOutput(h, out);
	}
	if (m_pVideo && (m_pVideo->Samples() || m_pVideo->HasHeader())) {
		codec::CCodecOutput out;
		m_pVideo->Summary(out);
		const int h = OSNodeCreateValue(htiStat, std::string(codec::VideoName(m_pVideo->Codec())) + " analysis: " + m_pVideo->SummaryLine());
		EmitCodecOutput(h, out);
	}
	if (m_pAudio && m_pAudio->Samples()) {
		codec::CCodecOutput out;
		m_pAudio->Summary(out);
		const int h = OSNodeCreateValue(htiStat, std::string(codec::AudioName(m_pAudio->Codec())) + " analysis" + (m_nAudioRead >= m_nAudioReadBudget ? " (first " + ToString(m_nAudioRead) + " bytes)" : std::string()) + ": " + m_pAudio->SummaryLine());
		EmitCodecOutput(h, out);
	}
	ShowTrack(htiStat, "Script data", m_Script, false);

	const int htiCheck = OSNodeCreate(hti, "Plausibility checks");
	if (m_nPrevSizeErrors) {
		const int h = OSNodeCreateAlert(htiCheck, CIOService::EPRIORITY::EP_ERROR, ToString(m_nPrevSizeErrors) + " PreviousTagSize values do not match the tag size (11 + DataSize)!");
		for (const std::string& s : m_vPrevSizeExamples)
			OSNodeCreateValue(h, s);
	} else if (m_nTags)
		OSNodeCreateValue(htiCheck, "All PreviousTagSize values match.");
	if (m_nResyncs) {
		const int h = OSNodeCreateAlert(htiCheck, CIOService::EPRIORITY::EP_ERROR, ToString(m_nResyncs) + " times invalid data instead of a tag, " + ToString(m_nSkippedBytes) + " bytes skipped!");
		for (const std::string& s : m_vResyncExamples)
			OSNodeCreateValue(h, s);
	}
	if (m_nConcat) {
		const int h = OSNodeCreateAlert(htiCheck, CIOService::EPRIORITY::EP_WARNING, "The file consists of " + ToString(m_nConcat + 1) + " concatenated FLV files (each with its own header and timestamps)!");
		for (const std::string& s : m_vConcatExamples)
			OSNodeCreateValue(h, s);
	}
	if (m_nMultitrackTags)
		OSNodeCreateValue(htiCheck, ToString(m_nMultitrackTags) + " Enhanced RTMP multitrack tags.");
	if (m_nFiltered)
		OSNodeCreateAlert(htiCheck, CIOService::EPRIORITY::EP_INFO, ToString(m_nFiltered) + " filtered (encrypted) tags, payload not decoded.");
	if (m_nStreamIdNotZero)
		OSNodeCreateAlert(htiCheck, CIOService::EPRIORITY::EP_WARNING, ToString(m_nStreamIdNotZero) + " tags with StreamID != 0!");
	if (m_bTruncated)
		OSNodeCreateAlert(htiCheck, CIOService::EPRIORITY::EP_ERROR, "The file is truncated!");
	if (m_bStopped)
		OSNodeCreateAlert(htiCheck, CIOService::EPRIORITY::EP_INFO, "Fast mode: parsing stopped after " + ToString(m_nTags) + " tags, statistics are incomplete.");
	const bool bAudioFlag = (m_nHeaderFlags & 0x04) != 0, bVideoFlag = (m_nHeaderFlags & 0x01) != 0;
	if (bAudioFlag && m_Audio.nTags == 0 && !m_bStopped)
		OSNodeCreateAlert(htiCheck, CIOService::EPRIORITY::EP_WARNING, "Header flag 'audio present' is set, but there are no audio tags!");
	if (!bAudioFlag && m_Audio.nTags)
		OSNodeCreateAlert(htiCheck, CIOService::EPRIORITY::EP_WARNING, "Header flag 'audio present' is not set, but there are audio tags!");
	if (bVideoFlag && m_Video.nTags == 0 && !m_bStopped)
		OSNodeCreateAlert(htiCheck, CIOService::EPRIORITY::EP_WARNING, "Header flag 'video present' is set, but there are no video tags!");
	if (!bVideoFlag && m_Video.nTags)
		OSNodeCreateAlert(htiCheck, CIOService::EPRIORITY::EP_WARNING, "Header flag 'video present' is not set, but there are video tags!");
	if (m_Video.nTags && m_Video.nKeyframes == 0)
		OSNodeCreateAlert(htiCheck, CIOService::EPRIORITY::EP_WARNING, "No video keyframes!");
	MetadataChecks(htiCheck);
}

bool CFLVParser::ReadFile(int hti)
{
	const QWORD nFileSize = GetReadFileSize();
	BYTE h[16];
	if (nFileSize < 9 || !ReadAt(0, h, 9)) {
		OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_ERROR, "File too short for a FLV header!");
		m_sSummary = "This might not be a valid FLV file.";
		return true;
	}
	const DWORD nOffset = CFLACParser::BE32(h + 5);
	m_nHeaderFlags = h[4];
	const int htiHeader = OSNodeCreate(hti, 0, "FLV Header", "'FLV'", std::max<QWORD>(9, nOffset) + 4);
	OSNodeCreateValue(htiHeader, "Version " + ToString((unsigned)h[3]) + ", flags " + HexNumber(h[4]) + " (" + ((h[4] & 0x04) ? "audio" : "no audio") + ", " + ((h[4] & 0x01) ? "video" : "no video")
		+ "), data offset " + ToString(nOffset));
	if ((h[4] & 0xfa) != 0)
		OSNodeCreateAlert(htiHeader, CIOService::EPRIORITY::EP_WARNING, "Reserved header flags set!");
	QWORD nPos = 9;
	if (nOffset < 9)
		OSNodeCreateAlert(htiHeader, CIOService::EPRIORITY::EP_ERROR, "Data offset < 9, 9 assumed!");
	else if (nOffset > nFileSize) {
		OSNodeCreateAlert(htiHeader, CIOService::EPRIORITY::EP_ERROR, "Data offset exceeds the file!");
		m_sSummary = "This might not be a valid FLV file.";
		return true;
	} else {
		if (nOffset > 9)
			OSNodeCreateAlert(htiHeader, CIOService::EPRIORITY::EP_WARNING, ToString(nOffset - 9) + " bytes between the header and the data offset (header of a later version?).");
		nPos = nOffset;
	}
	if (nFileSize - nPos < 4 || !ReadAt(nPos, h, 4)) {
		OSNodeCreateAlert(htiHeader, CIOService::EPRIORITY::EP_ERROR, "File ends after the header!");
		m_sSummary = "This might not be a valid FLV file.";
		return true;
	}
	if (CFLACParser::BE32(h) != 0)
		OSNodeCreateAlert(htiHeader, CIOService::EPRIORITY::EP_WARNING, "PreviousTagSize0 is " + ToString(CFLACParser::BE32(h)) + " (0 expected)!");
	nPos += 4;
	const int htiBody = OSNodeCreate(hti, nPos, "FLV Body", "", nFileSize - nPos);
	std::vector<BYTE> vData;
	while (nPos < nFileSize && !m_bStopped) {
		if (nFileSize - nPos < 11) {
			OSNodeCreateAlert(htiBody, CIOService::EPRIORITY::EP_WARNING, ToString(nFileSize - nPos) + " bytes at the end are no complete tag header!");
			break;
		}
		DWORD nHeaderSize = 0;
		if (!ReadAt(nPos, h, 11))
			break;
		if (h[0] == 'F' && IsFlvHeaderAt(nPos, nHeaderSize)) {
			++m_nConcat;
			BYTE z[4];
			const DWORD nPrev0 = ReadAt(nPos + nHeaderSize, z, 4) ? CFLACParser::BE32(z) : 0;
			const std::string s = "Concatenated FLV file starts at " + ToString(nPos) + " (header flags " + HexNumber((BYTE)h[4]) + (nPrev0 ? ", PreviousTagSize0 " + ToString(nPrev0) : std::string()) + "), timestamps may restart";
			Example(m_vConcatExamples, s);
			if (m_nConcat <= m_nMaxExamples)
				OSNodeCreateAlert(htiBody, CIOService::EPRIORITY::EP_WARNING, s + "!");
			m_Audio.bSegmentStart = m_Video.bSegmentStart = m_Script.bSegmentStart = true;
			nPos += nHeaderSize + 4;
			continue;
		}
		const BYTE nTypeByte = h[0];
		const BYTE nType = (BYTE)(nTypeByte & 0x1f);
		const bool bFilter = (nTypeByte & 0x20) != 0;
		const DWORD nSize = CFLACParser::BE24(h + 1);
		const DWORD nTs = CFLACParser::BE24(h + 4) | ((DWORD)h[7] << 24);
		const DWORD nStreamId = CFLACParser::BE24(h + 8);
		if (nType != 8 && nType != 9 && nType != 18) {
			++m_nUnknownTags;
			QWORD nFound = 0;
			if (FindTag(nPos + 1, nFound)) {
				++m_nResyncs;
				m_nSkippedBytes += nFound - nPos;
				const std::string s = "Invalid tag type " + ToString((unsigned)nType) + " at " + ToString(nPos) + ", next tag at " + ToString(nFound) + " (" + ToString(nFound - nPos) + " bytes skipped)";
				Example(m_vResyncExamples, s);
				if (m_nResyncs <= m_nMaxExamples)
					OSNodeCreateAlert(htiBody, CIOService::EPRIORITY::EP_ERROR, s + "!");
				nPos = nFound;
				continue;
			}
			++m_nResyncs;
			m_nSkippedBytes += nFileSize - nPos;
			const std::string s = "Invalid tag type " + ToString((unsigned)nType) + " at " + ToString(nPos) + ", no further tag found, parsing stopped";
			Example(m_vResyncExamples, s);
			OSNodeCreateAlert(htiBody, CIOService::EPRIORITY::EP_ERROR, s + "!");
			break;
		}
		const QWORD nTagIndex = m_nTags++;
		const bool bTrace = (nTagIndex < Settings.nTraceMoviEntries);
		const char* sType = (nType == 8 ? "audio" : nType == 9 ? "video" : "script data");
		if (nSize > nFileSize - nPos - 11) {
			const int htiTag = OSNodeCreate(htiBody, nPos, "", "Tag #" + ToString(nTagIndex) + " (" + sType + ")", 11ull + nSize);
			OSNodeCreateAlert(htiTag, CIOService::EPRIORITY::EP_ERROR, "Tag data exceeds the file, " + ToString(nFileSize - nPos - 11) + " of " + ToString(nSize) + " bytes available!");
			m_bTruncated = true;
			break;
		}
		// read the beginning of the tag data, script data and codec configurations completely
		DWORD nRead = std::min<DWORD>(nSize, 64);
		vData.resize((size_t)nRead + 1);
		if (nRead && !ReadAt(nPos + 11, vData.data(), nRead))
			break;
		const BYTE* p = vData.data();
		bool bConfig = false, bKey = false, bNonFrame = false, bMulti = false;
		DWORD nCodec = 0xffffffff;
		if (!bFilter && nRead > 0) {
			if (nType == 8) {
				const DWORD nFormat = p[0] >> 4;
				if (nFormat == 9) {
					DWORD nPacket = p[0] & 0x0fu;
					bMulti = (nPacket == 5);
					if (bMulti)
						nPacket = nRead >= 2 ? (p[1] & 0x0fu) : 15u;
					bConfig = (nPacket == 0 || nPacket == 4);
					if (!bMulti && nPacket != 7 && nRead >= 5)
						nCodec = CFLACParser::BE32(p + 1);
				} else {
					nCodec = nFormat;
					bConfig = (nFormat == 10 && nRead >= 2 && p[1] == 0);
				}
			} else if (nType == 9) {
				if (p[0] & 0x80) {
					DWORD nPacket = p[0] & 0x0fu;
					bMulti = (nPacket == 6);
					if (bMulti)
						nPacket = nRead >= 2 ? (p[1] & 0x0fu) : 15u;
					bKey = ((p[0] >> 4) & 7) == 1;
					bConfig = (nPacket == 0 || nPacket == 4 || nPacket == 5);
					bNonFrame = (nPacket == 2 || ((p[0] >> 4) & 7) == 5);
					// Metadata packets and command frames are no media of the track, their FourCC is not tracked
					if (!bMulti && nPacket != 7 && nPacket != 4 && nRead >= 5 && ((p[0] >> 4) & 7) != 5)
						nCodec = CFLACParser::BE32(p + 1);
				} else {
					bKey = (p[0] >> 4) == 1;
					if ((p[0] >> 4) != 5)
						nCodec = p[0] & 0x0fu;
					bConfig = ((nCodec == 7 || nCodec == 12) && nRead >= 2 && p[1] == 0);
					bNonFrame = ((p[0] >> 4) == 5 || ((nCodec == 7 || nCodec == 12) && nRead >= 2 && p[1] == 2));
				}
			}
		}
		const bool bShow = bTrace || (bConfig && m_nConfigShown < m_nMaxConfigShown) || (nType == 18 && m_nScriptShown < m_nMaxConfigShown);
		if (bShow && !bTrace)
			(nType == 18 ? m_nScriptShown : m_nConfigShown)++;
		if ((nType == 18 || bConfig || (bMulti && bShow && nSize <= m_nMaxMultitrackRead)) && nSize > nRead && !bFilter) {
			nRead = nSize;
			vData.resize((size_t)nRead + 1);
			if (!ReadAt(nPos + 11, vData.data(), nRead))
				break;
			p = vData.data();
		}
		if (bConfig)
			bNonFrame = false;
		// H.264/H.265/H.266: configuration and access unit analysis by the shared codec module
		std::string sH26xTrace;
		if (nType == 9 && !bFilter && !bMulti && nRead > 0) {
			int nH26x = -1;
			DWORD nHdr = 5;
			bool bFrame = false;
			if (p[0] & 0x80) {
				const DWORD nPacket = p[0] & 0x0fu;
				if (nCodec != 0xffffffff && nPacket != 2) {
					nH26x = H26xCodecOf(nCodec);
					bFrame = (nPacket == 1 || nPacket == 3) && ((p[0] >> 4) & 7) != 5;
					if (nPacket == 1 && (nCodec == s_fccAVC1 || nCodec == s_fccHVC1))
						nHdr = 8; // composition time offset
				}
			} else if (nCodec == 7 || nCodec == 12) {
				nH26x = (int)(nCodec == 7 ? codec::EH26x::Avc : codec::EH26x::Hevc);
				bFrame = nRead >= 2 && p[1] == 1;
			}
			// whole frame up to codec::VIDEO_FRAME_FULL (else head and tail) while the read budget lasts, then only the beginning
			std::vector<BYTE> vTail;
			auto ReadFrame = [&](DWORD nHdrSize) -> bool {
				const QWORD nFrame = nSize - std::min(nSize, nHdrSize);
				const QWORD nHead = m_nVideoRead >= m_nVideoReadBudget ? m_nH26xFrameRead : nFrame <= codec::VIDEO_FRAME_FULL ? nFrame : codec::VIDEO_FRAME_HEAD;
				const DWORD nWant = (DWORD)std::min<QWORD>(nSize, nHdrSize + nHead);
				if (nWant > nRead) {
					nRead = nWant;
					vData.resize((size_t)nRead + 1);
					if (!ReadAt(nPos + 11, vData.data(), nRead))
						return false;
					p = vData.data();
				}
				vTail.clear();
				if (nSize > nRead) {
					const DWORD nTail = std::min<DWORD>(codec::VIDEO_FRAME_TAIL, nSize - nRead);
					vTail.resize(nTail);
					if (!ReadAt(nPos + 11 + nSize - nTail, vTail.data(), nTail))
						return false;
				}
				m_nVideoRead += nRead + vTail.size();
				return true;
			};
			// AV1, VP8/VP9 (Enhanced RTMP), Sorenson H.263 (codec 2)
			codec::EVideo eVideo = codec::EVideo::Unknown;
			DWORD nVHdr = 1;
			bool bVFrame = false, bVConfig = false;
			if (p[0] & 0x80) {
				const DWORD nPacket = p[0] & 0x0fu;
				if ((nCodec == s_fccAV01 || nCodec == s_fccVP09 || nCodec == s_fccVP08) && nPacket != 2) {
					eVideo = nCodec == s_fccAV01 ? codec::EVideo::Av1 : nCodec == s_fccVP09 ? codec::EVideo::Vp9 : codec::EVideo::Vp8;
					nVHdr = 5;
					bVConfig = nPacket == 0;
					bVFrame = (nPacket == 1 || nPacket == 3) && ((p[0] >> 4) & 7) != 5;
				}
			} else if (nCodec == 2) {
				eVideo = codec::EVideo::Sorenson;
				bVFrame = (p[0] >> 4) != 5;
			}
			if (eVideo != codec::EVideo::Unknown && !m_pVideo) {
				m_pVideo = codec::CreateVideoStream(eVideo);
				m_pVideo->SetContainerKeyName("FLV frame type keyframe");
			}
			if (eVideo != codec::EVideo::Unknown && m_pVideo->Codec() == eVideo && nSize > nVHdr) {
				if (bVConfig)
					m_pVideo->Config(std::span<const BYTE>(p + nVHdr, nRead - nVHdr), nullptr);
				else if (bVFrame) {
					if (!ReadFrame(nVHdr))
						break;
					codec::CCodecOutput trace;
					m_pVideo->Frame(std::span<const BYTE>(p + nVHdr, nRead - nVHdr), bKey ? 1 : 0, bTrace ? &trace : nullptr, nRead < nSize ? nSize - nVHdr : 0, std::span<const BYTE>(vTail.data(), vTail.size()));
					if (!trace.Empty())
						sH26xTrace = trace.Lines().front().sText;
				}
			}
			if (nH26x >= 0 && !m_pH26x) {
				m_pH26x = std::make_unique<codec::CH26xStream>((codec::EH26x)nH26x);
				m_pH26x->SetNalLengthSize(4);
				m_pH26x->SetContainerKeyName("FLV frame type keyframe");
			}
			if (nH26x >= 0 && (int)m_pH26x->Codec() == nH26x && nSize > nHdr) {
				if (bConfig) {
					m_pH26x->Config(std::span<const BYTE>(p + nHdr, nRead - nHdr), nullptr);
					const codec::H26xInfo& info = m_pH26x->Info();
					if (m_nWidth == 0 && info.nWidth && info.nHeight) {
						m_nWidth = info.nWidth;
						m_nHeight = info.nHeight;
					}
				} else if (bFrame) {
					if (!ReadFrame(nHdr))
						break;
					codec::CCodecOutput trace;
					std::span<const BYTE> au(p + nHdr, nRead - nHdr);
					bool bComplete = nRead >= nSize;
					std::vector<BYTE> vJoined;
					if (!bComplete && !vTail.empty()) { // complete NAL units at the end of the access unit too (e.g. the Dolby Vision RPU)
						bComplete = codec::JoinLengthPrefixed(au, std::span<const BYTE>(vTail.data(), vTail.size()), nSize - nHdr, m_pH26x->NalLengthSize(), vJoined);
						au = std::span<const BYTE>(vJoined.data(), vJoined.size());
					}
					m_pH26x->Frame(au, bKey ? 1 : 0, bTrace ? &trace : nullptr, bComplete);
					if (!trace.Empty())
						sH26xTrace = trace.Lines().front().sText;
				}
			}
		}
		// audio: frame analysis by the shared codec module (CodecAudio.h), whole tags while the read budget lasts
		if (nType == 8 && !bFilter && !bMulti && nRead > 0 && m_nAudioRead < m_nAudioReadBudget) {
			codec::EAudio eAudio = codec::EAudio::Unknown;
			DWORD nAHdr = 1;
			bool bAConfig = false;
			if ((p[0] >> 4) == 9) {
				const DWORD nPacket = p[0] & 0x0fu;
				nAHdr = 5;
				if (nPacket == 0 || nPacket == 1) {
					bAConfig = nPacket == 0;
					eAudio = nCodec == s_fccMP4A ? codec::EAudio::Aac : nCodec == s_fccMP3 ? codec::EAudio::Mpa : nCodec == s_fccOpus ? codec::EAudio::Opus : nCodec == s_fccFLAC ? codec::EAudio::Flac
						: nCodec == s_fccAC3 ? codec::EAudio::Ac3 : nCodec == s_fccEAC3 ? codec::EAudio::Eac3 : codec::EAudio::Unknown;
				}
			} else if (nCodec == 10) {
				eAudio = codec::EAudio::Aac;
				nAHdr = 2;
				bAConfig = nRead >= 2 && p[1] == 0;
			} else if (nCodec == 2 || nCodec == 14)
				eAudio = codec::EAudio::Mpa;
			if (eAudio != codec::EAudio::Unknown && !m_pAudio)
				m_pAudio = codec::CreateAudioStream(eAudio);
			if (eAudio != codec::EAudio::Unknown && m_pAudio->Codec() == eAudio && nSize > nAHdr) {
				if (nSize > nRead) {
					nRead = nSize;
					vData.resize((size_t)nRead + 1);
					if (!ReadAt(nPos + 11, vData.data(), nRead))
						break;
					p = vData.data();
				}
				m_nAudioRead += nSize;
				std::span<const BYTE> d(p + nAHdr, nRead - nAHdr);
				if (bAConfig) {
					if (eAudio == codec::EAudio::Flac && d.size() >= 4 && memcmp(d.data(), "fLaC", 4) == 0)
						d = d.subspan(4);
					m_pAudio->Config(d, nullptr);
				} else
					m_pAudio->Frame(d);
			}
		}
		// statistics
		if (nStreamId != 0)
			++m_nStreamIdNotZero;
		if (bFilter)
			++m_nFiltered;
		TRACK& t = (nType == 8 ? m_Audio : nType == 9 ? m_Video : m_Script);
		Account(t, nPos, nTs, nSize, nType != 18);
		if (bKey && !bConfig && !bNonFrame)
			++t.nKeyframes;
		if (bNonFrame)
			++t.nNonFrames;
		if (bConfig)
			++t.nConfigs;
		std::vector<std::pair<DWORD, DWORD>> vTrackCodecs; // track id, codec
		if (bMulti) {
			++m_nMultitrackTags;
			CollectMultitrack(nPos + 11, nSize, vTrackCodecs);
		} else if (nCodec != 0xffffffff && nType != 18)
			vTrackCodecs.push_back({ 0u, nCodec });
		for (const auto& tc : vTrackCodecs) {
			const DWORD nNorm = NormalizeCodec(tc.second, nType == 9);
			auto itc = t.mCodecs.find(tc.first);
			if (itc == t.mCodecs.end())
				t.mCodecs[tc.first] = nNorm;
			else if (itc->second != nNorm) {
				++t.nCodecChanges;
				itc->second = nNorm;
			}
			if (t.nCodec == 0xffffffff || tc.first == 0)
				t.nCodec = tc.second;
		}
		if (nType == 8 && !m_bSoundHeader && nRead > 0 && !bFilter && (p[0] >> 4) != 9) {
			static constexpr DWORD s_aRate[] = { 5512, 11025, 22050, 44100 };
			m_nSoundRate = s_aRate[(p[0] >> 2) & 3];
			m_nSoundSize = (p[0] & 2) ? 16u : 8u;
			m_nSoundType = (p[0] & 1) ? 2u : 1u;
			m_bSoundHeader = true;
		}
		if (m_vTags.size() < m_nMaxTagsTracked)
			m_vTags.push_back({ nPos, nTs, nType, bKey });
		else
			m_bTagsCapped = true;
		// PreviousTagSize
		const QWORD nNext = nPos + 11 + nSize;
		const bool bHavePrev = (nFileSize - nNext >= 4);
		DWORD nPrev = 0;
		if (bHavePrev && ReadAt(nNext, h, 4))
			nPrev = CFLACParser::BE32(h);
		DWORD nConcatHeader = 0;
		const bool bConcatNext = (bHavePrev && nPrev == 0x464c5601 && IsFlvHeaderAt(nNext, nConcatHeader)); // "FLV\x01" instead of the PreviousTagSize
		const bool bPrevOk = !bHavePrev || nPrev == 11 + nSize || bConcatNext;
		if (!bPrevOk) {
			++m_nPrevSizeErrors;
			Example(m_vPrevSizeExamples, "Tag #" + ToString(nTagIndex) + " at " + ToString(nPos) + ": PreviousTagSize " + ToString(nPrev) + ", expected " + ToString(11 + nSize));
		}
		if (bShow) {
			if (bTrace)
				++m_nTracedTags;
			const int htiTag = OSNodeCreate(htiBody, nPos, "", "Tag #" + ToString(nTagIndex) + " (" + sType + ")", 11ull + nSize);
			OSNodeCreateValue(htiTag, "Type " + ToString((unsigned)nType) + ", data size " + ToString(nSize) + ", timestamp " + ToString(nTs) + " ms, stream ID " + ToString(nStreamId)
				+ (bFilter ? ", filtered" : "") + ", PreviousTagSize " + (bConcatNext ? std::string("missing (a concatenated FLV file follows)") : bHavePrev ? ToString(nPrev) + (bPrevOk ? " ok" : " ERROR") : std::string("missing")));
			if (!bPrevOk)
				OSNodeCreateAlert(htiTag, CIOService::EPRIORITY::EP_ERROR, "PreviousTagSize " + ToString(nPrev) + " does not match the tag size " + ToString(11 + nSize) + "!");
			if (nStreamId != 0)
				OSNodeCreateAlert(htiTag, CIOService::EPRIORITY::EP_WARNING, "StreamID must be 0!");
			if ((nTypeByte & 0xc0) != 0)
				OSNodeCreateAlert(htiTag, CIOService::EPRIORITY::EP_WARNING, "Reserved bits of the tag type set!");
			if (bFilter)
				OSNodeCreateAlert(htiTag, CIOService::EPRIORITY::EP_INFO, "Filtered tag (encrypted), payload not decoded.");
			else if (nType == 8)
				DecodeAudio(htiTag, p, nRead, nSize, true);
			else if (nType == 9) {
				DecodeVideo(htiTag, p, nRead, nSize, true);
				if (!sH26xTrace.empty())
					OSNodeCreateValue(htiTag, "Frame data: " + sH26xTrace);
			} else
				DecodeScriptData(htiTag, p, nRead, true);
		} else if (nType == 18 && !bFilter)
			DecodeScriptData(0, p, nRead, false); // onMetaData is needed for the checks
		if (bConcatNext)
			nPos = nNext;
		else if (!bHavePrev) {
			if (nNext < nFileSize)
				OSNodeCreateAlert(htiBody, CIOService::EPRIORITY::EP_WARNING, ToString(nFileSize - nNext) + " bytes at the end are no complete PreviousTagSize!");
			else
				OSNodeCreateAlert(htiBody, CIOService::EPRIORITY::EP_INFO, "The last PreviousTagSize is missing.");
			nPos = nFileSize;
		} else
			nPos = nNext + 4;
		if (Settings.nFastmodeCount > 0 && m_nTags >= Settings.nFastmodeCount && nPos < nFileSize)
			m_bStopped = true;
		OSStatsSet(nPos);
	}
	if (m_nTags > m_nTracedTags)
		OSNodeCreateValue(htiBody, "... " + ToString(m_nTags - m_nTracedTags) + " more tags not traced");
	Statistics(hti);
	if (m_nTags == 0)
		m_sSummary = "This might not be a valid FLV file.";
	else {
		std::string s;
		if (m_Video.nCodec != 0xffffffff)
			s += "video " + (m_Video.nCodec > 0xffff ? FourCCName(m_Video.nCodec) : VideoCodecName(m_Video.nCodec));
		if (m_Audio.nCodec != 0xffffffff)
			s += (s.empty() ? "" : ", ") + std::string("audio ") + (m_Audio.nCodec > 0xffff ? FourCCName(m_Audio.nCodec) : SoundFormatName(m_Audio.nCodec));
		const DWORD nLast = std::max<DWORD>(m_Audio.nTags ? m_Audio.nMaxTs : 0, m_Video.nTags ? m_Video.nMaxTs : 0);
		s += (s.empty() ? "" : ", ") + CFLACParser::Fixed(nLast / 1000.0, 3) + " s";
		m_sSummary = "This is a Flash Video file (" + s + ").";
	}
	return true;
}
