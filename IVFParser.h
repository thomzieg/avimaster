#pragma once

#include "Parser.h"
#include "CodecVideo.h"

// IVF ('DKIF', libvpx/aomenc/FFmpeg raw frame container for VP8, VP9, AV1, ...): 32 byte file header, then frames
// of a 12 byte header (frame size, 64 bit pts) and the frame data; the frames are analysed by the shared codec module
class CIVFParser final : public CParser
{
public:
	explicit CIVFParser( CIOService& ioservice );

	static bool Probe(const BYTE buffer[12]);

protected:
	bool ReadFile(int hti) override;

public:
	static constexpr DWORD m_nMaxFrames = 2000000; // frame headers walked at most (each one is 12 bytes)
};
