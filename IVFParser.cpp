#include "Helper.h"
#include "IVFParser.h"
#include <algorithm>

// IVF: libvpx ivfenc.c / ivfdec.c, FFmpeg ivfenc.c/ivfdec.c (no formal specification)
//   0 'DKIF', 4 version (0), 6 header size (32), 8 FourCC, 12 width, 14 height, 16 time base denominator (rate),
//   20 time base numerator (scale), 24 number of frames, 28 unused; all little endian
//   frame: 4 frame size, 8 pts (in time base units), frame data

CIVFParser::CIVFParser( CIOService& ioservice ) : CParser(ioservice)
{
}

/*static*/ bool CIVFParser::Probe(const BYTE buffer[12])
{
	return buffer[0] == 'D' && buffer[1] == 'K' && buffer[2] == 'I' && buffer[3] == 'F';
}

bool CIVFParser::ReadFile(int hti)
{
	const QWORD nFileSize = GetReadFileSize();
	BYTE h[32] = {};
	if (nFileSize < 32 || !SetReadPos(0) || !ReadBytes(h, 32, 0, false)) {
		OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_ERROR, "IVF file header truncated!");
		m_sSummary = "This is a truncated IVF file.";
		return false;
	}
	const WORD nVersion = codec::LE16(h + 4), nHeaderSize = codec::LE16(h + 6), nWidth = codec::LE16(h + 12), nHeight = codec::LE16(h + 14);
	const FOURCC fcc = codec::LE32(h + 8);
	const DWORD nRate = codec::LE32(h + 16), nScale = codec::LE32(h + 20), nHeaderFrames = codec::LE32(h + 24), nUnused = codec::LE32(h + 28);
	const codec::EVideo e = codec::VideoFromVfwFourCC(fcc);
	const int htiHeader = OSNodeCreate(hti, 0, "IVF file header", "DKIF", 32);
	OSNodeCreateValue(htiHeader, "Version: " + ToString(nVersion));
	OSNodeCreateValue(htiHeader, "Header size: " + ToString(nHeaderSize));
	OSNodeCreateValue(htiHeader, "FourCC: " + FCCToString(fcc) + (e != codec::EVideo::Unknown ? " (" + std::string(codec::VideoName(e)) + ")" : std::string()));
	OSNodeCreateValue(htiHeader, "Size: " + ToString(nWidth) + "x" + ToString(nHeight));
	OSNodeCreateValue(htiHeader, "Time base: " + ToString(nScale) + "/" + ToString(nRate) + (nScale && nRate ? " (" + codec::FormatFrameRate(nRate, nScale) + " units/s)" : std::string()));
	OSNodeCreateValue(htiHeader, "Number of frames: " + ToString(nHeaderFrames));
	OSNodeCreateValue(htiHeader, 3, "Unused: " + ToString(nUnused));
	if (nVersion != 0)
		OSNodeCreateAlert(htiHeader, CIOService::EPRIORITY::EP_WARNING, "Unknown IVF version " + ToString(nVersion) + "!");
	if (nHeaderSize < 32) {
		OSNodeCreateAlert(htiHeader, CIOService::EPRIORITY::EP_ERROR, "Header size " + ToString(nHeaderSize) + " less than 32!");
		m_sSummary = "This is an IVF file with an invalid header.";
		return false;
	}
	if (nHeaderSize != 32)
		OSNodeCreateAlert(htiHeader, CIOService::EPRIORITY::EP_WARNING, "Header size " + ToString(nHeaderSize) + " (32 expected)!");
	if (nRate == 0 || nScale == 0)
		OSNodeCreateAlert(htiHeader, CIOService::EPRIORITY::EP_WARNING, "Time base " + ToString(nScale) + "/" + ToString(nRate) + " is invalid!");
	if (e == codec::EVideo::Unknown)
		OSNodeCreateAlert(htiHeader, CIOService::EPRIORITY::EP_WARNING, "Unknown FourCC " + FCCToString(fcc) + ": frames are not analysed.");

	std::unique_ptr<codec::CVideoStream> s = codec::CreateVideoStream(e);
	const bool bAnnexB = codec::IsH26x(e); // H.264/HEVC frames in IVF are Annex B byte streams
	const int htiFrames = OSNodeCreate(hti, nHeaderSize, "Frames", "", nFileSize - nHeaderSize);
	const unsigned nTrace = Settings.nVerbosity >= 3 ? (unsigned)std::min<DWORD>(Settings.nTraceMoviEntries, 100000) : 0;
	std::vector<BYTE> vHead, vTail;
	QWORD nPos = nHeaderSize, nFrames = 0, nTotal = 0, nPtsFirst = 0, nPtsLast = 0, nPtsBack = 0, nPtsDup = 0, nEmpty = 0, nMaxSize = 0, nFirstBack = 0;
	bool bTruncated = false, bReadError = false;
	std::string sTruncated;
	while (nPos < nFileSize && nFrames < m_nMaxFrames) {
		BYTE fh[12];
		if (nFileSize - nPos < 12) {
			bTruncated = true;
			sTruncated = ToString(nFileSize - nPos) + " bytes after the last frame (truncated frame header)";
			break;
		}
		if (!SetReadPos(nPos) || !ReadBytes(fh, 12, 0, false)) {
			bReadError = true;
			break;
		}
		const DWORD nSize = codec::LE32(fh);
		const QWORD nPts = codec::LE64(fh + 4);
		const QWORD nAvail = nFileSize - nPos - 12;
		const bool bCut = nSize > nAvail;
		if (bCut) {
			bTruncated = true;
			sTruncated = "frame " + ToString(nFrames) + " at " + ToString(nPos) + ": size " + ToString(nSize) + ", only " + ToString(nAvail) + " bytes left";
		}
		const QWORD nHave = std::min<QWORD>(nSize, nAvail);
		if (nFrames == 0)
			nPtsFirst = nPts;
		else if (nPts < nPtsLast) {
			if (nPtsBack++ == 0)
				nFirstBack = nFrames;
		} else if (nPts == nPtsLast)
			++nPtsDup;
		nPtsLast = nFrames == 0 ? nPts : std::max(nPtsLast, nPts);
		if (nSize == 0)
			++nEmpty;
		nMaxSize = std::max<QWORD>(nMaxSize, nSize);
		nTotal += nSize;
		// frame data: whole frame up to VIDEO_FRAME_FULL, else head and tail
		const DWORD nHead = (DWORD)std::min<QWORD>(nHave, nHave <= codec::VIDEO_FRAME_FULL ? codec::VIDEO_FRAME_FULL : codec::VIDEO_FRAME_HEAD);
		const DWORD nTail = nHave > nHead ? (DWORD)std::min<QWORD>(codec::VIDEO_FRAME_TAIL, nHave - nHead) : 0u;
		vHead.resize(nHead);
		vTail.resize(nTail);
		if (s && nHead && !ReadBytes(vHead.data(), nHead, 0, false)) {
			bReadError = true;
			break;
		}
		if (s && nTail && (!SetReadPos(nPos + 12 + nHave - nTail) || !ReadBytes(vTail.data(), nTail, 0, false))) {
			bReadError = true;
			break;
		}
		codec::CCodecOutput trace;
		const bool bTrace = nFrames < nTrace;
		if (s) {
			if (bAnnexB) {
				s->Stream(std::span<const BYTE>(vHead.data(), vHead.size()));
			} else
				s->Frame(std::span<const BYTE>(vHead.data(), vHead.size()), -1, bTrace ? &trace : nullptr, nHave > nHead || bCut ? nSize : 0, std::span<const BYTE>(vTail.data(), vTail.size()));
		}
		if (bTrace) {
			const int htiFrame = OSNodeCreate(htiFrames, nPos, "Frame " + ToString(nFrames) + ", pts " + ToString(nPts), "", 12 + (QWORD)nSize);
			EmitCodecOutput(htiFrame, trace);
		}
		++nFrames;
		if (bCut)
			break;
		nPos += 12 + (QWORD)nSize;
	}
	if (s) {
		if (bAnnexB)
			s->StreamEnd();
	}
	if (bReadError)
		OSNodeCreateAlert(htiFrames, CIOService::EPRIORITY::EP_ERROR, "Read error at " + ToString(nPos) + "!");
	std::string sStat = ToString(nFrames) + " frames, " + ToString(nTotal) + " bytes, max. " + ToString(nMaxSize) + " bytes";
	if (nFrames > 1 && nRate && nScale) {
		const double fDur = (double)(nPtsLast - nPtsFirst) * nScale / nRate;
		sStat += ", pts " + ToString(nPtsFirst) + " .. " + ToString(nPtsLast) + " (" + ToString((QWORD)(fDur * 1000.0 + 0.5)) + " ms)";
		if (nPtsLast > nPtsFirst && nPtsBack == 0 && nPtsDup == 0) {
			const double fFps = (double)(nFrames - 1) * nRate / ((double)(nPtsLast - nPtsFirst) * nScale);
			sStat += ", " + codec::FormatFrameRate(fFps) + " fps";
		}
	}
	OSNodeCreateValue(htiFrames, sStat);
	if (nFrames >= m_nMaxFrames && nPos < nFileSize)
		OSNodeCreateAlert(htiFrames, CIOService::EPRIORITY::EP_INFO, "Only the first " + ToString(m_nMaxFrames) + " frames were read.");
	if (bTruncated)
		OSNodeCreateAlert(htiFrames, CIOService::EPRIORITY::EP_ERROR, "File truncated: " + sTruncated + "!");
	if (nHeaderFrames != nFrames && nFrames < m_nMaxFrames)
		OSNodeCreateAlert(htiFrames, CIOService::EPRIORITY::EP_INFO, "Number of frames in the header (" + ToString(nHeaderFrames) + ") differs from the frames in the file (" + ToString(nFrames) + ").");
	if (nPtsBack)
		OSNodeCreateAlert(htiFrames, CIOService::EPRIORITY::EP_WARNING, ToString(nPtsBack) + " frames with a pts less than a previous one (first: frame " + ToString(nFirstBack) + ")!");
	if (nPtsDup)
		OSNodeCreateAlert(htiFrames, CIOService::EPRIORITY::EP_WARNING, ToString(nPtsDup) + " frames with the same pts as the previous frame!");
	if (nEmpty)
		OSNodeCreateAlert(htiFrames, CIOService::EPRIORITY::EP_WARNING, ToString(nEmpty) + " frames of size 0!");
	std::string sLine;
	if (s) {
		const int htiCodec = OSNodeCreate(hti, std::string(codec::VideoName(e)) + " bitstream");
		codec::CCodecOutput out;
		s->Summary(out);
		EmitCodecOutput(htiCodec, out);
		sLine = s->SummaryLine();
		const codec::VideoInfo& i = s->Info();
		if (i.bHeader && i.nWidth && (i.nWidth != nWidth || i.nHeight != nHeight))
			OSNodeCreateAlert(htiCodec, CIOService::EPRIORITY::EP_INFO, "IVF header size " + ToString(nWidth) + "x" + ToString(nHeight) + " differs from the bitstream (" + ToString(i.nWidth) + "x" + ToString(i.nHeight) + ").");
	}
	m_sSummary = "This is an IVF file (" + (e != codec::EVideo::Unknown ? std::string(codec::VideoName(e)) : FCCToString(fcc)) + ", " + ToString(nFrames) + " frames"
		+ (sLine.empty() ? std::string() : ", " + sLine) + ")" + (bTruncated ? ", truncated" : "") + ".";
	return !bReadError;
}
