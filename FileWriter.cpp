#include "FileWriter.h"
#include "IOBase.h"
#include <chrono>
#include <cstring>

// see FileWriter.h

#if defined(_WIN32) || defined(_WIN64)

static std::string LastErrorText( const char* sWhat )
{
	const win::DWORD e = win::GetLastError();
	char buf[256] = {};
	win::FormatMessageA( FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, e, 0, buf, sizeof( buf ), nullptr );
	std::string s = std::string( sWhat ) + ": " + buf;
	while ( !s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' ') )
		s.pop_back();
	return s + " (" + ToString( (QWORD)e ) + ")";
}

CFileWriter::CFileWriter( const Options& options ) : m_opt( options )
{
	if ( m_opt.nBuffers < 2 )
		m_opt.nBuffers = 2;
	m_opt.nBufferSize = std::max<DWORD>( 64 * 1024, m_opt.nBufferSize & ~(DWORD)0xFFFF );
}

CFileWriter::~CFileWriter()
{
	if ( m_bOpen )
		Abort();
}

bool CFileWriter::Fail( const std::string& s )
{
	if ( m_sError.empty() )
		m_sError = s;
	return false;
}

bool CFileWriter::Create( const std::string& sFilename, bool bOverwrite )
{
	m_sFilename = sFilename;
	m_sError.clear();
	m_nPos = 0;
	m_dWait = 0.0;
	m_vPatches.clear();
	const win::DWORD nFlags = FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN | (m_opt.bUnbuffered ? FILE_FLAG_NO_BUFFERING : 0);
	win::HANDLE h = win::CreateFileW( Utf8ToWide( sFilename ).c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, bOverwrite ? CREATE_ALWAYS : CREATE_NEW, nFlags, nullptr );
	if ( h == reinterpret_cast<win::HANDLE>( (intptr_t)-1 ) )
		return Fail( LastErrorText( "Create" ) );
	m_hFile = h;
	m_bOpen = true;
	if ( m_opt.bUnbuffered ) {
		win::FILE_STORAGE_INFO si = {};
		if ( win::GetFileInformationByHandleEx( h, win::FileStorageInfo, &si, sizeof( si ) ) && si.PhysicalBytesPerSectorForPerformance >= 512 )
			m_nSector = std::max<win::DWORD>( 4096, si.PhysicalBytesPerSectorForPerformance );
	}
	if ( m_opt.nPreallocate ) { // reduces fragmentation; the allocation beyond the end of file is released on close
		win::FILE_ALLOCATION_INFO ai = {};
		ai.AllocationSize.QuadPart = (long long)m_opt.nPreallocate;
		win::SetFileInformationByHandle( h, win::FileAllocationInfo, &ai, sizeof( ai ) ); // only a hint, errors are not fatal
	}
	m_vBuf.assign( m_opt.nBuffers, Buffer() );
	for ( Buffer& b : m_vBuf ) {
		b.p = (BYTE*)win::VirtualAlloc( nullptr, m_opt.nBufferSize, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE ); // page aligned for FILE_FLAG_NO_BUFFERING
		if ( !b.p ) {
			Abort();
			return Fail( "Out of memory for the write buffers" );
		}
	}
	m_nCur = 0;
	m_vQueue.clear();
	m_bStop = false;
	m_bWorkerError = false;
	m_bAbort = false;
	m_sWorkerError.clear();
	m_thread = std::thread( &CFileWriter::WorkerProc, this );
	return true;
}

bool CFileWriter::WriteRaw( const BYTE* p, DWORD n )
{
	win::DWORD w = 0;
	if ( !win::WriteFile( (win::HANDLE)m_hFile, p, n, &w, nullptr ) ) {
		std::lock_guard<std::mutex> lock( m_mutex );
		m_sWorkerError = LastErrorText( "Write" );
		return false;
	}
	if ( w != n ) {
		std::lock_guard<std::mutex> lock( m_mutex );
		m_sWorkerError = "Write: only " + ToString( (QWORD)w ) + " of " + ToString( (QWORD)n ) + " bytes written (disk full?)";
		return false;
	}
	return true;
}

void CFileWriter::WorkerProc()
{
	for ( ;; ) {
		unsigned i;
		{
			std::unique_lock<std::mutex> lock( m_mutex );
			m_cvWork.wait( lock, [this] { return !m_vQueue.empty() || m_bStop; } );
			if ( m_vQueue.empty() )
				return; // stop and nothing left
			i = m_vQueue.front();
		}
		Buffer& b = m_vBuf[i];
		bool bOk = !m_bWorkerError;
		if ( bOk && !m_bAbort ) { // after an error or Abort() the queued buffers are only released
			DWORD n = b.nFill;
			if ( m_opt.bUnbuffered && (n % m_nSector) != 0 ) { // only the last buffer: pad to the sector size, cut in Close()
				const DWORD nPadded = (n + m_nSector - 1) / m_nSector * m_nSector;
				memset( b.p + n, 0, nPadded - n );
				n = nPadded;
			}
			bOk = WriteRaw( b.p, n );
		}
		{
			std::lock_guard<std::mutex> lock( m_mutex );
			if ( !bOk )
				m_bWorkerError = true;
			m_vQueue.erase( m_vQueue.begin() );
			b.bQueued = false;
			b.nFill = 0;
		}
		m_cvFree.notify_all();
	}
}

bool CFileWriter::Submit()
{
	{
		std::lock_guard<std::mutex> lock( m_mutex );
		if ( m_bWorkerError )
			return Fail( m_sWorkerError );
		m_vBuf[m_nCur].bQueued = true;
		m_vQueue.push_back( m_nCur );
	}
	m_cvWork.notify_one();
	m_nCur = (m_nCur + 1) % (unsigned)m_vBuf.size();
	std::unique_lock<std::mutex> lock( m_mutex );
	if ( m_vBuf[m_nCur].bQueued ) {
		const auto t0 = std::chrono::steady_clock::now();
		m_cvFree.wait( lock, [this] { return !m_vBuf[m_nCur].bQueued; } );
		m_dWait += std::chrono::duration<double>( std::chrono::steady_clock::now() - t0 ).count();
	}
	if ( m_bWorkerError )
		return Fail( m_sWorkerError );
	return true;
}

bool CFileWriter::Fill( QWORD n, const std::function<bool( BYTE*, size_t )>& fill )
{
	if ( !m_bOpen )
		return false;
	while ( n > 0 ) {
		Buffer& b = m_vBuf[m_nCur];
		const DWORD nPiece = (DWORD)std::min<QWORD>( n, m_opt.nBufferSize - b.nFill );
		if ( !fill( b.p + b.nFill, nPiece ) )
			return Fail( "Reading the source failed" );
		b.nFill += nPiece;
		m_nPos += nPiece;
		n -= nPiece;
		if ( b.nFill == m_opt.nBufferSize && !Submit() )
			return false;
	}
	return true;
}

bool CFileWriter::Write( const void* p, size_t n )
{
	const BYTE* s = (const BYTE*)p;
	return Fill( n, [&s]( BYTE* d, size_t k ) { memcpy( d, s, k ); s += k; return true; } );
}

bool CFileWriter::WriteZero( size_t n )
{
	return Fill( n, []( BYTE* d, size_t k ) { memset( d, 0, k ); return true; } );
}

bool CFileWriter::Patch( QWORD nPos, const void* p, size_t n )
{
	if ( nPos + n > m_nPos )
		return Fail( "Patch beyond the end of the data" );
	m_vPatches.push_back( { nPos, std::vector<BYTE>( (const BYTE*)p, (const BYTE*)p + n ) } );
	return true;
}

bool CFileWriter::Finish()
{
	bool bOk = m_sError.empty();
	if ( bOk && m_vBuf[m_nCur].nFill > 0 ) {
		std::lock_guard<std::mutex> lock( m_mutex );
		m_vBuf[m_nCur].bQueued = true;
		m_vQueue.push_back( m_nCur );
	}
	{
		std::lock_guard<std::mutex> lock( m_mutex );
		m_bStop = true;
		if ( !bOk )
			m_bAbort = true; // don't write the rest
	}
	m_cvWork.notify_one();
	if ( m_thread.joinable() )
		m_thread.join();
	if ( m_bWorkerError )
		bOk = Fail( m_sWorkerError );
	for ( Buffer& b : m_vBuf ) {
		if ( b.p )
			win::VirtualFree( b.p, 0, MEM_RELEASE );
		b.p = nullptr;
	}
	return bOk;
}

bool CFileWriter::Close()
{
	if ( !m_bOpen )
		return false;
	bool bOk = Finish();
	win::CloseHandle( (win::HANDLE)m_hFile );
	m_hFile = nullptr;
	m_bOpen = false;
	if ( !bOk ) {
		win::DeleteFileW( Utf8ToWide( m_sFilename ).c_str() );
		return false;
	}
	if ( !m_vPatches.empty() || m_opt.bUnbuffered ) { // second, cached handle: patches at any position and the real file size
		win::HANDLE h = win::CreateFileW( Utf8ToWide( m_sFilename ).c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr );
		if ( h == reinterpret_cast<win::HANDLE>( (intptr_t)-1 ) )
			return Fail( LastErrorText( "Reopen" ) );
		for ( const PatchEntry& pe : m_vPatches ) {
			win::LARGE_INTEGER li;
			li.QuadPart = (long long)pe.nPos;
			win::DWORD w = 0;
			if ( !win::SetFilePointerEx( h, li, nullptr, FILE_BEGIN ) || !win::WriteFile( h, pe.v.data(), (win::DWORD)pe.v.size(), &w, nullptr ) || w != pe.v.size() ) {
				bOk = Fail( LastErrorText( "Patch" ) );
				break;
			}
		}
		if ( bOk && m_opt.bUnbuffered ) {
			win::FILE_END_OF_FILE_INFO ei = {};
			ei.EndOfFile.QuadPart = (long long)m_nPos;
			if ( !win::SetFileInformationByHandle( h, win::FileEndOfFileInfo, &ei, sizeof( ei ) ) )
				bOk = Fail( LastErrorText( "Set file size" ) );
		}
		win::CloseHandle( h );
	}
	return bOk;
}

void CFileWriter::Abort()
{
	if ( !m_bOpen )
		return;
	Fail( "Aborted" );
	Finish();
	win::CloseHandle( (win::HANDLE)m_hFile );
	m_hFile = nullptr;
	m_bOpen = false;
	win::DeleteFileW( Utf8ToWide( m_sFilename ).c_str() );
}

#endif
