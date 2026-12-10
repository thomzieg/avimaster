#include "Helper.h"
#include "FLACParser.h"
#include "ID3Parser.h"

// Native FLAC (RFC 9639): "fLaC", metadata blocks, audio frames
// An ID3v2 tag in front and ID3v1/APEv2 tags at the end are not part of the specification, but common.

CFLACParser::CFLACParser( CIOService& ioservice ) : CParser(ioservice)
{
}

/*static*/ bool CFLACParser::Probe(BYTE buffer[12])
{
	return buffer[0] == 'f' && buffer[1] == 'L' && buffer[2] == 'a' && buffer[3] == 'C';
}

/*static*/ bool CFLACParser::ProbeID3(BYTE buffer[12], const std::string& sFilename)
{
	if (buffer[0] != 'I' || buffer[1] != 'D' || buffer[2] != '3')
		return false;
	ior r;
	if (!r.Open(sFilename))
		return false;
	const QWORD nFileSize = r.GetFileSize();
	QWORD nPos = 0;
	bool bFound = false;
	for (int i = 0; i < 4 && nPos + 10 <= nFileSize; ++i) {
		BYTE h[10];
		if (!r.SetPos(nPos) || !r.ReadN(h, sizeof(h)))
			break;
		if (h[0] != 'I' || h[1] != 'D' || h[2] != '3') {
			bFound = (memcmp(h, "fLaC", 4) == 0);
			break;
		}
		const QWORD nSize = ((QWORD)(h[6] & 0x7f) << 21) | ((QWORD)(h[7] & 0x7f) << 14) | ((QWORD)(h[8] & 0x7f) << 7) | (QWORD)(h[9] & 0x7f);
		nPos += 10 + nSize + ((h[3] >= 4 && (h[5] & 0x10) != 0) ? 10u : 0u);
		BYTE m[4];
		if (nPos + 4 <= nFileSize && r.SetPos(nPos) && r.ReadN(m, sizeof(m)) && memcmp(m, "fLaC", 4) == 0) {
			bFound = true;
			break;
		}
	}
	r.Close();
	return bFound;
}

/*static*/ bool CFLACParser::HasFlacExtension(const std::string& sFilename)
{
	const size_t nDot = sFilename.find_last_of('.');
	if (nDot == std::string::npos)
		return false;
	std::string sExt = sFilename.substr(nDot + 1);
	for (size_t i = 0; i < sExt.size(); ++i)
		sExt[i] = (char)tolower(static_cast<unsigned char>(sExt[i]));
	return sExt == "flac" || sExt == "fla";
}

/*static*/ bool CFLACParser::ConfirmFrames(const BYTE* p, size_t n, size_t nStart, bool bWholeFile)
{
	FRAMEHEADER cur;
	if (nStart + 6 > n || !ParseFrameHeader(p + nStart, (DWORD)std::min<size_t>(16, n - nStart), cur) || !cur.bCRC8Ok)
		return false;
	size_t s = nStart;
	DWORD nLinks = 0;
	while (nLinks < 2) { // three linked frames are a safe confirmation (MPEG-2 ADTS uses the same sync bits)
		WORD crc = 0;
		size_t k = s;
		const size_t nMax = std::min<size_t>(n, s + m_nMaxProbeFrame);
		bool bLinked = false;
		for (size_t i = s + cur.nHeaderSize + 2; i < nMax; ++i) {
			while (k + 2 < i)
				crc = codec::Crc16Update(crc, p[k++]);
			if (i + 1 < n && p[i] == 0xFF && (p[i + 1] & 0xFE) == 0xF8) {
				FRAMEHEADER h;
				if (ParseFrameHeader(p + i, (DWORD)std::min<size_t>(16, n - i), h) && h.bCRC8Ok && h.bVariable == cur.bVariable
					&& h.nNumber == (cur.bVariable ? cur.nNumber + cur.nBlockSize : cur.nNumber + 1)
					&& crc == (WORD)((p[i - 2] << 8) | p[i - 1])) {
					bLinked = true;
					s = i;
					cur = h;
					++nLinks;
					break;
				}
			}
		}
		if (!bLinked) { // the last frame of a short file: it must end exactly at the end of the file with a valid CRC-16
			if (!bWholeFile || nMax != n || n - s < cur.nHeaderSize + 2)
				return false;
			while (k + 2 < n)
				crc = codec::Crc16Update(crc, p[k++]);
			return crc == (WORD)((p[n - 2] << 8) | p[n - 1]);
		}
	}
	return true;
}

/*static*/ bool CFLACParser::LocateStream(const BYTE* p, size_t n, bool bWholeFile, bool bAllowJunk, size_t& nStart, bool& bHeaderless)
{
	const size_t nLimit = std::min<size_t>(n, bAllowJunk ? (size_t)m_nMaxJunk + 1 : 1);
	for (size_t i = 0; i < nLimit; ++i) {
		if (i + 8 <= n && memcmp(p + i, "fLaC", 4) == 0 && (p[i + 4] & 0x7f) <= 6) {
			nStart = i;
			bHeaderless = false;
			return true;
		}
		if (i + 2 <= n && p[i] == 0xFF && (p[i + 1] & 0xFE) == 0xF8 && ConfirmFrames(p, n, i, bWholeFile)) {
			nStart = i;
			bHeaderless = true;
			return true;
		}
	}
	return false;
}

/*static*/ bool CFLACParser::ProbeOther(BYTE buffer[12], const std::string& sFilename)
{
	const bool bSync = (buffer[0] == 0xFF && (buffer[1] & 0xFE) == 0xF8);
	const bool bExt = HasFlacExtension(sFilename);
	if (!bSync && !bExt)
		return false;
	ior r;
	if (!r.Open(sFilename))
		return false;
	const QWORD nFileSize = r.GetFileSize();
	std::vector<BYTE> v((size_t)std::min<QWORD>(nFileSize, m_nProbeSize));
	bool bOk = !v.empty() && r.SetPos(0) && r.ReadN(v.data(), (DWORD)v.size());
	r.Close();
	size_t nStart = 0;
	bool bHeaderless = false;
	return bOk && LocateStream(v.data(), v.size(), v.size() == nFileSize, bExt, nStart, bHeaderless);
}

// -------------------------------------------------------------------------------------------------------------------------
// helpers

/*static*/ std::string CFLACParser::Utf8Text(const BYTE* p, size_t n, size_t nMax)
{
	size_t l = std::min<size_t>(n, nMax);
	if (l < n) {
		while (l > 0 && (p[l] & 0xC0) == 0x80) // don't cut a UTF-8 sequence
			--l;
	}
	std::string s = CID3Parser::StringFromUTF8Safe(p, (DWORD)l);
	for (size_t i = 0; i < s.size(); ++i) {
		if (static_cast<unsigned>(s[i]) < 0x20u)
			s[i] = ' ';
	}
	if (l < n)
		s += "...";
	return s;
}

/*static*/ std::string CFLACParser::AsciiText(const BYTE* p, size_t n)
{
	std::string s;
	for (size_t i = 0; i < n && p[i] != 0; ++i)
		s += (p[i] >= 0x20 && p[i] < 0x7f) ? (char)p[i] : '.';
	return s;
}

/*static*/ std::string CFLACParser::Fixed(double f, int nDigits)
{
	std::stringstream s;
	s << std::fixed << std::setprecision(nDigits) << f;
	return s.str();
}

/*static*/ std::string CFLACParser::HexBytes(const BYTE* p, size_t n)
{
	std::string s;
	for (size_t i = 0; i < n; ++i)
		s += ToHexString(p[i]);
	return s;
}

/*static*/ std::string CFLACParser::BlockTypeName(BYTE nType)
{
	switch (nType) {
	case 0: return "STREAMINFO";
	case 1: return "PADDING";
	case 2: return "APPLICATION";
	case 3: return "SEEKTABLE";
	case 4: return "VORBIS_COMMENT";
	case 5: return "CUESHEET";
	case 6: return "PICTURE";
	case 127: return "invalid (127)";
	default: return "reserved (" + ToString((unsigned)nType) + ")";
	}
}

/*static*/ std::string CFLACParser::PictureTypeName(DWORD nType)
{
	static constexpr const char* s_aNames[] = { "Other", "32x32 pixels file icon (PNG only)", "Other file icon", "Cover (front)", "Cover (back)",
		"Leaflet page", "Media (e.g. label side of CD)", "Lead artist/lead performer/soloist", "Artist/performer", "Conductor", "Band/Orchestra",
		"Composer", "Lyricist/text writer", "Recording Location", "During recording", "During performance", "Movie/video screen capture",
		"A bright coloured fish", "Illustration", "Band/artist logotype", "Publisher/Studio logotype" };
	if (nType < sizeof(s_aNames) / sizeof(s_aNames[0]))
		return ToString(nType) + " (" + s_aNames[nType] + ")";
	return ToString(nType) + " (reserved)";
}

/*static*/ std::string CFLACParser::ChannelAssignmentName(BYTE nAssignment)
{
	switch (nAssignment) {
	case 0: return "mono";
	case 1: return "left, right";
	case 2: return "left, right, center";
	case 3: return "front left, front right, back left, back right";
	case 4: return "5.0";
	case 5: return "5.1";
	case 6: return "6.1";
	case 7: return "7.1";
	case 8: return "left/side stereo";
	case 9: return "right/side stereo";
	case 10: return "mid/side stereo";
	default: return "reserved";
	}
}

/*static*/ std::string CFLACParser::SubframeTypeName(BYTE b)
{
	const BYTE t = (BYTE)((b >> 1) & 0x3f);
	std::string s;
	if (t == 0)
		s = "CONSTANT";
	else if (t == 1)
		s = "VERBATIM";
	else if (t >= 8 && t <= 12)
		s = "FIXED order " + ToString((unsigned)(t - 8));
	else if (t >= 32)
		s = "LPC order " + ToString((unsigned)(t - 31));
	else
		s = "reserved type " + ToString((unsigned)t);
	if (b & 0x01)
		s += ", wasted bits";
	if (b & 0x80)
		s += ", padding bit set (invalid)";
	return s;
}

bool CFLACParser::ReadAt(QWORD nPos, void* p, DWORD n)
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
	if (n > m_nWindowSize / 2) { // large blocks are read directly
		if (!SetReadPos(nPos))
			return false;
		return ReadBytes(p, n, 0, false);
	}
	if (m_vWin.size() < m_nWindowSize)
		m_vWin.resize(m_nWindowSize);
	m_nWinPos = nPos >= 64 ? nPos - 64 : 0; // a little bit of look back
	m_nWinLen = (DWORD)std::min<QWORD>(m_nWindowSize, nFileSize - m_nWinPos);
	if (!SetReadPos(m_nWinPos) || !ReadBytes(m_vWin.data(), m_nWinLen, 0, false)) {
		m_nWinLen = 0;
		return false;
	}
	memcpy(p, m_vWin.data() + (size_t)(nPos - m_nWinPos), n);
	return true;
}

int CFLACParser::ByteAtSlow(QWORD nPos)
{
	BYTE b;
	if (!ReadAt(nPos, &b, 1))
		return -1;
	return b;
}

// -------------------------------------------------------------------------------------------------------------------------
// metadata block decoders

void CFLACParser::DecodeMetadataBlock(int hti, BYTE nType, const BYTE* p, DWORD n)
{
	switch (nType) {
	case 0:
		DecodeStreamInfo(hti, p, n);
		break;
	case 1: {
		DWORD nNonZero = 0;
		for (DWORD i = 0; i < n; ++i)
			nNonZero += (p[i] != 0);
		OSNodeCreateValue(hti, "Padding: " + ToString(n) + " bytes");
		if (nNonZero)
			OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_INFO, ToString(nNonZero) + " padding bytes are not zero!");
		break;
	}
	case 2:
		DecodeApplication(hti, p, n);
		break;
	case 3:
		DecodeSeekTable(hti, p, n);
		break;
	case 4:
		++m_nVorbisCommentBlocks;
		DecodeVorbisComment(hti, p, n);
		break;
	case 5:
		DecodeCueSheet(hti, p, n);
		break;
	case 6:
		DecodePicture(hti, p, n);
		break;
	case 127:
		OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_ERROR, "Invalid metadata block type 127!");
		DumpBytes(p, std::min<DWORD>(n, 32), hti);
		break;
	default:
		OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_WARNING, "Reserved metadata block type " + ToString((unsigned)nType) + ", not decoded!");
		DumpBytes(p, std::min<DWORD>(n, 32), hti);
		break;
	}
}

void CFLACParser::DecodeStreamInfo(int hti, const BYTE* p, DWORD n)
{
	++m_nStreamInfoBlocks;
	if (n < 34) {
		OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_ERROR, "STREAMINFO too short (" + ToString(n) + " bytes, 34 expected)!");
		return;
	}
	if (n != 34)
		OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_WARNING, "STREAMINFO length " + ToString(n) + " (34 expected)!");
	STREAMINFO si;
	si.bValid = true;
	si.nMinBlock = BE16(p);
	si.nMaxBlock = BE16(p + 2);
	si.nMinFrame = BE24(p + 4);
	si.nMaxFrame = BE24(p + 7);
	CBitReaderMSB br(p + 10, 8);
	si.nSampleRate = (DWORD)br.Get(20);
	si.nChannels = (DWORD)br.Get(3) + 1;
	si.nBits = (DWORD)br.Get(5) + 1;
	si.nTotalSamples = br.Get(36);
	OSNodeCreateValue(hti, "Block size: min " + ToString(si.nMinBlock) + ", max " + ToString(si.nMaxBlock) + " samples" + (si.nMinBlock == si.nMaxBlock ? " (fixed)" : ""));
	OSNodeCreateValue(hti, "Frame size: min " + (si.nMinFrame ? ToString(si.nMinFrame) : std::string("unknown")) + ", max " + (si.nMaxFrame ? ToString(si.nMaxFrame) : std::string("unknown")) + " bytes");
	OSNodeCreateValue(hti, "Sample rate: " + ToString(si.nSampleRate) + " Hz, channels: " + ToString(si.nChannels) + ", bits per sample: " + ToString(si.nBits));
	std::string s = "Total samples: " + (si.nTotalSamples ? ToString(si.nTotalSamples) : std::string("unknown (0)"));
	if (si.nTotalSamples && si.nSampleRate)
		s += " (" + Fixed((double)si.nTotalSamples / si.nSampleRate, 3) + " s)";
	OSNodeCreateValue(hti, s);
	bool bZero = true;
	for (DWORD i = 18; i < 34; ++i)
		bZero &= (p[i] == 0);
	OSNodeCreateValue(hti, "MD5 of the unencoded audio: " + (bZero ? std::string("not set (all zero)") : HexBytes(p + 18, 16)));
	if (si.nMinBlock < 16)
		OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_ERROR, "Minimum block size < 16!");
	if (si.nMaxBlock < si.nMinBlock)
		OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_ERROR, "Maximum block size < minimum block size!");
	if (si.nMinFrame && si.nMaxFrame && si.nMaxFrame < si.nMinFrame)
		OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_ERROR, "Maximum frame size < minimum frame size!");
	if (si.nSampleRate == 0)
		OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_ERROR, "Sample rate 0 is invalid for audio!");
	if (si.nBits < 4)
		OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_ERROR, "Bits per sample < 4!");
	if (!m_StreamInfo.bValid)
		m_StreamInfo = si;
}

void CFLACParser::DecodeApplication(int hti, const BYTE* p, DWORD n) const
{
	if (n < 4) {
		OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_ERROR, "APPLICATION block too short!");
		return;
	}
	const DWORD nID = BE32(p);
	std::string sName;
	switch (nID) {
	case 0x72696666: sName = " (foreign metadata: RIFF)"; break; // 'riff'
	case 0x61696666: sName = " (foreign metadata: AIFF)"; break; // 'aiff'
	case 0x77363420: sName = " (foreign metadata: Wave64)"; break; // 'w64 '
	case 0x41544348: sName = " (FlacFile)"; break; // 'ATCH'
	case 0x43756573: sName = " (Cue sheet)"; break; // 'Cues'
	case 0x58424154: sName = " (XBAT, Steinberg)"; break;
	case 0x696d6167: sName = " (image)"; break; // 'imag'
	default: break;
	}
	OSNodeCreateValue(hti, "Application ID: '" + AsciiText(p, 4) + "' (0x" + ToHexString(nID) + ")" + sName + ", " + ToString(n - 4) + " bytes of data");
	if (n > 4 && Settings.nVerbosity >= 3)
		DumpBytes(p + 4, std::min<DWORD>(n - 4, 32), hti);
}

void CFLACParser::DecodeSeekTable(int hti, const BYTE* p, DWORD n)
{
	++m_nSeekTableBlocks;
	if (n % 18 != 0)
		OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_ERROR, "SEEKTABLE length " + ToString(n) + " is not a multiple of 18!");
	const DWORD nPoints = n / 18;
	DWORD nPlaceholders = 0, nNotAscending = 0, nAfterPlaceholder = 0;
	const DWORD nShow = (Settings.nVerbosity >= 4 ? nPoints : std::min<DWORD>(nPoints, m_nMaxExamples));
	QWORD nLast = 0;
	bool bHaveLast = false;
	OSNodeCreateValue(hti, ToString(nPoints) + " seek points");
	for (DWORD i = 0; i < nPoints; ++i) {
		SEEKPOINT sp;
		sp.nSample = BE64(p + i * 18);
		sp.nOffset = BE64(p + i * 18 + 8);
		sp.nSamples = BE16(p + i * 18 + 16);
		const bool bPlaceholder = (sp.nSample == 0xFFFFFFFFFFFFFFFFull);
		if (i < nShow)
			OSNodeCreateValue(hti, "#" + ToString(i) + ": " + (bPlaceholder ? std::string("placeholder") : "sample " + ToString(sp.nSample) + ", offset " + ToString(sp.nOffset) + ", " + ToString(sp.nSamples) + " samples"));
		if (bPlaceholder) {
			++nPlaceholders;
			continue;
		}
		if (nPlaceholders)
			++nAfterPlaceholder;
		if (bHaveLast && sp.nSample <= nLast)
			++nNotAscending;
		nLast = sp.nSample;
		bHaveLast = true;
		if (m_vSeekPoints.size() < m_nMaxFramesTracked)
			m_vSeekPoints.push_back(sp);
	}
	if (nShow < nPoints)
		OSNodeCreateValue(hti, "... " + ToString(nPoints - nShow) + " more seek points (use -v4 to show all)");
	if (nPlaceholders)
		OSNodeCreateValue(hti, ToString(nPlaceholders) + " placeholder points");
	if (nNotAscending)
		OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_ERROR, ToString(nNotAscending) + " seek points are not in ascending sample order or duplicates!");
	if (nAfterPlaceholder)
		OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_ERROR, ToString(nAfterPlaceholder) + " seek points follow a placeholder point (placeholders must be last)!");
}

void CFLACParser::DecodeVorbisComment(int hti, const BYTE* p, DWORD n)
{
	if (n < 4 || LE32(p) > n - 4) {
		OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_ERROR, "Comment header truncated (vendor string)!");
		return;
	}
	const DWORD nVendor = LE32(p);
	DWORD pos = 4;
	m_sVendor = Utf8Text(p + pos, nVendor, 256);
	OSNodeCreateValue(hti, "Vendor: \"" + m_sVendor + "\"");
	pos += nVendor;
	if (n - pos < 4) {
		OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_ERROR, "Comment header truncated (comment count)!");
		return;
	}
	const DWORD nCount = LE32(p + pos);
	pos += 4;
	OSNodeCreateValue(hti, ToString(nCount) + " comments");
	const DWORD nShow = (Settings.nVerbosity >= 4 ? 1000u : m_nMaxShown);
	const size_t nMaxLen = (Settings.nVerbosity >= 4 ? 4000u : 200u);
	DWORD nNoEquals = 0, nBadName = 0;
	for (DWORD i = 0; i < nCount; ++i) {
		if (n - pos < 4 || LE32(p + pos) > n - pos - 4) {
			OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_ERROR, "Comment header truncated (comment #" + ToString(i) + " of " + ToString(nCount) + ")!");
			return;
		}
		const DWORD nLen = LE32(p + pos);
		pos += 4;
		const BYTE* q = p + pos;
		const void* e = memchr(q, '=', nLen);
		if (!e)
			++nNoEquals;
		else {
			for (const BYTE* c = q; c < static_cast<const BYTE*>(e); ++c) {
				if (*c < 0x20 || *c > 0x7d) {
					++nBadName;
					break;
				}
			}
		}
		if (i < nShow)
			OSNodeCreateValue(hti, Utf8Text(q, nLen, nMaxLen));
		else if (i == nShow)
			OSNodeCreateValue(hti, "... " + ToString(nCount - nShow) + " more comments" + (Settings.nVerbosity < 4 ? " (use -v4 to show more)" : ""));
		pos += nLen;
	}
	if (nNoEquals)
		OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_WARNING, ToString(nNoEquals) + " comments without '=' (NAME=value expected)!");
	if (nBadName)
		OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_WARNING, ToString(nBadName) + " comment field names with invalid characters!");
	if (pos < n)
		OSNodeCreateValue(hti, 3, ToString(n - pos) + " bytes after the comments");
}

void CFLACParser::DecodeCueSheet(int hti, const BYTE* p, DWORD n) const
{
	if (n < 396) {
		OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_ERROR, "CUESHEET too short!");
		return;
	}
	const bool bCD = (p[136] & 0x80) != 0;
	const DWORD nTracks = p[395];
	OSNodeCreateValue(hti, "Media catalog number: \"" + AsciiText(p, 128) + "\"");
	OSNodeCreateValue(hti, "Lead-in samples: " + ToString(BE64(p + 128)) + ", CD-DA: " + (bCD ? "yes" : "no") + ", tracks: " + ToString(nTracks));
	if ((p[136] & 0x7f) != 0)
		OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_WARNING, "Reserved bits are not zero!");
	if (nTracks == 0)
		OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_ERROR, "No tracks (at least the lead-out track is required)!");
	else if (bCD && nTracks > 100)
		OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_ERROR, "More than 100 tracks for CD-DA!");
	DWORD pos = 396;
	for (DWORD t = 0; t < nTracks; ++t) {
		if (n - pos < 36) {
			OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_ERROR, "CUESHEET truncated (track #" + ToString(t) + ")!");
			return;
		}
		const BYTE* q = p + pos;
		const QWORD nOffset = BE64(q);
		const DWORD nNumber = q[8];
		const DWORD nIndices = q[35];
		const int h = OSNodeCreateValue(hti, "Track " + ToString(nNumber) + (nNumber == 170 || nNumber == 255 ? " (lead-out)" : "") + ": offset " + ToString(nOffset)
			+ " samples, ISRC \"" + AsciiText(q + 9, 12) + "\", " + ((q[21] & 0x80) ? "non-audio" : "audio") + ", pre-emphasis " + ((q[21] & 0x40) ? "yes" : "no")
			+ ", " + ToString(nIndices) + " index points");
		if (bCD && nOffset % 588 != 0)
			OSNodeCreateAlert(h, CIOService::EPRIORITY::EP_WARNING, "Track offset is not a multiple of 588 samples (CD-DA)!");
		if (nNumber == 0)
			OSNodeCreateAlert(h, CIOService::EPRIORITY::EP_ERROR, "Track number 0 is not allowed!");
		pos += 36;
		for (DWORD i = 0; i < nIndices; ++i) {
			if (n - pos < 12) {
				OSNodeCreateAlert(h, CIOService::EPRIORITY::EP_ERROR, "CUESHEET truncated (index point)!");
				return;
			}
			if (i < m_nMaxShown)
				OSNodeCreateValue(h, "Index " + ToString((unsigned)p[pos + 8]) + ": offset " + ToString(BE64(p + pos)) + " samples");
			pos += 12;
		}
	}
	if (pos < n)
		OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_WARNING, ToString(n - pos) + " bytes after the last track!");
}

void CFLACParser::DecodePicture(int hti, const BYTE* p, DWORD n) const
{
	if (n < 32) {
		OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_ERROR, "PICTURE block too short!");
		return;
	}
	const DWORD nType = BE32(p);
	DWORD pos = 4;
	const DWORD nMime = BE32(p + pos);
	pos += 4;
	if (nMime > n - pos) {
		OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_ERROR, "PICTURE truncated (MIME type)!");
		return;
	}
	const std::string sMime = AsciiText(p + pos, std::min<DWORD>(nMime, 256));
	pos += nMime;
	if (n - pos < 4 || BE32(p + pos) > n - pos - 4) {
		OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_ERROR, "PICTURE truncated (description)!");
		return;
	}
	const DWORD nDesc = BE32(p + pos);
	pos += 4;
	const std::string sDesc = Utf8Text(p + pos, nDesc, 256);
	pos += nDesc;
	if (n - pos < 20) {
		OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_ERROR, "PICTURE truncated (dimensions)!");
		return;
	}
	const DWORD nWidth = BE32(p + pos), nHeight = BE32(p + pos + 4), nDepth = BE32(p + pos + 8), nColors = BE32(p + pos + 12), nData = BE32(p + pos + 16);
	pos += 20;
	OSNodeCreateValue(hti, "Picture type: " + PictureTypeName(nType));
	OSNodeCreateValue(hti, "MIME type: \"" + sMime + "\", description: \"" + sDesc + "\"");
	OSNodeCreateValue(hti, "Width " + ToString(nWidth) + ", height " + ToString(nHeight) + ", color depth " + ToString(nDepth) + " bits, colors " + ToString(nColors) + (nColors == 0 ? " (not indexed)" : ""));
	const DWORD nAvail = n - pos;
	OSNodeCreateValue(hti, "Picture data: " + ToString(nData) + " bytes" + (nMime == 3 && memcmp(p + 8, "-->", 3) == 0 ? std::string(" (URL: \"" + AsciiText(p + pos, std::min<DWORD>(nAvail, 256)) + "\")") : ", format " + CID3Parser::GetImageFormat(p + pos, std::min<DWORD>(nAvail, nData))));
	if (nType > 20)
		OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_WARNING, "Reserved picture type!");
	if (nData > nAvail)
		OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_ERROR, "Picture data length exceeds the block (" + ToString(nAvail) + " bytes available)!");
	else if (nData < nAvail)
		OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_WARNING, ToString(nAvail - nData) + " bytes after the picture data!");
}

// -------------------------------------------------------------------------------------------------------------------------
// frames

/*static*/ bool CFLACParser::ParseFrameHeader(const BYTE* p, DWORD n, FRAMEHEADER& h)
{
	return codec::ParseFlacFrameHeader(p, n, h);
}
void CFLACParser::FinishFrame(int hti, QWORD nPos, QWORD nEnd, const FRAMEHEADER& h, bool bCRC16Ok, bool bLastFrame)
{
	const QWORD nSize = nEnd - nPos;
	const bool bTrace = (m_nFrames < Settings.nTraceMoviEntries);
	if (m_vFrames.size() < m_nMaxFramesTracked)
		m_vFrames.push_back({ nPos, m_nSamples });
	else
		m_bFramesCapped = true;
	const STREAMINFO& si = m_StreamInfo;
	std::string sProblem;
	if (!bCRC16Ok) {
		++m_nCRC16Errors;
		sProblem = "CRC-16 error";
	}
	std::string sChange;
	if (si.bValid) {
		const bool bRateDiff = (h.nSampleRate != 0 && h.nSampleRate != si.nSampleRate);
		const bool bChannelsDiff = (h.nChannels != si.nChannels);
		const bool bBitsDiff = (h.nBits != 0 && h.nBits != si.nBits);
		if (m_nFrames == 0) {
			m_bFirstRateOk = !bRateDiff;
			m_bFirstChannelsOk = !bChannelsDiff;
			m_bFirstBitsOk = !bBitsDiff;
		}
		auto Add = [](std::string& s, const char* sText) { s += (s.empty() ? "" : ", ") + std::string(sText); };
		if (bRateDiff) {
			if (m_bFirstRateOk) {
				++m_nRateChanges;
				Add(sChange, "sample rate changes");
			} else {
				++m_nRateMismatch;
				Add(sProblem, "sample rate differs from STREAMINFO");
			}
		}
		if (bChannelsDiff) {
			if (m_bFirstChannelsOk) {
				++m_nChannelChanges;
				Add(sChange, "number of channels changes");
			} else {
				++m_nChannelMismatch;
				Add(sProblem, "channels differ from STREAMINFO");
			}
		}
		if (bBitsDiff) {
			if (m_bFirstBitsOk) {
				++m_nBitsChanges;
				Add(sChange, "bits per sample change");
			} else {
				++m_nBitsMismatch;
				Add(sProblem, "bits per sample differ from STREAMINFO");
			}
		}
	}
	if (m_nFrames == 0)
		m_FirstHeader = h;
	const bool bNewParams = (m_nFrames > 0 && (h.nSampleRate != m_nPrevRate || h.nChannels != m_nPrevChannels || h.nBits != m_nPrevBits));
	if (bNewParams)
		++m_nParamEvents;
	m_nPrevRate = h.nSampleRate;
	m_nPrevChannels = h.nChannels;
	m_nPrevBits = h.nBits;
	const DWORD nRate = h.nSampleRate ? h.nSampleRate : (si.bValid ? si.nSampleRate : 0);
	const DWORD nBits = h.nBits ? h.nBits : (si.bValid ? si.nBits : 0);
	if (nRate)
		m_fDuration += (double)h.nBlockSize / nRate;
	else
		m_bDurationKnown = false;
	if (nBits)
		m_fPcmBits += (double)h.nBlockSize * h.nChannels * nBits;
	else
		m_bPcmKnown = false;
	if (bTrace) {
		const int htiFrame = OSNodeCreate(hti, nPos, "", "Frame #" + ToString(m_nFrames), nSize);
		const int nSub = ByteAt(nPos + h.nHeaderSize);
		OSNodeCreateValue(htiFrame, (h.bVariable ? "variable blocksize, sample number " : "fixed blocksize, frame number ") + ToString(h.nNumber)
			+ ", block size " + ToString(h.nBlockSize) + ", sample rate " + (h.nSampleRate ? ToString(h.nSampleRate) + " Hz" : std::string("from STREAMINFO"))
			+ ", channels " + ToString(h.nChannels) + " (" + ChannelAssignmentName(h.nChannelAssignment) + "), bits per sample " + (h.nBits ? ToString(h.nBits) : std::string("from STREAMINFO")));
		OSNodeCreateValue(htiFrame, "Header " + ToString(h.nHeaderSize) + " bytes, CRC-8 0x" + ToHexString(h.nCRC8) + " ok, CRC-16 " + (bCRC16Ok ? "ok" : "ERROR")
			+ (nSub >= 0 ? ", first subframe " + SubframeTypeName((BYTE)nSub) : std::string()));
		if (!sProblem.empty())
			OSNodeCreateAlert(htiFrame, CIOService::EPRIORITY::EP_ERROR, sProblem + "!");
		if (!sChange.empty() && bNewParams)
			OSNodeCreateAlert(htiFrame, CIOService::EPRIORITY::EP_WARNING, "Stream parameter change: " + sChange + " (differs from STREAMINFO and the first frame)!");
		++m_nTracedFrames;
	} else if ((!sProblem.empty() || (!sChange.empty() && bNewParams)) && m_vExamples.size() < m_nMaxExamples)
		m_vExamples.push_back("Frame #" + ToString(m_nFrames) + " at " + ToString(nPos) + ": " + sProblem + (!sProblem.empty() && !sChange.empty() ? ", " : "") + sChange
			+ (h.nSampleRate ? " (" + ToString(h.nSampleRate) + " Hz, " : " (") + ToString(h.nChannels) + " channels" + (h.nBits ? ", " + ToString(h.nBits) + " bits)" : ")"));
	m_nSamples += h.nBlockSize;
	m_nMinBlock = std::min<DWORD>(m_nMinBlock, h.nBlockSize);
	m_nMaxBlock = std::max<DWORD>(m_nMaxBlock, h.nBlockSize);
	if (!bLastFrame)
		m_nMinBlockNotLast = std::min<DWORD>(m_nMinBlockNotLast, h.nBlockSize);
	m_nMinFrameSize = std::min<QWORD>(m_nMinFrameSize, nSize);
	m_nMaxFrameSize = std::max<QWORD>(m_nMaxFrameSize, nSize);
	++m_nFrames;
	if (Settings.nFastmodeCount > 0 && m_nFrames >= Settings.nFastmodeCount)
		m_bStopped = true;
	OSStatsSet(nPos);
}

bool CFLACParser::ScanFrames(int hti, QWORD nStart, QWORD nEnd)
{
	const int htiFrames = OSNodeCreate(hti, nStart, "Audio Frames", "", nEnd - nStart);
	if (nStart >= nEnd) {
		OSNodeCreateAlert(htiFrames, CIOService::EPRIORITY::EP_WARNING, "No audio frames!");
		return true;
	}
	BYTE hb[16];
	auto TryHeader = [&](QWORD nPos, FRAMEHEADER& h) -> bool {
		const DWORD n = (DWORD)std::min<QWORD>(sizeof(hb), nEnd - nPos);
		if (n < 6 || !ReadAt(nPos, hb, n))
			return false;
		return ParseFrameHeader(hb, n, h) && h.bCRC8Ok;
	};
	FRAMEHEADER cur;
	QWORD S = nStart;
	if (!TryHeader(S, cur)) {
		FRAMEHEADER h;
		const DWORD n = (DWORD)std::min<QWORD>(sizeof(hb), nEnd - S);
		if (n >= 6 && ReadAt(S, hb, n) && ParseFrameHeader(hb, n, h))
			OSNodeCreateAlert(htiFrames, CIOService::EPRIORITY::EP_ERROR, "CRC-8 error in the first frame header (0x" + ToHexString(h.nCRC8) + ", calculated 0x" + ToHexString(codec::Crc8(hb, h.nHeaderSize - 1)) + ")!");
		else
			OSNodeCreateAlert(htiFrames, CIOService::EPRIORITY::EP_ERROR, "No valid frame header at the start of the audio data!");
		QWORD p = S + 1;
		bool bFound = false;
		for (; p + 6 <= nEnd; ++p) {
			if (ByteAt(p) == 0xFF && (ByteAt(p + 1) & 0xFE) == 0xF8 && TryHeader(p, cur)) {
				bFound = true;
				break;
			}
		}
		if (!bFound) {
			OSNodeCreateAlert(htiFrames, CIOService::EPRIORITY::EP_ERROR, "No valid frame header found in " + ToString(nEnd - nStart) + " bytes!");
			return true;
		}
		OSNodeCreateAlert(htiFrames, CIOService::EPRIORITY::EP_WARNING, "First valid frame header at " + ToString(p) + ", " + ToString(p - S) + " bytes skipped!");
		S = p;
	}
	m_nFirstFrame = S;
	m_bFirstVariable = cur.bVariable;
	const QWORD nLimit = (m_StreamInfo.bValid && m_StreamInfo.nMaxFrame > 0 ? (QWORD)m_StreamInfo.nMaxFrame + 1024 : 4 * 1024 * 1024);
	WORD crc = 0;
	QWORD k = S;
	QWORD i = S + cur.nHeaderSize + 2;
	bool bFallback = false;
	QWORD nFallback = 0;
	FRAMEHEADER hFallback;
	auto Expected = [](const FRAMEHEADER& h) { return h.bVariable ? h.nNumber + h.nBlockSize : h.nNumber + 1; };
	auto Next = [&](QWORD nNew, const FRAMEHEADER& h, bool bCRC16Ok) {
		FinishFrame(htiFrames, S, nNew, cur, bCRC16Ok, false);
		if (h.bVariable != cur.bVariable) {
			++m_nStrategyChanges;
			if (m_vExamples.size() < m_nMaxExamples)
				m_vExamples.push_back("Frame #" + ToString(m_nFrames) + " at " + ToString(nNew) + ": blocking strategy changes");
		} else if (h.nNumber != Expected(cur)) {
			++m_nNumberErrors;
			if (m_vExamples.size() < m_nMaxExamples)
				m_vExamples.push_back("Frame #" + ToString(m_nFrames) + " at " + ToString(nNew) + (cur.bVariable ? ": sample number " : ": frame number ") + ToString(h.nNumber) + ", expected " + ToString(Expected(cur)));
		}
		S = nNew;
		cur = h;
		crc = 0;
		k = S;
		i = S + cur.nHeaderSize + 2;
		bFallback = false;
	};
	while (!m_bStopped) {
		if (i >= nEnd) { // the last frame ends at the end of the audio data
			while (k + 2 < nEnd) {
				crc = codec::Crc16Update(crc, (BYTE)ByteAt(k));
				++k;
			}
			const bool bOk = (nEnd - S >= 2 && crc == (WORD)((ByteAt(nEnd - 2) << 8) | ByteAt(nEnd - 1)));
			if (!bOk && bFallback) {
				++m_nResyncs;
				Next(nFallback, hFallback, false);
				continue;
			}
			FinishFrame(htiFrames, S, nEnd, cur, bOk, true);
			break;
		}
		while (k + 2 < i) {
			crc = codec::Crc16Update(crc, (BYTE)ByteAt(k));
			++k;
		}
		if (ByteAt(i) == 0xFF && (ByteAt(i + 1) & 0xFE) == 0xF8) {
			FRAMEHEADER h;
			if (TryHeader(i, h)) {
				const bool bCRC = (crc == (WORD)((ByteAt(i - 2) << 8) | ByteAt(i - 1)));
				const bool bNumber = (h.bVariable == cur.bVariable && h.nNumber == Expected(cur));
				if (bCRC || bNumber) {
					Next(i, h, bCRC);
					continue;
				}
				if (!bFallback && h.bVariable == cur.bVariable) {
					bFallback = true;
					nFallback = i;
					hFallback = h;
				}
			}
		}
		if (bFallback && i - S > nLimit) { // no frame end found, take the first valid frame header after the frame start
			++m_nResyncs;
			Next(nFallback, hFallback, false);
			continue;
		}
		++i;
	}
	if (m_nFrames > m_nTracedFrames)
		OSNodeCreateValue(htiFrames, "... " + ToString(m_nFrames - m_nTracedFrames) + " more frames not traced (only the frame headers and CRCs were checked)");
	if (m_bStopped)
		OSNodeCreateAlert(htiFrames, CIOService::EPRIORITY::EP_INFO, "Fast mode: scanning stopped after " + ToString(m_nFrames) + " frames, statistics are incomplete.");
	return true;
}

void CFLACParser::Statistics(int hti, QWORD nAudioStart, QWORD nAudioEnd)
{
	const int htiStat = OSNodeCreate(hti, "Statistics");
	const STREAMINFO& si = m_StreamInfo;
	if (m_nFrames == 0) {
		OSNodeCreateAlert(htiStat, CIOService::EPRIORITY::EP_WARNING, "No audio frames found!");
		return;
	}
	const QWORD nAudioBytes = nAudioEnd - (m_nFirstFrame != (QWORD)-1 ? m_nFirstFrame : nAudioStart);
	OSNodeCreateValue(htiStat, "Frames: " + ToString(m_nFrames) + (m_bFirstVariable ? " (variable blocksize stream)" : " (fixed blocksize stream)") + ", " + ToString(nAudioBytes) + " bytes of audio data");
	OSNodeCreateValue(htiStat, "Block size: min " + ToString(m_nMinBlock) + ", max " + ToString(m_nMaxBlock) + " samples, frame size: min " + ToString(m_nMinFrameSize) + ", max " + ToString(m_nMaxFrameSize) + " bytes");
	std::string s = "Samples: " + ToString(m_nSamples);
	if (m_bDurationKnown) { // summed per frame, the sample rate may change within the stream
		s += ", duration " + Fixed(m_fDuration, 3) + " s";
		if (m_fDuration > 0.0)
			s += ", average bitrate " + Fixed((double)nAudioBytes * 8.0 / m_fDuration / 1000.0, 1) + " kbit/s";
		if (m_bPcmKnown && m_fPcmBits > 0.0)
			s += " (" + Fixed((double)nAudioBytes * 8.0 * 100.0 / m_fPcmBits, 1) + "% of PCM)";
	}
	OSNodeCreateValue(htiStat, s);
	if (m_nParamEvents)
		OSNodeCreateValue(htiStat, ToString(m_nParamEvents) + " times the sample rate, number of channels or bits per sample change between frames");

	const int htiCheck = OSNodeCreate(hti, "Plausibility checks");
	const bool bChanges = (m_nRateChanges || m_nChannelChanges || m_nBitsChanges);
	// with parameter changes STREAMINFO (written for the first part) cannot describe the whole stream
	const CIOService::EPRIORITY eSize = bChanges ? CIOService::EPRIORITY::EP_INFO : CIOService::EPRIORITY::EP_WARNING;
	const std::string sSizeNote = bChanges ? " (STREAMINFO probably describes only the part before the parameter change)" : "";
	if (m_bHeaderless)
	{
		OSNodeCreateAlert(htiCheck, CIOService::EPRIORITY::EP_INFO, "No STREAMINFO (headerless stream), the frames are only checked for consistency.");
		if (m_FirstHeader.nNumber != 0)
			OSNodeCreateAlert(htiCheck, CIOService::EPRIORITY::EP_INFO, std::string("The first frame has ") + (m_FirstHeader.bVariable ? "sample number " : "frame number ") + ToString(m_FirstHeader.nNumber) + ", the stream was cut out of a longer stream.");
	}
	else if (!si.bValid)
		OSNodeCreateAlert(htiCheck, CIOService::EPRIORITY::EP_ERROR, "No valid STREAMINFO block!");
	else {
		if (m_nStreamInfoBlocks > 1)
			OSNodeCreateAlert(htiCheck, CIOService::EPRIORITY::EP_ERROR, ToString(m_nStreamInfoBlocks) + " STREAMINFO blocks!");
		if (m_nMinBlockNotLast != 0xffffffff && m_nMinBlockNotLast < si.nMinBlock)
			OSNodeCreateAlert(htiCheck, eSize, "Smallest block size " + ToString(m_nMinBlockNotLast) + " (last frame excluded) is below the STREAMINFO minimum " + ToString(si.nMinBlock) + sSizeNote + "!");
		if (m_nMaxBlock > si.nMaxBlock)
			OSNodeCreateAlert(htiCheck, CIOService::EPRIORITY::EP_ERROR, "Largest block size " + ToString(m_nMaxBlock) + " exceeds the STREAMINFO maximum " + ToString(si.nMaxBlock) + "!");
		else if (!m_bStopped && m_nMaxBlock < si.nMaxBlock && m_nFrames > 1)
			OSNodeCreateValue(htiCheck, "Largest block size " + ToString(m_nMaxBlock) + " is below the STREAMINFO maximum " + ToString(si.nMaxBlock) + ".");
		if (si.nMinFrame && m_nMinFrameSize < si.nMinFrame)
			OSNodeCreateAlert(htiCheck, eSize, "Smallest frame " + ToString(m_nMinFrameSize) + " bytes is below the STREAMINFO minimum " + ToString(si.nMinFrame) + sSizeNote + "!");
		if (si.nMaxFrame && m_nMaxFrameSize > si.nMaxFrame)
			OSNodeCreateAlert(htiCheck, eSize, "Largest frame " + ToString(m_nMaxFrameSize) + " bytes exceeds the STREAMINFO maximum " + ToString(si.nMaxFrame) + sSizeNote + "!");
		if (!m_bStopped && si.nTotalSamples != 0 && si.nTotalSamples != m_nSamples)
			OSNodeCreateAlert(htiCheck, CIOService::EPRIORITY::EP_WARNING, "Total samples " + ToString(m_nSamples) + " differ from STREAMINFO " + ToString(si.nTotalSamples) + "!");
		else if (!m_bStopped && si.nTotalSamples != 0)
			OSNodeCreateValue(htiCheck, "Total samples match STREAMINFO.");
		if (m_nRateMismatch)
			OSNodeCreateAlert(htiCheck, CIOService::EPRIORITY::EP_ERROR, ToString(m_nRateMismatch) + " frames with a sample rate different from STREAMINFO!");
		if (m_nChannelMismatch)
			OSNodeCreateAlert(htiCheck, CIOService::EPRIORITY::EP_ERROR, ToString(m_nChannelMismatch) + " frames with a channel count different from STREAMINFO!");
		if (m_nBitsMismatch)
			OSNodeCreateAlert(htiCheck, CIOService::EPRIORITY::EP_ERROR, ToString(m_nBitsMismatch) + " frames with bits per sample different from STREAMINFO!");
		if (m_nRateMismatch || m_nChannelMismatch || m_nBitsMismatch)
			OSNodeCreateValue(htiCheck, "(Already the first frame differs from STREAMINFO, so STREAMINFO is wrong.)");
		if (bChanges) {
			std::string sWhat;
			auto Add = [&](QWORD n, const char* sText) { if (n) sWhat += (sWhat.empty() ? "" : ", ") + ToString(n) + sText; };
			Add(m_nRateChanges, " frames with another sample rate");
			Add(m_nChannelChanges, " frames with another number of channels");
			Add(m_nBitsChanges, " frames with other bits per sample");
			OSNodeCreateAlert(htiCheck, CIOService::EPRIORITY::EP_WARNING, "Stream parameters change within the stream: " + sWhat
				+ " than STREAMINFO and the first frame. This is allowed by the format, but not by the streamable subset, and many decoders and players do not support it!");
		}
		if (si.nMinBlock == si.nMaxBlock && m_bFirstVariable)
			OSNodeCreateAlert(htiCheck, CIOService::EPRIORITY::EP_INFO, "Variable blocksize stream, but STREAMINFO min and max block size are equal.");
	}
	if (m_nCRC16Errors)
		OSNodeCreateAlert(htiCheck, CIOService::EPRIORITY::EP_ERROR, ToString(m_nCRC16Errors) + " frames with CRC-16 error!");
	else
		OSNodeCreateValue(htiCheck, "All " + ToString(m_nFrames) + " frames have valid CRC-8 and CRC-16.");
	if (m_nNumberErrors)
		OSNodeCreateAlert(htiCheck, CIOService::EPRIORITY::EP_ERROR, ToString(m_nNumberErrors) + " discontinuities of the frame/sample number (frames missing or damaged)!");
	if (m_nStrategyChanges)
		OSNodeCreateAlert(htiCheck, CIOService::EPRIORITY::EP_ERROR, ToString(m_nStrategyChanges) + " changes of the blocking strategy!");
	if (m_nResyncs)
		OSNodeCreateAlert(htiCheck, CIOService::EPRIORITY::EP_WARNING, ToString(m_nResyncs) + " frame boundaries determined without matching CRC-16 and frame number (damaged data)!");
	if (!m_vExamples.empty()) {
		const int h = OSNodeCreateValue(htiCheck, "Problems in untraced frames (first " + ToString(m_vExamples.size()) + "):");
		for (const std::string& e : m_vExamples)
			OSNodeCreateValue(h, e);
	}
	if (!m_vSeekPoints.empty() && m_nFirstFrame != (QWORD)-1) {
		if (m_bFramesCapped)
			OSNodeCreateAlert(htiCheck, CIOService::EPRIORITY::EP_INFO, "Too many frames, SEEKTABLE check skipped.");
		else {
			DWORD nBad = 0, nChecked = 0;
			std::vector<std::string> v;
			const QWORD nScanned = m_vFrames.empty() ? 0 : m_vFrames.back().nPos;
			for (const SEEKPOINT& sp : m_vSeekPoints) {
				const QWORD nAbs = m_nFirstFrame + sp.nOffset;
				if (m_bStopped && nAbs > nScanned)
					continue;
				++nChecked;
				auto it = std::lower_bound(m_vFrames.begin(), m_vFrames.end(), nAbs, [](const FRAMEPOS& f, QWORD n) { return f.nPos < n; });
				std::string sErr;
				if (it == m_vFrames.end() || it->nPos != nAbs)
					sErr = "no frame starts at " + ToString(nAbs);
				else if (it->nFirstSample != sp.nSample)
					sErr = "frame at " + ToString(nAbs) + " starts with sample " + ToString(it->nFirstSample);
				if (sErr.empty())
					continue;
				if (nBad++ < m_nMaxExamples)
					v.push_back("Seek point sample " + ToString(sp.nSample) + ", offset " + ToString(sp.nOffset) + ": " + sErr);
			}
			if (nBad) {
				const int h = OSNodeCreateAlert(htiCheck, CIOService::EPRIORITY::EP_ERROR, ToString(nBad) + " of " + ToString(nChecked) + " seek points do not point to the frame with the given sample number!");
				for (const std::string& e : v)
					OSNodeCreateValue(h, e);
			} else
				OSNodeCreateValue(htiCheck, "SEEKTABLE: all " + ToString(nChecked) + " seek points point to frame starts with matching sample numbers.");
		}
	}
}

bool CFLACParser::ReadMetadataBlocks(int hti, QWORD& nPos)
{
	const QWORD nFileSize = GetReadFileSize();
	bool bLast = false;
	std::vector<BYTE> v;
	while (!bLast) {
		BYTE h[4];
		if (nPos + 4 > nFileSize || !ReadAt(nPos, h, 4)) {
			OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_ERROR, "File ends within the metadata blocks!");
			return false;
		}
		bLast = (h[0] & 0x80) != 0;
		const BYTE nType = (BYTE)(h[0] & 0x7f);
		const DWORD nLen = BE24(h + 1);
		if (h[0] == 0xFF && (h[1] & 0xFE) == 0xF8) {
			OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_ERROR, "Audio frame found at " + ToString(nPos) + ", the last metadata block flag is missing!");
			return true;
		}
		const bool bShow = (m_nMetadataBlocks < m_nMaxShownBlocks);
		if (m_nMetadataBlocks == m_nMaxShownBlocks)
			OSNodeCreateValue(hti, "... more metadata blocks are not shown");
		const int htiBlock = bShow ? OSNodeCreate(hti, nPos, BlockTypeName(nType) + (bLast ? " (last)" : ""), "Metadata Block #" + ToString(m_nMetadataBlocks), 4ull + nLen) : hti;
		if (m_nMetadataBlocks == 0 && nType != 0)
			OSNodeCreateAlert(htiBlock, CIOService::EPRIORITY::EP_ERROR, "The first metadata block must be STREAMINFO!");
		else if (m_nMetadataBlocks > 0 && nType == 0) {
			OSNodeCreateAlert(htiBlock, CIOService::EPRIORITY::EP_ERROR, "STREAMINFO must be the first metadata block!");
			if (!bShow)
				++m_nStreamInfoBlocks;
		}
		nPos += 4;
		DWORD nRead = nLen;
		if (nLen > nFileSize - nPos) {
			nRead = (DWORD)(nFileSize - nPos);
			OSNodeCreateAlert(htiBlock, CIOService::EPRIORITY::EP_ERROR, "Block length exceeds the file, only " + ToString(nRead) + " bytes available!");
		}
		v.resize((size_t)nRead + 1);
		if (nRead > 0 && !ReadAt(nPos, v.data(), nRead))
			return false;
		if (bShow)
			DecodeMetadataBlock(htiBlock, nType, v.data(), nRead);
		nPos += nRead;
		if (nRead < nLen)
			return false;
		if (++m_nMetadataBlocks >= m_nMaxMetadataBlocks) {
			OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_ERROR, "Too many metadata blocks, giving up!");
			return false;
		}
	}
	return true;
}

bool CFLACParser::ReadFile(int hti)
{
	const QWORD nFileSize = GetReadFileSize();
	QWORD nPos = 0;
	BYTE b[4];
	for (int i = 0; i < 4 && nPos + 10 <= nFileSize && ReadAt(nPos, b, 4) && b[0] == 'I' && b[1] == 'D' && b[2] == '3'; ++i) {
		OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_INFO, "ID3v2 tag in front of the FLAC stream (not part of the FLAC specification).");
		CID3Parser id3(io);
		if (!SetReadPos(nPos) || !id3.ReadID3v2(hti, nFileSize - nPos) || id3.GetSize() == 0) {
			m_sSummary = "This might not be a valid FLAC file.";
			return true;
		}
		nPos += id3.GetSize();
	}
	if (nPos + 4 > nFileSize || !ReadAt(nPos, b, 4) || memcmp(b, "fLaC", 4) != 0) {
		// headerless stream (starts with a frame header) or leading junk (only *.flac/*.fla)
		std::vector<BYTE> v((size_t)std::min<QWORD>(nFileSize - nPos, m_nProbeSize));
		size_t nRel = 0;
		bool bHeaderless = false;
		if (v.empty() || !ReadAt(nPos, v.data(), (DWORD)v.size()) || !LocateStream(v.data(), v.size(), nPos + v.size() == nFileSize, HasFlacExtension(m_sIFilename), nRel, bHeaderless)) {
			const int htitmp = OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_ERROR, "No 'fLaC' signature at " + ToString(nPos) + "!");
			if (nPos + 4 <= nFileSize)
				DumpBytes(b, 4, htitmp);
			m_sSummary = "This might not be a valid FLAC file.";
			return true;
		}
		if (nRel > 0) {
			const int htitmp = OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_WARNING, ToString(nRel) + " bytes of unparsable data at " + ToString(nPos) + " before the FLAC stream, skipped!");
			DumpBytes(v.data(), (DWORD)std::min<size_t>(nRel, 16), htitmp);
			nPos += nRel;
		}
		if (bHeaderless) {
			m_bHeaderless = true;
			OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_INFO, "No 'fLaC' signature and no STREAMINFO: headerless FLAC stream starting with a frame header, the stream parameters are taken from the frame headers.");
			const int htiStream = OSNodeCreate(hti, nPos, "FLAC Stream (headerless)", "", nFileSize - nPos);
			CID3Parser id3(io);
			const QWORD nAudioEnd = id3.ProbeTrailingTags(nPos, nFileSize);
			ScanFrames(htiStream, nPos, nAudioEnd);
			if (nAudioEnd < nFileSize) {
				OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_INFO, "Tags at the end of the FLAC stream (not part of the FLAC specification).");
				id3.ReadTrailingTags(hti);
			}
			Statistics(hti, nPos, nAudioEnd);
			const FRAMEHEADER& f = m_FirstHeader;
			if (m_nFrames == 0)
				m_sSummary = "This might not be a valid FLAC file.";
			else {
				m_sSummary = "This is a headerless FLAC stream (" + (f.nSampleRate ? ToString(f.nSampleRate) + " Hz, " : std::string()) + ToString(f.nChannels) + " channels"
					+ (f.nBits ? ", " + ToString(f.nBits) + " bits" : std::string()) + (m_bDurationKnown ? ", " + Fixed(m_fDuration, 3) + " s" : std::string()) + ").";
			}
			return true;
		}
	}
	const int htiStream = OSNodeCreate(hti, nPos, "FLAC Stream", "'fLaC'", nFileSize - nPos);
	nPos += 4;
	const bool bMetaOk = ReadMetadataBlocks(htiStream, nPos);
	CID3Parser id3(io);
	const QWORD nAudioEnd = id3.ProbeTrailingTags(nPos, nFileSize);
	if (bMetaOk)
		ScanFrames(htiStream, nPos, nAudioEnd);
	if (nAudioEnd < nFileSize) {
		OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_INFO, "Tags at the end of the FLAC stream (not part of the FLAC specification).");
		id3.ReadTrailingTags(hti);
	}
	if (bMetaOk)
		Statistics(hti, nPos, nAudioEnd);
	const STREAMINFO& si = m_StreamInfo;
	if (!bMetaOk || !si.bValid)
		m_sSummary = "This might not be a valid FLAC file.";
	else {
		m_sSummary = "This is a FLAC file (" + ToString(si.nSampleRate) + " Hz, " + ToString(si.nChannels) + " channels, " + ToString(si.nBits) + " bits";
		if (m_nParamEvents == 0 && si.nSampleRate && (si.nTotalSamples || m_nSamples))
			m_sSummary += ", " + Fixed((double)(si.nTotalSamples ? si.nTotalSamples : m_nSamples) / si.nSampleRate, 3) + " s";
		else if (m_nParamEvents && m_bDurationKnown)
			m_sSummary += ", " + Fixed(m_fDuration, 3) + " s, parameters change within the stream";
		m_sSummary += ").";
	}
	return true;
}
