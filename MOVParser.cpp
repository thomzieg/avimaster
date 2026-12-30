#include "MOVParser.h"
//#include "AVIParser.h"
#include "RIFFParser.h"
#include "MP4Writer.h"

#if (defined(_WIN32) || defined(_WIN64)) && defined(_DEBUG)
#ifdef _CONSOLE
//#define new _NEW_CRT
#else
#define new DEBUG_NEW
#endif
#endif

/*static*/ const WORD CMOVParser::m_nMinHeaderSize = static_cast<WORD>( sizeof( DWORD ) + sizeof( DWORD ) );

// TODO Dass ich hier mit Return false aus den Read...Chunk() rausspringe, nur weil ich u.u. ein paar Bytes zu wenig/zu viel gelesen habe ist wohl falsch
// Besser wäre nur bei fatalen Fehlern abzubrechen un sonst neu aufzusetzen

// TODO ReadSeekFwdDump müsste testen ddef->desc[nField].nVerbosity <= Settings.nVerbosity

CMOVParser::CMOVParser( CIOService& ioservice ) : CRIFFParser( ioservice )
{
	SetParams( false, true );
	m_bMP4 = false;
}

bool CMOVParser::ReadFile(int hti)
{ 
	const bool bOk = ReadChunk( hti, GetReadFileSize() );
	if ( !bOk )
		m_bTruncated = true;
	FinishFile( hti );
	if ( !Settings.sWriteFile.empty() ) { // rewrite with a newly built container
		CMP4Writer w( io );
		w.WriteMP4File( hti, Settings.sWriteFile );
	}
	if ( bOk )
		m_sSummary = !ImageFileKind().empty() ? "This is " + ImageFileKind() + "."
			: (m_bMP4 ? std::string( "This is a Apple Quicktime MPEG-4 file." ) : std::string( "This is a Apple Quicktime file." )); // TODO
	else
		m_sSummary = "This might not be a valid Apple Quicktime file.";
	return true; // all done
}

bool CMOVParser::ReadChunk( int hti, QWORD nParentSize )
{
FOURCC fcc;
QWORD nQSize;
DWORD nDSize;
int htitmp;

	while ( nParentSize >= 8 ) {
		if ( GetReadTotalBytes() >= GetReadFileSize() )
			return false;
		if ( !ReadSizeType( nDSize, fcc, hti ) )
			return false;
		DWORD nHeaderSize = 8;
		nQSize = nDSize;
		if ( nQSize == 0 ) // atom extends to the end of the file
			nQSize = nParentSize;
		else if ( nQSize == 1 ) { // size is in the 64-bit extended size field following the type
			if ( nParentSize < 16 || !ReadBytes( &nQSize, sizeof( nQSize ), hti ) )
				return false;
			nQSize = FlipBytes<QWORD>( &nQSize ); // big endian like all other sizes
			nHeaderSize = 16;
		}
		if ( nQSize < nHeaderSize ) {
			OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Invalid Atom Size " + ToString( nQSize ) + " for " + FCCToString( fcc ) + "!" );
			if ( nParentSize > nHeaderSize && !ReadSeekFwdDump( nParentSize - nHeaderSize, hti ) )
				return false;
			return true; // no way to resynchronize
		}
		if ( nQSize > nParentSize ) {
			OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Token Size greater Chunk Size!" );
			m_bTruncated = true;
			if ( !Settings.bForceChunkSize )
				nQSize = nParentSize;
			else
				nParentSize = nQSize;
		}
		nParentSize -= nQSize;
		const QWORD nAtomPos = GetReadPos() - nHeaderSize;
		RecordTopBox( nAtomPos, nHeaderSize, nQSize, fcc );
		const QWORD nPayload = nQSize - nHeaderSize;
		if ( nPayload > 0xffffffffULL && fcc != FCC('mdat') && fcc != FCC('free') && fcc != FCC('skip') && fcc != FCC('wide') ) {
			// all other atom readers take 32-bit sizes
			htitmp = OSNodeCreate( hti, nAtomPos, "Atom", FCCToString( fcc ), nQSize );
			OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_ERROR, "Atom too big to be parsed (> 4 GB)!" );
			if ( !ReadSeekFwdDump( nPayload, htitmp ) )
				return false;
			continue;
		}
		if ( IsIsoBox( fcc ) ) { // ISO 14496-12 boxes (fragmented MP4 etc.), see MOVParserBoxes.cpp
			m_bTopLevelBox = true;
			const bool bBox = ReadIsoBox( hti, fcc, nAtomPos, nHeaderSize, (DWORD)nPayload );
			m_bTopLevelBox = false;
			if ( !bBox )
				return false;
			continue;
		}
		switch ( fcc ) {
		case FCC('moov'):
			htitmp = OSNodeCreate( hti, nAtomPos, "Movie", FCCToString( fcc ), nQSize );
			if ( !ReadMoovChunk( htitmp, (DWORD)nPayload ) )
				return false;
			break;
		case FCC('mdat'):
			htitmp = OSNodeCreate( hti, nAtomPos, "Movie Data", FCCToString( fcc ), nQSize );
			if ( !ReadMdatChunk( htitmp, nPayload ) )
				return false;
			break;
		case FCC('ftyp'): // MP4
			if ( !ReadFtypChunk( hti, (DWORD)nPayload ) )
				return false;
//			m_bMP4 = true; das stimmt nur, wenn der Major Brand nicht 'qt  ' ist.
			break;
		case FCC('free'):
		case FCC('skip'):
		case FCC('pnot'):
		case FCC('wide'):
			htitmp = OSNodeCreate( hti, nAtomPos, "Atom", FCCToString( fcc ), nQSize );
			if ( nPayload > 0 && !ReadSeekFwdDump( nPayload, htitmp ) )
				return false;
			break;
		case FCC('meta'): // MP4 / QuickTime Meta Data
			if (!ReadMetaChunk(hti, (DWORD)nPayload))
				return false;
			break;
		case FCC('ABCA'): // TODO 
			htitmp = OSNodeCreate(hti, nAtomPos, "??? Atom", FCCToString( fcc ), nQSize);
			if (nPayload > 0 && !ReadSeekFwdDump(nPayload, htitmp))
				return false;
			break;
		case FCC('udta'): // TODO ParseGeneric...
			htitmp = OSNodeCreate( hti, nAtomPos, "Atom User Data", FCCToString( fcc ), nQSize );
			if ( !ReadUdtaChunk( htitmp, (DWORD)nPayload ) ) 
				return false;
			break; 
		default:
			htitmp = OSNodeCreate( hti, nAtomPos, "??? Atom", FCCToString( fcc ), nQSize );
			OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_ERROR, "Unexpected Token!" );
			TRACE3( "%s (%s): Unexpected FCC %s.\n", __FUNCTION__, m_sIFilename.c_str(), FCCToString( fcc ).c_str() );
			if ( nPayload > 0 && !ReadSeekFwdDump( nPayload, htitmp ) )
				return false;
			break;
		}
	}
	if ( nParentSize > 0 ) {
		hti = OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Chunk Size mismatch!" );
		if ( !Settings.bForceChunkSize && !ReadSeekFwdDump( nParentSize, hti ) )
			return false;
	}
	return true;
}


bool CMOVParser::ReadMoovChunk( int hti, DWORD nParentSize ) 
{
FOURCC fcc;
DWORD nSize;
int htitmp;

	while ( nParentSize >= 8 ) {
		if ( GetReadTotalBytes() >= GetReadFileSize() )
			return false;
		if ( !ReadSizeType( nSize, fcc, hti ) )
			return false;
		if ( nSize < 8 ) { // size 0 (to end of file) is only allowed on top level, 1 (64-bit size) not for these atoms
			if ( !SkipInvalidAtom( hti, fcc, nSize, nParentSize ) )
				return false;
			break;
		}
		if ( nSize > nParentSize ) {
			OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Token Size greater Chunk Size!" );
			if ( !Settings.bForceChunkSize )
				nSize = nParentSize;
			else 
				nParentSize = nSize;
		}
		nParentSize -= nSize;
		if ( IsIsoBox( fcc ) ) { // ISO 14496-12 boxes, see MOVParserBoxes.cpp
			if ( !ReadIsoBox( hti, fcc, GetReadPos() - 8, 8, nSize - 8 ) )
				return false;
			continue;
		}
		switch ( fcc ) {
		case FCC('mvhd'): 
			if ( !ReadMvhdChunk( hti, nSize - 8 ) ) 
				return false;
			break; 
		case FCC('trak'): { 
			htitmp = OSNodeCreate( hti, GetReadPos() - 8, "Track", fcc, nSize );
			BeginTrack();
			const bool bTrak = ReadTrakChunk( htitmp, nSize - 8 );
			EndTrack();
			if ( !bTrak ) 
				return false;
			break; }
		case FCC('udta'): // TODO ParseGeneric...
			htitmp = OSNodeCreate( hti, GetReadPos() - 8, "User Data", fcc, nSize );
			if ( !ReadUdtaChunk( htitmp, nSize - 8 ) ) 
				return false;
			break; 
		case FCC('iods'): 
			if ( !ReadIodsChunk( hti, nSize - 8 ) ) 
				return false;
			break; 
		case FCC('meta'):
			if (!ReadMetaChunk(hti, nSize - 8))
				return false;
			break;
		case FCC('free'):
		case FCC('skip'):
		case FCC('wide'):
			htitmp = OSNodeCreate( hti, GetReadPos() - 8, "Free Space", fcc, nSize );
			if ( nSize > 8 && !ReadSeekFwdDump( nSize - 8, htitmp ) )
				return false;
			break;
		default:
			htitmp = OSNodeCreate( hti, GetReadPos() - 8, "??? Atom", fcc, nSize );
			OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_ERROR, "Unexpected Token!" );
			TRACE3( "%s (%s): Unexpected FCC %s.\n", __FUNCTION__, m_sIFilename.c_str(), FCCToString( fcc ).c_str() );
			if ( nSize > 8 && !ReadSeekFwdDump( nSize - 8, htitmp ) )
				return false;
			break;
		}
	}
	if ( nParentSize > 0 ) {
		hti = OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Chunk Size mismatch!" );
		if ( !Settings.bForceChunkSize && !ReadSeekFwdDump( nParentSize, hti ) )
			return false;
	}
	return true;
}

bool CMOVParser::ReadFtypChunk( int hti, DWORD nChunkSize )
{
	static constexpr DDEFV ddefv1 = { // http://www.mp4ra.org/filetype.html
		74, DDEFV::VDT_INFIX,
		FCC('3g2a'), "3GPP2", DDEFV::DESC::VDTV_VALUE, 
		FCC('3ge6'), "3GPP Release 6 extended-presentation Profile", DDEFV::DESC::VDTV_VALUE, 
		FCC('3gg6'), "3GPP Release 6 General Profile", DDEFV::DESC::VDTV_VALUE, 
		FCC('3gp4'), "3GPP Release 4", DDEFV::DESC::VDTV_VALUE,
		FCC('3gp5'), "3GPP Release 5", DDEFV::DESC::VDTV_VALUE,
		FCC('3gp6'), "3GPP Release 6 basic Profile", DDEFV::DESC::VDTV_VALUE,
		FCC('3gr6'), "3GPP Release 6 progressive-download Profile", DDEFV::DESC::VDTV_VALUE,
		FCC('3gs6'), "3GPP Release 6 streaming-server Profile", DDEFV::DESC::VDTV_VALUE,

		FCC('avc1'), "Advanced Video Coding extensions", DDEFV::DESC::VDTV_VALUE,
		FCC('iso2'), "ISO 14496-12 (2004) Base Media", DDEFV::DESC::VDTV_VALUE,
		FCC('isom'), "ISO 14496-1 Base Media", DDEFV::DESC::VDTV_VALUE,
		FCC('mj2s'), "Motion JPEG 2000 simple profile", DDEFV::DESC::VDTV_VALUE, 
		FCC('mjp2'), "Motion JPEG 2000, general profile", DDEFV::DESC::VDTV_VALUE, 

		FCC('mp21'), "MPEG-21", DDEFV::DESC::VDTV_VALUE,
		FCC('mp41'), "ISO 14496-1 vers. 1", DDEFV::DESC::VDTV_VALUE,
		FCC('mp42'), "ISO 14496-1 vers. 2", DDEFV::DESC::VDTV_VALUE,

		FCC('qt  '), "Quicktime Movie", DDEFV::DESC::VDTV_VALUE,
		FCC('sdv '), "SD Video", DDEFV::DESC::VDTV_VALUE,

		FCC('iso3'), "ISO 14496-12 Base Media, version 3 features", DDEFV::DESC::VDTV_VALUE,
		FCC('iso4'), "ISO 14496-12 Base Media, version 4 features", DDEFV::DESC::VDTV_VALUE,
		FCC('iso5'), "ISO 14496-12 Base Media, version 5 features", DDEFV::DESC::VDTV_VALUE,
		FCC('iso6'), "ISO 14496-12 Base Media, version 6 features", DDEFV::DESC::VDTV_VALUE,
		FCC('iso7'), "ISO 14496-12 Base Media, version 7 features", DDEFV::DESC::VDTV_VALUE,
		FCC('iso8'), "ISO 14496-12 Base Media, version 8 features", DDEFV::DESC::VDTV_VALUE,
		FCC('iso9'), "ISO 14496-12 Base Media, version 9 features", DDEFV::DESC::VDTV_VALUE,

		// HEIF / MIAF / AVIF (ISO 23008-12, ISO 23000-22, AOM AVIF)
		FCC('mif1'), "HEIF image items (structural brand)", DDEFV::DESC::VDTV_VALUE,
		FCC('mif2'), "HEIF image items, 2nd edition features", DDEFV::DESC::VDTV_VALUE,
		FCC('msf1'), "HEIF image sequence (structural brand)", DDEFV::DESC::VDTV_VALUE,
		FCC('heic'), "HEIF image, HEVC Main/Main Still Picture", DDEFV::DESC::VDTV_VALUE,
		FCC('heix'), "HEIF image, HEVC extended (RExt) profiles", DDEFV::DESC::VDTV_VALUE,
		FCC('heim'), "HEIF image, L-HEVC multiview (MV-HEVC)", DDEFV::DESC::VDTV_VALUE,
		FCC('heis'), "HEIF image, L-HEVC scalable (SHVC)", DDEFV::DESC::VDTV_VALUE,
		FCC('hevc'), "HEIF image sequence, HEVC Main/Main Still Picture", DDEFV::DESC::VDTV_VALUE,
		FCC('hevx'), "HEIF image sequence, HEVC extended (RExt) profiles", DDEFV::DESC::VDTV_VALUE,
		FCC('hevm'), "HEIF image sequence, L-HEVC multiview (MV-HEVC)", DDEFV::DESC::VDTV_VALUE,
		FCC('hevs'), "HEIF image sequence, L-HEVC scalable (SHVC)", DDEFV::DESC::VDTV_VALUE,
		FCC('avci'), "HEIF image, AVC", DDEFV::DESC::VDTV_VALUE,
		FCC('avcs'), "HEIF image sequence, AVC", DDEFV::DESC::VDTV_VALUE,
		FCC('jpeg'), "HEIF image, JPEG", DDEFV::DESC::VDTV_VALUE,
		FCC('jpgs'), "HEIF image sequence, JPEG", DDEFV::DESC::VDTV_VALUE,
		FCC('vvic'), "HEIF image, VVC", DDEFV::DESC::VDTV_VALUE,
		FCC('vvis'), "HEIF image sequence, VVC", DDEFV::DESC::VDTV_VALUE,
		FCC('miaf'), "MIAF (Multi-Image Application Format)", DDEFV::DESC::VDTV_VALUE,
		FCC('MiHB'), "MIAF HEVC Basic profile", DDEFV::DESC::VDTV_VALUE,
		FCC('MiHA'), "MIAF HEVC Advanced profile", DDEFV::DESC::VDTV_VALUE,
		FCC('MiHE'), "MIAF HEVC Extended profile", DDEFV::DESC::VDTV_VALUE,
		FCC('MiPr'), "MIAF progressive rendering", DDEFV::DESC::VDTV_VALUE,
		FCC('avif'), "AVIF image (AV1)", DDEFV::DESC::VDTV_VALUE,
		FCC('avis'), "AVIF image sequence (AV1)", DDEFV::DESC::VDTV_VALUE,
		FCC('avio'), "AVIF intra-only image sequence (AV1)", DDEFV::DESC::VDTV_VALUE,
		FCC('MA1B'), "AVIF Baseline profile", DDEFV::DESC::VDTV_VALUE,
		FCC('MA1A'), "AVIF Advanced profile", DDEFV::DESC::VDTV_VALUE,
		FCC('av01'), "AV1 (AV1 Codec ISO Media File Format)", DDEFV::DESC::VDTV_VALUE,

		// DASH / CMAF
		FCC('dash'), "MPEG-DASH segments", DDEFV::DESC::VDTV_VALUE,
		FCC('dsms'), "MPEG-DASH self-initializing media segment", DDEFV::DESC::VDTV_VALUE,
		FCC('msdh'), "MPEG-DASH media segment", DDEFV::DESC::VDTV_VALUE,
		FCC('msix'), "MPEG-DASH indexed media segment", DDEFV::DESC::VDTV_VALUE,
		FCC('cmfc'), "CMAF track format", DDEFV::DESC::VDTV_VALUE,
		FCC('cmf2'), "CMAF track format, 2nd edition", DDEFV::DESC::VDTV_VALUE,
		FCC('cmfs'), "CMAF segment", DDEFV::DESC::VDTV_VALUE,
		FCC('cmff'), "CMAF fragment", DDEFV::DESC::VDTV_VALUE,
		FCC('cmfl'), "CMAF chunk", DDEFV::DESC::VDTV_VALUE,

		// vendor brands
		FCC('M4V '), "Apple iTunes video (M4V)", DDEFV::DESC::VDTV_VALUE,
		FCC('M4VH'), "Apple TV video (M4V)", DDEFV::DESC::VDTV_VALUE,
		FCC('M4VP'), "Apple iPhone video (M4V)", DDEFV::DESC::VDTV_VALUE,
		FCC('F4V '), "Adobe Flash video (F4V)", DDEFV::DESC::VDTV_VALUE,
		FCC('F4P '), "Adobe protected Flash video (F4P)", DDEFV::DESC::VDTV_VALUE,
		FCC('crx '), "Canon Raw v3 (CR3)", DDEFV::DESC::VDTV_VALUE,

		// not official?
		FCC('mmp4'), "3G Mobile MP4", DDEFV::DESC::VDTV_VALUE,
		FCC('M4A '), "Apple AAC audio w/ iTunes info", DDEFV::DESC::VDTV_VALUE,
		FCC('M4P '), "AES encrypted audio", DDEFV::DESC::VDTV_VALUE,
		FCC('M4B '), "Apple audio w/ iTunes position", DDEFV::DESC::VDTV_VALUE,
		FCC('mp71'), "ISO 14496-12 MPEG-7 meta data", DDEFV::DESC::VDTV_VALUE,
		FCC('ndxh'), "ISO 14496-12 MPEG-7 meta data", DDEFV::DESC::VDTV_VALUE,
	};
	/*static const*/ DDEF ddef = {
		4, "File Type", "'ftyp'", 12, 0,
		DDEF::DESC::DT_FCC, 0, 2, "MajorBrand (www.mp4ra.org)", &ddefv1, nullptr, 
		DDEF::DESC::DT_DWORD, 0, 2, "MajorBrandVersion", nullptr, nullptr, 
		DDEF::DESC::DT_LOOP, 0, 2, "CompatibleBrands", nullptr, nullptr, 
		DDEF::DESC::DT_FCC, 0, 2, "CompatibleBrand", &ddefv1, nullptr, 
	};
	FOURCC fcc = 0;
	ddef.desc[0].pStoreValue = &fcc;
	bool bRet = (Dump( hti, 8, nChunkSize + 8, &ddef ) == nChunkSize);
	m_bMP4 = (fcc != FCC('qt  '));
	m_fccMajorBrand = fcc;
	return bRet;
}

bool CMOVParser::ReadMvhdChunk( int hti, DWORD nChunkSize )
{
	PeekAtom( FCC('mvhd'), nChunkSize );
	BYTE nVersion;
	if ( !PeekVersion( nVersion ) )
		return false;
	if ( nVersion == 0 ) {
		static constexpr DDEF ddef = {
			17, "Movie Header", "'mvhd'", 100, 100,
			DDEF::DESC::DT_BYTE, 0, 3, "Version", nullptr, nullptr, // 0
			DDEF::DESC::DT_TRIPLE, DDEF::DESC::DTL_HEX, 3, "Flags", nullptr, nullptr, // Reserved 0
			DDEF::DESC::DT_APPLEDATE1904, 0, 3, "CreationTime", nullptr, nullptr,
			DDEF::DESC::DT_APPLEDATE1904, 0, 3, "ModificationTime", nullptr, nullptr,
			DDEF::DESC::DT_DWORD, 0, 3, "Timescale", nullptr, nullptr,
			DDEF::DESC::DT_DWORD, 0, 3, "Duration", nullptr, nullptr,
			DDEF::DESC::DT_APPLEFIXEDFLOAT32, 0, 3, "PreferredRate", nullptr, nullptr,
			DDEF::DESC::DT_APPLEFIXEDFLOAT16, 0, 3, "PreferredVolume", nullptr, nullptr,
			DDEF::DESC::DT_BYTES, 10, 4, "Reserved", nullptr, nullptr,
			DDEF::DESC::DT_BYTES, 36, 4, "Matrix", nullptr, nullptr,
			DDEF::DESC::DT_DWORD, 0, 3, "PreviewTime", nullptr, nullptr,
			DDEF::DESC::DT_DWORD, 0, 3, "PreviewDuration", nullptr, nullptr,
			DDEF::DESC::DT_DWORD, 0, 3, "PosterTime", nullptr, nullptr,
			DDEF::DESC::DT_DWORD, 0, 3, "SelectionTime", nullptr, nullptr,
			DDEF::DESC::DT_DWORD, 0, 3, "SelectionDuration", nullptr, nullptr,
			DDEF::DESC::DT_DWORD, 0, 3, "CurrentTime", nullptr, nullptr,
			DDEF::DESC::DT_DWORD, 0, 3, "NextTrackID", nullptr, nullptr,
		};
		return (Dump( hti, 8, nChunkSize + 8, &ddef ) == nChunkSize);
	} else if ( nVersion == 1 ) {
		static constexpr DDEF ddef = {
			17, "Movie Header", "'mvhd'", 112, 112,
			DDEF::DESC::DT_BYTE, 0, 3, "Version", nullptr, nullptr, // 1
			DDEF::DESC::DT_TRIPLE, DDEF::DESC::DTL_HEX, 3, "Flags", nullptr, nullptr, // Reserved 0
			DDEF::DESC::DT_APPLEDATE1904_64, 0, 3, "CreationTime", nullptr, nullptr, 
			DDEF::DESC::DT_APPLEDATE1904_64, 0, 3, "ModificationTime", nullptr, nullptr, 
			DDEF::DESC::DT_DWORD, 0, 3, "Timescale", nullptr, nullptr,
			DDEF::DESC::DT_QWORD, 0, 3, "Duration", nullptr, nullptr, 
			DDEF::DESC::DT_APPLEFIXEDFLOAT32, 0, 3, "PreferredRate", nullptr, nullptr,
			DDEF::DESC::DT_APPLEFIXEDFLOAT16, 0, 3, "PreferredVolume", nullptr, nullptr,
			DDEF::DESC::DT_BYTES, 10, 4, "Reserved", nullptr, nullptr,
			DDEF::DESC::DT_BYTES, 36, 4, "Matrix", nullptr, nullptr,
			DDEF::DESC::DT_DWORD, 0, 3, "PreviewTime", nullptr, nullptr,
			DDEF::DESC::DT_DWORD, 0, 3, "PreviewDuration", nullptr, nullptr,
			DDEF::DESC::DT_DWORD, 0, 3, "PosterTime", nullptr, nullptr,
			DDEF::DESC::DT_DWORD, 0, 3, "SelectionTime", nullptr, nullptr,
			DDEF::DESC::DT_DWORD, 0, 3, "SelectionDuration", nullptr, nullptr,
			DDEF::DESC::DT_DWORD, 0, 3, "CurrentTime", nullptr, nullptr,
			DDEF::DESC::DT_DWORD, 0, 3, "NextTrackID", nullptr, nullptr,
		};
		return (Dump( hti, 8, nChunkSize + 8, &ddef ) == nChunkSize);
	} else {
		TRACE3( "%s (%s): Unexpected Version %u.\n", __FUNCTION__, m_sIFilename.c_str(), nVersion );
		return ReadSeekFwdDump( nChunkSize, hti );
	}
}


bool CMOVParser::ReadMdatChunk( int hti, QWORD nParentSize ) 
{
//FOURCC fcc;
//QWORD nQSize;
//DWORD nDSize;
//int htitmp;

//	if ( m_bMP4 ) 
		return ReadSeekFwdDumpChecksum( nParentSize, m_nChecksum, hti );

	/* bringt's irgendwie nicht, nur QT mov haben im MDAT noch einen MDAT verschachtelt
	while ( nParentSize >= 8 ) {
		if ( GetReadTotalBytes() >= GetReadFileSize() )
			return false;
		if ( !ReadSizeType( nDSize, fcc, hti ) )
			return false;
		nQSize = nDSize;
		if ( nQSize == 0 )
			nQSize = nParentSize;
		else if ( nQSize == 1 ) {
			if ( !ReadBytes( &nQSize, sizeof( nQSize ), hti ) )
				return false;
		}
		if ( nQSize > nParentSize ) {
			OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Token Size greater Chunk Size!" );
			if ( !Settings.bForceChunkSize )
				nQSize = nParentSize;
			else 
				nParentSize = nQSize;
		}
		nParentSize -= nQSize;
		switch ( fcc ) {
		case FCC('uuid'):
			// fall through...
		default:
			htitmp = OSNodeCreate( hti, GetReadPos() - 8, "Atom", fcc, nQSize );
			if ( nQSize > 8 && !ReadSeekFwdDump( nQSize - 8, htitmp ) )
				return false;
			break;
		}
	}
	if ( nParentSize > 0 ) {
		hti = OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Chunk Size mismatch!" );
		if ( !Settings.bForceChunkSize && !ReadSeekFwdDump( nParentSize, hti ) )
			return false;
	}
	return true;
	*/
}

bool CMOVParser::ReadTrakChunk( int hti, DWORD nParentSize ) 
{
FOURCC fcc;
DWORD nSize;
int htitmp;

	while ( nParentSize >= 8 ) {
		if ( GetReadTotalBytes() >= GetReadFileSize() )
			return false;
		if ( !ReadSizeType( nSize, fcc, hti ) )
			return false;
		if ( nSize < 8 ) { // size 0 (to end of file) is only allowed on top level, 1 (64-bit size) not for these atoms
			if ( !SkipInvalidAtom( hti, fcc, nSize, nParentSize ) )
				return false;
			break;
		}
		if ( nSize > nParentSize ) {
			OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Token Size greater Chunk Size!" );
			if ( !Settings.bForceChunkSize )
				nSize = nParentSize;
			else 
				nParentSize = nSize;
		}
		nParentSize -= nSize;
		if ( IsIsoBox( fcc ) ) { // ISO 14496-12 boxes, see MOVParserBoxes.cpp
			if ( !ReadIsoBox( hti, fcc, GetReadPos() - 8, 8, nSize - 8 ) )
				return false;
			continue;
		}
		switch ( fcc ) {
		case FCC('udta'): // TODO ParseGeneric...
			htitmp = OSNodeCreate( hti, GetReadPos() - 8, "User Data", fcc, nSize );
			if ( !ReadUdtaChunk( htitmp, nSize - 8 ) ) 
				return false;
			break; 
		case FCC('tkhd'): 
			if ( !ReadTkhdChunk( hti, nSize - 8 ) ) 
				return false;
			break; 
		case FCC('mdia'): 
			htitmp = OSNodeCreate( hti, GetReadPos() - 8, "Media", fcc, nSize );
			if ( !ReadMdiaChunk( htitmp, nSize - 8 ) ) 
				return false;
			break; 
		case FCC('edts'):
			if ( !ReadEdtsChunk( hti, nSize - 8 ) ) 
				return false;
			break; 
		case FCC('meta'): // track meta box (e.g. HEIF image sequences, Final Cut Pro 'mdta' metadata)
			if ( !ReadMetaChunk( hti, nSize - 8 ) )
				return false;
			break;
		case FCC('free'):
		case FCC('skip'):
		case FCC('wide'):
			htitmp = OSNodeCreate( hti, GetReadPos() - 8, "Free Space", fcc, nSize );
			if ( nSize > 8 && !ReadSeekFwdDump( nSize - 8, htitmp ) )
				return false;
			break;
		default:
			htitmp = OSNodeCreate( hti, GetReadPos() - 8, "??? Atom", fcc, nSize );
			OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_ERROR, "Unexpected Token!" );
			TRACE3( "%s (%s): Unexpected FCC %s.\n", __FUNCTION__, m_sIFilename.c_str(), FCCToString( fcc ).c_str() );
			if ( nSize > 8 && !ReadSeekFwdDump( nSize - 8, htitmp ) )
				return false;
			break;
		}
	}
	if ( nParentSize > 0 ) {
		hti = OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Chunk Size mismatch!" );
		if ( !Settings.bForceChunkSize && !ReadSeekFwdDump( nParentSize, hti ) )
			return false;
	}
	return true;
}

bool CMOVParser::ReadMdiaChunk( int hti, DWORD nParentSize ) 
{
FOURCC fcc;
DWORD nSize;
int htitmp;

	while ( nParentSize >= 8 ) {
		if ( GetReadTotalBytes() >= GetReadFileSize() )
			return false;
		if ( !ReadSizeType( nSize, fcc, hti ) )
			return false;
		if ( nSize < 8 ) { // size 0 (to end of file) is only allowed on top level, 1 (64-bit size) not for these atoms
			if ( !SkipInvalidAtom( hti, fcc, nSize, nParentSize ) )
				return false;
			break;
		}
		if ( nSize > nParentSize ) {
			OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Token Size greater Chunk Size!" );
			if ( !Settings.bForceChunkSize )
				nSize = nParentSize;
			else 
				nParentSize = nSize;
		}
		nParentSize -= nSize;
		if ( IsIsoBox( fcc ) ) { // ISO 14496-12 boxes, see MOVParserBoxes.cpp
			if ( !ReadIsoBox( hti, fcc, GetReadPos() - 8, 8, nSize - 8 ) )
				return false;
			continue;
		}
		switch ( fcc ) {
		case FCC('mdhd'): 
			if ( !ReadMdhdChunk( hti, nSize - 8 ) ) 
				return false;
			break; 
		case FCC('minf'): 
			htitmp = OSNodeCreate( hti, GetReadPos() - 8, "Media Info", fcc, nSize );
			if ( !ReadMinfChunk( htitmp, nSize - 8 ) ) 
				return false;
			break; 
		case FCC('hdlr'):
			if ( !ReadHdlrChunk( hti, nSize - 8 ) ) 
				return false;
			break; 
		case FCC('udta'): // TODO ParseGeneric...
			htitmp = OSNodeCreate( hti, GetReadPos() - 8, "User Data", fcc, nSize );
			if ( !ReadUdtaChunk( htitmp, nSize - 8 ) ) 
				return false;
			break; 
		case FCC('free'):
		case FCC('skip'):
		case FCC('wide'):
			htitmp = OSNodeCreate( hti, GetReadPos() - 8, "Free Space", fcc, nSize );
			if ( nSize > 8 && !ReadSeekFwdDump( nSize - 8, htitmp ) )
				return false;
			break;
		default:
			htitmp = OSNodeCreate( hti, GetReadPos() - 8, "??? Atom", fcc, nSize );
			OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_ERROR, "Unexpected Token!" );
			TRACE3( "%s (%s): Unexpected FCC %s.\n", __FUNCTION__, m_sIFilename.c_str(), FCCToString( fcc ).c_str() );
			if ( nSize > 8 && !ReadSeekFwdDump( nSize - 8, htitmp ) )
				return false;
			break;
		}
	}
	if ( nParentSize > 0 ) {
		hti = OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Chunk Size mismatch!" );
		if ( !Settings.bForceChunkSize && !ReadSeekFwdDump( nParentSize, hti ) )
			return false;
	}
	return true;
}

bool CMOVParser::ReadMinfChunk( int hti, DWORD nParentSize ) 
{
FOURCC fcc;
DWORD nSize;
int htitmp;

	while ( nParentSize >= 8 ) {
		if ( GetReadTotalBytes() >= GetReadFileSize() )
			return false;
		if ( !ReadSizeType( nSize, fcc, hti ) )
			return false;
		if ( nSize < 8 ) { // size 0 (to end of file) is only allowed on top level, 1 (64-bit size) not for these atoms
			if ( !SkipInvalidAtom( hti, fcc, nSize, nParentSize ) )
				return false;
			break;
		}
		if ( nSize > nParentSize ) {
			OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Token Size greater Chunk Size!" );
			if ( !Settings.bForceChunkSize )
				nSize = nParentSize;
			else 
				nParentSize = nSize;
		}
		nParentSize -= nSize;
		if ( IsIsoBox( fcc ) ) { // ISO 14496-12 boxes, see MOVParserBoxes.cpp
			if ( !ReadIsoBox( hti, fcc, GetReadPos() - 8, 8, nSize - 8 ) )
				return false;
			continue;
		}
		switch ( fcc ) {
		case FCC('stbl'): 
			htitmp = OSNodeCreate( hti, GetReadPos() - 8, "Sample Table", fcc, nSize );
			if ( !ReadStblChunk( htitmp, nSize - 8 ) ) 
				return false;
			break; 
		case FCC('hdlr'): 
			if ( !ReadHdlrChunk( hti, nSize - 8 ) ) 
				return false;
			break; 
		case FCC('vmhd'): 
			if ( !ReadVmhdChunk( hti, nSize - 8 ) ) 
				return false;
			break; 
		case FCC('smhd'): 
			if ( !ReadSmhdChunk( hti, nSize - 8 ) ) 
				return false;
			break; 
		case FCC('dinf'): 
			if ( !ReadDinfChunk( hti, nSize - 8 ) ) 
				return false;
			break; 
		case FCC('gmhd'): 
			htitmp = OSNodeCreate( hti, GetReadPos() - 8, "Base Media Information Header", fcc, nSize );
			if ( !ReadGmhdChunk( htitmp, nSize - 8 ) ) 
				return false;
			break; 
		case FCC('gmin'): // Das ist dokumentiert als Subelement von minf, kommt aber (auch?) als Subelement von gmhd vor
			if ( !ReadGminChunk( hti, nSize - 8 ) ) 
				return false;
			break;
		case FCC('code'): 
			htitmp = OSNodeCreate( hti, GetReadPos() - 8, "??? Atom", fcc, nSize );
			if ( nSize > 8 && !ReadSeekFwdDump( nSize - 8, htitmp ) ) // TODO
				return false;
			break;
		case FCC('nmhd'):
			if ( !ReadIsoBox( hti, fcc, GetReadPos() - 8, 8, nSize - 8 ) )
				return false;
			m_bMP4 = true;
			break;
		case FCC('free'):
		case FCC('skip'):
		case FCC('wide'):
			htitmp = OSNodeCreate( hti, GetReadPos() - 8, "Free Space", fcc, nSize );
			if ( nSize > 8 && !ReadSeekFwdDump( nSize - 8, htitmp ) )
				return false;
			break;
		default:
			htitmp = OSNodeCreate( hti, GetReadPos() - 8, "??? Atom", fcc, nSize );
			OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_ERROR, "Unexpected Token!" );
			TRACE3( "%s (%s): Unexpected FCC %s.\n", __FUNCTION__, m_sIFilename.c_str(), FCCToString( fcc ).c_str() );
			if ( nSize > 8 && !ReadSeekFwdDump( nSize - 8, htitmp ) )
				return false;
			break;
		}
	}
	if ( nParentSize > 0 ) {
		hti = OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Chunk Size mismatch!" );
		if ( !Settings.bForceChunkSize && !ReadSeekFwdDump( nParentSize, hti ) )
			return false;
	}
	return true;
}

bool CMOVParser::ReadStblChunk( int hti, DWORD nParentSize ) 
{
FOURCC fcc;
DWORD nSize;
int htitmp;

	while ( nParentSize >= 8 ) {
		if ( GetReadTotalBytes() >= GetReadFileSize() )
			return false;
		if ( !ReadSizeType( nSize, fcc, hti ) )
			return false;
		if ( nSize < 8 ) { // size 0 (to end of file) is only allowed on top level, 1 (64-bit size) not for these atoms
			if ( !SkipInvalidAtom( hti, fcc, nSize, nParentSize ) )
				return false;
			break;
		}
		if ( nSize > nParentSize ) {
			OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Token Size greater Chunk Size!" );
			if ( !Settings.bForceChunkSize )
				nSize = nParentSize;
			else 
				nParentSize = nSize;
		}
		nParentSize -= nSize;
		if ( IsIsoBox( fcc ) ) { // ISO 14496-12 boxes, see MOVParserBoxes.cpp
			if ( !ReadIsoBox( hti, fcc, GetReadPos() - 8, 8, nSize - 8 ) )
				return false;
			continue;
		}
		switch ( fcc ) {
		// stsd, stts, ctts, cslg, stss, stps, stsc, stsz, stz2, stco, co64, stsh, sdtp, sbgp, sgpd, subs, saiz, saio, senc, uuid:
		// decoded by ReadIsoBox() above
		case FCC('free'):
		case FCC('skip'): 
		case FCC('pnot'): 
		case FCC('wide'): 
			htitmp = OSNodeCreate( hti, GetReadPos() - 8, "Atom", fcc, nSize );
			if ( nSize > 8 && !ReadSeekFwdDump( nSize - 8, htitmp ) )
				return false;
			break;
		default:
			htitmp = OSNodeCreate( hti, GetReadPos() - 8, "??? Atom", fcc, nSize );
			OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_WARNING, "Unexpected Token!" ); // RODO ERROR, wenn sicher, dass ich alle behandle
			TRACE3( "%s (%s): Unexpected FCC %s.\n", __FUNCTION__, m_sIFilename.c_str(), FCCToString( fcc ).c_str() );
			if ( nSize > 8 && !ReadSeekFwdDump( nSize - 8, htitmp ) )
				return false;
			break;
		}
	}
	if ( nParentSize > 0 ) {
		hti = OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Chunk Size mismatch!" );
		if ( !Settings.bForceChunkSize && !ReadSeekFwdDump( nParentSize, hti ) )
			return false;
	}
	return true;
}

// Sample Description 'stsd': decoded by CMOVParser::Box_stsd() in MOVParserBoxes.cpp, the layout for reference:
// http://developer.apple.com/documentation/QuickTime/QTFF/QTFFChap2/chapter_3_section_5.html#//apple_ref/doc/uid/TP40000939-CH204-BBCJEIIA

bool CMOVParser::ReadTkhdChunk( int hti, DWORD nChunkSize )
{ // http://developer.apple.com/documentation/QuickTime/QTFF/QTFFChap2/chapter_3_section_3.html#//apple_ref/doc/uid/TP40000939-CH204-25550
	static constexpr DDEFV ddefv1 = {
		4, DDEFV::VDT_POSTFIX,
		1, "Track Enabled", DDEFV::DESC::VDTV_BITFIELD, // MP4 only this valid
		2, "Track in Movie", DDEFV::DESC::VDTV_BITFIELD,
		4, "Track in Preview", DDEFV::DESC::VDTV_BITFIELD,
		8, "Track in Poster", DDEFV::DESC::VDTV_BITFIELD,
	};
	BYTE nVersion;
	if ( !PeekVersion( nVersion ) )
		return false;
	PeekAtom( FCC('tkhd'), nChunkSize );
	if ( nChunkSize >= 24 ) { // remember the track ID for 'tenc'
		BYTE peek[24];
		if ( !ReadBytes( peek, sizeof( peek ), hti, false ) || !ReadSeek( -(int)sizeof( peek ), false ) )
			return false;
		DWORD nTrackID;
		memcpy( &nTrackID, peek + (nVersion == 1 ? 20 : 12), sizeof( nTrackID ) );
		m_nCurrentTrackID = FlipBytes<DWORD>( &nTrackID );
	}
	if ( nVersion == 0 ) {
		static constexpr DDEF ddef = {
			15, "Track Header", "'tkhd'", 84, 84,
			DDEF::DESC::DT_BYTE, 0, 3, "Version", nullptr, nullptr, // 0 
			DDEF::DESC::DT_TRIPLE, DDEF::DESC::DTL_HEX, 3, "Flags", &ddefv1, nullptr, 
			DDEF::DESC::DT_APPLEDATE1904, 0, 3, "CreationTime", nullptr, nullptr,
			DDEF::DESC::DT_APPLEDATE1904, 0, 3, "ModificationTime", nullptr, nullptr,
			DDEF::DESC::DT_DWORD, 0, 3, "TrackID", nullptr, nullptr, // > 0
			DDEF::DESC::DT_DWORD, 0, 4, "Reserved", nullptr, nullptr, // == 0
			DDEF::DESC::DT_DWORD, 0, 3, "Duration", nullptr, nullptr,
			DDEF::DESC::DT_BYTES, 8, 4, "Reserved", nullptr, nullptr, 
			DDEF::DESC::DT_WORD, 0, 3, "Layer", nullptr, nullptr, 
			DDEF::DESC::DT_WORD, 0, 3, "AlternateGroup", nullptr, nullptr, 
			DDEF::DESC::DT_APPLEFIXEDFLOAT16, 0, 3, "Volume", nullptr, nullptr, 
			DDEF::DESC::DT_WORD, 0, 4, "Reserved", nullptr, nullptr, // == 0
			DDEF::DESC::DT_BYTES, 36, 4, "MatrixStructure", nullptr, nullptr, 
			DDEF::DESC::DT_APPLEFIXEDFLOAT32, 0, 3, "TrackWidth", nullptr, nullptr, 
			DDEF::DESC::DT_APPLEFIXEDFLOAT32, 0, 3, "TrackHeight", nullptr, nullptr, 
		};
		return (Dump( hti, 8, nChunkSize + 8, &ddef ) == nChunkSize);
	} else if ( nVersion == 1 ) {
		static constexpr DDEF ddef = {
			15, "Track Header", "'tkhd'", 96, 96,
			DDEF::DESC::DT_BYTE, 0, 3, "Version", nullptr, nullptr, // 1
			DDEF::DESC::DT_TRIPLE, DDEF::DESC::DTL_HEX, 3, "Flags", &ddefv1, nullptr, 
			DDEF::DESC::DT_APPLEDATE1904_64, 0, 3, "CreationTime", nullptr, nullptr,
			DDEF::DESC::DT_APPLEDATE1904_64, 0, 3, "ModificationTime", nullptr, nullptr,
			DDEF::DESC::DT_DWORD, 0, 3, "TrackID", nullptr, nullptr, // > 0
			DDEF::DESC::DT_DWORD, 0, 4, "Reserved", nullptr, nullptr, // == 0
			DDEF::DESC::DT_QWORD, 0, 3, "Duration", nullptr, nullptr, 
			DDEF::DESC::DT_BYTES, 8, 4, "Reserved", nullptr, nullptr, 
			DDEF::DESC::DT_WORD, 0, 3, "Layer", nullptr, nullptr, 
			DDEF::DESC::DT_WORD, 0, 3, "AlternateGroup", nullptr, nullptr, 
			DDEF::DESC::DT_APPLEFIXEDFLOAT16, 0, 3, "Volume", nullptr, nullptr, 
			DDEF::DESC::DT_WORD, 0, 4, "Reserved", nullptr, nullptr, // == 0
			DDEF::DESC::DT_BYTES, 36, 4, "MatrixStructure", nullptr, nullptr, 
			DDEF::DESC::DT_APPLEFIXEDFLOAT32, 0, 3, "TrackWidth", nullptr, nullptr, 
			DDEF::DESC::DT_APPLEFIXEDFLOAT32, 0, 3, "TrackHeight", nullptr, nullptr, 
		};
		return (Dump( hti, 8, nChunkSize + 8, &ddef ) == nChunkSize);
	} else {
		TRACE3( "%s (%s): Unexpected Version %u.\n", __FUNCTION__, m_sIFilename.c_str(), nVersion );
		return ReadSeekFwdDump( nChunkSize, hti );
	}
}

bool CMOVParser::ReadEdtsChunk( int hti, DWORD nChunkSize )
{ // http://developer.apple.com/documentation/QuickTime/QTFF/QTFFChap2/chapter_3_section_3.html#//apple_ref/doc/uid/TP40000939-CH204-25579
	PeekAtom( FCC('edts'), nChunkSize );
	return ReadIsoBox( hti, FCC('edts'), GetReadPos() - 8, 8, nChunkSize ); // 'elst' version 0 and 1, see Box_elst()
}

bool CMOVParser::ReadMdhdChunk( int hti, DWORD nChunkSize )
{
	PeekAtom( FCC('mdhd'), nChunkSize );
	BYTE nVersion;
	if ( !PeekVersion( nVersion ) )
		return false;
	if ( nVersion == 0 ) {
		static constexpr DDEF ddef = {
			8, "Media Header", "'mdhd'", 24, 24,
			DDEF::DESC::DT_BYTE, 0, 3, "Version", nullptr, nullptr, // 1
			DDEF::DESC::DT_TRIPLE, DDEF::DESC::DTL_HEX, 3, "Flags", nullptr, nullptr,  // == 0
			DDEF::DESC::DT_APPLEDATE1904, 0, 3, "CreationTime", nullptr, nullptr, 
			DDEF::DESC::DT_APPLEDATE1904, 0, 3, "ModificationTime", nullptr, nullptr, 
			DDEF::DESC::DT_DWORD, 0, 3, "Time Scale", nullptr, nullptr, 
			DDEF::DESC::DT_DWORD, 0, 3, "Duration", nullptr, nullptr, 
			DDEF::DESC::DT_WORD, 0, 3, "Language", &ddefvLanguage, nullptr, 
			DDEF::DESC::DT_WORD, 0, 3, "Quality", nullptr, nullptr, 
		};
		return (Dump( hti, 8, nChunkSize + 8, &ddef ) == nChunkSize);
	} else if ( nVersion == 1 ) {
		static constexpr DDEF ddef = {
			8, "Media Header", "'mdhd'", 36, 36,
			DDEF::DESC::DT_BYTE, 0, 3, "Version", nullptr, nullptr, // 1
			DDEF::DESC::DT_TRIPLE, DDEF::DESC::DTL_HEX, 3, "Flags", nullptr, nullptr,  // == 0
			DDEF::DESC::DT_APPLEDATE1904_64, 0, 3, "CreationTime", nullptr, nullptr, 
			DDEF::DESC::DT_APPLEDATE1904_64, 0, 3, "ModificationTime", nullptr, nullptr,
			DDEF::DESC::DT_DWORD, 0, 3, "TimeScale", nullptr, nullptr, 
			DDEF::DESC::DT_QWORD, 0, 3, "Duration", nullptr, nullptr, 
			DDEF::DESC::DT_WORD, 0, 3, "Language", &ddefvLanguage, nullptr, 
			DDEF::DESC::DT_WORD, 0, 3, "Quality", nullptr, nullptr, 
		};
		return (Dump( hti, 8, nChunkSize + 8, &ddef ) == nChunkSize);
	} else {
		TRACE3( "%s (%s): Unexpected Version %u.\n", __FUNCTION__, m_sIFilename.c_str(), nVersion );
		return ReadSeekFwdDump( nChunkSize, hti );
	}
}

bool CMOVParser::ReadVmhdChunk( int hti, DWORD nChunkSize )
{ // http://developer.apple.com/documentation/QuickTime/QTFF/QTFFChap2/chapter_3_section_4.html#//apple_ref/doc/uid/TP40000939-CH204-25626
	static constexpr DDEFV ddefv1 = {
		1, DDEFV::VDT_POSTFIX,
		0x000001, "No Lean Ahead (Quicktime 1.0 incompatible)", DDEFV::DESC::VDTV_BITFIELD,
	};
	static constexpr DDEFV ddefv2 = {
		9, DDEFV::VDT_INFIX,
		0x0000, "Copy", DDEFV::DESC::VDTV_VALUE,
		0x0040, "Dither Copy", DDEFV::DESC::VDTV_VALUE,
		0x0020, "Blend (Opcolor)", DDEFV::DESC::VDTV_VALUE,
		0x0024, "Transparent (Opcolor)", DDEFV::DESC::VDTV_VALUE,
		0x0100, "Straight Alpha", DDEFV::DESC::VDTV_VALUE,
		0x0101, "Premul White Alpha", DDEFV::DESC::VDTV_VALUE,
		0x0102, "Premul Black Alpha", DDEFV::DESC::VDTV_VALUE,
		0x0104, "Straight Alpha Blend (Opcolor)", DDEFV::DESC::VDTV_VALUE,
		0x0103, "Composition (Dither Copy)", DDEFV::DESC::VDTV_VALUE,
	};
	static constexpr DDEF ddef = {
		6, "Video Media Information Header", "'vmhd'", 12, 12,
		DDEF::DESC::DT_BYTE, 0, 3, "Version", nullptr, nullptr, 
		DDEF::DESC::DT_TRIPLE, DDEF::DESC::DTL_HEX, 3, "Flags", &ddefv1, nullptr,
		DDEF::DESC::DT_WORD, DDEF::DESC::DTL_HEX, 3, "GraphicsMode", &ddefv2, nullptr, 
		DDEF::DESC::DT_WORD, DDEF::DESC::DTL_HEX, 3, "OpcolorRed", nullptr, nullptr, 
		DDEF::DESC::DT_WORD, DDEF::DESC::DTL_HEX, 3, "OpcolorGreen", nullptr, nullptr, 
		DDEF::DESC::DT_WORD, DDEF::DESC::DTL_HEX, 3, "OpcolorBlue", nullptr, nullptr, 
	};
	return (Dump( hti, 8, nChunkSize + 8, &ddef ) == nChunkSize);
}

bool CMOVParser::ReadSmhdChunk( int hti, DWORD nChunkSize )
{ // http://developer.apple.com/documentation/QuickTime/QTFF/QTFFChap2/chapter_3_section_4.html#//apple_ref/doc/uid/TP40000939-CH204-25626
	static constexpr DDEF ddef = {
		4, "Sound Media Information Header", "'smhd'", 8, 8,
		DDEF::DESC::DT_BYTE, 0, 3, "Version", nullptr, nullptr, 
		DDEF::DESC::DT_TRIPLE, DDEF::DESC::DTL_HEX, 3, "Flags", nullptr, nullptr, // == 0
 		DDEF::DESC::DT_APPLEFIXEDFLOAT16, 0, 3, "Balance", nullptr, nullptr, 
		DDEF::DESC::DT_WORD, DDEF::DESC::DTL_HEX, 3, "Reserved", nullptr, nullptr, // == 0
	};
	return (Dump( hti, 8, nChunkSize + 8, &ddef ) == nChunkSize);
}


bool CMOVParser::ReadGmhdChunk( int hti, DWORD nParentSize ) 
{ // http://developer.apple.com/documentation/QuickTime/QTFF/QTFFChap2/chapter_3_section_4.html#//apple_ref/doc/uid/TP40000939-CH204-25663
FOURCC fcc;
DWORD nSize;

while ( nParentSize >= 8 ) {
		if ( GetReadTotalBytes() >= GetReadFileSize() )
			return false;
		if ( !ReadSizeType( nSize, fcc, hti ) )
			return false;
		if ( nSize < 8 ) { // size 0 (to end of file) is only allowed on top level, 1 (64-bit size) not for these atoms
			if ( !SkipInvalidAtom( hti, fcc, nSize, nParentSize ) )
				return false;
			break;
		}
		if ( nSize > nParentSize ) {
			OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Token Size greater Chunk Size!" );
			if ( !Settings.bForceChunkSize )
				nSize = nParentSize;
			else 
				nParentSize = nSize;
		}
		nParentSize -= nSize;
		if ( IsIsoBox( fcc ) ) { // ISO 14496-12 boxes, see MOVParserBoxes.cpp
			if ( !ReadIsoBox( hti, fcc, GetReadPos() - 8, 8, nSize - 8 ) )
				return false;
			continue;
		}
		switch ( fcc ) {
		case FCC('gmin'): // TODO ParseGeneric...
			if ( !ReadGminChunk( hti, nSize - 8 ) ) 
				return false;
			break; 
		case FCC('tmcd'): // timecode media information ('tcmi')
		case FCC('text'): // text media information (matrix)
		case FCC('gpmd'): // GoPro metadata media information
			if ( !ReadIsoBox( hti, fcc, GetReadPos() - 8, 8, nSize - 8 ) )
				return false;
			break;
		default:
			int htitmp = OSNodeCreate(hti, GetReadPos() - 8, "??? Atom", fcc, nSize);
			OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_ERROR, "Unexpected Token!" );
			TRACE3( "%s (%s): Unexpected FCC %s.\n", __FUNCTION__, m_sIFilename.c_str(), FCCToString( fcc ).c_str() );
			if ( nSize > 8 && !ReadSeekFwdDump( nSize - 8, htitmp ) )
				return false;
			break;
		}
	}
	if ( nParentSize > 0 ) {
		hti = OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Chunk Size mismatch!" );
		if ( !Settings.bForceChunkSize && !ReadSeekFwdDump( nParentSize, hti ) )
			return false;
	}
	return true;
}

bool CMOVParser::ReadMetaChunk(int hti, DWORD nParentSize)
{ // http://developer.apple.com/documentation/QuickTime/QTFF/QTFFChap2/chapter_3_section_4.html#//apple_ref/doc/uid/TP40000939-CH204-25663
	FOURCC fcc;
	DWORD nSize;
	int htitmp;
	
	// ISO 14496-12 'meta' is a full box (version/flags before the children), the QuickTime 'meta' atom
	// is a plain container whose first child ('hdlr') starts right away.
	bool bFullBox = true;
	BYTE peek[8];
	if (nParentSize >= 8) {
		if (!ReadBytes(peek, sizeof(peek), hti, false) || !ReadSeek(-(int)sizeof(peek), false))
			return false;
		bFullBox = !(peek[4] == 'h' && peek[5] == 'd' && peek[6] == 'l' && peek[7] == 'r');
	}
	hti = OSNodeCreate(hti, GetReadPos() - 8, bFullBox ? "Meta" : "Meta (QuickTime)", FCC('meta'), nParentSize + 8);
	if (bFullBox && nParentSize >= 4) {
		static constexpr DDEF ddef = {
			2, nullptr, nullptr, 4, 0,
			DDEF::DESC::DT_BYTE, 0, 3, "Version (0)", nullptr, nullptr,
			DDEF::DESC::DT_TRIPLE, DDEF::DESC::DTL_HEX, 3, "Flags (0)", nullptr, nullptr,
		};
		if (Dump(hti, 8, 4 + 8, &ddef) != 4)
			return false;
		nParentSize -= 4;
	}
	const int htiMeta = hti;
	m_vMetaKeys.clear(); // 'keys' belong to this meta box
	HeifBegin();
	while (nParentSize >= 8) {
		if (GetReadTotalBytes() >= GetReadFileSize())
			return false;
		if (!ReadSizeType(nSize, fcc, hti))
			return false;
		if ( nSize < 8 ) { // size 0 (to end of file) is only allowed on top level, 1 (64-bit size) not for these atoms
			if ( !SkipInvalidAtom( hti, fcc, nSize, nParentSize ) )
				return false;
			break;
		}
		if (nSize > nParentSize) {
			OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_ERROR, "Token Size greater Chunk Size!");
			if (!Settings.bForceChunkSize)
				nSize = nParentSize;
			else
				nParentSize = nSize;
		}
		nParentSize -= nSize;
		if ( IsIsoBox( fcc ) ) { // ISO 14496-12 boxes, see MOVParserBoxes.cpp
			if ( !ReadIsoBox( hti, fcc, GetReadPos() - 8, 8, nSize - 8 ) )
				return false;
			continue;
		}
		switch (fcc) {
		case FCC('hdlr'):
			if ( nSize >= 20 ) {
				BYTE h[12];
				if ( !ReadBytes( h, sizeof( h ), hti, false ) || !ReadSeek( -(int)sizeof( h ), false ) )
					return false;
				memcpy( &m_Heif.fccHandler, h + 8, sizeof( FOURCC ) );
			}
			if (!ReadMetaHdlrChunk(hti, nSize - 8))
				return false;
			break;
		case FCC('ilst'):
			if (!ReadMetaIlstChunk(hti, nSize - 8))
				return false;
			break;
		case FCC('dinf'): { // HEIF: data references of the items
			const size_t nTrack = m_nCurTrack; // not the track's data references
			m_nCurTrack = (size_t)-1;
			const bool bDinf = ReadDinfChunk( hti, nSize - 8 );
			m_nCurTrack = nTrack;
			if ( !bDinf )
				return false;
			break; }
		case FCC('free'): // TODO
			htitmp = OSNodeCreate(hti, GetReadPos() - 8, "Free Atom", fcc, nSize);
			if (nSize > 8 && !ReadSeekFwdDump(nSize - 8, htitmp)) // TODO
				return false;
			break;
		default:
			htitmp = OSNodeCreate(hti, GetReadPos() - 8, "??? Atom", fcc, nSize);
			OSNodeCreateAlert(htitmp, CIOService::EPRIORITY::EP_ERROR, "Unexpected Token!");
			TRACE3("%s (%s): Unexpected FCC %s.\n", __FUNCTION__, m_sIFilename.c_str(), FCCToString(fcc).c_str());
			if (nSize > 8 && !ReadSeekFwdDump(nSize - 8, htitmp))
				return false;
			break;
		}
	}
	if (nParentSize > 0) {
		hti = OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_ERROR, "Chunk Size mismatch!");
		if (!Settings.bForceChunkSize && !ReadSeekFwdDump(nParentSize, hti))
			return false;
	}
	HeifFinish( htiMeta );
	return true;
}
bool CMOVParser::ReadMetaHdlrChunk(int hti, DWORD nChunkSize)
{
	static constexpr DDEF ddef = {
		8, "Meta Handler", "'hdlr'", 25, 0,
		DDEF::DESC::DT_BYTE, 0, 3, "Version (0)", nullptr, nullptr,
		DDEF::DESC::DT_TRIPLE, DDEF::DESC::DTL_HEX, 3, "Flags (0)", nullptr, nullptr,
		DDEF::DESC::DT_FCC, 0, 3, "Predefined/QT type (0)", nullptr, nullptr,
		DDEF::DESC::DT_FCC, 0, 3, "Type", nullptr, nullptr, // 'mdta' 
		DDEF::DESC::DT_FCC, DDEF::DESC::DTL_HEX, 3, "Reserved1/QT manufacturer (0)", nullptr, nullptr,
		DDEF::DESC::DT_FCC, DDEF::DESC::DTL_HEX, 3, "Reserved2 (0)", nullptr, nullptr,
		DDEF::DESC::DT_FCC, DDEF::DESC::DTL_HEX, 3, "Reserved3 (0)", nullptr, nullptr,
		DDEF::DESC::DT_UTF8STRING_LENGTHINBYTES, 0, 3, "Name", nullptr, nullptr,
	};
	static constexpr DDEF ddefNoName = { // the name (at least its terminating zero) is missing in some writers
		7, "Meta Handler", "'hdlr'", 24, 24,
		DDEF::DESC::DT_BYTE, 0, 3, "Version (0)", nullptr, nullptr,
		DDEF::DESC::DT_TRIPLE, DDEF::DESC::DTL_HEX, 3, "Flags (0)", nullptr, nullptr,
		DDEF::DESC::DT_FCC, 0, 3, "Predefined/QT type (0)", nullptr, nullptr,
		DDEF::DESC::DT_FCC, 0, 3, "Type", nullptr, nullptr,
		DDEF::DESC::DT_FCC, DDEF::DESC::DTL_HEX, 3, "Reserved1/QT manufacturer (0)", nullptr, nullptr,
		DDEF::DESC::DT_FCC, DDEF::DESC::DTL_HEX, 3, "Reserved2 (0)", nullptr, nullptr,
		DDEF::DESC::DT_FCC, DDEF::DESC::DTL_HEX, 3, "Reserved3 (0)", nullptr, nullptr,
	};
	return (Dump(hti, 8, nChunkSize + 8, nChunkSize == 24 ? &ddefNoName : &ddef) == nChunkSize);
}
bool CMOVParser::ReadMetaIlstChunk(int hti, DWORD nParentSize)
{
	FOURCC fcc;
	DWORD nSize;

	while (nParentSize >= 8) {
		if (GetReadTotalBytes() >= GetReadFileSize())
			return false;
		if (!ReadSizeType(nSize, fcc, hti))
			return false;
		if ( nSize < 8 ) { // size 0 (to end of file) is only allowed on top level, 1 (64-bit size) not for these atoms
			if ( !SkipInvalidAtom( hti, fcc, nSize, nParentSize ) )
				return false;
			break;
		}
		if (nSize > nParentSize) {
			OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_ERROR, "Token Size greater Chunk Size!");
			if (!Settings.bForceChunkSize)
				nSize = nParentSize;
			else
				nParentSize = nSize;
		}
		nParentSize -= nSize;
		// Item atom (iTunes: e.g. '©nam', QuickTime 'mdta': 1-based index into 'keys') with 'data' (and
		// for freeform '----' items 'mean' and 'name') child atoms, see MOVParserBoxes.cpp
		int htitmp = OSNodeCreate(hti, GetReadPos() - 8, IlstItemName(fcc), FccText(fcc), nSize);
		if (!ReadIlstItem(htitmp, fcc, nSize - 8))
			return false;
	}
	if (nParentSize > 0) {
		hti = OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_ERROR, "Chunk Size mismatch!");
		if (!Settings.bForceChunkSize && !ReadSeekFwdDump(nParentSize, hti))
			return false;
	}
	return true;
}

bool CMOVParser::ReadGminChunk( int hti, DWORD nChunkSize )
{ // http://developer.apple.com/documentation/QuickTime/QTFF/QTFFChap2/chapter_3_section_4.html#//apple_ref/doc/uid/TP40000939-CH204-25663 
	static constexpr DDEFV ddefv2 = {
		9, DDEFV::VDT_INFIX,
		0x0000, "Copy", DDEFV::DESC::VDTV_VALUE,
		0x0040, "Dither Copy", DDEFV::DESC::VDTV_VALUE,
		0x0020, "Blend (Opcolor)", DDEFV::DESC::VDTV_VALUE,
		0x0024, "Transparent (Opcolor)", DDEFV::DESC::VDTV_VALUE,
		0x0100, "Straight Alpha", DDEFV::DESC::VDTV_VALUE,
		0x0101, "Premul White Alpha", DDEFV::DESC::VDTV_VALUE,
		0x0102, "Premul Black Alpha", DDEFV::DESC::VDTV_VALUE,
		0x0104, "Straight Alpha Blend (Opcolor)", DDEFV::DESC::VDTV_VALUE,
		0x0103, "Composition (Dither Copy)", DDEFV::DESC::VDTV_VALUE,
	};
	static constexpr DDEF ddef = {
		8, "Base Media Info", "'gmin'", 16, 16,
		DDEF::DESC::DT_BYTE, 0, 3, "Version", nullptr, nullptr, 
		DDEF::DESC::DT_TRIPLE, DDEF::DESC::DTL_HEX, 3, "Flags", nullptr, nullptr, // == 0
 		DDEF::DESC::DT_WORD, 0, 3, "Graphics mode", &ddefv2, nullptr, 
 		DDEF::DESC::DT_WORD, 0, 3, "OpcolorRed", nullptr, nullptr, 
 		DDEF::DESC::DT_WORD, 0, 3, "OpcolorGreen", nullptr, nullptr, 
 		DDEF::DESC::DT_WORD, 0, 3, "OpcolorBlue", nullptr, nullptr, 
 		DDEF::DESC::DT_APPLEFIXEDFLOAT16, 0, 3, "Balance", nullptr, nullptr, 
		DDEF::DESC::DT_WORD, DDEF::DESC::DTL_HEX, 3, "Reserved", nullptr, nullptr, // == 0
	};
	return (Dump( hti, 8, nChunkSize + 8, &ddef ) == nChunkSize);
}

bool CMOVParser::ReadDinfChunk( int hti, DWORD nChunkSize )
{ // http://developer.apple.com/documentation/QuickTime/QTFF/QTFFChap2/chapter_3_section_4.html#//apple_ref/doc/uid/TP40000939-CH204-25626
	static constexpr DDEFV ddefv1 = {
		1, DDEFV::VDT_POSTFIX,
		0x000001, "Self Reference", DDEFV::DESC::VDTV_BITFIELD,
	};
	static constexpr DDEF ddef = {
		11, "Data Information", "'dinf'", 16, 0,
		DDEF::DESC::DT_DWORD, 0, 3, "Size", nullptr, nullptr, 
		DDEF::DESC::DT_FCC, 0, 3, "Type", nullptr, nullptr, // 'dref' 
		DDEF::DESC::DT_BYTE, 0, 3, "Version", nullptr, nullptr, 
		DDEF::DESC::DT_TRIPLE, DDEF::DESC::DTL_HEX, 3, "Flags", nullptr, nullptr, // == 0
 		DDEF::DESC::DT_DWORD, 0, 3, "NumberOfEntries", nullptr, nullptr, 
 		DDEF::DESC::DT_NODELOOP, -1, 3, "DataReferences", nullptr, nullptr, 
		DDEF::DESC::DT_DWORD, 0, 3, "Size", nullptr, nullptr, 
		DDEF::DESC::DT_FCC, 0, 3, "Type", nullptr, nullptr, // 'ali', 'rsrc', 'url ' 
		DDEF::DESC::DT_BYTE, 0, 3, "Version", nullptr, nullptr, 
		DDEF::DESC::DT_TRIPLE, DDEF::DESC::DTL_HEX, 3, "Flags", &ddefv1, nullptr, 
		DDEF::DESC::DT_BYTES_ADJUSTSIZE, -4, 3, "Data", nullptr, nullptr, 
	};
	PeekAtom( FCC('dinf'), nChunkSize );
	return (Dump( hti, 8, nChunkSize + 8, &ddef ) == nChunkSize);
}


bool CMOVParser::ReadIodsChunk( int hti, DWORD nChunkSize )
{ 
	hti = OSNodeCreate( hti, GetReadPos() - 8, "MP4 Initial Object Descriptor", FCC('iods'), nChunkSize );
	BYTE b;
	TRIPLE flags;
	WORD w;
	DWORD d;
	DWORD nRemain = nChunkSize; // bytes of the atom not yet consumed, the descriptor lengths are not trusted
	int len = 0;
	if ( nRemain < 5 )
		goto trunc;
	nRemain -= 5;
	if ( !ReadBytes( &b, 1, hti ) )
		return false;
	OSNodeCreateValue( hti, "Version: " + ToString( b ) ); // == 0x00
	if ( b != 0x00 )
		OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_WARNING, "Version should be 0" );
	if ( !ReadBytes( &flags, 3, hti ) )
		return false;
	OSNodeCreateValue( hti, "Flags: 0x" + ToHexString( flags[0] ) + ToHexString( flags[1] ) + ToHexString( flags[2] ) ); // == 0x000000
	if ( !ReadBytes( &b, 1, hti ) )
		return false;
	OSNodeCreateValue( hti, "IOD Type: 0x" + ToHexString( b ) ); // == 0x10
	if ( b != 0x10 )
		OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_WARNING, "IOD Type should be 0x10" );
r1:	if ( nRemain < 1 )
		goto trunc;
	--nRemain;
	if ( !ReadBytes( &b, 1, hti ) )
		return false;
	if ( b >= 0x80 ) {
		if ( b == 0x80 )
			OSNodeCreateValue( hti, "extended descriptor type: 0x" + ToHexString( b ) + " (Start)" ); 
		else if ( b == 0xfe )
			OSNodeCreateValue( hti, "extended descriptor type: 0x" + ToHexString( b ) + " (End)" ); 
		else
			OSNodeCreateValue( hti, "extended descriptor type: 0x" + ToHexString( b ) + " (Unknown)" ); 
		goto r1; // max 3 mal
	}
	len = b;
	OSNodeCreateValue( hti, "DescriptorTypeLength: " + ToString( len ) );
	if ( len < 7 )
		OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_WARNING, "DescriptorTypeLength should be >= 7" );
	if ( nRemain < 7 )
		goto trunc;
	nRemain -= 7;
	if ( !ReadBytes( &w, 2, hti ) )
		return false;
	OSNodeCreateValue( hti, "OD ID: " + ToString( FlipBytes( &w ) ) );
	if ( !ReadBytes( &b, 1, hti ) )
		return false;
	OSNodeCreateValue( hti, "ODProfileLevel: " + ToString( b ) );
	if ( !ReadBytes( &b, 1, hti ) )
		return false;
	OSNodeCreateValue( hti, "SceneProfileLevel: " + ToString( b ) );
	if ( !ReadBytes( &b, 1, hti ) )
		return false;
	OSNodeCreateValue( hti, "AudioProfileLevel: " + ToString( b ) );
	if ( !ReadBytes( &b, 1, hti ) )
		return false;
	OSNodeCreateValue( hti, "VideoProfileLevel: " + ToString( b ) );
	if ( !ReadBytes( &b, 1, hti ) )
		return false;
	OSNodeCreateValue( hti, "GraphicsProfileLevel: " + ToString( b ) );
	len -= 7;
	while ( len >= 2 ) {
		if ( nRemain < 2 )
			goto trunc;
		--nRemain;
		if ( !ReadBytes( &b, 1, hti ) )
			return false;
		len--;
		OSNodeCreateValue( hti, "ES ID IncludedDescriptorTypeTag: 0x" + ToHexString( b ) ); // == 0x0e
		if ( b != 0x0e )
			OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_WARNING, "ES ID IncludedDescriptorTypeTag should be 0x0e" );
r2:		if ( nRemain < 1 )
			goto trunc;
		--nRemain;
		if ( !ReadBytes( &b, 1, hti ) )
			return false;
		len--;
		if ( b >= 0x80 ) {
			if ( b == 0x80 )
				OSNodeCreateValue( hti, "extended descriptor type: 0x" + ToHexString( b ) + " (Start)" ); 
			else if ( b == 0xfe )
				OSNodeCreateValue( hti, "extended descriptor type: 0x" + ToHexString( b ) + " (End)" ); 
			else
				OSNodeCreateValue( hti, "extended descriptor type: 0x" + ToHexString( b ) + " (Unknown)" ); 
			goto r2; // max 3 mal
		}
		BYTE len2 = b;
		OSNodeCreateValue( hti, "DescriptorTypeLength: " + ToString( len2 ) );
		if ( len2 > nRemain )
			goto trunc;
		nRemain -= len2;
		if ( len2 == 4 ) {
			if ( !ReadBytes( &d, 4, hti ) )
				return false;
			len -= 4;
			OSNodeCreateValue( hti, "TrackID: 0x" + ToHexString( FlipBytes( &d ) ) );
		} else {
			int htitmp = OSNodeCreateValue( hti, "TrackID: " );
			if ( !ReadSeekFwdDump( len2, htitmp ) )
				return false;
			len -= len2;
		}
	}
	if ( len != 0 )
		OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_WARNING, "Descriptor Length mismatch (" + ToString( len ) + " Bytes left)" );
	goto skip;
trunc:
	OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Descriptor exceeds Atom Size!" );
skip:
	if ( nRemain > 0 && !ReadSeekFwdDump( nRemain, hti ) ) // rest of the atom
		return false;
	return true;
}

bool CMOVParser::ReadHdlrChunk( int hti, DWORD nChunkSize )
{ // http://developer.apple.com/documentation/QuickTime/QTFF/QTFFChap2/chapter_3_section_4.html#//apple_ref/doc/uid/TP40000939-CH204-25621
	static constexpr DDEFV ddefv1 = {
		2, DDEFV::VDT_INFIX,
		FCC('mhlr'), "Media Handler", DDEFV::DESC::VDTV_VALUE,
		FCC('dhlr'), "Data Handler", DDEFV::DESC::VDTV_VALUE,
	};
	static constexpr DDEFV ddefv2 = {
		11, DDEFV::VDT_INFIX,
		FCC('vide'), "Video", DDEFV::DESC::VDTV_VALUE,
		FCC('soun'), "Audio", DDEFV::DESC::VDTV_VALUE,
		FCC('alis'), "Alias", DDEFV::DESC::VDTV_VALUE,
		FCC('odsm'), "Object Descriptor", DDEFV::DESC::VDTV_VALUE,
		FCC('crsm'), "Clock Reference", DDEFV::DESC::VDTV_VALUE,
		FCC('sdsm'), "Scene Description", DDEFV::DESC::VDTV_VALUE,
		FCC('m7sm'), "MPEG-7 Stream", DDEFV::DESC::VDTV_VALUE,
		FCC('ocsm'), "Object Content Info", DDEFV::DESC::VDTV_VALUE,
		FCC('ipsm'), "IPMP", DDEFV::DESC::VDTV_VALUE,
		FCC('mjsm'), "MPEG-J", DDEFV::DESC::VDTV_VALUE,
		FCC('tmcd'), "Timecode Media Handler", DDEFV::DESC::VDTV_VALUE,
  	};
	// remember the media handler ('vide', 'soun', ...) for the sample descriptions of this track,
	// QuickTime data handlers ('dhlr', in 'minf') don't count
	PeekAtom( FCC('hdlr'), nChunkSize );
	if ( nChunkSize >= 12 ) {
		BYTE peek[12];
		if ( !ReadBytes( peek, sizeof( peek ), hti, false ) || !ReadSeek( -(int)sizeof( peek ), false ) )
			return false;
		FOURCC fccType, fccSubtype;
		memcpy( &fccType, peek + 4, sizeof( fccType ) );
		memcpy( &fccSubtype, peek + 8, sizeof( fccSubtype ) );
		if ( fccType != FCC('dhlr') )
			m_fccHandler = fccSubtype;
	}
	if ( m_bMP4 ) {
		static constexpr DDEF ddef = {
			8, "Handler Reference", "'hdlr'", 25, 0,
			DDEF::DESC::DT_BYTE, 0, 3, "Version", nullptr, nullptr, 
			DDEF::DESC::DT_TRIPLE, DDEF::DESC::DTL_HEX, 3, "Flags", nullptr, nullptr,  // == 0
			DDEF::DESC::DT_FCC, 0, 3, "ComponentType", &ddefv1, nullptr, 
			DDEF::DESC::DT_FCC, 0, 3, "ComponentSubtype", &ddefv2, nullptr, 
			DDEF::DESC::DT_FCC, 0, 3, "ComponentManufacturer", nullptr, nullptr, // == 0, FCC('appl')
			DDEF::DESC::DT_DWORD, DDEF::DESC::DTL_HEX, 3, "ComponentFlags", nullptr, nullptr, // == 0
			DDEF::DESC::DT_DWORD, DDEF::DESC::DTL_HEX, 3, "ComponentFlagsMask", nullptr, nullptr, // == 0
			DDEF::DESC::DT_MBCSSTRING, 0, 3, "ComponentName", nullptr, nullptr, 
		};
		return (Dump( hti, 8, nChunkSize + 8, &ddef ) == nChunkSize);
	} else {
		static constexpr DDEF ddef = {
			9, "Handler Reference", "'hdlr'", 25, 0,
			DDEF::DESC::DT_BYTE, 0, 3, "Version", nullptr, nullptr, 
			DDEF::DESC::DT_TRIPLE, DDEF::DESC::DTL_HEX, 3, "Flags", nullptr, nullptr,  // == 0
			DDEF::DESC::DT_FCC, 0, 3, "ComponentType", &ddefv1, nullptr, 
			DDEF::DESC::DT_FCC, 0, 3, "ComponentSubtype", &ddefv2, nullptr, 
			DDEF::DESC::DT_FCC, 0, 3, "ComponentManufacturer", nullptr, nullptr, // == 0, FCC('appl')
			DDEF::DESC::DT_DWORD, DDEF::DESC::DTL_HEX, 3, "ComponentFlags", nullptr, nullptr, // == 0
			DDEF::DESC::DT_DWORD, DDEF::DESC::DTL_HEX, 3, "ComponentFlagsMask", nullptr, nullptr, // == 0
			DDEF::DESC::DT_BYTE, 0, 4, "ComponentNameLength", nullptr, nullptr, 
			DDEF::DESC::DT_MBCSSTRING, -1, 3, "ComponentName", nullptr, nullptr, 
		};
		return (Dump( hti, 8, nChunkSize + 8, &ddef ) == nChunkSize);
	}
}

bool CMOVParser::ReadUdtaChunk( int hti, DWORD nParentSize ) 
{
FOURCC fcc;
DWORD nSize;
int htitmp;

	while ( nParentSize >= 8 ) {
		if ( GetReadTotalBytes() >= GetReadFileSize() )
			return false;
		if ( !ReadSizeType( nSize, fcc, hti ) )
			return false;
		if ( nSize < 8 ) { // size 0 (to end of file) is only allowed on top level, 1 (64-bit size) not for these atoms
			if ( !SkipInvalidAtom( hti, fcc, nSize, nParentSize ) )
				return false;
			break;
		}
		if ( nSize > nParentSize ) {
			OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Token Size greater Chunk Size!" );
			if ( !Settings.bForceChunkSize )
				nSize = nParentSize;
			else 
				nParentSize = nSize;
		}
		nParentSize -= nSize;
		if ( IsUdtaIsoBox( fcc ) ) { // ISO 14496-12 / 3GPP / Nero user data boxes, see MOVParserBoxes.cpp
			if ( !ReadIsoBox( hti, fcc, GetReadPos() - 8, 8, nSize - 8 ) )
				return false;
			continue;
		}
		if ( (fcc & 0x000000ff) == 0xa9 ) {
			static constexpr DDEF ddef = {
				4, nullptr, nullptr, 4, 0,
				DDEF::DESC::DT_LOOP, 0, 3, "Texts", nullptr, nullptr, // Anzahl der Loops implizit, funktioniert das?
				DDEF::DESC::DT_WORD, 0, 3, "Length", nullptr, nullptr, 
				DDEF::DESC::DT_WORD, 0, 3, "Language", &ddefvLanguage, nullptr,
				DDEF::DESC::DT_MBCSSTRING, -2, 3, "Text", nullptr, nullptr, 
			};
			htitmp = OSNodeCreate( hti, GetReadPos() - 8, "Text International", FccText( fcc ), nSize );
			if ( Dump( htitmp, 8, nSize, &ddef ) != nSize - 8 )
				return false;
		} else switch ( fcc ) {
		case FCC('WLOC'): {
			static constexpr DDEF ddef = {
				2, "Window Location", "'WLOC'", 4, 4,
				DDEF::DESC::DT_WORD, 0, 3, "PosX", nullptr, nullptr, 
				DDEF::DESC::DT_WORD, 0, 3, "PosY", nullptr, nullptr,
			};
			if ( Dump( hti, 8, nSize, &ddef ) != nSize - 8 )
				return false;
			break; }
		case FCC('LOOP'): {
			static constexpr DDEFV ddefv = {
				2, DDEFV::VDT_INFIX,
				0, "Normal Looping", DDEFV::DESC::VDTV_VALUE,
				1, "Palindromic Looping (forward and backward)", DDEFV::DESC::VDTV_VALUE,
			};
			static constexpr DDEF ddef = {
				1, "Loop", "'LOOP'", 4, 4, 
				DDEF::DESC::DT_DWORD, 0, 3, "Indicator", &ddefv, nullptr,
			};
			if ( Dump( hti, 8, nSize, &ddef ) != nSize - 8 )
				return false;
			break; }
		case FCC('SelO'): {
			static constexpr DDEFV ddefv = {
				2, DDEFV::VDT_INFIX,
				0, "play the whole Movie", DDEFV::DESC::VDTV_VALUE,
				1, "play only the Selection", DDEFV::DESC::VDTV_VALUE,
			};
			static constexpr DDEF ddef = {
				1, "Selection Only", "'SelO'", 1, 1, 
				DDEF::DESC::DT_BYTE, 0, 3, "Indicator", &ddefv, nullptr,
			};
			if ( Dump( hti, 8, nSize, &ddef ) != nSize - 8 )
				return false;
			break; }
		case FCC('AllF'): {
			static constexpr DDEFV ddefv = {
				2, DDEFV::VDT_INFIX,
				0, "Frames may be dropped", DDEFV::DESC::VDTV_VALUE,
				1, "play all Frames, regardless of timing", DDEFV::DESC::VDTV_VALUE,
			};
			static constexpr DDEF ddef = {
				1, "All Frames", "'AllF'", 1, 1, 
				DDEF::DESC::DT_BYTE, 0, 3, "Indicator", &ddefv, nullptr,
			};
			if ( Dump( hti, 8, nSize, &ddef ) != nSize - 8 )
				return false;
			break; }
		case FCC('meta'): 
			if (!ReadMetaChunk(hti, nSize - 8))
				return false;
			break;
		case FCC('Xtra'): // Microsoft mp4 Tags
			htitmp = OSNodeCreate(hti, GetReadPos() - 8, "MP4 Microsoft Extra Tag Data", fcc, (DWORD)nSize);
			if (nSize > 8 && !ReadSeekFwdDump((DWORD)nSize - 8, htitmp))
				return false;
			break; 
		case FCC('name'):
		case FCC('hnti'):
		case FCC('hinf'):
			// weiters kommt vor: 'ndrm', 'VERS' + 4 Bytes, ...
		default:
			htitmp = OSNodeCreate( hti, GetReadPos() - 8, "Atom", fcc, nSize );
			if ( nSize > 8 && !ReadSeekFwdDump( nSize - 8, htitmp ) )
				return false;
			break;
		}
	}
	if ( nParentSize == 4 ) { // The Udta Chunk has an optional 4 bytes with 0 
		if ( !ReadSeekFwdDump( nParentSize, hti ) )
			return false;
		nParentSize -= 4;
	}
	if ( nParentSize > 0 ) {
		hti = OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Chunk Size mismatch!" );
		if ( !Settings.bForceChunkSize && !ReadSeekFwdDump( nParentSize, hti ) )
			return false;
	}
	return true;
}



/*static*/ bool CMOVParser::Probe( BYTE buffer[12] )
{
	FOURCC* pfcc = reinterpret_cast<DWORD*>( buffer ); 
	return ( pfcc[1] == FCC('ftyp') || pfcc[1] == FCC('mdat') || pfcc[1] == FCC('wide') || pfcc[1] == FCC('moov') || pfcc[1] == FCC('pnot') /*preview node, could by anything MACish*/);
}


bool CMOVParser::PeekVersion( BYTE& nVersion ) const
{
	return ReadBytes( &nVersion, sizeof( nVersion ), 0, false ) && ReadSeek( -(int)sizeof( nVersion ), false );
}



