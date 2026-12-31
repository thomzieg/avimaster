# AVIMaster

AVIMaster is a command line tool that parses media container files and prints their internal structure:
every chunk, atom, box, element, packet or partition with its position, size and decoded fields, plus
warnings and errors for anything that does not match the specification. Since 2.0.0 it also looks into the
codec bitstreams themselves (H.264, HEVC, AV1, MPEG-2, AAC, AC-3, ...) and checks them against the container.

It is meant for looking *into* files: finding out why a player refuses a file, where a truncated
download ends, what codec configuration an encoder wrote, or how a muxer laid out its index.

Source code, downloads and bug reports: [github.com/thomzieg/avimaster](https://github.com/thomzieg/avimaster)
([releases](https://github.com/thomzieg/avimaster/releases/latest), [issues](https://github.com/thomzieg/avimaster/issues)).

```
  Reading 'fragmented.mp4' (7120, 2026-07-12 14:03:27)
    'moov' (S:1533, P:28): Movie
      'trak' (S:786, P:236): Track
        ...
              'stsd' (S:461, P:493): Sample Description
                'encv' (S:347, P:509): Sample Description #1: encrypted video (see sinf)
                  Size: 3840x2160
                  'hvcC' (S:118, P:595): HEVC (H.265) Configuration
                    Profile: 2 (Main 10), Main Tier
                    Level: 4.1 (123)
                    BitDepth (luma/chroma): 10/10
                  'mdcv' (S:32, P:732): Mastering Display Colour Volume
                  'sinf' (S:80, P:776): Protection Scheme Information
                    'schm' (S:20, P:796): Scheme Type
                      SchemeType: 'cenc' (AES-CTR full sample)
    'moof' (S:313, P:1732): Movie Fragment
      'traf' (S:289, P:1756): Track Fragment
        'trun' (S:72, P:1800): Track Fragment Run
          Sample #1: Duration 3600, Size 3000, Flags 0x02000000 sync, independent (I), CompositionOffset 7200
```

`S:` is the size of the element including its header, `P:` its file position (both in bytes).
Problems are reported inline as `*** Warning: ...` / `*** Error: ...`.

## What's new since 2.6.0

- **Incomplete and damaged AVI, MP4 and MOV files**: a section "File incomplete or damaged" says what is wrong (file cut off, sizes never filled in, no `moov` box, no index or a wrong one, damaged places in `movi`) and shows the command line that repairs the file, but only if rewriting helps. For MP4/MOV files without `moov` the media data is probed for that.
- **AVI**: files whose `RIFF` or `movi` size is still 0 (interrupted recordings) are read up to the end of the file and can be repaired by rewriting them.
- MP4/MOV: the message about an atom that exceeds the file gives its name and both sizes.

## What's new in 2.6.0

- **Linux**: AVIMaster also builds and runs on Linux (g++ 13 or later, also WSL), with the same output as on Windows. CMake presets switch between Windows and Linux, also inside Visual Studio.
- **Linux command line**: any number of files and directories can be given, so patterns expanded by the shell work. An existing output file is only overwritten if `-o` stands directly in front of it (`avimaster in.avi -o out.avi`). The syntax on Windows is unchanged.
- **Help**: clearer text with all formats, patterns, subdirectories and all options (`-h`).
- **MPEG-PS**: after a wrong marker bit, an unknown header type or a truncated header the following data was misread; now the parser continues with the next start code or reports the end of the file. New messages for stuffing in front of a PES header and for a header length too small for its fields.
- **MPEG-1/2 video**: slice headers are decoded separately for MPEG-1 and MPEG-2 (extra information, intra slice fields, data partitioning, pictures higher than 2800 lines), with messages for forbidden values and slices that are too short. A sequence display extension without color description no longer swallows the next start code.
- If the output cannot be written completely (disk full, closed pipe), this is reported with exit code 4.

## What's new in 2.5.1

- **Output format**: hexadecimal values look the same everywhere. Numbers, flags, IDs and file positions: `0x` and lower case digits, padded with zeros; raw bytes: `0a 1b 2c`, with ` ...` if cut off; hashes without blanks; MKV element IDs as in the specification (`0x1a45dfa3`, was `a3df451a`). Scripts that evaluate the output may have to be adapted.
- Many small reads go through a read buffer (16 KiB to 1 MiB, growing with sequential access): much faster on network drives, above all MKV.
- **MP4**: H.264/HEVC slices cut within their header in partially read samples were counted as further pictures and led to false reordering errors; no more warning about `fixed_frame_rate_flag` when the sample durations only differ by rounding (1 tick).
- **MPEG-PS**: the zero padding of Video CD audio packs is no resynchronisation; pauses in subtitle streams are no PTS gaps.
- **MP3**: MusicMatch and MGIX blocks and repeated ID3v1 tags at the end of the file, further ID3v2 tags behind the first one; an Info tag CRC of 0 is shown as not set.
- **Fast mode** (`-p`): no more "last frame is truncated" where only the analysis stopped; the checksum for the duplicate search covers only the first, middle and last 64 KiB of large `mdat` boxes and their size.
- **AVI**: no more random audio sampling rate for DV video without audio packs.

## What's new in 2.5.0

- **MOV/MP4**: reference movies (`rmra` with all its atoms, `mdra`), compressed movie headers (`cmov`, unpacked and parsed as usual), clipping, track matte, color table, load settings, aperture modes, track input map, `xml`/`bxml`; complete list of the Macintosh and ISO 639-2 languages.
- **MPEG-2**: quant matrix, copyright, picture display and all scalable extensions; the sequence scalable extension was decoded with wrong values; DSM trick mode; system headers with an invalid length are skipped.
- **MKV**: `DateUTC`, the last cluster is always shown, unexpected elements are reported with their name and parent.
- **AVI**: DivX/Vidomi chapters (`strc`) and subtitle index (`idxx`), checks of the HASINDEX and TRUSTCKTYPE flags.
- **Rewriting AVI**: files whose index plays frames out of sequence or more than once are no longer written silently in the order of `movi`, but rejected with an error; `-wn` writes them anyway. The option `-fa`, which had no effect any more, is removed.
- The date of the file is shown next to its size.
- Fixed: crash on WAV files with an `inst` chunk; other RIFF chunks with an odd size ended the parsing early.
- About 2,300 lines of unused and duplicate code removed.

## What's new in 2.4.1

**Repairing MP4/MOV files without `moov`: audio**
- Audio between the pictures becomes a second track. AAC LC is found without a reference: raw AAC frames have no header, their length comes from a complete parse of the raw_data_block; sampling rate and channels are estimated. With a reference file (`-wr<file>`) its sample description and encoder delay (edit list) are used: AAC, PCM and other audio with a constant sample size.
- Without a frame rate in the stream it is estimated from the interleaving of audio and video (AAC without a reference: the pair of sampling rate and usual frame rate that fits). A known frame rate that does not fit the audio is reported.
- Without audio and frame rate the warning is clearer; a date and time in the file name and the time of the last write of the file give a hint.
- Picture search: a false picture start made of the end of an audio frame and the high bytes of the real NAL length is no longer taken; AAC frames are skipped in a second scan, they can look like NAL units.

## What's new in 2.4.0

**Rewriting MP4/MOV files** (`avimaster [options] in.mp4 out.mp4`)
- The samples are copied unchanged, the `moov` box is rebuilt from the sample tables: `stts`, `ctts` (with `cslg`), `stss`, `stsc`, `stsz`, `stco`/`co64`; `ftyp`, `moov` first (`-wm`: at the end) and one `mdat` (64 bit above 4 GiB) with the chunks of all tracks interleaved by decoding time (`-wi##`: chunk duration in 1/10 s).
- Sync samples from the bitstream (H.264/HEVC/VVC, AV1/VP9, MPEG-2/4, ...), changed flags are reported; durations in `mvhd`/`tkhd`/`mdhd`; edit lists are only shortened where they reach beyond the media.
- Samples behind the end of a cut file are dropped together with their `sdtp`/`sbgp`/`stps` entries, so interrupted recordings with `moov` in front become playable again.
- Sample descriptions, `udta`, `meta`, `tref`, sample groups and unknown boxes are copied as they are. Not supported yet: fragmented files, external data references.

**Repairing MP4/MOV files without `moov`** (like untrunc)
- If the file has no complete `moov`, the H.264/HEVC pictures are searched in the media data by their NAL units; data between them (audio) is skipped and reported, the search continues at the next plausible picture.
- `avcC`/`hvcC` are built from the parameter sets in the stream, or taken from a reference file of the same device and settings: `-wr<file>`.
- Frame rate from `-fv`, the reference file or the SPS timing info; key frames and B-frame order (`ctts` and edit list) from the bitstream.
- Audio is not recovered yet: the result has only the video track.

**Other**
- Writing is possible for AVI and MP4/MOV files; new options `-wm`, `-wi##`, `-wr<file>`.

## What's new in 2.3.1

- The old overlapped write I/O (`iow`) is removed, the AVI writer only uses the new sequential `CFileWriter`. The options `-wl` (old I/O) and `-wu` (always unbuffered) are gone; `-wc` (through the file cache) stays for network drives or when the output is read again at once.
- The output of the AVI writer is unchanged (byte-identical to 2.3.0).

## What's new in 2.3.0

**Rewriting AVI files** (`avimaster [options] in.avi out.avi`)
- The chunks of the `movi` list are copied in their order; all headers and indexes are generated anew from the parsed data. Every changed header field is listed with its old and new value.
- Indexes: `idx1` and the OpenDML index (`indx` super index, one `ix##` standard index per stream and RIFF segment), `AVIX` segments for files above 1 GiB. Old index chunks are dropped.
- Key frame flags from the bitstream (H.264/HEVC IDR, MPEG-4 I-VOP, ...); where the bitstream says nothing the flag of the old index is kept. Changed flags are reported.
- `avih`: frame time, `dwMaxBytesPerSec` (largest amount of data in one second), flags, total frames (OpenDML: first RIFF segment), buffer size, picture size; `dmlh` total frames.
- `strh`/`strf`: length, rate/scale (reduced, from the bitstream if missing, `-fv` applies), `rcFrame`, buffer size, handler; PCM block align and data rate; MP3 VBR (scale = samples per frame) and CBR (rate from the nominal bit rate); `vprp` with frame aspect ratio and field layout.
- New options: `-o` overwrite, `-wo` no OpenDML index, `-wx` no `idx1`, `-ws####` RIFF segment size, `-wa` align `movi` to 2048, `-wc`/`-wu` cached/unbuffered, `-wl` old I/O.

**Faster writing**
- New `CFileWriter`: the file is planned completely and then written strictly sequentially by a background thread (4 x 4 MiB buffers, chunk data is read directly into them), unbuffered from 64 MiB on and preallocated; write errors are reported and the incomplete file is deleted.
- The old overlapped I/O waited for every write before the next read, so reading and writing never overlapped, and lost write errors in release builds. On a 4.4 GB file: about 1,900 MiB/s before, about 3,860 MiB/s now.

**AVI parser**
- A first RIFF segment larger than 1 GiB is no longer cut to the file size (correct OpenDML files were shown as garbage).
- The length check against `avih` runs at the end of the file and uses `dmlh` GrandFrames for OpenDML files; no more false "AVIMainHeader Length" warnings for files above 1 GiB.

## What's new in 2.2.0

**MP4/MOV timing**
- Composition times (`ctts`/`trun`) are checked against the picture order count of H.264, HEVC and VVC: wrong composition order, equal composition times, missing `ctts` with B-frames.
- Edit list against the B-frame reorder delay, `cslg` and `max_num_reorder_frames` consistency.
- `sdtp` and `trun` sample flags against the coded pictures (reference/non-reference, depends-on), sync samples against IDR/CRA/GDR pictures.
- Sample groups `sync`, `rap ` and `roll` (`sgpd`/`sbgp`) against the NAL unit types; hint on CRA pictures with leading pictures.
- Frame rate: `stts` against the VUI timing, variable frame rate, H.264 field pictures and `fixed_frame_rate_flag`.

**VVC**
- Complete picture header and slice header: slice types (B/P/I, earlier B slices were shown as P), reference picture lists, non-reference pictures.
- PPS: CTU size, tiles, rectangular slices, subpicture ids, tools; SPS: subpicture layout, extra header bits.
- Adaptation parameter sets (ALF, LMCS, scaling lists): references to APS that were never received are reported as errors.
- Reference picture resampling (picture sizes against the SPS) and subpicture consistency checks.

**Apple ProRes and VC-3 (DNxHD/DNxHR)** (new codec module `CodecProVideo`)
- ProRes: frame header (encoder, chroma format, interlacing, aspect ratio, frame rate, colour, alpha, quantization matrices), picture headers of both fields and slice table. Errors for a wrong `frame_size`, slice count or slice sizes, pictures beyond the frame and 4:4:4/alpha in a ProRes 422 sample entry. The Matroska layout without frame size and `icpf` is recognized.
- VC-3: compression ID against size, interlacing, bit depth and the fixed DNxHD frame size, macroblock rows, end of frame marker `0x600DC0DE`.
- Per-frame analysis in MOV, AVI (`AVdn`, `apch`, ...) and Matroska (`V_PRORES`, `V_QUICKTIME`); MXF uses the same header description. MOV box `ADHR` is named.

**Tests**
- New generators `make-mp4-timing-testfiles.ps1`, `make-vvc-testfiles.ps1` and `make-prores-testfiles.ps1` with intact and deliberately broken files.

## What's new in 2.1.1

- FLV: AMF0 dates before 1970 are no longer off by one second, and a non-zero (reserved) time zone field is shown with a hint.
- Code cleanup across all parsers and codecs, no change in the analysis output: const-correct member functions, `override`/`explicit`, `long long` instead of `__int64`, `static_cast` instead of `reinterpret_cast` from `void*`, `contains()` for map lookups, narrower variable scopes.

## What's new in 2.1.0

2.1.0 compares AVIMaster with ffprobe on a corpus of real encoder output and closes the gaps that showed up.

**Fixes**
- MPEG-PS: the audio analysis no longer loses the frames in front of the first video PES packet.
- AVI: no false length warnings from `AvgBytesPerSec`/`BitsPerSample` for VBR and compressed audio;
  a missing `DVINFO` in DV type 2 files is reported as information, not as an error.
- No more NUL bytes in the redirected output.
- WAV: MP3 with a VBR style `fmt ` (BlockAlign 1152) is no longer called "presumably VBR" when the stream
  is CBR; the payload analysis decides.

**More analysis**
- MPEG-TS: DTS with stream_type 0x82 without Blu-ray registration is detected from the payload; Opus in TS.
- Ogg: whole-stream analysis of Vorbis, Opus and FLAC, Theora frame counts (intra/inter).
- MP4/MOV: frame rate of video tracks, Avid boxes (`ACLR`, `APRG`, `ARES`, `AVdh`).
- WAV: whole-stream analysis of MPEG audio, AC-3 and DTS in the `data` chunk.
- ASF: video frame rate from the presentation times, media object counts of the audio streams.
- MXF: frame counts of frame-wrapped picture essence.
- Raw MPEG-1/2 video, MPEG-4 Part 2 and VC-1 elementary streams: whole-stream analysis.
- Byte-stream audio summaries (PS/TS/raw) show the format line.
- `tests\make-ffprobe-corpus.ps1` and `tests\compare-ffprobe.ps1` build the corpus and run the comparison.

## What's new in 2.0.0

2.0.0 is a large rework of the 2004-2022 code base. Every parser was brought up to date, several formats
were added, and the codec analysis moved into a shared module used by all containers.

**New formats**
- **MXF** (SMPTE 377M): partitions, primer, header metadata sets, index tables, essence containers
  (D-10/IMX, XDCAM, AVC-Intra/XAVC, DNxHD, ProRes, JPEG 2000, DV, AES3/BWF audio), run-in and RIP.
- **FLV**: tags, `onMetaData`, AVC/HEVC/AV1/VP9 and Enhanced RTMP (multitrack) video, AAC/MP3/Opus/FLAC audio.
- **Ogg** (Vorbis, Opus, FLAC, Theora, VP8), including chained streams, page CRCs and granule positions.
- **FLAC**: metadata blocks, frame headers with CRC-8/16, also with ID3 tags in front or without header.
- **IVF** and raw elementary streams: H.264, HEVC, VVC (Annex B), AV1 (OBU / Annex B), ADTS/LATM AAC,
  MP3, AC-3/E-AC-3, DTS and TrueHD.
- **HEIF/HEIC/AVIF** images (items, properties, grids, derived images), W64, CAF.

**Shared codec module** (`Codec*.cpp`), used by every container that carries the codec
- Video: H.264 (incl. MVC/SVC hints, SEI, HDR/Dolby Vision), HEVC (incl. multilayer, SEI, HDR10+), VVC
  (picture and slice headers, PPS tiles/slices/subpictures, ALF/LMCS/scaling APS references, reference picture
  resampling), AV1, VP8, VP9, MPEG-1/2 (incl. user data, AFD, pulldown, broadcast flavours), MPEG-4 Part 2 (DivX/Xvid,
  packed bitstream), H.263/Sorenson, MS-MPEG-4, WMV7/8, VC-1/WMV9, Apple ProRes (frame and picture headers, slice
  table, Matroska layout, profile vs. sample entry) and VC-3 DNxHD/DNxHR (CID, frame size, end of frame marker).
- Audio: AAC (AudioSpecificConfig, SBR/PS, ADTS, LATM), MPEG audio Layer I-III (Xing/LAME/VBRI), AC-3,
  E-AC-3 (incl. Atmos/JOC hint), DTS (core, HD/X/LBR), TrueHD/MLP, Opus, Vorbis, FLAC, LPCM, ALAC.
- Configuration records (`avcC`, `hvcC`, `vvcC`, `av1C`, `vpcC`, `esds`, `dac3`/`dec3`, `dOps`, `dfLa`,
  `ddts`, `dmlp`, Matroska CodecPrivate, AVI `strf`, ASF extra data, ...) and the frames of the stream are
  decoded by the same code, so all containers report the same fields and the same checks.
- Whole-stream analysis: frame/picture counts, GOP structure, frame types, bitrate, CRCs, sync losses,
  parameter changes, and mismatches between container and bitstream (e.g. `avcC` level vs. SPS level,
  keyframe flag vs. picture type, WAVE header vs. audio frame header).

**Containers**
- **MP4/MOV**: per-sample analysis of video and audio tracks (`stbl` and `trun`), more boxes and sample
  entries, Dolby Vision, HEIF.
- **MPEG-TS/PS**: PAT/PMT/SDT/EIT/TOT, SCTE-35, PCR/PTS timeline with jitter and gap checks, continuity
  counters, Program Stream Map and DVD navigation packets, whole-stream video and audio analysis.
- **Matroska/WebM**: full element tree with known IDs, block lacing, cues and seek head checks, tags,
  chapters, attachments, BlockAdditions (Dolby Vision, HDR10+).
- **AVI**: OpenDML index checks, packed bitstream and dummy frame detection, frame analysis via the codec
  module (large chunks are read head and tail only).
- **ASF/WMV/WMA**: all header objects incl. extended stream properties, metadata, DRM/encryption objects;
  media objects are reassembled from the data packets and analysed.
- **RIFF/WAV/AIFF**, **RealMedia**, **ID3**: many more chunk types and checks.

**Robustness**
- No more assertions on bad file data: every check is a runtime warning or error. All parsers were fuzzed
  with several thousand mutated files without hang or crash.
- Truncated and damaged files are reported with position and context instead of aborting the parse.
- For incomplete or damaged AVI, MP4 and MOV files a summary of what is wrong, with the command line that repairs them if possible.

**Code**
- Strings are UTF-8 internally (`std::string`, `std::format`); file names may contain any Unicode
  character. Redirected output is UTF-8 (no BOM, previously UTF-16); console output uses `WriteConsoleW`.
- Source files are UTF-8, compiled with `/utf-8`; C++23 (`/std:c++latest`).
- The 32-bit (Win32) configurations were removed; AVIMaster is built as x64 only.

## Supported formats

| Format | Parsed |
|---|---|
| **AVI** (incl. OpenDML / AVI 2.0) | headers, stream formats, `movi` entries, `indx`/`idx1` index checked against the `movi` data, frames via the codec module |
| **MP4 / ISO BMFF** (`.mp4`, `.m4a`, `.m4v`, `.3gp`, CMAF/DASH segments) | all atoms/boxes incl. 64-bit sizes; fragmented MP4 (`moof`/`traf`/`trun`, `sidx`, `mfra`, `emsg`, `prft`); sample tables; codec configurations; composition times (`ctts`/`trun`) checked against the H.264/HEVC/VVC picture order count, edit list against the B-frame reorder delay, `cslg`; `sdtp`/`trun` sample flags and the `sync`, `rap `, `roll` sample groups against the pictures; constant/variable frame rate against the bitstream timing; field pictures per sample; HDR/colour (`colr`, `mdcv`, `clli`); Common Encryption (`sinf`/`tenc`, `pssh`, `senc`, `saiz`/`saio`); iTunes/QuickTime metadata; per-sample codec analysis |
| **HEIF / HEIC / AVIF** | items (`iinf`, `iloc`, `iref`), properties (`ipco`/`ipma`), grids and derived images, image sequences |
| **QuickTime** (`.mov`) | as MP4, plus QuickTime specifics (sound description v1/v2, `wave`, `chan`, `gmhd`, `tmcd`, ...) |
| **MPEG-1/2** program and transport streams (`.mpg`, `.vob`, `.ts`, `.m2ts`) | packs, PES packets, PSI/SI tables, SCTE-35, PCR/PTS timeline, whole-stream video and audio analysis |
| **MXF** | partitions, header metadata, index tables, essence |
| **Matroska / WebM** | EBML element tree, blocks, cues, tags, chapters, codec analysis |
| **ASF / WMV / WMA** | header objects, data packets, reassembled media objects |
| **FLV** | tags, script data, legacy and Enhanced RTMP codecs |
| **Ogg** | pages, packets, Vorbis/Opus/FLAC/Theora/VP8 headers |
| **FLAC** | metadata blocks, frames |
| **IVF** and raw elementary streams | H.264, HEVC, VVC, AV1, AAC (ADTS/LATM), MP3, AC-3/E-AC-3, DTS, TrueHD |
| **RealMedia** | chunks, stream properties, codec data |
| **RIFF** family: WAV, W64, RMI/MIDI, AIFF/AIFC, CAF, 8SVX, other RIFF/RIFX/FORM files | chunk tree, format chunks, broadcast wave (`bext`), cue/label lists |
| **ID3** v1/v2 tags | frames, in front of MP3, FLAC and other files |

Some other file types (ZIP, EXE, JPEG, PDF, ...) are only recognised and named, not parsed.

## Usage

```
avimaster [options] <file>
avimaster [options] <path\pattern>
avimaster [options] <file or directory> ...   (Linux)
avimaster [options] <in.avi> <out.avi>
avimaster [options] <in.mp4> <out.mp4>
```

A pattern with `*` / `?` processes all matching files in that directory **and all its subdirectories**
(case-insensitive on Windows), e.g. `avimaster -v1 D:\Videos\*.mp4`.

On Linux the shell expands patterns itself, so there any number of files can be given; a directory stands for all
files in it and in its subdirectories, e.g. `avimaster -v1 /mnt/d/Videos/*`. A pattern in quotes
(`'/mnt/d/Videos/*.mp4'`) is expanded by AVIMaster and includes the subdirectories as on Windows. The second of two files is only written
if it does not exist yet. To overwrite an existing file, `-o` must stand directly in front of it
(`avimaster in.avi -o out.avi`), so that a pattern can never overwrite one of its matches.

| Option | Meaning (default) |
|---|---|
| `-v[#]` | Verbosity: `1` structure only, `2` the important fields, `3` all fields, `4`-`6` debug output (`2`; `-v` alone = `1`) |
| `-t####` | Number of list entries shown: `movi`, `indx`, `idx1` and MP4 sample-table entries (`15`) |
| `-tm####` / `-ti####` / `-tx####` | the same, only for `movi` / `indx` / `idx1` + MP4 table entries |
| `-p####` | Fast mode: only parse the first `####` `movi` entries of AVI files, the first `####` packets or frames of MPEG files; no sample analysis for MP4 (all) |
| `-c` | AVI: don't check the `idx1`/`indx` entries against the `movi` entries |
| `-mi` / `-mx` | Force RIFF parsing with Intel / network (Apple) byte order |
| `-mt` | Force parsing as MPEG-2 program or transport stream |
| `-n` | On chunk size errors let the subchunk size win over the parent size |
| `-h` | Show all options |
| `-o` | Rewriting: overwrite an existing output file |
| `-wo` / `-wx` | Rewriting: no OpenDML index (`indx`/`ix##`, only up to one RIFF segment) / no `idx1` |
| `-ws####` | Rewriting: maximum RIFF segment size in MiB (`1024`) |
| `-wa` | Rewriting: `JUNK` so that the first `movi` chunk starts at a multiple of 2048 |
| `-wn` | Rewriting AVI: ignore an index with out-of-sequence or duplicate frames and keep the order of `movi` (default: such files are not written) |
| `-wc` | Rewriting: write through the file cache (default: unbuffered from 64 MiB on), for network drives or when the output is read again at once |
| `-wm` | Rewriting MP4/MOV: `moov` at the end of the file (default: first, 'faststart') |
| `-wi##` | Rewriting MP4/MOV: chunk duration in 1/10 s (`5`) |
| `-wr<file>` | Repairing MP4/MOV without `moov`: reference file of the same device and settings (sample description, frame rate) |

Output goes to stdout. When stdout is a console, AVIMaster waits for ENTER at the end; for long dumps
redirect the output to a file (it is written as UTF-8):

```
avimaster -v3 movie.mp4 > movie.txt
```

### Rewriting AVI files

With a second file name AVIMaster writes the AVI file anew: the chunks of the `movi` list are copied in their
order, all headers and indexes are generated from the parsed data:

- `idx1` and the OpenDML index (`indx` super index, one `ix##` standard index per stream and RIFF segment),
  RIFF `AVIX` segments for files above 1 GiB; old index chunks are dropped.
- Key frame flags from the bitstream (H.264/HEVC IDR, MPEG-4 I-VOP, ...); where the bitstream says nothing the
  flag of the old index is kept. Changed flags are reported.
- `avih`: frame time, `dwMaxBytesPerSec` (largest amount of data in one second), flags, total frames,
  buffer size, picture size; `dmlh` total frames.
- `strh`: length, rate/scale (reduced, from the bitstream if missing, `-fv` applies), `rcFrame`, buffer
  size, handler; PCM and MP3 VBR/CBR rate, scale, block align and bytes per second; `vprp` with frame aspect
  ratio and field layout.

Every changed header field is listed with its old and new value. The output is planned completely before
writing and then written strictly sequentially through a background writer thread (4 x 4 MiB buffers,
unbuffered for large files, preallocated). Rewriting needs the complete parse (no `-p`, no `-c`).

If the index plays the chunks in another order than they are stored in `movi`, or some of them more than once,
the file is not written, because this order would get lost. `-wn` writes it in the order of `movi`, for example
when only the index is damaged.

```
avimaster -o broken.avi fixed.avi
```

### Rewriting MP4/MOV files

The same for ISO base media and QuickTime files: the samples are copied unchanged, the `moov` box is rebuilt from the
sample tables of the input.

- `stts`, `ctts` (version 1 for negative offsets) with `cslg`, `stss`, `stsc`, `stsz`, `stco` or `co64` for a new
  layout: `ftyp`, `moov` first (`-wm`: at the end), one `mdat` (64 bit above 4 GiB) with the chunks of all tracks
  interleaved by decoding time.
- Sync samples from the bitstream (H.264/HEVC/VVC IRAP, AV1/VP9 key frames, MPEG-2/4 I pictures, ...); where the
  bitstream says nothing the old `stss` flag is kept. Changed flags are reported.
- Durations in `mvhd`, `tkhd` and `mdhd`; an edit list is shortened where it reaches beyond the media, shorter edits
  (encoder delay and padding of audio) are kept. Edit lists are not created.
- Samples behind the end of a cut file are dropped (recordings with `moov` in front that were interrupted), the per
  sample tables (`sdtp`, `sbgp`, `stps`) are cut with them.
- Everything else is copied as it is: sample descriptions, `hdlr`, `udta`, `meta`, `tref`, sample groups, unknown boxes.
  `free`/`skip`/`wide` are dropped.

Not supported yet: fragmented files (`moof`), external data references, encrypted samples with `saio` offsets.

### Repairing MP4/MOV files without `moov`

An interrupted recording (camera, phone, screen recorder) often has no `moov` box: it would have been written at the
end. If the file has no complete `moov`, the rewrite becomes a repair, like untrunc:

```
avimaster broken.mp4 fixed.mp4
avimaster -wrgood.mp4 broken.mp4 fixed.mp4
```

- The H.264/HEVC pictures are found in the media data by their length prefixed NAL units; a picture ends where the next
  one begins (AUD, parameter sets, SEI, first slice). Data between the pictures (audio) is skipped; behind it the search
  continues at the next plausible picture.
- The sample description comes from the parameter sets in the stream (`avcC`/`hvcC` are built from SPS/PPS/VPS) or, if
  the stream has none (most phones), from a reference file of the same device and settings: `-wr<file>`.
- Frame rate: `-fv##.###`, the reference file, the SPS timing info, otherwise estimated from the interleaving of audio
  and video (audio frames per picture; AAC without a reference: the pair of sampling rate and usual frame rate that
  fits). Without audio 25 fps are assumed with a warning; a date and time in the file name and the time of the last
  write of the file give a hint. A known frame rate that does not fit the audio is reported.
- Key frames from the bitstream (IDR/IRAP), composition offsets from the picture order count (B-frames), with an edit
  list for the decoding delay; an incomplete picture at the end is dropped.
- Audio between the pictures becomes a second track: AAC LC is found without a reference (raw AAC frames have no
  header, their length comes from a complete parse of the raw_data_block; sampling rate and channels are estimated from
  the scalefactor band tables that parse the data and the interleaving with the video), with a reference file its sample
  description (AAC, or PCM and other audio with a constant sample size) and encoder delay (edit list) are used. Data
  between the pictures that is no audio is reported.

## Building

The project is a Visual Studio C++ console project (`AVIMaster.sln` / `AVIMasterCL.vcxproj`):

1. Open `AVIMaster.sln` in Visual Studio with the "Desktop development with C++" workload installed.
   The project uses platform toolset `v145`; retarget it if your Visual Studio has a different one.
2. Build `Release|x64` (or `Debug|x64`).

Or from a developer command prompt:

```
msbuild AVIMasterCL.vcxproj /p:Configuration=Release /p:Platform=x64
```

The same sources also build with CMake, for Windows and for Linux (g++ 13 or later, no further libraries), e.g. on
Ubuntu 24.04 or in WSL:

```
sudo apt install g++ cmake ninja-build
cmake --preset linux-release
cmake --build --preset linux-release
./build/linux-release/avimaster -v3 file.mp4
```

The presets are `windows-release`, `windows-debug`, `linux-release` and `linux-debug`.

To switch between Windows and Linux inside Visual Studio, open the folder (File > Open > Folder) instead of the
solution and choose the target system in the toolbar: "Local Machine" or the WSL distribution, then the preset.
This needs the Visual Studio components "C++ CMake tools for Windows" and "C++ CMake tools for Linux and Mac", and in
WSL:

```
sudo apt install g++ gdb cmake make ninja-build rsync zip
```

## Tests

There is no unit test framework. The scripts in `tests\` generate small synthetic files that exercise
each parser, including deliberately broken ones:

| Script | Files |
|---|---|
| `make-testfiles.ps1`, `make-mov-testfiles.ps1` | MP4/MOV: classic and fragmented, encryption, codec configurations, 64-bit sizes, broken sizes, metadata, wildcard directory tree |
| `make-mp4-timing-testfiles.ps1` | MP4 timing defects (composition order, equal composition times, missing `ctts`, edit list, `max_num_reorder_frames`, frame rate, VFR, `sdtp`, sample groups), made from the H.264 and HEVC corpus files of `make-ffprobe-corpus.ps1` |
| `make-vvc-testfiles.ps1` | VVC elementary streams with libvvenc (B pyramid, IDR, no ALF, RPR, tiles, WPP) and a stream without its APS |
| `make-prores-testfiles.ps1` | ProRes and DNxHD/DNxHR in MOV, Matroska, MXF and AVI, plus patched frames (frame size, slice count, slice sizes, CID, height, end of frame marker, profile) |
| `make-avi-testfiles.ps1` | AVI / OpenDML |
| `make-mpg-testfiles.ps1` | MPEG-PS/TS |
| `make-mkv-testfiles.ps1` | Matroska / WebM |
| `make-asf-testfiles.ps1` | ASF / WMV / WMA |
| `make-mxf-testfiles.ps1` | MXF |
| `make-flv-ogg-flac-testfiles.ps1` | FLV, Ogg, FLAC |
| `make-mp3-aac-testfiles.ps1` | MP3, ADTS/LATM AAC |
| `make-wav-aiff-testfiles.ps1`, `make-riff-id3-testfiles.ps1` | WAV/W64/AIFF/CAF, RIFF, ID3 |
| `make-rmf-testfiles.ps1` | RealMedia |

```
powershell -ExecutionPolicy Bypass -File tests\make-mov-testfiles.ps1
AVIMasterCL.exe -v3 build\testfiles\fragmented.mp4 > fragmented.txt
```

The files are written to `build\testfiles`; compare the dumps before and after a change. For real-world
files the FFmpeg FATE suite (https://fate-suite.ffmpeg.org) and the codec conformance bitstreams are a
good source.

`make-ffprobe-corpus.ps1` encodes about 90 short files with a local ffmpeg build (all containers and codecs
ffmpeg can write) into `build\cmp\corpus`; `compare-ffprobe.ps1` runs AVIMaster and ffprobe on them and
lists the values ffprobe reports that AVIMaster does not (frame rate, frame counts, sample rate,
channels), plus every AVIMaster warning, in `build\cmp\compare-report.txt`:

```
powershell -ExecutionPolicy Bypass -File tests\make-ffprobe-corpus.ps1 -FFmpegDir <ffmpeg\bin>
powershell -ExecutionPolicy Bypass -File tests\compare-ffprobe.ps1 -Exe Release64\AVIMasterCL.exe -FFmpegDir <ffmpeg\bin>
```

## Source overview

| File | Content |
|---|---|
| `Main.cpp` | command line, file pattern expansion, format detection (`Probe()` of every parser), console/UTF-8 output |
| `Parser.*` | base class with the table-driven field dumper (`DDEF`/`DDEFV` descriptions) |
| `IOBase.*`, `IOService.*` | file reading, tree/console output, settings |
| `AVIParser.*`, `AVIWriter.*` | AVI / OpenDML parser, rewriting of AVI files with new headers and indexes |
| `MP4Writer.*` | rewriting of MP4/MOV files with a rebuilt `moov` |
| `MP4Repair.cpp` | repair of MP4/MOV files without `moov` (H.264/HEVC from the media data) |
| `FileWriter.*` | sequential file writer with a background thread (used by the AVI and MP4 writers) |
| `MOVParser.*`, `MOVParserBoxes.cpp` | QuickTime/MP4/HEIF atom tree and ISO BMFF box decoders |
| `MPGParser.*`, `Bitstream.*`, `ID3Parser.*` | MPEG program/transport streams, bit reader, ID3 tags |
| `MKVParser.*`, `ASFParser.*`, `RMFParser.*` | Matroska, ASF, RealMedia |
| `MXFParser.*`, `FLVParser.*`, `OGGParser.*`, `FLACParser.*` | MXF, FLV, Ogg, FLAC |
| `ESParser.*`, `IVFParser.*` | raw video elementary streams, IVF |
| `RIFFParser.*`, `RIFFSpecParser.*` | generic RIFF and the RIFF-based formats (WAV, W64, MIDI, AIFF, CAF, ...) |
| `CodecCommon.*`, `CodecNames.*` | bit/byte readers, CRCs, start codes, codec and FourCC name tables, result model |
| `CodecVideo.*`, `CodecH26x.*`, `CodecAV1.*`, `CodecVPx.*`, `CodecMpegVideo.*`, `CodecVC1.*`, `CodecProVideo.*` | video codec decoders and stream analysis |
| `CodecAudio.*`, `CodecAAC.cpp`, `CodecAacRaw.cpp`, `CodecMPA.cpp`, `CodecAC3.cpp`, `CodecDTS.cpp`, `CodecXiph.cpp` | audio codec decoders and stream analysis |

Source files are UTF-8 (without BOM) with CRLF line endings.

## Status

AVIMaster started in 2004 as a tool to inspect and repair AVI files. The code is published because parts
of it may be useful to other developers, not as a polished product. Version 2.0.0 (2026) brought all
parsers up to date and added the shared codec analysis; see "What's new in 2.0.0" above.
