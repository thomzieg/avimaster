#pragma once

#pragma warning(disable:4061 4062 4200 4201 4355 4365 4512 4514 4996 4626 4571 4625 4710 4711 4820 5026 5027 5045)
//#pragma warning(4:4191 4242 4254 4263 4265 4266 4287 4302 4365 4555 4640 4905 4906 4946)
//#include <CodeAnalysis/SourceAnnotations.h>

#define _ALLOW_RTCc_IN_STL

#ifdef __clang__
#pragma clang diagnostic ignored "-Wc++98-compat"
#pragma clang diagnostic ignored "-Wold-style-cast"
#pragma clang diagnostic ignored "-Wmissing-braces"
#pragma clang diagnostic ignored "-Wfour-char-constants"
#endif

#pragma warning(push, 3)

#include <string>
#include <sstream> // stringstream
#include <iostream> // cout, cerr
#include <iomanip> // setw
#include <algorithm> // min, max
#include <vector>
#include <map>
#include <math.h>
#include <cstring>
#include <limits.h>
#include <typeinfo>
#include <deque>
#include <stdlib.h>
#include <set>
#include <functional>
#include <format>
#include <string_view>
#include <type_traits>


#if defined(LINUX32) || defined(LINUX64)
#define POSIX_SOURCE
#include <uchar.h>
#endif

#if defined(_WIN32) || defined(_WIN64)
#define NOMINMAX 
#include <crtdbg.h>
namespace win {
#define WINVER _WIN32_WINNT_WIN7 
#include <windows.h>
}
#endif // WIN
#if defined(_DEBUG) && defined(_MSC_VER) // memory leak check of the Visual C++ runtime
#ifndef DBG_NEW      
#define DBG_NEW new( _NORMAL_BLOCK , __FILE__ , __LINE__ )  
#define new DBG_NEW 
#endif
#endif  // _DEBUG

#include <assert.h>
#if !defined(_WIN32) && !defined(_WIN64)
#include <dirent.h>
#include <unistd.h>
#define _countof(a) (sizeof(a)/sizeof((a)[0]))
#define sprintf_s(b,...) snprintf(b,sizeof(b),__VA_ARGS__)
#endif // !WIN

#pragma warning(pop)


// All strings are UTF-8 encoded std::string (the sources are compiled with /execution-charset:utf-8).
// Only at the boundaries to the OS (file names, console) Windows gets UTF-16.

#ifdef _DEBUG
#define VERIFY(a) ASSERT(a)
#define ASSERT(a) _ASSERTE(a)

#define TRACE2(t,a,b) { char _s[1024]; snprintf( _s, sizeof( _s ), t, a, b ); std::cerr << _s; }
#define TRACE3(t,a,b,c) { char _s[1024]; snprintf( _s, sizeof( _s ), t, a, b, c ); std::cerr << _s; }
#else // release
#define VERIFY(a) ((void)(a))
#define ASSERT(a) ((void)0)
#define TRACE2(t,a,b)
#define TRACE3(t,a,b,c)
#endif

typedef const char char08; // UTF-8, MBCS Windows
typedef const char16_t char16; // UTF-16, Windows
//typedef const char32_t char32;

#if defined(_WIN32) || defined(_WIN64)
typedef unsigned __int64 QWORD;
typedef unsigned __int32 DWORD;
typedef unsigned __int16 WORD;
typedef unsigned __int8  BYTE;
#else // Linux
typedef unsigned long long QWORD;
typedef unsigned int   DWORD;
typedef unsigned short WORD;
typedef unsigned char  BYTE;
typedef long long __int64;
typedef unsigned int UINT;
#define MAXDWORD 0xffffffff
#define MAXWORD 0xffff
#define _W64
#define _ASSERTE(a) assert(a)
#define __cdecl
#define _isatty isatty
#define __iscsym(a) (isalnum(a) || a == '_') 
#define _file _fileno // cout->_fileno
#define gmtime_s(a,b) gmtime_r(b,a)
#define WINDOWS_TICK 10000000
#define SEC_TO_UNIX_EPOCH 11644473600LL
inline time_t WindowsTickToUnixSeconds(long long windowsTicks)
{
	return (time_t)(windowsTicks / WINDOWS_TICK - SEC_TO_UNIX_EPOCH);
}
#endif
typedef BYTE TRIPLE[3];
typedef QWORD DWORDLONG;
typedef wchar_t WCHAR;
typedef QWORD LONGLONG;
typedef DWORD BOOL;
typedef int LONG;
typedef short SHORT;
typedef unsigned short USHORT;
typedef DWORD FOURCC;
#if defined(_WIN64) || defined(LINUX64) 
typedef __int64 INT_PTR;
typedef QWORD UINT_PTR;
typedef QWORD DWORD_PTR;
typedef __int64 LONG_PTR;
typedef QWORD ULONG_PTR;
#else
typedef int INT_PTR;
typedef unsigned int UINT_PTR;
typedef DWORD DWORD_PTR;
typedef LONG LONG_PTR;
typedef DWORD ULONG_PTR;
#endif

#if !defined(_WIN32) && !defined(_WIN64) // LINUX
#define _MAX_PATH PATH_MAX
#define _MAX_DRIVE  3   /* max. length of drive component */
#define _MAX_DIR    _MAX_PATH /* max. length of path component */
#define _MAX_FNAME  _MAX_PATH /* max. length of file name component */
#define _MAX_EXT    _MAX_PATH /* max. length of extension component */
#endif

struct GUID {
    DWORD Data1;
    WORD Data2;
    WORD Data3;
    BYTE Data4[8];
};

#undef LOWORD
#undef HIWORD
	inline WORD LOWORD( DWORD n ) { return static_cast<WORD>( n & 0x0000ffff ); }
	inline WORD HIWORD( DWORD n ) { return static_cast<WORD>( n >> 16 ); }

	inline std::string ToStringFromLatin1( const char08* p, size_t len ); // every byte is the code point U+0000..U+00FF
#if defined(_WIN32) || defined(_WIN64)
	inline std::wstring Utf8ToWide( std::string_view s ); // only for the W-APIs of Windows (file names, console)
	inline std::string WideToUtf8( std::wstring_view s );
#else
	inline std::string Utf8ToWide( std::string_view s ) { return std::string( s ); }
#endif

	// Numbers become decimal text. A char is taken as a Latin-1 character, as the former UTF-16 streams did.
	template<typename T> inline std::string ToString( T t )
	{
		if constexpr ( std::is_same_v<T, char> )
			return ToStringFromLatin1( &t, 1 );
		else if constexpr ( std::is_same_v<T, bool> )
			return t ? "1" : "0";
		else if constexpr ( std::is_integral_v<T> )
			return std::to_string( t );
		else if constexpr ( std::is_same_v<T, const char*> || std::is_same_v<T, char*> )
			return std::string( t );
		else {
			std::ostringstream s;
			s << t;
			return s.str();
		}
	}
	inline std::string ToString( const std::string& t ) { return t; }
	template<> inline std::string ToString<GUID>( GUID t )
	{
		return std::format( "{{{:08x}-{:04x}-{:04x}-{:02x}{:02x}-{:02x}{:02x}{:02x}{:02x}{:02x}{:02x}}}", t.Data1, t.Data2, t.Data3,
			t.Data4[0], t.Data4[1], t.Data4[2], t.Data4[3], t.Data4[4], t.Data4[5], t.Data4[6], t.Data4[7] );
	}
	inline std::string ToStringFromUTF8(const char08* t, size_t len);
	inline std::string ToStringFromUTF16(const char16* t, size_t len);
	//inline std::string ToStringFromUTF32(const char32* t, size_t len);
	inline std::string ToStringFromMBCS(const char08* t, size_t len);

	// Length of UTF-8 text in characters, counted like UTF-16 (a supplementary character counts 2), for limits of shown text
	inline size_t TextLength( std::string_view s )
	{
		size_t n = 0;
		for ( const char ch : s ) {
			const unsigned char c = static_cast<unsigned char>( ch );
			if ( (c & 0xC0) != 0x80 )
				n += (c >= 0xF0 ? 2 : 1);
		}
		return n;
	}
	// Byte offset after the first nChars characters (counted like TextLength()), never inside a UTF-8 sequence
	inline size_t TextOffset( std::string_view s, size_t nChars )
	{
		size_t n = 0, i = 0;
		for ( ; i < s.size(); ++i ) {
			const unsigned char c = static_cast<unsigned char>( s[i] );
			if ( (c & 0xC0) == 0x80 )
				continue;
			const size_t w = (c >= 0xF0 ? 2 : 1);
			if ( n + w > nChars )
				break;
			n += w;
		}
		return i;
	}
	inline std::string TextLeft( std::string_view s, size_t nChars ) { return std::string( s.substr( 0, TextOffset( s, nChars ) ) ); }

	template<typename T> static T FlipBytes( const T* t );
	template<> inline BYTE FlipBytes<BYTE>( const BYTE* t ) { return *t; }
	template<> inline WORD FlipBytes<WORD>( const WORD* t ) { const BYTE* p = reinterpret_cast<const BYTE*>( t ); return (WORD)((WORD)p[1] | (WORD)(p[0] << 8)); }
	template<> inline SHORT FlipBytes<SHORT>( const SHORT* t ) { const BYTE* p = reinterpret_cast<const BYTE*>( t ); return (SHORT)((WORD)p[1] | (WORD)(p[0] << 8)); }
	template<> inline DWORD FlipBytes<DWORD>( const DWORD* t ) { 
		const BYTE* p = reinterpret_cast<const BYTE*>( t ); return (DWORD)p[3] | (DWORD)p[2] << 8 | (DWORD)p[1] << 16 | (DWORD)p[0] << 24; }
	template<> inline LONG FlipBytes<LONG>( /*[Pre(ValidElements=1)]*/const LONG* t ) { 
		const BYTE* p = reinterpret_cast<const BYTE*>( t ); return (LONG)((DWORD)p[3] | (DWORD)p[2] << 8 | (DWORD)p[1] << 16 | (DWORD)p[0] << 24); }
	template<> inline QWORD FlipBytes<QWORD>( /*[Pre(ValidElements=1)]*/const QWORD* t ) { 
		const BYTE* p = reinterpret_cast<const BYTE*>( t ); return (QWORD)p[7] | (QWORD)p[6] << 8 | (QWORD)p[5] << 16 | (QWORD)p[4] << 24 | (QWORD)p[3] << 32 | (QWORD)p[2] << 40 | (QWORD)p[1] << 48 | (QWORD)p[0] << 56; }

	// Splits a path like _splitpath(): drive "X:", directory up to and including the last separator, name, extension from the last '.' on.
	// Works on UTF-8 as all separators are ASCII.
	struct PathParts { std::string sDrive, sDir, sName, sExt; };
	inline PathParts SplitPath( std::string_view s )
	{
		PathParts r;
#if defined(_WIN32) || defined(_WIN64)
		if ( s.size() >= 2 && s[1] == ':' ) {
			r.sDrive = s.substr( 0, 2 );
			s.remove_prefix( 2 );
		}
		const size_t nSep = s.find_last_of( "\\/" );
#else
		const size_t nSep = s.rfind( '/' );
#endif
		if ( nSep != std::string_view::npos ) {
			r.sDir = s.substr( 0, nSep + 1 );
			s.remove_prefix( nSep + 1 );
		}
		const size_t nDot = s.rfind( '.' );
		if ( nDot != std::string_view::npos ) {
			r.sExt = s.substr( nDot );
			s = s.substr( 0, nDot );
		}
		r.sName = s;
		return r;
	}
	inline std::string FilenameGetNameExt( const std::string& sFilepath )
	{
		const PathParts p = SplitPath( sFilepath );
		return p.sName + p.sExt;
	}
	// Hexadecimal output of the whole program: lower case digits.
	// ToHexString()/HexDigits(): digits only, HexNumber(): numbers, flags, IDs and positions as 0x + padded digits,
	// HexBytes(): raw data as "0a 1b 2c ...", UuidToString(): 16 bytes in file order (GUIDs in Microsoft byte order: ToString( GUID ))
	// zero padded to the size of the type, negative values as two's complement
	template<typename T> static inline std::string ToHexString( T t )
	{
		static_assert( !std::is_same_v<T, char> && !std::is_same_v<T, wchar_t> && !std::is_same_v<T, bool>, "ToHexString of a character" );
		if constexpr ( std::is_integral_v<T> )
			return std::format( "{:0{}x}", static_cast<std::make_unsigned_t<T>>( t ), sizeof( t ) * 2 );
		else {
			std::ostringstream s;
			s.fill( '0' );
			s.flags( std::ios::right );
			s << std::hex << std::setw( sizeof( t ) * 2 ) << t;
			return s.str();
		}
	}
	template<typename T> inline std::string HexNumber( T t ) { return "0x" + ToHexString( t ); }
	inline std::string HexDigits( QWORD n, int nDigits ) { return std::format( "{:0{}x}", n, nDigits ); }
	inline std::string HexNumber( QWORD n, int nDigits ) { return "0x" + HexDigits( n, nDigits ); }
	inline std::string HexBytes( const BYTE* p, size_t n, size_t nMax = static_cast<size_t>( -1 ), std::string_view sSeparator = " " )
	{
		static constexpr char s_aDigits[] = "0123456789abcdef";
		std::string s;
		for ( size_t i = 0; i < n && i < nMax; ++i ) {
			if ( i > 0 )
				s += sSeparator;
			s += s_aDigits[p[i] >> 4];
			s += s_aDigits[p[i] & 15];
		}
		if ( n > nMax )
			s += " ...";
		return s;
	}
	inline std::string UuidToString( const BYTE* p )
	{
		return HexBytes( p, 4, 4, "" ) + '-' + HexBytes( p + 4, 2, 2, "" ) + '-' + HexBytes( p + 6, 2, 2, "" ) + '-' + HexBytes( p + 8, 2, 2, "" ) + '-' + HexBytes( p + 10, 6, 6, "" );
	}
	inline std::string FCCToString( FOURCC fcc ) { const BYTE* p = reinterpret_cast<const BYTE*>( &fcc ); std::string s = "'"; s += !isprint(p[0]) ? ' ' : (char)p[0]; s += !isprint(p[1]) ? ' ' : (char)p[1]; s += !isprint(p[2]) ? ' ' : (char)p[2]; s += !isprint(p[3]) ? ' ' : (char)p[3]; s+= '\''; return s; };
	inline std::string DurationToLengthString( DWORD lengthms, double fps ) { if ( fps < 0.01 ) return "\?\?\? fps < 0.01"; std::stringstream s; s.fill( '0' ); s.flags( std::ios::right ); s << (int)((double)lengthms / 1000 / 60 / 60) << ':' << std::setw(2) << (int)((double)lengthms / 1000 / 60)%60 << ':' << std::setw(2) << (int)((double)lengthms / 1000)%60 << ':' << std::setw(2) << (int)(fmod( (double)lengthms / 1000, fps ) + .5); s << std::setiosflags(std::ios::fixed) << std::setw(0) << std::setprecision(2) << " (" << fps << " fps" << (fps == 25.0 ? ", PAL)" : ((int)(fps * 100) == 2997 || fps == 30.0 ? ", NTSC)" : ")")); return s.str(); }
	inline std::string FramesToLengthString( DWORD frames, double fps ) { if ( fps < 0.01 ) return "\?\?\? fps < 0.01"; std::stringstream s; s.fill( '0' ); s.flags( std::ios::right ); s << (int)(frames / fps / 60 / 60) << ':' << std::setw(2) << (int)(frames / fps / 60)%60 << ':' << std::setw(2) << (int)(frames / fps)%60 << ':' << std::setw(2) << (int)(fmod( frames, fps ) + .5); s << std::setiosflags(std::ios::fixed) << std::setw(0) << std::setprecision(2) << " (" << fps << " fps" << (fps == 25.0 ? ", PAL)" : ((int)(fps * 100) == 2997 || fps == 30.0 ? ", NTSC)" : ")")); return s.str(); }

	inline DWORD GCD( DWORD a, DWORD b );
	inline int BCD2Int( BYTE bcd ) { return 10 * ((bcd & 0xf0) >> 4) + (bcd & 0x0f); }
	inline const void* AddBytes( const void* t, DWORD n ) { return static_cast<const BYTE*>( t ) + n; }


inline std::string ToStringFromLatin1( const char08* p, size_t len )
{
	std::string s;
	s.reserve( len );
	for ( size_t i = 0; i < len; ++i ) {
		const unsigned char c = static_cast<unsigned char>( p[i] );
		if ( c < 0x80 )
			s += static_cast<char>( c );
		else {
			s += static_cast<char>( 0xC0 | (c >> 6) );
			s += static_cast<char>( 0x80 | (c & 0x3F) );
		}
	}
	return s;
}

#if defined(_WIN32) || defined(_WIN64)
inline std::wstring Utf8ToWide( std::string_view s )
{
	if ( s.empty() || s.size() > (size_t)INT_MAX )
		return std::wstring();
	// invalid sequences become U+FFFD
	const int n = win::MultiByteToWideChar( CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0 );
	if ( n <= 0 )
		return std::wstring();
	std::wstring w( (size_t)n, L'\0' );
	if ( win::MultiByteToWideChar( CP_UTF8, 0, s.data(), (int)s.size(), w.data(), n ) <= 0 )
		return std::wstring();
	return w;
}
inline std::string WideToUtf8( std::wstring_view w )
{
	if ( w.empty() || w.size() > (size_t)INT_MAX )
		return std::string();
	// unpaired surrogates become U+FFFD
	const int n = win::WideCharToMultiByte( CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr );
	if ( n <= 0 )
		return std::string();
	std::string s( (size_t)n, '\0' );
	if ( win::WideCharToMultiByte( CP_UTF8, 0, w.data(), (int)w.size(), s.data(), n, nullptr, nullptr ) <= 0 )
		return std::string();
	return s;
}
#endif

inline std::string ToStringFromMBCS(const char08* ps, size_t len)
{
	ASSERT(len != (size_t)-1);
	if (len == 0 || len == (size_t)-1)
		return std::string(); // MultiByteToWideChar() returns 0 for empty input
#if defined(_WIN32) || defined(_WIN64)
	if (len > (size_t)INT_MAX)
		return std::string();
	const int n = win::MultiByteToWideChar(CP_ACP, 0, ps, (int)len, nullptr, 0); // MBCS = ANSI code page
	if (n <= 0)
		return std::string();
	std::wstring w((size_t)n, L'\0');
	if (win::MultiByteToWideChar(CP_ACP, 0, ps, (int)len, w.data(), n) <= 0)
		return std::string();
	w.resize(wcslen(w.c_str())); // stops at an embedded NUL
	return WideToUtf8(w);
#else // Linux
	// Windows-1252, the most common ANSI code page: 0x80..0x9F differ from Latin-1
	static constexpr char16_t s_aCP1252[32] = {
		0x20AC, 0x0081, 0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021, 0x02C6, 0x2030, 0x0160, 0x2039, 0x0152, 0x008D, 0x017D, 0x008F,
		0x0090, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014, 0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0x009D, 0x017E, 0x0178 };
	std::u16string w;
	for (size_t i = 0; i < len && ps[i]; ++i) { // stops at an embedded NUL
		const unsigned char c = static_cast<unsigned char>(ps[i]);
		w += c >= 0x80 && c < 0xA0 ? s_aCP1252[c - 0x80] : static_cast<char16_t>(c);
	}
	return ToStringFromUTF16(w.data(), w.size());
#endif
}
// Formats seconds relative to 1970-01-01 00:00:00 UTC as "YYYY-MM-DD hh:mm:ss".
// Works for dates before 1970 as well (e.g. QuickTime 1904 or NTP 1900 epoch), unlike gmtime().
inline std::string FormatUTCDateTime(long long nSeconds)
{
	long long nDays = nSeconds / 86400, nRem = nSeconds % 86400;
	if (nRem < 0) {
		nRem += 86400;
		--nDays;
	}
	// civil_from_days (H. Hinnant), proleptic Gregorian calendar
	nDays += 719468;
	const long long nEra = (nDays >= 0 ? nDays : nDays - 146096) / 146097;
	const long long nDoe = nDays - nEra * 146097;                                 // [0, 146096]
	const long long nYoe = (nDoe - nDoe / 1460 + nDoe / 36524 - nDoe / 146096) / 365; // [0, 399]
	const long long nDoy = nDoe - (365 * nYoe + nYoe / 4 - nYoe / 100);          // [0, 365]
	const long long nMp = (5 * nDoy + 2) / 153;                                    // [0, 11]
	const long long nDay = nDoy - (153 * nMp + 2) / 5 + 1;                         // [1, 31]
	const long long nMonth = nMp < 10 ? nMp + 3 : nMp - 9;                         // [1, 12]
	const long long nYear = nYoe + nEra * 400 + (nMonth <= 2 ? 1 : 0);
	std::stringstream ss;
	ss.fill('0');
	ss << std::setw(4) << nYear << "-" << std::setw(2) << nMonth << "-" << std::setw(2) << nDay << " "
	   << std::setw(2) << nRem / 3600 << ":" << std::setw(2) << (nRem / 60) % 60 << ":" << std::setw(2) << nRem % 60;
	return ss.str();
}
inline std::string ToStringFromUTF8(const char08* ps, size_t len)
{
#if defined(_WIN32) || defined(_WIN64)
	if (len == (size_t)-1)
		len = strlen((const char*)ps);
	if (len == 0 || len > (size_t)INT_MAX)
		return std::string();
	// validated by a round trip: invalid sequences become U+FFFD, the result must never overflow or abort
	std::wstring w = Utf8ToWide(std::string_view(ps, len));
	w.resize(wcslen(w.c_str())); // stops at an embedded NUL as before
	return WideToUtf8(w);
#else // Linux
	// invalid sequences become U+FFFD as on Windows, stops at an embedded NUL
	len = len == (size_t)-1 ? strlen(ps) : strnlen(ps, len);
	std::string r;
	for (size_t i = 0; i < len; ) {
		const unsigned char c = static_cast<unsigned char>(ps[i]);
		const size_t n = c < 0x80 ? 1 : c >= 0xC2 && c < 0xE0 ? 2 : (c & 0xF0) == 0xE0 ? 3 : c >= 0xF0 && c < 0xF5 ? 4 : 0;
		size_t k = n > 0 ? 1 : 0; // valid bytes of the sequence
		for (; k > 0 && k < n && i + k < len; ++k) {
			const unsigned char t = static_cast<unsigned char>(ps[i + k]);
			const unsigned char nMin = k > 1 ? 0x80 : c == 0xE0 ? 0xA0 : c == 0xF0 ? 0x90 : 0x80;
			const unsigned char nMax = k > 1 ? 0xBF : c == 0xED ? 0x9F : c == 0xF4 ? 0x8F : 0xBF;
			if (t < nMin || t > nMax)
				break;
		}
		if (n > 0 && k == n)
			r.append(ps + i, n);
		else
			r += "\xEF\xBF\xBD";
		i += std::max<size_t>(k, 1);
	}
	return r;
#endif
}
inline std::string ToStringFromUTF16(const char16* pws, [[maybe_unused]]size_t len)
{
	// len counts UTF-16 code units, (size_t)-1 = until NUL; stops early at a NUL inside len
	size_t l = 0;
	if (len == (size_t)-1)
		l = std::char_traits<char16_t>::length(pws);
	else
		while (l < len && pws[l] != 0)
			++l;
	if (l == 0)
		return std::string();
#if !defined(_WIN32) && !defined(_WIN64)
	std::string r;
	for (size_t i = 0; i < l; ++i) {
		char32_t c = pws[i];
		if (c >= 0xD800 && c < 0xDC00 && i + 1 < l && pws[i + 1] >= 0xDC00 && pws[i + 1] < 0xE000)
			c = 0x10000 + ((c - 0xD800) << 10) + (pws[++i] - 0xDC00);
		else if (c >= 0xD800 && c < 0xE000)
			c = 0xFFFD; // unpaired surrogate
		if (c < 0x80)
			r += static_cast<char>(c);
		else {
			if (c < 0x800)
				r += static_cast<char>(0xC0 | (c >> 6));
			else {
				if (c < 0x10000)
					r += static_cast<char>(0xE0 | (c >> 12));
				else {
					r += static_cast<char>(0xF0 | (c >> 18));
					r += static_cast<char>(0x80 | ((c >> 12) & 0x3F));
				}
				r += static_cast<char>(0x80 | ((c >> 6) & 0x3F));
			}
			r += static_cast<char>(0x80 | (c & 0x3F));
		}
	}
	return r;
#else
	return WideToUtf8(std::wstring_view((const wchar_t*)pws, l));
#endif
}


inline unsigned long ConvertExtended( const BYTE* buffer ) 
{
	unsigned long last = 0;

	unsigned long mantissa = FlipBytes(reinterpret_cast<const DWORD*>(buffer + 2));
   BYTE exp = (BYTE)(30 - *(buffer + 1));
   while ( exp-- )
   {
     last = mantissa;
     mantissa >>= 1;
   }
   if (last & 0x00000001) ++mantissa;
   return mantissa;
}

inline DWORD GCD( DWORD a, DWORD b ) 
{
    for( ;; )
    {
        a = a % b;
		if( a == 0 )
			return b;
		b = b % a;
        if( b == 0 )
			return a;
    }
}

