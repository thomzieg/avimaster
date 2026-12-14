#pragma once

// =========================================================================================================================
// AVI writer: rewrites a parsed AVI file (CAVIParser with index check, the 'movi' chunk list m_vpFrameEntries) with newly
// generated headers and indexes. The chunks are copied unchanged and in their order; everything else is computed:
//
//   avih:  dwMicroSecPerFrame, dwMaxBytesPerSec (largest amount of data in one second), dwTotalFrames (first RIFF),
//          dwStreams, dwSuggestedBufferSize, dwWidth/dwHeight, flags (HASINDEX, ISINTERLEAVED, TRUSTCKTYPE)
//   strh:  dwLength, dwSuggestedBufferSize, rcFrame, fccHandler, rate/scale, PCM sample size, palette change flag
//   strf:  biSize, biSizeImage (uncompressed video), cbSize, PCM block align, nAvgBytesPerSec
//   vprp:  video properties (refresh rate, aspect ratio from the bitstream, fields)
//   dmlh:  dwGrandFrames
//   idx1 and OpenDML 'indx'/'ix##': key frames from the bitstream analysis (frame types), the old index only where the
//          bitstream says nothing; RIFF 'AVIX' segments of at most Settings.nWriteRiffMB
//
// The complete layout is planned before writing, so the file is written strictly sequentially without seeking back.
// The output goes through CFileWriter (FileWriter.h): buffers written by a worker thread, unbuffered for large files.
// =========================================================================================================================

#include "IOService.h"
#include "AVIParser.h"
#include "FileWriter.h"
#include <memory>
#include <vector>

class CAVIWriter : public CIOServiceHelper
{
public:
	CAVIWriter( CIOService& ioservice, CAVIParser::AVIFileHeader* pAVIDesc );
	~CAVIWriter();

	bool WriteAVIFile( int hti, const std::string& sOFilename );

private:
	struct Item {                          // one chunk to copy
		const CAVIParser::AVIFrameEntry* pfe;
		WORD nStream;
		bool bKey;                         // key frame (idx1 AVIIF_KEYFRAME, 'ix##' without delta flag)
		bool bFrame;                       // counts as a frame of its stream and is in 'ix##' (not '##pc')
		DWORD nSeg;                        // RIFF segment (0 = 'AVI ')
		QWORD nPos;                        // file position of the chunk header
	};
	struct StreamStat {
		DWORD nChunks = 0, nFrames = 0, nPalChanges = 0, nMax = 0, nKeys = 0;
		QWORD nBytes = 0;
		size_t nFirst = (size_t)-1, nLast = 0; // item index
		FOURCC fccChunk = 0;               // chunk id of the frames ('00dc', '01wb')
		// key frame decision
		DWORD nKeyBitstream = 0, nKeyIndex = 0, nKeyGuess = 0, nKeyChanged = 0, nOldIndexKnown = 0;
	};
	struct SegIndex { QWORD nPos = 0; DWORD nEntries = 0; DWORD nDuration = 0; }; // 'ix##' of one stream in one segment
	struct Segment {
		QWORD nRiffPos = 0, nMoviPos = 0, nEnd = 0;  // 'RIFF', 'LIST' 'movi', end of the RIFF
		size_t nFirst = 0, nCount = 0;               // items
		QWORD nIdx1Pos = 0;
		std::vector<SegIndex> vIndex;                // per stream
	};

	bool Prepare( int hti );                       // items, key frames, statistics
	void ComputeHeaders( int hti );                // new avih/strh/strf, report the changes
	bool Plan( int hti );                          // segments and positions
	size_t PlanSegments( QWORD nHeaderSize );      // returns the number of segments
	std::vector<BYTE> BuildHeader( unsigned nSuperEntries ) const;
	std::vector<BYTE> BuildStdIndex( const Segment& seg, WORD nStream ) const;
	std::vector<BYTE> BuildIdx1( const Segment& seg ) const;
	bool WriteData( int hti, CFileWriter& fw );
	bool CopySource( CFileWriter& fw, QWORD nSrcPos, DWORD n ) const; // n bytes of the input file
	DWORD SegmentDuration( WORD nStream, const Segment& seg ) const;
	bool IsKey( const CAVIParser::AVIFrameEntry& fe, const AVIStreamHeader& sh, StreamStat& st ) const;

	CAVIParser::AVIFileHeader* m_pAVIDesc;
	std::vector<Item> m_vItems;
	std::vector<StreamStat> m_vStat;
	std::vector<Segment> m_vSeg;
	unsigned m_nSuperEntries = 1;
	QWORD m_nHeaderSize = 0;
	int m_nMainVideo = -1;
	// the new header values
	AVIMAINHEADER m_avih = {};
	AVIEXTHEADER m_dmlh = {};
	std::vector<AVISTREAMHEADER> m_vStrh;
	std::vector<std::vector<BYTE>> m_vStrf, m_vVprp;
};
