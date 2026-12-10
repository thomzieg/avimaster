#pragma once

#include "Parser.h"
#include "CodecVideo.h"
#include <memory>

class CASFParser final : public CParser
{
public:
	CASFParser( CIOService& ioservice );

	static bool Probe( BYTE buffer[12] );

protected:
	bool ReadFile( int hti ) override;

	DWORD ParserCallback( const std::string& sGuid, DWORD nSize, const BYTE* buffer, DWORD pos, int hti, const VALUE_STACK& vstack, DWORD nField ) const override;

	static std::string Length100nsToString( QWORD length )	{ std::stringstream ss; ss.fill( '0' ); ss.flags( std::ios::right ); ss << (int)(length / 10000000 / 60 / 60) << ':' << std::setw(2) << (int)(length / 10000000 / 60)%60 << ':' << std::setw(2) << (int)(length / 10000000)%60; return ss.str(); }
	static std::string Length1msToString( QWORD length ) { std::stringstream ss; ss.fill( '0' ); ss.flags( std::ios::right ); ss << (int)(length / 1000 / 60 / 60) << ':' << std::setw(2) << (int)(length / 1000 / 60)%60 << ':' << std::setw(2) << (int)(length / 1000)%60; return ss.str(); }

	bool ReadChunk( int hti, QWORD nChunkSize ) override;
	bool DumpSimpleIndexObject( int hti, DWORD nSize );
	bool DumpIndexObject( int hti, DWORD nSize );
	bool DumpHeaderObject( int hti, DWORD nSize );
	bool DumpDataObject( int hti, QWORD nSize, QWORD nDeclaredSize );
	bool DumpMediaObjectIndexObject( int hti, DWORD nSize );
	bool DumpTimecodeIndexObject( int hti, DWORD nSize );
	bool DumpXMPObject(int hti, DWORD nSize) const;

	bool DumpExtendedStreamPropertiesObject( int hti, DWORD nSize );
	bool DumpLanguageListObject( int hti, DWORD nSize );
	bool DumpMetadataObject( int hti, DWORD nSize );
	bool DumpMetadataLibraryObject( int hti, DWORD nSize );
	bool DumpPaddingObject( int hti, DWORD nSize ) const;
	bool DumpWrongPaddingObject( int hti, DWORD nSize ) const;
	bool DumpStreamPrioritizationObject( int hti, DWORD nSize );
	bool DumpIndexParametersObject( int hti, DWORD nSize );
	bool DumpAdvancedMutualExclusionObject( int hti, DWORD nSize );
	bool DumpGroupMutualExclusionObject( int hti, DWORD nSize );
	bool DumpBandwidthSharingObject( int hti, DWORD nSize );
	bool DumpMediaObjectIndexParametersObject( int hti, DWORD nSize );
	bool DumpTimecodeIndexParametersObject( int hti, DWORD nSize );
	bool DumpCompatibilityObject( int hti, DWORD nSize );
	bool DumpAdvancedContentEncryptionObject( int hti, DWORD nSize );

	// Header Object
	bool DumpFilePropertiesObject( int hti, DWORD nSize );
	bool DumpHeaderExtensionObject( int hti, DWORD nSize );
	bool DumpContentDescriptionObject( int hti, DWORD nSize );
	bool DumpStreamPropertiesObject( int hti, DWORD nSize ) const;
	bool DumpStreamPropertiesObject( int hti, DWORD nSize, const BYTE* buffer ) const;
	bool DumpCodecListObject( int hti, DWORD nSize );
	bool DumpExtendedContentDescriptionObject( int hti, DWORD nSize );
	bool DumpBitrateMutualExclusionObject( int hti, DWORD nSize );
	bool DumpErrorCorrectionObject( int hti, DWORD nSize );
	bool DumpStreamBitratePropertiesObject( int hti, DWORD nSize );
	bool DumpContentBrandingObject( int hti, DWORD nSize );
	bool DumpContentEncryptionObject( int hti, DWORD nSize );
	bool DumpExtendedContentEncryptionObject( int hti, DWORD nSize );
	bool DumpDigitalSignatureObject( int hti, DWORD nSize );
	bool DumpScriptCommandObject( int hti, DWORD nSize );
	bool DumpMarkerObject( int hti, DWORD nSize );
	bool DumpIndexParameterPlaceholderObject( int hti, DWORD nSize );

	DWORD DumpTypeParserCallback( DWORD nSize, const BYTE *buffer, DWORD pos, int hti, const VALUE_STACK& vstack, DWORD nField, const std::string& sName ) const;
	DWORD DumpStreamPropertiesObjectParserCallback( DWORD nSize, const BYTE *buffer, DWORD pos, int hti, const VALUE_STACK& vstack ) const;

	bool ReadGUID( GUID& guid, int hti ) const { return ReadBytes( &guid, sizeof( guid ), hti ); }
	bool ReadSize( QWORD& n, int hti ) const;
	bool ReadGUIDSize( GUID& guid, QWORD& nSize, int hti ) const { return ReadGUID( guid, hti ) && ReadSize( nSize, hti ); }

	// embedded structures, all decoders work on memory buffers and are bounds-checked
	bool DumpPlayReadyObject( int hti, DWORD nSize ) const;
	void DumpPlayReadyObjectData( const BYTE* p, DWORD nSize, int hti ) const;
	void DumpPayloadExtensions( int hti, BYTE nStreamNumber, const BYTE* p, DWORD nSize ) const;
	void DumpPayloadExtension( int hti, const GUID& guid, const BYTE* p, DWORD nSize ) const;
	void DumpStreamSummary( int hti ) const;
	void DumpAttributeNameInfo( const std::string& sName, int hti ) const;
	DWORD DumpAdvancedContentEncryptionCallback( DWORD nSize, const BYTE* buffer, DWORD pos, int hti, const VALUE_STACK& vstack, DWORD nField ) const;
	void DumpExtendedStreamPropertiesValues( const BYTE* p, DWORD nSize, int hti ) const;

	// objects are read into memory and dumped from there; nValid limits Dump() to the structurally consistent part,
	// so that no inconsistent string length reaches the string handling of Dump()
	bool ReadObjectPayload( int hti, DWORD nSize, std::vector<BYTE>& v ) const;
	bool DumpObject( int hti, DWORD nSize, const DDEF* ddef, DWORD nMaxCount = (DWORD)-1 );
	bool DumpObjectPrefix( int hti, DWORD nSize, const std::vector<BYTE>& v, DWORD nValid, const DDEF* ddef, DWORD nMaxCount = (DWORD)-1 ) const;
	static bool IsUTF16LengthBad( DWORD nLength, DWORD nAvailable ) { return (nLength & 1) != 0 || nLength >= 0x8000 || nLength > nAvailable; }
	static DWORD GetMetadataValidSize( const BYTE* p, DWORD n );
	void DumpWaveFormatExtra( WORD wFormatTag, const BYTE* p, DWORD nSize, int hti ) const;
	void DumpVideoCodecPrivate( DWORD fcc, const BYTE* p, DWORD nSize, int hti, int nStreamNumber ) const;
	// media object reassembly of the video streams for the shared codec module (CodecVideo.h)
	struct VIDEOSTREAM {
		std::shared_ptr<codec::CVideoStream> p;
		bool bObject = false, bKey = false, bGap = false;
		DWORD nObject = 0;
		QWORD nSize = 0, nGot = 0, nHeadMax = 0, nTailStart = 0;
		std::vector<BYTE> vHead, vTail;
		QWORD nRead = 0, nObjects = 0, nGaps = 0, nPayloads = 0;
		bool bPT = false; DWORD nMinPT = 0, nMaxPT = 0; QWORD nPTObjects = 0; // presentation times (ms) of the media objects: frame rate
		int htiTrace = 0;
	};
	mutable std::map<WORD, VIDEOSTREAM> m_VideoStreams; // by stream number, filled by DumpVideoCodecPrivate()
	struct OTHERSTREAM { DWORD nObject = 0; bool bHave = false; QWORD nObjects = 0, nPayloads = 0; };
	std::map<WORD, OTHERSTREAM> m_OtherStreams; // streams without frame analysis (audio): media objects and payloads, counted by AnalyzeVideoPackets
	static constexpr QWORD m_nVideoReadBudget = 256 * 1024 * 1024; // media objects are reassembled completely (head and tail above codec::VIDEO_FRAME_FULL) until this many bytes per stream were analysed, then only their beginning
	void AnalyzeVideoPackets( int hti, QWORD nStart, QWORD nEnd, DWORD nPacketSize );
	bool AnalyzeVideoPacket( int hti, const BYTE* b, DWORD n );
	void FeedVideoPayload( int hti, WORD nStream, DWORD nObject, DWORD nOffset, QWORD nObjectSize, bool bKey, const BYTE* p, DWORD n, bool bPT = false, DWORD nPT = 0 ) const;
	void FinishVideoObject( int hti, WORD nStream, VIDEOSTREAM& vs ) const;
	void DumpWMPicture( const BYTE* p, DWORD nSize, int hti ) const;
	void DumpAttributeValueExtras( const std::string& sName, DWORD nType, const BYTE* p, DWORD nSize, int hti ) const;

	static WORD GetLE16( const BYTE* p ) { return (WORD)(p[0] | (p[1] << 8)); }
	static DWORD GetLE32( const BYTE* p ) { return (DWORD)p[0] | ((DWORD)p[1] << 8) | ((DWORD)p[2] << 16) | ((DWORD)p[3] << 24); }
	static QWORD GetLE64( const BYTE* p ) { return (QWORD)GetLE32( p ) | ((QWORD)GetLE32( p + 4 ) << 32); }
	static std::string GuidToString( const BYTE* p ) { GUID g; memcpy( &g, p, sizeof( g ) ); return ToString( g ); }
	static std::string UTF16ToString( const BYTE* p, DWORD nBytes ); // stops at NUL
	static bool ReadUTF16Z( const BYTE* p, DWORD nSize, DWORD& nPos, std::string& s ); // NUL-terminated string at nPos, false if not terminated
	static std::string BytesToHex( const BYTE* p, DWORD nSize, DWORD nMax = 32 );
	static std::string XmlGetElement( const std::string& sXml, const std::string& sTag );
	static std::string GetVideoCodecName( DWORD fcc );
	static std::string GetMediaClassName( const std::string& sGuid );
	static const char* GetAttributeDescription( const std::string& sName );
	static bool IsTVAttribute( const std::string& sName );
	static std::string MsToString( QWORD nMs );
	static std::string BitrateToString( DWORD nBps );
	static std::string FrameRateToString( QWORD nAvgTimePerFrame );
	std::string GetLanguageName( WORD nIndex ) const;

	using CBitReader = codec::CBitReader; // MSB first, bounds checked (CodecCommon.h)

	// Payload Extension Systems per stream number (Extended Stream Properties Object), to decode the Replicated Data
	struct PAYLOADEXTENSION { GUID guid; WORD nDataSize; };
	std::map<WORD, std::vector<PAYLOADEXTENSION>> m_PayloadExtensions;
	// streams and Codec List entries of the Header Object, for the Codec List association
	struct STREAMINFO { WORD nStreamNumber; WORD nType; std::string sType; std::string sFormat; }; // nType as in the Codec List: 1 = Video, 2 = Audio, 0 = other
	mutable std::vector<STREAMINFO> m_StreamInfos;
	struct CODECENTRY { WORD nType; std::string sName; std::string sDescription; };
	std::vector<CODECENTRY> m_CodecEntries;
	// per stream data of the Stream Bitrate Properties and Extended Stream Properties Objects, and the Language List, for the Streams summary
	struct STREAMNAME { WORD nLanguageIndex; std::string sName; };
	struct STREAMEXT { bool bExtended = false; WORD nLanguageIndex = 0; QWORD nAvgTimePerFrame = 0; DWORD nAvgDataBitrate = 0; std::vector<STREAMNAME> names; bool bBitrate = false; DWORD nBitrate = 0; };
	std::map<WORD, STREAMEXT> m_StreamExt;
	std::vector<std::string> m_Languages;
	// File Properties Object, for the packet size of broadcast files
	bool m_bFileProperties = false;
	DWORD m_nFileFlags = 0;
	DWORD m_nMinPacketSize = 0;
	DWORD m_nMaxPacketSize = 0;

public:
	static constexpr WORD m_nMinHeaderSize = static_cast<WORD>(sizeof(GUID) + sizeof(QWORD));
protected:
	static constexpr DDEFV ddefvType = {
		7, CASFParser::DDEFV::VDT_INFIX,
		0x0000, "UnicodeString", CASFParser::DDEFV::DESC::VDTV_VALUE,
		0x0001, "ByteArray", CASFParser::DDEFV::DESC::VDTV_VALUE,
		0x0002, "BOOL", CASFParser::DDEFV::DESC::VDTV_VALUE,
		0x0003, "DWORD", CASFParser::DDEFV::DESC::VDTV_VALUE,
		0x0004, "QWORD", CASFParser::DDEFV::DESC::VDTV_VALUE,
		0x0005, "WORD", CASFParser::DDEFV::DESC::VDTV_VALUE,
		0x0006, "GUID", CASFParser::DDEFV::DESC::VDTV_VALUE,
	};
};
