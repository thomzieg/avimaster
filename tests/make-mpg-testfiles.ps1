# Generates small synthetic MPEG Transport Stream, M2TS and Program Stream files for testing the MPEG
# parser of AVIMaster (PSI/SI tables, SCTE-35, PES/ES headers, timing analysis, hostile input).
# Elementary stream payloads are dummy data behind real headers (SPS/VPS, ADTS, AC-3, MPEG-2 video).
#
#   powershell -ExecutionPolicy Bypass -File tests\make-mpg-testfiles.ps1 [-OutDir build\testfiles\mpg]

param([string]$OutDir = (Join-Path $PSScriptRoot '..\build\testfiles\mpg'))

$source = @'
using System;
using System.Collections.Generic;
using System.IO;
using System.Text;

public static class MpgGen
{
	// ---- byte helpers ----
	static byte[] Cat(params byte[][] parts) { var l = new List<byte>(); foreach (var p in parts) l.AddRange(p); return l.ToArray(); }
	static byte[] B(params int[] v) { var b = new byte[v.Length]; for (int i = 0; i < v.Length; i++) b[i] = (byte)v[i]; return b; }
	static byte[] B16(int v) { return new byte[] { (byte)(v >> 8), (byte)v }; }
	static byte[] B32(long v) { return new byte[] { (byte)(v >> 24), (byte)(v >> 16), (byte)(v >> 8), (byte)v }; }
	static byte[] A(string s) { return Encoding.GetEncoding(28591).GetBytes(s); }
	static byte[] Fill(int n, byte v) { var b = new byte[n]; for (int i = 0; i < n; i++) b[i] = v; return b; }
	static byte[] Sub(byte[] b, int o, int n) { var r = new byte[n]; Array.Copy(b, o, r, 0, n); return r; }

	// ---- CRC-32/MPEG-2 ----
	static uint[] crcTable;
	static uint Crc(byte[] b, int o, int n)
	{
		if (crcTable == null) {
			crcTable = new uint[256];
			for (uint i = 0; i < 256; i++) { uint c = i << 24; for (int k = 0; k < 8; k++) c = (c & 0x80000000) != 0 ? (c << 1) ^ 0x04C11DB7 : c << 1; crcTable[i] = c; }
		}
		uint r = 0xFFFFFFFF;
		for (int i = o; i < o + n; i++) r = (r << 8) ^ crcTable[((r >> 24) ^ b[i]) & 0xFF];
		return r;
	}
	static byte[] WithCrc(byte[] b) { return Cat(b, B32(Crc(b, 0, b.Length))); }

	// ---- bit writer for parameter sets (MSB first, Exp-Golomb, RBSP trailing bits, emulation prevention) ----
	class Bits
	{
		List<byte> bits = new List<byte>();
		public Bits U(int n, long v) { for (int i = n - 1; i >= 0; i--) bits.Add((byte)((v >> i) & 1)); return this; }
		public Bits UE(long v) { long x = v + 1; int len = 0; for (long t = x; t > 1; t >>= 1) len++; U(len, 0); return U(len + 1, x); }
		public byte[] Rbsp()
		{
			U(1, 1); while (bits.Count % 8 != 0) bits.Add(0);
			var r = new byte[bits.Count / 8];
			for (int i = 0; i < bits.Count; i++) r[i / 8] |= (byte)(bits[i] << (7 - i % 8));
			return r;
		}
	}
	static byte[] Epb(byte[] rbsp)
	{
		var l = new List<byte>(); int zeros = 0;
		foreach (var x in rbsp) { if (zeros >= 2 && x <= 3) { l.Add(3); zeros = 0; } l.Add(x); zeros = x == 0 ? zeros + 1 : 0; }
		return l.ToArray();
	}
	static byte[] Nal4(byte[] hdr, byte[] rbsp) { return Cat(B(0, 0, 0, 1), hdr, Epb(rbsp)); }

	static byte[] H264Sps()
	{ // High profile, level 4.0, 1920x1080 (1088 cropped), VUI 25 fps
		var w = new Bits();
		w.U(8, 100).U(8, 0).U(8, 40).UE(0);
		w.UE(1).UE(0).UE(0).U(1, 0).U(1, 0); // chroma 4:2:0, 8 bit, no scaling matrix
		w.UE(0).UE(0).UE(2).UE(4).U(1, 0); // log2_max_frame_num, poc type 0, log2_max_poc_lsb, max refs, gaps
		w.UE(119).UE(67).U(1, 1).U(1, 1); // 120x68 MBs, frame_mbs_only, direct_8x8
		w.U(1, 1).UE(0).UE(0).UE(0).UE(4); // cropping bottom 4 * 2 lines
		w.U(1, 1); // vui
		w.U(1, 1).U(8, 1); // aspect 1:1
		w.U(1, 0).U(1, 0).U(1, 0); // overscan, video signal, chroma loc
		w.U(1, 1).U(32, 1).U(32, 50).U(1, 1); // timing 50/(2*1) = 25 fps, fixed
		w.U(1, 0).U(1, 0).U(1, 0).U(1, 0); // nal hrd, vcl hrd, pic_struct, bitstream restriction
		return Nal4(B(0x67), w.Rbsp());
	}
	static void HevcPtl(Bits w)
	{ // Main profile, Main tier, level 4.0, progressive frames
		w.U(2, 0).U(1, 0).U(5, 1).U(32, 0x60000000L).U(1, 1).U(1, 0).U(1, 0).U(1, 1).U(43, 0).U(1, 0).U(8, 120);
	}
	static byte[] HevcVps()
	{
		var w = new Bits();
		w.U(4, 0).U(1, 1).U(1, 1).U(6, 0).U(3, 0).U(1, 1).U(16, 0xFFFF);
		HevcPtl(w);
		w.U(1, 1).UE(4).UE(0).UE(0).U(6, 0).UE(0).U(1, 0).U(1, 0);
		return Nal4(B(0x40, 0x01), w.Rbsp());
	}
	static byte[] HevcSps()
	{
		var w = new Bits();
		w.U(4, 0).U(3, 0).U(1, 1);
		HevcPtl(w);
		w.UE(0).UE(1).UE(1920).UE(1080).U(1, 0).UE(0).UE(0).UE(4);
		w.U(1, 1).UE(4).UE(0).UE(0);
		w.UE(0).UE(3).UE(0).UE(3).UE(0).UE(0);
		w.U(1, 0).U(1, 0).U(1, 0).U(1, 0).UE(0).U(1, 0).U(1, 0).U(1, 0);
		w.U(1, 1); // vui
		w.U(1, 0).U(1, 0).U(1, 0).U(1, 0).U(1, 0).U(1, 0).U(1, 0).U(1, 0);
		w.U(1, 1).U(32, 1001).U(32, 60000).U(1, 0).U(1, 0); // timing 59.94
		w.U(1, 0); // bitstream restriction
		w.U(1, 0); // sps_extension
		return Nal4(B(0x42, 0x01), w.Rbsp());
	}

	// ---- PES ----
	static byte[] Ts5(int prefix, long t) { return B((prefix << 4) | (int)((t >> 29) & 0x0E) | 1, (int)(t >> 22), (int)((t >> 14) & 0xFE) | 1, (int)(t >> 7), (int)((t << 1) & 0xFE) | 1); }
	static byte[] Pes(int sid, long pts, long dts, byte[] es, bool unbounded, int extraHeader)
	{
		byte[] opt = dts >= 0 ? Cat(Ts5(3, pts), Ts5(1, dts)) : (pts >= 0 ? Ts5(2, pts) : new byte[0]);
		opt = Cat(opt, Fill(extraHeader, 0xFF));
		int flags = dts >= 0 ? 0xC0 : (pts >= 0 ? 0x80 : 0);
		byte[] body = Cat(B(0x84, flags, opt.Length), opt, es);
		int len = unbounded || body.Length > 0xFFFF ? 0 : body.Length;
		return Cat(B(0, 0, 1, sid), B16(len), body);
	}

	// ---- elementary stream samples ----
	static byte[] Filler(int n, int seed) { var b = new byte[n]; for (int i = 0; i < n; i++) b[i] = (byte)(0x40 + ((i * 7 + seed) % 0x3F)); return b; }
	static byte[] H264Frame(int f)
	{
		var aud = B(0, 0, 0, 1, 0x09, 0xF0);
		if (f % 12 == 0)
			return Cat(aud, H264Sps(), B(0, 0, 0, 1, 0x68, 0xCE, 0x3C, 0x80), B(0, 0, 1, 0x65, 0x88, 0x84), Filler(900, f));
		return Cat(aud, B(0, 0, 1, 0x41, 0x9A), Filler(250, f));
	}
	static byte[] HevcFrame(int f)
	{
		var aud = B(0, 0, 0, 1, 0x46, 0x01, 0x50);
		if (f % 12 == 0)
			return Cat(aud, HevcVps(), HevcSps(), B(0, 0, 0, 1, 0x44, 0x01, 0xC1, 0x72, 0xB4, 0x62, 0x40), B(0, 0, 1, 0x26, 0x01, 0xAF), Filler(900, f));
		return Cat(aud, B(0, 0, 1, 0x02, 0x01, 0xD0), Filler(250, f));
	}
	static byte[] Adts(int len)
	{ // AAC LC, 48 kHz, stereo, no CRC
		return Cat(B(0xFF, 0xF1, 0x4C, 0x80 | (len >> 11), (len >> 3) & 0xFF, ((len & 7) << 5) | 0x1F, 0xFC), Filler(len - 7, len));
	}
	static byte[] Ac3Frame()
	{ // 48 kHz, 192 kbit/s (768 bytes), bsid 8, 2/0
		return Cat(B(0x0B, 0x77, 0, 0, 0x14, 0x40, 0x43, 0xFF), Filler(760, 3));
	}
	static byte[] DvbSub()
	{
		return B(0x20, 0x00, 0x0F, 0x10, 0x00, 0x01, 0x00, 0x02, 0x05, 0x04, 0x0F, 0x80, 0x00, 0x01, 0x00, 0x00, 0xFF);
	}
	static byte[] Teletext()
	{
		var l = new List<byte>(); l.Add(0x10);
		for (int i = 0; i < 2; i++) { l.AddRange(B(0x02, 0x2C, 0xE0, 0xE4)); l.AddRange(Fill(42, 0x15)); }
		return l.ToArray();
	}
	static byte[] Mpeg2VideoPicture(int f, int size)
	{
		var l = new List<byte>();
		if (f % 12 == 0) {
			l.AddRange(B(0, 0, 1, 0xB3, 0x2D, 0x02, 0x40, 0x23, 0x3A, 0x98, 0x23, 0x80)); // 720x576, 4:3, 25 fps, 6 Mbit/s, vbv 112
			l.AddRange(B(0, 0, 1, 0xB5, 0x14, 0x82, 0x00, 0x01, 0x00, 0x00)); // sequence extension MP@ML 4:2:0
			l.AddRange(B(0, 0, 1, 0xB8, 0x00, 0x08, 0x00, 0x40)); // GOP 00:00:00:00, closed
		}
		int type = f % 12 == 0 ? 1 : 2;
		l.AddRange(B(0, 0, 1, 0x00, (f % 12) >> 2, (((f % 12) & 3) << 6) | (type << 3) | 0x07, 0xFF, 0xF8 | (type == 2 ? 0x02 : 0x00)));
		if (type == 2) l.Add(0x80);
		l.AddRange(B(0, 0, 1, 0xB5, 0x8F, 0xFF, 0xF3, 0x41, 0x80)); // picture coding extension
		l.AddRange(B(0, 0, 1, 0x01, 0x0A));
		while (l.Count < size) l.Add((byte)(0x40 + (l.Count % 0x3F)));
		return l.ToArray();
	}

	// ---- PSI/SI sections ----
	static byte[] Section(int tid, int ext, int ver, int sec, int last, byte[] body)
	{
		int len = 5 + body.Length + 4;
		return WithCrc(Cat(B(tid, 0xB0 | (len >> 8), len & 0xFF), B16(ext), B(0xC1 | (ver << 1), sec, last), body));
	}
	static byte[] Desc(int tag, byte[] d) { return Cat(B(tag, d.Length), d); }
	static byte[] Loop12(byte[] d) { return Cat(B(0xF0 | (d.Length >> 8), d.Length & 0xFF), d); }
	static byte[] Lang(string l) { return Desc(0x0A, Cat(A(l), B(0))); }
	static byte[] Pat(int tsid, int ver, params int[] progPid)
	{
		var l = new List<byte>();
		for (int i = 0; i < progPid.Length; i += 2) l.AddRange(Cat(B16(progPid[i]), B16(0xE000 | progPid[i + 1])));
		return Section(0x00, tsid, ver, 0, 0, l.ToArray());
	}
	static byte[] EsEntry(int st, int pid, byte[] desc) { return Cat(B(st), B16(0xE000 | pid), Loop12(desc)); }
	static byte[] Pmt(int prog, int ver, int pcrPid, byte[] progDesc, params byte[][] es) { return Section(0x02, prog, ver, 0, 0, Cat(B16(0xE000 | pcrPid), Loop12(progDesc), Cat(es))); }
	static byte[] Mjd() { return B(0xEF, 0xC6); } // 2026-12-08
	static byte[] Sdt()
	{
		var name = Cat(B(0x15), A("M"), B(0xC3, 0xBC), A("nchen 1")); // UTF-8
		var svc = Desc(0x48, Cat(B(0x01, 9), A("AVIMaster"), B(name.Length), name));
		var body = Cat(B16(1), B(0xFF), B16(0x0101), B(0xFD), B(0x80 | (svc.Length >> 8), svc.Length & 0xFF), svc);
		return Section(0x42, 1, 3, 0, 0, body);
	}
	static byte[] Eit(int sec, int evid, int hh, int mm, string title, string text)
	{
		var se = Desc(0x4D, Cat(A("deu"), B(title.Length), A(title), B(text.Length), A(text)));
		var ev = Cat(B16(evid), Mjd(), B(hh, mm, 0x00), B(0x01, 0x30, 0x00), B(0x80 | (se.Length >> 8), se.Length & 0xFF), se);
		return Section(0x4E, 0x0101, 5, sec, 1, Cat(B16(1), B16(1), B(1, 0x4E), ev));
	}
	static byte[] Nit()
	{
		var nd = Desc(0x40, A("AVIMaster Test Network"));
		var ts = Cat(B16(1), B16(1), Loop12(new byte[0]));
		return Section(0x40, 1, 0, 0, 0, Cat(Loop12(nd), Loop12(ts)));
	}
	static byte[] Tdt() { return Cat(B(0x70, 0x70, 0x05), Mjd(), B(0x20, 0x15, 0x00)); }
	static byte[] Tot()
	{
		var lto = Desc(0x58, Cat(A("DEU"), B(0x02, 0x01, 0x00), B(0xEF, 0x2A, 0x01, 0x00, 0x00), B(0x02, 0x00)));
		var body = Cat(Mjd(), B(0x20, 0x15, 0x01), Loop12(lto));
		int len = body.Length + 4;
		return WithCrc(Cat(B(0x73, 0x70 | (len >> 8), len & 0xFF), body));
	}
	static byte[] Scte35(byte[] cmdType, byte[] cmd, byte[] descs)
	{
		int len = 11 + cmd.Length + 2 + descs.Length + 4;
		var b = Cat(B(0xFC, 0x30 | (len >> 8), len & 0xFF), B(0x00, 0x00), B32(0), B(0xFF, 0xFF, 0xF0 | (cmd.Length >> 8), cmd.Length & 0xFF), cmdType, cmd, B16(descs.Length), descs);
		return WithCrc(b);
	}
	static byte[] SpliceTime(long pts) { return B(0xFE | (int)((pts >> 32) & 1), (int)(pts >> 24), (int)(pts >> 16), (int)(pts >> 8), (int)pts); }
	static byte[] SpliceInsert(long pts)
	{
		var cmd = Cat(B32(0x1234), B(0x7F, 0xEF), SpliceTime(pts), SpliceTime(30 * 90000L), B16(7), B(1, 2));
		return Scte35(B(0x05), cmd, new byte[0]);
	}
	static byte[] TimeSignal(long pts)
	{
		var upid = A("SIGNAL:AVIMaster");
		var seg = Cat(A("CUEI"), B32(0x4711), B(0x7F, 0xDF), B(0x00, 0x00, 0x29, 0x32, 0xE0), B(0x09, upid.Length), upid, B(0x34, 1, 1, 0, 0));
		return Scte35(B(0x06), SpliceTime(pts), Desc(0x02, seg));
	}

	// ---- TS multiplexer (CBR, PCR consistent with the byte position) ----
	class Item { public int Pid; public double Due; public byte[] Data; public bool Section; }
	class Mux
	{
		public List<Item> Items = new List<Item>();
		public double Rate = 1500000; // bit/s
		public int PcrPid = 0x101;
		public double PcrInterval = 0.030, PcrGapFrom = -1, PcrGapTo = -1;
		public int Prefix = 0; // 4: M2TS
		public Dictionary<int, int> CC = new Dictionary<int, int>();
		public Dictionary<int, int> SkipCCAt = new Dictionary<int, int>(); // pid -> packet number with CC jump
		public Dictionary<int, int> DupAt = new Dictionary<int, int>();
		Dictionary<int, int> count = new Dictionary<int, int>();
		public void Add(int pid, double due, byte[] data, bool section) { Items.Add(new Item { Pid = pid, Due = due, Data = data, Section = section }); }

		static byte[] Pcr(long pcr) { long b = pcr / 300, e = pcr % 300; return B((int)(b >> 25), (int)(b >> 17), (int)(b >> 9), (int)(b >> 1), (int)((b & 1) << 7) | 0x7E | (int)((e >> 8) & 1), (int)e); }
		int NextCC(int pid, bool payload)
		{
			int c; if (!CC.TryGetValue(pid, out c)) c = 15;
			if (payload) {
				int n; count.TryGetValue(pid, out n); count[pid] = ++n;
				int s; c = (c + 1 + (SkipCCAt.TryGetValue(pid, out s) && s == n ? 1 : 0)) & 15;
			}
			CC[pid] = c;
			return c;
		}
		static byte[] Packet(int pid, bool pusi, int cc, byte[] payload, long pcr, bool sectionStuffing)
		{
			var p = new List<byte>();
			int afc = payload.Length > 0 ? 1 : 0;
			bool af = pcr >= 0 || (payload.Length < 184 && !sectionStuffing);
			if (af) afc |= 2;
			p.AddRange(B(0x47, (pusi ? 0x40 : 0) | (pid >> 8), pid & 0xFF, (afc << 4) | cc));
			if (af) {
				int afl = 183 - payload.Length;
				p.Add((byte)afl);
				if (afl > 0) {
					p.Add((byte)(pcr >= 0 ? 0x10 : 0x00));
					if (pcr >= 0) p.AddRange(Pcr(pcr));
					while (p.Count < 5 + afl) p.Add(0xFF);
				}
			}
			p.AddRange(payload);
			while (p.Count < 188) p.Add(0xFF);
			return p.ToArray();
		}
		public byte[] Run()
		{
			Items.Sort((a, b) => a.Due.CompareTo(b.Due));
			var chunks = new List<Tuple<Item, byte[], bool>>();
			foreach (var it in Items) {
				var d = it.Section ? Cat(B(0), it.Data) : it.Data;
				int maxFirst = it.Pid == PcrPid ? 176 : 184;
				for (int o = 0; o < d.Length; ) {
					int n = Math.Min(d.Length - o, maxFirst);
					chunks.Add(Tuple.Create(it, Sub(d, o, n), o == 0));
					o += n;
				}
			}
			var outp = new List<byte>();
			double tp = 188.0 * 8 / Rate, nextPcr = 0;
			int ci = 0;
			for (long slot = 0; ci < chunks.Count; slot++) {
				double t = slot * tp;
				long pcr = (long)Math.Round((10.0 + t) * 27000000.0);
				byte[] pkt;
				bool inGap = t >= PcrGapFrom && t < PcrGapTo;
				if (t >= nextPcr && !inGap) {
					pkt = Packet(PcrPid, false, NextCC(PcrPid, false), new byte[0], pcr, false);
					nextPcr = t + PcrInterval;
				} else if (chunks[ci].Item1.Due <= t) {
					var c = chunks[ci++];
					pkt = Packet(c.Item1.Pid, c.Item3, NextCC(c.Item1.Pid, true), c.Item2, -1, c.Item1.Section);
					int dn; int pn; count.TryGetValue(c.Item1.Pid, out pn);
					if (DupAt.TryGetValue(c.Item1.Pid, out dn) && dn == pn) { Emit(outp, pkt, t); slot++; t = slot * tp; }
				} else
					pkt = Packet(0x1FFF, false, 0, Fill(184, 0xFF), -1, true);
				Emit(outp, pkt, t);
			}
			return outp.ToArray();
		}
		void Emit(List<byte> o, byte[] pkt, double t)
		{
			if (Prefix == 4) { long ats = (long)Math.Round(t * 27000000.0) & 0x3FFFFFFF; o.AddRange(B32(ats)); }
			o.AddRange(pkt);
		}
	}

	static void AddAV(Mux m, double seconds, bool hevc, int vpid, int apid, int a3pid, int subpid, int ttxpid, int ptsBackAt)
	{
		const long clk = 10L * 90000;
		for (int f = 0; f < (int)(seconds * 25); f++) {
			long pts = clk + 45000 + f * 3600;
			m.Add(vpid, (pts - clk - 45000) / 90000.0 + 0.05, Pes(0xE0, pts, pts - 3600, hevc ? HevcFrame(f) : H264Frame(f), true, 0), false);
		}
		for (int i = 0; i < (int)(seconds / 0.064); i++) {
			long pts = clk + 45000 + i * 5760;
			if (i == ptsBackAt) pts -= 45000;
			if (apid > 0) m.Add(apid, i * 0.064 + 0.05, Pes(0xC0, pts, -1, Cat(Adts(180), Adts(176), Adts(184)), false, 0), false);
			if (a3pid > 0) m.Add(a3pid, i * 0.064 + 0.05, Pes(0xBD, pts, -1, Cat(Ac3Frame(), Ac3Frame()), false, 0), false);
		}
		for (int i = 0; i < 2 && subpid > 0; i++) m.Add(subpid, 0.3 + i, Pes(0xBD, clk + 72000 + i * 90000, -1, DvbSub(), false, 0), false);
		for (int i = 0; i < 4 && ttxpid > 0; i++) m.Add(ttxpid, 0.2 + i * 0.4, Pes(0xBD, clk + 63000 + i * 36000, -1, Teletext(), false, 0x24 - 5), false);
	}
	static void AddTables(Mux m, double seconds, byte[] pmt, int pmtPid, byte[] badPmt, double badAt)
	{
		for (double t = 0; t < seconds; t += 0.1) {
			m.Add(0x0000, t, Pat(1, 0, 0, 0x10, 1, pmtPid), true);
			m.Add(pmtPid, t + 0.001, badPmt != null && Math.Abs(t - badAt) < 0.05 ? badPmt : pmt, true);
		}
		for (double t = 0; t < seconds; t += 1.0) {
			m.Add(0x0011, t + 0.01, Sdt(), true);
			m.Add(0x0012, t + 0.02, Eit(0, 0x100, 0x20, 0x15, "Tagesschau", "Nachrichten"), true);
			m.Add(0x0012, t + 0.03, Eit(1, 0x101, 0x20, 0x30, "Wetter", ""), true);
			m.Add(0x0010, t + 0.04, Nit(), true);
		}
		m.Add(0x0014, 0.5, Tdt(), true);
		m.Add(0x0014, 0.6, Tot(), true);
	}
	static byte[] GoodPmt(int ver, bool scte)
	{
		var es = new List<byte[]>();
		es.Add(EsEntry(0x1B, 0x101, Desc(0x28, B(100, 0x00, 40, 0x3F))));
		es.Add(EsEntry(0x0F, 0x102, Lang("deu")));
		es.Add(EsEntry(0x06, 0x103, Cat(Desc(0x6A, B(0x00)), Lang("eng"), Desc(0x52, B(3)))));
		es.Add(EsEntry(0x06, 0x104, Desc(0x59, Cat(A("deu"), B(0x10, 0x00, 0x01, 0x00, 0x01)))));
		es.Add(EsEntry(0x06, 0x105, Desc(0x56, Cat(A("deu"), B(0x11, 0x50)))));
		if (scte) es.Add(EsEntry(0x86, 0x1F0, Desc(0x8A, B(0x01))));
		return Pmt(1, ver, 0x101, scte ? Desc(0x05, A("CUEI")) : new byte[0], es.ToArray());
	}

	// ---- Program Stream (DVD style 2048 byte packs) ----
	static byte[] PackHeader(long scr27, int mux)
	{
		long b = scr27 / 300, e = scr27 % 300;
		return B(0, 0, 1, 0xBA, 0x40 | (int)((b >> 27) & 0x38) | 0x04 | (int)((b >> 28) & 0x03), (int)(b >> 20), (int)((b >> 12) & 0xF8) | 0x04 | (int)((b >> 13) & 0x03),
			(int)(b >> 5), (int)((b << 3) & 0xF8) | 0x04 | (int)((e >> 7) & 0x03), (int)((e << 1) & 0xFE) | 1, mux >> 14, (mux >> 6) & 0xFF, ((mux << 2) & 0xFC) | 0x03, 0xF8);
	}
	static byte[] SystemHeader(int rateBound)
	{
		var body = Cat(B(0x80 | (rateBound >> 15), (rateBound >> 7) & 0xFF, ((rateBound << 1) & 0xFE) | 1, 0x04, 0xE1, 0x7F), B(0xE0, 0xE0, 0xE8), B(0xBD, 0xE0, 0x3A));
		return Cat(B(0, 0, 1, 0xBB), B16(body.Length), body);
	}
	static byte[] Padding(int total)
	{
		if (total == 0) return new byte[0];
		return Cat(B(0, 0, 1, 0xBE), B16(total - 6), Fill(total - 6, 0xFF));
	}
	static byte[] Pack(long scr, int mux, params byte[][] content)
	{
		var b = Cat(PackHeader(scr, mux), Cat(content));
		if (b.Length > 2048) throw new Exception("pack too large");
		if (2048 - b.Length > 0 && 2048 - b.Length < 6) throw new Exception("pack padding too small");
		return Cat(b, Padding(2048 - b.Length));
	}
	static byte[] Psm(int ver)
	{
		var es = Cat(B(0x02, 0xE0), B16(8), Desc(0x02, B(0x18)), Desc(0x0E, B(0xC0, 0x75, 0x30)), B(0x06, 0xBD), B16(6), Desc(0x05, A("AC-3")));
		var body = Cat(B(0x80 | 0x20 | ver, 0xFF), B16(0), B16(es.Length), es);
		var pkt = Cat(B(0, 0, 1, 0xBC), B16(body.Length + 4), body);
		return WithCrc(pkt);
	}
	static byte[] Nav(long lbn, long sptm, long eptm, long scr)
	{
		var pci = new byte[979];
		Array.Copy(B32(lbn), 0, pci, 0, 4); Array.Copy(B32(sptm), 0, pci, 12, 4); Array.Copy(B32(eptm), 0, pci, 16, 4); Array.Copy(B(0x00, 0x00, 0x01, 0x40 | 0x05), 0, pci, 24, 4);
		var dsi = new byte[1017];
		Array.Copy(B32(scr / 300), 0, dsi, 0, 4); Array.Copy(B32(lbn), 0, dsi, 4, 4); Array.Copy(B32(11), 0, dsi, 8, 4); Array.Copy(B32(3), 0, dsi, 12, 4);
		Array.Copy(B16(1), 0, dsi, 24, 2); dsi[27] = 1; Array.Copy(B(0x00, 0x00, 0x01, 0x40 | 0x05), 0, dsi, 28, 4);
		Array.Copy(B32(45000), 0, dsi, 44, 4); Array.Copy(B32(45000 + 4 * 43200), 0, dsi, 48, 4);
		return Cat(B(0, 0, 1, 0xBF, 0x03, 0xD4, 0x00), pci, B(0, 0, 1, 0xBF, 0x03, 0xFA, 0x01), dsi);
	}
	// Video CD: MPEG-1 packs in sectors of 2324 bytes, the audio packs are filled up with 20 zero bytes behind the last packet
	static byte[] MakeVcd()
	{
		var o = new List<byte>();
		long scr = 0;
		for (int i = 0; i < 40; i++, scr += 1200) {
			bool audio = i % 4 == 3;
			o.AddRange(B(0, 0, 1, 0xBA, (int)(0x21 | ((scr >> 29) & 0x0E)), (int)((scr >> 22) & 0xFF), (int)(((scr >> 14) & 0xFE) | 1), (int)((scr >> 7) & 0xFF), (int)(((scr << 1) & 0xFE) | 1), 0x80, 0x1B, 0x91));
			int n = 2324 - 12 - 6 - (audio ? 20 : 0);
			o.AddRange(Cat(B(0, 0, 1, audio ? 0xC0 : 0xE0), B16(n), B(0x0F), Fill(n - 1, 0x55)));
			if (audio) o.AddRange(Fill(20, 0));
		}
		o.AddRange(B(0, 0, 1, 0xB9));
		return o.ToArray();
	}
	static byte[] MakePS(bool hostile)
	{
		var o = new List<byte>();
		const int mux = 25200;
		long scr = 0; long lbn = 0; int f = 0, a = 0;
		for (int vobu = 0; vobu < 4; vobu++) {
			long vpts = 45000 + f * 3600;
			o.AddRange(Pack(scr, mux, SystemHeader(mux), Nav(lbn, vpts, vpts + 12 * 3600, scr))); scr += 43886; lbn++;
			if (vobu == 0) { o.AddRange(Pack(scr, mux, Psm(1))); scr += 43886; lbn++; }
			for (int i = 0; i < 6; i++, f++) {
				long pts = 45000 + f * 3600;
				o.AddRange(Pack(scr, mux, Pes(0xE0, pts + 3600, pts, Mpeg2VideoPicture(f, 2034 - 19), false, 0))); scr += 43886; lbn++;
				if (i % 3 == 2) {
					long apts = 45000 + a * 2880; a++;
					o.AddRange(Pack(scr, mux, Pes(0xBD, apts, -1, Cat(B(0x80, 0x02, 0x00, 0x01), Ac3Frame(), Ac3Frame()), false, 0))); scr += 43886; lbn++;
					o.AddRange(Pack(scr, mux, Pes(0xBD, apts, -1, Cat(B(0xA0, 0x01, 0x00, 0x04, 0x00, 0x01, 0x80), Fill(1600, 0)), false, 0))); scr += 43886; lbn++;
				}
			}
		}
		o.AddRange(B(0, 0, 1, 0xB9));
		if (!hostile) return o.ToArray();
		// hostile: PES length 0, PSM with oversized lengths, garbage, PES running past EOF
		var h = new List<byte>(Sub(o.ToArray(), 0, 2048 * 3));
		h.AddRange(Pack(scr, mux, B(0, 0, 1, 0xE0, 0, 0, 0x81, 0x80, 0x05), Ts5(2, 90000), Fill(100, 0x55))); scr += 43886;
		h.AddRange(Pack(scr, mux, Cat(B(0, 0, 1, 0xBC, 0, 20, 0x82, 0xFF, 0xFF, 0xF0, 0x00, 0x08, 0x1B, 0xE0, 0xFF, 0xFF), B32(0)))); scr += 43886;
		h.AddRange(Fill(777, 0x00)); h.AddRange(B(0, 0, 1)); h.AddRange(Fill(333, 0x47));
		h.AddRange(Pack(scr, mux, B(0, 0, 1, 0xBD, 0x00, 0x09, 0x81, 0x80, 0x05), Ts5(2, 90000), B(0xA0, 1, 0, 1))); scr += 43886;
		h.AddRange(PackHeader(scr, 0)); h.AddRange(B(0, 0, 1, 0xBD, 0xFF, 0xFF, 0x81, 0x80, 0x05)); h.AddRange(Ts5(2, 99000)); h.AddRange(B(0x80, 1, 0, 1, 0x0B, 0x77));
		return h.ToArray();
	}

	// elementary video streams: slice headers with extra_information_slice, MPEG-2 intra slice fields and priority_breakpoint
	static byte[] Slices(bool mpeg2)
	{
		var o = new List<byte>(B(0, 0, 1, 0xB3, 0x02, 0x00, 0x20, 0x13, 0xFF, 0xFF, 0xE0, 0x80)); // 32x32
		if (mpeg2) o.AddRange(B(0, 0, 1, 0xB5, 0x14, 0x8A, 0x00, 0x01, 0x00, 0x00));
		if (mpeg2) o.AddRange(B(0, 0, 1, 0xB5, 0x22, 0x01, 0x02, 0x01, 0x00)); // sequence display extension without color description
		o.AddRange(B(0, 0, 1, 0x00, 0x00, 0x0F, 0xFF, 0xF8));
		if (mpeg2) o.AddRange(B(0, 0, 1, 0xB5, 0x8F, 0xFF, 0xF3, 0x41, 0x80));
		if (mpeg2) o.AddRange(B(0, 0, 1, 0x01, 0x2E, 0x03, 0x56, 0x55, 0x55)); // scale 5, intra_slice 1, 1 extra byte 0xab
		else o.AddRange(B(0, 0, 1, 0x01, 0x2E, 0xAC, 0x55, 0x55)); // scale 5, 1 extra byte 0xab
		o.AddRange(B(0, 0, 1, 0x02, 0x28, 0x55, 0x55)); // scale 5
		o.AddRange(B(0, 0, 1, 0x01, 0xFF, 0xFF)); // header does not end within the slice
		if (mpeg2) {
			o.AddRange(B(0, 0, 1, 0xB5, 0x50, 0x00)); // sequence scalable extension: data partitioning
			o.AddRange(B(0, 0, 1, 0x01, 0x0A, 0x50, 0x55)); // priority_breakpoint 5, scale 5
		}
		o.AddRange(B(0, 0, 1, 0xB7, 0, 0, 1, 0xB3));
		return o.ToArray();
	}
	// PES and pack headers with rare fields and wrong marker bits, each followed by a valid packet
	static byte[] PesHeaders()
	{
		var o = new List<byte>();
		var good = Cat(B(0, 0, 1, 0xC0, 0, 18, 0x80, 0x80, 0x05), Ts5(2, 90000), Fill(10, 0x55));
		o.AddRange(PackHeader(0, 25200)); o.AddRange(good);
		o.AddRange(Cat(B(0, 0, 1, 0xC0, 0, 18, 0x80, 0x01, 0x05, 0x4E, 0x03, 0xAA, 0xAA, 0xAA), Fill(10, 0x55))); // pack_header_field of 3 bytes
		o.AddRange(Cat(B(0, 0, 1, 0xC0, 0, 15, 0x80, 0x01, 0x02, 0x0F, 0x80), Fill(10, 0x55))); // PES_extension_field_length 0
		o.AddRange(Cat(B(0, 0, 1, 0xC0, 0, 17, 0xFF, 0xFF, 0x80, 0x00, 0x02, 0xFF, 0xFF), Fill(10, 0x55))); // stuffing in front of the header
		o.AddRange(Cat(B(0, 0, 1, 0xC0, 0, 18, 0x80, 0x80, 0x05, 0x20, 0x00, 0x00, 0x00, 0x00), Fill(10, 0x55))); // PTS without marker bits
		o.AddRange(good);
		o.AddRange(Cat(B(0, 0, 1, 0xC0, 0, 18, 0x80, 0x80, 0x02), Ts5(2, 93600), Fill(10, 0x55))); // header length too small for the PTS
		o.AddRange(Cat(B(0, 0, 1, 0xC0, 0, 11, 0xC0), Fill(10, 0x55))); // unknown header type
		o.AddRange(good);
		o.AddRange(B(0, 0, 1, 0xBA, 0x44, 0, 0, 0, 0, 0, 0, 0, 0, 0)); o.AddRange(good); // SCR without marker bits
		o.AddRange(B(0, 0, 1, 0xBA, 0x80, 0, 0)); o.AddRange(good); // unknown pack header type
		o.AddRange(B(0, 0, 1, 0xB9));
		return o.ToArray();
	}

	// ---- files ----
	static void W(string dir, string name, byte[] b) { File.WriteAllBytes(Path.Combine(dir, name), b); }

	public static void Generate(string dir)
	{
		Directory.CreateDirectory(dir);
		string h = Path.Combine(dir, "hostile");
		Directory.CreateDirectory(h);

		// (a) DVB TS: PAT/PMT/SDT/EIT/NIT/TDT/TOT, H.264 + AAC + AC-3 + DVB subtitles + teletext
		var m = new Mux();
		AddTables(m, 2.0, GoodPmt(0, false), 0x100, null, -1);
		AddAV(m, 2.0, false, 0x101, 0x102, 0x103, 0x104, 0x105, -1);
		var good = m.Run();
		W(dir, "dvb_h264_aac_ac3.ts", good);

		// (b) errors: CC errors, duplicate packet, PMT with bad CRC, 100 ms PCR gap, PTS backwards, SCTE-35
		m = new Mux();
		var bad = GoodPmt(1, true); bad[bad.Length - 1] ^= 0xFF;
		AddTables(m, 2.0, GoodPmt(1, true), 0x100, bad, 0.5);
		AddAV(m, 2.0, false, 0x101, 0x102, 0x103, 0, 0, 10);
		m.Add(0x1F0, 0.8, SpliceInsert(10L * 90000 + 2 * 90000), true);
		m.Add(0x1F0, 1.2, TimeSignal(10L * 90000 + 3 * 90000), true);
		m.Add(0x1F0, 1.3, TimeSignal(10L * 90000 + 3 * 90000), true); // repeated: shown once
		m.SkipCCAt[0x102] = 20; m.SkipCCAt[0x101] = 50; m.DupAt[0x103] = 5;
		m.PcrGapFrom = 1.0; m.PcrGapTo = 1.1;
		W(dir, "errors_scte35.ts", m.Run());

		// (c) M2TS with HEVC and AC-3 (Blu-ray style PIDs)
		m = new Mux { Prefix = 4, PcrPid = 0x1011, Rate = 3000000 };
		var pmt = Pmt(1, 0, 0x1011, Desc(0x05, A("HDMV")), EsEntry(0x24, 0x1011, Desc(0x05, A("HDMV"))), EsEntry(0x81, 0x1100, Desc(0x05, A("HDMV"))));
		for (double t = 0; t < 1.0; t += 0.1) { m.Add(0, t, Pat(1, 0, 1, 0x100), true); m.Add(0x100, t + 0.001, pmt, true); }
		AddAV(m, 1.0, true, 0x1011, 0, 0x1100, 0, 0, -1);
		W(dir, "bluray_hevc.m2ts", m.Run());

		// (d) DVD style program stream: MPEG-2 video, AC-3 and LPCM in private stream 1, NAV packs, PSM
		W(dir, "dvd_mpeg2_ac3_lpcm.mpg", MakePS(false));
		W(dir, "vcd_zero_padding.mpg", MakeVcd());

		W(dir, "slices_mpeg1.m1v", Slices(false));
		W(dir, "slices_mpeg2.m2v", Slices(true));
		W(dir, "pes_headers.mpg", PesHeaders());

		// (e) hostile files
		W(h, "ps_hostile.mpg", MakePS(true));
		W(h, "truncated.ts", Sub(good, 0, 188 * 300 + 77));
		var garbage = new List<byte>(Sub(good, 0, 188 * 50)); garbage.AddRange(Fill(1000, 0x47)); garbage.AddRange(Sub(good, 188 * 50 + 3, 188 * 200)); W(h, "sync_loss.ts", garbage.ToArray());

		var l = new List<byte>();
		// section_length 4095 on the PAT, private section of 4093 bytes with a CC error inside
		l.AddRange(Mux0(0x0000, true, 0, Cat(B(0x00, 0x00, 0xBF, 0xFF, 0x00, 0x01, 0xC1, 0x00, 0x00), Fill(170, 0x11))));
		var big = Cat(B(0x00, 0x80, 0xFF, 0xFD), Fill(4093, 0x22));
		for (int o = 0, cc = 0; o < big.Length; o += 184, cc++) l.AddRange(Mux0(0x0012, o == 0, cc == 5 ? 9 : cc, Sub(big, o, Math.Min(184, big.Length - o))));
		// pointer_field beyond the packet
		l.AddRange(Mux0(0x0000, true, 1, Cat(B(0xFF), Fill(183, 0x00))));
		// valid CRC, but loop lengths beyond the section and descriptors beyond the loop
		var evil = Section(0x02, 1, 0, 0, 0, Cat(B16(0xE101), B(0xF3, 0xFF), B(0x1B, 0xE1, 0x01, 0xF0, 0x06, 0x0A, 0xC8, 0x64, 0x65, 0x75, 0x00)));
		var evil2 = Section(0x02, 2, 0, 0, 0, Cat(B16(0xE101), B(0xF0, 0x04, 0x05, 0x10, 0x41, 0x42), B(0x0F, 0xE1, 0x02, 0xFF, 0xFF)));
		var evilSdt = Section(0x42, 1, 0, 0, 0, Cat(B16(1), B(0xFF), B16(1), B(0xFD, 0x80, 0x08), B(0x48, 0x06, 0x01, 0xF0, 0x41, 0x42, 0x43, 0x44)));
		var evilEit = Section(0x4E, 1, 0, 0, 0, Cat(B16(1), B16(1), B(0, 0x4E), B16(1), Mjd(), B(0x20, 0, 0, 0, 1, 0), B(0x80, 0x09), B(0x4D, 0x07, 0x64, 0x65, 0x75, 0xF0, 0x41, 0x00, 0x00)));
		var evilScte = Scte35(B(0x05), Cat(B32(1), B(0x7F, 0xEF), SpliceTime(1000)), Desc(0x02, Cat(A("CUEI"), B32(1), B(0x7F, 0xDF), B(0, 0, 0, 1, 0), B(0x0C, 0xF0), B(1, 2, 3))));
		l.AddRange(Mux0(0x0000, true, 2, Cat(B(0), Pat(1, 0, 1, 0x100, 2, 0x200))));
		l.AddRange(Mux0(0x0100, true, 0, Cat(B(0), evil)));
		l.AddRange(Mux0(0x0200, true, 0, Cat(B(0), evil2)));
		l.AddRange(Mux0(0x0011, true, 0, Cat(B(0), evilSdt)));
		l.AddRange(Mux0(0x0012, true, 1, Cat(B(0), evilEit)));
		l.AddRange(Mux0(0x0200, true, 1, Cat(B(0), Section(0x02, 2, 1, 0, 0, Cat(B16(0xE101), B(0xF0, 0x00), EsEntry(0x86, 0x1F0, new byte[0]))))));
		l.AddRange(Mux0(0x01F0, true, 0, Cat(B(0), evilScte)));
		// several sections in one packet, the second one continues into the next packet
		var two = Cat(B(0), Sdt(), Section(0x46, 2, 1, 0, 0, Fill(300, 0x20)));
		for (int o = 0, cc = 1; o < two.Length; o += 184, cc++) l.AddRange(Mux0(0x0011, o == 0, cc, Sub(two, o, Math.Min(184, two.Length - o))));
		// PES with PES_packet_length 65535 ending after one packet, header length beyond the packet
		l.AddRange(Mux0(0x0101, true, 0, Cat(B(0, 0, 1, 0xE0, 0xFF, 0xFF, 0x80, 0xC0, 0xFF), Fill(175, 0x33))));
		l.AddRange(Mux0(0x0101, true, 1, Cat(B(0, 0, 1, 0xE0, 0x00, 0x00, 0x80, 0x80, 0x05), Ts5(2, 1000), Fill(170, 0x33))));
		// PES on many unannounced PIDs, adaptation field length errors, reserved adaptation_field_control
		for (int pid = 0x300; pid < 0x300 + 3000; pid++) l.AddRange(Mux0(pid, true, 0, Cat(B(0, 0, 1, 0xC0, 0x40, 0x00, 0x80, 0x80, 0x05), Ts5(2, pid * 90), Fill(170, 0xFF))));
		var af = Mux0(0x0101, false, 2, Fill(184, 0x44)); af[3] = 0x32; af[4] = 200; l.AddRange(af);
		var af0 = Mux0(0x0101, false, 3, Fill(184, 0x44)); af0[3] = 0x03; l.AddRange(af0);
		l.AddRange(Sub(Mux0(0x0000, true, 4, Cat(B(0), Pat(1, 2, 1, 0x100))), 0, 100));
		W(h, "ts_hostile.ts", l.ToArray());
	}
	static byte[] Mux0(int pid, bool pusi, int cc, byte[] payload)
	{
		if (payload.Length > 184) throw new Exception("payload too large");
		var p = new List<byte>(B(0x47, (pusi ? 0x40 : 0) | (pid >> 8), pid & 0xFF, (payload.Length < 184 ? 0x30 : 0x10) | (cc & 15)));
		if (payload.Length < 184) { int afl = 183 - payload.Length; p.Add((byte)afl); if (afl > 0) { p.Add(0); while (p.Count < 5 + afl) p.Add(0xFF); } }
		p.AddRange(payload);
		return p.ToArray();
	}
}
'@

Add-Type -TypeDefinition $source -Language CSharp
$full = [IO.Path]::GetFullPath($OutDir)
[MpgGen]::Generate($full)
Get-ChildItem $full -Recurse -File | Select-Object @{n='File';e={$_.FullName.Substring($full.Length + 1)}}, Length | Format-Table -AutoSize
