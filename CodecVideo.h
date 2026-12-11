#pragma once

// =========================================================================================================================
// Shared codec module, part 4: video codecs besides H.26x (stage 3 of the codec module, see CodecCommon.h)
//
// Files
//   CodecVideo.h/.cpp      this file: codec identification (VFW FourCC, ISO sample entry, Matroska CodecID, MP4
//                          ObjectTypeIndication), the common stream interface CVideoStream with the frame statistics
//                          shared by all codecs (frame types, key frame interval, sizes, container key frame flag
//                          comparison), the H.26x adapter (CodecH26x.h) and helpers for partially read samples
//   CodecAV1.h/.cpp        AV1: av1C, OBUs (sequence header, frame header incl. tile info, metadata), temporal units
//   CodecVPx.h/.cpp        VP8/VP9: vpcC, VP8 frame tag/key frame header, VP9 uncompressed header, superframes
//   CodecMpegVideo.h/.cpp  MPEG-1/2 video, MPEG-4 Part 2 (Visual), H.263/Sorenson Spark, MS-MPEG-4 v1-v3, WMV7/WMV8
//   CodecVC1.h/.cpp        VC-1 (SMPTE 421M): STRUCT_C, Advanced sequence/entry point header, frame layer
//
// Usage (all containers)
//   std::unique_ptr<codec::CVideoStream> p = codec::CreateVideoStream( codec::VideoFromIsoEntry( fcc ) );
//   if ( p ) { p->Config( codecPrivate, &out ); per sample p->Frame( data, bKey ); at the end p->Summary( out ); }
//   Byte streams (MPEG-PS/TS, raw files): p->Stream( piece ) for consecutive pieces, p->StreamEnd(), p->Summary( out ).
// =========================================================================================================================

#include "CodecCommon.h"
#include <memory>
#include <string_view>

namespace codec {

enum class EVideo : BYTE {
	Unknown,
	Avc, Hevc, Vvc,                          // CodecH26x.h
	Av1,                                     // CodecAV1.h
	Vp8, Vp9,                                // CodecVPx.h
	Mpeg1, Mpeg2,                            // CodecMpegVideo.h
	Mpeg4,                                   // MPEG-4 Part 2 (Visual): Simple, Advanced Simple, DivX 4/5, Xvid, ...
	H263, Sorenson,                          // H.263 (incl. H.263+), Sorenson Spark (FLV codec 2)
	MsMpeg4v1, MsMpeg4v2, MsMpeg4v3,         // Microsoft MPEG-4 v1/v2/v3 (DivX 3)
	Wmv1, Wmv2,                              // Windows Media Video 7/8
	Vc1,                                     // VC-1 Simple/Main (WMV3, STRUCT_C)
	Vc1Adv,                                  // VC-1 Advanced (WVC1, WMVA)
	ProRes,                                  // CodecProVideo.h: Apple ProRes (RDD 36)
	Vc3,                                     // VC-3: Avid DNxHD/DNxHR (ST 2019-1)
};

const char* VideoName( EVideo e );                       // "AV1", "MPEG-2 Video", "VC-1 Advanced", ...
EVideo VideoFromVfwFourCC( FOURCC fcc );                   // BITMAPINFOHEADER biCompression, AVI/ASF/MKV V_MS/VFW/FOURCC
EVideo VideoFromIsoEntry( FOURCC fcc );                    // ISO base media sample entry (stsd), Enhanced FLV FourCC
EVideo VideoFromMatroska( std::string_view sCodecId );     // Matroska/WebM CodecID ("V_AV1", "V_MPEG4/ISO/ASP", ...)
EVideo VideoFromMp4ObjectType( unsigned nObjectType );     // esds DecoderConfigDescriptor objectTypeIndication
bool IsH26x( EVideo e );

// AFD (active format description) code names, ETSI TS 101 154 / SMPTE ST 2016-1 (CodecH26x.cpp)
const char* AfdName( unsigned n );

// -------------------------------------------------------------------------------------------------------------------------
// values the containers need for their plausibility checks (the text goes into the CCodecOutput)

struct VideoInfo {
	bool bHeader = false;                   // sequence header / VOL / STRUCT_C / key frame header decoded
	unsigned nWidth = 0, nHeight = 0;       // coded or maximum frame size, 0 = unknown
	unsigned nDisplayWidth = 0, nDisplayHeight = 0; // render/display size if signalled
	unsigned nSarW = 0, nSarH = 0;          // sample aspect ratio, 0 = not signalled
	unsigned nDarW = 0, nDarH = 0;          // display aspect ratio (MPEG-2 aspect_ratio_information), 0 = not signalled
	QWORD nFpsNum = 0, nFpsDen = 0;         // frame rate from the bitstream, nFpsDen 0 = unknown
	bool bFixedFrameRate = false;           // the bitstream signals a constant frame rate (AVC fixed_frame_rate_flag)
	QWORD nBitrate = 0;                     // bit/s from the bitstream (MPEG-1/2 bit_rate, VC-1 HRD), 0 = unknown
	unsigned nProfileLevel = 0;             // MPEG-2 profile_and_level_indication (sequence extension), 0 = none (MPEG-1)
	unsigned nBitDepth = 8;
	unsigned nChroma = 1;                   // 0 = 4:0:0, 1 = 4:2:0, 2 = 4:2:2, 3 = 4:4:4
	bool bInterlaced = false;
	bool bColour = false;                   // colour description present
	unsigned nPrimaries = 2, nTransfer = 2, nMatrix = 2;
	bool bFullRange = false;
	bool bPackedFlag = false;               // MPEG-4 Part 2: DivX user data signals a packed bitstream ('p')
	std::string sProfile;                      // "Main@Main", "Advanced Simple@L5", "Main 4.0", "Advanced@L3", "profile 0"
	std::string sEncoder;                      // encoder string from user data ("DivX 5.0.3 build 1393", "Xvid build 50")
	std::string Short() const;                 // "Main@Main, 720x576, 4:2:0, 25 fps"
};

// one container sample (or one access unit of a byte stream)
enum class EFrameType : BYTE { Unknown, I, P, B, S, BI, D, PB, Key, Inter, IntraOnly, Switch, Skipped, NotCoded, ShowExisting, Count };
const char* FrameTypeName( EFrameType e );               // "I", "P", "B", "S (sprite)", "BI", "skipped", ...

struct VideoFrame {
	bool bPicture = false;                  // a picture/frame/VOP header was found
	bool bKey = false;                      // random access point according to the bitstream
	EFrameType eType = EFrameType::Unknown; // type of the first (or only) coded picture in the sample
	unsigned nPictures = 0;                 // picture headers (fields, VOPs, frames of a VP9/AV1 superframe/temporal unit)
	unsigned nCoded = 0;                    // coded pictures (MPEG-4: VOPs with vop_coded 1)
	unsigned nHidden = 0;                   // VP9/AV1: frames with show_frame 0
	unsigned nWidth = 0, nHeight = 0;       // frame size signalled in this sample (key frames), 0 = none
	bool bIncomplete = false;               // the sample was not read completely
	// H.26x: picture order count of the first picture, display order = order of (nPocPeriod, nPoc), see H26xFrame
	bool bPoc = false;
	int nPoc = 0;
	unsigned nPocPeriod = 0;
	unsigned nNalType = 0;                  // H.26x: first VCL NAL unit type
	bool bRef = true, bRasl = false, bRadl = false, bIntra = false; // H.26x: reference picture, RASL/RADL, only intra slices
	unsigned nFields = 0;                   // H.26x: base layer field pictures in the sample
	bool bCra = false, bGdr = false, bRecovery = false; // H.26x: HEVC CRA/BLA or VVC CRA, VVC GDR, recovery point SEI
};

// -------------------------------------------------------------------------------------------------------------------------
// statistics shared by the codecs

struct CVideoStats {
	QWORD nSamples = 0, nPictures = 0, nNoPicture = 0, nMultiPicture = 0, nIncomplete = 0, nHidden = 0;
	QWORD aTypes[(size_t)EFrameType::Count] = {};
	QWORD nKeys = 0, nLastKey = (QWORD)-1, nKeyIntMin = 0, nKeyIntMax = 0, nKeyIntSum = 0, nKeyInts = 0;
	QWORD nSizeMin = 0, nSizeMax = 0, nSizeSum = 0, nSizeKeySum = 0;
	QWORD nBRun = 0, nMaxBRun = 0;
	QWORD nCKey = 0, nCKeyNonKey = 0, nFirstCKeyNonKey = 0, nMissedKey = 0, nFirstMissedKey = 0;
	unsigned nLastW = 0, nLastH = 0, nResChanges = 0;
	std::string sFirstTypes;                   // types of the first frames ("I P B B P ...")
};

// -------------------------------------------------------------------------------------------------------------------------
// common stream interface

class CVideoStream
{
public:
	virtual ~CVideoStream() = default;
	CVideoStream( const CVideoStream& ) = delete;
	CVideoStream& operator=( const CVideoStream& ) = delete;

	EVideo Codec() const { return m_e; }
	void SetContainerKeyName( const std::string& s ) { m_sKeyName = s; } // e.g. "SimpleBlock keyframe flag", used in the summary
	void SetFourCC( FOURCC fcc ) { m_fcc = fcc; }  // sample entry / biCompression, for codecs whose profile is in the FourCC (ProRes)
	// codec private data / decoder configuration (av1C, vpcC, sequence header, VOL, STRUCT_C, BITMAPINFOHEADER extra
	// data, avcC/hvcC/vvcC); pOut: decoded output; false if nothing decodable was found (an alert is in *pOut then)
	virtual bool Config( std::span<const BYTE> rec, CCodecOutput* pOut ) = 0;
	// one container sample; nContainerKey: key frame flag of the container (-1 unknown); pTrace: one level 3 line;
	// nFullSize: size of the whole sample if data holds only its beginning (0: data is complete); tail: the last bytes
	// of the sample if it was read partially (codecs that need the end of a sample use it: VP9 superframe index, length
	// prefixed H.26x NAL units at the end of the access unit, e.g. the Dolby Vision RPU)
	virtual VideoFrame Frame( std::span<const BYTE> data, int nContainerKey = -1, CCodecOutput* pTrace = nullptr, QWORD nFullSize = 0,
		std::span<const BYTE> tail = {} ) = 0;
	// byte stream (MPEG-PS/TS payload, raw elementary stream) in consecutive pieces, the access units are detected from
	// the start codes; codecs without start codes treat every piece as one sample
	virtual void Stream( std::span<const BYTE> data );
	virtual void StreamEnd();
	virtual void Summary( CCodecOutput& out ) const = 0;
	virtual std::string SummaryLine() const = 0;
	virtual const VideoInfo& Info() const { return m_info; }
	virtual QWORD Samples() const { return m_st.nSamples; }
	virtual QWORD Pictures() const { return m_st.nPictures; }
	virtual bool HasHeader() const { return m_info.bHeader; }
protected:
	explicit CVideoStream( EVideo e ) : m_e( e ) {}
	// statistics of one sample, called by the codecs at the end of Frame()
	void Count( const VideoFrame& f, int nContainerKey, QWORD nSize );
	// frame types, sizes, key frame interval, container key frame flag (all codecs)
	void CommonSummary( CCodecOutput& out, const char* sKeyText = "key frames" ) const;
	std::string FramesText() const;            // "250 frames (I 3, P 120, B 127)"
	std::string TraceText( const VideoFrame& f, int nContainerKey ) const; // " - key frame flag set, but ..."
	// byte stream access unit detection: p points to a start code 00 00 01 xx (at least 4 bytes), bPictureSeen: the
	// current access unit contains a picture already
	virtual bool IsAuStart( const BYTE* p, size_t n, bool bPictureSeen ) const { (void)p; (void)n; (void)bPictureSeen; return false; }
	virtual bool IsPictureStart( const BYTE* p, size_t n ) const { (void)p; (void)n; return false; }

	EVideo m_e;
	VideoInfo m_info;
	CVideoStats m_st;
	std::string m_sKeyName = "key frame flag";
	FOURCC m_fcc = 0;
	// Stream() state
	std::vector<BYTE> m_vAu;
	size_t m_nScan = 0;
	bool m_bAuPicture = false, m_bAuTruncated = false;
	QWORD m_nAuSize = 0;
	bool m_bStreamStarted = false;
};

// codec stream for the given codec (nullptr for EVideo::Unknown)
std::unique_ptr<CVideoStream> CreateVideoStream( EVideo e );

// -------------------------------------------------------------------------------------------------------------------------
// helpers for partially read samples

// Builds a sample of length prefixed NAL units (H.264/HEVC/VVC, nLengthSize 1..4) from the beginning (head) and the
// end (tail) of a sample of nFullSize bytes: all NAL units that are completely in head or tail are copied, the NAL
// unit that spans the gap is cut to its part in head (its length field adjusted). Returns false if the NAL unit
// boundaries do not reach the tail (the result is head only then).
bool JoinLengthPrefixed( std::span<const BYTE> head, std::span<const BYTE> tail, QWORD nFullSize, unsigned nLengthSize, std::vector<BYTE>& v );

// recommended read sizes of the containers for the per frame analysis
constexpr DWORD VIDEO_FRAME_FULL = 256 * 1024;  // frames up to this size are read completely
constexpr DWORD VIDEO_FRAME_HEAD = 64 * 1024;   // larger frames: this many bytes from the beginning ...
constexpr DWORD VIDEO_FRAME_TAIL = 16 * 1024;   // ... and this many from the end

} // namespace codec
