#include "Helper.h"
#include "Main.h" // sProgramTitle
#include "Parser.h"
#include "AVIParser.h"
#include "AVIWriter.h"
#include "FileWriter.h"
#include "CodecVideo.h"
#include "CodecH26x.h"
#include "CodecAudio.h"
#include <chrono>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <map>

// see AVIWriter.h

// -------------------------------------------------------------------------------------------------------------------------
// output: the buffered writer (FileWriter.h) or the old overlapped I/O of iow

class CAVIWriter::CSink
{
public:
	virtual ~CSink() = default;
	virtual bool Create( const std::string& sFilename, bool bOverwrite ) = 0;
	virtual bool Write( const void* p, DWORD n ) = 0;
	virtual bool Copy( QWORD nSrcPos, DWORD n ) = 0; // n bytes of the source file
	virtual bool Close() = 0;
	virtual void Abort() = 0;
	virtual QWORD Pos() const = 0;
	virtual std::string ErrorText() const = 0;
	virtual double WaitSeconds() const { return 0.0; }
};

class CAVIWriter::CBufferedSink final : public CSink
{
public:
	CBufferedSink( const CAVIWriter& w, const CFileWriter::Options& opt ) : m_w( w ), m_fw( opt ) {}
	bool Create( const std::string& sFilename, bool bOverwrite ) override { return m_fw.Create( sFilename, bOverwrite ); }
	bool Write( const void* p, DWORD n ) override { return m_fw.Write( p, n ); }
	bool Copy( QWORD nSrcPos, DWORD n ) override
	{
		if ( !m_w.SetReadPos( nSrcPos ) )
			return false;
		return m_fw.Fill( n, [this]( BYTE* p, size_t k ) { return m_w.ReadN( p, (DWORD)k ); } ); // read directly into the write buffer
	}
	bool Close() override { return m_fw.Close(); }
	void Abort() override { m_fw.Abort(); }
	QWORD Pos() const override { return m_fw.Pos(); }
	std::string ErrorText() const override { return m_fw.ErrorText(); }
	double WaitSeconds() const override { return m_fw.WaitSeconds(); }
private:
	const CAVIWriter& m_w;
	CFileWriter m_fw;
};

class CAVIWriter::CLegacySink final : public CSink
{
public:
	explicit CLegacySink( const CAVIWriter& w ) : m_w( w ) {}
	bool Create( const std::string& sFilename, bool ) override { m_sFilename = sFilename; return m_w.WriteOpenCreate( sFilename ); }
	bool Write( const void* p, DWORD n ) override { return m_w.WriteBytes( p, n ); }
	bool Copy( QWORD nSrcPos, DWORD n ) override { return m_w.WriteSeekRead( nSrcPos, n ); }
	bool Close() override { return m_w.WriteClose(); }
	void Abort() override { m_w.WriteClose(); std::error_code ec; std::filesystem::remove( std::filesystem::path( Utf8ToWide( m_sFilename ) ), ec ); }
	QWORD Pos() const override { return m_w.GetWritePos(); }
	std::string ErrorText() const override { return "write error (old overlapped I/O)"; }
private:
	const CAVIWriter& m_w;
	std::string m_sFilename;
};

// -------------------------------------------------------------------------------------------------------------------------
// helpers

static void PutBytes( std::vector<BYTE>& v, const void* p, size_t n ) { v.insert( v.end(), (const BYTE*)p, (const BYTE*)p + n ); }
static void Put32( std::vector<BYTE>& v, DWORD n ) { PutBytes( v, &n, 4 ); }
static void Put16( std::vector<BYTE>& v, WORD n ) { PutBytes( v, &n, 2 ); }
static void Put64( std::vector<BYTE>& v, QWORD n ) { PutBytes( v, &n, 8 ); }
static void Set32( std::vector<BYTE>& v, size_t nPos, DWORD n ) { memcpy( v.data() + nPos, &n, 4 ); }
static size_t ChunkBegin( std::vector<BYTE>& v, FOURCC fcc ) { Put32( v, fcc ); Put32( v, 0 ); return v.size() - 4; } // returns the position of the size
static void ChunkEnd( std::vector<BYTE>& v, size_t nSizePos ) { Set32( v, nSizePos, (DWORD)(v.size() - nSizePos - 4) ); if ( v.size() & 1 ) v.push_back( 0 ); }
static size_t ListBegin( std::vector<BYTE>& v, FOURCC fcc, FOURCC fccType ) { const size_t n = ChunkBegin( v, fcc ); Put32( v, fccType ); return n; }
static void Chunk( std::vector<BYTE>& v, FOURCC fcc, const void* p, size_t n ) { const size_t s = ChunkBegin( v, fcc ); PutBytes( v, p, n ); ChunkEnd( v, s ); }

static WORD StreamOf( FOURCC fcc ) { return CRIFFParser::ISLOFCC_NUM( fcc ) ? CRIFFParser::LOFCC_NUM( fcc ) : CRIFFParser::HIFCC_NUM( fcc ); } // as CAVIParser
static FOURCC IndexFcc( WORD nStream ) { return (DWORD)'i' | ((DWORD)'x' << 8) | ((DWORD)('0' + nStream / 10 % 10) << 16) | ((DWORD)('0' + nStream % 10) << 24); }
static DWORD ChunkBytes( DWORD nSize ) { return 8 + nSize + (nSize & 1); }
static constexpr DWORD STDINDEX_HEADER = 32; // 'ix##' size and the AVISTDINDEX header
static constexpr DWORD SUPERINDEX_HEADER = 32;

static bool IsPcm( const std::vector<BYTE>& strf )
{
	if ( strf.size() < 16 )
		return false;
	const WAVEFORMATEX* pwf = (const WAVEFORMATEX*)strf.data();
	if ( pwf->wFormatTag == WAVE_FORMAT_PCM )
		return true;
	return pwf->wFormatTag == WAVE_FORMAT_EXTENSIBLE && strf.size() >= 40 && strf[24] == 1 && strf[25] == 0; // KSDATAFORMAT_SUBTYPE_PCM
}

static std::string FpsText( DWORD nRate, DWORD nScale ) { return nScale ? ToString( (QWORD)nRate ) + "/" + ToString( (QWORD)nScale ) : "0"; }

// -------------------------------------------------------------------------------------------------------------------------

CAVIWriter::CAVIWriter( CIOService& ioservice, CAVIParser::AVIFileHeader* pAVIDesc ) : CIOServiceHelper( ioservice ), m_pAVIDesc( pAVIDesc )
{
}

CAVIWriter::~CAVIWriter() = default;

bool CAVIWriter::IsKey( const CAVIParser::AVIFrameEntry& fe, const AVIStreamHeader&, StreamStat& st ) const
{
	const bool bKnown = (fe.m_nIndexKey & 5) != 0;      // the old 'idx1'/'ix##' had an entry for the chunk
	const bool bOldKey = (fe.m_nIndexKey & 10) != 0;
	if ( bKnown )
		++st.nOldIndexKnown;
	bool bKey;
	switch ( fe.m_nFrameType ) {
	case AVI_FT_KEY:
		bKey = true;
		++st.nKeyBitstream;
		break;
	case AVI_FT_INTER: case AVI_FT_NOTCODED:
		bKey = false;
		++st.nKeyBitstream;
		break;
	default: // unknown, I slice without IDR, recovery point: the old index decides
		if ( bKnown ) {
			bKey = bOldKey;
			++st.nKeyIndex;
		} else {
			bKey = st.nFrames == 0; // no information: only the first frame
			++st.nKeyGuess;
		}
		break;
	}
	if ( bKnown && bKey != bOldKey )
		++st.nKeyChanged;
	return bKey;
}

bool CAVIWriter::Prepare( int hti )
{
	const WORD nStreams = m_pAVIDesc->GetStreamCount();
	m_vStat.assign( nStreams, StreamStat() );
	m_vItems.clear();
	m_vItems.reserve( m_pAVIDesc->m_vpFrameEntries.size() );
	std::vector<std::map<FOURCC, DWORD>> vFcc( nStreams );
	DWORD nSkipped = 0;
	for ( const CAVIParser::AVIFrameEntry* pfe : m_pAVIDesc->m_vpFrameEntries ) {
		const FOURCC fcc = pfe->m_fcc;
		if ( HIFCC(fcc) == HIFCC(FCC('ix##')) || LOFCC(fcc) == LOFCC(FCC('##ix')) ) { // old OpenDML index/timecode chunks are generated anew
			++nSkipped;
			continue;
		}
		const WORD nStream = StreamOf( fcc );
		if ( nStream >= nStreams ) {
			++nSkipped;
			continue;
		}
		const AVIStreamHeader& sh = *m_pAVIDesc->m_vpAVIStreamHeader[nStream];
		StreamStat& st = m_vStat[nStream];
		Item it = { pfe, nStream, false, LOFCC(fcc) != LOFCC(FCC('##pc')), 0, 0 };
		if ( !it.bFrame )
			++st.nPalChanges;
		else if ( sh.IsVideoStream() )
			it.bKey = IsKey( *pfe, sh, st );
		else
			it.bKey = true;
		if ( it.bFrame ) {
			++st.nFrames;
			++vFcc[nStream][fcc];
			st.nMax = std::max( st.nMax, pfe->m_nSize );
			st.nBytes += pfe->m_nSize;
		}
		if ( it.bKey )
			++st.nKeys;
		++st.nChunks;
		if ( st.nFirst == (size_t)-1 )
			st.nFirst = m_vItems.size();
		st.nLast = m_vItems.size();
		m_vItems.push_back( it );
	}
	if ( m_vItems.empty() ) {
		OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "No chunks to write!" );
		return false;
	}
	if ( nSkipped )
		OSNodeCreateValue( hti, ToString( (QWORD)nSkipped ) + " old index chunks and chunks of undefined streams are not copied" );
	m_nMainVideo = -1;
	for ( WORD i = 0; i < nStreams; ++i ) {
		DWORD nMax = 0;
		for ( const auto& [fcc, n] : vFcc[i] )
			if ( n > nMax ) {
				nMax = n;
				m_vStat[i].fccChunk = fcc;
			}
		if ( !m_vStat[i].fccChunk ) // stream without chunks
			m_vStat[i].fccChunk = (DWORD)('0' + i / 10 % 10) | ((DWORD)('0' + i % 10) << 8) | (m_pAVIDesc->m_vpAVIStreamHeader[i]->IsVideoStream() ? (DWORD)'d' << 16 | (DWORD)'c' << 24 : (DWORD)'w' << 16 | (DWORD)'b' << 24);
		if ( m_nMainVideo < 0 && m_pAVIDesc->m_vpAVIStreamHeader[i]->IsVideoStream() && m_vStat[i].nFrames > 0 )
			m_nMainVideo = i;
	}
	return true;
}

void CAVIWriter::ComputeHeaders( int hti )
{
	const WORD nStreams = m_pAVIDesc->GetStreamCount();
	const AVIMAINHEADER& old = m_pAVIDesc->m_AVIMainHeader;
	std::vector<std::string> vChanges;
	auto Change = [&vChanges]( const std::string& sName, QWORD nOld, QWORD nNew ) {
		if ( nOld != nNew )
			vChanges.push_back( sName + ": " + ToString( nOld ) + " -> " + ToString( nNew ) );
	};
	m_vStrh.assign( nStreams, AVISTREAMHEADER() );
	m_vStrf.assign( nStreams, std::vector<BYTE>() );
	m_vVprp.assign( nStreams, std::vector<BYTE>() );
	DWORD nWidth = 0, nHeight = 0;
	for ( WORD i = 0; i < nStreams; ++i ) {
		const AVIStreamHeader& sh = *m_pAVIDesc->m_vpAVIStreamHeader[i];
		const StreamStat& st = m_vStat[i];
		AVISTREAMHEADER h = sh.m_AVIStrhChunk;
		std::vector<BYTE> f( sh.m_AVIStrfChunk.data.pb, sh.m_AVIStrfChunk.data.pb + sh.m_AVIStrfChunk.m_size );
		const std::string sS = "Stream " + ToString( (QWORD)i ) + " ";
		h.dwSuggestedBufferSize = st.nMax;
		h.dwInitialFrames = 0;
		if ( sh.IsVideoStream() ) {
			DWORD w = (DWORD)std::max( 0, (int)h.rcFrame.right - h.rcFrame.left ), hgt = (DWORD)std::max( 0, (int)h.rcFrame.bottom - h.rcFrame.top );
			if ( f.size() >= sizeof( my::BITMAPINFOHEADER ) ) {
				my::BITMAPINFOHEADER* pbh = (my::BITMAPINFOHEADER*)f.data();
				w = (DWORD)std::abs( pbh->biWidth );
				hgt = (DWORD)std::abs( pbh->biHeight );
				const DWORD nOldSize = pbh->biSize;
				if ( pbh->biSize > f.size() || pbh->biSize < sizeof( my::BITMAPINFOHEADER ) )
					pbh->biSize = sizeof( my::BITMAPINFOHEADER );
				Change( sS + "strf biSize", nOldSize, pbh->biSize );
				if ( pbh->biCompression == my::BITMAPINFOHEADER::BiCompression::BI_RGB || pbh->biCompression == my::BITMAPINFOHEADER::BiCompression::BI_BITFIELDS ) {
					const DWORD nImage = ((w * pbh->biBitCount + 31) / 32 * 4) * hgt;
					Change( sS + "strf biSizeImage", pbh->biSizeImage, nImage );
					pbh->biSizeImage = nImage;
				}
				if ( h.fccHandler == 0 && (DWORD)pbh->biCompression > FCC('    ') )
					h.fccHandler = (DWORD)pbh->biCompression;
			}
			if ( Settings.fSetVideoFPS > 0.0 ) {
				h.dwRate = (DWORD)(Settings.fSetVideoFPS * 1000.0 + 0.5);
				h.dwScale = 1000;
			} else if ( h.dwRate == 0 || h.dwScale == 0 ) { // frame rate from the bitstream
				QWORD nNum = 0, nDen = 0;
				if ( sh.m_Analysis.pH26x ) {
					nNum = sh.m_Analysis.pH26x->Info().nFpsNum;
					nDen = sh.m_Analysis.pH26x->Info().nFpsDen;
				} else if ( sh.m_Analysis.pVideo ) {
					nNum = sh.m_Analysis.pVideo->Info().nFpsNum;
					nDen = sh.m_Analysis.pVideo->Info().nFpsDen;
				}
				if ( nNum && nDen && nNum < 0xFFFFFFFF && nDen < 0xFFFFFFFF ) {
					h.dwRate = (DWORD)nNum;
					h.dwScale = (DWORD)nDen;
				}
			}
			if ( h.dwRate && h.dwScale ) {
				const DWORD g = GCD( h.dwRate, h.dwScale );
				h.dwRate /= g;
				h.dwScale /= g;
			}
			h.dwLength = st.nFrames;
			h.rcFrame.left = h.rcFrame.top = 0;
			h.rcFrame.right = (short)w;
			h.rcFrame.bottom = (short)hgt;
			h.dwFlags = st.nPalChanges ? (h.dwFlags | AVISTREAMHEADER::AVISF_VIDEO_PALCHANGES) : (h.dwFlags & ~(DWORD)AVISTREAMHEADER::AVISF_VIDEO_PALCHANGES);
			if ( h.dwSampleSize && st.nMax != h.dwSampleSize )
				h.dwSampleSize = 0;
			if ( i == m_nMainVideo || (m_nMainVideo < 0 && nWidth == 0) ) {
				nWidth = w;
				nHeight = hgt;
			}
			// 'vprp': video properties
			bool bInterlaced = false;
			unsigned nArW = 0, nArH = 0;
			if ( sh.m_Analysis.pH26x ) {
				const auto& inf = sh.m_Analysis.pH26x->Info();
				bInterlaced = inf.bInterlaced;
				if ( inf.nSarW && inf.nSarH ) {
					nArW = w * inf.nSarW;
					nArH = hgt * inf.nSarH;
				}
			} else if ( sh.m_Analysis.pVideo ) {
				const codec::VideoInfo& inf = sh.m_Analysis.pVideo->Info();
				bInterlaced = inf.bInterlaced;
				if ( inf.nDarW && inf.nDarH ) {
					nArW = inf.nDarW;
					nArH = inf.nDarH;
				} else if ( inf.nSarW && inf.nSarH ) {
					nArW = w * inf.nSarW;
					nArH = hgt * inf.nSarH;
				}
			}
			if ( !nArW || !nArH ) {
				nArW = w;
				nArH = hgt;
			}
			if ( nArW && nArH ) {
				const DWORD g = GCD( nArW, nArH );
				nArW /= g;
				nArH /= g;
				while ( nArW > 0xFFFF || nArH > 0xFFFF ) {
					nArW >>= 1;
					nArH >>= 1;
				}
			}
			const double dFps = h.dwScale ? (double)h.dwRate / h.dwScale : 0.0;
			const DWORD nFields = bInterlaced ? 2 : 1;
			std::vector<BYTE>& v = m_vVprp[i];
			Put32( v, VideoPropHeader::FORMAT_UNKNOWN );
			Put32( v, std::fabs( dFps - 25.0 ) < 0.01 ? VideoPropHeader::STANDARD_PAL : std::fabs( dFps - 30000.0 / 1001 ) < 0.01 ? VideoPropHeader::STANDARD_NTSC : VideoPropHeader::STANDARD_UNKNOWN );
			Put32( v, (DWORD)(dFps * nFields + 0.5) ); // dwVerticalRefreshRate: field rate
			Put32( v, w );                              // dwHTotalInT
			Put32( v, hgt );                            // dwVTotalInLines
			Put32( v, (nArW << 16) | nArH );           // dwFrameAspectRatio
			Put32( v, w );
			Put32( v, hgt );
			Put32( v, nFields );
			for ( DWORD k = 0; k < nFields; ++k ) {
				Put32( v, hgt / nFields ); // CompressedBMHeight
				Put32( v, w );
				Put32( v, hgt / nFields ); // ValidBMHeight
				Put32( v, w );
				Put32( v, 0 );
				Put32( v, 0 );
				Put32( v, 0 );
				Put32( v, k ); // VideoYValidStartLine
			}
		} else if ( h.fccType == FCC('auds') && f.size() >= 16 ) {
			WAVEFORMATEX* pwf = (WAVEFORMATEX*)f.data();
			if ( f.size() >= sizeof( WAVEFORMATEX ) && pwf->cbSize > f.size() - sizeof( WAVEFORMATEX ) ) {
				Change( sS + "strf cbSize", pwf->cbSize, f.size() - sizeof( WAVEFORMATEX ) );
				pwf->cbSize = (WORD)(f.size() - sizeof( WAVEFORMATEX ));
			}
			if ( IsPcm( f ) && pwf->nChannels && pwf->wBitsPerSample ) {
				const WORD nAlign = (WORD)(pwf->nChannels * ((pwf->wBitsPerSample + 7) / 8));
				Change( sS + "strf nBlockAlign", pwf->nBlockAlign, nAlign );
				pwf->nBlockAlign = nAlign;
				Change( sS + "strf nAvgBytesPerSec", pwf->nAvgBytesPerSec, (QWORD)pwf->nSamplesPerSec * nAlign );
				pwf->nAvgBytesPerSec = pwf->nSamplesPerSec * nAlign;
				h.dwScale = nAlign;
				h.dwRate = pwf->nSamplesPerSec * nAlign;
				h.dwSampleSize = nAlign;
				h.dwLength = (DWORD)(st.nBytes / nAlign);
			} else {
				const codec::CAudioStream* pa = sh.m_Analysis.pAudio.get();
				const bool bConstRate = pa && pa->Info().nBitrate && pa->Stats().mBitrate.size() <= 1; // one bit rate in all frame headers
				if ( !h.dwSampleSize && pa && pa->Info().eCodec == codec::EAudio::Mpa && pa->Info().nFrameSamples && pwf->nSamplesPerSec ) {
					// VBR MPEG audio: one frame per chunk, dwScale = nBlockAlign = samples per frame, dwRate = sample rate
					const DWORD nFrameSamples = pa->Info().nFrameSamples;
					Change( sS + "strf nBlockAlign", pwf->nBlockAlign, nFrameSamples );
					pwf->nBlockAlign = (WORD)nFrameSamples;
					h.dwScale = nFrameSamples;
					h.dwRate = pwf->nSamplesPerSec;
				}
				h.dwLength = h.dwSampleSize ? (DWORD)(st.nBytes / h.dwSampleSize) : st.nFrames;
				if ( !h.dwSampleSize && pa && pa->Info().eCodec == codec::EAudio::Mpa && pa->Frames() > st.nFrames && pa->Frames() < 0xFFFFFFFF )
					h.dwLength = (DWORD)pa->Frames(); // chunks with several frames (wrong VBR muxing): the duration counts the frames
				if ( h.dwSampleSize && bConstRate ) { // CBR: the duration follows from the bytes and the nominal bit rate
					const DWORD nAvg = (pa->Info().nBitrate + 4) / 8;
					h.dwScale = h.dwSampleSize;
					h.dwRate = nAvg;
					Change( sS + "strf nAvgBytesPerSec", pwf->nAvgBytesPerSec, nAvg );
					pwf->nAvgBytesPerSec = nAvg;
				} else {
					const double dDur = h.dwRate ? (double)h.dwLength * h.dwScale / h.dwRate : 0.0;
					if ( dDur > 0.0 && st.nBytes ) {
						double dAvg = (double)st.nBytes / dDur;
						if ( bConstRate ) {
							const double dNominal = pa->Info().nBitrate / 8.0;
							if ( std::fabs( dAvg - dNominal ) <= dNominal * 0.02 ) // the nominal rate of the bitstream
								dAvg = dNominal;
						}
						Change( sS + "strf nAvgBytesPerSec", pwf->nAvgBytesPerSec, (DWORD)(dAvg + 0.5) );
						pwf->nAvgBytesPerSec = (DWORD)(dAvg + 0.5);
					}
				}
			}
		} else
			h.dwLength = h.dwSampleSize ? (DWORD)(st.nBytes / h.dwSampleSize) : st.nFrames;
		const AVISTREAMHEADER& o = sh.m_AVIStrhChunk;
		Change( sS + "strh fccHandler", o.fccHandler, h.fccHandler );
		Change( sS + "strh dwFlags", o.dwFlags, h.dwFlags );
		Change( sS + "strh dwInitialFrames", o.dwInitialFrames, h.dwInitialFrames );
		if ( o.dwRate != h.dwRate || o.dwScale != h.dwScale )
			vChanges.push_back( sS + "strh dwRate/dwScale: " + FpsText( o.dwRate, o.dwScale ) + " -> " + FpsText( h.dwRate, h.dwScale ) );
		Change( sS + "strh dwLength", o.dwLength, h.dwLength );
		Change( sS + "strh dwSuggestedBufferSize", o.dwSuggestedBufferSize, h.dwSuggestedBufferSize );
		Change( sS + "strh dwSampleSize", o.dwSampleSize, h.dwSampleSize );
		if ( memcmp( &o.rcFrame, &h.rcFrame, sizeof( h.rcFrame ) ) != 0 )
			vChanges.push_back( sS + "strh rcFrame: " + ToString( (QWORD)(DWORD)o.rcFrame.right ) + "x" + ToString( (QWORD)(DWORD)o.rcFrame.bottom ) + " -> " + ToString( (QWORD)(DWORD)h.rcFrame.right ) + "x" + ToString( (QWORD)(DWORD)h.rcFrame.bottom ) );
		m_vStrh[i] = h;
		m_vStrf[i] = std::move( f );
	}

	// avih
	AVIMAINHEADER a = old;
	a.dwStreams = nStreams;
	a.dwInitialFrames = 0;
	a.dwPaddingGranularity = 0;
	a.dwWidth = nWidth ? nWidth : old.dwWidth;
	a.dwHeight = nHeight ? nHeight : old.dwHeight;
	a.dwSuggestedBufferSize = 0;
	QWORD nTotal = 0;
	for ( WORD i = 0; i < nStreams; ++i )
		a.dwSuggestedBufferSize = std::max( a.dwSuggestedBufferSize, m_vStat[i].nMax );
	for ( const Item& it : m_vItems )
		nTotal += ChunkBytes( it.pfe->m_nSize );
	memset( a.dwReserved, 0, sizeof( a.dwReserved ) );
	// largest amount of data in one second (sliding over the frames of the main video stream)
	if ( m_nMainVideo >= 0 ) {
		const AVISTREAMHEADER& v = m_vStrh[m_nMainVideo];
		const double dFps = v.dwScale ? (double)v.dwRate / v.dwScale : 0.0;
		if ( dFps > 0.0 )
			a.dwMicroSecPerFrame = (DWORD)(1000000.0 / dFps + 0.5);
		const DWORD nWin = std::max<DWORD>( 1, (DWORD)std::ceil( dFps - 0.001 ) );
		std::vector<QWORD> vCum;
		vCum.reserve( m_vStat[m_nMainVideo].nFrames + 1 );
		vCum.push_back( 0 );
		QWORD nBytes = 0;
		for ( const Item& it : m_vItems ) {
			nBytes += ChunkBytes( it.pfe->m_nSize );
			if ( it.nStream == m_nMainVideo && it.bFrame )
				vCum.push_back( nBytes );
		}
		QWORD nMax = 0;
		if ( vCum.size() <= nWin + 1 )
			nMax = nTotal;
		else
			for ( size_t k = 0; k + nWin < vCum.size(); ++k )
				nMax = std::max( nMax, vCum[k + nWin] - vCum[k] );
		a.dwMaxBytesPerSec = (DWORD)std::min<QWORD>( nMax, 0xFFFFFFFF );
	} else {
		double dDur = 0.0;
		for ( WORD i = 0; i < nStreams; ++i )
			if ( m_vStrh[i].dwRate )
				dDur = std::max( dDur, (double)m_vStrh[i].dwLength * m_vStrh[i].dwScale / m_vStrh[i].dwRate );
		a.dwMaxBytesPerSec = (DWORD)std::min<double>( dDur > 1.0 ? (double)nTotal / dDur : (double)nTotal, 0xFFFFFFFF );
	}
	// interleaved: every stream has chunks near the start and near the end
	bool bInterleaved = nStreams > 1;
	const size_t nTol = std::max<size_t>( 10, m_vItems.size() / 50 );
	for ( WORD i = 0; i < nStreams && bInterleaved; ++i )
		if ( m_vStat[i].nChunks && (m_vStat[i].nFirst > nTol || m_vStat[i].nLast + nTol < m_vItems.size()) )
			bInterleaved = false;
	a.dwFlags = (old.dwFlags & (AVIMAINHEADER::AVIF_WASCAPTUREFILE | AVIMAINHEADER::AVIF_COPYRIGHTED | AVIMAINHEADER::AVIF_TRUSTCKTYPE))
		| (Settings.bWriteIdx1 ? AVIMAINHEADER::AVIF_HASINDEX : 0) | (bInterleaved ? AVIMAINHEADER::AVIF_ISINTERLEAVED : 0);
	m_avih = a; // dwTotalFrames after the planning
	m_dmlh = {};
	m_dmlh.dwGrandFrames = m_nMainVideo >= 0 ? m_vStat[m_nMainVideo].nFrames : 0;
	Change( "avih dwMicroSecPerFrame", old.dwMicroSecPerFrame, a.dwMicroSecPerFrame );
	Change( "avih dwMaxBytesPerSec", old.dwMaxBytesPerSec, a.dwMaxBytesPerSec );
	Change( "avih dwPaddingGranularity", old.dwPaddingGranularity, a.dwPaddingGranularity );
	Change( "avih dwFlags", old.dwFlags, a.dwFlags );
	Change( "avih dwInitialFrames", old.dwInitialFrames, a.dwInitialFrames );
	Change( "avih dwStreams", old.dwStreams, a.dwStreams );
	Change( "avih dwSuggestedBufferSize", old.dwSuggestedBufferSize, a.dwSuggestedBufferSize );
	Change( "avih dwWidth", old.dwWidth, a.dwWidth );
	Change( "avih dwHeight", old.dwHeight, a.dwHeight );
	if ( m_pAVIDesc->m_bExtHeader )
		Change( "dmlh dwGrandFrames", m_pAVIDesc->m_AVIExtHeader.dwGrandFrames, m_dmlh.dwGrandFrames );
	const int htiChanges = OSNodeCreate( hti, "Header fields changed: " + ToString( (QWORD)vChanges.size() ) );
	for ( const std::string& s : vChanges )
		OSNodeCreateValue( htiChanges, s );
}

DWORD CAVIWriter::SegmentDuration( WORD nStream, const Segment& seg ) const
{
	const AVISTREAMHEADER& h = m_vStrh[nStream];
	if ( !h.dwSampleSize )
		return seg.vIndex[nStream].nEntries;
	QWORD nBytes = 0;
	for ( size_t k = seg.nFirst; k < seg.nFirst + seg.nCount; ++k )
		if ( m_vItems[k].nStream == nStream && m_vItems[k].bFrame )
			nBytes += m_vItems[k].pfe->m_nSize;
	return (DWORD)(nBytes / h.dwSampleSize);
}

size_t CAVIWriter::PlanSegments( QWORD nHeaderSize )
{
	const WORD nStreams = m_pAVIDesc->GetStreamCount();
	const QWORD nLimit = (QWORD)Settings.nWriteRiffMB << 20;
	m_vSeg.clear();
	Segment seg;
	seg.nRiffPos = 0;
	seg.nMoviPos = nHeaderSize;
	seg.vIndex.assign( nStreams, SegIndex() );
	QWORD nPos = nHeaderSize + 12, nIxBytes = 0;
	auto Close = [&]() {
		if ( Settings.bWriteOdml )
			for ( SegIndex& x : seg.vIndex )
				if ( x.nEntries ) {
					x.nPos = nPos;
					nPos += STDINDEX_HEADER + 8ull * x.nEntries;
				}
		if ( m_vSeg.empty() && Settings.bWriteIdx1 ) {
			seg.nIdx1Pos = nPos;
			nPos += 8 + 16ull * seg.nCount;
		}
		seg.nEnd = nPos;
		m_vSeg.push_back( seg );
	};
	for ( size_t i = 0; i < m_vItems.size(); ++i ) {
		Item& it = m_vItems[i];
		const QWORD nChunk = ChunkBytes( it.pfe->m_nSize );
		QWORD nIx = nIxBytes;
		if ( Settings.bWriteOdml && it.bFrame )
			nIx += seg.vIndex[it.nStream].nEntries ? 8 : STDINDEX_HEADER + 8;
		const QWORD nIdx1 = m_vSeg.empty() && Settings.bWriteIdx1 ? 8 + 16ull * (seg.nCount + 1) : 0;
		if ( seg.nCount > 0 && nPos + nChunk + nIx + nIdx1 - seg.nRiffPos - 8 > nLimit ) {
			Close();
			seg = Segment();
			seg.vIndex.assign( nStreams, SegIndex() );
			seg.nRiffPos = nPos;
			seg.nMoviPos = nPos + 12;
			seg.nFirst = i;
			nPos += 24;
			nIxBytes = 0;
			nIx = Settings.bWriteOdml && it.bFrame ? STDINDEX_HEADER + 8 : 0;
		}
		it.nSeg = (DWORD)m_vSeg.size();
		it.nPos = nPos;
		nPos += nChunk;
		nIxBytes = nIx;
		++seg.nCount;
		if ( it.bFrame )
			++seg.vIndex[it.nStream].nEntries;
	}
	Close();
	for ( Segment& s : m_vSeg )
		for ( WORD k = 0; k < nStreams; ++k )
			s.vIndex[k].nDuration = SegmentDuration( k, s );
	return m_vSeg.size();
}

std::vector<BYTE> CAVIWriter::BuildHeader( unsigned nSuperEntries ) const
{
	const WORD nStreams = m_pAVIDesc->GetStreamCount();
	std::vector<BYTE> v;
	v.reserve( 4096 + nStreams * (SUPERINDEX_HEADER + 16 * nSuperEntries + 512) );
	const size_t nRiff = ListBegin( v, FCC('RIFF'), FCC('AVI ') );
	const size_t nHdrl = ListBegin( v, FCC('LIST'), FCC('hdrl') );
	AVIMAINHEADER a = m_avih;
	if ( !m_vSeg.empty() && m_nMainVideo >= 0 ) {
		DWORD n = 0;
		for ( size_t k = m_vSeg[0].nFirst; k < m_vSeg[0].nFirst + m_vSeg[0].nCount; ++k )
			if ( m_vItems[k].nStream == m_nMainVideo && m_vItems[k].bFrame )
				++n;
		a.dwTotalFrames = n; // OpenDML: frames in the first RIFF, dmlh: all
	}
	Chunk( v, FCC('avih'), &a, sizeof( a ) );
	for ( WORD i = 0; i < nStreams; ++i ) {
		const AVIStreamHeader& sh = *m_pAVIDesc->m_vpAVIStreamHeader[i];
		const size_t nStrl = ListBegin( v, FCC('LIST'), FCC('strl') );
		Chunk( v, FCC('strh'), &m_vStrh[i], sizeof( AVISTREAMHEADER ) );
		Chunk( v, FCC('strf'), m_vStrf[i].data(), m_vStrf[i].size() );
		if ( sh.m_AVIStrdChunk.m_size )
			Chunk( v, FCC('strd'), sh.m_AVIStrdChunk.data.pb, sh.m_AVIStrdChunk.m_size );
		if ( !sh.m_sName.empty() )
			Chunk( v, FCC('strn'), sh.m_sName.c_str(), sh.m_sName.size() + 1 );
		if ( !m_vVprp[i].empty() )
			Chunk( v, FCC('vprp'), m_vVprp[i].data(), m_vVprp[i].size() );
		if ( Settings.bWriteOdml ) { // super index, AVI_INDEX_OF_INDEXES
			const size_t nIndx = ChunkBegin( v, FCC('indx') );
			DWORD nUsed = 0;
			for ( const Segment& s : m_vSeg )
				if ( s.vIndex[i].nEntries )
					++nUsed;
			Put16( v, 4 );                              // wLongsPerEntry
			v.push_back( AVIMetaIndex::AVI_INDEX_SUB_DEFAULT );
			v.push_back( AVIMetaIndex::AVI_INDEX_OF_INDEXES );
			Put32( v, nUsed );
			Put32( v, m_vStat[i].fccChunk );
			Put32( v, 0 );
			Put32( v, 0 );
			Put32( v, 0 );
			unsigned n = 0;
			for ( const Segment& s : m_vSeg )
				if ( s.vIndex[i].nEntries && n < nSuperEntries ) {
					Put64( v, s.vIndex[i].nPos );
					Put32( v, STDINDEX_HEADER + 8 * s.vIndex[i].nEntries );
					Put32( v, s.vIndex[i].nDuration );
					++n;
				}
			for ( ; n < nSuperEntries; ++n ) {
				Put64( v, 0 );
				Put32( v, 0 );
				Put32( v, 0 );
			}
			ChunkEnd( v, nIndx );
		}
		ChunkEnd( v, nStrl );
	}
	if ( Settings.bWriteOdml ) {
		const size_t nOdml = ListBegin( v, FCC('LIST'), FCC('odml') );
		Chunk( v, FCC('dmlh'), &m_dmlh, sizeof( m_dmlh ) );
		ChunkEnd( v, nOdml );
	}
	ChunkEnd( v, nHdrl );
	const size_t nInfo = ListBegin( v, FCC('LIST'), FCC('INFO') );
	Chunk( v, FCC('ISFT'), sProgramTitle.c_str(), sProgramTitle.size() + 1 );
	ChunkEnd( v, nInfo );
	if ( Settings.bWriteAlign ) { // the first chunk of 'movi' at a multiple of 2048
		const size_t nJunk = (2048 - (v.size() + 12 + 8) % 2048) % 2048;
		const size_t n = ChunkBegin( v, FCC('JUNK') );
		v.resize( v.size() + nJunk, 0 );
		ChunkEnd( v, n );
	}
	Set32( v, nRiff, m_vSeg.empty() ? 0 : (DWORD)(m_vSeg[0].nEnd - 8) );
	return v;
}

bool CAVIWriter::Plan( int hti )
{
	m_nSuperEntries = 1;
	for ( int nTry = 0; nTry < 10; ++nTry ) {
		m_vSeg.clear();
		m_nHeaderSize = BuildHeader( m_nSuperEntries ).size();
		const size_t nSegs = PlanSegments( m_nHeaderSize );
		if ( nSegs > 1 && !Settings.bWriteOdml ) {
			OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "The file needs " + ToString( (QWORD)nSegs ) + " RIFF segments, that is only possible with OpenDML (don't use -wo)!" );
			return false;
		}
		if ( !Settings.bWriteOdml || nSegs <= m_nSuperEntries )
			return true;
		m_nSuperEntries = (unsigned)nSegs;
	}
	OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Segment planning does not converge!" );
	return false;
}

std::vector<BYTE> CAVIWriter::BuildStdIndex( const Segment& seg, WORD nStream ) const
{
	std::vector<BYTE> v;
	const SegIndex& x = seg.vIndex[nStream];
	v.reserve( STDINDEX_HEADER + 8ull * x.nEntries );
	const size_t n = ChunkBegin( v, IndexFcc( nStream ) );
	Put16( v, 2 ); // wLongsPerEntry
	v.push_back( AVIMetaIndex::AVI_INDEX_SUB_DEFAULT );
	v.push_back( AVIMetaIndex::AVI_INDEX_OF_CHUNKS );
	Put32( v, x.nEntries );
	Put32( v, m_vStat[nStream].fccChunk );
	Put64( v, seg.nMoviPos ); // qwBaseOffset
	Put32( v, 0 );
	for ( size_t k = seg.nFirst; k < seg.nFirst + seg.nCount; ++k ) {
		const Item& it = m_vItems[k];
		if ( it.nStream != nStream || !it.bFrame )
			continue;
		Put32( v, (DWORD)(it.nPos + 8 - seg.nMoviPos) );
		Put32( v, it.pfe->m_nSize | (it.bKey ? 0 : (DWORD)AVIMetaIndex::AVISTDINDEX_DELTAFRAME) );
	}
	ChunkEnd( v, n );
	return v;
}

std::vector<BYTE> CAVIWriter::BuildIdx1( const Segment& seg ) const
{
	std::vector<BYTE> v;
	v.reserve( 8 + 16 * seg.nCount );
	const size_t n = ChunkBegin( v, FCC('idx1') );
	const QWORD nBase = seg.nMoviPos + 8; // offsets relative to 'movi'
	for ( size_t k = seg.nFirst; k < seg.nFirst + seg.nCount; ++k ) {
		const Item& it = m_vItems[k];
		AVIINDEXENTRY ie;
		ie.ckid = it.pfe->m_fcc;
		ie.dwFlags = (it.bKey ? AVIINDEXENTRY::AVIIF_KEYFRAME : 0) | (it.bFrame ? 0 : AVIINDEXENTRY::AVIIF_NO_TIME);
		ie.dwChunkOffset = (DWORD)(it.nPos - nBase);
		ie.dwChunkLength = it.pfe->m_nSize;
		PutBytes( v, &ie, sizeof( ie ) );
	}
	ChunkEnd( v, n );
	return v;
}

bool CAVIWriter::WriteData( int hti, CSink& sink )
{
	const std::vector<BYTE> vHeader = BuildHeader( m_nSuperEntries );
	if ( vHeader.size() != m_nHeaderSize ) {
		OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_FATAL, "Header size differs from the plan!" );
		return false;
	}
	if ( !sink.Write( vHeader.data(), (DWORD)vHeader.size() ) )
		return false;
	const WORD nStreams = m_pAVIDesc->GetStreamCount();
	static const BYTE nPad = 0;
	for ( size_t nSeg = 0; nSeg < m_vSeg.size(); ++nSeg ) {
		const Segment& seg = m_vSeg[nSeg];
		BYTE h[24];
		const QWORD nMoviEnd = seg.nIdx1Pos ? seg.nIdx1Pos : seg.nEnd;
		DWORD n = 0;
		if ( nSeg > 0 ) {
			const DWORD r[3] = { FCC('RIFF'), (DWORD)(seg.nEnd - seg.nRiffPos - 8), FCC('AVIX') };
			memcpy( h, r, 12 );
			n = 12;
		}
		const DWORD l[3] = { FCC('LIST'), (DWORD)(nMoviEnd - seg.nMoviPos - 8), FCC('movi') };
		memcpy( h + n, l, 12 );
		if ( sink.Pos() != seg.nRiffPos + (nSeg > 0 ? 0 : seg.nMoviPos) || !sink.Write( h, n + 12 ) )
			return false;
		for ( size_t k = seg.nFirst; k < seg.nFirst + seg.nCount; ++k ) {
			const Item& it = m_vItems[k];
			const DWORD c[2] = { it.pfe->m_fcc, it.pfe->m_nSize };
			if ( sink.Pos() != it.nPos ) {
				OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_FATAL, "Write position differs from the plan at chunk " + ToString( (QWORD)k ) + "!" );
				return false;
			}
			if ( !sink.Write( c, 8 ) )
				return false;
			if ( it.pfe->m_pData ? !sink.Write( it.pfe->m_pData, it.pfe->m_nSize ) : (it.pfe->m_nSize && !sink.Copy( it.pfe->m_nFilePos, it.pfe->m_nSize )) )
				return false;
			if ( (it.pfe->m_nSize & 1) && !sink.Write( &nPad, 1 ) )
				return false;
			if ( (k & 255) == 0 )
				OSStatsSet( sink.Pos() );
		}
		if ( Settings.bWriteOdml )
			for ( WORD s = 0; s < nStreams; ++s )
				if ( seg.vIndex[s].nEntries ) {
					const std::vector<BYTE> v = BuildStdIndex( seg, s );
					if ( sink.Pos() != seg.vIndex[s].nPos || !sink.Write( v.data(), (DWORD)v.size() ) )
						return false;
				}
		if ( seg.nIdx1Pos ) {
			const std::vector<BYTE> v = BuildIdx1( seg );
			if ( sink.Pos() != seg.nIdx1Pos || !sink.Write( v.data(), (DWORD)v.size() ) )
				return false;
		}
		if ( sink.Pos() != seg.nEnd )
			return false;
	}
	return true;
}

bool CAVIWriter::WriteAVIFile( int hti, const std::string& sOFilename )
{
	namespace fs = std::filesystem;
	const int htiW = OSNodeCreate( hti, "Writing '" + sOFilename + "'" );
	if ( Settings.nFastmodeCount > 0 || !Settings.bCheckIndex ) {
		OSNodeCreateAlert( htiW, CIOService::EPRIORITY::EP_ERROR, "Writing needs the complete 'movi' list (no -p, no -c)!" );
		return false;
	}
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
	if ( !Prepare( htiW ) )
		return false;
	ComputeHeaders( htiW );
	if ( !Plan( htiW ) )
		return false;
	{
		DWORD n = 0;
		for ( size_t k = m_vSeg[0].nFirst; k < m_vSeg[0].nFirst + m_vSeg[0].nCount; ++k )
			if ( (int)m_vItems[k].nStream == m_nMainVideo && m_vItems[k].bFrame )
				++n;
		if ( m_pAVIDesc->m_AVIMainHeader.dwTotalFrames != n )
			OSNodeCreateValue( htiW, "avih dwTotalFrames (first RIFF): " + ToString( (QWORD)m_pAVIDesc->m_AVIMainHeader.dwTotalFrames ) + " -> " + ToString( (QWORD)n ) );
	}
	for ( WORD i = 0; i < m_pAVIDesc->GetStreamCount(); ++i ) {
		const StreamStat& st = m_vStat[i];
		if ( !m_pAVIDesc->m_vpAVIStreamHeader[i]->IsVideoStream() || !st.nFrames )
			continue;
		std::string s = "Stream " + ToString( (QWORD)i ) + " key frames: " + ToString( (QWORD)st.nKeys ) + " of " + ToString( (QWORD)st.nFrames ) + " (from the bitstream "
			+ ToString( (QWORD)st.nKeyBitstream ) + ", from the old index " + ToString( (QWORD)st.nKeyIndex );
		if ( st.nKeyGuess )
			s += ", without information " + ToString( (QWORD)st.nKeyGuess );
		OSNodeCreateValue( htiW, s + ")" );
		if ( st.nKeyChanged )
			OSNodeCreateAlert( htiW, CIOService::EPRIORITY::EP_INFO, "Stream " + ToString( (QWORD)i ) + ": " + ToString( (QWORD)st.nKeyChanged ) + " key frame flags differ from the old index." );
		if ( st.nKeyGuess > 1 )
			OSNodeCreateAlert( htiW, CIOService::EPRIORITY::EP_WARNING, "Stream " + ToString( (QWORD)i ) + ": " + ToString( (QWORD)st.nKeyGuess ) + " frames without frame type and old index entry, only the first frame is marked as key frame!" );
	}
	const QWORD nSize = m_vSeg.back().nEnd;
	OSNodeCreateValue( htiW, "Layout: header " + ToString( m_nHeaderSize ) + ", " + ToString( (QWORD)m_vItems.size() ) + " chunks, " + ToString( (QWORD)m_vSeg.size() ) + " RIFF segment(s)"
		+ (Settings.bWriteOdml ? ", OpenDML index" : "") + (Settings.bWriteIdx1 ? ", 'idx1'" : "") + ", " + ToString( nSize ) + " bytes" );

	std::unique_ptr<CSink> pSink;
	bool bUnbuffered = false;
	if ( Settings.bWriteLegacyIO )
		pSink = std::make_unique<CLegacySink>( *this );
	else {
		CFileWriter::Options opt;
		opt.bUnbuffered = !Settings.bWriteCached && (Settings.bWriteUnbuffered || nSize >= 64ull * 1024 * 1024); // measured: about 40 % faster than cached for large files, no cache pollution
		opt.nPreallocate = nSize;
		bUnbuffered = opt.bUnbuffered;
		pSink = std::make_unique<CBufferedSink>( *this, opt );
	}
	OSStatsSet( CIOService::EPARSERSTATE::PS_WRITING );
	OSStatsInit( nSize );
	const auto t0 = std::chrono::steady_clock::now();
	if ( !pSink->Create( sOFilename, Settings.bOverwrite ) ) {
		OSNodeCreateAlert( htiW, CIOService::EPRIORITY::EP_ERROR, "Can't create the output file: " + pSink->ErrorText() );
		return false;
	}
	bool bOk = WriteData( htiW, *pSink );
	if ( bOk )
		bOk = pSink->Close();
	else
		pSink->Abort();
	const double dSec = std::chrono::duration<double>( std::chrono::steady_clock::now() - t0 ).count();
	if ( !bOk ) {
		OSNodeCreateAlert( htiW, CIOService::EPRIORITY::EP_ERROR, "Writing failed, output deleted: " + pSink->ErrorText() );
		return false;
	}
	std::ostringstream s;
	s.setf( std::ios::fixed );
	s.precision( 2 );
	s << "Written " << nSize << " bytes in " << dSec << " s (" << (dSec > 0 ? (double)nSize / dSec / (1024 * 1024) : 0.0) << " MiB/s"
		<< (Settings.bWriteLegacyIO ? ", old overlapped I/O" : bUnbuffered ? ", unbuffered" : ", cached") << ", waited for the disk " << pSink->WaitSeconds() << " s)";
	OSNodeCreateValue( htiW, s.str() );
	return true;
}
