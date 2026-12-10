#include "Helper.h"
#include "ASFParser.h"
#include "CodecAudio.h"
#include "CodecNames.h"

#if (defined(_WIN32) || defined(_WIN64)) && defined(_DEBUG)
#ifdef _CONSOLE
//#define new _NEW_CRT
#else
#define new DEBUG_NEW
#endif
#endif

CASFParser::CASFParser( CIOService& ioservice ) : CParser( ioservice )
{
	SetParams( false, false );
}

bool CASFParser::ReadFile( int hti )
{ 
	if ( ReadChunk( hti, GetReadFileSize()) )
		m_sSummary = "This is a Windows Media file."; // TODO
	else
		m_sSummary = "This might not be a valid Windows Media file.";
	return true; // all done
}

bool CASFParser::ReadChunk( int hti, QWORD nParentSize )
{
	int htitmp = hti; // ...
	while ( nParentSize >= m_nMinHeaderSize ) {
		if ( GetReadTotalBytes() >= GetReadFileSize() )
			return false;
		GUID guid;
		QWORD nSize;
		if ( !ReadGUIDSize( guid, nSize, hti ) )
			return false;
		std::string s = ToString( guid );
		QWORD nDeclaredSize = nSize;

		if ( nSize == 0 && s == "{75b22636-668e-11cf-a6d9-00aa0062ce6c}" ) // Data Object with unknown size (broadcast)
			nSize = nParentSize;
		else if ( nSize < m_nMinHeaderSize ) {
			if ( nSize > 0 )
				(void)OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Object Size smaller than Header Size!" );
			nParentSize = (nParentSize > m_nMinHeaderSize ? nParentSize - m_nMinHeaderSize : 0);
			break;
		}
		if ( nSize > nParentSize ) {
			OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Token Size greater Chunk Size!" );
			nSize = nParentSize;
			nParentSize = 0;
		} else
			nParentSize -= nSize;

		if ( nSize > MAXDWORD && s != "{75b22636-668e-11cf-a6d9-00aa0062ce6c}" ) { // only the Data Object may exceed 4 GB
			OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Object Size greater than 4 GB: " + s + "!" );
			if ( !ReadSeekFwdDump( nSize - m_nMinHeaderSize ) )
				return false;
			continue;
		}

		if ( s == "{75b22630-668e-11cf-a6d9-00aa0062ce6c}" ) 
			DumpHeaderObject( htitmp, (DWORD)nSize );
		else if ( s == "{33000890-e5b1-11cf-89f4-00a0c90349cb}" ) 
			DumpSimpleIndexObject( htitmp, (DWORD)nSize );
		else if ( s == "{d6e229d3-35da-11d1-9034-00a0c90349be}" ) 
			DumpIndexObject( htitmp, (DWORD)nSize );
		else if ( s == "{75b22636-668e-11cf-a6d9-00aa0062ce6c}" ) 
			DumpDataObject( hti, nSize, nDeclaredSize );
		else if ( s == "{feb103f8-12ad-4c64-840f-2a1d2f7ad48c}" ) 
			DumpMediaObjectIndexObject( hti, (DWORD)nSize );
		else if ( s == "{be7acfcb-97a9-42e8-9c71-999491e3afac}" ) 
			DumpXMPObject( hti, (DWORD)nSize );
		else if ( s == "{9a04f079-9840-4286-ab92-e65be0885f95}" && nSize <= MAXDWORD ) // PlayReady
			DumpPlayReadyObject( hti, (DWORD)nSize );
		else if ( nSize == 0 || s == "{00000000-0000-0000-0000-000000000000}"
			|| s == "{20202020-2020-2020-2020-202020202020}" ) // End?
			break;
		// 00370030-0035-0033-3200-390038003500, 00310034-0035-0038-3400-300035003500, 00330038-0037-0039-3600-300035003300 gesehen
		else {
			htitmp = OSNodeCreate( hti, GetReadPos() - m_nMinHeaderSize, "Undefined", s, nSize );
			TRACE3("%s (%s): Unknown GUID %s.\n", __FUNCTION__, m_sIFilename.c_str(), s.c_str());
			if ( nSize > m_nMinHeaderSize && !ReadSeekFwdDump( nSize - m_nMinHeaderSize ) )
				return false;
		}
	}
	if ( nParentSize > 0 ) {
		hti = OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Chunk Size mismatch!" );
		if ( !Settings.bForceChunkSize && !ReadSeekFwdDump( nParentSize, hti ) )
			return false;
	}
	return true;
}

bool CASFParser::DumpHeaderObject( int hti, DWORD nParentSize )
{
	static constexpr DDEFV ddefv2 = {
		1, DDEFV::VDT_INFIX,
		0x02, "Reserved2", DDEFV::DESC::VDTV_VALUE // values unknown
	};
	static constexpr DDEF ddef = {
		3, "Header", "{75b22630-668e-11cf-a6d9-00aa0062ce6c}", 6, 6,
		DDEF::DESC::DT_DWORD, 0, 2, "NumberHeaderObjects", nullptr, nullptr,
		DDEF::DESC::DT_BYTE, DDEF::DESC::DTL_HEX, 4, "Alignment", nullptr, nullptr,
		DDEF::DESC::DT_BYTE, DDEF::DESC::DTL_HEX, 4, "Architecture", &ddefv2, nullptr, // documented as Reserved2
	};
	m_StreamInfos.clear();
	m_CodecEntries.clear();
	m_PayloadExtensions.clear();
	m_StreamExt.clear();
	m_Languages.clear();
	m_bFileProperties = false;
	if ( nParentSize < m_nMinHeaderSize + 6u ) {
		OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Header Object too small!" );
		return ReadSeekFwdDump( nParentSize - m_nMinHeaderSize );
	}
	Dump( hti, m_nMinHeaderSize, m_nMinHeaderSize + 4 + 1 + 1, (DWORD)nParentSize, &ddef );

	hti++;
	nParentSize -= 6;
	while ( nParentSize >= m_nMinHeaderSize + m_nMinHeaderSize ) {
		GUID guid;
		QWORD nSize;
		if ( !ReadGUIDSize( guid, nSize, hti ) )
			return false;
		std::string s = ToString( guid );

		if ( nSize < m_nMinHeaderSize ) {
			int htitmp = OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Object Size smaller than Header Size!" );
			if ( !ReadSeekFwdDump( nParentSize - m_nMinHeaderSize - m_nMinHeaderSize, htitmp ) )
				return false;
			nParentSize = 0;
			break;
		}
		if ( nSize > nParentSize - m_nMinHeaderSize ) {
			OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Token Size greater Chunk Size!" );
			nSize = nParentSize - m_nMinHeaderSize;
			nParentSize = 0;
		} else
			nParentSize -= (DWORD)nSize;

		if ( s == "{8cabdca1-a947-11cf-8ee4-00c00c205365}" )
			DumpFilePropertiesObject( hti, (DWORD)nSize );
		else if ( s == "{5fbf03b5-a92e-11cf-8ee3-00c00c205365}" )
			DumpHeaderExtensionObject( hti, (DWORD)nSize );
		else if ( s == "{75b22633-668e-11cf-a6d9-00aa0062ce6c}" )
			DumpContentDescriptionObject( hti, (DWORD)nSize );
		else if ( s == "{b7dc0791-a9b7-11cf-8ee6-00c00c205365}" )
			DumpStreamPropertiesObject( hti, (DWORD)nSize );
		else if ( s == "{86d15240-311d-11d0-a3a4-00a0c90348f6}" )
			DumpCodecListObject( hti, (DWORD)nSize );
		else if ( s == "{d2d0a440-e307-11d2-97f0-00a0c95ea850}" )
			DumpExtendedContentDescriptionObject( hti, (DWORD)nSize );
		else if ( s == "{7bf875ce-468d-11d1-8d82-006097c9a2b2}" )
			DumpStreamBitratePropertiesObject( hti, (DWORD)nSize );
		else if ( s == "{2211b3fb-bd23-11d2-b4b7-00a0c955fc6e}" )
			DumpContentEncryptionObject( hti, (DWORD)nSize );
		else if ( s == "{298ae614-2622-4c17-b935-dae07ee9289c}" )
			DumpExtendedContentEncryptionObject( hti, (DWORD)nSize );
		else if ( s == "{2211b3fc-bd23-11d2-b4b7-00a0c955fc6e}" )
			DumpDigitalSignatureObject( hti, (DWORD)nSize );
		else if ( s == "{1efb1a30-0b62-11d0-a39b-00a0c90348f6}" )
			DumpScriptCommandObject( hti, (DWORD)nSize );
		else if ( s == "{f487cd01-a951-11cf-8ee6-00c00c205365}" )
			DumpMarkerObject( hti, (DWORD)nSize );
		else if ( s == "{1806d474-cadf-4509-a4ba-9aabcb96aae8}" )
			DumpWrongPaddingObject( hti, (DWORD)nSize );
		else if ( s == "{d6e229dc-35da-11d1-9034-00a0c90349be}" )
			DumpBitrateMutualExclusionObject( hti, (DWORD)nSize );
		else if ( s == "{75b22635-668e-11cf-a6d9-00aa0062ce6c}" )
			DumpErrorCorrectionObject( hti, (DWORD)nSize );
		else if ( s == "{2211b3fa-bd23-11d2-b4b7-00a0c955fc6e}" )
			DumpContentBrandingObject( hti, (DWORD)nSize );
		else if (s == "{a08649cf-4775-4670-8a16-6e35357566cd}")
			DumpAdvancedMutualExclusionObject(hti, (DWORD)nSize); // hier wahrscheinlich falsch, tritt auf...
		else if (s == "{3cb73fd0-0c4a-4803-953d-edf7b6228f0c}")
			DumpTimecodeIndexObject(hti, (DWORD)nSize); // hier wahrscheinlich falsch, tritt auf...
		else if (s == "{9a04f079-9840-4286-ab92-e65be0885f95}") // PlayReady
			DumpPlayReadyObject(hti, (DWORD)nSize);
		//        else if ( s == "{544091f3-7afb-441e-a7f4-8fe217beba2d}" ) // tritt auf, unknown
		// auch 3c20200a-454d-4154-2048-5454502d4551
		// und 786f6a64-6e43-3655-616d-56745a584a6a
		// und 786f6a64-6e43-3655-6148-4e7359585a6c
		// und 41434241-4342-4241-4341-424341424341
//            DumpXXXObject( hti, (DWORD)nSize );
		else {
			int htitmp = OSNodeCreate( hti, GetReadPos() - m_nMinHeaderSize, "Undefined", s, nSize );
			TRACE3("%s (%s): Unknown GUID %s.\n", __FUNCTION__, m_sIFilename.c_str(), s.c_str());
			if ( !ReadSeekFwdDump( nSize - m_nMinHeaderSize, (Settings.nVerbosity >= 4 ? htitmp : 0) ) )
				return false;
		}
	}
	if ( nParentSize > m_nMinHeaderSize ) {
		hti = OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Chunk Size mismatch!" );
		if ( !Settings.bForceChunkSize && !ReadSeekFwdDump( nParentSize, hti ) )
			return false;
	}
	DumpStreamSummary( hti );
	return true;
}

bool CASFParser::DumpIndexObject( int hti, DWORD nSize )
{
	static constexpr DDEFV ddefv1 =	{
		3, DDEFV::VDT_INFIX,
		1, "Nearest Past Data Packet", DDEFV::DESC::VDTV_VALUE,
		2, "Nearest Past Media Object", DDEFV::DESC::VDTV_VALUE,
		3, "Nearest Past Cleanpoint (standard)", DDEFV::DESC::VDTV_VALUE,
	};
	static constexpr DDEF ddef = {
		12, "Index", "{d6e229d3-35da-11d1-9034-00a0c90349be}", 26, 0,
		DDEF::DESC::DT_DWORD, 0, 3, "IndexEntryTimeInterval", nullptr, nullptr,
		DDEF::DESC::DT_WORD, 0, 3, "IndexSpecifiersCount", nullptr, nullptr,
		DDEF::DESC::DT_DWORD, 0, 2, "IndexBlocksCount", nullptr, nullptr,

		DDEF::DESC::DT_NODELOOP, -2, 0, "IndexSpecifiers", nullptr, nullptr,
		DDEF::DESC::DT_WORD, 0, 3, "StreamNumber", nullptr, nullptr,
		DDEF::DESC::DT_WORD, 0, 3, "IndexType", &ddefv1, nullptr, 
		DDEF::DESC::DT_LOOPEND, 0, 0, "", nullptr, nullptr, 

		DDEF::DESC::DT_NODELOOP, -5, 0, "IndexBlocks", nullptr, nullptr,
		DDEF::DESC::DT_DWORD, 0, 4, "IndexEntryCount", nullptr, nullptr,
		DDEF::DESC::DT_QWORD, -8, 4, "Position", nullptr, nullptr,
		DDEF::DESC::DT_NODELOOP, -2, 0, "IndexEntries", nullptr, nullptr, // sinnvoll???
		DDEF::DESC::DT_DWORD, -10, 4, "Offset", nullptr, nullptr,
		DDEF::DESC::DT_LOOPEND, 0, 0, "", nullptr, nullptr,
		DDEF::DESC::DT_LOOPEND, 0, 0, "", nullptr, nullptr, 
	};
	OSStatsSet( GetReadPos() );
	return DumpObject( hti, nSize, &ddef, Settings.nTraceIndxEntries );
}

bool CASFParser::DumpMediaObjectIndexObject( int hti, DWORD nSize )
{
	static constexpr DDEFV ddefv1 =	{
		4, DDEFV::VDT_INFIX,
		1, "Nearest Past Data Packet", DDEFV::DESC::VDTV_VALUE,
		2, "Nearest Past Media Object", DDEFV::DESC::VDTV_VALUE,
		3, "Nearest Past Cleanpoint (standard)", DDEFV::DESC::VDTV_VALUE,
		0xFF, "Frame Number Offset", DDEFV::DESC::VDTV_VALUE,
	};
	static constexpr DDEF ddef = {
		14, "Media Object Index", "{feb103f8-12ad-4c64-840f-2a1d2f7ad48c}", 10, 0,
		DDEF::DESC::DT_DWORD, 0, 3, "IndexEntryCountInterval", nullptr, nullptr,
		DDEF::DESC::DT_WORD, 0, 2, "IndexSpecifiersCount", nullptr, nullptr,
		DDEF::DESC::DT_DWORD, 0, 3, "IndexBlocksCount", nullptr, nullptr,
		DDEF::DESC::DT_NODELOOP, -2, 0, "IndexSpecifiers", nullptr, nullptr, 
		DDEF::DESC::DT_WORD, 0, 4, "StreamNumber", nullptr, nullptr,
		DDEF::DESC::DT_WORD, 0, 4, "IndexType", &ddefv1, nullptr,
		DDEF::DESC::DT_LOOPEND, 0, 0, "", nullptr, nullptr, 
		DDEF::DESC::DT_NODELOOP, -5, 0, "IndexBlocks", nullptr, nullptr, 
		DDEF::DESC::DT_DWORD, 0, 3, "IndexEntryCount", nullptr, nullptr,
		DDEF::DESC::DT_QWORD, -8, 2, "BlockPositions", nullptr, nullptr, // Array, Anzahl in  Index Specifiers Count
		DDEF::DESC::DT_NODELOOP, -2, 0, "IndexEntries", nullptr, nullptr, // sinnvoll???
		DDEF::DESC::DT_DWORD, -10, 3, "Offsets", nullptr, nullptr, // Array, Anzahl in  Index Specifiers Count
		DDEF::DESC::DT_LOOPEND, 0, 0, "", nullptr, nullptr, 
		DDEF::DESC::DT_LOOPEND, 0, 0, "", nullptr, nullptr, 
	};
	return DumpObject( hti, nSize, &ddef, Settings.nTraceIndxEntries );
}

bool CASFParser::DumpTimecodeIndexObject( int hti, DWORD nSize ) 
{
	static constexpr DDEFV ddefv1 = {
		1, DDEFV::VDT_INFIX,
		1, "standard", DDEFV::DESC::VDTV_VALUE,
	};
	static constexpr DDEFV ddefv2 =	{
		2, DDEFV::VDT_INFIX,
		2, "Nearest Past Media Object", DDEFV::DESC::VDTV_VALUE,
		3, "Nearest Past Cleanpoint (standard)", DDEFV::DESC::VDTV_VALUE,
	};
	static constexpr DDEF ddef = {
		16, "Timecode Index", "{3cb73fd0-0c4a-4803-953d-edf7b6228f0c}", 10, 0,
		DDEF::DESC::DT_DWORD, 0, 3, "Reserved", &ddefv1, nullptr,
		DDEF::DESC::DT_WORD, 0, 2, "IndexSpecifiersCount", nullptr, nullptr, 
		DDEF::DESC::DT_DWORD, 0, 3, "IndexBlocksCount", nullptr, nullptr,
		DDEF::DESC::DT_NODELOOP, -2, 0, "IndexSpecifiers", nullptr, nullptr, 
		DDEF::DESC::DT_WORD, 0, 4, "StreamNumber", nullptr, nullptr,
		DDEF::DESC::DT_WORD, 0, 4, "IndexType", &ddefv2, nullptr,
		DDEF::DESC::DT_LOOPEND, 0, 0, "", nullptr, nullptr, 
		DDEF::DESC::DT_NODELOOP, -5, 0, "IndexBlocks", nullptr, nullptr, 
		DDEF::DESC::DT_DWORD, 0, 3, "IndexEntryCount", nullptr, nullptr,
		DDEF::DESC::DT_WORD, 0, 2, "TimecodeRange", nullptr, nullptr, 
		DDEF::DESC::DT_QWORD, -9, 2, "BlockPositions", nullptr, nullptr, // Array, Anzahl in  Index Specifiers Count
		DDEF::DESC::DT_NODELOOP, -3, 0, "IndexEntries", nullptr, nullptr, // sinnvoll???
		DDEF::DESC::DT_DWORD, 0, 3, "Timecode", nullptr, nullptr,
		DDEF::DESC::DT_DWORD, -12, 3, "Offsets", nullptr, nullptr, // Array, Anzahl in  Index Specifiers Count
		DDEF::DESC::DT_LOOPEND, 0, 0, "", nullptr, nullptr, 
		DDEF::DESC::DT_LOOPEND, 0, 0, "", nullptr, nullptr, 
	};
	OSStatsSet( GetReadPos() );
	return DumpObject( hti, nSize, &ddef, Settings.nTraceIndxEntries );
}

bool CASFParser::DumpSimpleIndexObject( int hti, DWORD nSize ) 
{
	static constexpr DDEFV ddefv1 =	{
		1, DDEFV::VDT_POSTFIX,
		0x0002, "Fragmented", DDEFV::DESC::VDTV_BITFIELD,
	};
	static constexpr DDEF ddef = {
		8, "Simple Index", "{33000890-e5b1-11cf-89f4-00a0c90349cb}", 56, 0,
		DDEF::DESC::DT_GUID, 0, 3, "FileID", nullptr, nullptr,
		DDEF::DESC::DT_DURATION100NS, 0, 2, "IndexEntryTimeInterval (100ns)", nullptr, nullptr, 
		DDEF::DESC::DT_DWORD, 0, 3, "MaximumPacketCount", nullptr, nullptr,
		DDEF::DESC::DT_DWORD, 0, 1, "IndexEntriesCount", nullptr, nullptr,
		DDEF::DESC::DT_NODELOOP, -1, 0, "IndexEntries", nullptr, nullptr, 
		DDEF::DESC::DT_DWORD, 0, 4, "PacketNumber (closest keyframe)", nullptr, nullptr,
		DDEF::DESC::DT_WORD, 0, 4, "PacketCount", &ddefv1, nullptr,
		DDEF::DESC::DT_LOOPEND, 0, 0, "", nullptr, nullptr,
	};
	OSStatsSet( GetReadPos() );
	return DumpObject( hti, nSize, &ddef, Settings.nTraceIndxEntries );
}

bool CASFParser::DumpXMPObject(int hti, DWORD nSize) const
{
	if (nSize < m_nMinHeaderSize) {
		OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_ERROR, "Object Size smaller than Header Size!");
		return false;
	}
	nSize -= m_nMinHeaderSize;
	std::vector<BYTE> p(nSize);
	if (nSize > 0 && !ReadBytes(p.data(), nSize, hti))
		return false;
	hti = OSNodeCreate(hti, GetReadPos() - nSize - m_nMinHeaderSize, "XMP", "{be7acfcb-97a9-42e8-9c71-999491e3afac}", nSize);
	OSNodeCreateValue(hti, "00 Content");
	if (nSize > 0 && !DumpBytes(p.data(), nSize, hti))
		return false;
	return true;
}

bool CASFParser::DumpDataObject( int hti, QWORD nSize, QWORD nDeclaredSize )
{
	std::string s;
	int htitmp;

	QWORD nFilePos = GetReadPos();
	nSize -= m_nMinHeaderSize;

	alignas(QWORD) BYTE p[200];
	if ( nSize < 26 ) {
		hti = OSNodeCreate( hti, GetReadPos() - m_nMinHeaderSize, "Data", "{75b22636-668e-11cf-a6d9-00aa0062ce6c}", nSize );
		OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Data Object too small!" );
		return ReadSeekFwdDump( nSize );
	}
	if ( !ReadBytes( p, sizeof( GUID ), hti ) )
		return false;
	hti = OSNodeCreate( hti, GetReadPos() - sizeof( GUID ) - m_nMinHeaderSize, "Data", "{75b22636-668e-11cf-a6d9-00aa0062ce6c}", nSize );
	// nSize >= 50, oder 0, wenn Broadcast
	OSNodeCreateValue( hti, "00 FileId: " + ToString( *reinterpret_cast<const GUID*>( p ) ) );
	if ( !ReadBytes( p, sizeof( QWORD ), hti ) )
		return false;
	QWORD nTotalDataPackets = *reinterpret_cast<const QWORD*>( p );
	// muss File Properties Data Packet Count entsprechen
	OSNodeCreateValue( hti, "16 TotalDataPackets: " + ToString( nTotalDataPackets ) );
	// Packet length: from the Data Object size; for broadcast files (Data Object size 0 or TotalDataPackets 0) from the
	// File Properties Object (Minimum == Maximum Data Packet Size for fixed-size packets). A Packet Length field in the
	// Payload Parsing Information overrides it for its packet.
	DWORD nLengthCalc = 0;
	if ( nTotalDataPackets > 0 && nDeclaredSize > 50u ) {
		const QWORD n = (nDeclaredSize - 50u) / nTotalDataPackets;
		nLengthCalc = (n > MAXDWORD ? MAXDWORD : (DWORD)n);
	}
	const bool bUntilEnd = (nTotalDataPackets == 0 || nDeclaredSize == 0); // number of packets unknown (broadcast): parse until the end of the data
	std::string sSource;
	if ( m_bFileProperties && m_nMinPacketSize == m_nMaxPacketSize && m_nMinPacketSize > 0 ) {
		if ( nLengthCalc == 0 ) {
			nLengthCalc = m_nMinPacketSize;
			sSource = " (File Properties Data Packet Size)";
		} else if ( nLengthCalc != m_nMinPacketSize )
			OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_WARNING, "Packet size from the Data Object size (" + ToString( nLengthCalc ) + ") differs from the File Properties Data Packet Size (" + ToString( m_nMinPacketSize ) + ")!" );
	}
	OSNodeCreateValue( hti, "--> PayloadPacketSize: " + ToString( nLengthCalc ) + sSource );
	if ( bUntilEnd )
		OSNodeCreateValue( hti, "--> Number of data packets unknown (broadcast), parsing up to the end of the data" );
	if ( !ReadBytes( p, sizeof( BYTE ), hti ) )
		return false;
	OSNodeCreateValue( hti, "24 Alignment: " + ToHexString( *reinterpret_cast<const BYTE*>( p ) ) );
	// should be 0x01
	if ( !ReadBytes( p, sizeof( BYTE ), hti ) )
		return false;
	OSNodeCreateValue( hti, "25 PacketAlignment: " + ToHexString( *reinterpret_cast<const BYTE*>( p ) ) );
	// should be 0x01

	int htiorg = hti;
	for ( QWORD i = 0; (bUntilEnd ? GetReadPos() - nFilePos < nSize && GetReadPos() < GetReadFileSize() : i < nTotalDataPackets) && i < Settings.nTraceMoviEntries; ++i ) {
		OSStatsSet( GetReadPos() );
		QWORD pos1 = GetReadPos();
		DWORD nLength = 0;
		hti = OSNodeCreate( htiorg, GetReadPos(), "DataPacket #" + ToString( i + 1 ) + "/" + (bUntilEnd ? std::string( "?" ) : ToString( nTotalDataPackets )), "Packets", nLengthCalc );
		nLength += sizeof( BYTE );
		if ( !ReadBytes( p, sizeof( BYTE ), hti ) )
			return false;
		if ( (*p & 0x80) != 0x00 ) {
			BYTE nErrorCorrectionLen = *p & 0x0fu;
			BYTE elt = *p & 0x60u;
			int htiec = OSNodeCreateValue( hti, "ErrorCorrection" );
			htitmp = OSNodeCreateValue( htiec, "ErrorCorrectionFlags: 0x" + ToHexString( *p ) );
			// Len is only valid, if "Error Correction Length Type" is == 0
			OSNodeCreateValue( htitmp, "ErrorCorrectionDataLength: " + ToString( nErrorCorrectionLen ) );
			if ( (elt == 0 && nErrorCorrectionLen != 2) || (elt != 0 && nErrorCorrectionLen != 0) ) {
				OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_ERROR, "Undefined value for ErrorCorrectionDataLength, expected 0 or 2!" );
//                ReadDumpErrorContext( 128, hti );
				TRACE3( "%s (%s): Undefined value for ErrorCorrectionDataLength %u.\n", __FUNCTION__, m_sIFilename.c_str(), nErrorCorrectionLen );
			}
			OSNodeCreateValue( htitmp, "OpaqueDataPresent", (*p & 0x10) != 0 );
			if ( (*p & 0x10) != 0x00 ) {
				OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_ERROR, "Undefined value for OpaqueDataPresent, expected 0!" );
				TRACE3( "%s (%s): Undefined value for OpaqueDataPresent %d.\n", __FUNCTION__, m_sIFilename.c_str(), (*p & 0x10) );
			}
			OSNodeCreateValue( htitmp, "ErrorCorrectionLengthType: " + ToString( elt ) );
			if ( elt != 0x00 ) { // defined for future use
				OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_ERROR, "Undefined value for ErrorCorrectionLengthType, expected 0!" );
				TRACE3( "%s (%s): Undefined value for ErrorCorrectionLengthType %u.\n", __FUNCTION__, m_sIFilename.c_str(), elt );
			}
			OSNodeCreateValue( htitmp, "ErrorCorrectionPresent", (*p & 0x80) != 0 );
			if ( nErrorCorrectionLen > 0 ) {
				htitmp = OSNodeCreateValue( htiec, "ErrorCorrectionData (" + ToString( nErrorCorrectionLen ) + ")" );
				nLength += sizeof( BYTE );
				if ( !ReadBytes( p, sizeof( BYTE ), hti ) )
					return false;
				s = "Type: " + ToString( *p & 0x0f );
				bool bUncorrected = false;
				switch ( *p & 0x0f ) {
				case 0x00:
					s += " (uncorrected)";
					bUncorrected = true;
					break;
				case 0x01:
					s += " (xor'd)";
					break;
				case 0x02:
					s += " (parity)";
					break;
				default:
					s += " (unknown)";
					TRACE3( "%s (%s): Undefined value for EC Type %d.\n", __FUNCTION__, m_sIFilename.c_str(), (*p & 0x0f) );
					break;
				}
				OSNodeCreateValue( htitmp, s );
				OSNodeCreateValue( htitmp, "Number: " + ToString( (*p & 0xf0)>>4 ) );
				if ( bUncorrected && (*p & 0xf0) != 0x00 || !bUncorrected && (*p & 0xf0) == 0x00 ) {
					OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_ERROR, "Undefined value for EC Number!" );
					TRACE3( "%s (%s): Undefined value for EC Number %d.\n", __FUNCTION__, m_sIFilename.c_str(), (*p & 0xf0)>>4 );
				}
				nLength += sizeof( BYTE );
				if ( !ReadBytes( p, sizeof( BYTE ), hti ) )
					return false;
				OSNodeCreateValue( htitmp, "Cycle: " + ToString( *p ) );
				if ( bUncorrected && *p != 0x00 || !bUncorrected && *p == 0x00 ) {
					OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_ERROR, "Undefined value for EC Cycle!" );
					TRACE3( "%s (%s): Undefined value for EC Cycle %u.\n", __FUNCTION__, m_sIFilename.c_str(), *p );
				}
				if ( nErrorCorrectionLen > 2 ) {
					nLength += nErrorCorrectionLen - 2;
					BYTE* pError = new BYTE[nErrorCorrectionLen - 2u];
					htitmp = OSNodeCreateValue( htiec, "Additional Data" );
					ReadDumpBytes( pError, nErrorCorrectionLen - 2u, (Settings.nVerbosity >= 5 ? htitmp : 0) );
					delete[] pError;
				}
			} // Error Correction Data
			nLength += sizeof( BYTE );
			if ( !ReadBytes( p, sizeof( BYTE ), hti ) )
				return false;
		}
		hti = OSNodeCreate( hti, GetReadPos(), "PayloadParsingInformation" );
		BYTE ltf = *p;
		s = "LengthTypeFlags: 0x" + ToHexString( *p );
		htitmp = OSNodeCreateValue( hti, s );
		OSNodeCreateValue( htitmp, "MultiplePayloadsPresent", ((ltf & 0x01) != 0) );
		OSNodeCreateValue( htitmp, "SequenceType: " + ToString( (ltf & 0x06)>>1 ) );
		if ( (ltf & 0x06)>>1 != 0x00 ) {
			OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_ERROR, "Undefined value for SequenceType, expected 0!" );
			ReadDumpErrorContext( 128, hti );
			TRACE3( "%s (%s): Undefined value for SequenceType %d.\n", __FUNCTION__, m_sIFilename.c_str(), (ltf & 0x06)>>1 );
		}
		OSNodeCreateValue( htitmp, "PaddingLengthType: " + ToString( (ltf & 0x18)>>3 ) );
		OSNodeCreateValue( htitmp, "PacketLengthType: " + ToString( (ltf & 0x60)>>5 ) );
		OSNodeCreateValue( htitmp, "ErrorCorrectionPresent", ((ltf & 0x80) != 0) );
		if ( (ltf & 0x80) != 0 ) { // soll eigentlich ignoriert werden, dieses Bit, wenn Error Correction Data vorhanden ist
			OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_ERROR, "Undefined value for ErrorCorrectionPresent, expected 0!" );
			TRACE3( "%s (%s): Undefined value for ErrorCorrectionPresent %d.\n", __FUNCTION__, m_sIFilename.c_str(), (ltf & 0x80) );
		}
		nLength += sizeof( BYTE );
		if ( !ReadBytes( p, sizeof( BYTE ), hti ) )
			return false;
		BYTE pf = *p;
		s = "PropertyFlags: 0x" + ToHexString( *p );
		htitmp = OSNodeCreateValue( hti, s );
		OSNodeCreateValue( htitmp, "ReplicatedDataLengthType: " + ToString( (*p & 0x03)>>0 ) );
		if ( (*p & 0x03)>>0 != 0x01 ) {
			OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_ERROR, "Undefined value for ReplicatedDataLengthType, expected 1!" );
			TRACE3( "%s (%s): Undefined value for ReplicatedDataLengthType %d.\n", __FUNCTION__, m_sIFilename.c_str(), (*p & 0x03)>>0 );
		}
		OSNodeCreateValue( htitmp, "OffsetIntoMediaObjectLengthType: " + ToString( (*p & 0x0c)>>2 ) );
		if ( (*p & 0x0c)>>2 != 0x03 ) {
			OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_ERROR, "Undefined value for OffsetIntoMediaObjectLengthType, expected 3!" );
			TRACE3( "%s (%s): Undefined value for OffsetIntoMediaObjectLengthType %d.\n", __FUNCTION__, m_sIFilename.c_str(), (*p & 0x0c)>>2 );
		}
		OSNodeCreateValue( htitmp, "MediaObjectNumberLengthType: " + ToString( (*p & 0x30)>>4 ) );
		if ( (*p & 0x30)>>4 != 0x01 ) {
			OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_ERROR, "Undefined value for OffsetIntoMediaObjectNumberLengthType, expected 1!" );
			TRACE3( "%s (%s): Undefined value for Offset Into Media Object Number Length Type %d.\n", __FUNCTION__, m_sIFilename.c_str(), (*p & 0x30)>>4 );
		}
		OSNodeCreateValue( htitmp, "StreamNumberLengthType: " + ToString( (*p & 0xc0)>>6 ) );
		if ( (*p & 0xc0)>>6 != 0x01 ) {
			OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_ERROR, "Undefined value for StreamNumberLengthType, expected 1!" );
			TRACE3( "%s (%s): Undefined value for StreamNumberLengthType %d.\n", __FUNCTION__, m_sIFilename.c_str(), (*p & 0xc0)>>6 );
		}
		DWORD nPacketLen = 0;
		switch ( (ltf & 0x60)>>5 ) {
		case 0: // does not exist
			s = "PacketLength: not existing";
			break;
		case 1: // BYTE
			nLength += sizeof( BYTE );
			if ( !ReadBytes( p, sizeof( BYTE ), hti ) )
				return false;
			nPacketLen = *reinterpret_cast<const BYTE*>( p );
			s = "PacketLength: " + ToString( nPacketLen );
			break;
		case 2: // WORD
			nLength += sizeof( WORD );
			if ( !ReadBytes( p, sizeof( WORD ), hti ) )
				return false;
			nPacketLen = *reinterpret_cast<const WORD*>( p );
			s = "PacketLength: " + ToString( nPacketLen );
			break;
		case 3: // DWORD
			nLength += sizeof( DWORD );
			if ( !ReadBytes( p, sizeof( DWORD ), hti ) )
				return false;
			nPacketLen = *reinterpret_cast<const DWORD*>( p );
			s = "PacketLength: " + ToString( nPacketLen );
			break;
		}
		OSNodeCreateValue( hti, s );
		switch ( (ltf & 0x06)>>1 ) {
		case 0: // does not exist
			s = "Sequence: not existing";
			break;
		case 1: // BYTE
			nLength += sizeof( BYTE );
			if ( !ReadBytes( p, sizeof( BYTE ), hti ) )
				return false;
			s = "Sequence: " + ToString( *reinterpret_cast<const BYTE*>( p ) );
			break;
		case 2: // WORD
			nLength += sizeof( WORD );
			if ( !ReadBytes( p, sizeof( WORD ), hti ) )
				return false;
			s = "Sequence: " + ToString( *reinterpret_cast<const WORD*>( p ) );
			break;
		case 3: // DWORD
			nLength += sizeof( DWORD );
			if ( !ReadBytes( p, sizeof( DWORD ), hti ) )
				return false;
			s = "Sequence: " + ToString( *reinterpret_cast<const DWORD*>( p ) );
			break;
		}
		OSNodeCreateValue( hti, s );
		DWORD nPaddingLen = 0;
		switch ( (ltf & 0x18)>>3 ) {
		case 0: // does not exist
			s = "PaddingLength: not existing";
			break;
		case 1: // BYTE
			nLength += sizeof( BYTE );
			if ( !ReadBytes( p, sizeof( BYTE ), hti ) )
				return false;
			nPaddingLen = *reinterpret_cast<const BYTE*>( p );
			s = "PaddingLength: " + ToString( nPaddingLen );
			break;
		case 2: // WORD
			nLength += sizeof( WORD );
			if ( !ReadBytes( p, sizeof( WORD ), hti ) )
				return false;
			nPaddingLen = *reinterpret_cast<const WORD*>( p );
			s = "PaddingLength: " + ToString( nPaddingLen );
			break;
		case 3: // DWORD
			nLength += sizeof( DWORD );
			if ( !ReadBytes( p, sizeof( DWORD ), hti ) )
				return false;
			nPaddingLen = *reinterpret_cast<const DWORD*>( p );
			s = "PaddingLength: " + ToString( nPaddingLen );
			break;
		}
		OSNodeCreateValue( hti, s );
		nLength += sizeof( DWORD );
		if ( !ReadBytes( p, sizeof( DWORD ), hti ) )
			return false;
		s = "SendTime (1ms): " + ToString( *reinterpret_cast<const DWORD*>( p ) );
		OSNodeCreateValue( hti, s );
		nLength += sizeof( WORD );
		if ( !ReadBytes( p, sizeof( WORD ), hti ) )
			return false;
		s = "Duration (1ms): " + ToString( *reinterpret_cast<const WORD*>( p ) );
		OSNodeCreateValue( hti, s );

		const DWORD nPktLen = (nPacketLen > 0 ? nPacketLen : nLengthCalc); // length of this packet
		if ( nPktLen == 0 ) {
			OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Packet length unknown (no Packet Length field, no fixed Data Packet Size), packet parsing stopped!" );
			break;
		}

		hti = OSNodeCreate( hti, GetReadPos(), "Payload" );
		BYTE pl = 0;
		WORD nNumberOfPayloads = 1;
		if ( (ltf & 0x01) != 0x00 ) { // Multiple Payload
			nLength += sizeof( BYTE );
			if ( !ReadBytes( p, sizeof( BYTE ), hti ) )
				return false;
			pl = *p;
			s = "PayloadFlags: 0x" + ToHexString( pl );
			htitmp = OSNodeCreateValue( hti, s );
			nNumberOfPayloads = pl & 0x3fu;
			OSNodeCreateValue( htitmp, "NumberOfPayloads: " + ToString( nNumberOfPayloads ) );
			if ( nNumberOfPayloads == 0 ) {
				OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_ERROR, "Undefined value for NumberOfPayloads, expected > 0!" );
				TRACE3( "%s (%s): Undefined value for NumberOfPayloads %u.\n", __FUNCTION__, m_sIFilename.c_str(), nNumberOfPayloads );
			}
			OSNodeCreateValue( htitmp, "PayloadLengthType: " + ToString( (pl & 0xc0)>>6 ) );
			if ( (pl & 0xc0)>>6 != 2 ) {
				OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_ERROR, "Undefined value for PayloadLengthType, expected 2!" );
				TRACE3( "%s (%s): Undefined value for PayloadLengthType %d.\n", __FUNCTION__, m_sIFilename.c_str(), (pl & 0xc0)>>6 );
			}
		}

		if ( nLength != GetReadPos() - pos1 && GetReadPos() < GetReadFileSize() ) { // at the end of the file "File ends prematurely" was already reported
			OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_WARNING, "Packet header length mismatch (" + ToString( nLength ) + " parsed, " + ToString( GetReadPos() - pos1 ) + " read)!" );
			nLength = (DWORD)(GetReadPos() - pos1);
		}

		int htiorg2 = hti;
		for ( WORD j = 0; j < nNumberOfPayloads; ++j ) {
			hti = OSNodeCreate( htiorg2, GetReadPos(), "Payload #" + ToString( j + 1 ) + "/" + ToString( nNumberOfPayloads ), "Payloads", (nPacketLen > 0 ? nPacketLen : nPktLen/nNumberOfPayloads) ); // TODO das stimmt so nicht ganz: nPktLen/nNumberOfPayloads
			nLength += sizeof( BYTE );
			if ( !ReadBytes( p, sizeof( BYTE ), hti ) )
				return false;
			const BYTE nStreamNumber = (BYTE)(*p & 0x7f);
			s = "StreamNumber: 0x" + ToHexString( *reinterpret_cast<const BYTE*>( p ) );
			htitmp = OSNodeCreateValue( hti, s );
			OSNodeCreateValue( htitmp, "StreamNumber: " + ToString( *p & 0x7f ) );
			OSNodeCreateValue( htitmp, "Keyframe", ((*p & 0x80) != 0) );
			if ( (*p & 0x80) != 0 )
				OSNodeAppendImportant( hti );

			switch ( (pf & 0x30)>>4 ) {
			case 0: // does not exist
				s = "MediaObjectNumber: not existing";
				break;
			case 1: // BYTE
				nLength += sizeof( BYTE );
				if ( !ReadBytes( p, sizeof( BYTE ), hti ) )
					return false;
				s = "MediaObjectNumber: " + ToString( *reinterpret_cast<const BYTE*>( p ) );
				break;
			case 2: // WORD
				nLength += sizeof( WORD );
				if ( !ReadBytes( p, sizeof( WORD ), hti ) )
					return false;
				s = "MediaObjectNumber: " + ToString( *reinterpret_cast<const WORD*>( p ) );
				break;
			case 3: // DWORD
				nLength += sizeof( DWORD );
				if ( !ReadBytes( p, sizeof( DWORD ), hti ) )
					return false;
				s = "MediaObjectNumber: " + ToString( *reinterpret_cast<const DWORD*>( p ) );
				break;
			}
			OSNodeCreateValue( hti, s );
			switch ( (pf & 0x0c)>>2 ) {
			case 0: // does not exist
				s = "OffsetIntoMediaObject: not existing";
				break;
			case 1: // BYTE
				nLength += sizeof( BYTE );
				if ( !ReadBytes( p, sizeof( BYTE ), hti ) )
					return false;
				s = "OffsetIntoMediaObject: " + ToString( *reinterpret_cast<const BYTE*>( p ) );
				break;
			case 2: // WORD
				nLength += sizeof( WORD );
				if ( !ReadBytes( p, sizeof( WORD ), hti ) )
					return false;
				s = "OffsetIntoMediaObject: " + ToString( *reinterpret_cast<const WORD*>( p ) );
				break;
			case 3: // DWORD
				nLength += sizeof( DWORD );
				if ( !ReadBytes( p, sizeof( DWORD ), hti ) )
					return false;
				s = "OffsetIntoMediaObject: " + ToString( *reinterpret_cast<const DWORD*>( p ) );
				break;
			}
			OSNodeCreateValue( hti, s );
			DWORD rdl = 0;
			switch ( (pf & 0x03)>>0 ) {
			case 0: // does not exist
				rdl = 0;
				s = "ReplicatedDataLength: not existing";
				break;
			case 1: // BYTE
				nLength += sizeof( BYTE );
				if ( !ReadBytes( p, sizeof( BYTE ), hti ) )
					return false;
				rdl = *reinterpret_cast<const BYTE*>( p );
				s = "ReplicatedDataLength: " + ToString( rdl );
				break;
			case 2: // WORD
				nLength += sizeof( WORD );
				if ( !ReadBytes( p, sizeof( WORD ), hti ) )
					return false;
				rdl = *reinterpret_cast<const WORD*>( p );
				s = "ReplicatedDataLength: " + ToString( rdl );
				break;
			case 3: // DWORD
				nLength += sizeof( DWORD );
				if ( !ReadBytes( p, sizeof( DWORD ), hti ) )
					return false;
				rdl = *reinterpret_cast<const DWORD*>( p );
				s = "ReplicatedDataLength: " + ToString( rdl );
				break;
			}
			nLength += rdl;
			if ( rdl == 1 )
				s += " (compressed; OffsetIntoMediaObject is PresentationTime)";
			htitmp = OSNodeCreateValue( hti, s );
			if ( rdl > 1 && rdl < 8 ) {
				OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_ERROR, "Undefined value for ReplicatedDataLength, expected 0,1,>=8!" );
				TRACE3( "%s (%s): Undefined value for ReplicatedDataLength %u.\n", __FUNCTION__, m_sIFilename.c_str(), rdl );
			}
			DWORD nPayloadLen = 0; // must be DWORD!
			if ( rdl == 1 ) { // compressed
				if ( !ReadBytes( p, sizeof( BYTE ), hti ) )
					return false;
				OSNodeCreateValue( htitmp, "PresentationTimeDelta: " + ToString( *p ) );
			} else if ( rdl >= 8 ) {
				if ( !ReadBytes( &nPayloadLen, sizeof( DWORD ), hti ) )
					return false;
				const bool bSubtract = ((QWORD)nPayloadLen + rdl > nPktLen && nPayloadLen >= rdl);
				OSNodeCreateValue( htitmp, "RD: SizeOfMediaObject: " + ToString( nPayloadLen ) + (bSubtract ? " (-" + ToString( rdl ) + ")" : "") );
				if ( bSubtract )
					nPayloadLen -= rdl;
				if ( !ReadBytes( p, sizeof( DWORD ), hti ) )
					return false;
				OSNodeCreateValue( htitmp, "RD: MediaObjectPresentationTime (1ms): " + ToString( *reinterpret_cast<DWORD*>( p ) ) );
				if ( rdl > 8 ) {
					if ( rdl - 8u <= 0xffffu && GetReadPos() + (rdl - 8u) <= GetReadFileSize() ) { // decode the Payload Extension Systems
						std::vector<BYTE> rd( rdl - 8u );
						if ( !ReadBytes( rd.data(), rdl - 8u, hti ) )
							return false;
						DumpPayloadExtensions( htitmp, nStreamNumber, rd.data(), rdl - 8u );
					} else if ( !ReadSeekFwdDump( rdl - 8u, (Settings.nVerbosity >= 5 ? htitmp : 0) ) )
						return false;
				}
			} else if ( rdl > 1 ) { // unknown length...
				if ( !ReadSeekFwdDump( rdl, (Settings.nVerbosity >= 5 ? htitmp : 0) ) )
					return false;
			}
			if ( (ltf & 0x01) != 0 ) { // Multiple Payload
				switch ( (pl & 0xc0)>>6 ) {
				case 0: // does not exist
					s = "PayloadLength: not existing";
					break;
				case 1: // BYTE
					nLength += sizeof( BYTE );
					if ( !ReadBytes( p, sizeof( BYTE ), hti ) )
						return false;
					nPayloadLen = *reinterpret_cast<const BYTE*>( p );
					s = "PayloadLength: " + ToString( nPayloadLen );
					break;
				case 2: // WORD
					nLength += sizeof( WORD );
					if ( !ReadBytes( p, sizeof( WORD ), hti ) )
						return false;
					nPayloadLen = *reinterpret_cast<const WORD*>( p );
					s = "PayloadLength: " + ToString( nPayloadLen );
					break;
				case 3: // DWORD
					nLength += sizeof( DWORD );
					if ( !ReadBytes( p, sizeof( DWORD ), hti ) )
						return false;
					nPayloadLen = *reinterpret_cast<const DWORD*>( p );
					s = "PayloadLength: " + ToString( nPayloadLen );
					break;
				}
				OSNodeCreateValue( hti, s );
				if ( nPayloadLen == 0 || nPayloadLen > (WORD)-1 ) {
					OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_ERROR, "Undefined value for PayloadLength, expected >0, <64k!" );
					TRACE3( "%s (%s): Undefined value for PayloadLength %u.\n", __FUNCTION__, m_sIFilename.c_str(), nPayloadLen );
				}
			}
			//    The number of bytes in this array can be calculated from the overall Packet Length field, and is equal to the Packet Length minus the packet header length, minus the payload header length (including Replicated Data), minus the Padding Length
			if ( nPayloadLen == 0 && nPacketLen > 0 )
				nPayloadLen = nPacketLen;
			if ( nPayloadLen > nPktLen || (nPayloadLen != nPktLen && (ltf & 0x01) == 0) ) {
				if ( (QWORD)nLength + nPaddingLen <= nPktLen )
					nPayloadLen = nPktLen - nLength - nPaddingLen;
				else {
					OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Packet header (" + ToString( nLength ) + ") and Padding (" + ToString( nPaddingLen ) + ") exceed the Packet Length " + ToString( nPktLen ) + "!" );
					nPayloadLen = 0;
				}
			}
			nLength += nPayloadLen;

			if ( rdl == 1 ) { // Compressed: sub-payloads, each with a BYTE length
				WORD k = 0;
				DWORD nRemaining = nPayloadLen;
				while ( nRemaining > 0 ) {
					if ( !ReadBytes( p, sizeof( BYTE ), hti ) )
						return false;
					--nRemaining; // length byte
					DWORD l = *p;
					htitmp = OSNodeCreate( hti, GetReadPos() - 1, "SubPacketData #" + ToString( k++ ), "", l );
					if ( l > nRemaining ) {
						OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_ERROR, "Sub-Payload length exceeds the remaining Payload Data " + ToString( nRemaining ) + "!" );
						l = nRemaining;
					}
					if ( !ReadSeekFwdDump( l, (Settings.nVerbosity >= 5 ? htitmp : 0) ) )
						return false;
					nRemaining -= l;
				}
			} else { // Not Compressed
				htitmp = OSNodeCreate( hti, GetReadPos(), "PacketData", "PAYLOAD", nPayloadLen );
				if ( !ReadSeekFwdDumpChecksum( nPayloadLen, m_nChecksum, (Settings.nVerbosity >= 5 ? htitmp : 0) ) )
					return false;
			}
		} // Payloads

		if ( nLength != GetReadPos() - pos1 && GetReadPos() < GetReadFileSize() ) { // at the end of the file "File ends prematurely" was already reported
			OSNodeCreateAlert( htiorg2, CIOService::EPRIORITY::EP_WARNING, "Packet length mismatch (" + ToString( nLength ) + " parsed, " + ToString( GetReadPos() - pos1 ) + " read)!" );
			nLength = (DWORD)(GetReadPos() - pos1);
		}
		if ( nLength < nPktLen )
			nPaddingLen = nPktLen - nLength;
		else if ( nLength > nPktLen )
			OSNodeCreateAlert( htiorg2, CIOService::EPRIORITY::EP_ERROR, "Length mismatch! (" +ToString( nLength ) + ", " + ToString( nPktLen ) + ")"  );

		OSNodeCreateValue( htiorg2, "PaddingBytes: " + ToString( nPaddingLen ) );
		if ( !ReadSeekFwdDump( nPaddingLen ) )
			return false;
	}

	if ( nLengthCalc > 0 ) // frame analysis of all data packets (video streams), media objects of the other streams
		AnalyzeVideoPackets( htiorg, nFilePos + 26, std::min<QWORD>( nFilePos + nSize, GetReadFileSize() ), nLengthCalc );
	const QWORD nRead = GetReadPos() - nFilePos;
	if ( nRead > nSize ) { // continue with the next object at the declared end of the Data Object
		OSNodeCreateAlert( htiorg, CIOService::EPRIORITY::EP_ERROR, "Data packets exceed the Data Object by " + ToString( nRead - nSize ) + " bytes!" );
		return ReadSeek( -(long long)(nRead - nSize) );
	}
	return ReadSeekFwdDump( nSize - nRead );
}

// --------------------------------------------------------------------------------------------------
bool CASFParser::DumpMarkerObject( int hti, DWORD nSize )
{
	static const DDEFV ddefv1 = {
		1, DDEFV::VDT_INFIX,
		(DWORD_PTR)"{4cfedb20-75f6-11cf-9c0f-00a0c90349cb}", "Reserved4", DDEFV::DESC::VDTV_VALUE,
	};
	static constexpr DDEFV ddefv2 = {
		1, DDEFV::VDT_INFIX,
		0, "standard", DDEFV::DESC::VDTV_VALUE,
	};
	static constexpr DDEF ddef = {
		13, "Marker", "{f487cd01-a951-11cf-8ee6-00c00c205365}", m_nMinHeaderSize, 0,
		DDEF::DESC::DT_GUID, 0, 4, "MarkerID", &ddefv1, nullptr,
		DDEF::DESC::DT_DWORD, 0, 3, "MarkersCount", nullptr, nullptr,
		DDEF::DESC::DT_WORD, 0, 4, "Alignment", nullptr, nullptr,
		DDEF::DESC::DT_WORD, 0, 4, "NameLength", nullptr, nullptr,
		DDEF::DESC::DT_UTF16STRING_LENGTHINBYTES, -1, 1, "Name", nullptr, nullptr,
		DDEF::DESC::DT_NODELOOP, 0, 0, "Markers", nullptr, nullptr,
		DDEF::DESC::DT_QWORD, 0, 3, "Offset", nullptr, nullptr,
		DDEF::DESC::DT_DURATION100NS, 0, 3, "PresentationTime (100ns)", nullptr, nullptr,
		DDEF::DESC::DT_WORD, 0, 4, "EntryLength", nullptr, nullptr,
		DDEF::DESC::DT_DWORD, 0, 3, "SendTime (1ms)", nullptr, nullptr,
		DDEF::DESC::DT_DWORD, DDEF::DESC::DTL_HEX, 3, "Flags", &ddefv2, nullptr,
		DDEF::DESC::DT_DWORD, 0, 4, "MarkerDescriptionLength", nullptr, nullptr,
		DDEF::DESC::DT_UTF16STRING_LENGTHINWORDS, -1, 1, "MarkerDescription", nullptr, nullptr,
		// LOOPEND
	};
	std::vector<BYTE> v;
	if ( !ReadObjectPayload( hti, nSize, v ) )
		return false;
	const DWORD n = nSize - m_nMinHeaderSize;
	const BYTE* p = v.data();
	DWORD nValid = n;
	if ( n >= 24 ) { // Name (length in bytes), Markers with MarkerDescription (length in WCHARs)
		DWORD nPos = 24;
		if ( IsUTF16LengthBad( GetLE16( p + 22 ), n - nPos ) )
			nValid = nPos;
		else {
			nPos += GetLE16( p + 22 );
			while ( n - nPos >= 30 ) {
				const DWORD nLength = GetLE32( p + nPos + 26 );
				if ( nLength >= 0x8000 || nLength > (n - nPos - 30) / 2 ) {
					nValid = nPos + 30;
					break;
				}
				nPos += 30 + nLength * 2;
			}
		}
	}
	return DumpObjectPrefix( hti, nSize, v, nValid, &ddef, Settings.nTraceMoviEntries );
}

bool CASFParser::DumpScriptCommandObject( int hti, DWORD nSize )
{
	static const DDEFV ddefv1 = {
		1, DDEFV::VDT_INFIX,
		(DWORD_PTR)"{4b1acbe3-100b-11d0-a39b-00a0c90348f6}", "Reserved3", DDEFV::DESC::VDTV_VALUE,
	};
	static constexpr DDEF ddef = {
		13, "Script Command", "{1efb1a30-0b62-11d0-a39b-00a0c90348f6}", 20, 0,
		DDEF::DESC::DT_GUID, 0, 4, "CommandID", &ddefv1, nullptr,
		DDEF::DESC::DT_WORD, 0, 3, "CommandsCount", nullptr, nullptr,
		DDEF::DESC::DT_WORD, 0, 3, "CommandTypesCount", nullptr, nullptr,
		DDEF::DESC::DT_NODELOOP, -1, 3, "CommandTypes", nullptr, nullptr,
		DDEF::DESC::DT_WORD, 0, 4, "CommandTypeNameLength", nullptr, nullptr,
		DDEF::DESC::DT_UTF16STRING_LENGTHINWORDS, -1, 3, "CommandTypeName", nullptr, nullptr,
		DDEF::DESC::DT_LOOPEND, 0, 0, "", nullptr, nullptr,
		DDEF::DESC::DT_NODELOOP, -6, 3, "Commands", nullptr, nullptr,
		DDEF::DESC::DT_DWORD, 0, 3, "PresentationTime", nullptr, nullptr,
		DDEF::DESC::DT_WORD, 0, 3, "TypeIndex", nullptr, nullptr,
		DDEF::DESC::DT_WORD, 0, 4, "CommandNameLength", nullptr, nullptr,
		DDEF::DESC::DT_UTF16STRING_LENGTHINWORDS, -1, 3, "CommandName", nullptr, nullptr,
		DDEF::DESC::DT_LOOPEND, 0, 0, "", nullptr, nullptr,
	};
	std::vector<BYTE> v;
	if ( !ReadObjectPayload( hti, nSize, v ) )
		return false;
	const DWORD n = nSize - m_nMinHeaderSize;
	const BYTE* p = v.data();
	DWORD nValid = n;
	if ( n >= 20 ) { // names with length in WCHARs
		const WORD nCommands = GetLE16( p + 16 );
		const WORD nTypes = GetLE16( p + 18 );
		DWORD nPos = 20;
		bool bOk = true;
		for ( WORD i = 0; i < nTypes && bOk && n - nPos >= 2; ++i ) {
			const DWORD nLength = GetLE16( p + nPos );
			if ( nLength >= 0x8000 || nLength > (n - nPos - 2) / 2 ) {
				nValid = nPos + 2;
				bOk = false;
			} else
				nPos += 2 + nLength * 2;
		}
		for ( WORD i = 0; i < nCommands && bOk && n - nPos >= 8; ++i ) {
			const DWORD nLength = GetLE16( p + nPos + 6 );
			if ( nLength >= 0x8000 || nLength > (n - nPos - 8) / 2 ) {
				nValid = nPos + 8;
				bOk = false;
			} else
				nPos += 8 + nLength * 2;
		}
	}
	return DumpObjectPrefix( hti, nSize, v, nValid, &ddef, Settings.nTraceMoviEntries );
}

bool CASFParser::DumpContentEncryptionObject( int hti, DWORD nSize )
{
	static constexpr DDEF ddef = {
		8, "Content Encryption", "{2211b3fb-bd23-11d2-b4b7-00a0c955fc6e}", 17, 0,
		DDEF::DESC::DT_DWORD, 0, 2, "SecretDataLength", nullptr, nullptr,
		DDEF::DESC::DT_BYTES, -1, 2, "SecretData", nullptr, nullptr,
		DDEF::DESC::DT_DWORD, 0, 4, "ProtectionTypeLength", nullptr, nullptr,
		DDEF::DESC::DT_BYTES, -1, 2, "ProtectionType", nullptr, nullptr, // TODO char
		DDEF::DESC::DT_DWORD, 0, 4, "KeyIDLength", nullptr, nullptr,
		DDEF::DESC::DT_BYTES, -1, 3, "KeyID", nullptr, nullptr,
		DDEF::DESC::DT_DWORD, 0, 4, "LicenseURLLength", nullptr, nullptr,
		DDEF::DESC::DT_BYTES, -1, 2, "LicenseURL", nullptr, nullptr,
	};
	return DumpObject( hti, nSize, &ddef );
}

bool CASFParser::DumpDigitalSignatureObject( int hti, DWORD nSize )
{
	static constexpr DDEFV ddefv = {
		1, DDEFV::VDT_INFIX,
		2, "standard", DDEFV::DESC::VDTV_VALUE,
	};
	static constexpr DDEF ddef = {
		3, "Digital Signature", "{2211b3fc-bd23-11d2-b4b7-00a0c955fc6e}", 8, 0,
		DDEF::DESC::DT_DWORD, 0, 2, "SignatureType", &ddefv, nullptr,
		DDEF::DESC::DT_DWORD, 0, 4, "SignatureDataLength", nullptr, nullptr,
		DDEF::DESC::DT_BYTES, -1, 4, "Signature Data", nullptr, nullptr,
	};
	return DumpObject( hti, nSize, &ddef );
}

bool CASFParser::DumpExtendedContentEncryptionObject( int hti, DWORD nSize )
{
	static constexpr DDEF ddef = {
		2, "Extended Content Encryption", "{298ae614-2622-4c17-b935-dae07ee9289c}", 5, 0,
		DDEF::DESC::DT_DWORD, 0, 2, "DataSize", nullptr, nullptr,
		DDEF::DESC::DT_UTF16STRING_LENGTHINBYTES, 0, 2, "Data", nullptr, nullptr,
//        DDEF::DESC::DT_BYTES, -1, 2, "Data", nullptr, nullptr,
	};
	std::vector<BYTE> v;
	if ( !ReadObjectPayload( hti, nSize, v ) )
		return false;
	const DWORD n = nSize - m_nMinHeaderSize;
	// Data is taken as UTF-16 up to the end of the object
	return DumpObjectPrefix( hti, nSize, v, (n >= 4 && IsUTF16LengthBad( n - 4, n - 4 ) ? 4 : n), &ddef );
}

bool CASFParser::DumpStreamBitratePropertiesObject( int hti, DWORD nSize )
{
	static constexpr DDEFV ddefv = {
		1, DDEFV::VDT_POSTFIX,
		0x007f, "StreamNumber", DDEFV::DESC::VDTV_BITVALUE
	};
	static constexpr DDEF ddef = {
		4, "Stream Bitrate Properties", "{7bf875ce-468d-11d1-8d82-006097c9a2b2}", 2, 0,
		DDEF::DESC::DT_WORD, 0, 3, "BitrateRecordsCount", nullptr, nullptr,
		DDEF::DESC::DT_NODELOOP, 0, 0, "BitrateRecords", nullptr, nullptr,
		DDEF::DESC::DT_WORD, DDEF::DESC::DTL_HEX, 2, "Flags", &ddefv, nullptr, // hex
		DDEF::DESC::DT_DWORD, 0, 0, "Average Bitrate", nullptr, nullptr,
		// LOOPEND
	};
	std::vector<BYTE> v;
	if ( !ReadObjectPayload( hti, nSize, v ) )
		return false;
	const DWORD n = nSize - m_nMinHeaderSize;
	const BYTE* p = v.data();
	if ( n >= 2 ) { // remember the bitrates for the Streams summary
		const WORD nCount = GetLE16( p );
		DWORD nPos = 2;
		for ( WORD i = 0; i < nCount && n - nPos >= 6; ++i, nPos += 6 ) {
			STREAMEXT& e = m_StreamExt[(WORD)(GetLE16( p + nPos ) & 0x7f)];
			e.bBitrate = true;
			e.nBitrate = GetLE32( p + nPos + 2 );
		}
	}
	return DumpObjectPrefix( hti, nSize, v, n, &ddef );
}

DWORD CASFParser::DumpTypeParserCallback( DWORD nSize, const BYTE* buffer, DWORD pos, int hti, const VALUE_STACK& vstack, DWORD nField, const std::string& sName ) const
{
	DWORD nLength = vstack[nField - 1].dw;
	if ( nLength > nSize ) {
		OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Value Length greater than remaining Size!" );
		nLength = nSize;
	}
	const DWORD nType = vstack[nField - 2].dw;
	if ( nLength == 0 ) { // empty value
		if ( nType >= 0x0002 && nType <= 0x0006 )
			OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_WARNING, "Value Length 0 for a fixed-size Data Type!" );
		DumpAttributeNameInfo( sName, hti );
		return 0;
	}
	const BYTE* const v = buffer + pos;
	bool bDumpBytes = false;
	switch ( nType ) {
	case 0x0000:
		OSNodeCreateValue( hti, "\"" + UTF16ToString( v, nLength ) + "\"" );
		break;
	case 0x0002:
		if ( nLength >= sizeof( bool ) )
			OSNodeCreateValue( hti, ToString( *reinterpret_cast<const bool*>( v ) ) );
		else
			bDumpBytes = true;
		break;
	case 0x0003:
		if ( nLength >= sizeof( DWORD ) )
			OSNodeCreateValue( hti, ToString( GetLE32( v ) ) );
		else
			bDumpBytes = true;
		break;
	case 0x0004:
		if ( nLength >= sizeof( QWORD ) )
			OSNodeCreateValue( hti, ToString( GetLE64( v ) ) );
		else
			bDumpBytes = true;
		break;
	case 0x0005:
		if ( nLength >= sizeof( WORD ) )
			OSNodeCreateValue( hti, ToString( GetLE16( v ) ) );
		else
			bDumpBytes = true;
		break;
	case 0x0006:
		if ( nLength >= sizeof( GUID ) )
			OSNodeCreateValue( hti, GuidToString( v ) );
		else
			bDumpBytes = true;
		break;
	default:
		TRACE3( "%s (%s): Undefined value for Dump Type %u.\n", __FUNCTION__, m_sIFilename.c_str(), nType );
		bDumpBytes = true;
		break;
	case 0x0001: // Byte Array
		if ( sName == "WM/Picture" )
			DumpWMPicture( v, nLength, hti );
		else
			bDumpBytes = true;
		break;
	}
	if ( bDumpBytes )
		DumpBytes( v, nLength, hti );
	DumpAttributeValueExtras( sName, nType, v, nLength, hti );
	DumpAttributeNameInfo( sName, hti );
	return nLength;
}

bool CASFParser::DumpExtendedContentDescriptionObject( int hti, DWORD nSize )
{
	static constexpr DDEF ddef = {
		7, "Extended Content Description", "{d2d0a440-e307-11d2-97f0-00a0c95ea850}", 2, 0,
		DDEF::DESC::DT_WORD, 0, 3, "ContentDescriptorsCount", nullptr, nullptr,
		DDEF::DESC::DT_NODELOOP, 0, 0, "ContentDescriptor", nullptr, nullptr,
		DDEF::DESC::DT_WORD, 0, 4, "DescriptorNameLength", nullptr, nullptr,
		DDEF::DESC::DT_UTF16STRING_LENGTHINBYTES, -1, 2, "DescriptorName", nullptr, nullptr,
		DDEF::DESC::DT_WORD, DDEF::DESC::DTL_HEX, 2, "DescriptorValueDataType", &ddefvType, nullptr,
		DDEF::DESC::DT_WORD, 0, 4, "DescriptorValueLength", nullptr, nullptr,
//        DDEF::DESC::DT_BYTES, -1, 2, "DescriptorValue", nullptr, nullptr,
		DDEF::DESC::DT_CALLBACK, 0, 2, "DescriptorValue", nullptr, nullptr,
		// LOOPEND
	};
	std::vector<BYTE> v;
	if ( !ReadObjectPayload( hti, nSize, v ) )
		return false;
	const DWORD n = nSize - m_nMinHeaderSize;
	const BYTE* p = v.data();
	DWORD nValid = n;
	for ( DWORD nPos = 2; n >= 2 && n - nPos >= 2; ) { // descriptors up to the end of the object, as Dump() does
		const DWORD nNameLength = GetLE16( p + nPos );
		if ( IsUTF16LengthBad( nNameLength, n - nPos - 2 ) ) {
			nValid = nPos + 2;
			break;
		}
		nPos += 2 + nNameLength;
		if ( n - nPos < 4 )
			break;
		const DWORD nValueLength = GetLE16( p + nPos + 2 );
		nPos += 4;
		if ( nValueLength > n - nPos )
			break;
		nPos += nValueLength;
	}
	return DumpObjectPrefix( hti, nSize, v, nValid, &ddef );
}

bool CASFParser::DumpCodecListObject( int hti, DWORD nSize )
{
	static const DDEFV ddefv1 =    {
		1, DDEFV::VDT_INFIX,
		(DWORD_PTR)"{86d15241-311d-11d0-a3a4-00a0c90348f6}", "Reserved2", DDEFV::DESC::VDTV_VALUE,
	};
	static constexpr DDEFV ddefv2 =    {
		3, DDEFV::VDT_INFIX,
		0x0001, "WMT_CODECINFO_VIDEO", DDEFV::DESC::VDTV_VALUE,
		0x0002, "WMT_CODECINFO_AUDIO", DDEFV::DESC::VDTV_VALUE,
		0xffff, "Undefined", DDEFV::DESC::VDTV_VALUE,
	};
	static constexpr DDEF ddef = {
		10, "Codec List", "{86d15240-311d-11d0-a3a4-00a0c90348f6}", 20, 0,
		DDEF::DESC::DT_GUID, 0, 4, "Codec ID", &ddefv1, nullptr,
		DDEF::DESC::DT_DWORD, 0, 3, "CodecEntriesCount", nullptr, nullptr,
		DDEF::DESC::DT_NODELOOP, 0, 0, "CodecEntries", nullptr, nullptr,
		DDEF::DESC::DT_WORD, DDEF::DESC::DTL_HEX, 2, "Type", &ddefv2, nullptr,
		DDEF::DESC::DT_WORD, 0, 4, "CodecNameLength", nullptr, nullptr,
		DDEF::DESC::DT_UTF16STRING_LENGTHINWORDS, -1, 2, "CodecName", nullptr, nullptr,
		DDEF::DESC::DT_WORD, 0, 4, "CodecDescriptionLength", nullptr, nullptr,
		DDEF::DESC::DT_UTF16STRING_LENGTHINWORDS, -1, 2, "CodecDescription", nullptr, nullptr,
		DDEF::DESC::DT_WORD, 0, 4, "CodecInformationLength", nullptr, nullptr,
		DDEF::DESC::DT_BYTES, -1, 2, "CodecInformation (Format/FourCC)", nullptr, nullptr,
		// LOOPEND
	};
	std::vector<BYTE> v;
	if ( !ReadObjectPayload( hti, nSize, v ) )
		return false;
	const DWORD n = nSize - m_nMinHeaderSize;
	const BYTE* p = v.data();
	DWORD nValid = n;
	if ( n >= 20 ) { // check the string lengths of all entries (as Dump(), up to the end of the object), remember the entries for the Streams summary
		const DWORD nCount = GetLE32( p + 16 );
		DWORD nPos = 20;
		for ( DWORD i = 0; n - nPos >= 4; ++i ) {
			CODECENTRY e;
			e.nType = GetLE16( p + nPos );
			DWORD nLength = GetLE16( p + nPos + 2 ); // in WCHARs
			nPos += 4;
			if ( nLength >= 0x8000 || nLength > (n - nPos) / 2 ) {
				nValid = nPos;
				break;
			}
			e.sName = UTF16ToString( p + nPos, nLength * 2 );
			nPos += nLength * 2;
			if ( n - nPos < 2 )
				break;
			nLength = GetLE16( p + nPos );
			nPos += 2;
			if ( nLength >= 0x8000 || nLength > (n - nPos) / 2 ) {
				nValid = nPos;
				break;
			}
			e.sDescription = UTF16ToString( p + nPos, nLength * 2 );
			nPos += nLength * 2;
			if ( n - nPos < 2 )
				break;
			nLength = GetLE16( p + nPos );
			nPos += 2;
			if ( nLength > n - nPos )
				break;
			nPos += nLength;
			if ( i < nCount )
				m_CodecEntries.push_back( e );
		}
	}
	return DumpObjectPrefix( hti, nSize, v, nValid, &ddef );
}


/*virtual*/ DWORD CASFParser::ParserCallback( const std::string& sGuid, DWORD nSize, const BYTE *buffer, DWORD pos, int hti, const VALUE_STACK& vstack, DWORD nField ) const
{
	// nSize: length of the field from its length field (may be 0), or the remaining data for fields of open length
	if ( sGuid == "{b7dc0791-a9b7-11cf-8ee6-00c00c205365}" ) // Stream Properties: Type-Specific Data
		return (nSize == 0 ? 0 : DumpStreamPropertiesObjectParserCallback( nSize, buffer, pos, hti, vstack ));
	else if ( sGuid == "{d2d0a440-e307-11d2-97f0-00a0c95ea850}" ) // Extended Content Description: NameLength, Name, DataType, ValueLength, Value
		return DumpTypeParserCallback( nSize, buffer, pos, hti, vstack, nField, vstack[nField - 3].s );
	else if ( sGuid == "{44231c94-9498-49d1-a141-1d134e457054}" || // Matadata Library
		sGuid == "{c5f8cbea-5baf-4877-8467-aa8c44fa4cca}" ) // Metadata: NameLength, DataType, DataLength, Name, Data
		return DumpTypeParserCallback( nSize, buffer, pos, hti, vstack, nField - 1, vstack[nField - 1].s );
	else if ( sGuid == "{43058533-6981-49e6-9b74-ad12cb86d58c}" ) // Advanced Content Encryption: EncryptedObjectID, Data
		return DumpAdvancedContentEncryptionCallback( nSize, buffer, pos, hti, vstack, nField );
	else if ( sGuid == "{14e6a5cb-c672-4332-8399-a96952065b5a}" ) { // Extended Stream Properties: embedded Stream Properties Object (optional)
		if ( nSize == 0 )
			return 0;
		else if ( nSize > m_nMinHeaderSize )
			DumpStreamPropertiesObject( hti, nSize, buffer + pos + m_nMinHeaderSize );
		else {
			OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Embedded Stream Properties Object too small!" );
			DumpBytes( buffer + pos, nSize, hti );
		}
		return nSize;
	}
	TRACE3( "%s (%s): Undefined value for GUID %s.\n", __FUNCTION__, m_sIFilename.c_str(), sGuid.c_str() );
	return 0;
}

DWORD CASFParser::DumpAdvancedContentEncryptionCallback( DWORD nSize, const BYTE* buffer, DWORD pos, int hti, const VALUE_STACK& vstack, DWORD nField ) const
{
	if ( nSize == 0 )
		return 0;
	const BYTE* const p = buffer + pos;
	if ( nField == 8 ) { // EncryptedObjectID, interpreted by EncryptedObjectIDType
		if ( vstack[nField - 2].dw == 1 ) { // ASF stream numbers (WORD), 0x0000 = all streams
			std::string s;
			for ( DWORD i = 0; nSize >= 2 && i <= nSize - 2; i += 2 ) {
				const WORD w = GetLE16( p + i );
				s += (s.empty() ? "" : ", ") + (w == 0 ? std::string( "0x0000 (all streams)" ) : "Stream #" + ToString( w ));
			}
			if ( !s.empty() )
				OSNodeCreateValue( hti, "Streams: " + s );
			if ( nSize % 2 != 0 ) {
				OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "EncryptedObjectIDLength odd, expected WORD stream numbers!" );
				DumpBytes( p + nSize - 1, 1, hti );
			}
		} else
			OSNodeCreateValue( hti, BytesToHex( p, nSize ) );
		return nSize;
	}
	// Data
	if ( nSize >= 6 && GetLE32( p ) == nSize ) // looks like a PlayReady Object
		DumpPlayReadyObjectData( p, nSize, hti );
	else
		DumpBytes( p, nSize, hti );
	return nSize;
}
DWORD CASFParser::DumpStreamPropertiesObjectParserCallback( DWORD nSize, const BYTE *buffer, DWORD pos, int hti, const VALUE_STACK& /*vstack*/ ) const
{
	std::string guid = ToString( *reinterpret_cast<const GUID*>( buffer ) ); // StreamType GUID am Packetanfang abfragen...
	if ( guid == "{bc19efc0-5b4d-11cf-a8fd-00805f5c442b}" ) { // Video
		static constexpr DDEFV ddefv1 =	{
			1, DDEFV::VDT_INFIX,
			0x02, "standard", DDEFV::DESC::VDTV_VALUE,
		};
		static constexpr DDEF ddef = {
			4, nullptr, nullptr, 11, 11,
			DDEF::DESC::DT_DWORD, 0, 2, "EncodedImageWidth", nullptr, nullptr,
			DDEF::DESC::DT_DWORD, 0, 2, "EncodedImageHeight", nullptr, nullptr,
			DDEF::DESC::DT_BYTE, DDEF::DESC::DTL_HEX, 4, "ReservedFlags", &ddefv1, nullptr,
			DDEF::DESC::DT_WORD, 0, 2, "FormatDataSize", nullptr, nullptr,
		};
		hti = OSNodeCreate( hti, GetReadPos() - nSize, "Video", guid, nSize );
		if ( Dump( hti, nSize, buffer + pos, (nSize < 11 ? nSize : 11), nSize, &ddef ) != 11 )
			return nSize;
		DWORD nWidth = 0, nHeight = 0;
		DumpBitmapinfo( nWidth, nHeight, nSize - 11, buffer, pos + 11, hti, true ); // alerts missing data itself
		if ( nSize - 11 >= 40 ) { // BITMAPINFOHEADER, followed by the codec private data
			const BYTE* bih = buffer + pos + 11;
			DumpVideoCodecPrivate( GetLE32( bih + 16 ), bih + 40, nSize - 11 - 40, hti, pos >= 50 ? (int)(GetLE16( buffer + 48 ) & 0x7f) : -1 );
		}
		return nSize;
	} else if ( guid == "{f8699e40-5b4d-11cf-a8fd-00805f5c442b}" ) { // Audio: WAVEFORMATEX
		static constexpr DDEF ddef = {
			7, nullptr, nullptr, 18, 18,
			DDEF::DESC::DT_WORD, DDEF::DESC::DTL_HEX, 2, "CodecID / FormatTag", &ddefvWaveFormatTag, nullptr,
			DDEF::DESC::DT_WORD, 0, 2, "NumberOfChannels", nullptr, nullptr,
			DDEF::DESC::DT_DWORD, 0, 2, "SamplesPerSecond", nullptr, nullptr,
			DDEF::DESC::DT_DWORD, 0, 2, "AverageNumberOfBytesPerSecond", nullptr, nullptr,
			DDEF::DESC::DT_WORD, 0, 3, "BlockAlignment", nullptr, nullptr,
			DDEF::DESC::DT_WORD, 0, 2, "BitsPerSample", nullptr, nullptr,
			DDEF::DESC::DT_WORD, 0, 3, "CodecSpecificDataSize", nullptr, nullptr,
		};
		hti = OSNodeCreate( hti, GetReadPos() - nSize, "Audio", guid, nSize );
		Dump( hti, nSize, buffer + pos, (nSize < 18 ? nSize : 18), nSize, &ddef );
		if ( nSize >= 18 ) {
			const WORD nCodecSpecificDataSize = GetLE16( buffer + pos + 16 );
			const DWORD nAvailable = nSize - 18;
			if ( nCodecSpecificDataSize > nAvailable )
				OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "CodecSpecificDataSize exceeds Type-Specific Data, available " + ToString( nAvailable ) + "!" );
			DumpWaveFormatExtra( GetLE16( buffer + pos ), buffer + pos + 18, (nCodecSpecificDataSize < nAvailable ? nCodecSpecificDataSize : nAvailable), hti );
			if ( nCodecSpecificDataSize < nAvailable ) {
				const int htitmp = OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_WARNING, "Additional Data " + ToString( nAvailable - nCodecSpecificDataSize ) );
				DumpBytes( buffer + pos + 18 + nCodecSpecificDataSize, nAvailable - nCodecSpecificDataSize, htitmp );
			}
		}
		return nSize;
	} else { // Command, JFIF, Degradable JPEG, File Transfer, Binary: bytes only
		const char* sType = (guid == "{59dacfc0-59e6-11d0-a3ac-00a0c90348f6}" ? "Command"
			: guid == "{b61be100-5b4e-11cf-a8fd-00805f5c442b}" ? "JFIF"
			: guid == "{35907de0-e415-11cf-a917-00805f5c442b}" ? "Degradable JPEG"
			: guid == "{91bd222c-f21c-497a-8b6d-5aa86bfc0185}" ? "File Transfer"
			: guid == "{3afb65e2-47ef-40f2-ac2c-70a90d71d343}" ? "Binary" : "Undefined");
		hti = OSNodeCreate( hti, GetReadPos() - nSize + pos, sType, guid, nSize );
		DumpBytes( buffer + pos, nSize, hti );
		return nSize;
	}
}

bool CASFParser::DumpStreamPropertiesObject( int hti, DWORD nSize ) const
{
	if ( nSize < m_nMinHeaderSize ) {
		OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Object Size smaller than Header Size!" );
		return false;
	}
	nSize -= m_nMinHeaderSize;
	std::vector<BYTE> p( nSize );
	if ( nSize > 0 && !ReadBytes( p.data(), nSize, hti ) )
		return false;
	return DumpStreamPropertiesObject( hti, nSize + m_nMinHeaderSize, p.data() );
}

bool CASFParser::DumpStreamPropertiesObject( int hti, DWORD nSize, const BYTE* buffer ) const
{
	static const DDEFV ddefv1 =	{
		7, DDEFV::VDT_INFIX,
		(DWORD_PTR)"{bc19efc0-5b4d-11cf-a8fd-00805f5c442b}", "Video", DDEFV::DESC::VDTV_VALUE,
		(DWORD_PTR)"{f8699e40-5b4d-11cf-a8fd-00805f5c442b}", "Audio", DDEFV::DESC::VDTV_VALUE,
		(DWORD_PTR)"{59dacfc0-59e6-11d0-a3ac-00a0c90348f6}", "Command", DDEFV::DESC::VDTV_VALUE,
		(DWORD_PTR)"{b61be100-5b4e-11cf-a8fd-00805f5c442b}", "JFIF", DDEFV::DESC::VDTV_VALUE,
		(DWORD_PTR)"{35907de0-e415-11cf-a917-00805f5c442b}", "Degradable JPEG", DDEFV::DESC::VDTV_VALUE,
		(DWORD_PTR)"{91bd222c-f21c-497a-8b6d-5aa86bfc0185}", "File Transfer", DDEFV::DESC::VDTV_VALUE,
		(DWORD_PTR)"{3afb65e2-47ef-40f2-ac2c-70a90d71d343}", "Binary", DDEFV::DESC::VDTV_VALUE,
		
	};
	static const DDEFV ddefv2 =	{
		3, DDEFV::VDT_INFIX,
		(DWORD_PTR)"{20fb5700-5b55-11cf-a8fd-00805f5c442b}", "None", DDEFV::DESC::VDTV_VALUE,
		(DWORD_PTR)"{bfc3cd50-618f-11cf-8bb2-00aa00b4e220}", "Spread", DDEFV::DESC::VDTV_VALUE,
		(DWORD_PTR)"{49f1a440-4ece-11d0-a3ac-00a0c90348f6}", "Signature (undocumented)", DDEFV::DESC::VDTV_VALUE,
	};
	static constexpr DDEFV ddefv3 =	{
		2, DDEFV::VDT_POSTFIX,
		0x8000, "Encryption", DDEFV::DESC::VDTV_BITFIELD,
		0x007f, "StreamNumber", DDEFV::DESC::VDTV_BITVALUE,
	};
	if ( nSize < m_nMinHeaderSize + sizeof( GUID ) + sizeof( GUID ) ) {
		OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Stream Properties Object too small!" );
		return false;
	}
	if ( nSize - m_nMinHeaderSize >= 50 ) { // remember stream number, type and format for the Streams summary
		const std::string sType = GuidToString( buffer );
		STREAMINFO si;
		si.nStreamNumber = (WORD)(GetLE16( buffer + 48 ) & 0x7f);
		si.nType = (WORD)(sType == "{bc19efc0-5b4d-11cf-a8fd-00805f5c442b}" ? 1 : sType == "{f8699e40-5b4d-11cf-a8fd-00805f5c442b}" ? 2 : 0);
		si.sType = (si.nType == 1 ? "Video" : si.nType == 2 ? "Audio"
			: sType == "{59dacfc0-59e6-11d0-a3ac-00a0c90348f6}" ? "Command"
			: sType == "{b61be100-5b4e-11cf-a8fd-00805f5c442b}" ? "JFIF"
			: sType == "{35907de0-e415-11cf-a917-00805f5c442b}" ? "Degradable JPEG"
			: sType == "{91bd222c-f21c-497a-8b6d-5aa86bfc0185}" ? "File Transfer"
			: sType == "{3afb65e2-47ef-40f2-ac2c-70a90d71d343}" ? "Binary" : "Undefined");
		const DWORD nAvailable = nSize - m_nMinHeaderSize;
		if ( nAvailable >= 54 ) { // Type-Specific Data
			DWORD nLength = GetLE32( buffer + 40 );
			if ( nLength > nAvailable - 54 )
				nLength = nAvailable - 54;
			const BYTE* t = buffer + 54;
			if ( si.nType == 1 && nLength >= 8 ) {
				si.sFormat = ToString( GetLE32( t ) ) + "x" + ToString( GetLE32( t + 4 ) );
				if ( nLength >= 11 + 40 ) {
					const DWORD fcc = GetLE32( t + 11 + 16 );
					const std::string sName = GetVideoCodecName( fcc );
					si.sFormat += " " + FCCToString( fcc ) + (sName.empty() ? std::string() : " (" + sName + ")");
					if ( !m_VideoStreams.contains( si.nStreamNumber ) ) { // video frame analysis (AnalyzeVideoPackets) with the shared codec module
						std::shared_ptr<codec::CVideoStream> st = codec::CreateVideoStream( codec::VideoFromVfwFourCC( fcc ) );
						if ( st ) {
							if ( nLength > 11 + 40 )
								st->Config( std::span<const BYTE>( t + 11 + 40, nLength - 11 - 40 ), nullptr );
							st->SetContainerKeyName( "ASF payload key frame flag" );
							m_VideoStreams[si.nStreamNumber].p = st;
						}
					}
				}
			} else if ( si.nType == 2 && nLength >= 16 )
				si.sFormat = "FormatTag 0x" + ToHexString( GetLE16( t ) ) + ", " + ToString( GetLE16( t + 2 ) ) + " ch, " + ToString( GetLE32( t + 4 ) )
					+ " Hz, " + ToString( GetLE16( t + 14 ) ) + " bit";
		}
		bool bKnown = false;
		for ( const STREAMINFO& e : m_StreamInfos ) {
			if ( e.nStreamNumber == si.nStreamNumber )
				bKnown = true;
		}
		if ( !bKnown )
			m_StreamInfos.push_back( si );
	}
	if ( ToString( *(const GUID*)(buffer + 16) ) == "{bfc3cd50-618f-11cf-8bb2-00aa00b4e220}" ) {
		static constexpr DDEF ddef = {
			14, "Stream Properties", "{b7dc0791-a9b7-11cf-8ee6-00c00c205365}", 54, 0,
			DDEF::DESC::DT_GUID, 0, 2, "StreamType", &ddefv1, nullptr,
			DDEF::DESC::DT_GUID, 0, 4, "ErrorCorrectionType", &ddefv2, nullptr,
			DDEF::DESC::DT_QWORD, 0, 4, "TimeOffset", nullptr, nullptr,
			DDEF::DESC::DT_DWORD, 0, 4, "TypeSpecificDataLength", nullptr, nullptr,
			DDEF::DESC::DT_DWORD, 0, 4, "ErrorCorrectionDataLength", nullptr, nullptr, 
			DDEF::DESC::DT_WORD, DDEF::DESC::DTL_HEX, 2, "Flags", &ddefv3, nullptr, 
			DDEF::DESC::DT_DWORD, DDEF::DESC::DTL_HEX, 4, "SecurityID", nullptr, nullptr, 
			DDEF::DESC::DT_CALLBACK, -4, 3, "TypeSpecificData", nullptr, nullptr, 

			// Wenn Audio, dann null oder ASF_SPREAD_AUDIO und ErrorCorrectionData ist dann
			DDEF::DESC::DT_NODELOOP, -4, 3, "ErrorCorrectionData", nullptr, nullptr, // Ist nicht die Anzahl da keine Loop, macht aber nichts...
			DDEF::DESC::DT_BYTE, 0, 3, "Span", nullptr, nullptr,
			DDEF::DESC::DT_WORD, 0, 3, "VirtualPacketLength", nullptr, nullptr,
			DDEF::DESC::DT_WORD, 0, 3, "VirtualChunkLength", nullptr, nullptr,
			DDEF::DESC::DT_WORD, 0, 3, "SilenceDataLength", nullptr, nullptr, // should be 1
			DDEF::DESC::DT_BYTES, -1, 3, "SilenceData", nullptr, nullptr,
		};
		return (Dump( hti, nSize, buffer, nSize - m_nMinHeaderSize, nSize, &ddef ) == nSize - m_nMinHeaderSize);
	} else {
		static constexpr DDEF ddef = {
			9, "Stream Properties", "{b7dc0791-a9b7-11cf-8ee6-00c00c205365}", 54, 0,
			DDEF::DESC::DT_GUID, 0, 2, "StreamType", &ddefv1, nullptr,
			DDEF::DESC::DT_GUID, 0, 4, "ErrorCorrectionType", &ddefv2, nullptr,
			DDEF::DESC::DT_QWORD, 0, 4, "TimeOffset", nullptr, nullptr,
			DDEF::DESC::DT_DWORD, 0, 4, "TypeSpecificDataLength", nullptr, nullptr,
			DDEF::DESC::DT_DWORD, 0, 4, "ErrorCorrectionDataLength", nullptr, nullptr, 
			DDEF::DESC::DT_WORD, DDEF::DESC::DTL_HEX, 2, "Flags", &ddefv3, nullptr, 
			DDEF::DESC::DT_DWORD, DDEF::DESC::DTL_HEX, 4, "SecurityID", nullptr, nullptr, 
			DDEF::DESC::DT_CALLBACK, -4, 3, "TypeSpecificData", nullptr, nullptr, 
			DDEF::DESC::DT_BYTES, 0, 3, "ErrorCorrectionData", nullptr, nullptr, 
		};
		return (Dump( hti, nSize, buffer, nSize - m_nMinHeaderSize, nSize, &ddef ) == nSize - m_nMinHeaderSize);
	}
}

bool CASFParser::DumpContentDescriptionObject( int hti, DWORD nSize )
{
	static constexpr DDEF ddef = {
		10, "Content Description", "{75b22633-668e-11cf-a6d9-00aa0062ce6c}", 10, 0,
		DDEF::DESC::DT_WORD, 0, 4, "TitleLength", nullptr, nullptr,
		DDEF::DESC::DT_WORD, 0, 4, "AuthorLength", nullptr, nullptr,
		DDEF::DESC::DT_WORD, 0, 4, "CopyrightLength", nullptr, nullptr,
		DDEF::DESC::DT_WORD, 0, 4, "DescriptionLength", nullptr, nullptr,
		DDEF::DESC::DT_WORD, 0, 4, "RatingLength", nullptr, nullptr,
		DDEF::DESC::DT_UTF16STRING_LENGTHINBYTES, -5, 1, "Title", nullptr, nullptr,
		DDEF::DESC::DT_UTF16STRING_LENGTHINBYTES, -5, 1, "Author", nullptr, nullptr,
		DDEF::DESC::DT_UTF16STRING_LENGTHINBYTES, -5, 1, "Copyright", nullptr, nullptr,
		DDEF::DESC::DT_UTF16STRING_LENGTHINBYTES, -5, 1, "Description", nullptr, nullptr,
		DDEF::DESC::DT_UTF16STRING_LENGTHINBYTES, -5, 1, "Rating", nullptr, nullptr,
	};
	std::vector<BYTE> v;
	if ( !ReadObjectPayload( hti, nSize, v ) )
		return false;
	const DWORD n = nSize - m_nMinHeaderSize;
	const BYTE* p = v.data();
	DWORD nValid = n;
	if ( n >= 10 ) {
		DWORD nPos = 10;
		for ( DWORD i = 0; i < 5; ++i ) {
			const DWORD nLength = GetLE16( p + 2 * i );
			if ( IsUTF16LengthBad( nLength, n - nPos ) ) {
				nValid = nPos;
				break;
			}
			nPos += nLength;
		}
	}
	return DumpObjectPrefix( hti, nSize, v, nValid, &ddef );
}

bool CASFParser::DumpHeaderExtensionObject( int hti, DWORD nParentSize )
{
	static const DDEFV ddefv1 =    {
		1, DDEFV::VDT_INFIX,
		(DWORD_PTR)"{abd3d211-a9ba-11cf-8ee6-00c00c205365}", "Reserved1", DDEFV::DESC::VDTV_VALUE,
	};
	static constexpr DDEFV ddefv2 =    {
		1, DDEFV::VDT_INFIX,
		6, "Reserved2", DDEFV::DESC::VDTV_VALUE,
	};
	static constexpr DDEF ddef = {
		4, "Header Extension", "{5fbf03b5-a92e-11cf-8ee3-00c00c205365}", 22, 0,
		DDEF::DESC::DT_GUID, 0, 4, "ClockType", &ddefv1, nullptr,
		DDEF::DESC::DT_WORD, DDEF::DESC::DTL_HEX, 4, "ClockSize", &ddefv2, nullptr,
		DDEF::DESC::DT_DWORD, 0, 4, "HeaderExtensionDataSize", nullptr, nullptr,
		DDEF::DESC::DT_END, 0, 4, "", nullptr, nullptr,
	};
	if ( nParentSize < m_nMinHeaderSize + 22u ) {
		OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Header Extension Object too small!" );
		return ReadSeekFwdDump( nParentSize - m_nMinHeaderSize );
	}
	Dump( hti, m_nMinHeaderSize, m_nMinHeaderSize + 16 + 2 + 4, nParentSize, &ddef );
	hti++;

	nParentSize -= 16 + 2 + 4;
	while ( nParentSize >= m_nMinHeaderSize + m_nMinHeaderSize ) {
		if ( GetReadTotalBytes() >= GetReadFileSize() )
			return false;
		GUID guid;
		QWORD nSize;
		if ( !ReadGUIDSize( guid, nSize, hti ) )
			return false;
		std::string s = ToString( guid );

		if ( nSize == 0 ) { // taken as extending up to the end of the Header Extension
			int htitmp = OSNodeCreate( hti, GetReadPos() - m_nMinHeaderSize, "Undefined", s, nParentSize - m_nMinHeaderSize );
			OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_ERROR, "Object Size 0!" );
			if ( !ReadSeekFwdDump( nParentSize - m_nMinHeaderSize - m_nMinHeaderSize, (Settings.nVerbosity >= 4 ? htitmp : 0) ) )
				return false;
			nParentSize = 0;
			break;
		}
		if ( nSize < m_nMinHeaderSize ) {
			int htitmp = OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Object Size smaller than Header Size!" );
			if ( !ReadSeekFwdDump( nParentSize - m_nMinHeaderSize - m_nMinHeaderSize, htitmp ) )
				return false;
			nParentSize = 0;
			break;
		}
		if ( nSize > nParentSize - m_nMinHeaderSize ) {
			OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Token Size greater Chunk Size!" );
			nSize = nParentSize - m_nMinHeaderSize;
			nParentSize = 0;
		} else
			nParentSize -= (DWORD)nSize;

		if (s == "{14e6a5cb-c672-4332-8399-a96952065b5a}")
			DumpExtendedStreamPropertiesObject(hti, (DWORD)nSize);
		else if (s == "{7c4346a9-efe0-4bfc-b229-393ede415c85}")
			DumpLanguageListObject(hti, (DWORD)nSize);
		else if (s == "{c5f8cbea-5baf-4877-8467-aa8c44fa4cca}")
			DumpMetadataObject(hti, (DWORD)nSize);
		else if (s == "{44231c94-9498-49d1-a141-1d134e457054}")
			DumpMetadataLibraryObject(hti, (DWORD)nSize);
		else if (s == "{d4fed15b-88d3-454f-81f0-ed5c45999e24}")
			DumpStreamPrioritizationObject(hti, (DWORD)nSize);
		else if (s == "{d6e229df-35da-11d1-9034-00a0c90349be}")
			DumpIndexParametersObject(hti, (DWORD)nSize);
		else if (s == "{a08649cf-4775-4670-8a16-6e35357566cd}")
			DumpAdvancedMutualExclusionObject(hti, (DWORD)nSize);
		else if (s == "{d1465a40-5a79-4338-b71b-e36b8fd6c249}")
			DumpGroupMutualExclusionObject(hti, (DWORD)nSize);
		else if (s == "{a69609e6-517b-11d2-b6af-00c04fd908e9}")
			DumpBandwidthSharingObject(hti, (DWORD)nSize);
		else if (s == "{6b203bad-3f11-48e4-aca8-d7613de2cfa7}")
			DumpMediaObjectIndexParametersObject(hti, (DWORD)nSize);
		else if (s == "{f55e496d-9797-4b5d-8c8b-604dfe9bfb24}")
			DumpTimecodeIndexParametersObject(hti, (DWORD)nSize);
		//        else if ( s == "{75b22630-668e-11cf-a6d9-00aa0062ce6c}" ) das ist ein Fehler in der Doku
		//            DumpCompatibilityObject( hti, (DWORD)nSize );
		else if (s == "{1806d474-cadf-4509-a4ba-9aabcb96aae8}")
			DumpPaddingObject(hti, (DWORD)nSize);
		else if (s == "{26f18b5d-4584-47ec-9f5f-0e651f0452c9}") // das ist vermutlich richtig
			DumpCompatibilityObject(hti, (DWORD)nSize);
		else if (s == "{43058533-6981-49e6-9b74-ad12cb86d58c}")
			DumpAdvancedContentEncryptionObject(hti, (DWORD)nSize);
		else if (s == "{d9aade20-7c17-4f9c-bc28-8555dd98e2a2}") // undokumentiert
			DumpIndexParameterPlaceholderObject(hti, (DWORD)nSize);
		else if (s == "{9a04f079-9840-4286-ab92-e65be0885f95}") // PlayReady
			DumpPlayReadyObject(hti, (DWORD)nSize);
//        else if (s == "{544091f3-7afb-441e-a7f4-8fe217beba2d}") { // tritt auf, unknown
//        }
		else {
			int htitmp = OSNodeCreate( hti, GetReadPos() - m_nMinHeaderSize, "Undefined", s, nSize - m_nMinHeaderSize);
			TRACE3("%s (%s): Unknown GUID %s.\n", __FUNCTION__, m_sIFilename.c_str(), s.c_str());
			if ( !ReadSeekFwdDump( nSize - m_nMinHeaderSize, (Settings.nVerbosity >= 4 ? htitmp : 0) ) )
				return false;
		}
	}
	if ( nParentSize > m_nMinHeaderSize ) {
		hti = OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Chunk Size mismatch!" );
		if ( !Settings.bForceChunkSize && !ReadSeekFwdDump( nParentSize, hti ) )
			return false;
	}
	return true;
}

bool CASFParser::DumpAdvancedMutualExclusionObject( int hti, DWORD nSize ) 
{
	static const DDEFV ddefv1 =	{
		3, DDEFV::VDT_INFIX,
		(DWORD_PTR)"{d6e22a00-35da-11d1-9034-00a0c90349be}", "ASF_Mutex_Language", DDEFV::DESC::VDTV_VALUE,
		(DWORD_PTR)"{d6e22a01-35da-11d1-9034-00a0c90349be}", "ASF_Mutex_Bitrate", DDEFV::DESC::VDTV_VALUE,
		(DWORD_PTR)"{d6e22a02-35da-11d1-9034-00a0c90349be}", "ASF_Mutex_Unknown", DDEFV::DESC::VDTV_VALUE,
	};
	static constexpr DDEF ddef = {
		3, "Advanced Mutual Exclusion", "{a08649cf-4775-4670-8a16-6e35357566cd}", 18, 0,
		DDEF::DESC::DT_GUID, 0, 3, "ExclusionType", &ddefv1, nullptr,
		DDEF::DESC::DT_WORD, 0, 2, "StreamNumbersCount", nullptr, nullptr,
		DDEF::DESC::DT_WORD, -1, 2, "StreamNumbers", nullptr, nullptr,
	};
	return DumpObject( hti, nSize, &ddef );
}

bool CASFParser::DumpGroupMutualExclusionObject( int hti, DWORD nSize)
{
	static const DDEFV ddefv1 =    {
		3, DDEFV::VDT_INFIX,
		(DWORD_PTR)"{d6e22a00-35da-11d1-9034-00a0c90349be}", "ASF_Mutex_Language", DDEFV::DESC::VDTV_VALUE,
		(DWORD_PTR)"{d6e22a01-35da-11d1-9034-00a0c90349be}", "ASF_Mutex_Bitrate", DDEFV::DESC::VDTV_VALUE,
		(DWORD_PTR)"{d6e22a02-35da-11d1-9034-00a0c90349be}", "ASF_Mutex_Unknown", DDEFV::DESC::VDTV_VALUE,
	};
	static constexpr DDEF ddef = {
		6, "Group Mutual Exclusion", "{d1465a40-5a79-4338-b71b-e36b8fd6c249}", 18, 0,
		DDEF::DESC::DT_GUID, 0, 3, "ExclusionType", &ddefv1, nullptr,
		DDEF::DESC::DT_WORD, 0, 2, "RecordsCount", nullptr, nullptr,
		DDEF::DESC::DT_NODELOOP, -1, 3, "Records", nullptr, nullptr,
		DDEF::DESC::DT_WORD, 0, 2, "StreamCount", nullptr, nullptr,
		DDEF::DESC::DT_WORD, -1, 2, "StreamNumbers", nullptr, nullptr,
		DDEF::DESC::DT_LOOPEND, 0, 0, "", nullptr, nullptr,
	};
	return DumpObject( hti, nSize, &ddef );
}

bool CASFParser::DumpBandwidthSharingObject( int hti, DWORD nSize )
{
	static const DDEFV ddefv1 =    {
		2, DDEFV::VDT_INFIX,
		(DWORD_PTR)"{af6060aa-5197-11d2-b6af-00c04fd908e9}", "ASF_Bandwidth_Sharing_Exclusive", DDEFV::DESC::VDTV_VALUE,
		(DWORD_PTR)"{af6060ab-5197-11d2-b6af-00c04fd908e9}", "ASF_Bandwidth_Sharing_Partial", DDEFV::DESC::VDTV_VALUE,
	};
	static constexpr DDEF ddef = {
		5, "Bandwidth Sharing", "{a69609e6-517b-11d2-b6af-00c04fd908e9}", 26, 0,
		DDEF::DESC::DT_GUID, 0, 3, "SharingType", &ddefv1, nullptr,
		DDEF::DESC::DT_DWORD, 0, 3, "DataBitrate", nullptr, nullptr,
		DDEF::DESC::DT_DWORD, 0, 3, "BufferSize", nullptr, nullptr,
		DDEF::DESC::DT_WORD, 0, 2, "StreamNumbersCount", nullptr, nullptr,
		DDEF::DESC::DT_WORD, -1, 2, "StreamNumbers", nullptr, nullptr,
	};
	return DumpObject( hti, nSize, &ddef );
}

bool CASFParser::DumpMediaObjectIndexParametersObject( int hti, DWORD nSize )
{
	static constexpr DDEFV ddefv1 =    {
		4, DDEFV::VDT_INFIX,
		1, "Nearest Past Data Packet", DDEFV::DESC::VDTV_VALUE,
		2, "Nearest Past Media Object", DDEFV::DESC::VDTV_VALUE,
		3, "Nearest Past Cleanpoint (standard)", DDEFV::DESC::VDTV_VALUE,
		0xFF, "Frame Number Offset", DDEFV::DESC::VDTV_VALUE,
	};
	static constexpr DDEF ddef = {
		6, "Media Object Index Parameters", "{6b203bad-3f11-48e4-aca8-d7613de2cfa7}", 10, 0,
		DDEF::DESC::DT_DWORD, 0, 3, "IndexEntryCountInterval", nullptr, nullptr,
		DDEF::DESC::DT_WORD, 0, 3, "IndexSpecifiersCount", nullptr, nullptr,
		DDEF::DESC::DT_NODELOOP, -1, 3, "IndexSpecifiers", nullptr, nullptr,
		DDEF::DESC::DT_WORD, 0, 3, "StreamNumber", nullptr, nullptr,
		DDEF::DESC::DT_WORD, 0, 3, "IndexType", &ddefv1, nullptr,
		DDEF::DESC::DT_LOOPEND, 0, 0, "", nullptr, nullptr,
	};
	return DumpObject( hti, nSize, &ddef );
}

bool CASFParser::DumpTimecodeIndexParametersObject( int hti, DWORD nSize )
{
	static constexpr DDEFV ddefv1 =    {
		2, DDEFV::VDT_INFIX,
		2, "Nearest Past Media Object", DDEFV::DESC::VDTV_VALUE,
		3, "Nearest Past Cleanpoint (standard)", DDEFV::DESC::VDTV_VALUE,
	};
	static constexpr DDEF ddef = {
		6, "Timecode Index Parameters", "{f55e496d-9797-4b5d-8c8b-604dfe9bfb24}", 10, 0,
		DDEF::DESC::DT_DWORD, 0, 3, "IndexEntryTimeInterval", nullptr, nullptr,
		DDEF::DESC::DT_WORD, 0, 3, "IndexSpecifiersCount", nullptr, nullptr,
		DDEF::DESC::DT_NODELOOP, -1, 3, "IndexSpecifiers", nullptr, nullptr,
		DDEF::DESC::DT_WORD, 0, 3, "StreamNumber", nullptr, nullptr,
		DDEF::DESC::DT_WORD, 0, 3, "IndexType", &ddefv1, nullptr,
		DDEF::DESC::DT_LOOPEND, 0, 0, "", nullptr, nullptr,
	};
	return DumpObject( hti, nSize, &ddef );
}
bool CASFParser::DumpIndexParameterPlaceholderObject( int hti, DWORD nSize ) 
{
	static constexpr DDEF ddef = {            
		1, "Index Parameter Placeholder", "{d9aade20-7c17-4f9c-bc28-8555dd98e2a2}", 0, 0,
		DDEF::DESC::DT_BYTES, 0, 3, "(Reserved)", nullptr, nullptr,
	};
	return DumpObject( hti, nSize, &ddef );
}

bool CASFParser::DumpCompatibilityObject( int hti, DWORD nSize ) 
{
	static constexpr DDEFV ddefv1 =	{
		1, DDEFV::VDT_INFIX,
		2, "standard", DDEFV::DESC::VDTV_VALUE,
	};
	static constexpr DDEFV ddefv2 =	{
		1, DDEFV::VDT_INFIX,
		1, "standard", DDEFV::DESC::VDTV_VALUE,
	};
	static constexpr DDEF ddef = {            
		2, "Compatibility", "{26f18b5d-4584-47ec-9f5f-0e651f0452c9}", 2, 0,
		DDEF::DESC::DT_BYTE, 0, 3, "Profile", &ddefv1, nullptr, 
		DDEF::DESC::DT_BYTE, 0, 3, "Mode", &ddefv2, nullptr, 
	};
	return DumpObject( hti, nSize, &ddef );
}

bool CASFParser::DumpAdvancedContentEncryptionObject( int hti, DWORD nSize )
{
	static const DDEFV ddefv1 =    {
		3, DDEFV::VDT_INFIX,
		(DWORD_PTR)"{7a079bb6-daa4-4e12-a5ca-91d38dc11a8d}", "ASF_Content_Encryption_System_Windows_Media_DRM_Network_Devices", DDEFV::DESC::VDTV_VALUE,
		(DWORD_PTR)"{f4637010-03c3-42cd-b932-b48adf3a6a54}", "PlayReady", DDEFV::DESC::VDTV_VALUE,
		(DWORD_PTR)"{9a04f079-9840-4286-ab92-e65be0885f95}", "PlayReady", DDEFV::DESC::VDTV_VALUE,
	};
	static constexpr DDEFV ddefv2 =    {
		1, DDEFV::VDT_INFIX,
		1, "WORD stream number", DDEFV::DESC::VDTV_VALUE,
	};
	// the field indexes of EncryptedObjectIDType (6) and EncryptedObjectID (8) are used in DumpAdvancedContentEncryptionCallback()
	static constexpr DDEF ddef = {
		13, "Advanced Content Encryption", "{43058533-6981-49e6-9b74-ad12cb86d58c}", 2, 0,
		DDEF::DESC::DT_WORD, 0, 3, "ContentEncryptionRecordsCount", nullptr, nullptr,
		DDEF::DESC::DT_NODELOOP, -1, 3, "ContentEncryptionRecords", nullptr, nullptr,
		DDEF::DESC::DT_GUID, 0, 3, "SystemID", &ddefv1, nullptr,
		DDEF::DESC::DT_DWORD, 0, 3, "SystemVersion", nullptr, nullptr,
		DDEF::DESC::DT_WORD, 0, 3, "Encrypted ObjectRecordCount", nullptr, nullptr,
		DDEF::DESC::DT_NODELOOP, -1, 3, "EncryptedObjectRecords", nullptr, nullptr,
		DDEF::DESC::DT_WORD, 0, 3, "EncryptedObjectIDType", &ddefv2, nullptr, // 1 = WORD. This value indicates that the Encrypted ObjectID is an ASF stream number. The ObjectID Length should be set to 0x0002 when this value type is set.
		DDEF::DESC::DT_WORD, 0, 4, "EncryptedObjectIDLength", nullptr, nullptr, // should be 2
		DDEF::DESC::DT_CALLBACK, -1, 3, "EncryptedObjectID", nullptr, nullptr, // length from EncryptedObjectIDLength; type 1: 0x0000 (all streams) or array of WORD stream numbers
		DDEF::DESC::DT_LOOPEND, 0, 3, "", nullptr, nullptr,
		DDEF::DESC::DT_DWORD, 0, 3, "DataSize", nullptr, nullptr, // DWORD per ASF spec (was WORD)
		DDEF::DESC::DT_CALLBACK, -1, 3, "Data", nullptr, nullptr,
		DDEF::DESC::DT_LOOPEND, 0, 3, "", nullptr, nullptr,
	};
	return DumpObject( hti, nSize, &ddef );
}

bool CASFParser::DumpIndexParametersObject( int hti, DWORD nSize )
{
	static constexpr DDEFV ddefv1 = {
		3, DDEFV::VDT_INFIX,
		1, "Nearest Past Data Packet", DDEFV::DESC::VDTV_VALUE,
		2, "Nearest Past Media Object", DDEFV::DESC::VDTV_VALUE,
		3, "Nearest Past Cleanpoint (standard)", DDEFV::DESC::VDTV_VALUE,
	};
	static constexpr DDEF ddef = {
		6, "Index Parameters", "{d6e229df-35da-11d1-9034-00a0c90349be}", 10, 0,
		DDEF::DESC::DT_DWORD, 0, 3, "IndexEntryTimeInterval", nullptr, nullptr,
		DDEF::DESC::DT_WORD, 0, 3, "IndexSpecifiersCount", nullptr, nullptr,
		DDEF::DESC::DT_NODELOOP, -1, 3, "IndexSpecifiers", nullptr, nullptr,
		DDEF::DESC::DT_WORD, 0, 3, "StreamNumber", nullptr, nullptr,
		DDEF::DESC::DT_WORD, 0, 3, "IndexType", &ddefv1, nullptr,
		DDEF::DESC::DT_LOOPEND, 0, 0, "", nullptr, nullptr,
	};
	return DumpObject( hti, nSize, &ddef );
}

bool CASFParser::DumpStreamPrioritizationObject( int hti, DWORD nSize )
{
	static constexpr DDEFV ddefv1 = {
		2, DDEFV::VDT_POSTFIX,
		0x0001, "Mandatory Flag", DDEFV::DESC::VDTV_BITFIELD,
		0xFFFE, "Reserved Flags", DDEFV::DESC::VDTV_BITFIELD,
	};
	static constexpr DDEF ddef = {
		5, "Stream Prioritization", "{d4fed15b-88d3-454f-81f0-ed5c45999e24}", 6, 0,
		DDEF::DESC::DT_WORD, 0, 3, "PriorityRecordsCount", nullptr, nullptr,
		DDEF::DESC::DT_NODELOOP, -1, 3, "PriorityRecords", nullptr, nullptr,
		DDEF::DESC::DT_WORD, 0, 3, "StreamNumber", nullptr, nullptr,
		DDEF::DESC::DT_WORD, 0, 3, "PriorityFlags", &ddefv1, nullptr,
		DDEF::DESC::DT_LOOPEND, 0, 0, "", nullptr, nullptr,
	};
	return DumpObject( hti, nSize, &ddef );
}
bool CASFParser::DumpMetadataObject( int hti, DWORD nSize )
{
	static constexpr DDEF ddef = {
		10, "Metadata", "{c5f8cbea-5baf-4877-8467-aa8c44fa4cca}", 14, 0,
		DDEF::DESC::DT_WORD, 0, 2, "Description Records Count", nullptr, nullptr,

		DDEF::DESC::DT_NODELOOP, -1, 3, "DescriptionRecords", nullptr, nullptr,
		DDEF::DESC::DT_WORD, 0, 3, "Reserved", nullptr, nullptr, // Todo must be 0
		DDEF::DESC::DT_WORD, 0, 3, "StreamNumber", nullptr, nullptr,
		DDEF::DESC::DT_WORD, 0, 4, "NameLength", nullptr, nullptr,
		DDEF::DESC::DT_WORD, 0, 3, "DataType", &ddefvType, nullptr,
		DDEF::DESC::DT_DWORD, 0, 4, "DataLength", nullptr, nullptr,
		DDEF::DESC::DT_UTF16STRING_LENGTHINBYTES, -3, 2, "Name", nullptr, nullptr,
//        DDEF::DESC::DT_BYTES, -2, 3, "Data", nullptr, nullptr, // TODO Type siehe oben...
		DDEF::DESC::DT_CALLBACK, 0, 2, "DescriptorValue", nullptr, nullptr,
		DDEF::DESC::DT_LOOPEND, 0, 0, "", nullptr, nullptr,
	};
	std::vector<BYTE> v;
	if ( !ReadObjectPayload( hti, nSize, v ) )
		return false;
	return DumpObjectPrefix( hti, nSize, v, GetMetadataValidSize( v.data(), nSize - m_nMinHeaderSize ), &ddef );
}

/*static*/ DWORD CASFParser::GetMetadataValidSize( const BYTE* p, DWORD n )
{
	// Metadata and Metadata Library: Count, Records { WORD, WORD, WORD NameLength, WORD DataType, DWORD DataLength, Name, Data }
	if ( n < 2 )
		return n;
	const WORD nCount = GetLE16( p );
	DWORD nPos = 2;
	for ( WORD i = 0; i < nCount && n - nPos >= 12; ++i ) {
		const DWORD nNameLength = GetLE16( p + nPos + 4 );
		const DWORD nDataLength = GetLE32( p + nPos + 8 );
		nPos += 12;
		if ( IsUTF16LengthBad( nNameLength, n - nPos ) )
			return nPos;
		nPos += nNameLength;
		if ( nDataLength > n - nPos )
			break;
		nPos += nDataLength;
	}
	return n;
}

bool CASFParser::DumpMetadataLibraryObject( int hti, DWORD nSize )
{
	static constexpr DDEF ddef = {
		11, "Metadata Library", "{44231c94-9498-49d1-a141-1d134e457054}", 14, 0,
		DDEF::DESC::DT_WORD, 0, 2, "Description Records Count", nullptr, nullptr,

		DDEF::DESC::DT_NODELOOP, -1, 3, "DescriptionRecords", nullptr, nullptr,
		DDEF::DESC::DT_WORD, 0, 3, "LanguageList", nullptr, nullptr,
		DDEF::DESC::DT_WORD, 0, 3, "StreamNumber", nullptr, nullptr,
		DDEF::DESC::DT_WORD, 0, 4, "NameLength", nullptr, nullptr,
		DDEF::DESC::DT_WORD, 0, 3, "DataType", &ddefvType, nullptr,
		DDEF::DESC::DT_DWORD, 0, 4, "DataLength", nullptr, nullptr,
		DDEF::DESC::DT_UTF16STRING_LENGTHINBYTES, -3, 2, "Name", nullptr, nullptr,
//        DDEF::DESC::DT_BYTES, -2, 3, "Data", nullptr, nullptr, // TODO Type siehe oben...
		DDEF::DESC::DT_CALLBACK, 0, 2, "DescriptorValue", nullptr, nullptr,
		DDEF::DESC::DT_LOOPEND, 0, 0, "", nullptr, nullptr,
		DDEF::DESC::DT_END, 0, 0, "", nullptr, nullptr, // often spurious (padding) data...
	};
	std::vector<BYTE> v;
	if ( !ReadObjectPayload( hti, nSize, v ) )
		return false;
	return DumpObjectPrefix( hti, nSize, v, GetMetadataValidSize( v.data(), nSize - m_nMinHeaderSize ), &ddef );
#if 0 // TODO ???
	http://msdn.microsoft.com/library/default.asp?url=/library/en-us/wmplay10/mmp_sdk/settingattributevaluesfortvcontent.asp
	http://msdn.microsoft.com/windowsmedia/techart/winmedform/default.aspx?pull=/library/en-us/dnwmt/html/wm_metadata_usage.asp?frame=true
	Type 6, DesriptorValue 
		db9830bd-3ab3-4fab-8a37-1a995f7ff74b: Video
		D1607DBC-E323-4BE2-86A1-48A42A28441E: Music
		01CD0F29-DA4E-4157-897B-6275D50C4F11: Audio (not music)
		FCF24A76-9A57-4036-990D-E35DD8B244E1: Other
PLAYLIST 1F4F1464-C965-4CF5-95CB-A1337A2AC9F8 May be used for playlist content. 
RADIO 1969ADFD-F555-4B72-BEF6-AF60CE0430FF May be used for radio content. 

Secondary:
AUDIO_AUDIO_BOOK E0236BEB-C281-4EDE-A36D-7AF76A3D45B5 Use for audio book files. 
AUDIO_SPOKEN_WORD 3A172A13-2BD9-4831-835B-114F6A95943F Use for audio files that contain speech, but are not audio books. For example, stand-up comedy routines. 
AUDIO_MEDIA_NEWS 6677DB9B-E5A0-4063-A1AD-ACEB52840CF1 Use for audio files related to news. 
AUDIO_MEDIA_TALKSHOW 1B824A67-3F80-4E3E-9CDE-F7361B0F5F1B Use for audio files with talk show content. 
VIDEO_MEDIA_NEWS 1FE2E091-4E1E-40CE-B22D-348C732E0B10 Use for video files related to news. 
VIDEO_MEDIA_SHOW D6DE1D88-C77C-4593-BFBC-9C61E8C373E3 Use for video files containing Web-based shows, short films, movie trailers, and so on. This is the general identifier for video entertainment that does not fit into another category. 
AUDIO_GAME_SOUNDS 00033368-5009-4AC3-A820-5D2D09A4E7C1 Use for audio files containing sound clips from games. 
MUSIC_GAME_SOUND_TRACK F24FF731-96FC-4D0F-A2F5-5A3483682B1A Use for audio files containing complete songs from game sound tracks. If only part of a song is encoded in the file, use the identifier for game sound clips instead. 
VIDEO_MUSIC_VIDEO E3E689E2-BA8C-4330-96DF-A0EEEFFA6876 Use for video files containing music videos. 
VIDEO_HOME_VIDEO B76628F4-300D-443D-9CB5-01C285109DAF Use for video files containing general home video. 
VIDEO_MOVIE A9B87FC9-BD47-4BF0-AC4F-655B89F7D868 Use for video files containing feature films. 
VIDEO_TV_SHOW BA7F258A-62F7-47A9-B21F-4651C42A000E Use for video files containing television shows. For Web-based shows, use VIDEO_MEDIA_SHOW. 
VIDEO_CORPORATE_VIDEO 44051B5B-B103-4B5C-92AB-93060A9463F0 Use for video files containing corporate video. For example, recorded meetings or training videos. 
VIDEO_HOME_PHOTOVIDEO 0B710218-8C0C-475E-AF73-4C41C0C8F8CE Use for video files containing home video made from photographs. This class applies specifically to content created by using the Windows Media Video Image codec. 


The following media class identifiers are used internally by Windows Media Player.

Secondary class name Secondary class GUID Description 
PLAYLIST_STATIC D0E20D5C-CAD6-4F66-9FA1-6018830F1DCC Used for static playlists. 
PLAYLIST_SMART EB0BAFB6-3C4F-4C31-AA39-95C7B8D7831D Used for smart playlists, which are created by Windows Media Player based on other content metadata. 
RADIO_FAVORITE 3C113A69-83D0-4E42-8DA2-88FA0C0F1C8F Used for the radio stations listed in the My Favorites radio list in Windows Media Player. 
RADIO_RECOMMENDED 99875E99-4A5B-41B7-A82B-775380CAB690 Used for the radio stations listed in the Featured Stations radio list in Windows Media Player. 
RADIO_RECENTLY_PLAYED 264436C7-4CEA-4A87-A09A-6C117229DA5C Used for the radio stations listed in the Recently Played radio list in Windows Media Player. 
#endif
}

bool CASFParser::DumpLanguageListObject( int hti, DWORD nSize )
{
	static constexpr DDEF ddef = {
		5, "Language List", "{7c4346a9-efe0-4bfc-b229-393ede415c85}", 3, 0,
		DDEF::DESC::DT_WORD, 0, 3, "LanguageIDRecordsCount", nullptr, nullptr,
		DDEF::DESC::DT_NODELOOP, -1, 3, "LanguageIDRecords", nullptr, nullptr,
		DDEF::DESC::DT_BYTE, 0, 4, "LanguageIDLength", nullptr, nullptr,
		DDEF::DESC::DT_UTF16STRING_LENGTHINBYTES, -1, 3, "LanguageID", nullptr, nullptr,
		DDEF::DESC::DT_LOOPEND, 0, 0, "", nullptr, nullptr,
	};
	std::vector<BYTE> v;
	if ( !ReadObjectPayload( hti, nSize, v ) )
		return false;
	const DWORD n = nSize - m_nMinHeaderSize;
	const BYTE* p = v.data();
	DWORD nValid = n;
	m_Languages.clear(); // remember the languages, the Extended Stream Properties and Metadata Library refer to them by index
	if ( n >= 2 ) {
		const WORD nCount = GetLE16( p );
		DWORD nPos = 2;
		for ( WORD i = 0; i < nCount && nPos < n; ++i ) {
			const DWORD nLength = p[nPos];
			if ( IsUTF16LengthBad( nLength, n - nPos - 1 ) ) {
				nValid = nPos + 1;
				break;
			}
			m_Languages.push_back( UTF16ToString( p + nPos + 1, nLength ) );
			nPos += 1 + nLength;
		}
	}
	return DumpObjectPrefix( hti, nSize, v, nValid, &ddef );
}

bool CASFParser::DumpBitrateMutualExclusionObject( int hti, DWORD nSize )
{
	static const DDEFV ddefv1 =    {
		3, DDEFV::VDT_INFIX,
		(DWORD_PTR)"{d6e22a00-35da-11d1-9034-00a0c90349be}", "ASF_Mutex_Language", DDEFV::DESC::VDTV_VALUE,
		(DWORD_PTR)"{d6e22a01-35da-11d1-9034-00a0c90349be}", "ASF_Mutex_Bitrate", DDEFV::DESC::VDTV_VALUE,
		(DWORD_PTR)"{d6e22a02-35da-11d1-9034-00a0c90349be}", "ASF_Mutex_Unknown", DDEFV::DESC::VDTV_VALUE,
	};
	static constexpr DDEF ddef = {
		3, "Bitrate Mutual Exclusion", "{d6e229dc-35da-11d1-9034-00a0c90349be}", 18, 0,
		DDEF::DESC::DT_GUID, 0, 3, "ExclusionType", &ddefv1, nullptr,
		DDEF::DESC::DT_WORD, 0, 2, "StreamNumbersCount", nullptr, nullptr,
		DDEF::DESC::DT_WORD, -1, 2, "StreamNumbers", nullptr, nullptr,
	};
	return DumpObject( hti, nSize, &ddef );
}

bool CASFParser::DumpErrorCorrectionObject( int hti, DWORD nSize )
{
	static constexpr DDEF ddef = {
		3, "Error Correction", "{75b22635-668e-11cf-a6d9-00aa0062ce6c}", 20, 0,
		DDEF::DESC::DT_GUID, 0, 3, "ErrorCorrectionType", nullptr, nullptr,
		DDEF::DESC::DT_DWORD, 0, 4, "ErrorCorrectionDataLength", nullptr, nullptr,
		DDEF::DESC::DT_BYTES, -1, 4, "ErrorCorrectionData", nullptr, nullptr,
	};
	return DumpObject( hti, nSize, &ddef );
}

bool CASFParser::DumpContentBrandingObject( int hti, DWORD nSize )
{
	static constexpr DDEFV ddefv1 =    {
		4, DDEFV::VDT_INFIX,
		0, "No Image", DDEFV::DESC::VDTV_VALUE,
		1, "Bitmap", DDEFV::DESC::VDTV_VALUE,
		2, "JPEG", DDEFV::DESC::VDTV_VALUE,
		3, "GIF", DDEFV::DESC::VDTV_VALUE,
	};
	static constexpr DDEF ddef = {
		7, "Content Branding", "{2211b3fa-bd23-11d2-b4b7-00a0c955fc6e}", 16, 0,
		DDEF::DESC::DT_DWORD, 0, 3, "BannerImageType", &ddefv1, nullptr, // If this value is set to 0, then the Banner Image Data Size field must be set to 0, and the Banner Image Data field must be empty.
		DDEF::DESC::DT_DWORD, 0, 4, "BannerImageDataSize", nullptr, nullptr,
		DDEF::DESC::DT_BYTES, -1, 4, "BannerImageData", nullptr, nullptr,
		DDEF::DESC::DT_DWORD, 0, 4, "BannerImageURLLength", nullptr, nullptr,
		DDEF::DESC::DT_MBCSSTRING, -1, 3, "BannerImageURL", nullptr, nullptr,
		DDEF::DESC::DT_DWORD, 0, 4, "CopyrightURLLength", nullptr, nullptr,
		DDEF::DESC::DT_MBCSSTRING, -1, 3, "CopyrightURL", nullptr, nullptr,
	};
	std::vector<BYTE> v;
	if ( !ReadObjectPayload( hti, nSize, v ) )
		return false;
	const DWORD n = nSize - m_nMinHeaderSize;
	const BYTE* p = v.data();
	DWORD nValid = n;
	if ( n >= 8 ) {
		const DWORD nDataSize = GetLE32( p + 4 );
		DWORD nPos = (nDataSize > n - 8 ? n : 8 + nDataSize); // BannerImageData is clamped by Dump()
		for ( int i = 0; i < 2 && n - nPos >= 4; ++i ) {
			const DWORD nLength = GetLE32( p + nPos );
			nPos += 4;
			if ( nLength > n - nPos ) {
				nValid = nPos;
				break;
			}
			nPos += nLength;
		}
	}
	return DumpObjectPrefix( hti, nSize, v, nValid, &ddef );
}
bool CASFParser::DumpPaddingObject( int hti, DWORD nSize ) const
{
	hti = OSNodeCreate( hti, GetReadPos() - m_nMinHeaderSize, "Padding", "{1806d474-cadf-4509-a4ba-9aabcb96aae8}", nSize );
	return ReadSeekFwdDump( nSize - m_nMinHeaderSize, (Settings.nVerbosity >= 5 ? hti : 0) );
}

bool CASFParser::DumpWrongPaddingObject( int hti, DWORD nSize ) const
{
	hti = OSNodeCreate( hti, GetReadPos() - m_nMinHeaderSize, "Padding (wrong position)", "{1806d474-cadf-4509-a4ba-9aabcb96aae8}", nSize );
	return ReadSeekFwdDump( nSize - m_nMinHeaderSize, (Settings.nVerbosity >= 5 ? hti : 0) );
}

bool CASFParser::DumpExtendedStreamPropertiesObject( int hti, DWORD nSize )
{
	static constexpr DDEFV ddefv1 =    {
		5, DDEFV::VDT_POSTFIX,
		0x0001, "Reliable Flag", DDEFV::DESC::VDTV_BITFIELD,
		0x0002, "Seekable Flag", DDEFV::DESC::VDTV_BITFIELD,
		0x0004, "No Cleanpoints Flag", DDEFV::DESC::VDTV_BITFIELD,
		0x0008, "Resend Live Cleanpoints Flag", DDEFV::DESC::VDTV_BITFIELD,
		0xFFFFFFF0, "Reserved Flags", DDEFV::DESC::VDTV_BITFIELD,
	};
	static const DDEFV ddefv2 =    {
		7, DDEFV::VDT_INFIX,
		(DWORD_PTR)"{399595ec-8667-4e2d-8fdb-98814ce76c1e}", "ASF_Payload_Extension_System_Timecode", DDEFV::DESC::VDTV_VALUE,
		(DWORD_PTR)"{e165ec0e-19ed-45d7-b4a7-25cbd1e28e9b}", "ASF_Payload_Extension_System_File_Name", DDEFV::DESC::VDTV_VALUE,
		(DWORD_PTR)"{d590dc20-07bc-436c-9cf7-f3bbfbf1a4dc}", "ASF_Payload_Extension_System_Content_Type", DDEFV::DESC::VDTV_VALUE,
		(DWORD_PTR)"{1b1ee554-f9ea-4bc8-821a-376b74e4c4b8}", "ASF_Payload_Extension_System_Pixel_Aspect_Ratio", DDEFV::DESC::VDTV_VALUE,
		(DWORD_PTR)"{c6bd9450-867f-4907-83a3-c77921b733ad}", "ASF_Payload_Extension_System_Sample_Duration", DDEFV::DESC::VDTV_VALUE,
		(DWORD_PTR)"{6698b84e-0afa-4330-aeb2-1c0a98d7a44d}", "ASF_Payload_Extension_System_Encryption_Sample_ID", DDEFV::DESC::VDTV_VALUE,
		(DWORD_PTR)"{00e1af06-7bec-11d1-a582-00c04fc29cfb}", "ASF_Payload_Extension_System_Degradable_JPEG", DDEFV::DESC::VDTV_VALUE,
	};
	static constexpr DDEF ddef = {
		27, "Extended Stream Properties", "{14e6a5cb-c672-4332-8399-a96952065b5a}", 64, 0,
		DDEF::DESC::DT_QWORD, 0, 3, "StartTime (1ms)", nullptr, nullptr,
		DDEF::DESC::DT_QWORD, 0, 3, "EndTime (1ms)", nullptr, nullptr,
		DDEF::DESC::DT_DWORD, 0, 3, "DataBitrate (bps)", nullptr, nullptr,
		DDEF::DESC::DT_DWORD, 0, 3, "BufferSize (1ms)", nullptr, nullptr,
		DDEF::DESC::DT_DWORD, 0, 3, "InitialBufferFullness (1ms)", nullptr, nullptr,
		DDEF::DESC::DT_DWORD, 0, 3, "AlternateDataBitrate (bps)", nullptr, nullptr,
		DDEF::DESC::DT_DWORD, 0, 3, "AlternateBufferSize (1ms)", nullptr, nullptr,
		DDEF::DESC::DT_DWORD, 0, 3, "AlternateInitialBufferFullness (1ms)", nullptr, nullptr,
		DDEF::DESC::DT_DWORD, 0, 3, "MaximumObjectSize", nullptr, nullptr,
		DDEF::DESC::DT_DWORD, 0, 3, "Flags", &ddefv1, nullptr,
		DDEF::DESC::DT_WORD, 0, 3, "StreamNumber", nullptr, nullptr,
		DDEF::DESC::DT_WORD, 0, 3, "StreamLanguageIDIndex", nullptr, nullptr,
		DDEF::DESC::DT_DURATION100NS, 0, 3, "AverageTimePerFrame (100ns)", nullptr, nullptr,
		DDEF::DESC::DT_WORD, 0, 3, "StreamNameCount", nullptr, nullptr,
		DDEF::DESC::DT_WORD, 0, 3, "PayloadExtensionSystemCount", nullptr, nullptr,

		DDEF::DESC::DT_NODELOOP, -2, 3, "StreamNames", nullptr, nullptr,
		DDEF::DESC::DT_WORD, 0, 3, "LanguageIDIndex", nullptr, nullptr,
		DDEF::DESC::DT_WORD, 0, 4, "StreamNameLength", nullptr, nullptr,
		DDEF::DESC::DT_UTF16STRING_LENGTHINBYTES, -1, 3, "StreamName", nullptr, nullptr,
		DDEF::DESC::DT_LOOPEND, 0, 0, "", nullptr, nullptr,

		DDEF::DESC::DT_NODELOOP, -6, 3, "PayloadExtensionSystems", nullptr, nullptr,
		DDEF::DESC::DT_GUID, 0, 4, "ExtensionSystem", &ddefv2, nullptr,
		DDEF::DESC::DT_WORD, 0, 4, "ExtensionDataSize", nullptr, nullptr, // TODO -1, ist variabel
		DDEF::DESC::DT_DWORD, 0, 4, "ExtensionSystemInfoLength", nullptr, nullptr,
		DDEF::DESC::DT_BYTES, -1, 4, "ExtensionSystemInfo", nullptr, nullptr,
		DDEF::DESC::DT_LOOPEND, 0, 0, "", nullptr, nullptr,

		DDEF::DESC::DT_CALLBACK, 0, 2, "StreamPropertiesObject", nullptr, nullptr,
	};
	std::vector<BYTE> v;
	if ( !ReadObjectPayload( hti, nSize, v ) )
		return false;
	const DWORD n = nSize - m_nMinHeaderSize;
	const BYTE* p = v.data();
	DWORD nValid = n;
	if ( n >= 64 ) { // remember the stream data for the Streams summary, the Payload Extension Systems for the Replicated Data of the data packets
		const WORD nStreamNumber = (WORD)(GetLE16( p + 48 ) & 0x7f);
		STREAMEXT& x = m_StreamExt[nStreamNumber];
		x.bExtended = true;
		x.nAvgDataBitrate = GetLE32( p + 16 );
		x.nLanguageIndex = GetLE16( p + 50 );
		x.nAvgTimePerFrame = GetLE64( p + 52 );
		x.names.clear();
		const WORD nStreamNames = GetLE16( p + 60 );
		const WORD nExtensions = GetLE16( p + 62 );
		DWORD nPos = 64;
		bool bOk = true;
		for ( WORD i = 0; i < nStreamNames && bOk; ++i ) {
			if ( n - nPos < 4 )
				bOk = false; // Dump() stops at the missing data
			else if ( IsUTF16LengthBad( GetLE16( p + nPos + 2 ), n - nPos - 4 ) ) {
				nValid = nPos + 4;
				bOk = false;
			} else {
				STREAMNAME sn;
				sn.nLanguageIndex = GetLE16( p + nPos );
				sn.sName = UTF16ToString( p + nPos + 4, GetLE16( p + nPos + 2 ) );
				x.names.push_back( sn );
				nPos += 4u + GetLE16( p + nPos + 2 );
			}
		}
		std::vector<PAYLOADEXTENSION> extensions;
		for ( WORD i = 0; i < nExtensions && bOk; ++i ) {
			if ( n - nPos < 22 || GetLE32( p + nPos + 18 ) > n - nPos - 22 )
				break;
			PAYLOADEXTENSION e;
			memcpy( &e.guid, p + nPos, sizeof( e.guid ) );
			e.nDataSize = GetLE16( p + nPos + 16 );
			extensions.push_back( e );
			nPos += 22u + GetLE32( p + nPos + 18 );
		}
		m_PayloadExtensions[nStreamNumber] = extensions;
	}
	const bool bResult = DumpObjectPrefix( hti, nSize, v, nValid, &ddef );
	DumpExtendedStreamPropertiesValues( p, n, hti + 1 );
	return bResult;
}

void CASFParser::DumpExtendedStreamPropertiesValues( const BYTE* p, DWORD nSize, int hti ) const
{
	// readable values of the Extended Stream Properties Object (times in ms, buffers in ms, bitrates in bps)
	if ( Settings.nVerbosity < 3 || nSize < 64 )
		return;
	OSNodeCreateValue( hti, "-> StartTime: " + MsToString( GetLE64( p ) ) + ", EndTime: " + MsToString( GetLE64( p + 8 ) ) );
	OSNodeCreateValue( hti, "-> DataBitrate: " + BitrateToString( GetLE32( p + 16 ) ) + ", BufferSize: " + ToString( GetLE32( p + 20 ) )
		+ " ms, InitialBufferFullness: " + ToString( GetLE32( p + 24 ) ) + " ms" );
	OSNodeCreateValue( hti, "-> AlternateDataBitrate: " + BitrateToString( GetLE32( p + 28 ) ) + ", AlternateBufferSize: " + ToString( GetLE32( p + 32 ) )
		+ " ms, AlternateInitialBufferFullness: " + ToString( GetLE32( p + 36 ) ) + " ms" );
	const QWORD nAvgTimePerFrame = GetLE64( p + 52 );
	if ( nAvgTimePerFrame == 0 )
		OSNodeCreateValue( hti, "-> FrameRate: not set" );
	else if ( nAvgTimePerFrame > 100000000 ) // more than 10 s per frame, e.g. garbage in audio streams
		OSNodeCreateValue( hti, "-> FrameRate: not plausible (AverageTimePerFrame ignored)" );
	else
		OSNodeCreateValue( hti, "-> FrameRate: " + FrameRateToString( nAvgTimePerFrame ) );
	if ( m_Languages.empty() ) // the Language List may follow
		OSNodeCreateValue( hti, "-> StreamLanguageIDIndex: " + ToString( GetLE16( p + 50 ) ) + " (resolved in the Streams summary)" );
	else
		OSNodeCreateValue( hti, "-> StreamLanguage: " + GetLanguageName( GetLE16( p + 50 ) ) );
}

bool CASFParser::DumpFilePropertiesObject( int hti, DWORD nSize )
{
	static constexpr DDEFV ddefv1 =    {
		8, DDEFV::VDT_POSTFIX,
		0x0001, "Broadcast", DDEFV::DESC::VDTV_BITFIELD,
		0x0002, "Seekable", DDEFV::DESC::VDTV_BITFIELD,
		0x0004, "Use Packet Template", DDEFV::DESC::VDTV_BITFIELD, // from here on undocumented
		0x0008, "Live", DDEFV::DESC::VDTV_BITFIELD,
		0x0010, "Reliable", DDEFV::DESC::VDTV_BITFIELD,
		0x0020, "Recordable", DDEFV::DESC::VDTV_BITFIELD,
		0x0040, "Unknown Data Size", DDEFV::DESC::VDTV_BITFIELD,
		0xFF80, "Reserved Flags", DDEFV::DESC::VDTV_BITFIELD,
	};
	static constexpr DDEF ddef = {
		11, "File Properties (V2)", "{8cabdca1-a947-11cf-8ee4-00c00c205365}", 80, 0,
		DDEF::DESC::DT_GUID, 0, 4, "FileID", nullptr, nullptr,
		DDEF::DESC::DT_QWORD, 0, 1, "FileSize", nullptr, nullptr, // invalid, if BroadcastFlag set
		DDEF::DESC::DT_FILETIME1601, 0, 1, "CreationDate", nullptr, nullptr,
		DDEF::DESC::DT_QWORD, 0, 2, "DataPacketsCount", nullptr, nullptr, // invalid, if BroadcastFlag set
		DDEF::DESC::DT_DURATION100NS, 0, 2, "PlayDuration (100ns, incl Preroll)", nullptr, nullptr, // invalid, if BroadcastFlag set
		DDEF::DESC::DT_DURATION100NS, 0, 4, "SendDuration (100ns)", nullptr, nullptr,
		DDEF::DESC::DT_QWORD, 0, 3, "Preroll (1ms)", nullptr, nullptr,
		DDEF::DESC::DT_DWORD, DDEF::DESC::DTL_HEX, 2, "Flags", &ddefv1, nullptr, // hex
		DDEF::DESC::DT_DWORD, 0, 3, "MinimumDataPacketSize", nullptr, nullptr,
		DDEF::DESC::DT_DWORD, 0, 3, "MaximumDataPacketSize", nullptr, nullptr,
		DDEF::DESC::DT_DWORD, 0, 2, "MaximumBitrate (bps)", nullptr, nullptr,
	};
	std::vector<BYTE> v;
	if ( !ReadObjectPayload( hti, nSize, v ) )
		return false;
	const DWORD n = nSize - m_nMinHeaderSize;
	const BYTE* p = v.data();
	if ( n >= 80 ) { // remember flags and packet size for the Data Object (broadcast files)
		m_bFileProperties = true;
		m_nFileFlags = GetLE32( p + 64 );
		m_nMinPacketSize = GetLE32( p + 68 );
		m_nMaxPacketSize = GetLE32( p + 72 );
	}
	return DumpObjectPrefix( hti, nSize, v, n, &ddef );

//    if ( (io->nFlags & FilePropertiesObject::BroadcastFlag) == 0 && io->nFileSize != GetReadFileSize() )
//        OSNodeCreateAlert( CIOService::EPRIORITY::EP_ERROR, "Wrong FileSize!", htitmp );
//    s += " (" + Length100nsToString( io->nPlayDuration ) + ")";
//    s += " (" + Length1msToString( io->nPreroll ) + ")";
}

// --------------------------------------------------------------------------------------------------
// Decoders for embedded structures (Type-Specific Data, Payload Extensions, WM/Picture, PlayReady).
// All of them work on memory buffers and check each access against the available size, so hostile
// input can neither make them read out of bounds nor loop.

/*static*/ std::string CASFParser::UTF16ToString( const BYTE* p, DWORD nBytes )
{
	std::vector<char16_t> v( nBytes / 2 + 1, 0 ); // aligned copy
	if ( nBytes >= 2 )
		memcpy( v.data(), p, (nBytes / 2) * 2 );
	return ToStringFromUTF16( v.data(), nBytes / 2 ); // stops at NUL
}

/*static*/ bool CASFParser::ReadUTF16Z( const BYTE* p, DWORD nSize, DWORD& nPos, std::string& s )
{
	for ( DWORD i = nPos; nSize >= 2 && i <= nSize - 2; i += 2 ) {
		if ( p[i] == 0 && p[i + 1] == 0 ) {
			s = UTF16ToString( p + nPos, i - nPos );
			nPos = i + 2;
			return true;
		}
	}
	return false;
}

/*static*/ std::string CASFParser::BytesToHex( const BYTE* p, DWORD nSize, DWORD nMax )
{
	std::string s;
	for ( DWORD i = 0; i < nSize && i < nMax; ++i )
		s += (i > 0 ? " " : "") + ToHexString( p[i] );
	if ( nSize > nMax )
		s += " ... (" + ToString( nSize ) + " bytes)";
	return s;
}

/*static*/ std::string CASFParser::XmlGetElement( const std::string& sXml, const std::string& sTag )
{
	// returns the text content of <sTag>...</sTag> or the VALUE="..." attribute of <sTag VALUE="..."/>
	const std::string sOpen = "<" + sTag;
	size_t b = sXml.find( sOpen );
	while ( b != std::string::npos ) {
		const size_t a = b + sOpen.length();
		if ( a < sXml.length() && (sXml[a] == '>' || sXml[a] == ' ' || sXml[a] == '/') )
			break;
		b = sXml.find( sOpen, b + 1 );
	}
	if ( b == std::string::npos )
		return std::string();
	const size_t e = sXml.find( '>', b );
	if ( e == std::string::npos )
		return std::string();
	const std::string sElement = sXml.substr( b, e - b );
	size_t v = sElement.find( "VALUE=\"" );
	if ( v != std::string::npos ) {
		v += 7;
		const size_t z = sElement.find( '"', v );
		if ( z != std::string::npos )
			return sElement.substr( v, z - v );
	}
	if ( sXml[e - 1] == '/' )
		return std::string();
	const size_t c = sXml.find( "</" + sTag, e );
	if ( c == std::string::npos )
		return std::string();
	return sXml.substr( e + 1, c - e - 1 );
}

/*static*/ std::string CASFParser::GetVideoCodecName( DWORD fcc )
{
	const char* s = codec::VideoFourCCName( fcc ); // shared table (CodecNames.h), case insensitive
	return s ? std::string( s ) : std::string();
}

/*static*/ std::string CASFParser::GetMediaClassName( const std::string& sGuid )
{
	// WM/MediaClassPrimaryID and WM/MediaClassSecondaryID values (Windows Media Format SDK)
	static const struct { const char* sGuid; const char* sName; } names[] = {
		{ "{db9830bd-3ab3-4fab-8a37-1a995f7ff74b}", "Video" },
		{ "{d1607dbc-e323-4be2-86a1-48a42a28441e}", "Music" },
		{ "{01cd0f29-da4e-4157-897b-6275d50c4f11}", "Audio (not music)" },
		{ "{fcf24a76-9a57-4036-990d-e35dd8b244e1}", "Other" },
		{ "{1f4f1464-c965-4cf5-95cb-a1337a2ac9f8}", "Playlist" },
		{ "{1969adfd-f555-4b72-bef6-af60ce0430ff}", "Radio" },
		{ "{e0236beb-c281-4ede-a36d-7af76a3d45b5}", "Audio Book" },
		{ "{3a172a13-2bd9-4831-835b-114f6a95943f}", "Spoken Word" },
		{ "{6677db9b-e5a0-4063-a1ad-aceb52840cf1}", "Audio News" },
		{ "{1b824a67-3f80-4e3e-9cde-f7361b0f5f1b}", "Talk Show" },
		{ "{1fe2e091-4e1e-40ce-b22d-348c732e0b10}", "Video News" },
		{ "{d6de1d88-c77c-4593-bfbc-9c61e8c373e3}", "Web-based Video Show" },
		{ "{00033368-5009-4ac3-a820-5d2d09a4e7c1}", "Game Sound Clips" },
		{ "{f24ff731-96fc-4d0f-a2f5-5a3483682b1a}", "Game Soundtrack" },
		{ "{e3e689e2-ba8c-4330-96df-a0eeeffa6876}", "Music Video" },
		{ "{b76628f4-300d-443d-9cb5-01c285109daf}", "Home Video" },
		{ "{a9b87fc9-bd47-4bf0-ac4f-655b89f7d868}", "Feature Film" },
		{ "{ba7f258a-62f7-47a9-b21f-4651c42a000e}", "TV Show" },
		{ "{44051b5b-b103-4b5c-92ab-93060a9463f0}", "Corporate Video" },
		{ "{0b710218-8c0c-475e-af73-4c41c0c8f8ce}", "Home Photo Video" },
		{ "{d0e20d5c-cad6-4f66-9fa1-6018830f1dcc}", "Static Playlist" },
		{ "{eb0bafb6-3c4f-4c31-aa39-95c7b8d7831d}", "Smart Playlist" },
		{ "{3c113a69-83d0-4e42-8da2-88fa0c0f1c8f}", "Favorite Radio Station" },
		{ "{99875e99-4a5b-41b7-a82b-775380cab690}", "Recommended Radio Station" },
		{ "{264436c7-4cea-4a87-a09a-6c117229da5c}", "Recently Played Radio Station" },
	};
	for ( const auto& n : names ) {
		if ( sGuid == n.sGuid )
			return n.sName;
	}
	return std::string();
}

void CASFParser::DumpWaveFormatExtra( WORD wFormatTag, const BYTE* p, DWORD nSize, int hti ) const
{
	if ( nSize == 0 )
		return;
	hti = OSNodeCreateValue( hti, "CodecSpecificData (" + ToString( nSize ) + " bytes)" );
	codec::CCodecOutput out;
	const bool bDecoded = codec::DecodeWaveFormatExtra( wFormatTag, std::span<const BYTE>( p, nSize ), out ); // CodecAudio.h
	EmitCodecOutput( hti, out );
	if ( !bDecoded || Settings.nVerbosity >= 4 )
		DumpBytes( p, nSize, hti );
}
void CASFParser::DumpVideoCodecPrivate( DWORD fcc, const BYTE* p, DWORD nSize, int hti, int nStreamNumber ) const
{
	const std::string sName = GetVideoCodecName( fcc );
	if ( !sName.empty() )
		OSNodeCreateValue( hti, "Codec: " + FCCToString( fcc ) + " " + sName );
	const codec::EVideo e = codec::VideoFromVfwFourCC( fcc );
	std::shared_ptr<codec::CVideoStream> st = codec::CreateVideoStream( e );
	if ( !st )
		return;
	if ( nSize > 0 ) { // codec private data (STRUCT_C, VC-1 Advanced sequence/entry point header, VOL, ...) by the shared codec module
		codec::CCodecOutput out;
		st->Config( std::span<const BYTE>( p, nSize ), codec::IsH26x( e ) ? nullptr : &out );
		EmitCodecOutput( hti, out );
	}
	if ( nStreamNumber >= 0 && !m_VideoStreams.contains( (WORD)nStreamNumber ) ) {
		st->SetContainerKeyName( "ASF payload key frame flag" );
		m_VideoStreams[(WORD)nStreamNumber].p = st;
	}
}

// Video frame analysis: all data packets (nPacketSize bytes each, from nStart up to nEnd) are parsed without output, the
// payloads of the video streams are reassembled to media objects and passed to the codec streams (CodecVideo.h).
void CASFParser::AnalyzeVideoPackets( int hti, QWORD nStart, QWORD nEnd, DWORD nPacketSize )
{
	if ( nPacketSize < 8 || nPacketSize > 0x100000 || nStart >= nEnd )
		return;
	const QWORD nSave = GetReadPos();
	std::vector<BYTE> v( nPacketSize );
	QWORD nPackets = 0, nBad = 0;
	for ( QWORD nPos = nStart; nPos + nPacketSize <= nEnd; nPos += nPacketSize ) {
		bool bBudget = false;
		for ( const auto& [n, vs] : m_VideoStreams )
			bBudget |= (vs.nRead < m_nVideoReadBudget);
		if ( !bBudget && Settings.nFastmodeCount > 0 )
			break;
		if ( !SetReadPos( nPos ) || !ReadBytes( v.data(), nPacketSize, 0, false ) )
			break;
		++nPackets;
		if ( !AnalyzeVideoPacket( hti, v.data(), nPacketSize ) )
			++nBad;
	}
	SetReadPos( nSave );
	for ( auto& [nStream, vs] : m_VideoStreams ) {
		if ( vs.bObject )
			FinishVideoObject( hti, nStream, vs );
		if ( !vs.p || vs.nObjects == 0 )
			continue;
		const int hc = OSNodeCreateValue( hti, 1, "Stream " + ToString( nStream ) + ": " + codec::VideoName( vs.p->Codec() ) + " analysis: " + vs.p->SummaryLine() );
		codec::CCodecOutput out;
		vs.p->Summary( out );
		EmitCodecOutput( hc, out );
		OSNodeCreateValue( hc, 2, "Media objects: " + ToString( vs.nObjects ) + " reassembled from " + ToString( vs.nPayloads ) + " payloads (" + ToString( nPackets ) + " data packets parsed)" );
		if ( vs.bPT && vs.nPTObjects > 1 && vs.nMaxPT > vs.nMinPT )
			OSNodeCreateValue( hc, 1, "Frame rate from the presentation times: " + codec::FormatFrameRate( (double)(vs.nPTObjects - 1) * 1000.0 / (vs.nMaxPT - vs.nMinPT) ) + " fps (average)" );
		if ( vs.nGaps > 0 )
			OSNodeCreateAlert( hc, CIOService::EPRIORITY::EP_WARNING, ToString( vs.nGaps ) + " media object(s) with missing payloads (offset gaps or size mismatch)!" );
	}
	for ( const auto& [nStream, os] : m_OtherStreams )
		if ( os.nObjects )
			OSNodeCreateValue( hti, 1, "Stream " + ToString( nStream ) + ": " + ToString( os.nObjects ) + " media objects in " + ToString( os.nPayloads ) + " payloads" );
	if ( nBad > 0 )
		OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_WARNING, "Video frame analysis: " + ToString( nBad ) + " of " + ToString( nPackets ) + " data packets could not be parsed!" );
}

// one data packet (ASF specification 5.2), false if its structure is invalid
bool CASFParser::AnalyzeVideoPacket( int hti, const BYTE* b, DWORD n )
{
	DWORD i = 0;
	auto Var = [&]( unsigned nType, DWORD& v ) -> bool {
		static constexpr DWORD s_aLen[4] = { 0, 1, 2, 4 };
		const DWORD l = s_aLen[nType & 3];
		if ( i + l > n )
			return false;
		v = (l == 0 ? 0 : l == 1 ? b[i] : l == 2 ? GetLE16( b + i ) : GetLE32( b + i ));
		i += l;
		return true;
	};
	if ( n < 2 )
		return false;
	BYTE f = b[i++];
	if ( (f & 0x80) != 0 ) { // error correction data
		if ( (f & 0x60) != 0 )
			return false; // opaque/length type not defined
		i += f & 0x0f;
		if ( i >= n )
			return false;
		f = b[i++];
	}
	if ( i >= n )
		return false;
	const BYTE ltf = f, pf = b[i++];
	DWORD nPacketLength = 0, nSequence = 0, nPadding = 0;
	if ( !Var( ltf >> 5, nPacketLength ) || !Var( ltf >> 1, nSequence ) || !Var( ltf >> 3, nPadding ) )
		return false;
	i += 6; // send time, duration
	DWORD nEnd = (nPacketLength > 0 && nPacketLength < n ? nPacketLength : n);
	if ( nPadding > nEnd - std::min( nEnd, i ) )
		return false;
	nEnd -= nPadding;
	if ( i > nEnd )
		return false;
	const bool bMultiple = (ltf & 1) != 0;
	DWORD nPayloads = 1;
	BYTE pl = 0;
	if ( bMultiple ) {
		if ( i >= nEnd )
			return false;
		pl = b[i++];
		nPayloads = pl & 0x3f;
	}
	for ( DWORD k = 0; k < nPayloads; ++k ) {
		if ( i >= nEnd )
			return false;
		const BYTE sn = b[i++];
		const WORD nStream = sn & 0x7f;
		const bool bKey = (sn & 0x80) != 0;
		DWORD nObject = 0, nOffset = 0, nRdl = 0, nLen = 0;
		if ( !Var( pf >> 4, nObject ) || !Var( pf >> 2, nOffset ) || !Var( pf, nRdl ) )
			return false;
		QWORD nObjectSize = 0;
		const bool bCompressed = (nRdl == 1);
		bool bPT = false;
		DWORD nPT = 0, nPTDelta = 0;
		if ( bCompressed ) { // OffsetIntoMediaObject is the presentation time, followed by the presentation time delta
			if ( i >= nEnd )
				return false;
			bPT = true;
			nPT = nOffset;
			nPTDelta = b[i++];
		} else {
			if ( nRdl >= 8 && i + 8 <= nEnd ) {
				nObjectSize = GetLE32( b + i );
				nPT = GetLE32( b + i + 4 );
				bPT = true;
			}
			if ( nRdl > nEnd - std::min( nEnd, i ) )
				return false;
			i += nRdl;
		}
		if ( bMultiple ) {
			if ( !Var( pl >> 6, nLen ) )
				return false;
		} else
			nLen = nEnd - std::min( nEnd, i );
		if ( i > nEnd || nLen > nEnd - i )
			return false;
		auto it = m_VideoStreams.find( nStream );
		if ( it != m_VideoStreams.end() && it->second.p ) {
			if ( bCompressed ) { // sub-payloads, each a complete media object
				DWORD j = i;
				while ( j < i + nLen ) {
					const DWORD l = b[j++];
					if ( l > i + nLen - j )
						return false;
					FeedVideoPayload( hti, nStream, it->second.nObject + (it->second.bObject ? 1u : 0u), 0, l, bKey, b + j, l );
					j += l;
				}
			} else
				FeedVideoPayload( hti, nStream, nObject, nOffset, nObjectSize, bKey, b + i, nLen, bPT, nPT );
		} else if ( it == m_VideoStreams.end() ) { // other streams (audio): count media objects
			OTHERSTREAM& os = m_OtherStreams[nStream];
			++os.nPayloads;
			if ( bCompressed ) {
				for ( DWORD j = i; j < i + nLen; j += 1u + b[j] )
					++os.nObjects;
			} else if ( !os.bHave || nObject != os.nObject || nOffset == 0 ) {
				++os.nObjects;
				os.bHave = true;
				os.nObject = nObject;
			}
		}
		i += nLen;
	}
	return true;
}

void CASFParser::FeedVideoPayload( int hti, WORD nStream, DWORD nObject, DWORD nOffset, QWORD nObjectSize, bool bKey, const BYTE* p, DWORD n, bool bPT, DWORD nPT ) const
{
	VIDEOSTREAM& vs = m_VideoStreams[nStream];
	++vs.nPayloads;
	if ( vs.bObject && (nObject != vs.nObject || nOffset == 0) )
		FinishVideoObject( hti, nStream, vs );
	if ( !vs.bObject ) {
		vs.bObject = true;
		vs.nObject = nObject;
		vs.nSize = (nObjectSize > 0 ? nObjectSize : n);
		vs.nGot = 0;
		vs.bKey = bKey;
		vs.bGap = (nOffset != 0);
		vs.vHead.clear();
		vs.vTail.clear();
		vs.nHeadMax = (vs.nRead >= m_nVideoReadBudget ? 4096 : vs.nSize <= codec::VIDEO_FRAME_FULL ? codec::VIDEO_FRAME_FULL : codec::VIDEO_FRAME_HEAD);
		vs.nTailStart = (vs.nRead < m_nVideoReadBudget && vs.nSize > vs.nHeadMax ? std::max<QWORD>( vs.nHeadMax, vs.nSize - codec::VIDEO_FRAME_TAIL ) : vs.nSize);
		if ( bPT ) {
			vs.nMinPT = (vs.bPT ? std::min( vs.nMinPT, nPT ) : nPT);
			vs.nMaxPT = (vs.bPT ? std::max( vs.nMaxPT, nPT ) : nPT);
			vs.bPT = true;
			++vs.nPTObjects;
		}
	}
	if ( nOffset != vs.nGot )
		vs.bGap = true;
	const QWORD nHeadMax = vs.nHeadMax;
	if ( nOffset == vs.vHead.size() && vs.vHead.size() < nHeadMax ) {
		const size_t l = (size_t)std::min<QWORD>( n, nHeadMax - vs.vHead.size() );
		vs.vHead.insert( vs.vHead.end(), p, p + l );
	}
	const QWORD nEnd = (QWORD)nOffset + n;
	if ( nEnd > vs.nTailStart && vs.nTailStart < vs.nSize ) {
		const QWORD a = std::max<QWORD>( nOffset, vs.nTailStart ), e = std::min<QWORD>( nEnd, vs.nSize );
		if ( a < e && a == vs.nTailStart + vs.vTail.size() )
			vs.vTail.insert( vs.vTail.end(), p + (a - nOffset), p + (e - nOffset) );
	}
	vs.nGot = std::max<QWORD>( vs.nGot, nEnd );
	if ( vs.nGot >= vs.nSize )
		FinishVideoObject( hti, nStream, vs );
}

void CASFParser::FinishVideoObject( int hti, WORD nStream, VIDEOSTREAM& vs ) const
{
	vs.bObject = false;
	if ( vs.nGot != vs.nSize )
		vs.bGap = true;
	if ( vs.bGap )
		++vs.nGaps;
	if ( vs.vHead.empty() || !vs.p )
		return;
	++vs.nObjects;
	const bool bComplete = (vs.vHead.size() >= vs.nSize);
	const bool bTail = !bComplete && !vs.vTail.empty() && vs.nTailStart + vs.vTail.size() == vs.nSize;
	codec::CCodecOutput tr;
	const bool bTrace = (Settings.nVerbosity >= 3 && vs.nObjects <= Settings.nTraceMoviEntries);
	vs.p->Frame( vs.vHead, vs.bKey ? 1 : 0, bTrace ? &tr : nullptr, bComplete ? 0 : vs.nSize, bTail ? std::span<const BYTE>( vs.vTail ) : std::span<const BYTE>() );
	vs.nRead += vs.vHead.size() + (bTail ? vs.vTail.size() : 0);
	if ( bTrace && !tr.Empty() ) {
		if ( vs.htiTrace == 0 )
			vs.htiTrace = OSNodeCreateValue( hti, 3, "Stream " + ToString( nStream ) + ": media objects (first " + ToString( Settings.nTraceMoviEntries ) + ")" );
		for ( const auto& l : tr.Lines() )
			OSNodeCreateValue( vs.htiTrace, 3, "#" + ToString( vs.nObjects ) + " (" + ToString( vs.nSize ) + " bytes" + (vs.bKey ? ", key" : "") + "): " + l.sText );
	}
}

void CASFParser::DumpWMPicture( const BYTE* p, DWORD nSize, int hti ) const
{
	// WM/Picture binary layout: BYTE PictureType, DWORD DataLength, WCHAR MIMEType[] (NUL), WCHAR Description[] (NUL), BYTE Data[]
	static constexpr const char* sPictureTypes[] = { "Other", "32x32 pixels file icon", "Other file icon", "Cover (front)",
		"Cover (back)", "Leaflet page", "Media", "Lead artist/performer/soloist", "Artist/performer", "Conductor",
		"Band/Orchestra", "Composer", "Lyricist/text writer", "Recording location", "During recording",
		"During performance", "Movie/video screen capture", "A bright coloured fish", "Illustration",
		"Band/artist logotype", "Publisher/studio logotype" };
	if ( nSize < 5 ) {
		OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "WM/Picture too small!" );
		DumpBytes( p, nSize, hti );
		return;
	}
	const BYTE nType = p[0];
	DWORD nDataLength = GetLE32( p + 1 );
	OSNodeCreateValue( hti, "PictureType: " + ToString( (WORD)nType ) + " (" + (nType < sizeof( sPictureTypes ) / sizeof( sPictureTypes[0] ) ? std::string( sPictureTypes[nType] ) : std::string( "undefined" )) + ")" );
	OSNodeCreateValue( hti, "PictureDataLength: " + ToString( nDataLength ) );
	DWORD nPos = 5;
	std::string sMime, sDescription;
	if ( !ReadUTF16Z( p, nSize, nPos, sMime ) ) {
		OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "WM/Picture MIME type not terminated!" );
		return;
	}
	OSNodeCreateValue( hti, "MIMEType: \"" + sMime + "\"" );
	if ( !ReadUTF16Z( p, nSize, nPos, sDescription ) ) {
		OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "WM/Picture description not terminated!" );
		return;
	}
	OSNodeCreateValue( hti, "Description: \"" + sDescription + "\"" );
	const DWORD nAvailable = nSize - nPos;
	if ( nDataLength > nAvailable ) {
		OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "PictureDataLength exceeds attribute value, available " + ToString( nAvailable ) + "!" );
		nDataLength = nAvailable;
	} else if ( nDataLength < nAvailable )
		OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_WARNING, ToString( nAvailable - nDataLength ) + " bytes after picture data!" );
	const BYTE* d = p + nPos;
	std::string sFormat = "unknown";
	if ( nDataLength >= 3 && d[0] == 0xff && d[1] == 0xd8 && d[2] == 0xff )
		sFormat = "JPEG";
	else if ( nDataLength >= 8 && memcmp( d, "\x89PNG\r\n\x1a\n", 8 ) == 0 )
		sFormat = "PNG";
	else if ( nDataLength >= 4 && memcmp( d, "GIF8", 4 ) == 0 )
		sFormat = "GIF";
	else if ( nDataLength >= 2 && d[0] == 'B' && d[1] == 'M' )
		sFormat = "BMP";
	OSNodeCreateValue( hti, "PictureData: " + ToString( nDataLength ) + " bytes, detected format: " + sFormat );
	if ( nDataLength > 0 && Settings.nVerbosity >= 3 )
		OSNodeCreateValue( hti, "PictureData (start): " + BytesToHex( d, nDataLength, 16 ) );
}

/*static*/ bool CASFParser::IsTVAttribute( const std::string& sName )
{
	// Windows Media Center TV recordings (DVR-MS, written by the Stream Buffer Engine) carry their recording
	// information as ordinary attributes; they are recognised by name only (no DVR-MS specific GUIDs are decoded).
	static constexpr const char* sTVAttributes[] = {
		"WM/MediaCredits", "WM/MediaIsDelay", "WM/MediaIsFinale", "WM/MediaIsLive", "WM/MediaIsPremiere",
		"WM/MediaIsRepeat", "WM/MediaIsSAP", "WM/MediaIsStereo", "WM/MediaIsSubtitled", "WM/MediaIsTape",
		"WM/MediaNetworkAffiliation", "WM/MediaOriginalBroadcastDateTime", "WM/MediaOriginalChannel",
		"WM/MediaStationCallSign", "WM/MediaStationName" };
	if ( sName.compare( 0, 7, "WM/WMRV" ) == 0 )
		return true;
	for ( const char* s : sTVAttributes ) {
		if ( sName == s )
			return true;
	}
	return false;
}

/*static*/ const char* CASFParser::GetAttributeDescription( const std::string& sName )
{
	// attributes defined by Microsoft (Windows Media Format SDK, attribute list), without the TV attributes (IsTVAttribute())
	static const struct { const char* sName; const char* sDescription; } names[] = {
		{ "Title", "title" }, { "Author", "author" }, { "Copyright", "copyright" },
		{ "Description", "description" }, { "Rating", "rating" },
		{ "Bitrate", "total bitrate (bps)" }, { "Duration", "duration (100 ns)" }, { "FileSize", "file size" },
		{ "Broadcast", "broadcast file" }, { "Seekable", "seekable" }, { "Stridable", "fast forward/rewind possible" },
		{ "HasAudio", "contains audio" }, { "HasVideo", "contains video" }, { "HasImage", "contains images" },
		{ "HasScript", "contains script commands" }, { "HasArbitraryDataStream", "contains an arbitrary data stream" },
		{ "HasFileTransferStream", "contains a file transfer stream" }, { "HasAttachedImages", "contains attached images" },
		{ "Is_Protected", "DRM protected" }, { "Is_Trusted", "trusted (DRM)" }, { "IsVBR", "variable bitrate" },
		{ "VBRPeak", "VBR peak bitrate" }, { "BufferAverage", "average buffer" }, { "OptimalBitrate", "optimal bitrate" },
		{ "NumberOfFrames", "number of frames" }, { "CanSkipBackward", "skip backward possible" },
		{ "CanSkipForward", "skip forward possible" }, { "Signature_Name", "signature name" },
		{ "AspectRatioX", "pixel aspect ratio X" }, { "AspectRatioY", "pixel aspect ratio Y" },
		{ "BannerImageData", "banner image" }, { "BannerImageType", "banner image type" },
		{ "BannerImageURL", "banner image URL" }, { "CopyrightURL", "copyright URL" },
		{ "DeviceConformanceTemplate", "device conformance template (profile)" },
		{ "WMFSDKVersion", "Windows Media Format SDK version" }, { "WMFSDKNeeded", "required Windows Media Format SDK version" },
		{ "ASFLeakyBucketPairs", "leaky bucket pairs" }, { "ASFSecurityObjectsSize", "security objects size" },
		{ "WMADRCPeakReference", "WMA DRC peak reference" }, { "WMADRCPeakTarget", "WMA DRC peak target" },
		{ "WMADRCAverageReference", "WMA DRC average reference" }, { "WMADRCAverageTarget", "WMA DRC average target" },
		{ "WM/AlbumArtist", "album artist" }, { "WM/AlbumArtistSortOrder", "album artist (sort order)" },
		{ "WM/AlbumCoverURL", "album cover URL" }, { "WM/AlbumTitle", "album title" }, { "WM/AlbumSortOrder", "album title (sort order)" },
		{ "WM/AudioFileURL", "audio file URL" }, { "WM/AudioSourceURL", "audio source URL" },
		{ "WM/AuthorSortOrder", "author (sort order)" }, { "WM/AuthorURL", "author URL" },
		{ "WM/BeatsPerMinute", "beats per minute" }, { "WM/Category", "category" }, { "WM/Codec", "codec" },
		{ "WM/Composer", "composer" }, { "WM/ComposerSortOrder", "composer (sort order)" }, { "WM/Conductor", "conductor" },
		{ "WM/ContainerFormat", "container format" }, { "WM/ContentDistributor", "content distributor" },
		{ "WM/ContentGroupDescription", "content group description" }, { "WM/Director", "director" }, { "WM/DRM", "DRM" },
		{ "WM/DVDID", "DVD ID" }, { "WM/EncodedBy", "encoded by" }, { "WM/EncodingSettings", "encoding settings" },
		{ "WM/EncodingTime", "encoding time (FILETIME)" }, { "WM/Genre", "genre" }, { "WM/GenreID", "genre ID" },
		{ "WM/InitialKey", "initial key" }, { "WM/ISAN", "ISAN" }, { "WM/ISRC", "ISRC" }, { "WM/Language", "language" },
		{ "WM/Lyrics", "lyrics" }, { "WM/Lyrics_Synchronised", "synchronised lyrics" }, { "WM/MCDI", "CD table of contents (MCDI)" },
		{ "WM/MediaClassPrimaryID", "primary media class" }, { "WM/MediaClassSecondaryID", "secondary media class" },
		{ "WM/MediaPrimaryClassID", "primary media class" }, { "WM/Mood", "mood" },
		{ "WM/OriginalAlbumTitle", "original album title" }, { "WM/OriginalArtist", "original artist" },
		{ "WM/OriginalFilename", "original file name" }, { "WM/OriginalLyricist", "original lyricist" },
		{ "WM/OriginalReleaseTime", "original release time" }, { "WM/OriginalReleaseYear", "original release year" },
		{ "WM/ParentalRating", "parental rating" }, { "WM/ParentalRatingReason", "parental rating reason" },
		{ "WM/PartOfSet", "part of set" }, { "WM/PeakBitrate", "peak bitrate" }, { "WM/Period", "period" },
		{ "WM/Picture", "picture" }, { "WM/PlaylistDelay", "playlist delay" }, { "WM/Producer", "producer" },
		{ "WM/PromotionURL", "promotion URL" }, { "WM/Provider", "provider" }, { "WM/ProviderCopyright", "provider copyright" },
		{ "WM/ProviderRating", "provider rating" }, { "WM/ProviderStyle", "provider style" }, { "WM/Publisher", "publisher" },
		{ "WM/RadioStationName", "radio station name" }, { "WM/RadioStationOwner", "radio station owner" },
		{ "WM/SharedUserRating", "shared user rating" }, { "WM/StreamTypeInfo", "stream type info" },
		{ "WM/SubscriptionContentID", "subscription content ID" }, { "WM/SubTitle", "subtitle" },
		{ "WM/SubTitleDescription", "subtitle description" }, { "WM/Text", "user text" }, { "WM/TitleSortOrder", "title (sort order)" },
		{ "WM/ToolName", "encoding tool name" }, { "WM/ToolVersion", "encoding tool version" }, { "WM/Track", "track number (0-based, obsolete)" },
		{ "WM/TrackNumber", "track number" }, { "WM/UniqueFileIdentifier", "unique file identifier" }, { "WM/UserWebURL", "user web URL" },
		{ "WM/VideoClosedCaptioning", "closed captioning" }, { "WM/VideoFrameRate", "video frame rate" },
		{ "WM/VideoHeight", "video height" }, { "WM/VideoWidth", "video width" },
		{ "WM/WMCollectionGroupID", "collection group ID" }, { "WM/WMCollectionID", "collection ID" }, { "WM/WMContentID", "content ID" },
		{ "WM/WMShadowFileSourceDRMType", "shadow file source DRM type" }, { "WM/WMShadowFileSourceFileType", "shadow file source file type" },
		{ "WM/Writer", "writer (lyricist)" }, { "WM/Year", "year" },
	};
	for ( const auto& n : names ) {
		if ( sName == n.sName )
			return n.sDescription;
	}
	return nullptr;
}

void CASFParser::DumpAttributeNameInfo( const std::string& sName, int hti ) const
{
	// marks the attribute names defined by Microsoft; other names at -v3 only (no warning, any name is allowed)
	if ( sName.empty() || IsTVAttribute( sName ) ) // TV attributes: see DumpAttributeValueExtras()
		return;
	const char* s = GetAttributeDescription( sName );
	if ( s )
		OSNodeCreateValue( hti, "-> standard attribute: " + std::string( s ) );
	else if ( Settings.nVerbosity >= 3 )
		OSNodeCreateValue( hti, "-> (non-standard) attribute name" );
}

void CASFParser::DumpAttributeValueExtras( const std::string& sName, DWORD nType, const BYTE* p, DWORD nSize, int hti ) const
{
	if ( IsTVAttribute( sName ) ) {
		OSNodeCreateValue( hti, "-> Media Center TV recording (DVR-MS/SBE) attribute" );
		if ( nType == 0x0004 && nSize >= 8 && sName.length() > 4 && sName.compare( sName.length() - 4, 4, "Time" ) == 0 ) {
			const QWORD ft = GetLE64( p ); // FILETIME
			if ( ft > 100000000000000000ULL && ft < 200000000000000000ULL )
				OSNodeCreateValue( hti, "-> " + FormatUTCDateTime( (long long)((ft - 116444736000000000ULL) / 10000000ULL) ) + " UTC" );
		}
	}
	if ( nType == 0x0006 && nSize >= 16 && (sName == "WM/MediaClassPrimaryID" || sName == "WM/MediaClassSecondaryID") ) {
		const std::string s = GetMediaClassName( GuidToString( p ) );
		OSNodeCreateValue( hti, "-> MediaClass: " + (s.empty() ? std::string( "unknown" ) : s) );
	}
}
void CASFParser::DumpPayloadExtensions( int hti, BYTE nStreamNumber, const BYTE* p, DWORD nSize ) const
{
	// Replicated Data after SizeOfMediaObject and PresentationTime: the Payload Extension Systems of the stream
	// (Extended Stream Properties Object) in declaration order, size 0xffff means a WORD length prefix.
	DWORD nPos = 0;
	auto it = m_PayloadExtensions.find( nStreamNumber );
	if ( it != m_PayloadExtensions.end() ) {
		for ( const PAYLOADEXTENSION& e : it->second ) {
			DWORD nLength = e.nDataSize;
			if ( nLength == 0xffff ) {
				if ( nSize - nPos < 2 ) {
					OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "RD: Replicated Data too short for Payload Extension length!" );
					nPos = nSize;
					break;
				}
				nLength = GetLE16( p + nPos );
				nPos += 2;
			}
			if ( nLength > nSize - nPos ) {
				OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "RD: Payload Extension " + ToString( e.guid ) + " length " + ToString( nLength ) + " exceeds remaining Replicated Data " + ToString( nSize - nPos ) + "!" );
				break;
			}
			DumpPayloadExtension( hti, e.guid, p + nPos, nLength );
			nPos += nLength;
		}
	}
	if ( nPos < nSize && Settings.nVerbosity >= 5 ) {
		const int htitmp = OSNodeCreateValue( hti, "RD: Additional Data (" + ToString( nSize - nPos ) + ")" );
		DumpBytes( p + nPos, nSize - nPos, htitmp );
	}
}

void CASFParser::DumpPayloadExtension( int hti, const GUID& guid, const BYTE* p, DWORD nSize ) const
{
	const std::string sGuid = ToString( guid );
	std::string s;
	if ( sGuid == "{399595ec-8667-4e2d-8fdb-98814ce76c1e}" && nSize >= 14 ) { // WMT_TIMECODE_EXTENSION_DATA, BCD hh:mm:ss:ff
		const DWORD nTimecode = GetLE32( p + 2 );
		s = "RD: Timecode: Range " + ToString( GetLE16( p ) ) + ", Timecode " + ToHexString( (BYTE)(nTimecode >> 24) ) + ":" + ToHexString( (BYTE)(nTimecode >> 16) )
			+ ":" + ToHexString( (BYTE)(nTimecode >> 8) ) + ":" + ToHexString( (BYTE)nTimecode ) + " (0x" + ToHexString( nTimecode ) + "), Userbits 0x"
			+ ToHexString( GetLE32( p + 6 ) ) + ", AmFlags 0x" + ToHexString( GetLE32( p + 10 ) );
	} else if ( sGuid == "{e165ec0e-19ed-45d7-b4a7-25cbd1e28e9b}" )
		s = "RD: FileName: \"" + UTF16ToString( p, nSize ) + "\"";
	else if ( sGuid == "{d590dc20-07bc-436c-9cf7-f3bbfbf1a4dc}" && nSize >= 1 ) {
		s = "RD: ContentType: 0x" + ToHexString( p[0] );
		if ( p[0] & 0x80 ) s += " Interlaced";
		if ( p[0] & 0x40 ) s += " TopFieldFirst";
		if ( p[0] & 0x20 ) s += " BottomFieldFirst";
		if ( p[0] & 0x10 ) s += " RepeatFirstField";
	} else if ( sGuid == "{1b1ee554-f9ea-4bc8-821a-376b74e4c4b8}" && nSize >= 2 )
		s = "RD: PixelAspectRatio: " + ToString( (WORD)p[0] ) + ":" + ToString( (WORD)p[1] );
	else if ( sGuid == "{c6bd9450-867f-4907-83a3-c77921b733ad}" && nSize >= 2 )
		s = "RD: SampleDuration (1ms): " + ToString( GetLE16( p ) );
	else if ( sGuid == "{6698b84e-0afa-4330-aeb2-1c0a98d7a44d}" )
		s = "RD: EncryptionSampleID: " + BytesToHex( p, nSize );
	else if ( sGuid == "{00e1af06-7bec-11d1-a582-00c04fc29cfb}" )
		s = "RD: DegradableJPEG: " + BytesToHex( p, nSize );
	else
		s = "RD: PayloadExtension " + sGuid + " (" + ToString( nSize ) + "): " + BytesToHex( p, nSize );
	OSNodeCreateValue( hti, s );
}

void CASFParser::DumpStreamSummary( int hti ) const
{
	// Per stream: Stream Properties (type, format), Codec List, Stream Bitrate Properties, Extended Stream Properties
	// (frame rate, language, names) and Language List; collected while parsing, as the Language List may follow the
	// Extended Stream Properties. The Codec List Object has no stream numbers; heuristic association per type
	// (audio/video): exactly one codec entry of a type -> it applies to all streams of that type; as many entries as
	// streams -> assigned in order of appearance (WM encoders write both in stream order); otherwise ambiguous.
	if ( Settings.nVerbosity < 2 || (m_StreamInfos.empty() && m_StreamExt.empty()) )
		return;
	hti = OSNodeCreateValue( hti, "Streams (summary; codec from the Codec List by stream type and order, heuristic)" );
	std::vector<WORD> numbers; // order of the Stream Properties Objects, then streams known from other objects only
	for ( const STREAMINFO& e : m_StreamInfos )
		numbers.push_back( e.nStreamNumber );
	for ( const auto& e : m_StreamExt ) {
		bool bKnown = false;
		for ( WORD n : numbers ) {
			if ( n == e.first )
				bKnown = true;
		}
		if ( !bKnown )
			numbers.push_back( e.first );
	}
	for ( WORD nNumber : numbers ) {
		const STREAMINFO* si = nullptr;
		for ( const STREAMINFO& e : m_StreamInfos ) {
			if ( e.nStreamNumber == nNumber )
				si = &e;
		}
		std::string s = "Stream #" + ToString( nNumber ) + ": " + (si ? si->sType : std::string( "no Stream Properties Object" ));
		if ( si && (si->nType == 1 || si->nType == 2) && !m_CodecEntries.empty() ) {
			std::vector<const CODECENTRY*> codecs;
			for ( const CODECENTRY& e : m_CodecEntries ) {
				if ( e.nType == si->nType )
					codecs.push_back( &e );
			}
			size_t nStreams = 0, nIndex = 0;
			for ( const STREAMINFO& e : m_StreamInfos ) {
				if ( e.nType == si->nType ) {
					if ( &e == si )
						nIndex = nStreams;
					++nStreams;
				}
			}
			const CODECENTRY* c = (codecs.size() == 1 ? codecs[0] : codecs.size() == nStreams ? codecs[nIndex] : nullptr);
			s += ", codec ";
			if ( c )
				s += "\"" + c->sName + "\"" + (c->sDescription.empty() ? std::string() : " (\"" + c->sDescription + "\")");
			else if ( codecs.empty() )
				s += "none listed";
			else
				s += "ambiguous (" + ToString( codecs.size() ) + " entries for " + ToString( nStreams ) + " streams)";
		}
		if ( si && !si->sFormat.empty() )
			s += ", " + si->sFormat;
		const auto it = m_StreamExt.find( nNumber );
		if ( it != m_StreamExt.end() ) {
			const STREAMEXT& x = it->second;
			if ( x.nAvgTimePerFrame > 0 && x.nAvgTimePerFrame <= 100000000 ) // ignore implausible values (more than 10 s per frame)
				s += ", " + FrameRateToString( x.nAvgTimePerFrame );
			if ( x.bBitrate )
				s += ", " + BitrateToString( x.nBitrate );
			else if ( x.bExtended && x.nAvgDataBitrate > 0 )
				s += ", " + BitrateToString( x.nAvgDataBitrate ) + " (Extended Stream Properties)";
			if ( x.bExtended )
				s += ", language " + GetLanguageName( x.nLanguageIndex );
			for ( const STREAMNAME& n : x.names ) {
				s += ", name '" + n.sName + "'";
				if ( !x.bExtended || n.nLanguageIndex != x.nLanguageIndex )
					s += " (" + GetLanguageName( n.nLanguageIndex ) + ")";
			}
		}
		OSNodeCreateValue( hti, s );
	}
}

std::string CASFParser::GetLanguageName( WORD nIndex ) const
{
	if ( nIndex < m_Languages.size() )
		return "\"" + m_Languages[nIndex] + "\"";
	return "index " + ToString( nIndex ) + (m_Languages.empty() ? " (no Language List)" : " (not in Language List)");
}

/*static*/ std::string CASFParser::MsToString( QWORD nMs )
{
	std::stringstream ss;
	ss.fill( '0' );
	ss << (nMs / 3600000u) << ':' << std::setw( 2 ) << (nMs / 60000u) % 60u << ':' << std::setw( 2 ) << (nMs / 1000u) % 60u << '.' << std::setw( 3 ) << nMs % 1000u;
	return ss.str();
}

/*static*/ std::string CASFParser::BitrateToString( DWORD nBps )
{
	std::stringstream ss;
	ss << std::fixed << std::setprecision( 1 ) << (double)nBps / 1000.0 << " kbit/s";
	return ss.str();
}

/*static*/ std::string CASFParser::FrameRateToString( QWORD nAvgTimePerFrame )
{
	std::stringstream ss;
	ss << std::fixed << std::setprecision( 3 ) << 10000000.0 / (double)nAvgTimePerFrame << " fps";
	return ss.str();
}

bool CASFParser::ReadObjectPayload( int hti, DWORD nSize, std::vector<BYTE>& v ) const
{
	if ( nSize < m_nMinHeaderSize ) {
		OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Object Size smaller than Header Size!" );
		return false;
	}
	const DWORD n = nSize - m_nMinHeaderSize;
	v.assign( (size_t)n + 1, 0 ); // never empty
	return n == 0 || ReadBytes( v.data(), n, hti );
}

bool CASFParser::DumpObject( int hti, DWORD nSize, const DDEF* ddef, DWORD nMaxCount )
{
	std::vector<BYTE> v;
	if ( !ReadObjectPayload( hti, nSize, v ) )
		return false;
	return DumpObjectPrefix( hti, nSize, v, nSize - m_nMinHeaderSize, ddef, nMaxCount );
}

bool CASFParser::DumpObjectPrefix( int hti, DWORD nSize, const std::vector<BYTE>& v, DWORD nValid, const DDEF* ddef, DWORD nMaxCount ) const
{
	// v holds the object payload (nSize - header); Dump() only gets the first nValid bytes, which were checked by the caller
	// (string lengths within the data, even for UTF-16), the rest is dumped as bytes
	const DWORD n = nSize - m_nMinHeaderSize;
	if ( nValid > n )
		nValid = n;
	const DWORD r = Dump( hti, nSize, v.data(), nValid, nSize, ddef, nMaxCount );
	if ( nValid < n ) {
		const int htitmp = OSNodeCreateAlert( hti + 1, CIOService::EPRIORITY::EP_ERROR, "Offset " + ToString( nValid ) + ": inconsistent length field, " + ToString( n - nValid ) + " bytes not parsed!" );
		DumpBytes( v.data() + nValid, n - nValid, htitmp );
		return false;
	}
	return r == n;
}
bool CASFParser::DumpPlayReadyObject( int hti, DWORD nSize ) const
{
	if ( nSize < m_nMinHeaderSize ) {
		OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Object Size smaller than Header Size!" );
		return false;
	}
	const DWORD n = nSize - m_nMinHeaderSize;
	hti = OSNodeCreate( hti, GetReadPos() - m_nMinHeaderSize, "PlayReady (Protection System Identifier)", "{9a04f079-9840-4286-ab92-e65be0885f95}", nSize );
	if ( n > 16 * 1024 * 1024 ) {
		OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "PlayReady object too large!" );
		return ReadSeekFwdDump( n );
	}
	std::vector<BYTE> v( n + 1 );
	if ( n > 0 && !ReadBytes( v.data(), n, hti ) )
		return false;
	const BYTE* p = v.data();
	// Layout: SystemID (GUID), SystemVersion (DWORD), DataSize (DWORD), Data (PlayReady Object);
	// if there is no known SystemID, but the data starts with its own length, it is taken as a bare PlayReady Object
	const std::string sSystemID = (n >= 24 ? GuidToString( p ) : std::string());
	if ( sSystemID == "{f4637010-03c3-42cd-b932-b48adf3a6a54}" || sSystemID == "{9a04f079-9840-4286-ab92-e65be0885f95}" ) {
		OSNodeCreateValue( hti, "00 SystemID: " + sSystemID + " (PlayReady)" );
		OSNodeCreateValue( hti, "16 SystemVersion: " + ToString( GetLE32( p + 16 ) ) );
		DWORD nDataSize = GetLE32( p + 20 );
		OSNodeCreateValue( hti, "20 DataSize: " + ToString( nDataSize ) );
		if ( nDataSize > n - 24 ) {
			OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "DataSize exceeds object, available " + ToString( n - 24 ) + "!" );
			nDataSize = n - 24;
		}
		DumpPlayReadyObjectData( p + 24, nDataSize, hti );
		if ( n - 24 > nDataSize ) {
			const int htitmp = OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Additional Data " + ToString( n - 24 - nDataSize ) );
			DumpBytes( p + 24 + nDataSize, n - 24 - nDataSize, htitmp );
		}
	} else if ( n >= 6 && GetLE32( p ) >= 6 && GetLE32( p ) <= n )
		DumpPlayReadyObjectData( p, n, hti );
	else {
		OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_WARNING, "Unknown PlayReady object layout!" );
		DumpBytes( p, n, hti );
	}
	return true;
}

void CASFParser::DumpPlayReadyObjectData( const BYTE* p, DWORD nSize, int hti ) const
{
	// PlayReady Object: DWORD Length, WORD RecordCount, Records { WORD Type, WORD Length, BYTE Value[Length] }
	if ( nSize < 6 ) {
		OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "PlayReady Object too small!" );
		DumpBytes( p, nSize, hti );
		return;
	}
	DWORD nLength = GetLE32( p );
	const WORD nCount = GetLE16( p + 4 );
	hti = OSNodeCreateValue( hti, "PlayReady Object: Length " + ToString( nLength ) + ", RecordCount " + ToString( nCount ) );
	if ( nLength > nSize ) {
		OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "PlayReady Object Length exceeds available data " + ToString( nSize ) + "!" );
		nLength = nSize;
	} else if ( nLength < nSize )
		OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_WARNING, "PlayReady Object Length smaller than available data " + ToString( nSize ) + "!" );
	if ( nLength < 6 )
		return;
	DWORD nPos = 6;
	for ( WORD i = 0; i < nCount; ++i ) {
		if ( nLength - nPos < 4 ) {
			OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "PlayReady Record #" + ToString( i + 1 ) + " truncated!" );
			break;
		}
		const WORD nType = GetLE16( p + nPos );
		DWORD nRecordLength = GetLE16( p + nPos + 2 );
		nPos += 4;
		const char* sType = (nType == 1 ? "Rights Management Header" : nType == 2 ? "Reserved" : nType == 3 ? "Embedded License Store" : "undefined");
		const int htitmp = OSNodeCreateValue( hti, "Record #" + ToString( i + 1 ) + ": Type " + ToString( nType ) + " (" + sType + "), Length " + ToString( nRecordLength ) );
		if ( nRecordLength > nLength - nPos ) {
			OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_ERROR, "Record Length exceeds PlayReady Object!" );
			nRecordLength = nLength - nPos;
		}
		const BYTE* r = p + nPos;
		if ( nType == 1 ) { // UTF-16LE XML <WRMHEADER ...>
			const std::string sXml = UTF16ToString( r, nRecordLength );
			const size_t v = sXml.find( "version=\"" );
			if ( v != std::string::npos && sXml.find( '"', v + 9 ) != std::string::npos )
				OSNodeCreateValue( htitmp, "Version: " + sXml.substr( v + 9, sXml.find( '"', v + 9 ) - v - 9 ) );
			static constexpr const char* sTags[] = { "KID", "LA_URL", "LUI_URL", "DS_ID", "CHECKSUM" };
			for ( const char* sTag : sTags ) {
				const std::string s = XmlGetElement( sXml, sTag );
				if ( !s.empty() )
					OSNodeCreateValue( htitmp, std::string( sTag ) + ": " + s );
			}
			if ( Settings.nVerbosity >= 3 )
				OSNodeCreateValue( htitmp, "XML: " + sXml );
		} else if ( Settings.nVerbosity >= 4 )
			DumpBytes( r, (nRecordLength > 256 ? 256 : nRecordLength), htitmp );
		nPos += nRecordLength;
	}
	if ( nPos < nLength )
		OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_WARNING, ToString( nLength - nPos ) + " bytes after last PlayReady Record!" );
}

/*static*/ bool CASFParser::Probe( BYTE buffer[12] )
{
	DWORD* fcc = reinterpret_cast<DWORD*>( buffer ); 
	return (fcc[0] == 0x75b22630);
}

bool CASFParser::ReadSize( QWORD &n, int hti ) const
{ 
	if ( !ReadBytes( &n, sizeof( n ), hti ) )
		return false;
	if ( GetReadTotalBytes() + n - m_nMinHeaderSize > GetReadFileSize() ) 
		OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Chunk size (" + ToString( n ) + ") greater File size (" + ToString( GetReadFileSize() + m_nMinHeaderSize - GetReadTotalBytes() ) + "), File may be truncated!" );
	return true;
}
