#include "Parser.h"
#include "RIFFParser.h"
#include "MPGParser.h"
#include "AVIParser.h"
#include "MOVParser.h"
#include "CodecNames.h"
#include "time.h"
#include <filesystem>

CParser::CParser( CIOService& ioservice ) : CIOServiceHelper( ioservice )
{ 
//	m_sIFilename = m_sIFilename;
//	m_sOFilename = m_sOFilename;
	if ( Settings.nVerbosity >= 5 ) 
		Settings.nDumpJunkCount = (DWORD)-1; 
	else if ( Settings.nVerbosity >= 4 ) 
		Settings.nDumpJunkCount = 640 / 3;
}

void CParser::Parse(const std::string& sIFilename )
{
	m_sIFilename = sIFilename;
	int hti = OSNodeFileNew(0, sIFilename);
	if (ReadOpen(m_sIFilename)) {
		OSStatsSet(CIOService::EPARSERSTATE::PS_PARSING);
		OSStatsInit(GetReadFileSize());
		const std::string sDate = GetReadFileDate();
		hti = OSNodeCreate(hti, "Reading '" + FilenameGetNameExt(m_sIFilename) + "' (" + ToString(GetReadFileSize()) + (sDate.empty() ? "" : ", " + sDate) + ")");
		ReadFile(hti);
		ReadClose();
	}
	OSNodeFileEnd(hti, m_sSummary);
}


// quoted for the shell if necessary (cmd/PowerShell, sh)
static std::string QuoteArgument(const std::string& s)
{
	const bool bPlain = std::all_of(s.begin(), s.end(), [](char c) { return (c & 0x80) || isalnum((unsigned char)c) || strchr("_-./:\\+", c) != nullptr; });
#if defined(_WIN32) || defined(_WIN64)
	return bPlain ? s : "\"" + s + "\"";
#else
	if (bPlain && s.find('\\') == std::string::npos)
		return s;
	std::string t = "'";
	for (const char c : s)
		t += c == '\'' ? std::string("'\\''") : std::string(1, c);
	return t + "'";
#endif
}

void CParser::HintRewrite(int hti, const std::string& sText, const std::string& sOptions) const
{
	// a name that does not exist yet: -o would overwrite the file
	const size_t nName = m_sIFilename.find_last_of("/\\:");
	size_t nExt = m_sIFilename.find_last_of('.');
	if (nExt == std::string::npos || (nName != std::string::npos && nExt < nName))
		nExt = m_sIFilename.size();
	std::string sOut;
	for (int i = 1; i < 100; ++i) {
		sOut = m_sIFilename.substr(0, nExt) + "-repaired" + (i > 1 ? ToString(i) : std::string()) + m_sIFilename.substr(nExt);
		std::error_code ec;
		if (!std::filesystem::exists(std::filesystem::path(Utf8ToWide(sOut)), ec))
			break;
	}
#if defined(_WIN32) || defined(_WIN64)
	const std::string sProgram = "AVIMasterCL ";
#else
	const std::string sProgram = "avimaster ";
#endif
	hti = OSNodeCreateValue(hti, sText);
	OSNodeCreateValue(hti, sProgram + (sOptions.empty() ? "" : sOptions + " ") + QuoteArgument(m_sIFilename) + " -o " + QuoteArgument(sOut));
}

bool CParser::PeekBytes(QWORD nPos, BYTE* p, DWORD n) const
{
	const QWORD nFileSize = GetReadFileSize();
	if (nPos > nFileSize || n > nFileSize - nPos)
		return false;
	if (n == 0)
		return true;
	const QWORD nCur = GetReadPos();
	if (!ReadSeek((long long)(nPos - nCur), false))
		return false;
	const bool b = ReadBytes(p, n, 0, false);
	if (!ReadSeek((long long)(nCur - GetReadPos()), false))
		return false;
	return b;
}

bool CParser::DumpGenericUTF16TextChunk(int hti, DWORD nSize, FOURCC fcc, const char* sName)
{
	/*static const*/ DDEF ddef = {
		1, "RIFF File Chunk", "'file'", 2, 0,
		DDEF::DESC::DT_UTF16STRING_LENGTHINBYTES, 0, 3, "Text", nullptr, nullptr,
	};
	const std::string sGUID = FCCToString(fcc); // must outlive Dump()
	ddef.sGUID = sGUID.c_str();
	ddef.sName = sName;
	return (Dump(hti, 8, nSize + 8, &ddef) == nSize);
}
bool CParser::DumpGenericMBCSTextChunk(int hti, DWORD nSize, FOURCC fcc, const char* sName)
{
	/*static const*/ DDEF ddef = {
		1, "", "", 2, 0,
		DDEF::DESC::DT_MBCSSTRING, 0, 3, "Text", nullptr, nullptr,
	};
	const std::string sGUID = FCCToString(fcc); // must outlive Dump()
	ddef.sGUID = sGUID.c_str();
	ddef.sName = sName;
	return (Dump(hti, 8, nSize + 8, &ddef) == nSize);
}

template<typename T> std::string& CParser::Values( bool bInfix, int hti, T t, std::string& s, const CParser::DDEFV* ddefv ) const
{
	if ( !ddefv )
		return s;
	if ( ddefv->eType == DDEFV::VDT_VIDEOFOURCC || ddefv->eType == DDEFV::VDT_WAVEFORMATTAG ) {
		if ( bInfix ) {
			const bool bVideo = (ddefv->eType == DDEFV::VDT_VIDEOFOURCC);
			const char* sName = bVideo ? codec::BitmapCompressionName( (DWORD)t ) : codec::WaveFormatTagName( (DWORD)t );
			s += sName ? " (" + std::string( sName ) + ")" : std::string( bVideo ? " (unknown FourCC)" : " (unknown)" );
		}
		return s;
	}
	if ( ddefv->eType == DDEFV::VDT_LANGUAGE ) {
		if ( bInfix )
			s += " (" + codec::QuickTimeLanguageName( (WORD)t ) + ")";
		return s;
	}
	if ( ddefv->eType == DDEFV::VDT_INFIX ) {
		if ( !bInfix )
			return s;
		bool b = false;
		for ( WORD i = 0; i < ddefv->nFieldCount; ++i ) {
			ASSERT( ddefv->desc[i].eValue == DDEFV::DESC::VDTV_VALUE );
			if ( t == (T)ddefv->desc[i].nValue ) {
				s += " (" + ToString( ddefv->desc[i].sDescription ) + ")";
				b = true;
				break;
			}
		}
		if ( !b )
			s += " (unknown)";
	} else { // Postfix
		if ( bInfix )
			return s;
		for ( WORD i = 0; i < ddefv->nFieldCount; ++i ) {
			if ( ddefv->desc[i].eValue == DDEFV::DESC::VDTV_BITFIELD ) {
				OSNodeCreateValue( hti, ToString( ddefv->desc[i].sDescription ), ((t & ddefv->desc[i].nValue) != 0) );
			} else if ( ddefv->desc[i].eValue == DDEFV::DESC::VDTV_BITVALUE ) {
				OSNodeCreateValue( hti, ToString( ddefv->desc[i].sDescription ) + ": " + ToString( (t & (T)ddefv->desc[i].nValue) ) );
			} else
				ASSERT( false );

		}
	}
	return s;
}
template<typename T> std::string& CParser::ValuesString( T t, std::string& s, const CParser::DDEFV* ddefv )
{
	if ( !ddefv )
		return s;
	if ( ddefv->eType == DDEFV::VDT_INFIX ) {
		bool b = false;
		for ( WORD i = 0; i < ddefv->nFieldCount; ++i ) {
			ASSERT( ddefv->desc[i].eValue == DDEFV::DESC::VDTV_VALUE );
			if ( t == ToString( ddefv->desc[i].sValue ) ) {
				s += " (" + ToString( ddefv->desc[i].sDescription ) + ")";
				b = true;
				break;
			}
		}
		if ( !b ) // TODO Hier eine EP_WARNING erzeugen?
			s += " (unknown)";
	} else
		ASSERT( false );
	return s;
}


void CParser::SetStackValue( VALUE_STACK& vs, DWORD nField, const value& v )
{
	if ( nField < vs.size() ) {
		vs[nField] = v;
		return;
	}
	while ( vs.size() < nField )
		vs.push_back( value( (DWORD)0 ) );
	vs.push_back( v );
}

template<typename T> inline DWORD CParser::X( T t, int& hti, const std::string& sPrefix, const CParser::DDEF::DESC* desc, DWORD nField, VALUE_STACK& nvValueStack, DWORD nLoopCount, DWORD nMaxCount ) const
{
	if ( IsNetworkByteorder() )
		t = FlipBytes<T>( &t );
	if ( desc->pStoreValue )
		*static_cast<T*>( desc->pStoreValue ) = t;
	if ( desc->nVerbosity <= Settings.nVerbosity && nLoopCount <= nMaxCount ) {
		std::string s;
		if ( desc->nLen & DDEF::DESC::DTL_HEX )
			s = sPrefix + ToString( desc->sDescription ) + ": " + HexNumber( t );
		else
			s = sPrefix + ToString( desc->sDescription ) + ": " + ToString( t );
		Values( true, hti, t, s, desc->ddefv );
		hti = OSNodeCreateValue( hti, s );
		Values( false, hti, t, s, desc->ddefv );
	}
	SetStackValue( nvValueStack, nField, (DWORD)(t & (DWORD)-1) );
	return sizeof( t );
}
template<> inline DWORD CParser::X<BYTE>( BYTE t, int& hti, const std::string& sPrefix, const CParser::DDEF::DESC* desc, DWORD nField, VALUE_STACK& nvValueStack, DWORD nLoopCount, DWORD nMaxCount ) const
{
	if ( desc->pStoreValue )
		*static_cast<BYTE*>( desc->pStoreValue ) = t;
	if ( desc->nVerbosity <= Settings.nVerbosity && nLoopCount <= nMaxCount ) {
		std::string s;
		if ( desc->nLen == DDEF::DESC::DTL_HEX )
			s = sPrefix + ToString( desc->sDescription ) + ": " + HexNumber( t );
		else
			s = sPrefix + ToString( desc->sDescription ) + ": " + ToString( t );
		Values( true, hti, t, s, desc->ddefv );
		hti = OSNodeCreateValue( hti, s );
		Values( false, hti, t, s, desc->ddefv );
	}
	SetStackValue( nvValueStack, nField, (DWORD)(t & (DWORD)-1) );
	return sizeof( t );
}
template<> inline DWORD CParser::X<GUID>( GUID t, int& hti, const std::string& sPrefix, const CParser::DDEF::DESC* desc, DWORD nField, VALUE_STACK& nvValueStack, DWORD nLoopCount, DWORD nMaxCount ) const
{
	if ( desc->pStoreValue )
		*static_cast<GUID*>( desc->pStoreValue ) = t;
	if ( desc->nVerbosity <= Settings.nVerbosity && nLoopCount <= nMaxCount ) {
		std::string s = sPrefix + ToString( desc->sDescription ) + ": " + ToString( t );
		ValuesString( ToString( t ), s, desc->ddefv );
		hti = OSNodeCreateValue( hti, s );
	}
	SetStackValue( nvValueStack, nField, 0 );
	return sizeof( t );
}

DWORD CParser::Dump( int hti, DWORD nFilePosOffset, DWORD nSize, DWORD nChunkSize, const DDEF* ddef, DWORD nMaxCount ) const
{
	if ( nSize < nFilePosOffset ) { // sizes come from the file: nothing left to read
		OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Size " + ToString( nSize ) + " smaller than the Header " + ToString( nFilePosOffset ) + "!" );
		return 0;
	}
	if ( nChunkSize < nSize )
		nChunkSize = nSize;
	DWORD nRead = nSize - nFilePosOffset;
	const QWORD nLeft = (GetReadPos() < GetReadFileSize() ? GetReadFileSize() - GetReadPos() : 0);
	if ( nRead > nLeft ) { // never allocate more than the file can deliver, the structure is dumped as far as present
		OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Structure exceeds the File by " + ToString( nRead - nLeft ) + " Bytes, File may be truncated!" );
		nRead = (DWORD)nLeft;
		if ( nRead == 0 )
			return 0;
	}
	std::vector<BYTE> v( (size_t)nRead + 1 );
	if ( !ReadBytes( v.data(), nRead, hti ) )
		return 0;
	const DWORD n = Dump( hti, nFilePosOffset + nRead, v.data(), nRead, std::max( Aligned( nChunkSize ), nFilePosOffset + nRead ), ddef, nMaxCount );
	if ( Aligned( nSize ) > nSize && GetReadPos() < GetReadFileSize() ) // the padding byte is not part of the data
		ReadSeekFwdDump( 1 );
	return n;
}

DWORD CParser::Dump( int hti, DWORD nFilePosOffset, const void* p, DWORD nSize, DWORD nChunkSize, const DDEF* ddef, DWORD nMaxCount ) const
{
	// nFilePosOffset (bytes already read incl. p) and nChunkSize are only used for the display of position and size
	DWORD nField = 0;
	DWORD nPos = 0;
	DWORD nDispPos = 0;
	VALUE_STACK nvValueStack;
	LOOP_STACK nvLoopStack;
	DWORD nLoopField = (DWORD)-1; DWORD nLoopCount = 0; DWORD nLoopSize = 0; bool bNodeLoop = false;
	const void* const base = p;
	if ( ddef->sName && ddef->sGUID )
		hti = OSNodeCreate( hti, GetReadPos() - nFilePosOffset, ToString( ddef->sName ), ToString( ddef->sGUID ), nChunkSize );
	int htiorg = hti, hticur = hti;

	if ( ddef->nMinSize > 0 && nSize < ddef->nMinSize ) 
		OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Unknown Token Size<!" );
	if ( ddef->nMaxSize > 0 && nSize > ddef->nMaxSize ) 
		OSNodeCreateAlert( hti, CIOService::EPRIORITY::EP_ERROR, "Unknown Token Size>!" );

	DWORD nRepeat = 0;
	while ( nPos < nSize ) {
		DWORD nFieldSize = 0, len = 0;
		int htitmp;
		std::string s, sPrefix = ToString( nDispPos % 100 ) + " "; // TODO hier fehlt noch der Offset in der Datenstruktur...
		if ( sPrefix.length() == 2 )
			sPrefix = "0" + sPrefix;
		if ( nRepeat == 0 && ddef->desc[nField].nLen < 0 && (ddef->desc[nField].eType == DDEF::DESC::DT_WORD || ddef->desc[nField].eType == DDEF::DESC::DT_DWORD || ddef->desc[nField].eType == DDEF::DESC::DT_QWORD) )
			nRepeat = nvValueStack[nField + ddef->desc[nField].nLen].dw;

		DWORD nFixedSize = 0; // fixed-size fields must fit into the remaining buffer
		switch (ddef->desc[nField].eType) {
		case DDEF::DESC::DT_BYTE: case DDEF::DESC::DT_SBYTE: nFixedSize = 1; break;
		case DDEF::DESC::DT_SHORT: case DDEF::DESC::DT_WORD: case DDEF::DESC::DT_APPLEFIXEDFLOAT16: nFixedSize = 2; break;
		case DDEF::DESC::DT_TRIPLE: nFixedSize = 3; break;
		case DDEF::DESC::DT_LONG: case DDEF::DESC::DT_DWORD: case DDEF::DESC::DT_FCC: case DDEF::DESC::DT_APPLEFIXEDFLOAT32: case DDEF::DESC::DT_APPLEDATE1904: nFixedSize = 4; break;
		case DDEF::DESC::DT_QWORD: case DDEF::DESC::DT_FILETIME1601: case DDEF::DESC::DT_DURATION100NS: case DDEF::DESC::DT_APPLEDATE1904_64: nFixedSize = 8; break;
		case DDEF::DESC::DT_EXTENDED: nFixedSize = 10; break;
		case DDEF::DESC::DT_GUID: nFixedSize = 16; break;
		default: break;
		}
		if ( nFixedSize > nSize - nPos ) {
			OSNodeCreateAlert( htiorg, CIOService::EPRIORITY::EP_ERROR, "Offset " + ToString( nDispPos % 100 ) + ", Missing Data " + ToString( nFixedSize - (nSize - nPos) ) );
			break; // end parsing, remaining bytes are dumped as additional data
		}

		switch (ddef->desc[nField].eType) {
		case DDEF::DESC::DT_END:
			ASSERT(ddef->desc[nField].nLen == 0);
			ASSERT(nLoopField == (DWORD)-1);
			ASSERT(ddef->desc[nField].pStoreValue == nullptr);
			return nPos;
			break;
		case DDEF::DESC::DT_BYTE:
			ASSERT(ddef->desc[nField].nLen == 0 || ddef->desc[nField].nLen == DDEF::DESC::DTL_HEX);
			hti = hticur;
			nFieldSize = X(*static_cast<const BYTE*>(p), hti, sPrefix, &ddef->desc[nField], nField, nvValueStack, nLoopCount, nMaxCount);
			break;
		case DDEF::DESC::DT_SBYTE: { // signed
			ASSERT(ddef->desc[nField].nLen == 0);
			ASSERT(ddef->desc[nField].pStoreValue == nullptr);
			const int t = static_cast<int>(*static_cast<const signed char*>(p));
			if (ddef->desc[nField].nVerbosity <= Settings.nVerbosity && nLoopCount <= nMaxCount)
				OSNodeCreateValue(hticur, sPrefix + ToString(ddef->desc[nField].sDescription) + ": " + ToString(t));
			SetStackValue( nvValueStack, nField, (DWORD)t );
			nFieldSize = 1;
			break; }
		case DDEF::DESC::DT_SHORT:
			ASSERT(ddef->desc[nField].nLen <= 0);
			htitmp = hticur;
			nFieldSize = X(*static_cast<const SHORT*>(p), htitmp, sPrefix, &ddef->desc[nField], nField, nvValueStack, nLoopCount, nMaxCount);
			break;
		case DDEF::DESC::DT_WORD:
			ASSERT(ddef->desc[nField].nLen <= 0 || ddef->desc[nField].nLen & DDEF::DESC::DTL_HEX);
			htitmp = hticur;
			nFieldSize = X(*static_cast<const WORD*>(p), htitmp, sPrefix, &ddef->desc[nField], nField, nvValueStack, nLoopCount, nMaxCount);
			break;
		case DDEF::DESC::DT_TRIPLE: {
			ASSERT(ddef->desc[nField].nLen <= 0 || ddef->desc[nField].nLen & DDEF::DESC::DTL_HEX);
			ASSERT(ddef->desc[nField].pStoreValue == nullptr);
			htitmp = hticur;
			const BYTE* b = static_cast<const BYTE*>(p);
			DWORD t = (b[0] + 256 * b[1] + 256 * 256 * b[2]) * 256;
			nFieldSize = X(t, htitmp, sPrefix, &ddef->desc[nField], nField, nvValueStack, nLoopCount, nMaxCount) - 1;
			break; }
		case DDEF::DESC::DT_LONG:
			ASSERT(ddef->desc[nField].nLen <= 0);
			htitmp = hticur;
			nFieldSize = X(*static_cast<const LONG*>(p), htitmp, sPrefix, &ddef->desc[nField], nField, nvValueStack, nLoopCount, nMaxCount);
			break;
		case DDEF::DESC::DT_DWORD:
			ASSERT(ddef->desc[nField].nLen <= 0 || ddef->desc[nField].nLen & DDEF::DESC::DTL_HEX);
			htitmp = hticur;
			nFieldSize = X(*static_cast<const DWORD*>(p), htitmp, sPrefix, &ddef->desc[nField], nField, nvValueStack, nLoopCount, nMaxCount);
			break;
		case DDEF::DESC::DT_QWORD:
			ASSERT(ddef->desc[nField].nLen <= 0 || ddef->desc[nField].nLen & DDEF::DESC::DTL_HEX);
			htitmp = hticur;
			nFieldSize = X(*static_cast<const QWORD*>(p), htitmp, sPrefix, &ddef->desc[nField], nField, nvValueStack, nLoopCount, nMaxCount);
			break;
		case DDEF::DESC::DT_GUID:
			ASSERT(ddef->desc[nField].nLen == 0);
			htitmp = hticur;
			nFieldSize = X(*static_cast<const GUID*>(p), htitmp, sPrefix, &ddef->desc[nField], nField, nvValueStack, nLoopCount, nMaxCount);
			break;
		case DDEF::DESC::DT_APPLEFIXEDFLOAT16: {
			ASSERT(ddef->desc[nField].nLen <= 0);
			ASSERT(ddef->desc[nField].pStoreValue == nullptr);
			WORD t2 = FlipBytes<WORD>(static_cast<const WORD*>(p));
			double d = (double)t2 / 256.0;
			if (ddef->desc[nField].nVerbosity <= Settings.nVerbosity && nLoopCount < nMaxCount) {
				OSNodeCreateValue(hticur, sPrefix + ToString(ddef->desc[nField].sDescription) + ": " + ToString(d));
			}
			SetStackValue( nvValueStack, nField, 0 );
			nFieldSize = sizeof(WORD);
			break; }
		case DDEF::DESC::DT_APPLEFIXEDFLOAT32: {
			ASSERT(ddef->desc[nField].nLen <= 0);
			ASSERT(ddef->desc[nField].pStoreValue == nullptr);
			DWORD t2 = FlipBytes<DWORD>(static_cast<const DWORD*>(p));
			double d = (double)t2 / 65536.0;
			if (ddef->desc[nField].nVerbosity <= Settings.nVerbosity && nLoopCount < nMaxCount) {
				OSNodeCreateValue(hticur, sPrefix + ToString(ddef->desc[nField].sDescription) + ": " + ToString(d));
			}
			SetStackValue( nvValueStack, nField, 0 );
			nFieldSize = sizeof(DWORD);
			break; }
		case DDEF::DESC::DT_EXTENDED: {
			ASSERT(ddef->desc[nField].nLen <= 0);
			ASSERT(ddef->desc[nField].pStoreValue == nullptr);
			unsigned long l = ConvertExtended((const BYTE*)p);
			if (ddef->desc[nField].nVerbosity <= Settings.nVerbosity && nLoopCount < nMaxCount) {
				OSNodeCreateValue(hticur, sPrefix + ToString(ddef->desc[nField].sDescription) + ": " + ToString(l));
			}
			SetStackValue( nvValueStack, nField, 0 );
			nFieldSize = 10;
			break; }
		case DDEF::DESC::DT_CALLBACK:
			if (ddef->desc[nField].nLen < 0)
				len = nvValueStack[nField + ddef->desc[nField].nLen].dw;
			else if (ddef->desc[nField].nLen == 0)
				len = (DWORD)-1; // is calculated by Callback function
			else
				len = (DWORD)ddef->desc[nField].nLen;
			if (len != (DWORD)-1 && len > nSize - nPos) {
				OSNodeCreateAlert(hticur, CIOService::EPRIORITY::EP_ERROR, "Offset " + ToString(nDispPos % 100) + ", Length " + ToString(len) + " exceeds remaining Data " + ToString(nSize - nPos));
				len = nSize - nPos;
			}
			if (ddef->desc[nField].nVerbosity <= Settings.nVerbosity && nLoopCount < nMaxCount) {
				htitmp = OSNodeCreateValue(hticur, sPrefix + ToString(ddef->desc[nField].sDescription) + ": ");
				if (len == (DWORD)-1)
					len = ParserCallback(ddef->sGUID, nSize - nPos, (const BYTE*)base, static_cast<DWORD>(static_cast<const BYTE*>(p) - static_cast<const BYTE*>(base)), htitmp, nvValueStack, nField);
				else
					ParserCallback(ddef->sGUID, len, (const BYTE*)base, static_cast<DWORD>(static_cast<const BYTE*>(p) - static_cast<const BYTE*>(base)), htitmp, nvValueStack, nField);
			}
			if (len == (DWORD)-1) // callback skipped (verbosity/max count): length unknown, consume the rest
				len = nSize - nPos;
			else if (len > nSize - nPos) { // length returned by callback
				OSNodeCreateAlert(hticur, CIOService::EPRIORITY::EP_ERROR, "Offset " + ToString(nDispPos % 100) + ", Length " + ToString(len) + " exceeds remaining Data " + ToString(nSize - nPos));
				len = nSize - nPos;
			}
			SetStackValue( nvValueStack, nField, 0 );
			nFieldSize = len;
			break;
		case DDEF::DESC::DT_FCC: {
			ASSERT(ddef->desc[nField].nLen == 0 || ddef->desc[nField].nLen & DDEF::DESC::DTL_HEX);
			const DWORD t = *static_cast<const DWORD*>(p);
			if (ddef->desc[nField].pStoreValue)
				*static_cast<FOURCC*>(ddef->desc[nField].pStoreValue) = t;
			if (ddef->desc[nField].nVerbosity <= Settings.nVerbosity && nLoopCount < nMaxCount) {
				if (ddef->desc[nField].nLen == DDEF::DESC::DTL_HEX)
					s = sPrefix + ToString(ddef->desc[nField].sDescription) + ": " + HexNumber(t) + " " + FCCToString(t);
				else
					s = sPrefix + ToString(ddef->desc[nField].sDescription) + ": " + FCCToString(t);
				Values(true, hti, t, s, ddef->desc[nField].ddefv);
				htitmp = OSNodeCreateValue(hticur, s);
				Values(false, htitmp, t, s, ddef->desc[nField].ddefv);
			}
			SetStackValue( nvValueStack, nField, 0 );
			nFieldSize = sizeof(DWORD);
			break; }
		case DDEF::DESC::DT_FILETIME1601:
			ASSERT(ddef->desc[nField].nLen == 0);
			ASSERT(ddef->desc[nField].pStoreValue == nullptr);
			{
#if defined(_WIN32) || defined(_WIN64)
				win::SYSTEMTIME stUTC;
				win::FileTimeToSystemTime(static_cast<const win::FILETIME*>(p), &stUTC);
				std::stringstream ss; ss.fill('0'); ss.flags(std::ios::right);
				if (stUTC.wYear > 1601)
					ss << stUTC.wYear << "-" << std::setw(2) << stUTC.wMonth << "-" << std::setw(2) << stUTC.wDay << " ";
				ss << std::setw(2) << stUTC.wHour << ":" << std::setw(2) << stUTC.wMinute << ":" << std::setw(2) << stUTC.wSecond;
				s = " (" + ss.str() + ")";
#else
				time_t epochtime = WindowsTickToUnixSeconds(*reinterpret_cast<const long long*>(p));
				struct tm* tm = gmtime(&epochtime);
				std::stringstream ss; ss.fill('0'); ss.flags(std::ios::right);
				ss << 1900 + tm->tm_year << "-" << std::setw(2) << 1 + tm->tm_mon << "-" << std::setw(2) << tm->tm_mday << " ";
				ss << std::setw(2) << tm->tm_hour << ":" << std::setw(2) << tm->tm_min << ":" << std::setw(2) << tm->tm_sec;
				s = " (" + ss.str() + ")";
#endif
			}
			if ( ddef->desc[nField].nVerbosity <= Settings.nVerbosity && nLoopCount < nMaxCount ) 
				OSNodeCreateValue( hticur, sPrefix + ToString( ddef->desc[nField].sDescription ) + ": " + ToString( *static_cast<const QWORD*>( p ) ) + " " + s );
			SetStackValue( nvValueStack, nField, 0 );
			nFieldSize = sizeof( QWORD );
			break;
		case DDEF::DESC::DT_DURATION100NS:
			ASSERT( ddef->desc[nField].nLen == 0 );
			ASSERT( ddef->desc[nField].pStoreValue == nullptr );
			{
				// a duration, not a date: hours are not wrapped at 24, milliseconds have 3 digits
				QWORD n100ns;
				memcpy( &n100ns, p, sizeof( n100ns ) );
				const QWORD nMs = n100ns / 10000;
				std::stringstream ss; ss.fill('0'); ss.flags(std::ios::right);
				ss << std::setw(2) << nMs / 3600000 << ":" << std::setw(2) << (nMs / 60000) % 60 << ":" << std::setw(2) << (nMs / 1000) % 60 << "." << std::setw(3) << nMs % 1000;
				s = " (" + ss.str() + ")";
			}
			if ( ddef->desc[nField].nVerbosity <= Settings.nVerbosity && nLoopCount < nMaxCount ) 
				OSNodeCreateValue( hticur, sPrefix + ToString( ddef->desc[nField].sDescription ) + ": " + ToString( *static_cast<const QWORD*>( p ) ) + " " + s );
			SetStackValue( nvValueStack, nField, 0 );
			nFieldSize = sizeof( QWORD );
			break;
		case DDEF::DESC::DT_APPLEDATE1904: {
			ASSERT( ddef->desc[nField].nLen == 0 );
			ASSERT( ddef->desc[nField].pStoreValue == nullptr );
			const DWORD nTime = FlipBytes<DWORD>( (const DWORD*)p ); // seconds since 1904-01-01 00:00:00 UTC
			if ( nTime == 0 )
				s = " (not set)";
			else
				s = " (" + FormatUTCDateTime( (long long)(nTime & 0x7fffffffffffffffULL) - 2082844800LL ) + " UTC)";
			if ( ddef->desc[nField].nVerbosity <= Settings.nVerbosity && nLoopCount < nMaxCount ) 
				OSNodeCreateValue( hticur, sPrefix + ToString( ddef->desc[nField].sDescription ) + ": " + ToString( nTime ) + s );
			SetStackValue( nvValueStack, nField, 0 );
			nFieldSize = sizeof( DWORD );
			break; }
		case DDEF::DESC::DT_APPLEDATE1904_64: {
			ASSERT( ddef->desc[nField].nLen == 0 );
			ASSERT( ddef->desc[nField].pStoreValue == nullptr );
			const QWORD nTime = FlipBytes<QWORD>( (const QWORD*)p ); // seconds since 1904-01-01 00:00:00 UTC
			if ( nTime == 0 )
				s = " (not set)";
			else
				s = " (" + FormatUTCDateTime( (long long)(nTime & 0x7fffffffffffffffULL) - 2082844800LL ) + " UTC)";
			if ( ddef->desc[nField].nVerbosity <= Settings.nVerbosity && nLoopCount < nMaxCount ) 
				OSNodeCreateValue( hticur, sPrefix + ToString( ddef->desc[nField].sDescription ) + ": " + ToString( nTime ) + s );
			SetStackValue( nvValueStack, nField, 0 );
			nFieldSize = sizeof( QWORD );
			break; }
		case DDEF::DESC::DT_MBCSSTRING: {
			ASSERT( ddef->desc[nField].nLen != DDEF::DESC::DTL_HEX );
			ASSERT( ddef->desc[nField].pStoreValue == nullptr );
			
			short n = ddef->desc[nField].nLen;
			if ( n < 0 ) 
				len = nvValueStack[nField + n].dw;
			else if ( n == 0 ) 
				len = nSize - nPos;
			else 
				len = (DWORD)n;
			if (len > nSize - nPos) {
				OSNodeCreateAlert(hticur, CIOService::EPRIORITY::EP_ERROR, "Offset " + ToString(nDispPos % 100) + ", Length " + ToString(len) + " exceeds remaining Data " + ToString(nSize - nPos));
				len = nSize - nPos;
			}

			std::string str = ToStringFromMBCS(static_cast<const char08*>(p), len);

			if ( ddef->desc[nField].nVerbosity <= Settings.nVerbosity && nLoopCount < nMaxCount ) 
				OSNodeCreateValue( hticur, sPrefix + ToString( ddef->desc[nField].sDescription ) + ": \"" + str + "\"" );
			SetStackValue( nvValueStack, nField, str );
//				nvValueStack.push_back( value( ToString( reinterpret_cast<const char*>( p ) ) ) );
			nFieldSize = len;
			break; }
		case DDEF::DESC::DT_UTF8STRING_LENGTHINBYTES: {
			ASSERT(ddef->desc[nField].nLen != DDEF::DESC::DTL_HEX);
			ASSERT(ddef->desc[nField].pStoreValue == nullptr);

			//std::wbuffer_convert<std::codecvt_utf16<char16_t>> utf16_conv;
			//std::wstring str = utf16_conv(reinterpret_cast<const char16_t*>(p));

			short n = ddef->desc[nField].nLen;
			if (n < 0)
				len = nvValueStack[nField + n].dw;
			else if (n == 0)
				len = nSize - nPos;
			else
				len = (DWORD)n;
			if (len > nSize - nPos) {
				OSNodeCreateAlert(hticur, CIOService::EPRIORITY::EP_ERROR, "Offset " + ToString(nDispPos % 100) + ", Length " + ToString(len) + " exceeds remaining Data " + ToString(nSize - nPos));
				len = nSize - nPos;
			}

			std::string str = ToStringFromUTF8(static_cast<const char08*>(p), len);

			if (ddef->desc[nField].nVerbosity <= Settings.nVerbosity && nLoopCount < nMaxCount)
				OSNodeCreateValue(hticur, sPrefix + ToString(ddef->desc[nField].sDescription) + ": \"" + str + "\"");
			SetStackValue( nvValueStack, nField, str );
			//				nvValueStack.push_back( value( ToString( reinterpret_cast<const char08_t*>( p ) ) ) );
			nFieldSize = len;
			break; }
		case DDEF::DESC::DT_UTF16STRING_LENGTHINBYTES: {
			ASSERT( ddef->desc[nField].nLen != DDEF::DESC::DTL_HEX );
			ASSERT( ddef->desc[nField].pStoreValue == nullptr );

			//std::wbuffer_convert<std::codecvt_utf16<char16_t>> utf16_conv;
			//std::wstring str = utf16_conv(reinterpret_cast<const char16_t*>(p));

			short n = ddef->desc[nField].nLen;
			if (n < 0)
				len = nvValueStack[nField + n].dw;
			else if (n == 0)
				len = nSize - nPos;
			else
				len = (DWORD)n;
			if (len > nSize - nPos) {
				OSNodeCreateAlert(hticur, CIOService::EPRIORITY::EP_ERROR, "Offset " + ToString(nDispPos % 100) + ", Length " + ToString(len) + " exceeds remaining Data " + ToString(nSize - nPos));
				len = nSize - nPos;
			}
			if (len % 2 != 0) {
				OSNodeCreateAlert(hticur, CIOService::EPRIORITY::EP_WARNING, "Offset " + ToString(nDispPos % 100) + ", UTF-16 Length " + ToString(len) + " is odd, last Byte ignored");
				// the odd byte is consumed as part of the field, nFieldSize below covers len
			}
			const DWORD nBytesUTF16 = len;
			len /= sizeof(char16_t);

			std::string str = ToStringFromUTF16(static_cast<const char16*>(p), len);

			if ( ddef->desc[nField].nVerbosity <= Settings.nVerbosity && nLoopCount < nMaxCount )
				OSNodeCreateValue( hticur, sPrefix + ToString( ddef->desc[nField].sDescription ) + ": \"" + str + "\"" );
			SetStackValue( nvValueStack, nField, str );
//				nvValueStack.push_back( value( ToString( reinterpret_cast<const char16_t*>( p ) ) ) );
			nFieldSize = nBytesUTF16;
			break; }
		case DDEF::DESC::DT_UTF16STRING_LENGTHINWORDS: {	
			ASSERT(ddef->desc[nField].nLen != DDEF::DESC::DTL_HEX);
			ASSERT(ddef->desc[nField].pStoreValue == nullptr);

			short n = ddef->desc[nField].nLen;
			if (n < 0)
				len = nvValueStack[nField + n].dw;
			else if (n == 0)
				len = (nSize - nPos) / sizeof(char16_t);
			else
				len = (DWORD)n;
			if (len > (nSize - nPos) / sizeof(char16_t)) {
				OSNodeCreateAlert(hticur, CIOService::EPRIORITY::EP_ERROR, "Offset " + ToString(nDispPos % 100) + ", Length " + ToString(len) + " Words exceeds remaining Data " + ToString(nSize - nPos));
				len = (nSize - nPos) / sizeof(char16_t);
			}

			std::string str = ToStringFromUTF16(static_cast<const char16*>(p), len);

			if (ddef->desc[nField].nVerbosity <= Settings.nVerbosity && nLoopCount < nMaxCount)
				OSNodeCreateValue(hticur, sPrefix + ToString(ddef->desc[nField].sDescription) + ": \"" + str + "\"");
			SetStackValue( nvValueStack, nField, str );
			//				nvValueStack.push_back( value( ToString( reinterpret_cast<const char16_t*>( p ) ) ) );
			nFieldSize = len * 2;
			break; }
		case DDEF::DESC::DT_LOOPEND:
le:			ASSERT( ddef->desc[nField].nLen == 0 );
			ASSERT( ddef->desc[nField].pStoreValue == nullptr );
			nFieldSize = 0;
			SetStackValue( nvValueStack, nField, 0 );
			if ( nLoopField == (DWORD)-1 ) // no loop open (ended early), nothing to do
				break;
			if (  nLoopCount >= nvValueStack[nLoopField].dw ) {
				if ( nvLoopStack.size() > 0 ) {
					LOOP_STACK_ENTRY v = nvLoopStack.back();
					nvLoopStack.pop_back();
					nLoopField = v.nField;
					nLoopCount = v.nCount;
					nLoopSize += v.nSize;
					bNodeLoop = v.bNodeLoop;
					htiorg = v.hti;
					hticur = v.hticur;
				} else {
					nLoopField = (DWORD)-1;
					hticur = htiorg; // fields after a top-level loop belong to the object, not to its last item
				}
				// nField stays on this LOOPEND, the next field follows (was: stack size - 1, wrong from the 2nd outer item on)
				if ( bNodeLoop && nLoopCount <= nMaxCount && nLoopField != (DWORD)-1 && ddef->desc[nLoopField].nVerbosity <= Settings.nVerbosity )
					OSNodeAppendSize( htiorg, nLoopSize );
				break; // end switch...
			} else {
				if ( bNodeLoop && nLoopCount <= nMaxCount && ddef->desc[nLoopField].nVerbosity <= Settings.nVerbosity )
					OSNodeAppendSize( htiorg, nLoopSize );
				nField = nLoopField;
			}
			[[fallthrough]];
		case DDEF::DESC::DT_NODELOOP:
		case DDEF::DESC::DT_LOOP:
			ASSERT( nLoopField == (DWORD)-1 || nLoopField <= nField );
			ASSERT( ddef->desc[nField].nLen != DDEF::DESC::DTL_HEX );
			ASSERT( ddef->desc[nField].pStoreValue == nullptr );
			if ( nField > nLoopField ) { // verschachtelte LOOP
				LOOP_STACK_ENTRY v;
				v.hti = htiorg;
				v.hticur = hticur;
				v.nField = nLoopField;
				v.nCount = nLoopCount;
				v.nSize = nLoopSize;
				v.bNodeLoop = bNodeLoop;
				nvLoopStack.push_back( v );
				nLoopField = (DWORD)-1;
				htiorg = hticur;
			}

			nFieldSize = 0;
			nLoopSize = 0;
			nDispPos = 0;
			if ( nLoopField == (DWORD)-1 ) { // erstmalig
				if ( ddef->desc[nField].nLen < 0 )
					len = nvValueStack[nField + ddef->desc[nField].nLen].dw;
				else if ( ddef->desc[nField].nLen == 0 )
					len = (DWORD)-1; // loop until end of object
				else 
					len = (DWORD)ddef->desc[nField].nLen;
				SetStackValue( nvValueStack, nField, len ); // also on re-entry of a nested loop (next outer item)
				nLoopField = nField;
				nLoopCount = 0;
				if ( len == 0 ) {
					for ( /*nField*/; nField < ddef->nFieldCount; ++nField ) {
						SetStackValue( nvValueStack, nField, 0 );
						if ( ddef->desc[nField].eType == DDEF::DESC::DT_LOOPEND )
							goto le;
					}
					goto x;
				}
			}
			if ( nLoopCount >= nvValueStack[nLoopField].dw ) { // count reached, but data left and no DT_LOOPEND: end the loop, the rest is shown as Additional Data
				if ( !nvLoopStack.empty() )
					htiorg = nvLoopStack.front().hti;
				nvLoopStack.clear();
				nLoopField = (DWORD)-1;
				hticur = htiorg;
				nField = ddef->nFieldCount;
				nRepeat = 0;
				break;
			}
			if ( nLoopCount++ < nMaxCount && ddef->desc[nLoopField].nVerbosity <= Settings.nVerbosity ) {
				if ( ddef->desc[nField].eType == DDEF::DESC::DT_NODELOOP ) {
					hticur = OSNodeCreate( htiorg, GetReadPos() - nSize + nPos, ToString( ddef->desc[nField].sDescription ) + " Item #" + ToString( nLoopCount ) ); // size wird nachträglich gesetzt
					bNodeLoop = true;
				}
				else {
					hticur = OSNodeCreateValue( htiorg, ToString( ddef->desc[nField].sDescription ) + " Item #" + ToString( nLoopCount ) ); // ....
					bNodeLoop = false; // also behind or inside of a DT_NODELOOP: no size for the items of this loop
				}
			}
			break;
		case DDEF::DESC::DT_BYTES_ADJUSTSIZE: // Anzahl Bytes bis LoopStart von Länge abziehen
			ASSERT( ddef->desc[nField].nLen < 0 );
			ASSERT( ddef->desc[nField].pStoreValue == nullptr );
			len = nvValueStack[nField + ddef->desc[nField].nLen].dw;
			{
				const DWORD nUsed = (nLoopField != (DWORD)-1 ? nLoopSize : nPos);
				if ( nUsed > len ) {
					OSNodeCreateAlert( hticur, CIOService::EPRIORITY::EP_ERROR, "Offset " + ToString( nDispPos % 100 ) + ", Size " + ToString( len ) + " smaller than Header " + ToString( nUsed ) );
					len = 0;
				} else
					len -= nUsed;
			}
			goto c;
		case DDEF::DESC::DT_BYTES:
			ASSERT( ddef->desc[nField].nLen != DDEF::DESC::DTL_HEX );
			ASSERT( ddef->desc[nField].pStoreValue == nullptr );
			if ( ddef->desc[nField].nLen < 0 )
				len = nvValueStack[nField + ddef->desc[nField].nLen].dw;
			else if ( ddef->desc[nField].nLen == 0 )
				len = nSize - nPos;
			else 
				len = (DWORD)ddef->desc[nField].nLen;
c:			if ( len > nSize - nPos ) {
				OSNodeCreateAlert( hticur, CIOService::EPRIORITY::EP_ERROR, "Offset " + ToString( nDispPos % 100 ) + ", Length " + ToString( len ) + " exceeds remaining Data " + ToString( nSize - nPos ) );
				len = nSize - nPos;
			}
			if ( ddef->desc[nField].nVerbosity <= Settings.nVerbosity && nLoopCount < nMaxCount ) {
				htitmp = OSNodeCreateValue( hticur, sPrefix + ToString( ddef->desc[nField].sDescription ) );
				DumpBytes( p, (DWORD)len, htitmp );
			} 
			SetStackValue( nvValueStack, nField, 0 );
			nFieldSize = len;
			break;
		default:
			ASSERT( false );
			break;
		}
		if ( nRepeat > 1 )
			nRepeat--;
		else {
			nRepeat = 0;
			++nField;
		}
		nLoopSize += nFieldSize;
		nPos += nFieldSize;
		nDispPos += nFieldSize;
		bool bAppendSize = true;
		if ( nField >= ddef->nFieldCount ) {
			if ( nLoopField != (DWORD)-1 ) {
				nField = nLoopField;
				if ( bNodeLoop && nLoopCount <= nMaxCount && ddef->desc[nLoopField].nVerbosity <= Settings.nVerbosity ) {
					OSNodeAppendSize( htiorg, nLoopSize );
					bAppendSize = false;
				}
			}
			else {
				break; // end parsing
			}
		}

		p = AddBytes( p, nFieldSize );
		if ( nPos >= nSize ) {
			if ( nPos != nSize )
				OSNodeCreateAlert( htiorg, CIOService::EPRIORITY::EP_ERROR, "Offset " + ToString( nPos % 100 ) + ", Missing Data " + ToString( nPos - nSize ) );
			if ( nLoopField != (DWORD)-1 ) {
				if ( bNodeLoop && nLoopCount <= nMaxCount && bAppendSize && ddef->desc[nLoopField].nVerbosity <= Settings.nVerbosity )
					OSNodeAppendSize( htiorg, nLoopSize );
			}
			break;
		}
	}
x:	if ( Aligned( nPos ) == nSize && Aligned( nPos ) != nPos )
		nPos++;
	else if ( Aligned( nPos ) < nSize ) { // TODO && !Settings.bForceChunkSize
		hticur = OSNodeCreateAlert( htiorg, CIOService::EPRIORITY::EP_ERROR, "Additional Data " + ToString( nSize - nPos ) );
		DumpBytes( p, nSize - nPos, hticur );
		nPos = nSize;
	}
	return nPos;
}

DWORD CParser::DumpBitmapinfo( DWORD& nWidth, DWORD& nHeight, DWORD nSize, const BYTE *buffer, DWORD pos, int hti, bool bDumpExtraData ) const
{
	static constexpr DDEFV ddefv2 =	{
		1, DDEFV::VDT_INFIX,
		0x0001, "standard", DDEFV::DESC::VDTV_VALUE,
	};
	DDEF ddef1 = {
		12, nullptr, nullptr, 40, 0,
		DDEF::DESC::DT_DWORD, 0, 4, "biSize", nullptr, nullptr,
		DDEF::DESC::DT_DWORD, 0, 2, "biWidth", nullptr, &nWidth,
		DDEF::DESC::DT_DWORD, 0, 2, "biHeight", nullptr, &nHeight,
		DDEF::DESC::DT_WORD, 0, 4, "Reserved (Planes)", &ddefv2, nullptr,
		DDEF::DESC::DT_WORD, 0, 2, "biBitCount (bpp)", nullptr, nullptr,
		DDEF::DESC::DT_FCC, DDEF::DESC::DTL_HEX, 2, "biCompression", &ddefvVideoFourCC, nullptr,
		DDEF::DESC::DT_DWORD, 0, 2, "biSizeImage", nullptr, nullptr,
		DDEF::DESC::DT_DWORD, 0, 3, "biXPelsPerMeter", nullptr, nullptr,
		DDEF::DESC::DT_DWORD, 0, 3, "biYPelsPerMeter", nullptr, nullptr,
		DDEF::DESC::DT_DWORD, 0, 4, "biClrUsed", nullptr, nullptr,
		DDEF::DESC::DT_DWORD, 0, 4, "biClrImportant", nullptr, nullptr,
		DDEF::DESC::DT_BYTES, 0, 4, "CodecSpecificData", nullptr, nullptr,
	};
	DDEF ddef2 = {
		12, nullptr, nullptr, 40, 0,
		DDEF::DESC::DT_DWORD, 0, 4, "biSize", nullptr, nullptr,
		DDEF::DESC::DT_DWORD, 0, 2, "biWidth", nullptr, &nWidth,
		DDEF::DESC::DT_DWORD, 0, 2, "biHeight", nullptr, &nHeight,
		DDEF::DESC::DT_WORD, 0, 4, "Reserved (Planes)", &ddefv2, nullptr,
		DDEF::DESC::DT_WORD, 0, 2, "biBitCount (bpp)", nullptr, nullptr,
		DDEF::DESC::DT_FCC, DDEF::DESC::DTL_HEX, 2, "biCompression", &ddefvVideoFourCC, nullptr,
		DDEF::DESC::DT_DWORD, 0, 2, "biSizeImage", nullptr, nullptr,
		DDEF::DESC::DT_DWORD, 0, 3, "biXPelsPerMeter", nullptr, nullptr,
		DDEF::DESC::DT_DWORD, 0, 3, "biYPelsPerMeter", nullptr, nullptr,
		DDEF::DESC::DT_DWORD, 0, 4, "biClrUsed", nullptr, nullptr,
		DDEF::DESC::DT_DWORD, 0, 4, "biClrImportant", nullptr, nullptr,
		DDEF::DESC::DT_END, 0, 4, "", nullptr, nullptr,
	};
	return Dump( hti, nSize, buffer + pos, nSize, nSize, (bDumpExtraData ? &ddef1 : &ddef2) );
}

void CParser::EmitCodecOutput( int hti, const codec::CCodecOutput& out, int nLevelOffset ) const
{
	std::vector<int> vParents( 1, hti ); // node per depth
	for ( const auto& l : out.Lines() ) {
		const size_t nDepth = std::min<size_t>( (size_t)std::max( l.nDepth, 0 ), vParents.size() - 1 );
		vParents.resize( nDepth + 1 );
		const int htiParent = vParents.back();
		int h = htiParent;
		switch ( l.eSeverity ) {
		case codec::ESeverity::Info: h = OSNodeCreateAlert( htiParent, CIOService::EPRIORITY::EP_INFO, l.sText ); break;
		case codec::ESeverity::Warning: h = OSNodeCreateAlert( htiParent, CIOService::EPRIORITY::EP_WARNING, l.sText ); break;
		case codec::ESeverity::Error: h = OSNodeCreateAlert( htiParent, CIOService::EPRIORITY::EP_ERROR, l.sText ); break;
		case codec::ESeverity::None: h = OSNodeCreateValue( htiParent, l.nLevel + nLevelOffset, l.sText ); break;
		}
		vParents.push_back( h );
	}
}
