#include "IOBase.h"

#if (defined(_WIN32) || defined(_WIN64)) && defined(_DEBUG)
#ifdef _CONSOLE
//#define new _NEW_CRT
#else
#define new DEBUG_NEW
#endif
#endif

#if defined(_WIN32) || defined(_WIN64)
bool io::Seek( long long n, bool bCount ) 
{ 
	if ( m_pMemory ) {
		if ( !SetMemoryPos( m_nMemoryPos + (QWORD)n ) )
			return false;
		if ( bCount )
			m_nTotalBytes += n;
		return true;
	}
	const QWORD nPos = m_nFilePos + (QWORD)n;
	if ( (nPos >> 63) == 0 ) { // positions behind the end of the file are allowed
		m_nFilePos = nPos;
		if ( bCount )
			m_nTotalBytes += n;
		return true;
	}
	win::SetLastError( ERROR_NEGATIVE_SEEK );
	return Error( false );
}
QWORD io::GetPos() const { return m_pMemory ? m_nMemoryPos : m_nFilePos; }
bool    io::SetPos( QWORD n ) const
{
	if ( m_pMemory )
		return SetMemoryPos( n );
	if ( (n >> 63) == 0 ) {
		m_nFilePos = n;
		return true;
	}
	win::SetLastError( ERROR_NEGATIVE_SEEK );
	return Error( false );
}
 QWORD io::GetFileSize() const { win::LARGE_INTEGER l; if ( win::GetFileSizeEx( m_fh, &l ) != 0 ) return (QWORD)l.QuadPart; Error( false ); return 0; }; 
std::string io::GetFileDate() const
{
	win::FILETIME ft;
	win::SYSTEMTIME stUTC, st;
	if ( !win::GetFileTime( m_fh, nullptr, nullptr, &ft ) || !win::FileTimeToSystemTime( &ft, &stUTC ) || !win::SystemTimeToTzSpecificLocalTime( nullptr, &stUTC, &st ) )
		return "";
	char s[32];
	snprintf( s, sizeof( s ), "%04d-%02d-%02d %02d:%02d:%02d", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond );
	return s;
}

bool io::Close() 
{ 	
	ASSERT( m_bOpen ); 
//	ASSERT( GetFileSize() == GetTotalBytes() );
	m_bOpen = false; 
	return Error( win::CloseHandle( m_fh ) != 0 ); 
}


bool io::Error( bool b )
{ 
	if ( b ) return true; 
	wchar_t* lpMsgBuf = nullptr;
	if (!win::FormatMessageW( FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
		nullptr, win::GetLastError(), MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT), // Default language
		reinterpret_cast<wchar_t*>( &lpMsgBuf ), 0, nullptr ))
	{
	// Handle the error.
	return false;
	}
	const std::string sMsg = WideToUtf8( lpMsgBuf );
	std::cout << sMsg;
	ASSERT( std::cout.good() );
	if ( !_isatty( _fileno( stderr ) ) ) std::cerr << '\n' << sMsg;
	win::LocalFree( lpMsgBuf );
	return false;  
}


bool ior::ReadAt( QWORD nPos, void* p, DWORD n, DWORD& nRead ) const
{
	win::LARGE_INTEGER li;
	li.QuadPart = (long long)nPos;
	win::DWORD r = 0;
	const bool bOk = win::SetFilePointerEx( m_fh, li, nullptr, FILE_BEGIN ) != 0 && win::ReadFile( m_fh, p, n, &r, nullptr ) != 0;
	nRead = r;
	return bOk;
}

bool ior::Read( /*[Pre(Access=Write, WritableBytesParam="n")]*/ void *p, DWORD& n, bool bCount ) 
{
	if ( m_pMemory ) {
		if ( n > m_nMemorySize - m_nMemoryPos ) {
			n = 0;
			return false;
		}
		memcpy( p, m_pMemory + m_nMemoryPos, n );
		m_nMemoryPos += n;
		if ( bCount )
			m_nTotalBytes += n;
		return true;
	}
	DWORD r = 0; // bytes copied to p
	bool bOk = true;
	BYTE* q = static_cast<BYTE*>( p );
	while ( bOk && r < n ) {
		const QWORD nPos = m_nFilePos + r;
		if ( nPos >= m_nBufferPos && nPos - m_nBufferPos < m_nBufferLen ) {
			const DWORD o = (DWORD)(nPos - m_nBufferPos), k = std::min<DWORD>( n - r, m_nBufferLen - o );
			memcpy( q + r, m_vBuffer.data() + o, k );
			r += k;
			continue;
		}
		const QWORD nBufferEnd = m_nBufferPos + m_nBufferLen;
		const bool bSequential = nPos >= nBufferEnd && nPos - nBufferEnd <= READ_BUFFER_MAX / 4;
		m_nBufferNext = bSequential ? std::min<DWORD>( m_nBufferNext * 2, READ_BUFFER_MAX ) : READ_BUFFER_MIN;
		DWORD nRead = 0;
		if ( n - r >= m_nBufferNext ) { // large: directly, the empty buffer behind it keeps the access sequential
			bOk = ReadAt( nPos, q + r, n - r, nRead );
			r += nRead;
			m_nBufferPos = nPos + nRead;
			m_nBufferLen = 0;
			break;
		}
		if ( m_vBuffer.size() < m_nBufferNext )
			m_vBuffer.resize( m_nBufferNext );
		m_nBufferLen = 0;
		bOk = ReadAt( nPos, m_vBuffer.data(), m_nBufferNext, nRead );
		m_nBufferPos = nPos;
		m_nBufferLen = bOk ? nRead : 0;
		if ( !bOk ) { // the error may be behind the requested bytes
			bOk = ReadAt( nPos, q + r, n - r, nRead );
			r += nRead;
			break;
		}
		if ( nRead == 0 )
			break;
	}
	m_nFilePos += r;
	if ( bOk && n == r ) {
		if ( bCount ) 
			m_nTotalBytes += n;
		return true;
	}
	n = r;
	if ( n == 0 ) return false; // Suppress error for EOF
	return Error( false ); 
}

bool ior::Open( const std::string& sFilename ) 
{ 
	ASSERT( !m_bOpen );	
	nFileSize = 0;
	m_nTotalBytes = 0;
	m_nFilePos = m_nBufferPos = 0;
	m_nBufferLen = 0;
	m_nBufferNext = READ_BUFFER_MIN;

#ifdef _DEBUG
//	win::HANDLE	fh = win::CreateFile( sFilename.c_str(), GENERIC_READ, FILE_SHARE_READ, 0, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, 0 );
//	win::LockFile( fh, 0, 0, -1, -1 );
//	m_fh = win::CreateFileW( Utf8ToWide( sFilename ).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, 0, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN | FILE_FLAG_BACKUP_SEMANTICS, 0 );
#endif

	m_fh = win::CreateFileW( Utf8ToWide( sFilename ).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
//	m_fh = win::CreateFileW( Utf8ToWide( sFilename ).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, 0, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN | FILE_FLAG_BACKUP_SEMANTICS, 0 );
//	m_fh = win::CreateFileW( Utf8ToWide( sFilename ).c_str(), GENERIC_READ, FILE_SHARE_READ, 0, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, 0 );
	if ( m_fh != INVALID_HANDLE_VALUE ) {
		m_nTotalBytes = 0; 
		m_sFileName = sFilename;
		m_bOpen = true;
		return true; 
	}
	return Error( false ); 
}

#else // Linux
bool io::Seek( __int64 n, bool bCount ) 
{ 
	if ( m_pMemory ) {
		if ( !SetMemoryPos( m_nMemoryPos + (QWORD)n ) )
			return false;
		if ( bCount )
			m_nTotalBytes += n;
		return true;
	}
	if ( fseeko64( m_fh, n, SEEK_CUR ) >= 0 ) {
		if ( bCount )
			m_nTotalBytes += n;
		return true;
	}
	return Error( false ); 
}
QWORD io::GetPos() const { if ( m_pMemory ) return m_nMemoryPos; return ftello64( m_fh ); }
bool    io::SetPos( QWORD n ) const { if ( m_pMemory ) return SetMemoryPos( n ); return Error( fseeko64( m_fh, n, SEEK_SET ) == 0 ); }
bool    io::Close() { m_bOpen = false; return Error( fclose( m_fh ) == 0 ); }
QWORD io::GetFileSize() const { fpos64_t p; fgetpos64( m_fh, &p ); fseeko64( m_fh, 0, SEEK_END ); __int64 s = ftello64( m_fh ); fsetpos64( m_fh, &p ); return s; } // TODO error handling
std::string io::GetFileDate() const
{
	struct stat st;
	struct tm t;
	char s[32];
	if ( fstat( fileno( m_fh ), &st ) != 0 || !localtime_r( &st.st_mtime, &t ) || strftime( s, sizeof( s ), "%Y-%m-%d %H:%M:%S", &t ) == 0 )
		return "";
	return s;
}
bool    ior::Read( void *p, DWORD& n, bool bCount ) 
{ 
	if ( m_pMemory ) {
		if ( n > m_nMemorySize - m_nMemoryPos ) {
			n = 0;
			return false;
		}
		memcpy( p, m_pMemory + m_nMemoryPos, n );
		m_nMemoryPos += n;
		if ( bCount )
			m_nTotalBytes += n;
		return true;
	}
	DWORD r;
	if ( (r = (DWORD)fread( p, 1, n, m_fh )) == n ) {
		if ( bCount )
			m_nTotalBytes += n;
		return true;
	}
	n = r;
	if ( n == 0 ) return false; // Suppress error for EOF
	return Error( false ); 
}
bool ior::Open( const std::string& sFilename ) 
{ 
	nFileSize = 0;
	m_fh = fopen64( sFilename.c_str(), "rb" ); 
	if ( m_fh ) {
		m_nTotalBytes = 0; 
		m_sFileName = sFilename;
		m_bOpen = true;
		return true; 
	}
	return Error( false ); 
}
#endif


// Useful helper function for enabling a single privilege 
