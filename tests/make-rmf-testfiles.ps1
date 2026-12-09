# Generates small synthetic RealMedia (.rm/.rmvb) and RealAudio (.ra) files for testing the RMF parser of AVIMaster.
# The files only have a valid object structure, the media data is dummy content.
#
#   powershell -ExecutionPolicy Bypass -File tests\make-rmf-testfiles.ps1 [-OutDir build\testfiles\rmf]
#
#   a_rv40_cook.rm        RV40 video + cook audio (RealAudio V5 header with extradata), keyframes, consistent INDX and PROP
#   b_surestream.rmvb     SureStream: logical-fileinfo (ASMRuleBook), MLTI audio with 2 embedded .ra headers (V5, V4),
#                         RV30 video, logical audio/video streams, V1 packets, one bad INDX entry, PROP NumPackets mismatch
#   c_raac_meta.rm        raac (AAC extradata) + .SUB chunk + RMMD metadata + RMJE footer + ID3v1 tag
#   d_v3.ra, d_v4_288.ra, d_v4_sipr.ra   standalone RealAudio V3 (14.4), V4 28.8, V4 sipr (+ ID3v1)
#   e_*.rm/.ra            hostile files: bogus lengths, huge counts, truncated packets, Pascal strings beyond end

param([string]$OutDir = (Join-Path $PSScriptRoot '..\build\testfiles\rmf'))

$source = @'
using System;
using System.Collections.Generic;
using System.IO;
using System.Text;

public static class RmfGen
{
	// ---- helpers (RealMedia is big endian) ----
	static byte[] Cat(params byte[][] parts) { var l = new List<byte>(); foreach (var p in parts) l.AddRange(p); return l.ToArray(); }
	static byte[] U8(int v) { return new byte[] { (byte)v }; }
	static byte[] U16(int v) { return new byte[] { (byte)(v >> 8), (byte)v }; }
	static byte[] U32(long v) { return new byte[] { (byte)(v >> 24), (byte)(v >> 16), (byte)(v >> 8), (byte)v }; }
	static byte[] A(string s) { return Encoding.ASCII.GetBytes(s); }
	static byte[] P8(string s) { return Cat(U8(s.Length), A(s)); }   // Pascal string, BYTE length
	static byte[] P16(string s) { return Cat(U16(s.Length), A(s)); } // WORD length
	static byte[] Zeros(int n) { return new byte[n]; }
	static byte[] Fill(int n, int seed) { var b = new byte[n]; for (int i = 0; i < n; ++i) b[i] = (byte)(seed + i * 7); return b; }
	static readonly byte[] RA = new byte[] { 0x2e, 0x72, 0x61, 0xfd }; // ".ra\xfd"

	// generic object: id, size (incl. 10 byte header), version
	static byte[] Chunk(string id, byte[] body, int version = 0) { return Cat(A(id), U32(body.Length + 10), U16(version), body); }
	static byte[] Rmf(int numHeaders) { return Chunk(".RMF", Cat(U32(0), U32(numHeaders))); }
	static byte[] Prop(long maxBr, long avgBr, long maxPs, long avgPs, long numPackets, long duration, long preroll, long indexOffset, long dataOffset, int numStreams, int flags)
	{
		return Chunk("PROP", Cat(U32(maxBr), U32(avgBr), U32(maxPs), U32(avgPs), U32(numPackets), U32(duration), U32(preroll), U32(indexOffset), U32(dataOffset), U16(numStreams), U16(flags)));
	}
	static byte[] Cont(string title, string author, string copyright, string comment) { return Chunk("CONT", Cat(P16(title), P16(author), P16(copyright), P16(comment))); }
	static byte[] Mdpr(int stream, long maxBr, long avgBr, long maxPs, long avgPs, long start, long preroll, long duration, string name, string mime, byte[] ts)
	{
		return Chunk("MDPR", Cat(U16(stream), U32(maxBr), U32(avgBr), U32(maxPs), U32(avgPs), U32(start), U32(preroll), U32(duration), P8(name), P8(mime), U32(ts.Length), ts));
	}

	// ---- type specific data ----
	// RealAudio V4/V5 common part (after magic + version)
	static byte[] RaCommon(int version, int flavor, long codedFrameSize, long bytesPerMinute, int subPacketH, int frameSize, int subPacketSize, long dataSize)
	{
		return Cat(U16(0), A(version == 5 ? ".ra5" : ".ra4"), U32(dataSize), U16(version), U32(version == 5 ? 0x4e : 0x46), U16(flavor), U32(codedFrameSize), U32(0x00010000), U32(bytesPerMinute), U32(0x00010000),
			U16(subPacketH), U16(frameSize), U16(subPacketSize), U16(0));
	}
	static byte[] RaV5(string interleaver, string codec, int sampleRate, int channels, byte[] extradata, int frameSize)
	{
		var h = Cat(RA, U16(5), RaCommon(5, 2, frameSize, 0, 16, frameSize, frameSize / 8, 0), Zeros(6), U16(sampleRate), U16(0), U16(16), U16(channels), A(interleaver), A(codec));
		if (extradata != null)
			h = Cat(h, U16(1), U8(0), U8(0), U32(extradata.Length), extradata);
		return h;
	}
	static byte[] RaV4(string interleaver, string codec, int sampleRate, int channels, byte[] extradata, int frameSize, long bytesPerMinute)
	{
		var h = Cat(RA, U16(4), RaCommon(4, 1, frameSize, bytesPerMinute, 12, frameSize, frameSize / 4, 0), U16(sampleRate), U16(0), U16(16), U16(channels), P8(interleaver), P8(codec));
		if (extradata != null)
			h = Cat(h, U16(1), U8(0), U32(extradata.Length), extradata);
		return h;
	}
	static byte[] CookExtra() { return Cat(U32(0x01000003), U16(1024), U16(50), U32(0), U16(3), U16(5)); } // joint stereo
	static byte[] CookExtraMono() { return Cat(U32(0x01000001), U16(256), U16(12)); }
	static byte[] AacExtra() { return new byte[] { 0x02, 0x12, 0x10 }; } // AAC LC, 44100 Hz (index 4), stereo
	static byte[] Video(string codec, int w, int h, double fps, byte[] extradata)
	{
		var b = Cat(A("VIDO"), A(codec), U16(w), U16(h), U16(12), U16(0), U16(0), U32((long)(fps * 65536)), extradata);
		return Cat(U32(b.Length + 4), b);
	}
	static byte[] NameValue(string name, int type, byte[] value)
	{
		var b = Cat(U16(0), P8(name), U32(type), U16(value.Length), value);
		return Cat(U32(b.Length + 4), b);
	}
	static byte[] Logical(int[] phys, long[] offsets, int[] rules, params byte[][] props)
	{
		var l = new List<byte[]>();
		l.Add(U16(0)); l.Add(U16(phys.Length));
		foreach (var p in phys) l.Add(U16(p));
		foreach (var o in offsets) l.Add(U32(o));
		l.Add(U16(rules.Length));
		foreach (var r in rules) l.Add(U16(r));
		l.Add(U16(props.Length));
		foreach (var p in props) l.Add(p);
		var b = Cat(l.ToArray());
		return Cat(U32(b.Length + 4), b);
	}
	static byte[] Mlti(int[] rules, params byte[][] subs)
	{
		var l = new List<byte[]>();
		l.Add(A("MLTI")); l.Add(U16(rules.Length));
		foreach (var r in rules) l.Add(U16(r));
		l.Add(U16(subs.Length));
		foreach (var s in subs) { l.Add(U32(s.Length)); l.Add(s); }
		return Cat(l.ToArray());
	}

	// ---- packets and index ----
	class Pkt { public int Stream; public long Ts; public bool Key; public int Version; public byte[] Data; public long Offset; public int Index; }
	static byte[] PacketBytes(Pkt p)
	{
		if (p.Version == 1)
			return Cat(U16(1), U16(13 + p.Data.Length), U16(p.Stream), U32(p.Ts), U16(p.Key ? 1 : 0), U8(p.Key ? 2 : 0), p.Data);
		return Cat(U16(0), U16(12 + p.Data.Length), U16(p.Stream), U32(p.Ts), U8(0), U8(p.Key ? 2 : 0), p.Data);
	}
	static byte[] Data(List<Pkt> pkts, long dataPos, long numPackets, long next)
	{
		long pos = dataPos + 18;
		var l = new List<byte[]>();
		int i = 0;
		foreach (var p in pkts) { p.Offset = pos; p.Index = i++; var b = PacketBytes(p); pos += b.Length; l.Add(b); }
		return Chunk("DATA", Cat(U32(numPackets), U32(next), Cat(l.ToArray())));
	}
	class Idx { public long Ts; public long Offset; public long Count; }
	static byte[] Indx(int stream, List<Idx> e, long next)
	{
		var l = new List<byte[]>();
		foreach (var x in e) l.Add(Cat(U16(0), U32(x.Ts), U32(x.Offset), U32(x.Count)));
		return Chunk("INDX", Cat(U32(e.Count), U16(stream), U32(next), Cat(l.ToArray())));
	}
	static List<Idx> IndexFor(List<Pkt> pkts, int stream, bool keyOnly)
	{
		var r = new List<Idx>();
		foreach (var p in pkts) if (p.Stream == stream && (!keyOnly || p.Key)) r.Add(new Idx { Ts = p.Ts, Offset = p.Offset, Count = p.Index });
		return r;
	}
	static long Len(List<byte[]> l) { long n = 0; foreach (var b in l) n += b.Length; return n; }

	static byte[] Id3v1(string title, string artist, string album, string year, string comment, int track, int genre)
	{
		Func<string, int, byte[]> F = (s, n) => { var b = new byte[n]; var a = Encoding.ASCII.GetBytes(s); Array.Copy(a, b, Math.Min(a.Length, n)); return b; };
		return Cat(A("TAG"), F(title, 30), F(artist, 30), F(album, 30), F(year, 4), F(comment, 28), U8(0), U8(track), U8(genre));
	}
	// RMMD property: size, type, flags, value offset, subproperties offset, num subproperties, name, value, list, subproperties
	static byte[] MdProp(string name, int type, byte[] value, params byte[][] subs)
	{
		int head = 28 + name.Length + 4 + value.Length;
		var list = new List<byte[]>();
		long off = head + 8 * subs.Length;
		foreach (var s in subs) { list.Add(Cat(U32(off), U32(1))); off += s.Length; }
		var body = Cat(U32(type), U32(0), U32(28 + name.Length + 4), U32(head), U32(subs.Length), U32(name.Length), A(name), U32(value.Length), value, Cat(list.ToArray()), Cat(subs));
		return Cat(U32(body.Length + 4), body);
	}

	// ---- (a) RV40 + cook ----
	static void MakeA(string dir)
	{
		var pkts = new List<Pkt>();
		for (int i = 0; i < 40; ++i) {
			pkts.Add(new Pkt { Stream = 0, Ts = i * 40, Key = (i % 10 == 0), Data = Fill(300 + (i % 3) * 20, i) });
			if (i % 2 == 0) pkts.Add(new Pkt { Stream = 1, Ts = i * 40, Key = true, Data = Fill(186, i + 100) });
		}
		Func<long, long, byte[][]> Header = (dpos, ipos) => new byte[][] {
			Rmf(5),
			Prop(80000, 70000, 340, 260, pkts.Count, 1600, 0, ipos, dpos, 2, 1),
			Cont("Test RV40/cook", "AVIMaster", "(c) nobody", "synthetic"),
			Mdpr(0, 70000, 62000, 340, 320, 0, 0, 1600, "Video Stream", "video/x-pn-realvideo", Video("RV40", 320, 240, 25.0, Cat(U32(0x01081010), U32(0x40000000)))),
			Mdpr(1, 22000, 19500, 186, 186, 0, 0, 1600, "Audio Stream", "audio/x-pn-realaudio", RaV5("genr", "cook", 44100, 2, CookExtra(), 186)),
		};
		long dataPos = Len(new List<byte[]>(Header(0, 0)));
		var data = Data(pkts, dataPos, pkts.Count, 0);
		long index0 = dataPos + data.Length;
		var ix0tmp = Indx(0, IndexFor(pkts, 0, true), 0);
		long index1 = index0 + ix0tmp.Length;
		var ix0 = Indx(0, IndexFor(pkts, 0, true), index1);
		var ix1 = Indx(1, IndexFor(pkts, 1, false), 0);
		File.WriteAllBytes(Path.Combine(dir, "a_rv40_cook.rm"), Cat(Cat(Header(dataPos, index0)), data, ix0, ix1));
	}

	// ---- (b) SureStream ----
	static void MakeB(string dir)
	{
		var pkts = new List<Pkt>();
		for (int i = 0; i < 30; ++i) {
			pkts.Add(new Pkt { Stream = 1, Ts = i * 100, Key = (i % 5 == 0), Data = Fill(500, i) });
			pkts.Add(new Pkt { Stream = 0, Ts = i * 100, Key = true, Version = 1, Data = Fill(232, i + 50) });
		}
		string rulebook = "#($Bandwidth < 20000),AverageBandwidth=8000,Priority=5;#($Bandwidth >= 20000),AverageBandwidth=32000,Priority=5;";
		Func<long, long, byte[][]> Header = (dpos, ipos) => new byte[][] {
			Rmf(8),
			Prop(120000, 90000, 513, 380, pkts.Count + 7, 3000, 500, ipos, dpos, 5, 0x0003),
			Cont("SureStream Test", "AVIMaster", "", ""),
			Mdpr(0, 40000, 18560, 232, 232, 0, 500, 3000, "Audio Stream", "audio/x-pn-multirate-realaudio",
				Mlti(new int[] { 0, 0, 1, 1 }, RaV5("genr", "cook", 22050, 1, CookExtraMono(), 232), RaV4("genr", "cook", 44100, 2, CookExtra(), 232, 0))),
			Mdpr(1, 60000, 40000, 500, 500, 0, 500, 3000, "Video Stream", "video/x-pn-realvideo",
				Video("RV30", 352, 288, 10.0, Cat(U32(0x01020000 | 0x00020000), U32(0x30202002), U8(88), U8(72), U8(44), U8(36)))),
			Mdpr(2, 40000, 18560, 232, 232, 0, 500, 3000, "", "logical-audio/x-pn-multirate-realaudio",
				Logical(new int[] { 0 }, new long[] { dpos }, new int[] { 0, 0 }, NameValue("ASMRuleBook", 2, A(rulebook)), NameValue("Language", 2, A("de")))),
			Mdpr(3, 60000, 40000, 500, 500, 0, 500, 3000, "", "logical-video/x-pn-multirate-realvideo",
				Logical(new int[] { 1 }, new long[] { dpos + 1 }, new int[] { 0, 0 }, NameValue("ASMRuleBook", 2, A("Marker=0,Priority=9;Marker=1,Priority=10;")))),
			Mdpr(4, 0, 0, 0, 0, 0, 0, 0, "", "logical-fileinfo",
				Logical(new int[0], new long[0], new int[0], NameValue("Title", 2, A("SureStream Test")), NameValue("StreamCount", 0, U32(2)), NameValue("Blob", 1, new byte[] { 1, 2, 3 }),
					NameValue("ASMRuleBook", 2, A(rulebook)))),
		};
		long dataPos = Len(new List<byte[]>(Header(0, 0)));
		var data = Data(pkts, dataPos, pkts.Count, 0);
		long index0 = dataPos + data.Length;
		var e = IndexFor(pkts, 1, true);
		e[2].Offset += 1;  // points into a packet
		e[3].Ts += 7;      // timestamp mismatch
		var ix = Indx(1, e, 0);
		File.WriteAllBytes(Path.Combine(dir, "b_surestream.rmvb"), Cat(Cat(Header(dataPos, index0)), data, ix));
	}

	// ---- (c) raac + RMMD + RMJE + .SUB + ID3v1 ----
	static void MakeC(string dir)
	{
		var pkts = new List<Pkt>();
		for (int i = 0; i < 20; ++i)
			pkts.Add(new Pkt { Stream = 0, Ts = i * 46, Key = true, Data = Fill(400, i) });
		var sub = Chunk(".SUB", Cat(A("subtitle data"), Zeros(3)));
		Func<long, long, byte[][]> Header = (dpos, ipos) => new byte[][] {
			Rmf(4),
			Prop(72000, 70000, 400, 400, pkts.Count, 900, 0, ipos, dpos, 1, 0),
			Cont("AAC Test", "", "", ""),
			Mdpr(0, 72000, 70000, 400, 400, 0, 0, 900, "Audio Stream", "audio/x-pn-realaudio", RaV5("vbrf", "raac", 44100, 2, AacExtra(), 400)),
			sub,
		};
		long dataPos = Len(new List<byte[]>(Header(0, 0)));
		var data = Data(pkts, dataPos, pkts.Count, 0);
		long index0 = dataPos + data.Length;
		var ix = Indx(0, IndexFor(pkts, 0, false), 0);
		var root = MdProp("", 9, new byte[0],
			MdProp("Track", 9, new byte[0],
				MdProp("Track/Title", 1, A("Real Title\0")),
				MdProp("Track/Artist", 1, A("Real Artist\0")),
				MdProp("Track/Year", 4, U32(2004)),
				MdProp("Track/Date", 7, A("20040102030405\0"))),
			MdProp("Cover", 5, Fill(16, 3)));
		var rmmdBody = Cat(A("RJMD"), U32(0), root);
		var rmmd = Cat(A("RMMD"), U32(rmmdBody.Length + 8), rmmdBody);
		var rmje = Cat(A("RMJE"), U32(0), U32(rmmd.Length));
		var id3 = Id3v1("ID3 Title", "ID3 Artist", "ID3 Album", "2004", "ID3 Comment", 7, 17);
		File.WriteAllBytes(Path.Combine(dir, "c_raac_meta.rm"), Cat(Cat(Header(dataPos, index0)), data, ix, rmmd, rmje, id3));
	}

	// ---- (d) standalone .ra ----
	static void MakeD(string dir)
	{
		// V3: header size counts from the end of the header size field
		var meta = Cat(P8("V3 Title"), P8("V3 Author"), P8("V3 Copyright"), P8("V3 Comment"));
		var payload3 = Fill(20 * 20, 9);
		var rest3 = Cat(Zeros(8), U16(60000 / 8 * 60 / 60), U32(payload3.Length), meta, U8(0), P8("lpcJ"));
		File.WriteAllBytes(Path.Combine(dir, "d_v3.ra"), Cat(RA, U16(3), U16(rest3.Length), rest3, payload3));

		var payload4 = Fill(6 * 228, 11);
		var h4 = Cat(RA, U16(4), RaCommon(4, 3, 228, 3600 * 60 / 8 * 8 / 8, 6, 228, 38, payload4.Length), U16(8000), U16(0), U16(16), U16(1), P8("Int4"), P8("28_8"),
			Zeros(3), P8("28.8 Title"), P8("Author"), P8(""), P8("Comment"));
		File.WriteAllBytes(Path.Combine(dir, "d_v4_288.ra"), Cat(h4, payload4));

		var payloadS = Fill(10 * 19, 13);
		var hs = Cat(RA, U16(4), RaCommon(4, 1, 19, 6500 * 60 / 8, 1, 19, 19, payloadS.Length), U16(8000), U16(0), U16(16), U16(1), P8("sipr"), P8("sipr"),
			Zeros(3), P8("Sipro Title"), P8(""), P8(""), P8(""));
		File.WriteAllBytes(Path.Combine(dir, "d_v4_sipr.ra"), Cat(hs, payloadS, Id3v1("Sipro", "Voice", "", "2001", "", 0, 101)));
	}

	// ---- (e) hostile ----
	static void MakeE(string dir)
	{
		// e1: bogus chunk sizes
		File.WriteAllBytes(Path.Combine(dir, "e1_bogus_sizes.rm"), Cat(Rmf(3), A("PROP"), U32(0x7ffffff0), U16(0), Zeros(40),
			A("MDPR"), U32(0xfffffff0), U16(0), Zeros(20), A("CONT"), U32(4), U16(0)));
		// e2: huge counts
		var bigLogical = Cat(U32(30), U16(0), U16(65535), U16(1), U16(2));
		var bigProps = Cat(U32(20), U16(0), U16(0), U16(0), U16(65535), U32(100), U16(0), U8(200), A("AB"));
		var mlti = Cat(A("MLTI"), U16(1), U16(0), U16(65535), U32(0x7fffffff), RA, U16(4));
		var raPascal = Cat(RA, U16(4), RaCommon(4, 1, 100, 0, 1, 100, 100, 0), U16(8000), U16(0), U16(16), U16(1), U8(200), A("Int4"));
		var cookHuge = Cat(RaV5("genr", "cook", 44100, 2, null, 100), U16(1), U8(0), U8(0), U32(0xffffff00), CookExtra());
		var aacShort = RaV5("vbrf", "raac", 44100, 2, new byte[] { 2, 0xf8 }, 100);
		var rvShort = Cat(U32(12), A("VIDO"), A("RV40"));
		var deep = MdProp("leaf", 1, A("x"));
		for (int i = 0; i < 20; ++i) deep = MdProp("n" + i, 9, new byte[0], deep);
		var rmmdBody = Cat(A("RJMD"), U32(0), deep, Cat(U32(28), U32(9), U32(0), U32(0), U32(0), U32(0x7fffffff), U32(0xffffff00)));
		var rmmd = Cat(A("RMMD"), U32(rmmdBody.Length + 8), rmmdBody);
		var indx = Chunk("INDX", Cat(U32(0xffffffff), U16(0), U32(0x12345678), U16(0), U32(5), U32(99)));
		File.WriteAllBytes(Path.Combine(dir, "e2_huge_counts.rm"), Cat(Rmf(9), Prop(0, 0, 0, 0, 0, 0, 0, 0, 0, 7, 0),
			Mdpr(0, 0, 0, 0, 0, 0, 0, 0, "", "logical-audio/x-pn-multirate-realaudio", bigLogical),
			Mdpr(1, 0, 0, 0, 0, 0, 0, 0, "", "logical-fileinfo", bigProps),
			Mdpr(2, 0, 0, 0, 0, 0, 0, 0, "", "audio/x-pn-multirate-realaudio", mlti),
			Mdpr(3, 0, 0, 0, 0, 0, 0, 0, "", "audio/x-pn-realaudio", raPascal),
			Mdpr(4, 0, 0, 0, 0, 0, 0, 0, "", "audio/x-pn-realaudio", cookHuge),
			Mdpr(5, 0, 0, 0, 0, 0, 0, 0, "", "audio/x-pn-realaudio", aacShort),
			Mdpr(6, 0, 0, 0, 0, 0, 0, 0, "", "video/x-pn-realvideo", rvShort),
			Chunk("MDPR", Cat(U16(7), Zeros(28), U8(250), A("short"))),
			indx, rmmd));
		// e3: truncated / bogus packets
		var pk = Cat(U16(0), U16(100), U16(0), U32(0), U8(0), U8(2), Fill(88, 1),
			U16(0), U16(2), // size < 4
			U16(7), U16(20), Fill(16, 2), // unknown version
			U16(0), U16(8), Fill(4, 3), // size < header
			U16(0), U16(60000), U16(0), U32(5), U8(0), U8(0), Fill(10, 4)); // beyond chunk
		var data = Chunk("DATA", Cat(U32(3), U32(0), pk));
		var trunc = Cat(Rmf(2), Prop(0, 0, 0, 0, 3, 0, 0, 0, 18 + 50, 0, 0), data);
		var data2 = Chunk("DATA", Cat(U32(1), U32(0), U16(0), U16(500), U16(0), U32(0), U8(0), U8(0), Fill(40, 5)));
		File.WriteAllBytes(Path.Combine(dir, "e3_truncated.rm"), Cat(trunc, data2, Fill(5, 9)));
		var all = Cat(trunc, data2);
		File.WriteAllBytes(Path.Combine(dir, "e3b_cut.rm"), Sub(all, 0, trunc.Length + 30)); // file ends inside a packet header
		// e4: garbage after the header
		File.WriteAllBytes(Path.Combine(dir, "e4_garbage.rm"), Cat(Rmf(1), Fill(3000, 77)));
		// e5: standalone .ra truncated / bogus
		var v5 = RaV5("genr", "cook", 44100, 2, null, 100);
		File.WriteAllBytes(Path.Combine(dir, "e5_ra_v5_cut.ra"), Sub(v5, 0, 40));
		File.WriteAllBytes(Path.Combine(dir, "e5_ra_v3_bogus.ra"), Cat(RA, U16(3), U16(60000), Zeros(8), U16(0), U32(0xffffffff), U8(250), A("abc")));
		File.WriteAllBytes(Path.Combine(dir, "e5_ra_v9.ra"), Cat(RA, U16(9), Fill(30, 1)));
		File.WriteAllBytes(Path.Combine(dir, "e5_ra_tiny.ra"), Cat(RA, U8(0)));
	}
	static byte[] Sub(byte[] b, int start, int len) { len = Math.Min(len, b.Length - start); var r = new byte[len]; Array.Copy(b, start, r, 0, len); return r; }

	public static void Run(string dir)
	{
		Directory.CreateDirectory(dir);
		MakeA(dir); MakeB(dir); MakeC(dir); MakeD(dir); MakeE(dir);
	}
}
'@

Add-Type -TypeDefinition $source -Language CSharp
$full = [IO.Path]::GetFullPath($OutDir)
[RmfGen]::Run($full)
Get-ChildItem $full | Select-Object Name, Length | Format-Table -AutoSize
