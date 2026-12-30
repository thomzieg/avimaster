#pragma once

#include "Helper.h"

#pragma warning(push, 3)
#include <string>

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
#endif
#pragma warning(pop)

bool MakeSplitFilename( const std::string& sFilename, WORD nPart, std::string& sSplitFilename );
#if defined(_WIN32) || defined(_WIN64)
__declspec(noreturn) 
#endif
void Usage( std::ostream& o, bool bAll );
#if 0 // defined(_WIN32) || defined(_WIN64)
bool EnablePrivilege( win::HANDLE htok, const char* pszPriv, win::TOKEN_PRIVILEGES* tpOld );
#endif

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
public:
	io() { m_nTotalBytes = 0; m_fh = nullptr; m_bOpen = false; }
	~io() { if ( m_bOpen ) Close(); }
	bool  Close();
	bool  Seek( long long nOff, bool bCount = true );
	bool  SetPos( QWORD nPos ) const;
	bool  SetPosStart() const;
	bool  SetPosEnd() const;
	QWORD GetPos() const;
	QWORD GetTotalBytes() const { return m_nTotalBytes; }
	QWORD GetFileSize() const;
//	win::SYSTEMTIME GetFileDate() const; // Beim findfirst wird eine FileTime zurückgeliefert...
	//time_t GetFileDate() const;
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

public:
	ior() : io() { nFileSize = 0; }
	bool Open( const std::string& sFilename );
	bool Read( void *p, DWORD& n, bool bCount = true );
	bool ReadN( void *p, DWORD n, bool bCount = true ) { DWORD m = n; return Read( p, m, bCount ) && m == n; }
	QWORD GetFileSize() const { if ( m_pMemory ) return m_nMemorySize; if ( nFileSize == 0 ) nFileSize = io::GetFileSize(); return nFileSize; }
};


