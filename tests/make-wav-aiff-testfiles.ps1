# Generates small synthetic WAV/Wave64/AIFF/AIFF-C/CAF files for testing the RIFFSpecParser of AVIMaster:
# Wave64 and CAF parsing, AIFF-C details, WAVE consistency checks, level statistics and compressed/non-PCM payloads.
#
#   powershell -ExecutionPolicy Bypass -File tests\make-wav-aiff-testfiles.ps1 [-OutDir build\testfiles\wavaiff]

param([string]$OutDir = (Join-Path $PSScriptRoot '..\build\testfiles\wavaiff'))

$source = @'
using System;
using System.Collections.Generic;
using System.IO;
using System.Text;

public static class WavAiffGen
{
	// ---- helpers ----
	static byte[] Cat(params byte[][] parts) { var l = new List<byte>(); foreach (var p in parts) l.AddRange(p); return l.ToArray(); }
	static byte[] U8(int v) { return new byte[] { (byte)v }; }
	static byte[] L16(int v) { return new byte[] { (byte)v, (byte)(v >> 8) }; }
	static byte[] L32(long v) { return new byte[] { (byte)v, (byte)(v >> 8), (byte)(v >> 16), (byte)(v >> 24) }; }
	static byte[] L64(ulong v) { return Cat(L32((long)(v & 0xffffffff)), L32((long)(v >> 32))); }
	static byte[] B16(int v) { return new byte[] { (byte)(v >> 8), (byte)v }; }
	static byte[] B32(long v) { return new byte[] { (byte)(v >> 24), (byte)(v >> 16), (byte)(v >> 8), (byte)v }; }
	static byte[] B64(ulong v) { return Cat(B32((long)(v >> 32)), B32((long)(v & 0xffffffff))); }
	static byte[] BF(float f) { var b = BitConverter.GetBytes(f); Array.Reverse(b); return b; }
	static byte[] BD(double d) { var b = BitConverter.GetBytes(d); Array.Reverse(b); return b; }
	static byte[] A(string s) { return Encoding.GetEncoding(28591).GetBytes(s); }
	static byte[] Z(string s) { return Cat(A(s), new byte[] { 0 }); }
	static byte[] Fix(string s, int n) { var b = new byte[n]; var a = A(s); Array.Copy(a, b, Math.Min(n, a.Length)); return b; }
	static byte[] Zeros(int n) { return new byte[n]; }
	static byte[] Fill(int n, byte v) { var b = new byte[n]; for (int i = 0; i < n; i++) b[i] = v; return b; }
	static byte[] Ramp(int n) { var b = new byte[n]; for (int i = 0; i < n; i++) b[i] = (byte)i; return b; }
	static void W(string dir, string name, byte[] b) { File.WriteAllBytes(Path.Combine(dir, name), b); }

	// 80 bit IEEE extended, big endian (AIFF sample rate)
	static byte[] Ext80(double x)
	{
		if (x == 0) return Zeros(10);
		int e = (int)Math.Floor(Math.Log(x, 2));
		double m = x / Math.Pow(2, e);
		if (m >= 2) { m /= 2; e++; } else if (m < 1) { m *= 2; e--; }
		ulong mant = (ulong)(m * 9223372036854775808.0); // m * 2^63
		return Cat(B16(16383 + e), B64(mant));
	}

	// RIFF chunk (little endian size, padded)
	static byte[] Ck(string fcc, params byte[][] parts) { var p = Cat(parts); return Cat(A(fcc), L32(p.Length), p, (p.Length & 1) != 0 ? Zeros(1) : new byte[0]); }
	static byte[] CkNoPad(string fcc, params byte[][] parts) { var p = Cat(parts); return Cat(A(fcc), L32(p.Length), p); }
	static byte[] Riff(params byte[][] chunks) { var p = Cat(chunks); return Cat(A("RIFF"), L32(p.Length + 4), A("WAVE"), p); }
	static byte[] Fmt(int tag, int ch, int rate, int bits) { int ba = ch * ((bits + 7) / 8); return Ck("fmt ", L16(tag), L16(ch), L32(rate), L32(rate * ba), L16(ba), L16(bits)); }
	// AIFF chunk (big endian size, padded)
	static byte[] Bk(string fcc, params byte[][] parts) { var p = Cat(parts); return Cat(A(fcc), B32(p.Length), p, (p.Length & 1) != 0 ? Zeros(1) : new byte[0]); }
	static byte[] Form(string type, params byte[][] chunks) { var p = Cat(chunks); return Cat(A("FORM"), B32(p.Length + 4), A(type), p); }
	static byte[] Comm(int ch, long frames, int bits, double rate) { return Bk("COMM", B16(ch), B32(frames), B16(bits), Ext80(rate)); }
	static byte[] CommC(int ch, long frames, int bits, double rate, string comp, string name) { var n = A(name); var ps = Cat(U8(n.Length), n, (n.Length & 1) == 0 ? Zeros(1) : new byte[0]); return Bk("COMM", B16(ch), B32(frames), B16(bits), Ext80(rate), A(comp), ps); }
	static byte[] Ssnd(byte[] data) { return Bk("SSND", B32(0), B32(0), data); }
	static byte[] Fver() { return Bk("FVER", B32(0xA2805140)); }
	static byte[] PStr(string s) { var n = A(s); return Cat(U8(n.Length), n, (n.Length & 1) == 0 ? Zeros(1) : new byte[0]); }
	// CAF chunk (big endian 64 bit size, no padding)
	static byte[] Cc(string fcc, params byte[][] parts) { var p = Cat(parts); return Cat(A(fcc), B64((ulong)p.Length), p); }
	static byte[] CcSize(string fcc, long size, params byte[][] parts) { return Cat(A(fcc), B64((ulong)size), Cat(parts)); }
	static byte[] Caf(params byte[][] chunks) { return Cat(A("caff"), B16(1), B16(0), Cat(chunks)); }
	static byte[] Desc(double rate, string fmt, int flags, int bpp, int fpp, int ch, int bits) { return Cc("desc", BD(rate), A(fmt), B32(flags), B32(bpp), B32(fpp), B32(ch), B32(bits)); }
	static byte[] Varint(ulong v) { var l = new List<byte>(); l.Insert(0, (byte)(v & 0x7F)); v >>= 7; while (v != 0) { l.Insert(0, (byte)(0x80 | (v & 0x7F))); v >>= 7; } return l.ToArray(); }
	// Wave64
	static readonly byte[] W64Suffix = { 0xF3, 0xAC, 0xD3, 0x11, 0x8C, 0xD1, 0x00, 0xC0, 0x4F, 0x8E, 0xDB, 0x8A };
	static readonly byte[] W64Riff = { 0x72, 0x69, 0x66, 0x66, 0x2E, 0x91, 0xCF, 0x11, 0xA5, 0xD6, 0x28, 0xDB, 0x04, 0xC1, 0x00, 0x00 };
	static readonly byte[] W64List = { 0x6C, 0x69, 0x73, 0x74, 0x2F, 0x91, 0xCF, 0x11, 0xA5, 0xD6, 0x28, 0xDB, 0x04, 0xC1, 0x00, 0x00 };
	static readonly byte[] W64Marker = { 0x56, 0x62, 0xF7, 0xAB, 0x2D, 0x39, 0xD2, 0x11, 0x86, 0xC7, 0x00, 0xC0, 0x4F, 0x8E, 0xDB, 0x8A };
	static byte[] Wg(string fcc) { return Cat(A(fcc), W64Suffix); }
	static byte[] Wk(byte[] guid, params byte[][] parts) { var p = Cat(parts); int pad = (8 - (p.Length % 8)) % 8; return Cat(guid, L64((ulong)(p.Length + 24)), p, Zeros(pad)); }
	static byte[] WkSize(byte[] guid, ulong size, params byte[][] parts) { return Cat(guid, L64(size), Cat(parts)); }
	static byte[] W64(params byte[][] chunks) { var p = Cat(chunks); return Cat(W64Riff, L64((ulong)(p.Length + 40)), Wg("wave"), p); }
	static byte[] WkPadIn(byte[] guid, params byte[][] parts) { var p = Cat(parts); int pad = (8 - (p.Length % 8)) % 8; return Cat(guid, L64((ulong)(p.Length + pad + 24)), p, Zeros(pad)); } // size includes the padding (FFmpeg)

	// ---- samples ----
	static short S16(double v) { double x = Math.Round(v * 32768.0); if (x > 32767) x = 32767; if (x < -32768) x = -32768; return (short)x; }
	static byte[] Pcm16Sine(int frames, int ch, double amp, double freq, int rate, bool be)
	{
		var b = new byte[frames * ch * 2];
		for (int i = 0; i < frames; i++)
			for (int c = 0; c < ch; c++) {
				short s = S16(amp * Math.Sin(2 * Math.PI * freq * i / rate + c));
				int o = (i * ch + c) * 2;
				if (be) { b[o] = (byte)(s >> 8); b[o + 1] = (byte)s; } else { b[o] = (byte)s; b[o + 1] = (byte)(s >> 8); }
			}
		return b;
	}
	static byte[] FloatSine(int frames, int ch, double amp, bool be)
	{
		var l = new List<byte>();
		for (int i = 0; i < frames; i++)
			for (int c = 0; c < ch; c++) {
				var f = (float)(amp * Math.Sin(2 * Math.PI * 1000.0 * i / 48000.0));
				var b = BitConverter.GetBytes(f);
				if (be) Array.Reverse(b);
				l.AddRange(b);
			}
		return l.ToArray();
	}

	// MPEG-1 Layer III, 128 kbit/s, 44.1 kHz, stereo, no padding: 417 bytes per frame
	static byte[] Mp3Frames(int n) { var l = new List<byte>(); for (int i = 0; i < n; i++) { l.AddRange(new byte[] { 0xFF, 0xFB, 0x90, 0x00 }); l.AddRange(Zeros(413)); } return l.ToArray(); }
	// AC-3, 48 kHz, 448 kbit/s, bsid 8, 3/2 + LFE: 1792 bytes per frame
	static byte[] Ac3Frame() { var b = new byte[1792]; var h = new byte[] { 0x0B, 0x77, 0x00, 0x00, 0x1E, 0x40, 0xEB }; Array.Copy(h, b, h.Length); return b; }
	// E-AC-3, 48 kHz, 6 blocks, 3/2 + LFE, frmsiz 767 (1536 bytes)
	static byte[] Eac3Frame() { var b = new byte[1536]; var h = new byte[] { 0x0B, 0x77, 0x02, 0xFF, 0x3F, 0x80 }; Array.Copy(h, b, h.Length); return b; }
	// DTS core header (16 bit big endian): 512 samples, frame size 2012, 5 channels + LFE, 44.1 kHz, 1411.2 kbit/s
	static byte[] DtsCore()
	{
		var bits = new List<int>();
		Action<long, int> put = (v, n) => { for (int i = n - 1; i >= 0; i--) bits.Add((int)((v >> i) & 1)); };
		put(0x7FFE8001, 32); put(1, 1); put(31, 5); put(0, 1); put(15, 7); put(2011, 14); put(9, 6); put(8, 4); put(22, 5); put(0, 10); put(1, 2);
		while (bits.Count % 8 != 0) bits.Add(0);
		var b = new byte[bits.Count / 8 + 4];
		for (int i = 0; i < bits.Count; i++) if (bits[i] != 0) b[i / 8] |= (byte)(0x80 >> (i % 8));
		return b;
	}
	// 16 bit BE bytes -> 14 bit words (sign extended), little endian
	static byte[] Dts14LE(byte[] be)
	{
		var l = new List<byte>();
		int nbits = be.Length * 8;
		for (int pos = 0; pos + 14 <= nbits; pos += 14) {
			int w = 0;
			for (int i = 0; i < 14; i++) w = (w << 1) | ((be[(pos + i) / 8] >> (7 - (pos + i) % 8)) & 1);
			if ((w & 0x2000) != 0) w |= 0xC000;
			l.Add((byte)w); l.Add((byte)(w >> 8));
		}
		return l.ToArray();
	}

	// SMPTE 337M / IEC 61937 bursts in 16 bit stereo PCM, little endian words, payload is a big endian byte stream
	static byte[] Bursts16(int frames, int period, int pc, int pd, byte[] payload)
	{
		var b = new byte[frames * 4];
		for (int f = 0; f + 2 <= frames; f += period) {
			int o = f * 4;
			int[] w = { 0xF872, 0x4E1F, pc, pd };
			for (int i = 0; i < 4; i++) { b[o + i * 2] = (byte)w[i]; b[o + i * 2 + 1] = (byte)(w[i] >> 8); }
			for (int i = 0; i + 1 < payload.Length && o + 8 + i + 1 < b.Length && i < (period - 2) * 4; i += 2) { b[o + 8 + i] = payload[i + 1]; b[o + 8 + i + 1] = payload[i]; }
		}
		return b;
	}
	// SMPTE 337M 20 bit mode in 24 bit stereo PCM (Dolby E, data_type 28)
	static byte[] DolbyE20(int frames, int period)
	{
		var b = new byte[frames * 6];
		for (int f = 0; f + 3 <= frames; f += period) {
			int pc = (28 | (1 << 5)) << 4, pd = (((period - 4) * 40) & 0xFFFFF) << 4;
			int[] w = { 0x6F8720, 0x54E1F0, pc, pd, 0x0788E << 4, 0x12345 << 4 };
			for (int i = 0; i < 6; i++) { int o = f * 6 + i * 3; b[o] = (byte)w[i]; b[o + 1] = (byte)(w[i] >> 8); b[o + 2] = (byte)(w[i] >> 16); }
		}
		return b;
	}

	public static void Generate(string dir)
	{
		Directory.CreateDirectory(dir);
		var h = Path.Combine(dir, "hostile");
		Directory.CreateDirectory(h);

		// ---- Wave64 ----
		var w64fmt = Wk(Wg("fmt "), L16(1), L16(2), L32(48000), L32(192000), L16(4), L16(16));
		var w64pcm = Pcm16Sine(4800, 2, 0.25, 440, 48000, false);
		var bext = Cat(Fix("Wave64 test", 256), Fix("AVIMaster", 32), Fix("W64-0001", 32), A("2026-12-08"), A("12:00:00"), L64(0), L16(1), Zeros(64), Zeros(10), Zeros(180), A("A=PCM,F=48000,W=16,M=stereo\r\n"));
		var levl = Cat(L32(1), L32(1), L32(1), L32(256), L32(2), L32(19), L32(0), L32(128), Fix("2026:12:08:12:00:00:00", 28), Zeros(60), Fill(38, 64));
		W(dir, "w64_pcm_bext_levl_marker.w64", W64(w64fmt, Wk(Wg("bext"), bext), Wk(Wg("levl"), levl), Wk(Wg("data"), w64pcm),
			Wk(W64Marker, L32(1), L32(1), L64(0), L64(2400), L32(0), Z("Marker 1")), Wk(W64List, A("INFO"), Ck("INAM", Z("Wave64 Title")))));
		W(dir, "w64_fact_cue.w64", W64(Wk(Wg("fmt "), L16(6), L16(1), L32(8000), L32(8000), L16(1), L16(8)), Wk(Wg("fact"), L64(1000)), Wk(Wg("data"), Fill(1000, 0xD5)),
			Wk(Wg("cue "), L32(1), L32(1), L32(0), A("data"), L32(0), L32(0), L32(1500))));
		// FFmpeg style: WAVEFORMATEX with cbSize 0, chunk size includes the alignment padding; a second file with a RIFF size 8 bytes too small
		var w64ff = Cat(WkPadIn(Wg("fmt "), L16(1), L16(1), L32(11025), L32(22050), L16(2), L16(16), L16(0)), Wk(Wg("data"), Pcm16Sine(1000, 1, 0.25, 440, 11025, false)));
		W(dir, "w64_fmt_size_padded.w64", W64(w64ff));
		W(dir, "w64_riff_size_short.w64", Cat(W64Riff, L64((ulong)(w64ff.Length + 40 - 8)), Wg("wave"), w64ff));

		// ---- CAF ----
		{
			var pcmF = FloatSine(2400, 2, 0.5, true);
			W(dir, "caf_lpcm_float32.caf", Caf(Desc(48000, "lpcm", 1, 8, 1, 2, 32), Cc("chan", B32((101 << 16) | 2), B32(0), B32(0)), Cc("info", B32(2), Z("title"), Z("CAF float"), Z("artist"), Z("AVIMaster")), Cc("data", B32(0), pcmF)));
			var pcmI = Pcm16Sine(4410, 2, 0.5, 1000, 44100, false);
			W(dir, "caf_lpcm_int16le.caf", Caf(Desc(44100, "lpcm", 2, 4, 1, 2, 16), Cc("chan", B32(0x10000), B32(3), B32(0)),
				Cc("mark", B32(0), B32(2), A("pbeg"), BD(0), B32(1), Zeros(8), B32(0), A("indx"), BD(1000000), B32(2), Zeros(8), B32(0)), Cc("free", Zeros(16)), Cc("data", B32(0), pcmI)));
			var esds = Cat(U8(0x03), U8(25), B16(1), U8(0), U8(0x04), U8(17), U8(0x40), U8(0x15), Zeros(3), B32(128000), B32(128000), U8(0x05), U8(2), U8(0x12), U8(0x10), U8(0x06), U8(1), U8(2));
			W(dir, "caf_aac_kuki_pakt.caf", Caf(Desc(44100, "aac ", 2, 0, 1024, 2, 0), Cc("kuki", esds), Cc("pakt", B64(3), B64(960), B32(2112), B32(0), Varint(100), Varint(200), Varint(150)), Cc("data", B32(1), Zeros(450))));
			var alac = Cat(B32(4096), U8(0), U8(16), U8(40), U8(10), U8(14), U8(2), B16(255), B32(0), B32(0), B32(44100));
			W(dir, "caf_alac_kuki.caf", Caf(Desc(44100, "alac", 1, 0, 4096, 2, 0), Cc("kuki", alac), Cc("pakt", B64(1), B64(1000), B32(0), B32(3096), Varint(50)), Cc("data", B32(0), Zeros(50))));
			var opus = Cat(A("OpusHead"), U8(1), U8(2), L16(312), L32(48000), L16(0), U8(0));
			W(dir, "caf_opus.caf", Caf(Desc(48000, "opus", 0, 0, 960, 2, 0), Cc("chan", B32((101 << 16) | 2), B32(0), B32(0)), Cc("kuki", opus), Cc("pakt", B64(2), B64(1608), B32(312), B32(0), Varint(10), Varint(20)), Cc("data", B32(0), Zeros(30))));
			W(dir, "caf_data_size_minus1.caf", Caf(Desc(8000, "ulaw", 0, 1, 1, 1, 8), CcSize("data", -1, B32(0), Fill(800, 0xFF))));
			// constant bit rate with a 'pakt' without packet table (Apple): NumberPackets 0, priming and remainder frames only
			W(dir, "caf_ima4_pakt_cbr.caf", Caf(Desc(44100, "ima4", 0, 68, 64, 2, 0), Cc("pakt", B64(0), B64(3 * 64 - 10 - 5), B32(10), B32(5)), Cc("data", B32(1), Zeros(3 * 68))));
			W(dir, "caf_aac_empty.caf", Caf(Desc(48000, "aac ", 0, 0, 1024, 1, 0), Cc("data", B32(0))));
			var pcmBE = Pcm16Sine(1000, 1, 0.25, 440, 11025, true);
			W(dir, "caf_data_size_no_editcount.caf", Caf(Desc(11025, "lpcm", 0, 2, 1, 1, 16), CcSize("data", pcmBE.Length, B32(0), pcmBE))); // size without the EditCount
		}

		// ---- AIFF / AIFF-C ----
		{
			var be16 = Pcm16Sine(1000, 2, 0.5, 440, 44100, true);
			var le16 = Pcm16Sine(1000, 2, 0.5, 440, 44100, false);
			W(dir, "aifc_sowt.aifc", Form("AIFC", Fver(), CommC(2, 1000, 16, 44100, "sowt", ""), Ssnd(le16)));
			W(dir, "aifc_fl32.aifc", Form("AIFC", Fver(), CommC(2, 1200, 32, 48000, "fl32", "32-bit floating point"), Ssnd(FloatSine(1200, 2, 0.5, true))));
			W(dir, "aifc_ima4.aifc", Form("AIFC", Fver(), CommC(1, 128, 16, 22050, "ima4", "IMA 4:1"), Ssnd(Zeros(68))));
			W(dir, "aifc_ulaw.aifc", Form("AIFC", Fver(), CommC(1, 800, 16, 8000, "ulaw", "?Law 2:1"), Ssnd(Fill(800, 0xFF))));
			W(dir, "aiff_22254.aif", Form("AIFF", Comm(1, 1000, 16, 22254.545454545454), Ssnd(Pcm16Sine(1000, 1, 0.5, 440, 22254, true))));
			W(dir, "aiff_twos.aif", Form("AIFF", Comm(2, 1000, 16, 44100), Ssnd(be16)));
			W(dir, "aiff_comm_ssnd_mismatch_mark.aif", Form("AIFF", Comm(1, 1000, 16, 44100),
				Bk("MARK", B16(2), B16(1), B32(10), PStr("Start"), B16(3), B32(5000), PStr("Beyond")),
				Bk("INST", U8(60), U8(0), U8(0), U8(127), U8(1), U8(127), B16(0), B16(1), B16(1), B16(2), B16(0), B16(0), B16(0)),
				Ssnd(Zeros(200))));
			W(dir, "aifc_bad_fver.aifc", Form("AIFC", Bk("FVER", B32(0x12345678)), CommC(1, 100, 16, 8000, "NONE", "not compressed"), Ssnd(Zeros(200))));
		}

		// ---- WAVE level statistics ----
		{
			int rate = 48000, n = 24000;
			var b = new byte[n * 4];
			for (int i = 0; i < n; i++) {
				double t = (double)i / rate;
				short l = 0, r = 0;
				if (i >= 4800) { // 100 ms leading silence
					l = S16(0.5 * Math.Sin(2 * Math.PI * 1000 * t) + 0.02); // -6 dBFS sine + 2 % DC
					r = S16(0.25 * Math.Sin(2 * Math.PI * 500 * t));
					if (i >= 12000 && i < 12100) r = (short)((i / 10) % 2 == 0 ? 32767 : -32768); // clipped section
				}
				b[i * 4] = (byte)l; b[i * 4 + 1] = (byte)(l >> 8); b[i * 4 + 2] = (byte)r; b[i * 4 + 3] = (byte)(r >> 8);
			}
			W(dir, "wav_levels_sine_dc_clip.wav", Riff(Fmt(1, 2, rate, 16), Ck("data", b)));
			var b24 = new byte[2000 * 6];
			for (int i = 0; i < 2000; i++)
				for (int c = 0; c < 2; c++) {
					int v = (int)Math.Round((c == 0 ? 0.9 : 0.1) * 8388607 * Math.Sin(2 * Math.PI * 1000.0 * i / 48000));
					int o = (i * 2 + c) * 3; b24[o] = (byte)v; b24[o + 1] = (byte)(v >> 8); b24[o + 2] = (byte)(v >> 16);
				}
			W(dir, "wav_24bit_stereo.wav", Riff(Fmt(1, 2, 48000, 24), Ck("data", b24)));
			var fl = FloatSine(2000, 2, 0.5, false);
			var nan = BitConverter.GetBytes(float.NaN); var over = BitConverter.GetBytes(1.5f); var inf = BitConverter.GetBytes(float.PositiveInfinity);
			Array.Copy(nan, 0, fl, 800, 4); Array.Copy(nan, 0, fl, 808, 4); Array.Copy(over, 0, fl, 1004, 4); Array.Copy(over, 0, fl, 1012, 4); Array.Copy(inf, 0, fl, 2000, 4);
			W(dir, "wav_float32_nan_over.wav", Riff(Ck("fmt ", L16(3), L16(2), L32(48000), L32(384000), L16(8), L16(32), L16(0)), Ck("fact", L32(2000)), Ck("data", fl)));
			W(dir, "wav_8bit_unsigned.wav", Riff(Fmt(1, 1, 8000, 8), Ck("data", Fill(800, 0x80), Fill(200, 0xC0))));
		}

		// ---- WAVE consistency ----
		{
			var pcm = Pcm16Sine(100, 2, 0.1, 440, 48000, false);
			var fmt = Fmt(1, 2, 48000, 16);
			var cue = Ck("cue ", L32(2), L32(1), L32(0), A("data"), L32(0), L32(0), L32(50), L32(2), L32(500), A("data"), L32(0), L32(0), L32(500));
			var smpl = Ck("smpl", L32(0), L32(0), L32(20833), L32(60), L32(0), L32(0), L32(0), L32(2), L32(0), L32(1), L32(0), L32(50), L32(400), L32(0), L32(0), L32(2), L32(0), L32(80), L32(20), L32(0), L32(0));
			var adtl = Ck("LIST", A("adtl"), Ck("ltxt", L32(1), L32(1000), A("rgn "), L16(0), L16(0), L16(0), L16(0)), Ck("labl", L32(1), Z("Label")));
			W(dir, "wav_cue_smpl_out_of_range.wav", Riff(fmt, cue, smpl, adtl, Ck("data", pcm)));
			W(dir, "wav_data_not_blockalign.wav", Riff(fmt, Ck("data", Zeros(401))));
			W(dir, "wav_missing_pad_byte.wav", Riff(fmt, CkNoPad("JUNK", Zeros(3)), Ck("data", pcm)));
			W(dir, "wav_two_data_chunks.wav", Riff(fmt, Ck("data", pcm), Ck("data", pcm)));
			W(dir, "wav_trailing_junk.wav", Cat(Riff(fmt, Ck("data", pcm)), Fill(100, 0xAB)));
			W(dir, "wav_trailing_id3v1.wav", Cat(Riff(fmt, Ck("data", pcm)), A("TAG"), Zeros(125)));
			W(dir, "wav_fact_mismatch.wav", Riff(fmt, Ck("fact", L32(1234)), Ck("data", pcm)));
			W(dir, "wav_alaw_nofact.wav", Riff(Fmt(6, 1, 8000, 8), Ck("data", Fill(800, 0xD5))));
			W(dir, "wav_adpcm_nofact.wav", Riff(Ck("fmt ", L16(0x11), L16(1), L32(8000), L32(4055), L16(256), L16(4), L16(2), L16(505)), Ck("data", Zeros(512))));
			W(dir, "wav_lowercase_list.wav", Riff(fmt, Ck("data", pcm), Ck("cue ", L32(1), L32(1), L32(0), A("data"), L32(0), L32(0), L32(50)), Ck("list", A("adtl"), Ck("labl", L32(1), Z("01"))))); // Zoom H4n
			var wtr = Riff(fmt, Ck("data", Pcm16Sine(1000, 2, 0.1, 440, 48000, false)));
			var wtrc = new byte[wtr.Length - 1000]; Array.Copy(wtr, wtrc, wtrc.Length); W(dir, "wav_truncated.wav", wtrc);
		}

		// ---- compressed and non-PCM payloads ----
		{
			var mp3fmt = Ck("fmt ", L16(0x55), L16(2), L32(44100), L32(16000), L16(1), L16(0), L16(12), L16(1), L32(2), L16(417), L16(1), L16(1393));
			W(dir, "wav_mp3_mext.wav", Riff(mp3fmt, Ck("fact", L32(5 * 1152)), Ck("mext", L16(1), L16(417), L16(0), L16(0), L32(0)), Ck("data", Mp3Frames(5))));
			var mpgfmt = Ck("fmt ", L16(0x50), L16(1), L32(48000), L32(16000), L16(1), L16(0), L16(22), L16(4), L32(128000), L16(8), L16(0), L16(1), L16(0x18), L32(0), L32(0));
			W(dir, "wav_mpeg_fmt_mismatch.wav", Riff(mpgfmt, Ck("fact", L32(5 * 1152)), Ck("data", Mp3Frames(5))));
			W(dir, "wav_ac3_2000.wav", Riff(Ck("fmt ", L16(0x2000), L16(6), L32(48000), L32(56000), L16(1792), L16(0), L16(0)), Ck("fact", L32(3072)), Ck("data", Ac3Frame(), Ac3Frame())));
			W(dir, "wav_dts_2001.wav", Riff(Ck("fmt ", L16(0x2001), L16(6), L32(44100), L32(176400), L16(4), L16(16), L16(0)), Ck("fact", L32(1024)), Ck("data", DtsCore(), Zeros(2000), DtsCore(), Zeros(2000))));
			W(dir, "wav_337m_dolby_e.wav", Riff(Fmt(1, 2, 48000, 24), Ck("data", DolbyE20(9600, 1920))));
			W(dir, "wav_337m_ac3.wav", Riff(Fmt(1, 2, 48000, 16), Ck("data", Bursts16(1536 * 4, 1536, 0x0001, 1792 * 8, Ac3Frame()))));
			W(dir, "wav_iec61937_ac3.wav", Riff(Fmt(0x92, 2, 48000, 16), Ck("data", Bursts16(1536 * 4, 1536, 0x0001, 1792 * 8, Ac3Frame()))));
			W(dir, "wav_iec61937_eac3.wav", Riff(Fmt(1, 2, 192000, 16), Ck("data", Bursts16(6144 * 3, 6144, 0x0015, 1536, Eac3Frame()))));
			var core = Dts14LE(DtsCore());
			var dts = new byte[2048 * 6];
			for (int f = 0; f < 6; f++) Array.Copy(core, 0, dts, f * 2048, core.Length);
			W(dir, "wav_dts_14bit.wav", Riff(Fmt(1, 2, 44100, 16), Ck("data", dts)));
			var dbmd = Cat(L32(0x01000006), U8(1), L16(10), Ramp(10), U8(0x55), U8(7), L16(5), Ramp(5), U8(0x11), U8(0));
			W(dir, "wav_dbmd.wav", Riff(Fmt(1, 2, 48000, 16), Ck("dbmd", dbmd), Ck("data", Pcm16Sine(480, 2, 0.1, 440, 48000, false))));
		}

		// ---- hostile ----
		{
			var hw64fmt = Wk(Wg("fmt "), L16(1), L16(2), L32(48000), L32(192000), L16(4), L16(16));
			W(h, "w64_riff_size_huge.w64", Cat(W64Riff, L64(0xFFFFFFFFFFFFFFF0UL), Wg("wave"), hw64fmt, Wk(Wg("data"), Zeros(64))));
			W(h, "w64_chunk_size_huge.w64", W64(hw64fmt, WkSize(Wg("data"), 0x7FFFFFFFFFFFFFFFUL, Zeros(64))));
			W(h, "w64_chunk_size_zero.w64", W64(hw64fmt, WkSize(Wg("bext"), 0, Zeros(32)), Wk(Wg("data"), Zeros(64))));
			W(h, "w64_fmt_size_huge.w64", W64(WkSize(Wg("fmt "), 0xFFFFFFFFFFUL, Zeros(16))));
			W(h, "w64_riff_size_small.w64", Cat(W64Riff, L64(8), Wg("wave"), hw64fmt));
			W(h, "w64_truncated.w64", Cat(W64Riff, L64(100)));
			W(h, "caf_minus1_non_data.caf", Caf(Desc(44100, "lpcm", 2, 4, 1, 2, 16), CcSize("info", -1, B32(1), Z("a"), Z("b")), Cc("data", B32(0), Zeros(40))));
			W(h, "caf_negative_size.caf", Caf(Desc(44100, "lpcm", 2, 4, 1, 2, 16), CcSize("free", -5, Zeros(8)), Cc("data", B32(0), Zeros(40))));
			W(h, "caf_pakt_varint_overflow.caf", Caf(Desc(44100, "aac ", 2, 0, 1024, 2, 0), Cc("pakt", B64(5), B64(0), B32(0), B32(0), Fill(12, 0xFF)), Cc("data", B32(0), Zeros(40))));
			W(h, "caf_pakt_count_huge.caf", Caf(Desc(44100, "aac ", 2, 0, 1024, 2, 0), Cc("pakt", B64(0xFFFFFFFFFFFFUL), B64(0xFFFFFFFFFFFFFFFFUL), B32(0x7FFFFFFF), B32(0x80000000), Varint(10)), Cc("data", B32(0), Zeros(40))));
			W(h, "caf_chan_count_huge.caf", Caf(Desc(44100, "lpcm", 2, 4, 1, 2, 16), Cc("chan", B32(0), B32(0), B32(0xFFFFFFFF), B32(1), B32(0), Zeros(12)), Cc("data", B32(0), Zeros(40))));
			W(h, "caf_no_desc.caf", Caf(Cc("data", B32(0), Zeros(40)), Desc(44100, "lpcm", 2, 4, 1, 2, 16)));
			W(h, "caf_desc_short.caf", Caf(Cc("desc", Zeros(10)), Cc("data", B32(0), Zeros(40))));
			W(h, "caf_bad_values.caf", Caf(Desc(double.NaN, "lpcm", 1, 0, 0, 0, 0), Cc("kuki", Zeros(3)), Cc("mark", B32(0), B32(0x7FFFFFFF), Zeros(10)), Cc("regn", B32(0), B32(5), B32(1), B32(0), B32(0x7FFFFFFF)),
				Cc("strg", B32(0x7FFFFFFF)), Cc("peak", B32(0), Zeros(5)), Cc("data", B32(0), Zeros(41))));
			W(h, "caf_kuki_esds_bad.caf", Caf(Desc(44100, "aac ", 2, 0, 1024, 2, 0), Cc("kuki", U8(0x03), Fill(4, 0xFF), U8(0x04)), Cc("pakt", B64(0), B64(0), B32(0), B32(0)), Cc("data", B32(0))));
			W(h, "wav_337m_pd_huge.wav", Riff(Fmt(1, 2, 48000, 16), Ck("data", Bursts16(100, 1536, 0x0001, 0xFFFF, Ac3Frame()))));
			W(h, "wav_cue_count_huge.wav", Riff(Fmt(1, 2, 48000, 16), Ck("cue ", L32(0x7FFFFFFF), Zeros(24)), Ck("smpl", Zeros(28), L32(0x7FFFFFFF), L32(0)), Ck("data", Zeros(40))));
			W(h, "wav_dbmd_bad.wav", Riff(Fmt(1, 2, 48000, 16), Ck("dbmd", L32(1), U8(1), L16(0xFFFF), Zeros(3)), Ck("mext", Zeros(3)), Ck("data", Zeros(40))));
			W(h, "wav_mp3_garbage.wav", Riff(Ck("fmt ", L16(0x55), L16(2), L32(44100), L32(16000), L16(1), L16(0), L16(0)), Ck("data", Fill(300, 0xFF))));
			W(h, "aiff_comm_nan_rate.aif", Form("AIFF", Bk("COMM", B16(1), B32(0xFFFFFFFF), B16(0), Fill(10, 0xFF)), Ssnd(Zeros(4))));
			W(h, "aiff_mark_count_huge.aif", Form("AIFF", Comm(1, 10, 16, 8000), Bk("MARK", B16(0xFFFF), B16(1), B32(1), U8(200)), Bk("INST", Zeros(5)), Bk("SSND", B32(0xFFFFFFFF), B32(0)), Ssnd(Zeros(20))));
			W(h, "aifc_comm_short.aifc", Form("AIFC", Bk("COMM", B16(1), B32(10), B16(16), Ext80(8000), A("so")), Ssnd(Zeros(20))));
		}
	}
}
'@

Add-Type -TypeDefinition $source -Language CSharp
$full = [IO.Path]::GetFullPath($OutDir)
[WavAiffGen]::Generate($full)
Get-ChildItem $full -Recurse -File | Select-Object @{n='File';e={$_.FullName.Substring($full.Length + 1)}}, Length | Format-Table -AutoSize
