#include "Helper.h"
#include "AVIParser.h"
#include "AVIWriter.h"
#include "CodecNames.h"

#ifdef _DEBUG
//#include "omp.h"
#endif

#if (defined(_WIN32) || defined(_WIN64)) && defined(_DEBUG)
#pragma warning(push, 3)
#include "new.h"
#pragma warning(pop)
#ifdef _CONSOLE
//#define new _NEW_CRT
#else
#define new DEBUG_NEW
#endif
#endif

#undef min
#undef max

/*static*/ const WORD CAVIParser::m_nMinHeaderSize = static_cast<WORD>( sizeof( DWORD ) + sizeof( DWORD ) );



CAVIParser::CAVIParser( CIOService& ioservice ) : CRIFFParser( ioservice )
{
	m_bIsAVI = false;
	m_bPaletteChange = false; 
	m_bHasSubtitles = false;
	m_pAVIDesc = new AVIFileHeader( this );
}


CAVIParser::~CAVIParser()
{
	OSStatsSet(CIOService::EPARSERSTATE::PS_CLEANUP );
	for (size_t i = 0; i < m_pAVIDesc->m_vpFrameEntries.size(); i++) 
		delete m_pAVIDesc->m_vpFrameEntries[i];
	m_pAVIDesc->m_vpFrameEntries.clear();
	// m_pAVIDesc->m_mvpIndexEntries ist bereits gelöscht im AssignFramesIndex() oder nicht????
	for ( mvAVIINDEXENTRIES::iterator pI = m_pAVIDesc->m_mvpIndexEntries.begin(); pI != m_pAVIDesc->m_mvpIndexEntries.end(); ++pI ) {
		for (size_t i = 0; i < pI->second->size(); i++) 
			delete pI->second->at( i );
		pI->second->clear();
		delete pI->second;
	}
	m_pAVIDesc->m_mvpIndexEntries.clear();
	for ( DWORD i = 0; i < m_pAVIDesc->m_vpAVIStreamHeader.size(); ++i ) // TODO in Destruktor schieben
		delete m_pAVIDesc->m_vpAVIStreamHeader[i];
	m_pAVIDesc->m_vpAVIStreamHeader.clear();
	delete m_pAVIDesc;
	OSStatsSet(CIOService::EPARSERSTATE::PS_READY );
}

bool CAVIParser::ReadFile( int hti )
{
	const bool bRead = ReadRiffChunks( hti );
	if ( !Settings.sWriteFile.empty() ) { // rewrite with new headers and indexes
		if ( bRead ) {
			CAVIWriter w( io, m_pAVIDesc );
			w.WriteAVIFile( hti, Settings.sWriteFile );
		} else
			OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "File not completely read, '" + Settings.sWriteFile + "' not written!" );
	}
	return bRead;
}

bool CAVIParser::RIFFReadAvi_IdxxChunk( int hti, DWORD nSize )
{
	const DWORD nEntries = nSize / sizeof( DIVXSINGLEINDEX );
	OSNodeCreateValue( hti, 2, "Entries: " + ToString( nEntries ) );
	DWORD nWrong = 0;
	for ( DWORD i = 0; i < nEntries; ++i ) {
		DIVXSINGLEINDEX e;
		if ( !ReadBytes( &e, sizeof( e ), hti ) )
			return false;
		DWORD fcc = 0;
		const bool bOk = PeekBytes( e.filePos, (BYTE*)&fcc, sizeof( fcc ) ) && fcc == e.chunkId;
		if ( !bOk )
			++nWrong;
		if ( i < Settings.nTraceIdx1Entries ) {
			const int htitmp = OSNodeCreate( hti, GetReadPos() - sizeof( e ), "'idxx' Entry #" + ToString( i ), e.chunkId, sizeof( e ) );
			OSNodeCreateValue( htitmp, 4, "Flags: 0x" + ToHexString( e.flags ) );
			OSNodeCreateValue( htitmp, 4, "File Position: " + ToString( e.filePos ) );
			OSNodeCreateValue( htitmp, 4, "Size: " + ToString( e.size ) );
			if ( !bOk )
				OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_WARNING, "Entry does not point to a " + FCCToString( e.chunkId ) + " chunk!" );
		}
	}
	if ( nWrong > 0 )
		OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_WARNING, ToString( nWrong ) + " of " + ToString( nEntries ) + " entries do not point to their chunk!" );
	const DWORD nRest = nSize % sizeof( DIVXSINGLEINDEX );
	if ( nRest > 0 )
		OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_WARNING, "Chunk size is not a multiple of the entry size!" );
	return nRest + (nSize & 0x1) == 0 || ReadSeekFwdDump( nRest + (nSize & 0x1), hti );
}

bool CAVIParser::RIFFReadAvi_StrcChunk( int hti, DWORD nSize )
{
	std::vector<BYTE> v( nSize < 0x10000 ? nSize : 0 );
	const WORD nHeader = 2 * sizeof( WORD ), nEntryHeader = sizeof( WORD ) + sizeof( DWORD ); // entrySize, chapterStartPos
	bool bValid = v.size() >= nHeader && PeekBytes( GetReadPos(), v.data(), nSize );
	const auto Word = [&]( size_t n ) { return (WORD)(v[n] | v[n + 1] << 8); };
	if ( bValid ) { // the entry sizes must fill the chunk exactly, otherwise only a dump is shown
		size_t nPos = nHeader;
		for ( WORD i = Word( 2 ); bValid && i > 0; --i ) {
			bValid = nPos + nEntryHeader <= v.size() && Word( nPos ) >= nEntryHeader && Word( nPos ) <= v.size() - nPos;
			if ( bValid )
				nPos += Word( nPos );
		}
		bValid = bValid && nPos == v.size();
	}
	if ( bValid ) {
		OSNodeCreateValue( hti, 3, "Mode: " + ToString( Word( 0 ) ) );
		OSNodeCreateValue( hti, 2, "Chapters: " + ToString( Word( 2 ) ) );
		size_t nPos = nHeader;
		for ( WORD i = 0; i < Word( 2 ); ++i ) {
			const WORD nEntry = Word( nPos );
			std::string sName( (const char*)&v[nPos + nEntryHeader], nEntry - nEntryHeader );
			sName.resize( strnlen( sName.c_str(), sName.size() ) );
			OSNodeCreateValue( hti, 2, "Chapter #" + ToString( i + 1 ) + " at Frame " + ToString( (DWORD)(Word( nPos + 2 ) | (DWORD)Word( nPos + 4 ) << 16) ) + ": '" + ToStringFromMBCS( sName.c_str(), sName.size() ) + "'" );
			nPos += nEntry;
		}
	} else if ( nSize > 0 )
		OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_WARNING, "Unknown content, not decoded!" );
	return nSize == 0 || ReadSeekFwdDump( nSize + (nSize & 0x1), bValid ? 0 : hti );
}

bool CAVIParser::ReadRiffChunks( int hti )
{ 
DWORD nSize;
DWORD fcc;
WORD nSegmentCount = 0;
int htiorg = hti, htitmp;
bool bFlagRiff = false;

	while ( GetReadFileSize() > RIFF_CHUNKHEADERSIZE && GetReadTotalBytes() < GetReadFileSize() - RIFF_CHUNKHEADERSIZE ) { 
		if ( !ReadType( fcc, hti ) ) 
			return false; // does not happen
		if ( Settings.eForce == Settings::EFORCE::EM_FORCERIFFNETWORK || (Settings.eForce == Settings::EFORCE::EM_FORCENONE && fcc == FCC('RIFX')) ) 
			SetParams( true, true );
		else if ( Settings.eForce == Settings::EFORCE::EM_FORCERIFFINTEL || (Settings.eForce == Settings::EFORCE::EM_FORCENONE && fcc == FCC('RIFF')) ) 
			SetParams( true, false );

w:		if ( fcc == FCC('RIFF') || fcc == FCC('RIFX') ) { 
			if ( !ReadSize( nSize, hti ) ) 
				return false; 
			if ( nSize > GetReadFileSize() - GetReadTotalBytes() ) {
				OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Wrong Size (" + ToString( nSize ) + ") exceeding File Size detected, corrected!" );
				nSize = (DWORD)(GetReadFileSize() - GetReadTotalBytes());
			}
			if ( nSize >= 1024 * 1024 * 1024 && nSegmentCount == 0 ) {
				OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_WARNING, "Size of first RIFF-chunk should be less than 1GB!" );
			}
			bFlagRiff = true;
			if ( RIFFReadRiffChunk( hti, nSize, fcc, nSegmentCount ) == CRIFFParser::ERET::ER_EOF )
				break;  
		} else if ( ISFCC_VALID( fcc ) ) {
			if ( !ReadSize( nSize, hti ) ) 
				return false; 
			htitmp = OSNodeCreate( hti, GetReadPos() - RIFF_CHUNKHEADERSIZE, "Spurious Chunk after RIFF Chunk", fcc, nSize + RIFF_CHUNKHEADERSIZE );
			if (RIFFReadHandleCommonChunks(htitmp, nSize, fcc) == CRIFFParser::ERET::ER_NOTCONSUMED) {
				ReadSeekFwdDump(GetReadFileSize() - GetReadTotalBytes(), htitmp);
				break;
			}
		} else {
			htitmp = OSNodeCreate( hti, GetReadPos() - sizeof( fcc ), "Spurious Data after RIFF Chunk", FCCToString( fcc ), GetReadFileSize() - GetReadTotalBytes() + sizeof( fcc ) ); // only the fcc is read, no size
			DWORD nSize = (DWORD)std::min( (QWORD)1024, GetReadFileSize() - GetReadTotalBytes() );
			DWORD nOffset = 0;
			if ( !RIFFReadAvi_MoviChunkSearchFCC( htitmp, nSize, fcc, nOffset ) ) {
				ReadSeekFwdDump( GetReadFileSize() - GetReadTotalBytes(), htitmp );
				break;
			}
			goto w;
		}
	}
	if ( GetReadTotalBytes() < GetReadFileSize() )
		OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "File Size mismatch (" + ToString( GetReadFileSize() - GetReadTotalBytes() ) + ")!" );
	if ( m_bIsAVI ) {
		VerifyOdmlIndexes();
		CheckConsistency( htiorg );
	} 
	return true; // all done
}


CRIFFParser::ERET CAVIParser::RIFFReadRiffChunk( int hti, DWORD nChunkSize, FOURCC fcc, WORD& nSegmentCount )
{ 
FOURCC fcc2;
int htitmp;
std::stringstream s;
	
	if ( nChunkSize < 4 )
		return CRIFFParser::ERET::ER_EOF;
	if ( !ReadType( fcc2, hti ) )
		return CRIFFParser::ERET::ER_EOF;

	++nSegmentCount;

	switch( fcc2 ) {
	case FCC('AVI '):
		s << "RIFF AVI Chunk, Segment #" << nSegmentCount; 
		htitmp = OSNodeCreate( hti, GetReadPos() - 12, s.str(), fcc, nChunkSize + RIFF_CHUNKHEADERSIZE, fcc2 );
		if ( nSegmentCount != 1 || m_bIsAVI )
			OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_ERROR, "Unexpected Token!" );
		m_bIsAVI = true;
		m_pAVIDesc->m_vRiffSizes.push_back( (QWORD)nChunkSize + RIFF_CHUNKHEADERSIZE );
		return RIFFReadAvi_Chunk( htitmp, nChunkSize - 4 /*fcc*/, nSegmentCount );
	case FCC('AVIX'):
		s << "RIFF AVI Chunk, Segment #" << nSegmentCount; 
		htitmp = OSNodeCreate( hti, GetReadPos() - 12, s.str(), fcc, nChunkSize + RIFF_CHUNKHEADERSIZE, fcc2 );
		if ( nSegmentCount < 2 || !m_bIsAVI )
			OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_FATAL, "Unexpected Token!" );
		m_pAVIDesc->m_vRiffSizes.push_back( (QWORD)nChunkSize + RIFF_CHUNKHEADERSIZE );
		return RIFFReadAvi_Chunk( htitmp, nChunkSize - 4 /*fcc*/, nSegmentCount );
	case FCC('INDX'): // Matrox rt2000.avi uses this
	case FCC('menu'): // DIVX 6
		s << "RIFF Unexpected Chunk, Segment #" << nSegmentCount; 
		htitmp = OSNodeCreate( hti, GetReadPos() - 12, s.str(), fcc, nChunkSize + RIFF_CHUNKHEADERSIZE, fcc2 );
		return RIFFReadAvi_MoviChunk( htitmp, nChunkSize - 4 /*fcc*/, nSegmentCount, GetReadPos() - 4 );
	default:
		htitmp = OSNodeCreate( hti, GetReadPos() - 12, "RIFF Unknown Chunk", fcc, nChunkSize + RIFF_CHUNKHEADERSIZE, fcc2 );
		TRACE3( "%s (%s): Unexpected FCC %s.\n", __FUNCTION__, m_sIFilename.c_str(), FCCToString( fcc2 ).c_str() );
		return RIFFReadGenericChunk( htitmp, nChunkSize - 4 /*fcc*/, nSegmentCount );
	}
}


// Limits nEntriesInUse to what fits into an index chunk of nSize bytes (24 bytes header). Returns false if it had to clamp.
static bool ClampMetaIndex( AVIMetaIndex* mi, DWORD nSize )
{
	DWORD nMax = 0;
	if ( nSize >= 24 && mi->wLongsPerEntry > 0 )
		nMax = (nSize - 24) / (4 * (DWORD)mi->wLongsPerEntry);
	if ( mi->nEntriesInUse <= nMax )
		return true;
	mi->nEntriesInUse = nMax;
	return false;
}

// ---------------------------------------------------------------------------------------------
// Helpers for the payload analysis (MPEG-4 ASP, H.264, MJPEG, MPEG audio, AC-3, DTS, GAB2, camera data)

static const int AVI_CODEC_NONE = 0;
static const int AVI_CODEC_MPEG4ASP = 1;
static const int AVI_CODEC_H264 = 2;
static const int AVI_CODEC_MJPEG = 3;
static const int AVI_CODEC_HEVC = 4;
static const int AVI_CODEC_VVC = 5;
static const int AVI_CODEC_VIDEO = 6; // other codecs of the shared codec module (CodecVideo.h): MPEG-1/2, VC-1, WMV7/8, MS-MPEG-4, H.263, AV1, VP8/VP9
static constexpr QWORD AVI_AUDIO_READ_BUDGET = 32 * 1024 * 1024; // sync word based audio chunks are read for the whole stream analysis until this many bytes were read
static constexpr QWORD AVI_VIDEO_READ_BUDGET = 256 * 1024 * 1024; // MPEG-4 ASP/AVI_CODEC_VIDEO chunks are read completely (head and tail above codec::VIDEO_FRAME_FULL) until this many bytes were read
static bool AVIIsH26x( int nKind ) { return nKind == AVI_CODEC_H264 || nKind == AVI_CODEC_HEVC || nKind == AVI_CODEC_VVC; }
static const DWORD AVI_MAX_CHECKED_CHUNKS = 16; // H.264 (SPS search) and MJPEG chunks analyzed per stream


static WORD AVIGetLE16( const BYTE* p ) { return (WORD)(p[0] | (p[1] << 8)); }
static WORD AVIGetBE16( const BYTE* p ) { return (WORD)((p[0] << 8) | p[1]); }
static DWORD AVIGetLE32( const BYTE* p ) { return (DWORD)p[0] | ((DWORD)p[1] << 8) | ((DWORD)p[2] << 16) | ((DWORD)p[3] << 24); }
static DWORD AVIGetBE32( const BYTE* p ) { return ((DWORD)p[0] << 24) | ((DWORD)p[1] << 16) | ((DWORD)p[2] << 8) | (DWORD)p[3]; }

static std::string AVIHex( DWORD n, int nDigits )
{
	std::stringstream s;
	s.fill( '0' );
	s.flags( std::ios::right );
	s << std::hex << std::setw( nDigits ) << n;
	return s.str();
}

// Position of the next start code prefix 00 00 01 at or after nFrom, nSize if there is none
static DWORD AVIFindStartCode( const BYTE* p, DWORD nSize, DWORD nFrom ) { return (DWORD)codec::FindStartCode( p, nSize, nFrom ); }

// Printable text from MBCS/ASCII bytes: stops at NUL, control characters become blanks, optionally trimmed
static std::string AVIBytesToText( const BYTE* p, DWORD nSize, bool bTrim = true )
{
	std::string s;
	for ( DWORD i = 0; i < nSize && p[i] != 0; ++i )
		s += (p[i] < 0x20 || p[i] == 0x7f) ? ' ' : (char)p[i];
	if ( bTrim ) {
		size_t n = s.find_last_not_of( ' ' );
		s.erase( n == std::string::npos ? 0 : n + 1 );
		n = s.find_first_not_of( ' ' );
		s.erase( 0, n == std::string::npos ? s.length() : n );
	}
	return ToStringFromMBCS( s.c_str(), s.length() );
}

// Tag value as text (printable ASCII), number (2/4 bytes), rational (8 bytes) or hex bytes
static std::string AVITagValueText( const BYTE* p, DWORD nSize, bool bBigEndian )
{
	DWORD nText = nSize;
	while ( nText > 0 && p[nText - 1] == 0 )
		--nText;
	bool bText = nText > 0;
	for ( DWORD i = 0; i < nText && bText; ++i )
		bText = (p[i] >= 0x20 && p[i] < 0x7f);
	if ( bText )
		return "\"" + AVIBytesToText( p, nText, false ) + "\"";
	if ( nSize == 2 )
		return ToString( (DWORD)(bBigEndian ? AVIGetBE16( p ) : AVIGetLE16( p )) );
	if ( nSize == 4 )
		return ToString( bBigEndian ? AVIGetBE32( p ) : AVIGetLE32( p ) );
	if ( nSize == 8 )
		return ToString( bBigEndian ? AVIGetBE32( p ) : AVIGetLE32( p ) ) + "/" + ToString( bBigEndian ? AVIGetBE32( p + 4 ) : AVIGetLE32( p + 4 ) );
	std::string s = "0x";
	for ( DWORD i = 0; i < nSize && i < 16; ++i )
		s += AVIHex( p[i], 2 );
	if ( nSize > 16 )
		s += "...";
	return s + " (" + ToString( nSize ) + " Bytes)";
}

static const char* AVIVideoCodecName( FOURCC fcc ) { return codec::VideoFourCCName( fcc ); } // shared table (CodecNames.h)


// KSDATAFORMAT_SUBTYPE_xxx GUIDs are {tttttttt-0000-0010-8000-00AA00389B71} with the format tag in Data1, 0 if not
static WORD AVIGuidToFormatTag( const GUID& g )
{
	static const BYTE aData4[8] = { 0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71 };
	if ( g.Data2 == 0x0000 && g.Data3 == 0x0010 && memcmp( g.Data4, aData4, sizeof( aData4 ) ) == 0 && g.Data1 <= 0xFFFF )
		return (WORD)g.Data1;
	return 0;
}

// Format tag, for WAVE_FORMAT_EXTENSIBLE the one from the SubFormat GUID
static WORD AVIEffectiveAudioTag( const WAVEFORMATEX* wf, DWORD nSize )
{
	if ( wf == nullptr )
		return 0;
	if ( wf->wFormatTag == 0xFFFE && nSize >= sizeof( CRIFFParser::WAVEFORMATEXTENSIBLE ) )
		return AVIGuidToFormatTag( reinterpret_cast<const CRIFFParser::WAVEFORMATEXTENSIBLE*>( wf )->SubFormat );
	return wf->wFormatTag;
}

static FOURCC AVIUpperFCC( FOURCC fcc )
{
	BYTE b[4];
	memcpy( b, &fcc, sizeof( b ) );
	for ( int i = 0; i < 4; ++i )
		b[i] = (BYTE)toupper( b[i] );
	memcpy( &fcc, b, sizeof( b ) );
	return fcc;
}

static int AVICodecKindOf( FOURCC fcc )
{
	switch ( AVIUpperFCC( fcc ) ) {
	case FCC('XVID'): case FCC('DIVX'): case FCC('DX50'): case FCC('FMP4'): case FCC('MP4V'):
	case FCC('M4S2'): case FCC('3IV2'): case FCC('RMP4'): case FCC('SEDG'): case FCC('BLZ0'): case FCC('UMP4'):
		return AVI_CODEC_MPEG4ASP;
	case FCC('H264'): case FCC('X264'): case FCC('AVC1'): case FCC('DAVC'): case FCC('VSSH'):
		return AVI_CODEC_H264;
	case FCC('HEVC'): case FCC('H265'): case FCC('X265'): case FCC('HVC1'): case FCC('HEV1'):
		return AVI_CODEC_HEVC;
	case FCC('VVC1'): case FCC('H266'): case FCC('VVI1'):
		return AVI_CODEC_VVC;
	case FCC('MJPG'): case FCC('AVRN'): case FCC('ADVJ'): case FCC('DMB1'):
		return AVI_CODEC_MJPEG;
	}
	const codec::EVideo e = codec::VideoFromVfwFourCC( fcc );
	if ( e == codec::EVideo::Mpeg4 )
		return AVI_CODEC_MPEG4ASP;
	if ( e != codec::EVideo::Unknown && !codec::IsH26x( e ) )
		return AVI_CODEC_VIDEO;
	return AVI_CODEC_NONE;
}

// Codec kind from biCompression, if unknown from the stream handler
static int AVIStreamCodecKind( const AVIStreamHeader* pash )
{
	int nKind = AVI_CODEC_NONE;
	if ( pash->m_AVIStrfChunk.data.pb && pash->m_AVIStrfChunk.m_size >= 20 )
		nKind = AVICodecKindOf( (FOURCC)pash->m_AVIStrfChunk.data.pbh->biCompression );
	if ( nKind == AVI_CODEC_NONE )
		nKind = AVICodecKindOf( pash->m_AVIStrhChunk.fccHandler );
	return nKind;
}

// Does the video chunk payload have to be read for the analysis?
static bool AVIAudioNeedsPayload( AVIStreamHeader* pash ); // defined further below

static const DWORD AVI_MAX_FRAMETYPES = 4u * 1024u * 1024u; // video chunks classified per stream
static const DWORD AVI_H264_SCAN = 4096; // bytes of a H.264 chunk scanned for the frame type
static const DWORD AVI_ODML_FULLCHECK = 100000; // OpenDML index entries checked at the chunk header, then sampled
static const DWORD AVI_ODML_MAXCHUNK = 16u * 1024u * 1024u; // max. size of an 'ix##' chunk read for the super index check

static double AVIAbs( double d ) { return d < 0.0 ? -d : d; }

static std::string AVIMsText( double d )
{
	std::stringstream s;
	s << std::fixed << std::setprecision( 1 ) << d << " ms";
	return s.str();
}

static std::string AVIHex64( QWORD n )
{
	std::stringstream s;
	s << "0x" << std::hex << n;
	return s.str();
}

// Stream time of tick nTick (frames, blocks or samples) in ms, dwStart included
static double AVIStreamTime( const AVISTREAMHEADER& sh, double dTick )
{
	if ( sh.dwRate == 0 )
		return 0.0;
	return ((double)sh.dwStart + dTick) * (double)sh.dwScale * 1000.0 / (double)sh.dwRate;
}

// Video codecs without inter frames (every frame is a key frame)
static bool AVIIsIntraFCC( FOURCC fcc )
{
	switch ( AVIUpperFCC( fcc ) ) {
	case FCC('MJPG'): case FCC('AVRN'): case FCC('ADVJ'): case FCC('DMB1'): case FCC('JPEG'): case FCC('LJPG'):
	case FCC('DVSD'): case FCC('DV25'): case FCC('DV50'): case FCC('DVHD'): case FCC('DVSL'): case FCC('CDVC'): case FCC('CDVH'): case FCC('DVCP'):
	case FCC('UYVY'): case FCC('YUY2'): case FCC('YUYV'): case FCC('YVYU'): case FCC('YV12'): case FCC('I420'): case FCC('IYUV'): case FCC('NV12'):
	case FCC('Y800'): case FCC('V210'): case FCC('R210'): case FCC('2VUY'): case FCC('HDYC'): case FCC('Y41P'): case FCC('YV16'):
	case FCC('HFYU'): case FCC('FFVH'): case FCC('LAGS'): case FCC('CFHD'):
	case FCC('ULRG'): case FCC('ULRA'): case FCC('ULY0'): case FCC('ULY2'): case FCC('ULY4'): case FCC('ULH0'): case FCC('ULH2'): case FCC('ULH4'):
	case FCC('UQY0'): case FCC('UQY2'): case FCC('UQRG'): case FCC('UQRA'):
	case FCC('UMY2'): case FCC('UMY4'): case FCC('UMH2'): case FCC('UMH4'): case FCC('UMRG'): case FCC('UMRA'):
	case FCC('M8RG'): case FCC('M8RA'): case FCC('M8Y0'): case FCC('M8Y2'): case FCC('M8Y4'): case FCC('M8YA'): case FCC('M8G0'):
		return true;
	}
	return false;
}

// Codec kind, intra-only and XSUB flags of a video stream, determined once
static void AVIVideoInit( AVIStreamHeader* pash )
{
	AVIStreamHeader::Analysis& a = pash->m_Analysis;
	if ( a.bVideoInit )
		return;
	a.bVideoInit = true;
	if ( a.nCodecKind < 0 )
		a.nCodecKind = AVIStreamCodecKind( pash );
	const AVIStreamElement& sf = pash->m_AVIStrfChunk;
	const bool bBih = sf.data.pb && sf.m_size >= sizeof( my::BITMAPINFOHEADER ) && pash->m_AVIStrhChunk.fccType == FCC('vids');
	const FOURCC fccCompression = bBih ? (FOURCC)sf.data.pbh->biCompression : 0;
	const FOURCC fccHandler = pash->m_AVIStrhChunk.fccHandler;
	a.bXsub = (fccCompression == FCC('DXSB') || fccCompression == FCC('DXSA') || fccHandler == FCC('DXSB') || fccHandler == FCC('DXSA'));
	if ( a.bXsub || a.nCodecKind == AVI_CODEC_MPEG4ASP || a.nCodecKind == AVI_CODEC_VIDEO || AVIIsH26x( a.nCodecKind ) )
		a.bIntraCodec = false;
	else if ( pash->m_AVIStrhChunk.fccType == FCC('iavs') || a.nCodecKind == AVI_CODEC_MJPEG )
		a.bIntraCodec = true; // DV type 1, MJPEG
	else if ( bBih )
		a.bIntraCodec = (fccCompression == 0 /*BI_RGB*/ || fccCompression == 3 /*BI_BITFIELDS*/ || AVIIsIntraFCC( fccCompression ));
	else
		a.bIntraCodec = AVIIsIntraFCC( fccHandler );
}

// Does the video chunk payload have to be read for the analysis? nRead: number of bytes to read
static bool AVIVideoNeedsPayload( const AVIStreamHeader* pash, DWORD nSize, bool bClassify, DWORD& nRead )
{
	const AVIStreamHeader::Analysis& a = pash->m_Analysis;
	nRead = 0;
	switch ( a.nCodecKind ) {
	case AVI_CODEC_MPEG4ASP: case AVI_CODEC_VIDEO: // every chunk (frame types, MPEG-4 packed bitstream), the beginning only once the read budget is used up
		nRead = a.nVideoRead < AVI_VIDEO_READ_BUDGET ? (nSize <= codec::VIDEO_FRAME_FULL ? nSize : codec::VIDEO_FRAME_HEAD) : std::min<DWORD>( nSize, AVI_H264_SCAN );
		return nRead > 0;
	case AVI_CODEC_H264: case AVI_CODEC_HEVC: case AVI_CODEC_VVC:
		if ( !a.bSPSFound && a.nH264ChunksChecked < AVI_MAX_CHECKED_CHUNKS )
			nRead = nSize;
		else if ( bClassify )
			nRead = std::min<DWORD>( nSize, AVI_H264_SCAN );
		return nRead > 0;
	case AVI_CODEC_MJPEG:
		if ( a.nMJPGChunksChecked < AVI_MAX_CHECKED_CHUNKS )
			nRead = nSize;
		return nRead > 0;
	}
	return false;
}

// Bytes read from the end of a video chunk in addition to the nRead bytes of AVIVideoNeedsPayload()
static DWORD AVIVideoTail( const AVIStreamHeader* pash, DWORD nSize, DWORD nRead )
{
	const AVIStreamHeader::Analysis& a = pash->m_Analysis;
	if ( (a.nCodecKind != AVI_CODEC_MPEG4ASP && a.nCodecKind != AVI_CODEC_VIDEO) || a.nVideoRead >= AVI_VIDEO_READ_BUDGET || nSize <= nRead )
		return 0;
	return std::min<DWORD>( codec::VIDEO_FRAME_TAIL, nSize - nRead );
}

// XSUB time code "HH:MM:SS.mmm" in ms
static bool AVIParseXsubTime( const BYTE* p, DWORD& nMs )
{
	static const char sMask[] = "99:99:99.999";
	for ( int i = 0; i < 12; ++i ) {
		if ( sMask[i] == '9' ? (p[i] < '0' || p[i] > '9') : p[i] != (BYTE)sMask[i] )
			return false;
	}
	const DWORD h = (DWORD)(p[0] - '0') * 10 + (DWORD)(p[1] - '0');
	const DWORD m = (DWORD)(p[3] - '0') * 10 + (DWORD)(p[4] - '0');
	const DWORD s = (DWORD)(p[6] - '0') * 10 + (DWORD)(p[7] - '0');
	nMs = ((h * 60 + m) * 60 + s) * 1000 + (DWORD)(p[9] - '0') * 100 + (DWORD)(p[10] - '0') * 10 + (DWORD)(p[11] - '0');
	return true;
}

// AVIPALCHANGE: bFirstEntry, bNumEntries (0 = 256), wFlags, PALETTEENTRY peNew[]; empty if valid, else the problem
static std::string AVICheckPalChange( const BYTE* p, DWORD nSize )
{
	if ( nSize < 4 )
		return "chunk too short (" + ToString( nSize ) + " bytes)";
	const DWORD nFirst = p[0], nCount = (p[1] == 0 ? 256u : p[1]);
	if ( nFirst + nCount > 256 )
		return "entries " + ToString( nFirst ) + ".." + ToString( nFirst + nCount - 1 ) + " exceed the 256 palette entries";
	if ( nSize != 4 + 4 * nCount )
		return "size " + ToString( nSize ) + " does not match " + ToString( nCount ) + " entries (" + ToString( 4 + 4 * nCount ) + " bytes expected)";
	return std::string();
}

// FFV1 range coder (FFmpeg rangecoder.c), used for the FFV1 version 2+ extra data header
struct AVIRangeDecoder {
	const BYTE* m_p;
	const BYTE* m_pEnd;
	DWORD m_nLow, m_nRange;
	bool m_bOverread;
	BYTE m_aZero[256], m_aOne[256];
	AVIRangeDecoder( const BYTE* p, DWORD n ) {
		m_p = p;
		m_pEnd = p + n;
		m_nRange = 0xFF00;
		m_nLow = 0;
		m_bOverread = false;
		if ( n >= 2 ) {
			m_nLow = (DWORD)((p[0] << 8) | p[1]);
			m_p += 2;
		} else {
			m_p = m_pEnd;
			m_bOverread = true;
		}
		if ( m_nLow >= 0xFF00 ) {
			m_nLow = 0xFF00;
			m_pEnd = m_p;
		}
		// ff_build_rac_states( c, 0.05 * (1LL << 32), 256 - 8 )
		const long long one = 1LL << 32;
		const long long factor = 214748364; // 0.05 * 2^32
		const int max_p = 256 - 8;
		memset( m_aZero, 0, sizeof( m_aZero ) );
		memset( m_aOne, 0, sizeof( m_aOne ) );
		int last_p8 = 0;
		long long q = one / 2;
		for ( int i = 0; i < 128; ++i ) {
			int p8 = (int)((256 * q + one / 2) >> 32);
			if ( p8 <= last_p8 )
				p8 = last_p8 + 1;
			if ( last_p8 && last_p8 < 256 && p8 <= max_p )
				m_aOne[last_p8] = (BYTE)p8;
			q += ((one - q) * factor + one / 2) >> 32;
			last_p8 = p8;
		}
		for ( int i = 256 - max_p; i <= max_p; ++i ) {
			if ( m_aOne[i] )
				continue;
			q = ((long long)i * one + 128) >> 8;
			q += ((one - q) * factor + one / 2) >> 32;
			int p8 = (int)((256 * q + one / 2) >> 32);
			if ( p8 <= i )
				p8 = i + 1;
			if ( p8 > max_p )
				p8 = max_p;
			m_aOne[i] = (BYTE)p8;
		}
		for ( int i = 1; i < 255; ++i )
			m_aZero[i] = (BYTE)(256 - m_aOne[256 - i]);
	}
	void Refill() {
		if ( m_nRange < 0x100 ) {
			m_nRange <<= 8;
			m_nLow <<= 8;
			if ( m_p < m_pEnd )
				m_nLow += *m_p++;
			else
				m_bOverread = true;
		}
	}
	int Rac( BYTE& state ) {
		const DWORD nRange1 = (m_nRange * state) >> 8;
		m_nRange -= nRange1;
		if ( m_nLow < m_nRange ) {
			state = m_aZero[state];
			Refill();
			return 0;
		}
		m_nLow -= m_nRange;
		state = m_aOne[state];
		m_nRange = nRange1;
		Refill();
		return 1;
	}
	bool Symbol( BYTE* state, bool bSigned, int& v ) { // get_symbol()
		v = 0;
		if ( Rac( state[0] ) )
			return true;
		int e = 0;
		while ( Rac( state[1 + std::min( e, 9 )] ) ) {
			if ( ++e > 31 )
				return false;
		}
		unsigned a = 1;
		for ( int i = e - 1; i >= 0; --i )
			a += a + (unsigned)Rac( state[22 + std::min( i, 9 )] );
		const bool bNeg = bSigned && Rac( state[11 + std::min( e, 10 )] ) != 0;
		v = bNeg ? -(int)a : (int)a;
		return true;
	}
};

// GAB2 string record: UTF-16LE (usual) or 8 bit text
static std::string AVIGAB2String( const BYTE* p, DWORD nSize )
{
	if ( nSize >= 2 && (nSize & 0x1) == 0 && p[1] == 0 )
		return ToStringFromUTF16( reinterpret_cast<const char16*>( p ), nSize / 2 );
	return AVIBytesToText( p, nSize );
}

// Beginning of an embedded subtitle file as text (UTF-16LE with BOM or 8 bit/UTF-8 shown as MBCS), line breaks kept
static std::string AVIGAB2Content( const BYTE* p, DWORD nSize )
{
	if ( nSize >= 2 && p[0] == 0xFF && p[1] == 0xFE )
		return ToStringFromUTF16( reinterpret_cast<const char16*>( p + 2 ), std::min<DWORD>( (nSize - 2) / 2, 2048 ) );
	if ( nSize >= 3 && p[0] == 0xEF && p[1] == 0xBB && p[2] == 0xBF ) { // UTF-8 BOM
		p += 3;
		nSize -= 3;
	}
	std::string s;
	for ( DWORD i = 0; i < nSize && i < 4096 && p[i] != 0; ++i )
		s += (p[i] < 0x20 && p[i] != '\r' && p[i] != '\n') ? ' ' : (char)p[i];
	return ToStringFromMBCS( s.c_str(), s.length() );
}

static const char* AVINctgTagName( WORD nId )
{
	switch ( nId ) {
	case 0x0001: return "Make";
	case 0x0002: return "Model";
	case 0x0003: return "Software";
	case 0x0011: return "CreateDate";
	case 0x0012: return "DateTimeOriginal";
	case 0x0013: return "FrameCount";
	case 0x0016: return "FrameRate";
	}
	return nullptr;
}

static std::string AVIIdx1AbsoluteMessage( QWORD nReadFileMoviPos )
{
	return "idx1 offsets are absolute (relative to file start), the specification requires them relative to 'movi' (at " + ToString( nReadFileMoviPos ) + ")!";
}
CRIFFParser::ERET CAVIParser::RIFFReadAvi_Chunk( int hti, DWORD nParentSize, WORD nSegment )
{
FOURCC fcc;
DWORD nSize;
int htitmp;
QWORD nReadFileMoviPos = 0;
bool bFlagHdrl = false, bFlagIdx1 = false, bFlagMovi = false;
	
	while ( nParentSize >= RIFF_CHUNKHEADERSIZE ) {
		if ( GetReadTotalBytes() >= GetReadFileSize() )
			return CRIFFParser::ERET::ER_EOF;
		if ( !ReadTypeSize( fcc, nSize, hti ) )
			return CRIFFParser::ERET::ER_EOF;
		if ( (QWORD)nSize + (nSize & 0x1) + RIFF_CHUNKHEADERSIZE > nParentSize ) {
			OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Token Size (" + ToString( nSize ) + ") greater Chunk Size (" + ToString( nParentSize - RIFF_CHUNKHEADERSIZE ) + ")!" );
			if ( !Settings.bForceChunkSize )
				nSize = Aligned( nParentSize ) - RIFF_CHUNKHEADERSIZE;
			else 
				nParentSize = Aligned( nSize ) + RIFF_CHUNKHEADERSIZE;
		} 
		nParentSize -= Aligned( nSize ) + RIFF_CHUNKHEADERSIZE;

		switch ( fcc ) {
		case FCC('LIST'):
			if ( nSize < 4 ) {
				OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "LIST Chunk Size too small, ignored!" );
				if ( nSize > 0 && !ReadSeekFwdDump( nSize + (nSize & 0x1), hti ) )
					return CRIFFParser::ERET::ER_EOF;
				break;
			}
			nSize -= 4 /*fcc*/;
			if ( !ReadType( fcc, hti ) ) 
				return CRIFFParser::ERET::ER_EOF;
			switch ( fcc ) {
			case FCC('hdrl'):
				htitmp = OSNodeCreate( hti, GetReadPos() - 12, "AVI Header List", FCC('LIST'), nSize + 12, fcc );
				if ( bFlagHdrl || bFlagMovi || bFlagIdx1 || nSegment != 1 ) {
					if ( bFlagHdrl || nSegment != 1 ) {
						OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_ERROR, "Unexpected duplicate Token, ignored!" );
						if ( !ReadSeekFwdDump( nSize + (nSize & 0x1), htitmp ) )
							return CRIFFParser::ERET::ER_EOF;
						break;
					} else
						OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_ERROR, "Unexpected out-of-sequence Token, recovered!" );
				}
				bFlagHdrl = true;
				if ( RIFFReadAvi_HdrlChunk( htitmp, nSize ) == CRIFFParser::ERET::ER_EOF )
					return CRIFFParser::ERET::ER_EOF;
				CalcVectors();

#if 0 // DV Type 1 to 2
				if ( Settings.bConvertType1to2 ) {
					m_pAVIDesc->m_AVIMainHeader.dwFlags |= AVIMAINHEADER::AVIF_ISINTERLEAVED;
					ASSERT( m_pAVIDesc->GetStreamCount() == 1 ); // TODO ....
					AVIStreamHeader* pash = new AVIStreamHeader;
					pash->m_AVIStrhChunk.dwQuality = (DWORD)-1;
					pash->m_AVIStrhChunk.dwRate = 48000; // TODO Sample_DVPayload
					pash->m_AVIStrhChunk.dwScale = 1;
					pash->m_AVIStrhChunk.dwSampleSize = 4;
					pash->m_AVIStrhChunk.fccType = FCC('auds');
					pash->m_AVIStrfChunk.m_size = sizeof( PCMWAVEFORMAT );
					PCMWAVEFORMAT* pwf = new PCMWAVEFORMAT;
					pwf->wBitsPerSample = 16;
					pwf->nChannels = 2;
					pwf->nBlockAlign = (WORD)pash->m_AVIStrhChunk.dwSampleSize;
					pwf->nSamplesPerSec = pash->m_AVIStrhChunk.dwRate;
					pwf->nAvgBytesPerSec = pwf->nSamplesPerSec * pwf->nBlockAlign;
					pwf->wFormatTag = WAVE_FORMAT_PCM;
					pash->m_AVIStrfChunk.data.pwf = reinterpret_cast<WAVEFORMATEX*>( pwf );
					m_pAVIDesc->m_Streams.Create( pash );
				}
#endif
				break;
			case FCC('movi'):
				htitmp = OSNodeCreate( hti, GetReadPos() - 12, "AVI movi List", FCC('LIST'), nSize + 12, fcc );
				if ( bFlagMovi || (nSegment == 1 && !bFlagHdrl) || bFlagIdx1 ) 
					OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_ERROR, "Unexpected duplicate or out-of-sequence Token, recovered!" );
				bFlagMovi = true;
				nReadFileMoviPos = GetReadPos() - 4 /*fcc*/;
				switch ( RIFFReadAvi_MoviChunk( htitmp, nSize, nSegment, nReadFileMoviPos ) ) {
				case CRIFFParser::ERET::ER_OK:
					break;
				case CRIFFParser::ERET::ER_EOF:
					return CRIFFParser::ERET::ER_EOF;
				case CRIFFParser::ERET::ER_TOKEN_RIFF:
					OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Unexpected Token, recovered!" );
					return CRIFFParser::ERET::ER_TOKEN_RIFF;
				case CRIFFParser::ERET::ER_TOKEN_idx1:
					if ( !ReadTypeSize( fcc, nSize, hti ) )
						return CRIFFParser::ERET::ER_EOF;
					OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Unexpected Token, recovered!" );
					goto w;
					break;
				}
				AssignFramesIndex( hti );
				break;
			case FCC('ncdt'): // Nikon/Canon camera data
				htitmp = OSNodeCreate( hti, GetReadPos() - 12, "AVI Nikon/Canon Camera Data List", FCC('LIST'), nSize + 12, fcc );
				if ( RIFFReadAvi_NcdtList( htitmp, nSize ) == CRIFFParser::ERET::ER_EOF )
					return CRIFFParser::ERET::ER_EOF;
				if ( !ReadAlign( nSize ) )
					return CRIFFParser::ERET::ER_EOF;
				break;
			case FCC('UNFO'):
			case FCC('INFO'):
				htitmp = OSNodeCreate( hti, GetReadPos() - 12, "RIFF Info List", FCC('LIST'), nSize + 12, fcc );
				if ( RIFFReadInfoListChunk( htitmp, nSize ) == CRIFFParser::ERET::ER_EOF )
					return CRIFFParser::ERET::ER_EOF;
				break;
			case FCC('PRMI'):
				htitmp = OSNodeCreate( hti, GetReadPos() - 12, "AVI Adobe Premiere Info List", FCC('LIST'), nSize + RIFF_CHUNKHEADERSIZE, fcc );
				if ( !ReadSeekFwdDump( nSize + (nSize & 0x1), htitmp ) ) 
					return CRIFFParser::ERET::ER_EOF;
				m_nJunkSize += nSize + RIFF_CHUNKHEADERSIZE;
				break;
			case FCC('Tdat'):
				htitmp = OSNodeCreate( hti, GetReadPos() - 12, "AVI Adobe Premiere Timecode List", FCC('LIST'), nSize + 12, fcc );
				if ( RIFFReadGenericChunk( htitmp, nSize, nSegment ) == CRIFFParser::ERET::ER_EOF )
					return CRIFFParser::ERET::ER_EOF;
				m_nJunkSize += nSize + RIFF_CHUNKHEADERSIZE;
				break;
			case FCC('uvio'): // HUFFYUV???
				htitmp = OSNodeCreate( hti, GetReadPos() - 12, "AVI \?\?\? List", FCC('LIST'), nSize + 12, fcc );
#if 0
				if ( !ReadSeekFwdDump( nSize + (nSize & 0x1), htitmp ) ) 
					return CRIFFParser::ERET::ER_EOF;
#else
				if ( RIFFReadGenericChunk( htitmp, nSize, nSegment ) == CRIFFParser::ERET::ER_EOF )
					return CRIFFParser::ERET::ER_EOF;
#endif
				m_nJunkSize += nSize + RIFF_CHUNKHEADERSIZE;
				break;
			case FCC('DXDT'): 
				htitmp = OSNodeCreate( hti, GetReadPos() - 12, "AVI divx \?\?\? List", FCC('LIST'), nSize + 12, fcc );
#if 0
				if ( !ReadSeekFwdDump( nSize + (nSize & 0x1), htitmp ) ) 
					return CRIFFParser::ERET::ER_EOF;
#else
				if ( RIFFReadGenericChunk( htitmp, nSize, nSegment ) == CRIFFParser::ERET::ER_EOF )
					return CRIFFParser::ERET::ER_EOF;
#endif
				m_nJunkSize += nSize + RIFF_CHUNKHEADERSIZE;
				break;
			default:
				htitmp = OSNodeCreate( hti, GetReadPos() - 12, "", FCC('LIST'), nSize + 12, fcc );
				if ( fcc == FCC('RIFF') ) {
					OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_ERROR, "Unexpected Token, recovered!" );
					return CRIFFParser::ERET::ER_TOKEN_RIFF;
				} else if ( fcc == FCC('idx1') ) {
					OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_ERROR, "Unexpected Token, recovered!" );
					if ( !ReadSize( nSize, hti ) )
						return CRIFFParser::ERET::ER_EOF;
					goto w;
				}
				OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_WARNING, "Unexpected Token!" );
				TRACE3( "%s (%s): Unexpected FCC %s.\n", __FUNCTION__, m_sIFilename.c_str(), FCCToString( fcc ).c_str() );
				if ( RIFFReadGenericChunk( htitmp, nSize, nSegment ) == CRIFFParser::ERET::ER_EOF )
					return CRIFFParser::ERET::ER_EOF;
				if ( !ReadAlign( nSize ) )
					return CRIFFParser::ERET::ER_EOF;
				m_nJunkSize += nSize + RIFF_CHUNKHEADERSIZE;
				break;
			}
			break;
		case FCC('PKEY'):
			htitmp = OSNodeCreate( hti, GetReadPos() - 12, "AVI \?\?\? Chunk", fcc, nSize + RIFF_CHUNKHEADERSIZE );
			if ( !ReadSeekFwdDump( nSize + (nSize & 0x1), htitmp ) ) 
				return CRIFFParser::ERET::ER_EOF;
			m_nJunkSize += nSize + RIFF_CHUNKHEADERSIZE;
			break;
		case FCC('idxx'): // Vidomi enhanced AVI, index of the 'sb##' chunks
			htitmp = OSNodeCreate( hti, GetReadPos() - RIFF_CHUNKHEADERSIZE, "AVI Vidomi Enhanced AVI Subtitle Index", fcc, nSize + RIFF_CHUNKHEADERSIZE );
			if ( !RIFFReadAvi_IdxxChunk( htitmp, nSize ) )
				return CRIFFParser::ERET::ER_EOF;
			break;
//		case FCC('iddx'): // Konami AVI 
		case FCC('idx1'):
w:			htitmp = OSNodeCreate( hti, GetReadPos() - RIFF_CHUNKHEADERSIZE, "AVI Old Index Chunk", fcc, nSize + RIFF_CHUNKHEADERSIZE );
			if ( bFlagIdx1 || nSegment != 1 || !bFlagHdrl || !bFlagMovi ) 
				OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_ERROR, "Unexpected duplicate or out-of-sequence Token, recovered!" );
			bFlagIdx1 = true;
			m_pAVIDesc->m_bHasIdx1 = true;
			switch ( RIFFReadAvi_Idx1Chunk( htitmp, nSize, nReadFileMoviPos ) ) {
			case CRIFFParser::ERET::ER_TOKEN_RIFF:
				OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Unexpected Token, recovered!" );
				ReadSeek( -RIFF_CHUNKHEADERSIZE );
				return CRIFFParser::ERET::ER_TOKEN_RIFF;
			case CRIFFParser::ERET::ER_EOF:
				return CRIFFParser::ERET::ER_EOF;
			}
			AssignFramesIndex( hti );
			break;
		case FCC('segm'): // AVI_IO/Virtual Dub segmented file
			htitmp = OSNodeCreate( hti, GetReadPos() - RIFF_CHUNKHEADERSIZE, "AVI AVI_IO/Virtual Dub Segmented AVI", fcc, nSize + RIFF_CHUNKHEADERSIZE );
			OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_WARNING, "Unexpected Token!" );
			if ( nSize > 0 && !ReadSeekFwdDump( nSize + (nSize & 0x1), htitmp ) ) 
				return CRIFFParser::ERET::ER_EOF;
			m_nJunkSize += nSize + RIFF_CHUNKHEADERSIZE;
			break;
		case FCC('Cr8r'): // 
			htitmp = OSNodeCreate( hti, GetReadPos() - RIFF_CHUNKHEADERSIZE, "AVI Premiere Creator Chunk", fcc, nSize + RIFF_CHUNKHEADERSIZE );
			OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_WARNING, "Unexpected Token!" );
			if ( nSize > 0 && !ReadSeekFwdDump( nSize + (nSize & 0x1), htitmp ) ) 
				return CRIFFParser::ERET::ER_EOF;
			m_nJunkSize += nSize + RIFF_CHUNKHEADERSIZE;
			break;
		case FCC('PrmL'): // 
			htitmp = OSNodeCreate( hti, GetReadPos() - RIFF_CHUNKHEADERSIZE, "AVI Premiere \?\?\? Chunk", fcc, nSize + RIFF_CHUNKHEADERSIZE );
			OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_WARNING, "Unexpected Token!" );
			if ( nSize > 0 && !ReadSeekFwdDump( nSize + (nSize & 0x1), htitmp ) ) 
				return CRIFFParser::ERET::ER_EOF;
			m_nJunkSize += nSize + RIFF_CHUNKHEADERSIZE;
			break;
		case FCC('PrmA'): // 
			htitmp = OSNodeCreate( hti, GetReadPos() - RIFF_CHUNKHEADERSIZE, "AVI Premiere \?\?\? Chunk", fcc, nSize + RIFF_CHUNKHEADERSIZE );
			OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_WARNING, "Unexpected Token!" );
			if ( nSize > 0 && !ReadSeekFwdDump( nSize + (nSize & 0x1), htitmp ) ) 
				return CRIFFParser::ERET::ER_EOF;
			m_nJunkSize += nSize + RIFF_CHUNKHEADERSIZE;
			break;
		case FCC('IDIT'): // digitization date (Nikon/Canon/Sony cameras)
			if ( RIFFReadAvi_IditChunk( hti, nSize ) == CRIFFParser::ERET::ER_EOF )
				return CRIFFParser::ERET::ER_EOF;
			break;
		case FCC('ULSC'): // ??? always 16 Bytes
			htitmp = OSNodeCreate( hti, GetReadPos() - RIFF_CHUNKHEADERSIZE, "AVI \?\?\? Chunk", fcc, nSize + RIFF_CHUNKHEADERSIZE );
			OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_WARNING, "Unexpected Token!" );
			if ( nSize > 0 && !ReadSeekFwdDump( nSize + (nSize & 0x1), htitmp ) ) 
				return CRIFFParser::ERET::ER_EOF;
			m_nJunkSize += nSize + RIFF_CHUNKHEADERSIZE;
			break;
		default:
			switch( RIFFReadHandleCommonChunks( hti, nSize, fcc ) ) {
			case CRIFFParser::ERET::ER_OK:
				break;
			case CRIFFParser::ERET::ER_EOF:
				return CRIFFParser::ERET::ER_EOF;
			default:
				htitmp = OSNodeCreate( hti, GetReadPos() - RIFF_CHUNKHEADERSIZE, "", fcc, nSize + RIFF_CHUNKHEADERSIZE );
				if ( fcc == FCC('RIFF') ) {
					OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_ERROR, "Unexpected Token, recovered!" );
					ReadSeek( -RIFF_CHUNKHEADERSIZE );
					return CRIFFParser::ERET::ER_TOKEN_RIFF;
				}
				else if ( fcc == FCC('idx1') || fcc == FCC('movi') ) {
					OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_ERROR, "Unexpected Token, recovered!" );
					ReadSeek( -RIFF_CHUNKHEADERSIZE );
					break;
				}
				OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_WARNING, "Unexpected Token!" );
				TRACE3( "%s (%s): Unexpected FCC %s.\n", __FUNCTION__, m_sIFilename.c_str(), FCCToString( fcc ).c_str() );
				if ( !ReadSeekFwdDump( nSize + (nSize & 0x1), htitmp ) )
					return CRIFFParser::ERET::ER_EOF;
				m_nJunkSize += nSize + RIFF_CHUNKHEADERSIZE;
			}
			break;
		}
	}		
	if ( nParentSize > 0 ) {
		hti = OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Chunk Size mismatch!" );
		if ( !Settings.bForceChunkSize && !ReadSeekFwdDump( nParentSize, hti ) )
			return CRIFFParser::ERET::ER_EOF;
	}
	if ( !bFlagHdrl && nSegment == 1 )
		OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Missing 'hdrl'-Chunk!" );
	if ( !bFlagMovi )
		OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Missing 'movi'-Chunk!" );
	return CRIFFParser::ERET::ER_OK;
}


CRIFFParser::ERET CAVIParser::RIFFReadAvi_HdrlChunk( int hti, DWORD nParentSize )
{
FOURCC fcc;
DWORD nSize;
int htitmp;
std::string s;
bool bFlagAvih = false; WORD nCountStrl = 0;

	while ( nParentSize >= RIFF_CHUNKHEADERSIZE ) {
		if ( GetReadTotalBytes() >= GetReadFileSize() )
			return CRIFFParser::ERET::ER_EOF;
		if ( !ReadTypeSize( fcc, nSize, hti ) )
			return CRIFFParser::ERET::ER_EOF;
		if ( (QWORD)nSize + (nSize & 0x1) + RIFF_CHUNKHEADERSIZE > nParentSize ) {
			OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Token Size (" + ToString( nSize ) + ") greater Chunk Size (" + ToString( nParentSize - RIFF_CHUNKHEADERSIZE ) + ")!" );
			if ( !Settings.bForceChunkSize )
				nSize = Aligned( nParentSize ) - RIFF_CHUNKHEADERSIZE;
			else 
				nParentSize = Aligned( nSize ) + RIFF_CHUNKHEADERSIZE;
		} 
		nParentSize -= Aligned( nSize ) + RIFF_CHUNKHEADERSIZE;

		switch ( fcc ) {
		case FCC('avih'):
			htitmp = OSNodeCreate( hti, GetReadPos() - RIFF_CHUNKHEADERSIZE, "AVI Main Header", fcc, nSize + RIFF_CHUNKHEADERSIZE );
			if ( bFlagAvih || nCountStrl > 0 || m_pAVIDesc->m_bExtHeader ) {
				if ( bFlagAvih ) {
					OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_ERROR, "Unexpected duplicate Token, ignored!" );
					if ( !ReadSeekFwdDump( nSize + (nSize & 0x1), htitmp ) )
						return CRIFFParser::ERET::ER_EOF;
					break;
				} else
					OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_ERROR, "Unexpected out-of-sequence Token, recovered!" );
			}
			bFlagAvih = true;
			if ( !ReadMax( &m_pAVIDesc->m_AVIMainHeader, nSize, sizeof( AVIMAINHEADER ), htitmp ) ) 
				return CRIFFParser::ERET::ER_EOF;
			RIFFDumpAvi_AvihHeader( htitmp, &m_pAVIDesc->m_AVIMainHeader, nSize );
			if ( (nSize & 0x1) && !ReadSeekFwdDump( 1 ) ) // don't touch nSize, as ReadAlign() would do
				return CRIFFParser::ERET::ER_EOF;
			break;
		case FCC('TSIL'):
		case FCC('LIST'):
			if ( nSize < 4 ) {
				OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "LIST Chunk Size too small, ignored!" );
				if ( nSize > 0 && !ReadSeekFwdDump( nSize + (nSize & 0x1), hti ) )
					return CRIFFParser::ERET::ER_EOF;
				break;
			}
			nSize -= 4 /*fcc*/;
			if ( !ReadType( fcc, hti ) ) 
				return CRIFFParser::ERET::ER_EOF;
			
			switch ( fcc ) {
			case FCC('strl'): {
				s = "AVI Stream List #" + ToString( ++nCountStrl );
				m_pAVIDesc->m_nStrlCount = nCountStrl;
				htitmp = OSNodeCreate( hti, GetReadPos() - 12, s, FCC('LIST'), nSize + 12, fcc );
				if ( !bFlagAvih || m_pAVIDesc->m_bExtHeader )
					OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_ERROR, "Unexpected out-of-sequence Token!" );
				if ( nCountStrl > m_pAVIDesc->m_AVIMainHeader.dwStreams )
					OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_ERROR, "Stream count greater than AVI Main Header Streams!" );
				ERET ret;
				if ( (ret = RIFFReadAvi_StrhChunk( htitmp, nSize )) != CRIFFParser::ERET::ER_OK )
					return ret;
				break; }
			case FCC('odml'): // OpenDML
				htitmp = OSNodeCreate( hti, GetReadPos() - 12, "AVI OpenDML 1.02 Header List", FCC('LIST'), nSize + 12, fcc );
				if ( m_pAVIDesc->m_bExtHeader || !bFlagAvih || nCountStrl == 0 ) {
					if ( m_pAVIDesc->m_bExtHeader ) {
						OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_ERROR, "Unexpected duplicate Token, ignored!" );
						if ( !ReadSeekFwdDump( nSize + (nSize & 0x1), htitmp ) )
							return CRIFFParser::ERET::ER_EOF;
						break;
					} else
						OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_ERROR, "Unexpected out-of-sequence Token, recovered!" );
				}
				m_pAVIDesc->m_bExtHeader = true;
				if ( !ReadTypeSize( fcc, nSize, htitmp ) ) 
					return CRIFFParser::ERET::ER_EOF;
				if ( fcc != FCC('dmlh') ) {
					htitmp = OSNodeCreate( htitmp, GetReadPos() - 4, "", fcc, nSize + 4 );
					OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_ERROR, "Unexpected Token, expected 'dmlh'!" );
					if ( !ReadSeekFwdDump( nSize + (nSize & 0x1), htitmp ) )
						return CRIFFParser::ERET::ER_EOF;
					break;
				}
				htitmp = OSNodeCreate( htitmp, GetReadPos() - 12, "AVI ODML Header", fcc, nSize + 12 );
				if ( nSize != sizeof( AVIEXTHEADER ) )
					OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_WARNING, "Unknown Token Size, expected " + ToString( sizeof( AVIEXTHEADER ) ) + "!" );
				if ( !ReadMax( &m_pAVIDesc->m_AVIExtHeader, nSize, sizeof( AVIEXTHEADER ), htitmp ) )
					return CRIFFParser::ERET::ER_EOF;
				if ( (nSize & 0x1) && !ReadSeekFwdDump( 1 ) ) // don't touch nSize, as ReadAlign() would do
					return CRIFFParser::ERET::ER_EOF;
				if ( nSize >= sizeof( DWORD ) ) {
					s = "Grand Frames: " + ToString( m_pAVIDesc->m_AVIExtHeader.dwGrandFrames );
					OSNodeCreateValue( htitmp, s );
				}
				break;
			case FCC('ncdt'): // Nikon/Canon camera data
				htitmp = OSNodeCreate( hti, GetReadPos() - 12, "AVI Nikon/Canon Camera Data List", FCC('LIST'), nSize + 12, fcc );
				if ( RIFFReadAvi_NcdtList( htitmp, nSize ) == CRIFFParser::ERET::ER_EOF )
					return CRIFFParser::ERET::ER_EOF;
				if ( !ReadAlign( nSize ) )
					return CRIFFParser::ERET::ER_EOF;
				break;
			case FCC('INFO'):
				htitmp = OSNodeCreate( hti, GetReadPos() - 12, "RIFF Info List", FCC('LIST'), nSize + 12, fcc );
				if ( RIFFReadInfoListChunk( htitmp, nSize ) == CRIFFParser::ERET::ER_EOF )
					return CRIFFParser::ERET::ER_EOF;
				break;
			default:
				htitmp = OSNodeCreate( hti, GetReadPos() - 12, "", FCC('LIST'), nSize + 12, fcc );
				switch ( fcc ) {
				case FCC('RIFF'):
					OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_ERROR, "Unexpected Token, recovered!" );
					ReadSeek( -RIFF_CHUNKHEADERSIZE );
					return CRIFFParser::ERET::ER_TOKEN_RIFF;
				case FCC('idx1'):
					OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_ERROR, "Unexpected Token, recovered!" );
					ReadSeek( -RIFF_CHUNKHEADERSIZE );
					return CRIFFParser::ERET::ER_TOKEN_idx1;
				case FCC('movi'):
					OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_ERROR, "Unexpected Token, recovered!" );
					ReadSeek( -RIFF_CHUNKHEADERSIZE );
					return CRIFFParser::ERET::ER_TOKEN_movi;
				}
				OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_WARNING, "Unexpected Token!" );
				TRACE3( "%s (%s): Unexpected FCC %s.\n", __FUNCTION__, m_sIFilename.c_str(), FCCToString( fcc ).c_str() );
				if ( RIFFReadGenericChunk( htitmp, nSize, 1 /*nSegment???*/ ) == CRIFFParser::ERET::ER_EOF )
					return CRIFFParser::ERET::ER_EOF;
				if ( !ReadAlign( nSize ) )
					return CRIFFParser::ERET::ER_EOF;
				m_nJunkSize += nSize + RIFF_CHUNKHEADERSIZE;
				break;
			}
			break;
		case FCC('segm'): // AVI_IO/Virtual Dub segmented file
			htitmp = OSNodeCreate( hti, GetReadPos() - RIFF_CHUNKHEADERSIZE, "AVI AVI_IO/Virtual Dub Segmented AVI", fcc, nSize + RIFF_CHUNKHEADERSIZE );
			OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_WARNING, "Unexpected Token!" );
			if ( nSize > 0 && !ReadSeekFwdDump( nSize + (nSize & 0x1), htitmp ) ) 
				return CRIFFParser::ERET::ER_EOF;
			m_nJunkSize += nSize + RIFF_CHUNKHEADERSIZE;
			break;
		case FCC('IDIT'): // digitization date (Nikon/Canon/Sony cameras)
			if ( RIFFReadAvi_IditChunk( hti, nSize ) == CRIFFParser::ERET::ER_EOF )
				return CRIFFParser::ERET::ER_EOF;
			break;
		case FCC('vedt'):
			htitmp = OSNodeCreate( hti, GetReadPos() - RIFF_CHUNKHEADERSIZE, "AVI MS VidEdit Chunk", fcc, nSize  + RIFF_CHUNKHEADERSIZE);
			OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_WARNING, "Unexpected Token!" );
			if ( !ReadSeekFwdDump( nSize + (nSize & 0x1), htitmp ) )
				return CRIFFParser::ERET::ER_EOF;
			break;
		default:
			switch( RIFFReadHandleCommonChunks( hti, nSize, fcc ) ) {
			case CRIFFParser::ERET::ER_OK:
				break;
			case CRIFFParser::ERET::ER_EOF:
				return CRIFFParser::ERET::ER_EOF;
			default:
				htitmp = OSNodeCreate( hti, GetReadPos() - RIFF_CHUNKHEADERSIZE, "", fcc, nSize + RIFF_CHUNKHEADERSIZE );
				switch ( fcc ) {
				case FCC('RIFF'):
					OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_ERROR, "Unexpected Token, recovered!" );
					ReadSeek( -RIFF_CHUNKHEADERSIZE );
					return CRIFFParser::ERET::ER_TOKEN_RIFF;
				case FCC('idx1'):
					OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_ERROR, "Unexpected Token, recovered!" );
					ReadSeek( -RIFF_CHUNKHEADERSIZE );
					return CRIFFParser::ERET::ER_TOKEN_idx1;
				case FCC('movi'):
					OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_ERROR, "Unexpected Token, recovered!" );
					ReadSeek( -RIFF_CHUNKHEADERSIZE );
					return CRIFFParser::ERET::ER_TOKEN_movi;
				}
				OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_WARNING, "Unexpected Token!" );
				TRACE3( "%s (%s): Unexpected FCC %s.\n", __FUNCTION__, m_sIFilename.c_str(), FCCToString( fcc ).c_str() );
				if ( !ReadSeekFwdDump( nSize + (nSize & 0x1), htitmp ) )
					return CRIFFParser::ERET::ER_EOF;
				m_nJunkSize += nSize + RIFF_CHUNKHEADERSIZE;
			}
			break;
		}
	}		
	if ( nParentSize > 0 ) {
		hti = OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Chunk Size mismatch!" );
		if ( !Settings.bForceChunkSize && !ReadSeekFwdDump( nParentSize, hti ) )
			return CRIFFParser::ERET::ER_EOF;
	}
	if ( !bFlagAvih )
		OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Missing 'avih'-Chunk!" );
	if ( nCountStrl == 0 )
		OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Missing 'strl'-Chunk!" );
	return CRIFFParser::ERET::ER_OK;
}

CRIFFParser::ERET CAVIParser::RIFFReadAvi_StrhChunk( int hti, DWORD nParentSize )
{
FOURCC fcc;
DWORD nSize;
int htitmp;
std::string s;
AVIStreamHeader* pash = nullptr;
bool bFlagStrh = false, bFlagStrf = false, bFlagStrn = false, bFlagStrd = false;

	while ( nParentSize >= RIFF_CHUNKHEADERSIZE ) {
		if ( GetReadTotalBytes() >= GetReadFileSize() )
			return CRIFFParser::ERET::ER_EOF;
		if ( !ReadTypeSize( fcc, nSize, hti ) )
			return CRIFFParser::ERET::ER_EOF;
		if ( (QWORD)nSize + (nSize & 0x1) + RIFF_CHUNKHEADERSIZE > nParentSize ) {
			OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Token Size (" + ToString( nSize ) + ") greater Chunk Size (" + ToString( nParentSize - RIFF_CHUNKHEADERSIZE ) + ")!" );
			if ( !Settings.bForceChunkSize )
				nSize = Aligned( nParentSize ) - RIFF_CHUNKHEADERSIZE;
			else 
				nParentSize = Aligned( nSize ) + RIFF_CHUNKHEADERSIZE;
		} 
		nParentSize -= Aligned( nSize ) + RIFF_CHUNKHEADERSIZE;

		switch ( fcc ) {
		case FCC('strh'):
			htitmp = OSNodeCreate( hti, GetReadPos() - RIFF_CHUNKHEADERSIZE, "AVI StreamHeader", fcc, nSize + RIFF_CHUNKHEADERSIZE );
			if ( bFlagStrh || bFlagStrf || bFlagStrn ) {
				if ( bFlagStrh ) {
					OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_ERROR, "Unexpected duplicate Token, ignored!" );
					if ( !ReadSeekFwdDump( nSize + (nSize & 0x1), htitmp ) )
						return CRIFFParser::ERET::ER_EOF;
					break;
				} else
					OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_ERROR, "Unexpected out-of-sequence Token, recovered!" );
			}
			bFlagStrh = true;
			if ( pash == nullptr ) 
				pash = new AVIStreamHeader;
			if ( nSize == sizeof( AVISTREAMHEADER ) + 8 ) { // rcFrame as DWORD instead of WORD ("memory format")
				if ( !ReadBytes( &pash->m_AVIStrhChunk, sizeof( AVISTREAMHEADER ) - 8, htitmp ) ) 
					return CRIFFParser::ERET::ER_EOF;
				DWORD n;
				if ( !ReadSize( n, hti ) )
					return CRIFFParser::ERET::ER_EOF;
				pash->m_AVIStrhChunk.rcFrame.left = (short)n;
				if ( !ReadSize( n, hti ) )
					return CRIFFParser::ERET::ER_EOF;
				pash->m_AVIStrhChunk.rcFrame.top = (short)n;
				if ( !ReadSize( n, hti ) )
					return CRIFFParser::ERET::ER_EOF;
				pash->m_AVIStrhChunk.rcFrame.right = (short)n;
				if ( !ReadSize( n, hti ) )
					return CRIFFParser::ERET::ER_EOF;
				pash->m_AVIStrhChunk.rcFrame.bottom = (short)n;
			} else { // nSize != sizeof( AVISTREAMHEADER ) + 8
				if ( !ReadMax( &pash->m_AVIStrhChunk, nSize, sizeof( AVISTREAMHEADER ), htitmp ) )
					return CRIFFParser::ERET::ER_EOF;
			}
			RIFFDumpAvi_StrhHeader( htitmp, &pash->m_AVIStrhChunk, nSize );
			if ( (nSize & 0x1) && !ReadSeekFwdDump( 1 ) ) // don't touch nSize, as ReadAlign() would do
				return CRIFFParser::ERET::ER_EOF;
			break;
		case FCC('strf'):
			htitmp = OSNodeCreate( hti, GetReadPos() - RIFF_CHUNKHEADERSIZE, "AVI StreamFormat", fcc, nSize + RIFF_CHUNKHEADERSIZE );
			if ( bFlagStrf || !bFlagStrh ) {
				if ( bFlagStrf ) {
				OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_ERROR, "Unexpected duplicate Token, ignored!" );
					if ( !ReadSeekFwdDump( nSize + (nSize & 0x1), htitmp ) )
						return CRIFFParser::ERET::ER_EOF;
					break;
				} else
					OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_ERROR, "Unexpected out-of-sequence Token, recovered!" );
			}
			bFlagStrf = true;
			if ( pash == nullptr ) 
				pash = new AVIStreamHeader;
			pash->m_AVIStrfChunk.m_size = nSize;
			pash->m_AVIStrfChunk.data.pb = new BYTE[std::max<DWORD>( nSize, 256 )](); // min. size for the fixed-struct dumps
			if ( !ReadBytes( pash->m_AVIStrfChunk.data.pb, nSize, htitmp ) )
				return CRIFFParser::ERET::ER_EOF;
			RIFFDumpAvi_StrfHeader( htitmp, &pash->m_AVIStrhChunk, &pash->m_AVIStrfChunk );
			m_pAVIDesc->m_Streams.Create( pash );
			if ( (nSize & 0x1) && !ReadSeekFwdDump( 1 ) ) // don't touch nSize, as ReadAlign() would do
				return CRIFFParser::ERET::ER_EOF;
			break;
		case FCC('strc'):
			htitmp = OSNodeCreate( hti, GetReadPos() - RIFF_CHUNKHEADERSIZE, "AVI Vidomi Enhanced AVI Stream Chapter", fcc, nSize + RIFF_CHUNKHEADERSIZE );
			if ( !RIFFReadAvi_StrcChunk( htitmp, nSize ) )
				return CRIFFParser::ERET::ER_EOF;
			m_nJunkSize += nSize + RIFF_CHUNKHEADERSIZE;
			break;
		case FCC('strd'):
			htitmp = OSNodeCreate( hti, GetReadPos() - RIFF_CHUNKHEADERSIZE, "AVI Additional Stream Data", fcc, nSize + RIFF_CHUNKHEADERSIZE );
			if ( bFlagStrd || !bFlagStrh ) {
				if ( bFlagStrd ) {
					OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_ERROR, "Unexpected duplicate Token, ignored!" );
					if ( !ReadSeekFwdDump( nSize + (nSize & 0x1), htitmp ) )
						return CRIFFParser::ERET::ER_EOF;
					break;
				} else
					OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_ERROR, "Unexpected out-of-sequence Token, recovered!" );
			}
			bFlagStrd = true;
			if ( pash == nullptr ) 
				pash = new AVIStreamHeader;
			pash->m_AVIStrdChunk.m_size = nSize;
			pash->m_AVIStrdChunk.data.pb = new BYTE[nSize];
			if ( !ReadDumpBytes( pash->m_AVIStrdChunk.data.pb, nSize, htitmp ) ) 
				return CRIFFParser::ERET::ER_EOF;
			if ( (nSize & 0x1) && !ReadSeekFwdDump( 1 ) ) // don't touch nSize, as ReadAlign() would do
				return CRIFFParser::ERET::ER_EOF;
			break; 
		case FCC('indx'): {
			// Darf das nur einmal pro Stream auftreten?
			QWORD nFilePos = GetReadPos();
			htitmp = OSNodeCreate( hti, nFilePos - RIFF_CHUNKHEADERSIZE, "AVI Stream Index", fcc, nSize + RIFF_CHUNKHEADERSIZE );
			if ( pash == nullptr || m_pAVIDesc->GetStreamCount() == 0 ) {
				OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_ERROR, "Unexpected out-of-sequence Token, ignored!" );
				if ( !ReadSeekFwdDump( nSize + (nSize & 0x1), htitmp ) )
					return CRIFFParser::ERET::ER_EOF;
				break;
			}
			BYTE* p = new BYTE[std::max<DWORD>( nSize, 24 )]();
			if ( !ReadBytes( p, nSize, htitmp ) ) {
				delete[] p;
				return CRIFFParser::ERET::ER_EOF;
			}
			if ( !ClampMetaIndex( reinterpret_cast<AVIMetaIndex*>( p ), nSize ) )
				OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_ERROR, "Index entries exceed the chunk size, truncated!" );
			pash->mFOURCCCounter[fcc].frames++;
			RIFFParseIndxChunk( htitmp, reinterpret_cast<const AVIMetaIndex*>( p ), nFilePos, nSize, m_pAVIDesc->GetStreamCount() - 1u, true );
			{ // remember the super index entries for VerifyOdmlIndexes(), a standard index in the header is verified right now
				const AVIMetaIndex* pmi = reinterpret_cast<const AVIMetaIndex*>( p );
				AVIStreamHeader::Analysis& ai = m_pAVIDesc->m_vpAVIStreamHeader[m_pAVIDesc->GetStreamCount() - 1u]->m_Analysis;
				if ( pmi->bIndexType == AVIMetaIndex::AVI_INDEX_OF_INDEXES && pmi->wLongsPerEntry == 4 ) {
					for ( DWORD i = 0; i < pmi->nEntriesInUse && ai.vOdmlSuper.size() < 65536; ++i ) {
						const BYTE* pe = p + 24 + (size_t)i * 16;
						AVIStreamHeader::Analysis::OdmlSuperEntry e;
						e.qwOffset = (QWORD)AVIGetLE32( pe ) | ((QWORD)AVIGetLE32( pe + 4 ) << 32);
						e.dwSize = AVIGetLE32( pe + 8 );
						e.dwDuration = AVIGetLE32( pe + 12 );
						ai.vOdmlSuper.push_back( e );
					}
				} else if ( pmi->bIndexType == AVIMetaIndex::AVI_INDEX_OF_CHUNKS && Settings.nFastmodeCount == 0 )
					VerifyStdIndex( pmi, nSize, nFilePos - RIFF_CHUNKHEADERSIZE, (WORD)(m_pAVIDesc->GetStreamCount() - 1u), false );
			}
			delete[] p;
			if ( (nSize & 0x1) && !ReadSeekFwdDump( 1 ) ) // don't touch nSize, as ReadAlign() would do
				return CRIFFParser::ERET::ER_EOF;
			break; }
		case FCC('vprp'): { // Video Property Header
			// checken, dass nur einmal im Video-Stream auftritt...
			// wird derzeit nicht mitgeschrieben!!!
			htitmp = OSNodeCreate( hti, GetReadPos() - RIFF_CHUNKHEADERSIZE, "AVI Stream Video Property Header", fcc, nSize + RIFF_CHUNKHEADERSIZE );
			BYTE* p = new BYTE[std::max<DWORD>( nSize, (DWORD)sizeof( VideoPropHeader ) )]();
			if ( !ReadBytes( p, nSize, htitmp ) ) {
				delete[] p;
				return CRIFFParser::ERET::ER_EOF;
			}
			RIFFDumpAvi_VprpHeader( htitmp, reinterpret_cast<const VideoPropHeader*>( p ), nSize );
			delete[] p;
			if ( (nSize & 0x1) && !ReadSeekFwdDump( 1 ) ) // don't touch nSize, as ReadAlign() would do
				return CRIFFParser::ERET::ER_EOF;
			break; }
		case FCC('strn'): {
			htitmp = OSNodeCreate( hti, GetReadPos() - RIFF_CHUNKHEADERSIZE, "AVI Stream Name", fcc, nSize + RIFF_CHUNKHEADERSIZE );
			if ( bFlagStrn || !bFlagStrh ) {
				if ( bFlagStrn ) {
				OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_ERROR, "Unexpected duplicate Token, ignored!" );
					if ( !ReadSeekFwdDump( nSize + (nSize & 0x1), htitmp ) ) 
						return CRIFFParser::ERET::ER_EOF;
					break;
				} else
					OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_ERROR, "Unexpected out-of-sequence Token, recovered!" );
			}
			bFlagStrn = true;
			BYTE* p = new BYTE[nSize + 2];
			if ( !ReadBytes( p, nSize + (nSize & 0x01), htitmp ) ) 
				return CRIFFParser::ERET::ER_EOF;
			p[nSize] = '\0';
			if ( pash == nullptr ) 
				pash = new AVIStreamHeader;
			pash->m_sName = reinterpret_cast<const char*>( p );
			s = "00 Name: \"" + ToStringFromLatin1( pash->m_sName.c_str(), pash->m_sName.length() ) + "\"";
			OSNodeCreateValue( htitmp, s );
			delete[] p;
			break; }
		case FCC('JUNQ'):
		case FCC('JUNK'):
			htitmp = OSNodeCreate( hti, GetReadPos() - RIFF_CHUNKHEADERSIZE, "RIFF Junk", fcc, nSize + RIFF_CHUNKHEADERSIZE );
			if ( fcc == FCC('JUNQ') )
				OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_WARNING, "Unexpected Token (Premiere JUNK)!" );
			if ( nSize > 0 && !ReadSeekFwdDump( nSize + (nSize & 0x01), htitmp ) )
				return CRIFFParser::ERET::ER_EOF;
			m_nJunkSize += nSize + RIFF_CHUNKHEADERSIZE;
			break;
		default:
			htitmp = OSNodeCreate( hti, GetReadPos() - RIFF_CHUNKHEADERSIZE, "", fcc, nSize + RIFF_CHUNKHEADERSIZE );
			switch ( fcc ) {
			case FCC('RIFF'):
				OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_ERROR, "Unexpected Token, recovered!" );
				ReadSeek( -RIFF_CHUNKHEADERSIZE );
				return CRIFFParser::ERET::ER_TOKEN_RIFF;
			case FCC('idx1'):
				OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_ERROR, "Unexpected Token, recovered!" );
				ReadSeek( -RIFF_CHUNKHEADERSIZE );
				return CRIFFParser::ERET::ER_TOKEN_idx1;
			case FCC('movi'):
				OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_ERROR, "Unexpected Token, recovered!" );
				ReadSeek( -RIFF_CHUNKHEADERSIZE );
				return CRIFFParser::ERET::ER_TOKEN_movi;
			}
			OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_WARNING, "Unexpected Token!" );
			TRACE3( "%s (%s): Unexpected FCC %s.\n", __FUNCTION__, m_sIFilename.c_str(), FCCToString( fcc ).c_str() );
			if ( !ReadSeekFwdDump( nSize + (nSize & 0x1), htitmp ) )
				return CRIFFParser::ERET::ER_EOF;
			m_nJunkSize += nSize + RIFF_CHUNKHEADERSIZE;
			break;
		}
	}
	if ( nParentSize > 0 ) {
		hti = OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Chunk Size mismatch!" );
		if ( !Settings.bForceChunkSize && !ReadSeekFwdDump( nParentSize, hti ) )
			return CRIFFParser::ERET::ER_EOF;
	}
	if ( !bFlagStrh )
		OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Missing 'strh'-Chunk!" );
	return CRIFFParser::ERET::ER_OK;
}

CRIFFParser::ERET CAVIParser::RIFFReadAvi_MoviChunk( int hti, DWORD nChunkSize, WORD nSegment, QWORD nReadFileMoviPos )
{
DWORD fcc = 0, nSize = 0;
DWORD nOffset = 0;
DWORD nCount1 = 0, // Entries
	nCount2 = 0,  // JUNK, LIST-Entries
	nCount3 = 0, // ##sb, ##pc
	nCount4 = 0, // ix##, ##ix
	nCount5 = 0; // Fehler
int htitmp = 0;

	if ( nSegment == 1 && !Settings.bTight ) {
		if ( (nReadFileMoviPos + 4 /*fcc*/) % AVI_HEADERSIZE != 0 )
			OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_WARNING, "'movi' should start at n * AVI_HEADERSIZE(2048) - 4!" );
	}
	if ( nChunkSize < 4 )
		return CRIFFParser::ERET::ER_OK;
	while ( nOffset <= nChunkSize - 4 ) {
		const QWORD nEntryPos = GetReadPos();
		if ( !ReadType( fcc, hti ) ) {
			OSNodeCreate( hti, nEntryPos, "'movi' Entry #" + ToString( nCount1 ), 0, 0 );
			return CRIFFParser::ERET::ER_EOF;
		}
		nOffset += 4;
		if ( HIFCC(fcc) == 0x0000 && ISLOFCC_NUM(fcc) ) { // part of fcc zeroed, seems to be DWORD aligned, hack!!!
			ReadSeek( -2, true );
			nOffset -= 2;
			if ( nCount5++ < Settings.nTraceMoviEntries ) {
				if ( nCount1 >= Settings.nTraceMoviEntries ) 
					htitmp = OSNodeCreate( hti, GetReadPos(), "'movi' Entry #" + ToString( nCount1 ) ); // the entry starts after the 2 padding bytes
				OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Odd size frame is DWORD-aligned instead of WORD!" );
			}
			continue;
		}

		bool bFlag = false;
		while ( !ISFCC_VALID(fcc) /*&& fcc != FCC('02tx')*/ ) {
			if ( nOffset >= nChunkSize )
				return CRIFFParser::ERET::ER_OK;
w3:			if ( !bFlag && m_pAVIDesc->m_vpFrameEntries.size() > 0 /* TODO && wenn der Fehler nach dem letzten erwarteten Bild auftritt, braucht es nicht gelöscht zu werden */   ) {
				delete m_pAVIDesc->m_vpFrameEntries[m_pAVIDesc->m_vpFrameEntries.size()-1];
				m_pAVIDesc->m_vpFrameEntries.pop_back(); // letzten Frame löschen, ist vermutlich ebenfalls defekt...
			}
			if ( bFlag ) {
				nOffset += 4; // verhindern dass bei mehrfachen Frames hintereinander eine Endlosschleife entsteht
				ReadSeek( 4 );
			}
			bFlag = true;
			htitmp = OSNodeCreate( hti, GetReadPos() - 4, "'movi' Entry #" + ToString( nCount1 ), fcc, 0 );
			if ( !RIFFReadAvi_MoviChunkSearchFCC( htitmp, nChunkSize, fcc, nOffset ) )
				return CRIFFParser::ERET::ER_EOF;
		}

		if ( Settings.nFastmodeCount > 0 && nCount1 > Settings.nFastmodeCount && nCount1 > Settings.nTraceMoviEntries && nCount1 > 25 ) {
			if ( !ReadSeekFwdDump( nChunkSize - nOffset ) ) 
				return CRIFFParser::ERET::ER_EOF; 
			return CRIFFParser::ERET::ER_OK;
		}
		switch( fcc ) {
		case FCC('JUNQ'):
		case FCC('JUNK'): // ignore 'JUNK'
			if ( !ReadSize( nSize, hti ) ) return CRIFFParser::ERET::ER_EOF;
			if ( nCount2++ < Settings.nTraceMoviEntries ) { int htitmp = OSNodeCreate( hti, GetReadPos() - RIFF_CHUNKHEADERSIZE, "RIFF Junk", fcc, nSize + RIFF_CHUNKHEADERSIZE ); if ( fcc == FCC('JUNQ') ) OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_WARNING, "Unexpected Token (Premiere JUNK)!" ); }
			if ( (nOffset & 0x01) == 0 ) nSize += (nSize & 0x01);
			if ( nSize > 0 && !ReadSeekFwdDump( nSize, (nCount2 <= Settings.nTraceMoviEntries ? hti : 0) ) ) return CRIFFParser::ERET::ER_EOF;
			nOffset += nSize + 4 /*size*/;
			m_nJunkSize += nSize + RIFF_CHUNKHEADERSIZE;
			continue;
		case FCC('LIST'):  // ignore 'LIST' n 'rec '
			if ( !ReadSize( nSize, hti ) ) return CRIFFParser::ERET::ER_EOF;
			nOffset += 4 /*size*/;
			if ( !ReadType( fcc, hti ) ) return CRIFFParser::ERET::ER_EOF;
			if ( nCount2++ < Settings.nTraceMoviEntries ) { OSNodeCreate( hti, GetReadPos() - 12, "", FCC('LIST'), nSize + RIFF_CHUNKHEADERSIZE, fcc ); }
			if ( fcc != FCC('rec ') ) {
				htitmp = OSNodeCreate( hti, GetReadPos() - 12, "", FCC('LIST'), nSize + RIFF_CHUNKHEADERSIZE, fcc );
				OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_ERROR, "Unexpected Token!" );
				return CRIFFParser::ERET::ER_EOF; // ????
			}
			nOffset += 4 /*'rec '*/;
			if ( Settings.nFastmodeCount == 0 )
				TrackRecList( GetReadPos() - 12, nSize );
			continue;
		case FCC('RIFF'):
			ReadSeek( -4 /*RIFF*/ );
			return CRIFFParser::ERET::ER_TOKEN_RIFF;
		case FCC('idx1'):
			ReadSeek( -4 /*idx1*/ );
			return CRIFFParser::ERET::ER_TOKEN_idx1;
		default:
			break;
		}

		if ( !ReadSize( nSize, hti ) ) {
			OSNodeCreate( hti, GetReadPos() - RIFF_CHUNKHEADERSIZE, "'movi' Entry #" + ToString( nCount1 ), fcc, 0 );
			return CRIFFParser::ERET::ER_EOF;
		}
		nOffset += 4;
		OSStatsSet( GetReadPos() );
		if ( nCount1++ < Settings.nTraceMoviEntries || nSize > 1000000 )
			htitmp = OSNodeCreate( hti, GetReadPos() - RIFF_CHUNKHEADERSIZE, "'movi' Entry #" + ToString( nCount1 ), fcc, nSize + RIFF_CHUNKHEADERSIZE );

		if ( nReadFileMoviPos + nOffset + nSize > GetReadFileSize() ) {
			OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "File ends prematurely!" );
			goto w3; // search for another frame
		}
		if ( (GetReadPos() & 0x01) != 0 ) {
			if ( nCount5++ < Settings.nTraceMoviEntries ) {
				if ( nCount1 >= Settings.nTraceMoviEntries ) 
					htitmp = OSNodeCreate( hti, GetReadPos() - RIFF_CHUNKHEADERSIZE, "'movi' Entry #" + ToString( nCount1 ), fcc, nSize + RIFF_CHUNKHEADERSIZE );
				OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Frame starts at odd position!" );
			}
		}

		if ( nOffset + nSize > nChunkSize ) {
			if ( !Settings.bForceChunkSize ) {
				OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Frame Size (" + ToString( nSize ) + ") greater Chunk Size (" + ToString( nChunkSize - nOffset ) + "), Frame ignored!" );
				goto w3; // search for another frame
			} else
				OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Frame Size (" + ToString( nSize ) + ") greater Chunk Size (" + ToString( nChunkSize - nOffset ) + "), recovering Frame!" );
		}

		if ( HIFCC(fcc) == HIFCC(FCC('ix##')) ) { // ODML Index, Caution "ix##"
			WORD nStream = LOFCC_NUM(fcc);
			if ( nStream >= m_pAVIDesc->GetStreamCount() ) {
				if ( nCount5++ < Settings.nTraceMoviEntries ) {
					if ( nCount1 > Settings.nTraceMoviEntries )
						htitmp = OSNodeCreate( hti, GetReadPos() - RIFF_CHUNKHEADERSIZE, "'movi' Entry #" + ToString( nCount1 ), fcc, nSize + RIFF_CHUNKHEADERSIZE );
					OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_ERROR, "Stream Number greater than defined Streams!" );
					if ( !ReadSeekFwdDump( nSize, htitmp ) ) return CRIFFParser::ERET::ER_EOF;
				} else
					if ( !ReadSeekFwdDump( nSize ) ) return CRIFFParser::ERET::ER_EOF;
				goto w;
			}

			QWORD nFilePos = GetReadPos();
			AVIMetaIndex* mi = (AVIMetaIndex*)new BYTE[std::max<DWORD>( nSize, 24 )]();
			if ( !ReadBytes( mi, nSize, hti ) ) {
				delete[] (BYTE*)mi;
				return CRIFFParser::ERET::ER_EOF;
			}
			if ( !ClampMetaIndex( mi, nSize ) )
				OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Index entries exceed the chunk size, truncated!" );

			AVIStreamHeader* pash = m_pAVIDesc->m_vpAVIStreamHeader[nStream];
			pash->mFOURCCCounter[fcc].frames++;
			if ( nSize == 0 )
				pash->mFOURCCCounter[fcc].droppedframes++;
			pash->mFOURCCCounter[mi->dwChunkId].odmlindex += mi->nEntriesInUse;

			if ( nCount4++ < Settings.nTraceMoviEntries ) {
				if ( nCount1 > Settings.nTraceMoviEntries )
					htitmp = OSNodeCreate( hti, nFilePos - RIFF_CHUNKHEADERSIZE, "'movi' Entry #" + ToString( nCount1 ), fcc, nSize + RIFF_CHUNKHEADERSIZE );
				RIFFParseIndxChunk( htitmp, mi, nFilePos, nSize, nStream, false );
			}
			if ( Settings.nFastmodeCount == 0 )
				VerifyStdIndex( mi, nSize, nFilePos - RIFF_CHUNKHEADERSIZE, nStream, true );
			if ( Settings.bCheckIndex ) {
				for ( DWORD i = 0; i < mi->nEntriesInUse; ++i ) {
					if ( mi->wLongsPerEntry == sizeof( mi->StandardIndex.aIndex[0] ) / sizeof( DWORD ) ) { // 2
						mvAVIINDEXENTRIES::iterator pI = m_pAVIDesc->m_mvpIndexEntries.find( mi->dwChunkId );
						if ( pI != m_pAVIDesc->m_mvpIndexEntries.end() ) {
							AVIIndexEntry* pie = new AVIIndexEntry( nSegment, mi, i, nReadFileMoviPos );
							pI->second->push_back( pie );
						} else {
							std::pair<DWORD, vAVIINDEXENTRIES*> p;
							p.first = mi->dwChunkId;
							p.second = new vAVIINDEXENTRIES;
							p.second->reserve( mi->nEntriesInUse ); // ... zu wenig ...
							AVIIndexEntry* pie = new AVIIndexEntry( nSegment, mi, i, nReadFileMoviPos );
							p.second->push_back( pie );
							m_pAVIDesc->m_mvpIndexEntries.insert( p );
						}
					} 
				}
			}
			delete[] (BYTE*)mi;
		} else { // !='ix##'
			WORD nStream;
			if ( ISLOFCC_NUM(fcc) ) // 'xx##'
				nStream = LOFCC_NUM(fcc);
			else
				nStream = HIFCC_NUM(fcc);
			if ( nStream >= m_pAVIDesc->GetStreamCount() ) {
				if ( nCount5++ < Settings.nTraceMoviEntries ) {
					if ( nCount1 > Settings.nTraceMoviEntries )
						htitmp = OSNodeCreate( hti, GetReadPos() - RIFF_CHUNKHEADERSIZE, "'movi' Entry #" + ToString( nCount1 ), fcc, nSize + RIFF_CHUNKHEADERSIZE );
					OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_ERROR, "Stream Number greater than defined Streams!" );
					if ( !ReadSeekFwdDump( nSize, htitmp ) ) return CRIFFParser::ERET::ER_EOF;
				} else
					if ( !ReadSeekFwdDump( nSize ) ) return CRIFFParser::ERET::ER_EOF;
				goto w;
			}
			AVIStreamHeader* pash = m_pAVIDesc->m_vpAVIStreamHeader[nStream];
			if ( nSize > pash->nMaxElementSize )
				pash->nMaxElementSize = nSize;
			m_nSizePayload += nSize;
			pash->mFOURCCCounter[fcc].frames++;
			if ( nSize == 0 )
				pash->mFOURCCCounter[fcc].droppedframes++;
			BYTE nFrameType = AVI_FT_UNKNOWN;
			DWORD nFrameNo = 0;
			if ( Settings.nFastmodeCount == 0 )
				TrackMoviChunk( fcc, nSize, GetReadPos() - RIFF_CHUNKHEADERSIZE, nCount1 );

			if ( LOFCC(fcc) == LOFCC(FCC('##ix')) ) { // OpenDML Timecode, or false 'ix##' entries
				QWORD nFilePos = GetReadPos();
				AVIMetaIndex* mi = (AVIMetaIndex*)new BYTE[std::max<DWORD>( nSize, 24 )]();
				if ( !ReadBytes( mi, nSize, hti ) )  {
					delete[] (BYTE*)mi;
					return CRIFFParser::ERET::ER_EOF; 
				}
				if ( !ClampMetaIndex( mi, nSize ) )
					OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Index entries exceed the chunk size, truncated!" );

				pash->mFOURCCCounter[mi->dwChunkId].odmlindex += mi->nEntriesInUse;

				if ( nCount4++ < Settings.nTraceMoviEntries ) {
					if ( nCount1 > Settings.nTraceMoviEntries ) 
						htitmp = OSNodeCreate( hti, nFilePos - RIFF_CHUNKHEADERSIZE, "'movi' Entry #" + ToString( nCount1 ), fcc, nSize + RIFF_CHUNKHEADERSIZE );
					if (  mi->wLongsPerEntry == sizeof( mi->StandardIndex.aIndex[0] ) / sizeof( DWORD ) ) { // 2 AVI_INDEX_OF_CHUNKS
						OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_WARNING, "Should presumably be 'ix##'" );
					}
					RIFFParseIndxChunk( htitmp, mi, nFilePos, nSize, nStream, false );
				}
				if ( Settings.nFastmodeCount == 0 )
					VerifyStdIndex( mi, nSize, nFilePos - RIFF_CHUNKHEADERSIZE, nStream, true );

				if ( Settings.bCheckIndex ) {
					for ( DWORD i = 0; i < mi->nEntriesInUse; ++i ) {
						if ( mi->wLongsPerEntry == sizeof( mi->StandardIndex.aIndex[0] ) / sizeof( DWORD ) ) { // 2, AVI_INDEX_OF_CHUNKS
							mvAVIINDEXENTRIES::iterator pI = m_pAVIDesc->m_mvpIndexEntries.find( mi->dwChunkId );
							if ( pI != m_pAVIDesc->m_mvpIndexEntries.end() )
								pI->second->push_back( new AVIIndexEntry( nSegment, mi, i, nReadFileMoviPos ) );
							else {
								std::pair<DWORD, vAVIINDEXENTRIES*> p;
								p.first = mi->dwChunkId;
								p.second = new vAVIINDEXENTRIES;
								p.second->reserve( mi->nEntriesInUse ); // ... zu wenig...
								p.second->push_back( new AVIIndexEntry( nSegment, mi, i, nReadFileMoviPos ) );
								m_pAVIDesc->m_mvpIndexEntries.insert( p );
							}
						}
					}
				}
				delete[] (BYTE*)mi;
				goto w;
			}

			switch ( pash->m_AVIStrhChunk.fccType ) {
			case FCC('iavs'):
			case FCC('vids'): {
				AVIVideoInit( pash );
				DWORD nVidRead = 0;
				const bool bFrameChunk = (LOFCC(fcc) == LOFCC(FCC('##dc')) || LOFCC(fcc) == LOFCC(FCC('##db')));
				if ( bFrameChunk )
					nFrameNo = pash->m_Analysis.nVideoChunks++;
				const bool bClassify = Settings.bCheckIndex && Settings.nFastmodeCount == 0 && bFrameChunk && nFrameNo < AVI_MAX_FRAMETYPES;
				if ( LOFCC(fcc) == LOFCC(FCC('##wb')) || LOFCC(fcc) == LOFCC(FCC('##tx')) ) {
					if ( !ReadSeekFwdDump( nSize, (Settings.nVerbosity >= 6 && nCount1 <= Settings.nTraceMoviEntries ? hti : 0) ) ) return CRIFFParser::ERET::ER_EOF;
					if ( pash->m_AVIStrhChunk.fccType != FCC('auds') ) {
						if ( nCount5++ < Settings.nTraceMoviEntries ) {
							if ( nCount1 > Settings.nTraceMoviEntries )
								htitmp = OSNodeCreate( hti, GetReadPos() - RIFF_CHUNKHEADERSIZE, "'movi' Entry #" + ToString( nCount1 ), fcc, nSize + RIFF_CHUNKHEADERSIZE );
							OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_ERROR, "Audio chunk in Video Stream found!" );
						}
						// TODO ignore, change....
					}
				} else if ( LOFCC(fcc) == LOFCC(FCC('##pc')) ) { // PaletteChange
					AVIPALCHANGE *pc = (AVIPALCHANGE *)new BYTE[std::max<DWORD>( nSize, (DWORD)(sizeof( AVIPALCHANGE ) + 256 * sizeof( my::PALETTEENTRY )) )](); // max size
					if ( !ReadBytes( pc, nSize, hti ) ) {
						delete[] (BYTE*)pc;
						return CRIFFParser::ERET::ER_EOF;
					}
					if ( nCount3++ < Settings.nTraceMoviEntries ) {
						if ( nCount1 > Settings.nTraceMoviEntries ) 
							htitmp = OSNodeCreate( hti, GetReadPos() - RIFF_CHUNKHEADERSIZE, "'movi' Entry #" + ToString( nCount1 ), fcc, nSize + RIFF_CHUNKHEADERSIZE );
						RIFFDumpAvi_MoviPALChangeEntry( htitmp, pc, nSize );
					}
					{
						AVIStreamHeader::Analysis& ap = pash->m_Analysis;
						++ap.nPalChanges;
						const std::string sPalErr = AVICheckPalChange( reinterpret_cast<const BYTE*>( pc ), nSize );
						if ( !sPalErr.empty() && ap.plPal.Add() )
							ap.plPal.vExamples.push_back( "chunk #" + ToString( nCount1 ) + " at " + AVIHex64( GetReadPos() - nSize - RIFF_CHUNKHEADERSIZE ) + ": " + sPalErr );
					}
					m_bPaletteChange = true;
					delete[] (BYTE*)pc;
					break; 
#if 0
				}
				else if ( Settings.bConvertType1to2 ) {
					BYTE* pAudio;
					DWORD nAudioSize;
					ExtractAudioFromDVFrame( hti, nSize, &pAudio, nAudioSize );
					m_pAVIDesc->m_vpFrameEntries.push_back( new AVIFrameEntry( nSegment, FCC('01wb'), nAudioSize, pAudio ) ); 
					m_pAVIDesc->m_vpAVIStreamHeader[1]->mFOURCCCounter[FCC('01wb')].frames++; // ...
#endif
				} else if ( !m_pAVIDesc->m_pDVFrameSample && (pash->m_AVIStrhChunk.fccHandler == FCC('dvsd') || pash->m_AVIStrhChunk.fccHandler == FCC('dv25') || pash->m_AVIStrhChunk.fccHandler == FCC('dv50')) ) {
					BYTE* pFrame = new BYTE[nSize]; 
					if ( !ReadBytes( pFrame, nSize, htitmp ) ) return CRIFFParser::ERET::ER_EOF;
					if ( Settings.nVerbosity >= 6 )
						DumpBytes( pFrame, nSize, htitmp );
					if ( Settings.nVerbosity >= 2 )
						RIFFDumpAvi_DVPayload( htitmp, nSize, pFrame );
					m_pAVIDesc->m_pDVFrameSample = new DVFRAMEINFO;
					Sample_DVPayload( htitmp, m_pAVIDesc->m_pDVFrameSample, nSize, pFrame );
					delete[] pFrame;
				} else if ( Settings.nVerbosity >= 2 && nCount1 <= Settings.nTraceMoviEntries 
						&& (pash->m_AVIStrhChunk.fccHandler == FCC('dvsd') || pash->m_AVIStrhChunk.fccHandler == FCC('dv25') || pash->m_AVIStrhChunk.fccHandler == FCC('dv50')) ) {
					BYTE* pFrame = new BYTE[nSize]; 
					if ( !ReadBytes( pFrame, nSize, htitmp ) ) return CRIFFParser::ERET::ER_EOF;
					if ( Settings.nVerbosity >= 6 )
						DumpBytes( pFrame, nSize, htitmp );
					RIFFDumpAvi_DVPayload( htitmp, nSize, pFrame );
					delete[] pFrame;
				} else if ( pash->m_Analysis.bXsub && nSize > 0 ) { // DivX XSUB bitmap subtitle
					const DWORD nSubRead = std::min<DWORD>( nSize, 1024 );
					BYTE* pSub = new BYTE[(size_t)nSubRead + 8]();
					if ( !ReadBytes( pSub, nSubRead, hti ) || (nSize > nSubRead && !ReadSeekFwdDump( nSize - nSubRead )) ) {
						delete[] pSub;
						return CRIFFParser::ERET::ER_EOF;
					}
					const bool bTraced = (nCount1 <= Settings.nTraceMoviEntries || nSize > 1000000);
					AnalyzeXsubChunk( bTraced ? htitmp : hti, pash, pSub, nSubRead, nSize, nCount1, GetReadPos() - nSize - RIFF_CHUNKHEADERSIZE, bTraced );
					delete[] pSub;
				} else if ( AVIVideoNeedsPayload( pash, nSize, bClassify, nVidRead ) ) { // shared codec module (MPEG-4 ASP, H.264, ...), MJPEG payload analysis
					const DWORD nVidTail = AVIVideoTail( pash, nSize, nVidRead );
					BYTE* pFrame = new BYTE[(size_t)nVidRead + nVidTail + 8]();
					if ( (nVidRead > 0 && !ReadBytes( pFrame, nVidRead, hti )) || (nSize > nVidRead + nVidTail && !ReadSeekFwdDump( nSize - nVidRead - nVidTail ))
						|| (nVidTail > 0 && !ReadBytes( pFrame + nVidRead, nVidTail, hti )) ) {
						delete[] pFrame;
						return CRIFFParser::ERET::ER_EOF;
					}
					const bool bTraced = (nCount1 <= Settings.nTraceMoviEntries || nSize > 1000000);
					if ( Settings.nVerbosity >= 6 && bTraced )
						DumpBytes( pFrame, nVidRead, htitmp );
					nFrameType = AnalyzeVideoChunk( bTraced ? htitmp : hti, pash, pFrame, nVidRead, pash->GetCounterFrames(), bTraced, nSize, std::span<const BYTE>( pFrame + nVidRead, nVidTail ) );
					delete[] pFrame;
				} else if ( Settings.nVerbosity >= 2 && nCount1 <= Settings.nTraceMoviEntries 
						&& pash->m_AVIStrhChunk.fccHandler == FCC('divx') ) { // DivX
							ParseMP4Frame( htitmp, nSize );
				} else
					if ( !ReadSeekFwdDump( nSize, (Settings.nVerbosity >= 6 && nCount1 <= Settings.nTraceMoviEntries ? htitmp : 0) ) ) return CRIFFParser::ERET::ER_EOF;
				if ( bFrameChunk ) {
					AVIStreamHeader::Analysis& av = pash->m_Analysis;
					if ( nSize == 0 ) {
						nFrameType = AVI_FT_NOTCODED;
						if ( av.plDropped.Add() )
							av.plDropped.vExamples.push_back( "chunk #" + ToString( nCount1 ) + ", frame #" + ToString( nFrameNo ) + ", stream time " + AVIMsText( AVIStreamTime( pash->m_AVIStrhChunk, (double)nFrameNo ) ) + ", at " + AVIHex64( GetReadPos() - RIFF_CHUNKHEADERSIZE ) );
					} else if ( nFrameType == AVI_FT_UNKNOWN && av.bIntraCodec )
						nFrameType = AVI_FT_KEY;
					if ( nFrameNo < AVI_MAX_FRAMETYPES )
						++av.nFrameTypes[nFrameType];
					else
						nFrameType = AVI_FT_UNKNOWN;
				}
				break; }
			case FCC('auds'): { // Audio: '##wb'
				if ( nSize > 0 && LOFCC(fcc) == LOFCC(FCC('##wb')) && AVIAudioNeedsPayload( pash ) ) { // decode the first frame header (MPEG audio, AC-3, DTS)
					BYTE* pAudio = new BYTE[(size_t)nSize + 8]();
					if ( !ReadBytes( pAudio, nSize, hti ) ) {
						delete[] pAudio;
						return CRIFFParser::ERET::ER_EOF;
					}
					const bool bTraced = (nCount1 <= Settings.nTraceMoviEntries || nSize > 1000000);
					if ( Settings.nVerbosity >= 6 && bTraced )
						DumpBytes( pAudio, nSize, htitmp );
					if ( !pash->m_Analysis.bFirstAudioChecked )
						AnalyzeAudioChunk( bTraced ? htitmp : hti, pash, pAudio, nSize );
					AVIStreamHeader::Analysis& a = pash->m_Analysis;
					if ( const codec::EAudio eAudio = codec::AudioFromWaveTag( AVIEffectiveAudioTag( pash->m_AVIStrfChunk.data.pwf, pash->m_AVIStrfChunk.m_size ) ); codec::IsSyncAudio( eAudio ) ) {
						if ( !a.pAudio )
							a.pAudio = codec::CreateAudioStream( eAudio );
						a.pAudio->Stream( std::span<const BYTE>( pAudio, nSize ) );
						a.nAudioRead += nSize;
					}
					delete[] pAudio;
				} else
					if ( !ReadSeekFwdDump( nSize, (Settings.nVerbosity >= 6 && nCount1 <= Settings.nTraceMoviEntries ? htitmp : 0) ) ) return CRIFFParser::ERET::ER_EOF;
				if ( LOFCC(fcc) != LOFCC(FCC('##wb')) ) {
					if ( nCount5++ < Settings.nTraceMoviEntries ) {
						if ( nCount1 > Settings.nTraceMoviEntries )
							htitmp = OSNodeCreate( hti, GetReadPos() - RIFF_CHUNKHEADERSIZE, "'movi' Entry #" + ToString( nCount1 ), fcc, nSize + RIFF_CHUNKHEADERSIZE );
						OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_ERROR, "Unexpected chunk in Audio Stream found!" );
					}
					// TODO ignore, change....
				}
				pash->nStreamSize += nSize;
				break; }
			case FCC('txts'): { // Text: '##tx', '##db'
				if ( LOFCC(fcc) != LOFCC(FCC('##tx')) && LOFCC(fcc) != LOFCC(FCC('##db')) && LOFCC(fcc) != LOFCC(FCC('##dc')) ) {
					TRACE3( "%s (%s): Unexpected FCC %s.\n", __FUNCTION__, m_sIFilename.c_str(), FCCToString( fcc ).c_str() );
				}
				BYTE *pst = new BYTE[nSize]; // max size
				if ( !ReadBytes( pst, nSize, hti ) ) 
					return CRIFFParser::ERET::ER_EOF;
				if ( nSize >= 5 && memcmp( pst, "GAB2", 5 ) == 0 ) { // GAB2 subtitle (VirtualDubMod/DivX)
					if ( !(nCount1 <= Settings.nTraceMoviEntries || nSize > 1000000) )
						htitmp = OSNodeCreate( hti, GetReadPos() - nSize - RIFF_CHUNKHEADERSIZE, "'movi' Entry #" + ToString( nCount1 ), fcc, nSize + RIFF_CHUNKHEADERSIZE );
					DumpGAB2Chunk( htitmp, pash, (const BYTE*)pst, nSize );
					++nCount3;
				} else if ( nCount3++ < Settings.nTraceMoviEntries ) {
					if ( nCount1 > Settings.nTraceMoviEntries ) 
						htitmp = OSNodeCreate( hti, GetReadPos() - RIFF_CHUNKHEADERSIZE, "'movi' Entry #" + ToString( nCount1 ), fcc, nSize + RIFF_CHUNKHEADERSIZE );
					if ( HIFCC_NUM(fcc) < m_pAVIDesc->GetStreamCount() && Settings.nVerbosity >= 1 )
						DumpBytes( pst, nSize, hti );
					else
						; // TODO unknown
				}
				delete[] (BYTE*)pst;
				break; }
			case FCC('mids'): { // Midi: '##??'
//				if (LOFCC(fcc) != LOFCC(FCC('##??')) ) { // ???????
//					; // TODO Unexpected
//				}
				BYTE *pst = new BYTE[nSize]; // max size
				if ( !ReadBytes( pst, nSize, hti ) ) 
					return CRIFFParser::ERET::ER_EOF;
				if ( nCount3++ < Settings.nTraceMoviEntries ) {
					if ( nCount1 > Settings.nTraceMoviEntries ) 
						htitmp = OSNodeCreate( hti, GetReadPos() - RIFF_CHUNKHEADERSIZE, "'movi' Entry #" + ToString( nCount1 ), fcc, nSize + RIFF_CHUNKHEADERSIZE );
					if ( HIFCC_NUM(fcc) < m_pAVIDesc->GetStreamCount() && Settings.nVerbosity >= 1 )
						DumpBytes( pst, nSize, hti );
				}
				delete[] (BYTE*)pst;
				break; }
			case FCC('subs'): { // DivX Subtitles: '##sb'
				if (LOFCC(fcc) != LOFCC(FCC('##sb')) ) { 
					TRACE3( "%s (%s): Unexpected FCC %s.\n", __FUNCTION__, m_sIFilename.c_str(), FCCToString( fcc ).c_str() );
				}
				DIVXSUBTITLESTREAM *pst = (DIVXSUBTITLESTREAM *)new BYTE[std::max<DWORD>( nSize, (DWORD)sizeof( DIVXSUBTITLESTREAM ) )](); // max size
				if ( !ReadBytes( pst, nSize, hti ) ) 
					return CRIFFParser::ERET::ER_EOF;
				if ( nSize >= 5 && memcmp( pst, "GAB2", 5 ) == 0 ) { // GAB2 subtitle (VirtualDubMod/DivX)
					if ( !(nCount1 <= Settings.nTraceMoviEntries || nSize > 1000000) )
						htitmp = OSNodeCreate( hti, GetReadPos() - nSize - RIFF_CHUNKHEADERSIZE, "'movi' Entry #" + ToString( nCount1 ), fcc, nSize + RIFF_CHUNKHEADERSIZE );
					DumpGAB2Chunk( htitmp, pash, (const BYTE*)pst, nSize );
					++nCount3;
				} else if ( nCount3++ < Settings.nTraceMoviEntries ) {
					if ( nCount1 > Settings.nTraceMoviEntries ) 
						htitmp = OSNodeCreate( hti, GetReadPos() - RIFF_CHUNKHEADERSIZE, "'movi' Entry #" + ToString( nCount1 ), fcc, nSize + RIFF_CHUNKHEADERSIZE );
					if ( HIFCC_NUM(fcc) < m_pAVIDesc->GetStreamCount() && m_pAVIDesc->m_vpAVIStreamHeader[HIFCC_NUM(fcc)]->m_AVIStrhChunk.fccType == FCC('subs') )
						RIFFDumpAvi_MoviSubtitleEntry( htitmp, pst, nSize, m_pAVIDesc->m_vpAVIStreamHeader[HIFCC_NUM(fcc)]->m_AVIStrfChunk.data.pst->mode );
					else
						; // TODO unknown
				}
				m_bHasSubtitles = true;
				delete[] (BYTE*)pst;
				break; }
			default:
				TRACE3( "%s (%s): Unexpected FCC %s.\n", __FUNCTION__, m_sIFilename.c_str(), FCCToString( fcc ).c_str() );
				BYTE *pst = new BYTE[nSize]; // max size
				if ( !ReadBytes( pst, nSize, hti ) ) 
					return CRIFFParser::ERET::ER_EOF;
				if ( nCount3++ < Settings.nTraceMoviEntries ) {
					if ( nCount1 > Settings.nTraceMoviEntries ) 
						htitmp = OSNodeCreate( hti, GetReadPos() - RIFF_CHUNKHEADERSIZE, "'movi' Entry #" + ToString( nCount1 ), fcc, nSize + RIFF_CHUNKHEADERSIZE );
					if ( Settings.nVerbosity >= 1 )
						DumpBytes( pst, nSize, hti );
					OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_WARNING, "Unknown Stream found!" );
				}
			}
			if ( Settings.bCheckIndex ) {
				AVIFrameEntry* pfe = new AVIFrameEntry( nSegment, fcc, nOffset - 4, nSize, GetReadPos() - nSize );
				pfe->m_nChunkNo = nCount1;
				pfe->m_nFrameNo = nFrameNo;
				pfe->m_nFrameType = nFrameType;
				m_pAVIDesc->m_vpFrameEntries.push_back( pfe ); 
			}
		}
w:		if ( (nOffset & 0x01) == 0 && !ReadAlign( nSize ) ) return CRIFFParser::ERET::ER_EOF;
		nOffset += nSize;
	}
	if ( Settings.nTraceMoviEntries > 0 && nCount1 > Settings.nTraceMoviEntries )
		OSNodeCreate( hti, GetReadPos() - RIFF_CHUNKHEADERSIZE - nSize, "'movi' Entry #" + ToString( nCount1 ), fcc, nSize + RIFF_CHUNKHEADERSIZE );
	if ( nOffset < nChunkSize ) {
		hti = OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Chunk Size mismatch!" );
		if ( /*!Settings.bForceChunkSize &&*/ !ReadSeekFwdDump( nChunkSize - nOffset, hti ) )
			return CRIFFParser::ERET::ER_EOF;
	}
	return CRIFFParser::ERET::ER_OK;
}

CRIFFParser::ERET CAVIParser::RIFFParseIndxChunk( int hti, const AVIMetaIndex *mi, QWORD nFilePos, DWORD nSize, WORD nStream, bool bHeader ) // ODML 'ix##' 'indx'
{
	if ( nStream >= m_pAVIDesc->GetStreamCount() /*|| LOFCC(mi->dwChunkId) != nStream*/ ) { // Hier prüfen, wenn best. Header-Index dann muss Stream passen
		OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Stream Number greater than defined Streams!" );
		m_nJunkSize += nSize;
		return CRIFFParser::ERET::ER_NOTCONSUMED;
	} 

	const long long nIndexJunk = (long long)nSize - 24 - (long long)sizeof( DWORD ) * mi->wLongsPerEntry * mi->nEntriesInUse;
	if ( (nSize - 24) % sizeof( DWORD ) || nIndexJunk < 0 || nSize > STDINDEXSIZE ) {
		OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Wrong Index size!" );
		TRACE3( "%s (%s): Wrong Index Size %u.\n", __FUNCTION__, m_sIFilename.c_str(), nSize );
	}

	if ( Settings.nTraceIndxEntries > 0 )
		RIFFDumpAvi_IndxChunk( hti, mi, nFilePos, nSize );

	if ( nIndexJunk > 0 )
		m_nJunkSize += (QWORD)nIndexJunk;
	return (RIFFCheckAvi_IndxChunk( hti, mi, bHeader ) ? CRIFFParser::ERET::ER_OK : CRIFFParser::ERET::ER_SIZE);
}

CRIFFParser::ERET CAVIParser::RIFFReadAvi_Idx1Chunk( int hti, DWORD nParentSize, QWORD nReadFileMoviPos ) const
{
DWORD nCount1 = 0, nCount2 = 0, nCount3 = 0;
int nSkew = 0;
int htitmp = 0;

	if ( !Settings.bCheckIndex || Settings.nTraceIdx1Entries == 0 ) {
		if ( !ReadSeekFwdDump( nParentSize ) )
			return CRIFFParser::ERET::ER_EOF;
		return CRIFFParser::ERET::ER_OK;
	}

	AVIINDEXENTRY ie;
	bool bAbsChecked = false;
	bool bFlag = false;
	while( nParentSize >= sizeof( AVIINDEXENTRY ) ) {
		if ( !ReadBytes( &ie, sizeof( AVIINDEXENTRY ), hti ) ) {
			OSNodeCreate( hti, GetReadPos(), "'idx1' Entry #" + ToString( nCount1 ), 0, 0 );
			return CRIFFParser::ERET::ER_EOF;
		}
		nParentSize -= sizeof( AVIINDEXENTRY ); 
		if ( !bAbsChecked && ie.ckid != FCC('rec ') && ie.ckid != FCC('RIFF') && ie.ckid != FCC('LIST') ) {
			bAbsChecked = true;
			if ( IsIdx1Absolute( &ie, nReadFileMoviPos ) ) {
				m_pAVIDesc->m_bIdx1Absolute = true;
				OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_WARNING, AVIIdx1AbsoluteMessage( nReadFileMoviPos ) );
			}
		}

		if ( nCount1++ < Settings.nTraceIdx1Entries ) {
			htitmp = OSNodeCreate( hti, GetReadPos() - sizeof( AVIINDEXENTRY ), "'idx1' Entry #" + ToString( nCount1 ), ie.ckid, sizeof( AVIINDEXENTRY ) );
			if ( (ie.dwFlags & AVIINDEXENTRY::AVIIF_KEYFRAME) != 0 )
				OSNodeAppendImportant( hti );
			RIFFDumpAvi_Idx1Entry( htitmp, &ie, nReadFileMoviPos, sizeof( AVIINDEXENTRY ) );
		}

		OSStatsSet( GetReadPos() );

		if ( ie.ckid == FCC('RIFF') ) {
			ReadSeek( -(int)sizeof( AVIINDEXENTRY ) ); 
			return CRIFFParser::ERET::ER_TOKEN_RIFF;
		}

		WORD nStream = HIFCC_NUM(ie.ckid);

		// Das hier stimmt noch nicht - Textstreams haben beliebige Namen?
		if ( ie.ckid != FCC('rec ') && nStream >= m_pAVIDesc->GetStreamCount() ) {
			if ( nCount1 > Settings.nTraceIdx1Entries ) {
				if ( nCount2 < Settings.nTraceIdx1Entries ) {
					htitmp = OSNodeCreate( hti, GetReadPos() - sizeof( AVIINDEXENTRY ), "'idx1' Entry #" + ToString( nCount1 ), ie.ckid, sizeof( AVIINDEXENTRY ) );
					if ( (ie.dwFlags & AVIINDEXENTRY::AVIIF_KEYFRAME) != 0 )
						OSNodeAppendImportant( hti );
					RIFFDumpAvi_Idx1Entry( htitmp, &ie, nReadFileMoviPos, sizeof( AVIINDEXENTRY ) );
				}
			}
			if ( nCount2++ < Settings.nTraceIdx1Entries )
				OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_ERROR, "Stream Number greater than defined Streams!" );
			continue;
		} 

		if ( (ie.dwFlags & AVIINDEXENTRY::AVIIF_LIST) != 0 && ie.ckid != FCC('rec ') ) {
			ie.dwFlags &= ~AVIINDEXENTRY::AVIIF_LIST;
//			m_nCountOldIndexRec++; pash->nCountOldIndexRec
			if ( nCount1 > Settings.nTraceIdx1Entries ) {
				if ( nCount2 < Settings.nTraceIdx1Entries ) {
					htitmp = OSNodeCreate( hti, GetReadPos() - sizeof( AVIINDEXENTRY ), "'idx1' Entry #" + ToString( nCount1 ), ie.ckid, sizeof( AVIINDEXENTRY ) );
					if ( (ie.dwFlags & AVIINDEXENTRY::AVIIF_KEYFRAME) != 0 )
						OSNodeAppendImportant( hti );
					RIFFDumpAvi_Idx1Entry( htitmp, &ie, nReadFileMoviPos, sizeof( AVIINDEXENTRY ) );
				}
			}
			if ( nCount2++ < Settings.nTraceIdx1Entries )
				OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_ERROR, "Entry marked as AVIIF_LIST, but is not 'rec '!" );
		} else if ( ie.ckid == FCC('rec ') ) {
			if ( (ie.dwFlags & AVIINDEXENTRY::AVIIF_LIST) == 0 ) {
				ie.dwFlags |= AVIINDEXENTRY::AVIIF_LIST;
				if ( nCount1 > Settings.nTraceIdx1Entries ) {
					if ( nCount2 < Settings.nTraceIdx1Entries ) {
						htitmp = OSNodeCreate( hti, GetReadPos() - sizeof( AVIINDEXENTRY ), "'idx1' Entry #" + ToString( nCount1 ), ie.ckid, sizeof( AVIINDEXENTRY ) );
						if ( (ie.dwFlags & AVIINDEXENTRY::AVIIF_KEYFRAME) != 0 )
							OSNodeAppendImportant( hti );
						RIFFDumpAvi_Idx1Entry( htitmp, &ie, nReadFileMoviPos, sizeof( AVIINDEXENTRY ) );
					}
				}
				if ( nCount2++ < Settings.nTraceIdx1Entries )
					OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_ERROR, "'rec ' Entry not marked as AVIIF_LIST!" );
			}
		} else {
			AVIStreamHeader* pash = (nStream >= m_pAVIDesc->GetStreamCount() ? nullptr : m_pAVIDesc->m_vpAVIStreamHeader[nStream]);
			if ( pash ) {
				pash->mFOURCCCounter[ie.ckid].oldindex++;
				if ( (ie.dwFlags & AVIINDEXENTRY::AVIIF_KEYFRAME) != 0 )
					pash->mFOURCCCounter[ie.ckid].keyframes++;
				if ( ie.dwChunkLength == 0 )
					pash->mFOURCCCounter[ie.ckid].droppedframes++;
			}

			if ( LOFCC(ie.ckid) == LOFCC(FCC('##pc')) ) {
				if ( nCount3++ < Settings.nTraceIdx1Entries && nCount1 > Settings.nTraceIdx1Entries )  {
					htitmp = OSNodeCreate( hti, GetReadPos() - sizeof( AVIINDEXENTRY ), "'idx1' Entry #" + ToString( nCount1 ), ie.ckid, sizeof( AVIINDEXENTRY ) );
					if ( (ie.dwFlags & AVIINDEXENTRY::AVIIF_KEYFRAME) != 0 )
						OSNodeAppendImportant( hti );
					RIFFDumpAvi_Idx1Entry( htitmp, &ie, nReadFileMoviPos, sizeof( AVIINDEXENTRY ) );
				}
			}
		} 

		if ( Settings.bCheckIndex && m_pAVIDesc->m_vpFrameEntries.size() > 0 && (ie.dwFlags & AVIINDEXENTRY::AVIIF_LIST) == 0 && (Settings.nFastmodeCount == 0 || nCount1 < Settings.nFastmodeCount) ) {
			if ( !bFlag ) {
				if ( ie.dwChunkOffset - nReadFileMoviPos == m_pAVIDesc->m_vpFrameEntries.front()->m_nOffset )
					nSkew = (int)(nReadFileMoviPos - RIFF_CHUNKHEADERSIZE);
				else if ( ie.dwChunkOffset == m_pAVIDesc->m_vpFrameEntries.front()->m_nOffset )
					nSkew = -RIFF_CHUNKHEADERSIZE;
				else if ( ie.dwChunkOffset < m_pAVIDesc->m_vpFrameEntries.front()->m_nOffset || (ie.dwChunkOffset > nReadFileMoviPos && ie.dwChunkOffset - nReadFileMoviPos < m_pAVIDesc->m_vpFrameEntries.front()->m_nOffset) ) // Skip idx1 entries for indx entries
					continue;
				else {
// #pragma omp parallel for // break not allowd
					for ( DWORD i = 0; i < m_pAVIDesc->m_vpFrameEntries.size(); ++i ) {
						if ( ie.dwChunkOffset - nReadFileMoviPos == m_pAVIDesc->m_vpFrameEntries[i]->m_nOffset ) {
							nSkew = (int)(nReadFileMoviPos - RIFF_CHUNKHEADERSIZE);
							bFlag = true;
							break;
						} else if ( ie.dwChunkOffset == m_pAVIDesc->m_vpFrameEntries[i]->m_nOffset ) {
							nSkew = -RIFF_CHUNKHEADERSIZE;
							bFlag = true;
							break;
						} else if ( (ie.dwChunkOffset > nReadFileMoviPos && ie.dwChunkOffset - nReadFileMoviPos < m_pAVIDesc->m_vpFrameEntries[i]->m_nOffset) || ie.dwChunkOffset < m_pAVIDesc->m_vpFrameEntries[i]->m_nOffset )
							break;
					}
					if ( !bFlag ) {
						if ( nCount1 > Settings.nTraceIdx1Entries ) {
							if ( nCount2 < Settings.nTraceIdx1Entries ) {
								htitmp = OSNodeCreate( hti, GetReadPos() - sizeof( AVIINDEXENTRY ), "'idx1' Entry #" + ToString( nCount1 ), ie.ckid, sizeof( AVIINDEXENTRY ) );
								if ( (ie.dwFlags & AVIINDEXENTRY::AVIIF_KEYFRAME) != 0 )
									OSNodeAppendImportant( hti );
								RIFFDumpAvi_Idx1Entry( htitmp, &ie, nReadFileMoviPos, sizeof( AVIINDEXENTRY ) );
							}
						}
						if ( nCount2++ < Settings.nTraceIdx1Entries )
							OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_ERROR, "Unknown Skew for Offset!" );
						bFlag = true;
						continue;
					}
				}
				bFlag = true;
			}
			if ( !m_pAVIDesc->m_bIdx1Absolute && nSkew == (int)(nReadFileMoviPos - RIFF_CHUNKHEADERSIZE) ) {
				m_pAVIDesc->m_bIdx1Absolute = true;
				OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_WARNING, AVIIdx1AbsoluteMessage( nReadFileMoviPos ) );
			}
			mvAVIINDEXENTRIES::iterator pI = m_pAVIDesc->m_mvpIndexEntries.find( ie.ckid );
			if ( pI != m_pAVIDesc->m_mvpIndexEntries.end() )
				pI->second->push_back( new AVIIndexEntry( &ie, nSkew, nReadFileMoviPos ) );
			else {
				std::pair<DWORD, vAVIINDEXENTRIES*> p;
				p.first = ie.ckid;
				p.second = new vAVIINDEXENTRIES;
				p.second->reserve( nParentSize / sizeof( AVIINDEXENTRY ) );
				p.second->push_back( new AVIIndexEntry( &ie, nSkew, nReadFileMoviPos ) );
				m_pAVIDesc->m_mvpIndexEntries.insert( p );
			}
		}
	}
	if ( Settings.nTraceIdx1Entries > 0 && nCount1 > Settings.nTraceIdx1Entries ) {
		htitmp = OSNodeCreate( hti, GetReadPos() - sizeof( AVIINDEXENTRY ), "'idx1' Entry #" + ToString( nCount1 ), ie.ckid, sizeof( AVIINDEXENTRY ) );
		if ( (ie.dwFlags & AVIINDEXENTRY::AVIIF_KEYFRAME) != 0 )
			OSNodeAppendImportant( hti );
		RIFFDumpAvi_Idx1Entry( htitmp, &ie, nReadFileMoviPos, sizeof( AVIINDEXENTRY ) );
	}
	if ( nParentSize > 0 ) {
		hti = OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Chunk Size mismatch!" );
		if ( !Settings.bForceChunkSize && !ReadSeekFwdDump( nParentSize, hti ) )
			return CRIFFParser::ERET::ER_EOF;
	}
	return CRIFFParser::ERET::ER_OK;
}

bool CAVIParser::RIFFReadAvi_MoviChunkSearchFCC( int hti, DWORD nChunkSize, FOURCC& fcc, DWORD& nOffset )
{
DWORD n = 0;
bool bRet = false;
	
	DWORD nOffsetOrg = nOffset;

	if ( nOffset >= 7 ) {
		ReadSeek( -7, true );
		nOffset -= 7;
		nChunkSize += 7;
	}
	nChunkSize = (DWORD)std::min<QWORD>( nChunkSize, nOffset + GetReadFileSize() - GetReadPos() );
	QWORD nPos = GetReadPos();
	hti = OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Garbled Data found!" );

	fcc = 0;
	BYTE* p = new BYTE[512*1024];
	for ( ;; ) {
		DWORD nSize = std::min<DWORD>( 512*1024, nChunkSize - (n + nOffset) );
		const BYTE* t = p;
		if ( nSize == 0 ) {
			bRet = (GetReadFileSize() != GetReadPos()); // return "found", when eveything searched and nothing found and not at end of file
			goto x;
		}
		if ( !ReadBytes( p, nSize, 0, false ) ) {
			bRet = false;
			goto x;
		}
		OSStatsSet( GetReadPos() );
		while ( nSize-- ) {
			if ( n + nOffset >= nChunkSize )
				goto x;
			fcc >>= 8;
			fcc |= *t++ << 24;
			++n;
			if ( ISFCC_VALID(fcc) && (nOffset + n + 4 != nOffsetOrg) ) {
				bRet = true;
				goto x;
			}
		}
	}
x:	delete[] p;
	SetReadPos( nPos + n );
	ReadAddTotalBytes( (QWORD)n );
	
	if ( bRet && ISFCC_VALID(fcc) ) 
		OSNodeCreate( hti, GetReadPos() - 4, "Recovered (S:Offset)", fcc, n + 4 );
	else
		OSNodeCreate( hti, GetReadPos() - 4, "Unrecoverable" );
	nOffset += n;
	m_nJunkSize += n;
	return bRet;
}


void CAVIParser::RIFFDumpAvi_AvihHeader( int hti, const AVIMAINHEADER* mh, DWORD nSize ) const
{
std::string s;
int htitmp;

	if ( nSize != sizeof( AVIMAINHEADER ) )
		OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_WARNING, "Unknown Token Size, expected " + ToString( sizeof( AVIMAINHEADER ) ) + "!" );
	s = "00 microsec/Frame: " + ToString( mh->dwMicroSecPerFrame );
	OSNodeCreateValue( hti, s );
	if ( Settings.nVerbosity >= 2 ) {
	s = "04 Max Bytes/sec: " + ToString( mh->dwMaxBytesPerSec );
	OSNodeCreateValue( hti, s );
	}
	if ( Settings.nVerbosity >= 2 ) {
	s = "08 Padding Granularity: " + ToString( mh->dwPaddingGranularity );
	OSNodeCreateValue( hti, s );
	}
	s = "12 Flags: 0x" + ToHexString( mh->dwFlags );
	htitmp = OSNodeCreateValue( hti, s );
	OSNodeCreateValue( htitmp, "HasIndex", (mh->dwFlags & AVIMAINHEADER::AVIF_HASINDEX) != 0 );
	OSNodeCreateValue( htitmp, "MustUseIndex", (mh->dwFlags & AVIMAINHEADER::AVIF_MUSTUSEINDEX) != 0 );
	OSNodeCreateValue( htitmp, "IsInterleaved", (mh->dwFlags & AVIMAINHEADER::AVIF_ISINTERLEAVED) != 0 );
	OSNodeCreateValue( htitmp, "WasCaptureFile", (mh->dwFlags & AVIMAINHEADER::AVIF_WASCAPTUREFILE) != 0 ); // Interleaving may be weird
	OSNodeCreateValue( htitmp, "Copyrighted", (mh->dwFlags & AVIMAINHEADER::AVIF_COPYRIGHTED) != 0 );
	OSNodeCreateValue( htitmp, "TrustCKType", (mh->dwFlags & AVIMAINHEADER::AVIF_TRUSTCKTYPE) != 0 ); // für OpenDML Index, Keyframe-Falg gültig oder nicht...
	s = "16 Total Frames: " + ToString( mh->dwTotalFrames );
	OSNodeCreateValue( hti, s ); 
	if ( mh->dwTotalFrames == 0 )
		OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "dwTotalFrames may not be 0!" );
	s = "20 Initial Frames: " + ToString( mh->dwInitialFrames );
	OSNodeCreateValue( hti, s );
	s = "24 Streams: " + ToString( mh->dwStreams );
	OSNodeCreateValue( hti, s );
	if ( mh->dwStreams == 0 || mh->dwStreams > 16 )
		OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "dwStreams may not be 0 or possibly greater 16!" );
	if ( Settings.nVerbosity >= 2 ) {
	s = "28 Suggested Buffer Size: " + ToString( mh->dwSuggestedBufferSize );
	OSNodeCreateValue( hti, s );
	}
	s = "32 Width: " + ToString( mh->dwWidth );
	OSNodeCreateValue( hti, s );
	if ( (int)m_pAVIDesc->m_AVIMainHeader.dwHeight < 16 || (int)m_pAVIDesc->m_AVIMainHeader.dwHeight > 4096 )
		OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_WARNING, "Height out of range (16 - 4096)!" );
	s = "36 Height: " + ToString( mh->dwHeight );
	htitmp = OSNodeCreateValue( hti, s );
	if ( (int)m_pAVIDesc->m_AVIMainHeader.dwWidth < 16 || (int)m_pAVIDesc->m_AVIMainHeader.dwWidth > 4096 )
		OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_WARNING, "Width out of range (16 - 4096)!" );
	if ( Settings.nVerbosity >= 2 && (mh->dwReserved[0] || mh->dwReserved[1] || mh->dwReserved[2] || mh->dwReserved[3]) ) {
		s = "40 Reserved1 (TimeScale): " + ToString( mh->dwReserved[0] );
		OSNodeCreateValue( hti, s );
		s = "44 Reserved2 (DataRate): " + ToString( mh->dwReserved[1] );
		OSNodeCreateValue( hti, s );
		s = "48 Reserved3 (StartTime): " + ToString( mh->dwReserved[2] );
		OSNodeCreateValue( hti, s );
		s = "52 Reserved4 (DataLength): " + ToString( mh->dwReserved[3] );
		OSNodeCreateValue( hti, s );
	}
	s = "-> Length: " + mh->GetLengthString();
	OSNodeCreateValue( hti, s );
	if ( m_pAVIDesc->m_AVIMainHeader.dwWidth == 128 && m_pAVIDesc->m_AVIMainHeader.dwHeight == 96 )
		s = "SQCIF 4:3";
	else if ( m_pAVIDesc->m_AVIMainHeader.dwWidth == 176 && m_pAVIDesc->m_AVIMainHeader.dwHeight == 144 )
		s = "QCIF 11:9";
	else if ( m_pAVIDesc->m_AVIMainHeader.dwWidth == 352 && m_pAVIDesc->m_AVIMainHeader.dwHeight == 240 )
		s = "NTSC-VCD, -DVD 11:7.5";
	else if ( m_pAVIDesc->m_AVIMainHeader.dwWidth == 352 && m_pAVIDesc->m_AVIMainHeader.dwHeight == 288 )
		s = "CIF, PAL-VCD, -DVD 11:9";  
	else if ( m_pAVIDesc->m_AVIMainHeader.dwWidth == 352 && m_pAVIDesc->m_AVIMainHeader.dwHeight == 480 )
		s = "NTSC-DVD 11:15"; 
	else if ( m_pAVIDesc->m_AVIMainHeader.dwWidth == 352 && m_pAVIDesc->m_AVIMainHeader.dwHeight == 576 )
		s = "PAL-DVD 11:18";
	else if ( m_pAVIDesc->m_AVIMainHeader.dwWidth == 640 && m_pAVIDesc->m_AVIMainHeader.dwHeight == 480 )
		s = "NTSC";
	else if ( m_pAVIDesc->m_AVIMainHeader.dwWidth == 704 && m_pAVIDesc->m_AVIMainHeader.dwHeight == 480 )
		s = "NTSC-DVD 11:7,5";
	else if ( m_pAVIDesc->m_AVIMainHeader.dwWidth == 704 && m_pAVIDesc->m_AVIMainHeader.dwHeight == 576 )
		s = "4CIF, PAL-DVD 11:9";
	else if ( m_pAVIDesc->m_AVIMainHeader.dwWidth == 720 && m_pAVIDesc->m_AVIMainHeader.dwHeight == 480 )
		s = "NTSC-DVD 3:2";
	else if ( m_pAVIDesc->m_AVIMainHeader.dwWidth == 720 && m_pAVIDesc->m_AVIMainHeader.dwHeight == 576 )
		s = "PAL-DVD 5:4";
	else if ( m_pAVIDesc->m_AVIMainHeader.dwWidth == 768 && m_pAVIDesc->m_AVIMainHeader.dwHeight == 576 )
		s = "PAL 5:4";
	else if ( m_pAVIDesc->m_AVIMainHeader.dwWidth == 1280 && m_pAVIDesc->m_AVIMainHeader.dwHeight == 720 )
		s = "HDTV 16:9";
	else if ( m_pAVIDesc->m_AVIMainHeader.dwWidth == 1920 && m_pAVIDesc->m_AVIMainHeader.dwHeight == 1080 )
		s = "HDTV 16:9";
	else
		s = "unknown";
	OSNodeCreateValue( hti, "-> Video Frame Size: " + s );
}

void CAVIParser::RIFFDumpAvi_StrhHeader( int hti, const AVISTREAMHEADER* pash, DWORD nSize ) const
{
std::string s;
int htitmp;

	if ( nSize == sizeof( AVISTREAMHEADER ) + 8 && pash->IsVideoStream() ) // Frame als DWORD statt WORD
		OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Wrong AVIStreamHeader size (Frame item size)!" );
	else if ( nSize != sizeof( AVISTREAMHEADER ) )
		OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_WARNING, "Unknown Token Size, expected " + ToString( sizeof( AVISTREAMHEADER ) ) + "!" );
	s = "00 Type: " + FCCToString( pash->fccType );
	if ( pash->fccHandler == FCC('dvsd') || pash->fccHandler == FCC('dv25') || pash->fccHandler == FCC('dv50') ) {
		if ( pash->fccType == FCC('vids') ) 
			s+= " DV Type 2 (redundant 'auds' stream, VfW compatible)";
		else if ( pash->fccType == FCC('iavs') )
			s += " DV Type 1 (no 'auds' stream, not VfW compatible)";
		else
			s += " (unknown)";
	}
	htitmp = OSNodeCreateValue( hti, s );
	if ( pash->fccType == FCC('iavs') && (pash->fccHandler != FCC('dvsd') && pash->fccHandler != FCC('DVSD') && pash->fccHandler != FCC('dv25') && pash->fccHandler != FCC('dv50') && pash->fccHandler != FCC('CDVC')) )
		OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_ERROR, "Unknown DV Type 1 Handler!" );
	s = "04 Handler: 0x" + ToHexString( pash->fccHandler ) + " " + FCCToString( pash->fccHandler );
	s += GetVideoFormat( pash->fccHandler );
	OSNodeCreateValue( hti, s );
	s = "08 Flags: 0x" + ToHexString( pash->dwFlags );
	htitmp = OSNodeCreateValue( hti, s );
	OSNodeCreateValue( htitmp, "Disabled", (pash->dwFlags & AVISTREAMHEADER::AVISF_DISABLED) != 0 );
	OSNodeCreateValue( htitmp, "VideoPaletteChanges", (pash->dwFlags & AVISTREAMHEADER::AVISF_VIDEO_PALCHANGES) != 0 );
	s = "12 Priority: " + ToString( pash->wPriority );
	OSNodeCreateValue( hti, s );
	if ( Settings.nVerbosity >= 2 ) {
		s = "14 Language: " + ToString( pash->wLanguage );
		OSNodeCreateValue( hti, s );
		s = "16 InitalFrames: " + ToString( pash->dwInitialFrames );
		htitmp = OSNodeCreateValue( hti, s );
		if ( pash->IsVideoStream() && m_pAVIDesc->m_AVIMainHeader.dwInitialFrames != pash->dwInitialFrames )
			OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_WARNING, "AVIMainHeader InitalFrames: " + ToString( m_pAVIDesc->m_AVIMainHeader.dwInitialFrames ) + "!" );
	}
	s = "20 Scale: " + ToString( pash->dwScale );
	OSNodeCreateValue( hti, s );
	if ( pash->dwScale == 0 )
		OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Scale may not be 0!" );
	s = "24 Rate: " + ToString( pash->dwRate );
	OSNodeCreateValue( hti, s );
	if ( pash->dwRate == 0 )
		OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Rate may not be 0!" );
	s = "28 Start: " + ToString( pash->dwStart );
	OSNodeCreateValue( hti, s );
	s = "32 Length: " + ToString( pash->dwLength );
	htitmp = OSNodeCreateValue( hti, s );
	// Dies Prüfung findet über GetLengthMSec() weiter unten statt
//	if ( pash->IsVideoStream() && pash->dwLength != (DWORD)(((double)m_pAVIDesc->m_AVIMainHeader.dwMicroSecPerFrame / 1000000 * m_pAVIDesc->m_AVIMainHeader.dwTotalFrames) * pash->dwRate / pash->dwScale + .5) )
//		OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_WARNING, "Length mismatch MicrosecPerFrame, TotalFrames, Rate and Scale!" );
	if ( Settings.nVerbosity >= 3 ) {
		s = "36 SuggestedBufferSize: " + ToString( pash->dwSuggestedBufferSize );
		OSNodeCreateValue( hti, s );
		s = "40 Quality: " + ToString( (int)pash->dwQuality );
		htitmp = OSNodeCreateValue( hti, s );
		if ( pash->dwQuality > 10000 && pash->dwQuality != (DWORD)-1 )
			OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_WARNING, "Quality should be between 0 and 10000 or -1!" );
	}
	s = "44 SampleSize: " + ToString( pash->dwSampleSize );
	if ( pash->dwSampleSize == 0 )
		s += " (Variable)";
	OSNodeCreateValue( hti, s );
	if ( pash->fccType != FCC('auds') && pash->fccType != FCC('mids') && nSize >= 56 ) {
		s = "48 Frame (l t r b): " + ToString( pash->rcFrame.left ) + " " + ToString( pash->rcFrame.top ) + " " + ToString( pash->rcFrame.right ) + " " + ToString( pash->rcFrame.bottom );
		htitmp = OSNodeCreateValue( hti, s );
		if ( (int)m_pAVIDesc->m_AVIMainHeader.dwWidth < pash->rcFrame.right || (int)m_pAVIDesc->m_AVIMainHeader.dwWidth < pash->rcFrame.left || pash->rcFrame.right == 0 )
			OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_WARNING, "AVIMainHeader Width: " + ToString( m_pAVIDesc->m_AVIMainHeader.dwWidth ) + "!" );
		if ( (int)m_pAVIDesc->m_AVIMainHeader.dwHeight < pash->rcFrame.top || (int)m_pAVIDesc->m_AVIMainHeader.dwHeight < pash->rcFrame.bottom || pash->rcFrame.bottom == 0 )
			OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_WARNING, "AVIMainHeader Height: " + ToString( m_pAVIDesc->m_AVIMainHeader.dwHeight ) + "!" );
	}
	s = "-> Length: " + pash->GetLengthString();
	htitmp = OSNodeCreateValue( hti, s );
	if ( pash->IsVideoStream() && m_pAVIDesc->m_AVIMainHeader.dwMicroSecPerFrame && (int)(1000000.0 / m_pAVIDesc->m_AVIMainHeader.dwMicroSecPerFrame + .5) != (int)(pash->GetFPS() + .5) )
		OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_WARNING, "AVIMainHeader microsecs/Frame: " + ToString( m_pAVIDesc->m_AVIMainHeader.dwMicroSecPerFrame ) + "!" );
	// the length against AVIMainHeader is checked in CheckFileLimits(): with OpenDML dwTotalFrames only counts the first RIFF segment, 'dmlh' follows the 'strl' lists
}

void CAVIParser::RIFFDumpAvi_StrfHeader( int hti, const AVISTREAMHEADER* pash, const AVIStreamElement *sf ) const
{
std::string s;
int htitmp;

	if ( pash->IsVideoStream() ) {
		const my::BITMAPINFOHEADER* bh = sf->data.pbh;
		if ( pash->fccType == FCC('iavs') ) { // DV Type 1
			if ( sf->m_size > sizeof( DVINFO ) ) {
				OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Unexpected DVINFO size, expected " + ToString( sizeof( DVINFO ) ) + "!" );
				if ( sf->m_size >= sizeof( my::BITMAPINFOHEADER ) ) {
					OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Unexpected BITMAPINFO header, expected DVINFO!" );
					RIFFDumpAvi_StrfVidsHeaderBitmapinfo( hti, sf->data.pbh, sizeof( my::BITMAPINFOHEADER ) );
				}
				if ( sf->m_size >= sizeof( my::BITMAPINFOHEADER ) + sizeof( DVINFO ) - 8 )
					RIFFDumpAvi_DVINFO( hti, (DVINFO *)(sf->data.pb + sizeof( my::BITMAPINFOHEADER )), sf->m_size - bh->biSize );
			} else 
				RIFFDumpAvi_DVINFO( hti, sf->data.pdi, sf->m_size );
			return;
		} else if ( sf->m_size >= sizeof( DVINFO ) - 8 && sf->m_size <= sizeof( DVINFO ) ) {
			OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Unexpected DVINFO header, expected BITMAPINFO!" );
			RIFFDumpAvi_DVINFO( hti, sf->data.pdi, sf->m_size );
			return;
		} else if ( pash->fccHandler == FCC('dvsd') || pash->fccHandler == FCC('dv25') || pash->fccHandler == FCC('dv50') ) { // DV Type 2
			if ( sf->m_size >= sizeof( DVINFO ) - 8 ) {
				if ( sf->m_size >= sizeof( my::BITMAPINFOHEADER ) + sizeof( DVINFO ) - 8 ) {
					RIFFDumpAvi_StrfVidsHeaderBitmapinfo( hti, sf->data.pbh, sizeof( my::BITMAPINFOHEADER ) );
					RIFFDumpAvi_DVINFO( hti, (DVINFO *)(sf->data.pb + sizeof( my::BITMAPINFOHEADER )), sf->m_size - bh->biSize );
				}
				else if ( sf->m_size >= sizeof( my::BITMAPINFOHEADER ) ) {
					RIFFDumpAvi_StrfVidsHeaderBitmapinfo( hti, sf->data.pbh, sf->m_size );
					OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_INFO, "No DVINFO behind the BITMAPINFOHEADER (optional for DV Type 2)." );
				}
			}
			return;
		}
		if ( sf->m_size != bh->biSize )
			OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_WARNING, "Mismatching size in AVIStreamFormat" );
		RIFFDumpAvi_StrfVidsHeaderBitmapinfo( hti, sf->data.pbh, sf->m_size );
		if ( Settings.nVerbosity >= 2 && (sf->m_size == sizeof( my::BITMAPV4HEADER ) || sf->m_size == sizeof( my::BITMAPV5HEADER )) )
			RIFFDumpAvi_StrfVidsHeaderExtBitmapinfo( hti, (my::BITMAPV5HEADER *)sf->data.pb, sf->m_size );
		else if ( pash->fccHandler == FCC('MJPG') && sf->m_size > sizeof ( my::BITMAPINFOHEADER ) ) {
			if ( sf->m_size != sizeof( EXBMINFOHEADER ) + sizeof( JPEGINFOHEADER ) 
					|| ((EXBMINFOHEADER const*)bh)->biExtDataOffset != sizeof( EXBMINFOHEADER ) )
				OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_WARNING, "Unknown EXBMINFOHEADER size!" );
			s = "40 ExtDataOffset: " + ToString( ((EXBMINFOHEADER const*)bh)->biExtDataOffset );
			OSNodeCreateValue( hti, s );
			if ( (QWORD)((EXBMINFOHEADER const*)bh)->biExtDataOffset + sizeof( JPEGINFOHEADER ) <= sf->m_size ) {
				const JPEGINFOHEADER* pjeh = (JPEGINFOHEADER const*)((const BYTE*)bh + ((EXBMINFOHEADER const*)bh)->biExtDataOffset);
				s = "44 JPEGSize: " + ToString( pjeh->JPEGSize ); // >= sizeof( JPEGINFOHEADER )
				OSNodeCreateValue( hti, s );
				s = "48 JPEGProcess: " + ToString( pjeh->JPEGProcess );
				OSNodeCreateValue( hti, s );
				s = "52 JPEGColorSpaceID: " + ToString( pjeh->JPEGColorSpaceID );
				if ( pjeh->JPEGColorSpaceID == JPEGINFOHEADER::JPEG_Y )
					s += " Y only component of YCbCr";
				else if ( pjeh->JPEGColorSpaceID == JPEGINFOHEADER::JPEG_YCbCr )
					s += " YCbCr CCIR601";
				else if ( pjeh->JPEGColorSpaceID == JPEGINFOHEADER::JPEG_RGB )
					s += " 3 component RGB";
				else
					s += " (unknown)";
				OSNodeCreateValue( hti, s );
				s = "56 JPEGBitsPerSample: " + ToString( pjeh->JPEGBitsPerSample );
				OSNodeCreateValue( hti, s );
				s = "60 JPEGHSubSampling: " + ToString( pjeh->JPEGHSubSampling );
				OSNodeCreateValue( hti, s );
				s = "64 JPEGVSubSympling: " + ToString( pjeh->JPEGVSubSampling );
				OSNodeCreateValue( hti, s );
			}
		} else if ( sf->m_size > sizeof( my::BITMAPINFOHEADER ) && RIFFDumpAvi_VideoExtraData( hti, bh, sf->m_size ) ) {
			// codec specific extra data decoded
		} else if ( pash->fccHandler == FCC('HFYU') && sf->m_size > sizeof ( my::BITMAPINFOHEADER ) && (bh->biBitCount & 0x07) == 0 ) {
			s = "40 ExtraData Method: " + ToString( ((HUFFYUV_BITMAPINFOHEADER const*)bh)->Extradata.method );
			OSNodeCreateValue( hti, s );
			s = "41 ExtraData BPPOverride: " + ToString( (int)((HUFFYUV_BITMAPINFOHEADER const*)bh)->Extradata.bpp_override );
			OSNodeCreateValue( hti, s );
			// 2 Byte reserved, danach Table mit Huffmancodes (ExtraData entfällt, wenn (biBitCount & 0x07) != 0 
		} else if ( (pash->fccHandler == FCC('MSZH') || pash->fccHandler == FCC('ZLIB')) && sf->m_size > sizeof ( my::BITMAPINFOHEADER ) ) {
			auto zbh = (ZLIBMSZH_BITMAPINFOHEADER const*)bh;
			s = "40 ExtraData MagicValue: 0x" + ToHexString( *((DWORD const*)zbh->unknown) );
			htitmp = OSNodeCreateValue( hti, s );
			if ( *((DWORD const*)zbh->unknown) != 0x00000004 )
				OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_ERROR, "Unexpected Magic Value, expected 0x00000004!" );
			else {
				s = "44 ExtraData ImageType: " + ToString( zbh->imagetype );
				if ( zbh->imagetype == ZLIBMSZH_BITMAPINFOHEADER::yuv111 )
					s += " YUV111";
				else if ( zbh->imagetype == ZLIBMSZH_BITMAPINFOHEADER::yuv422 )
					s += " YUV422";
				else if ( zbh->imagetype == ZLIBMSZH_BITMAPINFOHEADER::rgb24 )
					s += " RGB24";
				else if ( zbh->imagetype == ZLIBMSZH_BITMAPINFOHEADER::yuv411 )
					s += " YUV411";
				else if ( zbh->imagetype == ZLIBMSZH_BITMAPINFOHEADER::yuv211 )
					s += " YUV211";
				else if ( zbh->imagetype == ZLIBMSZH_BITMAPINFOHEADER::yuv420 )
					s += " YUV420";
				else
					s += " (unknown)";
				OSNodeCreateValue( hti, s );
				s = "45 ExtraData Compression: " + ToString( zbh->compression );
				if ( zbh->compression == ZLIBMSZH_BITMAPINFOHEADER::mszh_compression )
					s += " MSZH Compression";
				else if ( zbh->compression == ZLIBMSZH_BITMAPINFOHEADER::mszh_nocompression_zlib_hispeed_compression )
					s += " MSZH No Compression/ZLIB Highspeed Compression";
				else if ( zbh->compression == ZLIBMSZH_BITMAPINFOHEADER::zlib_high_compression )
					s += " ZLIB High Compression";
				else if ( zbh->compression == (BYTE)ZLIBMSZH_BITMAPINFOHEADER::zlib_normal_compression )
					s += " ZLIB Normal Compression";
				else
					s += " (unknown)";
				OSNodeCreateValue( hti, s );
				s = "46 ExtraData Flags: 0x" + ToHexString( zbh->flags );
				if ( (zbh->flags & ZLIBMSZH_BITMAPINFOHEADER::multithread_used) != 0 )
					s += " Multithreaded used";
				if ( (zbh->flags & ZLIBMSZH_BITMAPINFOHEADER::nullframe_insertion_used) != 0 )
					s += " Nullframe Insertion used";
				if ( (zbh->flags & ZLIBMSZH_BITMAPINFOHEADER::png_filter_used) != 0 )
					s += " PNG Filter used";
				OSNodeCreateValue( hti, s );
				s = "47 ExtraData Codec: " + ToString( zbh->codec );
				if ( zbh->codec == ZLIBMSZH_BITMAPINFOHEADER::MSZH )
					s += " MSZH";
				else if ( zbh->codec == ZLIBMSZH_BITMAPINFOHEADER::ZLIB )
					s += " ZLIB";
				else
					s += " (unknown)";
				OSNodeCreateValue( hti, s );
			}
		} else if ( sf->m_size > sizeof( my::BITMAPINFOHEADER ) && Settings.nVerbosity > 2 ) {
				s = "40 ExtraData";
				htitmp = OSNodeCreateValue( hti, s );
			DumpBytes( reinterpret_cast<const BYTE*>( bh ) + sizeof( my::BITMAPINFOHEADER ), sf->m_size - sizeof( my::BITMAPINFOHEADER ), htitmp );
		}
	} else if ( pash->fccType == FCC('auds') ) {
		RIFFDumpAvi_StrfAudsHeader( hti, sf->data.pwf, sf->m_size, pash );
	} else if ( pash->fccType == FCC('txts') || pash->fccType == FCC('mids') ) {
		OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_INFO, "Nothing known about 'txts'/'mids' streams!" );
		DumpBytes( sf->data.pb, sf->m_size, hti );
	} else if ( pash->fccType == FCC('subs') ) {
		const DIVXSUBTITLEFORMAT* pst = sf->data.pst;
		s = "00 Mode: " + ToString( pst->mode );
		if ( pst->mode == DIVXSUBTITLEFORMAT::DVX_SUBT_MODE_GRAPHIC_FULLRES )
			s += " Graphic Mode Full Resolution";
		else if ( pst->mode == DIVXSUBTITLEFORMAT::DVX_SUBT_MODE_GRAPHIC_HALFRES )
			s += " Graphic Mode Half Resolution";
		else if ( pst->mode == DIVXSUBTITLEFORMAT::DVX_SUBT_MODE_TEXT )
			s += " Text Mode";
		else
			s += " (unknown)";
		OSNodeCreateValue( hti, s );
		if ( Settings.nVerbosity >= 2 ) {
			s = "02 Remap: " + ToString( pst->remap[0] ) + " " + ToString( pst->remap[1] ) + " " + ToString( pst->remap[2] ) + " " + ToString( pst->remap[3] );
			OSNodeCreateValue( hti, s );
			s = "16 Palette: " + ToString( pst->palette[0] ) + " " + ToString( pst->palette[1] ) + " " + ToString( pst->palette[2] ) + " " + ToString( pst->palette[3] ) + " (Background, Font, Outline, Antialias)";
			OSNodeCreateValue( hti, s );
		}
	} else
		OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_WARNING, "Unknown StreamFormat" );
}

std::string CAVIParser::GetVideoFormat( FOURCC fcc )
{
	if ( fcc == 0 )
		return " (none)";
	const char* sCodec = codec::VideoFourCCName( fcc ); // shared table (CodecNames.h)
	return sCodec ? " (" + std::string( sCodec ) + ")" : std::string();
}

void CAVIParser::RIFFDumpAvi_StrfVidsHeaderBitmapinfo( int hti, const my::BITMAPINFOHEADER* bh, DWORD nSize ) const
{
	DWORD nWidth, nHeight;
	DumpBitmapinfo( nWidth, nHeight, nSize, reinterpret_cast<const BYTE*>( bh ), 0, hti, false ); // biCompression shows the codec name

	if ( nWidth != m_pAVIDesc->m_AVIMainHeader.dwWidth )
		OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_WARNING, "AVIMainHeader Width: " + ToString( m_pAVIDesc->m_AVIMainHeader.dwWidth ) + "!" );
	if ( nHeight != m_pAVIDesc->m_AVIMainHeader.dwHeight )
		OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_WARNING, "AVIMainHeader Height: " + ToString( m_pAVIDesc->m_AVIMainHeader.dwHeight ) + "!" );
}

void CAVIParser::RIFFDumpAvi_StrfVidsHeaderExtBitmapinfo( int hti, const my::BITMAPV5HEADER* bh, DWORD nSize ) const
{
	std::string s;
	s = "BITMAPV4HEADER (" + ToString( nSize - 40 ) + ")";
	hti = OSNodeCreateValue( hti, s );
	s = "40 RedMask: " + ToString( bh->bV4RedMask );
	OSNodeCreateValue( hti, s );
	s = "44 GreenMask: " + ToString( bh->bV4GreenMask );
	OSNodeCreateValue( hti, s );
	s = "48 BlueMask: " + ToString( bh->bV4BlueMask );
	OSNodeCreateValue( hti, s );
	s = "52 AlphaMask: " + ToString( bh->bV4AlphaMask );
	OSNodeCreateValue( hti, s );
	s = "56 CSType: " + ToString( bh->bV4CSType );
	OSNodeCreateValue( hti, s );
	s = "60 Endpoints: XYZR " + ToString( bh->bV4Endpoints.ciexyzRed.ciexyzX ) + " " + ToString( bh->bV4Endpoints.ciexyzRed.ciexyzY ) + " " + ToString( bh->bV4Endpoints.ciexyzRed.ciexyzZ ) + " XYZG " + ToString(  bh->bV4Endpoints.ciexyzGreen.ciexyzX ) + " " + ToString( bh->bV4Endpoints.ciexyzGreen.ciexyzY ) + " " + ToString( bh->bV4Endpoints.ciexyzGreen.ciexyzZ ) + " XYZB " + ToString( bh->bV4Endpoints.ciexyzBlue.ciexyzX ) + " " + ToString( bh->bV4Endpoints.ciexyzBlue.ciexyzY ) + " " + ToString( bh->bV4Endpoints.ciexyzBlue.ciexyzZ );
	OSNodeCreateValue( hti, s );
	s = "96 GammaRed: " + ToString( bh->bV4GammaRed );
	OSNodeCreateValue( hti, s );
	s = "00 GammaGreen: " + ToString( bh->bV4GammaGreen );
	OSNodeCreateValue( hti, s );
	s = "04 GammaBlue: " + ToString( bh->bV4GammaBlue );
	OSNodeCreateValue( hti, s );
	if ( nSize == sizeof( my::BITMAPV5HEADER ) ) {
		s = "BITMAPV5HEADER (" + ToString( nSize - 108 ) + ")";
		hti = OSNodeCreateValue( hti, s );
		s = "08 Intent: " + ToString( bh->bV5Intent );
		OSNodeCreateValue( hti, s );
		s = "12 ProfileData: " + ToString( bh->bV5ProfileData );
		OSNodeCreateValue( hti, s );
		s = "16 ProfileSize: " + ToString( bh->bV5ProfileSize );
		OSNodeCreateValue( hti, s );
		s = "20 Reserved: " + ToString( bh->bV5Reserved );
		OSNodeCreateValue( hti, s );
	}
}


// http://msdn.microsoft.com/library/default.asp?url=/library/en-us/directshow/htm/dvinfofieldsettingsinthemsdvdriver.asp
void CAVIParser::RIFFDumpAvi_DVINFO( int hti, const DVINFO* di, DWORD nSize ) const
{
std::string s;

s = "DV Info Header (" + ToString( nSize ) + ")";
	hti = OSNodeCreateValue( hti, s );
	if ( nSize != sizeof( DVINFO ) && nSize != sizeof( DVINFO ) - 8 )
		OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_WARNING, "Unknown token Size, expected " + ToString( sizeof( DVINFO ) ) + "!" );

	s = "00 DVAAuxSrc: 0x" + ToHexString( di->dwDVAAuxSrc );
	int htitmp = OSNodeCreateValue(hti, s);
	if ( Settings.nVerbosity >= 2 ) {
	if ( di->bfDVAAuxSrc.smp == 0x02 )
		OSNodeCreateValue( htitmp, "SMP 32kHz Sampling" );
	else if ( di->bfDVAAuxSrc.smp == 0x01 )
		OSNodeCreateValue( htitmp, "SMP 44.1kHz Sampling" );
	else if ( di->bfDVAAuxSrc.smp == 0x00 )
		OSNodeCreateValue( htitmp, "SMP 48kHz Sampling" );
	else	
		OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_WARNING, "SMP undefined Sampling" );
	if ( di->bfDVAAuxSrc.pal_ntsc == 0x01 )
		OSNodeCreateValue( htitmp, "FIELDS 50" );
	else 
		OSNodeCreateValue( htitmp, "FIELDS 60" );
	if ( di->bfDVAAuxSrc.stype == 0x01 )
		OSNodeCreateValue( htitmp, "STYPE 525-60 or 625-50, dvsl (IEC 61883-5)" );
	else if ( di->bfDVAAuxSrc.stype == 0x00 )
		OSNodeCreateValue( htitmp, "STYPE 525-60 or 625-50, dvsd (IEC 61834)" );
// != 'dvsd'		OSNodeCreateValue( htitmp, "STYPE 2 audio blocks per video frame (SMPTE 314M/SPMTE 370)" );
	else if ( di->bfDVAAuxSrc.stype == 0x02 )
		OSNodeCreateValue( htitmp, "STYPE 4 audio blocks per video frame (SMPTE 314M/SPMTE 370)" );
	else if ( di->bfDVAAuxSrc.stype == 0x03 )
		OSNodeCreateValue( htitmp, "STYPE 8 audio blocks per video frame (SMPTE 314M/SPMTE 370)" );
	else	
		OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_WARNING, "STYPE undefined" );
	}
	s = "04 DVAAuxCtl: 0x" + ToHexString( di->dwDVAAuxCtl );
	htitmp = OSNodeCreateValue( hti, s );
	s = "08 DVAAuxSrc1: 0x" + ToHexString( di->dwDVAAuxSrc1 );
	htitmp = OSNodeCreateValue( hti, s );
	if ( Settings.nVerbosity >= 2 ) {
	if ( di->bfDVAAuxSrc1.smp == 0x02 )
		OSNodeCreateValue( htitmp, "SMP 32kHz Sampling" );
	else if ( di->bfDVAAuxSrc1.smp == 0x00 )
		OSNodeCreateValue( htitmp, "SMP 48kHz Sampling" );
	else	
		OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_WARNING, "SMP undefined Sampling" );
	if ( di->bfDVAAuxSrc1.pal_ntsc == 0x01 )
		OSNodeCreateValue( htitmp, "FIELDS 50" );
	else 
		OSNodeCreateValue( htitmp, "FIELDS 60" );
	if ( di->bfDVAAuxSrc1.stype == 0x01 )
		OSNodeCreateValue( htitmp, "STYPE 525-60 or 625-50, dvsl (IEC 61883-5)" );
	else if ( di->bfDVAAuxSrc1.stype == 0x00 )
		OSNodeCreateValue( htitmp, "STYPE 525-60 or 625-50, dvsd (IEC 61834)" );
// != 'dvsd'		OSNodeCreateValue( htitmp, "STYPE 2 audio blocks per video frame (SMPTE 314M/SPMTE 370)" );
	else if ( di->bfDVAAuxSrc1.stype == 0x02 )
		OSNodeCreateValue( htitmp, "STYPE 4 audio blocks per video frame (SMPTE 314M/SPMTE 370)" );
	else if ( di->bfDVAAuxSrc1.stype == 0x03 )
		OSNodeCreateValue( htitmp, "STYPE 8 audio blocks per video frame (SMPTE 314M/SPMTE 370)" );
	else	
		OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_WARNING, "STYPE undefined" );
	}
	s = "12 DVAAuxCtl1: 0x" + ToHexString( di->dwDVAAuxCtl1  );
	htitmp = OSNodeCreateValue( hti, s );
	s = "16 DVVAuxSrc: 0x" + ToHexString( di->dwDVVAuxSrc );

	htitmp = OSNodeCreateValue( hti, s );
	if ( Settings.nVerbosity >= 2 ) {
	if ( di->bfDVVAuxSrc.pal_ntsc == 0x01 )
		OSNodeCreateValue( htitmp, "FIELDS 50" );
	else 
		OSNodeCreateValue( htitmp, "FIELDS 60" );
	if ( di->bfDVVAuxSrc.stype == 0x01 )
		OSNodeCreateValue( htitmp, "STYPE 525-60 or 625-50, dvsl (IEC 61883-5)" );
	else if ( di->bfDVVAuxSrc.stype == 0x00 )
		OSNodeCreateValue( htitmp, "STYPE 525-60 or 625-50, dvsd (IEC 61834)" );
// != 'dvsd'	OSNodeCreateValue( htitmp, "STYPE 4:1:1 (SMPTE 314M)" );
	else if ( di->bfDVVAuxSrc.stype == 0x04 )
		OSNodeCreateValue( htitmp, "STYPE 4:2:2 compression (SMPTE 314M)" );
	else if ( di->bfDVVAuxSrc.stype == 0x14 )
		OSNodeCreateValue( htitmp, "STYPE 1080/60i (60 Hz) or 1080/50i (50 Hz) (SMPTE 370)" );
	else if ( di->bfDVVAuxSrc.stype == 0x18 )
		OSNodeCreateValue( htitmp, "STYPE 720/60p (SMPTE 370)" );
	else	
		OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_WARNING, "STYPE undefined" );
	}
	s = "20 DVVAuxCtl: 0x" + ToHexString( di->dwDVVAuxCtl );
	htitmp = OSNodeCreateValue( hti, s );
	if ( Settings.nVerbosity >= 2 ) {
	if ( di->bfDVVAuxCtl.bcsys == 0x01 )
		OSNodeCreateValue( htitmp, "BCSYS Type 1 PAL Widescreen Signalling (ETSI EN 300 294)" );
	else if ( di->bfDVVAuxCtl.bcsys == 0x00 )
		OSNodeCreateValue( htitmp, "BCSYS Type 0 NTSC Widescreen Signalling (IEC 61880)" );
	else 
		OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_WARNING, "BCSYS Type undefined" );
	if ( di->bfDVVAuxCtl.disp == 0x02 )
		OSNodeCreateValue( htitmp, "DISP 16:9" );
	else if ( di->bfDVVAuxCtl.disp == 0x00 )
		OSNodeCreateValue( htitmp, "DISP 4:3" );
	else
		OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_WARNING, "DISP Aspect Ratio undefined" );
	}
	if ( Settings.nVerbosity >= 2 && nSize == sizeof( DVINFO ) && (di->dwDVReserved[0] || di->dwDVReserved[1]) ) {
		s = "24 DVReserved[0]: 0x" + ToHexString( di->dwDVReserved[0] );
		OSNodeCreateValue( hti, s );
		s = "28 DVReserved[1]: 0x" + ToHexString( di->dwDVReserved[1] );
		OSNodeCreateValue( hti, s );
	}
}

void CAVIParser::RIFFDumpAvi_IndxChunk( int hti, const AVIMetaIndex* mi, QWORD nFilePos, DWORD /*nSize*/ ) const
{
std::string s;
int htitmp;

	OSNodeCreateValue( hti, "00 LongsPerEntry: " + ToString( mi->wLongsPerEntry ) );
	s = "02 IndexSubType: " + ToString( mi->bIndexSubType );
	if ( mi->bIndexSubType == AVIMetaIndex::AVI_INDEX_SUB_DEFAULT )
		s += " Default Frames";
	else if ( mi->bIndexSubType == AVIMetaIndex::AVI_INDEX_SUB_2FIELD )
		s += " 2Field";
	else
		s += " (unknown)";
	OSNodeCreateValue( hti, s );
	s = "03 IndexType: " + ToString( mi->bIndexType );
	if ( mi->bIndexType == AVIMetaIndex::AVI_INDEX_OF_CHUNKS ) {
		s += " IndexOfChunks"; //  (each entry points to a chunk)
		if ( mi->wLongsPerEntry == sizeof( mi->StandardIndex.aIndex[0] ) / sizeof( DWORD ) ) // 2
			s += " Standard Frame";
		else if ( mi->wLongsPerEntry == sizeof( mi->FieldIndex.aIndex[0] ) / sizeof( DWORD ) ) // 3
			s += " Standard Field";
		else
			s += " (unknown)";
	} else if ( mi->bIndexType == AVIMetaIndex::AVI_INDEX_IS_DATA ) {
		s += " IndexIsData"; //  (each entry is index timecode data)
		if ( mi->wLongsPerEntry == sizeof( mi->TimecodeIndex.aIndex[0] ) / sizeof( DWORD ) ) // 4
			s += " Timcode";
		else if ( mi->wLongsPerEntry == sizeof( mi->TimecodeDiscontinuityIndex.aIndex[0] ) / sizeof( DWORD ) ) // 7
			s += " TimcodeDiscontinuity";
		else
			s += " (unknown)";
	} else if ( mi->bIndexType == AVIMetaIndex::AVI_INDEX_OF_INDEXES )
		s += " IndexOfIndexes"; //  (each entry points to an index)
	else if ( mi->bIndexType == AVIMetaIndex::AVI_INDEX_OF_TIMED_CHUNKS )
		s += " IndexOfTimedChunks";
	else if ( mi->bIndexType == AVIMetaIndex::AVI_INDEX_OF_SUB_2FIELD )
		s += " IndexOfSub2Field (Unknown\?\?\?)";
	else
		s += " (unknown)";
	htitmp = OSNodeCreateValue( hti, s );
	switch ( mi->bIndexType ) {
	case AVIMetaIndex::AVI_INDEX_OF_CHUNKS:
		if ( mi->wLongsPerEntry != sizeof( mi->StandardIndex.aIndex[0] ) / sizeof( DWORD ) && mi->wLongsPerEntry != sizeof( mi->FieldIndex.aIndex[0] ) / sizeof( DWORD ) ) // 2, 3
			OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_ERROR, "Unknown LongsPerEntry!" );
		break;
	case AVIMetaIndex::AVI_INDEX_IS_DATA:
		if ( mi->wLongsPerEntry != sizeof( mi->TimecodeIndex.aIndex[0] ) / sizeof( DWORD ) && mi->wLongsPerEntry != sizeof( mi->TimecodeDiscontinuityIndex.aIndex[0] ) / sizeof( DWORD ) ) // 4, 7
			OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_ERROR, "Unknown LongsPerEntry!" );
		if ( mi->bIndexSubType != AVIMetaIndex::AVI_INDEX_SUB_DEFAULT )
			OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_ERROR, "Unknown SubType!" );
		break;
	case AVIMetaIndex::AVI_INDEX_OF_INDEXES:
		if ( mi->wLongsPerEntry != sizeof( mi->SuperIndex.aIndex[0] ) / sizeof( DWORD ) ) // 4
			OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_ERROR, "Unknown LongsPerEntry!" );
		if ( mi->bIndexSubType != AVIMetaIndex::AVI_INDEX_SUB_DEFAULT )
			OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_ERROR, "Unknown SubType!" );
		break;
	case AVIMetaIndex::AVI_INDEX_OF_TIMED_CHUNKS:
		if ( mi->wLongsPerEntry != sizeof( mi->TimedIndex.aIndex[0] ) / sizeof( DWORD ) ) // 3
			OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_ERROR, "Unknown LongsPerEntry!" );
		if ( mi->bIndexSubType != AVIMetaIndex::AVI_INDEX_SUB_DEFAULT )
			OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_ERROR, "Unknown SubType!" );
		break;
	case AVIMetaIndex::AVI_INDEX_OF_SUB_2FIELD:
		if ( mi->wLongsPerEntry != sizeof( mi->FieldIndex.aIndex[0] ) / sizeof( DWORD ) ) // 3
			OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_ERROR, "Unknown LongsPerEntry!" );
		if ( mi->bIndexSubType != AVIMetaIndex::AVI_INDEX_SUB_DEFAULT )
			OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_ERROR, "Unknown SubType!" );
		break;
	}
	OSNodeCreateValue( hti, "04 EntriesInUse: " + ToString( mi->nEntriesInUse ) );
	OSNodeCreateValue( hti, "08 ChunkId: " + FCCToString( mi->dwChunkId ) );
	bool bFlag = false;
	DWORD i;
	switch ( mi->bIndexType ) {
		case AVIMetaIndex::AVI_INDEX_OF_CHUNKS: // StandardIndex
			OSNodeCreateValue( hti, "12 BaseOffset: " + ToString( mi->StandardIndex.qwBaseOffset ) );
			if ( mi->StandardIndex.dwReserved_3 || Settings.nVerbosity > 3 ) {
				OSNodeCreateValue( hti, "20 Reserved3: " + ToString( mi->StandardIndex.dwReserved_3 ) );
			}
			for ( i = 0; i < std::min( Settings.nTraceIndxEntries, mi->nEntriesInUse ); ++i ) {
				OSStatsSet( GetReadPos() );
r1:				if ( mi->wLongsPerEntry == sizeof( mi->StandardIndex.aIndex[0] ) / sizeof( DWORD ) ) { // 2
					s = "'indx' Entry #" + ToString( i + 1 );
					htitmp = OSNodeCreate( hti, nFilePos + 12 + 12 + i * mi->wLongsPerEntry * sizeof( DWORD ), s, "", sizeof( mi->StandardIndex.aIndex[0] ) );
					if ( Settings.nVerbosity >= 2 ) {
						OSNodeCreateValue( htitmp, "00 Offset: " + ToString( mi->StandardIndex.aIndex[i].dwOffset ) );
						s = "04 Size: " + ToString( (mi->StandardIndex.aIndex[i].dwSize & AVIMetaIndex::AVISTDINDEX_SIZEMASK) );
						if ( (mi->StandardIndex.aIndex[i].dwSize & AVIMetaIndex::AVISTDINDEX_DELTAFRAME) == 0 ) {
							s += " Keyframe";
							OSNodeAppendImportant( hti );
						}
						OSNodeCreateValue( htitmp, s );
						s = "-> Position: " + ToString( mi->StandardIndex.qwBaseOffset + mi->StandardIndex.aIndex[i].dwOffset );
						OSNodeCreateValue( htitmp, s );
					}
				} else if ( mi->wLongsPerEntry == sizeof( mi->FieldIndex.aIndex[0] ) / sizeof( DWORD ) ) { // 3
					s = "'indx' Entry #" + ToString( i + 1 );
					htitmp = OSNodeCreate( hti, nFilePos + 12 + 12 + i * mi->wLongsPerEntry * sizeof( DWORD ), s, "", sizeof( mi->FieldIndex.aIndex[0] ) );
					if ( Settings.nVerbosity >= 2 ) {
						s = "00 Offset: " + ToString( mi->FieldIndex.aIndex[i].dwOffset );
						OSNodeCreateValue( htitmp, s );
						s = "04 Size: " + ToString( (mi->FieldIndex.aIndex[i].dwSize & AVIMetaIndex::AVISTDINDEX_SIZEMASK) );
						if ( mi->FieldIndex.aIndex[i].dwSize & AVIMetaIndex::AVISTDINDEX_DELTAFRAME ) {
							s += " NON-Keyframe";
							OSNodeAppendImportant( hti );
						}
						OSNodeCreateValue( htitmp, s );
						OSNodeCreateValue( htitmp, "08 OffsetField2: " + ToString( mi->FieldIndex.aIndex[i].dwOffsetField2 ) );
						OSNodeCreateValue( htitmp, "-> Position: " + ToString( mi->FieldIndex.qwBaseOffset + mi->FieldIndex.aIndex[i].dwOffset ) );
					}
				} else { // unknown LongsPerEntry 
					TRACE3( "%s (%s): Undefined LongsPerEntry %u.\n", __FUNCTION__, m_sIFilename.c_str(), mi->wLongsPerEntry );
					s = "'indx' Entry #" + ToString( i + 1 );
					htitmp = OSNodeCreate( hti, nFilePos + 12 + 12 + i * mi->wLongsPerEntry * sizeof( DWORD ), s, "", mi->wLongsPerEntry * sizeof( DWORD ) );
					s = ToString( i * mi->wLongsPerEntry * sizeof( DWORD ) ) + " Unknown: ";
					for ( int j = 0; j < mi->wLongsPerEntry; ++j ) {
						s += ToString( ((DWORD const*)mi->StandardIndex.aIndex)[i * mi->wLongsPerEntry + j] ) + " ";
					}
					OSNodeCreateValue( htitmp, s );
				}
			}
			if ( Settings.nTraceIndxEntries > 0 && !bFlag && i < mi->nEntriesInUse ) {
				i = mi->nEntriesInUse - 1;
				bFlag = true;
				goto r1;
			}
			break;
		case AVIMetaIndex::AVI_INDEX_IS_DATA: // TimecodeIndex
			if ( Settings.nVerbosity >= 2 && (mi->TimecodeIndex.dwReserved[0] || mi->TimecodeIndex.dwReserved[1] || mi->TimecodeIndex.dwReserved[2]) ) {
				OSNodeCreateValue( hti, "12 Reserved1: " + ToString( mi->TimecodeIndex.dwReserved[0] ) );
				OSNodeCreateValue( hti, "16 Reserved2: " + ToString( mi->TimecodeIndex.dwReserved[1] ) );
				OSNodeCreateValue( hti, "20 Reserved3: " + ToString( mi->TimecodeIndex.dwReserved[2] ) );
			}
			for ( i = 0; i < std::min( Settings.nTraceIndxEntries, mi->nEntriesInUse ); ++i ) {
r2:				if ( mi->wLongsPerEntry == sizeof( mi->TimecodeIndex.aIndex[0] ) / sizeof( DWORD ) ) { // 4
					s = "'indx' Entry #" + ToString( i + 1 );
					htitmp = OSNodeCreate( hti, nFilePos + 12 + 12 + i * mi->wLongsPerEntry * sizeof( DWORD ), s, "", sizeof( mi->TimecodeIndex.aIndex[0] ) );
					s = "00 time.FrameRate: " + ToString( mi->TimecodeIndex.aIndex[i].time.wFrameRate );
					if ( mi->TimecodeIndex.aIndex[i].time.wFrameRate == AVIMetaIndex::TIMECODE_RATE_30DROP )
						s += " 30/Drop Frame";
					OSNodeCreateValue( htitmp, s );
					OSNodeCreateValue( htitmp, "02 time.FrameFract: " + ToString( mi->TimecodeIndex.aIndex[i].time.wFrameFract ) );
					OSNodeCreateValue( htitmp, "04 time.Frames: " + ToString( mi->TimecodeIndex.aIndex[i].time.dwFrames ) );
					s = "08 SMPTEFlags: 0x" + ToHexString( mi->TimecodeIndex.aIndex[i].dwSMPTEflags );
					if ( mi->TimecodeIndex.aIndex[i].dwSMPTEflags & TIMECODEDATA::TIMECODE_SMPTE_BINARY_GROUP )
						s += " Binary Group";
					if ( mi->TimecodeIndex.aIndex[i].dwSMPTEflags & TIMECODEDATA::TIMECODE_SMPTE_COLOR_FRAME )
						s += " Color Frame";
					OSNodeCreateValue( htitmp, s );
					OSNodeCreateValue( htitmp, "12 User: " + ToString( mi->TimecodeIndex.aIndex[i].dwUser ) );
				} else if ( mi->wLongsPerEntry == sizeof( mi->TimecodeDiscontinuityIndex.aIndex[0] ) / sizeof( DWORD ) ) { // 7
					s = "'indx' Entry #" + ToString( i + 1 );
					htitmp = OSNodeCreate( hti, nFilePos + 12 + 12 + i * mi->wLongsPerEntry * sizeof( DWORD ), s, "", sizeof( mi->TimecodeDiscontinuityIndex.aIndex[0] ) );
					s = "00 Tick: " + ToString( mi->TimecodeDiscontinuityIndex.aIndex[i].dwTick );
					OSNodeCreateValue( htitmp, s );
					s = "04 time.FrameRate: " + ToString( mi->TimecodeDiscontinuityIndex.aIndex[i].time.wFrameRate );
					if ( mi->TimecodeDiscontinuityIndex.aIndex[i].time.wFrameRate == AVIMetaIndex::TIMECODE_RATE_30DROP )
						s += " 30/Drop Frame";
					OSNodeCreateValue( htitmp, s );
					OSNodeCreateValue( htitmp, "06 time.FrameFract: " + ToString( mi->TimecodeDiscontinuityIndex.aIndex[i].time.wFrameFract ) );
					OSNodeCreateValue( htitmp, "08 time.Frames: " + ToString( mi->TimecodeDiscontinuityIndex.aIndex[i].time.dwFrames ) );
					s = "12 SMPTEFlags: 0x" + ToHexString( mi->TimecodeDiscontinuityIndex.aIndex[i].dwSMPTEflags );
					if ( mi->TimecodeDiscontinuityIndex.aIndex[i].dwSMPTEflags & TIMECODEDATA::TIMECODE_SMPTE_BINARY_GROUP )
						s += " Binary Group";
					if ( mi->TimecodeDiscontinuityIndex.aIndex[i].dwSMPTEflags & TIMECODEDATA::TIMECODE_SMPTE_COLOR_FRAME )
						s += " Color Frame";
					OSNodeCreateValue( htitmp, s );
					OSNodeCreateValue( htitmp, "16 User: " + ToString( mi->TimecodeDiscontinuityIndex.aIndex[i].dwUser ) );
					OSNodeCreateValue( htitmp, "20 ReelId: " + ToStringFromLatin1( mi->TimecodeDiscontinuityIndex.aIndex[i].szReelId, strlen( mi->TimecodeDiscontinuityIndex.aIndex[i].szReelId ) ) );
				} else { // unknown LongsPerEntry 
					TRACE3( "%s (%s): Undefined LongsPerEntry %u.\n", __FUNCTION__, m_sIFilename.c_str(), mi->wLongsPerEntry );
					s = "'indx' Entry #" + ToString( i + 1 );
					htitmp = OSNodeCreate( hti, nFilePos + 12 + 12 + i * mi->wLongsPerEntry * sizeof( DWORD ), s, "", mi->wLongsPerEntry * sizeof( DWORD ) );
					s = ToString( i * mi->wLongsPerEntry * sizeof( DWORD ) ) + " Unknown: ";
					for ( int j = 0; j < mi->wLongsPerEntry; ++j ) {
						s += ToString( ((DWORD const*)mi->TimecodeDiscontinuityIndex.aIndex)[i * mi->wLongsPerEntry + j] ) + " ";
					}
					OSNodeCreateValue( htitmp, s );
				}
			}
			if ( Settings.nTraceIndxEntries > 0 && !bFlag && i < mi->nEntriesInUse ) {
				i = mi->nEntriesInUse - 1;
				bFlag = true;
				goto r2;
			}
			break;
		case AVIMetaIndex::AVI_INDEX_OF_INDEXES: // SuperIndex
			if ( Settings.nVerbosity >= 2 && (mi->SuperIndex.dwReserved[0] || mi->SuperIndex.dwReserved[1] || mi->SuperIndex.dwReserved[2]) ) {
				OSNodeCreateValue( hti, "12 Reserved1: " + ToString( mi->SuperIndex.dwReserved[0] ) );
				OSNodeCreateValue( hti, "16 Reserved2: " + ToString( mi->SuperIndex.dwReserved[1] ) );
				OSNodeCreateValue( hti, "20 Reserved3: " + ToString( mi->SuperIndex.dwReserved[2] ) );
			}
			for ( i = 0; i < std::min( Settings.nTraceIndxEntries, mi->nEntriesInUse ); ++i ) {
r3:				if ( mi->wLongsPerEntry == sizeof( mi->SuperIndex.aIndex[0] ) / sizeof( DWORD ) ) { // 4
					s = "'indx' Entry #" + ToString( i + 1 );
					htitmp = OSNodeCreate( hti, nFilePos + 12 + 12 + i * mi->wLongsPerEntry * sizeof( DWORD ), s, "", sizeof( mi->SuperIndex.aIndex[0] ) );
					if ( Settings.nVerbosity >= 2 ) {
						OSNodeCreateValue( htitmp, "00 Offset: " + ToString( mi->SuperIndex.aIndex[i].qwOffset ) );
						int htitmp2 = OSNodeCreateValue( htitmp, "08 Size: " + ToString( mi->SuperIndex.aIndex[i].dwSize ) );
						// Diese Größenvorgabe gibt es glaub ich nicht
						if ( mi->SuperIndex.aIndex[i].dwSize > STDINDEXSIZE )
							OSNodeCreateAlert( htitmp2, CIOService::EPRIORITY::EP_ERROR, "Index size greater than STDINDEXSIZE!" );
						s = "12 Duration: " + ToString( mi->SuperIndex.aIndex[i].dwDuration );
						OSNodeCreateValue( htitmp, s );
					}
				} else { // unknown LongsPerEntry 
					TRACE3( "%s (%s): Undefined LongsPerEntry %u.\n", __FUNCTION__, m_sIFilename.c_str(), mi->wLongsPerEntry );
					s = "'indx' Entry #" + ToString( i + 1 );
					htitmp = OSNodeCreate( hti, nFilePos + 12 + 12 + i * mi->wLongsPerEntry * sizeof( DWORD ), s, "", mi->wLongsPerEntry * sizeof( DWORD ) );
					s = ToString( i * mi->wLongsPerEntry * sizeof( DWORD ) ) + " Unknown: ";
					for ( int j = 0; j < mi->wLongsPerEntry; ++j ) 
						s += ToString( ((DWORD const*)mi->SuperIndex.aIndex)[i * mi->wLongsPerEntry + j] ) + " ";
					OSNodeCreateValue( htitmp, s );
				}
			}
			if ( Settings.nTraceIndxEntries > 0 && !bFlag && i < mi->nEntriesInUse ) {
				i = mi->nEntriesInUse - 1;
				bFlag = true;
				goto r3;
			}
			break;
		case AVIMetaIndex::AVI_INDEX_OF_TIMED_CHUNKS: // TimedIndex
			s = "12 BaseOffset: " + ToString( mi->TimedIndex.qwBaseOffset );
			OSNodeCreateValue( hti, s );
			if ( mi->TimedIndex.dwReserved_3 || Settings.nVerbosity > 3 ) {
				s = "20 Reserved3: " + ToString( mi->TimedIndex.dwReserved_3 );
				OSNodeCreateValue( hti, s );
			}
			for ( i = 0; i < std::min( Settings.nTraceIndxEntries, mi->nEntriesInUse ); ++i ) {
r4:				if ( mi->wLongsPerEntry == sizeof( mi->TimedIndex.aIndex[0] ) / sizeof( DWORD ) ) { // 3
					s = "'indx' Entry #" + ToString( i + 1 );
					htitmp = OSNodeCreate( hti, nFilePos + 12 + 12 + i * mi->wLongsPerEntry * sizeof( DWORD ), s, "", sizeof( mi->TimedIndex.aIndex[0] ) );
					if ( Settings.nVerbosity >= 2 ) {
						OSNodeCreateValue( htitmp, "00 Offset: " + ToString( mi->TimedIndex.aIndex[i].dwOffset ) );
						s = "04 Size: " + ToString( (mi->TimedIndex.aIndex[i].dwSize & AVIMetaIndex::AVISTDINDEX_SIZEMASK) );
						if ( mi->TimedIndex.aIndex[i].dwSize & AVIMetaIndex::AVISTDINDEX_DELTAFRAME )
							s+= " (DeltaFrame)";
						OSNodeCreateValue( htitmp, s );
						OSNodeCreateValue( htitmp, "08 Duration: " + ToString( mi->TimedIndex.aIndex[i].dwDuration ) );
						OSNodeCreateValue( htitmp, "-> Position: " + ToString( mi->TimedIndex.qwBaseOffset + mi->TimedIndex.aIndex[i].dwOffset ) );
					}
				} else { // unknown LongsPerEntry 
					TRACE3( "%s (%s): Undefined LongsPerEntry %u.\n", __FUNCTION__, m_sIFilename.c_str(), mi->wLongsPerEntry );
					s = "'indx' Entry #" + ToString( i + 1 );
					htitmp = OSNodeCreate( hti, nFilePos + 12 + 12 + i * mi->wLongsPerEntry * sizeof( DWORD ), s, "", mi->wLongsPerEntry * sizeof( DWORD ) );
					s = ToString( i * mi->wLongsPerEntry * sizeof( DWORD ) ) + " Unknown: ";
					for ( int j = 0; j < mi->wLongsPerEntry; ++j ) 
						s += ToString( ((DWORD const*)mi->TimedIndex.aIndex)[i * mi->wLongsPerEntry + j] ) + " ";
					OSNodeCreateValue( htitmp, s );
				}
			}
			if ( Settings.nTraceIndxEntries > 0 && !bFlag && i < mi->nEntriesInUse ) {
				i = mi->nEntriesInUse - 1;
				bFlag = true;
				goto r4;
			}
			break;
		case AVIMetaIndex::AVI_INDEX_OF_SUB_2FIELD: // FieldIndex
			s = "12 BaseOffset: " + ToString( mi->FieldIndex.qwBaseOffset );
			OSNodeCreateValue( hti, s );
			if ( Settings.nVerbosity >= 2 ) {
				s = "20 Reserved3: " + ToString( mi->FieldIndex.dwReserved3 );
				OSNodeCreateValue( hti, s );
			}
			for ( i = 0; i < std::min( Settings.nTraceIndxEntries, mi->nEntriesInUse ); ++i ) {
r5:				if ( mi->wLongsPerEntry == sizeof( mi->FieldIndex.aIndex[0] ) / sizeof( DWORD ) ) { // 3
					s = "'indx' Entry #" + ToString( i + 1 );
					htitmp = OSNodeCreate( hti, nFilePos + 12 + 12 + i * mi->wLongsPerEntry * sizeof( DWORD ), s, "", sizeof( mi->FieldIndex.aIndex[0] ) );
					if ( Settings.nVerbosity >= 2 ) {
						s = "00 Offset: " + ToString( mi->FieldIndex.aIndex[i].dwOffset );
						OSNodeCreateValue( htitmp, s );
						s = "04 Size: " + ToString( (mi->FieldIndex.aIndex[i].dwSize & AVIMetaIndex::AVISTDINDEX_SIZEMASK) );
						if ( mi->TimedIndex.aIndex[i].dwSize & AVIMetaIndex::AVISTDINDEX_DELTAFRAME )
							s+= " (DeltaFrame)";
						OSNodeCreateValue( htitmp, s );
						OSNodeCreateValue( htitmp, "08 OffsetField2: " + ToString( mi->FieldIndex.aIndex[i].dwOffsetField2 ) );
						OSNodeCreateValue( htitmp, "-> Position: " + ToString( mi->FieldIndex.qwBaseOffset + mi->FieldIndex.aIndex[i].dwOffset ) );
						OSNodeCreateValue( htitmp, "-> PositionField2: " + ToString( mi->FieldIndex.qwBaseOffset + mi->FieldIndex.aIndex[i].dwOffsetField2 ) );
					}
				} else { // unknown LongsPerEntry 
					TRACE3( "%s (%s): Undefined LongsPerEntry %u.\n", __FUNCTION__, m_sIFilename.c_str(), mi->wLongsPerEntry );
					s = "'indx' Entry #" + ToString( i + 1 );
					htitmp = OSNodeCreate( hti, nFilePos + 12 + 12 + i * mi->wLongsPerEntry * sizeof( DWORD ), s, "", mi->wLongsPerEntry * sizeof( DWORD ) );
					s = ToString( i * mi->wLongsPerEntry * sizeof( DWORD ) ) + " Unknown: ";
					for ( int j = 0; j < mi->wLongsPerEntry; ++j )
						s += ToString( ((DWORD const*)mi->TimedIndex.aIndex)[i * mi->wLongsPerEntry + j] ) + " ";
					OSNodeCreateValue( htitmp, s );
				}
			}
			if ( Settings.nTraceIndxEntries > 0 && !bFlag && i < mi->nEntriesInUse ) {
				i = mi->nEntriesInUse - 1;
				bFlag = true;
				goto r5;
			}
			break;
		default:
			TRACE3( "%s (%s): Undefined Index Type %x.\n", __FUNCTION__, m_sIFilename.c_str(), mi->bIndexType );
			if ( Settings.nVerbosity >= 2 && (mi->SuperIndex.dwReserved[0] || mi->SuperIndex.dwReserved[1] || mi->SuperIndex.dwReserved[2]) ) {
				OSNodeCreateValue( hti, "12 Reserved1: " + ToString( mi->SuperIndex.dwReserved[0] ) );
				OSNodeCreateValue( hti, "16 Reserved2: " + ToString( mi->SuperIndex.dwReserved[1] ) );
				OSNodeCreateValue( hti, "20 Reserved3: " + ToString( mi->SuperIndex.dwReserved[2] ) );
			}
			for ( i = 0; i < std::min( Settings.nTraceIndxEntries, mi->nEntriesInUse ); ++i ) {
r6:				s = "'indx' Entry #" + ToString( i + 1 );
				htitmp = OSNodeCreate( hti, nFilePos + 12 + 12 + i * mi->wLongsPerEntry * sizeof( DWORD ), s, "", mi->wLongsPerEntry * sizeof( DWORD ) );
				s = ToString( i * mi->wLongsPerEntry * sizeof( DWORD ) ) + " Unknown: ";
				for ( int j = 0; j < mi->wLongsPerEntry; ++j ) 
					s += ToString( ((DWORD const*)mi->TimedIndex.aIndex)[i * mi->wLongsPerEntry + j] ) + " ";
				OSNodeCreateValue( htitmp, s );
			}
			if ( Settings.nTraceIndxEntries > 0 && !bFlag && i < mi->nEntriesInUse ) {
				i = mi->nEntriesInUse - 1;
				bFlag = true;
				goto r6;
			}
			break;
	}
}

void CAVIParser::RIFFDumpAvi_MoviPALChangeEntry( int hti, const AVIPALCHANGE* pc, DWORD nSize ) const
{
	const BYTE* p = reinterpret_cast<const BYTE*>( pc );
	if ( nSize < 4 ) {
		OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Palette change chunk too short (" + ToString( nSize ) + " bytes)!" );
		return;
	}
	const DWORD nCount = (p[1] == 0 ? 256u : p[1]);
	const int htitmp = OSNodeCreateValue( hti, "Palette Change: FirstEntry " + ToString( (DWORD)p[0] ) + ", NumEntries " + ToString( (DWORD)p[1] ) + (p[1] == 0 ? " (256)" : "") + ", Flags 0x" + AVIHex( AVIGetLE16( p + 2 ), 4 ) );
	const std::string sErr = AVICheckPalChange( p, nSize );
	if ( !sErr.empty() )
		OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_ERROR, "Invalid palette change: " + sErr + "!" );
	if ( Settings.nVerbosity >= 3 ) {
		const DWORD nShow = std::min<DWORD>( std::min<DWORD>( nCount, (nSize - 4) / 4 ), 16 );
		for ( DWORD i = 0; i < nShow; ++i ) {
			const BYTE* e = p + 4 + 4 * i;
			OSNodeCreateValue( htitmp, "Entry " + ToString( (DWORD)p[0] + i ) + ": RGB " + ToString( (DWORD)e[0] ) + "," + ToString( (DWORD)e[1] ) + "," + ToString( (DWORD)e[2] ) + ", Flags 0x" + AVIHex( e[3], 2 ) );
		}
		if ( nShow < std::min<DWORD>( nCount, (nSize - 4) / 4 ) )
			OSNodeCreateValue( htitmp, "..." );
	}
}

void CAVIParser::RIFFDumpAvi_MoviSubtitleEntry( int hti, const DIVXSUBTITLESTREAM* p, DWORD nSize, WORD nMode ) const
{
	std::string s;
	s = "00 StartingFrame: " + ToString( p->startingFrame );
	OSNodeCreateValue( hti, s );
	s = "02 Duration: " + ToString( p->duration );
	OSNodeCreateValue( hti, s );
	s = "04 Left: " + ToString( p->left );
	OSNodeCreateValue( hti, s );
	s = "06 Top: " + ToString( p->top );
	OSNodeCreateValue( hti, s );
	s = "08 Right: " + ToString( p->right );
	OSNodeCreateValue( hti, s );
	s = "10 Bottom: " + ToString( p->bot );
	OSNodeCreateValue( hti, s );
	s = "12 EvenStartPos: " + ToString( p->evenStartPos );
	OSNodeCreateValue( hti, s );
	s = "14 OddStartPos: " + ToString( p->oddStartPos );
	OSNodeCreateValue( hti, s );
	if ( nMode == DIVXSUBTITLEFORMAT::DVX_SUBT_MODE_TEXT && nSize > 16 ) {
		const char* pText = reinterpret_cast<const char*>( p->subtitleData );
		s = "16 Data: \"" + ToStringFromLatin1( pText, strnlen( pText, nSize - 16 ) ) + "\"";
		OSNodeCreateValue( hti, s );
	}
}


void CAVIParser::RIFFDumpAvi_VprpHeader( int hti, const VideoPropHeader* p, DWORD nSize ) const
{
std::string s;

	TRACE2( "%s (%s): VPRP Header.\n", __FUNCTION__, m_sIFilename.c_str() );
	if ( nSize != sizeof( VideoPropHeader ) + p->nbFieldPerFrame * sizeof( VideoPropHeader::VIDEO_FIELD_DESC ) )
		OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_WARNING, "Unknown Token Size!" );
	s = "00 VideoFormatToken: " + ToString( p->VideoFormatToken ); 
	switch ( p->VideoFormatToken ) {
	case VideoPropHeader::FORMAT_PAL_SQUARE:
		s+= " (PAL Square)";
		break;
	case VideoPropHeader::FORMAT_PAL_CCIR_601:
		s+= " (PAL CCIR 601)";
		break;
	case VideoPropHeader::FORMAT_NTSC_SQUARE:
		s+= " (NTSC Square)";
		break;
	case VideoPropHeader::FORMAT_NTSC_CCIR_601:
		s+= " (NTSC CCIR 601)";
		break;
	case VideoPropHeader::FORMAT_UNKNOWN:
		s+= " (Unknown)";
		break;
	default:
		s += " (unknown)";
		break;
	}
	OSNodeCreateValue( hti, s );
	s = "04 VideoStandard: " + ToString( p->VideoStandard ); 
	switch ( p->VideoStandard ) {
	case VideoPropHeader::STANDARD_PAL:
		s+= " (PAL)";
		break;
	case VideoPropHeader::STANDARD_NTSC:
		s+= " (NTSC)";
		break;
	case VideoPropHeader::STANDARD_SECAM:
		s+= " (SECAM)";
		break;
	case VideoPropHeader::STANDARD_UNKNOWN:
		s+= " (Unknown)";
		break;
	default:
		s += " (unknown)";
		break;
	}
	OSNodeCreateValue( hti, s );
	s = "08 VerticalRefreshRate: " + ToString( p->dwVerticalRefreshRate ); 
	OSNodeCreateValue( hti, s );
	s = "12 HTotalInT: " + ToString( p->dwHTotalInT ); 
	OSNodeCreateValue( hti, s );
	s = "16 VTotalInLines: " + ToString( p->dwVTotalInLines ); 
	OSNodeCreateValue( hti, s );
	s = "20 FrameAspectRatio: 0x" + ToHexString( p->dwFrameAspectRatio ) + " " + ToString( HIWORD(p->dwFrameAspectRatio) ) + ":" + ToString( LOWORD(p->dwFrameAspectRatio) ); 
	OSNodeCreateValue( hti, s );
	s = "24 FrameWidthInPixels: " + ToString( p->dwFrameWidthInPixels ); 
	OSNodeCreateValue( hti, s );
	s = "28 FrameHeightInLines: " + ToString( p->dwFrameHeightInLines ); 
	OSNodeCreateValue( hti, s );
	s = "32 FieldPerFrame: " + ToString( p->nbFieldPerFrame ); 
	OSNodeCreateValue( hti, s );
	for ( DWORD i = 0; i < p->nbFieldPerFrame && nSize >= sizeof( VideoPropHeader ) + (i + 1) * sizeof( VideoPropHeader::VIDEO_FIELD_DESC ); ++i ) {
		s = "Video Field Descriptor Entry #" + ToString( i + 1 ) + " " + ToString( sizeof( VideoPropHeader::VIDEO_FIELD_DESC ) );
		int htitmp = OSNodeCreate( hti, GetReadPos(), s );
		s = "00 CompressedBMHeight: " + ToString( p->FieldInfo[i].CompressedBMHeight );
		OSNodeCreateValue( htitmp, s );
		s = "04 CompressedBMWidth: " + ToString( p->FieldInfo[i].CompressedBMWidth );
		OSNodeCreateValue( htitmp, s );
		s = "08 ValidBMHeight: " + ToString( p->FieldInfo[i].ValidBMHeight );
		OSNodeCreateValue( htitmp, s );
		s = "12 ValidBMWidth: " + ToString( p->FieldInfo[i].ValidBMWidth );
		OSNodeCreateValue( htitmp, s );
		s = "16 ValidBMXOffset: " + ToString( p->FieldInfo[i].ValidBMXOffset );
		OSNodeCreateValue( htitmp, s );
		s = "20 ValidBMYOffset: " + ToString( p->FieldInfo[i].ValidBMYOffset );
		OSNodeCreateValue( htitmp, s );
		s = "24 VideoXOffsetInT: " + ToString( p->FieldInfo[i].VideoXOffsetInT );
		OSNodeCreateValue( htitmp, s );
		s = "28 VideoYValidStartLine: " + ToString( p->FieldInfo[i].VideoYValidStartLine );
		OSNodeCreateValue( htitmp, s );
	}
}


void CAVIParser::RIFFDumpAvi_Idx1Entry( int hti, const AVIINDEXENTRY* ie, QWORD nReadFileMoviPos, DWORD /*nSize*/ ) const
{
std::string s;

if ( Settings.nVerbosity >= 2 ) {
		s = "00 ckid: " + FCCToString( ie->ckid );
		OSNodeCreateValue( hti, s );
		s = "04 Flags: 0x" + ToHexString( ie->dwFlags );
		int htitmp = OSNodeCreateValue(hti, s);
		OSNodeCreateValue( htitmp, "'LIST'-chunk", (ie->dwFlags & AVIINDEXENTRY::AVIIF_LIST) != 0 );
		OSNodeCreateValue( htitmp, "KeyFrame", (ie->dwFlags & AVIINDEXENTRY::AVIIF_KEYFRAME) != 0 );
		OSNodeCreateValue( htitmp, "Midpart", (ie->dwFlags & AVIINDEXENTRY::AVIIF_MIDPART) != 0 );
		OSNodeCreateValue( htitmp, "Firstpart", (ie->dwFlags & AVIINDEXENTRY::AVIIF_FIRSTPART) != 0 );
		OSNodeCreateValue( htitmp, "Lastpart", (ie->dwFlags & AVIINDEXENTRY::AVIIF_LASTPART) != 0 );
		OSNodeCreateValue( htitmp, "NoTime", (ie->dwFlags & AVIINDEXENTRY::AVIIF_NO_TIME) != 0 );
		s = "08 ChunkOffset: " + ToString( ie->dwChunkOffset );
		OSNodeCreateValue( hti, s );
		s = "12 ChunkLength: " + ToString( ie->dwChunkLength );
		OSNodeCreateValue( hti, s );
		s = "-> Position: " + ToString( (m_pAVIDesc->m_bIdx1Absolute ? (QWORD)0 : nReadFileMoviPos) + ie->dwChunkOffset );
		OSNodeCreateValue( hti, s );
	}
}

bool CAVIParser::CheckConsistency( int hti ) const
{
#ifdef _CONSOLE
	std::cout << '\n';
#endif

	// Initial Frames
	for ( WORD i = 0; i < m_pAVIDesc->GetStreamCount(); ++i ) {
		AVIStreamHeader* pash = m_pAVIDesc->m_vpAVIStreamHeader[i];
		pash->nInitialFrames = 0;
		for ( DWORD j = 0; j < m_pAVIDesc->m_vpFrameEntries.size(); ++j ) {
			if ( HIFCC_NUM(m_pAVIDesc->m_vpFrameEntries[j]->m_fcc) == i )
				break;
			pash->nInitialFrames++;
		}
	}

	// Interleaved
	for ( WORD i = 0; i < m_pAVIDesc->GetStreamCount(); ++i ) {
		const AVIStreamHeader* pasha = m_pAVIDesc->m_vpAVIStreamHeader[i];
		if ( pasha->m_AVIStrhChunk.fccType == FCC('auds') ) {
			const AVIStreamHeader* pashv = nullptr;
			for ( WORD j = 0; j < m_pAVIDesc->GetStreamCount(); ++j ) {
				if ( m_pAVIDesc->m_vpAVIStreamHeader[j]->IsVideoStream() ) {
					pashv = m_pAVIDesc->m_vpAVIStreamHeader[j];
					break;
				}
			}
			if ( !pashv )
				break;
			const DWORD nca = pasha->GetCounterFrames();
			const DWORD ncv = pashv->GetCounterFrames();
			if ( nca > 1 && ncv > 1 ) {
				DWORD npa = 0, npv = 0;
				for ( DWORD k = 0; k < m_pAVIDesc->m_vpFrameEntries.size(); ++k ) {
					if ( HIFCC_NUM(m_pAVIDesc->m_vpFrameEntries[k]->m_fcc) == i ) {
						++npa;
						if ( npa == nca )
							break;
						if ( npv > 0 && npv < ncv ) {
							m_pAVIDesc->m_bIsInterleaved = true;
							break;
						}
					} else if ( HIFCC_NUM(m_pAVIDesc->m_vpFrameEntries[k]->m_fcc) == pashv->nSrcStreamNr ) {
						++npv;
						if ( npv == ncv )
							break;
						if ( npa > 0 && npa < nca ) {
							m_pAVIDesc->m_bIsInterleaved = true;
							break;
						}
					}
				}
			}
			break;
		}
	}

#if 0 // I-Frames bestimmen anhand der Größe... funktioniert nicht

	const AVIStreamHeader* pashv = nullptr;
	for ( WORD j = 0; j < m_pAVIDesc->GetStreamCount(); ++j ) {
		if ( m_pAVIDesc->m_vpAVIStreamHeader[j]->IsVideoStream() ) {
			pashv = m_pAVIDesc->m_vpAVIStreamHeader[j];
			break;
		}
	}

	DWORD nMin = -1, nMax = 0;
	for ( DWORD k = 0; k < m_pAVIDesc->m_vpFrameEntries.size(); ++k ) {
		if ( HIFCC_NUM(m_pAVIDesc->m_vpFrameEntries[k]->m_fcc) == pashv->nSrcStreamNr ) {
			if ( m_pAVIDesc->m_vpFrameEntries[k]->m_nSize > 4 && m_pAVIDesc->m_vpFrameEntries[k]->m_nSize < nMin ) {
				nMin = m_pAVIDesc->m_vpFrameEntries[k]->m_nSize;
				TRACE2( "Min %d: %d\n", k, m_pAVIDesc->m_vpFrameEntries[k]->m_nSize );
			} 
			if ( m_pAVIDesc->m_vpFrameEntries[k]->m_nSize > nMax ) {
				nMax = m_pAVIDesc->m_vpFrameEntries[k]->m_nSize;
				TRACE2( "Max %d: %d\n", k, m_pAVIDesc->m_vpFrameEntries[k]->m_nSize );
			}
		}
	}

	QWORD nClust1 = 0, nClust2 = 0;
	DWORD nCount1 = 0, nCount2 = 0;
	for ( DWORD k = 0; k < m_pAVIDesc->m_vpFrameEntries.size(); ++k ) {
		if ( HIFCC_NUM(m_pAVIDesc->m_vpFrameEntries[k]->m_fcc) == pashv->nSrcStreamNr ) {
			DWORD nSize = m_pAVIDesc->m_vpFrameEntries[k]->m_nSize;
			if ( nSize - nMin <= nMax - nSize ) {
				nCount1++, nClust1 += nSize;
				if ( m_pAVIDesc->m_vpFrameEntries[k]->m_nFlags & AVIINDEXENTRY::AVIIF_KEYFRAME )
					TRACE2( "min mismatch %d: %d\n", k, nSize );
			} else {
				nCount2++, nClust2 += nSize;
				if ( (m_pAVIDesc->m_vpFrameEntries[k]->m_nFlags & AVIINDEXENTRY::AVIIF_KEYFRAME) == 0 )
					TRACE2( "max mismatch %d: %d\n", k, nSize );
			}
		}
	}

	if ( nCount1 > 0 )
		nClust1 /= nCount1;
	if ( nCount2 > 0 )
		nClust2 /= nCount2;


#endif

	std::string s;
	hti = OSNodeCreate( hti, "Statistics" );
	if ( Settings.nVerbosity >= 3 ) {
		QWORD nSizeOverhead = GetReadFileSize() - m_nSizePayload;
		s = "Overhead Size " + ToString( nSizeOverhead ) + ", approx. " + ToString( (int)(((double)nSizeOverhead / GetReadFileSize()) * 100 + .5) ) + "% (including wasted " + ToString( m_nJunkSize ) + ")";
		OSNodeCreateValue( hti, s );
	}
	if ( ((m_pAVIDesc->m_AVIMainHeader.dwFlags & AVIMAINHEADER::AVIF_ISINTERLEAVED) == 0) && m_pAVIDesc->m_bIsInterleaved )
		OSNodeCreateValue( hti, "Audio/Video interleaved, but ISINTERLEAVED not set!" );
	else if ( !m_pAVIDesc->m_bIsInterleaved && ((m_pAVIDesc->m_AVIMainHeader.dwFlags & AVIMAINHEADER::AVIF_ISINTERLEAVED)) ) 
		OSNodeCreateValue( hti, "Audio/Video not interleaved, but ISINTERLEAVED set!" );

	if ( !m_pAVIDesc->m_bMustUseIndex && (m_pAVIDesc->m_AVIMainHeader.dwFlags & AVIMAINHEADER::AVIF_MUSTUSEINDEX) 
			&& m_pAVIDesc->m_bIntraFrameIndex && !m_pAVIDesc->m_bHasIdx1 && m_pAVIDesc->m_bExtHeader /* kein idx1 und indx*/ ) {
		m_pAVIDesc->m_bMustUseIndex  = true;
		OSNodeCreateValue( hti, "This may be a low-overhead AVI (multiple frames in one chunk)!" );
		// TODO außerdem sind die # gezählte Frames < extheader.dwtotalframes, aber index frames == totalframes
	} else	if ( !m_pAVIDesc->m_bMustUseIndex && (m_pAVIDesc->m_AVIMainHeader.dwFlags & AVIMAINHEADER::AVIF_MUSTUSEINDEX) )
		OSNodeCreateValue( hti, "Index does not define out-of-sequence/duplicate frames, but AVIF_MUSTUSEINDEX is set in AVIMainHeader!" );
	else if ( m_pAVIDesc->m_bMustUseIndex && ((m_pAVIDesc->m_AVIMainHeader.dwFlags & AVIMAINHEADER::AVIF_MUSTUSEINDEX) == 0) )
		OSNodeCreateValue( hti, "Index defines out-of-sequence/duplicate frames, but AVIF_MUSTUSEINDEX is not set in AVIMainHeader!" );

	// Ist AVIINDEX_LIST gesetzt, dann müssen auch REC-Frames im movi vorkommen und die Anzahl gleich sein, wie ist das aber auf die Streams verteilt?
	// SegmentCount == 0 && !m_pAVIDesc->m_bExtHeader...

	bool bFlagVids = false, bFlagAuds = false;
	for ( size_t i = 0; i < m_pAVIDesc->m_vpAVIStreamHeader.size(); ++i ) {
		const AVIStreamHeader *pash = m_pAVIDesc->m_vpAVIStreamHeader[i];
		s = "AVIStreamHeader #" + ToString( (WORD)i ) + " " + FCCToString( pash->m_AVIStrhChunk.fccType );
		int htitmp = OSNodeCreateValue( hti, s );
//		const AVIStreamElement *sf = &pash->m_AVIStrfChunk;
//		if ( ((m_pAVIDesc->m_AVIMainHeader.dwFlags & AVIF_ISINTERLEAVED) == 0) && sh->dwInitialFrames ) // glaub nicht, dass das stimmt...
//			o << "AVIMainHeader ISINTERLEAVED Flag not set, but AVIStreamHeader Initial Frames: " << sh->dwInitialFrames << "!\n";
		if ( pash->nInitialFrames + 1 < m_pAVIDesc->m_vpFrameEntries.size() && pash->nInitialFrames != pash->m_AVIStrhChunk.dwInitialFrames ) {
			s = "Initial Frames detected " + ToString( pash->nInitialFrames ) + ", AVIStreamHeader Initial Frames: " + ToString( pash->m_AVIStrhChunk.dwInitialFrames ) + "!";
			OSNodeCreateValue( htitmp, s );
		}

		DWORD nCountIX = pash->GetCounterIXFrames();
		if ( pash->mFOURCCCounter.contains(FCC('indx')) ) {
			if ( nCountIX == 0 )
				OSNodeCreateValue( htitmp, "'indx'-Entries detected, but no 'ix##'-Entries!" );
			if ( !m_pAVIDesc->m_bExtHeader ) 
				OSNodeCreateValue( htitmp, "'indx'-Entries detected, but ODML-Header not found!" );
		} else {
			if ( nCountIX > 0 ) 
				OSNodeCreateValue( htitmp, "No 'indx'-Entries detected, but 'ix##'-Entries!" );
			if ( m_pAVIDesc->m_bExtHeader ) 
				OSNodeCreateValue( htitmp, "No 'indx'-Entries detected, but ODML-Header found!" );
		}

		if ( pash->IsVideoStream() ) {
			if ( bFlagVids )
				OSNodeCreateValue( htitmp, "More than one 'vids'/'iavs'-Stream detected!" );
			bFlagVids = true;
			if ( pash->m_AVIStrhChunk.fccType == FCC('iavs') )
				bFlagAuds = true; // Bereits im Video enthalten...
			DWORD nVideoFrames = pash->GetCounterFrames();
			if ( Settings.nFastmodeCount == 0 ) {
				s = "Chunks detected, 'Idx1'-Index (KeyFrames) and ODML-Index Entries";
				int hti3 = OSNodeCreateValue( htitmp, s );
				AVIStreamHeader::MCOUNTER::const_iterator it = pash->mFOURCCCounter.begin();
				if ( it == pash->mFOURCCCounter.end() )
					OSNodeCreateValue( hti3, "Detected no chunks at all for this stream!" );
				for ( ; it != pash->mFOURCCCounter.end(); ++it ) {
					s = FCCToString( it->first ) + ": " + ToString( it->second.frames ) + " (Dropped: " + ToString( it->second.droppedframes ) + "), 'Idx1': " + ToString( it->second.oldindex ) + " (Key: " + ToString( it->second.keyframes ) + "), ODML: " + ToString( it->second.odmlindex );
					OSNodeCreateValue( hti3, s );
				}

//				OSNodeCreateValue( hti3, "Stream Payload Total Size in Bytes: " + ToString( pash->nStreamSize ) ); only countet for 'auds'
				if ( !m_pAVIDesc->m_bExtHeader && nVideoFrames != m_pAVIDesc->m_AVIMainHeader.dwTotalFrames ) {
					s = "Video Frames detected: " + ToString( nVideoFrames ) + " AVIMainHeader Frames: " + ToString( m_pAVIDesc->m_AVIMainHeader.dwTotalFrames ) + "!";
					OSNodeCreateValue( htitmp, s );
				}
				if ( m_pAVIDesc->m_bExtHeader && nVideoFrames != m_pAVIDesc->m_AVIExtHeader.dwGrandFrames ) {
					s = "Video Frames detected: " + ToString( nVideoFrames ) + " AVIExtHeader Frames: " + ToString( m_pAVIDesc->m_AVIExtHeader.dwGrandFrames ) + "!";
					OSNodeCreateValue( htitmp, s );
				}
				DWORD nIdx1 = 0, nKeys = 0, nODML = 0;
				for ( const auto& c : pash->mFOURCCCounter ) {
					nIdx1 += c.second.oldindex;
					nKeys += c.second.keyframes;
					nODML += c.second.odmlindex;
				}
				const DWORD nFlags = m_pAVIDesc->m_AVIMainHeader.dwFlags;
				if ( nIdx1 > 0 && nKeys == 0 && (nFlags & AVIMAINHEADER::AVIF_TRUSTCKTYPE) != 0 )
					OSNodeCreateValue( htitmp, "No KeyFrames detected, but TRUSTCKTYPE set in AVIMainHeader!" );
				if ( nIdx1 > 0 && (nFlags & (AVIMAINHEADER::AVIF_HASINDEX | AVIMAINHEADER::AVIF_MUSTUSEINDEX)) == 0 )
					OSNodeCreateValue( htitmp, "Video Index Frames detected, but HASINDEX not set in AVIMainHeader!" );
				if ( Settings.bCheckIndex && !m_pAVIDesc->m_bHasIdx1 && nODML == 0 && (nFlags & (AVIMAINHEADER::AVIF_HASINDEX | AVIMAINHEADER::AVIF_MUSTUSEINDEX)) != 0 )
					OSNodeCreateValue( htitmp, "No Video Index Frames detected, but HASINDEX or MUSTUSEINDEX set in AVIMainHeader!" );

				if ( m_bPaletteChange && (pash->m_AVIStrhChunk.dwFlags & AVISTREAMHEADER::AVISF_VIDEO_PALCHANGES) == 0 )
					OSNodeCreateValue( htitmp, "Stream contains AVIPaletteChanges, but AVIStreamHeader-Flag is not set!" );
				else if ( !m_bPaletteChange && (pash->m_AVIStrhChunk.dwFlags & AVISTREAMHEADER::AVISF_VIDEO_PALCHANGES) )
					OSNodeCreateValue( htitmp, "Stream contains no AVIPaletteChanges, but AVIStreamHeader-Flag is set!" );
				if ( m_bPaletteChange && pash->m_AVIStrfChunk.data.pbh->biBitCount > 8 )
					OSNodeCreateValue( htitmp, "Stream contains AVIPaletteChanges, but there are more than 8-bit-colors in AVIStreamFormat-Header set!" );
				if ( nVideoFrames != pash->m_AVIStrhChunk.dwLength ) {
					s = "Video Frames detected: " + ToString( nVideoFrames ) + " AVIStreamHeader Length: " + ToString( pash->m_AVIStrhChunk.dwLength ) + "!";
					OSNodeCreateValue( htitmp, s );
				}
			}
		}
		else if ( pash->m_AVIStrhChunk.fccType == FCC('auds') ) {
			// const WAVEFORMATEX *wf = sf->data.pwf;
			if ( bFlagAuds )
				OSNodeCreateValue( htitmp, "More than one 'auds'-Stream detected!" );
			bFlagAuds = true;
			if ( Settings.nFastmodeCount == 0 ) {
				s = "Chunks detected, 'Idx1'-Index (KeyFrames) and ODML-Index Entries";
				int hti3 = OSNodeCreateValue( htitmp, s );
				AVIStreamHeader::MCOUNTER::const_iterator it = pash->mFOURCCCounter.begin();
				if ( it == pash->mFOURCCCounter.end() )
					OSNodeCreateValue( hti3, "Detected no chunks at all for this stream!" );
				for ( ; it != pash->mFOURCCCounter.end(); ++it ) {
				// *** Info: 'ix00'-Chunks detected: xxxxxx, 'Idx1' Entries: xxxxxx (Key: xxxxxx), ODML-Index En
					s = FCCToString( it->first ) + ": " + ToString( it->second.frames ) + " (Dropped: " + ToString( it->second.droppedframes ) + "), 'Idx1': " + ToString( it->second.oldindex ) + " (Key: " + ToString( it->second.keyframes ) + "), ODML: " + ToString( it->second.odmlindex );
					OSNodeCreateValue( hti3, s );
				}

				hti3 = OSNodeCreateValue( htitmp, "'auds'-Stream Payload Total Size in Bytes: " + ToString( pash->nStreamSize ) );
				if ( pash->m_AVIStrhChunk.dwScale != 0 && pash->nStreamSize / pash->m_AVIStrhChunk.dwScale != pash->m_AVIStrhChunk.dwLength ) {
					s = "Mismatching 'strh' Length: " + ToString( pash->m_AVIStrhChunk.dwLength ) + " * Scale: " + ToString( pash->m_AVIStrhChunk.dwScale ) + " = " + ToString( pash->m_AVIStrhChunk.dwLength * pash->m_AVIStrhChunk.dwScale ) + "!";
					OSNodeCreateValue( hti3, s );
				}
				double dLen = pash->GetLengthMSec() / 1000.0;
				if ( dLen < 1.0 ) dLen = 1.0;
				if ( std::abs((long long)pash->m_AVIStrfChunk.data.pwf->nAvgBytesPerSec - (DWORD)(pash->nStreamSize / dLen + 1) ) > 10 ) {
					s = "Avg Bytes/sec: " + ToString( (DWORD)(pash->nStreamSize / dLen + 1) ) + ", StreamHeader Avg Bytes/sec: " + ToString( pash->m_AVIStrfChunk.data.pwf->nAvgBytesPerSec ) + "!";
					OSNodeCreateValue( htitmp, s );
				}

	//			if ( m_framesaudio != sh->dwLength )
	//				o << "Audio Frames detected: " << m_framesaudio << " AVIStreamHeader Length: " << sh->dwLength << "!\n";
			}
			// Global den DV-Typ speichern und dann hier abfragen bze. umgekehrt auch...
//			if ( pash->fccHandler == FCC('dvsd' ) && pash->fccType == FCC('iavs' ) )
//				o << "DV Type 1 may  not have 'auds' stream!\n";
		} else if ( pash->m_AVIStrhChunk.fccType == FCC('txts') || pash->m_AVIStrhChunk.fccType == FCC('mids') ) {
			if ( Settings.nFastmodeCount == 0 ) {
				s = "Chunks detected, 'Idx1'-Index (KeyFrames) and ODML-Index Entries";
				int hti3 = OSNodeCreateValue( htitmp, s );
				AVIStreamHeader::MCOUNTER::const_iterator it = pash->mFOURCCCounter.begin();
				if ( it == pash->mFOURCCCounter.end() )
					OSNodeCreateValue( hti3, "Detected no chunks at all for this stream!" );
				for ( ; it != pash->mFOURCCCounter.end(); ++it ) {
					s = FCCToString( it->first ) + ": " + ToString( it->second.frames ) + " (Dropped: " + ToString( it->second.droppedframes ) + "), 'Idx1': " + ToString( it->second.oldindex ) + " (Key: " + ToString( it->second.keyframes ) + "), ODML: " + ToString( it->second.odmlindex );
					OSNodeCreateValue( hti3, s );
				}
//				OSNodeCreateValue( htitmp, "Stream Payload Total Size in Bytes: " + ToString( pash->nStreamSize ) ); only counted for auds
			}
			OSNodeCreateValue( htitmp, "Nothing else known about 'txts'/'mids' Streams" );
		} else
			OSNodeCreateValue( htitmp, "Unknown stream type" );
		if ( pash->m_AVIStrhChunk.dwSuggestedBufferSize != 0 && pash->m_AVIStrhChunk.dwSuggestedBufferSize < pash->nMaxElementSize ) { // 0 is ok for dwSuggestedBufferSize
			s = "SuggestedBufferSize " + ToString( pash->m_AVIStrhChunk.dwSuggestedBufferSize ) + " is smaller than the largest chunk (" + ToString( pash->nMaxElementSize ) + ")!";
			OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_WARNING, s );
		} else if ( Settings.nFastmodeCount == 0 && pash->nMaxElementSize > 0 && pash->m_AVIStrhChunk.dwSuggestedBufferSize / 4 > pash->nMaxElementSize ) {
			s = "SuggestedBufferSize " + ToString( pash->m_AVIStrhChunk.dwSuggestedBufferSize ) + " is more than 4 times the largest chunk (" + ToString( pash->nMaxElementSize ) + ").";
			OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_INFO, s );
		} else if ( pash->m_AVIStrhChunk.dwSuggestedBufferSize > pash->nMaxElementSize + 16 ) {
			s = "Max Frame Size detected: " + ToString( pash->nMaxElementSize ) + " SuggestedBufferSize: " + ToString( pash->m_AVIStrhChunk.dwSuggestedBufferSize ) + "!";
			OSNodeCreateValue( htitmp, s );
		}
		CheckStreamAnalysis( htitmp, pash );
	}
	if ( !bFlagVids )
		OSNodeCreateValue( hti, "No 'vids'-Stream detected!" );
	if ( !bFlagAuds )
		OSNodeCreateValue( hti, "No 'auds'-Stream detected!" );
	CheckInterleave( hti );
	CheckFileLimits( hti );
	return true;
}

bool CAVIParser::RIFFCheckAvi_IndxChunk( int hti, const AVIMetaIndex* mi, bool bHeader ) const
{
	if ( mi->bIndexType == AVIMetaIndex::AVI_INDEX_OF_INDEXES ) { // SuperIndex
		// FOURCC == 'indx'; ChunkId == id, Header
		if ( !bHeader ) {
			OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Wrong Location of IndexOfIndexes, should be in Header!" );
			return false;
		}
		if ( mi->wLongsPerEntry != 4 ) {
			OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "LongsPerEntry != 4 for IndexOfIndexes!" );
			return false;
		}
		if ( mi->bIndexSubType != 0 && mi->bIndexSubType != AVIMetaIndex::AVI_INDEX_SUB_2FIELD ) {
			OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Wrong IndexSubType for IndexOfIndexes!" );
			return false;
		}
	} else if ( mi->bIndexType == AVIMetaIndex::AVI_INDEX_OF_CHUNKS ) { // StandardIndex
		// FOURCC == 'indx' or '##ix'; ChunkId == id
		if ( mi->wLongsPerEntry == 2 ) {
			if ( mi->bIndexSubType != 0 ) {
				OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Wrong IndexSubType for IndexOfChunks!" );
				return false;
			}
		} else if ( mi->wLongsPerEntry == 3 ) {
			// FOURCC == '##ix'; VideoStream
			if ( mi->bIndexSubType != AVIMetaIndex::AVI_INDEX_SUB_2FIELD ) {
				OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_WARNING, "Wrong IndexSubType for IndexOfTimedChunks!" );
				return false;
			}
//			if ( LOFCC(FCC(mi->dwChunkId)) != LOFCC(FCC('##dc')) && LOFCC(FCC(mi->dwChunkId)) != LOFCC(FCC('##db')) && LOFCC(FCC(mi->dwChunkId)) != LOFCC(FCC('##iv')) && LOFCC(FCC(mi->dwChunkId)) != LOFCC(FCC('##IV')) ) {
//				OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Wrong FOURCC, should be '##dc' or '##db' for IndexOfDiscontinuedTimecode!" );
//				return false;
//			}
		} else {
			OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Wrong IndexOfChunks!" );
			return false;
		}
	} else if ( mi->bIndexType == AVIMetaIndex::AVI_INDEX_OF_TIMED_CHUNKS ) { // TimedIndex
		if ( bHeader ) {
			OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Wrong Location of IndexOfTimedChunks, should be in 'movi'!" );
			return false;
		}
		// FOURCC == 'indx' or '##ix'; ChunkId == id
		if ( mi->wLongsPerEntry != 3 ) {
			OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "LongsPerEntry != 3 for IndexOfTimedChunks!" );
			return false;
		}
		if ( mi->bIndexSubType != 0 ) {
			OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Wrong IndexSubType for IndexOfTimedChunks!" );
			return false;
		}
	} else if ( mi->bIndexType == AVIMetaIndex::AVI_INDEX_IS_DATA ) { // TimecodeIndex, DiscontinuedTimecode
		if ( bHeader ) {
			OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Wrong Location of IndexOfTimecode, should be in 'movi'!" );
			return false;
		}
		// FOURCC == 'indx' or '##ix'; ChunkId == 'xxxx'
		if ( mi->wLongsPerEntry == 4 ) {
			if ( mi->bIndexSubType != 0 ) {
				OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Wrong IndexSubType for IndexOfTimecode!" );
				return false;
			}
			if ( FCC(mi->dwChunkId) != FCC('time') ) {
				OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Wrong FOURCC, should be 'time' for IndexOfTimecode!" );
				return false;
			}
		} else if ( mi->wLongsPerEntry == 7 ) {
			if ( mi->bIndexSubType != 0 ) {
				OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Wrong IndexSubType for IndexOfDiscontinuedTimecode!" );
				return false;
			}
			if ( FCC(mi->dwChunkId) != FCC('tcdl') ) {
				OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Wrong FOURCC, should be 'time' for IndexOfDiscontinuedTimecode!" );
				return false;
			}
		} else {
			OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Wrong IndexOfTimecode!" );
			return false;
		}
	}
	return true;
}



inline DWORD DVPOS( BYTE s, BYTE b ) /*const*/ { return ((WORD)s * 150u * 80u + (WORD)b * 80u); } // Sequence, Block
bool CAVIParser::ExtractAudioFromDVFrame( int hti, DWORD nFrameSize, BYTE** ppAudio, DWORD& nAudioSize ) const
{
	WORD nSequenceLength;
	if ( nFrameSize == 144000 ) // PAL
		nSequenceLength = 12;
	else if ( nFrameSize == 120000 ) // NTSC
		nSequenceLength = 10;
	else 
		return false;

	nAudioSize = nSequenceLength * 9u * 76u;
	BYTE* pFrame = new BYTE[nFrameSize]; 
	*ppAudio = new BYTE[nAudioSize];

	// struct DIFBlock { BYTE id[3], h, payload[76]; };
	ReadBytes( pFrame, nFrameSize, hti );
	WORD n = 0;
	for ( BYTE i = 0; i < nSequenceLength; ++i ) {
		for ( BYTE j = 0; j < 150; ++j ) {
			if ( j == 6 || ((j - 6) % 16) == 0 ) {
				const BYTE* as = pFrame + DVPOS(i, j);
//				if ( as[3] == 0x50 || as[3] == 0x51 ) {
				if ( as[3] == 0x50 ) {
					memcpy( *ppAudio + n * 76, as + 4, 76 );
					++n;
				}
//				std::cout << '\n' << i << ", " << j;
//				DumpBytes( p + i * 150 * 80 + j * 80, 80, hti );
			}
		}
	}
	delete[] pFrame;
	nAudioSize = n * 76u;
	return true;
}


bool CAVIParser::Sample_DVPayload( int hti, DVFRAMEINFO* pi, DWORD nFrameSize, const BYTE* pFrame ) const
{
	WORD nSequenceLength;
	if ( nFrameSize == 144000 ) // PAL
		nSequenceLength = 12;
	else if ( nFrameSize == 120000 ) // NTSC
		nSequenceLength = 10;
	else {
		OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Frame size is not DV compliant (144000/120000)" );
		return false;
	}

	bool b1 = false, b2 = false, b3 = false, b4 = false, b5 = false;

	struct DIFBlock { BYTE id[3], h, payload[76]; };
	for ( BYTE s = 0; s < nSequenceLength; ++s ) {
		for ( BYTE b = 0; b < 150; ++b ) {
			if ( b1 && b2 && b3 && b4 && b5 )
				return true;
			const DIFBlock* p = reinterpret_cast<const DIFBlock*>( pFrame + DVPOS(s, b) );
			if ( (p->id[0] & 0xf0) == 0x70 && p->h == 0x50 && p->payload[2] != 0xff && !b5 ) { // AAUX
				if ( Settings.nVerbosity >= 5 ) {
					int htitmp = OSNodeCreate( hti, DVPOS(s, b), "SeqNo: " + ToString( (int)s ) + ", BlockNo: " + ToString( (int)b ) );
					DumpBytes( p, 80, htitmp );
				}
				pi->aaux_as_pc4.b = p->payload[3];
				b5 = true;
			}
#if 0
				switch(aaux_as_pc4 & 0x38) {
				case 0x00:
					samplingRate = 48000;
					mSamplesPerSet		= isPAL ? 19200 : 16016;
					mMinimumFrameSize	= isPAL ? 1896 : 1580;
					break;
				case 0x08:
					samplingRate = 44100;
					mSamplesPerSet		= isPAL ? 17640 : 14715;
					mMinimumFrameSize	= isPAL ? 1742 : 1452;
					break;
				case 0x10:
					samplingRate = 32000;
					mSamplesPerSet		= isPAL ? 12800 : 10677;
					mMinimumFrameSize	= isPAL ? 1264 : 1053;
					break;
				}
#endif
			if ( p->id[0] == 0x1f && !b4 ) {
				if ( Settings.nVerbosity >= 5 ) {
					int htitmp = OSNodeCreate( hti, DVPOS(s, b), "SeqNo: " + ToString( (int)s ) + ", BlockNo: " + ToString( (int)b ) );
					DumpBytes( p, 80, htitmp );
				}
				pi->bPAL = (p->h == 0xbf);
//				else if ( p->h == 0x3f )
//					o << "NTSC ";
//				else
//					o << "??? ";
				b4 = true;
			}
			if ( p->id[0] == 0x3f && !b1 ) {
				if ( Settings.nVerbosity >= 5 ) {
					int htitmp = OSNodeCreate( hti, DVPOS(s, b), "SeqNo: " + ToString( (int)s ) + ", BlockNo: " + ToString( (int)b ) );
					DumpBytes( p, 80, htitmp );
				}

				int i = 2; // skip 2 bytes
				if ( p->payload[i] == 0x13 && p->payload[i+1] != 0xff && !b1 ) {
					std::stringstream o;
					o.fill( '0' ); o.flags( std::ios::right );
					o << std::setw(2) << BCD2Int((BYTE)(p->payload[i+4] & 0x3f)) << ":" << std::setw(2) << BCD2Int((BYTE)(p->payload[i+3] & 0x7f)) << ":" << std::setw(2) << BCD2Int((BYTE)(p->payload[i+2] & 0x7f)) << ":" << std::setw(2) << BCD2Int((BYTE)(p->payload[i+1] & 0x3f));
					pi->sTimecode = o.str();
					b1 = true;
					i += 5;
					if ( p->payload[i] == 0x62 ) {
						// skip one
						int year = p->payload[i+4] & 0x3f;
						if ( year < 25 ) year += 2000; else year += 1900;
						std::stringstream o;
						o.fill( '0' ); o.flags( std::ios::right );
						o << year << "-" << std::setw(2) << BCD2Int((BYTE)(p->payload[i+3] & 0x1f)) << "-" << std::setw(2) << BCD2Int((BYTE)(p->payload[i+2] & 0x3f));
						pi->sCreatedDate = o.str();
						i += 5;
						if ( p->payload[i] == 0x63 ) {
							// skip one
							std::stringstream o;
							o.fill( '0' ); o.flags( std::ios::right );
							o << std::setw(2) << BCD2Int((BYTE)(p->payload[i+4] & 0x3f)) << ":" << std::setw(2) << BCD2Int((BYTE)(p->payload[i+3] & 0x7f)) << ":" << std::setw(2) << BCD2Int((BYTE)(p->payload[i+2] & 0x7f));
							pi->sCreatedTime = o.str();
						}
						b3 = true;
					}
				}

			}
			else if ( (p->id[0] & 0xf0) == 0x50 && !(b2 && b3) ) {
				if ( Settings.nVerbosity >= 5 ) {
					int htitmp = OSNodeCreate( hti, DVPOS(s, b), "SeqNo: " + ToString( (int)s ) + ", BlockNo: " + ToString( (int)b ) );
					DumpBytes( p, 80, htitmp );
				}

				int i = 44;
				if ( p->payload[i] == 0x60 && !b4 ) {
					pi->bPAL = (p->payload[i+3] == 0x20);
					b4 = true;
				}
				i += 5;
				if ( p->payload[i] == 0x61 && p->payload[i+1] != 0xff && !b2 ) {
					pi->b16to9 = ((p->payload[i+2] & 0x02) != 0);
					b2 = true;
				}
				i += 5;
				if ( p->payload[i] == 0x62 && !b3 ) {
					// skip one
					int year = p->payload[i+4] & 0x3f;
					if ( year < 25 ) year += 2000; else year += 1900;
					std::stringstream o;
					o.fill( '0' ); o.flags( std::ios::right );
					o << year << "-" << std::setw(2) << BCD2Int((BYTE)(p->payload[i+3] & 0x1f)) << "-" << std::setw(2) << BCD2Int(BYTE(p->payload[i+2] & 0x3f));
					pi->sCreatedDate = o.str();
					i += 5;
					if ( p->payload[i] == 0x63 ) {
						// skip one
						std::stringstream o;
						o.fill( '0' ); o.flags( std::ios::right );
						o << std::setw(2) << BCD2Int((BYTE)(p->payload[i+4] & 0x3f)) << ":" << std::setw(2) << BCD2Int((BYTE)(p->payload[i+3] & 0x7f)) << ":" << std::setw(2) << BCD2Int((BYTE)(p->payload[i+2] & 0x7f));
						pi->sCreatedTime = o.str();
					}
					b3 = true;
				}
			}
		}
	}
	return true;
}

void CAVIParser::RIFFDumpAvi_DVPayload( int hti, DWORD nFrameSize, const BYTE* pFrame ) const
{
	DVFRAMEINFO dvfi;
	if ( !Sample_DVPayload( hti, &dvfi, nFrameSize, pFrame ) )
		return;

	std::string o = "DV: ";

	o += (dvfi.bPAL ? "PAL " : "NTSC ");
	o += (dvfi.b16to9 ? "16:9 " : "4:3 ");
	switch ( dvfi.aaux_as_pc4.smp ) {
	case 0x00:
		o += "48kHz ";
		break;
	case 0x01:
		o += "44.1kHz ";
		break;
	case 0x02:
		o += "32kHz ";
		break;
	}
	if ( dvfi.sTimecode.length() > 0 ) {
		o += " TC: ";
		o += dvfi.sTimecode.c_str(); // keine Ahnung, warum es ohne c_str() nicht geht...
	}
	if ( dvfi.sCreatedDate.length() > 0 ) {
		o += " Date: ";
		o += dvfi.sCreatedDate.c_str(); // keine Ahnung, warum es ohne c_str() nicht geht...
	}
	if ( dvfi.sCreatedTime.length() > 0 ) {
		o += " Time: ";
		o += dvfi.sCreatedTime.c_str(); // keine Ahnung, warum es ohne c_str() nicht geht...
	}

	OSNodeCreateValue( hti, o );
}

const FOURCC CAVIParser::Streams::fccOrder[] = { FCC('iavs'), FCC('vids'), FCC('auds'), FCC('mids'), FCC('txts'), FCC('subs') };

bool CAVIParser::Streams::Create( AVIStreamHeader* pash )
{
	pash->nSrcStreamNr = (WORD)m_pAVIDesc->m_vpAVIStreamHeader.size();
	m_mmStreams[pash->m_AVIStrhChunk.fccType][(WORD)m_pAVIDesc->m_vpAVIStreamHeader.size()] = pash;
	m_pAVIDesc->m_vpAVIStreamHeader.push_back( pash );
	return true;
}

bool CAVIParser::Streams::Renumber()
{
	WORD nStreamNr = 0;
	for ( WORD i = 0; i < sizeof( fccOrder ) / sizeof( fccOrder[0] ); ++i ) {
		for ( mStreamNrAVIStreamHeader::iterator pI = m_mmStreams[fccOrder[i]].begin(); pI != m_mmStreams[fccOrder[i]].end(); ++pI ) {
			if ( pI->second->nSrcStreamNr != nStreamNr ) {
				for ( WORD j = 0; j < m_pAVIDesc->m_vpAVIStreamHeader.size(); ++j ) { // Wenn der Zielstream bereits existiert, diesen umbenennen
					if ( m_pAVIDesc->m_vpAVIStreamHeader[j]->nSrcStreamNr == nStreamNr ) {
						for_each(m_pAVIDesc->m_vpFrameEntries.begin(), m_pAVIDesc->m_vpFrameEntries.end(), [&](AVIFrameEntry* x) { if (HIFCC_NUM(x->m_fcc) == nStreamNr) SETHIFCC_NUM(x->m_fcc, (WORD)(99u - j)); });
						//=for_each(m_pAVIDesc->m_vpFrameEntries.begin(), m_pAVIDesc->m_vpFrameEntries.end(), std::bind2nd(std::mem_fn(&AVIFrameEntry::RenumberStream), std::pair<WORD, WORD>(nStreamNr, (WORD) (99u - j))));
						m_pAVIDesc->m_vpAVIStreamHeader[j]->nSrcStreamNr = 99u - j;
						break;
					}
				}
				for_each( m_pAVIDesc->m_vpFrameEntries.begin(), m_pAVIDesc->m_vpFrameEntries.end(), [&](auto x) { if (HIFCC_NUM(x->m_fcc) == pI->second->nSrcStreamNr) SETHIFCC_NUM(x->m_fcc, nStreamNr); });
				//=for_each(m_pAVIDesc->m_vpFrameEntries.begin(), m_pAVIDesc->m_vpFrameEntries.end(), std::bind2nd(std::mem_fn(&AVIFrameEntry::RenumberStream), std::pair<WORD, WORD>(pI->second->nSrcStreamNr, nStreamNr)));
				pI->second->nSrcStreamNr = 80;
			}
			++nStreamNr;
		}
	}

	// Und jetzt noch die Streamheader umhängen
	WORD j = 0; 
	for ( WORD i = 0; i < sizeof( fccOrder ) / sizeof( fccOrder[0] ); ++i ) {
		for ( mStreamNrAVIStreamHeader::const_iterator pI = m_mmStreams[fccOrder[i]].begin(); pI != m_mmStreams[fccOrder[i]].end(); ++pI ) {
			m_pAVIDesc->m_vpAVIStreamHeader[j++] = pI->second;
		}
	}

	return true;
}

bool CAVIParser::Streams::Erase( int hti )
{
	// OPTIM 

	for ( std::set<WORD>::const_reverse_iterator rit = m_pParser->Settings.vStripStreams.rbegin(); rit != m_pParser->Settings.vStripStreams.rend(); ++rit ) {
		mmFCCTypeStreamNrAVIStreamHeader::iterator it;
		for ( it = m_mmStreams.begin(); it != m_mmStreams.end(); ++it ) {
			if ( it->second.contains( *rit ) ) {
				it->second.erase( *rit ); 
			}
		}

		// elegant aber funktioniert aber nicht ohne mem-leak
//		m_pAVIDesc->m_vpFrameEntries.erase( remove_if( m_pAVIDesc->m_vpFrameEntries.begin(), m_pAVIDesc->m_vpFrameEntries.end(), std::bind2nd(std::mem_fun(&AVIFrameEntry::IsStreamEqual), *rit) ), m_pAVIDesc->m_vpFrameEntries.end() );
		for ( int i = (int)m_pAVIDesc->m_vpFrameEntries.size() - 1; i >= 0; i-- ) { 
			if ( m_pAVIDesc->m_vpFrameEntries[i]->IsStreamEqual( *rit ) ) {
				delete m_pAVIDesc->m_vpFrameEntries[i];
				m_pAVIDesc->m_vpFrameEntries.erase( m_pAVIDesc->m_vpFrameEntries.begin() + i );
			}
		}

		if ( *rit < m_pAVIDesc->m_vpAVIStreamHeader.size() ) {
			m_pParser->OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_INFO, "Erasing Stream #" + ToString( *rit ) );
			delete m_pAVIDesc->m_vpAVIStreamHeader[*rit];
			m_pAVIDesc->m_vpAVIStreamHeader.erase( m_pAVIDesc->m_vpAVIStreamHeader.begin() + *rit );
		}
	}
	return true;
}



void CAVIParser::CalcVectors() const
{
	DWORD nCount1 = 0, nCount2 = 0, nCount3 = 0;
	for ( WORD i = 0; i < m_pAVIDesc->GetStreamCount(); ++i ) {
		if ( m_pAVIDesc->m_vpAVIStreamHeader[i]->m_AVIStrhChunk.fccType != FCC('auds') )
			nCount1 += m_pAVIDesc->m_vpAVIStreamHeader[i]->m_AVIStrhChunk.dwLength;
	}
	nCount2 = m_pAVIDesc->m_AVIMainHeader.dwTotalFrames;
	if ( m_pAVIDesc->m_bExtHeader)
		nCount3 = m_pAVIDesc->m_AVIExtHeader.dwGrandFrames;
	if ( nCount1 & 0x80000000 ) nCount1 = 0;
	if ( nCount2 & 0x80000000 ) nCount2 = 0;
	if ( nCount3 & 0x80000000 ) nCount3 = 0;
	DWORD nCount = std::max( std::max( nCount1, nCount2 ), nCount3 );
	m_pAVIDesc->m_vpFrameEntries.reserve( (size_t)std::min<QWORD>( (QWORD)nCount * 2, GetReadFileSize() / RIFF_CHUNKHEADERSIZE ) ); // room for audio frames...
}

void CAVIParser::DumpWriteIndexEntries( int hti, const vAVIINDEXENTRIES *ie, DWORD nIndex ) const
{
	for ( DWORD i = nIndex > 1 ? nIndex - 1 : 0 ; i < ie->size() && i <= nIndex + 1; ++i ) {
		DumpWriteIndexEntry( hti, ie->at(i), i, false );
	}
}

void CAVIParser::DumpWriteIndexEntry( int hti, const AVIIndexEntry* ie, DWORD nIndex, bool bMessage ) const
{
	std::string s;
	int htitmp = OSNodeCreate( hti, 0, "Index Entry #" + ToString( nIndex ) );
#ifdef _DEBUG
	s = "assigned: " + ToString( ie->m_nAssigned ) + ", flags: 0x" + ToHexString( ie->m_nFlags ) + ", idx1: " + ToString( ie->m_bIdx1 );
#else
	s = "assigned: " + ToString( ie->m_nAssigned ) + ", flags: 0x" + ToHexString( ie->m_nFlags );
#endif
	OSNodeCreateValue( htitmp, s );
	s = "Segment: " + ToString( ie->m_nSegment );
	OSNodeCreateValue( htitmp, s );
	s = "Offset: " + ToString( ie->m_nOffset );
	OSNodeCreateValue( htitmp, s );
	s = "Size: " + ToString( ie->m_nSize );
	OSNodeCreateValue( htitmp, s );
	s = "Position: " + ToString( ie->m_nMoviFilePos );
	OSNodeCreateValue( htitmp, s );
	if ( bMessage ) {
		if ( ie->m_nAssigned == 0 )
			OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_WARNING, "Entry not assigned!" );
		else if ( ie->m_nAssigned > 1 )
			OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_ERROR, "Entry assigned more than once!" );
		if ( ie->m_sMessage.length() > 0 )
			OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_ERROR, ie->m_sMessage.c_str() );
	}
}

// muss nach jedem idx1 und movi-Block aufgerufen werden...
bool CAVIParser::AssignFramesIndex( int hti ) const
{
	if ( !Settings.bCheckIndex )
		return true;
	hti = OSNodeCreateValue( hti, "Assign Index to 'movi'-Entries" );
	OSStatsSet(CIOService::EPARSERSTATE::PS_INDEXCHECK );

	// 1. Test if all Index Entries are ordered sequence
	mvAVIINDEXENTRIES::const_iterator pI;
	for ( pI = m_pAVIDesc->m_mvpIndexEntries.begin(); pI != m_pAVIDesc->m_mvpIndexEntries.end(); ++pI ) {
		const vAVIINDEXENTRIES *pv = pI->second;
		if ( Settings.nVerbosity >= 3 ) 
			OSNodeCreateValue( hti, FCCToString( pI->first ) + ": " + ToString( (DWORD)pv->size() ) + " Index Entries" );
		if ( pv->size() ) {
			DWORD nOffset = pv->at( 0 )->m_nOffset;
			for ( DWORD j = 1; j < pv->size(); ++j ) {
				if ( pv->at( j )->m_nOffset <= nOffset ) {
					m_pAVIDesc->m_bMustUseIndex = true;
					int htitmp = OSNodeCreateAlert( hti, (m_pAVIDesc->m_AVIMainHeader.dwFlags & AVIMAINHEADER::AVIF_MUSTUSEINDEX) ? CIOService::EPRIORITY::EP_INFO : CIOService::EPRIORITY::EP_ERROR, "Index Sequence out of order (" + FCCToString( pI->first ) + ")!" );
					DumpWriteIndexEntries( htitmp, pv, j );
					break;
				}
				nOffset = pv->at( j )->m_nOffset;
			}
		}
	}

#ifdef _DEBUG
	pI = m_pAVIDesc->m_mvpIndexEntries.begin();
#pragma omp parallel for 
	for ( int i = 0; i < m_pAVIDesc->m_mvpIndexEntries.size(); i++ ) {
		CheckIndexEntry( pI++ );
#else
	for ( pI = m_pAVIDesc->m_mvpIndexEntries.begin(); pI != m_pAVIDesc->m_mvpIndexEntries.end(); ++pI ) {
		CheckIndexEntry( pI );
#endif
	}

	// Macht in der Parallel-Schleife Probleme
	for ( pI = m_pAVIDesc->m_mvpIndexEntries.begin(); pI != m_pAVIDesc->m_mvpIndexEntries.end(); ++pI ) {
		vAVIINDEXENTRIES* pv = pI->second;
		//DWORD nStart = 0;
		DWORD j;

		bool b = false;
		for ( j = 0; j < pv->size(); ++j ) {
			const AVIIndexEntry* ie = pv->at( j );
			if ( ie->m_nAssigned != 1 || ie->m_sMessage.length() > 0 ) {
				b = true;
				break;
			}
		}
		if ( b ) {
			int htitmp = OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Not all Index Entries matched a 'movi' Entry (" + FCCToString( pI->first ) + ")!" );
			if ( Settings.nVerbosity >= 3 ) {
				DWORD nCount = 0;
				for ( ; j < pv->size() && nCount < std::max( Settings.nTraceIdx1Entries, Settings.nTraceIndxEntries ); ++j ) {
					const AVIIndexEntry* ie = pv->at( j );
					if ( ie->m_nAssigned == 1 && ie->m_sMessage.length() == 0 )
						continue;
					DumpWriteIndexEntry( htitmp, ie, j + 1, true );
					++nCount;
				}
			}
		}
		for ( int i = (int)pI->second->size() - 1; i >= 0; i-- ) {
			delete pI->second->at( (size_t)i );
		}
		pI->second->clear();
		delete pI->second;
	}

	m_pAVIDesc->m_mvpIndexEntries.clear();
	OSStatsSet(CIOService::EPARSERSTATE::PS_PARSING );
	return true;
}


void CAVIParser::CheckIndexEntry( mvAVIINDEXENTRIES::const_iterator pI ) const
{
	vAVIINDEXENTRIES* pv = pI->second;
	DWORD nStart = 0;
	for ( DWORD j = 0; j < pv->size(); ++j ) {
		AVIIndexEntry* ie = pv->at( j );
		OSStatsSet( GetReadPos() );
		if ( ie->m_nOffset == 0 && ie->m_nSize == 0 ) { // TODO Dropped frame?
			ie->m_nAssigned++;
			continue;
		}
		if ( m_pAVIDesc->m_bMustUseIndex || (m_pAVIDesc->m_AVIMainHeader.dwFlags & AVIMAINHEADER::AVIF_MUSTUSEINDEX) != 0 ) // Dann muss man leider immer von vorne zu suchen anfangen...
			nStart = 0;
		for ( DWORD i = nStart; i < m_pAVIDesc->m_vpFrameEntries.size(); ++i ) { 
			AVIFrameEntry* fe = m_pAVIDesc->m_vpFrameEntries[i]; // Frame entries are ordered, index entries possibly not
			if ( fe->m_nSegment < ie->m_nSegment )
				continue;
			if ( fe->m_nSegment > ie->m_nSegment || ie->m_nOffset < fe->m_nOffset ) 
				break;
			if ( ie->m_nOffset > fe->m_nOffset && ie->m_nOffset < fe->m_nOffset + RIFF_CHUNKHEADERSIZE ) {
				ie->m_sMessage = "Entry Offset (" + ToString( ie->m_nOffset ) + ") misaligned to 'movi' Offset (" + ToString( fe->m_nOffset ) + ")!";
				ie->m_nOffset = fe->m_nOffset;
			}
			// Matched der Index ein Frame?
			// fe->m_nOffset == ie->m_nOffset ist nicht korrekt, kommt aber vor für ix## ...
			if ( fe->m_nOffset + RIFF_CHUNKHEADERSIZE == ie->m_nOffset || fe->m_nOffset == ie->m_nOffset ) {
				fe->m_nFlags = ie->m_nFlags;
				if ( ie->m_nSource == 1 )
					fe->m_nIndexKey |= (BYTE)(1 | ((ie->m_nFlags & AVIINDEXENTRY::AVIIF_KEYFRAME) ? 2 : 0));
				else
					fe->m_nIndexKey |= (BYTE)(4 | ((ie->m_nFlags & AVIINDEXENTRY::AVIIF_KEYFRAME) ? 8 : 0));
				ie->m_nAssigned++;
				nStart = i + 1;
				if ( fe->m_fcc != pI->first )
					ie->m_sMessage = "Entry Type (" + FCCToString(pI->first) + ") mismatches 'movi' Type (" + FCCToString(fe->m_fcc) + ")!";
				if ( fe->m_nSize != ie->m_nSize && !m_pAVIDesc->m_bIntraFrameIndex )
					ie->m_sMessage = "Entry Size (" + ToString( ie->m_nSize ) + ") mismatches 'movi' Size (" + ToString( fe->m_nSize ) + ")!";
				break;
			} 
			// Zeigt der Index mitten in ein Frame und passt auch die Länge?
			if ( fe->m_nOffset + RIFF_CHUNKHEADERSIZE < ie->m_nOffset && ie->m_nOffset + ie->m_nSize - RIFF_CHUNKHEADERSIZE <= fe->m_nOffset + fe->m_nSize && fe->m_fcc == pI->first ) {
				m_pAVIDesc->m_bIntraFrameIndex = true; // low-overhead...
//					ASSERT( fe->m_nFlags == ie->m_nFlags );
				ie->m_nAssigned++;
				nStart = i;
				break;
			} 
			// Andernfalls nur Fehler, wenn Index ordered ist
			if ( fe->m_nOffset + fe->m_nSize > ie->m_nOffset && fe->m_fcc == pI->first ) {
				nStart = i;
				ie->m_sMessage = "Entry Pos/Size (" + ToString( ie->m_nMoviFilePos ) + "/" + ToString( ie->m_nSize ) + ") mismatches 'movi' Pos/Size (" + ToString( fe->m_nFilePos ) + "/" + ToString( fe->m_nSize ) + ")!";
				break;
			}
		}
	}
}

// Duplicate in CRIFFSpecParser and AVIParser
void CAVIParser::RIFFDumpAvi_StrfAudsHeader( int hti, const WAVEFORMATEX* wf, DWORD nSize, const AVISTREAMHEADER* pash ) const
{
std::string s;
int htitmp;

	if ( nSize < sizeof( WAVEFORMATEX ) && nSize != sizeof( WAVEFORMAT ) && nSize != sizeof( PCMWAVEFORMAT ) )
		OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_WARNING, "Unknown Token Size!" );

	s = "00 FormatTag: " + ToString( wf->wFormatTag ) + " ";
	s += GetAudioFormatName( wf->wFormatTag );
	htitmp = OSNodeCreateValue( hti, s );
	switch ( wf->wFormatTag ) {
	case WAVE_FORMAT_PCM:
		if ( nSize != sizeof( PCMWAVEFORMAT ) && nSize != sizeof( WAVEFORMATEX ) ) // WFEX == PCMWF + Size
			OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_WARNING, "Unknown PCMWAVEFORMAT Size, expected " + ToString( sizeof( PCMWAVEFORMAT ) ) + "!" );
		break;
	case WAVE_FORMAT_MPEGLAYER3:
		if ( nSize != sizeof( MPEGLAYER3WAVEFORMAT ) || wf->cbSize != sizeof( MPEGLAYER3WAVEFORMAT ) - sizeof( WAVEFORMATEX ) )
			OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_WARNING, "Unknown MPEGLAYER3WAVEFORMAT Size, expected " + ToString( sizeof( MPEGLAYER3WAVEFORMAT ) ) + "!" );
		break;
	case WAVE_FORMAT_MPEG:
		if ( nSize != sizeof( MPEG1WAVEFORMAT ) || wf->cbSize != sizeof( MPEG1WAVEFORMAT ) - sizeof( WAVEFORMATEX ) )
			OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_WARNING, "Unknown MPEG1WAVEFORMAT Size, expected " + ToString( sizeof( MPEG1WAVEFORMAT ) ) + "!" );
		break;
	case WAVE_FORMAT_EXTENSIBLE:
		if ( nSize != sizeof ( WAVEFORMATEXTENSIBLE ) || wf->cbSize != sizeof( WAVEFORMATEXTENSIBLE ) - sizeof( WAVEFORMATEX ) )
			OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_WARNING, "Unknown WAVEFORMATEXTENSIBLE Size, expected " + ToString( sizeof( WAVEFORMATEXTENSIBLE ) ) + "!" );
		break;
	case WAVE_FORMAT_ADPCM:
		if ( nSize != sizeof( ADPCMWAVEFORMAT ) + ((ADPCMWAVEFORMAT const*)wf)->wNumCoef * sizeof( ADPCMWAVEFORMAT::ADPCMCOEFSET ) )
			OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_WARNING, "Unknown ADPCMWAVEFORMAT Size, expected " + ToString( sizeof( ADPCMWAVEFORMAT ) + ((ADPCMWAVEFORMAT const*)wf)->wNumCoef * sizeof( ADPCMWAVEFORMAT::ADPCMCOEFSET ) ) + "!" );
	}
	s = "02 Channels: " + ToString( wf->nChannels ); // number of channels (i.e. mono, stereo)
	OSNodeCreateValue( hti, s );
	s = "04 Samples/sec (fps): " + ToString( wf->nSamplesPerSec ); // sample rate
	htitmp = OSNodeCreateValue( hti, s );
	if ( wf->wFormatTag == WAVE_FORMAT_PCM && pash && (DWORD)(pash->GetFPS() + .5) != wf->nSamplesPerSec ) // Nur bei fester Bitrate relevant???
		OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_WARNING, "Stream Rate / Scale: " + ToString( pash->GetFPS() ) + "!" );
	s = "08 Avg Bytes/sec: " + ToString( wf->nAvgBytesPerSec ); // for buffer estimation
	htitmp = OSNodeCreateValue( hti, s );
	if ( pash && pash->dwSampleSize > 0 && wf->nAvgBytesPerSec > 0 ) { // only with a fixed sample size the stream length counts bytes (in units of SampleSize), with SampleSize 0 (VBR) it counts chunks
		const DWORD t = (DWORD)((double)pash->dwLength * pash->dwSampleSize / wf->nAvgBytesPerSec * 1000 + .5);
		const DWORD l = pash->GetLengthMSec();
		if ( t > 0 && (t > l ? t - l : l - t) > 1 )
			OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_WARNING, "AvgBytesPerSec Length " + DurationToLengthString( t, pash->GetFPS() ) + "!" );
	}
	if ( wf->wFormatTag == WAVE_FORMAT_PCM && wf->nAvgBytesPerSec != wf->nSamplesPerSec * wf->nBlockAlign ) // nAvgBytesPerSec should be equal to the product of nSamplesPerSec and nBlockAlign
		OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_WARNING, "PCM AvgBytesPerSec should be SamplesPerSec * BlockAlign!" );
	s = "12 BlockAlign: " + ToString( wf->nBlockAlign ); // block size of data
	htitmp = OSNodeCreateValue( hti, s );
	if ( wf->nBlockAlign == 0 )
		OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_ERROR, "Illegal BlockAlign detected." );
	if ( wf->wFormatTag == WAVE_FORMAT_MPEGLAYER3 && wf->nBlockAlign >= 960 ) {
		OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_INFO, "Presumably variable Bitrate MP3." );
		if ( pash && pash->dwSampleSize > 0 )
			OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_ERROR, "StreamHeader SampleSize should be 0 for variable Bitrate MP3." );
	}
	if ( wf->wFormatTag == WAVE_FORMAT_MPEGLAYER3 && pash )
		RIFFCheckAvi_MP3Muxing( hti, wf, pash );
	if ( (wf->wFormatTag == WAVE_FORMAT_PCM || wf->wFormatTag == WAVE_FORMAT_EXTENSIBLE) && wf->nBlockAlign != wf->nChannels * wf->wBitsPerSample / 8 ) // nBlockAlign must be equal to the product of nChannels and wBitsPerSample (aufgerundet auf volle 8/16/24... bits) divided by 8 (bits per byte). 
		OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_WARNING, "PCM BlockAlign should be Channels * BitsPerSample / 8!" );
	else if ( wf->wBitsPerSample > 0 && wf->nChannels > 0 && wf->nBlockAlign % (wf->nChannels * ((wf->wBitsPerSample + 7) / 8)) != 0 ) // entschärft, ein Vielfachses davon reicht
		OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_WARNING, "BlockAlign should be a multiple of Channels * BitsPerSample / 8!" );
	if ( pash && pash->dwSampleSize > 0 && pash->dwSampleSize != wf->nBlockAlign ) // this rate should correspond to the audio block size nBlockAlign
		OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_WARNING, "BlockAlign should equal StreamHeader SampleSize!" );
	// The MS imaadpcm codec sets mux_a->h.dwScale = mux_a->h.dwSampleSize = mux_a->wf->nBlockAlign, which seems to work well for mp3 and ac3 too.
	if ( nSize > sizeof( WAVEFORMAT ) ) {
		s = "14 Bits/Sample: " + ToString( wf->wBitsPerSample ); // number of bits per sample of mono data
		htitmp = OSNodeCreateValue( hti, s );
		if ( wf->wFormatTag == WAVE_FORMAT_PCM && wf->wBitsPerSample != 8 && wf->wBitsPerSample != 16 ) { // wBitsPerSample should be equal to 8 or 16
			if ( wf->wBitsPerSample > 16 && wf->wBitsPerSample % 8 == 0 ) // 24/32 bit PCM with tag 1 is common and plays fine
				OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_INFO, "WAVE_FORMAT_EXTENSIBLE recommended for > 16 bit" );
			else
				OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_WARNING, "PCM BitsPerSamples should be 8 or 16!" );
		} else if ( wf->wFormatTag == WAVE_FORMAT_EXTENSIBLE && wf->wBitsPerSample % 8 != 0 ) // wBitsPerSample should be a multiple of 8 for WAVE_FORMAT_EXTENSIBLE
			OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_WARNING, "Ext. BitsPerSamples should be a multiple of 8!" );
		if ( pash && AVIEffectiveAudioTag( wf, nSize ) == WAVE_FORMAT_PCM && pash->dwSampleSize > 0 && wf->nChannels > 0 && wf->wBitsPerSample > 0 && wf->nSamplesPerSec > 0 ) { // PCM: stream length in bytes -> sample frames -> duration
			const DWORD t = (DWORD)((double)pash->dwLength * pash->dwSampleSize / (wf->nChannels * ((wf->wBitsPerSample + 7) / 8)) / wf->nSamplesPerSec * 1000 + .5);
			const DWORD l = pash->GetLengthMSec();
			if ( t > 0 && (t > l ? t - l : l - t) > 1 )
				OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_WARNING, "BitsPerSample Length " + DurationToLengthString( t, pash->GetFPS() ) + "!" );
		}
		if ( nSize > sizeof( PCMWAVEFORMAT ) ) {
			s = "16 Size: " + ToString( wf->cbSize ); // Size of Extra Information
			htitmp = OSNodeCreateValue( hti, s );
			if ( nSize != sizeof( WAVEFORMATEX ) + wf->cbSize ) // enthält die anderen Formate
				OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_WARNING, "Wrong size in AVIHeaderFormat, should be " + ToString( nSize - sizeof( WAVEFORMATEX ) ) + "!" );
			switch( wf->wFormatTag ) {
			case WAVE_FORMAT_ADPCM: {
				const ADPCMWAVEFORMAT* mwf = static_cast<const ADPCMWAVEFORMAT*>( wf );
				if ( nSize < sizeof( ADPCMWAVEFORMAT ) )
					break;
				s = "18 SamplesPerBlock: " + ToString( mwf->wSamplesPerBlock ); 
				OSNodeCreateValue( hti, s );
				s = "20 NumCoef: " + ToString( mwf->wNumCoef ); 
				htitmp = OSNodeCreateValue( hti, s );
				if ( mwf->wNumCoef < 7 )
					OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_ERROR, "At least 7 coefficients expected!" );
				if ( Settings.nVerbosity > 2 ) {
					std::string h;
					for ( DWORD i = 0; i < mwf->wNumCoef && 22 + 4 * (i + 1) <= nSize; ++i ) {
						s = " " + ToString( mwf->Coefficients[i].iCoef1 ) + "/" + ToString( mwf->Coefficients[i].iCoef2 );
						h += s; 
					}
					s = "22 Coefficients:" + h; 
					OSNodeCreateValue( hti, s );
				}
				break; }
			case WAVE_FORMAT_MPEGLAYER3: {
				const MPEGLAYER3WAVEFORMAT* mwf = static_cast<const MPEGLAYER3WAVEFORMAT*>( wf );
				s = "18 Id: " + ToString( mwf->wID ); 
				if ( mwf->wID == MPEGLAYER3WAVEFORMAT::MPEGLAYER3_ID_UNKNOWN )
					s += " (Unknown)";
				else if ( mwf->wID == MPEGLAYER3WAVEFORMAT::MPEGLAYER3_ID_MPEG )
					s += " (MPEG)";
				else if ( mwf->wID == MPEGLAYER3WAVEFORMAT::MPEGLAYER3_ID_CONSTANTFRAMESIZE )
					s += " (ConstantFrameSize)";
				else
					s += " (unknown)";
				OSNodeCreateValue( hti, s );
				s = "20 Flags: 0x" + ToHexString( mwf->fdwFlags ); 
				if ( mwf->fdwFlags == MPEGLAYER3WAVEFORMAT::MPEGLAYER3_FLAG_PADDING_ISO )
					s += " (Padding ISO)";
				else if ( mwf->fdwFlags == MPEGLAYER3WAVEFORMAT::MPEGLAYER3_FLAG_PADDING_ON )
					s += " (Padding On)";
				else if ( mwf->fdwFlags == MPEGLAYER3WAVEFORMAT::MPEGLAYER3_FLAG_PADDING_OFF )
					s += " (Padding Off)";
				else
					s += " (unknown)";
				OSNodeCreateValue( hti, s );
				s = "24 BlockSize: " + ToString( mwf->nBlockSize ); 
				OSNodeCreateValue( hti, s );
				s = "26 FramesPerBlock: " + ToString( mwf->nFramesPerBlock ); 
				OSNodeCreateValue( hti, s );
				s = "28 CodecDelay: " + ToString( mwf->nCodecDelay ); 
				OSNodeCreateValue( hti, s );
				break; }
			case WAVE_FORMAT_MPEG: { // http://msdn.microsoft.com/library/default.asp?url=/library/en-us/directx9_c/directx/htm/mpeg1waveformat.asp
				const MPEG1WAVEFORMAT* mwf = static_cast<const MPEG1WAVEFORMAT*>( wf );
				s = "18 headLayer: " + ToString( mwf->fwHeadLayer ); 
				if ( mwf->fwHeadLayer == MPEG1WAVEFORMAT::ACM_MPEG_LAYER1 )
					s += " (Layer1)";
				else if ( mwf->fwHeadLayer == MPEG1WAVEFORMAT::ACM_MPEG_LAYER2 )
					s += " (Layer2)";
				else if ( mwf->fwHeadLayer == MPEG1WAVEFORMAT::ACM_MPEG_LAYER3 )
					s += " (Layer3)";
				else
					s += " (unknown)";
				OSNodeCreateValue( hti, s );
				s = "20 HeadBitrate: " + ToString( mwf->dwHeadBitrate ); 
				if ( mwf->dwHeadBitrate == 0 )
					s += " Variable";
				OSNodeCreateValue( hti, s );
				s = "24 HeadMode: " + ToString( mwf->fwHeadMode ); // Could be or'ed if stream contains various modes
				if ( mwf->fwHeadMode == MPEG1WAVEFORMAT::ACM_MPEG_STEREO )
					s += " (Stereo)";
				else if ( mwf->fwHeadMode == MPEG1WAVEFORMAT::ACM_MPEG_JOINTSTEREO )
					s += " (JointStereo)";
				else if ( mwf->fwHeadMode == MPEG1WAVEFORMAT::ACM_MPEG_DUALCHANNEL )
					s += " (DualChannel)";
				else if ( mwf->fwHeadMode == MPEG1WAVEFORMAT::ACM_MPEG_SINGLECHANNEL )
					s += " (SingleChannel)";
				else
					s += " (unknown)";
				OSNodeCreateValue( hti, s );
				s = "26 HeadModeExt: " + ToString( mwf->fwHeadModeExt ); 
				htitmp = OSNodeCreateValue( hti, s );
				if ( mwf->fwHeadMode != MPEG1WAVEFORMAT::ACM_MPEG_JOINTSTEREO && mwf->fwHeadModeExt != 0 )
					OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_WARNING, "HeadModeExt should only be set for ACM_MPEG_JOINTSTEREO!" );
				s = "28 HeadEmphasis: " + ToString( mwf->wHeadEmphasis ); 
				if ( mwf->wHeadEmphasis == MPEG1WAVEFORMAT::ACM_HEAD_EMPHASIS_NONE )
					s += " (None)";
				else if ( mwf->wHeadEmphasis == MPEG1WAVEFORMAT::ACM_HEAD_EMPHASIS_5015MS )
					s += " (50/15 ms emphasis)";
				else if ( mwf->wHeadEmphasis == MPEG1WAVEFORMAT::ACM_HEAD_EMPHASIS_RESERVED )
					s += " (Reserved)";
				else if ( mwf->wHeadEmphasis == MPEG1WAVEFORMAT::ACM_HEAD_EMPHASIS_CCITTJ17 )
					s += " (CCITT J.17)";
				else
					s += " (unknown)";
				OSNodeCreateValue( hti, s );
				s = "30 HeadFlags: 0x" + ToHexString( mwf->fwHeadFlags ); 
				htitmp = OSNodeCreateValue( hti, s );
				OSNodeCreateValue( htitmp, "PrivateBit", (mwf->fwHeadFlags & MPEG1WAVEFORMAT::ACM_MPEG_PRIVATEBIT) != 0 );
				OSNodeCreateValue( htitmp, "Copyright", (mwf->fwHeadFlags & MPEG1WAVEFORMAT::ACM_MPEG_COPYRIGHT) != 0 );
				OSNodeCreateValue( htitmp, "OriginalHome", (mwf->fwHeadFlags & MPEG1WAVEFORMAT::ACM_MPEG_ORIGINALHOME) != 0 );
				OSNodeCreateValue( htitmp, "ProtectionBit", (mwf->fwHeadFlags & MPEG1WAVEFORMAT::ACM_MPEG_PROTECTIONBIT) != 0 );
				OSNodeCreateValue( htitmp, "ID MPEG1", (mwf->fwHeadFlags & MPEG1WAVEFORMAT::ACM_MPEG_ID_MPEG1) != 0 );
				s = "32 PTSLow: " + ToString( mwf->dwPTSLow ); 
				OSNodeCreateValue( hti, s );
				s = "36 PTSHigh: " + ToString( mwf->dwPTSHigh ); 
				OSNodeCreateValue( hti, s );
				break; }
			case WAVE_FORMAT_EXTENSIBLE: {
				const WAVEFORMATEXTENSIBLE* mwf = static_cast<const WAVEFORMATEXTENSIBLE*>( wf );
				if ( wf->wBitsPerSample ) {
					s = "18 ValidBitsPerSample: " + ToString( mwf->Samples.wValidBitsPerSample ); 
				} else {
					s = "18 SamplesPerBlock: " + ToString( mwf->Samples.wValidBitsPerSample ); 
					if ( mwf->Samples.wValidBitsPerSample == 0 )
						s += " (Variable)";
				}
				htitmp = OSNodeCreateValue( hti, s );
				if ( wf->wBitsPerSample && (mwf->Samples.wValidBitsPerSample > wf->wBitsPerSample || wf->wBitsPerSample % 8 != 0) )
					OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_ERROR, "ValidBitsPerSample must be less or equal BitsPerSample and BitsPerSample a multiple of 8 bits!" );
				s = "20 ChannelMask: 0x" + ToHexString( mwf->dwChannelMask ); 
				htitmp = OSNodeCreateValue( hti, s );
				if ( mwf->dwChannelMask == (DWORD)-1 )
					OSNodeCreateValue( htitmp, "All Channel Configurations supported" );
				else {
					OSNodeCreateValue( htitmp, "Speaker Front Left", (mwf->dwChannelMask & WAVEFORMATEXTENSIBLE::SPEAKER_FRONT_LEFT) != 0 );
					OSNodeCreateValue( htitmp, "Speaker Front Right", (mwf->dwChannelMask & WAVEFORMATEXTENSIBLE::SPEAKER_FRONT_RIGHT) != 0 );
					OSNodeCreateValue( htitmp, "Speaker Front Center", (mwf->dwChannelMask & WAVEFORMATEXTENSIBLE::SPEAKER_FRONT_CENTER) != 0 );
					OSNodeCreateValue( htitmp, "Speaker Low Frequency", (mwf->dwChannelMask & WAVEFORMATEXTENSIBLE::SPEAKER_LOW_FREQUENCY) != 0 );
					OSNodeCreateValue( htitmp, "Speaker Back Left", (mwf->dwChannelMask & WAVEFORMATEXTENSIBLE::SPEAKER_BACK_LEFT) != 0 );
					OSNodeCreateValue( htitmp, "Speaker Back Right", (mwf->dwChannelMask & WAVEFORMATEXTENSIBLE::SPEAKER_BACK_RIGHT) != 0 );
					OSNodeCreateValue( htitmp, "Speaker Back Center", (mwf->dwChannelMask & WAVEFORMATEXTENSIBLE::SPEAKER_BACK_CENTER) != 0 );
					if ( Settings.nVerbosity > 2 ) {
					OSNodeCreateValue( htitmp, "Speaker Front LeftOfCenter", (mwf->dwChannelMask & WAVEFORMATEXTENSIBLE::SPEAKER_FRONT_LEFT_OF_CENTER) != 0 );
					OSNodeCreateValue( htitmp, "Speaker Front RightOfCenter", (mwf->dwChannelMask & WAVEFORMATEXTENSIBLE::SPEAKER_FRONT_RIGHT_OF_CENTER) != 0 );
					OSNodeCreateValue( htitmp, "Speaker Side Left", (mwf->dwChannelMask & WAVEFORMATEXTENSIBLE::SPEAKER_SIDE_LEFT) != 0 );
					OSNodeCreateValue( htitmp, "Speaker Side Right", (mwf->dwChannelMask & WAVEFORMATEXTENSIBLE::SPEAKER_SIDE_RIGHT) != 0 );
					OSNodeCreateValue( htitmp, "Speaker Top Center", (mwf->dwChannelMask & WAVEFORMATEXTENSIBLE::SPEAKER_TOP_CENTER) != 0 );
					OSNodeCreateValue( htitmp, "Speaker Top Front Left", (mwf->dwChannelMask & WAVEFORMATEXTENSIBLE::SPEAKER_TOP_FRONT_LEFT) != 0 );
					OSNodeCreateValue( htitmp, "Speaker Top Front Center", (mwf->dwChannelMask & WAVEFORMATEXTENSIBLE::SPEAKER_TOP_FRONT_CENTER) != 0 );
					OSNodeCreateValue( htitmp, "Speaker Top Front Right", (mwf->dwChannelMask & WAVEFORMATEXTENSIBLE::SPEAKER_TOP_FRONT_RIGHT) != 0 );
					OSNodeCreateValue( htitmp, "Speaker Top Back Left", (mwf->dwChannelMask & WAVEFORMATEXTENSIBLE::SPEAKER_TOP_BACK_LEFT) != 0 );
					OSNodeCreateValue( htitmp, "Speaker Top Back Center", (mwf->dwChannelMask & WAVEFORMATEXTENSIBLE::SPEAKER_TOP_BACK_CENTER) != 0 );
					OSNodeCreateValue( htitmp, "Speaker Top Back Right", (mwf->dwChannelMask & WAVEFORMATEXTENSIBLE::SPEAKER_TOP_BACK_RIGHT) != 0 );
					}
				}
				std::string guid =  ToString( mwf->SubFormat );
				s = "24 SubFormat GUID: " + guid; 
				if ( guid == KSDATAFORMAT_SUBTYPE_PCM )
					s += " PCM";
				else if ( guid == KSDATAFORMAT_SUBTYPE_ANALOG )
					s += " Analog";
				else if ( guid == KSDATAFORMAT_SUBTYPE_IEEE_FLOAT )
					s += " IEEE FLOAT";
				else if ( guid == KSDATAFORMAT_SUBTYPE_DRM )
					s += " DRM";
				else if ( guid == KSDATAFORMAT_SUBTYPE_ALAW )
					s += " ALAW";
				else if ( guid == KSDATAFORMAT_SUBTYPE_MULAW )
					s += " MULAW";
				else if ( guid == KSDATAFORMAT_SUBTYPE_ADPCM )
					s += " ADPCM";
				else if ( guid == KSDATAFORMAT_SUBTYPE_MPEG )
					s += " MPEG";
#if 0
				else if ( guid == KSDATAFORMAT_SUBTYPE_DOLBY_AC3_SPDIF )
					s += " Dolby AC3 SPDIF";
				else if ( guid == KSDATAFORMAT_SUBTYPE_AC3_AUDIO )
					s += " Dolby AC3 SPDIF";
				else if ( guid == KSDATAFORMAT_SUBTYPE_CC )
					s += " Dolby AC3 SPDIF";
				else if ( guid == KSDATAFORMAT_SUBTYPE_DIRECTMUSIC )
					s += " Dolby AC3 SPDIF";
				else if ( guid == KSDATAFORMAT_SUBTYPE_DSS_AUDIO )
					s += " Dolby AC3 SPDIF";
				else if ( guid == KSDATAFORMAT_SUBTYPE_DTS_AUDIO )
					s += " Dolby AC3 SPDIF";
				else if ( guid == KSDATAFORMAT_SUBTYPE_LPCM_AUDIO )
					s += " Dolby AC3 SPDIF";
				else if ( guid == KSDATAFORMAT_SUBTYPE_MIDI )
					s += " Dolby AC3 SPDIF";
				else if ( guid == KSDATAFORMAT_SUBTYPE_MPEG2_AUDIO )
					s += " Dolby AC3 SPDIF";
				else if ( guid == KSDATAFORMAT_SUBTYPE_SDDS_AUDIO )
					s += " Dolby AC3 SPDIF";
				else if ( guid == KSDATAFORMAT_SUBTYPE_STANDARD_AC3_AUDIO )
					s += " Dolby AC3 SPDIF";
				else if ( guid == KSDATAFORMAT_SUBTYPE_STANDARD_MPEG1_AUDIO )
					s += " Dolby AC3 SPDIF";
				else if ( guid == KSDATAFORMAT_SUBTYPE_STANDARD_MPEG2_AUDIO )
					s += " Dolby AC3 SPDIF";
				else if ( guid == KSDATAFORMAT_SUBTYPE_RIFFWAVE )
					s += " Dolby AC3 SPDIF";
				else if ( guid == KSDATAFORMAT_SUBTYPE_RAW8 )
#endif
				else 
				{
					const WORD nSubTag = AVIGuidToFormatTag( mwf->SubFormat );
					if ( nSubTag != 0 )
						s += " " + GetAudioFormatName( nSubTag );
				}
				OSNodeCreateValue( hti, s );
				break; }
			case 0x00FF: // AAC
				RIFFDumpAvi_AACConfig( hti, wf, nSize );
				break;
			case 0x0160: case 0x0161: case 0x0162: case 0x0163: // WMA
			case 0x674F: case 0x6750: case 0x6751: case 0x676F: case 0x6770: case 0x6771: // Vorbis
			case 0xF1AC: // FLAC
				RIFFDumpAvi_AudioExtraData( hti, wf, nSize );
				break;
//			case WAVE_FORMAT_DIVX: // oder MS Audio V2
				//wf->cbSize == 6,10,47; am Ende steht eine GUID
//			case WAVE_FORMAT_MSAUDIO1: // oder MS Audio V1
				//wf->cbSize == 4,41; am Ende steht eine GUID
			default:
				if ( Settings.nVerbosity > 2 && nSize > sizeof( WAVEFORMATEX ) && wf->cbSize > 0 ) {
					s = "18 Bytes:"; 
					htitmp = OSNodeCreateValue( hti, s );
					DumpBytes( reinterpret_cast<const BYTE*>( wf ) + sizeof( WAVEFORMATEX ), std::min<DWORD>( wf->cbSize, nSize - sizeof( WAVEFORMATEX ) ), htitmp );
				}
				break;
			}
		}
	}
}

// ---------------------------------------------------------------------------------------------
// Payload analysis, camera metadata and size/limit checks

// Field polarity of the 'AVI1' APP0 marker of the JPEG image starting at nStart (SOI), -1 if there is none
static int AVIJpegAvi1Polarity( const BYTE* p, DWORD nSize, DWORD nStart )
{
	DWORD i = nStart + 2; // behind SOI
	while ( i + 4 <= nSize ) {
		if ( p[i] != 0xFF )
			break;
		const BYTE m = p[i + 1];
		if ( m == 0xFF ) { // fill byte
			++i;
			continue;
		}
		if ( m == 0xD8 || m == 0x01 || (m >= 0xD0 && m <= 0xD7) ) { // markers without length
			i += 2;
			continue;
		}
		if ( m == 0xDA || m == 0xD9 ) // start of scan, end of image
			break;
		const DWORD nLen = AVIGetBE16( p + i + 2 );
		if ( nLen < 2 )
			break;
		if ( m == 0xE0 && nLen >= 7 && i + 2 + nLen <= nSize && memcmp( p + i + 4, "AVI1", 4 ) == 0 )
			return p[i + 8];
		i += 2 + nLen;
	}
	return -1;
}

static const char* AVIPolarityName( int nPolarity )
{
	switch ( nPolarity ) {
	case 0: return "not interlaced";
	case 1: return "odd field, first";
	case 2: return "even field, second";
	}
	return "undefined";
}

// Is the audio chunk worth reading (MPEG audio, AC-3, DTS, ADTS: first chunk and whole stream analysis)?
static bool AVIAudioNeedsPayload( AVIStreamHeader* pash )
{
	if ( pash->m_AVIStrfChunk.m_size < sizeof( WAVEFORMAT ) )
		return false;
	const codec::EAudio e = codec::AudioFromWaveTag( AVIEffectiveAudioTag( pash->m_AVIStrfChunk.data.pwf, pash->m_AVIStrfChunk.m_size ) );
	if ( codec::IsSyncAudio( e ) && pash->m_Analysis.nAudioRead < AVI_AUDIO_READ_BUDGET )
		return true;
	pash->m_Analysis.bFirstAudioChecked = true;
	return false;
}
// Payload analysis of a video chunk (nSize bytes read of nFullSize), returns the frame type AVI_FT_xxx
BYTE CAVIParser::AnalyzeVideoChunk( int hti, AVIStreamHeader* pash, const BYTE* p, DWORD nSize, DWORD nChunk, bool bTraced, DWORD nFullSize, std::span<const BYTE> tail ) const
{
	AVIStreamHeader::Analysis& a = pash->m_Analysis;
	BYTE nType = AVI_FT_UNKNOWN;
	switch ( a.nCodecKind ) {
	case AVI_CODEC_MPEG4ASP: case AVI_CODEC_VIDEO: { // shared codec module (CodecVideo.h)
		const AVIStreamElement& sf = pash->m_AVIStrfChunk;
		const DWORD nBih = (DWORD)sizeof( my::BITMAPINFOHEADER );
		if ( !a.pVideo ) {
			codec::EVideo e = codec::VideoFromVfwFourCC( sf.data.pb && sf.m_size >= 20 ? (FOURCC)sf.data.pbh->biCompression : 0 );
			if ( e == codec::EVideo::Unknown || codec::IsH26x( e ) )
				e = codec::VideoFromVfwFourCC( pash->m_AVIStrhChunk.fccHandler );
			if ( e == codec::EVideo::Unknown || codec::IsH26x( e ) )
				e = (a.nCodecKind == AVI_CODEC_MPEG4ASP ? codec::EVideo::Mpeg4 : codec::EVideo::Unknown);
			a.pVideo = codec::CreateVideoStream( e );
			if ( !a.pVideo )
				break;
			if ( sf.data.pb && sf.m_size >= 20 )
				a.pVideo->SetFourCC( (FOURCC)sf.data.pbh->biCompression );
			if ( sf.data.pb && sf.m_size > nBih ) { // codec private data in the 'strf' extra data (VOL, sequence header, STRUCT_C, ...)
				codec::CCodecOutput out;
				a.pVideo->Config( std::span<const BYTE>( sf.data.pb + nBih, sf.m_size - nBih ), &out );
				if ( e == codec::EVideo::Mpeg4 && !out.Empty() ) // the other codecs: shown with the 'strf' chunk (RIFFDumpAvi_VideoExtraData)
					EmitCodecOutput( OSNodeCreateValue( hti, 2, "MPEG-4 headers in the 'strf' extra data" ), out );
			}
		}
		codec::CCodecOutput tr;
		const codec::VideoFrame f = a.pVideo->Frame( std::span<const BYTE>( p, nSize ), -1, bTraced && Settings.nVerbosity >= 3 ? &tr : nullptr, nFullSize > nSize ? nFullSize : 0, tail );
		a.nVideoRead += nSize + tail.size();
		for ( const auto& l : tr.Lines() )
			OSNodeCreateValue( hti, 3, "Frame data: " + l.sText );
		if ( !a.bVideoSizeChecked && a.pVideo->HasHeader() ) {
			a.bVideoSizeChecked = true;
			const codec::VideoInfo& inf = a.pVideo->Info();
			const my::BITMAPINFOHEADER* bh = sf.data.pbh;
			if ( bh && sf.m_size >= 12 && inf.nWidth > 0 && (inf.nWidth != (DWORD)bh->biWidth || inf.nHeight != (DWORD)std::abs( bh->biHeight )) ) {
				const bool bMax = (a.pVideo->Codec() == codec::EVideo::Av1 || a.pVideo->Codec() == codec::EVideo::Vc1Adv); // maximum frame size in the sequence header
				OSNodeCreateAlert( hti, bMax ? CIOService::EPRIORITY::EP_INFO : CIOService::EPRIORITY::EP_WARNING, std::string( codec::VideoName( a.pVideo->Codec() ) ) + (bMax ? " maximum frame size " : " frame size ") + ToString( inf.nWidth ) + "x" + ToString( inf.nHeight )
					+ " differs from 'strf' size " + ToString( (long)bh->biWidth ) + "x" + ToString( (long)bh->biHeight ) + (bMax ? "." : "!") );
			}
		}
		if ( a.nCodecKind == AVI_CODEC_MPEG4ASP ) { // packed bitstream: several coded VOPs in one chunk, followed by placeholder chunks
			++a.nMPEG4Chunks;
			const bool bPacked = (f.nCoded >= 2);
			if ( bPacked ) {
				if ( a.nPackedChunks++ == 0 )
					a.nFirstPackedChunk = nChunk;
			} else if ( f.nCoded == 0 && a.bPrevPacked )
				++a.nDummyChunks;
			a.bPrevPacked = bPacked;
		}
		if ( f.bPicture ) {
			if ( f.eType == codec::EFrameType::NotCoded || f.eType == codec::EFrameType::Skipped )
				nType = AVI_FT_NOTCODED;
			else if ( f.bKey )
				nType = AVI_FT_KEY;
			else if ( f.eType == codec::EFrameType::I || f.eType == codec::EFrameType::IntraOnly )
				nType = AVI_FT_INONIDR;
			else
				nType = AVI_FT_INTER;
		}
		break; }
	case AVI_CODEC_H264: case AVI_CODEC_HEVC: case AVI_CODEC_VVC: { // shared codec module (CodecH26x.h)
		if ( !a.pH26x ) {
			a.pH26x = std::make_shared<codec::CH26xStream>( a.nCodecKind == AVI_CODEC_H264 ? codec::EH26x::Avc : (a.nCodecKind == AVI_CODEC_HEVC ? codec::EH26x::Hevc : codec::EH26x::Vvc) );
			const AVIStreamElement& sf = pash->m_AVIStrfChunk;
			const DWORD nBih = (DWORD)sizeof( my::BITMAPINFOHEADER );
			codec::CCodecOutput out;
			bool bConfig = false;
			if ( sf.data.pb && sf.m_size > nBih + 4 ) { // 'strf' extra data: decoder configuration record or parameter sets with start codes
				const BYTE* e = sf.data.pb + nBih;
				const DWORD ne = sf.m_size - nBih;
				if ( e[0] == 0 && e[1] == 0 && (e[2] == 1 || (e[2] == 0 && e[3] == 1)) ) {
					DWORD nNals = 0;
					for ( DWORD i = AVIFindStartCode( e, ne, 0 ); i + 3 < ne && nNals < 64; ++nNals ) {
						const DWORD j = AVIFindStartCode( e, ne, i + 3 );
						DWORD k = j;
						if ( j < ne )
							while ( k > i + 4 && e[k - 1] == 0 ) // zero byte of a following 4 byte start code
								--k;
						a.pH26x->DecodeNal( std::span<const BYTE>( e + i + 3, k - i - 3 ), out );
						i = j;
					}
				} else if ( a.nCodecKind == AVI_CODEC_VVC ? (e[0] & 0xF8) == 0xF8 || (e[0] == 0 && e[1] == 0 && e[2] == 0 && e[3] == 0) : e[0] == 1 )
					bConfig = a.pH26x->Config( std::span<const BYTE>( e, ne ), &out );
			}
			if ( !bConfig && nSize >= 5 && !(p[0] == 0 && p[1] == 0 && (p[2] == 1 || (p[2] == 0 && p[3] == 1))) && AVIGetBE32( p ) <= nFullSize - 4 && (p[4] & 0x80) == 0 )
				a.pH26x->SetNalLengthSize( 4 ); // no start code, but a plausible 4 byte length
			if ( !out.Empty() )
				EmitCodecOutput( OSNodeCreateValue( hti, 2, "Decoder configuration ('strf' extra data)" ), out );
		}
		++a.nH264ChunksChecked;
		if ( nSize > 0 ) {
			codec::CCodecOutput tr;
			const codec::H26xFrame f = a.pH26x->Frame( std::span<const BYTE>( p, nSize ), -1, bTraced && Settings.nVerbosity >= 3 ? &tr : nullptr, nSize >= nFullSize );
			for ( const auto& l : tr.Lines() )
				OSNodeCreateValue( hti, 3, "Frame data: " + l.sText );
			if ( !a.bSPSFound && a.pH26x->HasSps() ) {
				a.bSPSFound = true;
				const codec::H26xInfo& inf = a.pH26x->Info();
				const my::BITMAPINFOHEADER* bh = pash->m_AVIStrfChunk.data.pbh;
				if ( bh && pash->m_AVIStrfChunk.m_size >= 12 && inf.nWidth > 0 && (inf.nWidth != (DWORD)bh->biWidth || inf.nHeight != (DWORD)std::abs( bh->biHeight )) )
					OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_WARNING, "SPS size " + ToString( inf.nWidth ) + "x" + ToString( inf.nHeight ) + " differs from 'strf' size " + ToString( (long)bh->biWidth ) + "x" + ToString( (long)bh->biHeight ) + "!" );
			}
			if ( f.bIdr || (f.bCra && a.nCodecKind != AVI_CODEC_H264) )
				nType = AVI_FT_KEY;
			else if ( f.bGdr || f.bRecovery )
				nType = AVI_FT_RECOVERY;
			else if ( f.bIntra )
				nType = AVI_FT_INONIDR;
			else if ( f.bPicture )
				nType = AVI_FT_INTER;
			++a.nH264Classified;
			if ( nFullSize > nSize )
				++a.nH264Capped;
		}
		break; }
	case AVI_CODEC_MJPEG:
		if ( a.nMJPGChunksChecked < AVI_MAX_CHECKED_CHUNKS ) {
			++a.nMJPGChunksChecked;
			AnalyzeMJPEGChunk( hti, pash, p, nSize, bTraced );
		}
		break;
	}
	return nType;
}

void CAVIParser::AnalyzeMJPEGChunk( int hti, AVIStreamHeader* pash, const BYTE* p, DWORD nSize, bool bTraced ) const
{
	AVIStreamHeader::Analysis& a = pash->m_Analysis;
	if ( nSize < 4 )
		return;
	if ( p[0] != 0xFF || p[1] != 0xD8 ) {
		a.bMJPGNoSOI = true;
		return;
	}
	const int nPolarity = AVIJpegAvi1Polarity( p, nSize, 0 );
	if ( nPolarity >= 0 && a.nAVI1Polarity < 0 ) {
		a.nAVI1Polarity = nPolarity;
		if ( Settings.nVerbosity >= 2 )
			OSNodeCreateValue( hti, "MJPEG APP0 'AVI1': Polarity " + ToString( nPolarity ) + " (" + AVIPolarityName( nPolarity ) + ")" );
	}
	// a second image (second field) starts with another SOI, FF D8 can't occur inside entropy coded data
	DWORD nImages = 1, nSecond = 0;
	for ( DWORD i = 2; i + 3 <= nSize; ++i ) {
		if ( p[i] == 0xFF && p[i + 1] == 0xD8 && p[i + 2] == 0xFF ) {
			if ( nImages++ == 1 )
				nSecond = i;
		}
	}
	if ( nImages >= 2 ) {
		++a.nMJPGTwoImages;
		if ( bTraced && Settings.nVerbosity >= 3 ) {
			const int nPolarity2 = AVIJpegAvi1Polarity( p, nSize, nSecond );
			std::string s = "MJPEG chunk contains " + ToString( nImages ) + " JPEG images (fields), second at offset " + ToString( nSecond );
			if ( nPolarity2 >= 0 )
				s += ", Polarity " + ToString( nPolarity2 ) + " (" + AVIPolarityName( nPolarity2 ) + ")";
			OSNodeCreateValue( hti, s );
		}
	}
}

void CAVIParser::AnalyzeAudioChunk( int hti, AVIStreamHeader* pash, const BYTE* p, DWORD nSize ) const
{
	static constexpr const char* asMode[4] = { "Stereo", "Joint Stereo", "Dual Channel", "Mono" };
	pash->m_Analysis.bFirstAudioChecked = true;
	const WAVEFORMATEX* wf = pash->m_AVIStrfChunk.data.pwf;
	if ( !wf || pash->m_AVIStrfChunk.m_size < sizeof( WAVEFORMAT ) || nSize < 4 )
		return;
	const WORD nTag = AVIEffectiveAudioTag( wf, pash->m_AVIStrfChunk.m_size );
	const DWORD nSearch = std::min<DWORD>( nSize, 4096 );

	if ( nTag == 0x0050 || nTag == 0x0055 ) { // MPEG audio (CodecAudio.h)
		codec::MpaHeader h;
		DWORD nPos = 0;
		bool bFound = false;
		for ( ; nPos + 4 <= nSearch && !bFound; ++nPos )
			bFound = codec::ParseMpaHeader( p + nPos, h ) && !h.bFree;
		if ( !bFound ) {
			OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_WARNING, "No MPEG audio frame header found in the first audio chunk!" );
			return;
		}
		--nPos;
		int htih = hti;
		if ( Settings.nVerbosity >= 2 ) {
			htih = OSNodeCreateValue( hti, "MPEG Audio Frame Header (first chunk): " + std::string( codec::MpaVersionName( h.nVersion ) ) + " Layer " + std::string( h.nLayer == 1 ? "I" : (h.nLayer == 2 ? "II" : "III") )
				+ ", " + ToString( h.nBitrate ) + " kbit/s, " + ToString( h.nSampleRate ) + " Hz, " + asMode[h.nMode & 0x3] + (h.bCRC ? ", CRC" : "")
				+ ", Frame Size " + ToString( h.nFrameSize ) + ", " + ToString( h.nSamples ) + " Samples/Frame" );
			if ( nPos > 0 )
				OSNodeCreateValue( htih, "First frame header at offset " + ToString( nPos ) );
		}
		if ( h.nSampleRate != wf->nSamplesPerSec )
			OSNodeCreateAlert( htih, CIOService::EPRIORITY::EP_WARNING, "Frame sample rate " + ToString( h.nSampleRate ) + " differs from 'strf' SamplesPerSec " + ToString( wf->nSamplesPerSec ) + "!" );
		if ( h.nChannels != wf->nChannels )
			OSNodeCreateAlert( htih, CIOService::EPRIORITY::EP_WARNING, "Frame channels " + ToString( h.nChannels ) + " differ from 'strf' Channels " + ToString( (DWORD)wf->nChannels ) + "!" );
		if ( pash->m_AVIStrhChunk.dwSampleSize == 0 ) { // VBR: exactly one frame per chunk
			if ( wf->nBlockAlign != h.nSamples )
				OSNodeCreateAlert( htih, CIOService::EPRIORITY::EP_WARNING, "VBR muxing: 'strf' BlockAlign " + ToString( (DWORD)wf->nBlockAlign ) + " should be the samples per frame (" + ToString( h.nSamples ) + ")!" );
			DWORD nFrames = 0, k = nPos;
			codec::MpaHeader h2;
			while ( k + 4 <= nSize && codec::ParseMpaHeader( p + k, h2 ) && h2.nFrameSize > 0 ) {
				++nFrames;
				k += h2.nFrameSize;
			}
			if ( nFrames > 1 )
				OSNodeCreateAlert( htih, CIOService::EPRIORITY::EP_WARNING, "VBR muxing: first chunk contains " + ToString( nFrames ) + " frames, but must contain exactly one frame per chunk!" );
		} else if ( wf->nAvgBytesPerSec > 0 && h.nBitrate * 1000 / 8 != wf->nAvgBytesPerSec )
			OSNodeCreateAlert( htih, CIOService::EPRIORITY::EP_WARNING, "CBR: frame bitrate " + ToString( h.nBitrate ) + " kbit/s (" + ToString( h.nBitrate * 1000 / 8 ) + " Bytes/sec) differs from 'strf' AvgBytesPerSec " + ToString( wf->nAvgBytesPerSec ) + " (maybe VBR muxed as CBR)!" );
	} else if ( nTag == 0x2000 ) { // AC-3 (CodecAudio.h)
		DWORD nPos = 0;
		while ( nPos + 8 <= nSearch && !(p[nPos] == 0x0B && p[nPos + 1] == 0x77) )
			++nPos;
		if ( nPos + 8 > nSearch ) {
			OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_WARNING, "No AC-3 sync word found in the first audio chunk!" );
			return;
		}
		codec::Ac3Header h;
		if ( !codec::ParseAc3Header( p + nPos, nSize - nPos, h ) ) {
			OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_WARNING, "Invalid AC-3 frame header in the first audio chunk!" );
			return;
		}
		int htih = hti;
		if ( Settings.nVerbosity >= 2 ) {
			htih = OSNodeCreateValue( hti, std::string( h.bEac3 ? "E-AC-3" : "AC-3" ) + " Frame Header (first chunk): " + ToString( h.nBitrateKbps ) + " kbit/s, " + ToString( h.nSampleRate ) + " Hz, " + codec::Ac3ModeName( h.nAcmod, h.bLfe )
				+ " (" + ToString( h.nChannels ) + " Channels), bsid " + ToString( h.nBsid ) + ", Frame Size " + ToString( h.nFrameSize ) );
			if ( nPos > 0 )
				OSNodeCreateValue( htih, "First sync word at offset " + ToString( nPos ) );
		}
		if ( h.nSampleRate != wf->nSamplesPerSec )
			OSNodeCreateAlert( htih, CIOService::EPRIORITY::EP_WARNING, "AC-3 sample rate " + ToString( h.nSampleRate ) + " differs from 'strf' SamplesPerSec " + ToString( wf->nSamplesPerSec ) + "!" );
		if ( h.nChannels != wf->nChannels )
			OSNodeCreateAlert( htih, CIOService::EPRIORITY::EP_WARNING, "AC-3 channels " + ToString( h.nChannels ) + " differ from 'strf' Channels " + ToString( (DWORD)wf->nChannels ) + "!" );
		if ( !h.bEac3 && wf->nAvgBytesPerSec > 0 && h.nBitrateKbps * 1000 / 8 != wf->nAvgBytesPerSec )
			OSNodeCreateAlert( htih, CIOService::EPRIORITY::EP_WARNING, "AC-3 bitrate " + ToString( h.nBitrateKbps * 1000 / 8 ) + " Bytes/sec differs from 'strf' AvgBytesPerSec " + ToString( wf->nAvgBytesPerSec ) + "!" );
	} else if ( nTag == 0x2001 ) { // DTS (CodecAudio.h), 14 bit and little endian streams are converted
		DWORD nPos = 0;
		int nKind = -1;
		for ( ; nPos + 12 <= nSearch && (nKind = codec::DtsSyncKind( p + nPos, nSize - nPos )) < 0; ++nPos )
			;
		if ( nKind < 0 ) {
			OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_WARNING, "No DTS sync word found in the first audio chunk!" );
			return;
		}
		std::vector<BYTE> v;
		codec::DtsNormalize( p + nPos, nSize - nPos, nKind, v );
		codec::DtsHeader h;
		if ( !codec::ParseDtsHeader( v.data(), v.size(), h ) ) {
			OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_WARNING, "Invalid DTS core frame header in the first audio chunk!" );
			return;
		}
		int htih = hti;
		if ( Settings.nVerbosity >= 2 ) {
			htih = OSNodeCreateValue( hti, "DTS Core Frame Header (first chunk): " + (h.nRate < 29 ? ToString( h.nBitrate / 1000 ) + " kbit/s" : std::string( "open/variable/lossless bitrate" ))
				+ ", " + ToString( h.nSampleRate ) + " Hz, AMODE " + ToString( h.nAmode ) + (h.nLff ? " + LFE" : "") + " (" + ToString( h.nChannels ) + " Channels), Frame Size " + ToString( h.nFrameSize ) + ", " + ToString( h.nSamples ) + " Samples/Frame"
				+ (nKind != 0 ? ", " + std::string( codec::DtsSyncKindName( nKind ) ) : std::string()) );
			if ( nPos > 0 )
				OSNodeCreateValue( htih, "First sync word at offset " + ToString( nPos ) );
		}
		if ( h.nSampleRate != wf->nSamplesPerSec )
			OSNodeCreateAlert( htih, CIOService::EPRIORITY::EP_WARNING, "DTS sample rate " + ToString( h.nSampleRate ) + " differs from 'strf' SamplesPerSec " + ToString( wf->nSamplesPerSec ) + "!" );
		if ( h.nAmode < 16 && h.nChannels != wf->nChannels )
			OSNodeCreateAlert( htih, CIOService::EPRIORITY::EP_WARNING, "DTS channels " + ToString( h.nChannels ) + " differ from 'strf' Channels " + ToString( (DWORD)wf->nChannels ) + "!" );
	}
}
void CAVIParser::DumpGAB2Chunk( int hti, AVIStreamHeader* pash, const BYTE* p, DWORD nSize )
{
	++pash->m_Analysis.nGAB2Chunks;
	m_bHasSubtitles = true;
	if ( Settings.nVerbosity < 2 )
		return;
	int htig = OSNodeCreateValue( hti, "GAB2 Subtitle Data" );
	DWORD i = 5; // "GAB2\0"
	while ( i + 6 <= nSize ) {
		const WORD nType = AVIGetLE16( p + i );
		DWORD nLen = AVIGetLE32( p + i + 2 );
		i += 6;
		if ( nLen > nSize - i ) {
			OSNodeCreateAlert( htig, CIOService::EPRIORITY::EP_ERROR, "GAB2 record length " + ToString( nLen ) + " exceeds the chunk size, truncated!" );
			nLen = nSize - i;
		}
		switch ( nType ) {
		case 0x0002:
			OSNodeCreateValue( htig, "Name: \"" + AVIGAB2String( p + i, nLen ) + "\"" );
			break;
		case 0x0004:
			OSNodeCreateValue( htig, "Format/File Name: \"" + AVIGAB2String( p + i, nLen ) + "\"" );
			break;
		case 0x0005: {
			int htic = OSNodeCreateValue( htig, "Subtitle File Content (" + ToString( nLen ) + " Bytes)" );
			const std::string s = AVIGAB2Content( p + i, nLen );
			size_t nStart = 0;
			DWORD nLines = 0;
			while ( nStart < s.length() && nLines < 8 ) {
				size_t nEol = s.find( '\n', nStart );
				if ( nEol == std::string::npos )
					nEol = s.length();
				std::string sLine = s.substr( nStart, nEol - nStart );
				if ( !sLine.empty() && sLine[sLine.length() - 1] == '\r' )
					sLine.erase( sLine.length() - 1 );
				if ( !sLine.empty() ) {
					OSNodeCreateValue( htic, sLine );
					++nLines;
				}
				nStart = nEol + 1;
			}
			if ( nStart < s.length() )
				OSNodeCreateValue( htic, "..." );
			break; }
		default:
			OSNodeCreateValue( htig, "Record Type " + ToString( (DWORD)nType ) + " (" + ToString( nLen ) + " Bytes)" );
			break;
		}
		i += nLen;
	}
}

CRIFFParser::ERET CAVIParser::RIFFReadAvi_NcdtList( int hti, DWORD nParentSize )
{
FOURCC fcc;
DWORD nSize;
int htitmp;

	while ( nParentSize >= RIFF_CHUNKHEADERSIZE ) {
		if ( !ReadTypeSize( fcc, nSize, hti ) )
			return CRIFFParser::ERET::ER_EOF;
		if ( (QWORD)Aligned( nSize ) + RIFF_CHUNKHEADERSIZE > nParentSize ) {
			OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Token Size (" + ToString( nSize ) + ") greater Chunk Size (" + ToString( nParentSize - RIFF_CHUNKHEADERSIZE ) + ")!" );
			nSize = nParentSize - RIFF_CHUNKHEADERSIZE;
		}
		nParentSize -= std::min<DWORD>( nParentSize, Aligned( nSize ) + RIFF_CHUNKHEADERSIZE );
		const QWORD nPos = GetReadPos() - RIFF_CHUNKHEADERSIZE;
		if ( nSize > 16 * 1024 * 1024 ) {
			htitmp = OSNodeCreate( hti, nPos, "AVI Camera Data Chunk", fcc, nSize + RIFF_CHUNKHEADERSIZE );
			if ( !ReadSeekFwdDump( nSize, htitmp ) )
				return CRIFFParser::ERET::ER_EOF;
		} else {
			BYTE* pb = new BYTE[(size_t)nSize + 2]();
			if ( nSize > 0 && !ReadBytes( pb, nSize, hti ) ) {
				delete[] pb;
				return CRIFFParser::ERET::ER_EOF;
			}
			switch ( fcc ) {
			case FCC('ncvr'):
				htitmp = OSNodeCreate( hti, nPos, "AVI Nikon Version", fcc, nSize + RIFF_CHUNKHEADERSIZE );
				OSNodeCreateValue( htitmp, "Version: " + AVITagValueText( pb, nSize, false ) );
				break;
			case FCC('nctg'): {
				htitmp = OSNodeCreate( hti, nPos, "AVI Nikon Tags", fcc, nSize + RIFF_CHUNKHEADERSIZE );
				// little endian (Nikon AVI) or big endian (some cameras): tag ids are small numbers
				const bool bBE = (nSize >= 4 && AVIGetLE16( pb ) > 0x00FF && AVIGetBE16( pb ) <= 0x00FF);
				if ( Settings.nVerbosity >= 3 && bBE )
					OSNodeCreateValue( htitmp, "Byte order: big endian" );
				DWORD i = 0;
				while ( i + 4 <= nSize ) {
					const WORD nId = (bBE ? AVIGetBE16( pb + i ) : AVIGetLE16( pb + i ));
					DWORD nLen = (bBE ? AVIGetBE16( pb + i + 2 ) : AVIGetLE16( pb + i + 2 ));
					i += 4;
					if ( nLen > nSize - i ) {
						OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_ERROR, "Tag 0x" + AVIHex( nId, 4 ) + " size " + ToString( nLen ) + " exceeds the chunk size, truncated!" );
						nLen = nSize - i;
					}
					const char* sName = AVINctgTagName( nId );
					if ( sName && Settings.nVerbosity >= 2 )
						OSNodeCreateValue( htitmp, std::string( sName ) + ": " + AVITagValueText( pb + i, nLen, bBE ) );
					else if ( !sName && Settings.nVerbosity >= 3 )
						OSNodeCreateValue( htitmp, "Tag 0x" + AVIHex( nId, 4 ) + ": " + AVITagValueText( pb + i, nLen, bBE ) );
					i += nLen;
				}
				break; }
			case FCC('ncth'):
			case FCC('ncvw'): {
				htitmp = OSNodeCreate( hti, nPos, fcc == FCC('ncth') ? "AVI Nikon Thumbnail" : "AVI Nikon Preview Image", fcc, nSize + RIFF_CHUNKHEADERSIZE );
				const bool bJpeg = (nSize >= 4 && pb[0] == 0xFF && pb[1] == 0xD8);
				std::string s = (bJpeg ? "JPEG image, " : "Unknown data, ") + ToString( nSize ) + " Bytes";
				if ( bJpeg && !(pb[nSize - 2] == 0xFF && pb[nSize - 1] == 0xD9) )
					s += " (no EOI marker at the end)";
				OSNodeCreateValue( htitmp, s );
				break; }
			default:
				htitmp = OSNodeCreate( hti, nPos, "AVI Camera Data Chunk", fcc, nSize + RIFF_CHUNKHEADERSIZE );
				if ( Settings.nVerbosity >= 3 )
					DumpBytes( pb, std::min<DWORD>( nSize, 256 ), htitmp );
				break;
			}
			delete[] pb;
		}
		DWORD nPad = nSize;
		if ( !ReadAlign( nPad ) )
			return CRIFFParser::ERET::ER_EOF;
	}
	if ( nParentSize > 0 && !ReadSeekFwdDump( nParentSize, hti ) )
		return CRIFFParser::ERET::ER_EOF;
	return CRIFFParser::ERET::ER_OK;
}

CRIFFParser::ERET CAVIParser::RIFFReadAvi_IditChunk( int hti, DWORD nSize )
{
	int htitmp = OSNodeCreate( hti, GetReadPos() - RIFF_CHUNKHEADERSIZE, "AVI Digitization Date (IDIT)", FCC('IDIT'), nSize + RIFF_CHUNKHEADERSIZE );
	BYTE* pb = new BYTE[(size_t)nSize + 1]();
	if ( nSize > 0 && !ReadBytes( pb, nSize, htitmp ) ) {
		delete[] pb;
		return CRIFFParser::ERET::ER_EOF;
	}
	OSNodeCreateValue( htitmp, "Date: \"" + AVIBytesToText( pb, nSize, true ) + "\"" );
	delete[] pb;
	m_nJunkSize += nSize + RIFF_CHUNKHEADERSIZE;
	DWORD nPad = nSize;
	if ( !ReadAlign( nPad ) )
		return CRIFFParser::ERET::ER_EOF;
	return CRIFFParser::ERET::ER_OK;
}

// First real 'idx1' entry: absolute offsets point behind the file position of 'movi'
bool CAVIParser::IsIdx1Absolute( const AVIINDEXENTRY* ie, QWORD nReadFileMoviPos ) const
{
	if ( nReadFileMoviPos == 0 || ie->dwChunkOffset < nReadFileMoviPos + 4 )
		return false;
	const QWORD nRel = ie->dwChunkOffset - nReadFileMoviPos;
	const DWORD nCount = (DWORD)std::min<size_t>( m_pAVIDesc->m_vpFrameEntries.size(), 64 );
	for ( DWORD i = 0; i < nCount; ++i ) {
		const AVIFrameEntry* pfe = m_pAVIDesc->m_vpFrameEntries[i];
		if ( pfe->m_fcc != ie->ckid )
			continue;
		if ( ie->dwChunkOffset == pfe->m_nOffset )
			return false;
		if ( nRel == pfe->m_nOffset )
			return true;
	}
	return nRel == 4; // first chunk directly behind 'movi'
}

void CAVIParser::RIFFCheckAvi_MP3Muxing( int hti, const WAVEFORMATEX* wf, const AVISTREAMHEADER* pash ) const
{
	const bool bVBR = (pash->dwSampleSize == 0);
	if ( Settings.nVerbosity >= 2 )
		OSNodeCreateValue( hti, bVBR ? std::string( "-> MP3 muxing: VBR (StreamHeader SampleSize 0, one frame per chunk)" ) : "-> MP3 muxing: CBR (StreamHeader SampleSize " + ToString( pash->dwSampleSize ) + ")" );
	if ( bVBR ) {
		if ( wf->nBlockAlign != 1152 && wf->nBlockAlign != 576 )
			OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_WARNING, "VBR MP3: BlockAlign should be the samples per frame, 1152 (MPEG-1) or 576 (MPEG-2/2.5)!" );
		if ( pash->dwScale != wf->nBlockAlign )
			OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_WARNING, "VBR MP3: StreamHeader Scale " + ToString( pash->dwScale ) + " should equal BlockAlign " + ToString( (DWORD)wf->nBlockAlign ) + "!" );
		if ( pash->dwRate != wf->nSamplesPerSec )
			OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_WARNING, "VBR MP3: StreamHeader Rate " + ToString( pash->dwRate ) + " should equal SamplesPerSec " + ToString( wf->nSamplesPerSec ) + "!" );
	} else if ( pash->dwScale > 0 && wf->nAvgBytesPerSec > 0 ) {
		const double dBytesPerSec = (double)pash->dwRate / pash->dwScale * pash->dwSampleSize;
		if ( std::abs( dBytesPerSec - wf->nAvgBytesPerSec ) > wf->nAvgBytesPerSec / 100.0 + 1 )
			OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_WARNING, "CBR MP3: StreamHeader Rate / Scale * SampleSize " + ToString( (DWORD)(dBytesPerSec + .5) ) + " should equal AvgBytesPerSec " + ToString( wf->nAvgBytesPerSec ) + "!" );
	}
}

void CAVIParser::RIFFDumpAvi_AACConfig( int hti, const WAVEFORMATEX* wf, DWORD nSize ) const
{
	const DWORD nLen = (nSize > sizeof( WAVEFORMATEX ) ? std::min<DWORD>( wf->cbSize, nSize - (DWORD)sizeof( WAVEFORMATEX ) ) : 0);
	if ( nLen < 2 ) {
		OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_WARNING, "AAC without AudioSpecificConfig in the extra data!" );
		return;
	}
	const BYTE* p = reinterpret_cast<const BYTE*>( wf ) + sizeof( WAVEFORMATEX );
	std::string s = "18 AudioSpecificConfig: 0x";
	for ( DWORD i = 0; i < nLen && i < 16; ++i )
		s += AVIHex( p[i], 2 );
	int htitmp = OSNodeCreateValue( hti, s );
	if ( Settings.nVerbosity < 2 )
		return;
	codec::CCodecOutput out;
	codec::AacConfig c;
	const bool bOK = codec::DecodeAudioSpecificConfig( std::span<const BYTE>( p, nLen ), out, nullptr, &c );
	EmitCodecOutput( htitmp, out );
	if ( !bOK || !c.bValid )
		return;
	if ( c.nSampleRate != wf->nSamplesPerSec && (c.nExtSampleRate == 0 || c.nExtSampleRate != wf->nSamplesPerSec) && c.nSampleRate * 2 != wf->nSamplesPerSec )
		OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_WARNING, "AudioSpecificConfig sample rate differs from SamplesPerSec " + ToString( wf->nSamplesPerSec ) + "!" );
	if ( c.nChannelConfig > 0 && c.nChannelConfig < 8 && c.nChannels != wf->nChannels )
		OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_WARNING, "AudioSpecificConfig channels differ from Channels " + ToString( (DWORD)wf->nChannels ) + "!" );
}
void CAVIParser::CheckStreamAnalysis( int hti, const AVIStreamHeader* pash ) const
{
	const AVIStreamHeader::Analysis& a = pash->m_Analysis;
	if ( a.pAudio )
		a.pAudio->StreamEnd();
	if ( a.pAudio && a.pAudio->Samples() > 0 ) {
		const int hc = OSNodeCreateValue( hti, 1, std::string( codec::AudioName( a.pAudio->Codec() ) ) + " analysis" + (a.nAudioRead >= AVI_AUDIO_READ_BUDGET ? " (first " + ToString( a.nAudioRead ) + " bytes)" : std::string()) + ": " + a.pAudio->SummaryLine() );
		codec::CCodecOutput out;
		a.pAudio->Summary( out );
		EmitCodecOutput( hc, out );
	}
	if ( (a.nCodecKind == AVI_CODEC_MPEG4ASP || a.nCodecKind == AVI_CODEC_VIDEO) && a.pVideo && a.pVideo->Samples() > 0 ) {
		const std::string sName = codec::VideoName( a.pVideo->Codec() );
		const int hc = OSNodeCreateValue( hti, 1, sName + " analysis: " + a.pVideo->SummaryLine() );
		codec::CCodecOutput out;
		a.pVideo->Summary( out );
		EmitCodecOutput( hc, out );
		if ( a.pVideo->Pictures() == 0 && a.pVideo->Samples() >= 2 )
			OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_WARNING, "No " + sName + " picture header found, the stream is presumably not " + sName + " (FourCC mismatch?)!" );
		if ( a.nPackedChunks > 0 )
			OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_WARNING, "Packed bitstream (multiple VOPs per chunk) found: " + ToString( a.nPackedChunks ) + " chunk(s), first at video chunk #" + ToString( a.nFirstPackedChunk ) + ", " + ToString( a.nDummyChunks ) + " dummy chunk(s). Not compliant with the AVI/MPEG-4 specification, many players and hardware decoders need an unpacked stream!" );
		if ( a.nCodecKind == AVI_CODEC_MPEG4ASP && !a.pVideo->HasHeader() )
			OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_WARNING, "No MPEG-4 Video Object Layer header (VOL) found, not coded VOPs can't be detected!" );
	} else if ( AVIIsH26x( a.nCodecKind ) && a.pH26x ) {
		const int hc = OSNodeCreateValue( hti, 1, std::string( codec::H26xName( a.pH26x->Codec() ) ) + " analysis: " + a.pH26x->SummaryLine() );
		codec::CCodecOutput out;
		a.pH26x->Summary( out );
		EmitCodecOutput( hc, out );
		if ( !a.pH26x->HasSps() )
			OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_INFO, "No " + std::string( codec::H26xName( a.pH26x->Codec() ) ) + " sequence parameter set found (neither in the 'strf' extra data nor in the first " + ToString( std::min<DWORD>( a.nH264ChunksChecked, AVI_MAX_CHECKED_CHUNKS ) ) + " chunks)!" );
	} else if ( a.nCodecKind == AVI_CODEC_MJPEG && a.nMJPGChunksChecked > 0 ) {
		if ( a.bMJPGNoSOI )
			OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_WARNING, "MJPEG chunk without JPEG SOI marker found!" );
		if ( a.nMJPGTwoImages > 0 )
			OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_INFO, ToString( a.nMJPGTwoImages ) + " of " + ToString( a.nMJPGChunksChecked ) + " checked MJPEG chunks contain two JPEG images (one per field, interlaced)." );
		if ( Settings.nVerbosity >= 2 ) {
			if ( a.nAVI1Polarity >= 0 )
				OSNodeCreateValue( hti, "MJPEG 'AVI1' Polarity of the first image: " + ToString( a.nAVI1Polarity ) + " (" + AVIPolarityName( a.nAVI1Polarity ) + ")" );
			else
				OSNodeCreateValue( hti, "MJPEG: no 'AVI1' APP0 marker found, field polarity unknown" );
		}
	}
	if ( a.nGAB2Chunks > 0 && Settings.nVerbosity >= 2 )
		OSNodeCreateValue( hti, "GAB2 subtitle chunks: " + ToString( a.nGAB2Chunks ) );

	// frame types from the bitstream, key frame flags of the indexes
	if ( pash->IsVideoStream() && a.nVideoChunks > 0 ) {
		const DWORD nTyped = a.nFrameTypes[1] + a.nFrameTypes[2] + a.nFrameTypes[3] + a.nFrameTypes[4];
		if ( Settings.nVerbosity >= 2 && nTyped > 0 ) {
			std::string s = "Frame types from the bitstream: key " + ToString( a.nFrameTypes[AVI_FT_KEY] );
			if ( AVIIsH26x( a.nCodecKind ) )
				s += ", recovery point " + ToString( a.nFrameTypes[AVI_FT_RECOVERY] ) + ", I (not IDR) " + ToString( a.nFrameTypes[AVI_FT_INONIDR] );
			s += ", inter " + ToString( a.nFrameTypes[AVI_FT_INTER] ) + ", not coded/empty " + ToString( a.nFrameTypes[AVI_FT_NOTCODED] ) + ", unknown " + ToString( a.nFrameTypes[AVI_FT_UNKNOWN] );
			s += " (" + ToString( a.nVideoChunks ) + " chunks" + (a.nVideoChunks > AVI_MAX_FRAMETYPES ? ", only the first " + ToString( AVI_MAX_FRAMETYPES ) + " classified)" : std::string( ")" ));
			const int htitmp = OSNodeCreateValue( hti, s );
			if ( a.nH264Capped > 0 )
				OSNodeCreateValue( htitmp, std::string( codec::H26xName( a.pH26x ? a.pH26x->Codec() : codec::EH26x::Avc ) ) + ": only the first " + ToString( AVI_H264_SCAN ) + " bytes of each chunk scanned, " + ToString( a.nH264Capped ) + " of " + ToString( a.nH264Classified ) + " chunks are larger" );
		}
		CheckKeyFrames( hti, pash );
	}
	if ( Settings.nVerbosity >= 2 )
		ReportProblems( hti, a.plDropped, CIOService::EPRIORITY::EP_INFO, "Dropped frames (empty video chunks)" );
	if ( a.nXsubChunks > 0 ) {
		if ( Settings.nVerbosity >= 2 )
			OSNodeCreateValue( hti, "XSUB subtitle chunks: " + ToString( a.nXsubChunks ) );
		ReportProblems( hti, a.plXsub, CIOService::EPRIORITY::EP_WARNING, "Invalid XSUB subtitle chunks" );
	}
	if ( a.nPalChanges > 0 ) {
		if ( Settings.nVerbosity >= 2 )
			OSNodeCreateValue( hti, "Palette changes ('##pc'): " + ToString( a.nPalChanges ) );
		ReportProblems( hti, a.plPal, CIOService::EPRIORITY::EP_ERROR, "Invalid palette changes" );
	}

	// OpenDML index verification (VerifyStdIndex(), VerifyOdmlIndexes())
	if ( a.nOdmlStdChunks > 0 || !a.vOdmlSuper.empty() ) {
		int htiodml = hti;
		if ( Settings.nVerbosity >= 2 ) {
			std::string s = "OpenDML index check: " + ToString( a.nOdmlStdChunks ) + " standard index chunk(s) with " + ToString( a.nOdmlEntries ) + " entries, " + ToString( a.nOdmlChecked ) + " verified at the chunk header";
			if ( m_pAVIDesc->m_bOdmlSampled )
				s += " (sampled: the first " + ToString( AVI_ODML_FULLCHECK ) + " entries of the file, then every 64th, later every 4096th)";
			if ( !a.vOdmlSuper.empty() )
				s += ", super index with " + ToString( (DWORD)a.vOdmlSuper.size() ) + " entries";
			htiodml = OSNodeCreateValue( hti, s );
		}
		ReportProblems( htiodml, a.plOdmlHeader, CIOService::EPRIORITY::EP_ERROR, "'ix##' header errors" );
		ReportProblems( htiodml, a.plOdmlTarget, CIOService::EPRIORITY::EP_ERROR, "'ix##' entries not pointing to the data of a chunk of the indexed type" );
		ReportProblems( htiodml, a.plOdmlSize, CIOService::EPRIORITY::EP_ERROR, "'ix##' entries with a size differing from the chunk size" );
		ReportProblems( htiodml, a.plOdmlField2, CIOService::EPRIORITY::EP_ERROR, "'ix##' field index entries with the second field outside of the chunk" );
		ReportProblems( htiodml, a.plOdmlOrder, CIOService::EPRIORITY::EP_WARNING, "'ix##' entries not in ascending file order" );
		ReportProblems( htiodml, a.plSuperTarget, CIOService::EPRIORITY::EP_ERROR, "Super index ('indx') entries not pointing to an 'ix##' chunk of this stream" );
		ReportProblems( htiodml, a.plSuperSize, CIOService::EPRIORITY::EP_ERROR, "Super index ('indx') entries with a wrong 'ix##' chunk size" );
		ReportProblems( htiodml, a.plSuperDuration, CIOService::EPRIORITY::EP_ERROR, "Super index ('indx') entries with a wrong duration" );
		ReportProblems( htiodml, a.plSuperUnreferenced, CIOService::EPRIORITY::EP_WARNING, "'ix##' chunks not referenced by the super index ('indx')" );
		if ( m_pAVIDesc->m_bHasIdx1 && a.nOdmlEntries > 0 ) { // 'idx1' covers the first RIFF segment only
			DWORD nIdx1 = 0;
			for ( AVIStreamHeader::MCOUNTER::const_iterator it = pash->mFOURCCCounter.begin(); it != pash->mFOURCCCounter.end(); ++it ) {
				if ( it->first != FCC('indx') && HIFCC(it->first) != HIFCC(FCC('ix##')) && LOFCC(it->first) != LOFCC(FCC('##ix')) && LOFCC(it->first) != LOFCC(FCC('##pc')) )
					nIdx1 += it->second.oldindex;
			}
			if ( nIdx1 > 0 && nIdx1 != a.nOdmlFirstRiff )
				OSNodeCreateAlert( htiodml, CIOService::EPRIORITY::EP_WARNING, "'idx1' indexes " + ToString( nIdx1 ) + " chunks of this stream, the OpenDML 'ix##' indexes " + ToString( a.nOdmlFirstRiff ) + " chunks in the first RIFF segment!" );
		}
	}
}

void CAVIParser::CheckFileLimits( int hti ) const
{
	const QWORD nGiB = (QWORD)1 << 30;
	const AVIFileHeader* d = m_pAVIDesc;

	// RIFF segment sizes
	if ( !d->m_bExtHeader ) {
		if ( d->m_vRiffSizes.size() > 1 )
			OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Multiple RIFF segments (" + ToString( d->m_vRiffSizes.size() ) + "), but no OpenDML header!" );
		if ( !d->m_vRiffSizes.empty() && d->m_vRiffSizes[0] > 2 * nGiB )
			OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "AVI 1.0 file larger than 2 GiB (" + ToString( d->m_vRiffSizes[0] ) + "), not supported by most players!" );
	} else {
		for ( size_t i = 1; i < d->m_vRiffSizes.size(); ++i ) {
			if ( d->m_vRiffSizes[i] > nGiB )
				OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_WARNING, "OpenDML: RIFF 'AVIX' segment #" + ToString( i + 1 ) + " size " + ToString( d->m_vRiffSizes[i] ) + " exceeds 1 GiB!" );
		}
	}

	// largest chunk over all streams, measured data rate
	DWORD nMaxChunk = 0, nLengthMSec = 0;
	for ( size_t i = 0; i < d->m_vpAVIStreamHeader.size(); ++i ) {
		nMaxChunk = std::max<DWORD>( nMaxChunk, d->m_vpAVIStreamHeader[i]->nMaxElementSize );
		nLengthMSec = std::max<DWORD>( nLengthMSec, d->m_vpAVIStreamHeader[i]->GetLengthMSec() );
	}
	if ( d->m_AVIMainHeader.dwSuggestedBufferSize != 0 && d->m_AVIMainHeader.dwSuggestedBufferSize < nMaxChunk )
		OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_WARNING, "AVIMainHeader SuggestedBufferSize " + ToString( d->m_AVIMainHeader.dwSuggestedBufferSize ) + " is smaller than the largest chunk (" + ToString( nMaxChunk ) + ")!" );
	if ( Settings.nFastmodeCount == 0 && nLengthMSec >= 1000 && m_nSizePayload > 0 ) {
		const QWORD nRate = m_nSizePayload * 1000 / nLengthMSec;
		if ( Settings.nVerbosity >= 2 )
			OSNodeCreateValue( hti, "Measured average data rate: " + ToString( nRate ) + " Bytes/sec (AVIMainHeader MaxBytesPerSec " + ToString( d->m_AVIMainHeader.dwMaxBytesPerSec ) + ")" );
		if ( d->m_AVIMainHeader.dwMaxBytesPerSec != 0 && d->m_AVIMainHeader.dwMaxBytesPerSec < nRate )
			OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_WARNING, "AVIMainHeader MaxBytesPerSec " + ToString( d->m_AVIMainHeader.dwMaxBytesPerSec ) + " is less than the measured average data rate " + ToString( nRate ) + "!" );
	}

	// length of every stream against AVIMainHeader (OpenDML: 'dmlh' GrandFrames, dwTotalFrames is checked below)
	{
		const DWORD nFrames = d->m_bExtHeader ? d->m_AVIExtHeader.dwGrandFrames : d->m_AVIMainHeader.dwTotalFrames;
		const DWORD nMainMSec = (DWORD)((double)d->m_AVIMainHeader.dwMicroSecPerFrame / 1000 * nFrames + .5);
		for ( size_t i = 0; i < d->m_vpAVIStreamHeader.size(); ++i ) {
			const AVIStreamHeader* pash = d->m_vpAVIStreamHeader[i];
			if ( std::abs( (long long)nMainMSec - (long long)pash->GetLengthMSec() ) > 500 ) { // less than half a second difference is ok
				OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_WARNING, std::string( d->m_bExtHeader ? "AVIExtHeader GrandFrames" : "AVIMainHeader TotalFrames" ) + " length " + FramesToLengthString( nFrames, d->m_AVIMainHeader.GetFPS() ) + " differs from the length of stream #" + ToString( (DWORD)i ) + " " + pash->m_AVIStrhChunk.GetLengthString() + "!" );
			}
		}
	}

	// stream count
	if ( d->m_nStrlCount < d->m_AVIMainHeader.dwStreams )
		OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_WARNING, "AVIMainHeader Streams " + ToString( d->m_AVIMainHeader.dwStreams ) + " is greater than the number of 'strl' lists (" + ToString( (DWORD)d->m_nStrlCount ) + ")!" );

	// OpenDML: dwTotalFrames counts the frames of the first RIFF segment only
	if ( d->m_bExtHeader && Settings.bCheckIndex && Settings.nFastmodeCount == 0 && d->m_vRiffSizes.size() > 1 ) {
		for ( size_t i = 0; i < d->m_vpAVIStreamHeader.size(); ++i ) {
			const AVIStreamHeader* pash = d->m_vpAVIStreamHeader[i];
			if ( !pash->IsVideoStream() )
				continue;
			DWORD nFrames = 0;
			for ( size_t k = 0; k < d->m_vpFrameEntries.size(); ++k ) {
				const AVIFrameEntry* pfe = d->m_vpFrameEntries[k];
				if ( pfe->m_nSegment == 1 && HIFCC_NUM(pfe->m_fcc) == pash->nSrcStreamNr && (LOFCC(pfe->m_fcc) == LOFCC(FCC('##db')) || LOFCC(pfe->m_fcc) == LOFCC(FCC('##dc'))) )
					++nFrames;
			}
			if ( nFrames != d->m_AVIMainHeader.dwTotalFrames )
				OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_WARNING, "OpenDML: AVIMainHeader TotalFrames " + ToString( d->m_AVIMainHeader.dwTotalFrames ) + " should be the number of video frames in the first RIFF segment (" + ToString( nFrames ) + ")!" );
			break;
		}
	}
}

// ---------------------------------------------------------------------------------------------
// A/V interleave, key frame flags, OpenDML index verification, XSUB, codec extra data

// A/V interleave and 'rec ' list tracking of one data chunk in 'movi' (not in fast mode)
void CAVIParser::TrackMoviChunk( FOURCC fcc, DWORD nSize, QWORD nChunkPos, DWORD nChunkNo ) const
{
	AVIFileHeader::Interleave& il = m_pAVIDesc->m_Interleave;
	if ( LOFCC(fcc) == LOFCC(FCC('##ix')) || !ISHIFCC_NUM( fcc ) )
		return;
	const WORD nStream = HIFCC_NUM( fcc );
	if ( nStream >= m_pAVIDesc->GetStreamCount() )
		return;
	if ( il.nPrimaryVideo == -2 ) { // main video stream: the first video stream that is no XSUB subtitle stream
		il.nPrimaryVideo = -1;
		for ( WORD i = 0; i < m_pAVIDesc->GetStreamCount(); ++i ) {
			AVIStreamHeader* pv = m_pAVIDesc->m_vpAVIStreamHeader[i];
			if ( pv->IsVideoStream() ) {
				AVIVideoInit( pv );
				if ( !pv->m_Analysis.bXsub ) {
					il.nPrimaryVideo = i;
					break;
				}
			}
		}
	}
	// 'rec ' lists
	if ( il.nRecLists == 0 )
		++il.nBeforeRec;
	else if ( nChunkPos < il.nRecEnd ) {
		++il.nInRec;
		if ( nChunkPos + RIFF_CHUNKHEADERSIZE + nSize > il.nRecEnd && il.plRec.Add() )
			il.plRec.vExamples.push_back( "chunk #" + ToString( nChunkNo ) + " " + FCCToString( fcc ) + " at " + AVIHex64( nChunkPos ) + " exceeds the end of its 'rec ' list (" + AVIHex64( il.nRecEnd ) + ")" );
	} else
		++il.nOutsideRec;

	AVIStreamHeader* pash = m_pAVIDesc->m_vpAVIStreamHeader[nStream];
	const AVISTREAMHEADER& sh = pash->m_AVIStrhChunk;
	int nKind = 0;
	if ( (int)nStream == il.nPrimaryVideo && (LOFCC(fcc) == LOFCC(FCC('##dc')) || LOFCC(fcc) == LOFCC(FCC('##db'))) )
		nKind = 1;
	else if ( sh.fccType == FCC('auds') && LOFCC(fcc) == LOFCC(FCC('##wb')) )
		nKind = 2;
	if ( il.nPattern < sizeof( il.aPattern ) )
		il.aPattern[il.nPattern++] = (BYTE)(nKind == 1 ? 'V' : (nKind == 2 ? 'A' : 'o'));
	++il.nChunks;
	if ( nKind == 1 ) {
		const double dTime = AVIStreamTime( sh, (double)il.nVideoChunks );
		++il.nVideoChunks;
		for ( WORD i = 0; i < m_pAVIDesc->GetStreamCount(); ++i ) { // drift samples of the audio streams
			AVIStreamHeader* pa = m_pAVIDesc->m_vpAVIStreamHeader[i];
			if ( pa->m_AVIStrhChunk.fccType != FCC('auds') )
				continue;
			AVIStreamHeader::Analysis& a = pa->m_Analysis;
			if ( !a.bIlPreload ) { // audio delivered ahead of the first video chunk
				a.bIlPreload = true;
				a.dIlPreload = (a.nIlChunks > 0 ? a.dIlEnd - dTime : 0.0);
			}
			if ( a.nIlChunks == 0 )
				continue;
			const double d = a.dIlEnd - dTime; // pending until the next audio chunk of this stream follows
			if ( !a.bIlPending ) {
				a.bIlPending = true;
				a.dIlPendFirst = a.dIlPendMin = a.dIlPendMax = d;
				a.nIlPendMinChunk = a.nIlPendMaxChunk = nChunkNo;
			} else if ( d < a.dIlPendMin ) {
				a.dIlPendMin = d;
				a.nIlPendMinChunk = nChunkNo;
			} else if ( d > a.dIlPendMax ) {
				a.dIlPendMax = d;
				a.nIlPendMaxChunk = nChunkNo;
			}
			a.dIlPendLast = d;
		}
		if ( il.nLastKind == 2 && AVIAbs( dTime - il.dLastTime ) > il.dMaxDist ) {
			il.dMaxDist = AVIAbs( dTime - il.dLastTime );
			il.nMaxDistChunk = nChunkNo;
		}
		il.nLastKind = 1;
		il.dLastTime = dTime;
	} else if ( nKind == 2 ) {
		AVIStreamHeader::Analysis& a = pash->m_Analysis;
		double dStart, dDur;
		if ( sh.dwSampleSize > 0 ) { // CBR: bytes / sample size
			dStart = AVIStreamTime( sh, (double)a.nIlBytes / (double)sh.dwSampleSize );
			dDur = AVIStreamTime( sh, (double)(a.nIlBytes + nSize) / (double)sh.dwSampleSize ) - dStart;
		} else { // VBR: one block per chunk
			dStart = AVIStreamTime( sh, (double)a.nIlChunks );
			dDur = AVIStreamTime( sh, (double)a.nIlChunks + 1.0 ) - dStart;
		}
		if ( a.nIlChunks == 0 )
			a.nIlVideoAtFirst = il.nVideoChunks;
		else if ( nChunkPos > a.nIlLastEndPos && nChunkPos - a.nIlLastEndPos > a.nIlMaxGap ) {
			a.nIlMaxGap = nChunkPos - a.nIlLastEndPos;
			a.nIlMaxGapChunk = nChunkNo;
		}
		a.nIlVideoAtLast = il.nVideoChunks;
		a.nIlLastEndPos = nChunkPos + RIFF_CHUNKHEADERSIZE + nSize + (nSize & 1);
		++a.nIlChunks;
		a.nIlBytes += nSize;
		a.dIlEnd = dStart + dDur;
		if ( dDur > a.dIlMaxChunkDur )
			a.dIlMaxChunkDur = dDur;
		if ( a.bIlPreload && dDur > a.dIlMaxChunkDurIl ) // tolerance base: chunks behind the first video chunk (preload chunks may be large)
			a.dIlMaxChunkDurIl = dDur;
		if ( a.bIlPending ) { // commit the drift samples of the video chunks since the previous audio chunk
			if ( !a.bIlDrift ) {
				a.bIlDrift = true;
				a.dIlDriftStart = a.dIlPendFirst;
			}
			if ( AVIAbs( a.dIlPendMin - a.dIlDriftStart ) > AVIAbs( a.dIlDriftMaxRel ) ) {
				a.dIlDriftMaxRel = a.dIlPendMin - a.dIlDriftStart;
				a.nIlDriftMaxChunk = a.nIlPendMinChunk;
			}
			if ( AVIAbs( a.dIlPendMax - a.dIlDriftStart ) > AVIAbs( a.dIlDriftMaxRel ) ) {
				a.dIlDriftMaxRel = a.dIlPendMax - a.dIlDriftStart;
				a.nIlDriftMaxChunk = a.nIlPendMaxChunk;
			}
			a.dIlDriftEnd = a.dIlPendLast - a.dIlDriftStart;
			a.bIlPending = false;
		}
		if ( il.nLastKind == 1 && AVIAbs( dStart - il.dLastTime ) > il.dMaxDist ) {
			il.dMaxDist = AVIAbs( dStart - il.dLastTime );
			il.nMaxDistChunk = nChunkNo;
		}
		il.nLastKind = 2;
		il.dLastTime = dStart;
	}
}

void CAVIParser::TrackRecList( QWORD nListPos, DWORD nSize ) const
{
	AVIFileHeader::Interleave& il = m_pAVIDesc->m_Interleave;
	if ( il.nRecLists > 0 && nListPos < il.nRecEnd && il.plRec.Add() )
		il.plRec.vExamples.push_back( "'rec ' list at " + AVIHex64( nListPos ) + " starts inside the previous 'rec ' list (ends at " + AVIHex64( il.nRecEnd ) + ")" );
	++il.nRecLists;
	if ( nSize <= 4 )
		++il.nRecEmpty;
	il.nRecEnd = nListPos + RIFF_CHUNKHEADERSIZE + nSize;
}

// Random access read for the index verification, keeps the read position; false if outside of the file
bool CAVIParser::ReadAt( QWORD nPos, void* p, DWORD n ) const
{
	const QWORD nFileSize = GetReadFileSize();
	if ( nPos > nFileSize || n > nFileSize - nPos )
		return false;
	const QWORD nSave = GetReadPos();
	bool b = SetReadPos( nPos );
	if ( b )
		b = ReadBytes( p, n, 0, false );
	SetReadPos( nSave );
	++m_pAVIDesc->m_nOdmlReads;
	return b;
}

// OpenDML standard index (AVI_INDEX_OF_CHUNKS): every entry has to point to the data of a chunk of the indexed type with the
// indexed size. nChunkPos: position of the index chunk header. Returns the duration in stream ticks (entries, or samples for CBR audio).
QWORD CAVIParser::VerifyStdIndex( const AVIMetaIndex* mi, DWORD nSize, QWORD nChunkPos, WORD nStream, bool bInMovi )
{
	if ( mi->bIndexType != AVIMetaIndex::AVI_INDEX_OF_CHUNKS || nSize < 24 || nStream >= m_pAVIDesc->GetStreamCount() )
		return 0;
	const DWORD nLongs = mi->wLongsPerEntry;
	if ( nLongs != 2 && nLongs != 3 )
		return 0;
	AVIStreamHeader* pash = m_pAVIDesc->m_vpAVIStreamHeader[nStream];
	AVIStreamHeader::Analysis& a = pash->m_Analysis;
	const BYTE* p = reinterpret_cast<const BYTE*>( mi );
	const QWORD nBase = (QWORD)AVIGetLE32( p + 12 ) | ((QWORD)AVIGetLE32( p + 16 ) << 32);
	const DWORD nEntries = std::min<DWORD>( mi->nEntriesInUse, (nSize - 24) / (4 * nLongs) );
	const std::string sIndex = "index at " + AVIHex64( nChunkPos );
	++a.nOdmlStdChunks;
	if ( (!ISHIFCC_NUM( mi->dwChunkId ) || HIFCC_NUM( mi->dwChunkId ) != nStream) && a.plOdmlHeader.Add() )
		a.plOdmlHeader.vExamples.push_back( sIndex + ": ChunkId " + FCCToString( mi->dwChunkId ) + " does not belong to stream " + ToString( nStream ) );
	if ( (nLongs == 3) != (mi->bIndexSubType == AVIMetaIndex::AVI_INDEX_SUB_2FIELD) && a.plOdmlHeader.Add() )
		a.plOdmlHeader.vExamples.push_back( sIndex + ": " + ToString( nLongs ) + " DWORDs per entry, but sub type " + ToString( (DWORD)mi->bIndexSubType ) );
	const QWORD nFileSize = GetReadFileSize();
	const QWORD nFirstRiffEnd = (m_pAVIDesc->m_vRiffSizes.empty() ? 0 : m_pAVIDesc->m_vRiffSizes[0]);
	QWORD nBytes = 0, nLast = (bInMovi ? a.nOdmlLastPos : 0);
	for ( DWORD i = 0; i < nEntries; ++i ) {
		const BYTE* pe = p + 24 + (size_t)i * 4 * nLongs;
		const DWORD dwOffset = AVIGetLE32( pe );
		const DWORD dwSize = AVIGetLE32( pe + 4 ) & AVIMetaIndex::AVISTDINDEX_SIZEMASK;
		const QWORD nPos = nBase + dwOffset;
		nBytes += dwSize;
		++a.nOdmlEntries;
		if ( nPos < nFirstRiffEnd )
			++a.nOdmlFirstRiff;
		if ( bInMovi ) {
			if ( nLast != 0 && nPos <= nLast && a.plOdmlOrder.Add() )
				a.plOdmlOrder.vExamples.push_back( sIndex + ", entry #" + ToString( i ) + ": data at " + AVIHex64( nPos ) + " not behind the previous entry (" + AVIHex64( nLast ) + ")" );
			nLast = nPos;
		}
		if ( nLongs == 3 ) { // dwOffsetField2: relative to qwBaseOffset like dwOffset, some writers use an offset relative to the chunk data
			const DWORD dwField2 = AVIGetLE32( pe + 8 );
			const QWORD nField2 = nBase + dwField2;
			if ( !(nField2 >= nPos && nField2 < nPos + dwSize) && !(dwField2 > 0 && dwField2 < dwSize) && a.plOdmlField2.Add() )
				a.plOdmlField2.vExamples.push_back( sIndex + ", entry #" + ToString( i ) + ": second field at " + AVIHex64( nField2 ) + ", chunk data " + AVIHex64( nPos ) + " size " + ToString( dwSize ) );
		}
		if ( nPos < RIFF_CHUNKHEADERSIZE || nPos > nFileSize || dwSize > nFileSize - nPos ) {
			if ( a.plOdmlTarget.Add() )
				a.plOdmlTarget.vExamples.push_back( sIndex + ", entry #" + ToString( i ) + ": data at " + AVIHex64( nPos ) + " size " + ToString( dwSize ) + " outside of the file" );
			continue;
		}
		const DWORD nSeen = m_pAVIDesc->m_nOdmlEntriesSeen++;
		if ( !(nSeen < AVI_ODML_FULLCHECK || (nSeen < 64 * AVI_ODML_FULLCHECK && nSeen % 64 == 0) || nSeen % 4096 == 0) ) {
			m_pAVIDesc->m_bOdmlSampled = true;
			continue;
		}
		BYTE h[RIFF_CHUNKHEADERSIZE];
		++a.nOdmlChecked;
		if ( !ReadAt( nPos - RIFF_CHUNKHEADERSIZE, h, sizeof( h ) ) )
			continue;
		FOURCC fccFound;
		memcpy( &fccFound, h, sizeof( fccFound ) );
		const DWORD nFound = AVIGetLE32( h + 4 );
		if ( fccFound != mi->dwChunkId ) {
			if ( a.plOdmlTarget.Add() )
				a.plOdmlTarget.vExamples.push_back( sIndex + ", entry #" + ToString( i ) + ": data at " + AVIHex64( nPos ) + " belongs to " + FCCToString( fccFound ) + " (size " + ToString( nFound ) + "), expected " + FCCToString( mi->dwChunkId ) );
		} else if ( nFound != dwSize && a.plOdmlSize.Add() )
			a.plOdmlSize.vExamples.push_back( sIndex + ", entry #" + ToString( i ) + ": size " + ToString( dwSize ) + ", chunk " + FCCToString( fccFound ) + " at " + AVIHex64( nPos - RIFF_CHUNKHEADERSIZE ) + " has " + ToString( nFound ) );
	}
	if ( bInMovi )
		a.nOdmlLastPos = nLast;
	const DWORD nSampleSize = pash->m_AVIStrhChunk.dwSampleSize;
	const QWORD nTicks = (pash->m_AVIStrhChunk.fccType == FCC('auds') && nSampleSize > 0 ? nBytes / nSampleSize : (QWORD)nEntries);
	if ( bInMovi && a.vOdmlStd.size() < 65536 ) {
		AVIStreamHeader::Analysis::OdmlStdIndex si;
		si.nPos = nChunkPos;
		si.nSize = nSize;
		si.nEntries = nEntries;
		si.nTicks = nTicks;
		a.vOdmlStd.push_back( si );
	}
	return nTicks;
}

// Super index ('indx' AVI_INDEX_OF_INDEXES) entries against the 'ix##' chunks, called after reading the file
void CAVIParser::VerifyOdmlIndexes()
{
	if ( Settings.nFastmodeCount != 0 )
		return;
	const QWORD nFileSize = GetReadFileSize();
	for ( WORD nStream = 0; nStream < m_pAVIDesc->GetStreamCount(); ++nStream ) {
		AVIStreamHeader* pash = m_pAVIDesc->m_vpAVIStreamHeader[nStream];
		AVIStreamHeader::Analysis& a = pash->m_Analysis;
		if ( a.vOdmlSuper.empty() )
			continue;
		std::sort( a.vOdmlStd.begin(), a.vOdmlStd.end(), []( const AVIStreamHeader::Analysis::OdmlStdIndex& x, const AVIStreamHeader::Analysis::OdmlStdIndex& y ) { return x.nPos < y.nPos; } );
		std::vector<QWORD> vSuperPos;
		const BYTE nTen = (BYTE)('0' + nStream / 10 % 10), nOne = (BYTE)('0' + nStream % 10);
		for ( size_t j = 0; j < a.vOdmlSuper.size(); ++j ) {
			const AVIStreamHeader::Analysis::OdmlSuperEntry se = a.vOdmlSuper[j];
			const std::string sEntry = "entry #" + ToString( (DWORD)j ) + " (" + AVIHex64( se.qwOffset ) + ")";
			vSuperPos.push_back( se.qwOffset );
			BYTE h[RIFF_CHUNKHEADERSIZE];
			if ( se.qwOffset > nFileSize || nFileSize - se.qwOffset < RIFF_CHUNKHEADERSIZE || !ReadAt( se.qwOffset, h, sizeof( h ) ) ) {
				if ( a.plSuperTarget.Add() )
					a.plSuperTarget.vExamples.push_back( sEntry + ": outside of the file" );
				continue;
			}
			FOURCC fccFound;
			memcpy( &fccFound, h, sizeof( fccFound ) );
			if ( !((h[0] == 'i' && h[1] == 'x' && h[2] == nTen && h[3] == nOne) || (h[0] == nTen && h[1] == nOne && h[2] == 'i' && h[3] == 'x')) ) {
				if ( a.plSuperTarget.Add() )
					a.plSuperTarget.vExamples.push_back( sEntry + ": points to " + FCCToString( fccFound ) );
				continue;
			}
			const DWORD nChunk = AVIGetLE32( h + 4 );
			if ( se.dwSize != nChunk + RIFF_CHUNKHEADERSIZE && se.dwSize != nChunk && a.plSuperSize.Add() )
				a.plSuperSize.vExamples.push_back( sEntry + ": size " + ToString( se.dwSize ) + ", the " + FCCToString( fccFound ) + " chunk has " + ToString( nChunk + RIFF_CHUNKHEADERSIZE ) + " bytes including its header" );
			// duration: from the 'ix##' chunk seen in 'movi', else read and verify it now
			QWORD nTicks = 0;
			bool bTicks = false;
			const auto it = std::lower_bound( a.vOdmlStd.begin(), a.vOdmlStd.end(), se.qwOffset, []( const AVIStreamHeader::Analysis::OdmlStdIndex& x, QWORD n ) { return x.nPos < n; } );
			if ( it != a.vOdmlStd.end() && it->nPos == se.qwOffset ) {
				nTicks = it->nTicks;
				bTicks = true;
			} else if ( nChunk >= 24 && nChunk <= AVI_ODML_MAXCHUNK && nFileSize - se.qwOffset - RIFF_CHUNKHEADERSIZE >= nChunk ) {
				std::vector<BYTE> v( nChunk );
				if ( ReadAt( se.qwOffset + RIFF_CHUNKHEADERSIZE, &v[0], nChunk ) ) {
					AVIMetaIndex* mi = reinterpret_cast<AVIMetaIndex*>( &v[0] );
					ClampMetaIndex( mi, nChunk );
					nTicks = VerifyStdIndex( mi, nChunk, se.qwOffset, nStream, false );
					bTicks = (mi->bIndexType == AVIMetaIndex::AVI_INDEX_OF_CHUNKS);
				}
			}
			if ( bTicks && nTicks != se.dwDuration && a.plSuperDuration.Add() )
				a.plSuperDuration.vExamples.push_back( sEntry + ": duration " + ToString( se.dwDuration ) + ", the 'ix##' chunk covers " + ToString( nTicks ) + (pash->m_AVIStrhChunk.fccType == FCC('auds') && pash->m_AVIStrhChunk.dwSampleSize > 0 ? " samples" : " chunks") );
		}
		std::sort( vSuperPos.begin(), vSuperPos.end() );
		for ( size_t k = 0; k < a.vOdmlStd.size(); ++k ) {
			if ( !std::binary_search( vSuperPos.begin(), vSuperPos.end(), a.vOdmlStd[k].nPos ) && a.plSuperUnreferenced.Add() )
				a.plSuperUnreferenced.vExamples.push_back( "'ix##' chunk at " + AVIHex64( a.vOdmlStd[k].nPos ) + " with " + ToString( a.vOdmlStd[k].nEntries ) + " entries" );
		}
	}
}

// DivX XSUB bitmap subtitle chunk (DXSB, DXSA with alpha), see FFmpeg xsubdec.c
void CAVIParser::AnalyzeXsubChunk( int hti, AVIStreamHeader* pash, const BYTE* p, DWORD nRead, DWORD nSize, DWORD nChunkNo, QWORD nPos, bool bTraced ) const
{
	AVIStreamHeader::Analysis& a = pash->m_Analysis;
	++a.nXsubChunks;
	const AVIStreamElement& sf = pash->m_AVIStrfChunk;
	const bool bAlpha = (pash->m_AVIStrhChunk.fccHandler == FCC('DXSA') || (sf.data.pb && sf.m_size >= 20 && (FOURCC)sf.data.pbh->biCompression == FCC('DXSA')));
	const DWORD nHeader = 27 + 7 * 2 + 4 * 3 + (bAlpha ? 4u : 0u);
	const std::string sWhere = "chunk #" + ToString( nChunkNo ) + " at " + AVIHex64( nPos );
	if ( nRead < nHeader ) {
		if ( a.plXsub.Add() )
			a.plXsub.vExamples.push_back( sWhere + ": too short (" + ToString( nSize ) + " bytes)" );
		return;
	}
	DWORD nStart = 0, nEnd = 0;
	if ( p[0] != '[' || p[13] != '-' || p[26] != ']' || !AVIParseXsubTime( p + 1, nStart ) || !AVIParseXsubTime( p + 14, nEnd ) ) {
		if ( a.plXsub.Add() )
			a.plXsub.vExamples.push_back( sWhere + ": invalid time code \"" + AVIBytesToText( p, 27, false ) + "\"" );
		return;
	}
	if ( nEnd < nStart && a.plXsub.Add() )
		a.plXsub.vExamples.push_back( sWhere + ": end time before start time \"" + AVIBytesToText( p, 27, false ) + "\"" );
	const BYTE* q = p + 27;
	const DWORD nWidth = AVIGetLE16( q ), nHeight = AVIGetLE16( q + 2 );
	if ( (nWidth == 0 || nHeight == 0) && a.plXsub.Add() )
		a.plXsub.vExamples.push_back( sWhere + ": empty bitmap " + ToString( nWidth ) + "x" + ToString( nHeight ) );
	if ( bTraced && Settings.nVerbosity >= 3 ) {
		const int htisub = OSNodeCreateValue( hti, "XSUB " + AVIBytesToText( p, 27, false ) + ", duration " + ToString( nEnd >= nStart ? nEnd - nStart : 0 ) + " ms" );
		OSNodeCreateValue( htisub, "Bitmap " + ToString( nWidth ) + "x" + ToString( nHeight ) + " at " + ToString( (DWORD)AVIGetLE16( q + 4 ) ) + "," + ToString( (DWORD)AVIGetLE16( q + 6 ) )
			+ ", right/bottom " + ToString( (DWORD)AVIGetLE16( q + 8 ) ) + "," + ToString( (DWORD)AVIGetLE16( q + 10 ) ) + ", second field offset " + ToString( (DWORD)AVIGetLE16( q + 12 ) ) );
		std::string s = "Palette (RGB):";
		for ( DWORD i = 0; i < 4; ++i )
			s += " #" + AVIHex( ((DWORD)q[14 + 3 * i] << 16) | ((DWORD)q[15 + 3 * i] << 8) | q[16 + 3 * i], 6 );
		if ( bAlpha )
			s += ", Alpha " + ToString( (DWORD)q[26] ) + "/" + ToString( (DWORD)q[27] ) + "/" + ToString( (DWORD)q[28] ) + "/" + ToString( (DWORD)q[29] );
		OSNodeCreateValue( htisub, s );
		OSNodeCreateValue( htisub, "RLE data: " + ToString( nSize - nHeader ) + " bytes" );
	}
}

void CAVIParser::ReportProblems( int hti, const AVIProblemList& pl, CIOService::EPRIORITY e, const std::string& sText ) const
{
	if ( pl.nCount == 0 )
		return;
	std::string s = sText + ": " + ToString( pl.nCount );
	if ( pl.nCount > pl.vExamples.size() )
		s += " (first " + ToString( (DWORD)pl.vExamples.size() ) + " shown)";
	const int htitmp = OSNodeCreateAlert( hti, e, s );
	for ( size_t i = 0; i < pl.vExamples.size(); ++i )
		OSNodeCreateValue( htitmp, pl.vExamples[i] );
}

// Key frame flags of 'idx1' and 'ix##' against the frame types from the bitstream
void CAVIParser::CheckKeyFrames( int hti, const AVIStreamHeader* pash ) const
{
	if ( !Settings.bCheckIndex || Settings.nFastmodeCount != 0 )
		return;
	static constexpr const char* asSource[2] = { "'idx1'", "'ix##'" };
	AVIProblemList plNotIntra[2], plNotFlagged[2], plINonIdr[2];
	for ( size_t k = 0; k < m_pAVIDesc->m_vpFrameEntries.size(); ++k ) {
		const AVIFrameEntry* fe = m_pAVIDesc->m_vpFrameEntries[k];
		if ( HIFCC_NUM( fe->m_fcc ) != pash->nSrcStreamNr || fe->m_nFrameType == AVI_FT_UNKNOWN || fe->m_nFrameType == AVI_FT_NOTCODED )
			continue;
		for ( int nSrc = 0; nSrc < 2; ++nSrc ) {
			if ( (fe->m_nIndexKey & (nSrc == 0 ? 1 : 4)) == 0 )
				continue;
			const bool bKey = (fe->m_nIndexKey & (nSrc == 0 ? 2 : 8)) != 0;
			AVIProblemList* pl = nullptr;
			if ( bKey && fe->m_nFrameType == AVI_FT_INTER )
				pl = &plNotIntra[nSrc];
			else if ( !bKey && fe->m_nFrameType == AVI_FT_KEY )
				pl = &plNotFlagged[nSrc];
			else if ( bKey && fe->m_nFrameType == AVI_FT_INONIDR )
				pl = &plINonIdr[nSrc];
			if ( pl && pl->Add() )
				pl->vExamples.push_back( "chunk #" + ToString( fe->m_nChunkNo ) + ", frame #" + ToString( fe->m_nFrameNo ) + ", at " + AVIHex64( fe->m_nFilePos >= RIFF_CHUNKHEADERSIZE ? fe->m_nFilePos - RIFF_CHUNKHEADERSIZE : 0 ) );
		}
	}
	for ( int nSrc = 0; nSrc < 2; ++nSrc ) {
		ReportProblems( hti, plNotIntra[nSrc], CIOService::EPRIORITY::EP_WARNING, std::string( asSource[nSrc] ) + " key frame flag set, but the frame is not intra coded" );
		ReportProblems( hti, plNotFlagged[nSrc], CIOService::EPRIORITY::EP_WARNING, std::string( asSource[nSrc] ) + " key frame flag missing for an intra coded frame (I-VOP, IDR or intra-only codec)" );
		ReportProblems( hti, plINonIdr[nSrc], CIOService::EPRIORITY::EP_INFO, std::string( asSource[nSrc] ) + " key frame flag set for H.264/HEVC/VVC I frames without IDR/IRAP (open GOP or recovery point), not every decoder can start there" );
	}
}

// A/V interleave summary (TrackMoviChunk())
void CAVIParser::CheckInterleave( int hti ) const
{
	const AVIFileHeader::Interleave& il = m_pAVIDesc->m_Interleave;
	if ( Settings.nFastmodeCount != 0 || il.nChunks == 0 )
		return;
	bool bAudio = false;
	for ( WORD i = 0; i < m_pAVIDesc->GetStreamCount(); ++i )
		bAudio = bAudio || m_pAVIDesc->m_vpAVIStreamHeader[i]->m_Analysis.nIlChunks > 0;
	if ( !bAudio && il.nRecLists == 0 )
		return;
	int htiil = hti;
	if ( Settings.nVerbosity >= 2 ) {
		htiil = OSNodeCreateValue( hti, "A/V Interleave" );
		std::string s;
		for ( DWORD i = 0; i < il.nPattern; ) {
			DWORD n = 1;
			while ( i + n < il.nPattern && il.aPattern[i + n] == il.aPattern[i] )
				++n;
			if ( !s.empty() )
				s += ' ';
			s += (char)il.aPattern[i];
			if ( n > 1 )
				s += "x" + ToString( n );
			i += n;
		}
		OSNodeCreateValue( htiil, "Chunk pattern of the first " + ToString( il.nPattern ) + " chunks (V video, A audio, o other): " + s );
		if ( bAudio && il.nVideoChunks > 0 )
			OSNodeCreateValue( htiil, "Max. interleave distance (stream time between neighbouring audio and video chunks): " + AVIMsText( il.dMaxDist ) + (il.dMaxDist > 0.0 ? " at chunk #" + ToString( il.nMaxDistChunk ) : std::string()) );
	}
	if ( il.nRecLists > 0 ) {
		if ( Settings.nVerbosity >= 2 )
			OSNodeCreateValue( htiil, "'rec ' lists: " + ToString( il.nRecLists ) + " (" + ToString( il.nRecEmpty ) + " empty), chunks inside: " + ToString( il.nInRec ) + ", outside: " + ToString( il.nOutsideRec + il.nBeforeRec ) );
		if ( il.nOutsideRec + il.nBeforeRec > 0 )
			OSNodeCreateAlert( htiil, CIOService::EPRIORITY::EP_WARNING, "'rec ' lists are used, but " + ToString( il.nOutsideRec + il.nBeforeRec ) + " chunk(s) are outside of a 'rec ' list!" );
		ReportProblems( htiil, il.plRec, CIOService::EPRIORITY::EP_ERROR, "'rec ' list errors" );
	}
	if ( il.nPrimaryVideo < 0 || il.nVideoChunks == 0 )
		return;
	const AVISTREAMHEADER& shv = m_pAVIDesc->m_vpAVIStreamHeader[(size_t)il.nPrimaryVideo]->m_AVIStrhChunk;
	const double dFrame = AVIStreamTime( shv, 1.0 ) - AVIStreamTime( shv, 0.0 );
	for ( WORD i = 0; i < m_pAVIDesc->GetStreamCount(); ++i ) {
		const AVIStreamHeader* pash = m_pAVIDesc->m_vpAVIStreamHeader[i];
		const AVIStreamHeader::Analysis& a = pash->m_Analysis;
		if ( pash->m_AVIStrhChunk.fccType != FCC('auds') || a.nIlChunks == 0 )
			continue;
		const std::string sStream = "Audio stream #" + ToString( i );
		if ( a.nIlChunks > 1 && il.nVideoChunks > 1 && a.nIlVideoAtFirst == a.nIlVideoAtLast ) {
			const char* sWhere = (a.nIlVideoAtFirst == 0 ? "before the first video chunk" : (a.nIlVideoAtFirst >= il.nVideoChunks ? "behind the last video chunk" : "in one block between two video chunks"));
			OSNodeCreateAlert( htiil, CIOService::EPRIORITY::EP_WARNING, sStream + " is not interleaved: all " + ToString( a.nIlChunks ) + " chunks are stored " + sWhere + ", players have to seek between audio and video all the time!" );
			continue;
		}
		if ( Settings.nVerbosity >= 2 ) {
			std::string s = sStream + ": preload ";
			if ( a.nIlVideoAtFirst > 0 )
				s += "none, the first audio chunk follows " + ToString( a.nIlVideoAtFirst ) + " video chunk(s)";
			else {
				s += AVIMsText( a.dIlPreload );
				if ( dFrame > 0.0 ) {
					std::stringstream f;
					f << std::fixed << std::setprecision( 1 ) << a.dIlPreload / dFrame;
					s += " (" + f.str() + " video frames)";
				}
			}
			s += ", 'strh' InitialFrames " + ToString( pash->m_AVIStrhChunk.dwInitialFrames ) + ", 'avih' InitialFrames " + ToString( m_pAVIDesc->m_AVIMainHeader.dwInitialFrames );
			const int htia = OSNodeCreateValue( htiil, s );
			OSNodeCreateValue( htia, "Chunks: " + ToString( a.nIlChunks ) + ", longest chunk " + AVIMsText( a.dIlMaxChunkDur ) + ", max. gap between two audio chunks " + ToString( a.nIlMaxGap ) + " bytes" + (a.nIlMaxGap > 0 ? " (before chunk #" + ToString( a.nIlMaxGapChunk ) + ")" : std::string()) );
			if ( a.bIlDrift )
				OSNodeCreateValue( htia, "Drift (audio delivered minus video time at the video chunks): start " + AVIMsText( a.dIlDriftStart ) + ", max. change " + AVIMsText( a.dIlDriftMaxRel ) + " at chunk #" + ToString( a.nIlDriftMaxChunk ) + ", change at the end " + AVIMsText( a.dIlDriftEnd ) );
		}
		if ( a.bIlDrift ) { // tolerance: the drift varies by up to one audio chunk between two audio chunks
			if ( AVIAbs( a.dIlDriftMaxRel ) > 500.0 + a.dIlMaxChunkDurIl )
				OSNodeCreateAlert( htiil, CIOService::EPRIORITY::EP_WARNING, sStream + " drifts against the video by " + AVIMsText( a.dIlDriftMaxRel ) + " at chunk #" + ToString( a.nIlDriftMaxChunk ) + " (more than 500 ms plus the longest interleaved audio chunk), check the interleave and the stream rates!" );
			if ( AVIAbs( a.dIlDriftEnd ) > 100.0 + a.dIlMaxChunkDurIl )
				OSNodeCreateAlert( htiil, CIOService::EPRIORITY::EP_WARNING, sStream + " ends with a drift of " + AVIMsText( a.dIlDriftEnd ) + " against its start (more than 100 ms plus the longest interleaved audio chunk)!" );
		}
	}
}

// Codec specific 'strf' extra data of video streams (Huffyuv, FFV1, Ut Video, MagicYUV, VC-1); false if not decoded here
bool CAVIParser::RIFFDumpAvi_VideoExtraData( int hti, const my::BITMAPINFOHEADER* bh, DWORD nSize ) const
{
	static constexpr const char* asHfyuPredictor[3] = { "left", "gradient", "median" };
	const BYTE* p = reinterpret_cast<const BYTE*>( bh ) + sizeof( my::BITMAPINFOHEADER );
	const DWORD n = nSize - (DWORD)sizeof( my::BITMAPINFOHEADER );
	const FOURCC fcc = (FOURCC)bh->biCompression;
	int htitmp;

	if ( (fcc == FCC('HFYU') || fcc == FCC('FFVH')) && n >= 4 ) { // FFmpeg huffyuvdec.c
		const DWORD nVersion = ((bh->biBitCount & 7) != 0 && bh->biBitCount != 12) ? 1u : (p[3] == 0 ? 2u : 3u);
		htitmp = OSNodeCreateValue( hti, "40 ExtraData Huffyuv: Version " + ToString( nVersion ) + " (" + ToString( n ) + " bytes)" );
		const DWORD nPredictor = p[0] & 63u;
		OSNodeCreateValue( htitmp, "Method 0x" + AVIHex( p[0], 2 ) + ": Predictor " + ToString( nPredictor ) + " (" + (nPredictor < 3 ? asHfyuPredictor[nPredictor] : "unknown") + "), Decorrelate " + ((p[0] & 64) ? "yes" : "no") );
		if ( nVersion == 3 )
			OSNodeCreateValue( htitmp, "Bits per sample " + ToString( (DWORD)(p[1] >> 4) + 1 ) + ", Chroma shift h/v " + ToString( (DWORD)(p[1] & 3) ) + "/" + ToString( (DWORD)((p[1] >> 2) & 3) ) + ", YUV " + ((p[2] & 1) ? "yes" : "no") + ", Alpha " + ((p[2] & 4) ? "yes" : "no") );
		else
			OSNodeCreateValue( htitmp, "Bitstream BPP " + ToString( (DWORD)p[1] ) + (p[1] == 0 ? " (from biBitCount)" : "") );
		const DWORD nInterlace = (p[2] & 0x30u) >> 4;
		OSNodeCreateValue( htitmp, "Interlace " + ToString( nInterlace ) + (nInterlace == 1 ? " (interlaced)" : (nInterlace == 2 ? " (progressive)" : " (from the height)")) + ", Context model " + ((p[2] & 0x40) ? "yes" : "no") + ", Huffman tables " + ToString( n - 4 ) + " bytes" );
		return true;
	}
	if ( fcc == FCC('FFV1') && n > 0 ) { // FFmpeg ffv1dec.c read_extra_header(), version 2+ only
		static constexpr const char* asCoder[3] = { "Golomb-Rice", "range coder, default table", "range coder, custom table" };
		AVIRangeDecoder rc( p, n );
		BYTE state[32];
		memset( state, 128, sizeof( state ) );
		int nVersion = 0, nMicro = 0, nAc = 0, nColorspace = 0, nBits = 0, nHShift = 0, nVShift = 0, nHSlices = 0, nVSlices = 0;
		bool bOk = rc.Symbol( state, false, nVersion );
		htitmp = OSNodeCreateValue( hti, "40 ExtraData FFV1 global header (" + ToString( n ) + " bytes): Version " + ToString( nVersion ) );
		if ( !bOk || nVersion < 2 || nVersion > 4 ) {
			OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_WARNING, "Unexpected FFV1 version in the extra data (a global header exists for version 2 and higher)!" );
			return true;
		}
		if ( nVersion > 2 ) {
			if ( rc.m_pEnd - rc.m_p >= 4 )
				rc.m_pEnd -= 4; // CRC
			bOk = rc.Symbol( state, false, nMicro );
		}
		bOk = bOk && rc.Symbol( state, false, nAc );
		for ( int i = 1; i < 256 && bOk && nAc == 2; ++i ) { // custom state transition table
			int nDummy = 0;
			bOk = rc.Symbol( state, true, nDummy );
		}
		bOk = bOk && rc.Symbol( state, false, nColorspace ) && rc.Symbol( state, false, nBits );
		const int nChromaPlanes = (bOk ? rc.Rac( state[0] ) : 0);
		bOk = bOk && rc.Symbol( state, false, nHShift ) && rc.Symbol( state, false, nVShift );
		const int nTransparency = (bOk ? rc.Rac( state[0] ) : 0);
		bOk = bOk && rc.Symbol( state, false, nHSlices ) && rc.Symbol( state, false, nVSlices );
		if ( !bOk || rc.m_bOverread ) {
			OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_WARNING, "FFV1 global header truncated or invalid!" );
			return true;
		}
		OSNodeCreateValue( htitmp, "Version " + ToString( nVersion ) + (nVersion > 2 ? "." + ToString( nMicro ) : std::string()) + ", Coder " + ToString( nAc ) + " (" + (nAc >= 0 && nAc < 3 ? asCoder[nAc] : "unknown") + ")" );
		OSNodeCreateValue( htitmp, "Colorspace " + ToString( nColorspace ) + (nColorspace == 0 ? " (YCbCr)" : (nColorspace == 1 ? " (RGB)" : " (unknown)")) + ", Bits per sample " + ToString( nBits ) + ", Chroma planes " + (nChromaPlanes ? "yes" : "no") + ", Chroma shift h/v " + ToString( nHShift ) + "/" + ToString( nVShift ) + ", Transparency " + (nTransparency ? "yes" : "no") );
		OSNodeCreateValue( htitmp, "Slices " + ToString( nHSlices + 1 ) + "x" + ToString( nVSlices + 1 ) + " (error correction/intra flags behind the quantization tables not decoded)" );
		return true;
	}
	if ( (HIFCC(fcc) == HIFCC(FCC('UL##')) || HIFCC(fcc) == HIFCC(FCC('UQ##')) || HIFCC(fcc) == HIFCC(FCC('UM##'))) && AVIVideoCodecName( fcc ) != nullptr ) { // FFmpeg utvideodec.c
		const std::string sOrig = (n >= 8 ? "0x" + AVIHex( AVIGetBE32( p + 4 ), 8 ) : std::string());
		if ( n >= 16 ) {
			const DWORD nFlags = AVIGetLE32( p + 12 );
			htitmp = OSNodeCreateValue( hti, "40 ExtraData Ut Video: Encoder version " + ToString( (DWORD)p[3] ) + "." + ToString( (DWORD)p[2] ) + "." + ToString( (DWORD)p[1] ) + "." + ToString( (DWORD)p[0] ) + ", Original format " + sOrig + " (" + AVIBytesToText( p + 4, 4, false ) + ")" );
			OSNodeCreateValue( htitmp, "Frame info size " + ToString( AVIGetLE32( p + 8 ) ) + ", Flags 0x" + AVIHex( nFlags, 8 ) + ": Slices " + ToString( (nFlags >> 24) + 1 ) + ", Compression " + ((nFlags & 1) ? "Huffman" : "none") + ", Interlaced " + ((nFlags & 0x800) ? "yes" : "no") );
			if ( AVIGetLE32( p + 8 ) != 4 )
				OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_WARNING, "Unexpected frame info size, 4 expected!" );
		} else if ( n >= 8 ) // Ut Video Pro
			OSNodeCreateValue( hti, "40 ExtraData Ut Video Pro: Encoder version " + ToString( (DWORD)p[3] ) + "." + ToString( (DWORD)p[2] ) + "." + ToString( (DWORD)p[1] ) + "." + ToString( (DWORD)p[0] ) + ", Original format " + sOrig + " (" + AVIBytesToText( p + 4, 4, false ) + ")" );
		else
			OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_WARNING, "Ut Video extra data too short (" + ToString( n ) + " bytes, 16 or 8 expected)!" );
		return true;
	}
	if ( HIFCC(fcc) == HIFCC(FCC('M8##')) && AVIVideoCodecName( fcc ) != nullptr ) { // layout as written by FFmpeg magicyuvenc.c
		if ( n >= 10 && memcmp( p, "MAGY", 4 ) == 0 ) {
			static constexpr const char* asFormat[] = { "GBRP", "GBRAP", "YUV444P", "YUV422P", "YUV420P", "YUVA444P", "GRAY8" }; // 0x65..0x6b
			htitmp = OSNodeCreateValue( hti, "40 ExtraData MagicYUV: Header size " + ToString( AVIGetLE32( p + 4 ) ) + ", Version " + ToString( (DWORD)p[8] ) + ", Format 0x" + AVIHex( p[9], 2 ) + " (" + (p[9] >= 0x65 && p[9] <= 0x6b ? asFormat[p[9] - 0x65] : "other") + ")" );
			if ( n >= 24 )
				OSNodeCreateValue( htitmp, "Size " + ToString( AVIGetLE32( p + 16 ) ) + "x" + ToString( AVIGetLE32( p + 20 ) ) + " (layout of FFmpeg's encoder, other encoders may differ)" );
		} else
			OSNodeCreateValue( hti, "40 ExtraData MagicYUV: " + ToString( n ) + " bytes without 'MAGY' header" );
		return true;
	}
	const codec::EVideo eVideo = codec::VideoFromVfwFourCC( fcc );
	if ( eVideo != codec::EVideo::Unknown && eVideo != codec::EVideo::Mpeg4 && !codec::IsH26x( eVideo ) && n > 0 ) { // shared codec module (MPEG-4: AnalyzeVideoChunk)
		std::unique_ptr<codec::CVideoStream> st = codec::CreateVideoStream( eVideo );
		codec::CCodecOutput out;
		st->Config( std::span<const BYTE>( p, n ), &out );
		EmitCodecOutput( OSNodeCreateValue( hti, "40 ExtraData " + std::string( codec::VideoName( eVideo ) ) + " (" + ToString( n ) + " bytes)" ), out );
		return true;
	}
	return false;
}

// Codec specific extra data of audio streams (WMA, Vorbis, FLAC)
void CAVIParser::RIFFDumpAvi_AudioExtraData( int hti, const WAVEFORMATEX* wf, DWORD nSize ) const
{
	if ( nSize <= sizeof( WAVEFORMATEX ) || wf->cbSize == 0 )
		return;
	const BYTE* p = reinterpret_cast<const BYTE*>( wf ) + sizeof( WAVEFORMATEX );
	const DWORD n = std::min<DWORD>( wf->cbSize, nSize - (DWORD)sizeof( WAVEFORMATEX ) );
	int htitmp;
	switch ( wf->wFormatTag ) {
	case 0x0160: case 0x0161: case 0x0162: case 0x0163: { // WMA: codec module (CodecAudio.h)
		codec::CCodecOutput out;
		codec::DecodeWaveFormatExtra( wf->wFormatTag, std::span<const BYTE>( p, n ), out );
		htitmp = OSNodeCreateValue( hti, "18 ExtraData " + std::string( wf->wFormatTag == 0x0160 ? "WMA 1" : (wf->wFormatTag == 0x0161 ? "WMA 2" : (wf->wFormatTag == 0x0162 ? "WMA Pro" : "WMA Lossless")) ) );
		EmitCodecOutput( htitmp, out );
		break; }	case 0x674F: case 0x6750: case 0x6751: case 0x676F: case 0x6770: case 0x6771: { // Vorbis
		const BYTE* pId = nullptr;
		DWORD nId = 0;
		std::string sLacing;
		if ( n >= 3 && p[0] == 2 ) { // Xiph lacing of the 3 header packets
			DWORD i = 1, nLen1 = 0, nLen2 = 0;
			while ( i < n && p[i] == 255 ) {
				nLen1 += 255;
				++i;
			}
			if ( i < n )
				nLen1 += p[i++];
			while ( i < n && p[i] == 255 ) {
				nLen2 += 255;
				++i;
			}
			if ( i < n )
				nLen2 += p[i++];
			if ( i <= n && nLen1 <= n - i && nLen2 <= n - i - nLen1 ) {
				pId = p + i;
				nId = nLen1;
				sLacing = ", Xiph lacing: identification " + ToString( nLen1 ) + ", comment " + ToString( nLen2 ) + ", setup " + ToString( n - i - nLen1 - nLen2 ) + " bytes";
			}
		}
		if ( pId == nullptr ) { // identification header without lacing
			for ( DWORD i = 0; i + 7 <= n && i < 256; ++i ) {
				if ( p[i] == 1 && memcmp( p + i + 1, "vorbis", 6 ) == 0 ) {
					pId = p + i;
					nId = n - i;
					break;
				}
			}
		}
		if ( pId == nullptr || nId < 30 || pId[0] != 1 || memcmp( pId + 1, "vorbis", 6 ) != 0 ) {
			OSNodeCreateValue( hti, "18 ExtraData Vorbis: no identification header found (" + ToString( n ) + " bytes)" );
			break;
		}
		htitmp = OSNodeCreateValue( hti, "18 ExtraData Vorbis identification header" + sLacing );
		codec::CCodecOutput out;
		codec::AudioInfo inf;
		codec::DecodeVorbisIdent( std::span<const BYTE>( pId, nId ), out, &inf );
		EmitCodecOutput( htitmp, out );
		if ( inf.nChannels != wf->nChannels || inf.nSampleRate != wf->nSamplesPerSec )
			OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_WARNING, "Vorbis identification header differs from the WAVEFORMATEX (" + ToString( (DWORD)wf->nChannels ) + " channels, " + ToString( wf->nSamplesPerSec ) + " Hz)!" );		
		break; }
	case 0xF1AC: { // FLAC: STREAMINFO, optionally behind "fLaC" and the metadata block header
		const BYTE* q = p;
		DWORD m = n;
		if ( m >= 8 && memcmp( q, "fLaC", 4 ) == 0 ) {
			q += 8;
			m -= 8;
		}
		if ( m < 34 ) {
			OSNodeCreateValue( hti, "18 ExtraData FLAC: " + ToString( n ) + " bytes, no STREAMINFO" );
			break;
		}
		htitmp = OSNodeCreateValue( hti, "18 ExtraData FLAC STREAMINFO" );
		codec::CCodecOutput out;
		codec::AudioInfo inf;
		codec::DecodeFlacStreamInfo( std::span<const BYTE>( q, m ), out, &inf );
		EmitCodecOutput( htitmp, out );
		if ( inf.nSampleRate != wf->nSamplesPerSec || inf.nChannels != wf->nChannels )
			OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_WARNING, "FLAC STREAMINFO differs from the WAVEFORMATEX (" + ToString( (DWORD)wf->nChannels ) + " channels, " + ToString( wf->nSamplesPerSec ) + " Hz)!" );		
		break; }
	}
}

/*static*/ std::string CAVIParser::GetAudioFormatName( DWORD nTag )
{
	return GetAudioFormat( nTag ); // shared table (CodecNames.h)
}
/*static*/ bool CAVIParser::Probe( BYTE buffer[12] )
{
	FOURCC* fcc = reinterpret_cast<FOURCC*>( buffer ); 
	return ((fcc[0] == FCC('RIFF') || fcc[0] == FCC('RIFX')) && fcc[2] == FCC('AVI '));
}

bool CAVIParser::ParseMP4Frame( int /*hti*/, DWORD nChunkSize ) const
{
	return ReadSeekFwdDump( nChunkSize );
}


#if 0
bool CAVIParser::GetFramesFromIndex()
{
	Settings.bWriteUseIndex = false;
	AVIStreamHeader* pash = m_pAVIDesc->m_vpAVIStreamHeader[0];
	if ( !pash )
		return false;
	const AVIMetaIndex* mi = pash->m_pAVIMetaIndex;
	if ( !mi || mi->bIndexType != AVIMetaIndex::AVI_INDEX_OF_INDEXES 
		|| mi->wLongsPerEntry != sizeof( mi->SuperIndex.aIndex[0] ) / sizeof( DWORD )
		|| mi->bIndexSubType != AVIMetaIndex::AVI_INDEX_SUB_DEFAULT )
		return false;
	QWORD nFilePos = GetReadPos();
	QWORD nOffset = 0; DWORD nFrames = 0;
	for ( DWORD i = 0; i + 1 < mi->nEntriesInUse; ++i ) {
		if ( nFrames + mi->SuperIndex.aIndex[i+1].dwDuration > Settings.nFrameStart ) { //  && nFrames < Settings.nFrameEnd
			nOffset = mi->SuperIndex.aIndex[i].qwOffset;
			SetReadPos( nOffset );
			FOURCC fcc; DWORD nSize;
			if ( !ReadTypeSize( fcc, nSize, 0 ) )
				goto e;
			AVIMetaIndex* pmi = (AVIMetaIndex*)new BYTE[std::max<DWORD>( nSize, 24 )]();
			if ( !ReadBytes( pmi, nSize, 0 ) ) {
				delete[] (BYTE*)pmi;
				goto e;
			}
			ClampMetaIndex( pmi, nSize );
			if ( pmi->wLongsPerEntry != sizeof( pmi->StandardIndex.aIndex[0] ) / sizeof( DWORD ) || pmi->bIndexType != AVIMetaIndex::AVI_INDEX_OF_CHUNKS ) { // 2
				delete[] (BYTE*)pmi;
				goto e;
			}
			for ( DWORD j = 0; j < pmi->nEntriesInUse; ++j ) {
				if ( nFrames++ > Settings.nFrameStart ) {
					m_pAVIDesc->m_vpFrameEntries.push_back( new AVIFrameEntry( 1/*nSegment*/, pmi->dwChunkId, 0, pmi->StandardIndex.aIndex[j].dwSize, pmi->StandardIndex.qwBaseOffset + pmi->StandardIndex.aIndex[j].dwOffset ) );
					m_pAVIDesc->m_vpAVIStreamHeader[0]->mFOURCCCounter[pmi->dwChunkId].frames++; // ...
				}
			}
			delete[] (BYTE*)pmi;
		} else
			nFrames += mi->SuperIndex.aIndex[i+1].dwDuration;
	}

	// TODO wenn kein indx, dannn idx1 durchsuchen und wenn der auch nicht, dann wenigstens nach dem letzten Cut-Frame aufhören
	
	Settings.nFrameStart = 0;
	Settings.nFrameEnd = (DWORD)-1;
	Settings.bWriteUseIndex	= true;
	SetReadPos( nFilePos );
	return true;


e:	SetReadPos( nFilePos );
	return false;
}
#endif