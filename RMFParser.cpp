#include "RMFParser.h"
#include "CodecAudio.h"
//#include "AVIParser.h"
#include "RIFFParser.h"

// https://common.helixcommunity.org/nonav/2003/HCS_SDK_r5/htmfiles/rmff.htm
// TODO Man sieht die Version nirgends


/*static*/ const WORD CRMFParser::m_nMinHeaderSize = static_cast<WORD>( sizeof( DWORD ) + sizeof( DWORD ) + sizeof( WORD ) );


CRMFParser::CRMFParser( CIOService& ioservice ) : CRIFFParser( ioservice )
{
	SetParams( false, true );
}

bool CRMFParser::ReadFile( int hti )
{ 
	BYTE magic[4] = {};
	if ( GetReadFileSize() >= sizeof( magic ) ) {
		if ( !ReadBytes( magic, sizeof( magic ), hti ) )
			return false;
		ReadSeek( -(int)sizeof( magic ) );
	}
	if ( GetFourCC( magic ) == m_fccRealAudio ) { // standalone RealAudio file
		if ( ReadRaFile( hti ) )
			m_sSummary = "This is a RealAudio file.";
		else
			m_sSummary = "This might not be a valid RealAudio file.";
		return true;
	}
	const bool bOk = ReadChunk( hti, GetReadFileSize() );
	if ( !m_bHeaderSummaryDone )
		DumpHeaderSummary( hti );
	CheckConsistency( hti );
	if ( bOk )
		m_sSummary = "This is a Real Media file."; // TODO
	else
		m_sSummary = "This might not be a valid Real Media file.";
	return true; // all done
}



bool CRMFParser::ReadChunk( int hti, QWORD nParentSize )
{
FOURCC fcc;
DWORD nSize;
WORD nVersion;
int htitmp;
	
	while ( nParentSize >= 8 ) {
		OSStatsSet( GetReadPos() );
		if ( GetReadTotalBytes() >= GetReadFileSize() )
			return false;
		// tokens without the common object header: ID3v1 tag and metadata footer at the end of the file
		const QWORD nRemaining = GetReadFileSize() - GetReadPos();
		BYTE peek[4] = {};
		if ( nRemaining >= sizeof( peek ) ) {
			if ( !ReadBytes( peek, sizeof( peek ), hti ) )
				return false;
			ReadSeek( -(int)sizeof( peek ) );
		}
		if ( nRemaining == m_nId3v1Size && nParentSize >= m_nId3v1Size && peek[0] == 'T' && peek[1] == 'A' && peek[2] == 'G' ) {
			if ( !ReadId3v1Tag( hti ) )
				return false;
			nParentSize -= m_nId3v1Size;
			continue;
		}
		if ( GetFourCC( peek ) == FCC('RMJE') && nParentSize >= m_nRmjeSize ) {
			if ( !ReadRmjeFooter( hti ) )
				return false;
			nParentSize -= m_nRmjeSize;
			continue;
		}
		if ( !ReadTypeSizeVersion( fcc, nSize, nVersion, hti ) )
			return false;
		if ( nSize < m_nMinHeaderSize ) {
			OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Chunk Size smaller than Header Size!" );
			nParentSize = (nParentSize > m_nMinHeaderSize ? nParentSize - m_nMinHeaderSize : 0);
			break;
		}
		if ( nSize > nParentSize ) {
			OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Token Size greater Chunk Size!" );
			if ( !Settings.bForceChunkSize )
				nSize = (DWORD)nParentSize;
			else 
				nParentSize = nSize;
		} 
		nParentSize -= nSize;

		if ( nSize > m_nMaxHeaderChunkSize && (fcc == FCC('.RMF') || fcc == FCC('PROP') || fcc == FCC('MDPR') || fcc == FCC('CONT')) ) {
			htitmp = OSNodeCreate( hti, GetReadPos() - m_nMinHeaderSize, "V" + ToString( nVersion ) + " Chunk", fcc, nSize );
			OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_ERROR, "Chunk Size implausible for a header chunk, skipped!" );
			if ( !ReadSeekFwdDump( nSize - m_nMinHeaderSize, htitmp ) )
				return false;
			continue;
		}

		switch ( fcc ) {
		case FCC('.RMF'): 
			if ( nVersion != 0 && nVersion != 1 )
				OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_WARNING, "Unexpected Version V" + ToString( nVersion ) );
			if ( !ReadHrmfChunk( hti, nSize - m_nMinHeaderSize, nVersion ) ) 
				return false;
			break; 
		case FCC('PROP'): 
			if ( nVersion != 0 )
				OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Unexpected Version V" + ToString( nVersion ) );
			if ( !ReadPropChunk( hti, nSize - m_nMinHeaderSize ) ) 
				return false;
			break; 
		case FCC('MDPR'): 
			if ( nVersion != 0 )
				OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Unexpected Version V" + ToString( nVersion ) );
			if ( !ReadMdprChunk( hti, nSize - m_nMinHeaderSize ) ) 
				return false;
			break; 
		case FCC('CONT'): 
			if ( nVersion != 0 )
				OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Unexpected Version V" + ToString( nVersion ) );
			if ( !ReadContChunk( hti, nSize - m_nMinHeaderSize ) ) 
				return false;
			break; 
		case FCC('DATA'): 
			if ( nVersion != 0 )
				OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Unexpected Version V" + ToString( nVersion ) );
			if ( !ReadDataChunk( hti, nSize - m_nMinHeaderSize ) ) 
				return false;
			break; 
		case FCC('INDX'): 
			if ( nVersion != 0 )
				OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Unexpected Version V" + ToString( nVersion ) );
			if ( !ReadIndxChunk( hti, nSize - m_nMinHeaderSize ) ) 
				return false;
			break; 
		case FCC('RMMD'): // CAUTION does not have version!
			ReadSeek( -2 );
			if ( !ReadRmmdChunk( hti, nSize - m_nMinHeaderSize + 2 ) ) // was nSize - m_nMinHeaderSize: left 2 bytes unread
				return false;
			break; 
		case FCC('.SUB'): // Subtitles
			if ( !ReadSubtChunk( hti, nSize - m_nMinHeaderSize, nVersion ) ) 
				return false;
			break; 
		default:
			htitmp = OSNodeCreate( hti, GetReadPos() - m_nMinHeaderSize, "V" + ToString( nVersion ) + " Chunk", fcc, nSize );
			OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_ERROR, "Unexpected Token!" );
			if ( !ReadSeekFwdDump( nSize - m_nMinHeaderSize, htitmp ) )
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

bool CRMFParser::ReadHrmfChunk( int hti, DWORD nChunkSize, WORD nVersion ) 
{
	if ( nVersion == 0 ) {
		static constexpr DDEF ddef = {
			2, "Real Media File (V0)", "'.RMF'", 8, 8,
			DDEF::DESC::DT_DWORD, 0, 3, "FileVersion", nullptr, nullptr,
			DDEF::DESC::DT_DWORD, 0, 3, "NumHeaders", nullptr, nullptr,
		};
		return (Dump( hti, m_nMinHeaderSize, nChunkSize + m_nMinHeaderSize, &ddef ) >= nChunkSize);
	} else if ( nVersion == 1 ) {
		static constexpr DDEF ddef = {
			2, "Real Media File (V1)", "'.RMF'", 8, 8,
			DDEF::DESC::DT_DWORD, 0, 3, "FileVersion", nullptr, nullptr,
			DDEF::DESC::DT_DWORD, 0, 3, "NumHeaders", nullptr, nullptr,
		};
		return (Dump( hti, m_nMinHeaderSize, nChunkSize + m_nMinHeaderSize, &ddef ) >= nChunkSize);
	} else
		TRACE3( "%s (%s): Wrong Version %u.\n", __FUNCTION__, m_sIFilename.c_str(), nVersion );
	return true;
}

bool CRMFParser::ReadPropChunk( int hti, DWORD nChunkSize )
{
	static constexpr DDEFV ddefv1 =	{
		4, DDEFV::VDT_POSTFIX,
		0x0001, "HX_SAVE_ENABLED", DDEFV::DESC::VDTV_BITFIELD,
		0x0002, "HX_PERFECT_PLAY_ENABLED", DDEFV::DESC::VDTV_BITFIELD,
		0x0004, "HX_LIVE_BROADCAST", DDEFV::DESC::VDTV_BITFIELD,
		0xFFF8, "Reserved Flags", DDEFV::DESC::VDTV_BITFIELD,
	};
	m_Prop = RMPROP();
	/*static*/ const DDEF ddef = { // not static, values are stored for the consistency checks
		11, "Properties (V0)", "'PROP'", 40, 40,
		DDEF::DESC::DT_DWORD, 0, 3, "MaxBitRate", nullptr, &m_Prop.nMaxBitRate,
		DDEF::DESC::DT_DWORD, 0, 3, "AvgBitRate", nullptr, &m_Prop.nAvgBitRate,
		DDEF::DESC::DT_DWORD, 0, 3, "MaxPacketSize", nullptr, &m_Prop.nMaxPacketSize,
		DDEF::DESC::DT_DWORD, 0, 3, "AvgPacketSize", nullptr, &m_Prop.nAvgPacketSize,
		DDEF::DESC::DT_DWORD, 0, 3, "NumPackets", nullptr, &m_Prop.nNumPackets,
		DDEF::DESC::DT_DWORD, 0, 3, "Duration [ms]", nullptr, &m_Prop.nDuration,
		DDEF::DESC::DT_DWORD, 0, 3, "Preroll [ms]", nullptr, &m_Prop.nPreroll,
		DDEF::DESC::DT_DWORD, 0, 3, "IndexOffset", nullptr, &m_Prop.nIndexOffset,
		DDEF::DESC::DT_DWORD, 0, 3, "DataOffset", nullptr, &m_Prop.nDataOffset,
		DDEF::DESC::DT_WORD, 0, 3, "NumStreams", nullptr, &m_Prop.nNumStreams,
		DDEF::DESC::DT_WORD, 0 | DDEF::DESC::DTL_HEX, 3, "Flags", &ddefv1, &m_Prop.nFlags,
	};
	const bool bOk = (Dump( hti, m_nMinHeaderSize, nChunkSize + m_nMinHeaderSize, &ddef ) >= nChunkSize);
	m_Prop.bValid = bOk && nChunkSize >= 40;
	return bOk;
}

bool CRMFParser::ReadMdprChunk( int hti, DWORD nChunkSize )
{
	static constexpr DDEF ddef = {
		14, "Media Properties (V0)", "'MDPR'", 36, 0,
		DDEF::DESC::DT_WORD, 0, 3, "StreamNumber", nullptr, nullptr,
		DDEF::DESC::DT_DWORD, 0, 3, "MaxBitRate", nullptr, nullptr,
		DDEF::DESC::DT_DWORD, 0, 3, "AvgBitRate", nullptr, nullptr,
		DDEF::DESC::DT_DWORD, 0, 3, "MaxPacketSize", nullptr, nullptr,
		DDEF::DESC::DT_DWORD, 0, 3, "AvgPacketSize", nullptr, nullptr,
		DDEF::DESC::DT_DWORD, 0, 3, "StartTime [ms]", nullptr, nullptr,
		DDEF::DESC::DT_DWORD, 0, 3, "Preroll [ms]", nullptr, nullptr,
		DDEF::DESC::DT_DWORD, 0, 3, "Duration [ms]", nullptr, nullptr,
		DDEF::DESC::DT_BYTE, 0, 3, "StreamNameLength", nullptr, nullptr,
		DDEF::DESC::DT_MBCSSTRING, -1, 3, "StreamName", nullptr, nullptr,
		DDEF::DESC::DT_BYTE, 0, 3, "MimeTypeLength", nullptr, nullptr,
		DDEF::DESC::DT_MBCSSTRING, -1, 3, "MimeType", nullptr, nullptr,
		DDEF::DESC::DT_DWORD, 0, 3, "TypeSpecificLength", nullptr, nullptr,
		DDEF::DESC::DT_CALLBACK, -1, 3, "TypeSpecificData", nullptr, nullptr,
	};
	// read into a buffer: displayed via Dump() and analyzed for the summary (independent of the verbosity)
	std::vector<BYTE> buf( (size_t)nChunkSize + 1 );
	if ( nChunkSize > 0 && !ReadBytes( buf.data(), nChunkSize, hti ) )
		return false;
	// the Pascal strings must fit, Dump() does not expect strings beyond the data
	const DWORD nStrings = (nChunkSize > 30 ? PascalStringsLength( buf.data(), nChunkSize, 30, 2 ) : (DWORD)-1);
	if ( nChunkSize >= 30 && nStrings == (DWORD)-1 ) {
		const int htitmp = OSNodeCreate( hti, GetReadPos() - nChunkSize - m_nMinHeaderSize, "Media Properties (V0)", "'MDPR'", (QWORD)nChunkSize + m_nMinHeaderSize );
		OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_ERROR, "StreamName/MimeType exceed the Chunk!" );
		DumpBytes( buf.data(), nChunkSize, htitmp );
		AnalyzeMdpr( htitmp, buf.data(), nChunkSize );
		return true;
	}
	const DWORD r = Dump( hti, nChunkSize + m_nMinHeaderSize, buf.data(), nChunkSize, nChunkSize + m_nMinHeaderSize, &ddef );
	AnalyzeMdpr( hti + 1, buf.data(), nChunkSize );
	return r >= nChunkSize;
}

void CRMFParser::AnalyzeMdpr( int hti, const BYTE* p, DWORD nSize )
{
	++m_nMdprCount;
	if ( nSize < 31 )
		return;
	const WORD nStream = GetBE16( p );
	RMSTREAMINFO& s = m_mStreams[nStream];
	if ( s.bMdpr )
		OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Duplicate StreamNumber " + ToString( nStream ) + "!" );
	s.bMdpr = true;
	s.nMaxBitRate = GetBE32( p + 2 );
	s.nAvgBitRate = GetBE32( p + 6 );
	s.nMaxPacketSize = GetBE32( p + 10 );
	s.nAvgPacketSize = GetBE32( p + 14 );
	s.nDuration = GetBE32( p + 26 );
	DWORD nPos = 30;
	nPos += 1 + (DWORD)p[nPos]; // stream name
	if ( nPos >= nSize )
		return;
	const BYTE nMimeLen = p[nPos++];
	if ( nMimeLen > nSize - nPos )
		return;
	s.sMime = ToStringFromMBCS( reinterpret_cast<const char08*>( p + nPos ), nMimeLen );
	nPos += nMimeLen;
	if ( nSize - nPos < 4 )
		return;
	DWORD nTsLen = GetBE32( p + nPos );
	nPos += 4;
	if ( nTsLen > nSize - nPos )
		nTsLen = nSize - nPos;
	const BYTE* ts = p + nPos;

	WORD nVersion, nSampleRate, nSampleSize, nChannels;
	FOURCC fccCodec, fccInterleaver;
	const BYTE* ra = nullptr;
	DWORD nRaSize = 0;
	if ( nTsLen >= 4 && GetFourCC( ts ) == m_fccRealAudio ) {
		ra = ts;
		nRaSize = nTsLen;
	} else if ( nTsLen >= 10 && GetFourCC( ts ) == FCC('MLTI') ) { // describe the first sub stream
		DWORD n = 4 + 2 + 2 * (DWORD)GetBE16( ts + 4 );
		if ( n + 2 + 4 <= nTsLen && GetBE16( ts + n ) > 0 ) {
			s.sCodec = "MLTI with " + ToString( GetBE16( ts + n ) ) + " sub streams";
			const DWORD nSub = GetBE32( ts + n + 2 );
			n += 6;
			if ( nSub <= nTsLen - n && nSub >= 4 && GetFourCC( ts + n ) == m_fccRealAudio ) {
				ra = ts + n;
				nRaSize = nSub;
			}
		}
	}
	if ( ra && GetRealAudioInfo( ra, nRaSize, nVersion, fccCodec, fccInterleaver, nSampleRate, nSampleSize, nChannels ) ) {
		if ( !s.sCodec.empty() )
			s.sCodec += ", first: ";
		s.sCodec += "RealAudio V" + ToString( nVersion ) + " " + FCCToString( fccCodec ) + " " + LookupName( m_ddefvRaCodec, fccCodec ) + ", " + ToString( nSampleRate ) + " Hz, " + ToString( nChannels ) + " ch";
	} else if ( nTsLen >= 26 && GetFourCC( ts + 4 ) == FCC('VIDO') ) {
		const FOURCC fcc = GetFourCC( ts + 8 );
		const double fps = (double)GetBE32( ts + 22 ) / 65536.0;
		s.sCodec = FCCToString( fcc ) + " " + LookupName( m_ddefvRvCodec, fcc ) + ", " + ToString( GetBE16( ts + 12 ) ) + "x" + ToString( GetBE16( ts + 14 ) ) + ", " + ToString( fps ) + " fps";
	} else if ( s.sMime.substr( 0, 8 ) == "logical-" ) {
		RMLOGICALSTREAM ls;
		ls.nMdprStream = nStream;
		ls.sMime = s.sMime;
		if ( AnalyzeLogicalStream( ts, nTsLen, ls ) ) {
			s.sCodec = "logical stream with " + ToString( ls.vPhysical.size() ) + " physical streams";
			m_vLogical.push_back( ls );
		}
	}
	if ( !s.sCodec.empty() )
		OSNodeCreateValue( hti, 2, "Stream #" + ToString( nStream ) + ": " + s.sMime + ", " + s.sCodec );
}

/*static*/ bool CRMFParser::AnalyzeLogicalStream( const BYTE* p, DWORD nSize, RMLOGICALSTREAM& ls )
{
	if ( nSize < 8 || GetBE16( p + 4 ) != 0 )
		return false;
	DWORD nPos = 6;
	const WORD nPhys = GetBE16( p + nPos );
	nPos += 2;
	if ( (DWORD)nPhys * 6 > nSize - nPos )
		return false;
	for ( WORD i = 0; i < nPhys; ++i )
		ls.vPhysical.push_back( GetBE16( p + nPos + 2 * (DWORD)i ) );
	nPos += 2 * (DWORD)nPhys;
	for ( WORD i = 0; i < nPhys; ++i )
		ls.vDataOffsets.push_back( GetBE32( p + nPos + 4 * (DWORD)i ) );
	nPos += 4 * (DWORD)nPhys;
	if ( nSize - nPos < 2 )
		return true;
	const WORD nRules = GetBE16( p + nPos );
	nPos += 2;
	if ( (DWORD)nRules * 2 > nSize - nPos )
		return true;
	nPos += 2 * (DWORD)nRules;
	if ( nSize - nPos < 2 )
		return true;
	const WORD nProps = GetBE16( p + nPos );
	nPos += 2;
	for ( WORD i = 0; i < nProps; ++i ) {
		if ( nSize - nPos < 7 )
			break;
		const BYTE nNameLen = p[nPos + 6];
		if ( (DWORD)nNameLen + 6 > nSize - nPos - 7 )
			break;
		const std::string sName( reinterpret_cast<const char*>( p + nPos + 7 ), nNameLen );
		DWORD n = nPos + 7 + nNameLen;
		const DWORD nType = GetBE32( p + n );
		const WORD nValueLen = GetBE16( p + n + 4 );
		n += 6;
		if ( nValueLen > nSize - n )
			break;
		if ( sName == "ASMRuleBook" && nType == 2 ) {
			ls.sRuleBook = ToStringFromMBCS( reinterpret_cast<const char08*>( p + n ), nValueLen );
			ls.bRuleBook = true;
		}
		nPos = n + nValueLen;
	}
	return true;
}

/*static*/ bool CRMFParser::GetRealAudioInfo( const BYTE* p, DWORD nSize, WORD& nVersion, FOURCC& fccCodec, FOURCC& fccInterleaver, WORD& nSampleRate, WORD& nSampleSize, WORD& nChannels )
{
	nVersion = 0; fccCodec = 0; fccInterleaver = 0; nSampleRate = 0; nSampleSize = 0; nChannels = 0;
	if ( nSize < 6 || GetFourCC( p ) != m_fccRealAudio )
		return false;
	nVersion = GetBE16( p + 4 );
	if ( nVersion == 3 ) { // 14.4, always 8000 Hz mono
		fccCodec = FCC('lpcJ');
		fccInterleaver = FCC('Int0');
		nSampleRate = 8000;
		nChannels = 1;
		return true;
	} else if ( nVersion == 4 ) {
		if ( nSize < 57 )
			return false;
		nSampleRate = GetBE16( p + 48 );
		nSampleSize = GetBE16( p + 52 );
		nChannels = GetBE16( p + 54 );
		DWORD nPos = 56;
		BYTE n = p[nPos];
		if ( n == 4 && nPos + 5 <= nSize )
			fccInterleaver = GetFourCC( p + nPos + 1 );
		nPos += 1 + (DWORD)n;
		if ( nPos < nSize ) {
			n = p[nPos];
			if ( n == 4 && nPos + 5 <= nSize )
				fccCodec = GetFourCC( p + nPos + 1 );
		}
		return true;
	} else if ( nVersion == 5 ) {
		if ( nSize < 70 )
			return false;
		nSampleRate = GetBE16( p + 54 );
		nSampleSize = GetBE16( p + 58 );
		nChannels = GetBE16( p + 60 );
		fccInterleaver = GetFourCC( p + 62 );
		fccCodec = GetFourCC( p + 66 );
		return true;
	}
	return false;
}

/*static*/ DWORD CRMFParser::PascalStringsLength( const BYTE* p, DWORD nSize, DWORD nPos, DWORD nCount )
{
	const DWORD nStart = nPos;
	for ( DWORD i = 0; i < nCount; ++i ) {
		if ( nPos >= nSize )
			return (DWORD)-1;
		nPos += 1 + (DWORD)p[nPos];
		if ( nPos > nSize )
			return (DWORD)-1;
	}
	return nPos - nStart;
}

/*static*/ std::string CRMFParser::LookupName( const DDEFV& ddefv, DWORD_PTR nValue )
{
	for ( DWORD i = 0; i < ddefv.nFieldCount; ++i ) {
		if ( ddefv.desc[i].nValue == nValue )
			return ToString( ddefv.desc[i].sDescription );
	}
	return "(unknown)";
}

bool CRMFParser::DumpPart( int hti, const BYTE* p, DWORD nSize, DWORD& nPos, DWORD nWant, const DDEF* ddef ) const
{ // Dumps nWant bytes at nPos, false if there are not enough bytes (the rest is dumped by Dump())
	const DWORD n = (nPos < nSize ? std::min<DWORD>( nWant, nSize - nPos ) : 0);
	if ( n == 0 ) {
		if ( nWant > 0 )
			OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Missing Data " + ToString( nWant ) );
		return nWant == 0;
	}
	Dump( hti, n, p + nPos, n, n, ddef );
	nPos += n;
	if ( n < nWant )
		OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Data truncated, " + ToString( nWant - n ) + " Bytes missing!" );
	return n == nWant;
}

/*static*/ const CParser::DDEFV CRMFParser::m_ddefvRaCodec = {
	9, DDEFV::VDT_INFIX,
	FCC('lpcJ'), "RealAudio 1.0 (14.4)", DDEFV::DESC::VDTV_VALUE,
	FCC('28_8'), "RealAudio 2.0 (28.8)", DDEFV::DESC::VDTV_VALUE,
	FCC('dnet'), "AC-3 (Dolby)", DDEFV::DESC::VDTV_VALUE,
	FCC('sipr'), "RealAudio Voice (Sipro/ACELP.net)", DDEFV::DESC::VDTV_VALUE,
	FCC('cook'), "RealAudio G2/8 (Cook)", DDEFV::DESC::VDTV_VALUE,
	FCC('atrc'), "ATRAC3", DDEFV::DESC::VDTV_VALUE,
	FCC('raac'), "AAC (RealAudio 10)", DDEFV::DESC::VDTV_VALUE,
	FCC('racp'), "HE-AAC (RealAudio 10)", DDEFV::DESC::VDTV_VALUE,
	FCC('ralf'), "RealAudio Lossless", DDEFV::DESC::VDTV_VALUE,
};
/*static*/ const CParser::DDEFV CRMFParser::m_ddefvRaInterleaver = {
	6, DDEFV::VDT_INFIX,
	FCC('Int0'), "no interleaving", DDEFV::DESC::VDTV_VALUE,
	FCC('Int4'), "Interleaver 4 (28.8)", DDEFV::DESC::VDTV_VALUE,
	FCC('genr'), "generic interleaver (Cook, ATRAC3)", DDEFV::DESC::VDTV_VALUE,
	FCC('sipr'), "Sipro interleaver", DDEFV::DESC::VDTV_VALUE,
	FCC('vbrs'), "VBR, simple framing", DDEFV::DESC::VDTV_VALUE,
	FCC('vbrf'), "VBR, fragmented framing", DDEFV::DESC::VDTV_VALUE,
};
/*static*/ const CParser::DDEFV CRMFParser::m_ddefvRvCodec = {
	5, DDEFV::VDT_INFIX,
	FCC('RV10'), "RealVideo 1.0", DDEFV::DESC::VDTV_VALUE,
	FCC('RV20'), "RealVideo G2", DDEFV::DESC::VDTV_VALUE,
	FCC('RV30'), "RealVideo 8", DDEFV::DESC::VDTV_VALUE,
	FCC('RV40'), "RealVideo 9/10", DDEFV::DESC::VDTV_VALUE,
	FCC('RV60'), "RealVideo 11 (RealMedia HD)", DDEFV::DESC::VDTV_VALUE,
};

/*virtual*/ DWORD CRMFParser::ParserCallback( const std::string& /*sGuid*/, DWORD nSize, const BYTE *buffer, DWORD pos, int hti, const VALUE_STACK& vstack, DWORD nField ) const
{
	if ( nField < 2 || nField - 2 >= vstack.size() )
		return nSize;
	DumpTypeSpecificData( hti, buffer + pos, nSize, vstack[nField-2].s );
	return nSize;
}

DWORD CRMFParser::DumpTypeSpecificData( int hti, const BYTE* p, DWORD nSize, const std::string& sMime ) const
{
	if ( nSize == 0 )
		return 0;
	DWORD nUsed;
	if ( nSize >= 4 && GetFourCC( p ) == m_fccRealAudio )
		nUsed = DumpRealAudioHeader( hti, p, nSize, false );
	else if ( nSize >= 8 && GetFourCC( p + 4 ) == FCC('VIDO') )
		nUsed = DumpRealVideoHeader( hti, p, nSize );
	else if ( nSize >= 4 && GetFourCC( p ) == FCC('MLTI') ) // multirate (SureStream) physical stream
		nUsed = DumpMultiStream( hti, p, nSize );
	else if ( sMime.substr( 0, 8 ) == "logical-" )
		nUsed = DumpLogicalStream( hti, p, nSize, sMime );
	else {
		OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_INFO, "Unknown Type Specific Data for \"" + sMime + "\"" );
		DumpBytes( p, nSize, hti );
		return nSize;
	}
	if ( nUsed < nSize ) {
		OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_INFO, "Additional Data " + ToString( nSize - nUsed ) );
		DumpBytes( p + nUsed, nSize - nUsed, hti );
	}
	return nSize;
}

// RealAudio header ('.ra\xfd'), layout according to ffmpeg rmdec.c rm_read_audio_stream_info()
DWORD CRMFParser::DumpRealAudioHeader( int hti, const BYTE* p, DWORD nSize, bool bStandalone ) const
{
	static constexpr DDEF ddefMagic = {
		2, nullptr, nullptr, 0, 0,
		DDEF::DESC::DT_FCC, 0, 3, "Magic", nullptr, nullptr, // '.ra\xfd'
		DDEF::DESC::DT_WORD, 0, 3, "Version", nullptr, nullptr, // 3, 4 or 5
	};
	static constexpr DDEF ddefCommon = {
		14, nullptr, nullptr, 0, 0,
		DDEF::DESC::DT_WORD, 0, 3, "HeaderRevision", nullptr, nullptr,
		DDEF::DESC::DT_FCC, 0, 3, "Signature", nullptr, nullptr, // .ra4, .ra5
		DDEF::DESC::DT_DWORD, 0, 3, "DataSize", nullptr, nullptr,
		DDEF::DESC::DT_WORD, 0, 3, "Version2", nullptr, nullptr,
		DDEF::DESC::DT_DWORD, 0, 3, "HeaderSize", nullptr, nullptr,
		DDEF::DESC::DT_WORD, 0, 3, "Flavor", nullptr, nullptr,
		DDEF::DESC::DT_DWORD, 0, 3, "CodedFrameSize", nullptr, nullptr,
		DDEF::DESC::DT_DWORD, 0, 3, "Unknown", nullptr, nullptr,
		DDEF::DESC::DT_DWORD, 0, 3, "BytesPerMinute", nullptr, nullptr, // ffmpeg: used as bitrate for V4
		DDEF::DESC::DT_DWORD, 0, 3, "Unknown", nullptr, nullptr,
		DDEF::DESC::DT_WORD, 0, 3, "SubPacketH (Interleave Factor)", nullptr, nullptr,
		DDEF::DESC::DT_WORD, 0, 3, "FrameSize (Block Align)", nullptr, nullptr,
		DDEF::DESC::DT_WORD, 0, 3, "SubPacketSize", nullptr, nullptr,
		DDEF::DESC::DT_WORD, 0, 3, "Unknown", nullptr, nullptr,
	};
	static constexpr DDEF ddefV4 = {
		4, nullptr, nullptr, 0, 0,
		DDEF::DESC::DT_WORD, 0, 3, "SampleRate", nullptr, nullptr,
		DDEF::DESC::DT_WORD, 0, 3, "Unknown", nullptr, nullptr,
		DDEF::DESC::DT_WORD, 0, 3, "SampleSize", nullptr, nullptr,
		DDEF::DESC::DT_WORD, 0, 3, "Channels", nullptr, nullptr,
	};
	static constexpr DDEF ddefV4Str = {
		4, nullptr, nullptr, 0, 0,
		DDEF::DESC::DT_BYTE, 0, 3, "InterleaverLength", nullptr, nullptr,
		DDEF::DESC::DT_MBCSSTRING, -1, 3, "Interleaver", nullptr, nullptr,
		DDEF::DESC::DT_BYTE, 0, 3, "CodecLength", nullptr, nullptr,
		DDEF::DESC::DT_MBCSSTRING, -1, 3, "Codec", nullptr, nullptr,
	};
	static constexpr DDEF ddefV5 = {
		7, nullptr, nullptr, 0, 0,
		DDEF::DESC::DT_BYTES, 6, 3, "Unknown", nullptr, nullptr,
		DDEF::DESC::DT_WORD, 0, 3, "SampleRate", nullptr, nullptr,
		DDEF::DESC::DT_WORD, 0, 3, "Unknown", nullptr, nullptr,
		DDEF::DESC::DT_WORD, 0, 3, "SampleSize", nullptr, nullptr,
		DDEF::DESC::DT_WORD, 0, 3, "Channels", nullptr, nullptr,
		DDEF::DESC::DT_FCC, 0, 3, "Interleaver", &m_ddefvRaInterleaver, nullptr,
		DDEF::DESC::DT_FCC, 0, 3, "Codec", &m_ddefvRaCodec, nullptr,
	};
	static constexpr DDEF ddefExtra4 = {
		2, nullptr, nullptr, 0, 0,
		DDEF::DESC::DT_BYTES, 3, 3, "Unknown", nullptr, nullptr,
		DDEF::DESC::DT_DWORD, 0, 3, "CodecExtradataLength", nullptr, nullptr,
	};
	static constexpr DDEF ddefExtra5 = {
		2, nullptr, nullptr, 0, 0,
		DDEF::DESC::DT_BYTES, 4, 3, "Unknown", nullptr, nullptr,
		DDEF::DESC::DT_DWORD, 0, 3, "CodecExtradataLength", nullptr, nullptr,
	};
	static constexpr DDEF ddefMeta = { // standalone files only
		9, nullptr, nullptr, 0, 0,
		DDEF::DESC::DT_BYTES, 3, 3, "Unknown", nullptr, nullptr,
		DDEF::DESC::DT_BYTE, 0, 3, "TitleLength", nullptr, nullptr,
		DDEF::DESC::DT_MBCSSTRING, -1, 2, "Title", nullptr, nullptr,
		DDEF::DESC::DT_BYTE, 0, 3, "AuthorLength", nullptr, nullptr,
		DDEF::DESC::DT_MBCSSTRING, -1, 2, "Author", nullptr, nullptr,
		DDEF::DESC::DT_BYTE, 0, 3, "CopyrightLength", nullptr, nullptr,
		DDEF::DESC::DT_MBCSSTRING, -1, 2, "Copyright", nullptr, nullptr,
		DDEF::DESC::DT_BYTE, 0, 3, "CommentLength", nullptr, nullptr,
		DDEF::DESC::DT_MBCSSTRING, -1, 2, "Comment", nullptr, nullptr,
	};

	DWORD nPos = 0;
	if ( !DumpPart( hti, p, nSize, nPos, 6, &ddefMagic ) )
		return nSize;
	const WORD nVersion = GetBE16( p + 4 );
	if ( nVersion == 3 )
		return DumpRealAudioHeaderV3( hti, p, nSize );
	if ( nVersion != 4 && nVersion != 5 ) {
		OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Unknown RealAudio Header Version " + ToString( nVersion ) + "!" );
		return nPos;
	}
	if ( !DumpPart( hti, p, nSize, nPos, 42, &ddefCommon ) )
		return nSize;
	if ( GetBE16( p + 16 ) != nVersion )
		OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_WARNING, "Version2 " + ToString( GetBE16( p + 16 ) ) + " differs from Version " + ToString( nVersion ) + "!" );
	FOURCC fccCodec = 0, fccInterleaver = 0;
	if ( nVersion == 4 ) {
		if ( !DumpPart( hti, p, nSize, nPos, 8, &ddefV4 ) )
			return nSize;
		const DWORD n = PascalStringsLength( p, nSize, nPos, 2 );
		if ( n == (DWORD)-1 ) {
			OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Interleaver/Codec String exceeds Data!" );
			return nPos;
		}
		if ( p[nPos] == 4 )
			fccInterleaver = GetFourCC( p + nPos + 1 );
		if ( p[nPos + 1 + p[nPos]] == 4 )
			fccCodec = GetFourCC( p + nPos + 2 + p[nPos] );
		DumpPart( hti, p, nSize, nPos, n, &ddefV4Str );
	} else {
		if ( !DumpPart( hti, p, nSize, nPos, 22, &ddefV5 ) )
			return nSize;
		fccInterleaver = GetFourCC( p + 62 );
		fccCodec = GetFourCC( p + 66 );
	}
	OSNodeCreateValue( hti, 2, "RealAudio V" + ToString( nVersion ) + ": Codec " + FCCToString( fccCodec ) + " " + LookupName( m_ddefvRaCodec, fccCodec )
		+ ", Interleaver " + FCCToString( fccInterleaver ) + " " + LookupName( m_ddefvRaInterleaver, fccInterleaver )
		+ ", " + ToString( GetBE16( p + (nVersion == 4 ? 48 : 54) ) ) + " Hz, " + ToString( GetBE16( p + (nVersion == 4 ? 52 : 58) ) ) + " bit, " + ToString( GetBE16( p + (nVersion == 4 ? 54 : 60) ) ) + " channels" );
	if ( nVersion == 4 && GetBE32( p + 32 ) > 0 )
		OSNodeCreateValue( hti, 3, "Bitrate (from BytesPerMinute): " + ToString( (QWORD)GetBE32( p + 32 ) * 8 / 60 ) + " bps" );

	if ( bStandalone ) { // ffmpeg: read_all, 3 unknown bytes and the content description follow
		const DWORD n = (nPos + 3 <= nSize ? PascalStringsLength( p, nSize, nPos + 3, 4 ) : (DWORD)-1);
		if ( n == (DWORD)-1 ) {
			OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Content Description exceeds Data!" );
			return nPos;
		}
		DumpPart( hti, p, nSize, nPos, 3 + n, &ddefMeta );
		return nPos;
	}
	if ( fccCodec == FCC('cook') || fccCodec == FCC('atrc') || fccCodec == FCC('sipr') || fccCodec == FCC('raac') || fccCodec == FCC('racp') ) {
		if ( !DumpPart( hti, p, nSize, nPos, (nVersion == 5 ? 8 : 7), (nVersion == 5 ? &ddefExtra5 : &ddefExtra4) ) )
			return nSize;
		DWORD nLen = GetBE32( p + nPos - 4 );
		if ( nLen > nSize - nPos ) {
			OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "CodecExtradataLength " + ToString( nLen ) + " exceeds remaining Data " + ToString( nSize - nPos ) + "!" );
			nLen = nSize - nPos;
		}
		if ( nLen > 0 ) {
			const int htitmp = OSNodeCreateValue( hti, 3, "CodecExtradata (" + ToString( nLen ) + ")" );
			if ( fccCodec == FCC('cook') )
				DumpCookExtradata( htitmp, p + nPos, nLen );
			else if ( fccCodec == FCC('atrc') )
				DumpAtrac3Extradata( htitmp, p + nPos, nLen );
			else if ( fccCodec == FCC('raac') || fccCodec == FCC('racp') )
				DumpAacExtradata( htitmp, p + nPos, nLen );
			else if ( Settings.nVerbosity >= 3 )
				DumpBytes( p + nPos, nLen, htitmp );
		}
		nPos += nLen;
	}
	return nPos;
}

// V3 (14.4): header size, 8 unknown, bytes per minute, data size, content description, optional codec FourCC
DWORD CRMFParser::DumpRealAudioHeaderV3( int hti, const BYTE* p, DWORD nSize ) const
{
	static constexpr DDEF ddefV3 = {
		4, nullptr, nullptr, 0, 0,
		DDEF::DESC::DT_WORD, 0, 3, "HeaderSize", nullptr, nullptr, // counted from the end of this field
		DDEF::DESC::DT_BYTES, 8, 3, "Unknown", nullptr, nullptr,
		DDEF::DESC::DT_WORD, 0, 3, "BytesPerMinute", nullptr, nullptr,
		DDEF::DESC::DT_DWORD, 0, 3, "DataSize", nullptr, nullptr,
	};
	static constexpr DDEF ddefMeta = {
		8, nullptr, nullptr, 0, 0,
		DDEF::DESC::DT_BYTE, 0, 3, "TitleLength", nullptr, nullptr,
		DDEF::DESC::DT_MBCSSTRING, -1, 2, "Title", nullptr, nullptr,
		DDEF::DESC::DT_BYTE, 0, 3, "AuthorLength", nullptr, nullptr,
		DDEF::DESC::DT_MBCSSTRING, -1, 2, "Author", nullptr, nullptr,
		DDEF::DESC::DT_BYTE, 0, 3, "CopyrightLength", nullptr, nullptr,
		DDEF::DESC::DT_MBCSSTRING, -1, 2, "Copyright", nullptr, nullptr,
		DDEF::DESC::DT_BYTE, 0, 3, "CommentLength", nullptr, nullptr,
		DDEF::DESC::DT_MBCSSTRING, -1, 2, "Comment", nullptr, nullptr,
	};
	static constexpr DDEF ddefCodec = {
		3, nullptr, nullptr, 0, 0,
		DDEF::DESC::DT_BYTE, 0, 3, "Unknown", nullptr, nullptr,
		DDEF::DESC::DT_BYTE, 0, 3, "CodecLength", nullptr, nullptr,
		DDEF::DESC::DT_MBCSSTRING, -1, 3, "Codec", nullptr, nullptr,
	};
	DWORD nPos = 6;
	if ( !DumpPart( hti, p, nSize, nPos, 16, &ddefV3 ) )
		return nSize;
	const DWORD nHeaderEnd = 8 + (DWORD)GetBE16( p + 6 );
	const DWORD nBytesPerMinute = GetBE16( p + 16 );
	OSNodeCreateValue( hti, 2, "RealAudio V3: Codec 'lpcJ' " + LookupName( m_ddefvRaCodec, FCC('lpcJ') ) + ", 8000 Hz, 1 channel (implied)"
		+ (nBytesPerMinute > 0 ? ", " + ToString( nBytesPerMinute * 8 / 60 ) + " bps" : std::string()) );
	const DWORD n = PascalStringsLength( p, nSize, nPos, 4 );
	if ( n == (DWORD)-1 ) {
		OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Content Description exceeds Data!" );
		return nPos;
	}
	DumpPart( hti, p, nSize, nPos, n, &ddefMeta );
	if ( nHeaderEnd >= nPos + 2 && nHeaderEnd <= nSize ) { // fourcc (should always be "lpcJ")
		const DWORD m = PascalStringsLength( p, nHeaderEnd, nPos + 1, 1 );
		if ( m != (DWORD)-1 )
			DumpPart( hti, p, nSize, nPos, 1 + m, &ddefCodec );
	}
	if ( nHeaderEnd > nSize ) {
		OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "HeaderSize exceeds Data!" );
	} else if ( nHeaderEnd > nPos ) {
		OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_INFO, "Additional Header Data " + ToString( nHeaderEnd - nPos ) );
		if ( Settings.nVerbosity >= 3 )
			DumpBytes( p + nPos, nHeaderEnd - nPos, hti );
		nPos = nHeaderEnd;
	} else if ( nHeaderEnd < nPos )
		OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_WARNING, "HeaderSize " + ToString( nHeaderEnd - 8 ) + " smaller than parsed Header " + ToString( nPos - 8 ) + "!" );
	return nPos;
}

// ffmpeg cook.c: per sub packet version, samples per frame, subbands [, unused, js start, js vlc bits] [, channel mask]
void CRMFParser::DumpCookExtradata( int hti, const BYTE* p, DWORD nSize ) const
{
	static constexpr DDEFV ddefvVersion = {
		4, DDEFV::VDT_INFIX,
		0x01000001, "Mono", DDEFV::DESC::VDTV_VALUE,
		0x01000002, "Stereo", DDEFV::DESC::VDTV_VALUE,
		0x01000003, "Joint Stereo", DDEFV::DESC::VDTV_VALUE,
		0x02000000, "Multichannel", DDEFV::DESC::VDTV_VALUE,
	};
	static constexpr DDEF ddef1 = {
		3, nullptr, nullptr, 0, 0,
		DDEF::DESC::DT_DWORD, DDEF::DESC::DTL_HEX, 3, "CookVersion", &ddefvVersion, nullptr,
		DDEF::DESC::DT_WORD, 0, 3, "SamplesPerFrame", nullptr, nullptr,
		DDEF::DESC::DT_WORD, 0, 3, "Subbands", nullptr, nullptr,
	};
	static constexpr DDEF ddef2 = {
		3, nullptr, nullptr, 0, 0,
		DDEF::DESC::DT_DWORD, 0, 3, "Unknown (Delay)", nullptr, nullptr,
		DDEF::DESC::DT_WORD, 0, 3, "JointStereoStartSubband", nullptr, nullptr,
		DDEF::DESC::DT_WORD, 0, 3, "JointStereoVlcBits", nullptr, nullptr,
	};
	static constexpr DDEF ddef3 = {
		1, nullptr, nullptr, 0, 0,
		DDEF::DESC::DT_DWORD, DDEF::DESC::DTL_HEX, 3, "ChannelMask", nullptr, nullptr,
	};
	DWORD nPos = 0;
	const bool bMulti = (nSize >= 4 && GetBE32( p ) == 0x02000000);
	for ( DWORD nSub = 0; nSize - nPos >= 8 && nSub < 16; ++nSub ) {
		const int htisub = (bMulti ? OSNodeCreateValue( hti, 3, "Subpacket #" + ToString( nSub + 1 ) ) : hti);
		const DWORD nVersion = GetBE32( p + nPos );
		DumpPart( htisub, p, nSize, nPos, 8, &ddef1 );
		if ( nSize - nPos >= 8 )
			DumpPart( htisub, p, nSize, nPos, 8, &ddef2 );
		if ( nVersion == 0x02000000 && nSize - nPos >= 4 )
			DumpPart( htisub, p, nSize, nPos, 4, &ddef3 );
	}
	if ( nPos < nSize ) {
		OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_INFO, "Additional Data " + ToString( nSize - nPos ) );
		if ( Settings.nVerbosity >= 3 )
			DumpBytes( p + nPos, nSize - nPos, hti );
	}
}

// ffmpeg atrac3.c, RM format extradata (10 or 12 bytes)
void CRMFParser::DumpAtrac3Extradata( int hti, const BYTE* p, DWORD nSize ) const
{
	static constexpr DDEF ddef = {
		4, nullptr, nullptr, 0, 0,
		DDEF::DESC::DT_DWORD, 0, 3, "Version", nullptr, nullptr, // 4
		DDEF::DESC::DT_WORD, 0, 3, "SamplesPerFrame", nullptr, nullptr,
		DDEF::DESC::DT_WORD, 0, 3, "Delay", nullptr, nullptr,
		DDEF::DESC::DT_WORD, 0, 3, "CodingMode (0 = Stereo, else Joint Stereo)", nullptr, nullptr,
	};
	DWORD nPos = 0;
	if ( nSize >= 10 )
		DumpPart( hti, p, nSize, nPos, 10, &ddef );
	if ( nPos < nSize && Settings.nVerbosity >= 3 )
		DumpBytes( p + nPos, nSize - nPos, hti );
}

// 1 byte (skipped by ffmpeg), then MPEG-4 AudioSpecificConfig
void CRMFParser::DumpAacExtradata( int hti, const BYTE* p, DWORD nSize ) const
{
	if ( nSize < 3 ) {
		OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "AAC Extradata too short!" );
		if ( Settings.nVerbosity >= 3 )
			DumpBytes( p, nSize, hti );
		return;
	}
	OSNodeCreateValue( hti, 3, "Unknown: " + ToString( p[0] ) );
	codec::CCodecOutput out;
	codec::DecodeAudioSpecificConfig( std::span<const BYTE>( p + 1, nSize - 1 ), out ); // CodecAudio.h
	EmitCodecOutput( hti, out );	if ( Settings.nVerbosity >= 3 )
		DumpBytes( p, nSize, hti );
}

// RealVideo: Size, 'VIDO', codec, width, height, bit count, pad width/height, fps (16.16), codec extradata
DWORD CRMFParser::DumpRealVideoHeader( int hti, const BYTE* p, DWORD nSize ) const
{
	static constexpr DDEF ddef = {
		9, nullptr, nullptr, 0, 0,
		DDEF::DESC::DT_DWORD, 0, 3, "Size", nullptr, nullptr,
		DDEF::DESC::DT_FCC, 0, 3, "Tag", nullptr, nullptr, // 'VIDO'
		DDEF::DESC::DT_FCC, 0, 3, "Codec", &m_ddefvRvCodec, nullptr,
		DDEF::DESC::DT_WORD, 0, 3, "Width", nullptr, nullptr,
		DDEF::DESC::DT_WORD, 0, 3, "Height", nullptr, nullptr,
		DDEF::DESC::DT_WORD, 0, 3, "BitCount", nullptr, nullptr,
		DDEF::DESC::DT_WORD, 0, 3, "PadWidth", nullptr, nullptr, // ffmpeg: skipped, "always zero?"
		DDEF::DESC::DT_WORD, 0, 3, "PadHeight", nullptr, nullptr,
		DDEF::DESC::DT_APPLEFIXEDFLOAT32, 0, 3, "FramesPerSecond", nullptr, nullptr, // 16.16 fixed point
	};
	static constexpr DDEF ddefRv = {
		2, nullptr, nullptr, 0, 0,
		DDEF::DESC::DT_DWORD, DDEF::DESC::DTL_HEX, 3, "SPO Flags", nullptr, nullptr,
		DDEF::DESC::DT_DWORD, DDEF::DESC::DTL_HEX, 3, "StreamVersion", nullptr, nullptr,
	};
	DWORD nPos = 0;
	if ( !DumpPart( hti, p, nSize, nPos, 26, &ddef ) )
		return nSize;
	const DWORD nLength = GetBE32( p );
	if ( nLength != nSize )
		OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_WARNING, "Size " + ToString( nLength ) + " differs from Type Specific Length " + ToString( nSize ) + "!" );
	const FOURCC fcc = GetFourCC( p + 8 );
	OSNodeCreateValue( hti, 2, "RealVideo: Codec " + FCCToString( fcc ) + " " + LookupName( m_ddefvRvCodec, fcc ) + ", " + ToString( GetBE16( p + 12 ) ) + "x" + ToString( GetBE16( p + 14 ) )
		+ ", " + ToString( (double)GetBE32( p + 22 ) / 65536.0 ) + " fps" );
	if ( (fcc == FCC('RV10') || fcc == FCC('RV20') || fcc == FCC('RV30') || fcc == FCC('RV40') || fcc == FCC('RV60')) && nSize - nPos >= 8 ) {
		const BYTE* e = p + nPos;
		const DWORD nExtra = nSize - nPos;
		DumpPart( hti, p, nSize, nPos, 8, &ddefRv );
		const DWORD nVer = GetBE32( e + 4 );
		OSNodeCreateValue( hti, 3, "StreamVersion: " + ToString( (nVer >> 28) & 0x0F ) + "." + ToString( (nVer >> 20) & 0xFF ) + "." + ToString( (nVer >> 12) & 0xFF ) + " (major.minor.micro)" );
		if ( fcc == FCC('RV30') ) { // ffmpeg rv30.c: RPR sizes as (w/4, h/4) byte pairs from offset 8, count in extradata[1] & 7
			const DWORD nRpr = e[1] & 7;
			OSNodeCreateValue( hti, 3, "RPR Sizes (SPO Flags byte 1 & 7): " + ToString( nRpr ) );
			for ( DWORD i = 0; i < nRpr && 8 + 2 * i + 1 < nExtra; ++i ) {
				OSNodeCreateValue( hti, 3, "RPR Size #" + ToString( i + 1 ) + ": " + ToString( (DWORD)e[8 + 2 * i] << 2 ) + "x" + ToString( (DWORD)e[8 + 2 * i + 1] << 2 ) );
				nPos += 2;
			}
		}
	}
	if ( nPos < nSize ) {
		OSNodeCreateValue( hti, 3, "CodecExtradata (" + ToString( nSize - nPos ) + ")" );
		if ( Settings.nVerbosity >= 3 )
			DumpBytes( p + nPos, nSize - nPos, hti );
	}
	return nSize;
}

// 'MLTI' (ffmpeg rmdec.c): WORD num rules, WORD rule to sub stream map[], WORD num sub streams, per sub stream DWORD size + codec header
DWORD CRMFParser::DumpMultiStream( int hti, const BYTE* p, DWORD nSize ) const
{
	static constexpr DDEF ddef = {
		6, nullptr, nullptr, 0, 0,
		DDEF::DESC::DT_FCC, 0, 3, "Tag", nullptr, nullptr, // 'MLTI'
		DDEF::DESC::DT_WORD, 0, 3, "NumRules", nullptr, nullptr,
		DDEF::DESC::DT_LOOP, -1, 3, "Rules", nullptr, nullptr,
		DDEF::DESC::DT_WORD, 0, 3, "RuleToSubstream", nullptr, nullptr,
		DDEF::DESC::DT_LOOPEND, 0, 3, "", nullptr, nullptr,
		DDEF::DESC::DT_WORD, 0, 3, "NumSubstreams", nullptr, nullptr,
	};
	if ( nSize < 6 ) {
		OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "MLTI truncated!" );
		return 0;
	}
	const DWORD nHead = 4 + 2 + 2 * (DWORD)GetBE16( p + 4 ) + 2;
	DWORD nPos = 0;
	if ( !DumpPart( hti, p, nSize, nPos, nHead, &ddef ) )
		return nSize;
	const WORD nSubstreams = GetBE16( p + nPos - 2 );
	for ( WORD i = 0; i < nSubstreams; ++i ) {
		if ( nSize - nPos < 4 ) {
			OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Substream #" + ToString( i + 1 ) + " missing!" );
			break;
		}
		DWORD nSub = GetBE32( p + nPos );
		nPos += 4;
		const int htisub = OSNodeCreateValue( hti, 3, "Substream #" + ToString( i + 1 ) + " (" + ToString( nSub ) + ")" );
		if ( nSub > nSize - nPos ) {
			OSNodeCreateAlert( htisub, CIOService::EPRIORITY::EP_ERROR, "Substream Size " + ToString( nSub ) + " exceeds remaining Data " + ToString( nSize - nPos ) + "!" );
			nSub = nSize - nPos;
		}
		DWORD nUsed;
		if ( nSub >= 4 && GetFourCC( p + nPos ) == m_fccRealAudio )
			nUsed = DumpRealAudioHeader( htisub, p + nPos, nSub, false );
		else if ( nSub >= 8 && GetFourCC( p + nPos + 4 ) == FCC('VIDO') )
			nUsed = DumpRealVideoHeader( htisub, p + nPos, nSub );
		else {
			nUsed = nSub;
			if ( Settings.nVerbosity >= 3 )
				DumpBytes( p + nPos, nSub, htisub );
		}
		if ( nUsed < nSub ) {
			OSNodeCreateAlert( htisub, CIOService::EPRIORITY::EP_INFO, "Additional Data " + ToString( nSub - nUsed ) );
			if ( Settings.nVerbosity >= 3 )
				DumpBytes( p + nPos + nUsed, nSub - nUsed, htisub );
		}
		nPos += nSub;
	}
	return nPos;
}

// LogicalStream (logical-fileinfo, logical-<mime>), properties are NameValueProperty: type 0 DWORD, 1 binary, 2 string
DWORD CRMFParser::DumpLogicalStream( int hti, const BYTE* p, DWORD nSize, const std::string& sMime ) const
{
	static constexpr DDEF ddef = {
		14, nullptr, nullptr, 0, 0,
		DDEF::DESC::DT_DWORD, 0, 3, "Size", nullptr, nullptr,
		DDEF::DESC::DT_WORD, 0, 3, "ObjectVersion", nullptr, nullptr,
		DDEF::DESC::DT_WORD, 0, 3, "NumPhysicalStreams", nullptr, nullptr,
		DDEF::DESC::DT_LOOP, -1, 3, "PhysicalStreams", nullptr, nullptr,
		DDEF::DESC::DT_WORD, 0, 3, "PhysicalStreamNumber", nullptr, nullptr,
		DDEF::DESC::DT_LOOPEND, 0, 3, "", nullptr, nullptr,
		DDEF::DESC::DT_LOOP, -4, 3, "DataOffsets", nullptr, nullptr,
		DDEF::DESC::DT_DWORD, 0, 3, "DataOffset", nullptr, nullptr,
		DDEF::DESC::DT_LOOPEND, 0, 3, "", nullptr, nullptr,
		DDEF::DESC::DT_WORD, 0, 3, "NumRules", nullptr, nullptr,
		DDEF::DESC::DT_LOOP, -1, 3, "RulesMap", nullptr, nullptr,
		DDEF::DESC::DT_WORD, 0, 3, "RuleToPhysicalStreamNumber", nullptr, nullptr,
		DDEF::DESC::DT_LOOPEND, 0, 3, "", nullptr, nullptr,
		DDEF::DESC::DT_WORD, 0, 3, "NumProperties", nullptr, nullptr,
	};
	static constexpr DDEF ddefProp = {
		6, nullptr, nullptr, 0, 0,
		DDEF::DESC::DT_DWORD, 0, 3, "Size", nullptr, nullptr,
		DDEF::DESC::DT_WORD, 0, 3, "ObjectVersion", nullptr, nullptr,
		DDEF::DESC::DT_BYTE, 0, 3, "NameLength", nullptr, nullptr,
		DDEF::DESC::DT_MBCSSTRING, -1, 3, "Name", nullptr, nullptr,
		DDEF::DESC::DT_DWORD, 0, 3, "Type (0 = DWORD, 1 = Binary, 2 = String)", nullptr, nullptr,
		DDEF::DESC::DT_WORD, 0, 3, "ValueLength", nullptr, nullptr,
	};
	if ( nSize < 8 ) {
		OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "LogicalStream truncated!" );
		return 0;
	}
	if ( GetBE32( p ) != nSize )
		OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_WARNING, "LogicalStream Size " + ToString( GetBE32( p ) ) + " differs from Type Specific Length " + ToString( nSize ) + "!" );
	if ( GetBE16( p + 4 ) != 0 ) {
		OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Unknown LogicalStream ObjectVersion " + ToString( GetBE16( p + 4 ) ) + "!" );
		return 0;
	}
	// length of the fixed part
	DWORD nHead = 8 + 6 * (DWORD)GetBE16( p + 6 );
	if ( nHead + 2 <= nSize )
		nHead += 2 + 2 * (DWORD)GetBE16( p + nHead );
	nHead += 2;
	DWORD nPos = 0;
	const int htiobj = OSNodeCreate( hti, "LogicalStream: " + sMime );
	if ( !DumpPart( htiobj, p, nSize, nPos, nHead, &ddef ) )
		return nSize;
	const WORD nProps = GetBE16( p + nPos - 2 );
	for ( WORD i = 0; i < nProps; ++i ) {
		if ( nSize - nPos < 7 || (DWORD)p[nPos + 6] + 6 > nSize - nPos - 7 ) {
			OSNodeCreateAlert( htiobj, CIOService::EPRIORITY::EP_ERROR, "Property #" + ToString( i + 1 ) + " exceeds Data!" );
			if ( Settings.nVerbosity >= 3 )
				DumpBytes( p + nPos, nSize - nPos, htiobj );
			return nSize;
		}
		const DWORD nPropSize = GetBE32( p + nPos );
		const BYTE nNameLen = p[nPos + 6];
		const std::string sPropName = ToStringFromMBCS( reinterpret_cast<const char08*>( p + nPos + 7 ), nNameLen );
		const DWORD nType = GetBE32( p + nPos + 7 + nNameLen );
		const WORD nValueLen = GetBE16( p + nPos + 11 + nNameLen );
		const DWORD nStart = nPos;
		const int htiprop = OSNodeCreateValue( htiobj, 3, "Property #" + ToString( i + 1 ) + ": " + sPropName );
		DumpPart( htiprop, p, nSize, nPos, 13 + (DWORD)nNameLen, &ddefProp );
		if ( nValueLen > nSize - nPos ) {
			OSNodeCreateAlert( htiprop, CIOService::EPRIORITY::EP_ERROR, "ValueLength " + ToString( nValueLen ) + " exceeds remaining Data " + ToString( nSize - nPos ) + "!" );
			if ( Settings.nVerbosity >= 3 )
				DumpBytes( p + nPos, nSize - nPos, htiprop );
			return nSize;
		}
		const BYTE* v = p + nPos;
		if ( nType == 0 && nValueLen == 4 )
			OSNodeCreateValue( htiprop, 3, "Value: " + ToString( GetBE32( v ) ) );
		else if ( nType == 2 ) {
			const std::string sValue = ToStringFromMBCS( reinterpret_cast<const char08*>( v ), nValueLen );
			if ( sPropName == "ASMRuleBook" ) { // one rule per line
				size_t nStartRule = 0;
				DWORD nRule = 0;
				while ( nStartRule < sValue.length() ) {
					size_t nEnd = sValue.find( ';', nStartRule );
					if ( nEnd == std::string::npos )
						nEnd = sValue.length();
					OSNodeCreateValue( htiprop, 3, "Rule #" + ToString( nRule++ ) + ": \"" + sValue.substr( nStartRule, nEnd - nStartRule ) + "\"" );
					nStartRule = nEnd + 1;
				}
			} else
				OSNodeCreateValue( htiprop, 3, "Value: \"" + sValue + "\"" );
		} else if ( Settings.nVerbosity >= 3 ) {
			const int htitmp = OSNodeCreateValue( htiprop, "Value" );
			DumpBytes( v, nValueLen, htitmp );
		}
		nPos += nValueLen;
		if ( nPropSize != nPos - nStart ) {
			OSNodeCreateAlert( htiprop, CIOService::EPRIORITY::EP_WARNING, "Property Size " + ToString( nPropSize ) + " differs from parsed Size " + ToString( nPos - nStart ) + "!" );
			if ( nPropSize > nPos - nStart && nPropSize <= nSize - nStart )
				nPos = nStart + nPropSize;
		}
	}
	return nPos;
}


bool CRMFParser::ReadContChunk( int hti, DWORD nChunkSize ) 
{
	static constexpr DDEF ddef = {
		8, "Content Description (V0)", "'CONT'", 8, 0,
		DDEF::DESC::DT_WORD, 0, 3, "TitleLength", nullptr, nullptr,
		DDEF::DESC::DT_MBCSSTRING, -1, 3, "Title", nullptr, nullptr,
		DDEF::DESC::DT_WORD, 0, 3, "AuthorLength", nullptr, nullptr,
		DDEF::DESC::DT_MBCSSTRING, -1, 3, "Author", nullptr, nullptr,
		DDEF::DESC::DT_WORD, 0, 3, "CopyrightLength", nullptr, nullptr,
		DDEF::DESC::DT_MBCSSTRING, -1, 3, "Copyright", nullptr, nullptr,
		DDEF::DESC::DT_WORD, 0, 3, "CommentLength", nullptr, nullptr,
		DDEF::DESC::DT_MBCSSTRING, -1, 3, "Comment", nullptr, nullptr,
	};
	return (Dump( hti, m_nMinHeaderSize, nChunkSize + m_nMinHeaderSize, &ddef ) >= nChunkSize);
}

bool CRMFParser::ReadIndxChunk( int hti, DWORD nChunkSize )
{
	static constexpr DDEF ddef = {
		8, "Index (V0)", "'INDX'", 10, 0,
		DDEF::DESC::DT_DWORD, 0, 3, "NumIndices", nullptr, nullptr,
		DDEF::DESC::DT_WORD, 0, 3, "StreamNumber", nullptr, nullptr,
		DDEF::DESC::DT_DWORD, 0, 3, "NextIndexHeader", nullptr, nullptr,
		DDEF::DESC::DT_NODELOOP, -3, 3, "IndexEntries", nullptr, nullptr,
		DDEF::DESC::DT_WORD, 0, 3, "Version", nullptr, nullptr,
		DDEF::DESC::DT_DWORD, 0, 3, "Timestamp [ms]", nullptr, nullptr,
		DDEF::DESC::DT_DWORD, 0, 3, "Offset", nullptr, nullptr,
		DDEF::DESC::DT_DWORD, 0, 3, "PacketCountForThisPacket", nullptr, nullptr,
	};
	const QWORD nChunkPos = GetReadPos() - m_nMinHeaderSize;
	m_vIndxPos.push_back( nChunkPos );
	if ( nChunkSize > m_nMaxHeaderChunkSize ) {
		const int htitmp = OSNodeCreate( hti, nChunkPos, "Index (V0)", "'INDX'", (QWORD)nChunkSize + m_nMinHeaderSize );
		OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_ERROR, "Index Chunk too large to be verified, skipped!" );
		m_vIndxNext.push_back( 0 );
		return ReadSeekFwdDump( nChunkSize, htitmp );
	}
	std::vector<BYTE> buf( (size_t)nChunkSize + 1 );
	if ( nChunkSize > 0 && !ReadBytes( buf.data(), nChunkSize, hti ) )
		return false;
	Dump( hti, nChunkSize + m_nMinHeaderSize, buf.data(), nChunkSize, nChunkSize + m_nMinHeaderSize, &ddef, Settings.nTraceIndxEntries );
	const int htiobj = hti + 1; // node created by Dump()
	if ( nChunkSize < 10 ) {
		m_vIndxNext.push_back( 0 );
		return true;
	}
	const BYTE* p = buf.data();
	const DWORD nNum = GetBE32( p );
	const WORD nStream = GetBE16( p + 4 );
	m_vIndxNext.push_back( GetBE32( p + 6 ) );
	const DWORD nAvail = (nChunkSize - 10) / 14;
	if ( nNum != nAvail )
		OSNodeCreateAlert( htiobj, CIOService::EPRIORITY::EP_ERROR, "NumIndices " + ToString( nNum ) + " does not match the " + ToString( nAvail ) + " Entries in the Chunk!" );
	auto it = m_mStreams.find( nStream );
	if ( it == m_mStreams.end() || !it->second.bMdpr )
		OSNodeCreateAlert( htiobj, CIOService::EPRIORITY::EP_ERROR, "Index for Stream " + ToString( nStream ) + " without MDPR!" );
	DWORD nBadOrder = 0, nBadVersion = 0;
	DWORD nPrevTs = 0, nPrevOffset = 0;
	const DWORD nEntries = std::min<DWORD>( nNum, nAvail );
	for ( DWORD i = 0; i < nEntries; ++i ) {
		const BYTE* e = p + 10 + 14 * i;
		RMINDEXENTRY ie;
		ie.nStream = nStream;
		ie.nEntry = i;
		ie.nTimestamp = GetBE32( e + 2 );
		ie.nOffset = GetBE32( e + 6 );
		ie.nPacketCount = GetBE32( e + 10 );
		if ( GetBE16( e ) != 0 )
			++nBadVersion;
		if ( i > 0 && (ie.nTimestamp < nPrevTs || ie.nOffset < nPrevOffset) ) {
			if ( ++nBadOrder <= m_nMaxExamples )
				OSNodeCreateAlert( htiobj, CIOService::EPRIORITY::EP_ERROR, "Index Entry #" + ToString( i + 1 ) + ": Timestamp " + ToString( ie.nTimestamp ) + " / Offset " + ToString( ie.nOffset )
					+ " not ascending (previous " + ToString( nPrevTs ) + " / " + ToString( nPrevOffset ) + ")!" );
		}
		nPrevTs = ie.nTimestamp;
		nPrevOffset = ie.nOffset;
		if ( m_vIndex.size() < m_nMaxIndexEntries )
			m_vIndex.push_back( ie );
		else
			m_bIndexCapped = true;
	}
	if ( nBadOrder > m_nMaxExamples )
		OSNodeCreateAlert( htiobj, CIOService::EPRIORITY::EP_ERROR, ToString( nBadOrder ) + " Index Entries not ascending in total!" );
	if ( nBadVersion > 0 )
		OSNodeCreateAlert( htiobj, CIOService::EPRIORITY::EP_WARNING, ToString( nBadVersion ) + " Index Entries with unknown Version!" );
	return true;
}

// Metadata Section: 'RJMD', version, root property (recursive), optionally footer 'RMJE'
bool CRMFParser::ReadRmmdChunk( int hti, DWORD nChunkSize )
{
	static constexpr DDEF ddef = {
		2, nullptr, nullptr, 0, 0,
		DDEF::DESC::DT_FCC, 0, 3, "Tag", nullptr, nullptr, // 'RJMD'
		DDEF::DESC::DT_DWORD, 0, 3, "ObjectVersion", nullptr, nullptr,
	};
	const QWORD nChunkPos = GetReadPos() - 8;
	const int htiobj = OSNodeCreate( hti, nChunkPos, "Metadata Section", "'RMMD'", (QWORD)nChunkSize + 8 );
	if ( nChunkSize > m_nMaxHeaderChunkSize ) {
		OSNodeCreateAlert( htiobj, CIOService::EPRIORITY::EP_ERROR, "Metadata Section too large, skipped!" );
		return ReadSeekFwdDump( nChunkSize, htiobj );
	}
	std::vector<BYTE> buf( (size_t)nChunkSize + 1 );
	if ( nChunkSize > 0 && !ReadBytes( buf.data(), nChunkSize, htiobj ) )
		return false;
	const BYTE* p = buf.data();
	DWORD nPos = 0;
	if ( !DumpPart( htiobj, p, nChunkSize, nPos, 8, &ddef ) )
		return true;
	if ( GetFourCC( p ) != FCC('RJMD') ) {
		OSNodeCreateAlert( htiobj, CIOService::EPRIORITY::EP_ERROR, "Unexpected Tag " + FCCToString( GetFourCC( p ) ) + ", expected 'RJMD'!" );
	} else if ( nChunkSize - nPos >= 28 ) {
		DWORD nBudget = m_nMaxRmmdProperties;
		nPos += DumpRmmdProperty( htiobj, p + nPos, nChunkSize - nPos, 0, nBudget );
		if ( nChunkSize - nPos >= m_nRmjeSize && GetFourCC( p + nPos ) == FCC('RMJE') ) {
			DumpRmjeFooter( htiobj, p + nPos );
			nPos += m_nRmjeSize;
		}
	}
	if ( nPos < nChunkSize ) {
		OSNodeCreateAlert( htiobj, CIOService::EPRIORITY::EP_INFO, "Additional Data " + ToString( nChunkSize - nPos ) );
		if ( Settings.nVerbosity >= 3 )
			DumpBytes( p + nPos, nChunkSize - nPos, htiobj );
	}
	return true;
}

DWORD CRMFParser::DumpRmmdProperty( int hti, const BYTE* p, DWORD nSize, DWORD nDepth, DWORD& nBudget ) const
{
	static constexpr DDEFV ddefv1 =	{
		10, DDEFV::VDT_INFIX,
		{1, "MPT_TEXT", DDEFV::DESC::VDTV_VALUE,
		2, "MPT_TEXTLIST", DDEFV::DESC::VDTV_VALUE, // separated list of strings, separator specified as sub-property/type descriptor
		3, "MPT_FLAG", DDEFV::DESC::VDTV_VALUE, // boolean flag, either 1 byte or 4 bytes
		4, "MPT_ULONG", DDEFV::DESC::VDTV_VALUE, // four-byte integer
		5, "MPT_BINARY", DDEFV::DESC::VDTV_VALUE, // byte stream
		6, "MPT_URL", DDEFV::DESC::VDTV_VALUE, // string
		7, "MPT_DATE", DDEFV::DESC::VDTV_VALUE, // string YYYYmmDDHHMMSS
		8, "MPT_FILENAME", DDEFV::DESC::VDTV_VALUE, // string
		9, "MPT_GROUPING", DDEFV::DESC::VDTV_VALUE, // has subproperties, own value is empty
		10, "MPT_REFERENCE", DDEFV::DESC::VDTV_VALUE, // large buffer, sub-properties identify the mime-type
		}
	};
	static constexpr DDEFV ddefv2 =	{
		3, DDEFV::VDT_POSTFIX,
		{1, "MPT_READONLY", DDEFV::DESC::VDTV_BITFIELD,
		2, "MPT_PRIVATE", DDEFV::DESC::VDTV_BITFIELD,
		4, "MPT_TYPE_DESCRIPTOR", DDEFV::DESC::VDTV_BITFIELD,
		}
	};
	static constexpr DDEF ddef = {
		7, nullptr, nullptr, 0, 0,
		DDEF::DESC::DT_DWORD, 0, 3, "Size", nullptr, nullptr,
		DDEF::DESC::DT_DWORD, 0, 3, "Type", &ddefv1, nullptr,
		DDEF::DESC::DT_DWORD, DDEF::DESC::DTL_HEX, 3, "Flags", &ddefv2, nullptr,
		DDEF::DESC::DT_DWORD, 0, 3, "ValueOffset", nullptr, nullptr,
		DDEF::DESC::DT_DWORD, 0, 3, "SubpropertiesOffset", nullptr, nullptr,
		DDEF::DESC::DT_DWORD, 0, 3, "NumSubproperties", nullptr, nullptr,
		DDEF::DESC::DT_DWORD, 0, 3, "NameLength", nullptr, nullptr,
	};
	if ( nSize < 28 ) {
		OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Property truncated!" );
		return nSize;
	}
	if ( nBudget == 0 ) {
		OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Too many Properties, rest skipped!" );
		return nSize;
	}
	--nBudget;
	DWORD nPropSize = GetBE32( p );
	if ( nPropSize < 28 || nPropSize > nSize ) {
		OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Property Size " + ToString( nPropSize ) + " invalid (remaining Data " + ToString( nSize ) + ")!" );
		nPropSize = nSize;
	}
	const DWORD nType = GetBE32( p + 4 );
	DWORD nNumSub = GetBE32( p + 20 );
	DWORD nNameLen = GetBE32( p + 24 );
	DWORD nPos = 28;
	if ( nNameLen > nPropSize - nPos )
		nNameLen = nPropSize - nPos;
	const std::string sName = ToStringFromMBCS( reinterpret_cast<const char08*>( p + nPos ), nNameLen );
	nPos += nNameLen;
	DWORD nValueLen = 0;
	if ( nPropSize - nPos >= 4 ) {
		nValueLen = GetBE32( p + nPos );
		nPos += 4;
	}
	bool bValueTooLong = false;
	if ( nValueLen > nPropSize - nPos ) {
		nValueLen = nPropSize - nPos;
		bValueTooLong = true;
	}
	const BYTE* v = p + nPos;
	std::string sValue;
	switch ( nType ) {
	case 1: case 2: case 6: case 7: case 8:
		sValue = " = \"" + ToStringFromMBCS( reinterpret_cast<const char08*>( v ), nValueLen ) + "\"";
		break;
	case 3:
		if ( nValueLen == 1 )
			sValue = " = " + ToString( v[0] );
		else if ( nValueLen == 4 )
			sValue = " = " + ToString( GetBE32( v ) );
		break;
	case 4:
		if ( nValueLen == 4 )
			sValue = " = " + ToString( GetBE32( v ) );
		break;
	case 5: case 10:
		sValue = " (" + ToString( nValueLen ) + " Bytes)";
		break;
	default:
		break;
	}
	const int htiprop = OSNodeCreate( hti, "Property \"" + sName + "\"" + sValue );
	DWORD nTmp = 0;
	DumpPart( htiprop, p, 28, nTmp, 28, &ddef );
	if ( bValueTooLong )
		OSNodeCreateAlert( htiprop, CIOService::EPRIORITY::EP_ERROR, "ValueLength exceeds Property Size!" );
	if ( (nType == 5 || nType == 10 || (nType == 3 && nValueLen != 1 && nValueLen != 4) || (nType == 4 && nValueLen != 4)) && nValueLen > 0 && Settings.nVerbosity >= 3 )
		DumpBytes( v, nValueLen, htiprop );
	nPos += nValueLen;
	// PropListEntry list, then the subproperties
	if ( nNumSub > (nPropSize - nPos) / (8 + 28) ) {
		OSNodeCreateAlert( htiprop, CIOService::EPRIORITY::EP_ERROR, "NumSubproperties " + ToString( nNumSub ) + " exceeds Property Size!" );
		nNumSub = (nPropSize - nPos) / (8 + 28);
	}
	for ( DWORD i = 0; i < nNumSub; ++i )
		OSNodeCreateValue( htiprop, 3, "PropListEntry #" + ToString( i + 1 ) + ": Offset " + ToString( GetBE32( p + nPos + 8 * i ) ) + ", NumPropsForName " + ToString( GetBE32( p + nPos + 8 * i + 4 ) ) );
	nPos += 8 * nNumSub;
	if ( nNumSub > 0 && nDepth >= m_nMaxRmmdDepth ) {
		OSNodeCreateAlert( htiprop, CIOService::EPRIORITY::EP_ERROR, "Properties nested too deep, rest skipped!" );
		return nPropSize;
	}
	for ( DWORD i = 0; i < nNumSub && nBudget > 0; ++i ) {
		if ( nPropSize - nPos < 28 ) {
			OSNodeCreateAlert( htiprop, CIOService::EPRIORITY::EP_ERROR, "Subproperty #" + ToString( i + 1 ) + " missing!" );
			break;
		}
		nPos += DumpRmmdProperty( htiprop, p + nPos, nPropSize - nPos, nDepth + 1, nBudget );
	}
	if ( nPos < nPropSize ) {
		OSNodeCreateAlert( htiprop, CIOService::EPRIORITY::EP_INFO, "Additional Data " + ToString( nPropSize - nPos ) );
		if ( Settings.nVerbosity >= 3 )
			DumpBytes( p + nPos, nPropSize - nPos, htiprop );
	}
	return nPropSize;
}

// MetadataSectionFooter, 12 bytes (layout as far as known: object id, object version, size of the metadata section)
void CRMFParser::DumpRmjeFooter( int hti, const BYTE* p ) const
{
	static constexpr DDEF ddef = {
		3, nullptr, nullptr, 0, 0,
		DDEF::DESC::DT_FCC, 0, 3, "ObjectId", nullptr, nullptr, // 'RMJE'
		DDEF::DESC::DT_DWORD, 0, 3, "ObjectVersion", nullptr, nullptr,
		DDEF::DESC::DT_DWORD, 0, 3, "Size", nullptr, nullptr,
	};
	const int htitmp = OSNodeCreate( hti, "'RMJE': Metadata Section Footer" );
	DWORD nPos = 0;
	DumpPart( htitmp, p, m_nRmjeSize, nPos, m_nRmjeSize, &ddef );
}

bool CRMFParser::ReadRmjeFooter( int hti )
{
	BYTE buf[m_nRmjeSize];
	if ( !ReadBytes( buf, sizeof( buf ), hti ) )
		return false;
	DumpRmjeFooter( hti, buf );
	return true;
}

bool CRMFParser::ReadSubtChunk( int hti, DWORD nChunkSize, WORD nVersion )
{ // format unknown
	const int htitmp = OSNodeCreate( hti, GetReadPos() - m_nMinHeaderSize, "Subtitles (V" + ToString( nVersion ) + "), format unknown", "'.SUB'", (QWORD)nChunkSize + m_nMinHeaderSize );
	return ReadSeekFwdDump( nChunkSize, htitmp );
}

bool CRMFParser::ReadId3v1Tag( int hti )
{ // TODO share with CID3Parser ID3v1 decoder
	static constexpr DDEFV ddefvGenre = {
		81, DDEFV::VDT_INFIX,
		0, "Blues", DDEFV::DESC::VDTV_VALUE, 1, "Classic Rock", DDEFV::DESC::VDTV_VALUE, 2, "Country", DDEFV::DESC::VDTV_VALUE, 3, "Dance", DDEFV::DESC::VDTV_VALUE,
		4, "Disco", DDEFV::DESC::VDTV_VALUE, 5, "Funk", DDEFV::DESC::VDTV_VALUE, 6, "Grunge", DDEFV::DESC::VDTV_VALUE, 7, "Hip-Hop", DDEFV::DESC::VDTV_VALUE,
		8, "Jazz", DDEFV::DESC::VDTV_VALUE, 9, "Metal", DDEFV::DESC::VDTV_VALUE, 10, "New Age", DDEFV::DESC::VDTV_VALUE, 11, "Oldies", DDEFV::DESC::VDTV_VALUE,
		12, "Other", DDEFV::DESC::VDTV_VALUE, 13, "Pop", DDEFV::DESC::VDTV_VALUE, 14, "R&B", DDEFV::DESC::VDTV_VALUE, 15, "Rap", DDEFV::DESC::VDTV_VALUE,
		16, "Reggae", DDEFV::DESC::VDTV_VALUE, 17, "Rock", DDEFV::DESC::VDTV_VALUE, 18, "Techno", DDEFV::DESC::VDTV_VALUE, 19, "Industrial", DDEFV::DESC::VDTV_VALUE,
		20, "Alternative", DDEFV::DESC::VDTV_VALUE, 21, "Ska", DDEFV::DESC::VDTV_VALUE, 22, "Death Metal", DDEFV::DESC::VDTV_VALUE, 23, "Pranks", DDEFV::DESC::VDTV_VALUE,
		24, "Soundtrack", DDEFV::DESC::VDTV_VALUE, 25, "Euro-Techno", DDEFV::DESC::VDTV_VALUE, 26, "Ambient", DDEFV::DESC::VDTV_VALUE, 27, "Trip-Hop", DDEFV::DESC::VDTV_VALUE,
		28, "Vocal", DDEFV::DESC::VDTV_VALUE, 29, "Jazz+Funk", DDEFV::DESC::VDTV_VALUE, 30, "Fusion", DDEFV::DESC::VDTV_VALUE, 31, "Trance", DDEFV::DESC::VDTV_VALUE,
		32, "Classical", DDEFV::DESC::VDTV_VALUE, 33, "Instrumental", DDEFV::DESC::VDTV_VALUE, 34, "Acid", DDEFV::DESC::VDTV_VALUE, 35, "House", DDEFV::DESC::VDTV_VALUE,
		36, "Game", DDEFV::DESC::VDTV_VALUE, 37, "Sound Clip", DDEFV::DESC::VDTV_VALUE, 38, "Gospel", DDEFV::DESC::VDTV_VALUE, 39, "Noise", DDEFV::DESC::VDTV_VALUE,
		40, "AlternRock", DDEFV::DESC::VDTV_VALUE, 41, "Bass", DDEFV::DESC::VDTV_VALUE, 42, "Soul", DDEFV::DESC::VDTV_VALUE, 43, "Punk", DDEFV::DESC::VDTV_VALUE,
		44, "Space", DDEFV::DESC::VDTV_VALUE, 45, "Meditative", DDEFV::DESC::VDTV_VALUE, 46, "Instrumental Pop", DDEFV::DESC::VDTV_VALUE, 47, "Instrumental Rock", DDEFV::DESC::VDTV_VALUE,
		48, "Ethnic", DDEFV::DESC::VDTV_VALUE, 49, "Gothic", DDEFV::DESC::VDTV_VALUE, 50, "Darkwave", DDEFV::DESC::VDTV_VALUE, 51, "Techno-Industrial", DDEFV::DESC::VDTV_VALUE,
		52, "Electronic", DDEFV::DESC::VDTV_VALUE, 53, "Pop-Folk", DDEFV::DESC::VDTV_VALUE, 54, "Eurodance", DDEFV::DESC::VDTV_VALUE, 55, "Dream", DDEFV::DESC::VDTV_VALUE,
		56, "Southern Rock", DDEFV::DESC::VDTV_VALUE, 57, "Comedy", DDEFV::DESC::VDTV_VALUE, 58, "Cult", DDEFV::DESC::VDTV_VALUE, 59, "Gangsta", DDEFV::DESC::VDTV_VALUE,
		60, "Top 40", DDEFV::DESC::VDTV_VALUE, 61, "Christian Rap", DDEFV::DESC::VDTV_VALUE, 62, "Pop/Funk", DDEFV::DESC::VDTV_VALUE, 63, "Jungle", DDEFV::DESC::VDTV_VALUE,
		64, "Native American", DDEFV::DESC::VDTV_VALUE, 65, "Cabaret", DDEFV::DESC::VDTV_VALUE, 66, "New Wave", DDEFV::DESC::VDTV_VALUE, 67, "Psychadelic", DDEFV::DESC::VDTV_VALUE,
		68, "Rave", DDEFV::DESC::VDTV_VALUE, 69, "Showtunes", DDEFV::DESC::VDTV_VALUE, 70, "Trailer", DDEFV::DESC::VDTV_VALUE, 71, "Lo-Fi", DDEFV::DESC::VDTV_VALUE,
		72, "Tribal", DDEFV::DESC::VDTV_VALUE, 73, "Acid Punk", DDEFV::DESC::VDTV_VALUE, 74, "Acid Jazz", DDEFV::DESC::VDTV_VALUE, 75, "Polka", DDEFV::DESC::VDTV_VALUE,
		76, "Retro", DDEFV::DESC::VDTV_VALUE, 77, "Musical", DDEFV::DESC::VDTV_VALUE, 78, "Rock & Roll", DDEFV::DESC::VDTV_VALUE, 79, "Hard Rock", DDEFV::DESC::VDTV_VALUE,
		255, "none", DDEFV::DESC::VDTV_VALUE,
	};
	static constexpr DDEF ddef11 = {
		9, "ID3v1.1 Tag", "'TAG'", 128, 128,
		DDEF::DESC::DT_MBCSSTRING, 3, 3, "Identifier", nullptr, nullptr,
		DDEF::DESC::DT_MBCSSTRING, 30, 2, "Title", nullptr, nullptr,
		DDEF::DESC::DT_MBCSSTRING, 30, 2, "Artist", nullptr, nullptr,
		DDEF::DESC::DT_MBCSSTRING, 30, 2, "Album", nullptr, nullptr,
		DDEF::DESC::DT_MBCSSTRING, 4, 2, "Year", nullptr, nullptr,
		DDEF::DESC::DT_MBCSSTRING, 28, 2, "Comment", nullptr, nullptr,
		DDEF::DESC::DT_BYTE, 0, 3, "Zero", nullptr, nullptr,
		DDEF::DESC::DT_BYTE, 0, 2, "Track", nullptr, nullptr,
		DDEF::DESC::DT_BYTE, 0, 2, "Genre", &ddefvGenre, nullptr,
	};
	static constexpr DDEF ddef10 = {
		7, "ID3v1 Tag", "'TAG'", 128, 128,
		DDEF::DESC::DT_MBCSSTRING, 3, 3, "Identifier", nullptr, nullptr,
		DDEF::DESC::DT_MBCSSTRING, 30, 2, "Title", nullptr, nullptr,
		DDEF::DESC::DT_MBCSSTRING, 30, 2, "Artist", nullptr, nullptr,
		DDEF::DESC::DT_MBCSSTRING, 30, 2, "Album", nullptr, nullptr,
		DDEF::DESC::DT_MBCSSTRING, 4, 2, "Year", nullptr, nullptr,
		DDEF::DESC::DT_MBCSSTRING, 30, 2, "Comment", nullptr, nullptr,
		DDEF::DESC::DT_BYTE, 0, 2, "Genre", &ddefvGenre, nullptr,
	};
	BYTE buf[m_nId3v1Size];
	if ( !ReadBytes( buf, sizeof( buf ), hti ) )
		return false;
	Dump( hti, m_nId3v1Size, buf, m_nId3v1Size, m_nId3v1Size, (buf[125] == 0 && buf[126] != 0 ? &ddef11 : &ddef10) );
	return true;
}

bool CRMFParser::ReadDataChunk( int hti, DWORD nChunkSize )
{
	static constexpr DDEFV ddefv1 =	{
		3, DDEFV::VDT_POSTFIX,
		0x0001, "HX_RELIABLE_FLAG", DDEFV::DESC::VDTV_BITFIELD,
		0x0002, "HX_KEYFRAME_FLAG", DDEFV::DESC::VDTV_BITFIELD,
		0xFFFC, "Reserved Flags", DDEFV::DESC::VDTV_BITFIELD,
	};
	if ( !m_bHeaderSummaryDone )
		DumpHeaderSummary( hti );
	const QWORD nChunkPos = GetReadPos() - m_nMinHeaderSize;
	m_vDataPos.push_back( nChunkPos );
	DWORD nNumPackets = 0, nNextDataHeader = 0;
	/*static*/ const DDEF ddef = { // not static, values are stored
		2, nullptr, nullptr, 8, 0, // Print no header
		DDEF::DESC::DT_DWORD, 0, 3, "NumPackets", nullptr, &nNumPackets,
		DDEF::DESC::DT_DWORD, 0, 3, "NextDataHeader", nullptr, &nNextDataHeader,
	};
	hti = OSNodeCreate( hti, nChunkPos, "Data (V0)", "'DATA'", nChunkSize );
	if ( nChunkSize < 8 ) {
		OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Data Chunk too small!" );
		m_vDataNext.push_back( 0 );
		return ReadSeekFwdDump( nChunkSize, hti );
	}
	if ( Dump( hti, m_nMinHeaderSize, 8 + m_nMinHeaderSize, &ddef ) < 8 )
		return false;
	m_vDataNext.push_back( nNextDataHeader );
	m_nDataHeaderPackets += nNumPackets;

	nChunkSize -= 8;
	DWORD nCount = 0, nUntraced = 0, nBadPackets = 0, nPacketsInChunk = 0;
	while ( nChunkSize >= 4 ) {
		OSStatsSet( GetReadPos() );
		const QWORD nPacketPos = GetReadPos();
		const bool bTrace = (nCount++ <= Settings.nTraceMoviEntries);
		BYTE h[13] = {};
		if ( !ReadBytes( h, 4, hti ) )
			return false;
		const WORD nVersion = GetBE16( h );
		WORD nSize = GetBE16( h + 2 );
		bool bBad = false;
		if ( nSize < 4 ) { // at least version and size must be counted
			if ( ++nBadPackets <= m_nMaxExamples && !bTrace ) // traced packets get the alert at their node
				OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Packet #" + ToString( nCount ) + ": Packet Size smaller than Header Size!" );
			nSize = 4;
			bBad = true;
		}
		if ( nSize > nChunkSize ) { // was nSize + 4 > nChunkSize, but nChunkSize still contains the 4 bytes read
			OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Packet #" + ToString( nCount ) + ": Token Size greater Chunk Size!" );
			if ( !Settings.bForceChunkSize )
				nSize = (WORD)nChunkSize;
			else
				nChunkSize = nSize;
		}
		nChunkSize -= nSize;

		const WORD nPacketHeaderSize = (nVersion == 1 ? 13 : 12); // V1: AsmRule is a WORD
		if ( nVersion > 1 || nSize < nPacketHeaderSize ) {
			if ( !bBad && ++nBadPackets <= m_nMaxExamples && !bTrace ) // traced packets get the alert at their node
				OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Packet #" + ToString( nCount ) + (nVersion > 1 ? ": Unknown Packet Version " + ToString( nVersion ) : std::string( ": Packet Size smaller than Header Size!" )) );
			if ( bTrace ) {
				const int htitmp = OSNodeCreate( hti, nPacketPos, "", "DataEntry (V" + ToString( nVersion ) + ") #" + ToString( nCount ), nSize );
				OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_ERROR, (nVersion > 1 ? "Unknown Packet Version!" : "Packet Size smaller than Header Size!") );
				if ( nSize > 4 && !ReadSeekFwdDump( nSize - 4u, htitmp ) )
					return false;
			} else if ( nSize > 4 && !ReadSeekFwdDump( nSize - 4u, 0 ) )
				return false;
			continue;
		}
		if ( !ReadBytes( h + 4, nPacketHeaderSize - 4u, hti ) )
			return false;
		const WORD nStream = GetBE16( h + 4 );
		const DWORD nTimestamp = GetBE32( h + 6 );
		const bool bKeyframe = (nVersion == 0 && (h[11] & 0x02) != 0); // V1: AsmFlags, keyframe semantics unknown
		AccountPacket( nPacketPos, nVersion, nStream, nTimestamp, bKeyframe, nSize - nPacketHeaderSize );
		++nPacketsInChunk;
		if ( !bTrace ) {
			++nUntraced;
			if ( nSize > nPacketHeaderSize && !ReadSeekFwdDump( nSize - nPacketHeaderSize, 0 ) )
				return false;
			continue;
		}
		ReadSeek( -(__int64)(nPacketHeaderSize - 4u) ); // Dump() reads the header again
		if ( nVersion == 0 ) {
			/*static*/ const DDEF ddef2 = { // darf nicht static sein, wegen nSize...
				5, nullptr, nullptr, 8, 0,
				{DDEF::DESC::DT_WORD, 0, 3, "StreamNumber", nullptr, nullptr,
				DDEF::DESC::DT_DWORD, 0, 3, "Timestamp [ms]", nullptr, nullptr,
				DDEF::DESC::DT_BYTE, DDEF::DESC::DTL_HEX, 3, "PacketGroup", nullptr, nullptr,
				DDEF::DESC::DT_BYTE, DDEF::DESC::DTL_HEX, 3, "Flags", &ddefv1, nullptr,
				DDEF::DESC::DT_BYTES, 0, 5, "Data", nullptr, nullptr,} // rest of packet
			};
			int htitmp = OSNodeCreate( hti, nPacketPos, "", "DataEntry (V0) #" + ToString( nCount ), nSize );
			if ( bKeyframe )
				OSNodeAppendImportant( htitmp );
			if ( Dump( htitmp, 4, nSize, &ddef2 ) + 4 < nSize )
				return false;
		} else {
			/*static*/ const DDEF ddef2 = { // darf nicht static sein, wegen nSize...
				5, nullptr, nullptr, 8, 0,
				{DDEF::DESC::DT_WORD, 0, 3, "StreamNumber", nullptr, nullptr,
				DDEF::DESC::DT_DWORD, 0, 3, "Timestamp [ms]", nullptr, nullptr,
				DDEF::DESC::DT_WORD, 0, 3, "AsmRule", nullptr, nullptr,
				DDEF::DESC::DT_BYTE, DDEF::DESC::DTL_HEX, 3, "AsmFlags", nullptr, nullptr, // TODO undefined
				DDEF::DESC::DT_BYTES, 0, 5, "Data", nullptr,} // rest of packet
			};
			int htitmp = OSNodeCreate( hti, nPacketPos, "", "DataEntry (V1) #" + ToString( nCount ), nSize );
			if ( Dump( htitmp, 4, nSize, &ddef2 ) + 4 < nSize )
				return false;
		}
	}
	if ( nChunkSize > 0 ) {
		OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Remaining " + ToString( nChunkSize ) + " Bytes are no Packet!" );
		if ( !ReadSeekFwdDump( nChunkSize, hti ) )
			return false;
	}
	if ( nUntraced > 0 )
		OSNodeCreateValue( hti, "... " + ToString( nUntraced ) + " more Packets not traced (only the Packet Headers were parsed)" );
	if ( nBadPackets > m_nMaxExamples )
		OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, ToString( nBadPackets ) + " invalid Packets in total!" );
	if ( nNumPackets != nPacketsInChunk )
		OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_WARNING, "NumPackets " + ToString( nNumPackets ) + " differs from " + ToString( nPacketsInChunk ) + " Packets found!" );
	DumpDataStatistics( hti );
	return true;
}

void CRMFParser::AccountPacket( QWORD nOffset, WORD nVersion, WORD nStream, DWORD nTimestamp, bool bKeyframe, DWORD nPayload )
{
	++m_nTotalPackets;
	RMSTREAMINFO& s = m_mStreams[nStream];
	if ( s.nPackets == 0 ) {
		s.nFirstTs = nTimestamp;
		s.nMinTs = nTimestamp;
		s.nMaxTs = nTimestamp;
	} else {
		if ( nTimestamp < s.nLastTs )
			++s.nTsBackwards;
		s.nMinTs = std::min( s.nMinTs, nTimestamp );
		s.nMaxTs = std::max( s.nMaxTs, nTimestamp );
	}
	s.nLastTs = nTimestamp;
	++s.nPackets;
	if ( bKeyframe )
		++s.nKeyframes;
	if ( nVersion == 1 )
		++s.nV1Packets;
	s.nBytes += nPayload;
	s.nMaxPayload = std::max( s.nMaxPayload, nPayload );
	if ( m_vPackets.size() < m_nMaxTrackedPackets ) {
		RMPACKET pkt;
		pkt.nOffset = nOffset;
		pkt.nTimestamp = nTimestamp;
		pkt.nGlobalIndex = m_nTotalPackets - 1;
		pkt.nStreamIndex = s.nPackets - 1;
		pkt.nStream = nStream;
		pkt.bKeyframe = bKeyframe;
		pkt.bV1 = (nVersion == 1);
		m_vPackets.push_back( pkt );
	} else
		m_bPacketsCapped = true;
}

void CRMFParser::DumpHeaderSummary( int hti )
{
	m_bHeaderSummaryDone = true;
	if ( m_vLogical.empty() )
		return;
	const int htisum = OSNodeCreate( hti, "Header Summary (Logical Streams)" );
	for ( const RMLOGICALSTREAM& ls : m_vLogical ) {
		std::string s = "Stream #" + ToString( ls.nMdprStream ) + " " + ls.sMime + ": ";
		if ( ls.vPhysical.empty() )
			s += "no physical streams";
		for ( size_t i = 0; i < ls.vPhysical.size(); ++i ) {
			const WORD n = ls.vPhysical[i];
			s += (i > 0 ? ", #" : "#") + ToString( n );
			auto it = m_mStreams.find( n );
			if ( it != m_mStreams.end() && it->second.bMdpr )
				s += " (" + ToString( it->second.nAvgBitRate ) + " bps avg)";
			else
				s += " (no MDPR!)";
		}
		const int htils = OSNodeCreateValue( htisum, s );
		for ( WORD n : ls.vPhysical ) {
			auto it = m_mStreams.find( n );
			if ( it == m_mStreams.end() || !it->second.bMdpr )
				OSNodeCreateAlert( htils, CIOService::EPRIORITY::EP_ERROR, "Physical Stream " + ToString( n ) + " has no MDPR!" );
		}
		if ( ls.bRuleBook ) {
			const int htirb = OSNodeCreateValue( htils, "ASMRuleBook:" );
			size_t nStart = 0;
			DWORD nRule = 0;
			while ( nStart < ls.sRuleBook.length() ) {
				size_t nEnd = ls.sRuleBook.find( ';', nStart );
				if ( nEnd == std::string::npos )
					nEnd = ls.sRuleBook.length();
				OSNodeCreateValue( htirb, "Rule #" + ToString( nRule++ ) + ": " + ls.sRuleBook.substr( nStart, nEnd - nStart ) );
				nStart = nEnd + 1;
			}
		}
	}
}

void CRMFParser::DumpDataStatistics( int hti ) const
{
	const int htistat = OSNodeCreate( hti, "Statistics" );
	for ( const auto& it : m_mStreams ) {
		const WORD n = it.first;
		const RMSTREAMINFO& s = it.second;
		if ( s.nPackets == 0 ) {
			if ( s.sMime.substr( 0, 8 ) == "logical-" )
				continue;
			OSNodeCreateValue( htistat, "Stream #" + ToString( n ) + " (" + s.sMime + "): no Packets" );
			continue;
		}
		const DWORD nDuration = s.nMaxTs - s.nMinTs;
		std::string sLine = "Stream #" + ToString( n ) + " (" + (s.bMdpr ? s.sMime : std::string( "no MDPR" )) + "): " + ToString( s.nPackets ) + " Packets, ";
		if ( s.nV1Packets < s.nPackets )
			sLine += ToString( s.nKeyframes ) + " Keyframes, ";
		sLine += ToString( s.nBytes ) + " Bytes, Timestamps " + ToString( s.nMinTs ) + ".." + ToString( s.nMaxTs ) + " ms";
		const int htis = OSNodeCreateValue( htistat, sLine );
		QWORD nBitRate = 0;
		if ( nDuration > 0 ) {
			nBitRate = s.nBytes * 8000 / nDuration;
			OSNodeCreateValue( htis, "Measured avg Bitrate " + ToString( nBitRate ) + " bps (MDPR avg " + ToString( s.nAvgBitRate ) + ", max " + ToString( s.nMaxBitRate ) + " bps)" );
		}
		OSNodeCreateValue( htis, "Max Packet Payload " + ToString( s.nMaxPayload ) + ", avg " + ToString( s.nBytes / s.nPackets ) + " (MDPR max " + ToString( s.nMaxPacketSize ) + ", avg " + ToString( s.nAvgPacketSize ) + ")" );
		if ( !s.bMdpr )
			OSNodeCreateAlert( htis, CIOService::EPRIORITY::EP_ERROR, "Packets for a Stream without MDPR!" );
		else {
			if ( s.nMaxPacketSize > 0 && s.nMaxPayload > s.nMaxPacketSize )
				OSNodeCreateAlert( htis, CIOService::EPRIORITY::EP_WARNING, "Max Packet Payload " + ToString( s.nMaxPayload ) + " greater than MDPR MaxPacketSize " + ToString( s.nMaxPacketSize ) + "!" );
			if ( nDuration >= 2000 && s.nPackets >= 10 ) {
				if ( s.nAvgBitRate > 0 && (nBitRate * 2 > (QWORD)s.nAvgBitRate * 3 + 2000 || nBitRate * 2 < s.nAvgBitRate) )
					OSNodeCreateAlert( htis, CIOService::EPRIORITY::EP_WARNING, "Measured avg Bitrate differs strongly from MDPR AvgBitRate!" );
				if ( s.nMaxBitRate > 0 && nBitRate * 4 > (QWORD)s.nMaxBitRate * 5 + 4000 )
					OSNodeCreateAlert( htis, CIOService::EPRIORITY::EP_WARNING, "Measured avg Bitrate greater than MDPR MaxBitRate!" );
			}
			if ( s.nDuration > 0 && nDuration > s.nDuration + 1000 )
				OSNodeCreateAlert( htis, CIOService::EPRIORITY::EP_WARNING, "Timestamps span " + ToString( nDuration ) + " ms, more than MDPR Duration " + ToString( s.nDuration ) + " ms!" );
		}
		if ( s.nTsBackwards > 0 )
			OSNodeCreateAlert( htis, CIOService::EPRIORITY::EP_WARNING, ToString( s.nTsBackwards ) + " Packets with decreasing Timestamp!" );
	}
}

void CRMFParser::CheckConsistency( int hti ) const
{
	const int htichk = OSNodeCreate( hti, "Consistency Checks" );
	DWORD nMaxTs = 0;
	bool bPackets = false;
	for ( const auto& it : m_mStreams ) {
		if ( it.second.nPackets > 0 ) {
			nMaxTs = std::max( nMaxTs, it.second.nMaxTs );
			bPackets = true;
		}
	}
	if ( !m_Prop.bValid )
		OSNodeCreateAlert( htichk, CIOService::EPRIORITY::EP_WARNING, "No valid PROP Chunk!" );
	else {
		OSNodeCreateValue( htichk, "PROP NumPackets " + ToString( m_Prop.nNumPackets ) + ", found " + ToString( m_nTotalPackets ) + " Packets" );
		if ( m_Prop.nNumPackets != m_nTotalPackets )
			OSNodeCreateAlert( htichk, CIOService::EPRIORITY::EP_WARNING, "PROP NumPackets differs from Packets found!" );
		OSNodeCreateValue( htichk, "PROP Duration " + ToString( m_Prop.nDuration ) + " ms, last Packet Timestamp " + ToString( nMaxTs ) + " ms" );
		if ( bPackets && (nMaxTs > m_Prop.nDuration + 1000 || m_Prop.nDuration > nMaxTs + std::max<DWORD>( 2000, m_Prop.nDuration / 10 )) )
			OSNodeCreateAlert( htichk, CIOService::EPRIORITY::EP_WARNING, "PROP Duration does not match the Packet Timestamps!" );
		if ( m_vDataPos.empty() ) {
			if ( m_Prop.nDataOffset != 0 )
				OSNodeCreateAlert( htichk, CIOService::EPRIORITY::EP_WARNING, "PROP DataOffset " + ToString( m_Prop.nDataOffset ) + " set, but no DATA Chunk found!" );
		} else if ( m_Prop.nDataOffset != m_vDataPos[0] )
			OSNodeCreateAlert( htichk, CIOService::EPRIORITY::EP_WARNING, "PROP DataOffset " + ToString( m_Prop.nDataOffset ) + " differs from DATA Chunk Position " + ToString( m_vDataPos[0] ) + "!" );
		if ( m_vIndxPos.empty() ) {
			if ( m_Prop.nIndexOffset != 0 )
				OSNodeCreateAlert( htichk, CIOService::EPRIORITY::EP_WARNING, "PROP IndexOffset " + ToString( m_Prop.nIndexOffset ) + " set, but no INDX Chunk found!" );
		} else if ( m_Prop.nIndexOffset != m_vIndxPos[0] )
			OSNodeCreateAlert( htichk, CIOService::EPRIORITY::EP_WARNING, "PROP IndexOffset " + ToString( m_Prop.nIndexOffset ) + " differs from INDX Chunk Position " + ToString( m_vIndxPos[0] ) + "!" );
		if ( m_Prop.nNumStreams != m_nMdprCount )
			OSNodeCreateAlert( htichk, CIOService::EPRIORITY::EP_WARNING, "PROP NumStreams " + ToString( m_Prop.nNumStreams ) + " differs from " + ToString( m_nMdprCount ) + " MDPR Chunks!" );
	}
	if ( m_nDataHeaderPackets != m_nTotalPackets && !m_vDataPos.empty() )
		OSNodeCreateAlert( htichk, CIOService::EPRIORITY::EP_WARNING, "DATA NumPackets " + ToString( m_nDataHeaderPackets ) + " differs from " + ToString( m_nTotalPackets ) + " Packets found!" );
	// chained chunks
	for ( size_t i = 0; i < m_vDataNext.size() && i < m_vDataPos.size(); ++i ) {
		const QWORD nExpected = (i + 1 < m_vDataPos.size() ? m_vDataPos[i + 1] : 0);
		if ( m_vDataNext[i] != nExpected )
			OSNodeCreateAlert( htichk, CIOService::EPRIORITY::EP_WARNING, "DATA Chunk #" + ToString( i + 1 ) + ": NextDataHeader " + ToString( m_vDataNext[i] ) + ", expected " + ToString( nExpected ) + "!" );
	}
	for ( size_t i = 0; i < m_vIndxNext.size() && i < m_vIndxPos.size(); ++i ) {
		const QWORD nExpected = (i + 1 < m_vIndxPos.size() ? m_vIndxPos[i + 1] : 0);
		if ( m_vIndxNext[i] != nExpected )
			OSNodeCreateAlert( htichk, CIOService::EPRIORITY::EP_WARNING, "INDX Chunk #" + ToString( i + 1 ) + ": NextIndexHeader " + ToString( m_vIndxNext[i] ) + ", expected " + ToString( nExpected ) + "!" );
	}
	// logical stream data offsets
	for ( const RMLOGICALSTREAM& ls : m_vLogical ) {
		for ( size_t i = 0; i < ls.vDataOffsets.size() && i < ls.vPhysical.size(); ++i ) {
			if ( ls.vDataOffsets[i] != 0 && std::find( m_vDataPos.begin(), m_vDataPos.end(), (QWORD)ls.vDataOffsets[i] ) == m_vDataPos.end() )
				OSNodeCreateAlert( htichk, CIOService::EPRIORITY::EP_WARNING, "Logical Stream #" + ToString( ls.nMdprStream ) + ": DataOffset " + ToString( ls.vDataOffsets[i] ) + " of Physical Stream " + ToString( ls.vPhysical[i] ) + " is no DATA Chunk!" );
		}
	}
	// index entries must point to packet starts of their stream with the same timestamp
	if ( !m_vIndex.empty() ) {
		DWORD nOk = 0, nBad = 0, nUnverified = 0, nCountMismatch = 0, nNoKeyframe = 0;
		for ( const RMINDEXENTRY& ie : m_vIndex ) {
			auto it = std::lower_bound( m_vPackets.begin(), m_vPackets.end(), (QWORD)ie.nOffset, []( const RMPACKET& a, QWORD b ) { return a.nOffset < b; } );
			std::string sError;
			if ( it == m_vPackets.end() || it->nOffset != ie.nOffset ) {
				if ( m_bPacketsCapped && (m_vPackets.empty() || ie.nOffset > m_vPackets.back().nOffset) ) {
					++nUnverified;
					continue;
				}
				sError = "Offset points to no Packet start";
			} else if ( it->nStream != ie.nStream )
				sError = "Packet at Offset belongs to Stream " + ToString( it->nStream );
			else if ( it->nTimestamp != ie.nTimestamp )
				sError = "Packet at Offset has Timestamp " + ToString( it->nTimestamp );
			if ( !sError.empty() ) {
				if ( ++nBad <= m_nMaxExamples )
					OSNodeCreateAlert( htichk, CIOService::EPRIORITY::EP_ERROR, "Index Entry #" + ToString( ie.nEntry + 1 ) + " (Stream " + ToString( ie.nStream ) + ", Timestamp " + ToString( ie.nTimestamp )
						+ ", Offset " + ToString( ie.nOffset ) + "): " + sError + "!" );
				continue;
			}
			++nOk;
			if ( ie.nPacketCount != it->nGlobalIndex && ie.nPacketCount != it->nStreamIndex )
				++nCountMismatch;
			if ( !it->bV1 && !it->bKeyframe )
				++nNoKeyframe;
		}
		OSNodeCreateValue( htichk, "Index Entries: " + ToString( m_vIndex.size() ) + (m_bIndexCapped ? " (capped)" : "") + ", " + ToString( nOk ) + " ok, " + ToString( nBad ) + " bad, " + ToString( nUnverified ) + " not verifiable" );
		if ( nBad > m_nMaxExamples )
			OSNodeCreateAlert( htichk, CIOService::EPRIORITY::EP_ERROR, ToString( nBad ) + " bad Index Entries in total!" );
		if ( nCountMismatch > 0 )
			OSNodeCreateAlert( htichk, CIOService::EPRIORITY::EP_INFO, ToString( nCountMismatch ) + " Index Entries with PacketCount matching neither the global nor the per-stream Packet Number (semantics uncertain)" );
		if ( nNoKeyframe > 0 )
			OSNodeCreateAlert( htichk, CIOService::EPRIORITY::EP_INFO, ToString( nNoKeyframe ) + " Index Entries point to Packets without Keyframe Flag" );
	}
}

// Standalone RealAudio file: '.ra\xfd' header, audio data, optional ID3v1 tag
bool CRMFParser::ReadRaFile( int hti )
{
	static constexpr DWORD nMaxHeader = 64 * 1024;
	const QWORD nFileSize = GetReadFileSize();
	const DWORD nBuf = (DWORD)std::min<QWORD>( nFileSize, nMaxHeader );
	std::vector<BYTE> buf( (size_t)nBuf + 1 );
	if ( !ReadBytes( buf.data(), nBuf, hti ) )
		return false;
	const BYTE* p = buf.data();
	const WORD nVersion = (nBuf >= 6 ? GetBE16( p + 4 ) : 0);
	const int htihdr = OSNodeCreate( hti, 0, "RealAudio Header (V" + ToString( nVersion ) + ")", "'.ra'" );
	// the ID3v1 tag must not be taken as header data
	DWORD nAvail = nBuf;
	bool bId3 = false;
	if ( nFileSize >= m_nId3v1Size + 6 ) {
		BYTE tag[3] = {};
		const __int64 nBack = (__int64)nFileSize - (__int64)nBuf; // position is nBuf
		ReadSeek( nBack - (__int64)m_nId3v1Size, false );
		if ( !ReadBytes( tag, sizeof( tag ), hti, false ) )
			return false;
		ReadSeek( -(nBack - (__int64)m_nId3v1Size + (__int64)sizeof( tag )), false );
		bId3 = (tag[0] == 'T' && tag[1] == 'A' && tag[2] == 'G');
		if ( bId3 && nFileSize - m_nId3v1Size < nAvail )
			nAvail = (DWORD)(nFileSize - m_nId3v1Size);
	}
	DWORD nHeader = DumpRealAudioHeader( htihdr, p, nAvail, true );
	if ( nHeader > nAvail )
		nHeader = nAvail;
	OSNodeCreateValue( htihdr, 2, "Header Size: " + ToString( nHeader ) );
	ReadSeek( -(__int64)(nBuf - nHeader) ); // back to the end of the header
	const QWORD nPayload = nFileSize - nHeader - (bId3 ? m_nId3v1Size : 0);
	DWORD nDataSize = 0;
	if ( nVersion == 3 && nHeader >= 22 )
		nDataSize = GetBE32( p + 18 );
	else if ( (nVersion == 4 || nVersion == 5) && nHeader >= 16 )
		nDataSize = GetBE32( p + 12 );
	const int htidata = OSNodeCreate( hti, nHeader, "", "Audio Data", nPayload );
	if ( nDataSize != 0 && nDataSize != nPayload )
		OSNodeCreateAlert( htidata, CIOService::EPRIORITY::EP_WARNING, "Header DataSize " + ToString( nDataSize ) + " differs from Payload Size " + ToString( nPayload ) + "!" );
	if ( nPayload > 0 && !ReadSeekFwdDump( nPayload, htidata ) )
		return false;
	if ( bId3 && !ReadId3v1Tag( hti ) )
		return false;
	return nVersion >= 3 && nVersion <= 5;
}


/*static*/ bool CRMFParser::Probe( BYTE buffer[12] )
{
	FOURCC* fcc = reinterpret_cast<FOURCC*>( buffer ); 
#ifdef _DEBUG
	std::string s = FCCToString( fcc[0] );
#endif
	return (fcc[0] == 0x464d522e /*'.RMF'*/ || fcc[0] == m_fccRealAudio /*'.ra\xfd', standalone RealAudio*/ );
}

bool CRMFParser::ReadTypeSizeVersion( FOURCC& fcc, DWORD& nSize, WORD& nVersion, int hti )
{
	if ( !ReadTypeSize( fcc, nSize, hti ) )
		return false;
	if ( !ReadBytes( &nVersion, sizeof( WORD ), hti ) )
		return false;
	nVersion = FlipBytes( &nVersion );
	return true;
}
