#pragma once

// =========================================================================================================================
// Sequential file writer with write-behind: the caller fills large buffers, a worker thread writes them with synchronous
// WriteFile calls while the caller reads the next data. Small writes are collected in the current buffer, payloads can be
// read directly into it (Fill), so there is no allocation or copy per chunk.
//
// Why a thread and not overlapped I/O: NTFS executes writes that extend a file synchronously even on an overlapped
// handle (unless the valid data length was moved with SetFileValidData, which needs a privilege), so overlapped writes
// at the end of a growing file never run in the background. A worker thread overlaps the writing in any case.
//
// Unbuffered mode (FILE_FLAG_NO_BUFFERING) bypasses the file cache: the buffers are page aligned, the last buffer is
// written padded to the sector size and the file is cut to its real size in Close().
// Patches (data at earlier positions) are collected and applied in Close() after all data is on disk.
// Every write error (also from the worker thread) is kept and returned by Close().
// =========================================================================================================================

#include "Helper.h"
#include <atomic>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

class CFileWriter
{
public:
	struct Options {
		DWORD nBufferSize = 4 * 1024 * 1024; // multiple of 64 KiB
		unsigned nBuffers = 4;
		bool bUnbuffered = false;
		QWORD nPreallocate = 0;               // allocation hint (FileAllocationInfo), 0 = none
	};
	explicit CFileWriter( const Options& options );
	CFileWriter( const CFileWriter& ) = delete;
	CFileWriter& operator=( const CFileWriter& ) = delete;
	~CFileWriter();

	bool Create( const std::string& sFilename, bool bOverwrite );
	bool Write( const void* p, size_t n );
	bool WriteZero( size_t n );
	// appends n bytes that fill() writes directly into the buffers, in pieces: fill( pDest, nPiece ) -> false aborts
	bool Fill( QWORD n, const std::function<bool( BYTE*, size_t )>& fill );
	bool Patch( QWORD nPos, const void* p, size_t n ); // applied in Close()
	bool Close();  // flush, wait, apply the patches, set the file size; false on any error
	void Abort();  // stop, close and delete the file
	QWORD Pos() const { return m_nPos; }
	bool IsOpen() const { return m_bOpen; }
	const std::string& ErrorText() const { return m_sError; }
	double WaitSeconds() const { return m_dWait; } // time the caller waited for a free buffer (writer slower than the reader)

private:
	struct Buffer { BYTE* p = nullptr; DWORD nFill = 0; bool bQueued = false; };
	bool Fail( const std::string& s );
	bool Submit();          // queue the current buffer, take the next free one
	void WorkerProc();
	bool WriteRaw( const BYTE* p, DWORD n );
	bool Finish();          // submit the rest, stop the worker

	Options m_opt;
	std::vector<Buffer> m_vBuf;
	unsigned m_nCur = 0;    // buffer being filled
	QWORD m_nPos = 0;       // logical file size
	bool m_bOpen = false;
	std::string m_sFilename, m_sError;
	double m_dWait = 0.0;
	void* m_hFile = nullptr;
	DWORD m_nSector = 4096;
	struct PatchEntry { QWORD nPos; std::vector<BYTE> v; };
	std::vector<PatchEntry> m_vPatches;

	std::thread m_thread;
	std::mutex m_mutex;
	std::condition_variable m_cvWork, m_cvFree;
	std::vector<unsigned> m_vQueue; // buffers to write, in order
	bool m_bStop = false, m_bWorkerError = false;
	std::atomic<bool> m_bAbort = false;
	std::string m_sWorkerError;
};
