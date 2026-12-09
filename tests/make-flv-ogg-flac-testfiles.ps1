# Generates small synthetic FLV, Ogg and native FLAC files for testing the FLV, Ogg and FLAC parsers of AVIMaster.
# The container structure is valid (unless stated otherwise), the media data is dummy content
# (FLAC frames are real CONSTANT/VERBATIM frames with correct CRC-8/CRC-16, Ogg pages have correct CRCs).
#
#   powershell -ExecutionPolicy Bypass -File tests\make-flv-ogg-flac-testfiles.ps1 [-OutDir build\testfiles\flvoggflac]
#
#   flv_avc_aac.flv            AVC (avcC with SPS 1920x1080) + AAC LC, onMetaData with keyframes object, CTS, end of sequence
#   flv_h263_mp3.flv           Sorenson H.263 + MP3, onMetaData without keyframes
#   flv_enh_hevc_opus.flv      Enhanced FLV: hvc1 (hvcC, CodedFrames with CTS, CodedFramesX, Metadata colorInfo, SequenceEnd) + Opus
#   flv_enh_av1_flac.flv       Enhanced FLV: av01 (av1C) + fLaC (STREAMINFO)
#   flv_enh_vp9_aac.flv        Enhanced FLV: vp09 (vpcC) + mp4a (AudioSpecificConfig)
#   flv_errors.flv             wrong PreviousTagSize, video timestamps backwards, audio gap, StreamID != 0, garbage between tags,
#                              header flag without audio, onMetaData duration/filesize/width/height/videodatarate/audiocodecid wrong,
#                              keyframes.filepositions pointing to an audio tag and into a tag
#   flv_hostile_*.flv          AMF nesting 100 deep, strict array count 0xFFFFFFFF, 300000 ECMA entries, AMF3 marker,
#                              DataSize beyond the file, truncated file, garbage only
#   ogg_vorbis.ogg             Vorbis with comments, valid CRCs
#   ogg_opus.opus              Opus with OpusTags
#   ogg_flac.oga               FLAC in Ogg (mapping 1.0) with VORBIS_COMMENT and real frames
#   ogg_theora_vorbis_skeleton.ogv  Skeleton 4.0 + Theora 3.2.1 + Vorbis multiplexed
#   ogg_chained.ogg            chained Vorbis -> Opus
#   ogg_speex.spx              Speex
#   ogg_errors.ogg             CRC error, page sequence gap, garbage (incl. false 'OggS') between pages, granule decreasing,
#                              continued page without packet, missing EOS
#   ogg_hostile_*.ogg          lacing beyond the end of file, 1100 BOS streams, 17 MB first packet, garbage only
#   flac_full.flac             STREAMINFO, APPLICATION, SEEKTABLE, VORBIS_COMMENT, CUESHEET, PICTURE, PADDING, 6 frames
#                              (CONSTANT and VERBATIM subframes, last frame with 16 bit block size)
#   flac_variable.flac         variable block size stream (sample numbers)
#   flac_id3.flac              ID3v2.3 in front, ID3v1 at the end
#   flac_errors.flac           CRC-16 error, missing frame, frame sample rate != STREAMINFO, wrong seek point, wrong total samples
#   flac_hostile_*.flac        block length 0xFFFFFF, comment count 0xFFFFFFFF, MIME length 0xFFFFFFF0, SEEKTABLE 19 bytes,
#                              CUESHEET with 255 tracks truncated, missing last-block flag, 120000 metadata blocks, garbage audio,
#                              truncated frame

param([string]$OutDir = (Join-Path $PSScriptRoot '..\build\testfiles\flvoggflac'))

$source = @'
using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Text;

public class BitW
{
	List<byte> b = new List<byte>(); int cur = 0, n = 0;
	public void Put(ulong v, int bits) { for (int i = bits - 1; i >= 0; i--) { cur = (cur << 1) | (int)((v >> i) & 1); n++; if (n == 8) { b.Add((byte)cur); cur = 0; n = 0; } } }
	public void Ue(uint v) { ulong x = (ulong)v + 1; int len = 0; while ((x >> (len + 1)) != 0) len++; Put(0, len); Put(x, len + 1); }
	public byte[] Bytes() { var r = new List<byte>(b); if (n > 0) r.Add((byte)(cur << (8 - n))); return r.ToArray(); }
}

public static class U
{
	public static byte[] Cat(params byte[][] parts) { var l = new List<byte>(); foreach (var p in parts) l.AddRange(p); return l.ToArray(); }
	public static byte[] Cat(IEnumerable<byte[]> parts) { return Cat(parts.ToArray()); }
	public static byte[] B(params int[] v) { return v.Select(x => (byte)x).ToArray(); }
	public static byte[] BE16(int v) { return new byte[] { (byte)(v >> 8), (byte)v }; }
	public static byte[] BE24(long v) { return new byte[] { (byte)(v >> 16), (byte)(v >> 8), (byte)v }; }
	public static byte[] BE32(long v) { return new byte[] { (byte)(v >> 24), (byte)(v >> 16), (byte)(v >> 8), (byte)v }; }
	public static byte[] BE64(ulong v) { return Cat(BE32((long)(v >> 32)), BE32((long)(v & 0xffffffff))); }
	public static byte[] LE16(int v) { return new byte[] { (byte)v, (byte)(v >> 8) }; }
	public static byte[] LE32(long v) { return new byte[] { (byte)v, (byte)(v >> 8), (byte)(v >> 16), (byte)(v >> 24) }; }
	public static byte[] LE64(long v) { return Cat(LE32(v & 0xffffffff), LE32(v >> 32)); }
	public static byte[] Asc(string s) { return Encoding.ASCII.GetBytes(s); }
	public static byte[] Utf8(string s) { return Encoding.UTF8.GetBytes(s); }
	public static byte[] Fill(int n, byte b) { var r = new byte[n]; for (int i = 0; i < n; i++) r[i] = b; return r; }
	static Random rnd = new Random(4711);
	public static byte[] Rnd(int n) { var r = new byte[n]; rnd.NextBytes(r); return r; }
	public static byte[] Hex(string s) { s = s.Replace(" ", ""); var r = new byte[s.Length / 2]; for (int i = 0; i < r.Length; i++) r[i] = Convert.ToByte(s.Substring(i * 2, 2), 16); return r; }
	public static byte[] Comments(string vendor, params string[] c) { var l = new List<byte[]> { LE32(Utf8(vendor).Length), Utf8(vendor), LE32(c.Length) }; foreach (var s in c) { l.Add(LE32(Utf8(s).Length)); l.Add(Utf8(s)); } return Cat(l); }
	// H.264 SPS: Baseline, 16x16 MBs, optional bottom cropping (in 2 pixel units)
	public static byte[] Sps(int mbw, int mbh, int cropBottom)
	{
		var w = new BitW();
		w.Put(0x67, 8); w.Put(66, 8); w.Put(0xC0, 8); w.Put(40, 8);
		w.Ue(0); w.Ue(0); w.Ue(2); w.Ue(1); w.Put(0, 1);
		w.Ue((uint)mbw - 1); w.Ue((uint)mbh - 1); w.Put(1, 1); w.Put(1, 1);
		if (cropBottom > 0) { w.Put(1, 1); w.Ue(0); w.Ue(0); w.Ue(0); w.Ue((uint)cropBottom); } else w.Put(0, 1);
		w.Put(0, 1); w.Put(1, 1);
		return w.Bytes();
	}
	public static byte[] AvcC(byte[] sps) { return Cat(B(1, 66, 0xC0, 40, 0xFF, 0xE1), BE16(sps.Length), sps, B(1), BE16(4), B(0x68, 0xCE, 0x38, 0x80)); }
	public static byte[] HvcC()
	{
		var h = Cat(B(1, 0x01), BE32(0x60000000), Hex("900000000000"), B(93), BE16(0xF000), B(0xFC, 0xFD, 0xF8, 0xF8), BE16(0), B(0x0F), B(3));
		return Cat(h, B(0xA0), BE16(1), BE16(4), Hex("40010C01"), B(0xA1), BE16(1), BE16(4), Hex("42010101"), B(0xA2), BE16(1), BE16(3), Hex("4401C1"));
	}
	public static byte[] OpusHead(int ch, int preskip) { return Cat(Asc("OpusHead"), B(1, ch), LE16(preskip), LE32(48000), LE16(0), B(0)); }
	public static byte[] StreamInfo(int minB, int maxB, int minF, int maxF, int rate, int ch, int bps, long total)
	{
		var w = new BitW();
		w.Put((ulong)minB, 16); w.Put((ulong)maxB, 16); w.Put((ulong)minF, 24); w.Put((ulong)maxF, 24);
		w.Put((ulong)rate, 20); w.Put((ulong)(ch - 1), 3); w.Put((ulong)(bps - 1), 5); w.Put((ulong)total, 36);
		return Cat(w.Bytes(), Hex("0123456789ABCDEF0123456789ABCDEF"));
	}
}

public static class Flac
{
	static byte Crc8(byte[] d, int n) { int c = 0; for (int i = 0; i < n; i++) { c ^= d[i]; for (int j = 0; j < 8; j++) c = ((c & 0x80) != 0) ? ((c << 1) ^ 0x07) & 0xff : (c << 1) & 0xff; } return (byte)c; }
	static int Crc16(byte[] d, int n) { int c = 0; for (int i = 0; i < n; i++) { c ^= d[i] << 8; for (int j = 0; j < 8; j++) c = ((c & 0x8000) != 0) ? ((c << 1) ^ 0x8005) & 0xffff : (c << 1) & 0xffff; } return c; }
	static byte[] Utf8Num(ulong v)
	{
		int total = v < 0x80 ? 1 : v < 0x800 ? 2 : v < 0x10000 ? 3 : v < 0x200000 ? 4 : v < 0x4000000 ? 5 : v < 0x80000000 ? 6 : 7;
		if (total == 1) return new byte[] { (byte)v };
		var r = new byte[total];
		r[0] = total == 7 ? (byte)0xFE : (byte)(((0xFF00 >> total) & 0xFF) | (int)(v >> (6 * (total - 1))));
		for (int k = 1; k < total; k++) r[k] = (byte)(0x80 | (int)((v >> (6 * (total - 1 - k))) & 0x3F));
		return r;
	}
	// blocking: false = fixed (frame number), true = variable (sample number); verbatim: random samples for channel 0
	public static byte[] Frame(bool variable, ulong number, int blockSize, int bsCode, int rateCode, bool verbatim, int v0, int v1)
	{
		var h = new List<byte> { 0xFF, (byte)(variable ? 0xF9 : 0xF8), (byte)((bsCode << 4) | rateCode), (byte)((1 << 4) | (4 << 1)) };
		h.AddRange(Utf8Num(number));
		if (bsCode == 6) h.Add((byte)(blockSize - 1));
		if (bsCode == 7) h.AddRange(U.BE16(blockSize - 1));
		var ha = h.ToArray();
		h.Add(Crc8(ha, ha.Length));
		var w = new BitW();
		if (verbatim) { w.Put(0x02, 8); var r = U.Rnd(blockSize * 2); for (int i = 0; i < blockSize; i++) w.Put((ulong)((r[2 * i] << 8) | r[2 * i + 1]), 16); }
		else { w.Put(0, 8); w.Put((ulong)(v0 & 0xFFFF), 16); }
		w.Put(0, 8); w.Put((ulong)(v1 & 0xFFFF), 16);
		var f = U.Cat(h.ToArray(), w.Bytes());
		return U.Cat(f, U.BE16(Crc16(f, f.Length)));
	}
	public static byte[] Block(int type, bool last, byte[] data) { return U.Cat(U.B((last ? 0x80 : 0) | type), U.BE24(data.Length), data); }
	public static byte[] Block(int type, bool last, int len, byte[] data) { return U.Cat(U.B((last ? 0x80 : 0) | type), U.BE24(len), data); }
	public static List<byte[]> Frames6()
	{
		var l = new List<byte[]>();
		for (int i = 0; i < 5; i++) l.Add(Frame(false, (ulong)i, 4096, 12, 9, i == 2, 100 * i, -100 * i));
		l.Add(Frame(false, 5, 1276, 7, 9, false, 7, 8));
		return l;
	}
	static byte[] Picture() { var png = U.Cat(U.Hex("89504E470D0A1A0A"), U.Rnd(40)); return U.Cat(U.BE32(3), U.BE32(9), U.Asc("image/png"), U.BE32(5), U.Asc("Cover"), U.BE32(1), U.BE32(1), U.BE32(24), U.BE32(0), U.BE32(png.Length), png); }
	static byte[] CueSheet(long total)
	{
		var t1 = U.Cat(U.BE64(0), U.B(1), U.Asc("DEA123456789"), U.B(0), U.Fill(13, 0), U.B(1), U.BE64(0), U.B(1), U.Fill(3, 0));
		var t2 = U.Cat(U.BE64((ulong)total), U.B(170), U.Fill(12, 0), U.B(0), U.Fill(13, 0), U.B(0));
		var cat = U.Cat(U.Asc("1234567890123"), U.Fill(128 - 13, 0));
		return U.Cat(cat, U.BE64(88200), U.B(0x80), U.Fill(258, 0), U.B(2), t1, t2);
	}
	public static byte[] Comment() { return U.Comments("reference libFLAC 1.4.3 20230623", "TITLE=Test \u00e4\u00f6\u00fc", "ARTIST=AVIMaster", "NoEqualsSign"); }
	public static byte[] File(List<byte[]> frames, long total, long seekOffsetDelta, bool withAll)
	{
		var sizes = frames.Select(f => f.Length).ToList();
		var si = U.StreamInfo(4096, 4096, sizes.Min(), sizes.Max(), 44100, 2, 16, total);
		long off3 = frames.Take(3).Sum(f => (long)f.Length) + seekOffsetDelta;
		var seek = U.Cat(U.BE64(0), U.BE64(0), U.BE16(4096), U.BE64(12288), U.BE64((ulong)off3), U.BE16(4096), U.BE64(0xFFFFFFFFFFFFFFFF), U.BE64(0), U.BE16(0));
		var blocks = new List<byte[]> { U.Asc("fLaC"), Block(0, !withAll, si) };
		if (withAll)
		{
			blocks.Add(Block(2, false, U.Cat(U.Asc("riff"), U.Asc("LIST....INFO"))));
			blocks.Add(Block(3, false, seek));
			blocks.Add(Block(4, false, Comment()));
			blocks.Add(Block(5, false, CueSheet(total)));
			blocks.Add(Block(6, false, Picture()));
			blocks.Add(Block(1, true, new byte[100]));
		}
		blocks.AddRange(frames);
		return U.Cat(blocks);
	}
	public static byte[] Variable()
	{
		var f = new List<byte[]> { Frame(true, 0, 4096, 12, 9, false, 1, 2), Frame(true, 4096, 2048, 11, 9, false, 3, 4), Frame(true, 6144, 1152, 3, 9, false, 5, 6), Frame(true, 7296, 4096, 12, 9, false, 7, 8) };
		var si = U.StreamInfo(1152, 4096, f.Min(x => x.Length), f.Max(x => x.Length), 44100, 2, 16, 11392);
		return U.Cat(U.Asc("fLaC"), Block(0, false, si), Block(4, true, Comment()), U.Cat(f));
	}
	public static void Write(string dir)
	{
		var frames = Frames6();
		long total = 5 * 4096 + 1276;
		System.IO.File.WriteAllBytes(Path.Combine(dir, "flac_full.flac"), File(frames, total, 0, true));
		System.IO.File.WriteAllBytes(Path.Combine(dir, "flac_variable.flac"), Variable());
		var tit2 = U.Cat(U.Asc("TIT2"), U.BE32(6), U.B(0, 0), U.B(0), U.Asc("Title"));
		var id3 = U.Cat(U.Asc("ID3"), U.B(3, 0, 0), U.B(0, 0, 0, tit2.Length + 20), tit2, new byte[20]);
		var id3v1 = U.Cat(U.Asc("TAG"), U.Asc("ID3v1 Title".PadRight(30, '\0')), U.Fill(30 + 30 + 4 + 30, 0), U.B(12));
		System.IO.File.WriteAllBytes(Path.Combine(dir, "flac_id3.flac"), U.Cat(id3, File(frames, total, 0, false), id3v1));
		// errors
		var ef = new List<byte[]>(frames);
		var bad = (byte[])ef[2].Clone(); bad[bad.Length / 2] ^= 0x55; ef[2] = bad;
		ef[1] = Frame(false, 1, 4096, 12, 10, false, 1, 1); // 48 kHz
		ef.RemoveAt(4);
		System.IO.File.WriteAllBytes(Path.Combine(dir, "flac_errors.flac"), File(ef, total + 1000, 7, true));
		// hostile
		var si = U.StreamInfo(4096, 4096, 0, 0, 44100, 2, 16, 0);
		System.IO.File.WriteAllBytes(Path.Combine(dir, "flac_hostile_blocklen.flac"), U.Cat(U.Asc("fLaC"), Block(0, true, 0xFFFFFF, si)));
		System.IO.File.WriteAllBytes(Path.Combine(dir, "flac_hostile_comments.flac"), U.Cat(U.Asc("fLaC"), Block(0, false, si), Block(4, true, U.Cat(U.LE32(4), U.Asc("test"), U.LE32(0xFFFFFFFF), U.LE32(5), U.Asc("A=bcd"))), frames[0]));
		System.IO.File.WriteAllBytes(Path.Combine(dir, "flac_hostile_picture.flac"), U.Cat(U.Asc("fLaC"), Block(0, false, si), Block(6, true, U.Cat(U.BE32(3), U.BE32(0xFFFFFFF0), U.Fill(40, 0x41))), frames[0]));
		System.IO.File.WriteAllBytes(Path.Combine(dir, "flac_hostile_seektable.flac"), U.Cat(U.Asc("fLaC"), Block(0, false, si), Block(3, true, U.Fill(19, 0xFF)), frames[0]));
		System.IO.File.WriteAllBytes(Path.Combine(dir, "flac_hostile_cuesheet.flac"), U.Cat(U.Asc("fLaC"), Block(0, false, si), Block(5, true, U.Cat(U.Fill(395, 0), U.B(255), U.Fill(36, 1))), frames[0]));
		System.IO.File.WriteAllBytes(Path.Combine(dir, "flac_hostile_nolast.flac"), U.Cat(U.Asc("fLaC"), Block(0, false, si), U.Cat(frames)));
		var many = new List<byte[]> { U.Asc("fLaC"), Block(0, false, si) };
		for (int i = 0; i < 120000; i++) many.Add(Block(1, false, new byte[0]));
		many.Add(U.Cat(frames));
		System.IO.File.WriteAllBytes(Path.Combine(dir, "flac_hostile_manyblocks.flac"), U.Cat(many));
		System.IO.File.WriteAllBytes(Path.Combine(dir, "flac_hostile_garbage.flac"), U.Cat(U.Asc("fLaC"), Block(0, true, si), U.Rnd(200000)));
		var full = File(frames, total, 0, true);
		System.IO.File.WriteAllBytes(Path.Combine(dir, "flac_hostile_truncated.flac"), full.Take(full.Length - frames[5].Length - frames[4].Length / 2).ToArray());
	}
}

public static class Flv
{
	public static byte[] Num(double d) { var b = BitConverter.GetBytes(d); Array.Reverse(b); return U.Cat(U.B(0), b); }
	public static byte[] Bool(bool v) { return U.B(1, v ? 1 : 0); }
	public static byte[] Str(string s) { var u = U.Utf8(s); return U.Cat(U.B(2), U.BE16(u.Length), u); }
	static byte[] Key(string s) { var u = U.Utf8(s); return U.Cat(U.BE16(u.Length), u); }
	static byte[] Pairs(object[] kv) { var l = new List<byte[]>(); for (int i = 0; i < kv.Length; i += 2) { l.Add(Key((string)kv[i])); l.Add((byte[])kv[i + 1]); } return U.Cat(l); }
	public static byte[] Obj(params object[] kv) { return U.Cat(U.B(3), Pairs(kv), U.B(0, 0, 9)); }
	public static byte[] Ecma(params object[] kv) { return U.Cat(U.B(8), U.BE32(kv.Length / 2), Pairs(kv), U.B(0, 0, 9)); }
	public static byte[] Strict(IEnumerable<byte[]> items) { var a = items.ToArray(); return U.Cat(U.B(10), U.BE32(a.Length), U.Cat(a)); }
	public static byte[] Header(int flags) { return U.Cat(U.Asc("FLV"), U.B(1, flags), U.BE32(9), U.BE32(0)); }
	public static byte[] Tag(int type, long ts, byte[] data, int streamId, int prevDelta) { return U.Cat(U.B(type), U.BE24(data.Length), U.BE24(ts & 0xFFFFFF), U.B((int)(ts >> 24)), U.BE24(streamId), data, U.BE32(11 + data.Length + prevDelta)); }

	public class T { public int Type; public long Ts; public byte[] Data; public bool Key; public int StreamId; public int PrevDelta; public byte[] Garbage; }

	// file = header + script tag + tags, returns tag positions
	static byte[] Assemble(int flags, byte[] meta, List<T> tags, List<long> pos)
	{
		var l = new List<byte[]> { Header(flags) };
		long p = 13;
		if (meta != null) { var t = Tag(18, 0, meta, 0, 0); l.Add(t); p += t.Length; }
		foreach (var t in tags)
		{
			if (t.Garbage != null) { l.Add(t.Garbage); p += t.Garbage.Length; }
			pos.Add(p);
			var b = Tag(t.Type, t.Ts, t.Data, t.StreamId, t.PrevDelta); l.Add(b); p += b.Length;
		}
		return U.Cat(l);
	}

	static List<T> AvcAac(bool enhancedEnd)
	{
		var l = new List<T>();
		l.Add(new T { Type = 9, Ts = 0, Data = U.Cat(U.B(0x17, 0, 0, 0, 0), U.AvcC(U.Sps(120, 68, 4))) });
		l.Add(new T { Type = 8, Ts = 0, Data = U.B(0xAF, 0, 0x12, 0x10) });
		var media = new List<T>();
		for (int i = 0; i < 75; i++)
		{
			bool key = i % 25 == 0;
			var nal = U.Cat(U.B(key ? 0x65 : 0x41), U.Fill(key ? 300 : 60, (byte)i));
			media.Add(new T { Type = 9, Ts = i * 40, Key = key, Data = U.Cat(U.B(key ? 0x17 : 0x27, 1), U.BE24(key ? 0 : 40), U.BE32(nal.Length), nal) });
		}
		for (int j = 0; ; j++)
		{
			long ts = (long)Math.Round(j * 1024 * 1000.0 / 44100);
			if (ts >= 3000) break;
			media.Add(new T { Type = 8, Ts = ts, Data = U.Cat(U.B(0xAF, 1), U.Fill(40, (byte)j)) });
		}
		l.AddRange(media.OrderBy(t => t.Ts).ThenBy(t => t.Type == 9 ? 0 : 1));
		if (enhancedEnd) l.Add(new T { Type = 9, Ts = 2960, Data = U.B(0x17, 2, 0, 0, 0) });
		return l;
	}

	static byte[] Meta(double dur, double w, double h, double vdr, double vcodec, double adr, double acodec, double filesize, List<long> kfpos, List<double> kftimes)
	{
		var kv = new List<object> { "duration", Num(dur), "width", Num(w), "height", Num(h), "videodatarate", Num(vdr), "framerate", Num(25), "videocodecid", Num(vcodec),
			"audiodatarate", Num(adr), "audiosamplerate", Num(44100), "audiosamplesize", Num(16), "stereo", Bool(true), "audiocodecid", Num(acodec),
			"filesize", Num(filesize), "encoder", Str("AVIMaster test generator") };
		if (kfpos != null) { kv.Add("keyframes"); kv.Add(Obj("filepositions", Strict(kfpos.Select(x => Num(x))), "times", Strict(kftimes.Select(x => Num(x))))); }
		return U.Cat(Str("onMetaData"), Ecma(kv.ToArray()));
	}

	static byte[] Build(int flags, List<T> tags, bool errors)
	{
		// first pass with dummy values (same size), second pass with the real positions
		var keys = tags.Where(t => t.Key).ToList();
		var kfTimes = keys.Select(t => t.Ts / 1000.0).ToList();
		var pos = new List<long>();
		var meta = Meta(0, 0, 0, 0, 0, 0, 0, 0, keys.Select(t => 0L).ToList(), kfTimes);
		var file = Assemble(flags, meta, tags, pos);
		var kfPos = keys.Select(k => pos[tags.IndexOf(k)]).ToList();
		long vbytes = tags.Where(t => t.Type == 9).Sum(t => (long)t.Data.Length), abytes = tags.Where(t => t.Type == 8).Sum(t => (long)t.Data.Length);
		double vdr = vbytes * 8 / 2.96 / 1000, adr = abytes * 8 / 2.98 / 1000;
		if (!errors)
			meta = Meta(3.0, 1920, 1080, Math.Round(vdr), 7, Math.Round(adr), 10, file.Length, kfPos, kfTimes);
		else
		{
			var audio = pos[tags.FindIndex(t => t.Type == 8 && t.Ts > 500)];
			kfPos[1] = audio; kfPos[2] += 5;
			meta = Meta(20.0, 640, 480, Math.Round(vdr * 10), 7, Math.Round(adr), 2, 12345, kfPos, kfTimes);
		}
		pos.Clear();
		return Assemble(flags, meta, tags, pos);
	}

	static List<T> Enhanced(byte[] vcfg, string vfcc, byte[] acfg, string afcc, int audioStep, byte[] aframe, bool hevc)
	{
		var l = new List<T>();
		var vf = U.Asc(vfcc); var af = U.Asc(afcc);
		l.Add(new T { Type = 9, Ts = 0, Data = U.Cat(U.B(0x90), vf, vcfg) });
		l.Add(new T { Type = 8, Ts = 0, Data = U.Cat(U.B(0x90), af, acfg) });
		if (hevc)
		{
			var color = U.Cat(Str("colorInfo"), Obj("colorConfig", Obj("bitDepth", Num(10), "colorPrimaries", Num(9), "transferCharacteristics", Num(16), "matrixCoefficients", Num(9))));
			l.Add(new T { Type = 9, Ts = 0, Data = U.Cat(U.B(0x94), vf, color) });
		}
		var media = new List<T>();
		for (int i = 0; i < 50; i++)
		{
			bool key = i % 25 == 0;
			byte[] d;
			if (hevc && key) d = U.Cat(U.B(0x91), vf, U.BE24(0), U.BE32(100), U.Fill(100, 0x26));
			else if (hevc) d = U.Cat(U.B(0xA3), vf, U.BE32(30), U.Fill(30, 0x02));
			else d = U.Cat(U.B(key ? 0x91 : 0xA1), vf, U.Fill(key ? 200 : 40, 0x12));
			media.Add(new T { Type = 9, Ts = i * 40, Key = key, Data = d });
		}
		for (int j = 0; j * audioStep < 2000; j++)
			media.Add(new T { Type = 8, Ts = j * audioStep, Data = U.Cat(U.B(0x91), af, aframe) });
		l.AddRange(media.OrderBy(t => t.Ts).ThenBy(t => t.Type == 9 ? 0 : 1));
		l.Add(new T { Type = 9, Ts = 1960, Data = U.Cat(U.B(0x92), vf) });
		return l;
	}

	static byte[] SimpleMeta(double dur, double vcodec, double acodec) { return U.Cat(Str("onMetaData"), Ecma("duration", Num(dur), "videocodecid", Num(vcodec), "audiocodecid", Num(acodec))); }
	static uint Fcc(string s) { var b = U.Asc(s); return (uint)((b[0] << 24) | (b[1] << 16) | (b[2] << 8) | b[3]); }

	public static void Write(string dir)
	{
		System.IO.File.WriteAllBytes(Path.Combine(dir, "flv_avc_aac.flv"), Build(5, AvcAac(true), false));
		// Sorenson H.263 + MP3
		var hm = new List<T>();
		for (int i = 0; i < 50; i++) hm.Add(new T { Type = 9, Ts = i * 40, Data = U.Cat(U.B(i % 25 == 0 ? 0x12 : 0x22), U.Fill(50, 0)) });
		for (int j = 0; j * 26 < 2000; j++) hm.Add(new T { Type = 8, Ts = j * 26, Data = U.Cat(U.B(0x2F), U.Hex("FFFB9064"), U.Fill(413, 0)) });
		System.IO.File.WriteAllBytes(Path.Combine(dir, "flv_h263_mp3.flv"), Assemble(5, SimpleMeta(2.0, 2, 2), hm.OrderBy(t => t.Ts).ToList(), new List<long>()));
		// Enhanced
		var opus = Enhanced(U.HvcC(), "hvc1", U.OpusHead(2, 312), "Opus", 20, U.Fill(80, 0xFC), true);
		System.IO.File.WriteAllBytes(Path.Combine(dir, "flv_enh_hevc_opus.flv"), Assemble(5, SimpleMeta(2.0, Fcc("hvc1"), Fcc("Opus")), opus, new List<long>()));
		var flacFrame = Flac.Frame(false, 0, 1152, 3, 9, false, 1, 2);
		var av1 = Enhanced(U.B(0x81, 0x08, 0x0C, 0x00), "av01", U.Cat(U.Asc("fLaC"), Flac.Block(0, true, U.StreamInfo(1152, 1152, 0, 0, 44100, 2, 16, 0))), "fLaC", 26, flacFrame, false);
		System.IO.File.WriteAllBytes(Path.Combine(dir, "flv_enh_av1_flac.flv"), Assemble(5, SimpleMeta(2.0, Fcc("av01"), Fcc("fLaC")), av1, new List<long>()));
		var vp9 = Enhanced(U.Cat(U.B(1, 0, 0, 0), U.B(0, 31, 0x82, 1, 1, 1), U.BE16(0)), "vp09", U.B(0x11, 0x90), "mp4a", 21, U.Fill(30, 0x21), false);
		System.IO.File.WriteAllBytes(Path.Combine(dir, "flv_enh_vp9_aac.flv"), Assemble(5, SimpleMeta(2.0, Fcc("vp09"), Fcc("mp4a")), vp9, new List<long>()));
		// errors
		var e = AvcAac(false);
		e[5].PrevDelta = 3; e[9].PrevDelta = -2;
		var v = e.Where(t => t.Type == 9).ToList();
		v[12].Ts = v[10].Ts - 40;
		e.RemoveAll(t => t.Type == 8 && t.Ts > 1000 && t.Ts < 2500);
		e[20].StreamId = 1;
		e[30].Garbage = U.Cat(U.Fill(50, 0xEE), U.Asc("FLV"), U.Fill(20, 0xEE));
		System.IO.File.WriteAllBytes(Path.Combine(dir, "flv_errors.flv"), Build(1, e, true));
		// hostile
		var deep = new List<byte[]> { Str("onMetaData") };
		for (int i = 0; i < 100; i++) deep.Add(U.Cat(U.B(3), Key("a")));
		deep.Add(Num(1));
		for (int i = 0; i < 100; i++) deep.Add(U.B(0, 0, 9));
		System.IO.File.WriteAllBytes(Path.Combine(dir, "flv_hostile_amfdeep.flv"), Assemble(5, U.Cat(deep), AvcAac(false).Take(10).ToList(), new List<long>()));
		System.IO.File.WriteAllBytes(Path.Combine(dir, "flv_hostile_amfcount.flv"), Assemble(5, U.Cat(Str("onMetaData"), Ecma("keyframes", Obj("times", U.Cat(U.B(10), U.BE32(0xFFFFFFFF), Num(1))), "x", Num(1))), AvcAac(false).Take(10).ToList(), new List<long>()));
		var manyKv = new List<object>();
		for (int i = 0; i < 300000; i++) { manyKv.Add("k"); manyKv.Add(U.B(5)); }
		System.IO.File.WriteAllBytes(Path.Combine(dir, "flv_hostile_amfmany.flv"), Assemble(5, U.Cat(Str("onMetaData"), Ecma(manyKv.ToArray())), AvcAac(false).Take(10).ToList(), new List<long>()));
		System.IO.File.WriteAllBytes(Path.Combine(dir, "flv_hostile_amf3.flv"), Assemble(5, U.Cat(Str("onMetaData"), U.B(0x11, 0x09, 0x0B, 0x01), U.Fill(10, 0x04)), AvcAac(false).Take(10).ToList(), new List<long>()));
		System.IO.File.WriteAllBytes(Path.Combine(dir, "flv_hostile_bigsize.flv"), U.Cat(Header(5), U.B(9), U.BE24(0xFFFFFF), U.BE24(0), U.B(0), U.BE24(0), U.Fill(100, 0x17)));
		var good = Build(5, AvcAac(true), false);
		System.IO.File.WriteAllBytes(Path.Combine(dir, "flv_hostile_truncated.flv"), good.Take(good.Length / 2 + 7).ToArray());
		System.IO.File.WriteAllBytes(Path.Combine(dir, "flv_hostile_garbage.flv"), U.Cat(Header(5), U.Rnd(100000)));
	}
}

public static class Ogg
{
	static uint[] tab;
	static uint Crc(byte[] d)
	{
		if (tab == null) { tab = new uint[256]; for (uint i = 0; i < 256; i++) { uint r = i << 24; for (int j = 0; j < 8; j++) r = (r & 0x80000000) != 0 ? (r << 1) ^ 0x04C11DB7 : r << 1; tab[i] = r; } }
		uint c = 0; foreach (var b in d) c = (c << 8) ^ tab[((c >> 24) ^ b) & 0xff]; return c;
	}
	public class Page { public byte Flags; public long Granule = -1; public uint Serial; public uint Seq; public List<byte> Lacing = new List<byte>(); public List<byte> Body = new List<byte>(); public int Corrupt; }
	public static byte[] Bytes(Page p)
	{
		var h = U.Cat(U.Asc("OggS"), U.B(0, p.Flags), U.LE64(p.Granule), U.LE32(p.Serial), U.LE32(p.Seq), U.LE32(0), U.B(p.Lacing.Count), p.Lacing.ToArray(), p.Body.ToArray());
		var c = Crc(h); var cb = U.LE32(c); Array.Copy(cb, 0, h, 22, 4);
		if (p.Corrupt != 0) h[h.Length - 1] ^= 0x5A;
		return h;
	}
	// packet 0 alone on the first page, header packets 1..firstData-1 on the next page(s), data packets on pages of up to maxBody bytes
	public static List<Page> Paginate(uint serial, List<byte[]> packets, List<long> granules, int firstData, int maxBody)
	{
		var pages = new List<Page>(); Page cur = null; bool continued = false;
		Action flush = () => { if (cur != null && cur.Lacing.Count > 0) pages.Add(cur); cur = null; };
		for (int i = 0; i < packets.Count; i++)
		{
			if (i == 0 || i == 1 || i == firstData) flush();
			else if (cur != null && cur.Body.Count >= maxBody) flush();
			var pk = packets[i]; int pos = 0; int nseg = pk.Length / 255 + 1;
			for (int s = 0; s < nseg; s++)
			{
				if (cur == null) cur = new Page { Serial = serial, Flags = (byte)(continued ? 1 : 0) };
				int len = Math.Min(255, pk.Length - pos);
				cur.Lacing.Add((byte)len); var seg = new byte[len]; Array.Copy(pk, pos, seg, 0, len); cur.Body.AddRange(seg); pos += len;
				bool last = s == nseg - 1;
				if (last) { cur.Granule = granules[i]; continued = false; }
				if (cur.Lacing.Count == 255) { continued = !last; flush(); }
			}
		}
		flush();
		for (int i = 0; i < pages.Count; i++) pages[i].Seq = (uint)i;
		pages[0].Flags |= 2; pages[pages.Count - 1].Flags |= 4;
		return pages;
	}
	public static byte[] Join(IEnumerable<Page> pages) { return U.Cat(pages.Select(Bytes)); }

	static List<byte[]> VorbisPackets(int n, out List<long> gr)
	{
		var id = U.Cat(U.B(1), U.Asc("vorbis"), U.LE32(0), U.B(2), U.LE32(44100), U.LE32(0), U.LE32(128000), U.LE32(0), U.B(0xB8, 1));
		var com = U.Cat(U.B(3), U.Asc("vorbis"), U.Comments("Xiph.Org libVorbis I 20200704 (Reducing Environment)", "TITLE=Ogg Vorbis Test", "ARTIST=AVIMaster", "GENRE=Test"), U.B(1));
		var setup = U.Cat(U.B(5), U.Asc("vorbis"), U.Fill(3000, 0x42));
		var l = new List<byte[]> { id, com, setup }; gr = new List<long> { 0, 0, 0 };
		for (int i = 0; i < n; i++) { l.Add(U.Cat(U.B(0), U.Fill(200 + (i % 7) * 30, (byte)i))); gr.Add((i + 1) * 1024L); }
		return l;
	}
	static List<byte[]> OpusPackets(int n, out List<long> gr)
	{
		var l = new List<byte[]> { U.OpusHead(2, 312), U.Cat(U.Asc("OpusTags"), U.Comments("libopus 1.4", "TITLE=Opus Test", "ENCODER=AVIMaster")) }; gr = new List<long> { 0, 0 };
		for (int i = 0; i < n; i++) { l.Add(U.Cat(U.B(0xFC), U.Fill(100, (byte)i))); gr.Add(312 + (i + 1) * 960L); }
		return l;
	}
	static byte[] TheoraId()
	{
		var w = new BitW();
		w.Put(0x80, 8); foreach (var c in U.Asc("theora")) w.Put(c, 8);
		w.Put(3, 8); w.Put(2, 8); w.Put(1, 8); w.Put(20, 16); w.Put(15, 16); w.Put(320, 24); w.Put(240, 24); w.Put(0, 8); w.Put(0, 8);
		w.Put(25, 32); w.Put(1, 32); w.Put(1, 24); w.Put(1, 24); w.Put(0, 8); w.Put(500000, 24); w.Put(32, 6); w.Put(6, 5); w.Put(0, 2); w.Put(0, 3);
		return w.Bytes();
	}
	static byte[] Fisbone(uint serial, int headers, long num, long den, int preroll, int shift, string msg)
	{
		return U.Cat(U.Asc("fisbone\0"), U.LE32(44), U.LE32(serial), U.LE32(headers), U.LE64(num), U.LE64(den), U.LE64(0), U.LE32(preroll), U.B(shift, 0, 0, 0), U.Asc(msg));
	}

	public static void Write(string dir)
	{
		List<long> g;
		var vorbis = Paginate(0x1234, VorbisPackets(200, out g), g, 3, 4000);
		System.IO.File.WriteAllBytes(Path.Combine(dir, "ogg_vorbis.ogg"), Join(vorbis));
		var opus = Paginate(0x0F0F, OpusPackets(150, out g), g, 2, 2000);
		System.IO.File.WriteAllBytes(Path.Combine(dir, "ogg_opus.opus"), Join(opus));
		// FLAC in Ogg
		var frames = Flac.Frames6();
		var si = U.StreamInfo(4096, 4096, frames.Min(f => f.Length), frames.Max(f => f.Length), 44100, 2, 16, 5 * 4096 + 1276);
		var fl = new List<byte[]> { U.Cat(U.B(0x7F), U.Asc("FLAC"), U.B(1, 0), U.BE16(1), U.Asc("fLaC"), Flac.Block(0, false, si)), Flac.Block(4, true, Flac.Comment()) };
		var fg = new List<long> { 0, 0 }; long smp = 0;
		for (int i = 0; i < frames.Count; i++) { fl.Add(frames[i]); smp += i < 5 ? 4096 : 1276; fg.Add(smp); }
		System.IO.File.WriteAllBytes(Path.Combine(dir, "ogg_flac.oga"), Join(Paginate(0xF1AC, fl, fg, 2, 4000)));
		// Skeleton + Theora + Vorbis
		uint sSk = 0x5C, sTh = 0x7E0, sVo = 0x0B5;
		var th = new List<byte[]> { TheoraId(), U.Cat(U.B(0x81), U.Asc("theora"), U.Comments("Xiph.Org libtheora 1.1 20090822 (Thusnelda)", "TITLE=Theora Test")), U.Cat(U.B(0x82), U.Asc("theora"), U.Fill(2000, 0x33)) };
		var tg = new List<long> { 0, 0, 0 };
		for (int i = 0; i < 50; i++) { int k = i / 10 * 10; th.Add(U.Cat(U.B(i == k ? 0x40 : 0x00), U.Fill(i == k ? 800 : 150, (byte)i))); tg.Add(((long)(k + 1) << 6) + (i - k)); }
		var thPages = Paginate(sTh, th, tg, 3, 3000);
		var voPages = Paginate(sVo, VorbisPackets(86, out g), g, 3, 3000);
		var fishead = U.Cat(U.Asc("fishead\0"), U.LE16(4), U.LE16(0), U.LE64(0), U.LE64(1000), U.LE64(0), U.LE64(1000), U.Fill(20, 0), U.LE64(0), U.LE64(0));
		var sk = new List<byte[]> { fishead, Fisbone(sTh, 3, 25, 1, 0, 6, "Content-Type: video/theora\r\nRole: video/main\r\nName: video_1\r\n"), Fisbone(sVo, 3, 44100, 1, 2, 0, "Content-Type: audio/vorbis\r\nRole: audio/main\r\nName: audio_1\r\n"), new byte[0] };
		var skPages = Paginate(sSk, sk, new List<long> { 0, 0, 0, 0 }, 3, 3000);
		// order: BOS pages, secondary headers, Skeleton EOS, data pages by time
		var mux = new List<Page> { skPages[0], thPages[0], voPages[0], skPages[1] };
		int thFirst = thPages.FindIndex(p => p.Granule > 0), voFirst = voPages.FindIndex(p => p.Granule > 0);
		mux.AddRange(thPages.Skip(1).Take(thFirst - 1)); mux.AddRange(voPages.Skip(1).Take(voFirst - 1));
		mux.AddRange(skPages.Skip(2));
		var data = thPages.Skip(thFirst).Select(p => new { P = p, T = (double)((p.Granule >> 6) + (p.Granule & 63)) / 25 })
			.Concat(voPages.Skip(voFirst).Select(p => new { P = p, T = p.Granule < 0 ? 999.0 : p.Granule / 44100.0 })).OrderBy(x => x.T).Select(x => x.P);
		mux.AddRange(data);
		System.IO.File.WriteAllBytes(Path.Combine(dir, "ogg_theora_vorbis_skeleton.ogv"), Join(mux));
		// chained
		var c1 = Paginate(0xA1, VorbisPackets(40, out g), g, 3, 3000);
		var c2 = Paginate(0xB2, OpusPackets(40, out g), g, 2, 2000);
		System.IO.File.WriteAllBytes(Path.Combine(dir, "ogg_chained.ogg"), U.Cat(Join(c1), Join(c2)));
		// Speex
		var spx = U.Cat(U.Asc("Speex   "), U.Asc("speex-1.2".PadRight(20, '\0')), U.LE32(1), U.LE32(80), U.LE32(16000), U.LE32(1), U.LE32(4), U.LE32(1), U.LE32(-1), U.LE32(320), U.LE32(0), U.LE32(1), U.LE32(0), U.LE32(0), U.LE32(0));
		var sp = new List<byte[]> { spx, U.Comments("Encoded with Speex 1.2") }; var sg = new List<long> { 0, 0 };
		for (int i = 0; i < 100; i++) { sp.Add(U.Fill(60, (byte)i)); sg.Add((i + 1) * 320L); }
		System.IO.File.WriteAllBytes(Path.Combine(dir, "ogg_speex.spx"), Join(Paginate(0x5EE, sp, sg, 2, 1000)));
		// errors
		var ev = Paginate(0x1234, VorbisPackets(200, out g), g, 3, 2000);
		ev[4].Corrupt = 1;
		for (int i = 7; i < ev.Count; i++) ev[i].Seq++;
		ev[10].Granule = 100;
		ev[12].Flags |= 1;
		ev[ev.Count - 1].Flags &= 0xFB;
		var eb = new List<byte[]>();
		for (int i = 0; i < ev.Count; i++) { eb.Add(Bytes(ev[i])); if (i == 14) eb.Add(U.Cat(U.Fill(100, 0x77), U.Asc("OggS"), U.Fill(60, 0x01), U.Fill(30, 0x77))); }
		System.IO.File.WriteAllBytes(Path.Combine(dir, "ogg_errors.ogg"), U.Cat(eb));
		// hostile
		var lp = new Page { Serial = 9, Flags = 2 }; for (int i = 0; i < 255; i++) lp.Lacing.Add(255); lp.Body.AddRange(U.Fill(1000, 1));
		var lb = Bytes(lp);
		System.IO.File.WriteAllBytes(Path.Combine(dir, "ogg_hostile_lacing.ogg"), U.Cat(Join(vorbis.Take(3)), lb.Take(27 + 255 + 1000).ToArray()));
		var many = new List<byte[]>();
		for (int i = 0; i < 1100; i++) { var p = new Page { Serial = (uint)(1000 + i), Flags = 6, Granule = 0 }; p.Lacing.Add(4); p.Body.AddRange(U.Asc("abcd")); many.Add(Bytes(p)); }
		System.IO.File.WriteAllBytes(Path.Combine(dir, "ogg_hostile_manystreams.ogg"), U.Cat(many));
		var big = U.Cat(U.B(1), U.Asc("vorbis"), U.Fill(17 * 1024 * 1024, 0x11));
		System.IO.File.WriteAllBytes(Path.Combine(dir, "ogg_hostile_bigpacket.ogg"), Join(Paginate(0x6B, new List<byte[]> { big, U.Fill(10, 1) }, new List<long> { 0, 0 }, 1, 60000)));
		System.IO.File.WriteAllBytes(Path.Combine(dir, "ogg_hostile_garbage.ogg"), U.Cat(Join(vorbis.Take(2)), U.Rnd(300000)));
		var vb = Join(vorbis);
		System.IO.File.WriteAllBytes(Path.Combine(dir, "ogg_hostile_truncated.ogg"), vb.Take(vb.Length - 1500).ToArray());
	}
}

public static class Gen
{
	public static void Write(string dir)
	{
		Directory.CreateDirectory(dir);
		Flac.Write(dir);
		Flv.Write(dir);
		Ogg.Write(dir);
	}
}
'@

Add-Type -TypeDefinition $source -Language CSharp
$full = [IO.Path]::GetFullPath($OutDir)
[Gen]::Write($full)
Get-ChildItem $full | Select-Object Name, Length | Format-Table -AutoSize
