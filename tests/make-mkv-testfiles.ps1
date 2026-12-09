# Generates small synthetic Matroska/WebM files for testing the MKV parser of AVIMaster.
# The files have a valid EBML structure (unless stated otherwise), the media data is dummy content.
#
#   powershell -ExecutionPolicy Bypass -File tests\make-mkv-testfiles.ps1 [-OutDir build\testfiles\mkv]
#
#   hevc_hdr10.mkv          HEVC 3840x2160 with Colour + MasteringMetadata (HDR10, PQ, BT.2020), hvcC, BlockAdditionMapping
#                           with Dolby Vision 'dvcC', FieldOrder, FlagOriginal & Co., LanguageBCP47, Projection,
#                           SimpleBlocks (key/non-key, B-frame order), a BlockGroup, correct SeekHead and Cues
#   avc_aac_opus_vorbis.mkv AVC (avcC with SPS 1920x1080) + HE-AAC (CodecPrivate before CodecID) + Opus 5.1 + Vorbis,
#                           Xiph, EBML and fixed-size lacing, Chapters with ChapterSkipType and EditionDisplay,
#                           Tags with TagLanguageBCP47
#   codecs.mkv              AV1, VP9, FLAC, MS/VFW, MS/ACM, MPEG-2, ASS, Theora CodecPrivates, UncompressedFourCC,
#                           ContentEncryption with ContentEncAESSettings
#   webm_errors.webm        WebM with forbidden A_AAC, wrong CueClusterPosition, wrong SeekPosition, wrong Duration,
#                           audio timecode going backwards, keyframe timecode going backwards
#   hostile_lacing.mkv      bogus lace counts/sizes, negative EBML lace delta, truncated/invalid block headers,
#                           undefined track, invalid float size, invalid SeekID size, 40 clusters (untraced scan)
#   hostile_bigprivate.mkv  17 MB CodecPrivate (above the 16 MB decode cap)
#   hostile_bogussize.mkv   CodecPrivate declaring 32 MB in a 100 byte file
#   hostile_truncated.mkv   hevc_hdr10.mkv cut in the middle of a block
#   live.webm               live WebM: Segment and Clusters with unknown size (8 byte and 1 byte), no Duration
#   live_cues_chained.webm  live WebM with Cues after unknown-size Clusters, followed by a second (chained) Segment
#   crc.mkv                 CRC-32 elements in EBML header, Info, Tracks, Tags, Tag and Clusters; one wrong CRC,
#                           one CRC-32 that is not the first child
#   headerstrip.mkv         header stripping (MP3 FF FB, AVC 00 00), zlib compressed text track
#   blockadd_subs.mkv       HDR10+ ITU-T T.35 BlockAdditions (mapped via BlockAdditionMapping and unmapped), alpha,
#                           SRT/ASS/WebVTT/D_WEBVTT subtitles with BlockDuration, PGS
#   encrypted.webm          encrypted WebM (AES-CTR): clear, encrypted, partitioned and malformed frames
#   tags_attach.mkv         TargetTypes, official/unofficial/nested tags, mkvmerge statistics tags (track 1 correct,
#                           track 2 wrong), attachments: JPEG cover, TTF, OTF, wrong MIME type, portrait cover_land
#   hostile_deepnest.mkv    100 nested ChapterAtoms, SimpleTags and BlockAdditions/BlockMores
#   hostile_unknown.mkv     unknown-size BlockGroups, 100 nested unknown-size masters, unknown-size SimpleBlock,
#                           file ends inside an unknown-size Cluster
#   hostile_crc_huge.mkv    CRC-32 in a Cluster declaring 4 GB in a small file
#   ([MkvGen]::HostileCrcBig() builds a Cluster above the 64 MB CRC cap; not written by default)

param([string]$OutDir = (Join-Path $PSScriptRoot '..\build\testfiles\mkv'))

$source = @'
using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Text;

public static class MkvGen
{
	// ---- EBML helpers ----
	static byte[] Cat(params byte[][] parts) { var l = new List<byte>(); foreach (var p in parts) l.AddRange(p); return l.ToArray(); }
	static byte[] Cat(IEnumerable<byte[]> parts) { return Cat(parts.ToArray()); }
	static byte[] Id(uint id)
	{
		if (id >= 0x1000000) return new byte[] { (byte)(id >> 24), (byte)(id >> 16), (byte)(id >> 8), (byte)id };
		if (id >= 0x10000) return new byte[] { (byte)(id >> 16), (byte)(id >> 8), (byte)id };
		if (id >= 0x100) return new byte[] { (byte)(id >> 8), (byte)id };
		return new byte[] { (byte)id };
	}
	static byte[] VintLen(ulong v, int len) { var b = new byte[len]; for (int i = len - 1; i >= 0; i--) { b[i] = (byte)v; v >>= 8; } b[0] |= (byte)(0x80 >> (len - 1)); return b; }
	static byte[] Vint(ulong v) { for (int len = 1; len <= 8; len++) if (v < (1UL << (7 * len)) - 1) return VintLen(v, len); throw new Exception("vint"); }
	static byte[] SVint(long d) { for (int len = 1; len <= 8; len++) { long bias = (1L << (7 * len - 1)) - 1; if (d >= -bias && d <= bias) return VintLen((ulong)(d + bias), len); } throw new Exception("svint"); }
	static byte[] El(uint id, params byte[][] parts) { var p = Cat(parts); return Cat(Id(id), Vint((ulong)p.Length), p); }
	static byte[] U(uint id, ulong v) { var l = new List<byte>(); do { l.Insert(0, (byte)v); v >>= 8; } while (v != 0); return El(id, l.ToArray()); }
	static byte[] U4(uint id, ulong v) { return El(id, new byte[] { (byte)(v >> 24), (byte)(v >> 16), (byte)(v >> 8), (byte)v }); }
	static byte[] SI(uint id, long v) { int n = 1; while (n < 8 && (v < -(1L << (8 * n - 1)) || v >= (1L << (8 * n - 1)))) n++; var b = new byte[n]; for (int i = n - 1; i >= 0; i--) { b[i] = (byte)v; v >>= 8; } return El(id, b); }
	static byte[] S(uint id, string s) { return El(id, Encoding.UTF8.GetBytes(s)); }
	static byte[] F4(uint id, float f) { var b = BitConverter.GetBytes(f); Array.Reverse(b); return El(id, b); }
	static byte[] F8(uint id, double d) { var b = BitConverter.GetBytes(d); Array.Reverse(b); return El(id, b); }
	static byte[] Bin(uint id, byte[] b) { return El(id, b); }
	static byte[] Asc(string s) { return Encoding.ASCII.GetBytes(s); }
	static byte[] Utf8(string s) { return Encoding.UTF8.GetBytes(s); }
	static byte[] LE16(int v) { return new byte[] { (byte)v, (byte)(v >> 8) }; }
	static byte[] LE32(long v) { return new byte[] { (byte)v, (byte)(v >> 8), (byte)(v >> 16), (byte)(v >> 24) }; }
	static byte[] BE16(int v) { return new byte[] { (byte)(v >> 8), (byte)v }; }
	static byte[] BE24(int v) { return new byte[] { (byte)(v >> 16), (byte)(v >> 8), (byte)v }; }
	static byte[] Fill(int n, byte b) { var r = new byte[n]; for (int i = 0; i < n; i++) r[i] = b; return r; }
	static byte[] Hex(string s) { s = s.Replace(" ", ""); var b = new byte[s.Length / 2]; for (int i = 0; i < b.Length; i++) b[i] = Convert.ToByte(s.Substring(2 * i, 2), 16); return b; }

	class BitWriter
	{
		List<byte> b = new List<byte>(); int cur = 0, n = 0;
		public void Put(int bits, long v) { for (int i = bits - 1; i >= 0; i--) { cur = (cur << 1) | (int)((v >> i) & 1); if (++n == 8) { b.Add((byte)cur); cur = 0; n = 0; } } }
		public void UE(long v) { long x = v + 1; int len = 0; while ((x >> len) > 1) len++; Put(len, 0); Put(len + 1, x); }
		public void Trailing() { Put(1, 1); while (n != 0) Put(1, 0); }
		public byte[] Bytes() { while (n != 0) Put(1, 0); return b.ToArray(); }
	}
	static byte[] EmulationPrevention(byte[] r)
	{
		var o = new List<byte>(); int zeros = 0;
		foreach (var x in r) { if (zeros >= 2 && x <= 3) { o.Add(3); zeros = 0; } o.Add(x); zeros = (x == 0) ? zeros + 1 : 0; }
		return o.ToArray();
	}

	// ---- element IDs ----
	const uint EBML = 0x1A45DFA3, Segment = 0x18538067, SeekHeadId = 0x114D9B74, Seek = 0x4DBB, SeekID = 0x53AB, SeekPosition = 0x53AC;
	const uint Info = 0x1549A966, Tracks = 0x1654AE6B, ClusterId = 0x1F43B675, CuesId = 0x1C53BB6B, Chapters = 0x1043A770, Tags = 0x1254C367;
	const uint TrackEntry = 0xAE, CodecID = 0x86, CodecPrivate = 0x63A2;

	// ---- structure helpers ----
	static byte[] Header(string docType)
	{
		return El(EBML, U(0x4286, 1), U(0x42F7, 1), U(0x42F2, 4), U(0x42F3, 8), S(0x4282, docType), U(0x4287, 4), U(0x4285, 2));
	}
	static byte[] InfoEl(double duration) { return El(Info, U(0x2AD7B1, 1000000), F8(0x4489, duration), S(0x4D80, "AVIMaster test"), S(0x5741, "make-mkv-testfiles.ps1")); }
	static byte[] BlockBody(int track, int rel, byte flags, int lacing, byte[][] frames)
	{
		var h = new List<byte>();
		h.AddRange(Vint((ulong)track)); h.Add((byte)(rel >> 8)); h.Add((byte)rel); h.Add((byte)(flags | (lacing << 1)));
		if (lacing != 0) {
			h.Add((byte)(frames.Length - 1));
			if (lacing == 1) for (int i = 0; i < frames.Length - 1; i++) { int s = frames[i].Length; while (s >= 255) { h.Add(255); s -= 255; } h.Add((byte)s); }
			if (lacing == 3) { h.AddRange(Vint((ulong)frames[0].Length)); for (int i = 1; i < frames.Length - 1; i++) h.AddRange(SVint(frames[i].Length - frames[i - 1].Length)); }
		}
		return Cat(h.ToArray(), Cat(frames));
	}
	static byte[] SB(int track, int rel, bool key, int lacing, params byte[][] frames) { return El(0xA3, BlockBody(track, rel, (byte)(key ? 0x80 : 0), lacing, frames)); }
	static byte[] SB(int track, int rel, bool key, int size) { return SB(track, rel, key, 0, Fill(size, (byte)(0x10 + track))); }
	static byte[] Raw(uint id, byte[] body) { return El(id, body); }
	static byte[] ClusterEl(long tc, params byte[][] blocks) { return El(ClusterId, U(0xE7, (ulong)tc), Cat(blocks)); }
	class Cue { public long Time; public int Track; public int Cluster; public long Bias; public Cue(long t, int tr, int c, long b) { Time = t; Track = tr; Cluster = c; Bias = b; } }
	static byte[] SeekEntry(uint id, long pos) { return El(Seek, Bin(SeekID, Id(id)), U4(SeekPosition, (ulong)pos)); }
	static byte[] SegmentEl(byte[] info, byte[] tracks, byte[] extra, List<byte[]> clusters, List<Cue> cues, long seekInfoBias)
	{
		Func<long, long, long, byte[]> seekHead = (pi, pt, pc) => El(SeekHeadId, SeekEntry(Info, pi), SeekEntry(Tracks, pt), SeekEntry(CuesId, pc));
		long pos = seekHead(0, 0, 0).Length;
		long pInfo = pos; pos += info.Length;
		long pTracks = pos; pos += tracks.Length;
		pos += extra.Length;
		var cl = new List<long>();
		foreach (var c in clusters) { cl.Add(pos); pos += c.Length; }
		long pCues = pos;
		var cuesEl = El(CuesId, Cat(cues.Select(c => El(0xBB, U(0xB3, (ulong)c.Time), El(0xB7, U(0xF7, (ulong)c.Track), U4(0xF1, (ulong)(cl[c.Cluster] + c.Bias)))))));
		return El(Segment, seekHead(pInfo + seekInfoBias, pTracks, pCues), info, tracks, extra, Cat(clusters), cuesEl);
	}

	// ---- codec configuration records ----
	static byte[] H264SPS()
	{
		var w = new BitWriter();
		w.Put(8, 100); w.Put(8, 0); w.Put(8, 40); w.UE(0); // profile High, constraints, level 4.0, sps id
		w.UE(1); w.UE(0); w.UE(0); w.Put(1, 0); w.Put(1, 0); // chroma 4:2:0, bit depth 8/8, no scaling matrix
		w.UE(0); w.UE(0); w.UE(2); // log2_max_frame_num_minus4, poc type 0, log2_max_poc_lsb_minus4
		w.UE(4); w.Put(1, 0); w.UE(119); w.UE(67); // 4 ref frames, 120x68 MBs
		w.Put(1, 1); w.Put(1, 1); // frame_mbs_only, direct_8x8
		w.Put(1, 1); w.UE(0); w.UE(0); w.UE(0); w.UE(4); // cropping bottom 4*2 -> 1080
		w.Put(1, 1); w.Put(1, 1); w.Put(8, 1); // VUI, aspect_ratio_info, idc 1 (1:1)
		w.Put(1, 0); w.Put(1, 0); w.Put(1, 0); w.Put(1, 0); w.Put(1, 0); w.Put(1, 0); w.Put(1, 0); w.Put(1, 0); // rest of VUI flags off
		w.Trailing();
		return Cat(new byte[] { 0x67 }, EmulationPrevention(w.Bytes()));
	}
	static byte[] AvcC()
	{
		var sps = H264SPS(); var pps = Hex("68EBE3CB22C0");
		return Cat(new byte[] { 1, 100, 0, 40, 0xFF, 0xE1 }, BE16(sps.Length), sps, new byte[] { 1 }, BE16(pps.Length), pps, new byte[] { 0xFD, 0xF8, 0xF8, 0x00 });
	}
	static byte[] HvcC()
	{
		var vps = Fill(24, 0x40); var sps = Fill(40, 0x42); var pps = Fill(7, 0x44);
		return Cat(new byte[] { 1, 0x02, 0x20, 0, 0, 0, 0x90, 0, 0, 0, 0, 0, 153, 0xF0, 0x00, 0xFC, 0xFD, 0xFA, 0xFA, 0, 0, 0x0F, 3 },
			new byte[] { 0xA0 }, BE16(1), BE16(vps.Length), vps, new byte[] { 0xA1 }, BE16(1), BE16(sps.Length), sps, new byte[] { 0xA2 }, BE16(1), BE16(pps.Length), pps);
	}
	static byte[] DvcC() { return Cat(new byte[] { 1, 0, 0x10, 0x35, 0x10 }, Fill(19, 0)); } // profile 8, level 6, RPU+BL, compatibility 1
	static byte[] HeAacAsc() { var w = new BitWriter(); w.Put(5, 5); w.Put(4, 6); w.Put(4, 2); w.Put(4, 3); w.Put(5, 2); w.Put(3, 0); return w.Bytes(); } // SBR explicit: 24 kHz core, 48 kHz ext, stereo, AAC LC
	static byte[] LcAsc() { var w = new BitWriter(); w.Put(5, 2); w.Put(4, 3); w.Put(4, 2); w.Put(3, 0); return w.Bytes(); }
	static byte[] OpusHead(int channels, int family)
	{
		var h = Cat(Asc("OpusHead"), new byte[] { 1, (byte)channels }, LE16(312), LE32(48000), LE16(-256 & 0xffff), new byte[] { (byte)family });
		if (family != 0) h = Cat(h, new byte[] { 4, 2, 0, 4, 1, 2, 3, 5 });
		return h;
	}
	static byte[] XiphLace(params byte[][] packets)
	{
		var h = new List<byte>(); h.Add((byte)(packets.Length - 1));
		for (int i = 0; i < packets.Length - 1; i++) { int s = packets[i].Length; while (s >= 255) { h.Add(255); s -= 255; } h.Add((byte)s); }
		return Cat(h.ToArray(), Cat(packets));
	}
	static byte[] VorbisComments(params string[] c)
	{
		var vendor = Utf8("Xiph.Org libVorbis I 20200704 (Reducing Environment)");
		var l = new List<byte[]> { LE32(vendor.Length), vendor, LE32(c.Length) };
		foreach (var s in c) { var b = Utf8(s); l.Add(LE32(b.Length)); l.Add(b); }
		return Cat(l.ToArray());
	}
	static byte[] VorbisPrivate()
	{
		var id = Cat(new byte[] { 1 }, Asc("vorbis"), LE32(0), new byte[] { 2 }, LE32(44100), LE32(0), LE32(128000), LE32(0), new byte[] { 0xB8, 1 });
		var comment = Cat(new byte[] { 3 }, Asc("vorbis"), VorbisComments("TITLE=Test", "ARTIST=AVIMaster", "COMMENT=" + (char)0xE4 + (char)0xF6 + (char)0xFC), new byte[] { 1 });
		var setup = Cat(new byte[] { 5 }, Asc("vorbis"), Fill(300, 0x55));
		return XiphLace(id, comment, setup);
	}
	static byte[] TheoraPrivate()
	{
		var w = new BitWriter();
		w.Put(8, 3); w.Put(8, 2); w.Put(8, 1); w.Put(16, 40); w.Put(16, 23); w.Put(24, 640); w.Put(24, 360); w.Put(8, 0); w.Put(8, 8);
		w.Put(32, 30000); w.Put(32, 1001); w.Put(24, 1); w.Put(24, 1); w.Put(8, 0); w.Put(24, 0); w.Put(6, 48); w.Put(5, 6); w.Put(2, 0); w.Put(3, 0);
		var id = Cat(new byte[] { 0x80 }, Asc("theora"), w.Bytes());
		var comment = Cat(new byte[] { 0x81 }, Asc("theora"), VorbisComments("ENCODER=test"));
		var setup = Cat(new byte[] { 0x82 }, Asc("theora"), Fill(50, 0x33));
		return XiphLace(id, comment, setup);
	}
	static byte[] FlacPrivate()
	{
		var w = new BitWriter(); w.Put(20, 44100); w.Put(3, 1); w.Put(5, 15); w.Put(36, 441000);
		var si = Cat(BE16(4096), BE16(4096), BE24(14), BE24(12000), w.Bytes(), Fill(16, 0xAB));
		var vc = VorbisComments("TITLE=flac");
		return Cat(Asc("fLaC"), new byte[] { 0x00 }, BE24(si.Length), si, new byte[] { 0x84 }, BE24(vc.Length), vc);
	}
	static byte[] Bih() { return Cat(LE32(40), LE32(720), LE32(576), LE16(1), LE16(24), Asc("DIVX"), LE32(720 * 576 * 3), LE32(0), LE32(0), LE32(0), LE32(0)); }
	static byte[] Wfx() { return Cat(LE16(0xFFFE), LE16(6), LE32(48000), LE32(48000 * 12), LE16(12), LE16(16), LE16(22), LE16(16), LE32(0x3F), Hex("0100000000001000800000AA00389B71")); }
	static byte[] Mpeg2Seq() { return Hex("000001B3 2D0240 33 FFFFE0 18 000001B5 1448 0001 0000"); } // 720x576, 4:3, 25 fps, sequence extension Main@Main
	static byte[] Av1C() { return Cat(new byte[] { 0x81, 0x08, 0x4C, 0x00 }, Hex("0A0B0000002400000000")); } // Main, level 4.0, 10 bit 4:2:0
	static byte[] Vp9Private() { return new byte[] { 1, 1, 0, 2, 1, 31, 3, 1, 10, 4, 1, 1 }; }
	static byte[] AssHeader() { return Utf8("[Script Info]\r\nTitle: Test\r\nScriptType: v4.00+\r\nPlayResX: 1920\r\nPlayResY: 1080\r\n\r\n[V4+ Styles]\r\nFormat: Name, Fontname, Fontsize\r\nStyle: Default,Arial,20\r\n\r\n[Events]\r\nFormat: Layer, Start, End, Style, Text\r\n"); }

	static byte[] Track(int number, int type, string codec, byte[] priv, params byte[][] more)
	{
		return El(TrackEntry, U(0xD7, (ulong)number), U(0x73C5, (ulong)(0x1000 + number)), U(0x83, (ulong)type), S(CodecID, codec), priv != null ? Bin(CodecPrivate, priv) : new byte[0], Cat(more));
	}
	static byte[] Audio(double rate, int channels) { return El(0xE1, F4(0xB5, (float)rate), U(0x9F, (ulong)channels)); }
	static byte[] Video(int w, int h) { return El(0xE0, U(0xB0, (ulong)w), U(0xBA, (ulong)h)); }

	// ---- files ----
	public static byte[] HevcHdr10()
	{
		var track = El(TrackEntry, U(0xD7, 1), U(0x73C5, 0x1234), U(0x83, 1), U(0x88, 1), U(0x9C, 0),
			U(0x55AB, 0), U(0x55AC, 0), U(0x55AD, 0), U(0x55AE, 1), U(0x55AF, 0),
			S(0x22B59C, "eng"), S(0x22B59D, "en-US"), S(CodecID, "V_MPEGH/ISO/HEVC"), Bin(CodecPrivate, HvcC()), U(0x23E383, 40000000),
			El(0x41E4, U(0x41F0, 2), S(0x41A4, "Dolby Vision configuration"), U(0x41E7, 0x64766343), Bin(0x41ED, DvcC())),
			El(0xE0, U(0xB0, 3840), U(0xBA, 2160), U(0x9A, 2), U(0x9D, 0),
				El(0x55B0, U(0x55B1, 9), U(0x55B2, 10), U(0x55B3, 1), U(0x55B4, 1), U(0x55B7, 1), U(0x55B8, 2), U(0x55B9, 1), U(0x55BA, 16), U(0x55BB, 9), U(0x55BC, 1000), U(0x55BD, 400),
					El(0x55D0, F4(0x55D1, 0.708f), F4(0x55D2, 0.292f), F4(0x55D3, 0.170f), F4(0x55D4, 0.797f), F4(0x55D5, 0.131f), F4(0x55D6, 0.046f),
						F4(0x55D7, 0.3127f), F4(0x55D8, 0.3290f), F8(0x55D9, 1000.0), F4(0x55DA, 0.0001f))),
				El(0x7670, U(0x7671, 1), Bin(0x7672, Fill(20, 0)), F4(0x7673, 90.0f), F4(0x7674, -10.5f), F4(0x7675, 0.0f))));
		var tracks = El(Tracks, track);
		var clusters = new List<byte[]> {
			ClusterEl(0, SB(1, 0, true, 500), SB(1, 80, false, 200), SB(1, 40, false, 60), SB(1, 160, false, 210), SB(1, 120, false, 70)),
			ClusterEl(200, SB(1, 0, true, 480), El(0xA0, El(0xA1, BlockBody(1, 80, 0, 0, new[] { Fill(150, 0x22) })), SI(0xFB, -80), U(0x9B, 40)),
				SB(1, 40, false, 55), SB(1, 160, false, 190), SB(1, 120, false, 65))
		};
		var cues = new List<Cue> { new Cue(0, 1, 0, 0), new Cue(200, 1, 1, 0) };
		return Cat(Header("matroska"), SegmentEl(InfoEl(400.0), tracks, new byte[0], clusters, cues, 0));
	}

	public static byte[] AvcAacOpusVorbis()
	{
		var tracks = El(Tracks,
			El(TrackEntry, U(0xD7, 1), U(0x73C5, 1), U(0x83, 1), S(CodecID, "V_MPEG4/ISO/AVC"), Bin(CodecPrivate, AvcC()), U(0x23E383, 41708333),
				El(0xE0, U(0xB0, 1920), U(0xBA, 1080), U(0x9A, 1), U(0x9D, 1))),
			El(TrackEntry, U(0xD7, 2), U(0x73C5, 2), U(0x83, 2), Bin(CodecPrivate, HeAacAsc()), S(CodecID, "A_AAC"), U(0x23E383, 42666667), S(0x22B59D, "de-DE"),
				El(0xE1, F4(0xB5, 24000.0f), F8(0x78B5, 48000.0), U(0x9F, 2), U(0x52F1, 0))),
			Track(3, 2, "A_OPUS", OpusHead(6, 1), U(0x56AA, 6500000), U(0x56BB, 80000000), U(0x23E383, 20000000), Audio(48000, 6)),
			Track(4, 2, "A_VORBIS", VorbisPrivate(), Audio(44100, 2)));
		var chapters = El(Chapters, El(0x45B9, U(0x45BC, 77), U(0x45DB, 1),
			El(0x4520, S(0x4521, "Director's Cut"), S(0x45E4, "en")),
			El(0xB6, U(0x73C4, 1), U(0x91, 0), U(0x92, 500000000), U(0x4588, 1), El(0x80, S(0x85, "Intro"), S(0x437C, "eng"), S(0x437D, "en"))),
			El(0xB6, U(0x73C4, 2), U(0x91, 500000000), U(0x92, 1000000000), U(0x4588, 6), El(0x80, S(0x85, "Werbung"), S(0x437D, "de-DE")))));
		var tags = El(Tags, El(0x7373, El(0x63C0, U(0x68CA, 50)), El(0x67C8, S(0x45A3, "TITLE"), S(0x447A, "eng"), S(0x447B, "en-US"), S(0x4487, "Test title"))));
		var clusters = new List<byte[]> {
			ClusterEl(0,
				SB(1, 0, true, 400),
				SB(2, 0, true, 1, Fill(10, 0x21), Fill(300, 0x22), Fill(7, 0x23)),
				SB(3, 0, true, 3, Fill(100, 0x31), Fill(80, 0x32), Fill(120, 0x33), Fill(90, 0x34)),
				SB(4, 0, true, 2, Fill(50, 0x41), Fill(50, 0x42), Fill(50, 0x43)),
				SB(1, 42, false, 100),
				SB(2, 128, true, 120),
				SB(3, 80, true, 90)),
			ClusterEl(1000, SB(1, 0, true, 380), SB(2, 0, true, 120), SB(3, 0, true, 95), SB(4, 0, true, 60))
		};
		var cues = new List<Cue> { new Cue(0, 1, 0, 0), new Cue(1000, 1, 1, 0) };
		return Cat(Header("matroska"), SegmentEl(InfoEl(1043.0), tracks, Cat(chapters, tags), clusters, cues, 0));
	}

	public static byte[] Codecs()
	{
		var enc = El(0x6D80, El(0x6240, U(0x5031, 0), U(0x5032, 1), U(0x5033, 1), El(0x5035, U(0x47E1, 5), Bin(0x47E2, Fill(16, 0x77)), El(0x47E7, U(0x47E8, 1)))));
		var tracks = El(Tracks,
			Track(1, 1, "V_AV1", Av1C(), Video(1920, 1080)),
			Track(2, 1, "V_VP9", Vp9Private(), Video(1280, 720)),
			Track(3, 2, "A_FLAC", FlacPrivate(), Audio(44100, 2)),
			Track(4, 1, "V_MS/VFW/FOURCC", Bih(), Video(720, 576)),
			Track(5, 2, "A_MS/ACM", Wfx(), Audio(48000, 6)),
			Track(6, 1, "V_MPEG2", Mpeg2Seq(), Video(720, 576)),
			Track(7, 0x11, "S_TEXT/ASS", AssHeader()),
			Track(8, 1, "V_THEORA", TheoraPrivate(), Video(640, 360)),
			Track(9, 1, "V_UNCOMPRESSED", null, El(0xE0, U(0xB0, 16), U(0xBA, 16), Bin(0x2EB524, Asc("UYVY")))),
			Track(10, 2, "A_PCM/INT/LIT", null, Audio(48000, 2), enc));
		var clusters = new List<byte[]> { ClusterEl(0, SB(1, 0, true, 100), SB(2, 0, true, 100), SB(3, 0, true, 100), SB(4, 0, true, 100), SB(5, 0, true, 100),
			SB(6, 0, true, 100), SB(7, 0, true, 20), SB(8, 0, true, 100), SB(9, 0, true, 512), SB(10, 0, true, 100)) };
		var cues = new List<Cue> { new Cue(0, 1, 0, 0) };
		return Cat(Header("matroska"), SegmentEl(InfoEl(40.0), tracks, new byte[0], clusters, cues, 0));
	}

	public static byte[] WebmErrors()
	{
		var tracks = El(Tracks,
			Track(1, 1, "V_VP9", Vp9Private(), U(0x23E383, 40000000), Video(1280, 720)),
			Track(2, 2, "A_AAC", LcAsc(), U(0x23E383, 21333333), Audio(48000, 2)),
			Track(3, 2, "A_OPUS", OpusHead(2, 0), U(0x23E383, 20000000), Audio(48000, 2)));
		var clusters = new List<byte[]> {
			ClusterEl(0, SB(1, 0, true, 300), SB(2, 0, true, 50), SB(2, 21, true, 50), SB(2, 10, true, 50), SB(3, 0, true, 40), SB(1, 40, false, 80)),
			ClusterEl(100, SB(1, 0, true, 290), SB(1, -50, true, 280), SB(2, 0, true, 50), SB(3, 0, true, 40))
		};
		var cues = new List<Cue> { new Cue(0, 1, 0, 0), new Cue(100, 1, 1, 5) };
		return Cat(Header("webm"), SegmentEl(InfoEl(10000.0), tracks, new byte[0], clusters, cues, 3));
	}

	public static byte[] HostileLacing()
	{
		var hostile = new List<byte[]> {
			Raw(0xA3, Hex("81 0000 82 FE 0102030405")),                // Xiph, 255 frames, 5 data bytes
			Raw(0xA3, Cat(Hex("81 0001 82 01 FFFF64"), Fill(10, 1))),  // Xiph sizes exceed the block
			Raw(0xA3, Cat(Hex("81 0002 86 02 8A"), SVint(-50), Fill(40, 2))), // EBML lacing, negative size
			Raw(0xA3, Cat(Hex("81 0003 84 02"), Fill(10, 3))),         // fixed-size lacing, 10 bytes / 3 frames
			Raw(0xA3, Hex("81 00")),                                   // truncated header
			Raw(0xA3, Hex("00 000080")),                               // invalid track number vint
			Raw(0xA3, Cat(Hex("89 0004 80"), Fill(10, 4))),            // undefined track
			Raw(0xA3, Hex("81 0005 82")),                              // lacing without lace count
			Raw(0xA3, Hex("81 0006 86 01 00 0102")),                   // EBML lacing, invalid vint
			Raw(0xA3, Hex("81 0007 82 01 FFFFFF")),                    // Xiph lace size runs to the end
			Raw(0xA3, Cat(Hex("81 0008 86 03 4000"), SVint(5), SVint(-20000), Fill(8, 5))), // EBML: 0, 5, negative
			El(0xA0, Raw(0xA1, Cat(Hex("81 0009 06 FF"), Fill(3, 6))), SI(0xFB, -1)) // Block in BlockGroup, EBML 256 frames
		};
		var tracks = El(Tracks, Track(1, 2, "A_PCM/INT/LIT", null, Audio(48000, 2)), Track(2, 1, "V_UNKNOWN", null, Video(16, 16)));
		var normal = new List<byte[]>(); for (int i = 0; i < 30; i++) normal.Add(SB(1, 10 + i, true, 20));
		var clusters = new List<byte[]> { ClusterEl(0, Cat(hostile), Cat(normal), Cat(hostile)) };
		for (int c = 1; c < 40; c++) clusters.Add(ClusterEl(c * 100, SB(1, 0, true, 20), SB(2, 0, true, 30), c == 39 ? Cat(hostile) : new byte[0]));
		var info = El(Info, U(0x2AD7B1, 1000000), Raw(0x4489, Hex("010203")), S(0x4D80, "AVIMaster test"));
		var badSeek = El(SeekHeadId, El(Seek, Bin(SeekID, Hex("1549A96600 01")), U4(SeekPosition, 0)));
		var cues = new List<Cue> { new Cue(0, 1, 0, 0), new Cue(3900, 1, 39, 0) };
		return Cat(Header("matroska"), SegmentEl(info, Cat(badSeek, tracks), new byte[0], clusters, cues, 0));
	}

	public static byte[] HostileBigPrivate()
	{
		var tracks = El(Tracks, Track(1, 2, "A_AAC", Fill(17 * 1024 * 1024, 0), Audio(48000, 2)));
		var clusters = new List<byte[]> { ClusterEl(0, SB(1, 0, true, 20)) };
		return Cat(Header("matroska"), SegmentEl(InfoEl(21.0), tracks, new byte[0], clusters, new List<Cue> { new Cue(0, 1, 0, 0) }, 0));
	}

	public static byte[] HostileBogusSize()
	{
		var entry = Cat(U(0xD7, 1), U(0x83, 2), S(CodecID, "A_AAC"), Id(CodecPrivate), Hex("01 00 00 00 02 00 00 00"), Fill(20, 0x11));
		var tracks = Cat(Id(Tracks), Hex("01 FF FF FF FF FF FF FF"), Id(TrackEntry), Hex("01 FF FF FF FF FF FF FF"), entry);
		return Cat(Header("matroska"), Id(Segment), Hex("01 FF FF FF FF FF FF FF"), tracks);
	}

	// ---- round 2: unknown sizes, CRC-32, content encodings, block payloads, tags, attachments, hostile nesting ----
	static readonly byte[] UnknownSize8 = { 0x01, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };
	static byte[] ElUnknown(uint id, params byte[][] parts) { return Cat(Id(id), UnknownSize8, Cat(parts)); }
	static uint Crc32(byte[] b) { uint c = 0xFFFFFFFF; foreach (var x in b) { c ^= x; for (int k = 0; k < 8; k++) c = (c & 1) != 0 ? 0xEDB88320 ^ (c >> 1) : c >> 1; } return c ^ 0xFFFFFFFF; }
	static byte[] CrcEl(uint crc) { return El(0xBF, new byte[] { (byte)crc, (byte)(crc >> 8), (byte)(crc >> 16), (byte)(crc >> 24) }); }
	static byte[] ElCrc(uint id, bool good, params byte[][] parts) { var body = Cat(parts); uint crc = Crc32(body); if (!good) crc ^= 0x5A5A5A5A; return El(id, CrcEl(crc), body); }
	static byte[] BE32(long v) { return new byte[] { (byte)(v >> 24), (byte)(v >> 16), (byte)(v >> 8), (byte)v }; }
	static byte[] InfoNoDuration() { return El(Info, U(0x2AD7B1, 1000000), S(0x4D80, "AVIMaster test"), S(0x5741, "make-mkv-testfiles.ps1")); }
	static byte[] Vp8Key(int w, int h, int size) { return Cat(new byte[] { 0x10, 0x02, 0x00, 0x9D, 0x01, 0x2A }, LE16(w), LE16(h), Fill(size, 0x5A)); } // keyframe, show_frame
	static byte[] Vp8Inter(int size) { return Cat(new byte[] { 0x11, 0x02, 0x00 }, Fill(size, 0x5B)); }
	static byte[] Vp9Key(int size) { return Cat(Hex("82 498342 00"), Fill(size, 0x66)); } // profile 0, keyframe, show_frame, sync code
	static byte[] Vp9Inter(int size) { return Cat(Hex("86"), Fill(size, 0x67)); }
	static byte[] OpusFrame(int size, byte fill) { return Cat(new byte[] { 0xFC }, Fill(size, fill)); } // CELT 20 ms stereo
	static byte[] BG(int track, int rel, bool key, byte[] frame, ulong duration, params byte[][] more)
	{
		return El(0xA0, El(0xA1, BlockBody(track, rel, 0, 0, new[] { frame })), duration > 0 ? U(0x9B, duration) : new byte[0], key ? new byte[0] : SI(0xFB, -40), Cat(more));
	}
	static byte[] BlockMoreEl(ulong id, byte[] data, bool withId) { return El(0xA6, withId ? U(0xEE, id) : new byte[0], Bin(0xA5, data)); }
	static byte[] Hdr10PlusT35(int targetMax, int r, int g, int b, int avg)
	{
		var w = new BitWriter();
		w.Put(2, 1); w.Put(27, targetMax); w.Put(1, 0); // 1 window, no actual peak luminance
		w.Put(17, r); w.Put(17, g); w.Put(17, b); w.Put(17, avg);
		w.Put(4, 9); for (int i = 0; i < 9; i++) { w.Put(7, i * 10); w.Put(17, 100 * i); }
		w.Put(10, 0); w.Put(1, 0); w.Put(1, 0); w.Put(1, 0);
		return Cat(Hex("B5 003C 0001 04 01"), w.Bytes());
	}
	static byte[] TagEl(byte[] targets, params byte[][] simple) { return El(0x7373, El(0x63C0, targets), Cat(simple)); }
	static byte[] ST(string name, string value, params byte[][] nested) { return El(0x67C8, S(0x45A3, name), S(0x4487, value), Cat(nested)); }
	static byte[] JpegImage(int w, int h) { return Cat(Hex("FFD8 FFE0 0010 4A46494600 0101 00 0001 0001 0000"), Hex("FFDB 0004 0000"), Hex("FFC0 0011 08"), BE16(h), BE16(w), Hex("03 012200 021101 031101"), Hex("FFD9")); }
	static byte[] PngImage(int w, int h) { return Cat(Hex("89504E470D0A1A0A 0000000D 49484452"), BE32(w), BE32(h), Hex("0802000000 00000000"), Hex("0000000049454E44AE426082")); }
	static byte[] Att(string name, string mime, byte[] data, ulong uid) { return El(0x61A7, S(0x466E, name), S(0x4660, mime), Bin(0x465C, data), U(0x46AE, uid)); }

	public static byte[] LiveWebm()
	{
		var tracks = El(Tracks, Track(1, 1, "V_VP8", null, Video(320, 240)), Track(2, 2, "A_OPUS", OpusHead(2, 0), U(0x56AA, 6500000), U(0x56BB, 80000000), Audio(48000, 2)));
		var clusters = new List<byte[]>();
		for (int c = 0; c < 3; c++) {
			var body = Cat(U(0xE7, (ulong)(c * 1000)), SB(1, 0, true, 0, Vp8Key(320, 240, 200)), SB(2, 0, true, 0, OpusFrame(80, 0x33)), SB(1, 33, false, 0, Vp8Inter(60)), SB(2, 20, true, 0, OpusFrame(80, 0x34)));
			clusters.Add(c == 2 ? Cat(Id(ClusterId), new byte[] { 0xFF }, body) : ElUnknown(ClusterId, body)); // 1 byte and 8 byte unknown size
		}
		return Cat(Header("webm"), Id(Segment), UnknownSize8, InfoNoDuration(), tracks, Cat(clusters));
	}

	public static byte[] LiveCuesChained()
	{
		var tracks = El(Tracks, Track(1, 1, "V_VP8", null, Video(320, 240)));
		var info = InfoNoDuration();
		var cl0 = ElUnknown(ClusterId, U(0xE7, 0), SB(1, 0, true, 0, Vp8Key(320, 240, 100)), SB(1, 40, false, 0, Vp8Inter(50)));
		var cl1 = ElUnknown(ClusterId, U(0xE7, 80), SB(1, 0, true, 0, Vp8Key(320, 240, 100)));
		long p0 = info.Length + tracks.Length, p1 = p0 + cl0.Length;
		var cues = El(CuesId, El(0xBB, U(0xB3, 0), El(0xB7, U(0xF7, 1), U4(0xF1, (ulong)p0))), El(0xBB, U(0xB3, 80), El(0xB7, U(0xF7, 1), U4(0xF1, (ulong)p1))));
		var seg1 = Cat(Header("webm"), Id(Segment), UnknownSize8, info, tracks, cl0, cl1, cues);
		var seg2 = Cat(Header("webm"), Id(Segment), UnknownSize8, info, tracks, ElUnknown(ClusterId, U(0xE7, 0), SB(1, 0, true, 0, Vp8Key(320, 240, 90))));
		return Cat(seg1, seg2);
	}

	public static byte[] CrcFile()
	{
		var header = ElCrc(EBML, true, U(0x4286, 1), U(0x42F7, 1), U(0x42F2, 4), U(0x42F3, 8), S(0x4282, "matroska"), U(0x4287, 4), U(0x4285, 2));
		var info = ElCrc(Info, true, U(0x2AD7B1, 1000000), F8(0x4489, 120.0), S(0x4D80, "AVIMaster test"), S(0x5741, "make-mkv-testfiles.ps1"));
		var tracks = ElCrc(Tracks, true, Track(1, 2, "A_PCM/INT/LIT", null, U(0x23E383, 20000000), Audio(48000, 2)));
		var tags = ElCrc(Tags, true, ElCrc(0x7373, true, El(0x63C0, U(0x68CA, 50)), ST("TITLE", "CRC test")));
		var clusters = new List<byte[]> {
			ElCrc(ClusterId, true, U(0xE7, 0), SB(1, 0, true, 100), SB(1, 20, true, 100)),
			ElCrc(ClusterId, false, U(0xE7, 40), SB(1, 0, true, 100), SB(1, 20, true, 100)), // wrong CRC-32
			El(ClusterId, U(0xE7, 80), CrcEl(0x12345678), SB(1, 0, true, 100), SB(1, 20, true, 100)) }; // CRC-32 not the first child
		var cues = new List<Cue> { new Cue(0, 1, 0, 0), new Cue(40, 1, 1, 0), new Cue(80, 1, 2, 0) };
		return Cat(header, SegmentEl(info, tracks, tags, clusters, cues, 0));
	}

	public static byte[] HeaderStrip()
	{
		Func<int, byte[], byte[]> enc = (algo, settings) => El(0x6D80, El(0x6240, U(0x5031, 0), U(0x5032, 1), U(0x5033, 0), El(0x5034, U(0x4254, (ulong)algo), settings != null ? Bin(0x4255, settings) : new byte[0])));
		var tracks = El(Tracks,
			Track(1, 2, "A_MPEG/L3", null, Audio(44100, 2), enc(3, Hex("FFFB"))),
			Track(2, 1, "V_MPEG4/ISO/AVC", AvcC(), Video(1920, 1080), enc(3, Hex("0000"))),
			Track(3, 0x11, "S_TEXT/UTF8", null, enc(0, null)));
		var mp3 = Cat(Hex("9064"), Fill(415, 0x55)); // rest of the MPEG-1 Layer III header FF FB 90 64: 128 kbit/s, 44.1 kHz
		var avc = Cat(Hex("001A 6588"), Fill(24, 0x77), Hex("00000006 0605 02AABB80")); // NAL length 00 00 00 1A (2 bytes stripped): IDR slice, SEI
		var clusters = new List<byte[]> { ClusterEl(0, SB(1, 0, true, 0, mp3), SB(2, 0, true, 0, avc), SB(3, 0, true, 0, Hex("789C0BC9C82C0600")), SB(1, 26, true, 0, mp3)) };
		var cues = new List<Cue> { new Cue(0, 2, 0, 0) };
		return Cat(Header("matroska"), SegmentEl(InfoEl(52.0), tracks, new byte[0], clusters, cues, 0));
	}

	public static byte[] BlockAddSubs()
	{
		var tracks = El(Tracks,
			Track(1, 1, "V_VP9", Vp9Private(), Video(1920, 1080), El(0x41E4, U(0x41F0, 4), S(0x41A4, "hdr10plus"), U(0x41E7, 4))),
			Track(2, 1, "V_VP9", Vp9Private(), Video(640, 360)),
			Track(3, 0x11, "S_TEXT/UTF8", null),
			Track(4, 0x11, "S_TEXT/ASS", AssHeader()),
			Track(5, 0x11, "S_TEXT/WEBVTT", null),
			Track(6, 0x11, "D_WEBVTT/SUBTITLES", null),
			Track(7, 0x11, "S_HDMV/PGS", null));
		var c0 = new List<byte[]>();
		for (int i = 0; i < 4; i++)
			c0.Add(BG(1, i * 40, i == 0, i == 0 ? Vp9Key(100) : Vp9Inter(50), 0, El(0x75A1, BlockMoreEl(4, Hdr10PlusT35(400 + i, 1000, 900, 800, 300), true))));
		c0.Add(BG(2, 0, true, Vp9Key(80), 0, El(0x75A1, BlockMoreEl(4, Hdr10PlusT35(1000, 4000, 3000, 2000, 500), true), BlockMoreEl(1, Fill(30, 0xAA), false))));
		var texts = new[] { "Hello\r\nWorld", "Second subtitle", "Dritte Zeile mit \u00e4\u00f6\u00fc\u00df", "Four", "Five", "Six", "Seven", "Eight", "Nine", "Ten", "Eleven (not shown)", "Twelve (not shown)" };
		for (int i = 0; i < texts.Length; i++)
			c0.Add(BG(3, 200 + i * 100, true, Utf8(texts[i]), 80));
		c0.Add(BG(4, 300, true, Utf8("1,0,Default,,0,0,0,,{\\i1}Italic{\\i0} text\\NSecond line"), 150));
		c0.Add(BG(4, 500, true, Utf8("2,0,Default,Speaker,0,0,0,,Plain ASS text"), 100));
		c0.Add(BG(5, 400, true, Utf8("WebVTT cue text\nline two"), 120));
		c0.Add(BG(6, 600, true, Utf8("cue-1\nline:0 align:start\nOld WebM WebVTT cue"), 120));
		var pgs = Cat(new byte[] { 0x16 }, BE16(19), Fill(19, 1), new byte[] { 0x17 }, BE16(10), Fill(10, 2), new byte[] { 0x14 }, BE16(7), Fill(7, 3), new byte[] { 0x15 }, BE16(20), Fill(20, 4), new byte[] { 0x80 }, BE16(0));
		c0.Add(BG(7, 700, true, pgs, 0));
		c0.Add(BG(7, 900, true, Hex("16 0002 0000 80 0000"), 0));
		for (int i = 0; i < 6; i++) // not traced (more than 25 entries): BlockAdditions are counted by the silent scan
			c0.Add(BG(1, 160 + i * 40, false, Vp9Inter(50), 0, El(0x75A1, BlockMoreEl(4, Hdr10PlusT35(500 + i, 1000, 900, 800, 300), true))));
		var clusters = new List<byte[]> { ClusterEl(0, c0.ToArray()) };
		var cues = new List<Cue> { new Cue(0, 1, 0, 0) };
		return Cat(Header("matroska"), SegmentEl(InfoEl(1400.0), tracks, new byte[0], clusters, cues, 0));
	}

	public static byte[] EncryptedWebm()
	{
		var enc = El(0x6D80, El(0x6240, U(0x5031, 0), U(0x5032, 1), U(0x5033, 1), El(0x5035, U(0x47E1, 5), Bin(0x47E2, Fill(16, 0x42)), El(0x47E7, U(0x47E8, 1)))));
		var tracks = El(Tracks, Track(1, 1, "V_VP8", null, Video(320, 240), enc), Track(2, 2, "A_OPUS", OpusHead(2, 0), Audio(48000, 2), enc));
		var iv = Hex("0102030405060708");
		var blocks = new List<byte[]> {
			SB(1, 0, true, 0, Cat(new byte[] { 0x00 }, Vp8Key(320, 240, 50))),                                        // clear frame
			SB(1, 33, false, 0, Cat(new byte[] { 0x01 }, iv, Fill(60, 0xE1))),                                         // encrypted
			SB(1, 66, false, 0, Cat(new byte[] { 0x03 }, iv, new byte[] { 2 }, Hex("00000004 0000000A"), Fill(20, 0xE2))), // encrypted, 2 partitions
			SB(2, 0, true, 0, Cat(new byte[] { 0x01 }, iv, Fill(40, 0xE3))),
			SB(2, 20, true, 0, Cat(new byte[] { 0x00 }, OpusFrame(40, 0x33))),
			SB(1, 99, false, 0, Cat(new byte[] { 0x03 }, iv, new byte[] { 2 }, Hex("00000005 000003E8"), Fill(10, 0xE4))), // malformed: offset beyond the frame
			SB(1, 132, false, 0, Cat(new byte[] { 0x03 }, iv, new byte[] { 2 }, Hex("00000008 00000004"), Fill(10, 0xE5))), // malformed: offsets descending
			SB(1, 165, false, 0, Cat(new byte[] { 0x01 }, Hex("0102"))),                                               // malformed: IV truncated
			SB(2, 40, true, 0, Cat(new byte[] { 0x07 }, iv, Fill(10, 0xE6))),                                           // malformed: reserved bit, partition table
			SB(2, 60, true, 0, Cat(new byte[] { 0x03 }, iv, new byte[] { 255 }, Fill(8, 0xE7))) };                      // malformed: 255 partitions in a short frame
		var clusters = new List<byte[]> { ClusterEl(0, blocks.ToArray()) };
		return Cat(Header("webm"), SegmentEl(InfoEl(200.0), tracks, new byte[0], clusters, new List<Cue> { new Cue(0, 1, 0, 0) }, 0));
	}

	public static byte[] TagsAttachments()
	{
		var tracks = El(Tracks, Track(1, 2, "A_PCM/INT/LIT", null, U(0x23E383, 100000000), Audio(48000, 2)), Track(2, 2, "A_PCM/INT/LIT", null, U(0x23E383, 100000000), Audio(48000, 1)));
		var blocks = new List<byte[]>();
		for (int i = 0; i < 10; i++) blocks.Add(SB(1, i * 100, true, 100));
		for (int i = 0; i < 5; i++) blocks.Add(SB(2, i * 100, true, 50));
		var clusters = new List<byte[]> { ClusterEl(0, blocks.ToArray()) };
		var tags = El(Tags,
			TagEl(Cat(U(0x68CA, 50), S(0x63CA, "MOVIE")), ST("TITLE", "Test movie"), ST("ARTIST", "Somebody", ST("SORT_WITH", "Somebody, The")), ST("MY_CUSTOM_TAG", "x"), ST("title", "lower case")),
			TagEl(Cat(U(0x68CA, 30), S(0x63CA, "ALBUM")), ST("TITLE", "Wrong target type")),
			TagEl(U(0x68CA, 55), ST("COMMENT", "Unofficial TargetTypeValue")),
			TagEl(S(0x63CA, "CHAPTER"), ST("TITLE", "Default TargetTypeValue 50 with CHAPTER")),
			TagEl(U(0x63C5, 0x1001), ST("BPS", "8000"), ST("DURATION", "00:00:01.000000000"), ST("NUMBER_OF_FRAMES", "10"), ST("NUMBER_OF_BYTES", "1000"),
				ST("_STATISTICS_WRITING_APP", "mkvmerge v80.0"), ST("_STATISTICS_TAGS", "BPS DURATION NUMBER_OF_FRAMES NUMBER_OF_BYTES")),
			TagEl(U(0x63C5, 0x1002), ST("BPS", "800"), ST("DURATION", "00:00:00.500000000"), ST("NUMBER_OF_FRAMES", "7"), ST("NUMBER_OF_BYTES", "999")));
		var att = El(0x1941A469,
			Att("cover.jpg", "image/jpeg", JpegImage(600, 800), 1),
			Att("font.ttf", "application/x-truetype-font", Cat(Hex("00010000 000A 0080 0003 0020"), Fill(100, 0)), 2),
			Att("font2.otf", "font/otf", Cat(Asc("OTTO"), Fill(60, 0)), 3),
			Att("picture.png", "image/png", JpegImage(320, 200), 4),     // wrong MIME type
			Att("cover_land.png", "image/png", PngImage(300, 600), 5),  // portrait image as landscape cover
			Att("notes.txt", "text/plain", Utf8("Release notes\r\nLine 2\r\n"), 6));
		var cues = new List<Cue> { new Cue(0, 1, 0, 0) };
		return Cat(Header("matroska"), SegmentEl(InfoEl(1000.0), tracks, Cat(tags, att), clusters, cues, 0));
	}

	public static byte[] HostileDeepNest()
	{
		var atom = El(0xB6, U(0x73C4, 1000), U(0x91, 0));
		for (int i = 0; i < 100; i++) atom = El(0xB6, U(0x73C4, (ulong)i + 1), atom);
		var chapters = El(Chapters, El(0x45B9, atom));
		var st = El(0x67C8, S(0x45A3, "LEAF"), S(0x4487, "x"));
		for (int i = 0; i < 100; i++) st = El(0x67C8, S(0x45A3, "LEVEL"), st);
		var tags = El(Tags, El(0x7373, El(0x63C0, U(0x68CA, 50)), st));
		var tracks = El(Tracks, Track(1, 2, "A_PCM/INT/LIT", null, Audio(48000, 2)));
		var add = El(0x75A1, El(0xA6, U(0xEE, 2), Bin(0xA5, Fill(4, 1))));
		for (int i = 0; i < 100; i++) add = El(i % 2 == 0 ? 0xA6u : 0x75A1u, add);
		var clusters = new List<byte[]> { ClusterEl(0, SB(1, 0, true, 20), El(0xA0, El(0xA1, BlockBody(1, 10, 0, 0, new[] { Fill(20, 1) })), add)) };
		return Cat(Header("matroska"), SegmentEl(InfoEl(20.0), tracks, Cat(chapters, tags), clusters, new List<Cue> { new Cue(0, 1, 0, 0) }, 0));
	}

	public static byte[] HostileUnknown()
	{
		var tracks = El(Tracks, Track(1, 2, "A_PCM/INT/LIT", null, Audio(48000, 2)));
		var nest = new byte[0];
		for (int i = 0; i < 100; i++) nest = Cat(Id(i % 2 == 0 ? 0x75A1u : 0xA6u), UnknownSize8, nest); // 100 nested unknown-size masters
		var cl0 = ElUnknown(ClusterId, U(0xE7, 0), SB(1, 0, true, 20), Cat(Id(0xA0), UnknownSize8, El(0xA1, BlockBody(1, 5, 0, 0, new[] { Fill(10, 1) })), U(0x9B, 5)), SB(1, 10, true, 20));
		var cl1 = ElUnknown(ClusterId, U(0xE7, 100), Cat(Id(0xA0), UnknownSize8, El(0xA1, BlockBody(1, 0, 0, 0, new[] { Fill(10, 3) })), nest));
		var cl2 = ElUnknown(ClusterId, U(0xE7, 200), Cat(Id(0xA3), new byte[] { 0xFF }, BlockBody(1, 0, 0x80, 0, new[] { Fill(10, 2) }))); // SimpleBlock with unknown size
		var cl3 = ElUnknown(ClusterId, U(0xE7, 300), SB(1, 0, true, 0, Fill(500, 4))); // file ends inside this unknown-size cluster
		var data = Cat(Header("matroska"), Id(Segment), UnknownSize8, InfoNoDuration(), tracks, cl0, cl1, cl2, cl3);
		return data.Take(data.Length - 200).ToArray();
	}

	public static byte[] HostileCrcHuge()
	{
		var tracks = El(Tracks, Track(1, 2, "A_PCM/INT/LIT", null, Audio(48000, 2)));
		var bogus = Cat(Id(ClusterId), Hex("01 00 00 01 00 00 00 00"), CrcEl(0xDEADBEEF), U(0xE7, 0), SB(1, 0, true, 20)); // Cluster declaring 4 GB
		return Cat(Header("matroska"), Id(Segment), UnknownSize8, InfoNoDuration(), tracks, bogus);
	}

	public static byte[] HostileCrcBig()
	{
		var tracks = El(Tracks, Track(1, 2, "A_PCM/INT/LIT", null, Audio(48000, 2)));
		var cl = El(ClusterId, CrcEl(0x01020304), U(0xE7, 0), SB(1, 0, true, 65 * 1024 * 1024 + 100)); // more than 64 MB: not verified
		return Cat(Header("matroska"), Id(Segment), UnknownSize8, InfoNoDuration(), tracks, cl);
	}

	// FFmpeg style statistics tags: DURATION is the end time of the track, the last block of a track without DefaultDuration has no duration;
	// mkvmerge counts the uncompressed frame sizes of a zlib compressed track; XPM attachment (text file with an image MIME type)
	public static byte[] StatTagsFFmpeg()
	{
		var zlib = El(0x6D80, El(0x6240, El(0x5034, U(0x4254, 0))));
		var tracks = El(Tracks, Track(1, 2, "A_TTA1", null, Audio(48000, 2)), Track(2, 0x11, "S_TEXT/UTF8", null), Track(3, 0x11, "S_TEXT/UTF8", null, zlib));
		var tags = El(Tags,
			TagEl(U(0x63C5, 0x1001), ST("DURATION", "00:00:06.000000000")),
			TagEl(U(0x63C5, 0x1002), ST("DURATION", "00:00:03.270000000")),
			TagEl(U(0x63C5, 0x1003), ST("BPS", "100"), ST("DURATION", "00:00:01.000000000"), ST("NUMBER_OF_FRAMES", "1"), ST("NUMBER_OF_BYTES", "5000")));
		var att = El(0x1941A469, Att("icon.xpm", "image/x-xpixmap", Asc("/* XPM */\nstatic char *icon[] = { \"1 1 1 1\", \"a c #000000\", \"a\" };\n"), 7));
		var cl = ClusterEl(0, SB(1, 0, true, 100), SB(1, 2000, true, 100), BG(2, 2070, true, Utf8("Hello"), 1200), SB(1, 4000, true, 100), BG(3, 0, true, Fill(20, 0x78), 1000));
		return Cat(Header("matroska"), SegmentEl(InfoEl(6000.0), tracks, Cat(tags, att), new List<byte[]> { cl }, new List<Cue> { new Cue(0, 1, 0, 0) }, 0));
	}

	public static void Write(string dir)
	{
		Directory.CreateDirectory(dir);
		File.WriteAllBytes(Path.Combine(dir, "hevc_hdr10.mkv"), HevcHdr10());
		File.WriteAllBytes(Path.Combine(dir, "avc_aac_opus_vorbis.mkv"), AvcAacOpusVorbis());
		File.WriteAllBytes(Path.Combine(dir, "codecs.mkv"), Codecs());
		File.WriteAllBytes(Path.Combine(dir, "webm_errors.webm"), WebmErrors());
		File.WriteAllBytes(Path.Combine(dir, "hostile_lacing.mkv"), HostileLacing());
		File.WriteAllBytes(Path.Combine(dir, "hostile_bigprivate.mkv"), HostileBigPrivate());
		File.WriteAllBytes(Path.Combine(dir, "hostile_bogussize.mkv"), HostileBogusSize());
		var a = HevcHdr10();
		File.WriteAllBytes(Path.Combine(dir, "hostile_truncated.mkv"), a.Take(a.Length - 300).ToArray());
		File.WriteAllBytes(Path.Combine(dir, "live.webm"), LiveWebm());
		File.WriteAllBytes(Path.Combine(dir, "live_cues_chained.webm"), LiveCuesChained());
		File.WriteAllBytes(Path.Combine(dir, "crc.mkv"), CrcFile());
		File.WriteAllBytes(Path.Combine(dir, "headerstrip.mkv"), HeaderStrip());
		File.WriteAllBytes(Path.Combine(dir, "blockadd_subs.mkv"), BlockAddSubs());
		File.WriteAllBytes(Path.Combine(dir, "encrypted.webm"), EncryptedWebm());
		File.WriteAllBytes(Path.Combine(dir, "tags_attach.mkv"), TagsAttachments());
		File.WriteAllBytes(Path.Combine(dir, "hostile_deepnest.mkv"), HostileDeepNest());
		File.WriteAllBytes(Path.Combine(dir, "hostile_unknown.mkv"), HostileUnknown());
		File.WriteAllBytes(Path.Combine(dir, "hostile_crc_huge.mkv"), HostileCrcHuge());
		File.WriteAllBytes(Path.Combine(dir, "stattags_ffmpeg.mkv"), StatTagsFFmpeg());
	}
}
'@

Add-Type -TypeDefinition $source -Language CSharp
$full = [IO.Path]::GetFullPath($OutDir)
[MkvGen]::Write($full)
Get-ChildItem $full | Select-Object Name, Length | Format-Table -AutoSize
