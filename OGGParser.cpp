#include "Helper.h"
#include "OGGParser.h"
#include "CodecAudio.h"
#include "FLACParser.h"

// Ogg (RFC 3533) with Vorbis, Opus, FLAC, Theora, Speex, Skeleton and others as logical streams

COGGParser::COGGParser( CIOService& ioservice ) : CParser(ioservice)
{
}

/*static*/ bool COGGParser::Probe(BYTE buffer[12])
{
	return buffer[0] == 'O' && buffer[1] == 'g' && buffer[2] == 'g' && buffer[3] == 'S' && buffer[4] == 0;
}

bool COGGParser::ReadAt(QWORD nPos, void* p, DWORD n)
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
// header decoders

void COGGParser::DecodeOpusHead(int hti, const BYTE* p, DWORD n, DWORD* pPreSkip, DWORD* pChannels) const
{
	if (n < 19 || memcmp(p, "OpusHead", 8) != 0) {
		OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_ERROR, "No valid OpusHead!");
		return;
	}
	codec::CCodecOutput out;
	codec::AudioInfo inf;
	codec::DecodeOpusHead(std::span<const BYTE>(p, n), out, &inf); // CodecAudio.h
	EmitCodecOutput(hti, out);
	if (pPreSkip)
		*pPreSkip = inf.nPreSkip;
	if (pChannels)
		*pChannels = inf.nChannels;
}

void COGGParser::DecodeVorbisIdent(int hti, STREAM& s, const BYTE* p, DWORD n) const
{
	if (n < 30) {
		OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_ERROR, "Vorbis identification header truncated!");
		return;
	}
	codec::CCodecOutput out;
	codec::AudioInfo inf;
	codec::DecodeVorbisIdent(std::span<const BYTE>(p, n), out, &inf); // CodecAudio.h
	EmitCodecOutput(hti, out);
	s.nChannels = inf.nChannels;
	s.nRate = inf.nSampleRate;
}
void COGGParser::DecodeTheoraIdent(int hti, STREAM& s, const BYTE* p, DWORD n) const
{
	if (n < 42) {
		OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_ERROR, "Theora identification header truncated!");
		return;
	}
	CBitReaderMSB br(p + 7, n - 7);
	const DWORD nMaj = (DWORD)br.Get(8), nMin = (DWORD)br.Get(8), nRev = (DWORD)br.Get(8);
	const DWORD nFMBW = (DWORD)br.Get(16), nFMBH = (DWORD)br.Get(16);
	const DWORD nPicW = (DWORD)br.Get(24), nPicH = (DWORD)br.Get(24), nPicX = (DWORD)br.Get(8), nPicY = (DWORD)br.Get(8);
	const DWORD nFRN = (DWORD)br.Get(32), nFRD = (DWORD)br.Get(32);
	const DWORD nPARN = (DWORD)br.Get(24), nPARD = (DWORD)br.Get(24);
	const DWORD nCS = (DWORD)br.Get(8);
	const DWORD nBitrate = (DWORD)br.Get(24);
	const DWORD nQuality = (DWORD)br.Get(6);
	const DWORD nShift = (DWORD)br.Get(5);
	const DWORD nPF = (DWORD)br.Get(2);
	static constexpr const char* s_aPF[] = { "4:2:0", "reserved", "4:2:2", "4:4:4" };
	static constexpr const char* s_aCS[] = { "undefined", "Rec. 470M", "Rec. 470BG", "reserved" };
	s.nFpsNum = nFRN;
	s.nFpsDen = nFRD;
	s.nShift = nShift;
	s.nVersion = (nMaj << 16) | (nMin << 8) | nRev;
	OSNodeCreateValue(hti, "Theora identification header: version " + ToString(nMaj) + "." + ToString(nMin) + "." + ToString(nRev) + ", frame " + ToString(nFMBW * 16) + "x" + ToString(nFMBH * 16)
		+ ", picture " + ToString(nPicW) + "x" + ToString(nPicH) + " at " + ToString(nPicX) + "," + ToString(nPicY));
	OSNodeCreateValue(hti, "Frame rate " + ToString(nFRN) + "/" + ToString(nFRD) + (nFRD ? " (" + CFLACParser::Fixed((double)nFRN / nFRD, 3) + " fps)" : std::string())
		+ ", pixel aspect ratio " + ToString(nPARN) + ":" + ToString(nPARD) + ", color space " + ToString(nCS) + " (" + s_aCS[std::min<DWORD>(nCS, 3)] + ")");
	OSNodeCreateValue(hti, "Nominal bitrate " + ToString(nBitrate) + " bit/s, quality " + ToString(nQuality) + ", keyframe granule shift " + ToString(nShift) + ", pixel format " + s_aPF[nPF]);
	if (nMaj != 3)
		OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_ERROR, "Unsupported Theora major version!");
	if (nFRN == 0 || nFRD == 0)
		OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_ERROR, "Frame rate numerator and denominator must not be 0!");
	if (nPicW + nPicX > nFMBW * 16 || nPicH + nPicY > nFMBH * 16)
		OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_ERROR, "Picture region exceeds the frame!");
	if (nPF == 1)
		OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_ERROR, "Reserved pixel format!");
}

void COGGParser::DecodeSpeexHeader(int hti, STREAM& s, const BYTE* p, DWORD n) const
{
	if (n < 80) {
		OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_ERROR, "Speex header truncated!");
		return;
	}
	static constexpr const char* s_aMode[] = { "narrowband", "wideband", "ultra-wideband" };
	const DWORD nMode = CFLACParser::LE32(p + 40);
	s.nRate = CFLACParser::LE32(p + 36);
	s.nChannels = CFLACParser::LE32(p + 48);
	const DWORD nExtra = CFLACParser::LE32(p + 68);
	OSNodeCreateValue(hti, "Speex header: version \"" + CFLACParser::AsciiText(p + 8, 20) + "\", version id " + ToString(CFLACParser::LE32(p + 28)) + ", header size " + ToString(CFLACParser::LE32(p + 32)));
	OSNodeCreateValue(hti, "Sample rate " + ToString(s.nRate) + " Hz, mode " + ToString(nMode) + (nMode < 3 ? std::string(" (") + s_aMode[nMode] + ")" : std::string()) + ", mode bitstream version " + ToString(CFLACParser::LE32(p + 44))
		+ ", channels " + ToString(s.nChannels) + ", bitrate " + ToString((long)CFLACParser::LE32(p + 52)) + ", frame size " + ToString(CFLACParser::LE32(p + 56)) + " samples, VBR " + ToString(CFLACParser::LE32(p + 60))
		+ ", frames per packet " + ToString(CFLACParser::LE32(p + 64)) + ", extra headers " + ToString(nExtra));
	s.nHeaders = 2 + std::min<DWORD>(nExtra, 16);
	if (nMode > 2)
		OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_ERROR, "Unknown Speex mode!");
	if (s.nChannels == 0 || s.nChannels > 2)
		OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_ERROR, "Speex supports 1 or 2 channels!");
}

void COGGParser::DecodeFLACIdent(int hti, STREAM& s, const BYTE* p, DWORD n) const
{
	if (n < 13) {
		OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_ERROR, "FLAC in Ogg mapping header truncated!");
		return;
	}
	const DWORD nHeaders = CFLACParser::BE16(p + 7);
	OSNodeCreateValue(hti, "FLAC in Ogg mapping version " + ToString((unsigned)p[5]) + "." + ToString((unsigned)p[6]) + ", " + (nHeaders ? ToString(nHeaders) : std::string("unknown number of")) + " header packets follow");
	if (p[5] != 1)
		OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_ERROR, "Unsupported mapping major version!");
	s.nHeaders = (nHeaders ? 1 + nHeaders : 1 + 16);
	if (memcmp(p + 9, "fLaC", 4) != 0) {
		OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_ERROR, "No 'fLaC' signature!");
		return;
	}
	if (n < 17) {
		OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_ERROR, "STREAMINFO missing!");
		return;
	}
	const BYTE nType = (BYTE)(p[13] & 0x7f);
	const DWORD nLen = CFLACParser::BE24(p + 14);
	const int h = OSNodeCreate(hti, CFLACParser::BlockTypeName(nType) + " metadata block, " + ToString(nLen) + " bytes");
	if (nType != 0)
		OSNodeCreateAlert(h, CIOService::EPRIORITY::EP_ERROR, "STREAMINFO expected!");
	if (nLen > n - 17)
		OSNodeCreateAlert(h, CIOService::EPRIORITY::EP_ERROR, "Block exceeds the packet!");
	CFLACParser flac(io);
	flac.DecodeMetadataBlock(h, nType, p + 17, std::min<DWORD>(nLen, n - 17));
	if (flac.GetStreamInfo().bValid) {
		s.nRate = flac.GetStreamInfo().nSampleRate;
		s.nChannels = flac.GetStreamInfo().nChannels;
	}
}

void COGGParser::DecodeSkeleton(int hti, const BYTE* p, DWORD n) const
{
	if (n >= 64 && memcmp(p, "fishead", 8) == 0) {
		const DWORD nMaj = CFLACParser::LE16(p + 8), nMin = CFLACParser::LE16(p + 10);
		const QWORD nPtNum = CFLACParser::LE64(p + 12), nPtDen = CFLACParser::LE64(p + 20), nBtNum = CFLACParser::LE64(p + 28), nBtDen = CFLACParser::LE64(p + 36);
		OSNodeCreateValue(hti, "Skeleton fishead: version " + ToString(nMaj) + "." + ToString(nMin) + ", presentation time " + ToString(nPtNum) + "/" + ToString(nPtDen)
			+ ", base time " + ToString(nBtNum) + "/" + ToString(nBtDen) + ", UTC \"" + CFLACParser::AsciiText(p + 44, 20) + "\"");
		if (nMaj >= 4 && n >= 80)
			OSNodeCreateValue(hti, "Segment length " + ToString(CFLACParser::LE64(p + 64)) + " bytes, content byte offset " + ToString(CFLACParser::LE64(p + 72)));
		if (nMaj < 3 || nMaj > 4)
			OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_WARNING, "Unknown Skeleton version!");
	} else if (n >= 52 && memcmp(p, "fisbone", 8) == 0) {
		const DWORD nMsgOffset = CFLACParser::LE32(p + 8);
		const DWORD nSerial = CFLACParser::LE32(p + 12);
		OSNodeCreateValue(hti, "Skeleton fisbone: serial 0x" + ToHexString(nSerial) + ", header packets " + ToString(CFLACParser::LE32(p + 16)) + ", granule rate " + ToString(CFLACParser::LE64(p + 20)) + "/" + ToString(CFLACParser::LE64(p + 28))
			+ ", base granule " + ToString(CFLACParser::LE64(p + 36)) + ", preroll " + ToString(CFLACParser::LE32(p + 44)) + ", granule shift " + ToString((unsigned)p[48]));
		if (nMsgOffset > n - 8)
			OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_ERROR, "Message header offset exceeds the packet!");
		else {
			// message header fields "Name: value\r\n"
			const BYTE* q = p + 8 + nMsgOffset;
			const DWORD nLen = n - 8 - nMsgOffset;
			DWORD b = 0, nLines = 0;
			for (DWORD i = 0; i <= nLen && nLines < 32; ++i) {
				if (i == nLen || q[i] == '\n' || q[i] == '\r' || q[i] == 0) {
					if (i > b) {
						OSNodeCreateValue(hti, "Message header: " + CFLACParser::Utf8Text(q + b, i - b, 256));
						++nLines;
					}
					b = i + 1;
					if (i < nLen && q[i] == 0)
						break;
				}
			}
		}
		if (!m_mSerial.contains(nSerial))
			OSNodeCreateValue(hti, 3, "(stream not yet seen)");
	} else if (n >= 8 && memcmp(p, "index", 6) == 0)
		OSNodeCreateValue(hti, "Skeleton keyframe index: " + ToString(n) + " bytes");
	else if (n == 0)
		OSNodeCreateValue(hti, "Empty packet (end of Skeleton headers)");
	else {
		OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_WARNING, "Unknown Skeleton packet!");
		DumpBytes(p, std::min<DWORD>(n, 16), hti);
	}
}

void COGGParser::Identify(int hti, STREAM& s, const BYTE* p, DWORD n) const
{
	auto Is = [p, n](const char* sMagic, DWORD nLen) { return n >= nLen && memcmp(p, sMagic, nLen) == 0; };
	if (Is("\x01vorbis", 7)) {
		s.eCodec = ECODEC::VORBIS; s.sCodec = "Vorbis"; s.nHeaders = 3;
		DecodeVorbisIdent(hti, s, p, n);
		s.pAudio = codec::CreateAudioStream(codec::EAudio::Vorbis);
		s.pAudio->Config(std::span<const BYTE>(p, n), nullptr);
	} else if (Is("OpusHead", 8)) {
		s.eCodec = ECODEC::OPUS; s.sCodec = "Opus"; s.nHeaders = 2; s.nRate = 48000;
		DecodeOpusHead(hti, p, n, &s.nPreSkip, &s.nChannels);
		s.pAudio = codec::CreateAudioStream(codec::EAudio::Opus);
		s.pAudio->Config(std::span<const BYTE>(p, n), nullptr);
	} else if (Is("\x7f" "FLAC", 5)) {
		s.eCodec = ECODEC::FLAC; s.sCodec = "FLAC";
		DecodeFLACIdent(hti, s, p, n);
		s.pAudio = codec::CreateAudioStream(codec::EAudio::Flac);
		if (n > 9)
			s.pAudio->Config(std::span<const BYTE>(p + 9, n - 9), nullptr); // "fLaC" + STREAMINFO
	} else if (Is("\x80theora", 7)) {
		s.eCodec = ECODEC::THEORA; s.sCodec = "Theora"; s.nHeaders = 3;
		DecodeTheoraIdent(hti, s, p, n);
	} else if (Is("Speex   ", 8)) {
		s.eCodec = ECODEC::SPEEX; s.sCodec = "Speex";
		DecodeSpeexHeader(hti, s, p, n);
	} else if (Is("fishead\0", 8)) {
		s.eCodec = ECODEC::SKELETON; s.sCodec = "Skeleton"; s.nHeaders = (DWORD)-1;
		DecodeSkeleton(hti, p, n);
	} else if (Is("\x80" "daala", 6)) {
		s.eCodec = ECODEC::DAALA; s.sCodec = "Daala"; s.nHeaders = 3;
		OSNodeCreateValue(hti, "Daala identification header (not decoded)");
	} else if (Is("OVP80\x01", 6)) {
		s.eCodec = ECODEC::VP8; s.sCodec = "VP8"; s.nHeaders = 2;
		s.pVideo = codec::CreateVideoStream(codec::EVideo::Vp8);
		if (n >= 26)
			OSNodeCreateValue(hti, "VP8 stream info: version " + ToString((unsigned)p[6]) + "." + ToString((unsigned)p[7]) + ", " + ToString(CFLACParser::BE16(p + 8)) + "x" + ToString(CFLACParser::BE16(p + 10))
				+ ", frame rate " + ToString(CFLACParser::BE32(p + 18)) + "/" + ToString(CFLACParser::BE32(p + 22)));
	} else if (Is("\x80kate\0\0\0", 8)) {
		s.eCodec = ECODEC::KATE; s.sCodec = "Kate"; s.nHeaders = (n > 11 ? std::max<DWORD>(p[11], 1) : 1);
		OSNodeCreateValue(hti, "Kate identification header (not decoded), " + ToString(s.nHeaders) + " header packets");
	} else if (Is("CELT    ", 8)) {
		s.eCodec = ECODEC::CELT; s.sCodec = "CELT"; s.nHeaders = 2;
		OSNodeCreateValue(hti, "CELT header (not decoded)");
	} else if (Is("PCM     ", 8)) {
		s.eCodec = ECODEC::PCM; s.sCodec = "PCM"; s.nHeaders = 2;
		OSNodeCreateValue(hti, "OggPCM header (not decoded)");
	} else if (Is("BBCD\0", 5)) {
		s.eCodec = ECODEC::DIRAC; s.sCodec = "Dirac"; s.nHeaders = 1;
		OSNodeCreateValue(hti, "Dirac sequence header (not decoded)");
	} else if (Is("\x01video", 6) || Is("\x01" "audio", 6) || Is("\x01text", 5)) {
		s.eCodec = ECODEC::OGM; s.sCodec = "OGM (" + CFLACParser::AsciiText(p + 1, 5) + ")"; s.nHeaders = 1;
		OSNodeCreateValue(hti, "OGM stream header (DirectShow Ogg mapping, not decoded)");
	} else {
		s.eCodec = ECODEC::UNKNOWN; s.sCodec = "unknown"; s.nHeaders = 1;
		OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_WARNING, "Unknown codec in the first packet!");
		DumpBytes(p, std::min<DWORD>(n, 16), hti);
	}
}

void COGGParser::DecodeHeaderPacket(int hti, STREAM& s, const BYTE* p, DWORD n, QWORD nIndex) const
{
	CFLACParser flac(io); // comment and metadata block decoders
	switch (s.eCodec) {
	case ECODEC::VORBIS:
	case ECODEC::THEORA:
	case ECODEC::DAALA: {
		const bool bVorbis = (s.eCodec == ECODEC::VORBIS);
		const BYTE nComment = bVorbis ? 0x03 : 0x81, nSetup = bVorbis ? 0x05 : 0x82;
		const char* sMagic = bVorbis ? "vorbis" : (s.eCodec == ECODEC::THEORA ? "theora" : "daala");
		const DWORD nMagic = (DWORD)strlen(sMagic);
		if (n < 1 + nMagic || memcmp(p + 1, sMagic, nMagic) != 0) {
			OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_ERROR, "Header packet without '" + ToString(sMagic) + "' signature!");
			DumpBytes(p, std::min<DWORD>(n, 16), hti);
			break;
		}
		if ((nIndex == 1 && p[0] != nComment) || (nIndex == 2 && p[0] != nSetup))
			OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_ERROR, "Unexpected header packet type 0x" + ToHexString(p[0]) + "!");
		if (p[0] == nComment) {
			OSNodeCreateValue(hti, "Comment header");
			if (s.eCodec != ECODEC::DAALA)
				flac.DecodeVorbisComment(hti, p + 1 + nMagic, n - 1 - nMagic);
		} else if (p[0] == nSetup)
			OSNodeCreateValue(hti, "Setup header: " + ToString(n) + " bytes");
		break;
	}
	case ECODEC::OPUS:
		if (n < 8 || memcmp(p, "OpusTags", 8) != 0) {
			OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_ERROR, "OpusTags expected!");
			DumpBytes(p, std::min<DWORD>(n, 16), hti);
			break;
		}
		OSNodeCreateValue(hti, "OpusTags");
		flac.DecodeVorbisComment(hti, p + 8, n - 8);
		break;
	case ECODEC::SPEEX:
		if (nIndex == 1) {
			OSNodeCreateValue(hti, "Speex comment header");
			flac.DecodeVorbisComment(hti, p, n);
		} else
			OSNodeCreateValue(hti, "Speex extra header: " + ToString(n) + " bytes");
		break;
	case ECODEC::FLAC: {
		if (n < 4) {
			OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_ERROR, "Metadata block header truncated!");
			break;
		}
		if (p[0] == 0xff && (p[1] & 0xfe) == 0xf8) { // audio frame: the number of header packets was unknown
			OSNodeCreateValue(hti, "Audio frame, end of the header packets");
			s.nHeaders = (DWORD)nIndex;
			break;
		}
		const BYTE nType = (BYTE)(p[0] & 0x7f);
		const DWORD nLen = CFLACParser::BE24(p + 1);
		const int h = OSNodeCreate(hti, CFLACParser::BlockTypeName(nType) + " metadata block, " + ToString(nLen) + " bytes" + ((p[0] & 0x80) ? ", last" : ""));
		if (nLen != n - 4)
			OSNodeCreateAlert(h, CIOService::EPRIORITY::EP_ERROR, "Block length differs from the packet length " + ToString(n - 4) + "!");
		if (nType == 0)
			OSNodeCreateAlert(h, CIOService::EPRIORITY::EP_ERROR, "STREAMINFO is only allowed in the first packet!");
		flac.DecodeMetadataBlock(h, nType, p + 4, std::min<DWORD>(nLen, n - 4));
		if ((p[0] & 0x80) != 0)
			s.nHeaders = (DWORD)std::min<QWORD>(s.nHeaders, nIndex + 1);
		break;
	}
	case ECODEC::SKELETON:
		DecodeSkeleton(hti, p, n);
		break;
	case ECODEC::VP8:
		if (n >= 7 && memcmp(p, "OVP80\x02", 6) == 0) {
			OSNodeCreateValue(hti, "VP8 comment header");
			flac.DecodeVorbisComment(hti, p + 7, n - 7);
		} else
			OSNodeCreateValue(hti, "Header packet: " + ToString(n) + " bytes");
		break;
	default:
		OSNodeCreateValue(hti, "Header packet: " + ToString(n) + " bytes");
		break;
	}
}

// -------------------------------------------------------------------------------------------------------------------------

std::string COGGParser::StreamName(const STREAM& s)
{
	return "serial 0x" + ToHexString(s.nSerial) + " (" + (!s.sCodec.empty() ? s.sCodec : s.bBOS ? std::string("new") : std::string("no BOS")) + ")";
}

void COGGParser::Packet(int hti, STREAM& s, const BYTE* p, DWORD n, QWORD nSize, QWORD nPagePos)
{
	const QWORD nIndex = s.nPackets++;
	s.nMaxPacket = std::max<QWORD>(s.nMaxPacket, nSize);
	if (s.pVideo && nIndex == 1 && s.nHeaders == 2 && n == nSize && !(n >= 6 && memcmp(p, "OVP80\x02", 6) == 0))
		s.nHeaders = 1; // no comment header: the second packet is the first frame
	if (nIndex >= s.nHeaders && s.pVideo) { // VP8 frame
		if (n > 0 && s.pVideo->Samples() < m_nMaxVideoFrames)
			s.pVideo->Frame(std::span<const BYTE>(p, n), -1, nullptr, n < nSize ? nSize : 0);
		return;
	}
	if (nIndex >= s.nHeaders && s.pAudio) { // Vorbis/Opus/FLAC audio packet
		s.pAudio->Frame(std::span<const BYTE>(p, n), nullptr, n < nSize ? nSize : 0);
		return;
	}
	if (nIndex >= s.nHeaders && s.eCodec == ECODEC::THEORA) { // Theora data packet: an empty packet repeats the previous frame
		++s.nTheoraFrames;
		if (nSize == 0)
			++s.nTheoraRepeat;
		else if (n > 0 && (p[0] & 0x80))
			++s.nTheoraHeaderLike;
		else if (n > 0 && (p[0] & 0x40) == 0)
			++s.nTheoraKey;
		return;
	}
	if (nIndex >= s.nHeaders || s.nDecoded >= m_nMaxDecodedPackets)
		return;
	if (!hti && (size_t)(&s - m_vStreams.data()) >= m_nMaxShownStreams) {
		if (nIndex == 0) {
			s.eCodec = ECODEC::UNKNOWN;
			s.sCodec = "not examined";
			s.nHeaders = 1;
		}
		return;
	}
	++s.nDecoded;
	const int h = (hti ? OSNodeCreate(hti, "Packet #" + ToString(nIndex) + " (" + ToString(nSize) + " bytes)")
		: OSNodeCreate(m_htiFile, nPagePos, "Header packet #" + ToString(nIndex) + " of stream " + StreamName(s), "", nSize));
	if (n < nSize) {
		OSNodeCreateAlert(h, CIOService::EPRIORITY::EP_WARNING, "Packet larger than " + ToString(m_nMaxPacketStored) + " bytes, not decoded!");
		if (nIndex == 0) {
			s.eCodec = ECODEC::UNKNOWN;
			s.sCodec = "unknown";
		}
		return;
	}
	if (nIndex == 0) {
		if (!s.bBOS)
			OSNodeCreateAlert(h, CIOService::EPRIORITY::EP_WARNING, "Stream started without BOS page, codec detection may be wrong!");
		Identify(h, s, p, n);
	} else {
		DecodeHeaderPacket(h, s, p, n, nIndex);
		if (nIndex >= s.nHeaders && s.pAudio) // FLAC with an unknown number of header packets: this was the first audio frame
			s.pAudio->Frame(std::span<const BYTE>(p, n));
	}
}

// EP_NOPAGE only while searching for the next page (bResync), the capture pattern was found but there is no valid page
COGGParser::EPAGE COGGParser::ReadPage(int hti, QWORD& nPos, bool bResync)
{
	const QWORD nFileSize = GetReadFileSize();
	const QWORD nPagePos = nPos;
	BYTE h[27 + 255];
	if (nFileSize - nPos < 27 || !ReadAt(nPos, h, 27))
		return bResync ? EPAGE::EP_NOPAGE : EPAGE::EP_STOP;
	const BYTE nVersion = h[4], nFlags = h[5];
	const long long nGranule = (long long)CFLACParser::LE64(h + 6);
	const DWORD nSerial = CFLACParser::LE32(h + 14), nSeq = CFLACParser::LE32(h + 18), nCRC = CFLACParser::LE32(h + 22);
	const DWORD nSegments = h[26];
	if (bResync && (nVersion != 0 || (nFlags & 0xf8) != 0))
		return EPAGE::EP_NOPAGE;
	if (nFileSize - nPos - 27 < nSegments || !ReadAt(nPos + 27, h + 27, nSegments)) {
		if (bResync)
			return EPAGE::EP_NOPAGE;
		const int htitmp = OSNodeCreate(hti, nPos, "", "Page #" + ToString(m_nPages), nFileSize - nPos);
		OSNodeCreateAlert(htitmp, CIOService::EPRIORITY::EP_ERROR, "Page header truncated (file ends)!");
		m_bTruncated = true;
		return EPAGE::EP_STOP;
	}
	DWORD nBody = 0, nComplete = 0;
	for (DWORD i = 0; i < nSegments; ++i) {
		nBody += h[27 + i];
		nComplete += (h[27 + i] < 255);
	}
	const DWORD nPageSize = 27 + nSegments + nBody;
	if (nPageSize > nFileSize - nPos) {
		if (bResync)
			return EPAGE::EP_NOPAGE;
		const int htitmp = OSNodeCreate(hti, nPos, "", "Page #" + ToString(m_nPages), nPageSize);
		OSNodeCreateAlert(htitmp, CIOService::EPRIORITY::EP_ERROR, "Page truncated, the file ends after " + ToString(nFileSize - nPos) + " of " + ToString(nPageSize) + " bytes!");
		m_bTruncated = true;
		return EPAGE::EP_STOP;
	}
	m_vPage.resize(nPageSize);
	if (!ReadAt(nPos, m_vPage.data(), nPageSize))
		return EPAGE::EP_STOP;
	memset(m_vPage.data() + 22, 0, 4);
	const DWORD nCalc = codec::Crc32Ogg(m_vPage.data(), nPageSize);
	const bool bCRC = (nCalc == nCRC);
	if (!bCRC && bResync)
		return EPAGE::EP_NOPAGE;
	nPos += nPageSize;
	OSStatsSet(nPagePos);

	const QWORD nPageIndex = m_nPages++;
	const bool bTrace = (nPageIndex < Settings.nTraceMoviEntries);
	if (Settings.nFastmodeCount > 0 && m_nPages >= Settings.nFastmodeCount)
		m_bStopped = true;
	int htiPage = 0;
	if (bTrace) {
		++m_nTracedPages;
		htiPage = OSNodeCreate(hti, nPagePos, "", "Page #" + ToString(nPageIndex), nPageSize);
		std::string sFlags;
		if (nFlags & 0x01)
			sFlags += "continued";
		if (nFlags & 0x02)
			sFlags += (sFlags.empty() ? "" : ", ") + std::string("BOS");
		if (nFlags & 0x04)
			sFlags += (sFlags.empty() ? "" : ", ") + std::string("EOS");
		OSNodeCreateValue(htiPage, "Version " + ToString((unsigned)nVersion) + ", header type 0x" + ToHexString(nFlags) + (sFlags.empty() ? std::string() : " (" + sFlags + ")")
			+ ", granule position " + (nGranule == -1 ? std::string("-1 (no packet ends on this page)") : ToString(nGranule)));
		OSNodeCreateValue(htiPage, "Serial 0x" + ToHexString(nSerial) + ", sequence " + ToString(nSeq) + ", CRC 0x" + ToHexString(nCRC) + (bCRC ? std::string(" ok") : " ERROR (calculated 0x" + ToHexString(nCalc) + ")")
			+ ", " + ToString(nSegments) + " segments, " + ToString(nBody) + " bytes payload, " + ToString(nComplete) + " packets end on this page");
		if (Settings.nVerbosity >= 3 && nSegments > 0) {
			std::string s;
			for (DWORD i = 0; i < nSegments && i < 32; ++i)
				s += (i ? " " : "") + ToString((unsigned)h[27 + i]);
			OSNodeCreateValue(htiPage, "Lacing values: " + s + (nSegments > 32 ? " ..." : ""));
		}
	}
	if (!bCRC) {
		++m_nCRCErrors;
		Example(m_vCRCExamples, "Page #" + ToString(nPageIndex) + " at " + ToString(nPagePos) + ": CRC 0x" + ToHexString(nCRC) + ", calculated 0x" + ToHexString(nCalc));
		if (bTrace)
			OSNodeCreateAlert(htiPage, CIOService::EPRIORITY::EP_ERROR, "CRC error!");
	}
	if (nVersion != 0) {
		if (++m_nBadVersion <= m_nMaxExamples)
			OSNodeCreateAlert(bTrace ? htiPage : hti, CIOService::EPRIORITY::EP_ERROR, "Page #" + ToString(nPageIndex) + " at " + ToString(nPagePos) + ": unknown version " + ToString((unsigned)nVersion) + ", page skipped!");
		return EPAGE::EP_OK;
	}
	if ((nFlags & 0xf8) != 0 && bTrace)
		OSNodeCreateAlert(htiPage, CIOService::EPRIORITY::EP_WARNING, "Undefined header type flags set!");

	// logical stream
	const auto it = m_mSerial.find(nSerial);
	size_t nStream = (size_t)-1;
	if (nFlags & 0x02) { // BOS
		if (it != m_mSerial.end() && !m_vStreams[it->second].bEOS) {
			nStream = it->second;
			++m_vStreams[nStream].nBOSAgain;
			if (bTrace)
				OSNodeCreateAlert(htiPage, CIOService::EPRIORITY::EP_ERROR, "BOS page for a stream that has not ended!");
		} else {
			if (m_bLinkData) { // BOS after data pages: next link of a chained file
				bool bOpen = false;
				for (const STREAM& s : m_vStreams)
					bOpen |= (s.nLink == m_nLink && !s.bEOS);
				m_nChainWithoutEOS += bOpen;
				++m_nLink;
				m_bLinkData = false;
				if (bTrace)
					OSNodeCreateValue(htiPage, "Start of chain link #" + ToString(m_nLink));
			}
			if (m_vStreams.size() >= m_nMaxStreams) {
				++m_nIgnoredPages;
				return EPAGE::EP_OK;
			}
			if (it != m_mSerial.end())
				++m_nSerialReused;
			STREAM s;
			s.nSerial = nSerial;
			s.nLink = m_nLink;
			s.bBOS = true;
			s.nFirstPos = nPagePos;
			m_vStreams.push_back(s);
			nStream = m_vStreams.size() - 1;
			m_mSerial[nSerial] = nStream;
		}
	} else {
		m_bLinkData = true;
		if (it == m_mSerial.end()) {
			++m_nUnknownSerial;
			if (m_vStreams.size() >= m_nMaxStreams) {
				++m_nIgnoredPages;
				return EPAGE::EP_OK;
			}
			if (bTrace)
				OSNodeCreateAlert(htiPage, CIOService::EPRIORITY::EP_ERROR, "Page of a stream without BOS page!");
			STREAM s;
			s.nSerial = nSerial;
			s.nLink = m_nLink;
			s.nFirstPos = nPagePos;
			m_vStreams.push_back(s);
			nStream = m_vStreams.size() - 1;
			m_mSerial[nSerial] = nStream;
		} else
			nStream = it->second;
	}
	STREAM& s = m_vStreams[nStream];
	if (bTrace)
		OSNodeCreateValue(htiPage, "Logical stream #" + ToString(nStream) + ", " + StreamName(s));
	if (s.bEOS) {
		++s.nAfterEOS;
		if (bTrace)
			OSNodeCreateAlert(htiPage, CIOService::EPRIORITY::EP_ERROR, "Page after the EOS page of this stream!");
	}
	++s.nPages;
	s.nBytes += nPageSize;
	s.nLastPos = nPagePos;
	s.nCRCErrors += !bCRC;
	if (s.bHaveSeq && nSeq != s.nLastSeq + 1) {
		++s.nSeqGaps;
		Example(m_vSeqExamples, "Page #" + ToString(nPageIndex) + " at " + ToString(nPagePos) + ", " + StreamName(s) + ": sequence " + ToString(nSeq) + ", expected " + ToString(s.nLastSeq + 1));
		if (bTrace)
			OSNodeCreateAlert(htiPage, CIOService::EPRIORITY::EP_ERROR, "Page sequence number " + ToString(nSeq) + ", expected " + ToString(s.nLastSeq + 1) + "!");
	}
	s.bHaveSeq = true;
	s.nLastSeq = nSeq;
	if (nGranule != -1) {
		if (s.bHaveGranule && nGranule < s.nLastGranule) {
			++s.nGranuleBack;
			Example(m_vGranuleExamples, "Page #" + ToString(nPageIndex) + " at " + ToString(nPagePos) + ", " + StreamName(s) + ": granule position " + ToString(nGranule) + " after " + ToString(s.nLastGranule));
			if (bTrace)
				OSNodeCreateAlert(htiPage, CIOService::EPRIORITY::EP_ERROR, "Granule position decreases!");
		}
		if (!s.bHaveGranule)
			s.nFirstGranule = nGranule;
		s.nLastGranule = nGranule;
		s.bHaveGranule = true;
		if (nComplete == 0 && bTrace)
			OSNodeCreateAlert(htiPage, CIOService::EPRIORITY::EP_INFO, "No packet ends on this page, the granule position should be -1 (old libogg versions wrote a value here, players ignore it).");
	}

	// packets
	const BYTE* pLacing = m_vPage.data() + 27;
	const BYTE* pData = pLacing + nSegments;
	if (nFlags & 0x01) {
		if (!s.bPending && !s.bSkipPartial) {
			++s.nContinuedWithoutPacket;
			Example(m_vPacketExamples, "Page #" + ToString(nPageIndex) + " at " + ToString(nPagePos) + ", " + StreamName(s) + ": continued page without unfinished packet");
			if (bTrace)
				OSNodeCreateAlert(htiPage, CIOService::EPRIORITY::EP_ERROR, "Continued page, but there is no unfinished packet, data skipped!");
			s.bSkipPartial = true;
		}
	} else {
		if (s.bPending) {
			++s.nLostPackets;
			Example(m_vPacketExamples, "Page #" + ToString(nPageIndex) + " at " + ToString(nPagePos) + ", " + StreamName(s) + ": unfinished packet of the previous page lost");
			if (bTrace)
				OSNodeCreateAlert(htiPage, CIOService::EPRIORITY::EP_ERROR, "The previous page ended with an unfinished packet, but this page is not continued (packet lost)!");
		}
		s.bPending = false;
		s.bSkipPartial = false;
		s.vPacket.clear();
		s.nPacketSize = 0;
		s.bCapped = false;
	}
	DWORD nOff = 0;
	for (DWORD i = 0; i < nSegments; ++i) {
		const DWORD nLacing = pLacing[i];
		if (s.bSkipPartial) {
			nOff += nLacing;
			if (nLacing < 255)
				s.bSkipPartial = false;
			continue;
		}
		const bool bVideo = (s.pVideo && s.nPackets >= s.nHeaders && s.pVideo->Samples() < m_nMaxVideoFrames); // VP8 frame, only its beginning is stored
		const bool bAudio = (s.pAudio && s.nPackets >= s.nHeaders); // audio packet (Opus TOC, FLAC frame header and CRC)
		const bool bTheora = (s.eCodec == ECODEC::THEORA && s.nPackets >= s.nHeaders); // Theora data packet: the first segment holds the frame type
		const bool bStore = (s.nPackets < s.nHeaders && s.nDecoded < m_nMaxDecodedPackets) || bVideo || bAudio || bTheora;
		if (bStore && !s.bCapped) {
			if (s.vPacket.size() + nLacing <= (bVideo ? codec::VIDEO_FRAME_FULL : bAudio ? 256 * 1024 : bTheora ? 255 : m_nMaxPacketStored))
				s.vPacket.insert(s.vPacket.end(), pData + nOff, pData + nOff + nLacing);
			else
				s.bCapped = true;
		}
		s.nPacketSize += nLacing;
		nOff += nLacing;
		if (nLacing < 255) {
			Packet(htiPage, s, s.vPacket.data(), (DWORD)s.vPacket.size(), s.nPacketSize, nPagePos);
			s.vPacket.clear();
			s.nPacketSize = 0;
			s.bCapped = false;
			s.bPending = false;
		} else
			s.bPending = true;
	}
	if (nFlags & 0x04) {
		s.bEOS = true;
		if (s.bPending && bTrace)
			OSNodeCreateAlert(htiPage, CIOService::EPRIORITY::EP_WARNING, "EOS page ends with an unfinished packet!");
	}
	return EPAGE::EP_OK;
}

double COGGParser::Duration(const STREAM& s, bool& bValid)
{
	bValid = false;
	if (!s.bHaveGranule || s.nLastGranule < 0)
		return 0.0;
	const QWORD g = (QWORD)s.nLastGranule;
	switch (s.eCodec) {
	case ECODEC::VORBIS:
	case ECODEC::FLAC:
	case ECODEC::SPEEX:
		if (s.nRate == 0)
			return 0.0;
		bValid = true;
		return (double)g / s.nRate;
	case ECODEC::OPUS:
		bValid = true;
		return g > s.nPreSkip ? (double)(g - s.nPreSkip) / 48000.0 : 0.0;
	case ECODEC::THEORA: {
		if (s.nFpsNum == 0 || s.nFpsDen == 0 || s.nShift > 31)
			return 0.0;
		QWORD nFrames = (g >> s.nShift) + (g & ((1ull << s.nShift) - 1));
		if (s.nVersion < 0x030201) // before 3.2.1 the granule position counts from 0
			++nFrames;
		bValid = true;
		return (double)nFrames * s.nFpsDen / s.nFpsNum;
	}
	default:
		return 0.0;
	}
}

void COGGParser::Statistics(int hti) const
{
	const int htiStat = OSNodeCreate(hti, "Logical streams: " + ToString(m_vStreams.size()) + (m_nLink > 0 ? " in " + ToString(m_nLink + 1) + " chain links" : std::string()));
	DWORD nLinkShown = (DWORD)-1;
	int htiLink = htiStat;
	QWORD nMissingEOS = 0;
	for (size_t i = 0; i < m_vStreams.size(); ++i) {
		const STREAM& s = m_vStreams[i];
		if (i >= m_nMaxShownStreams) {
			if (i == m_nMaxShownStreams)
				OSNodeCreateValue(htiStat, "... " + ToString(m_vStreams.size() - i) + " more streams are not shown");
			if (!s.bEOS && !m_bStopped)
				++nMissingEOS;
			continue;
		}
		if (m_nLink > 0 && s.nLink != nLinkShown) {
			DWORD nCount = 0;
			for (const STREAM& t : m_vStreams)
				nCount += (t.nLink == s.nLink);
			htiLink = OSNodeCreate(htiStat, "Chain link #" + ToString(s.nLink) + ": " + ToString(nCount) + (nCount > 1 ? " multiplexed streams" : " stream"));
			nLinkShown = s.nLink;
		}
		std::string sHead = "Stream #" + ToString(i) + " " + StreamName(s);
		if (s.nRate)
			sHead += ", " + ToString(s.nRate) + " Hz";
		if (s.nChannels)
			sHead += ", " + ToString(s.nChannels) + " channels";
		if (s.eCodec == ECODEC::THEORA && s.nFpsDen)
			sHead += ", " + CFLACParser::Fixed((double)s.nFpsNum / s.nFpsDen, 3) + " fps";
		const int h = OSNodeCreateValue(htiLink, sHead);
		OSNodeCreateValue(h, ToString(s.nPages) + " pages, " + ToString(s.nPackets) + " packets, " + ToString(s.nBytes) + " bytes, largest packet " + ToString(s.nMaxPacket) + " bytes, first page at " + ToString(s.nFirstPos) + ", last page at " + ToString(s.nLastPos));
		if (s.pVideo && s.pVideo->Samples() > 0) {
			const int hc = OSNodeCreateValue(h, 1, std::string(codec::VideoName(s.pVideo->Codec())) + " analysis: " + s.pVideo->SummaryLine());
			codec::CCodecOutput out;
			s.pVideo->Summary(out);
			EmitCodecOutput(hc, out);
		}
		if (s.pAudio && s.pAudio->Samples() > 0) {
			const int hc = OSNodeCreateValue(h, 1, std::string(codec::AudioName(s.pAudio->Codec())) + " analysis: " + s.pAudio->SummaryLine());
			codec::CCodecOutput out;
			s.pAudio->Summary(out);
			EmitCodecOutput(hc, out);
		}
		if (s.nTheoraFrames) {
			const int hc = OSNodeCreateValue(h, 1, "Theora frames: " + ToString(s.nTheoraFrames) + " (intra " + ToString(s.nTheoraKey) + ", inter " + ToString(s.nTheoraFrames - s.nTheoraKey - s.nTheoraRepeat - s.nTheoraHeaderLike)
				+ (s.nTheoraRepeat ? ", repeated (empty packets) " + ToString(s.nTheoraRepeat) : std::string()) + ")");
			if (s.nTheoraHeaderLike)
				OSNodeCreateAlert(hc, CIOService::EPRIORITY::EP_WARNING, ToString(s.nTheoraHeaderLike) + " data packets with the header packet bit set!");
			if (s.nTheoraFrames > 0 && s.nTheoraKey == 0)
				OSNodeCreateAlert(hc, CIOService::EPRIORITY::EP_WARNING, "No intra frame in the stream!");
		}
		if (s.bHaveGranule) {
			bool bValid = false;
			const double fDuration = Duration(s, bValid);
			std::string sG = "Granule position: first " + ToString(s.nFirstGranule) + ", last " + ToString(s.nLastGranule);
			if (bValid) {
				sG += ", duration " + CFLACParser::Fixed(fDuration, 3) + " s";
				if (fDuration > 0.0)
					sG += ", bitrate " + CFLACParser::Fixed((double)s.nBytes * 8.0 / fDuration / 1000.0, 1) + " kbit/s (incl. Ogg overhead)";
			}
			OSNodeCreateValue(h, sG);
		}
		if (s.nCRCErrors)
			OSNodeCreateAlert(h, CIOService::EPRIORITY::EP_ERROR, ToString(s.nCRCErrors) + " pages with CRC error!");
		if (s.nSeqGaps)
			OSNodeCreateAlert(h, CIOService::EPRIORITY::EP_ERROR, ToString(s.nSeqGaps) + " page sequence number gaps (pages lost)!");
		if (s.nGranuleBack)
			OSNodeCreateAlert(h, CIOService::EPRIORITY::EP_ERROR, ToString(s.nGranuleBack) + " times the granule position decreases!");
		if (s.nContinuedWithoutPacket)
			OSNodeCreateAlert(h, CIOService::EPRIORITY::EP_ERROR, ToString(s.nContinuedWithoutPacket) + " continued pages without an unfinished packet!");
		if (s.nLostPackets)
			OSNodeCreateAlert(h, CIOService::EPRIORITY::EP_ERROR, ToString(s.nLostPackets) + " unfinished packets lost (next page not continued)!");
		if (s.nAfterEOS)
			OSNodeCreateAlert(h, CIOService::EPRIORITY::EP_ERROR, ToString(s.nAfterEOS) + " pages after the EOS page!");
		if (s.nBOSAgain)
			OSNodeCreateAlert(h, CIOService::EPRIORITY::EP_ERROR, ToString(s.nBOSAgain) + " further BOS pages!");
		if (!s.bBOS)
			OSNodeCreateAlert(h, CIOService::EPRIORITY::EP_ERROR, "No BOS page!");
		if (s.nHeaders != (DWORD)-1 && s.nPackets < s.nHeaders && !m_bStopped)
			OSNodeCreateAlert(h, CIOService::EPRIORITY::EP_ERROR, "Only " + ToString(s.nPackets) + " of " + ToString(s.nHeaders) + " header packets!");
		if (!s.bEOS && !m_bStopped) {
			++nMissingEOS;
			if (m_bTruncated)
				OSNodeCreateAlert(h, CIOService::EPRIORITY::EP_INFO, "No EOS page (the file is truncated).");
			else
				OSNodeCreateAlert(h, CIOService::EPRIORITY::EP_WARNING, "No EOS page (stream not terminated)!");
		}
		if (s.bPending && !m_bStopped) {
			if (m_bTruncated)
				OSNodeCreateAlert(h, CIOService::EPRIORITY::EP_INFO, "The last packet is unfinished (the file is truncated).");
			else
				OSNodeCreateAlert(h, CIOService::EPRIORITY::EP_WARNING, "The last packet is unfinished!");
		}
	}

	const int htiCheck = OSNodeCreate(hti, "Plausibility checks");
	OSNodeCreateValue(htiCheck, ToString(m_nPages) + " pages" + (m_nPages > m_nTracedPages ? ", " + ToString(m_nPages - m_nTracedPages) + " not traced (only the page headers and CRCs were checked)" : std::string()));
	auto Report = [&](QWORD nCount, const std::string& sText, const std::vector<std::string>& v) {
		if (!nCount)
			return;
		const int h = OSNodeCreateAlert(htiCheck, CIOService::EPRIORITY::EP_ERROR, ToString(nCount) + sText);
		for (const std::string& e : v)
			OSNodeCreateValue(h, e);
	};
	Report(m_nCRCErrors, " pages with CRC error!", m_vCRCExamples);
	if (!m_nCRCErrors && m_nPages)
		OSNodeCreateValue(htiCheck, "All page CRCs are valid.");
	Report(m_nLostSync, " times the sync was lost (" + ToString(m_nSkippedBytes) + " bytes skipped)!", m_vSyncExamples);
	QWORD nGaps = 0, nBack = 0, nPacket = 0;
	for (const STREAM& s : m_vStreams) {
		nGaps += s.nSeqGaps;
		nBack += s.nGranuleBack;
		nPacket += s.nContinuedWithoutPacket + s.nLostPackets;
	}
	Report(nGaps, " page sequence number gaps!", m_vSeqExamples);
	Report(nBack, " times the granule position decreases!", m_vGranuleExamples);
	Report(nPacket, " packet continuation errors!", m_vPacketExamples);
	if (m_nBadVersion)
		OSNodeCreateAlert(htiCheck, CIOService::EPRIORITY::EP_ERROR, ToString(m_nBadVersion) + " pages with unknown version!");
	if (m_nUnknownSerial)
		OSNodeCreateAlert(htiCheck, CIOService::EPRIORITY::EP_ERROR, ToString(m_nUnknownSerial) + " streams without BOS page!");
	if (m_nChainWithoutEOS)
		OSNodeCreateAlert(htiCheck, CIOService::EPRIORITY::EP_ERROR, ToString(m_nChainWithoutEOS) + " chain links start before all streams of the previous link ended!");
	if (m_nSerialReused)
		OSNodeCreateAlert(htiCheck, CIOService::EPRIORITY::EP_WARNING, ToString(m_nSerialReused) + " serial numbers reused in later chain links!");
	if (m_nIgnoredPages)
		OSNodeCreateAlert(htiCheck, CIOService::EPRIORITY::EP_ERROR, "More than " + ToString(m_nMaxStreams) + " logical streams, " + ToString(m_nIgnoredPages) + " pages ignored!");
	if (nMissingEOS)
		OSNodeCreateAlert(htiCheck, m_bTruncated ? CIOService::EPRIORITY::EP_INFO : CIOService::EPRIORITY::EP_WARNING, ToString(nMissingEOS) + " streams without EOS page" + (m_bTruncated ? " (the file is truncated)." : "!"));
	if (m_bTruncated)
		OSNodeCreateAlert(htiCheck, CIOService::EPRIORITY::EP_ERROR, "The file is truncated!");
	if (m_bStopped)
		OSNodeCreateAlert(htiCheck, CIOService::EPRIORITY::EP_INFO, "Fast mode: parsing stopped after " + ToString(m_nPages) + " pages, statistics are incomplete.");
}

bool COGGParser::ReadFile(int hti)
{
	m_htiFile = hti;
	const QWORD nFileSize = GetReadFileSize();
	QWORD nPos = 0;
	QWORD nLost = (QWORD)-1; // position where the sync was lost
	while (!m_bStopped && nPos < nFileSize) {
		BYTE cap[4];
		const bool bCapture = (nFileSize - nPos >= 27 && ReadAt(nPos, cap, 4) && memcmp(cap, "OggS", 4) == 0);
		if (bCapture) {
			const QWORD nPagePos = nPos;
			const EPAGE e = ReadPage(hti, nPos, nLost != (QWORD)-1);
			if (e == EPAGE::EP_OK) {
				if (nLost != (QWORD)-1) {
					++m_nLostSync;
					m_nSkippedBytes += nPagePos - nLost;
					const std::string s = "Lost sync at " + ToString(nLost) + ", " + ToString(nPagePos - nLost) + " bytes skipped up to the next page";
					Example(m_vSyncExamples, s);
					if (m_nLostSync <= m_nMaxExamples)
						OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_ERROR, s + "!");
					nLost = (QWORD)-1;
				}
				continue;
			}
			if (e == EPAGE::EP_STOP)
				break;
		} else if (nLost == (QWORD)-1 && nFileSize - nPos < 27) {
			OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_WARNING, ToString(nFileSize - nPos) + " bytes at the end of the file are no Ogg page!");
			break;
		}
		if (nLost == (QWORD)-1)
			nLost = nPos;
		// search the next capture pattern
		QWORD p = nPos + 1;
		bool bFound = false;
		const QWORD nMax = std::min<QWORD>(nFileSize, nLost + m_nMaxResync);
		while (p + 4 <= nMax) {
			BYTE buf[4096];
			const DWORD n = (DWORD)std::min<QWORD>(sizeof(buf), nMax - p);
			if (n < 4 || !ReadAt(p, buf, n))
				break;
			for (DWORD i = 0; i + 4 <= n; ++i) {
				if (buf[i] == 'O' && memcmp(buf + i, "OggS", 4) == 0) {
					p += i;
					bFound = true;
					break;
				}
			}
			if (bFound)
				break;
			p += n - 3;
		}
		if (!bFound) {
			++m_nLostSync;
			m_nSkippedBytes += nMax - nLost;
			const std::string s = "Lost sync at " + ToString(nLost) + (nMax < nFileSize ? ", no Ogg page found within " + ToString(m_nMaxResync) + " bytes, parsing stopped" : ", no further Ogg page found (" + ToString(nFileSize - nLost) + " bytes skipped)");
			Example(m_vSyncExamples, s);
			OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_ERROR, s + "!");
			break;
		}
		nPos = p;
	}
	Statistics(hti);
	if (m_vStreams.empty())
		m_sSummary = "This might not be a valid Ogg file.";
	else if (m_vStreams.size() == 1) {
		const STREAM& s = m_vStreams[0];
		bool bValid = false;
		const double f = Duration(s, bValid);
		m_sSummary = "This is an Ogg " + (s.sCodec.empty() ? std::string("unknown") : s.sCodec) + " file";
		std::string sDetails;
		if (s.nRate)
			sDetails += ToString(s.nRate) + " Hz";
		if (s.nChannels)
			sDetails += (sDetails.empty() ? "" : ", ") + ToString(s.nChannels) + " channels";
		if (bValid)
			sDetails += (sDetails.empty() ? "" : ", ") + CFLACParser::Fixed(f, 3) + " s";
		m_sSummary += (sDetails.empty() ? std::string() : " (" + sDetails + ")") + ".";
	} else {
		std::string s;
		for (size_t i = 0; i < m_vStreams.size() && i < 8; ++i)
			s += (i ? ", " : "") + (m_vStreams[i].sCodec.empty() ? std::string("unknown") : m_vStreams[i].sCodec);
		if (m_vStreams.size() > 8)
			s += ", ...";
		m_sSummary = "This is an Ogg file with " + ToString(m_vStreams.size()) + " logical streams (" + s + ")" + (m_nLink > 0 ? " in " + ToString(m_nLink + 1) + " chain links" : std::string()) + ".";
	}
	return true;
}
