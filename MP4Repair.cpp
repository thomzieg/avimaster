#include "Helper.h"
#include "MP4Writer.h"
#include "RIFFParser.h" // FCC()
#include "CodecVideo.h"
#include "CodecH26x.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <numeric>
#include <set>
#include <sstream>

// =========================================================================================================================
// Repair of a file without a (complete) 'moov' box, see MP4Writer.h
//
// The media data of an interrupted recording is a sequence of chunks: H.264/HEVC access units (length prefixed NAL units)
// and, in files with sound, audio chunks between them. The scan follows the chain of NAL units; where the chain breaks
// (audio, garbage) it searches the next position where a plausible access unit starts:
//   strong: the NAL unit can start an access unit (AUD, parameter set, SEI, first slice of a picture with a known PPS id)
//           and the next NAL unit behind it is valid too
//   weak:   as strong, but the data behind it is no NAL unit (one picture between two audio chunks); accepted if no strong
//           start is found inside it
// A new access unit begins at the first NAL unit of the types that start one (ISO/IEC 14496-10 7.4.1.2.3, ISO/IEC 23008-2
// 7.4.2.4.4) after a picture, or at a slice with first_mb_in_slice 0 / first_slice_segment_in_pic_flag 1.
// =========================================================================================================================

static DWORD BE32( const BYTE* p ) { return ((DWORD)p[0] << 24) | ((DWORD)p[1] << 16) | ((DWORD)p[2] << 8) | p[3]; }
static DWORD BE16( const BYTE* p ) { return ((DWORD)p[0] << 8) | p[1]; }
static QWORD BE64( const BYTE* p ) { return ((QWORD)BE32( p ) << 32) | BE32( p + 4 ); }
static FOURCC GetFcc( const BYTE* p ) { FOURCC f; memcpy( &f, p, 4 ); return f; }
static void Put16( std::vector<BYTE>& v, DWORD n ) { v.push_back( (BYTE)(n >> 8) ); v.push_back( (BYTE)n ); }
static void Put32( std::vector<BYTE>& v, DWORD n ) { v.push_back( (BYTE)(n >> 24) ); v.push_back( (BYTE)(n >> 16) ); v.push_back( (BYTE)(n >> 8) ); v.push_back( (BYTE)n ); }
static void PutFcc( std::vector<BYTE>& v, FOURCC fcc ) { const BYTE* p = (const BYTE*)&fcc; v.insert( v.end(), p, p + 4 ); }
static void PutZero( std::vector<BYTE>& v, size_t n ) { v.insert( v.end(), n, 0 ); }
static void Set32( std::vector<BYTE>& v, size_t nPos, DWORD n ) { v[nPos] = (BYTE)(n >> 24); v[nPos + 1] = (BYTE)(n >> 16); v[nPos + 2] = (BYTE)(n >> 8); v[nPos + 3] = (BYTE)n; }
static size_t BoxBegin( std::vector<BYTE>& v, FOURCC fcc ) { const size_t n = v.size(); Put32( v, 0 ); PutFcc( v, fcc ); return n; }
static size_t FullBoxBegin( std::vector<BYTE>& v, FOURCC fcc, BYTE nVersion, DWORD nFlags ) { const size_t n = BoxBegin( v, fcc ); Put32( v, ((DWORD)nVersion << 24) | (nFlags & 0xFFFFFF) ); return n; }
static void BoxEnd( std::vector<BYTE>& v, size_t nPos ) { Set32( v, nPos, (DWORD)(v.size() - nPos) ); }
static void PutMatrix( std::vector<BYTE>& v ) { for ( DWORD n : { 0x00010000u, 0u, 0u, 0u, 0x00010000u, 0u, 0u, 0u, 0x40000000u } ) Put32( v, n ); }

static std::string Seconds( QWORD n, DWORD nTimescale )
{
	std::ostringstream s;
	s.setf( std::ios::fixed );
	s.precision( 3 );
	s << (nTimescale ? (double)n / nTimescale : 0.0) << " s";
	return s.str();
}

static constexpr DWORD PEEK_WINDOW = 8 * 1024 * 1024;
static constexpr DWORD POC_HEAD = 16 * 1024;
static constexpr size_t MAX_PARAM_SETS = 32;

struct CMP4Writer::RepairInfo {
	bool bHevc = false;
	unsigned nLen = 4;                                      // NAL unit length size
	std::vector<BYTE> vEntry;                               // sample entry of the reference (whole box), empty: built
	std::vector<BYTE> vConfig;                              // avcC/hvcC payload
	std::vector<std::vector<BYTE>> vVps, vSps, vPps;        // distinct parameter sets of the stream (with NAL header)
	std::vector<std::vector<BYTE>> vRefSps;                 // SPS of the reference
	std::set<unsigned> setPpsIds;
	DWORD nRefTimescale = 0, nRefDelta = 0;
	// result
	DWORD nTimescale = 0, nDur = 0;
	unsigned nWidth = 0, nHeight = 0, nSarW = 0, nSarH = 0;
	long long nShift = 0;                                   // composition shift in frames (edit list)
	QWORD nGaps = 0, nGapBytes = 0, nTailBytes = 0, nMaxNal = 0, nMaxAu = 0, nNoPicture = 0, nKeys = 0;
	bool bReordered = false;
	QWORD nNoPoc = 0;
};

// -------------------------------------------------------------------------------------------------------------------------
// NAL unit helpers

static size_t Unescape( const BYTE* p, size_t n, BYTE* out, size_t nMax )
{
	size_t k = 0, z = 0;
	for ( size_t i = 0; i < n && k < nMax; ++i ) {
		if ( z >= 2 && p[i] == 3 ) {
			z = 0;
			continue;
		}
		z = p[i] == 0 ? z + 1 : 0;
		out[k++] = p[i];
	}
	return k;
}

struct RbspBits {
	const BYTE* p;
	size_t n;
	size_t i = 0;
	bool bBad = false;
	unsigned U1() {
		if ( i >= n * 8 ) {
			bBad = true;
			return 0;
		}
		const unsigned b = (p[i >> 3] >> (7 - (i & 7))) & 1;
		++i;
		return b;
	}
	unsigned Ue() {
		int z = 0;
		while ( !U1() ) {
			if ( bBad || ++z > 31 ) {
				bBad = true;
				return 0;
			}
		}
		unsigned v = 0;
		for ( int k = 0; k < z; ++k )
			v = (v << 1) | U1();
		return (1u << z) - 1 + v;
	}
};

static unsigned NalType( bool bHevc, const BYTE* h ) { return bHevc ? (h[0] >> 1) & 63 : h[0] & 31u; }
static bool IsVcl( bool bHevc, const BYTE* h ) { const unsigned t = NalType( bHevc, h ); return bHevc ? t <= 31 : (t >= 1 && t <= 5); }
static bool IsKeyNal( bool bHevc, const BYTE* h ) { const unsigned t = NalType( bHevc, h ); return bHevc ? (t >= 16 && t <= 21) : t == 5; }

// a NAL unit header that may occur in a recording (forbidden bit, types, nal_ref_idc, layer, temporal id)
static bool NalHeaderOk( bool bHevc, const BYTE* h, DWORD nLen )
{
	if ( h[0] & 0x80 )
		return false;
	if ( !bHevc ) {
		if ( nLen < 2 )
			return false;
		const unsigned t = h[0] & 31, nRef = (h[0] >> 5) & 3;
		switch ( t ) {
		case 1: case 2: case 3: case 4: case 13: case 14: case 15: case 19: case 20: return true;
		case 5: case 7: case 8: return nRef != 0;
		case 6: case 9: case 10: case 11: case 12: return nRef == 0;
		default: return false;
		}
	}
	if ( nLen < 3 )
		return false;
	const unsigned t = (h[0] >> 1) & 63, nLayer = ((h[0] & 1u) << 5) | (h[1] >> 3), nTid = h[1] & 7u;
	if ( !nTid || nLayer )
		return false;
	if ( (t >= 16 && t <= 21) || t == 32 || t == 33 )
		return nTid == 1;
	return t <= 9 || (t >= 32 && t <= 40) || t >= 48;
}

// the NAL unit (header h, nAvail bytes of it available) starts a new access unit if the current one has a picture already
static bool StartsAu( bool bHevc, const BYTE* h, DWORD nAvail )
{
	const unsigned t = NalType( bHevc, h );
	if ( !bHevc ) {
		if ( t >= 1 && t <= 5 )
			return nAvail > 1 && (h[1] & 0x80) != 0; // first_mb_in_slice 0
		return (t >= 6 && t <= 9) || (t >= 14 && t <= 18);
	}
	if ( t <= 31 )
		return nAvail > 2 && (h[2] & 0x80) != 0;      // first_slice_segment_in_pic_flag
	return (t >= 32 && t <= 35) || t == 39 || (t >= 41 && t <= 44) || (t >= 48 && t <= 55);
}

static bool IsAvcProfile( BYTE n )
{
	switch ( n ) {
	case 66: case 77: case 88: case 100: case 110: case 122: case 244: case 44: case 83: case 86: case 118: case 128: case 138: case 139: case 134: case 135:
		return true;
	default:
		return false;
	}
}

// pic_parameter_set_id of a PPS
static bool PpsId( bool bHevc, const BYTE* nal, size_t n, unsigned& nId )
{
	const size_t nH = bHevc ? 2 : 1;
	if ( n <= nH )
		return false;
	BYTE rb[16];
	RbspBits b{ rb, Unescape( nal + nH, n - nH, rb, sizeof( rb ) ) };
	nId = b.Ue();
	return !b.bBad && nId <= (bHevc ? 63u : 255u);
}

// a plausible NAL unit: header, type specific contents (slice header: first slice, slice type, known PPS id; parameter sets,
// SEI, AUD: sizes and first bytes); bStartOnly: only types that can start an access unit (the search behind data that is
// no NAL unit), otherwise also further slices of a picture, suffix SEI, filler data, ...
struct SliceHead { unsigned nFirst = 0, nPps = ~0u; }; // first_mb_in_slice (HEVC: 0 first slice, 1 other), PPS id

static bool Plausible( bool bHevc, const BYTE* h, DWORD nAvail, DWORD nLen, const std::set<unsigned>& setPps, bool bStartOnly, SliceHead* pSlice = nullptr )
{
	if ( !NalHeaderOk( bHevc, h, nLen ) )
		return false;
	const unsigned t = NalType( bHevc, h );
	const size_t nH = bHevc ? 2 : 1;
	BYTE rb[24];
	RbspBits b{ rb, Unescape( h + nH, std::min<size_t>( nAvail, nLen ) - nH, rb, sizeof( rb ) ) };
	auto PpsKnown = [&setPps, bHevc]( unsigned n ) { return setPps.empty() ? n <= (bHevc ? 63u : 255u) : setPps.count( n ) != 0; };
	if ( !bHevc ) {
		switch ( t ) {
		case 9: return nLen == 2 && (h[1] & 0x1F) == 0x10;
		case 7: return nLen >= 8 && nLen <= 1024 && nAvail >= 4 && IsAvcProfile( h[1] ) && h[3] <= 62;
		case 6: return nLen >= 3 && nLen <= 65536 && (!bStartOnly || h[1] <= 6 || h[1] == 45 || h[1] == 47 || h[1] == 137 || h[1] == 144 || h[1] == 147);
		case 8: { unsigned nId; return nLen <= 1024 && PpsId( false, h, std::min( nAvail, nLen ), nId ); }
		case 12: return !bStartOnly && h[1] == 0xFF;
		case 1: case 5: {
			const unsigned nFirstMb = b.Ue();             // first_mb_in_slice
			if ( b.bBad || (nFirstMb && bStartOnly) || nFirstMb > 139264 )
				return false;
			const unsigned nType = b.Ue();
			if ( b.bBad || nType > 9 || (t == 5 && nType % 5 != 2 && nType % 5 != 4) )
				return false;
			const unsigned nPps = b.Ue();
			if ( pSlice ) {
				pSlice->nFirst = nFirstMb;
				pSlice->nPps = nPps;
			}
			return !b.bBad && PpsKnown( nPps );
		}
		default: return false;
		}
	}
	switch ( t ) {
	case 35: return nLen == 3 && (h[2] & 0x1F) == 0x10 && (h[2] >> 5) <= 2;
	case 32: case 33: case 34: return nLen >= 4 && nLen <= 1024;
	case 39: return nLen >= 4 && nLen <= 65536;
	case 40: return !bStartOnly && nLen <= 65536;
	case 38: return !bStartOnly && h[2] == 0xFF;
	case 36: case 37: return !bStartOnly;
	default:
		if ( t >= 48 )
			return !bStartOnly;
		if ( !(t <= 9 || (t >= 16 && t <= 21)) )
			return false;
		const bool bFirst = b.U1() != 0;                   // first_slice_segment_in_pic_flag
		if ( !bFirst && bStartOnly )
			return false;
		if ( t >= 16 )
			b.U1();                                        // no_output_of_prior_pics_flag
		const unsigned nPps = b.Ue();
		if ( pSlice ) {
			pSlice->nFirst = bFirst ? 0 : 1;
			pSlice->nPps = nPps;
		}
		return !b.bBad && PpsKnown( nPps );
	}
}

static void AddParamSet( std::vector<std::vector<BYTE>>& v, const BYTE* p, size_t n )
{
	if ( v.size() < MAX_PARAM_SETS && std::none_of( v.begin(), v.end(), [p, n]( const std::vector<BYTE>& x ) { return x.size() == n && memcmp( x.data(), p, n ) == 0; } ) )
		v.emplace_back( p, p + n );
}

// parameter sets of an avcC/hvcC payload
static void ConfigParamSets( bool bHevc, const std::vector<BYTE>& c, std::vector<std::vector<BYTE>>& vVps, std::vector<std::vector<BYTE>>& vSps, std::vector<std::vector<BYTE>>& vPps )
{
	size_t i;
	auto Nal = [&c, &i]( std::vector<std::vector<BYTE>>& v ) {
		if ( i + 2 > c.size() )
			return false;
		const size_t n = BE16( c.data() + i );
		if ( i + 2 + n > c.size() )
			return false;
		if ( n )
			AddParamSet( v, c.data() + i + 2, n );
		i += 2 + n;
		return true;
	};
	if ( !bHevc ) {
		if ( c.size() < 7 )
			return;
		i = 6;
		for ( unsigned k = 0; k < (c[5] & 31u); ++k )
			if ( !Nal( vSps ) )
				return;
		if ( i >= c.size() )
			return;
		const unsigned nPps = c[i++];
		for ( unsigned k = 0; k < nPps; ++k )
			if ( !Nal( vPps ) )
				return;
		return;
	}
	if ( c.size() < 23 )
		return;
	i = 23;
	for ( unsigned a = 0; a < c[22] && i + 3 <= c.size(); ++a ) {
		const unsigned t = c[i] & 63u, n = BE16( c.data() + i + 1 );
		i += 3;
		std::vector<std::vector<BYTE>> vOther;
		for ( unsigned k = 0; k < n; ++k )
			if ( !Nal( t == 32 ? vVps : t == 33 ? vSps : t == 34 ? vPps : vOther ) )
				return;
	}
}

// -------------------------------------------------------------------------------------------------------------------------

const BYTE* CMP4Writer::Peek( QWORD nPos, DWORD n )
{
	if ( nPos >= m_nWinPos && nPos + n <= m_nWinPos + m_vWin.size() )
		return m_vWin.data() + (nPos - m_nWinPos);
	const QWORD nFile = GetReadFileSize();
	if ( nPos + n > nFile || n > PEEK_WINDOW )
		return nullptr;
	const DWORD nRead = (DWORD)std::min<QWORD>( PEEK_WINDOW, nFile - nPos );
	m_vWin.resize( nRead );
	if ( !SetReadPos( nPos ) || !ReadN( m_vWin.data(), nRead ) ) {
		m_vWin.clear();
		return nullptr;
	}
	m_nWinPos = nPos;
	return m_vWin.data();
}

bool CMP4Writer::ScanMdat( int hti, RepairInfo& r, QWORD nBegin, QWORD nEnd, std::vector<Sample>& v )
{
	(void)hti;
	const unsigned L = r.nLen, H = r.bHevc ? 2 : 1;
	auto LenAt = [L]( const BYTE* p ) { DWORD n = 0; for ( unsigned i = 0; i < L; ++i ) n = (n << 8) | p[i]; return n; };
	auto Limit = [&r]() { return (DWORD)std::min<QWORD>( 256ull << 20, std::max<QWORD>( 4ull << 20, 8 * r.nMaxNal ) ); };
	// for the search: 4 times the largest access unit so far, at least 1 MiB
	auto SearchLimit = [&r, &Limit]() { return std::min( Limit(), (DWORD)std::min<QWORD>( 256ull << 20, std::max<QWORD>( 1ull << 20, 4 * r.nMaxAu ) ) ); };
	struct Au { bool bOpen = false, bVcl = false, bKey = false; QWORD nPos = 0, nEnd = 0; unsigned nPps = 0, nLastMb = 0, nVclType = 0; } au;
	auto Flush = [&]() {
		if ( au.bVcl && au.nEnd - au.nPos < 0xFFFFFFFF ) {
			r.nMaxAu = std::max( r.nMaxAu, au.nEnd - au.nPos );
			Sample s{};
			s.nSrc = au.nPos;
			s.nSize = (DWORD)(au.nEnd - au.nPos);
			s.nDesc = 1;
			s.bKey = s.bOldKey = au.bKey;
			v.push_back( s );
		} else if ( au.bOpen )
			r.nGapBytes += au.nEnd - au.nPos;              // parameter sets without a picture
		au = Au();
	};
	// next plausible access unit start at or behind nFrom (nEnd: none)
	// nNeed plausible NAL units from nFrom on (or the end of the data); slices of one picture have the same NAL unit type
	auto Chain = [&]( QWORD nFrom, int nNeed ) {
		int nVclType = -1;
		for ( int k = 0; k < nNeed; ++k ) {
			if ( nFrom == nEnd )
				return true;
			if ( nFrom + L + H + 1 > nEnd )
				return false;
			BYTE b[32];                                    // read directly, the Peek window stays where it is
			const DWORD nAvail = (DWORD)std::min<QWORD>( sizeof( b ), nEnd - nFrom );
			if ( !SetReadPos( nFrom ) || !ReadN( b, nAvail ) )
				return false;
			const DWORD nLen = LenAt( b );
			const BYTE* h = b + L;
			if ( nLen > Limit() || nFrom + L + nLen > nEnd || !Plausible( r.bHevc, h, nAvail - L, nLen, r.setPpsIds, k == 0 ) )
				return false;
			if ( IsVcl( r.bHevc, h ) ) {
				if ( nVclType >= 0 && !StartsAu( r.bHevc, h, std::min( nAvail - L, nLen ) ) && (int)NalType( r.bHevc, h ) != nVclType )
					return false;
				nVclType = (int)NalType( r.bHevc, h );
			}
			nFrom += L + nLen;
		}
		return true;
	};
	// distance from nFrom to the next position where an access unit can start (ULLONG_MAX: none within 64 KiB)
	auto NextStart = [&]( QWORD nFrom ) -> QWORD {
		if ( nFrom >= nEnd )
			return 0;
		const DWORD n = (DWORD)std::min<QWORD>( 65536 + 32, nEnd - nFrom );
		std::vector<BYTE> b( n );
		if ( !SetReadPos( nFrom ) || !ReadN( b.data(), n ) )
			return ULLONG_MAX;
		for ( DWORD i = 0; i + L + H + 1 <= n; ++i ) {
			const DWORD nLen = LenAt( b.data() + i );
			if ( nLen >= H + 1 && nLen <= SearchLimit() && nFrom + i + L + nLen <= nEnd
				&& Plausible( r.bHevc, b.data() + i + L, std::min<DWORD>( 32, n - i ) - L, nLen, r.setPpsIds, true ) )
				return i;
		}
		return nEnd - nFrom <= 65536 ? nEnd - nFrom : ULLONG_MAX;
	};
	// next plausible access unit start at or behind nFrom (nEnd: none); weak candidates that overlap (a false one in audio
	// data reaches into the video behind it): the one behind which the next access unit starts soonest
	auto Resync = [&]( QWORD nFrom ) -> QWORD {
		bool bWeak = false;
		QWORD nWeak = 0, nWeakEnd = 0;
		std::vector<std::pair<QWORD, QWORD>> vWeak;          // start, end
		auto Weak = [&]() {
			if ( vWeak.size() < 2 )
				return nWeak;
			for ( const auto& [nStart, nStop] : vWeak ) // the first one behind which an access unit starts soon
				if ( NextStart( nStop ) <= 8192 )
					return nStart;
			return nWeak;
		};
		for ( QWORD q = nFrom; q + L + H + 1 <= nEnd; ++q ) {
			if ( bWeak && q >= nWeakEnd )
				return Weak();
			const DWORD nAvail = (DWORD)std::min<QWORD>( 32, nEnd - q );
			const BYTE* p = Peek( q, nAvail );
			if ( !p )
				break;
			const DWORD nLen = LenAt( p );
			if ( nLen < H + 1 || nLen > SearchLimit() || q + L + nLen > nEnd || !Plausible( r.bHevc, p + L, nAvail - L, nLen, r.setPpsIds, true ) )
				continue;
			const QWORD n2 = q + L + nLen;
			// strong: the NAL units behind it are plausible too; inside a weak candidate (a picture between audio chunks) a
			// longer chain is needed, random data inside the picture must not win against it
			const bool bChain = Chain( q, bWeak ? 4 : 2 );
			if ( bChain )
				return q;
			if ( !bWeak ) {
				bWeak = true;
				nWeak = q;
				nWeakEnd = n2;
			}
			if ( vWeak.size() < 16 )
				vWeak.emplace_back( q, n2 );
		}
		return bWeak ? Weak() : nEnd;
	};

	QWORD nPos = nBegin;
	bool bSynced = false;
	while ( nPos + L + H < nEnd ) {
		const DWORD nAvail = (DWORD)std::min<QWORD>( 32, nEnd - nPos );
		const BYTE* p = Peek( nPos, nAvail );
		if ( !p )
			return false;
		const DWORD nLen = LenAt( p );
		const BYTE* h = p + L;
		const DWORD nHave = std::min( nAvail - L, nLen );
		// a NAL unit that starts an access unit must be plausible as such; further slices of a picture: same PPS, increasing address
		const bool bStart = !au.bVcl || StartsAu( r.bHevc, h, nHave );
		SliceHead sh;
		bool bOk = bSynced && nLen <= Limit() && Plausible( r.bHevc, h, nAvail - L, nLen, r.setPpsIds, bStart, &sh );
		if ( bOk && !bStart && IsVcl( r.bHevc, h ) )
			bOk = sh.nPps == au.nPps && NalType( r.bHevc, h ) == au.nVclType && (r.bHevc || sh.nFirst > au.nLastMb);
		if ( bOk && nPos + L + nLen > nEnd && Resync( nPos + 1 ) < nEnd ) // no NAL unit (audio): video data follows
			bOk = false;
		if ( bOk && nPos + L + nLen > nEnd ) {               // the NAL unit is cut by the end of the data
			if ( au.bVcl && StartsAu( r.bHevc, h, nHave ) )
				Flush();
			r.nTailBytes = nEnd - (au.bOpen ? au.nPos : nPos);
			au = Au();                                     // incomplete access unit
			nPos = nEnd;
			break;
		}
		if ( bOk ) {
			if ( au.bVcl && StartsAu( r.bHevc, h, nHave ) )
				Flush();
			if ( !au.bOpen ) {
				au.bOpen = true;
				au.nPos = nPos;
			}
			au.nEnd = nPos + L + nLen;
			const unsigned t = NalType( r.bHevc, h );
			if ( IsVcl( r.bHevc, h ) ) {
				if ( !au.bVcl ) {
					au.nPps = sh.nPps;
					au.nVclType = NalType( r.bHevc, h );
				}
				au.nLastMb = sh.nFirst;
				au.bVcl = true;
				au.bKey |= IsKeyNal( r.bHevc, h );
				r.nMaxNal = std::max<QWORD>( r.nMaxNal, nLen );
			} else if ( nLen <= 4096 && (r.bHevc ? (t >= 32 && t <= 34) : (t == 7 || t == 8)) ) {
				const BYTE* q = Peek( nPos + L, nLen );
				if ( q ) {
					const bool bPps = r.bHevc ? t == 34 : t == 8;
					AddParamSet( bPps ? r.vPps : (r.bHevc && t == 32) ? r.vVps : r.vSps, q, nLen );
					unsigned nId;
					if ( bPps && PpsId( r.bHevc, q, nLen, nId ) )
						r.setPpsIds.insert( nId );
				}
			}
			nPos = au.nEnd;
			continue;
		}
		// no NAL unit here: the end of a run of video data, search the next one
		Flush();
		const QWORD q = Resync( nPos );
		if ( q > nPos ) {
			++r.nGaps;
			r.nGapBytes += q - nPos;
		} else if ( bSynced ) {                            // can't happen (Resync accepts only what the loop accepts)
			++r.nGaps;
			++r.nGapBytes;
			nPos = q + 1;
			continue;
		}
		nPos = q;
		bSynced = true;
	}
	Flush();
	if ( nPos < nEnd )
		r.nTailBytes += nEnd - nPos;
	return true;
}

// -------------------------------------------------------------------------------------------------------------------------
// the reference file: sample entry, NAL length size and frame duration of its first H.264/HEVC track

bool CMP4Writer::ReadReference( int hti, RepairInfo& r )
{
	const std::string& sRef = Settings.sWriteRef;
	auto Fail = [&]( const std::string& s ) { OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Reference file '" + sRef + "': " + s + "!" ); return false; };
	std::ifstream f( std::filesystem::path( Utf8ToWide( sRef ) ), std::ios::binary );
	if ( !f )
		return Fail( "can't be opened" );
	f.seekg( 0, std::ios::end );
	const QWORD nSize = (QWORD)f.tellg();
	std::vector<BYTE> vMoov;
	DWORD nMoovHeader = 8;
	for ( QWORD nPos = 0; nPos + 8 <= nSize; ) {
		BYTE h[16];
		f.seekg( (std::streamoff)nPos );
		if ( !f.read( (char*)h, 8 ) )
			break;
		QWORD n = BE32( h );
		DWORD nHeader = 8;
		if ( n == 1 ) {
			if ( !f.read( (char*)h + 8, 8 ) )
				break;
			n = BE64( h + 8 );
			nHeader = 16;
		} else if ( n == 0 )
			n = nSize - nPos;
		if ( n < nHeader )
			break;
		if ( GetFcc( h + 4 ) == FCC('moov') ) {
			if ( n > 1024ull * 1024 * 1024 || nPos + n > nSize )
				return Fail( "'moov' box too large or truncated" );
			vMoov.resize( (size_t)n );
			f.seekg( (std::streamoff)nPos );
			if ( !f.read( (char*)vMoov.data(), (std::streamsize)n ) )
				return Fail( "read error" );
			nMoovHeader = nHeader;
			break;
		}
		nPos += n;
	}
	if ( vMoov.empty() )
		return Fail( "no 'moov' box" );
	std::swap( m_vMoov, vMoov );                           // Children() works on m_vMoov
	InBox moov;
	moov.fcc = FCC('moov');
	moov.nSize = m_vMoov.size();
	moov.nHeader = nMoovHeader;
	bool bFound = false;
	std::map<std::string, DWORD> mapOther;
	for ( const InBox& trak : Children( moov ) ) {
		if ( trak.fcc != FCC('trak') )
			continue;
		const InBox* pMdia = nullptr;
		const std::vector<InBox> vTrak = Children( trak );
		pMdia = Child( vTrak, FCC('mdia') );
		if ( !pMdia )
			continue;
		const std::vector<InBox> vMdia = Children( *pMdia );
		const InBox* pHdlr = Child( vMdia, FCC('hdlr') );
		const InBox* pMdhd = Child( vMdia, FCC('mdhd') );
		const InBox* pMinf = Child( vMdia, FCC('minf') );
		if ( !pHdlr || pHdlr->nSize < pHdlr->nHeader + 12 || !pMdhd || pMdhd->nSize < pMdhd->nHeader + 20 || !pMinf )
			continue;
		const FOURCC fccHandler = GetFcc( m_vMoov.data() + pHdlr->Payload() + 8 );
		const std::vector<InBox> vMinf = Children( *pMinf );
		const InBox* pStbl = Child( vMinf, FCC('stbl') );
		if ( !pStbl )
			continue;
		const std::vector<InBox> vStbl = Children( *pStbl );
		const InBox* pStsd = Child( vStbl, FCC('stsd') );
		if ( !pStsd || pStsd->nSize < pStsd->nHeader + 16 )
			continue;
		const BYTE* pE = m_vMoov.data() + pStsd->Payload() + 8;
		const FOURCC fccEntry = GetFcc( pE + 4 );
		const bool bAvc = fccEntry == FCC('avc1') || fccEntry == FCC('avc3');
		const bool bHevc = fccEntry == FCC('hvc1') || fccEntry == FCC('hev1') || fccEntry == FCC('dvh1') || fccEntry == FCC('dvhe');
		if ( fccHandler != FCC('vide') || (!bAvc && !bHevc) || bFound ) {
			++mapOther[FCCToString( fccHandler ) + " " + FCCToString( fccEntry )];
			continue;
		}
		InBox entry;
		entry.fcc = fccEntry;
		entry.nPos = pStsd->Payload() + 8;
		entry.nSize = std::min<QWORD>( BE32( pE ), pStsd->End() - entry.nPos );
		if ( entry.nSize < 86 )
			continue;
		for ( const InBox& c : Children( entry, 78 ) )
			if ( c.fcc == (bHevc ? FCC('hvcC') : FCC('avcC')) && c.nSize > c.nHeader + 6 ) {
				r.vConfig.assign( m_vMoov.data() + c.Payload(), m_vMoov.data() + c.End() );
				break;
			}
		if ( r.vConfig.empty() )
			continue;
		bFound = true;
		r.bHevc = bHevc;
		r.vEntry.assign( m_vMoov.data() + entry.nPos, m_vMoov.data() + entry.End() );
		r.nLen = bHevc ? (r.vConfig.size() > 21 ? (r.vConfig[21] & 3u) + 1 : 4) : (r.vConfig[4] & 3u) + 1;
		const BYTE* q = m_vMoov.data() + pMdhd->Payload();
		r.nRefTimescale = BE32( q + (q[0] == 1 && pMdhd->nSize >= pMdhd->nHeader + 32 ? 20 : 12) );
		if ( const InBox* pStts = Child( vStbl, FCC('stts') ); pStts && pStts->nSize >= pStts->nHeader + 8 ) {
			const BYTE* s = m_vMoov.data() + pStts->Payload();
			const DWORD nCount = BE32( s + 4 );
			QWORD nBest = 0;
			for ( DWORD i = 0; i < nCount && 8 + 8ull * (i + 1) <= pStts->nSize - pStts->nHeader; ++i )
				if ( BE32( s + 8 + 8ull * i ) > nBest && BE32( s + 12 + 8ull * i ) ) {
					nBest = BE32( s + 8 + 8ull * i );
					r.nRefDelta = BE32( s + 12 + 8ull * i );
				}
		}
	}
	m_vMoov.clear();
	m_nBadBoxes = 0;
	if ( !bFound )
		return Fail( "no H.264/HEVC video track with 'avcC'/'hvcC'" );
	std::vector<std::vector<BYTE>> vVps, vPps;
	ConfigParamSets( r.bHevc, r.vConfig, vVps, r.vRefSps, vPps );
	for ( const std::vector<BYTE>& p : vPps ) {
		unsigned nId;
		if ( PpsId( r.bHevc, p.data(), p.size(), nId ) )
			r.setPpsIds.insert( nId );
	}
	std::string s = "Reference '" + sRef + "': " + FCCToString( GetFcc( r.vEntry.data() + 4 ) ) + ", NAL length size " + ToString( (QWORD)r.nLen );
	if ( r.nRefTimescale && r.nRefDelta )
		s += ", frame duration " + ToString( (QWORD)r.nRefDelta ) + "/" + ToString( (QWORD)r.nRefTimescale ) + " s";
	OSNodeCreateValue( hti, s );
	for ( const auto& [sName, n] : mapOther )
		OSNodeCreateValue( hti, "Reference: track " + sName + (n > 1 ? " (" + ToString( (QWORD)n ) + "x)" : std::string()) + (sName.find( "soun" ) != std::string::npos ? ", audio is not recovered yet" : ", not recovered") );
	return true;
}

// -------------------------------------------------------------------------------------------------------------------------
// display order from the picture order count: composition offsets, the shift goes into an edit list

void CMP4Writer::PictureOrder( int hti, RepairInfo& r, std::vector<Sample>& v )
{
	(void)hti;
	std::unique_ptr<codec::CVideoStream> s = codec::CreateVideoStream( codec::VideoFromIsoEntry( r.bHevc ? FCC('hvc1') : FCC('avc1') ) );
	struct Poc { bool bPoc; int nPoc; unsigned nPeriod; };
	std::vector<Poc> vp( v.size(), Poc{ false, 0, 0 } );
	if ( s ) {
		s->Config( std::span<const BYTE>( r.vConfig.data(), r.vConfig.size() ), nullptr );
		std::vector<BYTE> head( codec::VIDEO_FRAME_HEAD );
		for ( size_t i = 0; i < v.size(); ++i ) {
			Sample& x = v[i];
			DWORD nHead = std::min( x.nSize, POC_HEAD );
			if ( !SetReadPos( x.nSrc ) || !ReadN( head.data(), nHead ) )
				break;
			codec::VideoFrame f = s->Frame( std::span<const BYTE>( head.data(), nHead ), -1, nullptr, nHead < x.nSize ? x.nSize : 0 );
			if ( !f.bPicture && nHead < x.nSize ) {
				nHead = std::min<DWORD>( x.nSize, codec::VIDEO_FRAME_HEAD );
				if ( !SetReadPos( x.nSrc ) || !ReadN( head.data(), nHead ) )
					break;
				f = s->Frame( std::span<const BYTE>( head.data(), nHead ), -1, nullptr, nHead < x.nSize ? x.nSize : 0 );
			}
			if ( f.bPicture ) {
				x.bKey = x.bOldKey = f.bKey;
				vp[i] = { f.bPoc, f.nPoc, f.nPocPeriod };
			} else
				++r.nNoPicture;
			if ( !vp[i].bPoc )
				++r.nNoPoc;
		}
	}
	// within a POC period the pictures take the frame slots of the period in the order of their POC
	std::vector<long long> vPts( v.size() );
	for ( size_t i = 0; i < v.size(); ) {
		size_t j = i + 1;
		if ( vp[i].bPoc )
			while ( j < v.size() && vp[j].bPoc && vp[j].nPeriod == vp[i].nPeriod )
				++j;
		std::vector<size_t> vIdx( j - i );
		std::iota( vIdx.begin(), vIdx.end(), i );
		std::stable_sort( vIdx.begin(), vIdx.end(), [&vp]( size_t a, size_t b ) { return vp[a].nPoc < vp[b].nPoc; } );
		for ( size_t k = 0; k < vIdx.size(); ++k )
			vPts[vIdx[k]] = (long long)(i + k);
		i = j;
	}
	long long nShift = 0;
	for ( size_t i = 0; i < v.size(); ++i )
		nShift = std::max( nShift, (long long)i - vPts[i] );
	r.nShift = nShift;
	r.nKeys = 0;
	for ( size_t i = 0; i < v.size(); ++i ) {
		v[i].nDur = r.nDur;
		v[i].nCto = (vPts[i] + nShift - (long long)i) * (long long)r.nDur;
		r.bReordered |= v[i].nCto != nShift * (long long)r.nDur;
		r.nKeys += v[i].bKey;
	}
	if ( !r.bReordered ) { // no reordering: no offsets, no edit list
		for ( Sample& x : v )
			x.nCto = 0;
		r.nShift = 0;
	}
}

// -------------------------------------------------------------------------------------------------------------------------
// moov skeleton: mvhd, one video track with the sample entry; the sample tables are generated by EmitStbl

void CMP4Writer::BuildSkeleton( const RepairInfo& r )
{
	std::vector<BYTE> v;
	const size_t nMoov = BoxBegin( v, FCC('moov') );
	{
		const size_t n = FullBoxBegin( v, FCC('mvhd'), 0, 0 );
		Put32( v, 0 ); Put32( v, 0 );                      // creation, modification time
		Put32( v, 1000 ); Put32( v, 0 );                   // timescale, duration
		Put32( v, 0x00010000 ); Put16( v, 0x0100 ); PutZero( v, 10 );
		PutMatrix( v );
		PutZero( v, 24 );
		Put32( v, 2 );                                     // next_track_ID
		BoxEnd( v, n );
	}
	const size_t nTrak = BoxBegin( v, FCC('trak') );
	{
		unsigned nW = r.nWidth;
		if ( r.nSarW && r.nSarH && r.nSarW != r.nSarH )
			nW = (unsigned)((QWORD)nW * r.nSarW / r.nSarH);
		const size_t n = FullBoxBegin( v, FCC('tkhd'), 0, 3 );
		Put32( v, 0 ); Put32( v, 0 ); Put32( v, 1 ); Put32( v, 0 ); Put32( v, 0 ); PutZero( v, 8 );
		Put16( v, 0 ); Put16( v, 0 ); Put16( v, 0 ); Put16( v, 0 );
		PutMatrix( v );
		Put32( v, nW << 16 ); Put32( v, r.nHeight << 16 );
		BoxEnd( v, n );
	}
	if ( r.nShift ) {
		const size_t e = BoxBegin( v, FCC('edts') );
		const size_t n = FullBoxBegin( v, FCC('elst'), 0, 0 );
		Put32( v, 1 );
		Put32( v, 0 );                                     // duration: computed by ComputeDurations
		Put32( v, (DWORD)(r.nShift * r.nDur) );
		Put32( v, 0x00010000 );
		BoxEnd( v, n );
		BoxEnd( v, e );
	}
	const size_t nMdia = BoxBegin( v, FCC('mdia') );
	{
		const size_t n = FullBoxBegin( v, FCC('mdhd'), 0, 0 );
		Put32( v, 0 ); Put32( v, 0 ); Put32( v, r.nTimescale ); Put32( v, 0 );
		Put16( v, 0x55C4 ); Put16( v, 0 );                 // 'und'
		BoxEnd( v, n );
	}
	{
		const size_t n = FullBoxBegin( v, FCC('hdlr'), 0, 0 );
		Put32( v, 0 ); PutFcc( v, FCC('vide') ); PutZero( v, 12 );
		const char sName[] = "VideoHandler";
		v.insert( v.end(), sName, sName + sizeof( sName ) );
		BoxEnd( v, n );
	}
	const size_t nMinf = BoxBegin( v, FCC('minf') );
	{
		const size_t n = FullBoxBegin( v, FCC('vmhd'), 0, 1 );
		PutZero( v, 8 );
		BoxEnd( v, n );
	}
	{
		const size_t d = BoxBegin( v, FCC('dinf') );
		const size_t n = FullBoxBegin( v, FCC('dref'), 0, 0 );
		Put32( v, 1 );
		const size_t u = FullBoxBegin( v, FCC('url '), 0, 1 );
		BoxEnd( v, u );
		BoxEnd( v, n );
		BoxEnd( v, d );
	}
	const size_t nStbl = BoxBegin( v, FCC('stbl') );
	{
		const size_t n = FullBoxBegin( v, FCC('stsd'), 0, 0 );
		Put32( v, 1 );
		if ( !r.vEntry.empty() )
			v.insert( v.end(), r.vEntry.begin(), r.vEntry.end() );
		else {
			const size_t e = BoxBegin( v, r.bHevc ? FCC('hvc1') : FCC('avc1') );
			PutZero( v, 6 ); Put16( v, 1 );                // data_reference_index
			PutZero( v, 16 );
			Put16( v, r.nWidth ); Put16( v, r.nHeight );
			Put32( v, 0x00480000 ); Put32( v, 0x00480000 ); Put32( v, 0 );
			Put16( v, 1 );                                 // frame_count
			PutZero( v, 32 );                              // compressorname
			Put16( v, 0x0018 ); Put16( v, 0xFFFF );
			const size_t c = BoxBegin( v, r.bHevc ? FCC('hvcC') : FCC('avcC') );
			v.insert( v.end(), r.vConfig.begin(), r.vConfig.end() );
			BoxEnd( v, c );
			if ( r.nSarW && r.nSarH && r.nSarW != r.nSarH ) {
				const size_t p = BoxBegin( v, FCC('pasp') );
				Put32( v, r.nSarW ); Put32( v, r.nSarH );
				BoxEnd( v, p );
			}
			BoxEnd( v, e );
		}
		BoxEnd( v, n );
	}
	BoxEnd( v, nStbl );
	BoxEnd( v, nMinf );
	BoxEnd( v, nMdia );
	BoxEnd( v, nTrak );
	BoxEnd( v, nMoov );
	m_vMoov = std::move( v );
	m_moov = InBox();
	m_moov.fcc = FCC('moov');
	m_moov.nSize = m_vMoov.size();
}

// avcC/hvcC from the in-band parameter sets
static std::vector<BYTE> BuildConfig( bool bHevc, unsigned nLen, const std::vector<std::vector<BYTE>>& vVps, const std::vector<std::vector<BYTE>>& vSps,
	const std::vector<std::vector<BYTE>>& vPps, const codec::H26xInfo& info )
{
	std::vector<BYTE> v;
	auto Nals = [&v]( const std::vector<std::vector<BYTE>>& vn ) { for ( const std::vector<BYTE>& n : vn ) { Put16( v, (DWORD)n.size() ); v.insert( v.end(), n.begin(), n.end() ); } };
	const std::vector<BYTE>& sps = vSps.front();
	if ( !bHevc ) {
		v = { 1, sps[1], sps[2], sps[3], (BYTE)(0xFC | (nLen - 1)), (BYTE)(0xE0 | std::min<size_t>( vSps.size(), 31 )) };
		Nals( vSps );
		v.push_back( (BYTE)vPps.size() );
		Nals( vPps );
		if ( sps[1] == 100 || sps[1] == 110 || sps[1] == 122 || sps[1] == 144 ) {
			v.push_back( (BYTE)(0xFC | (info.nChromaFormat & 3)) );
			v.push_back( (BYTE)(0xF8 | ((info.nBitDepthLuma - 8) & 7)) );
			v.push_back( (BYTE)(0xF8 | ((info.nBitDepthChroma - 8) & 7)) );
			v.push_back( 0 );
		}
		return v;
	}
	BYTE rb[16] = {};
	Unescape( sps.data() + 2, sps.size() - 2, rb, sizeof( rb ) );
	const unsigned nSubLayers = ((rb[0] >> 1) & 7) + 1, nNested = rb[0] & 1;
	v.push_back( 1 );
	v.insert( v.end(), rb + 1, rb + 13 );                  // general profile_space/tier/profile, compatibility, constraints, level
	v.push_back( 0xF0 ); v.push_back( 0x00 );              // min_spatial_segmentation_idc
	v.push_back( 0xFC );                                   // parallelismType
	v.push_back( (BYTE)(0xFC | (info.nChromaFormat & 3)) );
	v.push_back( (BYTE)(0xF8 | ((info.nBitDepthLuma - 8) & 7)) );
	v.push_back( (BYTE)(0xF8 | ((info.nBitDepthChroma - 8) & 7)) );
	Put16( v, 0 );                                         // avgFrameRate
	v.push_back( (BYTE)((nSubLayers << 3) | (nNested << 2) | (nLen - 1)) );
	v.push_back( 3 );
	const std::vector<std::vector<BYTE>>* aArrays[3] = { &vVps, &vSps, &vPps };
	for ( BYTE t = 32; t <= 34; ++t ) {
		v.push_back( (BYTE)(0x80 | t) );
		Put16( v, (DWORD)aArrays[t - 32]->size() );
		Nals( *aArrays[t - 32] );
	}
	return v;
}

static void Rational( QWORD nNum, QWORD nDen, DWORD& nTimescale, DWORD& nDur )
{
	const QWORD g = std::gcd( nNum, nDen );
	nNum /= g;
	nDen /= g;
	if ( nNum < 10000 ) {
		// a multiple of 1000 keeps the timescale readable (15 fps -> 12000/800 instead of 10005/667)
		const QWORD l = std::lcm( nNum, (QWORD)1000 );
		const QWORD k = l / nNum * ((10000 + l - 1) / l);
		nNum *= k;
		nDen *= k;
	}
	if ( nNum > 0xFFFFFFFF || nDen > 0xFFFFFFFF )
		nTimescale = nDur = 0;
	else {
		nTimescale = (DWORD)nNum;
		nDur = (DWORD)nDen;
	}
}

// -------------------------------------------------------------------------------------------------------------------------

bool CMP4Writer::Repair( int hti )
{
	const int htiR = OSNodeCreate( hti, "Repair: no complete 'moov' box, the samples are searched in the media data" );
	auto Fail = [this, htiR]( const std::string& s ) { OSNodeCreateAlert( htiR, CIOService::EPRIORITY::EP_ERROR, s + "!" ); return false; };
	const QWORD nFile = GetReadFileSize();
	QWORD nBegin = 0, nEnd = nFile;
	const auto itMdat = std::find_if( m_vTop.begin(), m_vTop.end(), []( const InBox& b ) { return b.fcc == FCC('mdat'); } );
	if ( itMdat != m_vTop.end() ) {
		nBegin = itMdat->Payload();
		if ( std::next( itMdat ) != m_vTop.end() && itMdat->End() <= nFile ) // a complete box follows: the mdat size is right
			nEnd = itMdat->End();
	} else if ( !m_vTop.empty() )
		nBegin = std::min( m_vTop.back().End(), nFile );
	if ( nBegin >= nEnd )
		return Fail( "No media data" );
	OSNodeCreateValue( htiR, "Media data: " + ToString( nEnd - nBegin ) + " bytes at " + ToString( nBegin ) + (itMdat == m_vTop.end() ? " (no 'mdat' box)" : "") );

	RepairInfo r;
	if ( !Settings.sWriteRef.empty() ) {
		if ( !ReadReference( htiR, r ) )
			return false;
	} else { // the codec whose data has parameter sets: probe the beginning
		RepairInfo ra, rh;
		rh.bHevc = true;
		std::vector<Sample> va, vh;
		const QWORD nProbe = std::min( nEnd, nBegin + 16ull * 1024 * 1024 );
		if ( !ScanMdat( htiR, ra, nBegin, nProbe, va ) || !ScanMdat( htiR, rh, nBegin, nProbe, vh ) )
			return false;
		auto Bytes = []( const std::vector<Sample>& vs ) { QWORD n = 0; for ( const Sample& x : vs ) n += x.nSize; return n; };
		const bool bA = !ra.vSps.empty() && !ra.vPps.empty(), bH = !rh.vVps.empty() && !rh.vSps.empty() && !rh.vPps.empty();
		if ( !bA && !bH ) {
			const std::vector<Sample>& vBest = Bytes( va ) >= Bytes( vh ) ? va : vh; // a codec without parameter sets: many pictures, most of the data
			if ( vBest.size() < 5 || Bytes( vBest ) < (nProbe - nBegin) / 2 )
				return Fail( "No H.264/HEVC data found (other codecs can't be repaired yet)" );
			return Fail( "No parameter sets (SPS/PPS) in the stream: give a file of the same device and settings as reference with -wr<file>" );
		}
		r.bHevc = bH && (!bA || vh.size() > va.size());
	}
	const codec::EH26x e = r.bHevc ? codec::EH26x::Hevc : codec::EH26x::Avc;
	std::vector<Sample> v;
	if ( !ScanMdat( htiR, r, nBegin, nEnd, v ) )
		return Fail( "Read error" );
	if ( v.empty() )
		return Fail( std::string( "No " ) + codec::H26xName( e ) + " pictures found" );
	{
		QWORD nFound = 0;
		for ( const Sample& x : v )
			nFound += x.nSize;
		if ( nFound < (nEnd - nBegin) / 10 )
			return Fail( "Only " + ToString( nFound ) + " of " + ToString( nEnd - nBegin ) + " bytes of the media data are " + codec::H26xName( e ) + " pictures"
				+ (Settings.sWriteRef.empty() ? std::string() : ": check the reference file") );
	}

	// sample entry, size, frame rate
	codec::H26xInfo info;
	codec::CCodecOutput out;
	std::string sFrom;
	if ( !r.vEntry.empty() ) {
		if ( r.bHevc )
			codec::DecodeHvcC( std::span<const BYTE>( r.vConfig.data(), r.vConfig.size() ), out, &info );
		else
			codec::DecodeAvcC( std::span<const BYTE>( r.vConfig.data(), r.vConfig.size() ), out, &info );
		if ( !r.vSps.empty() && std::none_of( r.vSps.begin(), r.vSps.end(), [&r]( const std::vector<BYTE>& s ) {
				return std::find( r.vRefSps.begin(), r.vRefSps.end(), s ) != r.vRefSps.end(); } ) )
			OSNodeCreateAlert( htiR, CIOService::EPRIORITY::EP_WARNING, "The SPS in the stream differs from the reference: is the reference from the same device and settings?" );
		sFrom = "from the reference";
	} else {
		if ( r.vSps.empty() || r.vPps.empty() || (r.bHevc && r.vVps.empty()) )
			return Fail( "No parameter sets in the stream: give a file of the same device and settings as reference with -wr<file>" );
		codec::DecodeH26xNal( e, std::span<const BYTE>( r.vSps.front().data(), r.vSps.front().size() ), out, &info );
		if ( r.vSps.front().size() < (r.bHevc ? 15u : 4u) )
			return Fail( "Invalid SPS" );
		r.vConfig = BuildConfig( r.bHevc, r.nLen, r.vVps, r.vSps, r.vPps, info );
		sFrom = "from the parameter sets in the stream";
		if ( r.vSps.size() > 1 || r.vPps.size() > 1 )
			OSNodeCreateValue( htiR, ToString( (QWORD)r.vSps.size() ) + " different SPS, " + ToString( (QWORD)r.vPps.size() ) + " different PPS in the stream, all in the decoder configuration" );
	}
	r.nWidth = info.nWidth;
	r.nHeight = info.nHeight;
	r.nSarW = info.nSarW;
	r.nSarH = info.nSarH;
	if ( !r.vEntry.empty() && r.vEntry.size() >= 36 && (!r.nWidth || !r.nHeight) ) {
		r.nWidth = BE16( r.vEntry.data() + 32 );
		r.nHeight = BE16( r.vEntry.data() + 34 );
	}
	std::string sRate;
	if ( Settings.fSetVideoFPS > 0 ) {
		const double f = Settings.fSetVideoFPS, k = f * 1001.0 / 1000.0;
		if ( std::fabs( f - std::round( f ) ) > 0.001 && std::fabs( k - std::round( k ) ) < 0.002 )
			Rational( (QWORD)std::llround( k ) * 1000, 1001, r.nTimescale, r.nDur );
		else
			Rational( (QWORD)std::llround( f * 1000 ), 1000, r.nTimescale, r.nDur );
		sRate = "from -fv";
	} else if ( r.nRefTimescale && r.nRefDelta ) {
		r.nTimescale = r.nRefTimescale;
		r.nDur = r.nRefDelta;
		sRate = "from the reference";
	} else if ( info.nFpsNum && info.nFpsDen ) {
		Rational( info.nFpsNum, info.nFpsDen, r.nTimescale, r.nDur );
		sRate = "from the SPS timing info";
	}
	if ( !r.nTimescale || !r.nDur ) {
		Rational( 25, 1, r.nTimescale, r.nDur );
		sRate = "assumed";
		OSNodeCreateAlert( htiR, CIOService::EPRIORITY::EP_WARNING, "No frame rate known, 25 fps assumed: set it with -fv##.### or give a reference file with -wr<file>." );
	}
	PictureOrder( htiR, r, v );

	// report
	std::ostringstream s;
	s.setf( std::ios::fixed );
	s.precision( 3 );
	s << codec::H26xName( e ) << " " << sFrom << ", NAL length size " << r.nLen << ", " << r.nWidth << "x" << r.nHeight << ", "
		<< (double)r.nTimescale / r.nDur << " fps " << sRate << " (" << r.nDur << "/" << r.nTimescale << ")";
	OSNodeCreateValue( htiR, s.str() );
	QWORD nBytes = 0;
	for ( const Sample& x : v )
		nBytes += x.nSize;
	OSNodeCreateValue( htiR, "Found " + ToString( (QWORD)v.size() ) + " pictures (" + ToString( r.nKeys ) + " key frames), " + ToString( nBytes ) + " bytes, "
		+ Seconds( (QWORD)v.size() * r.nDur, r.nTimescale ) + (r.bReordered ? ", reordered (composition offsets from the picture order count)" : ", no reordering") );
	if ( r.nGaps )
		OSNodeCreateAlert( htiR, CIOService::EPRIORITY::EP_WARNING, ToString( r.nGapBytes ) + " bytes in " + ToString( r.nGaps ) + " gaps between the pictures skipped (audio or other data, not recovered yet)." );
	if ( r.nTailBytes )
		OSNodeCreateAlert( htiR, CIOService::EPRIORITY::EP_INFO, ToString( r.nTailBytes ) + " bytes at the end dropped (incomplete picture or data behind the last picture)." );
	if ( !v.front().bKey )
		OSNodeCreateAlert( htiR, CIOService::EPRIORITY::EP_WARNING, "The first picture is no key frame." );
	if ( r.nNoPicture )
		OSNodeCreateAlert( htiR, CIOService::EPRIORITY::EP_WARNING, ToString( r.nNoPicture ) + " access units without a decodable picture header." );
	if ( r.bReordered && r.nNoPoc )
		OSNodeCreateAlert( htiR, CIOService::EPRIORITY::EP_WARNING, ToString( r.nNoPoc ) + " pictures without a picture order count, their composition offset is 0." );

	// the skeleton goes through the normal path, the samples come from the scan
	BuildSkeleton( r );
	if ( !ParseMoov( htiR ) || m_vTracks.size() != 1 )
		return Fail( "Internal error: skeleton" );
	Track& t = m_vTracks.front();
	t.v = std::move( v );
	t.nBytes = nBytes;
	t.nKeyBitstream = (DWORD)(t.v.size() - r.nNoPicture);
	t.nKeyKept = (DWORD)r.nNoPicture;
	if ( std::none_of( m_vTop.begin(), m_vTop.end(), []( const InBox& b ) { return b.fcc == FCC('ftyp'); } ) ) {
		const size_t n = BoxBegin( m_vFtyp, FCC('ftyp') );
		PutFcc( m_vFtyp, FCC('isom') ); Put32( m_vFtyp, 0x200 );
		for ( FOURCC f : { FCC('isom'), FCC('iso2'), r.bHevc ? FCC('hvc1') : FCC('avc1'), FCC('mp41') } )
			PutFcc( m_vFtyp, f );
		BoxEnd( m_vFtyp, n );
	}
	return true;
}
