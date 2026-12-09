#pragma once

// Internal declarations of the audio codec module (CodecAudio.cpp and the codec files), not for the containers

#include "CodecAudio.h"

namespace codec {

std::string AudioNum( QWORD n );
void AudioAppend( std::string& s, const std::string& t, const char* sSep = ", " );
std::string AudioHex( QWORD n, int nDigits );
std::string AudioHexBytes( const BYTE* p, size_t n, size_t nMax = 32 );

// frame header at p in the common form (see ParseAudioFrame)
bool MpaFrame( const BYTE* p, size_t n, AudioFrameHeader& h, bool bDesc );
bool AdtsFrame( const BYTE* p, size_t n, AudioFrameHeader& h, bool bDesc );
bool LatmFrame( const BYTE* p, size_t n, AudioFrameHeader& h, bool bDesc );
bool Ac3Frame( const BYTE* p, size_t n, AudioFrameHeader& h, bool bDesc );
bool DtsFrame( const BYTE* p, size_t n, AudioFrameHeader& h, bool bDesc );
bool TrueHdFrame( const BYTE* p, size_t n, AudioFrameHeader& h, bool bDesc );
bool FlacFrame( const BYTE* p, size_t n, AudioFrameHeader& h, bool bDesc );

// first frame(s) of a PES payload as text (sync search in the first nSearch bytes, confirmed by the next sync word)
bool DecodeMpaFrames( const BYTE* p, size_t n, CCodecOutput& out, AudioInfo* pInfo );
bool DecodeAdtsFrames( const BYTE* p, size_t n, CCodecOutput& out, AudioInfo* pInfo );
bool DecodeLatmFrames( const BYTE* p, size_t n, CCodecOutput& out, AudioInfo* pInfo );
bool DecodeAc3Frames( const BYTE* p, size_t n, CCodecOutput& out, AudioInfo* pInfo );
bool DecodeDtsFrames( const BYTE* p, size_t n, CCodecOutput& out, AudioInfo* pInfo );
bool DecodeTrueHdFrames( const BYTE* p, size_t n, CCodecOutput& out, AudioInfo* pInfo );

// stream info from the first frame (incl. the sample entry configuration built from the header)
void MpaInfo( const BYTE* p, size_t n, AudioInfo& inf );
void AdtsInfo( const BYTE* p, size_t n, AudioInfo& inf );
void Ac3Info( const BYTE* p, size_t n, AudioInfo& inf );
void DtsInfo( const BYTE* p, size_t n, AudioInfo& inf );
void TrueHdInfo( const BYTE* p, size_t n, AudioInfo& inf );
void FlacInfo( const BYTE* p, size_t n, AudioInfo& inf );

constexpr size_t AUDIO_SYNC_SEARCH = 4096; // sync words are searched in the first bytes of a PES payload / sample

} // namespace codec
