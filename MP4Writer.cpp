#include "helper.h"
#include "MP4Writer.h"
#include "RIFFParser.h" // FCC()
#include "CodecVideo.h"
#include <algorithm>
#include <climits>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <memory>
#include <sstream>

// see MP4Writer.h

// -------------------------------------------------------------------------------------------------------------------------
// big endian helpers (FOURCCs are stored in file order, as FCC() and FCCToString() expect)

static DWORD BE32( const BYTE* p ) { return ((DWORD)p[0] << 24) | ((DWORD)p[1] << 16) | ((DWORD)p[2] << 8) | p[3]; }
static QWORD BE64( const BYTE* p ) { return ((QWORD)BE32( p ) << 32) | BE32( p + 4 ); }
static FOURCC GetFcc( const BYTE* p ) { FOURCC f; memcpy( &f, p, 4 ); return f; }
static void Put32( std::vector<BYTE>& v, DWORD n ) { v.push_back( (BYTE)(n >> 24) ); v.push_back( (BYTE)(n >> 16) ); v.push_back( (BYTE)(n >> 8) ); v.push_back( (BYTE)n ); }
static void Put64( std::vector<BYTE>& v, QWORD n ) { Put32( v, (DWORD)(n >> 32) ); Put32( v, (DWORD)n ); }
static void PutFcc( std::vector<BYTE>& v, FOURCC fcc ) { const BYTE* p = (const BYTE*)&fcc; v.insert( v.end(), p, p + 4 ); }
static void Set32( std::vector<BYTE>& v, size_t nPos, DWORD n ) { v[nPos] = (BYTE)(n >> 24); v[nPos + 1] = (BYTE)(n >> 16); v[nPos + 2] = (BYTE)(n >> 8); v[nPos + 3] = (BYTE)n; }
static size_t BoxBegin( std::vector<BYTE>& v, FOURCC fcc ) { const size_t n = v.size(); Put32( v, 0 ); PutFcc( v, fcc ); return n; }
static size_t FullBoxBegin( std::vector<BYTE>& v, FOURCC fcc, BYTE nVersion, DWORD nFlags ) { const size_t n = BoxBegin( v, fcc ); Put32( v, ((DWORD)nVersion << 24) | (nFlags & 0xFFFFFF) ); return n; }
static void BoxEnd( std::vector<BYTE>& v, size_t nPos ) { Set32( v, nPos, (DWORD)(v.size() - nPos) ); }

static bool IsPrintableFcc( FOURCC fcc )
{
	const BYTE* p = (const BYTE*)&fcc;
	for ( int i = 0; i < 4; ++i )
		if ( p[i] < 0x20 || p[i] > 0x7E )
			return p[i] == 0xA9 && i == 0; // QuickTime '©xxx'
	return true;
}

static std::string Dur( QWORD n, DWORD nTimescale )
{
	if ( !nTimescale )
		return ToString( n );
	std::ostringstream s;
	s.setf( std::ios::fixed );
	s.precision( 3 );
	s << n << " (" << (double)n / nTimescale << " s)";
	return s.str();
}

static constexpr QWORD MAX_MOOV = 1024ull * 1024 * 1024;
static constexpr QWORD MAX_COPY_BOX = 64ull * 1024 * 1024; // other top level boxes are copied through memory
static constexpr DWORD KEY_HEAD = 16 * 1024;              // bytes read per video sample for the frame type

// -------------------------------------------------------------------------------------------------------------------------

CMP4Writer::CMP4Writer( CIOService& ioservice ) : CIOServiceHelper( ioservice )
{
}

std::vector<CMP4Writer::InBox> CMP4Writer::Children( const InBox& b, DWORD nSkip ) const
{
	std::vector<InBox> v;
	bool bBad = false;
	QWORD nPos = b.Payload() + nSkip;
	const QWORD nEnd = std::min<QWORD>( b.End(), m_vMoov.size() );
	while ( nPos + 8 <= nEnd ) {
		const BYTE* p = m_vMoov.data() + nPos;
		InBox c;
		c.fcc = GetFcc( p + 4 );
		c.nPos = nPos;
		c.nSize = BE32( p );
		if ( c.nSize == 1 ) {
			if ( nPos + 16 > nEnd )
				break;
			c.nSize = BE64( p + 8 );
			c.nHeader = 16;
		} else if ( c.nSize == 0 )
			c.nSize = nEnd - nPos;
		if ( c.nSize < c.nHeader || c.nSize > nEnd - nPos ) {
			bBad = true;
			break;
		}
		v.push_back( c );
		nPos += c.nSize;
	}
	if ( bBad || (nPos < nEnd && !(nEnd - nPos == 4 && BE32( m_vMoov.data() + nPos ) == 0)) ) // QuickTime: a 32 bit 0 terminator is allowed
		++m_nBadBoxes;
	return v;
}

const CMP4Writer::InBox* CMP4Writer::Child( const std::vector<InBox>& v, FOURCC fcc ) const
{
	for ( const InBox& b : v )
		if ( b.fcc == fcc )
			return &b;
	return nullptr;
}

// -------------------------------------------------------------------------------------------------------------------------
// reading the input

bool CMP4Writer::ReadTopLevel( int hti, bool bQuiet )
{
	const QWORD nFileSize = GetReadFileSize();
	QWORD nPos = 0;
	while ( nPos + 8 <= nFileSize ) {
		BYTE h[16];
		if ( !SetReadPos( nPos ) || !ReadN( h, 8 ) )
			return false;
		InBox b;
		b.fcc = GetFcc( h + 4 );
		b.nPos = nPos;
		b.nSize = BE32( h );
		if ( b.nSize == 1 ) {
			if ( !ReadN( h + 8, 8 ) )
				break;
			b.nSize = BE64( h + 8 );
			b.nHeader = 16;
		} else if ( b.nSize == 0 )
			b.nSize = nFileSize - nPos;
		if ( !IsPrintableFcc( b.fcc ) || b.nSize < b.nHeader ) {
			if ( !bQuiet )
				OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_WARNING, "No valid box at " + ToString( nPos ) + ", the rest of the file (" + ToString( nFileSize - nPos ) + " bytes) is ignored." );
			break;
		}
		m_vTop.push_back( b );
		if ( b.nSize > nFileSize - nPos ) {
			if ( !bQuiet )
				OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_WARNING, "Box " + FCCToString( b.fcc ) + " at " + ToString( nPos ) + " exceeds the end of the file by " + ToString( b.nSize - (nFileSize - nPos) ) + " bytes." );
			break;
		}
		nPos += b.nSize;
	}
	return true;
}

bool CMP4Writer::ReadMoov( int hti )
{
	const InBox* pMoov = nullptr;
	for ( const InBox& b : m_vTop ) {
		if ( b.fcc == FCC('moof') || b.fcc == FCC('mfra') || b.fcc == FCC('styp') ) {
			OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Fragmented files ('moof') can't be rewritten yet!" );
			return false;
		}
		if ( b.fcc == FCC('moov') ) {
			if ( pMoov ) {
				OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "More than one 'moov' box!" );
				return false;
			}
			pMoov = &b;
		}
	}
	if ( !pMoov ) {
		OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "No 'moov' box, the file can't be rewritten (repairing comes later)!" );
		return false;
	}
	if ( pMoov->nSize > MAX_MOOV || pMoov->End() > GetReadFileSize() ) {
		OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "'moov' box too large or truncated!" );
		return false;
	}
	m_vMoov.resize( (size_t)pMoov->nSize );
	if ( !SetReadPos( pMoov->nPos ) || !ReadN( m_vMoov.data(), (DWORD)pMoov->nSize ) )
		return false;
	m_moov = *pMoov;
	m_moov.nPos = 0;
	return ParseMoov( hti );
}

// mvhd and the tracks of m_vMoov (the input moov or the skeleton of a repair)
bool CMP4Writer::ParseMoov( int hti )
{
	for ( const InBox& c : Children( m_moov ) ) {
		const BYTE* p = m_vMoov.data() + c.Payload();
		if ( c.fcc == FCC('mvhd') && c.nSize >= c.nHeader + 32 ) {
			const bool b1 = p[0] == 1 && c.nSize >= c.nHeader + 36;
			m_nMovieTimescale = BE32( p + (b1 ? 20 : 12) );
			m_nMvhdOld = b1 ? BE64( p + 24 ) : BE32( p + 16 );
			m_nNextTrackID = BE32( m_vMoov.data() + c.End() - 4 );
		} else if ( c.fcc == FCC('mvex') ) {
			OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Fragmented files ('mvex') can't be rewritten yet!" );
			return false;
		} else if ( c.fcc == FCC('trak') ) {
			m_vTracks.emplace_back();
			if ( !ReadTrack( hti, c, m_vTracks.back() ) )
				return false;
		}
	}
	if ( m_nBadBoxes )
		OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_WARNING, ToString( (QWORD)m_nBadBoxes ) + " invalid box sizes inside 'moov', the boxes behind them are not copied!" );
	if ( !m_nMovieTimescale ) {
		OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "No valid 'mvhd' box!" );
		return false;
	}
	if ( m_vTracks.empty() ) {
		OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "No tracks!" );
		return false;
	}
	return true;
}

bool CMP4Writer::ReadTrack( int hti, const InBox& trak, Track& t )
{
	t.trak = trak;
	const std::string sT = "Track " + ToString( (QWORD)m_vTracks.size() );
	for ( const InBox& c : Children( trak ) ) {
		const BYTE* p = m_vMoov.data() + c.Payload();
		if ( c.fcc == FCC('tkhd') && c.nSize >= c.nHeader + 24 ) {
			const bool b1 = p[0] == 1 && c.nSize >= c.nHeader + 36;
			t.nID = BE32( p + (b1 ? 20 : 12) );
			t.nOldTkhd = b1 ? BE64( p + 28 ) : BE32( p + 20 );
		} else if ( c.fcc == FCC('edts') ) {
			const std::vector<InBox> e = Children( c );
			const InBox* pElst = Child( e, FCC('elst') );
			if ( !pElst || pElst->nSize < pElst->nHeader + 8 )
				continue;
			const BYTE* q = m_vMoov.data() + pElst->Payload();
			t.bElst = true;
			t.nElstVersion = q[0];
			const DWORD nCount = BE32( q + 4 );
			const DWORD nEntry = t.nElstVersion == 1 ? 20 : 12;
			if ( (QWORD)nCount * nEntry > pElst->nSize - pElst->nHeader - 8 || e.size() != 1 ) {
				t.bEditsKept = true; // unusual: kept as it is
				continue;
			}
			for ( DWORD i = 0; i < nCount; ++i, q += nEntry ) {
				Edit ed;
				if ( t.nElstVersion == 1 ) {
					ed.nDur = BE64( q + 8 );
					ed.nTime = (long long)BE64( q + 16 );
					ed.nRate = BE32( q + 24 );
				} else {
					ed.nDur = BE32( q + 8 );
					ed.nTime = (int)BE32( q + 12 );
					ed.nRate = BE32( q + 16 );
				}
				t.vEdits.push_back( ed );
			}
		} else if ( c.fcc == FCC('mdia') ) {
			for ( const InBox& m : Children( c ) ) {
				const BYTE* q = m_vMoov.data() + m.Payload();
				if ( m.fcc == FCC('mdhd') && m.nSize >= m.nHeader + 20 ) {
					const bool b1 = q[0] == 1 && m.nSize >= m.nHeader + 32;
					t.nTimescale = BE32( q + (b1 ? 20 : 12) );
					t.nOldMdhd = b1 ? BE64( q + 24 ) : BE32( q + 16 );
				} else if ( m.fcc == FCC('hdlr') && m.nSize >= m.nHeader + 12 )
					t.fccHandler = GetFcc( q + 8 );
				else if ( m.fcc == FCC('minf') ) {
					for ( const InBox& n : Children( m ) ) {
						if ( n.fcc == FCC('stbl') )
							t.stbl = n;
						else if ( n.fcc == FCC('dinf') ) {
							for ( const InBox& d : Children( n ) ) {
								if ( d.fcc != FCC('dref') )
									continue;
								for ( const InBox& r : Children( d, 8 ) ) {
									if ( r.nSize < r.nHeader + 4 || (m_vMoov[(size_t)r.Payload() + 3] & 1) == 0 ) {
										OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, sT + ": external data reference " + FCCToString( r.fcc ) + ", the file can't be rewritten!" );
										return false;
									}
								}
							}
						}
					}
				}
			}
		}
	}
	if ( !t.stbl.fcc ) {
		OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, sT + ": no sample table ('stbl')!" );
		return false;
	}
	if ( !t.nTimescale ) {
		OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, sT + ": no valid 'mdhd' (timescale)!" );
		return false;
	}
	if ( m_bRepair ) { // the samples come from the mdat scan
		for ( const InBox& c : Children( t.stbl ) )
			if ( c.fcc == FCC('stsd') && c.nSize >= c.nHeader + 16 ) {
				t.stsd = c;
				t.fccEntry = GetFcc( m_vMoov.data() + c.Payload() + 12 );
			}
		return true;
	}
	return ReadSampleTable( hti, t );
}

bool CMP4Writer::ReadSampleTable( int hti, Track& t )
{
	const std::string sT = "Track " + ToString( (QWORD)m_vTracks.size() ) + " (ID " + ToString( (QWORD)t.nID ) + ")";
	auto Fail = [&]( const std::string& s ) { OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, sT + ": " + s + "!" ); return false; };
	std::vector<DWORD> vSizes;
	std::vector<QWORD> vChunks;
	struct Stsc { DWORD nFirst, nCount, nDesc; };
	std::vector<Stsc> vStsc;
	const InBox *pStts = nullptr, *pCtts = nullptr, *pStss = nullptr;
	const std::vector<InBox> vKids = Children( t.stbl ); // the pointers above point into it
	for ( const InBox& c : vKids ) {
		const BYTE* p = m_vMoov.data() + c.Payload();
		const QWORD nLen = c.nSize - c.nHeader;
		switch ( c.fcc ) {
		case FCC('stsd'):
			t.stsd = c;
			if ( nLen >= 16 )
				t.fccEntry = GetFcc( p + 12 );
			break;
		case FCC('stts'): pStts = &c; break;
		case FCC('ctts'): pCtts = &c; break;
		case FCC('stss'): pStss = &c; break;
		case FCC('stsz'): {
			if ( nLen < 12 )
				return Fail( "invalid 'stsz'" );
			const DWORD nConst = BE32( p + 4 ), nCount = BE32( p + 8 );
			if ( !nConst && (QWORD)nCount * 4 > nLen - 12 )
				return Fail( "'stsz' too short" );
			vSizes.resize( nCount );
			for ( DWORD i = 0; i < nCount; ++i )
				vSizes[i] = nConst ? nConst : BE32( p + 12 + 4ull * i );
			break; }
		case FCC('stz2'): {
			if ( nLen < 12 )
				return Fail( "invalid 'stz2'" );
			const BYTE nField = p[7];
			const DWORD nCount = BE32( p + 8 );
			if ( (nField != 4 && nField != 8 && nField != 16) || ((QWORD)nCount * nField + 7) / 8 > nLen - 12 )
				return Fail( "invalid 'stz2'" );
			vSizes.resize( nCount );
			for ( DWORD i = 0; i < nCount; ++i )
				vSizes[i] = nField == 16 ? (DWORD)(p[12 + 2 * i] << 8 | p[13 + 2 * i]) : nField == 8 ? p[12 + i] : (i & 1) ? (p[12 + i / 2] & 0x0F) : (p[12 + i / 2] >> 4);
			break; }
		case FCC('stco'): case FCC('co64'): {
			if ( nLen < 8 )
				return Fail( "invalid chunk offset table" );
			const DWORD nCount = BE32( p + 4 );
			const DWORD nW = c.fcc == FCC('co64') ? 8 : 4;
			if ( (QWORD)nCount * nW > nLen - 8 )
				return Fail( "chunk offset table too short" );
			vChunks.resize( nCount );
			for ( DWORD i = 0; i < nCount; ++i )
				vChunks[i] = nW == 8 ? BE64( p + 8 + 8ull * i ) : BE32( p + 8 + 4ull * i );
			break; }
		case FCC('stsc'): {
			if ( nLen < 8 )
				return Fail( "invalid 'stsc'" );
			const DWORD nCount = BE32( p + 4 );
			if ( (QWORD)nCount * 12 > nLen - 8 )
				return Fail( "'stsc' too short" );
			for ( DWORD i = 0; i < nCount; ++i )
				vStsc.push_back( { BE32( p + 8 + 12ull * i ), BE32( p + 12 + 12ull * i ), BE32( p + 16 + 12ull * i ) } );
			break; }
		case FCC('saio'): case FCC('saiz'):
			return Fail( "auxiliary information with file offsets ('saio', encrypted samples) can't be rewritten yet" );
		default:
			break;
		}
	}
	if ( !t.stsd.fcc )
		return Fail( "no 'stsd'" );
	if ( !std::any_of( vKids.begin(), vKids.end(), []( const InBox& b ) { return b.fcc == FCC('stsz') || b.fcc == FCC('stz2'); } ) )
		return Fail( "no sample sizes ('stsz'/'stz2')" );
	// sample positions from stsc/stco/stsz
	const size_t nSamples = vSizes.size();
	t.v.resize( nSamples );
	size_t k = 0;
	for ( size_t i = 0; i < vStsc.size() && k < nSamples; ++i ) {
		const DWORD nFirst = vStsc[i].nFirst;
		if ( nFirst == 0 || (i > 0 && nFirst <= vStsc[i - 1].nFirst) )
			return Fail( "'stsc' not ascending" );
		const QWORD nLast = i + 1 < vStsc.size() ? (QWORD)vStsc[i + 1].nFirst - 1 : vChunks.size();
		for ( QWORD c = nFirst; c <= nLast && c <= vChunks.size() && k < nSamples; ++c ) {
			QWORD nOff = vChunks[(size_t)c - 1];
			for ( DWORD s = 0; s < vStsc[i].nCount && k < nSamples; ++s, ++k ) {
				t.v[k] = { nOff, vSizes[k], 0, 0, vStsc[i].nDesc, true, true };
				nOff += vSizes[k];
			}
		}
	}
	if ( k < nSamples )
		return Fail( "'stsc'/'stco' describe only " + ToString( (QWORD)k ) + " of " + ToString( (QWORD)nSamples ) + " samples" );
	// times
	if ( pStts && pStts->nSize >= pStts->nHeader + 8 ) {
		const BYTE* p = m_vMoov.data() + pStts->Payload();
		const DWORD nCount = BE32( p + 4 );
		size_t s = 0;
		for ( DWORD i = 0; i < nCount && 8 + 8ull * (i + 1) <= pStts->nSize - pStts->nHeader; ++i )
			for ( DWORD n = BE32( p + 8 + 8ull * i ), d = BE32( p + 12 + 8ull * i ); n && s < nSamples; --n )
				t.v[s++].nDur = d;
		if ( s < nSamples )
			OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_WARNING, sT + ": 'stts' covers only " + ToString( (QWORD)s ) + " of " + ToString( (QWORD)nSamples ) + " samples, the others get the duration 0." );
	} else if ( nSamples )
		return Fail( "no 'stts'" );
	if ( pCtts && pCtts->nSize >= pCtts->nHeader + 8 ) {
		const BYTE* p = m_vMoov.data() + pCtts->Payload();
		const DWORD nCount = BE32( p + 4 );
		size_t s = 0;
		for ( DWORD i = 0; i < nCount && 8 + 8ull * (i + 1) <= pCtts->nSize - pCtts->nHeader; ++i )
			for ( DWORD n = BE32( p + 8 + 8ull * i ); n && s < nSamples; --n )
				t.v[s++].nCto = (int)BE32( p + 12 + 8ull * i ); // version 0 is often written signed
		t.bCtts = true;
	}
	if ( pStss && pStss->nSize >= pStss->nHeader + 8 ) {
		const BYTE* p = m_vMoov.data() + pStss->Payload();
		const DWORD nCount = BE32( p + 4 );
		for ( Sample& s : t.v )
			s.bKey = s.bOldKey = false;
		for ( DWORD i = 0; i < nCount && 8 + 4ull * (i + 1) <= pStss->nSize - pStss->nHeader; ++i ) {
			const DWORD n = BE32( p + 8 + 4ull * i );
			if ( n >= 1 && n <= nSamples )
				t.v[n - 1].bKey = t.v[n - 1].bOldKey = true;
		}
	}
	// samples behind the end of the file (cut recording): this and all following samples of the track are dropped
	const QWORD nFileSize = GetReadFileSize();
	for ( size_t i = 0; i < t.v.size(); ++i )
		if ( t.v[i].nSrc > nFileSize || t.v[i].nSize > nFileSize - t.v[i].nSrc ) {
			t.nDropped = t.v.size() - i;
			t.v.resize( i );
			break;
		}
	for ( const Sample& s : t.v )
		t.nBytes += s.nSize;
	return true;
}

void CMP4Writer::AnalyseKeyFrames( int hti, Track& t )
{
	if ( t.fccHandler != FCC('vide') || t.v.empty() )
		return;
	const codec::EVideo e = codec::VideoFromIsoEntry( t.fccEntry );
	std::unique_ptr<codec::CVideoStream> s = codec::CreateVideoStream( e );
	if ( !s )
		return;
	s->SetFourCC( t.fccEntry );
	// decoder configuration from the first sample entry: VisualSampleEntry header (8 + 78 bytes), then the boxes
	const BYTE* p = m_vMoov.data() + t.stsd.Payload();
	if ( t.stsd.nSize >= t.stsd.nHeader + 16 ) {
		InBox entry;
		entry.fcc = t.fccEntry;
		entry.nPos = t.stsd.Payload() + 8;
		entry.nSize = std::min<QWORD>( BE32( p + 8 ), t.stsd.End() - entry.nPos );
		if ( entry.nSize >= 86 )
			for ( const InBox& c : Children( entry, 78 ) ) {
				const BYTE* q = m_vMoov.data() + c.Payload();
				const size_t n = (size_t)(c.nSize - c.nHeader);
				size_t nSkip = (size_t)-1;
				if ( c.fcc == FCC('avcC') || c.fcc == FCC('hvcC') || c.fcc == FCC('av1C') || c.fcc == FCC('vpcC') )
					nSkip = 0;
				else if ( c.fcc == FCC('vvcC') )
					nSkip = 4;
				else if ( c.fcc == FCC('dvc1') )
					nSkip = 7;
				if ( nSkip != (size_t)-1 && n > nSkip ) {
					s->Config( std::span<const BYTE>( q + nSkip, n - nSkip ), nullptr );
					break;
				}
			}
	}
	std::vector<BYTE> head( codec::VIDEO_FRAME_HEAD ), tail( codec::VIDEO_FRAME_TAIL );
	for ( Sample& x : t.v ) {
		DWORD nHead = std::min( x.nSize, KEY_HEAD );
		if ( !SetReadPos( x.nSrc ) || !ReadN( head.data(), nHead ) )
			break;
		codec::VideoFrame f = s->Frame( std::span<const BYTE>( head.data(), nHead ), x.bOldKey ? 1 : 0, nullptr, nHead < x.nSize ? x.nSize : 0 );
		if ( !f.bPicture && nHead < x.nSize ) { // the picture header is further inside: beginning and end of the sample
			nHead = std::min<DWORD>( x.nSize, codec::VIDEO_FRAME_HEAD );
			const DWORD nTail = x.nSize > nHead ? std::min<DWORD>( codec::VIDEO_FRAME_TAIL, x.nSize - nHead ) : 0;
			if ( !SetReadPos( x.nSrc ) || !ReadN( head.data(), nHead ) || (nTail && (!SetReadPos( x.nSrc + x.nSize - nTail ) || !ReadN( tail.data(), nTail ))) )
				break;
			f = s->Frame( std::span<const BYTE>( head.data(), nHead ), x.bOldKey ? 1 : 0, nullptr, nHead < x.nSize ? x.nSize : 0, std::span<const BYTE>( tail.data(), nTail ) );
		}
		if ( f.bPicture ) {
			x.bKey = f.bKey;
			++t.nKeyBitstream;
		} else
			++t.nKeyKept;
		if ( x.bKey != x.bOldKey )
			++t.nKeyChanged;
	}
	(void)hti;
}

// -------------------------------------------------------------------------------------------------------------------------
// durations and layout

void CMP4Writer::ComputeDurations( Track& t )
{
	QWORD nDts = 0;
	long long nMinCts = LLONG_MAX, nMaxEnd = 0;
	for ( const Sample& s : t.v ) {
		const long long nCts = (long long)nDts + s.nCto;
		nMinCts = std::min( nMinCts, nCts );
		nMaxEnd = std::max( nMaxEnd, nCts + (long long)s.nDur );
		nDts += s.nDur;
	}
	t.nMdhd = nDts;
	auto ToMovie = [this, &t]( QWORD n ) { return (QWORD)(((long double)n * m_nMovieTimescale) / t.nTimescale + 0.5L); };
	if ( t.bElst && !t.bEditsKept && !t.vEdits.empty() ) {
		// one media edit (normal speed) as the last entry, optionally behind empty edits: shortened if it reaches beyond the end
		// of the media (cut file); shorter edits are intended (encoder delay and padding of audio) and kept
		size_t nMedia = 0, nLast = 0;
		for ( size_t i = 0; i < t.vEdits.size(); ++i )
			if ( t.vEdits[i].nTime != -1 ) {
				++nMedia;
				nLast = i;
			}
		if ( nMedia == 1 && nLast + 1 == t.vEdits.size() && t.vEdits[nLast].nRate == 0x00010000 && !t.v.empty() && nMaxEnd > t.vEdits[nLast].nTime )
			t.vEdits[nLast].nDur = std::min( t.vEdits[nLast].nDur ? t.vEdits[nLast].nDur : ULLONG_MAX, ToMovie( (QWORD)(nMaxEnd - t.vEdits[nLast].nTime) ) );
		else if ( nMedia > 1 || (nMedia == 1 && t.vEdits[nLast].nRate != 0x00010000) )
			t.bEditsKept = true; // several media edits, other speeds: the author's intention is kept
	}
	if ( t.bElst && !t.bEditsKept ) {
		t.nTkhd = 0;
		for ( const Edit& e : t.vEdits )
			t.nTkhd += e.nDur;
	} else if ( t.bElst ) // kept edits: the original track duration
		t.nTkhd = t.nOldTkhd;
	else
		t.nTkhd = ToMovie( t.nMdhd );
	(void)nMinCts;
}

void CMP4Writer::PlanChunks()
{
	const double dChunk = std::max<DWORD>( 1, Settings.nWriteInterleave ) / 10.0;
	std::vector<Chunk> vAll;
	for ( size_t ti = 0; ti < m_vTracks.size(); ++ti ) {
		const Track& t = m_vTracks[ti];
		const QWORD nLimit = std::max<QWORD>( 1, (QWORD)(dChunk * t.nTimescale) );
		QWORD nDts = 0;
		Chunk c = { ti, 0, 0, 0, 0 };
		QWORD nBytes = 0;
		for ( size_t i = 0; i < t.v.size(); ++i ) {
			const Sample& s = t.v[i];
			if ( c.nCount && (s.nDesc != t.v[c.nFirst].nDesc || nDts - c.nDts >= nLimit || c.nCount >= 4096 || nBytes + s.nSize > 32u * 1024 * 1024) ) {
				vAll.push_back( c );
				c = { ti, i, 0, 0, nDts };
				nBytes = 0;
			}
			if ( !c.nCount ) {
				c.nFirst = i;
				c.nDts = nDts;
			}
			++c.nCount;
			nBytes += s.nSize;
			nDts += s.nDur;
		}
		if ( c.nCount )
			vAll.push_back( c );
	}
	// interleaved by decoding time; equal times: track order
	std::stable_sort( vAll.begin(), vAll.end(), [this]( const Chunk& a, const Chunk& b ) {
		const long double da = (long double)a.nDts / m_vTracks[a.nTrack].nTimescale, db = (long double)b.nDts / m_vTracks[b.nTrack].nTimescale;
		return da != db ? da < db : a.nTrack < b.nTrack;
	} );
	m_vChunks = std::move( vAll );
	for ( Track& t : m_vTracks )
		t.vChunks.clear();
	for ( size_t i = 0; i < m_vChunks.size(); ++i )
		m_vTracks[m_vChunks[i].nTrack].vChunks.push_back( i );
}

// -------------------------------------------------------------------------------------------------------------------------
// box generation

void CMP4Writer::EmitRaw( std::vector<BYTE>& v, const InBox& b ) const
{
	v.insert( v.end(), m_vMoov.begin() + (ptrdiff_t)b.nPos, m_vMoov.begin() + (ptrdiff_t)b.End() );
}

// mvhd/tkhd/mdhd: creation and modification time, then timescale (tkhd: track_ID, reserved), duration; the rest is kept
static void EmitTimeBox( std::vector<BYTE>& v, const BYTE* pBox, size_t nHeader, size_t nSize, bool bTkhd, QWORD nNewDur, DWORD nNextTrackID )
{
	const BYTE* p = pBox + nHeader;
	const BYTE nVer = p[0];
	const DWORD nFlags = BE32( p ) & 0xFFFFFF;
	QWORD nCreation, nModification;
	DWORD nX, nReserved = 0;
	size_t q;
	if ( nVer == 1 ) {
		nCreation = BE64( p + 4 ); nModification = BE64( p + 12 ); nX = BE32( p + 20 ); q = 24;
		if ( bTkhd ) { nReserved = BE32( p + q ); q += 4; }
		q += 8;
	} else {
		nCreation = BE32( p + 4 ); nModification = BE32( p + 8 ); nX = BE32( p + 12 ); q = 16;
		if ( bTkhd ) { nReserved = BE32( p + q ); q += 4; }
		q += 4;
	}
	const BYTE nNewVer = (nVer == 1 || nNewDur > 0xFFFFFFFF) ? 1 : 0;
	const FOURCC fcc = GetFcc( pBox + 4 );
	const size_t n = FullBoxBegin( v, fcc, nNewVer, nFlags );
	if ( nNewVer == 1 ) { Put64( v, nCreation ); Put64( v, nModification ); } else { Put32( v, (DWORD)nCreation ); Put32( v, (DWORD)nModification ); }
	Put32( v, nX );
	if ( bTkhd )
		Put32( v, nReserved );
	if ( nNewVer == 1 ) Put64( v, nNewDur ); else Put32( v, (DWORD)nNewDur );
	v.insert( v.end(), p + q, pBox + nSize );
	if ( nNextTrackID ) // mvhd: next_track_ID is the last field
		Set32( v, v.size() - 4, nNextTrackID );
	BoxEnd( v, n );
}

void CMP4Writer::EmitMvhd( std::vector<BYTE>& v, const InBox& b ) const
{
	if ( b.nSize < b.nHeader + 100 ) {
		EmitRaw( v, b );
		return;
	}
	DWORD nMaxID = 0;
	for ( const Track& t : m_vTracks )
		nMaxID = std::max( nMaxID, t.nID );
	EmitTimeBox( v, m_vMoov.data() + b.nPos, b.nHeader, (size_t)b.nSize, false, m_nMvhd, std::max( m_nNextTrackID, nMaxID + 1 ) );
}

void CMP4Writer::EmitTkhd( std::vector<BYTE>& v, const InBox& b, const Track& t ) const
{
	if ( b.nSize < b.nHeader + 84 ) {
		EmitRaw( v, b );
		return;
	}
	EmitTimeBox( v, m_vMoov.data() + b.nPos, b.nHeader, (size_t)b.nSize, true, t.nTkhd, 0 );
}

void CMP4Writer::EmitMdhd( std::vector<BYTE>& v, const InBox& b, const Track& t ) const
{
	if ( b.nSize < b.nHeader + 24 ) {
		EmitRaw( v, b );
		return;
	}
	EmitTimeBox( v, m_vMoov.data() + b.nPos, b.nHeader, (size_t)b.nSize, false, t.nMdhd, 0 );
}

void CMP4Writer::EmitElst( std::vector<BYTE>& v, const Track& t ) const
{
	bool b1 = t.nElstVersion == 1;
	for ( const Edit& e : t.vEdits )
		if ( e.nDur > 0xFFFFFFFF || e.nTime > INT_MAX || e.nTime < INT_MIN )
			b1 = true;
	const size_t n = FullBoxBegin( v, FCC('elst'), b1 ? 1 : 0, 0 );
	Put32( v, (DWORD)t.vEdits.size() );
	for ( const Edit& e : t.vEdits ) {
		if ( b1 ) { Put64( v, e.nDur ); Put64( v, (QWORD)e.nTime ); } else { Put32( v, (DWORD)e.nDur ); Put32( v, (DWORD)(int)e.nTime ); }
		Put32( v, e.nRate );
	}
	BoxEnd( v, n );
}

// per sample tables for the first nSamples samples: sdtp (one byte per sample), sbgp (run lengths), stps (sample numbers)
void CMP4Writer::EmitCut( std::vector<BYTE>& v, const InBox& b, size_t nSamples ) const
{
	const BYTE* p = m_vMoov.data() + b.Payload();
	const size_t nLen = (size_t)(b.nSize - b.nHeader);
	if ( nLen < 4 )
		return;
	const size_t n = BoxBegin( v, b.fcc );
	if ( b.fcc == FCC('sdtp') )
		v.insert( v.end(), p, p + 4 + std::min( nSamples, nLen - 4 ) );
	else if ( b.fcc == FCC('sbgp') ) {
		const size_t nHead = p[0] == 1 ? 12 : 8; // grouping_type, version 1: grouping_type_parameter
		if ( nLen < nHead + 4 ) {
			v.resize( n );
			return;
		}
		v.insert( v.end(), p, p + nHead );
		const size_t nCountPos = v.size();
		Put32( v, 0 );
		const DWORD nCount = BE32( p + nHead );
		DWORD nEntries = 0;
		size_t nLeft = nSamples;
		for ( DWORD i = 0; i < nCount && nLeft && nHead + 4 + 8ull * (i + 1) <= nLen; ++i ) {
			const DWORD k = (DWORD)std::min<size_t>( BE32( p + nHead + 4 + 8ull * i ), nLeft );
			Put32( v, k );
			Put32( v, BE32( p + nHead + 8 + 8ull * i ) );
			nLeft -= k;
			++nEntries;
		}
		Set32( v, nCountPos, nEntries );
	} else { // stps
		v.insert( v.end(), p, p + 4 );
		const size_t nCountPos = v.size();
		Put32( v, 0 );
		DWORD nEntries = 0;
		for ( DWORD i = 0; nLen >= 8 && i < BE32( p + 4 ) && 8 + 4ull * (i + 1) <= nLen; ++i )
			if ( BE32( p + 8 + 4ull * i ) <= nSamples ) {
				Put32( v, BE32( p + 8 + 4ull * i ) );
				++nEntries;
			}
		Set32( v, nCountPos, nEntries );
	}
	BoxEnd( v, n );
}

void CMP4Writer::EmitStbl( std::vector<BYTE>& v, const Track& t, bool bCo64 ) const
{
	const size_t nStbl = BoxBegin( v, FCC('stbl') );
	EmitRaw( v, t.stsd );
	// stts
	{
		size_t n = FullBoxBegin( v, FCC('stts'), 0, 0 ), nCountPos = v.size();
		Put32( v, 0 );
		DWORD nEntries = 0;
		for ( size_t i = 0; i < t.v.size(); ) {
			size_t j = i + 1;
			while ( j < t.v.size() && t.v[j].nDur == t.v[i].nDur && j - i < 0xFFFFFFFF )
				++j;
			Put32( v, (DWORD)(j - i) );
			Put32( v, t.v[i].nDur );
			++nEntries;
			i = j;
		}
		Set32( v, nCountPos, nEntries );
		BoxEnd( v, n );
	}
	// ctts, cslg
	bool bCto = false, bNeg = false;
	long long nMinCto = 0, nMaxCto = 0, nMinCts = LLONG_MAX, nMaxEnd = LLONG_MIN;
	{
		QWORD nDts = 0;
		for ( const Sample& s : t.v ) {
			bCto |= s.nCto != 0;
			bNeg |= s.nCto < 0;
			nMinCto = std::min( nMinCto, s.nCto );
			nMaxCto = std::max( nMaxCto, s.nCto );
			nMinCts = std::min( nMinCts, (long long)nDts + s.nCto );
			nMaxEnd = std::max( nMaxEnd, (long long)nDts + s.nCto + s.nDur );
			nDts += s.nDur;
		}
	}
	if ( bCto ) {
		size_t n = FullBoxBegin( v, FCC('ctts'), bNeg ? 1 : 0, 0 ), nCountPos = v.size();
		Put32( v, 0 );
		DWORD nEntries = 0;
		for ( size_t i = 0; i < t.v.size(); ) {
			size_t j = i + 1;
			while ( j < t.v.size() && t.v[j].nCto == t.v[i].nCto )
				++j;
			Put32( v, (DWORD)(j - i) );
			Put32( v, (DWORD)(int)t.v[i].nCto );
			++nEntries;
			i = j;
		}
		Set32( v, nCountPos, nEntries );
		BoxEnd( v, n );
		if ( bNeg ) { // composition to decode timeline mapping
			const long long a[5] = { std::max( 0LL, -nMinCto ), nMinCto, nMaxCto, nMinCts, nMaxEnd };
			bool b1 = false;
			for ( long long x : a )
				b1 |= x > INT_MAX || x < INT_MIN;
			n = FullBoxBegin( v, FCC('cslg'), b1 ? 1 : 0, 0 );
			for ( long long x : a )
				if ( b1 ) Put64( v, (QWORD)x ); else Put32( v, (DWORD)(int)x );
			BoxEnd( v, n );
		}
	}
	// stss (missing: all samples are sync samples)
	if ( std::any_of( t.v.begin(), t.v.end(), []( const Sample& s ) { return !s.bKey; } ) ) {
		size_t n = FullBoxBegin( v, FCC('stss'), 0, 0 ), nCountPos = v.size();
		Put32( v, 0 );
		DWORD nEntries = 0;
		for ( size_t i = 0; i < t.v.size(); ++i )
			if ( t.v[i].bKey ) {
				Put32( v, (DWORD)(i + 1) );
				++nEntries;
			}
		Set32( v, nCountPos, nEntries );
		BoxEnd( v, n );
	}
	// stsc
	{
		size_t n = FullBoxBegin( v, FCC('stsc'), 0, 0 ), nCountPos = v.size();
		Put32( v, 0 );
		DWORD nEntries = 0;
		size_t nPrevCount = 0;
		DWORD nPrevDesc = 0;
		for ( size_t i = 0; i < t.vChunks.size(); ++i ) {
			const Chunk& c = m_vChunks[t.vChunks[i]];
			const DWORD nDesc = t.v[c.nFirst].nDesc;
			if ( i == 0 || c.nCount != nPrevCount || nDesc != nPrevDesc ) {
				Put32( v, (DWORD)(i + 1) );
				Put32( v, (DWORD)c.nCount );
				Put32( v, nDesc );
				++nEntries;
				nPrevCount = c.nCount;
				nPrevDesc = nDesc;
			}
		}
		Set32( v, nCountPos, nEntries );
		BoxEnd( v, n );
	}
	// stsz
	{
		const size_t n = FullBoxBegin( v, FCC('stsz'), 0, 0 );
		const bool bConst = !t.v.empty() && std::all_of( t.v.begin(), t.v.end(), [&t]( const Sample& s ) { return s.nSize == t.v[0].nSize; } );
		Put32( v, bConst ? t.v[0].nSize : 0 );
		Put32( v, (DWORD)t.v.size() );
		if ( !bConst )
			for ( const Sample& s : t.v )
				Put32( v, s.nSize );
		BoxEnd( v, n );
	}
	// stco/co64
	{
		const size_t n = FullBoxBegin( v, bCo64 ? FCC('co64') : FCC('stco'), 0, 0 );
		Put32( v, (DWORD)t.vChunks.size() );
		for ( size_t i : t.vChunks )
			if ( bCo64 ) Put64( v, m_vChunks[i].nPos ); else Put32( v, (DWORD)m_vChunks[i].nPos );
		BoxEnd( v, n );
	}
	// everything else as it is (sdtp, sgpd/sbgp, subs, stps, ...); per sample tables are cut with dropped samples
	for ( const InBox& c : Children( t.stbl ) )
		switch ( c.fcc ) {
		case FCC('sdtp'): case FCC('sbgp'): case FCC('stps'):
			EmitCut( v, c, t.v.size() ); // never longer than the sample table
			break;
		case FCC('subs'):
			if ( !t.nDropped ) // sample deltas: dropped with dropped samples
				EmitRaw( v, c );
			break;
		case FCC('stsd'): case FCC('stts'): case FCC('ctts'): case FCC('cslg'): case FCC('stss'): case FCC('stsz'): case FCC('stz2'):
		case FCC('stsc'): case FCC('stco'): case FCC('co64'):
			break;
		default:
			EmitRaw( v, c );
			break;
		}
	BoxEnd( v, nStbl );
}

void CMP4Writer::EmitContainer( std::vector<BYTE>& v, const InBox& b, int nTrack ) const
{
	const size_t n = BoxBegin( v, b.fcc );
	int nNextTrack = 0;
	for ( const InBox& c : Children( b ) ) {
		switch ( b.fcc ) {
		case FCC('moov'):
			if ( c.fcc == FCC('mvhd') )
				EmitMvhd( v, c );
			else if ( c.fcc == FCC('trak') )
				EmitContainer( v, c, nNextTrack++ );
			else
				EmitRaw( v, c );
			break;
		case FCC('trak'): {
			const Track& t = m_vTracks[nTrack];
			if ( c.fcc == FCC('tkhd') )
				EmitTkhd( v, c, t );
			else if ( c.fcc == FCC('edts') && t.bElst && !t.bEditsKept ) {
				const size_t e = BoxBegin( v, FCC('edts') );
				EmitElst( v, t );
				BoxEnd( v, e );
			} else if ( c.fcc == FCC('mdia') )
				EmitContainer( v, c, nTrack );
			else
				EmitRaw( v, c );
			break; }
		case FCC('mdia'):
			if ( c.fcc == FCC('mdhd') )
				EmitMdhd( v, c, m_vTracks[nTrack] );
			else if ( c.fcc == FCC('minf') )
				EmitContainer( v, c, nTrack );
			else
				EmitRaw( v, c );
			break;
		case FCC('minf'):
			if ( c.fcc == FCC('stbl') )
				EmitStbl( v, m_vTracks[nTrack], m_bCo64 );
			else
				EmitRaw( v, c );
			break;
		default:
			EmitRaw( v, c );
			break;
		}
	}
	BoxEnd( v, n );
}

std::vector<BYTE> CMP4Writer::BuildMoov( bool bCo64 )
{
	std::vector<BYTE> v;
	v.reserve( m_vMoov.size() + 4096 );
	m_bCo64 = bCo64;
	EmitContainer( v, m_moov, -1 );
	return v;
}

bool CMP4Writer::Plan( int hti )
{
	PlanChunks();
	// boxes before and behind the chunks: ftyp, moov (faststart), other top level boxes; -wm: moov at the end
	std::vector<BYTE> vFtyp, vOther;
	DWORD nDropped = 0;
	for ( const InBox& b : m_vTop ) {
		if ( b.fcc == FCC('moov') || b.fcc == FCC('mdat') )
			continue;
		if ( b.fcc == FCC('free') || b.fcc == FCC('skip') || b.fcc == FCC('wide') || b.End() > GetReadFileSize() ) {
			++nDropped;
			continue;
		}
		if ( b.nSize > MAX_COPY_BOX ) {
			OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_WARNING, "Top level box " + FCCToString( b.fcc ) + " (" + ToString( b.nSize ) + " bytes) is too large and not copied!" );
			continue;
		}
		std::vector<BYTE>& v = b.fcc == FCC('ftyp') && vFtyp.empty() ? vFtyp : vOther;
		const size_t nOld = v.size();
		v.resize( nOld + (size_t)b.nSize );
		if ( !SetReadPos( b.nPos ) || !ReadN( v.data() + nOld, (DWORD)b.nSize ) )
			return false;
		if ( b.fcc == FCC('meta') || b.fcc == FCC('uuid') )
			OSNodeCreateValue( hti, "Top level box " + FCCToString( b.fcc ) + " copied unchanged (file offsets inside it are not adjusted)" );
	}
	if ( vFtyp.empty() )
		vFtyp = m_vFtyp;
	if ( nDropped )
		OSNodeCreateValue( hti, ToString( (QWORD)nDropped ) + " 'free'/'skip'/'wide' or incomplete top level boxes dropped" );
	m_nMdatPayload = 0;
	for ( const Chunk& c : m_vChunks )
		for ( size_t i = c.nFirst; i < c.nFirst + c.nCount; ++i )
			m_nMdatPayload += m_vTracks[c.nTrack].v[i].nSize;
	m_bLargeMdat = m_nMdatPayload + 8 > 0xFFFFFFFF;
	const DWORD nMdatHeader = m_bLargeMdat ? 16 : 8;
	for ( bool bCo64 : { false, true } ) {
		const QWORD nMoov = BuildMoov( bCo64 ).size();
		QWORD nPos = vFtyp.size() + (Settings.bWriteMoovEnd ? 0 : nMoov) + vOther.size() + nMdatHeader;
		for ( Chunk& c : m_vChunks ) {
			c.nPos = nPos;
			for ( size_t i = c.nFirst; i < c.nFirst + c.nCount; ++i )
				nPos += m_vTracks[c.nTrack].v[i].nSize;
		}
		if ( bCo64 || m_vChunks.empty() || m_vChunks.back().nPos <= 0xFFFFFFFF )
			break;
	}
	const std::vector<BYTE> vMoov = BuildMoov( m_bCo64 );
	m_vHead = vFtyp;
	if ( !Settings.bWriteMoovEnd )
		m_vHead.insert( m_vHead.end(), vMoov.begin(), vMoov.end() );
	m_vHead.insert( m_vHead.end(), vOther.begin(), vOther.end() );
	if ( m_bLargeMdat ) {
		Put32( m_vHead, 1 );
		PutFcc( m_vHead, FCC('mdat') );
		Put64( m_vHead, m_nMdatPayload + 16 );
	} else {
		Put32( m_vHead, (DWORD)(m_nMdatPayload + 8) );
		PutFcc( m_vHead, FCC('mdat') );
	}
	m_vTail.clear();
	if ( Settings.bWriteMoovEnd )
		m_vTail = vMoov;
	m_nSize = m_vHead.size() + m_nMdatPayload + m_vTail.size();
	if ( !m_vChunks.empty() && m_vChunks.front().nPos != m_vHead.size() ) {
		OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_FATAL, "Layout planning failed!" );
		return false;
	}
	return true;
}

// -------------------------------------------------------------------------------------------------------------------------
// writing

bool CMP4Writer::CopySource( CFileWriter& fw, QWORD nSrcPos, DWORD n ) const
{
	if ( !SetReadPos( nSrcPos ) )
		return false;
	return fw.Fill( n, [this]( BYTE* p, size_t k ) { return ReadN( p, (DWORD)k ); } );
}

bool CMP4Writer::WriteData( int hti, CFileWriter& fw )
{
	if ( !fw.Write( m_vHead.data(), (DWORD)m_vHead.size() ) )
		return false;
	for ( size_t ci = 0; ci < m_vChunks.size(); ++ci ) {
		const Chunk& c = m_vChunks[ci];
		if ( fw.Pos() != c.nPos ) {
			OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_FATAL, "Write position differs from the plan at chunk " + ToString( (QWORD)ci ) + "!" );
			return false;
		}
		const std::vector<Sample>& v = m_vTracks[c.nTrack].v;
		for ( size_t i = c.nFirst; i < c.nFirst + c.nCount; ) { // contiguous samples of the input in one read
			QWORD nLen = v[i].nSize;
			size_t j = i + 1;
			while ( j < c.nFirst + c.nCount && v[j].nSrc == v[i].nSrc + nLen && nLen + v[j].nSize < 0x40000000 )
				nLen += v[j++].nSize;
			if ( nLen && !CopySource( fw, v[i].nSrc, (DWORD)nLen ) )
				return false;
			i = j;
		}
		if ( (ci & 63) == 0 )
			OSStatsSet( fw.Pos() );
	}
	if ( !m_vTail.empty() && !fw.Write( m_vTail.data(), (DWORD)m_vTail.size() ) )
		return false;
	return fw.Pos() == m_nSize;
}

bool CMP4Writer::WriteMP4File( int hti, const std::string& sOFilename )
{
	namespace fs = std::filesystem;
	const int htiW = OSNodeCreate( hti, "Writing '" + sOFilename + "'" );
	std::error_code ec;
	const fs::path pathOut( Utf8ToWide( sOFilename ) );
	if ( fs::exists( pathOut, ec ) ) {
		if ( fs::equivalent( pathOut, fs::path( Utf8ToWide( GetReadFileName() ) ), ec ) ) {
			OSNodeCreateAlert( htiW, CIOService::EPRIORITY::EP_ERROR, "The output file is the input file!" );
			return false;
		}
		if ( !Settings.bOverwrite ) {
			OSNodeCreateAlert( htiW, CIOService::EPRIORITY::EP_ERROR, "The output file exists (overwrite with -o)!" );
			return false;
		}
	}
	if ( !ReadTopLevel( htiW ) )
		return false;
	// no complete moov (and not fragmented): repair from mdat
	m_bRepair = std::none_of( m_vTop.begin(), m_vTop.end(), [this]( const InBox& b ) {
		return (b.fcc == FCC('moov') && b.End() <= GetReadFileSize()) || b.fcc == FCC('moof') || b.fcc == FCC('mfra') || b.fcc == FCC('styp'); } );
	if ( m_bRepair ? !Repair( htiW ) : !ReadMoov( htiW ) )
		return false;
	std::vector<std::string> vChanges;
	auto Change = [&vChanges]( const std::string& sName, QWORD nOld, QWORD nNew, DWORD nTimescale ) {
		if ( nOld != nNew )
			vChanges.push_back( sName + ": " + Dur( nOld, nTimescale ) + " -> " + Dur( nNew, nTimescale ) );
	};
	m_nMvhd = 0;
	for ( size_t i = 0; i < m_vTracks.size(); ++i ) {
		Track& t = m_vTracks[i];
		if ( !m_bRepair ) // repair: done by the scan
			AnalyseKeyFrames( htiW, t );
		ComputeDurations( t );
		m_nMvhd = std::max( m_nMvhd, t.nTkhd );
		const std::string sT = "Track " + ToString( (QWORD)i ) + " (ID " + ToString( (QWORD)t.nID ) + ", " + FCCToString( t.fccHandler ) + " " + FCCToString( t.fccEntry ) + ")";
		std::string s = sT + ": " + ToString( (QWORD)t.v.size() ) + " samples, " + ToString( t.nBytes ) + " bytes";
		if ( t.fccHandler == FCC('vide') ) {
			DWORD nKeys = 0;
			for ( const Sample& x : t.v )
				nKeys += x.bKey;
			s += ", " + ToString( (QWORD)nKeys ) + " sync samples (from the bitstream " + ToString( (QWORD)t.nKeyBitstream ) + ", from the old 'stss' " + ToString( (QWORD)t.nKeyKept ) + ")";
		}
		OSNodeCreateValue( htiW, s );
		if ( t.nDropped )
			OSNodeCreateAlert( htiW, CIOService::EPRIORITY::EP_WARNING, sT + ": " + ToString( t.nDropped ) + " samples behind the end of the file dropped (cut file)." );
		if ( t.nKeyChanged )
			OSNodeCreateAlert( htiW, CIOService::EPRIORITY::EP_INFO, sT + ": " + ToString( (QWORD)t.nKeyChanged ) + " sync sample flags differ from the old 'stss'." );
		if ( t.bEditsKept )
			OSNodeCreateValue( htiW, sT + ": edit list kept unchanged (several media edits or another speed)" );
		Change( sT + " mdhd duration", t.nOldMdhd, t.nMdhd, t.nTimescale );
		Change( sT + " tkhd duration", t.nOldTkhd, t.nTkhd, m_nMovieTimescale );
	}
	Change( "mvhd duration", m_nMvhdOld, m_nMvhd, m_nMovieTimescale );
	if ( !m_bRepair ) {
		const int htiChanges = OSNodeCreate( htiW, "Header fields changed: " + ToString( (QWORD)vChanges.size() ) );
		for ( const std::string& s : vChanges )
			OSNodeCreateValue( htiChanges, s );
	}
	if ( !Plan( htiW ) )
		return false;
	OSNodeCreateValue( htiW, "Layout: " + std::string( Settings.bWriteMoovEnd ? "moov at the end" : "moov first (faststart)" ) + ", " + ToString( (QWORD)m_vChunks.size() ) + " chunks, "
		+ (m_bCo64 ? "'co64'" : "'stco'") + (m_bLargeMdat ? ", 64 bit 'mdat'" : "") + ", " + ToString( m_nSize ) + " bytes" );

	CFileWriter::Options opt;
	opt.bUnbuffered = !Settings.bWriteCached && m_nSize >= 64ull * 1024 * 1024;
	opt.nPreallocate = m_nSize;
	CFileWriter fw( opt );
	OSStatsSet( CIOService::EPARSERSTATE::PS_WRITING );
	OSStatsInit( m_nSize );
	const auto t0 = std::chrono::steady_clock::now();
	if ( !fw.Create( sOFilename, Settings.bOverwrite ) ) {
		OSNodeCreateAlert( htiW, CIOService::EPRIORITY::EP_ERROR, "Can't create the output file: " + fw.ErrorText() );
		return false;
	}
	bool bOk = WriteData( htiW, fw );
	if ( bOk )
		bOk = fw.Close();
	else
		fw.Abort();
	const double dSec = std::chrono::duration<double>( std::chrono::steady_clock::now() - t0 ).count();
	if ( !bOk ) {
		OSNodeCreateAlert( htiW, CIOService::EPRIORITY::EP_ERROR, "Writing failed, output deleted: " + fw.ErrorText() );
		return false;
	}
	std::ostringstream s;
	s.setf( std::ios::fixed );
	s.precision( 2 );
	s << "Written " << m_nSize << " bytes in " << dSec << " s (" << (dSec > 0 ? (double)m_nSize / dSec / (1024 * 1024) : 0.0) << " MiB/s"
		<< (opt.bUnbuffered ? ", unbuffered" : ", cached") << ", waited for the disk " << fw.WaitSeconds() << " s)";
	OSNodeCreateValue( htiW, s.str() );
	return true;
}
