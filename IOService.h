#pragma once

#include "Helper.h"
#include "IOBase.h"

class Settings {
public:
	Settings();
	// GUI exposed
	int nVerbosity;
	bool bCheckIndex; 
	DWORD nTraceMoviEntries;
	DWORD nTraceIndxEntries;
	bool bForceChunkSize;
	bool bTight;

	// GUI not exposed
	DWORD nTraceIdx1Entries; // überflüssig?
	DWORD nFastmodeCount;
	enum class EFORCE { EM_FORCENONE, EM_FORCERIFFINTEL, EM_FORCERIFFNETWORK, EM_FORCEMPEG };
	EFORCE eForce;

	// per Write
	double fSetVideoFPS;
	std::set<WORD> vStripStreams;
	std::string sWriteFile;   // output file (second file argument), CAVIWriter
	std::string sWriteRef;    // -wr<file> MP4 repair: reference file of the same device
	bool bOverwrite;          // -o
	bool bWriteCached;        // -wc through the file cache (default: unbuffered from 64 MiB on; network drives, output read again at once)
	bool bWriteOdml;          // -wo off: no OpenDML index (only possible up to one RIFF segment)
	bool bWriteIdx1;          // -wx off: no 'idx1'
	bool bIgnoreIndexOrder;   // -wn AVI: write although the index defines another frame order than 'movi'
	bool bWriteAlign;         // -wa JUNK so that the first 'movi' chunk starts at a multiple of 2048
	DWORD nWriteRiffMB;       // -ws#### maximum size of a RIFF segment in MiB
	bool bWriteMoovEnd;       // -wm MP4/MOV: 'moov' at the end
	DWORD nWriteInterleave;   // -wi## MP4/MOV: chunk duration in 1/10 s

//private:
	DWORD nDumpJunkCount;
};

class CIOService
{
	friend class CIOServiceHelper;
public:
	explicit CIOService(const Settings& settings) : Settings(settings) { m_bAligned = false; m_bNetworkByteorder = false; }
	//	~CIOService();
	enum class EPARSERSTATE { PS_PARSING = 0, PS_INDEXCHECK, PS_CLEANUP, PS_WRITING, PS_READY };
	enum class EPRIORITY { EP_NONE, EP_INFO, EP_WARNING, EP_ERROR, EP_FATAL };
	// TODO CIOService::EPRIORITY::EP_INTERNAL, z.b. wenn Chunksize > MAXDWORD oder als FATAL

	void SetParams(bool bAligned, bool bNetworkByteorder) { m_bAligned = bAligned; m_bNetworkByteorder = bNetworkByteorder; }
	bool IsNetworkByteorder() const { return m_bNetworkByteorder; }
	bool IsAligned() const { return m_bAligned; }

	static int OSNodeFileNew(int htiparent, std::string_view sText);
	static int OSNodeFileEnd(int htiparent, std::string_view sText);
	int OSNodeCreate(int htiparent, QWORD nPos, std::string_view sText, std::string_view sToken1, QWORD nSize = -1, std::string_view sToken2 = "") const;
	int OSNodeCreate(int htiparent, QWORD nPos, std::string_view sText, FOURCC fcc1 = 0, DWORD nSize = (DWORD)-1, FOURCC fcc2 = 0) const { return OSNodeCreate(htiparent, nPos, sText, fcc1 > 0 ? FCCToString(fcc1) : "", (nSize == (DWORD)-1 ? (QWORD)-1 : nSize), fcc2 > 0 ? FCCToString(fcc2) : ""); }
	static int OSNodeCreate(int htiparent, std::string_view sText);
	int OSNodeAppendSize(int htiparent, QWORD nSize) const; // Größe nachträglich anhängen
	static int OSNodeAppendImportant(int htiparent); // nachträglich setzen
	static int OSNodeCreateValue(int hti, std::string_view s);
	int OSNodeCreateValue(int hti, std::string_view s, bool bBold) const;
	int OSNodeCreateValue(int hti, int nLevel, std::string_view s) const { if (nLevel <= Settings.nVerbosity) return OSNodeCreateValue(hti, s); else return hti; }
	static int OSNodeCreateAlert(int hti, EPRIORITY ePriority, std::string_view sText);

	void OSStatsInit(QWORD nSize) const;
	void OSStatsSet(QWORD nPos) const;
	static void OSStatsSet(EPARSERSTATE eParserState);

	bool DumpBytes(const void* p, DWORD n, int hti) const;

	bool ReadOpen(const std::string& sFilename) { return ior.Open(sFilename); }
	bool ReadClose() { return ior.Close(); }
	bool ReadSeek(long long n, bool bCount = true) { return ior.Seek(n, bCount); }
	bool ReadBytes(void* p, DWORD n, int hti, bool bCount = true);
	bool ReadMax(void* p, DWORD nActual, DWORD nMax, int hti);
	bool ReadSeekFwdDumpChecksum(QWORD n, QWORD& nChecksum, int hti = 0); // only forward...
	bool ReadSeekFwdDump(QWORD n, int hti = 0); // only forward...
	bool ReadDumpBytes(BYTE* p, DWORD n, int hti, bool bCount = true);
	bool ReadDumpErrorContext(DWORD n, int hti);
	//	bool ReadDWORD( DWORD& n, int hti ) const;
	bool ReadAlign(DWORD& nSize) { if (m_bAligned && (nSize & 1) != 0 && GetReadTotalBytes() < GetReadFileSize()) { if (!ReadSeekFwdDump(1)) return false; ++nSize; } return true; }
	QWORD GetReadFileSize() const { return ior.GetFileSize(); }
	QWORD GetReadPos() const { return ior.GetPos(); }
	bool SetReadPos(QWORD n) const { return ior.SetPos(n); }
	QWORD GetReadTotalBytes() const { return ior.GetTotalBytes(); }
	void ReadAddTotalBytes(QWORD n) { ior.AddTotalBytes(n); }
	bool ReadN(void* p, DWORD n) { return ior.ReadN(p, n); }

DWORD Align(DWORD& n) const { if (m_bAligned) n += (n & 0x01); return n; }
	DWORD Aligned(DWORD n) const { return (m_bAligned ? n + (n & 0x01) : n); }

protected:
	bool m_bAligned;
	bool m_bNetworkByteorder;
	mutable DWORD m_nStatCount;

public:
	Settings Settings;
protected:
	ior ior; // gcc needs class
};

class CIOServiceHelper
{
protected:
	CIOServiceHelper( CIOService& ioservice ) : Settings(ioservice.Settings), io(ioservice) {}

	void SetParams( bool bAligned, bool bNetworkByteorder ) const { io.SetParams( bAligned, bNetworkByteorder ); }
	bool IsNetworkByteorder() const { return io.m_bNetworkByteorder; }
	bool IsAligned() const { return io.m_bAligned; }

	int OSNodeFileNew(int htiparent, std::string_view sText) const { return io.OSNodeFileNew(htiparent, sText); }
	int OSNodeFileEnd(int htiparent, std::string_view sText) const { return io.OSNodeFileEnd(htiparent, sText); }
	int OSNodeCreate( int htiparent, QWORD nPos, std::string_view sText, std::string_view sToken1, QWORD nSize = -1, std::string_view sToken2 = "" ) const { return io.OSNodeCreate(htiparent, nPos, sText, sToken1, nSize, sToken2); }
	int OSNodeCreate( int htiparent, QWORD nPos, std::string_view sText, FOURCC fcc1 = 0, QWORD nSize = (QWORD)-1, FOURCC fcc2 = 0 ) const { return OSNodeCreate( htiparent, nPos, sText, fcc1 > 0 ? FCCToString( fcc1 ) : "", nSize, fcc2 > 0 ? FCCToString( fcc2 ) : "" ); }
	int OSNodeCreate( int htiparent, std::string_view sText ) const { return io.OSNodeCreate(htiparent, sText); }
	int OSNodeAppendSize( int htiparent, QWORD nSize ) const { return io.OSNodeAppendSize(htiparent, nSize); } // Größe nachträglich anhängen
	int OSNodeAppendImportant( int htiparent ) const { return io.OSNodeAppendImportant(htiparent); } // nachträglich setzen
	int OSNodeCreateValue( int hti, std::string_view s ) const { return io.OSNodeCreateValue(hti, s); }
	int OSNodeCreateValue( int hti, std::string_view s, bool bBold ) const { return io.OSNodeCreateValue(hti, s, bBold); }
	int OSNodeCreateValue( int hti, int nLevel, std::string_view s ) const { return io.OSNodeCreateValue(hti, nLevel, s); } 
	int OSNodeCreateAlert( int hti, CIOService::EPRIORITY ePriority, std::string_view sText ) const { return io.OSNodeCreateAlert(hti, ePriority, sText); }

	void OSStatsInit( QWORD nSize ) const { return io.OSStatsInit(nSize); }
	void OSStatsSet(QWORD nPos) const { return io.OSStatsSet(nPos); }
	void OSStatsSet(CIOService::EPARSERSTATE eParserState ) const { return io.OSStatsSet(eParserState); }

	bool DumpBytes( const void* p, DWORD n, int hti ) const { return io.DumpBytes(p, n, hti); }

	bool ReadOpen( const std::string& sFilename ) const { return io.ior.Open( sFilename ); }
	bool ReadClose() const { return io.ior.Close(); }
	bool ReadSeek( long long n, bool bCount = true ) const { return io.ior.Seek( n, bCount ); }
	bool ReadBytes(void* p, DWORD n, int hti, bool bCount = true) const { return io.ReadBytes(p, n, hti, bCount); }
	bool ReadMax( void* p, DWORD nActual, DWORD nMax, int hti ) const { return io.ReadMax(p, nActual, nMax, hti); }
	bool ReadSeekFwdDumpChecksum(QWORD n, QWORD& nChecksum, int hti = 0) const { return io.ReadSeekFwdDumpChecksum(n, nChecksum, hti); } // only forward...
	bool ReadSeekFwdDump( QWORD n, int hti = 0 ) const { return io.ReadSeekFwdDump(n, hti); } // only forward...
	bool ReadDumpBytes( BYTE* p, DWORD n, int hti, bool bCount = true ) const { return io.ReadDumpBytes(p, n, hti, bCount); }
	bool ReadDumpErrorContext( DWORD n, int hti ) const { return io.ReadDumpErrorContext(n, hti); }
//	bool ReadDWORD( DWORD& n, int hti ) const;
	bool ReadAlign( DWORD& nSize ) const { if (io.m_bAligned && (nSize & 1) != 0 && GetReadTotalBytes() < GetReadFileSize() ) { if ( !ReadSeekFwdDump( 1 ) ) return false; ++nSize; } return true; }
	QWORD GetReadFileSize() const { return io.ior.GetFileSize(); }
	QWORD GetReadPos() const { return io.ior.GetPos(); }
	bool SetReadPos( QWORD n ) const { return io.ior.SetPos( n ); }
	QWORD GetReadTotalBytes() const { return io.ior.GetTotalBytes(); }
	void ReadAddTotalBytes( QWORD n ) const { io.ior.AddTotalBytes( n ); }
	bool ReadN( void* p, DWORD n ) const { return io.ior.ReadN( p, n ); }
	const std::string& GetReadFileName() const { return io.ior.GetFileName(); }
	std::string GetReadFileDate() const { return io.ior.GetFileDate(); }
	void ReadFromMemory( const BYTE* p, QWORD n ) const { io.ior.ReadFromMemory( p, n ); }
	void ReadFromFile() const { io.ior.ReadFromFile(); }

inline DWORD Align( DWORD& n ) const { if (io.m_bAligned ) n += (n & 0x01); return n; }
	inline DWORD Aligned( DWORD n ) const { return (io.m_bAligned ? n + (n & 0x01) : n); }

protected:
	class Settings& Settings; // class: the member has the name of its type

protected: //private:
	CIOService& io;
};

