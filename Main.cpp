#include "helper.h"
#pragma warning(push, 3)
#include <iostream>
#include <fcntl.h>
#include <algorithm>
#include <bit>
#include <filesystem>
#include <memory>
#include <string>
#include <system_error>
#include <vector>
#pragma warning(pop)

#include "IOBase.h"
#include "Main.h"
#include "IOService.h"
#include "AVIParser.h"
#include "ASFParser.h"
#include "MOVParser.h"
#include "RMFParser.h"
#include "MPGParser.h"
#include "RIFFParser.h"
#include "RIFFSpecParser.h"
#include "MKVParser.h"
#include "FLVParser.h"
#include "OGGParser.h"
#include "FLACParser.h"
#include "ESParser.h"
#include "IVFParser.h"
#include "MXFParser.h"

#if defined(LINUX32) || defined(LINUX64)
#include <unistd.h>
#define _isatty isatty
#define _fileno fileno
#endif

[[noreturn]]
void Usage( std::ostream& o, bool bAll )
{
	o << "\nShows the structure of media files and checks them.\n\n";
#if defined(_WIN32) || defined(_WIN64)
	o << "Usage: AVIMasterCL [options] <file>\n";
	o << "       AVIMasterCL [options] <pattern>     all matching files, including all subdirectories\n";
	o << "       AVIMasterCL [options] <in> <out>    rewrite or repair an AVI, MP4 or MOV file\n\n";
	o << "Pattern: * any characters, ? one character, e.g. D:\\Videos\\*.mp4 or D:\\Videos\\*\n\n";
#else
	o << "Usage: avimaster [options] <file or directory> ...   any number, with all subdirectories\n";
	o << "       avimaster [options] '<pattern>'               all matching files, including all subdirectories\n";
	o << "       avimaster [options] <in> [-o] <out>           rewrite or repair an AVI, MP4 or MOV file\n\n";
	o << "Pattern: * any characters, ? one character\n";
	o << "  videos/*.mp4     without quotes the shell expands it: only the files of this directory\n";
	o << "  'videos/*.mp4'   in quotes: also the files of all subdirectories\n\n";
#endif
	o << "Formats: AVI, MP4/MOV/M4A/3GP, HEIC/AVIF, MKV/WebM, MPEG-1/2 (MPG, VOB, TS, M2TS),\n";
	o << "         MXF, ASF/WMV/WMA, FLV, Ogg/Opus, FLAC, MP3, AAC, AC-3, DTS, TrueHD, WAV/W64/AIFF/CAF/MIDI,\n";
	o << "         RealMedia, IVF, raw H.264/HEVC/VVC/AV1; recognized by content\n\n";
	o << "Options (default):\n";
	o << " -v[#]    Details: 1 structure, 2 important fields, 3 all fields, 4-6 debug (2; -v alone: 1)\n";
	o << " -t####   Number of list entries shown: AVI 'movi', 'indx', 'idx1' and MP4 tables (15)\n";
	if ( bAll ) {
	o << " -tm####  the same only for 'movi', -ti#### for 'indx', -tx#### for 'idx1' and MP4 tables\n";
	}
	o << " -p####   Fast mode: only the first #### entries, packets or frames; MP4: no sample analysis\n";
	o << " -c       AVI: don't check the index ('idx1', 'indx') against the 'movi' entries\n";
	o << " -mi      Force RIFF with Intel byte order, -mx with network byte order (Apple)\n";
	o << " -mt      Force MPEG program or transport stream\n";
	o << " -n       On chunk size errors the size of the subchunk wins over its parent\n";
	o << " -h       Show all options\n\n";
	o << "Writing: <out> gets the same video and audio data with new headers, indexes and sample tables.\n";
#if defined(_WIN32) || defined(_WIN64)
	o << " -o       Overwrite <out> if it exists\n";
#else
	o << "         <out> must not exist yet, otherwise both files are only read.\n";
	o << " -o       Overwrite <out>, directly in front of it: avimaster in.avi -o out.avi\n";
#endif
	if ( bAll ) {
	o << " -fv##    Set the frame rate (AVI, repairing MP4/MOV), e.g. -fv23.976\n";
	o << " -wc      Write through the file cache (unbuffered from 64 MiB on), for network drives\n";
	o << "          or when the output is read again at once\n";
	o << "  AVI:\n";
	o << " -wo      No OpenDML index (only up to one RIFF segment), -wx no 'idx1'\n";
	o << " -ws####  Maximum RIFF segment size in MiB (1024), -wa align 'movi' with JUNK to 2048\n";
	o << " -wn      Ignore an index with out-of-sequence/duplicate frames, keep the order of 'movi'\n";
	o << "  MP4/MOV:\n";
	o << " -wm      'moov' at the end (first), -wi## chunk duration in 1/10 s (5)\n";
	o << " -wr<ref> Repair without 'moov': reference file of the same device and settings\n";
	o << "          (sample description, frame rate)\n";
	}
	o << std::flush;
	exit( 1 );
}

static QWORD DoWork(Settings Settings, const std::string& sIFilename, QWORD& nChecksum);
static bool Recurse(CommandLine::WorkList& worklist, const std::string& sReadFileSpec, const std::string& sDir);
static int AVIMasterMain(const std::vector<std::string>& vArgs);

namespace fs = std::filesystem;
static std::string PathToString(const fs::path& path);
static fs::path PathFromString(const std::string& s);

std::string sProgramTitle = "AVIMaster 2.6.0";

#if defined(_WIN32) || defined(_WIN64)
// Program arguments arrive as UTF-16 and are converted to UTF-8 once, all strings inside are UTF-8.
int __cdecl wmain(int argc, wchar_t* argv[])
{
	std::vector<std::string> vArgs;
	vArgs.reserve((size_t)argc);
	for (int i = 0; i < argc; ++i)
		vArgs.push_back(WideToUtf8(argv[i]));
	return AVIMasterMain(vArgs);
}

// Text output is UTF-8. Redirected to a file or a pipe the bytes are written unchanged (UTF-8 without BOM).
// A console gets UTF-16 by WriteConsoleW instead, so all characters show regardless of the console code page.
class CConsoleStreambuf final : public std::streambuf
{
public:
	explicit CConsoleStreambuf(win::HANDLE h) : m_h(h) { setp(m_aBuffer, m_aBuffer + sizeof(m_aBuffer)); }
	CConsoleStreambuf(const CConsoleStreambuf&) = delete;
	CConsoleStreambuf& operator=(const CConsoleStreambuf&) = delete;
protected:
	int_type overflow(int_type c) override
	{
		if (!Write())
			return traits_type::eof();
		if (!traits_type::eq_int_type(c, traits_type::eof())) {
			*pptr() = traits_type::to_char_type(c);
			pbump(1);
		}
		return traits_type::not_eof(c);
	}
	int sync() override { return Write() ? 0 : -1; }
private:
	// writes the buffer; an incomplete UTF-8 sequence at its end is kept for the next call
	bool Write()
	{
		const size_t n = (size_t)(pptr() - pbase());
		size_t nComplete = n;
		for (size_t k = 1; k <= 3 && k <= n; ++k) {
			const unsigned char c = static_cast<unsigned char>(m_aBuffer[n - k]);
			if ((c & 0xC0) == 0x80)
				continue; // continuation byte
			const size_t nLen = (c >= 0xF0 ? 4 : c >= 0xE0 ? 3 : c >= 0xC0 ? 2 : 1);
			if (nLen > k)
				nComplete = n - k;
			break;
		}
		bool bOk = true;
		if (nComplete > 0) {
			const std::wstring w = Utf8ToWide(std::string_view(m_aBuffer, nComplete)); // invalid sequences become U+FFFD
			for (size_t nPos = 0; nPos < w.size() && bOk; ) {
				win::DWORD nWritten = 0;
				bOk = win::WriteConsoleW(m_h, w.data() + nPos, (win::DWORD)std::min<size_t>(w.size() - nPos, 0x4000), &nWritten, nullptr) != 0 && nWritten > 0;
				nPos += nWritten;
			}
		}
		std::memmove(m_aBuffer, m_aBuffer + nComplete, n - nComplete);
		setp(m_aBuffer, m_aBuffer + sizeof(m_aBuffer));
		pbump((int)(n - nComplete));
		return bOk;
	}
	win::HANDLE m_h;
	char m_aBuffer[4096];
};

// Redirects std::cout/std::cerr to the console as long as it exists, if they are attached to a console
class CConsoleOutput
{
public:
	CConsoleOutput()
	{
		Attach(std::cout, STD_OUTPUT_HANDLE, m_pOut, m_pOldOut);
		Attach(std::cerr, STD_ERROR_HANDLE, m_pErr, m_pOldErr);
	}
	~CConsoleOutput()
	{
		if (m_pOut) {
			std::cout.flush();
			std::cout.rdbuf(m_pOldOut);
		}
		if (m_pErr) {
			std::cerr.flush();
			std::cerr.rdbuf(m_pOldErr);
		}
	}
	CConsoleOutput(const CConsoleOutput&) = delete;
	CConsoleOutput& operator=(const CConsoleOutput&) = delete;
private:
	// a console handle: character device that has a console mode (NUL is a character device too, but no console)
	static bool IsConsole(win::HANDLE h)
	{
		win::DWORD nMode = 0;
		return h != nullptr && win::GetFileType(h) == FILE_TYPE_CHAR && win::GetConsoleMode(h, &nMode) != 0;
	}
	static void Attach(std::ostream& o, win::DWORD nStdHandle, std::unique_ptr<CConsoleStreambuf>& pBuf, std::streambuf*& pOld)
	{
		win::HANDLE h = win::GetStdHandle(nStdHandle);
		if (!IsConsole(h))
			return;
		o.flush();
		pBuf = std::make_unique<CConsoleStreambuf>(h);
		pOld = o.rdbuf(pBuf.get());
	}
	std::unique_ptr<CConsoleStreambuf> m_pOut, m_pErr;
	std::streambuf* m_pOldOut = nullptr;
	std::streambuf* m_pOldErr = nullptr;
};
#else
int main(int argc, char* argv[])
{
	return AVIMasterMain(std::vector<std::string>(argv, argv + argc));
}
#endif

static_assert( std::endian::native == std::endian::little, "the parsers read little-endian structures directly" );

static int AVIMasterMain(const std::vector<std::string>& vArgs)
{
#if defined(_WIN32) || defined(_WIN64)
	_CrtSetDbgFlag( _CRTDBG_ALLOC_MEM_DF | /*_CRTDBG_CHECK_CRT_DF |*/ _CRTDBG_LEAK_CHECK_DF );
	// Debug builds: report failed ASSERTs on stderr (and the debugger) instead of a modal dialog, so batch runs never block
	_CrtSetReportMode( _CRT_ASSERT, _CRTDBG_MODE_FILE | _CRTDBG_MODE_DEBUG );
	_CrtSetReportFile( _CRT_ASSERT, _CRTDBG_FILE_STDERR );
	_CrtSetReportMode( _CRT_ERROR, _CRTDBG_MODE_FILE | _CRTDBG_MODE_DEBUG );
	_CrtSetReportFile( _CRT_ERROR, _CRTDBG_FILE_STDERR );
	win::COORD c;
	c.X = 120;
	c.Y = 9999;
	/*VERIFY(*/ win::SetConsoleScreenBufferSize( win::GetStdHandle( STD_ERROR_HANDLE ), c ) /*)*/; 
//	VERIFY( win::SetConsoleOutputCP( 1252 ) ); / don't forget to set font to "TT Lucida Console"
//	VERIFY( win::SetConsoleCP( 1252 ) ); // I could not find how to switch CP to Unicode...
//	VERIFY( win::SetFileApisToANSI() );
#endif

#ifdef _DEBUG
	const WORD w = 0x0102;
	ASSERT( FlipBytes( &w ) == 0x0201 ); // Flip does work
#endif

#if defined(_WIN32) || defined(_WIN64)
	static CConsoleOutput s_ConsoleOutput; // UTF-16 to a console, UTF-8 to files and pipes; destroyed before the streams
#endif

	if ( _isatty(_fileno(stdout ) ) ) { // banner only once: on the console, or at the start of the redirected output
		std::cerr << sProgramTitle + " (c)2004-2027 by thozie productions, Thomas Ziegler, München" << '\n';
		std::cerr << "Contact and Bug Reports: https://github.com/thomzieg/avimaster" << '\n';
	} else {
		std::cout << '\n' << sProgramTitle + " (c)2004-2027 by thozie productions, Thomas Ziegler, München" << '\n';
		std::cout << "Contact and Bug Reports: https://github.com/thomzieg/avimaster" << '\n';
	}

	if ( vArgs.size() <= 1 ) {
		Usage( std::cout, false );
	}

	Settings Settings;
	CommandLine cl( Settings, vArgs );
	switch ( cl.GetError() ) {
	case CommandLine::CLError::CL_MESSAGE:
			std::cout << cl.GetMessage() << '\n';
			exit( 4 );
		case CommandLine::CLError::CL_USAGE:
			Usage( std::cout, true );
	}

	QWORD nTotalSize = 0; int nCount = 0;
#if defined(_WIN32) || defined(_WIN64)
	double fTotalCounts = 0;
	win::LARGE_INTEGER nFrequency, nCounterStart, nCounterStop;
	win::QueryPerformanceFrequency( &nFrequency );
#endif

	std::unordered_map<QWORD, std::vector<std::string>> dups;

	const CommandLine::WorkList& wl = cl.GetWorkList();
	for ( size_t i = 0; i < wl.size(); i++ ) {

#if defined(_WIN32) || defined(_WIN64)
		win::QueryPerformanceCounter( &nCounterStart );
#endif
		QWORD nChecksum = 0;
		nTotalSize += DoWork( Settings, wl[i], nChecksum);
		++nCount;
		if (nChecksum > 0)
		{
			const auto x = dups.find(nChecksum);
			if(x != dups.end())
				x->second.push_back(wl[i]);
			else {
				std::vector<std::string> v;
				v.push_back(wl[i]);
				dups[nChecksum] = v;
			}
		}

#if defined(_WIN32) || defined(_WIN64)
		win::QueryPerformanceCounter( &nCounterStop );
		fTotalCounts += (double)(nCounterStop.QuadPart - nCounterStart.QuadPart) / (double)nFrequency.QuadPart;
#endif

#if defined(_WIN32) || defined(_WIN64)
		if ( _isatty(_fileno(stdout ) ) ) {
			std::cout << "Next File... [ENTER]\n";
			char cKey;
			std::cin.get( cKey );
		}
#endif
	}

#if defined(_WIN32) || defined(_WIN64)
	fTotalCounts = ((double)((int)(fTotalCounts * 100))) / 100;
	std::cout << '\n' << "Total Files processed: " << nCount << ", Total Size: " << nTotalSize << " (" << nTotalSize / 1024 / 1024 << "MB)" << ", Elapsed Time [s]: " << fTotalCounts << '\n';
#else
	std::cout << '\n' << "Total Files processed: " << nCount << ", Total Size: " << nTotalSize << " (" << nTotalSize / 1024 / 1024 << "MB)" << '\n';
#endif


	for (const auto& v : dups) {
		const auto& f = v.second;
		if (f.size() > 1)
		{
			for (const auto& x : f)
				std::cout << '\n' << "Duplicates: " << x;
			std::cout << '\n';
		}
	}


	if (_isatty(_fileno(stdout))) {
		std::cout << "End... [ENTER]\n";
		char cKey;
		std::cin.get(cKey);
	}
	if ( !std::cout.flush() ) { // disk full, pipe closed: the shown analysis is incomplete
		std::cerr << "Error: The output could not be written completely!" << '\n';
		return 4;
	}
	return 0;
}

CommandLine::CommandLine( Settings& Settings, const std::vector<std::string>& vArgs )
{
	m_eCLError = CLError::CL_OK;
	Parse( Settings, vArgs );
}

void CommandLine::Parse( Settings& Settings, const std::vector<std::string>& vArgs )
{
	[[maybe_unused]] bool bOverwrite = false;
	std::vector<std::string> vFiles; // file arguments
	[[maybe_unused]] size_t nFilesBeforeOverwrite = 0; // number of file arguments in front of the last -o
	const int argc = (int)vArgs.size();
	std::vector<const char*> argv;
	for ( const auto& s : vArgs )
		argv.push_back( s.c_str() );
	for ( int i = 1; i < argc && m_eCLError == CLError::CL_OK; ++i ) {
		if ( argv[i][0] != '-' ) {
			vFiles.push_back( argv[i] );
		} else {
			int j = -1;
			if ( strlen( argv[i] ) > 2 )
				j = atoi( argv[i] + 2 );
			switch( tolower( static_cast<unsigned char>( argv[i][1] ) ) ) {
			case 'v': // -v Verbosity
				Settings.nVerbosity = (strlen( argv[i] ) > 2 ? j : 1);
				break;
			case 'p': // -pnnnn Fastmode
				Settings.nFastmodeCount = (DWORD)j;
				break;
			case 'n': // -n Subchunk Lengh
				Settings.bForceChunkSize = true;
				break;
			case 'm': // -m Force RIFF
				if ( strlen( argv[i] ) != 3 )
					m_eCLError = CLError::CL_USAGE;
				switch ( argv[i][2] ) {
				case 'x':
					Settings.eForce = Settings::EFORCE::EM_FORCERIFFNETWORK;
					break;
				case 'i':
					Settings.eForce = Settings::EFORCE::EM_FORCERIFFINTEL;
					break;
				case 't':
					Settings.eForce = Settings::EFORCE::EM_FORCEMPEG;
					break;
				default:
					m_eCLError = CLError::CL_USAGE;
					break;
				}
				break;
			case 'k': // -k Tight
				Settings.bTight = true;
				break;
			case 'o': // -o Overwrite
				bOverwrite = true;
				Settings.bOverwrite = true;
				nFilesBeforeOverwrite = vFiles.size();
				break;
			case 'h': // -h Extended Help
				m_eCLError = CLError::CL_USAGE;
				break;
			case 'f': // -fvnn.nn Set fps
				if ( strlen( argv[i] ) < 3 )
					m_eCLError = CLError::CL_USAGE;
				switch ( argv[i][2] ) {
				case 'v':
					if ( strlen( argv[i] ) < 3 || !isdigit( static_cast<unsigned char>( argv[i][3] ) ) )
						m_eCLError = CLError::CL_USAGE;
					Settings.fSetVideoFPS = atof( argv[i] + 3 );
					if ( Settings.fSetVideoFPS < 1.0 || Settings.fSetVideoFPS >= 100.0 )
						m_eCLError = CLError::CL_USAGE;
					break;
				default:
					m_eCLError = CLError::CL_USAGE;
					break;
				}
				break;
			case 't': // -txnnnn
				if ( strlen( argv[i] ) < 2 )
					m_eCLError = CLError::CL_USAGE;
				if ( Settings.nVerbosity == 0 )
					Settings.nVerbosity = 1;
				if ( isdigit( static_cast<unsigned char>( argv[i][2] ) ) ) { // -tnnnn
					Settings.nTraceMoviEntries = (DWORD)j;
					Settings.nTraceIdx1Entries = (DWORD)j;
					Settings.nTraceIndxEntries = (DWORD)j;
					break;
				}
				if ( strlen( argv[i] ) < 4 || !isdigit( static_cast<unsigned char>( argv[i][3] ) ) )
					m_eCLError = CLError::CL_USAGE;
				j = atoi( argv[i] + 3 );
				switch ( tolower( static_cast<unsigned char>( argv[i][2] ) ) ) {
				case 'm':
					Settings.nTraceMoviEntries = (DWORD)j;
					break;
				case 'x':
					Settings.nTraceIdx1Entries = (DWORD)j;
					break;
				case 'i':
					Settings.nTraceIndxEntries = (DWORD)j;
					break;
				default:
					m_eCLError = CLError::CL_USAGE;
					break;
				}
				break;
			case 'w': // -wc -wo -wx -wa -wn -ws#### -wm -wi## -wr<ref> writing options
				switch ( tolower( static_cast<unsigned char>( argv[i][2] ) ) ) {
				case 'c': Settings.bWriteCached = true; break;
				case 'o': Settings.bWriteOdml = false; break;
				case 'x': Settings.bWriteIdx1 = false; break;
				case 'a': Settings.bWriteAlign = true; break;
				case 'n': Settings.bIgnoreIndexOrder = true; break;
				case 'm': Settings.bWriteMoovEnd = true; break;
				case 'r':
					if ( !argv[i][3] )
						m_eCLError = CLError::CL_USAGE;
					else
						Settings.sWriteRef = argv[i] + 3;
					break;
				case 'i':
					if ( !isdigit( static_cast<unsigned char>( argv[i][3] ) ) || atoi( argv[i] + 3 ) < 1 || atoi( argv[i] + 3 ) > 600 )
						m_eCLError = CLError::CL_USAGE;
					else
						Settings.nWriteInterleave = (DWORD)atoi( argv[i] + 3 );
					break;
				case 's':
					if ( !isdigit( static_cast<unsigned char>( argv[i][3] ) ) || atoi( argv[i] + 3 ) < 1 || atoi( argv[i] + 3 ) > 2047 )
						m_eCLError = CLError::CL_USAGE;
					else
						Settings.nWriteRiffMB = (DWORD)atoi( argv[i] + 3 );
					break;
				default: m_eCLError = CLError::CL_USAGE; break;
				}
				break;
			case 'c': // -c Check Index
				Settings.bCheckIndex = false;
				break;
			default:
				m_eCLError = CLError::CL_USAGE;
				break;
			}
		}
	}
	if ( m_eCLError == CLError::CL_OK && vFiles.empty() )
		m_eCLError = CLError::CL_USAGE; // no file given
	if ( m_eCLError != CLError::CL_OK )
		return;

	// input file or pattern [output file]: the second file is written (CAVIWriter, CMP4Writer)
#if defined(_WIN32) || defined(_WIN64)
	if ( vFiles.size() > 2 ) {
		m_eCLError = CLError::CL_USAGE;
		return;
	}
	const bool bWrite = vFiles.size() == 2;
#else
	// The shell expands patterns, so the second file may just be the next input file: it is only an output file if it does not
	// exist yet or if -o stands directly in front of it ("in.avi -o out.avi", never the result of a pattern).
	std::error_code ecExists;
	const bool bCanWrite = Settings.nFastmodeCount == 0 && Settings.bCheckIndex;
	const bool bSecondExists = vFiles.size() == 2 && fs::exists( PathFromString( vFiles[1] ), ecExists );
	if ( bOverwrite && vFiles.size() >= 2 && (vFiles.size() > 2 || (bSecondExists && nFilesBeforeOverwrite != 1)) ) {
		m_sMessage = "*** Error: -o needs one input file and must stand directly in front of the output file: avimaster in.avi -o out.avi";
		m_eCLError = CLError::CL_MESSAGE;
		return;
	}
	const bool bWrite = vFiles.size() == 2 && (bOverwrite || (bCanWrite && !bSecondExists));
#endif
	if ( bWrite ) {
		Settings.sWriteFile = vFiles[1];
		vFiles.pop_back();
		if ( vFiles[0].find_first_of( "*?" ) != std::string::npos || Settings.nFastmodeCount > 0 || !Settings.bCheckIndex ) {
			m_eCLError = CLError::CL_USAGE; // writing: one file, complete parsing with index check
			return;
		}
	}

	for ( const auto& sFile : vFiles ) {
		std::error_code ec;
		fs::path pathFull = fs::absolute( PathFromString( sFile ), ec ); // like _fullpath(): GetFullPathNameW()
		if ( ec )
			pathFull = PathFromString( sFile );
#if !defined(_WIN32) && !defined(_WIN64)
		if ( fs::is_directory( pathFull, ec ) ) { // as '*' on Windows: with all subdirectories
			if ( bWrite )
				m_eCLError = CLError::CL_USAGE;
			else
				Recurse( m_vWorkList, "*", PathToString( pathFull ) );
			continue;
		}
		if ( fs::exists( pathFull, ec ) ) { // the name may contain '*' or '?'
			m_vWorkList.push_back( PathToString( pathFull ) );
			continue;
		}
#endif
		const PathParts parts = SplitPath( PathToString( pathFull ) );
		Recurse( m_vWorkList, parts.sName + parts.sExt, parts.sDrive + parts.sDir );
	}
}

#if defined(_WIN32) || defined(_WIN64)
// Windows file names: the OS and std::filesystem use UTF-16, the program UTF-8
static std::string PathToString(const fs::path& path)
{
	return WideToUtf8(path.native());
}
static fs::path PathFromString(const std::string& s)
{
	return fs::path(Utf8ToWide(s));
}
static bool WildcardCharEqual(wchar_t a, wchar_t b)
{
	return towlower(a) == towlower(b); // Windows file names are case-insensitive
}
#else
static std::string PathToString(const fs::path& path)
{
	return path.string();
}
static fs::path PathFromString(const std::string& s)
{
	return fs::path(s);
}
static bool WildcardCharEqual(char a, char b)
{
	return a == b;
}
#endif

// Matches a file name against a pattern with '*' (any sequence) and '?' (any single character).
// Windows compares UTF-16 code units, so '?' stands for one character of the name.
template<typename CharT> static bool MatchWildcard(const CharT* pPattern, const CharT* pName)
{
	const CharT* pStar = nullptr;     // position of the last '*' in pattern
	const CharT* pStarName = nullptr; // position in name where the last '*' started matching
	while (*pName) {
		if (*pPattern == '*') {
			pStar = pPattern++;
			pStarName = pName;
		}
		else if (*pPattern == '?' || (*pPattern && WildcardCharEqual(*pPattern, *pName))) {
			++pPattern;
			++pName;
		}
		else if (pStar) { // let the last '*' swallow one more character
			pPattern = pStar + 1;
			pName = ++pStarName;
		}
		else
			return false;
	}
	while (*pPattern == '*')
		++pPattern;
	return *pPattern == 0;
}

// Without wildcards sReadFileSpec is taken as is. With wildcards all files matching the pattern
// in sDir and (recursively) in its subdirectories are added, files of a directory before its subdirectories.
static bool Recurse(CommandLine::WorkList& worklist, const std::string& sReadFileSpec, const std::string& sDir)
{
	if (sReadFileSpec.find_first_of("*?") == std::string::npos)
	{
		worklist.push_back(sDir + sReadFileSpec);
		return true;
	}
	const fs::path::string_type sPattern = PathFromString(sReadFileSpec).native();
	std::error_code ec;
	std::vector<fs::path> vFiles, vDirs;
	for (fs::directory_iterator it(PathFromString(sDir), fs::directory_options::skip_permission_denied, ec), end; !ec && it != end; it.increment(ec)) {
		std::error_code ec2;
		if (it->is_directory(ec2) && !it->is_symlink(ec2)) // don't follow links/junctions (cycles)
			vDirs.push_back(it->path());
		else if (it->is_regular_file(ec2) && MatchWildcard(sPattern.c_str(), it->path().filename().c_str()))
			vFiles.push_back(it->path());
	}
	const auto lessName = [](const fs::path& a, const fs::path& b) {
#if defined(_WIN32) || defined(_WIN64)
		return _wcsicmp(a.c_str(), b.c_str()) < 0; // Explorer-like order, case-insensitive
#else
		return a.native() < b.native();
#endif
	};
	std::sort(vFiles.begin(), vFiles.end(), lessName);
	std::sort(vDirs.begin(), vDirs.end(), lessName);
	for (const auto& f : vFiles)
		worklist.push_back(PathToString(f));
	for (const auto& d : vDirs)
		Recurse(worklist, sReadFileSpec, PathToString(d));
	return true;
}

static QWORD DoWork( Settings Settings, const std::string& sIFilename, QWORD& nChecksum)
{
	std::cout << '\n';
	ior ior;
	BYTE buffer[12] = {};
	QWORD nFileSize = 0;
	bool bOk = true;

	if ( ior.Open( sIFilename ) ) {
		nFileSize = ior.GetFileSize();
		if ( ior.GetFileSize() >= sizeof( buffer ) ) 
			bOk &= ior.ReadN( buffer, sizeof( buffer ) );
		bOk &= ior.Close();
	} else
		return 0; // cannot open file
	if ( !bOk )
		return 0;

	if ( !Settings.sWriteFile.empty() && !CAVIParser::Probe( buffer ) && !CMOVParser::Probe( buffer ) )
		std::cout << "*** Error: Writing is only possible for AVI and MP4/MOV files, '" << Settings.sWriteFile << "' not written!\n";
	if ( CAVIParser::Probe( buffer ) ) {
		CIOService io(Settings);
		CAVIParser p( io );
		p.Parse( sIFilename );
	} else if ( CMOVParser::Probe( buffer ) ) {
		CIOService io(Settings);
		CMOVParser p( io );
		p.Parse( sIFilename );
		nChecksum = p.GetChecksum();
	} else if ( CRMFParser::Probe( buffer ) ) {
		CIOService io(Settings);
		CRMFParser p( io );
		p.Parse( sIFilename );
	} else if ( CASFParser::Probe( buffer ) ) {
		CIOService io(Settings);
		CASFParser p( io );
		p.Parse( sIFilename );
		nChecksum = p.GetChecksum();
	} else if ( CIVFParser::Probe( buffer ) ) {
		CIOService io(Settings);
		CIVFParser p( io );
		p.Parse( sIFilename );
	} else if ( CRIFFSpecParser::Probe( buffer ) ) {
		CIOService io(Settings);
		CRIFFSpecParser p( io );
		p.Parse( sIFilename );
	} else if ( Settings.eForce == Settings::EFORCE::EM_FORCERIFFINTEL || Settings.eForce == Settings::EFORCE::EM_FORCERIFFNETWORK || CRIFFParser::Probe( buffer ) ) {
		CIOService io(Settings);
		CRIFFParser p( io );
		p.Parse( sIFilename );
	} else if ( Settings.eForce != Settings::EFORCE::EM_FORCEMPEG && CFLVParser::Probe( buffer ) ) {
		CIOService io(Settings);
		CFLVParser p( io );
		p.Parse( sIFilename );
	} else if ( Settings.eForce != Settings::EFORCE::EM_FORCEMPEG && COGGParser::Probe( buffer ) ) {
		CIOService io(Settings);
		COGGParser p( io );
		p.Parse( sIFilename );
	} else if ( Settings.eForce != Settings::EFORCE::EM_FORCEMPEG && (CFLACParser::Probe( buffer ) || CFLACParser::ProbeID3( buffer, sIFilename ) || CFLACParser::ProbeOther( buffer, sIFilename )) ) { // native FLAC, also with ID3v2 tag in front, headerless or after junk (checked before MPEG audio)
		CIOService io(Settings);
		CFLACParser p( io );
		p.Parse( sIFilename );
	} else if ( Settings.eForce != Settings::EFORCE::EM_FORCEMPEG && CMXFParser::Probe( buffer, sIFilename ) ) { // MXF partition pack, also after a run-in
		CIOService io(Settings);
		CMXFParser p( io );
		p.Parse( sIFilename );
	} else if ( Settings.eForce == Settings::EFORCE::EM_FORCEMPEG || CMPGParser::Probe( buffer ) ) {
		CIOService io(Settings);
		CMPGParser p( io );
		p.Parse( sIFilename );
	} else if ( CMKVParser::Probe(buffer) ) {
		CIOService io(Settings);
		CMKVParser p(io);
		p.Parse(sIFilename);
	} else if ( Settings.eForce == Settings::EFORCE::EM_FORCENONE && CRawVideoParser::Probe( buffer, sIFilename ) ) { // raw H.264/H.265/H.266 elementary stream
		CIOService io(Settings);
		CRawVideoParser p(io);
		p.Parse(sIFilename);
	}
	else {
		Settings::EFORCE e = Settings.eForce;
		Settings.eForce = Settings::EFORCE::EM_FORCEMPEG; // Second Try Forced MPEG...
		if ( CMPGParser::Probe( buffer ) ) { // kann nicht false sein
			CIOService io(Settings);
			CMPGParser p( io );
			p.Parse( sIFilename );		
			Settings.eForce = e;
		} else {
			CIOService ios( Settings );
			std::string sSummary;
			const int hti = ios.OSNodeFileNew( 0, sIFilename );
			const int htitmp =
				ios.OSNodeCreate( hti, 0, "Probe" ); // TODO ToString(fcc)
			ios.DumpBytes( buffer, 12, htitmp );
			ios.OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_ERROR, "Unexpected Token!" );
			const DWORD* fcc = reinterpret_cast<const DWORD*>( buffer ); 

			if ( buffer[0] == 'P' && buffer[1] == 'K' ) {
				ios.OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_INFO, "File is presumably ZIP (.zip)" );
				sSummary = "This might be a .ZIP file.";
			} else if ( buffer[0] == 'M' && buffer[1] == 'Z' ) {
				ios.OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_INFO, "File is presumably a Windows Executable (.exe)" );
				sSummary = "This might be a .EXE file.";
			} else if ( buffer[0] == 0xbc || buffer[0] == 0xe9 ) {
				ios.OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_INFO, "File is presumably a Windows Executable (.com)" );
				sSummary = "This might be a .COM file.";
			} else if ( fcc[0] == 0x46445025 ) {
				ios.OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_INFO, "File is presumably Adobe PDF (.pdf)" );
				sSummary = "This might be a .PDF file.";
			} else if ( fcc[0] == 0xe0ffd8ff ) {
				ios.OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_INFO, "File is presumably JPG (.jpg)" );
				sSummary = "This might be a .JPG file.";
			} else if ( fcc[0] == 0x5367674f ) {
				ios.OSNodeCreateAlert( htitmp, CIOService::EPRIORITY::EP_INFO, "File is presumably Ogg (.ogg), but the page version is not 0" );
				sSummary = "This might be an Ogg file with an unsupported version.";
			}
			else if (fcc[0] == 0x2000d8b7) { // Header 0xB7 0xD8 0x00 0x20 0x37 0x49 0xDA 0x11 0xA6 0x4E 0x00 0x07 0xE9 0x5E 0xAD 0x8D
				ios.OSNodeCreateAlert(htitmp, CIOService::EPRIORITY::EP_INFO, "File is presumably Windows Recorded TV Show (.wtv)");
				sSummary = "This might be a Windows Recorded TV Show file.";
			} else
				sSummary = "This file is not recognized.";
			ios.OSNodeFileEnd( hti, sSummary );
		}
	}
	return nFileSize;
}
