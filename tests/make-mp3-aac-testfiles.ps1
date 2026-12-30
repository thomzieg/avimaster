# Generates small synthetic MPEG audio (MP1/MP2/MP3) and AAC (ADTS, LOAS/LATM) files for testing the raw audio
# analysis of the MPEG parser of AVIMaster: Xing/Info + LAME tag, VBRI, CRC, free format, junk, parameter changes,
# truncation, bit reservoir, ADTS/LATM and hostile variants. The audio payload is silence (zero side info / zero data).
#
#   powershell -ExecutionPolicy Bypass -File tests\make-mp3-aac-testfiles.ps1 [-OutDir build\testfiles\mp3aac]

param([string]$OutDir = (Join-Path $PSScriptRoot '..\build\testfiles\mp3aac'))

$source = @'
using System;
using System.Collections.Generic;
using System.IO;
using System.Text;

public static class Mp3AacGen
{
	// ---- helpers ----
	static byte[] Cat(params byte[][] parts) { var l = new List<byte>(); foreach (var p in parts) l.AddRange(p); return l.ToArray(); }
	static byte[] Cat(List<byte[]> parts) { var l = new List<byte>(); foreach (var p in parts) l.AddRange(p); return l.ToArray(); }
	static byte[] A(string s) { return Encoding.ASCII.GetBytes(s); }
	static byte[] B16(int v) { return new byte[] { (byte)(v >> 8), (byte)v }; }
	static byte[] B32(long v) { return new byte[] { (byte)(v >> 24), (byte)(v >> 16), (byte)(v >> 8), (byte)v }; }
	static byte[] Zeros(int n) { return new byte[n]; }
	static void Put(byte[] d, int o, byte[] s) { Array.Copy(s, 0, d, o, s.Length); }
	static byte[] Head(byte[] a, int n) { var r = new byte[n]; Array.Copy(a, r, n); return r; }

	class BW
	{
		List<byte> b = new List<byte>(); int acc = 0, n = 0;
		public void W(long v, int bits) { for (int i = bits - 1; i >= 0; i--) { acc = (acc << 1) | (int)((v >> i) & 1); if (++n == 8) { b.Add((byte)acc); acc = 0; n = 0; } } }
		public byte[] Bytes() { var r = new List<byte>(b); if (n > 0) r.Add((byte)(acc << (8 - n))); return r.ToArray(); }
	}

	// CRC-16 poly 0x8005 MSB first (MPEG audio frame CRC, init 0xFFFF)
	static int Crc16Bits(byte[] d, int off, int nbits, int crc)
	{
		for (int i = 0; i < nbits; i++) {
			int bit = (d[off + (i >> 3)] >> (7 - (i & 7))) & 1, top = (crc >> 15) & 1;
			crc = (crc << 1) & 0xFFFF;
			if (bit != top) crc ^= 0x8005;
		}
		return crc;
	}
	// CRC-16/ARC (LAME info tag CRC and music CRC)
	static int CrcArc(byte[] d, int off, int n, int crc)
	{
		for (int i = 0; i < n; i++) {
			crc ^= d[off + i];
			for (int j = 0; j < 8; j++) crc = (crc & 1) != 0 ? (crc >> 1) ^ 0xA001 : crc >> 1;
		}
		return crc;
	}

	// ---- MPEG audio ----
	// ver: 3 = MPEG-1, 2 = MPEG-2, 0 = MPEG-2.5
	static readonly int[][] BrV1 = { new[] { 0, 32, 64, 96, 128, 160, 192, 224, 256, 288, 320, 352, 384, 416, 448 }, new[] { 0, 32, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 384 }, new[] { 0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320 } };
	static readonly int[][] BrV2 = { new[] { 0, 32, 48, 56, 64, 80, 96, 112, 128, 144, 160, 176, 192, 224, 256 }, new[] { 0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160 }, new[] { 0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160 } };
	static int Br(int ver, int layer, int idx) { return (ver == 3 ? BrV1 : BrV2)[layer - 1][idx]; }
	static int SR(int ver, int srIdx) { int[] r = { 44100, 48000, 32000 }; return r[srIdx] / (ver == 3 ? 1 : (ver == 2 ? 2 : 4)); }
	static int Spf(int ver, int layer) { return layer == 1 ? 384 : ((layer == 3 && ver != 3) ? 576 : 1152); }
	static int SideInfoLen(int ver, int mode) { bool mono = mode == 3; return ver == 3 ? (mono ? 17 : 32) : (mono ? 9 : 17); }
	static int FrameSize(int ver, int layer, int brIdx, int srIdx, bool pad, int freeSize)
	{
		int slot = layer == 1 ? 4 : 1;
		if (brIdx == 0) return freeSize + (pad ? slot : 0);
		int br = Br(ver, layer, brIdx), sr = SR(ver, srIdx);
		if (layer == 1) return (12 * br * 1000 / sr) * 4 + (pad ? 4 : 0);
		return Spf(ver, layer) / 8 * br * 1000 / sr + (pad ? 1 : 0);
	}

	// Layer III side info, blockTypes cycled over granules/channels (0 normal, 1 start, 2 short, 3 stop)
	static byte[] SideInfo(int ver, int mode, int mdb, int[] bt)
	{
		var w = new BW(); bool m1 = ver == 3; int nch = mode == 3 ? 1 : 2, k = 0;
		w.W(mdb, m1 ? 9 : 8); w.W(0, m1 ? (nch == 1 ? 5 : 3) : (nch == 1 ? 1 : 2));
		if (m1) w.W(0, 4 * nch);
		for (int gr = 0; gr < (m1 ? 2 : 1); gr++)
			for (int ch = 0; ch < nch; ch++) {
				int t = bt != null ? bt[k++ % bt.Length] : 0;
				w.W(0, 12); w.W(0, 9); w.W(0, 8); w.W(0, m1 ? 4 : 9);
				if (t == 0) { w.W(0, 1); w.W(0, 15); w.W(0, 4); w.W(0, 3); }
				else { w.W(1, 1); w.W(t, 2); w.W(0, 1); w.W(0, 10); w.W(0, 9); }
				if (m1) w.W(0, 1);
				w.W(0, 1); w.W(0, 1);
			}
		return w.Bytes();
	}

	class F
	{
		public int Ver = 3, Layer = 3, BrIdx = 9, SrIdx = 0, Mode = 1, ModeExt = 0, Mdb = 0, FreeSize = 0;
		public bool Crc = false, Pad = false, BadCrc = false;
		public int[] Bt = null;
		public F Clone() { return (F)MemberwiseClone(); }
	}

	static byte[] Frame(F p)
	{
		int size = FrameSize(p.Ver, p.Layer, p.BrIdx, p.SrIdx, p.Pad, p.FreeSize);
		var f = new byte[size];
		f[0] = 0xFF;
		f[1] = (byte)(0xE0 | (p.Ver << 3) | ((4 - p.Layer) << 1) | (p.Crc ? 0 : 1));
		f[2] = (byte)((p.BrIdx << 4) | (p.SrIdx << 2) | (p.Pad ? 2 : 0));
		f[3] = (byte)((p.Mode << 6) | (p.ModeExt << 4) | 0x04);
		int o = 4 + (p.Crc ? 2 : 0);
		if (p.Layer == 3) Put(f, o, SideInfo(p.Ver, p.Mode, p.Mdb, p.Bt));
		if (p.Crc) {
			int nbits = 0;
			if (p.Layer == 3) nbits = SideInfoLen(p.Ver, p.Mode) * 8;
			else if (p.Layer == 1) nbits = (p.Mode == 3 ? 32 : (p.Mode == 1 ? 32 + (p.ModeExt + 1) * 4 : 64)) * 4;
			int c = Crc16Bits(f, 2, 16, 0xFFFF);
			c = Crc16Bits(f, 6, nbits, c);
			if (p.Layer == 2) c = 0x1234; // not computed for Layer II
			if (p.BadCrc) c ^= 0x5A5A;
			f[4] = (byte)(c >> 8); f[5] = (byte)c;
		}
		return f;
	}

	// CBR padding pattern like an encoder (Layer II/III)
	static List<byte[]> CbrFrames(F p, int n)
	{
		var l = new List<byte[]>();
		int sr = SR(p.Ver, p.SrIdx), br = Br(p.Ver, p.Layer, p.BrIdx);
		long rest = 0, num = (long)Spf(p.Ver, p.Layer) / 8 * br * 1000;
		for (int i = 0; i < n; i++) {
			var q = p.Clone();
			rest += num % sr;
			q.Pad = rest >= sr;
			if (q.Pad) rest -= sr;
			l.Add(Frame(q));
		}
		return l;
	}

	static int RG(int name, int orig, double db) { int v = (int)Math.Round(Math.Abs(db) * 10); return (name << 13) | (orig << 10) | (db < 0 ? 0x200 : 0) | (v & 0x1FF); }

	// LAME extension (36 bytes, tag CRC filled in later)
	static byte[] Lame(string ver, int method, int lowpass, double peak, int radio, int audiophile, int flags, int abr, int delay, int padding, int misc, int gain, int preset, long musicLen, int musicCrc)
	{
		var l = new byte[36];
		var v = A(ver); Array.Copy(v, l, Math.Min(9, v.Length));
		l[9] = (byte)((1 << 4) | method);
		l[10] = (byte)(lowpass / 100);
		Put(l, 11, B32((long)(peak * 8388608.0)));
		Put(l, 15, B16(radio)); Put(l, 17, B16(audiophile));
		l[19] = (byte)flags; l[20] = (byte)abr;
		l[21] = (byte)(delay >> 4); l[22] = (byte)(((delay & 15) << 4) | (padding >> 8)); l[23] = (byte)padding;
		l[24] = (byte)misc; l[25] = (byte)(sbyte)gain;
		Put(l, 26, B16(preset));
		Put(l, 28, B32(musicLen)); Put(l, 32, B16(musicCrc));
		return l;
	}

	// Xing/Info frame with all four fields and an optional LAME extension (tag CRC over the bytes before it)
	static byte[] XingFrame(F p, bool vbr, long frames, long bytes, byte[] toc, int quality, byte[] lame, long flags = 0x0F)
	{
		var q = p.Clone(); q.Crc = false; q.Pad = false; q.Mdb = 0; q.Bt = null;
		var f = Frame(q);
		int o = 4 + SideInfoLen(p.Ver, p.Mode);
		Put(f, o, A(vbr ? "Xing" : "Info"));
		Put(f, o + 4, B32(flags));
		int k = o + 8;
		if (k + 116 <= f.Length) {
			Put(f, k, B32(frames)); Put(f, k + 4, B32(bytes)); Put(f, k + 8, toc); Put(f, k + 108, B32(quality));
			k += 112;
			if (lame != null && k + 36 <= f.Length) {
				Put(f, k, lame);
				int crc = CrcArc(f, 0, k + 34, 0);
				Put(f, k + 34, B16(crc));
			}
		}
		return f;
	}

	static byte[] Toc(List<byte[]> frames)
	{
		long total = 0; foreach (var f in frames) total += f.Length;
		var toc = new byte[100]; long pos = 0; int n = frames.Count, idx = 0;
		for (int i = 0; i < 100; i++) {
			int fi = (int)((long)i * n / 100);
			while (idx < fi) pos += frames[idx++].Length;
			toc[i] = (byte)Math.Min(255, pos * 256 / Math.Max(1, total));
		}
		return toc;
	}

	static byte[] Id3v2(string title, int padding)
	{
		var t = Cat(A("TIT2"), B32(title.Length + 1), B16(0), new byte[] { 0 }, A(title));
		int size = t.Length + padding;
		return Cat(A("ID3"), new byte[] { 3, 0, 0, (byte)((size >> 21) & 0x7F), (byte)((size >> 14) & 0x7F), (byte)((size >> 7) & 0x7F), (byte)(size & 0x7F) }, t, Zeros(padding));
	}
	static byte[] Id3v1(string title)
	{
		var b = new byte[128]; Put(b, 0, A("TAG")); var t = A(title); Array.Copy(t, 0, b, 3, Math.Min(30, t.Length)); b[127] = 12; return b;
	}

	static byte[] Section(string sig, int size) { var b = new byte[size]; for (int i = 0; i < size; i++) b[i] = 0x20; Put(b, 0, A(sig)); return b; }
	static byte[] LE32(int v) { return new byte[] { (byte)v, (byte)(v >> 8), (byte)(v >> 16), (byte)(v >> 24) }; }
	// MusicMatch tag at file position nPos: [header], image extension, image, unused, version information, meta data, offsets, footer
	static byte[] MusicMatch(bool header, int image, int meta)
	{
		int o = 1000;
		var img = Cat(A("jpg "), LE32(image), Section("", image), Zeros(4));
		int v = o + img.Length;
		var foot = Section("Brava Software Inc.", 48); Put(foot, 32, A("3.10"));
		return Cat(header ? Section("18273645\0\0" + "1.010000", 256) : new byte[0], img, Section("18273645\0\0" + "1.010000", 256), Section("", meta),
			LE32(o), LE32(o + 4), LE32(o + 8 + image), LE32(v), LE32(v + 256), foot);
	}
	static byte[] Mgix() { var b = new byte[128]; Put(b, 0, A("MGIX")); return b; }

	// LAME CBR/VBR file: Info/Xing + LAME frame, music length includes the tag frame, music CRC over the frames behind it
	static byte[] LameFile(F tagParams, List<byte[]> audio, bool vbr, string ver, int method, int preset, int abr, int delay, int padding, int radio, int audiophile, double peak)
	{
		var a = Cat(audio);
		int tagSize = FrameSize(tagParams.Ver, 3, tagParams.BrIdx, tagParams.SrIdx, false, 0);
		int mcrc = CrcArc(a, 0, a.Length, 0);
		var lame = Lame(ver, method, 17000, peak, radio, audiophile, 0x10 | 4, abr, delay, padding, (1 << 6) | (3 << 2), 0, preset, tagSize + a.Length, mcrc);
		var tag = XingFrame(tagParams, vbr, audio.Count, tagSize + a.Length, Toc(audio), vbr ? 57 : 0, lame);
		return Cat(tag, a);
	}

	// ---- AAC ----
	static byte[] Adts(int id, int profile, int sfi, int ch, int len, int fullness, bool crc)
	{
		var f = new byte[len];
		f[0] = 0xFF; f[1] = (byte)(0xF0 | (id << 3) | (crc ? 0 : 1));
		f[2] = (byte)((profile << 6) | (sfi << 2) | (ch >> 2));
		f[3] = (byte)(((ch & 3) << 6) | ((len >> 11) & 3));
		f[4] = (byte)(len >> 3); f[5] = (byte)(((len & 7) << 5) | (fullness >> 6)); f[6] = (byte)((fullness & 0x3F) << 2);
		if (crc && len >= 9) { f[7] = 0xBE; f[8] = 0xEF; }
		return f;
	}
	static byte[] Loas(byte[] payload) { int n = payload.Length; return Cat(new byte[] { 0x56, (byte)(0xE0 | (n >> 8)), (byte)n }, payload); }
	static byte[] LatmPayload(bool config, int auLen)
	{
		var w = new BW();
		w.W(config ? 0 : 1, 1); // useSameStreamMux
		if (config) {
			w.W(0, 1); // audioMuxVersion
			w.W(1, 1); w.W(0, 6); w.W(0, 4); w.W(0, 3); // allStreamsSameTimeFraming, numSubFrames, numProgram, numLayer
			w.W(2, 5); w.W(3, 4); w.W(2, 4); // ASC: AAC LC, 48 kHz, stereo
			w.W(0, 1); w.W(0, 1); w.W(0, 1); // frameLengthFlag, dependsOnCoreCoder, extensionFlag
			w.W(0, 3); w.W(0xFF, 8); // frameLengthType 0, latmBufferFullness
			w.W(0, 1); w.W(0, 1); // otherDataPresent, crcCheckPresent
		}
		w.W(auLen, 8); // PayloadLengthInfo (< 255)
		for (int i = 0; i < auLen; i++) w.W(0, 8);
		return w.Bytes();
	}

	static void Save(string dir, string name, byte[] data) { File.WriteAllBytes(Path.Combine(dir, name), data); }

	public static void Generate(string dir)
	{
		Directory.CreateDirectory(dir);
		string hdir = Path.Combine(dir, "hostile");
		Directory.CreateDirectory(hdir);

		// 1. CBR 128 kbit/s 44.1 kHz joint stereo, Info + LAME tag (delay 576, padding, ReplayGain)
		{
			var p = new F { BrIdx = 9 };
			var audio = CbrFrames(p, 50);
			Save(dir, "cbr_info_lame.mp3", LameFile(p, audio, false, "LAME3.100", 1, 0, 128, 576, 1105, RG(1, 3, -6.3), RG(2, 1, 2.0), 0.95));
		}
		// 2. VBR (V2) with Xing + LAME, mixed bitrates and block types, ID3v2 with zero padding, ID3v1
		{
			var p = new F { BrIdx = 9 };
			int[] brs = { 9, 10, 11, 12, 8, 7, 13, 10, 9, 11 };
			var audio = new List<byte[]>();
			for (int i = 0; i < 60; i++) {
				var q = p.Clone(); q.BrIdx = brs[i % brs.Length];
				q.Bt = (i % 7 == 3) ? new[] { 1, 1, 2, 2 } : ((i % 7 == 4) ? new[] { 2, 2, 3, 3 } : null);
				audio.Add(Frame(q));
			}
			Save(dir, "vbr_xing_lame_v2.mp3", Cat(Id3v2("VBR V2", 64), LameFile(p, audio, true, "LAME3.99r", 4, 480, 32, 576, 300, RG(1, 3, -4.1), 0, 0.5), Id3v1("vbr v2")));
		}
		// 2a. two ID3v2 tags in front; MusicMatch (with/without header and image), MGIX and two ID3v1 tags at the end; Info tag without CRC
		{
			var p = new F { BrIdx = 9 };
			var audio = CbrFrames(p, 50);
			var a = LameFile(p, audio, false, "LAME3.90", 1, 0, 128, 576, 1105, 0, 0, 0.95);
			Save(dir, "tags_two_id3v2.mp3", Cat(Id3v2("First", 100), Id3v2("Second", 20), a));
			Save(dir, "tags_musicmatch_mgix.mp3", Cat(a, MusicMatch(true, 500, 7868), Mgix(), Id3v1("first"), Id3v1("second")));
			Save(dir, "tags_musicmatch_noheader.mp3", Cat(a, MusicMatch(false, 0, 8132), Id3v1("mm")));
			for (int i = 0; i + 4 < 400; i++)
				if (a[i] == 'L' && a[i + 1] == 'A' && a[i + 2] == 'M' && a[i + 3] == 'E') { a[i + 34] = a[i + 35] = 0; break; }
			Save(dir, "lame_no_tag_crc.mp3", a);
		}
		// 3. VBR with a Fraunhofer VBRI header
		{
			var p = new F { BrIdx = 9 };
			int[] brs = { 9, 11, 7, 10, 12 };
			var audio = new List<byte[]>();
			for (int i = 0; i < 40; i++) { var q = p.Clone(); q.BrIdx = brs[i % brs.Length]; audio.Add(Frame(q)); }
			var a = Cat(audio);
			var f = Frame(p);
			var v = new List<byte>(); v.AddRange(A("VBRI")); v.AddRange(B16(1)); v.AddRange(B16(0x0480)); v.AddRange(B16(75));
			v.AddRange(B32(f.Length + a.Length)); v.AddRange(B32(audio.Count)); v.AddRange(B16(10)); v.AddRange(B16(1)); v.AddRange(B16(2)); v.AddRange(B16(4));
			for (int i = 0; i < 10; i++) { int s = 0; for (int j = 0; j < 4; j++) s += audio[i * 4 + j].Length; v.AddRange(B16(s)); }
			Put(f, 36, v.ToArray());
			Save(dir, "vbr_vbri.mp3", Cat(f, a));
		}
		// 4. CRC protected frames (48 kHz, no padding), frame 7 with a wrong CRC
		{
			var l = new List<byte[]>();
			for (int i = 0; i < 20; i++) l.Add(Frame(new F { SrIdx = 1, Crc = true, Mode = 0, BadCrc = i == 7, Bt = (i % 5 == 2) ? new[] { 2, 2, 2, 2 } : null }));
			Save(dir, "crc.mp3", Cat(l));
			var l1 = new List<byte[]>();
			for (int i = 0; i < 20; i++) l1.Add(Frame(new F { Layer = 1, BrIdx = 12, SrIdx = 1, Crc = true, Mode = 1, ModeExt = 1 }));
			Save(dir, "crc_layer1.mp1", Cat(l1));
			var lm = new List<byte[]>();
			for (int i = 0; i < 20; i++) lm.Add(Frame(new F { Ver = 2, BrIdx = 8, SrIdx = 1, Crc = true, Mode = 3, BadCrc = i == 3 }));
			Save(dir, "crc_mpeg2_mono.mp3", Cat(lm));
		}
		// 5. free format (bitrate_index 0), 600 bytes per frame at 44.1 kHz
		{
			var l = new List<byte[]>();
			for (int i = 0; i < 30; i++) l.Add(Frame(new F { BrIdx = 0, FreeSize = 600, Pad = i % 3 == 1 }));
			Save(dir, "freeformat.mp3", Cat(l));
		}
		// 6. errors: main_data_begin > 0 in the first frame, junk, sample rate change, truncated last frame
		{
			var l = new List<byte[]>();
			var p = new F { BrIdx = 9, Mode = 0 };
			var a = CbrFrames(p, 20);
			var f0 = (byte[])a[0].Clone();
			var q0 = p.Clone(); q0.Mdb = 100; q0.Pad = (f0[2] & 2) != 0; f0 = Frame(q0);
			l.Add(f0);
			for (int i = 1; i < 10; i++) l.Add(a[i]);
			l.Add(A("JUNK-JUNK-JUNK-JUNK-JUNK-JUNK-JUNK-JUNK-JUNK-JUNK-JUNK-JUNK-JUNK-JUNK-JUNK-JUNK-JUNK-JUNK-JUNK-JUNK!"));
			for (int i = 10; i < 20; i++) l.Add(a[i]);
			var p48 = new F { BrIdx = 9, SrIdx = 1, Mode = 0 };
			for (int i = 0; i < 10; i++) l.Add(Frame(p48));
			var last = Frame(p48);
			l.Add(Head(last, last.Length / 2));
			Save(dir, "errors.mp3", Cat(l));
		}
		// 7. MPEG-1 Layer II, 192 kbit/s 48 kHz, CRC (not checked for Layer II)
		{
			var l = new List<byte[]>();
			for (int i = 0; i < 30; i++) l.Add(Frame(new F { Layer = 2, BrIdx = 10, SrIdx = 1, Mode = 0, Crc = true }));
			Save(dir, "layer2.mp2", Cat(l));
		}
		// 8. raw AAC ADTS: LC 44.1 kHz stereo, VBR (buffer fullness 0x7FF), ID3v2 prefix (+ zero padding), ID3v1 suffix
		{
			var l = new List<byte[]>();
			l.Add(Id3v2("ADTS test", 0));
			l.Add(Zeros(100));
			for (int i = 0; i < 40; i++) l.Add(Adts(0, 1, 4, 2, 300 + (i * 37) % 200, 0x7FF, false));
			l.Add(Id3v1("adts"));
			Save(dir, "aac_adts.aac", Cat(l));
			var l2 = new List<byte[]>();
			for (int i = 0; i < 20; i++) l2.Add(Adts(1, 1, 3, 1, 200, 0x100, true));
			Save(dir, "aac_adts_crc.aac", Cat(l2));
		}
		// 9. LOAS/LATM AAC LC 48 kHz stereo, StreamMuxConfig every 10th frame
		{
			var l = new List<byte[]>();
			for (int i = 0; i < 30; i++) l.Add(Loas(LatmPayload(i % 10 == 0, 100 + i % 50)));
			Save(dir, "aac.latm", Cat(l));
		}

		// ---- hostile ----
		{
			var p = new F { BrIdx = 9 };
			var audio = CbrFrames(p, 5);
			var lame = Lame("LAME3.100", 1, 17000, 1.0, 0, 0, 0, 128, 4095, 4095, 0, -128, 0x7FF, 0xFFFFFFFFL, 0);
			Save(hdir, "xing_huge.mp3", Cat(XingFrame(p, true, 0xFFFFFFFFL, 0xFFFFFFFFL, Toc(audio), 0, lame), Cat(audio)));
			var pm = new F { Ver = 2, BrIdx = 1, SrIdx = 0, Mode = 3 }; // 8 kbit/s 22.05 kHz mono: 26 bytes per frame
			var lx = new List<byte[]>();
			var fx = Frame(pm); Put(fx, 13, A("Xing")); Put(fx, 17, B32(0xFFFFFFFFL)); lx.Add(fx);
			for (int i = 0; i < 10; i++) lx.Add(Frame(pm));
			Save(hdir, "xing_flags_overflow.mp3", Cat(lx));
			// VBRI with 65535 TOC entries / entry size 0
			var f = Frame(p);
			Put(f, 36, Cat(A("VBRI"), B16(1), B16(0), B16(0), B32(0xFFFFFFFFL), B32(0xFFFFFFFFL), B16(65535), B16(65535), B16(4), B16(65535)));
			Save(hdir, "vbri_toc_huge.mp3", Cat(f, Cat(audio)));
			var f2 = Frame(p);
			Put(f2, 36, Cat(A("VBRI"), B16(1), B16(0), B16(0), B32(0), B32(0), B16(10), B16(1), B16(0), B16(1)));
			Save(hdir, "vbri_entry_size0.mp3", Cat(f2, Cat(audio)));
			// ADTS frame_length 0 and 7 between valid frames
			var la = new List<byte[]>();
			for (int i = 0; i < 20; i++) {
				la.Add(Adts(0, 1, 4, 2, 300, 0x7FF, false));
				if (i % 4 == 1) { var z = Adts(0, 1, 4, 2, 7, 0x7FF, false); z[3] &= 0xFC; z[4] = 0; z[5] &= 0x1F; la.Add(Cat(z, Zeros(20))); }
				if (i % 4 == 3) la.Add(Adts(0, 1, 4, 2, 7, 0x7FF, false));
			}
			Save(hdir, "adts_bad_length.aac", Cat(la));
			// endless junk: one frame + 2 MB random + 1 MB 0xFF + 1 MB free format look-alikes + one frame
			var rnd = new byte[2 * 1024 * 1024]; uint x = 12345; for (int i = 0; i < rnd.Length; i++) { x = x * 1664525 + 1013904223; rnd[i] = (byte)(x >> 24); }
			var ff = new byte[1024 * 1024]; for (int i = 0; i < ff.Length; i++) ff[i] = 0xFF;
			var fl = new byte[1024 * 1024]; for (int i = 0; i < fl.Length; i += 4) { fl[i] = 0xFF; fl[i + 1] = 0xFB; fl[i + 2] = 0x00; fl[i + 3] = 0x00; }
			Save(hdir, "endless_junk.mp3", Cat(Frame(p), rnd, ff, fl, Frame(p)));
			Save(hdir, "tiny_truncated.mp3", Cat(new byte[] { 0xFF, 0xFB, 0x90, 0x44 }, Zeros(16)));
			var lz = new List<byte[]>(); for (int i = 0; i < 100000; i++) lz.Add(new byte[] { 0x56, 0xE0, 0x00 });
			Save(hdir, "latm_empty_frames.latm", Cat(lz));
			var lf = new List<byte[]>(); for (int i = 0; i < 3; i++) lf.Add(Frame(new F { BrIdx = 0, FreeSize = 500 }));
			var lastf = Frame(new F { BrIdx = 0, FreeSize = 500 }); lf.Add(Head(lastf, 100));
			Save(hdir, "free_truncated.mp3", Cat(lf));
			// LAME tag with a wrong tag CRC and wrong music length / CRC
			var good = LameFile(p, CbrFrames(p, 10), false, "LAME3.100", 1, 0, 128, 576, 500, 0, 0, 0.5);
			good[190] ^= 0xFF; good[188] ^= 0x01;
			Save(hdir, "lame_bad_crc.mp3", good);
		}
	}
}
'@

if (-not ([System.Management.Automation.PSTypeName]'Mp3AacGen').Type) {
	Add-Type -TypeDefinition $source -Language CSharp
}
$dir = [System.IO.Path]::GetFullPath($OutDir)
[Mp3AacGen]::Generate($dir)
Get-ChildItem -Path $dir -Recurse -File | Select-Object FullName, Length | Format-Table -AutoSize
