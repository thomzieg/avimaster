# Generates small synthetic AVI files for testing the payload analysis of the AVI parser of AVIMaster.
# The files have a valid RIFF/AVI structure, the media data is mostly dummy content.
#
#   powershell -ExecutionPolicy Bypass -File tests\make-avi-testfiles.ps1 [-OutDir build\testfiles\avi]
#
#   mpeg4_packed.avi  DivX 5 (DX50) 320x240, VOL + user data "DivX503b1393p" in the 'strf' extra data,
#                     VOPs I, P, P+B (packed), N (not coded dummy), P; relative 'idx1'
#   h264_mp3vbr.avi   H.264 1280x720 (SPS High@3.1) + VBR MP3 48 kHz (first chunk holds 2 frames); absolute 'idx1'
#   ac3_ext.avi       YUY2 32x16 + AC-3 5.1 384 kbit/s + WAVE_FORMAT_EXTENSIBLE PCM 5.1; too small SuggestedBufferSizes
#   subs_mjpg.avi     MJPEG 16x16 (first chunk with two fields, 'AVI1' polarity 1/2) + 'txts' GAB2 subtitle (SRT),
#                     'IDIT' in 'hdrl', Nikon 'ncdt' LIST (ncvr, nctg, ncth)
#   interleave_drift.avi  YUY2 + PCM 8 kHz, 500 ms audio preload, audio chunks 44 ms per 40 ms video frame (growing drift)
#   audio_at_end.avi      YUY2 + PCM, all audio chunks behind the video chunks (not interleaved)
#   mpeg4_keyflags.avi    DX50: P-VOP flagged as key frame, I-VOP not flagged, empty (dropped) frame
#   h264_keyflags.avi     H.264: IDR, non-IDR I slice (flagged), recovery point SEI, P flagged as key, IDR not flagged,
#                         chunk larger than 4 KB
#   index_reorder.avi     'idx1' plays the video frames in the order 0 2 1 3 4 (writing: error, only with -wn)
#   index_duplicate.avi   'idx1' plays video frame 1 twice (writing: error, only with -wn)
#   odml.avi              OpenDML: RIFF 'AVI ' + 'AVIX', 'indx' super index, 'ix00' standard index with a wrong offset and
#                         a wrong size, wrong super index duration, AVI_INDEX_2FIELD 'ix00' with a wrong second field offset
#   codecs.avi            extra data: HFYU, ULY2, M8Y2 (MagicYUV), FFV1 v3, WVC1, Vorbis 0x6750, FLAC 0xF1AC, WMA2 0x0161
#   xsub_pal.avi          8 bit RGB with a valid and an invalid '##pc' palette change + DXSA XSUB subtitles (one invalid)
#   hostile.avi           H.264 chunk of endless 00 00 01, 'ix00' with huge entry count and entries outside of the file,
#                         super index entry outside of the file, palette change overflow

param([string]$OutDir = (Join-Path $PSScriptRoot '..\build\testfiles\avi'))

$source = @'
using System;
using System.Collections.Generic;
using System.IO;
using System.Text;

public static class AviGen
{
	// ---- helpers ----
	static byte[] Cat(params byte[][] parts) { var l = new List<byte>(); foreach (var p in parts) l.AddRange(p); return l.ToArray(); }
	static byte[] U8(int v) { return new byte[] { (byte)v }; }
	static byte[] LE16(int v) { return new byte[] { (byte)v, (byte)(v >> 8) }; }
	static byte[] LE32(long v) { return new byte[] { (byte)v, (byte)(v >> 8), (byte)(v >> 16), (byte)(v >> 24) }; }
	static byte[] Fcc(string s) { return Encoding.ASCII.GetBytes(s); }
	static byte[] Asc(string s) { return Encoding.ASCII.GetBytes(s); }
	static byte[] Utf16z(string s) { return Cat(Encoding.Unicode.GetBytes(s), new byte[2]); }
	static byte[] Zeros(int n) { return new byte[n]; }
	static byte[] Fill(int n, byte b) { var r = new byte[n]; for (int i = 0; i < n; i++) r[i] = b; return r; }
	static byte[] Hex(string s) { s = s.Replace(" ", ""); var b = new byte[s.Length / 2]; for (int i = 0; i < b.Length; i++) b[i] = Convert.ToByte(s.Substring(2 * i, 2), 16); return b; }
	static byte[] Chunk(string id, params byte[][] parts) { var p = Cat(parts); var r = Cat(Fcc(id), LE32(p.Length), p); return (p.Length % 2 == 1) ? Cat(r, new byte[1]) : r; }
	static byte[] List(string type, params byte[][] parts) { var p = Cat(Fcc(type), Cat(parts)); return Cat(Fcc("LIST"), LE32(p.Length), p); }

	// MSB first bit writer for MPEG-4 headers
	class BitWriter
	{
		List<byte> b = new List<byte>(); int cur = 0, n = 0;
		public void Put(int bits, long v) { for (int i = bits - 1; i >= 0; i--) { cur = (cur << 1) | (int)((v >> i) & 1); if (++n == 8) { b.Add((byte)cur); cur = 0; n = 0; } } }
		public void Stuff() { Put(1, 0); while (n != 0) Put(1, 1); } // next_start_code()
		public byte[] Bytes() { if (n != 0) Stuff(); return b.ToArray(); }
	}

	class Strm
	{
		public string Type, Handler; public int Scale, Rate, SampleSize, Suggested, Length, W, H; public byte[] Strf;
		public byte[] Indx; // optional 'indx' chunk data in 'strl'
	}
	class Ck
	{
		public int S; public string Sfx; public byte[] Data; public bool Key;
		public string Id; public bool NoIdx; // optional: FourCC instead of stream + suffix, not in 'idx1'
		public Ck(int s, string sfx, byte[] data, bool key) { S = s; Sfx = sfx; Data = data; Key = key; }
	}

	static byte[] Avih(int usPerFrame, int maxBytesPerSec, int flags, int totalFrames, int streams, int suggested, int w, int h)
	{
		return Cat(LE32(usPerFrame), LE32(maxBytesPerSec), LE32(0), LE32(flags), LE32(totalFrames), LE32(0), LE32(streams), LE32(suggested), LE32(w), LE32(h), Zeros(16));
	}
	static byte[] Strh(Strm s)
	{
		return Cat(Fcc(s.Type), s.Handler == null ? LE32(0) : Fcc(s.Handler), LE32(0), LE16(0), LE16(0), LE32(0), LE32(s.Scale), LE32(s.Rate), LE32(0), LE32(s.Length),
			LE32(s.Suggested), LE32(-1), LE32(s.SampleSize), LE16(0), LE16(0), LE16(s.W), LE16(s.H));
	}
	static byte[] Bih(int w, int h, int bitCount, string compression, int sizeImage, byte[] extra)
	{
		return Cat(LE32(40 + extra.Length), LE32(w), LE32(h), LE16(1), LE16(bitCount), Fcc(compression), LE32(sizeImage), LE32(0), LE32(0), LE32(0), LE32(0), extra);
	}
	static byte[] Wfx(int tag, int channels, int rate, int avg, int align, int bits, byte[] extra)
	{
		return Cat(LE16(tag), LE16(channels), LE32(rate), LE32(avg), LE16(align), LE16(bits), LE16(extra.Length), extra);
	}

	// RIFF 'AVI ': hdrl (avih, strl..., hdrlExtra), topExtra, JUNK (movi data at n * 2048), movi, idx1
	static byte[] Avi(Strm[] st, List<Ck> cks, int usPerFrame, int maxBytesPerSec, int avihSuggested, bool absIdx, byte[] hdrlExtra, byte[] topExtra)
	{
		var strls = new List<byte[]>();
		int w = 0, h = 0, nVideo = 0;
		foreach (var s in st) {
			strls.Add(List("strl", Chunk("strh", Strh(s)), Chunk("strf", s.Strf), s.Indx == null ? new byte[0] : Chunk("indx", s.Indx)));
			if (s.Type == "vids" && w == 0) { w = s.W; h = s.H; }
		}
		foreach (var c in cks) if (st[c.S].Type == "vids" && c.Id == null) nVideo++;
		var avih = Chunk("avih", Avih(usPerFrame, maxBytesPerSec, 0x10 | 0x100, nVideo, st.Length, avihSuggested, w, h));
		var hdrl = List("hdrl", avih, Cat(strls.ToArray()), hdrlExtra ?? new byte[0]);
		var top = topExtra ?? new byte[0];
		int pos = 12 + hdrl.Length + top.Length;
		var junk = Chunk("JUNK", Zeros((2048 - (pos + 8 + 12) % 2048) % 2048));
		pos += junk.Length;
		int moviFcc = pos + 8;
		var movi = new List<byte>();
		var idx = new List<byte>();
		int cur = moviFcc + 4;
		foreach (var c in cks) {
			string id = c.Id ?? (c.S.ToString("00") + c.Sfx);
			var ch = Chunk(id, c.Data);
			if (!c.NoIdx) idx.AddRange(Cat(Fcc(id), LE32(c.Key ? 0x10 : 0), LE32(absIdx ? cur : cur - moviFcc), LE32(c.Data.Length)));
			movi.AddRange(ch);
			cur += ch.Length;
		}
		var body = Cat(Fcc("AVI "), hdrl, top, junk, List("movi", movi.ToArray()), Chunk("idx1", idx.ToArray()));
		return Cat(Fcc("RIFF"), LE32(body.Length), body);
	}

	static int MaxSize(List<Ck> cks, int s) { int m = 0; foreach (var c in cks) if (c.S == s && c.Data.Length > m) m = c.Data.Length; return m; }

	// ---- (a) MPEG-4 ASP packed bitstream ----
	static byte[] Vol()
	{
		var w = new BitWriter();
		w.Put(1, 0); w.Put(8, 17);                      // random_accessible_vol, video_object_type_indication (ASP)
		w.Put(1, 1); w.Put(4, 1); w.Put(3, 1);          // is_object_layer_identifier, verid 1, priority
		w.Put(4, 1);                                    // aspect_ratio_info 1:1
		w.Put(1, 1); w.Put(2, 1); w.Put(1, 0); w.Put(1, 0); // vol_control_parameters, chroma 4:2:0, low_delay, no vbv
		w.Put(2, 0); w.Put(1, 1);                       // shape rectangular, marker
		w.Put(16, 25); w.Put(1, 1);                     // vop_time_increment_resolution 25, marker
		w.Put(1, 1); w.Put(5, 1);                       // fixed_vop_rate, fixed_vop_time_increment (5 bits)
		w.Put(1, 1); w.Put(13, 320); w.Put(1, 1); w.Put(13, 240); w.Put(1, 1); // width, height
		w.Put(1, 0); w.Put(1, 1); w.Put(1, 0);          // interlaced, obmc_disable, sprite_enable
		w.Put(1, 0); w.Put(1, 0); w.Put(1, 1); w.Put(1, 1); w.Put(1, 0); w.Put(1, 0); // not_8_bit, quant_type, complexity_est_disable, resync_marker_disable, data_partitioned, scalability
		return Cat(Hex("00 00 01 00 00 00 01 20"), w.Bytes());
	}
	static byte[] Vop(int type, bool coded, int timeInc, int dataLen)
	{
		var w = new BitWriter();
		w.Put(2, type); w.Put(1, 0); w.Put(1, 1); w.Put(5, timeInc); w.Put(1, 1); w.Put(1, coded ? 1 : 0);
		if (coded) {
			if (type == 1) w.Put(1, 0);                 // vop_rounding_type
			w.Put(3, 0); w.Put(5, 4);                   // intra_dc_vlc_thr, vop_quant
			if (type != 0) w.Put(3, 1);                 // vop_fcode_forward
			if (type == 2) w.Put(3, 1);                 // vop_fcode_backward
		}
		return Cat(Hex("00 00 01 B6"), w.Bytes(), coded ? Fill(dataLen, 0x5A) : new byte[0]);
	}
	static byte[] Mpeg4Packed()
	{
		var extra = Cat(Vol(), Hex("00 00 01 B2"), Asc("DivX503b1393p"));
		var cks = new List<Ck> {
			new Ck(0, "dc", Vop(0, true, 0, 200), true),
			new Ck(0, "dc", Vop(1, true, 1, 60), false),
			new Ck(0, "dc", Cat(Vop(1, true, 3, 60), Vop(2, true, 2, 40)), false), // packed: P + B in one chunk
			new Ck(0, "dc", Vop(1, false, 3, 0), false),                           // dummy N-VOP
			new Ck(0, "dc", Vop(1, true, 4, 60), false),
		};
		var v = new Strm { Type = "vids", Handler = "divx", Scale = 1, Rate = 25, Length = 5, W = 320, H = 240, Suggested = MaxSize(cks, 0), Strf = Bih(320, 240, 24, "DX50", 320 * 240 * 3, extra) };
		return Avi(new[] { v }, cks, 40000, 0, MaxSize(cks, 0), false, null, null);
	}

	// ---- (b) H.264 + VBR MP3 ----
	static byte[] H264Mp3Vbr()
	{
		var sps = Hex("67 64 00 1F AC D9 40 50 05 BB 01 10 00 00 03 00 10 00 00 03 03 C0 F1 83 19 60");
		var pps = Hex("68 EB EC B2 2C");
		var idr = Cat(Hex("65 88 84 21 A0"), Fill(500, 0x5A));
		var sc = Hex("00 00 00 01");
		var f0 = Cat(sc, sps, sc, pps, sc, idr);
		var fp = Cat(sc, Hex("41 9A 02 04"), Fill(200, 0x5A));
		var mp3 = Cat(Hex("FF FB 94 64"), Zeros(380)); // MPEG-1 Layer III 128 kbit/s 48 kHz joint stereo, 384 bytes
		var cks = new List<Ck> {
			new Ck(0, "dc", f0, true),
			new Ck(1, "wb", Cat(mp3, mp3), true), // two frames in one VBR chunk
			new Ck(1, "wb", mp3, true),
			new Ck(0, "dc", fp, false),
			new Ck(1, "wb", mp3, true),
			new Ck(1, "wb", mp3, true),
			new Ck(0, "dc", fp, false),
			new Ck(1, "wb", mp3, true),
		};
		var v = new Strm { Type = "vids", Handler = "h264", Scale = 1, Rate = 25, Length = 3, W = 1280, H = 720, Suggested = MaxSize(cks, 0), Strf = Bih(1280, 720, 24, "H264", 1280 * 720 * 3, new byte[0]) };
		var a = new Strm { Type = "auds", Handler = null, Scale = 1152, Rate = 48000, SampleSize = 0, Length = 6, Suggested = MaxSize(cks, 1),
			Strf = Wfx(0x55, 2, 48000, 16000, 1152, 0, Cat(LE16(1), LE32(2), LE16(384), LE16(1), LE16(1393))) }; // MPEGLAYER3WAVEFORMAT
		return Avi(new[] { v, a }, cks, 40000, 0, Math.Max(MaxSize(cks, 0), MaxSize(cks, 1)), true, null, null);
	}

	// ---- (c) AC-3 + WAVE_FORMAT_EXTENSIBLE ----
	static byte[] Ac3Ext()
	{
		var ac3 = Cat(Hex("0B 77 00 00 1C 40 E1"), Zeros(1536 - 7)); // 48 kHz, 384 kbit/s, bsid 8, 3/2 + LFE
		var pcmGuid = Hex("01 00 00 00 00 00 10 00 80 00 00 AA 00 38 9B 71");
		var cks = new List<Ck> {
			new Ck(0, "db", Fill(1024, 0x80), true),
			new Ck(1, "wb", ac3, true),
			new Ck(2, "wb", Zeros(1200), true),
			new Ck(0, "db", Fill(1024, 0x80), true),
			new Ck(2, "wb", Zeros(1200), true),
		};
		var v = new Strm { Type = "vids", Handler = "YUY2", Scale = 1, Rate = 25, Length = 2, W = 32, H = 16, Suggested = 1024, Strf = Bih(32, 16, 16, "YUY2", 1024, new byte[0]) };
		var a1 = new Strm { Type = "auds", Scale = 1, Rate = 48000, SampleSize = 1, Length = 1536, Suggested = 512, Strf = Wfx(0x2000, 6, 48000, 48000, 1, 0, new byte[0]) };
		var a2 = new Strm { Type = "auds", Scale = 12, Rate = 576000, SampleSize = 12, Length = 200, Suggested = 1200,
			Strf = Wfx(0xFFFE, 6, 48000, 576000, 12, 16, Cat(LE16(16), LE32(0x3F), pcmGuid)) };
		return Avi(new[] { v, a1, a2 }, cks, 40000, 0, 1024, false, null, null);
	}

	// ---- (d) MJPEG fields + GAB2 subtitles + camera metadata ----
	static byte[] Jpeg(int polarity)
	{
		return Cat(Hex("FF D8 FF E0 00 10"), Asc("AVI1"), U8(polarity), U8(0), Zeros(8), Hex("FF DA 00 08 01 01 00 00 3F 00"), Hex("12 34 56 78"), Hex("FF D9"));
	}
	static byte[] Tag(int id, byte[] data) { return Cat(LE16(id), LE16(data.Length), data); }
	static byte[] SubsMjpg()
	{
		var srt = Asc("1\r\n00:00:00,000 --> 00:00:01,000\r\nHallo Welt\r\n\r\n2\r\n00:00:01,000 --> 00:00:02,000\r\nZweite Zeile\r\n");
		var name = Utf16z("Deutsch");
		var file = Utf16z("sub.srt");
		var gab2 = Cat(Asc("GAB2"), U8(0), LE16(2), LE32(name.Length), name, LE16(4), LE32(file.Length), file, LE16(5), LE32(srt.Length), srt);
		var cks = new List<Ck> {
			new Ck(0, "dc", Cat(Jpeg(1), Jpeg(2)), true), // two fields in one chunk
			new Ck(1, "tx", gab2, true),
			new Ck(0, "dc", Jpeg(1), true),
		};
		var v = new Strm { Type = "vids", Handler = "MJPG", Scale = 1, Rate = 25, Length = 2, W = 16, H = 16, Suggested = MaxSize(cks, 0), Strf = Bih(16, 16, 24, "MJPG", 16 * 16 * 3, new byte[0]) };
		var t = new Strm { Type = "txts", Handler = null, Scale = 1, Rate = 25, Length = 1, Suggested = gab2.Length, Strf = Zeros(4) };
		var idit = Chunk("IDIT", Asc("THU OCT 26 16:46:04 2006\n"), U8(0));
		var nctg = Cat(Tag(0x0001, Asc("NIKON\0")), Tag(0x0002, Asc("COOLPIX P1\0")), Tag(0x0012, Asc("2006:10:26 16:46:04\0")), Tag(0x0013, LE32(2)), Tag(0x0099, LE16(7)));
		var ncdt = List("ncdt", Chunk("ncvr", Asc("0100")), Chunk("nctg", nctg), Chunk("ncth", Hex("FF D8 FF D9")));
		return Avi(new[] { v, t }, cks, 40000, 0, Math.Max(MaxSize(cks, 0), gab2.Length), false, idit, ncdt);
	}

	// ---- (e) A/V interleave ----
	static Strm Yuy2(int frames) { return new Strm { Type = "vids", Handler = "YUY2", Scale = 1, Rate = 25, Length = frames, W = 16, H = 8, Suggested = 256, Strf = Bih(16, 8, 16, "YUY2", 256, new byte[0]) }; }
	static Strm Pcm8k(int bytes, int suggested) { return new Strm { Type = "auds", Scale = 1, Rate = 8000, SampleSize = 1, Length = bytes, Suggested = suggested, Strf = Wfx(1, 1, 8000, 8000, 1, 8, new byte[0]) }; }
	static byte[] InterleaveDrift()
	{
		var cks = new List<Ck> { new Ck(1, "wb", Fill(2000, 0x80), true), new Ck(1, "wb", Fill(2000, 0x80), true) }; // 500 ms preload
		for (int i = 0; i < 150; i++) {
			cks.Add(new Ck(0, "db", Fill(256, 0x80), true));
			cks.Add(new Ck(1, "wb", Fill(352, 0x80), true)); // 44 ms audio per 40 ms video frame
		}
		return Avi(new[] { Yuy2(150), Pcm8k(4000 + 150 * 352, 2000) }, cks, 40000, 0, 2000, false, null, null);
	}
	static byte[] AudioAtEnd()
	{
		var cks = new List<Ck>();
		for (int i = 0; i < 20; i++) cks.Add(new Ck(0, "db", Fill(256, 0x80), true));
		for (int i = 0; i < 10; i++) cks.Add(new Ck(1, "wb", Fill(800, 0x80), true));
		return Avi(new[] { Yuy2(20), Pcm8k(8000, 800) }, cks, 40000, 0, 800, false, null, null);
	}

	// 'idx1' with another order than 'movi': entry i of the index is chunk order[i]
	static byte[] IndexOrder(int[] order)
	{
		var cks = new List<Ck>();
		for (int i = 0; i < 5; i++) cks.Add(new Ck(0, "db", Fill(256, (byte)(0x10 * (i + 1))), true));
		var a = Avi(new[] { Yuy2(5) }, cks, 40000, 0, 256, false, null, null);
		var r = new List<byte>();
		int start = a.Length - 5 * 16;
		foreach (int i in order) r.AddRange(new ArraySegment<byte>(a, start + i * 16, 16));
		var b = Cat(new List<byte>(new ArraySegment<byte>(a, 0, start)).ToArray(), r.ToArray());
		Patch(b, 4, LE32(b.Length - 8));
		Patch(b, start - 4, LE32(r.Count));
		return b;
	}

	// ---- (f) key frame flags against the bitstream ----
	static byte[] Mpeg4KeyFlags()
	{
		var cks = new List<Ck> {
			new Ck(0, "dc", Vop(0, true, 0, 200), true),
			new Ck(0, "dc", Vop(1, true, 1, 60), true),  // P-VOP flagged as key frame
			new Ck(0, "dc", Vop(1, true, 2, 60), false),
			new Ck(0, "dc", Vop(0, true, 3, 200), false), // I-VOP not flagged
			new Ck(0, "dc", new byte[0], false),          // dropped frame
			new Ck(0, "dc", Vop(1, true, 5, 60), false),
		};
		var v = new Strm { Type = "vids", Handler = "XVID", Scale = 1, Rate = 25, Length = 6, W = 320, H = 240, Suggested = MaxSize(cks, 0), Strf = Bih(320, 240, 24, "XVID", 320 * 240 * 3, Vol()) };
		return Avi(new[] { v }, cks, 40000, 0, MaxSize(cks, 0), false, null, null);
	}
	static byte[] H264Sps() { return Hex("67 64 00 1F AC D9 40 50 05 BB 01 10 00 00 03 00 10 00 00 03 03 C0 F1 83 19 60"); }
	static byte[] H264KeyFlags()
	{
		var sc = Hex("00 00 00 01");
		var idr = Cat(sc, H264Sps(), sc, Hex("68 EB EC B2 2C"), sc, Hex("65 88 84 21 A0"), Fill(300, 0x5A));
		var p = Cat(sc, Hex("41 9A 02 04"), Fill(100, 0x5A));
		var iNonIdr = Cat(sc, Hex("41 88 84 21 A0"), Fill(300, 0x5A));         // I slice, nal_unit_type 1
		var rec = Cat(sc, Hex("06 06 01 84 80"), sc, Hex("41 9A 02 04"), Fill(100, 0x5A)); // recovery point SEI + P slice
		var idr2 = Cat(sc, Hex("65 88 84 21 A0"), Fill(300, 0x5A));
		var big = Cat(sc, Hex("41 9A 02 04"), Fill(6000, 0x5A));
		var cks = new List<Ck> {
			new Ck(0, "dc", idr, true), new Ck(0, "dc", p, false), new Ck(0, "dc", iNonIdr, true), new Ck(0, "dc", rec, true),
			new Ck(0, "dc", p, true),     // P flagged as key frame
			new Ck(0, "dc", idr2, false), // IDR not flagged
			new Ck(0, "dc", big, false),
		};
		var v = new Strm { Type = "vids", Handler = "H264", Scale = 1, Rate = 25, Length = 7, W = 1280, H = 720, Suggested = MaxSize(cks, 0), Strf = Bih(1280, 720, 24, "H264", 1280 * 720 * 3, new byte[0]) };
		return Avi(new[] { v }, cks, 40000, 0, MaxSize(cks, 0), false, null, null);
	}

	// ---- (g) OpenDML ----
	static byte[] StdIndex(string chunkId, long baseOff, List<long[]> entries, bool twoField) // entries: offset, size, offset field 2
	{
		var l = new List<byte>(Cat(LE16(twoField ? 3 : 2), U8(twoField ? 1 : 0), U8(1), LE32(entries.Count), Fcc(chunkId), LE32(baseOff), LE32(baseOff >> 32), LE32(0)));
		foreach (var e in entries) { l.AddRange(Cat(LE32(e[0]), LE32(e[1]))); if (twoField) l.AddRange(LE32(e[2])); }
		return l.ToArray();
	}
	static int IndexOf(byte[] a, byte[] p) { for (int i = 0; i + p.Length <= a.Length; i++) { int k = 0; while (k < p.Length && a[i + k] == p[k]) k++; if (k == p.Length) return i; } return -1; }
	static void Patch(byte[] a, int at, byte[] p) { Array.Copy(p, 0, a, at, p.Length); }
	static byte[] Odml()
	{
		const int nSeg1 = 5, nSeg2 = 4, fsize = 256;
		var frame = Fill(fsize, 0x80);
		var v = Yuy2(nSeg1 + nSeg2);
		var indx = Cat(LE16(4), U8(0), U8(0), LE32(2), Fcc("00dc"), Zeros(12), Zeros(4 * 16)); // super index, entries patched below
		var strl = List("strl", Chunk("strh", Strh(v)), Chunk("strf", v.Strf), Chunk("indx", indx));
		var avih = Chunk("avih", Avih(40000, 0, 0x10 | 0x100, nSeg1, 1, fsize, 16, 8));
		var hdrl = List("hdrl", avih, strl, List("odml", Chunk("dmlh", LE32(nSeg1 + nSeg2), Zeros(244))));
		int pos = 12 + hdrl.Length;
		var junk = Chunk("JUNK", Zeros((2048 - (pos + 8 + 12) % 2048) % 2048));
		pos += junk.Length;
		long moviFcc = pos + 8;
		var movi = new List<byte>(); var idx = new List<byte>(); var ent = new List<long[]>();
		long cur = moviFcc + 4;
		for (int i = 0; i < nSeg1; i++) {
			idx.AddRange(Cat(Fcc("00dc"), LE32(0x10), LE32(cur - moviFcc), LE32(fsize)));
			ent.Add(new long[] { cur + 8 - moviFcc, fsize, 0 });
			movi.AddRange(Chunk("00dc", frame));
			cur += 8 + fsize;
		}
		ent[2][0] += 8;         // wrong offset: points into the data of the chunk
		ent[3][1] = fsize - 56; // wrong size
		long ix1Pos = cur;
		var ix1 = Chunk("ix00", StdIndex("00dc", moviFcc, ent, false));
		movi.AddRange(ix1);
		var body1 = Cat(Fcc("AVI "), hdrl, junk, List("movi", movi.ToArray()), Chunk("idx1", idx.ToArray()));
		var seg1 = Cat(Fcc("RIFF"), LE32(body1.Length), body1);
		long movi2Fcc = seg1.Length + 12 + 8;
		var movi2 = new List<byte>(); var ent2 = new List<long[]>();
		cur = movi2Fcc + 4;
		for (int i = 0; i < nSeg2; i++) {
			ent2.Add(new long[] { cur + 8 - movi2Fcc, fsize, cur + 8 - movi2Fcc + fsize / 2 });
			movi2.AddRange(Chunk("00dc", frame));
			cur += 8 + fsize;
		}
		ent2[1][2] = ent2[1][0] + fsize + 100; // second field behind the chunk
		long ix2Pos = cur;
		var ix2 = Chunk("ix00", StdIndex("00dc", movi2Fcc, ent2, true)); // AVI_INDEX_2FIELD
		movi2.AddRange(ix2);
		var body2 = Cat(Fcc("AVIX"), List("movi", movi2.ToArray()));
		var file = Cat(seg1, Fcc("RIFF"), LE32(body2.Length), body2);
		int at = IndexOf(file, Fcc("indx")) + 8 + 24;
		Patch(file, at, Cat(LE32(ix1Pos), LE32(ix1Pos >> 32), LE32(ix1.Length), LE32(nSeg1)));
		Patch(file, at + 16, Cat(LE32(ix2Pos), LE32(ix2Pos >> 32), LE32(ix2.Length), LE32(nSeg2 + 1))); // wrong duration
		return file;
	}

	// ---- (h) codec extra data ----
	class RangeEnc // FFmpeg rangecoder.c encoder, for the FFV1 global header
	{
		List<byte> o = new List<byte>(); int low = 0, range = 0xFF00, outCount = 0, outByte = -1;
		byte[] zero = new byte[256], one = new byte[256];
		public RangeEnc()
		{
			long f1 = 1L << 32, factor = 214748364; int maxP = 248, last = 0; long p = f1 / 2;
			for (int i = 0; i < 128; i++) {
				int p8 = (int)((256 * p + f1 / 2) >> 32);
				if (p8 <= last) p8 = last + 1;
				if (last != 0 && last < 256 && p8 <= maxP) one[last] = (byte)p8;
				p += ((f1 - p) * factor + f1 / 2) >> 32;
				last = p8;
			}
			for (int i = 256 - maxP; i <= maxP; i++) {
				if (one[i] != 0) continue;
				p = ((long)i * f1 + 128) >> 8;
				p += ((f1 - p) * factor + f1 / 2) >> 32;
				int p8 = (int)((256 * p + f1 / 2) >> 32);
				if (p8 <= i) p8 = i + 1;
				if (p8 > maxP) p8 = maxP;
				one[i] = (byte)p8;
			}
			for (int i = 1; i < 255; i++) zero[i] = (byte)(256 - one[256 - i]);
		}
		void Renorm()
		{
			while (range < 0x100) {
				if (outByte < 0) outByte = low >> 8;
				else if (low <= 0xFF00) { o.Add((byte)outByte); for (; outCount > 0; outCount--) o.Add(0xFF); outByte = low >> 8; }
				else if (low >= 0x10000) { o.Add((byte)(outByte + 1)); for (; outCount > 0; outCount--) o.Add(0x00); outByte = (low >> 8) - 0x100; }
				else outCount++;
				low = (low & 0xFF) << 8;
				range <<= 8;
			}
		}
		public void Put(byte[] st, int i, int bit)
		{
			int range1 = (range * st[i]) >> 8;
			if (bit == 0) { range -= range1; st[i] = zero[st[i]]; }
			else { low += range - range1; range = range1; st[i] = one[st[i]]; }
			Renorm();
		}
		public void Symbol(byte[] st, int v) // unsigned put_symbol()
		{
			if (v == 0) { Put(st, 0, 1); return; }
			int e = 0; while ((v >> (e + 1)) != 0) e++;
			Put(st, 0, 0);
			for (int i = 0; i < e; i++) Put(st, 1 + Math.Min(i, 9), 1);
			Put(st, 1 + Math.Min(e, 9), 0);
			for (int i = e - 1; i >= 0; i--) Put(st, 22 + Math.Min(i, 9), (v >> i) & 1);
		}
		public byte[] Finish()
		{
			range = 0xFF; low += 0xFF; Renorm(); range = 0xFF; Renorm();
			if (outByte >= 0) o.Add((byte)outByte);
			for (; outCount > 0; outCount--) o.Add(0xFF);
			return o.ToArray();
		}
	}
	static byte[] Ffv1Header()
	{
		var re = new RangeEnc(); var st = new byte[32];
		for (int i = 0; i < 32; i++) st[i] = 128;
		re.Symbol(st, 3); re.Symbol(st, 4); re.Symbol(st, 1);  // version 3.4, range coder default table
		re.Symbol(st, 0); re.Symbol(st, 8); re.Put(st, 0, 1);  // YCbCr, 8 bit, chroma planes
		re.Symbol(st, 1); re.Symbol(st, 1); re.Put(st, 0, 0);  // chroma shift 1/1, no transparency
		re.Symbol(st, 3); re.Symbol(st, 2);                    // 4x3 slices
		for (int i = 0; i < 40; i++) re.Symbol(st, i % 3);     // stand-in for the quantization tables
		return Cat(re.Finish(), Hex("12 34 56 78"));           // CRC (not checked)
	}
	static byte[] Codecs()
	{
		var hfyu = Cat(Hex("42 10 10 00"), Fill(20, 0x11));                       // v2: median + decorrelate, 16 bpp, interlaced
		var uly2 = Cat(LE32(0x0100000F), Asc("YUY2"), LE32(4), LE32(0x03000801)); // 4 slices, Huffman, interlaced
		var magy = Cat(Asc("MAGY"), LE32(32), U8(7), U8(0x68), U8(12), U8(0), U8(0), U8(0), U8(32), U8(0), LE32(16), LE32(8), LE32(16), LE32(8));
		var w = new BitWriter();
		w.Put(2, 3); w.Put(3, 2); w.Put(2, 1); w.Put(3, 7); w.Put(5, 31); w.Put(1, 0); w.Put(12, 640 / 2 - 1); w.Put(12, 480 / 2 - 1);
		w.Put(1, 0); w.Put(1, 1); w.Put(1, 0); w.Put(1, 0); w.Put(1, 1); w.Put(1, 0); // pulldown, interlace, tfcntr, finterp, reserved, psf
		w.Put(1, 1); w.Put(14, 639); w.Put(14, 479); w.Put(3, 0); w.Put(1, 0);       // display ext 640x480, no aspect/frame rate/color, no HRD
		var wvc1 = Cat(U8(0), Hex("00 00 01 0F"), w.Bytes(), Hex("00 00 01 0E 48 00 00 00"));
		var vid = Cat(U8(1), Asc("vorbis"), LE32(0), U8(2), LE32(44100), LE32(0), LE32(128000), LE32(0), U8(0xB8), U8(1));
		var vcom = Cat(U8(3), Asc("vorbis"), LE32(4), Asc("test"), LE32(0), U8(1));
		var vorbis = Cat(U8(2), U8(vid.Length), U8(vcom.Length), vid, vcom, U8(5), Asc("vorbis"), Fill(20, 0x42));
		var f = new BitWriter();
		f.Put(16, 4096); f.Put(16, 4096); f.Put(24, 0); f.Put(24, 0); f.Put(20, 44100); f.Put(3, 1); f.Put(5, 15); f.Put(36, 441000);
		var flac = Cat(Asc("fLaC"), Hex("80 00 00 22"), f.Bytes(), Zeros(16));
		var st = new[] {
			new Strm { Type = "vids", Handler = "HFYU", Scale = 1, Rate = 25, Length = 1, W = 16, H = 8, Suggested = 64, Strf = Bih(16, 8, 16, "HFYU", 256, hfyu) },
			new Strm { Type = "vids", Handler = "ULY2", Scale = 1, Rate = 25, Length = 1, W = 16, H = 8, Suggested = 64, Strf = Bih(16, 8, 16, "ULY2", 256, uly2) },
			new Strm { Type = "vids", Handler = "M8Y2", Scale = 1, Rate = 25, Length = 1, W = 16, H = 8, Suggested = 64, Strf = Bih(16, 8, 16, "M8Y2", 256, magy) },
			new Strm { Type = "vids", Handler = "FFV1", Scale = 1, Rate = 25, Length = 1, W = 16, H = 8, Suggested = 64, Strf = Bih(16, 8, 12, "FFV1", 192, Ffv1Header()) },
			new Strm { Type = "vids", Handler = "WVC1", Scale = 1, Rate = 25, Length = 1, W = 640, H = 480, Suggested = 64, Strf = Bih(640, 480, 24, "WVC1", 640 * 480 * 3, wvc1) },
			new Strm { Type = "auds", Scale = 1, Rate = 44100, SampleSize = 0, Length = 1, Suggested = 100, Strf = Wfx(0x6750, 2, 44100, 16000, 1, 0, vorbis) },
			new Strm { Type = "auds", Scale = 1, Rate = 44100, SampleSize = 0, Length = 1, Suggested = 100, Strf = Wfx(0xF1AC, 2, 44100, 88200, 1, 16, flac) },
			new Strm { Type = "auds", Scale = 1, Rate = 16000, SampleSize = 1, Length = 100, Suggested = 100, Strf = Wfx(0x0161, 2, 44100, 16000, 1487, 16, Cat(LE32(2048), LE16(0x000F), LE32(0))) },
		};
		var cks = new List<Ck>();
		for (int i = 0; i < 5; i++) cks.Add(new Ck(i, "dc", Fill(64, (byte)(0x10 + i)), true));
		for (int i = 5; i < 8; i++) cks.Add(new Ck(i, "wb", Fill(100, 0x22), true));
		return Avi(st, cks, 40000, 0, 100, false, null, null);
	}

	// ---- (i) XSUB + palette change ----
	static byte[] Xsub(string tc)
	{
		return Cat(Asc(tc), LE16(64), LE16(16), LE16(10), LE16(200), LE16(73), LE16(215), LE16(100), Hex("00 00 00 FF FF FF 80 80 80 00 00 FF"), Hex("00 FF FF FF"), Fill(24, 0x11));
	}
	static byte[] XsubPal()
	{
		var pal = Cat(U8(0), U8(2), LE16(0), Hex("FF 00 00 00 00 FF 00 00"));
		var palBad = Cat(U8(250), U8(10), LE16(0), Zeros(40)); // entries 250..259
		var cks = new List<Ck> {
			new Ck(0, "db", Fill(256, 1), true), new Ck(1, "sb", Xsub("[00:00:01.000-00:00:03.500]"), true), new Ck(0, "pc", pal, false),
			new Ck(0, "db", Fill(256, 2), true), new Ck(1, "sb", Xsub("[00:00:0X.000-00:00:03.500]"), true), new Ck(0, "pc", palBad, false),
			new Ck(0, "db", Fill(256, 3), true),
		};
		var bih8 = Cat(LE32(40), LE32(16), LE32(16), LE16(1), LE16(8), LE32(0), LE32(256), LE32(0), LE32(0), LE32(0), LE32(0), Zeros(1024));
		var v = new Strm { Type = "vids", Handler = "DIB ", Scale = 1, Rate = 25, Length = 3, W = 16, H = 16, Suggested = 256, Strf = bih8 };
		var x = new Strm { Type = "vids", Handler = "DXSA", Scale = 1, Rate = 1000, Length = 2, W = 16, H = 16, Suggested = 100, Strf = Bih(16, 16, 0, "DXSA", 0, new byte[0]) };
		return Avi(new[] { v, x }, cks, 40000, 0, 1064, false, null, null);
	}

	// ---- (j) hostile values ----
	static byte[] Hostile()
	{
		var sc = Hex("00 00 00 01");
		var endless = new byte[90000];
		for (int i = 0; i + 2 < endless.Length; i += 3) endless[i + 2] = 1; // 00 00 01 00 00 01 ...
		var idr = Cat(sc, H264Sps(), sc, Hex("68 EB EC B2 2C"), sc, Hex("65 88 84 21 A0"), Fill(100, 0x5A));
		var palOvf = Cat(U8(200), U8(100), LE16(0), Zeros(400));
		var ixHuge = Cat(LE16(2), U8(0), U8(1), LE32(0x7FFFFFFF), Fcc("00dc"), LE32(0), LE32(0), LE32(0),
			LE32(0xFFFFFFF0), LE32(100), LE32(0x7FFFFFF0), LE32(0x80000010), LE32(16), LE32(0));
		var super = Cat(LE16(4), U8(0), U8(0), LE32(0x40000000), Fcc("00dc"), Zeros(12),
			LE32(0), LE32(0x7FFF0000), LE32(4096), LE32(1), LE32(0), LE32(0), LE32(16), LE32(2));
		var cks = new List<Ck> {
			new Ck(0, "dc", endless, true), new Ck(0, "dc", idr, true), new Ck(0, "pc", palOvf, false),
			new Ck(0, "dc", Cat(sc, Hex("41 9A 02 04"), Fill(50, 0x5A)), false),
			new Ck(0, "", ixHuge, false) { Id = "ix00", NoIdx = true },
		};
		var v = new Strm { Type = "vids", Handler = "H264", Scale = 1, Rate = 25, Length = 3, W = 1280, H = 720, Suggested = 1000, Strf = Bih(1280, 720, 24, "H264", 1280 * 720 * 3, new byte[0]), Indx = super };
		return Avi(new[] { v }, cks, 40000, 0, 1000, false, null, null);
	}

	public static void Generate(string dir)
	{
		Directory.CreateDirectory(dir);
		File.WriteAllBytes(Path.Combine(dir, "mpeg4_packed.avi"), Mpeg4Packed());
		File.WriteAllBytes(Path.Combine(dir, "h264_mp3vbr.avi"), H264Mp3Vbr());
		File.WriteAllBytes(Path.Combine(dir, "ac3_ext.avi"), Ac3Ext());
		File.WriteAllBytes(Path.Combine(dir, "subs_mjpg.avi"), SubsMjpg());
		File.WriteAllBytes(Path.Combine(dir, "interleave_drift.avi"), InterleaveDrift());
		File.WriteAllBytes(Path.Combine(dir, "audio_at_end.avi"), AudioAtEnd());
		File.WriteAllBytes(Path.Combine(dir, "index_reorder.avi"), IndexOrder(new[] { 0, 2, 1, 3, 4 }));
		File.WriteAllBytes(Path.Combine(dir, "index_duplicate.avi"), IndexOrder(new[] { 0, 1, 1, 2, 3, 4 }));
		File.WriteAllBytes(Path.Combine(dir, "mpeg4_keyflags.avi"), Mpeg4KeyFlags());
		File.WriteAllBytes(Path.Combine(dir, "h264_keyflags.avi"), H264KeyFlags());
		File.WriteAllBytes(Path.Combine(dir, "odml.avi"), Odml());
		File.WriteAllBytes(Path.Combine(dir, "codecs.avi"), Codecs());
		File.WriteAllBytes(Path.Combine(dir, "xsub_pal.avi"), XsubPal());
		File.WriteAllBytes(Path.Combine(dir, "hostile.avi"), Hostile());
	}
}
'@

Add-Type -TypeDefinition $source -Language CSharp
$dir = [IO.Path]::GetFullPath($OutDir)
[AviGen]::Generate($dir)
Get-ChildItem $dir -File | Select-Object Name, Length
