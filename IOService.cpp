#include "Helper.h"
#include "IOService.h"
#if defined(LINUX32) || defined(LINUX64)
#include <unistd.h>
#define _isatty isatty
#define _fileno fileno
#endif

// indentation of a node level: two blanks per level
static std::ostream& Indent( int hti )
{
	return std::cout << std::setw( hti * 2 ) << "";
}

int CIOService::OSNodeCreateValue( int htiparent, std::string_view s )
{
	Indent( htiparent ) << s << '\n';
	return htiparent + 1;
}

int CIOService::OSNodeCreateValue( int htiparent, std::string_view s, bool bBold ) const
{
	if ( Settings.nVerbosity >= 3 || bBold ) {
		Indent( htiparent ) << (bBold ? "+ " : "- ") << s << '\n';
	}
	return htiparent + 1;
}

int CIOService::OSNodeAppendSize( int htiparent, QWORD nSize ) const
{
	if ( Settings.nVerbosity == 0 ) 
		return htiparent;
	if ( Settings.nVerbosity >= 2 ) {
		Indent( htiparent ) << "-> Chunk Size: " << nSize << '\n';
	}
	return htiparent + 1;
}

int CIOService::OSNodeAppendImportant( int htiparent )
{
	return htiparent;
}

int CIOService::OSNodeCreateAlert( int htiparent, CIOService::EPRIORITY ePriority, std::string_view sText )
{
	std::string_view sPrefix;
	switch ( ePriority ) {
		case CIOService::EPRIORITY::EP_NONE:
			break;
		case CIOService::EPRIORITY::EP_INFO:
			sPrefix = "Info: ";
			break;
		case CIOService::EPRIORITY::EP_WARNING:
			sPrefix = "Warning: ";
			break;
		case CIOService::EPRIORITY::EP_ERROR:
			sPrefix = "Error: ";
			break;
		case CIOService::EPRIORITY::EP_FATAL:
			sPrefix = "Fatal: ";
			break;
		default:
			ASSERT( false );
			sText = {};
			break;
	}
	Indent( htiparent ) << "*** " << sPrefix << sText << '\n';
	return htiparent + 1;
}

int CIOService::OSNodeCreate( int htiparent, QWORD nPos, std::string_view sText, std::string_view sToken1, QWORD nSize, std::string_view sToken2 ) const
{
	if ( Settings.nVerbosity == 0 ) 
		return htiparent;

	std::ostringstream s;
	if ( Settings.nVerbosity > 2 ) {
		if ( !sToken2.empty() ) 
			s << sToken1 << " (S:" << nSize << ", P:" << nPos << ") " << sToken2; // s.Format( "'%s' (S:%u, P:%I64d) '%s'", FCCToString( fcc1 ), nSize, nPos, FCCToString( fcc2 ) );
		else if ( nSize != (QWORD)-1 )
			s << sToken1 << " (S:" << nSize << ", P:" << nPos << ")"; // s.Format( "'%s' (S:%u, P:%I64d)", FCCToString( fcc1 ), nSize, nPos );
		else if ( !sToken1.empty() || sText.empty() )
			s << sToken1; // s.Format( "'%s'", FCCToString( fcc1 ) );
	} else {
		if ( !sToken2.empty() ) 
			s << sToken1 << " (" << nSize << ") " << sToken2; // s.Format( "'%s' (%u) '%s'", FCCToString( fcc1 ), nSize, FCCToString( fcc2 ) );
		else if ( nSize != (QWORD)-1 )
			s << sToken1 << " (" << nSize << ")"; // s.Format( "'%s' (%u)", FCCToString( fcc1 ), nSize );
		else if ( !sToken1.empty() || sText.empty() )
			s << sToken1; // s.Format( "'%s'", FCCToString( fcc1 ) );
	}

	if ( !sText.empty() ) {
		if ( s.tellp() > 0 )
			s << ": ";
		s << sText;
	}
//	s << std::ends;

	Indent( htiparent ) << s.str() << '\n';
	return htiparent + 1;
}

int CIOService::OSNodeCreate( int htiparent, std::string_view sText )
{
	Indent( htiparent ) << sText << '\n';
	return htiparent + 1;
}

int CIOService::OSNodeFileNew( int htiparent, std::string_view sText )
{
	Indent( htiparent ) << sText << '\n';
	return htiparent + 1;
}

int CIOService::OSNodeFileEnd( int htiparent, std::string_view sText ) // Summary Text
{
	Indent( htiparent ) << sText << '\n';
	return htiparent + 1;
}


void CIOService::OSStatsInit( QWORD /*nSize*/ ) const 
{
	m_nStatCount = 0;
}
void CIOService::OSStatsSet( QWORD /*nPos*/ ) const 
{
	if ( ((m_nStatCount++ == 0 && !_isatty( _fileno( stdout ) )) || m_nStatCount % 1000 == 0) && _isatty(_fileno( stderr ) ) )
		std::cerr << "."; 
}
void CIOService::OSStatsSet( EPARSERSTATE /*eParserState*/ )
{
//	if ( ((m_nStatCount++ == 0 && !_isatty( _fileno( stdout ) )) || m_nStatCount % 1000 == 0) && _isatty( _fileno( stderr ) ) )
//		std::cerr << "."; 
}

// -------------------------------------------------------------------------------------------------------------------------

/*[Post(MustCheck=Yes)]*/
bool CIOService::ReadBytes( /*[Pre(Access=SA_Write, WritableBytesParam="n")]*/ void* p, DWORD n, int hti, bool bCount )  
{ 
	if ( !ior.Read( p, n, bCount ) ) {
		OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_FATAL, "File ends prematurely!" );
		if ( n > 0 && hti )
			DumpBytes( p, n, hti );
		return false;
	}
	return true;
}

/*[Post(MustCheck=Yes)]*/
bool CIOService::ReadMax( /*[Pre(Access=SA_Write, WritableBytesParam="nActual")]*/ void* p, DWORD nActual, DWORD nMax, int hti ) 
{ 
	const DWORD n = std::min<DWORD>( nActual, nMax );
	if ( ReadBytes( p, n, hti ) ) { 
		if ( nActual > nMax )
			return ReadSeekFwdDump( nActual - nMax, hti );
		return true; 
	} 
	return false; 
}

// -------------------------------------------------------------------------------------------------------------------------

bool CIOService::ReadSeekFwdDump( QWORD n, int hti ) // only forward
{	
	const QWORD nPos = GetReadPos();

	if ( nPos + n > GetReadFileSize() ) {
		n = GetReadFileSize() - GetReadPos();
		OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "File ends prematurely!" );
	}

	if ( !hti || Settings.nVerbosity == 0 ) {
		if ( !ReadSeek( (long long)n ) ) { // now reposition and set counter
			OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_FATAL, "File ends prematurely!" );
			return false;
		}
		return true;
	}

	WORD nCount = (WORD)std::min<DWORD>( Settings.nDumpJunkCount, (n == 0 ? Settings.nDumpJunkCount : (DWORD)(n&0xFFFF)) );

	if ( Settings.nVerbosity > 3 ) {
		const WORD o = static_cast<WORD>( std::min<QWORD>( GetReadTotalBytes(), 10 ) );
		ReadSeek( -o, false ); // Seek back
		nCount += o;
//		nCount += static_cast<WORD>( std::min<QWORD>( GetReadTotalBytes() - nPos, 10 ) ); // TODO weiss nicht, was das sollte?
	}

	nCount = (WORD)std::min<QWORD>( nCount, GetReadFileSize() - GetReadPos() );

	BYTE* p = new BYTE[nCount];
	ReadDumpBytes( p, nCount, hti, false ); // a short read only shortens the dump, the position is restored below
	delete[] p;

	ior.SetPos( nPos ); // return to old pos
	if ( !ReadSeek( (long long)n ) ) { // now reposition and set counter
		OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_FATAL, "File ends prematurely!" );
		return false;
	}
	return true;
}
bool CIOService::ReadSeekFwdDumpChecksum(QWORD n, QWORD& nChecksum, int hti) // only forward
{
	const QWORD nPos = GetReadPos();

	if (nPos + n > GetReadFileSize()) {
		n = GetReadFileSize() - GetReadPos();
		OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_ERROR, "File ends prematurely!");
	}

	// checksum over all n bytes, read in blocks; only the first block is dumped
	QWORD nRemaining = std::min<QWORD>(n, GetReadFileSize() - GetReadPos());
	constexpr DWORD nBlockSize = 0x10000;
	// fast mode: only the first, middle and last block of a large chunk and its size
	const bool bPartial = Settings.nFastmodeCount > 0 && nRemaining > 3 * nBlockSize;
	const QWORD aSkip[2] = { bPartial ? (nRemaining - 3 * nBlockSize) / 2 : 0, bPartial ? (nRemaining - 3 * nBlockSize + 1) / 2 : 0 };
	int nBlock = 0;
	if (bPartial) {
		nChecksum += nRemaining << 24;
		nRemaining = 3 * nBlockSize;
	}
	BYTE* p = new BYTE[nBlockSize];
	bool bFirst = true;
	while (nRemaining > 0) {
		const DWORD nCount = (DWORD)std::min<QWORD>(nRemaining, nBlockSize);
		if (bFirst && Settings.nVerbosity > 3) {
			if (!ReadDumpBytes(p, nCount, hti, false))
				break;
		}
		else
		{
			if (!ReadBytes(p, nCount, hti, false))
				break;
		}
		for (DWORD i = 0; i < nCount; i++)
			nChecksum += p[i];
		nRemaining -= nCount;
		bFirst = false;
		if (bPartial && nBlock < 2 && !SetReadPos(GetReadPos() + aSkip[nBlock++]))
			break;
	}
	delete[] p;

	ior.SetPos(nPos); // return to old pos
	if (!ReadSeek((long long)n)) { // now reposition and set counter
		OSNodeCreateAlert(hti, CIOService::EPRIORITY::EP_FATAL, "File ends prematurely!");
		return false;
	}
	return true;
}

bool CIOService::ReadDumpBytes( /*[Pre(ValidBytesParam="n")]*/ BYTE* p, DWORD n, int hti, bool bCount ) 
{
	if ( GetReadPos() + n > GetReadFileSize() ) {
		n = (DWORD)(GetReadFileSize() - GetReadPos());
		OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_FATAL, "File ends prematurely!" );
		if ( n == 0 )
			return false;
	}

	if ( !ReadBytes( p, n, hti, bCount ) )
		return false;

	return DumpBytes( p, n, hti );
}

bool CIOService::ReadDumpErrorContext( DWORD n, int hti )
{
	// dumps up to n bytes around the current read position (half before, half after), the read position is restored
	const QWORD pos = GetReadPos();
	const QWORD nFileSize = GetReadFileSize();
	if ( pos > nFileSize )
		return false;
	DWORD m = n / 2;
	if ( m > pos )
		m = (DWORD)pos;
	if ( pos - m + n > nFileSize )
		n = (DWORD)(nFileSize - (pos - m));
	if ( n == 0 )
		return false;
	hti = OSNodeCreate( hti, pos, "Error Context Dump", "", n );
	if ( !SetReadPos( pos - m ) )
		return false;
	std::vector<BYTE> v( n );
	const bool bRead = ReadBytes( v.data(), n, hti, false );
	if ( bRead ) {
		DumpBytes( v.data(), m, hti );
		DumpBytes( v.data() + m, n - m, hti );
	}
	return SetReadPos( pos ) && bRead;
}

bool CIOService::DumpBytes( /*[Pre(ValidBytesParam="n")]*/ const void* p, DWORD n, int hti ) const 
{
std::stringstream s1;
int j = 0;

	for ( DWORD i = 0; i < n; ++i ) {
		const BYTE c = static_cast<const BYTE*>( p )[i];
		if ( c && __iscsym( c ) )
			++j;
		s1 << (c && (__iscsym( c ) || ispunct( c )) ? (char)c : '.');
	}
//	s1 << std::ends;
	if ( j > 2 || n <= 4 )
		OSNodeCreateValue( hti, "\"" + s1.str() + "\"" );
	if ( Settings.nVerbosity > 3 || n <= 4 )
		OSNodeCreateValue( hti, "\"" + HexBytes( static_cast<const BYTE*>( p ), n ) + "\"" );
	return true;
}

// -------------------------------------------------------------------------------------------------------------------------

Settings::Settings()
{
	nVerbosity = 2;
	eForce = Settings::EFORCE::EM_FORCENONE;
	nFastmodeCount = 0;
	nTraceMoviEntries = 15;
	nTraceIdx1Entries = 15;
	nTraceIndxEntries = 15;
	bCheckIndex = true;
	nDumpJunkCount = 160 / 3; // private, 2 Lines
	fSetVideoFPS = 0.0;
	bForceChunkSize = false;
	bIgnoreIndexOrder = false;
	bTight = true;
	bOverwrite = false;
	bWriteCached = false;
	bWriteOdml = true;
	bWriteIdx1 = true;
	bWriteAlign = false;
	nWriteRiffMB = 1024;
	bWriteMoovEnd = false;
	nWriteInterleave = 5;
}

