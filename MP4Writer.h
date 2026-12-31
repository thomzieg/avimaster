#pragma once

// =========================================================================================================================
// MP4/MOV writer: rewrites an ISO base media / QuickTime file with a newly built container. The samples are copied
// unchanged; the 'moov' box is rebuilt from the sample tables of the input:
//
//   mvhd:  duration, next_track_ID
//   tkhd:  duration (sum of the edits or the media duration)
//   elst:  an existing edit list (one media edit, optionally behind empty edits) is shortened where it reaches beyond
//          the media (cut file) or has the duration 0; shorter edits (audio encoder delay and padding) are intended and
//          kept. Edit lists are not created, that would shift the track against the others
//   mdhd:  duration
//   stbl:  stts, ctts (version 1 for negative offsets), cslg, stss (key frames from the bitstream, the old flags where
//          the bitstream says nothing), stsc, stsz, stco/co64 for the new interleaved layout
//
// Everything else (sample descriptions, hdlr, udta, meta, tref, sdtp, sample groups, unknown boxes) is copied as it is.
// The layout is ftyp, moov (faststart; -wm: at the end), other top level boxes, one mdat with the chunks of all tracks
// interleaved by decoding time (-wi##: chunk duration in 1/10 s). The file is planned completely and then written
// strictly sequentially through CFileWriter (FileWriter.h).
//
// Repair (MP4Repair.cpp): a file without a (complete) moov, e.g. an interrupted recording, is rebuilt from mdat: the
// H.264/HEVC access units are found by their length prefixed NAL units. The sample entry comes from the in-band
// parameter sets or from a reference file of the same device (-wr), the frame rate from -fv, the reference, the SPS VUI, the
// interleaving with the audio or 25 fps; the composition offsets from the picture order count. The data between the pictures becomes the sound track:
// AAC LC frames (found by a complete parse, also without a reference) or samples of the constant size of the reference.
//
// Not supported (error): fragmented files (moof), external data references.
// =========================================================================================================================

#include "IOService.h"
#include "FileWriter.h"
#include <vector>

class CMP4Writer : public CIOServiceHelper
{
public:
	explicit CMP4Writer( CIOService& ioservice );

	bool WriteMP4File( int hti, const std::string& sOFilename );

	struct RepairInfo;                         // MP4Repair.cpp

	// can WriteMP4File() repair this file without a complete 'moov'? Only the beginning of the media data is read, no output
	enum class EProbe { Avc, Hevc, NoParameterSets, NoVideo, NoData };
	EProbe ProbeRepair( int hti );

private:
	struct InBox {                                 // box of the input: top level (file positions) or inside m_vMoov (offsets)
		FOURCC fcc = 0;
		QWORD nPos = 0, nSize = 0;                 // incl. header
		DWORD nHeader = 8;
		QWORD Payload() const { return nPos + nHeader; }
		QWORD End() const { return nPos + nSize; }
	};
	struct Sample {
		QWORD nSrc;                                // input file position
		DWORD nSize;
		DWORD nDur;                                // stts delta
		long long nCto;                            // ctts offset
		DWORD nDesc;                               // sample description index (1 based)
		bool bKey;                                 // new sync flag
		bool bOldKey;                              // input sync flag ('stss', all if none)
	};
	struct Chunk { size_t nTrack; size_t nFirst; size_t nCount; QWORD nPos; QWORD nDts; };
	struct Edit { QWORD nDur; long long nTime; DWORD nRate; };
	struct Track {
		InBox trak, stbl, stsd;
		DWORD nID = 0;
		FOURCC fccHandler = 0, fccEntry = 0;
		DWORD nTimescale = 0;
		std::vector<Sample> v;
		std::vector<size_t> vChunks;               // indices into m_vChunks
		bool bCtts = false;
		// edit list
		bool bElst = false, bEditsKept = false;
		BYTE nElstVersion = 0;
		std::vector<Edit> vEdits;
		// durations: old values from the input, new ones computed
		QWORD nOldMdhd = 0, nOldTkhd = 0, nMdhd = 0, nTkhd = 0;
		// key frames
		DWORD nKeyBitstream = 0, nKeyKept = 0, nKeyChanged = 0;
		QWORD nDropped = 0;                        // samples behind the end of the file
		QWORD nBytes = 0;
	};

	bool ReadTopLevel( int hti, bool bQuiet = false );
	bool ReadMoov( int hti );
	bool ParseMoov( int hti );
	bool ReadTrack( int hti, const InBox& trak, Track& t );
	bool ReadSampleTable( int hti, Track& t );
	void AnalyseKeyFrames( int hti, Track& t );
	void ComputeDurations( Track& t );
	void PlanChunks();
	std::vector<BYTE> BuildMoov( bool bCo64 );
	void EmitContainer( std::vector<BYTE>& v, const InBox& b, int nTrack ) const;
	void EmitStbl( std::vector<BYTE>& v, const Track& t, bool bCo64 ) const;
	void EmitTkhd( std::vector<BYTE>& v, const InBox& b, const Track& t ) const;
	void EmitMdhd( std::vector<BYTE>& v, const InBox& b, const Track& t ) const;
	void EmitMvhd( std::vector<BYTE>& v, const InBox& b ) const;
	void EmitElst( std::vector<BYTE>& v, const Track& t ) const;
	void EmitRaw( std::vector<BYTE>& v, const InBox& b ) const;
	void EmitCut( std::vector<BYTE>& v, const InBox& b, size_t nSamples ) const; // per sample table for the first nSamples samples
	std::vector<InBox> Children( const InBox& b, DWORD nSkip = 0 ) const; // children inside m_vMoov, nSkip: bytes before the first child (FullBox)
	const InBox* Child( const std::vector<InBox>& v, FOURCC fcc ) const;
	bool Plan( int hti );
	bool WriteData( int hti, CFileWriter& fw );
	bool CopySource( CFileWriter& fw, QWORD nSrcPos, DWORD n ) const;
	// repair (MP4Repair.cpp)
	bool Repair( int hti );
	bool MediaRange( QWORD& nBegin, QWORD& nEnd ) const;                            // media data of a file without 'moov'
	EProbe ProbeCodec( int hti, QWORD nBegin, QWORD nEnd );
	bool ReadReference( int hti, RepairInfo& r );
	bool ScanMdat( int hti, RepairInfo& r, QWORD nBegin, QWORD nEnd, std::vector<Sample>& v );
	void PictureOrder( int hti, RepairInfo& r, std::vector<Sample>& v );
	void BuildSkeleton( const RepairInfo& r );
	bool AudioConfig( int hti, RepairInfo& r, double dVideo );                      // audio format of the reference or detected AAC
	bool AudioSamples( int hti, RepairInfo& r, std::vector<Sample>& va );          // samples of the sound track from the gaps
	double FrameRateFromAudio( int hti, RepairInfo& r, const std::vector<Sample>& v, const std::vector<Sample>& va, double dKnown ); // frame rate from the interleaving
	void AudioReport( int hti, RepairInfo& r, const std::vector<Sample>& va, double dVideo ); // AAC sample entry, report
	bool ReadGap( const std::pair<QWORD, QWORD>& g, std::vector<BYTE>& b );
	const BYTE* Peek( QWORD nPos, DWORD n );   // buffered read, nullptr behind the end of the file

	std::vector<InBox> m_vTop;                     // top level boxes of the input
	std::vector<BYTE> m_vMoov;                     // the input 'moov' box
	InBox m_moov;                                  // inside m_vMoov (nPos 0)
	DWORD m_nMovieTimescale = 0;
	QWORD m_nMvhdOld = 0, m_nMvhd = 0;
	DWORD m_nNextTrackID = 1;
	std::vector<Track> m_vTracks;
	std::vector<Chunk> m_vChunks;                  // in file order
	// layout
	bool m_bCo64 = false, m_bLargeMdat = false;
	std::vector<BYTE> m_vHead, m_vTail;            // everything before / behind the chunks
	QWORD m_nMdatPayload = 0, m_nSize = 0;
	mutable DWORD m_nBadBoxes = 0;              // invalid box sizes in m_vMoov
	// repair
	bool m_bRepair = false;
	std::vector<BYTE> m_vFtyp;                     // generated if the input has none
	std::vector<BYTE> m_vWin;                      // Peek() buffer
	QWORD m_nWinPos = 0;
};
