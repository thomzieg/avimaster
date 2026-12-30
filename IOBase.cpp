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
	if ( win::SetFilePointerEx( m_fh, *((win::LARGE_INTEGER*)&n), nullptr, FILE_CURRENT ) != 0 )	{
		if ( bCount )
			m_nTotalBytes += n;
		return true;
	}
	return Error( false );
}
QWORD io::GetPos() const 
{ 
	if ( m_pMemory )
		return m_nMemoryPos;
	win::LARGE_INTEGER li;
	li.QuadPart = 0;
	if ( win::SetFilePointerEx( m_fh, li, &li, FILE_CURRENT ) != 0 )
		return (QWORD)li.QuadPart;
	Error( false );
	return 0;
}
bool    io::SetPos( QWORD n ) const { if ( m_pMemory ) return SetMemoryPos( n ); return Error( win::SetFilePointerEx( m_fh, *((win::LARGE_INTEGER*)&n), nullptr, FILE_BEGIN ) != 0 ); }
bool    io::SetPosStart() const
{ win::LARGE_INTEGER n; n.QuadPart = 0; return Error( win::SetFilePointerEx( m_fh, n, nullptr, FILE_BEGIN ) != 0 ); } // SetFilePointerEx returns BOOL
bool    io::SetPosEnd() const
{ win::LARGE_INTEGER n; n.QuadPart = (long long)m_nTotalBytes; return Error( win::SetFilePointerEx( m_fh, n, nullptr, FILE_BEGIN ) != 0 ); }
// bool    io::SetPosEnd() { win::LARGE_INTEGER n; n.QuadPart = 0; return Error( win::SetFilePointerEx( m_fh, n, nullptr, FILE_END ) != INVALID_SET_FILE_POINTER ); }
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
DWORD r;
	if ( win::ReadFile( m_fh, p, n, reinterpret_cast<win::LPDWORD>( &r ), nullptr ) != 0 && n == r ) {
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

#ifdef _DEBUG
//	win::HANDLE	fh = win::CreateFile( sFilename.c_str(), GENERIC_READ, FILE_SHARE_READ, 0, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, 0 );
//	win::LockFile( fh, 0, 0, -1, -1 );
//	m_fh = win::CreateFileW( Utf8ToWide( sFilename ).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, 0, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN | FILE_FLAG_BACKUP_SEMANTICS, 0 );
#endif

#if 0
// Enable the backup privilege 
	win::HANDLE htok = 0; 
	if ( win::OpenProcessToken( win::GetCurrentProcess(), TOKEN_QUERY | TOKEN_ADJUST_PRIVILEGES, &htok ) ) {
		win::TOKEN_PRIVILEGES tpOld; 
		VERIFY( EnablePrivilege( htok, SE_BACKUP_NAME, &tpOld ) ); 
		VERIFY( EnablePrivilege( htok, SE_RESTORE_NAME, &tpOld ) ); 
		VERIFY( EnablePrivilege( htok, SE_TCB_NAME, &tpOld ) ); 
		Error( false );
	} else ASSERT( false );

#if 0 // schliessen nicht vergessen

	RestorePrivilege( htok, tpOld ); 
	CloseHandle( htok ); 

#endif....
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
bool    io::SetPosStart() { return Error( fseeko64( m_fh, 0, SEEK_SET ) == 0 ); }
bool    io::SetPosEnd() { return Error( fseeko64( m_fh, 0, SEEK_END ) == 0 ); }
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
	return Error( false ); 
}
bool ior::Open( const std::string& sFilename ) 
{ 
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
#if 0 // defined(_WIN32) || defined(_WIN64)
bool EnablePrivilege( win::HANDLE htok, const char* pszPriv, win::TOKEN_PRIVILEGES* tpOld ) 
{ 
	win::TOKEN_PRIVILEGES tp; 
	tp.PrivilegeCount = 1; 
	tp.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED; 
	if ( !win::LookupPrivilegeValue( 0, pszPriv, &tp.Privileges[0].Luid ) ) 
		return false;

	// htok must have been opened with the following permissions: 
	// TOKEN_QUERY (to get the old priv setting) 
	// TOKEN_ADJUST_PRIVILEGES (to adjust the priv) 
	win::DWORD cbOld = (tpOld ? sizeof( win::TOKEN_PRIVILEGES ) : 0); 
	if ( !win::AdjustTokenPrivileges( htok, FALSE, &tp, cbOld, tpOld, &cbOld ) ) 
		return false;

	// Note that AdjustTokenPrivileges may succeed, and yet 
	// some privileges weren't actually adjusted. 
	// You've got to check GetLastError() to be sure! 
	return ( ERROR_NOT_ALL_ASSIGNED != win::GetLastError() ); 
} 

// Corresponding restoration helper function 
bool RestorePrivilege( win::HANDLE htok, const win::TOKEN_PRIVILEGES& tpOld ) 
{ 
	return (win::AdjustTokenPrivileges( htok, FALSE, const_cast<win::TOKEN_PRIVILEGES*>( &tpOld ), 0, 0, 0 ) != 0);
}
#endif
