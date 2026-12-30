#pragma once

// Decompression of a zlib stream (RFC 1950 / RFC 1951) held in memory, used for the QuickTime compressed movie ('cmov').

#include "helper.h"
#include <array>
#include <vector>

class CInflate
{
public:
	// false: damaged data or more than nMaxSize bytes, vOut holds what could be decompressed up to there
	static bool Zlib( const BYTE* p, size_t n, size_t nMaxSize, std::vector<BYTE>& vOut )
	{
		vOut.clear();
		if ( n < 6 || (p[0] & 0x0f) != 8 || ((DWORD)p[0] << 8 | p[1]) % 31 != 0 || (p[1] & 0x20) != 0 ) // deflate, header check, no preset dictionary
			return false;
		CInflate z( p + 2, n - 2, nMaxSize, vOut );
		if ( !z.Blocks() || n - 2 - z.m_nPos < 4 )
			return false;
		const BYTE* c = p + 2 + z.m_nPos;
		return ((DWORD)c[0] << 24 | (DWORD)c[1] << 16 | (DWORD)c[2] << 8 | c[3]) == Adler32( vOut );
	}

private:
	static constexpr unsigned MAX_BITS = 15;
	struct Huffman {
		std::array<WORD, MAX_BITS + 1> aCount{}; // number of codes of each length
		std::array<WORD, 288> aSymbol{}; // symbols ordered by code
		bool Build( const BYTE* pLengths, unsigned n ) // false: over-subscribed
		{
			aCount.fill( 0 );
			for ( unsigned i = 0; i < n; ++i )
				++aCount[pLengths[i]];
			aCount[0] = 0;
			std::array<WORD, MAX_BITS + 2> aOffset{};
			int nLeft = 1;
			for ( unsigned i = 1; i <= MAX_BITS; ++i ) {
				nLeft = nLeft * 2 - aCount[i];
				if ( nLeft < 0 )
					return false;
				aOffset[i + 1] = static_cast<WORD>( aOffset[i] + aCount[i] );
			}
			for ( unsigned i = 0; i < n; ++i )
				if ( pLengths[i] )
					aSymbol[aOffset[pLengths[i]]++] = static_cast<WORD>( i );
			return true;
		}
	};

	CInflate( const BYTE* p, size_t n, size_t nMaxSize, std::vector<BYTE>& vOut ) : m_p( p ), m_n( n ), m_nMaxSize( nMaxSize ), m_v( vOut ) {}

	unsigned Bits( unsigned n ) // LSB first, 0 and m_bEnd past the end
	{
		while ( m_nBits < n ) {
			if ( m_nPos >= m_n ) {
				m_bEnd = true;
				return 0;
			}
			m_nBuffer |= (DWORD)m_p[m_nPos++] << m_nBits;
			m_nBits += 8;
		}
		const unsigned r = m_nBuffer & ((1u << n) - 1u);
		m_nBuffer >>= n;
		m_nBits -= n;
		return r;
	}
	int Symbol( const Huffman& h ) // -1: invalid code or end of the data
	{
		int nCode = 0, nFirst = 0, nIndex = 0;
		for ( unsigned i = 1; i <= MAX_BITS; ++i ) {
			nCode |= (int)Bits( 1 );
			if ( m_bEnd )
				return -1;
			const int nCount = h.aCount[i];
			if ( nCode - nCount < nFirst )
				return h.aSymbol[(size_t)(nIndex + nCode - nFirst)];
			nIndex += nCount;
			nFirst = (nFirst + nCount) << 1;
			nCode <<= 1;
		}
		return -1;
	}
	bool Codes( const Huffman& hLength, const Huffman& hDistance )
	{
		static constexpr WORD s_aLength[] = { 3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258 };
		static constexpr BYTE s_aLengthExtra[] = { 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0 };
		static constexpr WORD s_aDistance[] = { 1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577 };
		static constexpr BYTE s_aDistanceExtra[] = { 0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13 };
		for ( ;; ) {
			int n = Symbol( hLength );
			if ( n < 0 )
				return false;
			if ( n == 256 ) // end of block
				return true;
			if ( n < 256 ) {
				if ( m_v.size() >= m_nMaxSize )
					return false;
				m_v.push_back( static_cast<BYTE>( n ) );
				continue;
			}
			n -= 257;
			if ( n >= (int)std::size( s_aLength ) )
				return false;
			const size_t nLength = s_aLength[n] + Bits( s_aLengthExtra[n] );
			const int d = Symbol( hDistance );
			if ( d < 0 || d >= (int)std::size( s_aDistance ) )
				return false;
			const size_t nDistance = s_aDistance[d] + Bits( s_aDistanceExtra[d] );
			if ( m_bEnd || nDistance > m_v.size() || nLength > m_nMaxSize - m_v.size() )
				return false;
			for ( size_t i = 0; i < nLength; ++i ) // may overlap
				m_v.push_back( m_v[m_v.size() - nDistance] );
		}
	}
	bool Stored()
	{
		m_nBuffer = 0;
		m_nBits = 0; // at most 7 bits up to the next byte
		if ( m_n - m_nPos < 4 )
			return false;
		const size_t nLength = (size_t)m_p[m_nPos] | (size_t)m_p[m_nPos + 1] << 8;
		const size_t nCheck = (size_t)m_p[m_nPos + 2] | (size_t)m_p[m_nPos + 3] << 8;
		m_nPos += 4;
		if ( nLength != (nCheck ^ 0xffffu) || nLength > m_n - m_nPos || nLength > m_nMaxSize - m_v.size() )
			return false;
		m_v.insert( m_v.end(), m_p + m_nPos, m_p + m_nPos + nLength );
		m_nPos += nLength;
		return true;
	}
	bool Fixed()
	{
		std::array<BYTE, 288> a;
		for ( unsigned i = 0; i < a.size(); ++i )
			a[i] = i < 144 ? 8 : i < 256 ? 9 : i < 280 ? 7 : 8;
		Huffman hLength, hDistance;
		hLength.Build( a.data(), 288 );
		a.fill( 5 );
		hDistance.Build( a.data(), 30 );
		return Codes( hLength, hDistance );
	}
	bool Dynamic()
	{
		static constexpr BYTE s_aOrder[] = { 16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15 };
		const unsigned nLen = Bits( 5 ) + 257, nDist = Bits( 5 ) + 1, nCode = Bits( 4 ) + 4;
		if ( m_bEnd || nLen > 286 || nDist > 30 )
			return false;
		std::array<BYTE, 320> a{};
		for ( unsigned i = 0; i < nCode; ++i )
			a[s_aOrder[i]] = static_cast<BYTE>( Bits( 3 ) );
		Huffman hCode;
		if ( m_bEnd || !hCode.Build( a.data(), 19 ) )
			return false;
		a.fill( 0 );
		for ( unsigned i = 0; i < nLen + nDist; ) {
			const int n = Symbol( hCode );
			if ( n < 0 )
				return false;
			if ( n < 16 ) {
				a[i++] = static_cast<BYTE>( n );
				continue;
			}
			if ( n == 16 && i == 0 )
				return false;
			const BYTE b = n == 16 ? a[i - 1] : (BYTE)0;
			unsigned nRepeat = n == 16 ? 3 + Bits( 2 ) : n == 17 ? 3 + Bits( 3 ) : 11 + Bits( 7 );
			if ( m_bEnd || nRepeat > nLen + nDist - i )
				return false;
			while ( nRepeat-- )
				a[i++] = b;
		}
		Huffman hLength, hDistance;
		return a[256] != 0 && hLength.Build( a.data(), nLen ) && hDistance.Build( a.data() + nLen, nDist ) && Codes( hLength, hDistance );
	}
	bool Blocks()
	{
		for ( bool bLast = false; !bLast; ) {
			bLast = Bits( 1 ) != 0;
			const unsigned nType = Bits( 2 );
			if ( m_bEnd || nType == 3 || !(nType == 0 ? Stored() : nType == 1 ? Fixed() : Dynamic()) )
				return false;
		}
		return true;
	}
	static DWORD Adler32( const std::vector<BYTE>& v )
	{
		DWORD a = 1, b = 0;
		for ( const BYTE c : v ) {
			a = (a + c) % 65521u;
			b = (b + a) % 65521u;
		}
		return b << 16 | a;
	}

	const BYTE* m_p;
	size_t m_n;
	size_t m_nPos = 0;
	size_t m_nMaxSize;
	std::vector<BYTE>& m_v;
	DWORD m_nBuffer = 0;
	unsigned m_nBits = 0;
	bool m_bEnd = false;
};
