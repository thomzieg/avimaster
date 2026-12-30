#include "Helper.h"
#include "CodecNames.h"

namespace codec {

struct FCCNAME { FOURCC fcc; const char* sName; };

// -------------------------------------------------------------------------------------------------------------------------
// video FourCC (merged from the former AVIParser s_aAVIVideoCodecNames, CAVIParser::GetVideoFormat, the BITMAPINFOHEADER
// DDEFV of CParser::DumpBitmapinfo and CASFParser::GetVideoCodecName)

static constexpr FCCNAME s_aVideoFourCC[] = {
	// MPEG-4 Part 2 and relatives
	{ FourCC("XVID"), "Xvid MPEG-4 ASP" }, { FourCC("FMP4"), "FFmpeg MPEG-4 ASP" }, { FourCC("DX50"), "DivX 5 MPEG-4 ASP" },
	{ FourCC("DIVX"), "DivX 4+ MPEG-4 ASP" }, { FourCC("DIV3"), "DivX 3 (MS MPEG-4 V3)" }, { FourCC("DIV4"), "DivX 3 Fast-Motion (MS MPEG-4 V3)" },
	{ FourCC("DIV5"), "DivX 3 (MS MPEG-4 V3)" }, { FourCC("AP41"), "AngelPotion (MS MPEG-4 V3 hack)" }, { FourCC("MP4V"), "MPEG-4 Visual" },
	{ FourCC("MP4S"), "Microsoft ISO MPEG-4 v1 (MPEG-4 Part 2)" }, { FourCC("M4S2"), "Microsoft ISO MPEG-4 v1.1 (MPEG-4 Part 2)" },
	{ FourCC("MPG4"), "Microsoft MPEG-4 v1" }, { FourCC("MP42"), "Microsoft MPEG-4 v2" }, { FourCC("MP43"), "Microsoft MPEG-4 v3" },
	{ FourCC("MP44"), "Microsoft MPEG-4 (MP44)" }, { FourCC("3IV1"), "3ivx Delta MPEG-4" }, { FourCC("3IV2"), "3ivx Delta MPEG-4" },
	{ FourCC("VSSH"), "Vanguard Software Solutions MPEG-4" }, { FourCC("RMP4"), "REALmagic MPEG-4" }, { FourCC("SEDG"), "Samsung MPEG-4" },
	{ FourCC("DXGM"), "Electronic Arts Game Video (MPEG-4)" }, { FourCC("ffds"), "FFDShow" },
	// H.264, H.265, H.266
	{ FourCC("H264"), "H.264/AVC" }, { FourCC("X264"), "H.264/AVC (x264)" }, { FourCC("AVC1"), "H.264/AVC" }, { FourCC("DAVC"), "H.264/AVC (Dicas mpegable)" },
	{ FourCC("davc"), "H.264/AVC base profile (Dicas)" }, { FourCC("VSSW"), "H.264/AVC (Vanguard)" }, { FourCC("AVC3"), "H.264/AVC (in-band parameter sets)" },
	{ FourCC("HEVC"), "H.265/HEVC" }, { FourCC("H265"), "H.265/HEVC" }, { FourCC("HEV1"), "H.265/HEVC" }, { FourCC("HVC1"), "H.265/HEVC" },
	{ FourCC("X265"), "H.265/HEVC (x265)" }, { FourCC("H266"), "H.266/VVC" }, { FourCC("VVC1"), "H.266/VVC" },
	{ FourCC("H263"), "H.263" }, { FourCC("S263"), "H.263" }, { FourCC("U263"), "H.263 (UB Video)" }, { FourCC("I263"), "H.263 (Intel)" },
	{ FourCC("H261"), "H.261" },
	// other modern codecs
	{ FourCC("AV01"), "AV1" }, { FourCC("VP80"), "VP8" }, { FourCC("VP90"), "VP9" }, { FourCC("VP60"), "On2 VP6" }, { FourCC("VP61"), "On2 VP6" },
	{ FourCC("VP62"), "On2 VP6" }, { FourCC("VP6F"), "On2 VP6 (Flash)" }, { FourCC("VP6A"), "On2 VP6 with alpha" }, { FourCC("VP70"), "On2 VP7" },
	{ FourCC("VP31"), "On2 VP3.1" }, { FourCC("VP30"), "On2 VP3" }, { FourCC("THEO"), "Theora" }, { FourCC("drac"), "Dirac" },
	{ FourCC("FFV1"), "FFmpeg Lossless Video (FFV1)" }, { FourCC("FFVH"), "FFmpeg Huffyuv" }, { FourCC("SNOW"), "FFmpeg Snow" },
	// MPEG-1/2
	{ FourCC("MPG1"), "MPEG-1 Video" }, { FourCC("MPG2"), "MPEG-2 Video" }, { FourCC("MPEG"), "MPEG Video" }, { FourCC("MMES"), "Matrox MPEG-2 I-frame" },
	{ FourCC("M701"), "Matrox MPEG-2 I-frame" }, { FourCC("xd5b"), "XDCAM HD422 (MPEG-2)" }, { FourCC("hdv2"), "HDV 1080i60 (MPEG-2)" },
	// Windows Media / VC-1
	{ FourCC("WMV1"), "Windows Media Video 7" }, { FourCC("WMV2"), "Windows Media Video 8" },
	{ FourCC("WMV3"), "Windows Media Video 9 (VC-1 Simple/Main Profile)" }, { FourCC("WMVA"), "Windows Media Video 9 Advanced Profile (pre-standard VC-1)" },
	{ FourCC("WVC1"), "VC-1 Advanced Profile (Windows Media Video 9 Advanced)" }, { FourCC("WMVP"), "Windows Media Video 9 Image" },
	{ FourCC("WVP2"), "Windows Media Video 9 Image v2" }, { FourCC("MSS1"), "Windows Media Screen 7" }, { FourCC("MSS2"), "Windows Media Screen 9" },
	// DV
	{ FourCC("dvsd"), "DV Standard Definition 25Mb/s" }, { FourCC("dv25"), "DVCPRO25 25Mb/s, 4:1:1" }, { FourCC("dv50"), "DVCPRO50 50Mb/s, 4:2:2" },
	{ FourCC("dvh1"), "DV High Definition 100Mb/s" }, { FourCC("dvhd"), "DV High Definition 50Mb/s" }, { FourCC("dvsl"), "DV Low Definition 12.5Mb/s" },
	{ FourCC("CDVC"), "Canopus DV24" }, { FourCC("CDVH"), "Canopus DV HD" }, { FourCC("52vd"), "Matrox Digisuite DV25" },
	// (M)JPEG and intra codecs
	{ FourCC("MJPG"), "Motion JPEG" }, { FourCC("AVRn"), "Avid Motion JPEG" }, { FourCC("ADVJ"), "Avid Motion JPEG" }, { FourCC("AVDJ"), "Avid Motion JPEG" },
	{ FourCC("LJPG"), "Lossless JPEG" }, { FourCC("MJ2C"), "Motion JPEG 2000" }, { FourCC("MJP2"), "Motion JPEG 2000" }, { FourCC("LJ2K"), "JPEG 2000 (Luratech)" },
	{ FourCC("AVdn"), "Avid DNxHD" }, { FourCC("AVdh"), "Avid DNxHR" }, { FourCC("apch"), "Apple ProRes 422 HQ" }, { FourCC("apcn"), "Apple ProRes 422" },
	{ FourCC("apcs"), "Apple ProRes 422 LT" }, { FourCC("apco"), "Apple ProRes 422 Proxy" }, { FourCC("ap4h"), "Apple ProRes 4444" },
	{ FourCC("CFHD"), "GoPro CineForm HD" }, { FourCC("SVQ1"), "Sorenson Video 1" }, { FourCC("SVQ3"), "Sorenson Video 3" },
	// lossless
	{ FourCC("HFYU"), "Huffyuv" }, { FourCC("LAGS"), "Lagarith" }, { FourCC("MSZH"), "LCL MSZH" }, { FourCC("ZLIB"), "LCL ZLIB" }, { FourCC("ZMBV"), "DOSBox Capture Codec (ZMBV)" },
	{ FourCC("ULRG"), "Ut Video RGB" }, { FourCC("ULRA"), "Ut Video RGBA" }, { FourCC("ULY0"), "Ut Video YUV 4:2:0 BT.601" },
	{ FourCC("ULY2"), "Ut Video YUV 4:2:2 BT.601" }, { FourCC("ULH0"), "Ut Video YUV 4:2:0 BT.709" }, { FourCC("ULH2"), "Ut Video YUV 4:2:2 BT.709" },
	{ FourCC("ULY4"), "Ut Video YUV 4:4:4 BT.601" }, { FourCC("ULH4"), "Ut Video YUV 4:4:4 BT.709" },
	{ FourCC("UQY0"), "Ut Video Pro YUV 4:2:0 10 bit" }, { FourCC("UQY2"), "Ut Video Pro YUV 4:2:2 10 bit" }, { FourCC("UQRG"), "Ut Video Pro RGB 10 bit" },
	{ FourCC("UQRA"), "Ut Video Pro RGBA 10 bit" }, { FourCC("UMY2"), "Ut Video Pack YUV 4:2:2 BT.601" }, { FourCC("UMY4"), "Ut Video Pack YUV 4:4:4 BT.601" },
	{ FourCC("UMH2"), "Ut Video Pack YUV 4:2:2 BT.709" }, { FourCC("UMH4"), "Ut Video Pack YUV 4:4:4 BT.709" }, { FourCC("UMRG"), "Ut Video Pack RGB" },
	{ FourCC("UMRA"), "Ut Video Pack RGBA" }, { FourCC("M8RG"), "MagicYUV RGB" }, { FourCC("M8Y0"), "MagicYUV YUV 4:2:0" }, { FourCC("M8Y2"), "MagicYUV YUV 4:2:2" },
	{ FourCC("M8RA"), "MagicYUV RGBA" }, { FourCC("M8Y4"), "MagicYUV YUV 4:4:4" }, { FourCC("M8YA"), "MagicYUV YUVA 4:4:4" }, { FourCC("M8G0"), "MagicYUV Gray" },
	// screen and legacy codecs
	{ FourCC("cvid"), "Radius Cinepak" }, { FourCC("tscc"), "TechSmith Screen Capture (Camtasia)" }, { FourCC("TSC2"), "TechSmith Screen Codec 2" },
	{ FourCC("CRAM"), "MS Video 1" }, { FourCC("WHAM"), "MS Video 1" }, { FourCC("MSVC"), "MS Video 1" },
	{ FourCC("RLE4"), "MS RLE" }, { FourCC("RLE8"), "MS RLE" }, { FourCC("RLE "), "MS RLE" }, { FourCC("mrle"), "MS RLE" },
	{ FourCC("VCR1"), "ATI Video" }, { FourCC("VCR2"), "ATI Video" }, { FourCC("ASV1"), "Asus Video" }, { FourCC("ASV2"), "Asus Video" }, { FourCC("ASVX"), "Asus Video" },
	{ FourCC("IAN "), "Intel/Ligos Indeo" }, { FourCC("IV30"), "Intel/Ligos Indeo 3" }, { FourCC("IV31"), "Intel/Ligos Indeo 3" }, { FourCC("IV32"), "Intel/Ligos Indeo 3" },
	{ FourCC("IV33"), "Intel/Ligos Indeo 3" }, { FourCC("IV34"), "Intel/Ligos Indeo 3" }, { FourCC("IV35"), "Intel/Ligos Indeo 3" }, { FourCC("IV36"), "Intel/Ligos Indeo 3" },
	{ FourCC("IV37"), "Intel/Ligos Indeo 3" }, { FourCC("IV38"), "Intel/Ligos Indeo 3" }, { FourCC("IV39"), "Intel/Ligos Indeo 3" }, { FourCC("IV40"), "Intel/Ligos Indeo 4" },
	{ FourCC("IV41"), "Intel/Ligos Indeo 4" }, { FourCC("IV42"), "Intel/Ligos Indeo 4" }, { FourCC("IV43"), "Intel/Ligos Indeo 4" }, { FourCC("IV44"), "Intel/Ligos Indeo 4" },
	{ FourCC("IV45"), "Intel/Ligos Indeo 4" }, { FourCC("IV46"), "Intel/Ligos Indeo 4" }, { FourCC("IV47"), "Intel/Ligos Indeo 4" }, { FourCC("IV48"), "Intel/Ligos Indeo 4" },
	{ FourCC("IV49"), "Intel/Ligos Indeo 4" }, { FourCC("IV50"), "Intel/Ligos Indeo 5" }, { FourCC("QPEG"), "Q-Team QPEG" }, { FourCC("FPS1"), "Fraps" },
	{ FourCC("DXSB"), "DivX XSUB bitmap subtitles" }, { FourCC("DXSA"), "DivX XSUB bitmap subtitles with alpha" },
	// uncompressed
	{ FourCC("UYVY"), "Uncompressed YUV 4:2:2 (UYVY)" }, { FourCC("YUY2"), "Uncompressed YUV 4:2:2 (YUY2)" }, { FourCC("YUYV"), "Uncompressed YUV 4:2:2 (YUYV)" },
	{ FourCC("YVYU"), "Uncompressed YUV 4:2:2 (YVYU)" }, { FourCC("HDYC"), "Uncompressed YUV 4:2:2 BT.709 (HDYC)" }, { FourCC("2vuy"), "Uncompressed YUV 4:2:2 (2vuy)" },
	{ FourCC("yuv2"), "Uncompressed YUV 4:2:2 (yuv2)" }, { FourCC("YV16"), "Uncompressed YUV 4:2:2 planar (YV16)" }, { FourCC("Y42B"), "Uncompressed YUV 4:2:2 planar (Y42B)" },
	{ FourCC("YV12"), "Uncompressed YUV 4:2:0 planar (YV12)" }, { FourCC("I420"), "Uncompressed YUV 4:2:0 planar (I420)" }, { FourCC("IYUV"), "Uncompressed YUV 4:2:0 planar (IYUV)" },
	{ FourCC("NV12"), "Uncompressed YUV 4:2:0 (NV12)" }, { FourCC("NV21"), "Uncompressed YUV 4:2:0 (NV21)" }, { FourCC("P010"), "Uncompressed 10 bit YUV 4:2:0 (P010)" },
	{ FourCC("P016"), "Uncompressed 16 bit YUV 4:2:0 (P016)" }, { FourCC("P210"), "Uncompressed 10 bit YUV 4:2:2 (P210)" }, { FourCC("YVU9"), "Uncompressed YUV 4:1:0 planar (YVU9)" },
	{ FourCC("Y41P"), "Uncompressed YUV 4:1:1 packed (Y41P)" }, { FourCC("Y411"), "Uncompressed YUV 4:1:1 (Y411)" }, { FourCC("AYUV"), "Uncompressed YUVA 4:4:4 (AYUV)" },
	{ FourCC("Y800"), "Uncompressed grey 8 bit (Y800)" }, { FourCC("Y8  "), "Uncompressed grey 8 bit (Y8)" }, { FourCC("GREY"), "Uncompressed grey 8 bit (GREY)" },
	{ FourCC("v210"), "Uncompressed 10 bit YUV 4:2:2 (v210)" }, { FourCC("v410"), "Uncompressed 10 bit YUV 4:4:4 (v410)" }, { FourCC("Y210"), "Uncompressed 10 bit YUV 4:2:2 (Y210)" },
	{ FourCC("Y410"), "Uncompressed 10 bit YUVA 4:4:4 (Y410)" }, { FourCC("r210"), "Uncompressed 10 bit RGB (r210)" }, { FourCC("R10k"), "Uncompressed 10 bit RGB (R10k)" },
	{ FourCC("b16g"), "Uncompressed grey 16 bit (b16g)" }, { FourCC("RGBA"), "Uncompressed RGBA" }, { FourCC("RGBT"), "Uncompressed RGB with transparency" },
	{ FourCC("DIB "), "Uncompressed RGB (DIB)" },
};

static constexpr BYTE UpperAscii( BYTE b ) { return (b >= 'a' && b <= 'z') ? (BYTE)(b - 'a' + 'A') : b; }
static constexpr FOURCC UpperFourCC( FOURCC fcc )
{
	FOURCC r = 0;
	for ( int i = 0; i < 4; ++i )
		r |= (FOURCC)UpperAscii( (BYTE)(fcc >> (8 * i)) ) << (8 * i);
	return r;
}

template<size_t N> static const char* FindFourCC( const FCCNAME( &a )[N], FOURCC fcc, bool bCaseInsensitive )
{
	for ( const auto& e : a )
		if ( e.fcc == fcc )
			return e.sName;
	if ( bCaseInsensitive ) {
		const FOURCC u = UpperFourCC( fcc );
		for ( const auto& e : a )
			if ( UpperFourCC( e.fcc ) == u )
				return e.sName;
	}
	return nullptr;
}

const char* VideoFourCCName( FOURCC fcc )
{
	return FindFourCC( s_aVideoFourCC, fcc, true );
}

const char* BitmapCompressionName( DWORD nCompression )
{
	static constexpr const char* s_aBI[] = { "RGB (uncompressed)", "RLE8", "RLE4", "Bitfields (uncompressed)", "JPEG", "PNG" };
	if ( nCompression < std::size( s_aBI ) )
		return s_aBI[nCompression];
	return VideoFourCCName( nCompression );
}

// -------------------------------------------------------------------------------------------------------------------------
// ISO base media sample entries (the former CodecName() of MOVParserBoxes.cpp)

static constexpr FCCNAME s_aIsoSampleEntry[] = {
	{ FourCC("avc1"), "H.264/AVC" }, { FourCC("avc3"), "H.264/AVC (in-band parameter sets)" }, { FourCC("hvc1"), "H.265/HEVC" },
	{ FourCC("hev1"), "H.265/HEVC (in-band parameter sets)" }, { FourCC("dvh1"), "Dolby Vision (HEVC)" }, { FourCC("dvhe"), "Dolby Vision (HEVC)" },
	{ FourCC("dva1"), "Dolby Vision (AVC)" }, { FourCC("dvav"), "Dolby Vision (AVC)" }, { FourCC("dav1"), "Dolby Vision (AV1)" }, { FourCC("av01"), "AV1" },
	{ FourCC("vp08"), "VP8" }, { FourCC("vp09"), "VP9" }, { FourCC("vvc1"), "H.266/VVC" }, { FourCC("vvi1"), "H.266/VVC (in-band parameter sets)" },
	{ FourCC("mp4v"), "MPEG-4 Visual / MPEG-2 (see esds)" }, { FourCC("encv"), "encrypted video (see sinf)" },
	{ FourCC("jpeg"), "Photo JPEG" }, { FourCC("mjpa"), "Motion JPEG A" }, { FourCC("mjpb"), "Motion JPEG B" }, { FourCC("mjp2"), "Motion JPEG 2000" },
	{ FourCC("apch"), "Apple ProRes 422 HQ" }, { FourCC("apcn"), "Apple ProRes 422" }, { FourCC("apcs"), "Apple ProRes 422 LT" },
	{ FourCC("apco"), "Apple ProRes 422 Proxy" }, { FourCC("ap4h"), "Apple ProRes 4444" }, { FourCC("ap4x"), "Apple ProRes 4444 XQ" },
	{ FourCC("s263"), "H.263" }, { FourCC("h263"), "H.263" }, { FourCC("dvc "), "DV NTSC" }, { FourCC("dvcp"), "DV PAL" },
	{ FourCC("dvpp"), "DVCPRO PAL" }, { FourCC("dv5n"), "DVCPRO50 NTSC" }, { FourCC("dv5p"), "DVCPRO50 PAL" }, { FourCC("AVdn"), "Avid DNxHD" },
	{ FourCC("mp4a"), "MPEG-4 Audio (see esds)" }, { FourCC("ac-3"), "Dolby Digital (AC-3)" }, { FourCC("ec-3"), "Dolby Digital Plus (E-AC-3)" },
	{ FourCC("ac-4"), "Dolby AC-4" }, { FourCC("Opus"), "Opus" }, { FourCC("fLaC"), "FLAC" }, { FourCC("alac"), "Apple Lossless" },
	{ FourCC("lpcm"), "Linear PCM" }, { FourCC("sowt"), "PCM 16-bit little endian" }, { FourCC("twos"), "PCM 16-bit big endian" },
	{ FourCC("ipcm"), "Integer PCM" }, { FourCC("fpcm"), "Float PCM" }, { FourCC("in24"), "PCM 24-bit" }, { FourCC("in32"), "PCM 32-bit" },
	{ FourCC("fl32"), "PCM float 32-bit" }, { FourCC("fl64"), "PCM float 64-bit" }, { FourCC(".mp3"), "MP3" }, { FourCC("samr"), "AMR-NB" },
	{ FourCC("sawb"), "AMR-WB" }, { FourCC("ulaw"), "u-Law" }, { FourCC("alaw"), "A-Law" }, { FourCC("ima4"), "IMA ADPCM" },
	{ FourCC("enca"), "encrypted audio (see sinf)" }, { FourCC("mha1"), "MPEG-H 3D Audio" }, { FourCC("mhm1"), "MPEG-H 3D Audio (MHAS)" },
	{ FourCC("dtsc"), "DTS" }, { FourCC("dtsh"), "DTS-HD" }, { FourCC("dtsl"), "DTS-HD Master Audio" }, { FourCC("dtsx"), "DTS:X" },
	{ FourCC("tmcd"), "Timecode" }, { FourCC("tx3g"), "3GPP Timed Text" }, { FourCC("wvtt"), "WebVTT" }, { FourCC("stpp"), "TTML (XML subtitles)" },
	{ FourCC("c608"), "CEA-608 Closed Captions" }, { FourCC("c708"), "CEA-708 Closed Captions" }, { FourCC("mett"), "Text Metadata" },
	{ FourCC("mebx"), "Boxed Metadata" }, { FourCC("rtp "), "RTP Hint" }, { FourCC("mp4s"), "MPEG-4 Systems" },
	{ FourCC("evc1"), "MPEG-5 EVC" }, { FourCC("uncv"), "Uncompressed Video (ISO 23001-17)" }, { FourCC("mlpa"), "Dolby TrueHD (MLP)" },
	{ FourCC("iamf"), "Immersive Audio (IAMF)" }, { FourCC("dtsy"), "DTS-UHD" }, { FourCC("dtse"), "DTS Express" }, { FourCC("mha2"), "MPEG-H 3D Audio (multi-stream)" },
	{ FourCC("mhm2"), "MPEG-H 3D Audio (MHAS, multi-stream)" }, { FourCC("gpmd"), "GoPro Metadata (GPMF)" }, { FourCC("camm"), "Camera Motion Metadata" },
	{ FourCC("text"), "QuickTime Text" },
};

const char* IsoSampleEntryName( FOURCC fcc )
{
	return FindFourCC( s_aIsoSampleEntry, fcc, false );
}

// -------------------------------------------------------------------------------------------------------------------------
// WAVE format tags (merged from CRIFFParser::GetAudioFormat, the AVIParser audio tag table, the ASF WAVEFORMATEX DDEFV and
// the small tables of the MKV and MOV parsers)

struct TAGNAME { WORD nTag; const char* sName; };
static constexpr TAGNAME s_aWaveFormatTag[] = {
	{ 0x0001, "PCM" }, { 0x0002, "MS ADPCM" }, { 0x0003, "IEEE Float" }, { 0x0004, "Compaq VSELP" }, { 0x0005, "IBM CVSD" },
	{ 0x0006, "A-Law" }, { 0x0007, "mu-Law" }, { 0x0008, "DTS (Microsoft)" }, { 0x0009, "DRM" }, { 0x000A, "Windows Media Audio Voice 9" },
	{ 0x000B, "Windows Media Audio Voice 10" }, { 0x0010, "OKI ADPCM" }, { 0x0011, "IMA ADPCM" }, { 0x0012, "Videologic MediaSpace ADPCM" },
	{ 0x0013, "Sierra ADPCM" }, { 0x0014, "G.723 ADPCM" }, { 0x0015, "DSP Solutions DigiSTD" }, { 0x0016, "DSP Solutions DigiFIX" },
	{ 0x0017, "Dialogic OKI ADPCM" }, { 0x0018, "MediaVision ADPCM" }, { 0x0019, "HP CU codec" }, { 0x0020, "Yamaha ADPCM" },
	{ 0x0021, "Speech Compression SONARC" }, { 0x0022, "DSP Group TrueSpeech" }, { 0x0023, "Echo Speech EchoSC1" }, { 0x0024, "Audiofile AF36" },
	{ 0x0025, "APTX" }, { 0x0026, "Audiofile AF10" }, { 0x0027, "Prosody 1612" }, { 0x0028, "LRC" }, { 0x0030, "Dolby AC-2" },
	{ 0x0031, "GSM 6.10" }, { 0x0032, "MSN Audio" }, { 0x0033, "Antex ADPCME" }, { 0x0034, "Control Resources VQLPC" }, { 0x0035, "DSP Solutions DigiREAL" },
	{ 0x0036, "DSP Solutions DigiADPCM" }, { 0x0037, "Control Resources CR10" }, { 0x0038, "Natural MicroSystems VBXADPCM" }, { 0x0039, "Roland RDAC" },
	{ 0x003A, "Echo Speech EchoSC3" }, { 0x003B, "Rockwell ADPCM" }, { 0x003C, "Rockwell DigiTalk" }, { 0x003D, "Xebec" },
	{ 0x0040, "G.721 ADPCM" }, { 0x0041, "G.728 CELP" }, { 0x0042, "MS G.723" }, { 0x0045, "G.726 ADPCM" }, { 0x0050, "MPEG-1 Layer 1/2" },
	{ 0x0052, "RT24" }, { 0x0053, "PAC" }, { 0x0055, "MPEG Layer 3 (MP3)" }, { 0x0059, "Lucent G.723" }, { 0x0060, "Cirrus Logic" },
	{ 0x0061, "ESS ESPCM" }, { 0x0062, "Voxware file-mode codec" }, { 0x0063, "Canopus Atrac" }, { 0x0064, "G.726 ADPCM (APICOM)" },
	{ 0x0065, "G.722 ADPCM" }, { 0x0066, "DSAT" }, { 0x0067, "DSAT Display" }, { 0x0069, "Voxware Byte Aligned" }, { 0x0070, "Voxware AC8" },
	{ 0x0071, "Voxware AC10" }, { 0x0072, "Voxware AC16" }, { 0x0073, "Voxware AC20" }, { 0x0074, "Voxware MetaVoice" },
	{ 0x0075, "Voxware RT29" }, { 0x0076, "Voxware RT29HW" }, { 0x0077, "Voxware VR12" }, { 0x0078, "Voxware VR18" }, { 0x0079, "Voxware TQ40" },
	{ 0x0080, "Softsound" }, { 0x0081, "Voxware TQ60" }, { 0x0082, "MS RT24" }, { 0x0083, "G.729A" }, { 0x0084, "MVI MV12" },
	{ 0x0085, "DF G.726" }, { 0x0086, "DF GSM610" }, { 0x0088, "ISIAudio" }, { 0x0089, "Onlive" }, { 0x0091, "SBC24" },
	{ 0x0092, "Dolby AC-3 SPDIF" }, { 0x0093, "MediaSonic G.723" }, { 0x0094, "Aculab Prosody 8KBPS" }, { 0x0097, "ZyXEL ADPCM" },
	{ 0x0098, "Philips LPCBB" }, { 0x0099, "Packed" }, { 0x00A0, "Malden PhonyTalk" }, { 0x00FF, "AAC" }, { 0x0100, "Rhetorex ADPCM" },
	{ 0x0101, "IBM mu-Law" }, { 0x0102, "IBM A-Law" }, { 0x0103, "IBM ADPCM" }, { 0x0111, "Vivo G.723" }, { 0x0112, "Vivo Siren" },
	{ 0x0123, "DEC G.723" }, { 0x0125, "Sanyo LD ADPCM" }, { 0x0130, "Sipro Lab ACELP.net" }, { 0x0131, "Sipro Lab ACELP 4800" },
	{ 0x0132, "Sipro Lab ACELP 8V3" }, { 0x0133, "Sipro Lab G.729" }, { 0x0134, "Sipro Lab G.729A" }, { 0x0135, "Sipro Lab Kelvin" },
	{ 0x0140, "G.726 ADPCM (Dictaphone)" }, { 0x0150, "Qualcomm PureVoice" }, { 0x0151, "Qualcomm HalfRate" }, { 0x0155, "Ring Zero TUBGSM" },
	{ 0x0160, "Windows Media Audio v1 (DivX audio)" }, { 0x0161, "Windows Media Audio v2/7/8/9 (Standard)" }, { 0x0162, "Windows Media Audio Professional (9/10)" },
	{ 0x0163, "Windows Media Audio Lossless" }, { 0x0164, "Windows Media Audio over S/PDIF" }, { 0x0170, "Unisys NAP ADPCM" },
	{ 0x0171, "Unisys NAP uLaw" }, { 0x0172, "Unisys NAP ALaw" }, { 0x0173, "Unisys NAP 16K" }, { 0x0200, "Creative ADPCM" },
	{ 0x0202, "Creative FastSpeech8" }, { 0x0203, "Creative FastSpeech10" }, { 0x0210, "UHER ADPCM" }, { 0x0220, "Quarterdeck" },
	{ 0x0230, "I-Link VC" }, { 0x0240, "Aureal RAW Sport" }, { 0x0250, "Interactive Products HSX" }, { 0x0251, "Interactive Products RPELP" },
	{ 0x0260, "Consistent CS2" }, { 0x0270, "Sony SCX (ATRAC3)" }, { 0x0271, "Sony SCY" }, { 0x0272, "Sony ATRAC3" }, { 0x0273, "Sony SPC" },
	{ 0x0300, "Fujitsu FM TOWNS SND" }, { 0x0400, "Brooktree Digital" }, { 0x0401, "Intel Music Coder (IMC)" }, { 0x0402, "Ligos Indeo Audio" },
	{ 0x0450, "QDesign Music" }, { 0x0680, "AT&T VME VMPCM" }, { 0x0681, "AT&T TCP" }, { 0x0700, "YMPEG Alpha" }, { 0x08AE, "ClearJump LiteWave" },
	{ 0x1000, "Olivetti GSM" }, { 0x1001, "Olivetti ADPCM" }, { 0x1002, "Olivetti CELP" }, { 0x1003, "Olivetti SBC" }, { 0x1004, "Olivetti OPR" },
	{ 0x1100, "Lernout & Hauspie" }, { 0x1101, "Lernout & Hauspie CELP" }, { 0x1102, "Lernout & Hauspie SBC8" }, { 0x1103, "Lernout & Hauspie SBC12" },
	{ 0x1104, "Lernout & Hauspie SBC16" }, { 0x1400, "Norris" }, { 0x1401, "ISIAudio" }, { 0x1500, "Soundspace Musicompress" },
	{ 0x1600, "AAC ADTS" }, { 0x1601, "AAC LATM" }, { 0x1602, "MPEG-4 Audio (LOAS)" }, { 0x1610, "HE-AAC (MPEG_HEAAC)" },
	{ 0x1712, "Voxware RT24 Speech" }, { 0x181C, "Voxware RT24" }, { 0x181E, "Lucent SX8300P" }, { 0x1C07, "Lucent SX5363S" }, { 0x1C0C, "CUseeMe DigiTalk" },
	{ 0x1FC4, "NCT Soft ALF2CD ACM" }, { 0x2000, "Dolby AC-3" }, { 0x2001, "DTS" }, { 0x2002, "RealAudio 14.4" }, { 0x2003, "RealAudio 28.8" },
	{ 0x2004, "RealAudio G2 Cook" }, { 0x2005, "RealAudio DNET (AC-3)" }, { 0x2006, "RealAudio 10 RAAC" }, { 0x2007, "RealAudio 10 RACP" },
	{ 0x3313, "makeAVIS (AC-3 / passthrough)" }, { 0x4143, "Divio MPEG-4 AAC" }, { 0x4201, "Nokia AMR" }, { 0x4243, "Divio G.726" },
	{ 0x434C, "LEAD Speech" }, { 0x564C, "LEAD Vorbis" }, { 0x5756, "WavPack" }, { 0x674F, "Ogg Vorbis Mode 1" }, { 0x6750, "Ogg Vorbis Mode 2" },
	{ 0x6751, "Ogg Vorbis Mode 3" }, { 0x676F, "Ogg Vorbis Mode 1+" }, { 0x6770, "Ogg Vorbis Mode 2+" }, { 0x6771, "Ogg Vorbis Mode 3+" },
	{ 0x7000, "3COM NBX" }, { 0x706D, "AAC (FAAD)" }, { 0x704F, "Opus" }, { 0x7A21, "GSM-AMR (CBR, no SID)" }, { 0x7A22, "GSM-AMR (VBR, with SID)" },
	{ 0xA100, "Comverse Infosys G.723.1" }, { 0xA101, "Comverse Infosys AVQSBC" }, { 0xA102, "Comverse Infosys SBC" }, { 0xA103, "Symbol G.729A" },
	{ 0xA104, "VoiceAge AMR-WB" }, { 0xA105, "Ingenient G.726" }, { 0xA106, "ISO/MPEG-4 AAC" }, { 0xA107, "Encore G.726" },
	{ 0xA109, "Speex" }, { 0xDFAC, "DirectShow FLAC" }, { 0xF1AC, "FLAC" }, { 0xFFFE, "Extensible" }, { 0xFFFF, "Development" },
};

const char* WaveFormatTagName( DWORD nTag )
{
	for ( const auto& e : s_aWaveFormatTag )
		if ( e.nTag == nTag )
			return e.sName;
	return nullptr;
}

// -------------------------------------------------------------------------------------------------------------------------
// Matroska CodecID (https://www.matroska.org/technical/codec_specs.html)

struct IDNAME { const char* sId; const char* sName; };
static constexpr IDNAME s_aMatroskaCodecId[] = {
	{ "V_UNCOMPRESSED", "uncompressed video" }, { "V_MS/VFW/FOURCC", "Video for Windows (BITMAPINFOHEADER)" }, { "V_MPEG1", "MPEG-1 Video" },
	{ "V_MPEG2", "MPEG-2 Video" }, { "V_MPEG4/ISO/SP", "MPEG-4 Visual Simple Profile" }, { "V_MPEG4/ISO/ASP", "MPEG-4 Visual Advanced Simple Profile" },
	{ "V_MPEG4/ISO/AP", "MPEG-4 Visual Advanced Profile" }, { "V_MPEG4/ISO/AVC", "H.264/AVC" }, { "V_MPEG4/MS/V3", "Microsoft MPEG-4 v3" },
	{ "V_MPEGH/ISO/HEVC", "H.265/HEVC" }, { "V_MPEGI/ISO/VVC", "H.266/VVC" }, { "V_AV1", "AV1" }, { "V_VP8", "VP8" }, { "V_VP9", "VP9" },
	{ "V_THEORA", "Theora" }, { "V_DIRAC", "Dirac" }, { "V_SNOW", "Snow" }, { "V_FFV1", "FFV1" }, { "V_MJPEG", "Motion JPEG" },
	{ "V_PRORES", "Apple ProRes" }, { "V_QUICKTIME", "QuickTime video" }, { "V_REAL/RV10", "RealVideo 1.0" }, { "V_REAL/RV20", "RealVideo G2" },
	{ "V_REAL/RV30", "RealVideo 8" }, { "V_REAL/RV40", "RealVideo 9/10" }, { "V_AVS2", "AVS2" }, { "V_AVS3", "AVS3" },
	{ "A_MPEG/L1", "MPEG Audio Layer 1" }, { "A_MPEG/L2", "MPEG Audio Layer 2" }, { "A_MPEG/L3", "MPEG Audio Layer 3 (MP3)" },
	{ "A_PCM/INT/BIG", "PCM big endian" }, { "A_PCM/INT/LIT", "PCM little endian" }, { "A_PCM/FLOAT/IEEE", "PCM IEEE float" },
	{ "A_MPC", "Musepack SV8" }, { "A_AC3", "Dolby Digital (AC-3)" }, { "A_AC3/BSID9", "Dolby Digital (AC-3, bsid 9)" },
	{ "A_AC3/BSID10", "Dolby Digital (AC-3, bsid 10)" }, { "A_EAC3", "Dolby Digital Plus (E-AC-3)" }, { "A_TRUEHD", "Dolby TrueHD" },
	{ "A_ALAC", "Apple Lossless" }, { "A_DTS", "DTS" }, { "A_DTS/EXPRESS", "DTS Express" }, { "A_DTS/LOSSLESS", "DTS-HD Master Audio" },
	{ "A_VORBIS", "Vorbis" }, { "A_OPUS", "Opus" }, { "A_FLAC", "FLAC" }, { "A_AAC", "AAC" },
	{ "A_AAC/MPEG2/MAIN", "MPEG-2 AAC Main" }, { "A_AAC/MPEG2/LC", "MPEG-2 AAC LC" }, { "A_AAC/MPEG2/LC/SBR", "MPEG-2 HE-AAC" }, { "A_AAC/MPEG2/SSR", "MPEG-2 AAC SSR" },
	{ "A_AAC/MPEG4/MAIN", "MPEG-4 AAC Main" }, { "A_AAC/MPEG4/LC", "MPEG-4 AAC LC" }, { "A_AAC/MPEG4/LC/SBR", "MPEG-4 HE-AAC" }, { "A_AAC/MPEG4/SSR", "MPEG-4 AAC SSR" },
	{ "A_AAC/MPEG4/LTP", "MPEG-4 AAC LTP" }, { "A_REAL/14_4", "RealAudio 14.4" }, { "A_REAL/28_8", "RealAudio 28.8" }, { "A_REAL/COOK", "RealAudio Cook" },
	{ "A_REAL/SIPR", "RealAudio Sipro" }, { "A_REAL/RALF", "RealAudio Lossless" }, { "A_REAL/ATRC", "RealAudio ATRAC3" }, { "A_MS/ACM", "ACM audio (WAVEFORMATEX)" },
	{ "A_QUICKTIME", "QuickTime audio" }, { "A_QUICKTIME/QDMC", "QDesign Music" }, { "A_QUICKTIME/QDM2", "QDesign Music 2" }, { "A_TTA1", "True Audio" },
	{ "A_WAVPACK4", "WavPack" }, { "A_ATRAC/AT1", "ATRAC1" },
	{ "S_TEXT/UTF8", "SubRip text (UTF-8)" }, { "S_TEXT/ASCII", "plain text subtitles (ASCII)" }, { "S_TEXT/SSA", "SubStation Alpha" }, { "S_TEXT/ASS", "Advanced SubStation Alpha" },
	{ "S_SSA", "SubStation Alpha" }, { "S_ASS", "Advanced SubStation Alpha" }, { "S_TEXT/USF", "Universal Subtitle Format" }, { "S_TEXT/WEBVTT", "WebVTT" },
	{ "S_IMAGE/BMP", "bitmap subtitles" }, { "S_DVBSUB", "DVB subtitles" }, { "S_VOBSUB", "DVD VobSub" }, { "S_HDMV/PGS", "Blu-ray PGS subtitles" },
	{ "S_HDMV/TEXTST", "Blu-ray text subtitles" }, { "S_KATE", "Kate" }, { "S_ARIBSUB", "ARIB STD-B24 captions" }, { "B_VOBBTN", "DVD VOB buttons" },
	{ "D_WEBVTT/SUBTITLES", "WebVTT subtitles" }, { "D_WEBVTT/CAPTIONS", "WebVTT captions" }, { "D_WEBVTT/DESCRIPTIONS", "WebVTT descriptions" },
	{ "D_WEBVTT/METADATA", "WebVTT metadata" },
};

const char* MatroskaCodecIdName( std::string_view sCodecId )
{
	for ( const auto& e : s_aMatroskaCodecId )
		if ( sCodecId == e.sId )
			return e.sName;
	return nullptr;
}

// -------------------------------------------------------------------------------------------------------------------------
// MP4 objectTypeIndication (the former ObjectTypeName() of MOVParserBoxes.cpp, extended with the MP4RA list)

const char* Mp4ObjectTypeName( unsigned n )
{
	switch ( n ) {
	case 0x01: return "MPEG-4 Systems";
	case 0x02: return "MPEG-4 Systems v2";
	case 0x03: return "MPEG-4 Interaction Stream";
	case 0x05: return "MPEG-4 AFX";
	case 0x06: return "Font Data Stream";
	case 0x07: return "Synthesized Texture Stream";
	case 0x08: return "Streaming Text Stream";
	case 0x09: return "LASeR Stream";
	case 0x0a: return "Simple Aggregation Format (SAF)";
	case 0x20: return "MPEG-4 Visual";
	case 0x21: return "H.264/AVC";
	case 0x22: return "H.264/AVC Parameter Sets";
	case 0x23: return "H.265/HEVC";
	case 0x40: return "MPEG-4 Audio (AAC)";
	case 0x60: return "MPEG-2 Visual Simple";
	case 0x61: return "MPEG-2 Visual Main";
	case 0x62: return "MPEG-2 Visual SNR";
	case 0x63: return "MPEG-2 Visual Spatial";
	case 0x64: return "MPEG-2 Visual High";
	case 0x65: return "MPEG-2 Visual 4:2:2";
	case 0x66: return "MPEG-2 AAC Main";
	case 0x67: return "MPEG-2 AAC LC";
	case 0x68: return "MPEG-2 AAC SSR";
	case 0x69: return "MPEG-2 Audio (MP3)";
	case 0x6a: return "MPEG-1 Visual";
	case 0x6b: return "MPEG-1 Audio (MP3)";
	case 0x6c: return "JPEG";
	case 0x6d: return "PNG";
	case 0x6e: return "JPEG 2000";
	case 0xa3: return "VC-1";
	case 0xa4: return "Dirac";
	case 0xa5: return "AC-3";
	case 0xa6: return "E-AC-3";
	case 0xa9: return "DTS";
	case 0xaa: return "DTS-HD High Resolution";
	case 0xab: return "DTS-HD Master Audio";
	case 0xac: return "DTS Express";
	case 0xad: return "Opus";
	case 0xb1: return "VP9";
	case 0xdd: return "Vorbis";
	case 0xe1: return "QCELP";
	default: return nullptr;
	}
}

// -------------------------------------------------------------------------------------------------------------------------
// QuickTime languages (Script.h lang... constants, QTFF "Language Code Values")

std::string QuickTimeLanguageName( WORD nLanguage )
{
	static constexpr const char* s_aMac0[] = {
		"English", "French", "German", "Italian", "Dutch", "Swedish", "Spanish", "Danish", "Portuguese", "Norwegian", "Hebrew", "Japanese",
		"Arabic", "Finnish", "Greek", "Icelandic", "Maltese", "Turkish", "Croatian", "Traditional Chinese", "Urdu", "Hindi", "Thai", "Korean",
		"Lithuanian", "Polish", "Hungarian", "Estonian", "Latvian", "Sami", "Faroese", "Farsi", "Russian", "Simplified Chinese", "Flemish",
		"Irish", "Albanian", "Romanian", "Czech", "Slovak", "Slovenian", "Yiddish", "Serbian", "Macedonian", "Bulgarian", "Ukrainian",
		"Belarusian", "Uzbek", "Kazakh", "Azerbaijani (Cyrillic)", "Azerbaijani (Arabic)", "Armenian", "Georgian", "Moldavian", "Kirghiz",
		"Tajik", "Turkmen", "Mongolian", "Mongolian (Cyrillic)", "Pashto", "Kurdish", "Kashmiri", "Sindhi", "Tibetan", "Nepali", "Sanskrit",
		"Marathi", "Bengali", "Assamese", "Gujarati", "Punjabi", "Oriya", "Malayalam", "Kannada", "Tamil", "Telugu", "Sinhalese", "Burmese",
		"Khmer", "Lao", "Vietnamese", "Indonesian", "Tagalog", "Malay (Roman)", "Malay (Arabic)", "Amharic", "Tigrinya", "Oromo", "Somali",
		"Swahili", "Kinyarwanda", "Rundi", "Nyanja", "Malagasy", "Esperanto",
	};
	static constexpr const char* s_aMac128[] = {
		"Welsh", "Basque", "Catalan", "Latin", "Quechua", "Guarani", "Aymara", "Tatar", "Uighur", "Dzongkha", "Javanese",
	};
	if ( nLanguage < std::size( s_aMac0 ) )
		return s_aMac0[nLanguage];
	if ( nLanguage >= 128 && nLanguage - 128u < std::size( s_aMac128 ) )
		return s_aMac128[nLanguage - 128];
	if ( nLanguage == 0x7fff )
		return "unspecified";
	std::string s;
	for ( int i = 2; i >= 0; --i )
		s += static_cast<char>( (nLanguage >> (5 * i) & 0x1f) + 0x60 );
	return nLanguage < 0x400 || nLanguage > 0x7fff || s.find_first_not_of( "abcdefghijklmnopqrstuvwxyz" ) != std::string::npos ? "unknown" : s;
}

} // namespace codec
