#pragma once

#include "Parser.h"
#include "CodecH26x.h"

// raw video elementary streams: H.264/AVC, H.265/HEVC and H.266/VVC Annex B byte streams (.264, .h264, .jsv, .26l, .jvt, .avc,
// .hevc, .h265, .265, .vvc, .266, .bit, .bin, ...); detection by content (start code, plausible NAL headers and a decodable
// SPS), the extension only decides between equally plausible codecs
// raw AV1 OBU streams (.obu, .av1): low overhead bitstream format (Section 5) and Annex B (length delimited), detected by a
// temporal delimiter followed by a decodable sequence header
class CRawVideoParser final : public CParser
{
public:
	explicit CRawVideoParser( CIOService& ioservice );

	static bool Probe(const BYTE buffer[12], const std::string& sFilename);

protected:
	bool ReadFile(int hti) override;

	static bool Detect(const BYTE* p, size_t n, const std::string& sFilename, codec::EH26x& e);
	static unsigned Score(codec::EH26x e, const BYTE* p, size_t n);
	static int ExtensionCodec(const std::string& sFilename); // EH26x as int, -1 unknown
	static bool ExtensionAv1(const std::string& sFilename);
	bool ReadAv1(int hti, int nFormat);                    // nFormat: codec::DetectAv1Stream()

public:
	static constexpr DWORD m_nProbeSize = 1024 * 1024;
	static constexpr DWORD m_nBlockSize = 4 * 1024 * 1024;
};
