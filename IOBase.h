#pragma once

#include "Helper.h"

#pragma warning(push, 3)
#include <string>
#include <vector>

#if defined(_WIN32) || defined(_WIN64)
#ifdef _CONSOLE
namespace win {
#include <windows.h>
}
#else
#include "stdafx.h"
#define win
#endif
#include <io.h>
#else // Linux
#include <stdio.h>
#include <sys/stat.h>
#include <time.h>
#endif
#pragma warning(pop)

#if defined(_WIN32) || defined(_WIN64)
__declspec(noreturn) 
#endif
void Usage( std::ostream& o, bool bAll );

class io {
protected:
#if defined(_WIN32) || defined(_WIN64)
	typedef win::HANDLE HANDLE;
	typedef win::HANDLE FHANDLE;
#else // Linux 
	typedef FILE* FHANDLE;
#endif

	FHANDLE m_fh;
	QWORD m_nTotalBytes;
	std::string  m_sFileName;
	bool    m_bOpen;
	const BYTE* m_pMemory = nullptr; // != nullptr: read from this memory block instead of the file
	QWORD m_nMemorySize = 0, m_nSavedTotalBytes = 0;
	mutable QWORD m_nMemoryPos = 0;
#if defined(_WIN32) || defined(_WIN64)
	mutable QWORD m_nFilePos = 0; // logical read position, the position of the handle is only set by ior::ReadAt()
#endif
public:
	io() { m_nTotalBytes = 0; m_fh = nullptr; m_bOpen = false; }
	~io() { if ( m_bOpen ) Close(); }
	bool  Close();
	bool  Seek( long long nOff, bool bCount = true );
	bool  SetPos( QWORD nPos ) const;
	QWORD GetPos() const;
	QWORD GetTotalBytes() const { return m_nTotalBytes; }
	QWORD GetFileSize() const;
	std::string GetFileDate() const; // last modification, local time, empty if unknown
	const std::string& GetFileName() const { return m_sFileName; }
	void  AddTotalBytes( QWORD nOffset ) { m_nTotalBytes += nOffset; }
	bool IsOpen() const { return m_bOpen; }
	// embedded compressed data: read from memory until ReadFromFile(), the file position is not changed (can not be nested)
	void ReadFromMemory( const BYTE* p, QWORD n ) { ASSERT( !m_pMemory ); m_pMemory = p; m_nMemorySize = n; m_nMemoryPos = 0; m_nSavedTotalBytes = m_nTotalBytes; m_nTotalBytes = 0; }
	void ReadFromFile() { ASSERT( m_pMemory ); m_pMemory = nullptr; m_nTotalBytes = m_nSavedTotalBytes; }
protected:
	bool SetMemoryPos( QWORD n ) const { if ( n > m_nMemorySize ) return false; m_nMemoryPos = n; return true; }
#if defined(_WIN32) || defined(_WIN64)
	static bool Error( bool b );
#else // Linux 
	bool Error( bool b ) const { if ( b ) return true; perror( "AVIMaster" ); return false; };
#endif
};

class ior : public io {
protected:
	mutable QWORD nFileSize;
#if defined(_WIN32) || defined(_WIN64)
	// Read buffer: many parsers read a few bytes and skip the rest, over a network every such read costs a round trip.
	// Sequential access doubles the size of the blocks, a jump sets it back to the minimum.
	static constexpr DWORD READ_BUFFER_MIN = 16 * 1024, READ_BUFFER_MAX = 1024 * 1024;
	std::vector<BYTE> m_vBuffer;
	QWORD m_nBufferPos = 0;
	DWORD m_nBufferLen = 0, m_nBufferNext = READ_BUFFER_MIN;
	bool ReadAt( QWORD nPos, void* p, DWORD n, DWORD& nRead ) const;
#endif

public:
	ior() : io() { nFileSize = 0; }
	bool Open( const std::string& sFilename );
	bool Read( void *p, DWORD& n, bool bCount = true );
	bool ReadN( void *p, DWORD n, bool bCount = true ) { DWORD m = n; return Read( p, m, bCount ) && m == n; }
	QWORD GetFileSize() const { if ( m_pMemory ) return m_nMemorySize; if ( nFileSize == 0 ) nFileSize = io::GetFileSize(); return nFileSize; }
};


