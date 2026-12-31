#pragma once

#include "RIFFParser.h"
#include "CodecAudio.h"
#include "CodecVideo.h"

#include <functional>
#include <map>
#include <string>
#include <vector>

class CBoxReader; // MOVParserBoxes.cpp
struct CMOVIsoBoxDesc; // MOVParserBoxes.cpp
std::string FccText( FOURCC fcc ); // MOVParserBoxes.cpp: FOURCC as text, 0xA9 shown as (c)

class CMOVParser final : public CRIFFParser
{
public:
	explicit CMOVParser( CIOService& ioservice );

	static bool Probe( const BYTE buffer[12] );

protected:
	bool ReadFile( int hti) override;
	bool ReadChunk( int hti, QWORD nChunkSize ) override;
	bool ReadAtoms( int hti, DWORD nParentSize, bool (*IsBox)( FOURCC ), const std::function<bool( FOURCC, DWORD )>& Handler, DWORD nTerminator = 0 );
	bool SkipAtom( int hti, const char* sName, FOURCC fcc, DWORD nSize );
	bool SkipUnexpectedAtom( int hti, FOURCC fcc, DWORD nSize, CIOService::EPRIORITY ePriority = CIOService::EPRIORITY::EP_ERROR );
	bool ReadMoovChunk( int hti, DWORD nParentSize );
	bool ReadMdatChunk( int hti, QWORD nParentSize );
	bool ReadTrakChunk( int hti, DWORD nParentSize );
	bool ReadMdiaChunk( int hti, DWORD nParentSize );
	bool ReadMinfChunk( int hti, DWORD nParentSize );
	bool ReadStblChunk( int hti, DWORD nParentSize );
	bool ReadUdtaChunk( int hti, DWORD nParentSize );
	bool ReadGmhdChunk( int hti, DWORD nParentSize );

	bool ReadFtypChunk( int hti, DWORD nChunkSize );
	bool ReadMvhdChunk( int hti, DWORD nChunkSize );
	bool ReadTkhdChunk( int hti, DWORD nChunkSize );
	bool ReadMdhdChunk( int hti, DWORD nChunkSize );
	bool ReadHdlrChunk( int hti, DWORD nChunkSize );
	bool ReadEdtsChunk( int hti, DWORD nChunkSize );
	bool ReadVmhdChunk( int hti, DWORD nChunkSize );
	bool ReadSmhdChunk( int hti, DWORD nChunkSize );
	bool ReadDinfChunk( int hti, DWORD nChunkSize );
	bool ReadIodsChunk( int hti, DWORD nChunkSize );
	bool ReadGminChunk( int hti, DWORD nChunkSize );

	bool ReadMetaChunk(int hti, DWORD nChunkSize);
	bool ReadMetaHdlrChunk(int hti, DWORD nChunkSize);
	bool ReadMetaIlstChunk(int hti, DWORD nChunkSize);

	bool PeekVersion( BYTE& nVersion ) const;
	bool SkipInvalidAtom( int hti, FOURCC fcc, DWORD nSize, DWORD& nParentSize ) const;

	// ---- MOVParserBoxes.cpp: ISO/IEC 14496-12 boxes decoded from memory ----
	// (fragmented MP4, sample tables, sample entries and codec configurations, common encryption, ...)
	static const CMOVIsoBoxDesc* FindIsoBox( FOURCC fcc );
	static bool IsIsoBox( FOURCC fcc ); // handled by ReadIsoBox() when found in one of the QuickTime atom loops
	bool ReadIsoBox( int hti, FOURCC fcc, QWORD nBoxPos, DWORD nHeaderSize, DWORD nPayloadSize );
	bool ReadIlstItem( int hti, FOURCC fcc, DWORD nPayloadSize );
	void DecodeBox( int hti, FOURCC fcc, QWORD nBoxPos, DWORD nHeaderSize, CBoxReader& r );
	void DecodeChildBoxes( int hti, CBoxReader& r );
	void DecodeFullBoxHeader( int hti, CBoxReader& r, BYTE& nVersion, DWORD& nFlags, int nLevel = 3 ) const;
	void DecodeSampleEntry( int hti, FOURCC fcc, CBoxReader& r );
	void DecodeVisualSampleEntry( int hti, CBoxReader& r );
	void DecodeAudioSampleEntry( int hti, CBoxReader& r );
	void DecodeAudioBox( int hti, CBoxReader& r, codec::EAudio e ); // codec configuration box by the shared codec module, stored for the sample analysis
	void DecodeDescriptors( int hti, CBoxReader& r, BYTE nObjectType );
	void DecodeAudioSpecificConfig( int hti, CBoxReader& r );
	void DecodeIlstData( int hti, FOURCC fccItem, CBoxReader& r ) const;
	void HexValue( int hti, int nLevel, const std::string& sName, CBoxReader& r, DWORD nBytes ) const;
	void Value( int hti, int nLevel, const std::string& sName, const std::string& sValue ) const;
	bool ShowEntry( DWORD nIndex ) const;
	void MoreEntries( int hti, DWORD nShown, DWORD nTotal ) const;
	std::string IlstItemName( FOURCC fcc ) const;

	void Box_ftyp( int hti, CBoxReader& r ); // 'styp'
	void Box_sidx( int hti, CBoxReader& r );
	void Box_ssix( int hti, CBoxReader& r );
	void Box_mfhd( int hti, CBoxReader& r );
	void Box_tfhd( int hti, CBoxReader& r );
	void Box_tfdt( int hti, CBoxReader& r );
	void Box_trun( int hti, CBoxReader& r );
	void Box_mehd( int hti, CBoxReader& r );
	void Box_trex( int hti, CBoxReader& r );
	void Box_tfra( int hti, CBoxReader& r );
	void Box_mfro( int hti, CBoxReader& r );
	void Box_emsg( int hti, CBoxReader& r );
	void Box_prft( int hti, CBoxReader& r );
	void Box_uuid( int hti, CBoxReader& r );
	void Box_stsd( int hti, CBoxReader& r );
	void Box_stts( int hti, CBoxReader& r );
	void Box_ctts( int hti, CBoxReader& r );
	void Box_cslg( int hti, CBoxReader& r );
	void Box_stss( int hti, CBoxReader& r ); // also 'stps'
	void Box_stsc( int hti, CBoxReader& r );
	void Box_stsz( int hti, CBoxReader& r );
	void Box_stz2( int hti, CBoxReader& r );
	void Box_stco( int hti, CBoxReader& r );
	void Box_co64( int hti, CBoxReader& r );
	void DecodeChunkOffsets( int hti, CBoxReader& r, bool b64 );
	void Box_stsh( int hti, CBoxReader& r );
	void Box_sdtp( int hti, CBoxReader& r );
	void Box_subs( int hti, CBoxReader& r );
	void Box_sbgp( int hti, CBoxReader& r );
	void Box_sgpd( int hti, CBoxReader& r );
	void Box_saiz( int hti, CBoxReader& r );
	void Box_saio( int hti, CBoxReader& r );
	void Box_senc( int hti, CBoxReader& r );
	void Box_pssh( int hti, CBoxReader& r );
	void Box_tenc( int hti, CBoxReader& r );
	void Box_schm( int hti, CBoxReader& r );
	void Box_frma( int hti, CBoxReader& r );
	void Box_keys( int hti, CBoxReader& r );
	void Box_avcC( int hti, CBoxReader& r );
	void Box_hvcC( int hti, CBoxReader& r );
	void Box_av1C( int hti, CBoxReader& r );
	void Box_vpcC( int hti, CBoxReader& r );
	void Box_esds( int hti, CBoxReader& r );
	void Box_dOps( int hti, CBoxReader& r );
	void Box_dac3( int hti, CBoxReader& r );
	void Box_dec3( int hti, CBoxReader& r );
	void Box_dfLa( int hti, CBoxReader& r );
	void Box_alac( int hti, CBoxReader& r );
	void Box_chan( int hti, CBoxReader& r );
	void Box_colr( int hti, CBoxReader& r );
	void Box_pasp( int hti, CBoxReader& r );
	void Box_btrt( int hti, CBoxReader& r );
	void Box_clap( int hti, CBoxReader& r );
	void Box_fiel( int hti, CBoxReader& r );
	void Box_gama( int hti, CBoxReader& r );
	void Box_mdcv( int hti, CBoxReader& r );
	void Box_clli( int hti, CBoxReader& r );
	void Box_dvcC( int hti, CBoxReader& r );
	void Box_ftab( int hti, CBoxReader& r );
	void Box_text( int hti, CBoxReader& r ); // UTF-8 string boxes ('vttC', 'vlab', 'payl', ...)
	void Box_enda( int hti, CBoxReader& r );
	void Box_srat( int hti, CBoxReader& r );
	void Box_hex( int hti, CBoxReader& r ); // known but not decoded further

	// ---- MOVParserBoxes.cpp: HEIF/AVIF items, further codec configurations, loudness, chapters and location metadata ----
	void Box_pitm( int hti, CBoxReader& r );
	void Box_iinf( int hti, CBoxReader& r );
	void Box_infe( int hti, CBoxReader& r );
	void Box_iloc( int hti, CBoxReader& r );
	void Box_iref( int hti, CBoxReader& r );
	void Box_idat( int hti, CBoxReader& r );
	void Box_ipro( int hti, CBoxReader& r );
	void Box_grpl( int hti, CBoxReader& r );
	void Box_ipco( int hti, CBoxReader& r );
	void Box_ipma( int hti, CBoxReader& r );
	void Box_ispe( int hti, CBoxReader& r );
	void Box_pixi( int hti, CBoxReader& r );
	void Box_irot( int hti, CBoxReader& r );
	void Box_imir( int hti, CBoxReader& r );
	void Box_auxC( int hti, CBoxReader& r );
	void Box_lsel( int hti, CBoxReader& r );
	void Box_a1op( int hti, CBoxReader& r );
	void Box_a1lx( int hti, CBoxReader& r );
	void Box_rloc( int hti, CBoxReader& r );
	void Box_amve( int hti, CBoxReader& r );
	void Box_vvcC( int hti, CBoxReader& r );
	void Box_evcC( int hti, CBoxReader& r );
	void Box_ddts( int hti, CBoxReader& r );
	void Box_dmlp( int hti, CBoxReader& r );
	void Box_mhaC( int hti, CBoxReader& r );
	void Box_iacb( int hti, CBoxReader& r );
	void Box_uncC( int hti, CBoxReader& r );
	void Box_cmpd( int hti, CBoxReader& r );
	void Box_loudness( int hti, CBoxReader& r ); // 'tlou', 'alou'
	void Box_chpl( int hti, CBoxReader& r );
	void Box_tref( int hti, CBoxReader& r );
	void Box_loci( int hti, CBoxReader& r );
	void Box_xyz( int hti, CBoxReader& r ); // QuickTime (c)xyz (ISO 6709 location)
	void Box_yrrc( int hti, CBoxReader& r );
	void Box_albm( int hti, CBoxReader& r );
	void Box_kind( int hti, CBoxReader& r );
	void Box_fullbox( int hti, CBoxReader& r ); // full box without further fields ('sthd')
	void Box_xmp( int hti, CBoxReader& r ); // 'XMP_'
	void Box_pdin( int hti, CBoxReader& r );
	void Box_ccst( int hti, CBoxReader& r );
	void Box_auxi( int hti, CBoxReader& r );
	void Box_tyco( int hti, CBoxReader& r );
	void Box_rref( int hti, CBoxReader& r );
	void Box_crtt( int hti, CBoxReader& r );
	void Box_cclv( int hti, CBoxReader& r );
	void Box_udes( int hti, CBoxReader& r );
	void Box_altt( int hti, CBoxReader& r );
	void Box_iscl( int hti, CBoxReader& r );
	void Box_tols( int hti, CBoxReader& r );
	// QuickTime sound decompression parameters, spatial/spherical video, timecode media information, Smooth Streaming, ...
	void Box_wave( int hti, CBoxReader& r );
	void Box_lhvC( int hti, CBoxReader& r );
	void Box_stri( int hti, CBoxReader& r );
	void Box_hero( int hti, CBoxReader& r );
	void Box_blin( int hti, CBoxReader& r );
	void Box_dadj( int hti, CBoxReader& r );
	void Box_fcctype( int hti, CBoxReader& r ); // full box with a four character code ('prji', 'pkin')
	void Box_hfov( int hti, CBoxReader& r );
	void Box_st3d( int hti, CBoxReader& r );
	void Box_svhd( int hti, CBoxReader& r );
	void Box_prhd( int hti, CBoxReader& r );
	void Box_equi( int hti, CBoxReader& r );
	void Box_cbmp( int hti, CBoxReader& r );
	void Box_taic( int hti, CBoxReader& r );
	void Box_wfex( int hti, CBoxReader& r );
	void Box_dvc1( int hti, CBoxReader& r );
	void Box_elst( int hti, CBoxReader& r );
	void Box_trep( int hti, CBoxReader& r );
	void Box_ID32( int hti, CBoxReader& r );
	void Box_elng( int hti, CBoxReader& r );
	void Box_tcmi( int hti, CBoxReader& r );
	// QuickTime reference movies, compressed movie, clipping, preload settings, ...
	void Box_dref( int hti, CBoxReader& r );
	void Box_rdrf( int hti, CBoxReader& r );
	void Box_rmqu( int hti, CBoxReader& r );
	void Box_rmcs( int hti, CBoxReader& r );
	void Box_rmvc( int hti, CBoxReader& r );
	void Box_rmcd( int hti, CBoxReader& r );
	void Box_rmdr( int hti, CBoxReader& r );
	void Box_rmla( int hti, CBoxReader& r );
	void Box_rmag( int hti, CBoxReader& r );
	void Box_dcom( int hti, CBoxReader& r );
	void Box_cmvd( int hti, CBoxReader& r ); // decompresses and parses the movie
	void Box_crgn( int hti, CBoxReader& r );
	void Box_kmat( int hti, CBoxReader& r );
	void Box_load( int hti, CBoxReader& r );
	void Box_ctab( int hti, CBoxReader& r );
	void Box_tapt( int hti, CBoxReader& r ); // 'clef', 'prof', 'enof'
	void Box_imap( int hti, CBoxReader& r );
	void Box_hmhd( int hti, CBoxReader& r );
	void Box_xml( int hti, CBoxReader& r );
	void Box_bxml( int hti, CBoxReader& r );
	void Box_ptv( int hti, CBoxReader& r );
	void DataReference( int hti, FOURCC fccType, DWORD nFlags, CBoxReader& r ) const;
	std::string ImageFileKind() const;
	void XmlText( int hti, const std::string& sName, const BYTE* p, DWORD n ) const;
	void DecodeExif( int hti, const BYTE* p, DWORD n ) const;
	void DecodeGpmf( int hti, CBoxReader& r, int nDepth, DWORD& nNodes ) const;
	void DecodeCamm( int hti, const BYTE* p, DWORD n ) const;
	void DecodeItemData( int hti, DWORD nItemID, FOURCC fccType, const BYTE* p, DWORD n, DWORD nTotal ) const;

	static bool IsUdtaIsoBox( FOURCC fcc ); // 'udta' children handled by ReadIsoBox()
	void PeekAtom( FOURCC fcc, DWORD nSize ); // remember values of a QuickTime atom dumped by the DDEF readers
	bool PeekFile( QWORD nPos, BYTE* p, DWORD n ) const; // random access read, the read position is restored
	void BeginTrack();
	void EndTrack() { m_nCurTrack = (size_t)-1; }
	void HeifBegin();
	void HeifFinish( int hti );
	void FinishFile( int hti ); // chapters, timed metadata, consistency checks
	void FinishChapters( int hti ) const;
	void FinishTimedMetadata( int hti ) const;
	void FinishVideoSamples( int hti ) const; // per sample analysis of the video tracks by the shared codec module
	void FinishAudioSamples( int hti ) const; // per sample analysis of the audio tracks by the shared codec module
	void StoreVideoConfig( std::span<const BYTE> s ); // decoder configuration of the first sample entry of the current track
	void FinishConsistency( int hti ) const;
	void RepairHint( int hti ) const; // what is wrong with a damaged file and whether rewriting it helps
	void RecordTopBox( QWORD nPos, DWORD nHeaderSize, QWORD nSize, FOURCC fcc );
	FOURCC m_fccBox = 0; // type of the box decoded by the current Box_xxx() decoder

	// per track values for the summaries and consistency checks (tables capped)
	struct MOVTrack {
		struct Stsc { DWORD nFirstChunk; DWORD nSamplesPerChunk; DWORD nDescription; };
		DWORD nTrackID = 0;
		FOURCC fccHandler = 0;
		FOURCC fccFormat = 0; // first sample entry
		bool bTkhd = false; QWORD nTkhdDuration = 0;
		bool bMdhd = false; DWORD nTimescale = 0; QWORD nMdhdDuration = 0;
		bool bElst = false; DWORD nElstFlags = 0; QWORD nElstDuration = 0; std::vector<__int64> vElstMediaTime;
		bool bSelfContained = true; // 'dref' self reference
		bool bStts = false; QWORD nSttsSamples = 0; QWORD nSttsDuration = 0; DWORD nSttsMaxDelta = 0; std::vector<std::pair<DWORD, DWORD>> vStts;
		bool bCtts = false; QWORD nCttsSamples = 0; __int64 nCttsMaxOffset = 0;
		std::vector<std::pair<DWORD, long long>> vCtts; // (sample count, offset), offsets signed (version 1, version 0 is often written signed)
		bool bCslg = false; long long aCslg[5] = {}; // CompositionToDTSShift, Least/GreatestDecodeToDisplayDelta, CompositionStart/EndTime
		bool bStss = false; DWORD nStssCount = 0; std::vector<DWORD> vStss;
		bool bSdtp = false; DWORD nSdtpCount = 0; std::vector<BYTE> vSdtp; // one byte per sample: is_leading, sample_depends_on, sample_is_depended_on, has_redundancy
		struct SampleGroup { FOURCC fcc = 0; std::vector<int> vValues; std::vector<std::pair<DWORD, DWORD>> vMap; }; // values: 'roll' distance, 'rap ' byte, 'sync' NAL unit type; map: (sample count, group description index)
		std::vector<SampleGroup> vGroups; // 'sgpd'/'sbgp' of the sample table: 'roll', 'rap ', 'sync'
		bool bStsz = false; DWORD nStszCount = 0; DWORD nStszConstant = 0; QWORD nStszTotal = 0; std::vector<DWORD> vStsz;
		bool bStsc = false; std::vector<Stsc> vStsc;
		bool bStco = false; DWORD nChunkCount = 0; std::vector<QWORD> vChunks;
		bool bCapped = false; // a table was too big to be stored completely
		DWORD nBtrtAvg = 0; DWORD nBtrtMax = 0; DWORD nEsdsAvg = 0; DWORD nEsdsMax = 0;
		std::vector<DWORD> vChapterRefs; // 'tref' 'chap'
		std::vector<BYTE> vVideoConfig; // avcC/hvcC/vvcC/av1C/vpcC/esds DecoderSpecificInfo/dvc1 (without its 7 byte header)
		BYTE nObjectType = 0; // esds objectTypeIndication
		std::vector<BYTE> vAudioConfig; // esds DecoderSpecificInfo/dOps/dac3/dec3/dmlp/ddts/dfLa (without the FullBox header)/alac of the first sample entry
		DWORD nEntryChannels = 0, nEntryRate = 0; // first audio sample entry
		struct FragSample { QWORD nOffset; DWORD nSize; bool bKey; QWORD nDts; long long nCto; BYTE nDep; }; // nDts: decoding time (tfdt + durations), nCto: composition offset, nDep: sample flags in the 'sdtp' layout
		std::vector<FragSample> vFragSamples; // first samples of the track fragments ('trun')
		QWORD nFragSamples = 0;
		QWORD nFragDts = 0; bool bFragCto = false; // decoding time of the next fragment sample, a 'trun' has composition offsets
	};
	// H.26x video track: composition times against the picture order count, edit list against the reorder delay, 'cslg'
	struct SampleTime {
		DWORD nSample; QWORD nDts; long long nCto; bool bPoc; int nPoc; unsigned nPocPeriod;
		bool bPicture, bKey, bCra, bIntra, bRef, bRasl, bRadl, bRecovery, bGdr; unsigned nNalType; // bitstream (H.26x)
		bool bSync; bool bDep; BYTE nDep; // container: sync sample, 'sdtp'/'trun' sample flags
	};
	void CheckSampleFlags( int hti, const MOVTrack& t, const std::vector<SampleTime>& v, bool bStbl, codec::EVideo e ) const;
	void CheckFrameRate( int hti, const MOVTrack& t, const std::vector<SampleTime>& v, bool bStbl, const codec::VideoInfo& info ) const;
	void CheckCompositionTimes( int hti, const MOVTrack& t, const std::vector<SampleTime>& v, bool bStbl ) const;
	struct SampleLoc { QWORD nOffset; DWORD nSize; };
	MOVTrack* CurTrack() { return m_nCurTrack < m_vTracks.size() ? &m_vTracks[m_nCurTrack] : nullptr; }
	const MOVTrack* FindTrack( DWORD nTrackID ) const;
	static bool ResolveSamples( const MOVTrack& t, DWORD nMax, std::vector<SampleLoc>& v );
	static bool StscSampleCount( const MOVTrack& t, QWORD& nSamples ); // false if 'stsc' is not ascending
	std::vector<MOVTrack> m_vTracks;
	size_t m_nCurTrack = (size_t)-1;
	DWORD m_nMovieTimescale = 0;
	bool m_bTruncated = false; // top level atom exceeds the file
	struct CutBox { FOURCC fcc = 0; QWORD nPos = 0, nSize = 0, nPresent = 0; } m_CutBox; // that atom: size in its header, bytes up to the end of the file
	bool m_bTopLevelBox = false; // ReadIsoBox() called from ReadChunk()
	bool m_bFragmented = false; // 'mvex' or 'moof' seen
	struct FileRange { QWORD nPos; QWORD nSize; FOURCC fcc; };
	std::vector<FileRange> m_vMdat; // payloads
	std::vector<FileRange> m_vTopBoxes;
	QWORD m_nCurMoofPos = 0;
	std::vector<std::pair<DWORD, QWORD>> m_vMfhd; // sequence number, moof position
	struct FragTraf { DWORD nTrackID = 0; bool bTfdt = false; QWORD nTfdt = 0; QWORD nDuration = 0; DWORD nSamples = 0; bool bDurationUnknown = false; QWORD nMoofPos = 0; };
	std::vector<FragTraf> m_vTrafs;
	size_t m_nCurTraf = (size_t)-1;
	struct SidxRef { QWORD nStart; QWORD nSize; bool bIndex; };
	std::vector<SidxRef> m_vSidx;

	// HEIF items of the current 'meta' box
	struct HeifItem {
		bool bInfe = false; FOURCC fccType = 0; WORD nProtection = 0; bool bHidden = false; std::string sName; std::string sContentType; std::string sEncoding;
		bool bLoc = false; BYTE nMethod = 0; WORD nDataRef = 0; QWORD nBase = 0; DWORD nExtents = 0; QWORD nLength = 0; std::vector<std::pair<QWORD, QWORD>> vExtents;
		std::vector<std::pair<bool, WORD>> vProps; // essential, 1-based property index
	};
	struct HeifProp { FOURCC fcc = 0; DWORD nWidth = 0; DWORD nHeight = 0; int nAngle = -1; int nMirror = -1; std::string sAuxType; FOURCC fccColour = 0; };
	struct HeifRef { FOURCC fcc = 0; DWORD nFrom = 0; DWORD nCount = 0; std::vector<DWORD> vTo; };
	struct HeifState {
		bool bActive = false; bool bPrimary = false; DWORD nPrimary = 0; DWORD nInfe = 0;
		FOURCC fccHandler = 0; // 'hdlr' of the 'meta' box
		std::map<DWORD, HeifItem> mItems; DWORD nItemsDropped = 0;
		std::vector<HeifProp> vProps; bool bIpco = false;
		std::vector<HeifRef> vRefs;
		std::vector<DWORD> vGroups; // entity group IDs from 'grpl', properties may be associated with them
		bool bIdat = false; QWORD nIdatPos = 0; DWORD nIdatSize = 0; std::vector<BYTE> vIdat;
	} m_Heif;
	HeifItem* HeifGetItem( DWORD nID );
	bool HeifReadItem( const HeifItem& item, DWORD nMax, std::vector<BYTE>& v );
	const HeifProp* HeifItemProp( const HeifItem& item, FOURCC fcc ) const;
	size_t m_nCurHeifProp = (size_t)-1;


	bool m_bMP4;
	FOURCC m_fccMajorBrand = 0;
	FOURCC m_fccPrimaryCodec = 0; bool m_bPrimaryGrid = false; // from the first 'meta' with a primary image item, for the summary

	// state for decoding
	FOURCC m_fccHandler = 0; // handler of the current track ('vide', 'soun', ...) for the sample descriptions
	DWORD m_nCurrentTrackID = 0; // from 'tkhd', for 'tenc'
	FOURCC m_fccMovieCompression = 0; // 'dcom' of the compressed movie
	bool m_bCompressedMovie = false; // parsing a decompressed 'moov'
	std::map<DWORD, BYTE> m_mIVSize; // per sample IV size from 'tenc', by track ID
	FOURCC m_fccSampleEntry = 0; // format of the sample description being decoded
	BYTE m_nStsdVersion = 0; // version of the current 'stsd', QuickTime sound descriptions only in version 0
	int m_nDecodeDepth = 0; // nesting of DecodeBox()/DecodeDescriptors(), against stack overflows
	struct TrexDefaults { DWORD nDuration = 0; DWORD nSize = 0; DWORD nFlags = 0; };
	std::map<DWORD, TrexDefaults> m_mTrex; // by track ID
	struct TfhdDefaults { DWORD nTrackID = 0; bool bDuration = false; DWORD nDuration = 0; bool bSize = false; DWORD nSize = 0; bool bIVSize = false; BYTE nIVSize = 0;
		bool bFlags = false; DWORD nFlags = 0; QWORD nBase = 0; QWORD nNext = 0; } m_Tfhd; // per 'traf'; nBase: base data offset, nNext: end of the data of the previous 'trun'
	std::vector<std::string> m_vMetaKeys; // 'keys' of a QuickTime 'mdta' meta box, 1-based in 'ilst'

public:
	static constexpr WORD m_nMinHeaderSize = static_cast<WORD>( sizeof( DWORD ) + sizeof( DWORD ) );
};
