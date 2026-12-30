#pragma once

#include "RIFFParser.h"

class CRMFParser final : public CRIFFParser
{
public:
	explicit CRMFParser( CIOService& ioservice );

	static bool Probe( const BYTE buffer[12] );

protected:
	bool ReadFile(int hti) override;
	bool ReadChunk(int hti, QWORD nChunkSize) override;
	bool ReadHrmfChunk( int hti, DWORD nChunkSize, WORD nVersion );
	bool ReadPropChunk( int hti, DWORD nChunkSize );
	bool ReadMdprChunk( int hti, DWORD nChunkSize );
	bool ReadContChunk( int hti, DWORD nChunkSize );
	bool ReadDataChunk( int hti, DWORD nChunkSize );
	bool ReadIndxChunk( int hti, DWORD nChunkSize );
	bool ReadRmmdChunk( int hti, DWORD nChunkSize ) const;
	bool ReadSubtChunk( int hti, DWORD nChunkSize, WORD nVersion ) const;
	bool ReadRmjeFooter( int hti ) const;
	bool ReadId3v1Tag( int hti ) const;
	bool ReadRaFile( int hti );

	bool ReadTypeSizeVersion( FOURCC& fcc, DWORD& nSize, WORD& nVersion, int hti );

	DWORD ParserCallback( const std::string& sGuid, DWORD nSize, const BYTE *buffer, DWORD pos, int hti, const VALUE_STACK& vstack, DWORD nField ) const override;

	// type specific data decoders (MDPR), all work on a buffer and are bounds checked
	DWORD DumpTypeSpecificData( int hti, const BYTE* p, DWORD nSize, const std::string& sMime ) const;
	DWORD DumpRealAudioHeader( int hti, const BYTE* p, DWORD nSize, bool bStandalone ) const;
	DWORD DumpRealAudioHeaderV3( int hti, const BYTE* p, DWORD nSize ) const;
	void DumpCookExtradata( int hti, const BYTE* p, DWORD nSize ) const;
	void DumpAtrac3Extradata( int hti, const BYTE* p, DWORD nSize ) const;
	void DumpAacExtradata( int hti, const BYTE* p, DWORD nSize ) const;
	DWORD DumpRealVideoHeader( int hti, const BYTE* p, DWORD nSize ) const;
	DWORD DumpMultiStream( int hti, const BYTE* p, DWORD nSize ) const;
	DWORD DumpLogicalStream( int hti, const BYTE* p, DWORD nSize, const std::string& sMime ) const;
	DWORD DumpRmmdProperty( int hti, const BYTE* p, DWORD nSize, DWORD nDepth, DWORD& nBudget ) const;
	void DumpRmjeFooter( int hti, const BYTE* p ) const;
	bool DumpPart( int hti, const BYTE* p, DWORD nSize, DWORD& nPos, DWORD nWant, const DDEF* ddef ) const;

	// collected information for summary and consistency checks
	struct RMLOGICALSTREAM {
		WORD nMdprStream = 0;
		std::string sMime;
		std::vector<WORD> vPhysical;
		std::vector<DWORD> vDataOffsets;
		std::string sRuleBook;
		bool bRuleBook = false;
	};
	struct RMSTREAMINFO {
		bool bMdpr = false;
		DWORD nMaxBitRate = 0, nAvgBitRate = 0, nMaxPacketSize = 0, nAvgPacketSize = 0, nDuration = 0;
		std::string sMime, sCodec;
		// measured in DATA
		DWORD nPackets = 0, nKeyframes = 0, nV1Packets = 0, nMaxPayload = 0, nFirstTs = 0, nLastTs = 0, nMinTs = 0, nMaxTs = 0, nTsBackwards = 0;
		QWORD nBytes = 0;
	};
	struct RMPACKET {
		QWORD nOffset;
		DWORD nTimestamp;
		DWORD nGlobalIndex;
		DWORD nStreamIndex;
		WORD nStream;
		bool bKeyframe;
		bool bV1;
	};
	struct RMINDEXENTRY {
		WORD nStream;
		DWORD nEntry;
		DWORD nTimestamp;
		DWORD nOffset;
		DWORD nPacketCount;
	};
	struct RMPROP {
		bool bValid = false;
		DWORD nMaxBitRate = 0, nAvgBitRate = 0, nMaxPacketSize = 0, nAvgPacketSize = 0, nNumPackets = 0, nDuration = 0, nPreroll = 0, nIndexOffset = 0, nDataOffset = 0;
		WORD nNumStreams = 0, nFlags = 0;
	};

	void AnalyzeMdpr( int hti, const BYTE* p, DWORD nSize );
	static bool AnalyzeLogicalStream( const BYTE* p, DWORD nSize, RMLOGICALSTREAM& ls );
	static bool GetRealAudioInfo( const BYTE* p, DWORD nSize, WORD& nVersion, FOURCC& fccCodec, FOURCC& fccInterleaver, WORD& nSampleRate, WORD& nSampleSize, WORD& nChannels );
	void AccountPacket( QWORD nOffset, WORD nVersion, WORD nStream, DWORD nTimestamp, bool bKeyframe, DWORD nPayload );
	void DumpHeaderSummary( int hti );
	void DumpDataStatistics( int hti ) const;
	void CheckConsistency( int hti ) const;

	static WORD GetBE16( const BYTE* p ) { return FlipBytes( reinterpret_cast<const WORD*>( p ) ); }
	static DWORD GetBE32( const BYTE* p ) { return FlipBytes( reinterpret_cast<const DWORD*>( p ) ); }
	static FOURCC GetFourCC( const BYTE* p ) { FOURCC f; memcpy( &f, p, sizeof( f ) ); return f; }
	static DWORD PascalStringsLength( const BYTE* p, DWORD nSize, DWORD nPos, DWORD nCount ); // (DWORD)-1 if not within nSize
	static std::string LookupName( const DDEFV& ddefv, DWORD_PTR nValue );

	static const DDEFV m_ddefvRaCodec;
	static const DDEFV m_ddefvRaInterleaver;
	static const DDEFV m_ddefvRvCodec;

	std::map<WORD, RMSTREAMINFO> m_mStreams;
	std::vector<RMLOGICALSTREAM> m_vLogical;
	std::vector<RMPACKET> m_vPackets;
	std::vector<RMINDEXENTRY> m_vIndex;
	std::vector<QWORD> m_vDataPos, m_vIndxPos;
	std::vector<DWORD> m_vDataNext, m_vIndxNext;
	RMPROP m_Prop;
	bool m_bPacketsCapped = false;
	bool m_bIndexCapped = false;
	bool m_bHeaderSummaryDone = false;
	DWORD m_nTotalPackets = 0;
	DWORD m_nDataHeaderPackets = 0;
	DWORD m_nMdprCount = 0;

public:
	static constexpr WORD m_nMinHeaderSize = static_cast<WORD>( sizeof( DWORD ) + sizeof( DWORD ) + sizeof( WORD ) );
	static constexpr FOURCC m_fccRealAudio = 0xfd61722e; // '.ra\xfd'
	static constexpr DWORD m_nId3v1Size = 128;
	static constexpr DWORD m_nRmjeSize = 12;
	static constexpr DWORD m_nMaxHeaderChunkSize = 16 * 1024 * 1024; // larger header chunks are not read into memory
	static constexpr DWORD m_nMaxTrackedPackets = 1000000; // packet offsets kept for INDX verification
	static constexpr DWORD m_nMaxIndexEntries = 1000000;
	static constexpr DWORD m_nMaxRmmdDepth = 16;
	static constexpr DWORD m_nMaxRmmdProperties = 10000;
	static constexpr DWORD m_nMaxExamples = 5;
};