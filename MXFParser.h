#pragma once

#include "Parser.h"
#include <array>
#include <memory>
#include "CodecH26x.h"
#include "CodecVideo.h"

// MXF (SMPTE ST 377-1 Material eXchange Format): KLV, partitions, header metadata, index tables, essence
class CMXFParser final : public CParser
{
public:
	explicit CMXFParser(CIOService& ioservice);

	// header partition pack key at the start, or after a run-in of less than 64 KB
	static bool Probe(BYTE buffer[12], const std::string& sFilename);

	using UL = std::array<BYTE, 16>;

protected:
	bool ReadFile(int hti) override;

	// ------------------------------------------------------------------------------------------
	// static local tags (SMPTE ST 377-1 Annex), dynamic items get ids >= 0x10000 (resolved via the primer pack UL)
	enum : DWORD {
		T_InstanceUID = 0x3c0a, T_GenerationUID = 0x0102, T_ObjectClass = 0x0101,
		T_LastModifiedDate = 0x3b02, T_Version = 0x3b05, T_ObjectModelVersion = 0x3b07, T_PrimaryPackage = 0x3b08, T_Identifications = 0x3b06,
		T_ContentStorage = 0x3b03, T_OperationalPattern = 0x3b09, T_EssenceContainers = 0x3b0a, T_DMSchemes = 0x3b0b,
		T_ThisGenerationUID = 0x3c09, T_CompanyName = 0x3c01, T_ProductName = 0x3c02, T_ProductVersion = 0x3c03, T_VersionString = 0x3c04,
		T_ProductUID = 0x3c05, T_ModificationDate = 0x3c06, T_ToolkitVersion = 0x3c07, T_Platform = 0x3c08,
		T_Packages = 0x1901, T_EssenceContainerData = 0x1902,
		T_LinkedPackageUID = 0x2701, T_IndexSID = 0x3f06, T_BodySID = 0x3f07,
		T_PackageUID = 0x4401, T_PackageName = 0x4402, T_Tracks = 0x4403, T_PackageModifiedDate = 0x4404, T_PackageCreationDate = 0x4405,
		T_UserComments = 0x4406, T_Descriptor = 0x4701,
		T_TrackID = 0x4801, T_TrackName = 0x4802, T_Sequence = 0x4803, T_TrackNumber = 0x4804, T_EditRate = 0x4b01, T_Origin = 0x4b02,
		T_EventEditRate = 0x4901, T_EventOrigin = 0x4902,
		T_DataDefinition = 0x0201, T_Duration = 0x0202, T_StructuralComponents = 0x1001,
		T_StartPosition = 0x1201, T_SourcePackageID = 0x1101, T_SourceTrackID = 0x1102,
		T_StartTimecode = 0x1501, T_RoundedTimecodeBase = 0x1502, T_DropFrame = 0x1503,
		T_EventStartPosition = 0x0601, T_EventComment = 0x0602, T_TrackIDs = 0x6101, T_DMFramework = 0x6102,
		T_Choices = 0x0501, T_StillFrame = 0x0502,
		T_Locators = 0x2f01, T_LinkedTrackID = 0x3006, T_SampleRate = 0x3001, T_ContainerDuration = 0x3002, T_EssenceContainer = 0x3004, T_Codec = 0x3005,
		T_SignalStandard = 0x3215, T_FrameLayout = 0x320c, T_StoredWidth = 0x3203, T_StoredHeight = 0x3202, T_StoredF2Offset = 0x3216,
		T_SampledWidth = 0x3205, T_SampledHeight = 0x3204, T_SampledXOffset = 0x3206, T_SampledYOffset = 0x3207,
		T_DisplayHeight = 0x3208, T_DisplayWidth = 0x3209, T_DisplayXOffset = 0x320a, T_DisplayYOffset = 0x320b, T_DisplayF2Offset = 0x3217,
		T_AspectRatio = 0x320e, T_ActiveFormatDescriptor = 0x3218, T_VideoLineMap = 0x320d, T_AlphaTransparency = 0x320f,
		T_TransferCharacteristic = 0x3210, T_ImageAlignmentOffset = 0x3211, T_ImageStartOffset = 0x3213, T_ImageEndOffset = 0x3214,
		T_FieldDominance = 0x3212, T_PictureEssenceCoding = 0x3201, T_CodingEquations = 0x321a, T_ColorPrimaries = 0x3219,
		T_ComponentDepth = 0x3301, T_HorizontalSubsampling = 0x3302, T_VerticalSubsampling = 0x3308, T_ColorSiting = 0x3303,
		T_ReversedByteOrder = 0x330b, T_PaddingBits = 0x3307, T_AlphaSampleDepth = 0x3309, T_BlackRefLevel = 0x3304, T_WhiteRefLevel = 0x3305, T_ColorRange = 0x3306,
		T_ComponentMaxRef = 0x3406, T_ComponentMinRef = 0x3407, T_AlphaMaxRef = 0x3408, T_AlphaMinRef = 0x3409, T_ScanningDirection = 0x3405,
		T_PixelLayout = 0x3401, T_Palette = 0x3403, T_PaletteLayout = 0x3404,
		T_AudioSamplingRate = 0x3d03, T_Locked = 0x3d02, T_AudioRefLevel = 0x3d04, T_ElectroSpatialFormulation = 0x3d05, T_ChannelCount = 0x3d07,
		T_QuantizationBits = 0x3d01, T_DialNorm = 0x3d0c, T_SoundEssenceCoding = 0x3d06,
		T_BlockAlign = 0x3d0a, T_SequenceOffset = 0x3d0b, T_AvgBps = 0x3d09, T_ChannelAssignment = 0x3d32,
		T_Emphasis = 0x3d0d, T_BlockStartOffset = 0x3d0f, T_AuxBitsMode = 0x3d08, T_ChannelStatusMode = 0x3d10, T_FixedChannelStatusData = 0x3d11,
		T_UserDataMode = 0x3d12, T_FixedUserData = 0x3d13,
		T_DataEssenceCoding = 0x3e01, T_SubDescriptorUIDs = 0x3f01, T_URLString = 0x4001, T_LocatorName = 0x4101,
		T_IndexEditRate = 0x3f0b, T_IndexStartPosition = 0x3f0c, T_IndexDuration = 0x3f0d, T_EditUnitByteCount = 0x3f05, T_SliceCount = 0x3f08,
		T_PosTableCount = 0x3f0e, T_DeltaEntryArray = 0x3f09, T_IndexEntryArray = 0x3f0a, T_ExtStartOffset = 0x3f0f, T_VBEByteCount = 0x3f10,
		T_SingleIndexLocation = 0x3f11, T_SingleEssenceLocation = 0x3f12, T_ForwardIndexDirection = 0x3f13,
		// dynamic items
		D_SubDescriptors = 0x10000,
		D_MPEGSingleSequence, D_MPEGConstantBFrames, D_MPEGCodedContentType, D_MPEGLowDelay, D_MPEGClosedGOP, D_MPEGIdenticalGOP,
		D_MPEGMaxGOP, D_MPEGBPictureCount, D_MPEGProfileAndLevel, D_MPEGBitRate,
		D_AVCDecodingDelay, D_AVCProfile, D_AVCProfileConstraint, D_AVCLevel,
		D_MCALabelDictionaryID, D_MCATagSymbol, D_MCATagName, D_GroupOfSoundfieldGroupsLinkID, D_MCALinkID, D_SoundfieldGroupLinkID,
		D_MCAChannelID, D_RFC5646SpokenLanguage,
		D_J2KRsiz, D_J2KXsiz, D_J2KYsiz, D_J2KXOsiz, D_J2KYOsiz, D_J2KXTsiz, D_J2KYTsiz, D_J2KXTOsiz, D_J2KYTOsiz, D_J2KCsiz,
		D_J2KPictureComponentSizing, D_J2KCodingStyleDefault, D_J2KQuantizationDefault,
		D_MasteringDisplayPrimaries, D_MasteringDisplayWhitePoint, D_MasteringDisplayMaxLuminance, D_MasteringDisplayMinLuminance,
	};

	enum class EITEM : BYTE { U8, U16, U32, U64, I8, I16, I32, I64, BOOL, RATIONAL, UL, UUID, UMID, UTF16, ASCII, TIMESTAMP, VERSION,
		STRONGREF, STRONGREFARRAY, WEAKREF, ULBATCH, U32BATCH, I32ARRAY, RGBALAYOUT, J2KCOMPONENTS, PRIMARIES, WHITEPOINT, BYTES };
	struct ITEMDEF { DWORD nId; EITEM eType; const char* sName; };
	struct DYNDEF { BYTE ul[16]; DWORD nId; EITEM eType; const char* sName; }; // UL compared without the version byte 7

	enum class ESET : BYTE { UNKNOWN, PREFACE, IDENTIFICATION, CONTENTSTORAGE, ESSENCECONTAINERDATA, MATERIALPACKAGE, SOURCEPACKAGE,
		TRACK, STATICTRACK, EVENTTRACK, SEQUENCE, SOURCECLIP, TIMECODE, DMSEGMENT, DMSOURCECLIP, FILLER, ESSENCEGROUP,
		FILEDESCRIPTOR, PICTUREDESCRIPTOR, CDCIDESCRIPTOR, RGBADESCRIPTOR, MPEG2VIDEODESCRIPTOR, SOUNDDESCRIPTOR, WAVEDESCRIPTOR,
		AES3DESCRIPTOR, DATADESCRIPTOR, ANCDESCRIPTOR, VBIDESCRIPTOR, MULTIPLEDESCRIPTOR, J2KSUBDESCRIPTOR, AVCSUBDESCRIPTOR,
		MCACHANNEL, MCASOUNDFIELD, MCAGROUP, NETWORKLOCATOR, TEXTLOCATOR, OTHERDESCRIPTOR, DM };
	struct SETDEF { BYTE nKey14; ESET eSet; const char* sName; }; // 06.0e.2b.34.02.53.01.01.0d.01.01.01.01.01.xx.00

	struct PROP { DWORD nId = 0; WORD nTag = 0; WORD nLen = 0; DWORD nOffset = 0; };
	struct SET {
		UL key{};
		QWORD nPos = 0, nSize = 0;
		ESET eSet = ESET::UNKNOWN;
		std::string sName;
		UL uid{};
		bool bUID = false;
		std::vector<BYTE> v;
		std::vector<PROP> vProps;
		DWORD nRefCount = 0; // strong references to this set
	};
	struct METADATA {
		size_t nPartition = 0;
		bool bPrimer = false;
		std::map<WORD, UL> mPrimer;
		std::vector<SET> vSets;
		std::map<UL, size_t> mUID; // InstanceUID -> first set
		QWORD nSkippedSets = 0, nBytes = 0;
		bool bFinished = false;
	};

	// accessors for decoded local set items
	static const PROP* FindProp(const SET& s, DWORD nId);
	static bool GetUInt(const SET& s, DWORD nId, QWORD& n); // 1, 2, 4 or 8 byte unsigned
	static bool GetInt(const SET& s, DWORD nId, __int64& n); // 1, 2, 4 or 8 byte signed
	static bool GetRational(const SET& s, DWORD nId, DWORD& nNum, DWORD& nDen);
	static bool GetUL(const SET& s, DWORD nId, UL& ul);
	static bool GetUMID(const SET& s, DWORD nId, std::array<BYTE, 32>& umid);
	static bool GetString(const SET& s, DWORD nId, std::string& str);
	static void GetRefs(const SET& s, DWORD nId, std::vector<UL>& v); // strong reference (array/batch) or single reference
	static bool IsRefType(EITEM e) { return e == EITEM::STRONGREF || e == EITEM::STRONGREFARRAY; }

	// names and formatting
	static const ITEMDEF* FindItemDef(DWORD nId);
	static const DYNDEF* FindDynDef(const UL& ul);
	static bool ULMatch(const BYTE* a, const BYTE* b, size_t n); // compares n bytes, ignoring the version byte 7
	static std::string ULToString(const BYTE* p);
	static std::string UUIDToString(const BYTE* p);
	static std::string UMIDToString(const BYTE* p);
	static std::string ULCategory(const BYTE* p);
	static std::string ULName(const UL& ul); // known label name or empty
	static std::string ULWithName(const UL& ul);
	static std::string OPName(const BYTE* p);
	static std::string EssenceContainerName(const BYTE* p);
	static std::string CodingName(const BYTE* p);
	static std::string DataDefName(const BYTE* p);
	static int DataDefKind(const UL& ul); // 1 picture, 2 sound, 3 data, 4 timecode, 5 descriptive metadata, 0 unknown
	static std::string KindName(int nKind);
	static std::string Utf16BE(const BYTE* p, size_t n);
	static std::string Ascii(const BYTE* p, size_t n);
	static std::string Timestamp(const BYTE* p);
	static std::string Version(const BYTE* p);
	static std::string Rational(DWORD nNum, DWORD nDen);
	static std::string Hex(const BYTE* p, size_t n, size_t nMax);
	static std::string Hex32(DWORD n);
	static std::string Timecode(__int64 nFrames, DWORD nBase, bool bDrop);
	static std::string ElementName(const BYTE* key);
	static std::string AVCProfileName(DWORD n);
	static std::string RsizName(DWORD n);
	static std::string DNxCIDName(DWORD n);
	static std::string SetTypeName(const UL& key, ESET& e);
	std::string FormatItem(const SET& s, const PROP& p) const;
	std::string FormatValue(DWORD nId, EITEM e, const BYTE* p, DWORD n) const;

	// ------------------------------------------------------------------------------------------
	// file access
	bool ReadAt(QWORD nPos, void* p, DWORD n);
	struct KLV {
		QWORD nPos = 0;
		UL key{};
		QWORD nLen = 0; // declared length
		QWORD nAvail = 0; // length available in the file
		QWORD nValuePos = 0;
		BYTE nLenBytes = 0;
		bool bTruncated = false;
	};
	enum class EKLV { OK, END, NOKEY, BADBER };
	EKLV ReadKLV(QWORD nPos, KLV& k, std::string& sError);
	bool FindKey(QWORD nFrom, QWORD& nFound); // resync: next 06.0e.2b.34
	bool ReadValue(const KLV& k, std::vector<BYTE>& v, QWORD nMax); // value up to nMax bytes

	// partitions
	struct PARTITION {
		QWORD nPos = 0, nPackEnd = 0, nEnd = 0;
		BYTE nKind = 0, nStatus = 0; // 2 header, 3 body, 4 footer, 0x11 generic stream; 1 open incomplete .. 4 closed complete
		bool bValid = false;
		WORD nMajor = 0, nMinor = 0;
		DWORD nKAG = 0, nIndexSID = 0, nBodySID = 0;
		QWORD nThis = 0, nPrev = 0, nFooter = 0, nHeaderBytes = 0, nIndexBytes = 0, nBodyOffset = 0;
		UL op{};
		std::vector<UL> vEC;
		// measured
		QWORD nPrimerPos = 0, nHeaderEnd = 0, nIndexPos = 0, nIndexEnd = 0, nEssencePos = 0;
		QWORD nEssenceKLVs = 0, nFirstValuePos = 0, nFirstValueLen = 0, nIndexSegments = 0;
		DWORD nSegmentIndexSID = 0;
		QWORD nStreamOffset = 0; // actual body offset of this partition's essence
		size_t nMetadata = (size_t)-1;
		int hti = 0;
	};
	enum class EREGION { PACK, METADATA, INDEX, ESSENCE, NONE }; // NONE: after the RIP
	static std::string PartitionName(BYTE nKind, BYTE nStatus);
	void ReadPartitionPack(int hti, const KLV& k);
	void EndRegion(QWORD nPos); // metadata/index region of the current partition ends at nPos
	bool OnKAG(QWORD nPos, const PARTITION& pt) const { return pt.nKAG <= 1 || (nPos - pt.nPos) % pt.nKAG == 0 || (nPos - m_nRunIn) % pt.nKAG == 0; } // relative to the partition or (Avid) to the file
	void EndPartition(QWORD nPos);
	void ReadPrimer(int hti, const KLV& k);
	void ReadRIP(QWORD nFileSize); // silent, before the walk
	void ShowRIP(int hti, const KLV& k);
	void ReadLocalSet(int hti, const KLV& k);
	void ShowSet(int hti, const METADATA& md, const SET& s, bool bProps) const;
	void FinishMetadata(METADATA& md);

	// index tables
	struct INDEXENTRY { QWORD nStreamOffset = 0; signed char nTemporal = 0, nKeyFrame = 0; BYTE nFlags = 0; };
	struct INDEXSEGMENT {
		QWORD nPos = 0;
		size_t nPartition = 0;
		DWORD nIndexSID = 0, nBodySID = 0, nRateNum = 0, nRateDen = 0, nEUBC = 0, nDeltas = 0;
		__int64 nStart = 0, nDuration = 0;
		BYTE nSlices = 0, nPosTables = 0;
		QWORD nEntries = 0;
		bool bEntries = false, bDuplicate = false;
		size_t nFirst = 0, nStored = 0; // entries in m_vIndexEntries
		std::vector<DWORD> vDeltas; // element deltas
	};
	void ReadIndexSegment(int hti, const KLV& k);

	// essence
	struct ESSTRACK {
		DWORD nTrackNumber = 0;
		BYTE nItem = 0, nElement = 0;
		bool bSystem = false, bPrivate = false;
		DWORD nBodySID = 0;
		QWORD nCount = 0, nBytes = 0, nMinSize = (QWORD)-1, nMaxSize = 0, nFirstPos = 0;
		bool bDecoded = false;
		std::string sCodec, sCodecDetail;
		DWORD nWidth = 0, nHeight = 0;
		// MPEG-2
		bool bMPEG2 = false, bAVC = false, bIntraOnly = false;
		DWORD nProfileLevel = 0, nAVCProfile = 0, nAVCLevel = 0, nAVCConstraints = 0, nChroma = 0, nBitRate = 0;
		std::vector<BYTE> vPicTypes; // first frames, 1 I, 2 P, 3 B
		std::shared_ptr<codec::CH26xStream> pH26x; // H.264/AVC (CodecH26x.h): parameter sets, picture types, GOP
		std::shared_ptr<codec::CVideoStream> pVideo; // MPEG-2 video, MPEG-4 Visual (CodecVideo.h): headers, picture types, GOP
		QWORD nSeqHeaders = 0, nClosedGOPs = 0, nGOPs = 0;
		// sound
		bool bSoundChecked = false, bD10Sound = false;
		DWORD nBlockAlign = 0, nAudioNum = 0, nAudioDen = 0, nEditNum = 0, nEditDen = 0, nChannels = 0, nBits = 0;
		QWORD nSamples = 0, nSizeErrors = 0, nCumErrors = 0, nCountErrors = 0;
		std::string sSizeExample, sCumExample;
		std::vector<DWORD> vFirstCounts;
	};
	struct BODYSEGMENT { QWORD nBodyOffset = 0, nFilePos = 0, nLen = 0, nFirstValuePos = 0, nFirstValueLen = 0, nElements = 0; size_t nPartition = 0; };
	struct BODY {
		std::vector<BODYSEGMENT> vSeg;
		std::vector<QWORD> vEUStart; // stream offsets of the content package starts (frame wrapping)
		bool bCapped = false, bFirst = false;
		DWORD nFirstTrack = 0;
		QWORD nElements = 0, nStreamLen = 0;
	};
	struct TRACKREF { DWORD nTrackID = 0; int nKind = 0; DWORD nEditNum = 0, nEditDen = 0; size_t nDescriptor = (size_t)-1; size_t nPackage = (size_t)-1; __int64 nDuration = -1; };
	void ReadEssence(int hti, const KLV& k, bool bTrace);
	void DecodeFirstFrame(int hti, ESSTRACK& t, const KLV& k);
	void ScanPictureType(ESSTRACK& t, const KLV& k, bool bFirst);
	void CheckSoundElement(ESSTRACK& t, const KLV& k);
	void DecodeMPEG2(int hti, ESSTRACK& t, const BYTE* p, DWORD n) const;
	void DecodeAVC(int hti, ESSTRACK& t, const BYTE* p, DWORD n) const;
	void DecodeDNx(int hti, ESSTRACK& t, const BYTE* p, DWORD n) const;
	void DecodeProRes(int hti, ESSTRACK& t, const BYTE* p, DWORD n) const;
	void DecodeJ2K(int hti, ESSTRACK& t, const BYTE* p, DWORD n) const;
	void DecodeDV(int hti, ESSTRACK& t, const BYTE* p, DWORD n) const;
	static int MPEG2PictureType(const BYTE* p, DWORD n, bool* pSeq, bool* pGOP, bool* pClosed);
	void BuildTrackMap(const METADATA& md);
	const SET* Descriptor(const METADATA& md, DWORD nTrackNumber) const;

	// analysis after the walk
	QWORD NextPartitionPos(QWORD nFrom) const; // fast mode: next partition pack (RIP, FooterPartition) or the RIP
	size_t ChooseMetadata() const;
	void AnalyseMetadata(int hti, const METADATA& md);
	void ShowTree(int hti, const METADATA& md, size_t nSet, DWORD nDepth, std::vector<size_t>& vPath, std::vector<bool>& vShown, DWORD& nNodes);
	static void Reachable(const METADATA& md, size_t nStart, std::vector<bool>& vReached); // strong refs plus UUID-shaped unknown items (Avid/AAF dictionaries)
	std::string SetSummary(const METADATA& md, const SET& s) const;
	std::string PackageName(const METADATA& md, const BYTE* umid) const;
	void CheckPartitions(int hti) const;
	void CheckIndex(int hti);
	void ShowEssence(int hti);
	void Summary();

	// alerts with flood control
	enum EISSUE { I_RESYNC, I_BER, I_LOCALITEM, I_TAGPRIMER, I_DANGLING, I_DUPUID, I_KAG, I_NOTRACK, I_SOUND, I_INDEX, I_CIRCULAR, I_OUTSIDE, I_DARK, I_SET, I_COUNT };
	void Issue(int hti, CIOService::EPRIORITY e, EISSUE k, const std::string& s);
	QWORD m_aIssues[I_COUNT] = {};

	// state
	QWORD m_nRunIn = 0;
	std::vector<PARTITION> m_vPartitions;
	std::vector<METADATA> m_vMetadata;
	std::vector<INDEXSEGMENT> m_vSegments;
	std::vector<INDEXENTRY> m_vIndexEntries;
	bool m_bIndexCapped = false;
	std::map<DWORD, ESSTRACK> m_mEssence;
	std::map<DWORD, BODY> m_mBody;
	std::map<DWORD, TRACKREF> m_mTrackMap; // essence track number -> file package track
	std::map<std::array<BYTE, 32>, size_t> m_mPackages; // PackageUID -> set of m_pPackagesMD
	const METADATA* m_pPackagesMD = nullptr;
	size_t m_nTrackMapMetadata = (size_t)-1;
	EREGION m_eRegion = EREGION::PACK;
	struct RIPENTRY { DWORD nBodySID = 0; QWORD nOffset = 0; };
	std::vector<RIPENTRY> m_vRIP;
	QWORD m_nRIPPos = 0; // 0: no valid RIP
	bool m_bRIPShown = false;
	QWORD m_nFills = 0, m_nFillBytes = 0, m_nKLVs = 0, m_nTraced = 0, m_nSetsShown = 0, m_nDark = 0, m_nEncrypted = 0, m_nSkippedBytes = 0, m_nForeign = 0;
	QWORD m_nTrailing = 0;
	bool m_bTruncated = false, m_bFast = false, m_bStoppedFast = false;
	std::string m_sFlavour, m_sVideo, m_sAudio, m_sDuration, m_sTimecode, m_sOP, m_sCompany;
	bool m_bOPAtom = false;
	int m_htiFile = 0;

	std::vector<BYTE> m_vWin;
	QWORD m_nWinPos = 0;
	DWORD m_nWinLen = 0;
	DWORD m_nWinLoad = 256 * 1024;

public:
	static constexpr DWORD m_nWindowSize = 256 * 1024;
	static constexpr DWORD m_nEssenceWindow = 8 * 1024;
	static constexpr QWORD m_nMaxSetSize = 16 * 1024 * 1024; // larger local sets are not decoded
	static constexpr QWORD m_nMaxIndexSize = 64 * 1024 * 1024; // larger index segments are not decoded
	static constexpr size_t m_nMaxSets = 100000; // per header metadata
	static constexpr size_t m_nMaxIndexEntries = 2000000;
	static constexpr size_t m_nMaxEUStarts = 4000000;
	static constexpr DWORD m_nMaxSetsShown = 1000;
	static constexpr DWORD m_nMaxTreeDepth = 32;
	static constexpr DWORD m_nMaxTreeNodes = 5000;
	static constexpr DWORD m_nMaxResync = 16 * 1024 * 1024;
	static constexpr DWORD m_nMaxExamples = 5;
	static constexpr DWORD m_nMaxPicTypes = 60; // MPEG-2 frames scanned for the GOP structure
	static constexpr DWORD m_nMaxFirstFrame = 1024 * 1024;
	static constexpr DWORD m_nMaxH26xFrames = 2000; // H.264 frames scanned for the picture types and the GOP structure
	static constexpr DWORD m_nMaxRunIn = 65535;
};
