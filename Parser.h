#pragma once

#include "IOService.h"
#include "CodecCommon.h"

class CParser : public CIOServiceHelper
{
public:
	CParser( CIOService& ioservice );
	virtual ~CParser() {};

	void Parse(const std::string& sIFilename);
	virtual bool ReadFile(int /*hti*/) { ASSERT(false); return false; }
	virtual bool ReadChunk(int /*hti*/, QWORD /*nSize*/) { ASSERT(false); return false; }
	QWORD GetChecksum() const { return m_nChecksum; }

protected:
	// repair hint: the command line that writes a new file, only for damage that rewriting (CAVIWriter, CMP4Writer) really repairs
	void HintRewrite( int hti, const std::string& sText, const std::string& sOptions = "" ) const;
	bool PeekBytes( QWORD nPos, BYTE* p, DWORD n ) const; // reads at an absolute position, the read position is not changed

	struct DDEFV {
		DWORD nFieldCount;
		enum { VDT_INFIX, VDT_POSTFIX, VDT_VIDEOFOURCC, VDT_WAVEFORMATTAG, VDT_LANGUAGE } eType; // One Value or multiple Values, or a lookup in the shared codec name tables (CodecNames.h)
		struct DESC {
			union {
				DWORD_PTR nValue;
				const char* sValue;
			};
			const char* sDescription;
			enum { VDTV_BITFIELD, VDTV_BITVALUE, VDTV_VALUE } eValue; // VALUE für INFIX, oder Bit oder Geundeter Value
		} desc[99];
	};

	struct DDEF {
		WORD nFieldCount;
		const char* sName;
		const char* sGUID;
		WORD nMinSize;
		WORD nMaxSize;
		struct DESC {
			enum { DT_BYTE, DT_SBYTE, DT_SHORT, DT_WORD, DT_TRIPLE, DT_LONG, DT_DWORD, DT_QWORD, DT_UTF8STRING_LENGTHINBYTES, DT_UTF16STRING_LENGTHINBYTES,
					DT_UTF16STRING_LENGTHINWORDS, DT_MBCSSTRING, DT_BYTES, DT_BYTES_ADJUSTSIZE, DT_FILETIME1601, 
					DT_DURATION100NS, DT_APPLEDATE1904, DT_APPLEDATE1904_64, DT_APPLEFIXEDFLOAT16, DT_APPLEFIXEDFLOAT32,
					DT_EXTENDED, DT_NODELOOP, DT_LOOP, DT_LOOPEND, DT_GUID, DT_CALLBACK, DT_FCC, DT_END } eType;
			short nLen; 
			enum { DTL_HEX = 0x4000 }; // interpret as Hex Value, don't use high bit! Das ist noch nicht ok!!!
			short nVerbosity;
			const char* sDescription;
			const DDEFV* ddefv;
			void* pStoreValue;
		} desc[99];
	};

	static constexpr DDEFV ddefvVideoFourCC = { 0, DDEFV::VDT_VIDEOFOURCC }; // BITMAPINFOHEADER biCompression / FourCC -> codec::BitmapCompressionName()
	static constexpr DDEFV ddefvWaveFormatTag = { 0, DDEFV::VDT_WAVEFORMATTAG }; // WAVEFORMATEX wFormatTag -> codec::WaveFormatTagName()
	static constexpr DDEFV ddefvLanguage = { 0, DDEFV::VDT_LANGUAGE }; // QuickTime / ISO base media language -> codec::QuickTimeLanguageName()

	struct value { value( const std::string& _s ) : dw( 0 ), s( _s ) {} value( DWORD _dw ) : dw( _dw ) {} DWORD dw; std::string s; }; // union geht nicht...
	typedef std::vector<value> VALUE_STACK;
	static void SetStackValue( VALUE_STACK& vs, DWORD nField, const value& v ); // stack index == field index, overwrite on every loop pass
	struct LOOP_STACK_ENTRY {
		int hti;
		int hticur; // current item node of the outer loop, restored when the nested loop ends
		DWORD nField;
		DWORD nCount;
		DWORD nSize;
		bool bNodeLoop;
	};
	typedef std::vector<LOOP_STACK_ENTRY> LOOP_STACK;
	
	virtual DWORD ParserCallback( const std::string& /*sGuid*/, DWORD /*nSize*/, const BYTE* /*buffer*/, DWORD /*pos*/, int /*hti*/, const VALUE_STACK& /*vstack*/, DWORD /*nField*/ ) const { ASSERT( false ); return 0; }

	// Hier bei nSize die Gesamtgröße, also bereits gelesen (nFileOffset) + noch zu lesen reinstecken 
	DWORD Dump( int hti, DWORD nFilePosOffset, DWORD nSize, const DDEF* ddef, DWORD nMaxCount = (DWORD)-1 ) { return Dump( hti, nFilePosOffset, nSize, nSize, ddef, nMaxCount ); }
	DWORD Dump( int hti, DWORD nFilePosOffset, DWORD nSize, DWORD nChunkSize, const DDEF* ddef, DWORD nMaxCount = (DWORD)-1 ) const;
	// hier bei nSize nur was noch zu lesen ist reinstecken
	DWORD Dump( int hti, DWORD nFilePosOffset, const void* p, DWORD nSize, DWORD nChunkSize, const DDEF* ddef, DWORD nMaxCount = (DWORD)-1 ) const;
	template<typename T> inline DWORD X( T t, int& hti, const std::string& sPrefix, const CParser::DDEF::DESC* ddef, DWORD nField, VALUE_STACK& nvValues, DWORD nLoopCount, DWORD nMaxCount ) const;
	template<typename T> inline std::string& Values(bool bInfix, int hti, T t, std::string& s, const CParser::DDEFV* ddef) const;
	template<typename T>
	static inline std::string& ValuesString( T t, std::string& s, const CParser::DDEFV* ddef );

	// emits the lines of a shared codec decoder (CodecCommon.h) below hti, honouring the verbosity of each line
	void EmitCodecOutput( int hti, const codec::CCodecOutput& out, int nLevelOffset = 0 ) const;

	DWORD DumpBitmapinfo( DWORD& nWidth, DWORD& nHeight, DWORD nSize, const BYTE *buffer, DWORD pos, int hti, bool bDumpExtraData ) const;

	bool DumpGenericUTF16TextChunk(int hti, DWORD nSize, FOURCC fcc, const char* sName);
	bool DumpGenericMBCSTextChunk(int hti, DWORD nSize, FOURCC fcc, const char* sName);

protected:
	std::string m_sIFilename;
	QWORD m_nSizePayload = 0;
	QWORD m_nJunkSize = 0;
	QWORD m_nChecksum = 0;
	std::string m_sSummary;
};

template<> inline DWORD CParser::X<GUID>(GUID t, int& hti, const std::string& sPrefix, const CParser::DDEF::DESC* ddef, DWORD nField, VALUE_STACK& nvValues, DWORD nLoopCount, DWORD nMaxCount) const;
template<> inline DWORD CParser::X<BYTE>(BYTE t, int& hti, const std::string& sPrefix, const CParser::DDEF::DESC* ddef, DWORD nField, VALUE_STACK& nvValues, DWORD nLoopCount, DWORD nMaxCount) const;
