#include "helper.h"
#include "ESParser.h"
#include "CodecAV1.h"

// raw H.264/AVC, H.265/HEVC and H.266/VVC elementary streams (Annex B byte stream format), analysed by the shared codec module

using codec::EH26x;

CRawVideoParser::CRawVideoParser( CIOService& ioservice ) : CParser(ioservice)
{
}

/*static*/ int CRawVideoParser::ExtensionCodec(const std::string& sFilename)
{
	const size_t nDot = sFilename.find_last_of('.');
	if (nDot == std::string::npos)
		return -1;
	std::string sExt = sFilename.substr(nDot + 1);
	for (size_t i = 0; i < sExt.size(); ++i)
		sExt[i] = (char)tolower(static_cast<unsigned char>(sExt[i]));
	static constexpr const char* s_aAvc[] = { "264", "h264", "jsv", "26l", "jvt", "avc", "nal", "x264" };
	static constexpr const char* s_aHevc[] = { "hevc", "h265", "265", "x265" };
	static constexpr const char* s_aVvc[] = { "vvc", "h266", "266" };
	for (const char* s : s_aAvc)
		if (sExt == s)
			return (int)EH26x::Avc;
	for (const char* s : s_aHevc)
		if (sExt == s)
			return (int)EH26x::Hevc;
	for (const char* s : s_aVvc)
		if (sExt == s)
			return (int)EH26x::Vvc;
	return -1;
}

/*static*/ bool CRawVideoParser::ExtensionAv1(const std::string& sFilename)
{
	const size_t nDot = sFilename.find_last_of('.');
	if (nDot == std::string::npos)
		return false;
	std::string sExt = sFilename.substr(nDot + 1);
	for (size_t i = 0; i < sExt.size(); ++i)
		sExt[i] = (char)tolower(static_cast<unsigned char>(sExt[i]));
	return sExt == "obu" || sExt == "av1" || sExt == "annexb";
}

// NAL unit header plausibility; bParamSet: VPS/SPS/PPS
static bool RawHeaderOk(EH26x e, const BYTE* p, size_t n, bool& bVcl, bool& bSps, bool& bKnown)
{
	bVcl = bSps = false;
	bKnown = true;
	if (n < codec::NalHeaderSize(e) || (p[0] & 0x80))
		return false;
	const unsigned t = codec::NalUnitType(e, p);
	switch (e) {
	case EH26x::Avc: {
		const unsigned nRef = (p[0] >> 5) & 3;
		if (t == 0 || t >= 22)
			return false;
		if ((t == 5 || t == 7 || t == 8) && nRef == 0)
			return false; // nal_ref_idc shall not be 0
		if ((t == 6 || t == 9 || t == 10 || t == 11 || t == 12) && nRef != 0)
			return false; // nal_ref_idc shall be 0
		bVcl = (t >= 1 && t <= 5) || t == 20;
		bSps = t == 7;
		bKnown = codec::NalTypeName(e, t) != nullptr;
		return true; }
	case EH26x::Hevc: {
		const unsigned nTid = p[1] & 7, nLayer = ((p[0] & 1u) << 5) | (p[1] >> 3);
		if (nTid == 0 || nLayer == 63)
			return false;
		if ((t >= 10 && t <= 15) || (t >= 22 && t <= 31) || (t >= 41 && t <= 47))
			return false;
		if ((t == 32 || t == 33 || (t >= 16 && t <= 23)) && nTid != 1)
			return false; // TemporalId 0
		bVcl = t < 32;
		bSps = t == 33 && nLayer == 0;
		bKnown = t < 48;
		return true; }
	case EH26x::Vvc: {
		const unsigned nTid = p[1] & 7;
		if (nTid == 0 || (p[0] & 0x40) || (p[0] & 0x3F) > 55)
			return false;
		if ((t >= 4 && t <= 6) || t == 11 || t == 26 || t == 27)
			return false;
		if ((t == 14 || t == 15 || (t >= 7 && t <= 10)) && nTid != 1)
			return false;
		bVcl = t < 12;
		bSps = t == 15;
		bKnown = t < 28;
		return true; }
	}
	return false;
}

// plausibility of the start of the byte stream for one codec: 0 not plausible, else number of valid NAL units + 1000 for a decodable SPS
/*static*/ unsigned CRawVideoParser::Score(EH26x e, const BYTE* p, size_t n)
{
	size_t i = codec::FindStartCode(p, n, 0);
	if (i >= n)
		return 0;
	for (size_t k = 0; k < i; ++k) // only zero bytes before the first start code
		if (p[k] != 0)
			return 0;
	unsigned nValid = 0, nNals = 0;
	bool bSps = false, bVclBeforeSps = false;
	while (i < n && nNals < 64) {
		const size_t nStart = i + 3;
		const size_t j = codec::FindStartCode(p, n, nStart);
		if (j >= n && nNals > 0 && n >= m_nProbeSize)
			break; // last NAL unit possibly cut by the probe size
		size_t nEnd = j;
		while (nEnd > nStart && p[nEnd - 1] == 0)
			--nEnd;
		++nNals;
		bool bVcl = false, bIsSps = false, bKnown = true;
		if (!RawHeaderOk(e, p + nStart, nEnd - nStart, bVcl, bIsSps, bKnown))
			return 0;
		if (bKnown)
			++nValid;
		if (bVcl && !bSps)
			bVclBeforeSps = true;
		if (bIsSps && !bSps) {
			codec::CCodecOutput out;
			codec::H26xInfo info;
			codec::DecodeH26xNal(e, std::span<const BYTE>(p + nStart, nEnd - nStart), out, &info);
			const bool bProfile = e == EH26x::Avc ? codec::AvcProfileName(info.nProfile, info.nConstraints) != nullptr
				: e == EH26x::Hevc ? info.nProfile <= 11 /* 0: only general_profile_compatibility_flag[0], some conformance streams */ : codec::VvcProfileName(info.nProfile) != nullptr;
			if (!info.bSps || !bProfile || info.nWidth == 0 || info.nHeight == 0)
				return 0;
			bSps = true;
		}
		i = j;
	}
	if (!bSps || nValid < 2)
		return 0;
	return nValid + 1000 - (bVclBeforeSps ? 500 : 0);
}

/*static*/ bool CRawVideoParser::Detect(const BYTE* p, size_t n, const std::string& sFilename, EH26x& e)
{
	const int nExt = ExtensionCodec(sFilename);
	size_t o = 0; // a raw stream extension allows a few bytes of junk before the first start code (e.g. a length field)
	if (nExt >= 0 && n >= 4 && !(p[0] == 0 && p[1] == 0 && (p[2] == 1 || p[2] == 0))) {
		o = codec::FindStartCode(p, std::min<size_t>(n, 64), 0);
		while (o > 0 && o < 64 && p[o - 1] == 0)
			--o;
		if (o >= 64 || o >= n)
			return false;
	}
	const unsigned a[3] = { Score(EH26x::Avc, p + o, n - o), Score(EH26x::Hevc, p + o, n - o), Score(EH26x::Vvc, p + o, n - o) };
	int nBest = -1;
	for (int i = 0; i < 3; ++i) {
		if (a[i] == 0)
			continue;
		if (nBest < 0 || a[i] > a[nBest] || (a[i] == a[nBest] && i == nExt))
			nBest = i;
	}
	if (nBest < 0)
		return false;
	e = (EH26x)nBest;
	return true;
}

/*static*/ bool CRawVideoParser::Probe(const BYTE buffer[12], const std::string& sFilename)
{
	// start code (with leading zero bytes) at the beginning, MPEG-1/2 system and video start codes are handled by the MPEG parser
	size_t i = 0;
	while (i < 12 && buffer[i] == 0)
		++i;
	// AV1: temporal delimiter OBU (Section 5: 0x12 0x00, Annex B: three leb128 sizes and an OBU header of type 2)
	bool bAv1 = (buffer[0] == 0x12 && buffer[1] == 0x00) || ExtensionAv1(sFilename);
	if (!bAv1) {
		size_t k = 0;
		for (int nLeb = 0; nLeb < 3 && k < 12; ++nLeb) {
			while (k < 12 && (buffer[k] & 0x80))
				++k;
			++k;
		}
		bAv1 = k < 12 && buffer[0] != 0 && (buffer[k] & 0x80) == 0 && ((buffer[k] >> 3) & 0x0F) == 2;
	}
	if (i < 12 && !(i >= 2 && buffer[i] == 1) && ExtensionCodec(sFilename) < 0 && !bAv1) // a file with more than 11 leading zeros is checked below
		return false;
	ior r;
	if (!r.Open(sFilename))
		return false;
	const QWORD nFileSize = r.GetFileSize();
	std::vector<BYTE> v((size_t)std::min<QWORD>(nFileSize, m_nProbeSize));
	const bool bOk = !v.empty() && r.SetPos(0) && r.ReadN(v.data(), (DWORD)v.size());
	r.Close();
	EH26x e = EH26x::Avc;
	return bOk && (Detect(v.data(), v.size(), sFilename, e) || (bAv1 && codec::DetectAv1Stream(std::span<const BYTE>(v.data(), v.size())) != 0));
}

bool CRawVideoParser::ReadFile(int hti)
{
	const QWORD nFileSize = GetReadFileSize();
	std::vector<BYTE> v((size_t)std::min<QWORD>(nFileSize, m_nBlockSize));
	const DWORD nProbe = (DWORD)std::min<QWORD>(nFileSize, m_nProbeSize);
	EH26x e = EH26x::Avc;
	if (!v.empty() && SetReadPos(0) && ReadBytes(v.data(), nProbe, 0, false) && !Detect(v.data(), nProbe, m_sIFilename, e)) {
		const int nAv1 = codec::DetectAv1Stream(std::span<const BYTE>(v.data(), nProbe));
		if (nAv1)
			return ReadAv1(hti, nAv1);
	}
	if (v.empty() || !SetReadPos(0) || !ReadBytes(v.data(), nProbe, 0, false) || !Detect(v.data(), nProbe, m_sIFilename, e)) {
		OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_ERROR, "No H.264/H.265/H.266 elementary stream found!");
		m_sSummary = "This file is not recognized.";
		return false;
	}
	const std::string sCodec = codec::H26xName(e);
	const int htiStream = OSNodeCreate(hti, 0, sCodec + " elementary stream (Annex B byte stream)", "", nFileSize);
	codec::CH26xStream s(e);
	codec::CCodecOutput trace;
	const unsigned nTrace = Settings.nVerbosity >= 3 ? (unsigned)std::min<DWORD>(Settings.nTraceMoviEntries, 100000) : 0;
	s.SetStreamTrace(&trace, nTrace);
	bool bReadError = false;
	QWORD nPos = 0;
	if (!SetReadPos(0))
		bReadError = true;
	while (!bReadError && nPos < nFileSize) {
		const DWORD n = (DWORD)std::min<QWORD>(v.size(), nFileSize - nPos);
		if (!ReadBytes(v.data(), n, 0, false)) {
			bReadError = true;
			break;
		}
		s.Stream(std::span<const BYTE>(v.data(), n));
		nPos += n;
	}
	s.StreamEnd();
	if (bReadError)
		OSNodeCreateAlert(htiStream, CIOService::EPRIORITY::EP_ERROR, "Read error at " + ToString(nPos) + "!");
	if (s.LeadingBytes())
		OSNodeCreateAlert(htiStream, CIOService::EPRIORITY::EP_INFO, ToString(s.LeadingBytes()) + " bytes before the first start code.");
	if (!trace.Empty()) {
		const int htiTrace = OSNodeCreate(htiStream, "Access units (first " + ToString(nTrace) + ")");
		EmitCodecOutput(htiTrace, trace);
	}
	codec::CCodecOutput out;
	s.Summary(out);
	EmitCodecOutput(htiStream, out);
	const std::string sLine = s.SummaryLine();
	if (s.Pictures() == 0)
		m_sSummary = "This might be a raw " + sCodec + " elementary stream, but no picture was found" + (sLine.empty() ? std::string() : " (" + sLine + ")") + ".";
	else
		m_sSummary = "This is a raw " + sCodec + " elementary stream" + (sLine.empty() ? std::string() : " (" + sLine + ")") + ".";
	return !bReadError;
}

// raw AV1: one temporal unit per Frame() (Section 5: from one temporal delimiter OBU to the next, Annex B: temporal_unit_size
// and the temporal_unit()); large OBUs/temporal units are cut to their beginning
static bool Av1Leb128(const BYTE* p, size_t n, size_t& pos, QWORD& v)
{
	v = 0;
	for (int i = 0; i < 8; ++i) {
		if (pos >= n)
			return false;
		const BYTE b = p[pos++];
		v |= (QWORD)(b & 0x7F) << (7 * i);
		if (!(b & 0x80))
			return true;
	}
	return false;
}

bool CRawVideoParser::ReadAv1(int hti, int nFormat)
{
	const QWORD nFileSize = GetReadFileSize();
	const bool bAnnexB = nFormat == 2;
	const int htiStream = OSNodeCreate(hti, 0, bAnnexB ? "AV1 OBU stream (Annex B length delimited format)" : "AV1 OBU stream (low overhead bitstream format)", "", nFileSize);
	std::unique_ptr<codec::CVideoStream> s = codec::CreateAv1Stream(nFormat);
	const unsigned nTrace = Settings.nVerbosity >= 3 ? (unsigned)std::min<DWORD>(Settings.nTraceMoviEntries, 100000) : 0;
	const int htiTrace = nTrace ? OSNodeCreate(htiStream, "Temporal units (first " + ToString(nTrace) + ")") : 0;
	std::vector<BYTE> tu;
	QWORD nPos = 0, nTuStart = 0, nTuSize = 0, nTus = 0;
	bool bReadError = false, bTuCut = false;
	std::string sError;
	auto Emit = [&]() {
		if (tu.empty())
			return;
		codec::CCodecOutput trace;
		const bool bTrace = nTus < nTrace;
		s->Frame(std::span<const BYTE>(tu.data(), tu.size()), -1, bTrace ? &trace : nullptr, bTuCut ? nTuSize : 0);
		if (bTrace) {
			const int h = OSNodeCreate(htiTrace, nTuStart, "Temporal unit " + ToString(nTus), "", nTuSize);
			EmitCodecOutput(h, trace);
		}
		++nTus;
		tu.clear();
		nTuSize = 0;
		bTuCut = false;
	};
	BYTE hdr[24];
	while (nPos < nFileSize) {
		const DWORD nHdr = (DWORD)std::min<QWORD>(sizeof(hdr), nFileSize - nPos);
		if (!SetReadPos(nPos) || !ReadBytes(hdr, nHdr, 0, false)) {
			bReadError = true;
			break;
		}
		if (bAnnexB) {
			size_t k = 0;
			QWORD nSize = 0;
			if (!Av1Leb128(hdr, nHdr, k, nSize) || nSize == 0) {
				sError = "invalid temporal_unit_size at " + ToString(nPos);
				break;
			}
			const QWORD nAll = k + nSize;
			const QWORD nHave = std::min<QWORD>(nAll, nFileSize - nPos);
			const DWORD nRead = (DWORD)std::min<QWORD>(nHave, codec::VIDEO_FRAME_FULL);
			tu.resize(nRead);
			if (!SetReadPos(nPos) || !ReadBytes(tu.data(), nRead, 0, false)) {
				bReadError = true;
				break;
			}
			nTuStart = nPos;
			nTuSize = nAll;
			bTuCut = nRead < nAll;
			Emit();
			if (nAll > nFileSize - nPos) {
				sError = "last temporal unit truncated";
				break;
			}
			nPos += nAll;
			continue;
		}
		// Section 5: obu_header, optional extension, obu_size
		const BYTE b = hdr[0];
		if (b & 0x80) {
			sError = "forbidden bit set in the OBU header at " + ToString(nPos);
			break;
		}
		if (!(b & 0x02)) {
			sError = "OBU without obu_size at " + ToString(nPos) + " (not allowed in the low overhead format)";
			break;
		}
		size_t k = 1 + ((b & 0x04) ? 1u : 0u);
		QWORD nSize = 0;
		if (!Av1Leb128(hdr, nHdr, k, nSize)) {
			sError = "invalid obu_size at " + ToString(nPos);
			break;
		}
		const unsigned nType = (b >> 3) & 0x0F;
		const QWORD nAll = k + nSize;
		if (nType == 2) // temporal delimiter: a new temporal unit
			Emit();
		if (tu.empty())
			nTuStart = nPos;
		nTuSize += nAll;
		if (!bTuCut) {
			const QWORD nHave = std::min<QWORD>(nAll, nFileSize - nPos);
			const size_t nRoom = tu.size() < codec::VIDEO_FRAME_FULL ? codec::VIDEO_FRAME_FULL - tu.size() : 0;
			const DWORD nRead = (DWORD)std::min<QWORD>(nHave, nRoom);
			const size_t nOld = tu.size();
			tu.resize(nOld + nRead);
			if (nRead && (!SetReadPos(nPos) || !ReadBytes(tu.data() + nOld, nRead, 0, false))) {
				bReadError = true;
				break;
			}
			bTuCut = nRead < nAll; // the following OBUs of this temporal unit are skipped
		}
		if (nAll > nFileSize - nPos) {
			sError = "last OBU truncated";
			break;
		}
		nPos += nAll;
	}
	Emit();
	if (bReadError)
		OSNodeCreateAlert(htiStream, CIOService::EPRIORITY::EP_ERROR, "Read error at " + ToString(nPos) + "!");
	if (!sError.empty())
		OSNodeCreateAlert(htiStream, CIOService::EPRIORITY::EP_ERROR, "Stream error: " + sError + "!");
	codec::CCodecOutput out;
	s->Summary(out);
	EmitCodecOutput(htiStream, out);
	const std::string sLine = s->SummaryLine();
	m_sSummary = "This is a raw AV1 OBU stream" + std::string(bAnnexB ? " (Annex B)" : "") + ", " + ToString(nTus) + " temporal units" + (sLine.empty() ? std::string() : " (" + sLine + ")") + ".";
	return !bReadError;
}
