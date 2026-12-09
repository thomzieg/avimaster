# Generates synthetic HEIF/AVIF images and MP4 files for the extended MOV/MP4 parser of AVIMaster:
# image items, further codec configurations, loudness, chapters, location, timed metadata (GPMF, camm),
# inconsistent sample tables / fragments, hostile files and sample entry extensions (spatial video, QuickTime
# 'wave', timecode media information). Media data is dummy content.
#
#   powershell -ExecutionPolicy Bypass -File tests\make-mov-testfiles.ps1 [-OutDir build\testfiles\mov]

param([string]$OutDir = (Join-Path $PSScriptRoot '..\build\testfiles\mov'))

$source = @'
using System;
using System.Collections.Generic;
using System.IO;
using System.Text;

public static class MovGen
{
	// ---- helpers ----
	static byte[] Cat(params byte[][] parts) { var l = new List<byte>(); foreach (var p in parts) l.AddRange(p); return l.ToArray(); }
	static byte[] U8(int v) { return new byte[] { (byte)v }; }
	static byte[] U16(int v) { return new byte[] { (byte)(v >> 8), (byte)v }; }
	static byte[] U24(int v) { return new byte[] { (byte)(v >> 16), (byte)(v >> 8), (byte)v }; }
	static byte[] U32(long v) { return new byte[] { (byte)(v >> 24), (byte)(v >> 16), (byte)(v >> 8), (byte)v }; }
	static byte[] U64(ulong v) { return Cat(U32((long)(v >> 32)), U32((long)(v & 0xffffffff))); }
	static byte[] LE16(int v) { return new byte[] { (byte)v, (byte)(v >> 8) }; }
	static byte[] LE32(long v) { return new byte[] { (byte)v, (byte)(v >> 8), (byte)(v >> 16), (byte)(v >> 24) }; }
	static byte[] LEF(float f) { return BitConverter.GetBytes(f); }
	static byte[] LED(double d) { return BitConverter.GetBytes(d); }
	static byte[] Fcc(string s) { return Encoding.GetEncoding(28591).GetBytes(s); } // Latin-1: "\u00A9xyz"
	static byte[] Utf8(string s) { return Encoding.UTF8.GetBytes(s); }
	static byte[] Str(string s) { return Cat(Encoding.UTF8.GetBytes(s), new byte[] { 0 }); }
	static byte[] Zeros(int n) { return new byte[n]; }
	static byte[] Fill(int n, byte b) { var a = new byte[n]; for (int i = 0; i < n; i++) a[i] = b; return a; }
	static byte[] Hex(string s) { s = s.Replace(" ", ""); var b = new byte[s.Length / 2]; for (int i = 0; i < b.Length; i++) b[i] = Convert.ToByte(s.Substring(2 * i, 2), 16); return b; }
	static byte[] Box(string type, params byte[][] parts) { var p = Cat(parts); return Cat(U32(p.Length + 8), Fcc(type), p); }
	static byte[] Full(string type, int version, int flags, params byte[][] parts) { return Box(type, U8(version), U24(flags), Cat(parts)); }
	static byte[] Matrix() { return Cat(U32(0x10000), U32(0), U32(0), U32(0), U32(0x10000), U32(0), U32(0), U32(0), U32(0x40000000)); }

	class Bits
	{
		List<byte> b = new List<byte>(); int n = 0;
		public Bits Put(int nBits, long v) { for (int i = nBits - 1; i >= 0; i--) { if (n % 8 == 0) b.Add(0); if (((v >> i) & 1) != 0) b[b.Count - 1] |= (byte)(0x80 >> (n % 8)); n++; } return this; }
		public byte[] Get() { return b.ToArray(); }
	}

	static byte[] Ftyp(string major, params string[] compat) { var l = new List<byte[]> { Fcc(major), U32(0) }; foreach (var c in compat) l.Add(Fcc(c)); return Box("ftyp", l.ToArray()); }
	static byte[] Mvhd(int nextTrack, long duration) { return Full("mvhd", 0, 0, U32(0), U32(0), U32(1000), U32(duration), U32(0x10000), U16(0x100), Zeros(10), Matrix(), Zeros(24), U32(nextTrack)); }
	static byte[] Tkhd(int id, int w, int h, long duration) { return Full("tkhd", 0, 3, U32(0), U32(0), U32(id), U32(0), U32(duration), Zeros(8), U16(0), U16(0), U16(w == 0 ? 0x100 : 0), U16(0), Matrix(), U32(w << 16), U32(h << 16)); }
	static byte[] Mdhd(int timescale, long duration) { return Full("mdhd", 0, 0, U32(0), U32(0), U32(timescale), U32(duration), U16(0x55c4), U16(0)); }
	static byte[] Hdlr(string type, string name) { return Full("hdlr", 0, 0, U32(0), Fcc(type), Zeros(12), Str(name)); }
	// QuickTime style: component type 'mhlr' and a Pascal string name
	static bool QtHdlr = false;
	static byte[] HdlrQt(string type, string name) { var b = Encoding.ASCII.GetBytes(name); return Full("hdlr", 0, 0, Fcc("mhlr"), Fcc(type), Zeros(12), new byte[] { (byte)b.Length }, b); }
	static byte[] Dinf() { return Box("dinf", Full("dref", 0, 0, U32(1), Full("url ", 0, 1))); }
	static byte[] Vmhd() { return Full("vmhd", 0, 1, U16(0), Zeros(6)); }
	static byte[] Smhd() { return Full("smhd", 0, 0, U16(0), U16(0)); }
	static byte[] Nmhd() { return Full("nmhd", 0, 0); }
	static byte[] Gmhd(params byte[][] children) { return Box("gmhd", Full("gmin", 0, 0, U16(0x40), U16(0x8000), U16(0x8000), U16(0x8000), U16(0), U16(0)), Cat(children)); }
	static byte[] Tcmi() { return Full("tcmi", 0, 0, U16(0), U16(0), U16(12), U16(0), U16(0), U16(0), U16(0), U16(0xffff), U16(0xffff), U16(0xffff), U8(6), Encoding.ASCII.GetBytes("System")); }

	static byte[] VisualEntry(string format, int w, int h, params byte[][] children)
	{
		var name = new byte[32]; var n = Encoding.ASCII.GetBytes("AVIMaster Test"); name[0] = (byte)n.Length; Array.Copy(n, 0, name, 1, n.Length);
		return Box(format, Zeros(6), U16(1), U16(0), U16(0), Zeros(12), U16(w), U16(h), U32(0x480000), U32(0x480000), U32(0), U16(1), name, U16(0x18), U16(0xffff), Cat(children));
	}
	static byte[] AudioEntry(string format, int channels, int rate, params byte[][] children)
	{
		return Box(format, Zeros(6), U16(1), U16(0), U16(0), U32(0), U16(channels), U16(16), U16(0), U16(0), U32((long)rate << 16), Cat(children));
	}
	static byte[] PlainEntry(string format, params byte[][] children) { return Box(format, Zeros(6), U16(1), Cat(children)); }
	static byte[] Tx3gEntry() { return Box("tx3g", Zeros(6), U16(1), U32(0), U8(1), U8(0xff), U32(0), U16(0), U16(0), U16(0), U16(0), U16(0), U16(0), U16(1), U8(0), U8(18), U32(0xffffffff), Box("ftab", U16(1), U16(1), U8(5), Encoding.ASCII.GetBytes("Serif"))); }

	// track with consistent tables: all samples in one chunk at 'offset'
	static byte[] Trak(int id, string handler, byte[] entry, int timescale, int[] sizes, long offset, params byte[][] extra)
	{
		int n = sizes.Length;
		long duration = (long)n * timescale / 10; // 0.1 s per sample
		var sz = new List<byte[]>(); foreach (var s in sizes) sz.Add(U32(s));
		var mhd = handler == "vide" ? Vmhd() : handler == "soun" ? Smhd() : handler == "text" ? Gmhd(Box("text", Matrix())) : handler == "tmcd" ? Gmhd(Box("tmcd", Tcmi()))
			: handler == "sbtl" ? Full("sthd", 0, 0) : Nmhd();
		var stbl = Box("stbl", Full("stsd", 0, 0, U32(1), entry), Full("stts", 0, 0, U32(1), U32(n), U32(timescale / 10)),
			Full("stsc", 0, 0, U32(1), U32(1), U32(n), U32(1)), Full("stsz", 0, 0, U32(0), U32(n), Cat(sz.ToArray())), Full("stco", 0, 0, U32(1), U32(offset)));
		return Box("trak", Tkhd(id, handler == "vide" ? 320 : 0, handler == "vide" ? 240 : 0, (long)n * 100), Cat(extra),
			Box("mdia", Mdhd(timescale, duration), (QtHdlr ? HdlrQt(handler, handler + " handler") : Hdlr(handler, handler + " handler")), Box("minf", mhd, Dinf(), stbl)));
	}
	static int[] Sizes(int n, int size) { var a = new int[n]; for (int i = 0; i < n; i++) a[i] = size; return a; }
	static int Sum(int[] a) { int s = 0; foreach (var x in a) s += x; return s; }

	// ---- (a) HEIC: 2x2 grid, thumbnail, alpha, Exif, XMP; iloc v1 with base offset into 'mdat', grid in 'idat' ----
	static byte[] Ent(int tag, int type, long count, byte[] value) { return Cat(U16(tag), U16(type), U32(count), value, Zeros(4 - value.Length)); }
	static byte[] Exif()
	{
		// TIFF: header, IFD0 (7 entries) -> Exif IFD (10 entries) and GPS IFD (9 entries), then the data area
		int exifIfd = 8 + 2 + 7 * 12 + 4, gpsIfd = exifIfd + 2 + 10 * 12 + 4, data = gpsIfd + 2 + 9 * 12 + 4;
		var d = new List<byte>();
		Func<byte[], byte[]> At = delegate(byte[] b) { var off = data + d.Count; d.AddRange(b); return U32(off); };
		var ifd0 = Cat(U16(7),
			Ent(0x010f, 2, 6, At(Str("Apple"))),
			Ent(0x0110, 2, 14, At(Str("iPhone 15 Pro"))),
			Ent(0x0112, 3, 1, U16(6)),                                   // Orientation: rotated 90 CW
			Ent(0x0131, 2, 5, At(Str("17.1"))),
			Ent(0x0132, 2, 20, At(Str("2026:12:08 10:00:00"))),
			Ent(0x8769, 4, 1, U32(exifIfd)),
			Ent(0x8825, 4, 1, U32(gpsIfd)),
			U32(0));
		var exif = Cat(U16(10),
			Ent(0x829a, 5, 1, At(Cat(U32(1), U32(120)))),               // 1/120 s
			Ent(0x829d, 5, 1, At(Cat(U32(178), U32(100)))),             // f/1.8
			Ent(0x8822, 3, 1, U16(2)),                                   // normal program
			Ent(0x8827, 3, 1, U16(64)),
			Ent(0x9003, 2, 20, At(Str("2026:12:08 10:00:00"))),
			Ent(0x9011, 2, 7, At(Str("+01:00"))),
			Ent(0x9209, 3, 1, U16(16)),                                  // flash off, compulsory
			Ent(0x920a, 5, 1, At(Cat(U32(686), U32(100)))),
			Ent(0x927c, 7, 16, At(Cat(Fcc("Apple iOS"), Zeros(1), U16(1), Fcc("MM"), Zeros(2)))),
			Ent(0xa405, 3, 1, U16(24)),
			U32(0));
		var gps = Cat(U16(9),
			Ent(0x0000, 1, 4, Hex("02020000")),
			Ent(0x0001, 2, 2, Str("N")),
			Ent(0x0002, 5, 3, At(Cat(U32(48), U32(1), U32(8), U32(1), U32(1375), U32(100)))),
			Ent(0x0003, 2, 2, Str("E")),
			Ent(0x0004, 5, 3, At(Cat(U32(11), U32(1), U32(34), U32(1), U32(3137), U32(100)))),
			Ent(0x0005, 1, 1, U8(0)),
			Ent(0x0006, 5, 1, At(Cat(U32(52030), U32(100)))),
			Ent(0x0007, 5, 3, At(Cat(U32(9), U32(1), U32(0), U32(1), U32(1250), U32(100)))),
			Ent(0x001d, 2, 11, At(Str("2026:12:08"))),
			U32(0));
		var tiff = Cat(Fcc("MM"), U16(42), U32(8), ifd0, exif, gps, d.ToArray());
		return Cat(U32(0), tiff);
	}
	static byte[] Heic()
	{
		var tiles = Fill(400, 0x11); var thumb = Fill(50, 0x22); var alpha = Fill(60, 0x33); var exif = Exif();
		var xmp = Utf8("<x:xmpmeta xmlns:x=\"adobe:ns:meta/\"><rdf:RDF><rdf:Description xmp:CreatorTool=\"AVIMaster Test\"/></rdf:RDF></x:xmpmeta>");
		var payload = Cat(tiles, thumb, alpha, exif, xmp);
		var hvcC = Box("hvcC", U8(1), U8(0x01), U32(0x60000000), Hex("900000000000"), U8(90), U16(0xf000), U8(0xfc), U8(0xfd), U8(0xf8), U8(0xf8), U16(0), U8(0x0f), U8(0));
		var ipco = Box("ipco", hvcC,                          // 1
			Full("ispe", 0, 0, U32(512), U32(384)),            // 2 tile
			Full("ispe", 0, 0, U32(1024), U32(768)),           // 3 grid
			Box("irot", U8(1)),                                // 4
			Full("pixi", 0, 0, U8(3), U8(8), U8(8), U8(8)),     // 5
			Box("colr", Fcc("nclx"), U16(12), U16(13), U16(6), U8(0x80)), // 6
			Full("ispe", 0, 0, U32(160), U32(120)),            // 7 thumbnail
			Full("auxC", 0, 0, Str("urn:mpeg:mpegB:cicp:systems:auxiliary:alpha")), // 8
			Full("ispe", 0, 0, U32(1024), U32(768)));          // 9 alpha
		var ipma = Full("ipma", 0, 0, U32(7),
			U16(1), U8(4), U8(3), U8(0x84), U8(6), U8(5),
			U16(2), U8(2), U8(0x81), U8(2), U16(3), U8(2), U8(0x81), U8(2), U16(4), U8(2), U8(0x81), U8(2), U16(5), U8(2), U8(0x81), U8(2),
			U16(6), U8(2), U8(0x81), U8(7),
			U16(7), U8(3), U8(0x81), U8(9), U8(0x88));
		var iinf = Full("iinf", 0, 0, U16(9),
			Full("infe", 2, 0, U16(1), U16(0), Fcc("grid"), Str("")),
			Full("infe", 2, 1, U16(2), U16(0), Fcc("hvc1"), Str("")), Full("infe", 2, 1, U16(3), U16(0), Fcc("hvc1"), Str("")),
			Full("infe", 2, 1, U16(4), U16(0), Fcc("hvc1"), Str("")), Full("infe", 2, 1, U16(5), U16(0), Fcc("hvc1"), Str("")),
			Full("infe", 2, 0, U16(6), U16(0), Fcc("hvc1"), Str("Thumbnail")),
			Full("infe", 2, 0, U16(7), U16(0), Fcc("hvc1"), Str("Alpha")),
			Full("infe", 2, 0, U16(8), U16(0), Fcc("Exif"), Str("")),
			Full("infe", 3, 0, U32(9), U16(0), Fcc("mime"), Str("XMP"), Str("application/rdf+xml")));
		var iref = Full("iref", 0, 0, Box("dimg", U16(1), U16(4), U16(2), U16(3), U16(4), U16(5)), Box("thmb", U16(6), U16(1), U16(1)),
			Box("auxl", U16(7), U16(1), U16(1)), Box("cdsc", U16(8), U16(1), U16(1)), Box("cdsc", U16(9), U16(1), U16(1)));
		var idat = Box("idat", U8(0), U8(0), U8(1), U8(1), U16(1024), U16(768));
		Func<long, byte[]> make = delegate(long basePos) {
			var e = new List<byte[]>();
			e.Add(Cat(U16(1), U16(1), U16(0), U32(0), U16(1), U32(0), U32(8)));         // grid in idat
			for (int i = 0; i < 4; i++) e.Add(Cat(U16(2 + i), U16(0), U16(0), U32(basePos), U16(1), U32(100 * i), U32(100)));
			e.Add(Cat(U16(6), U16(0), U16(0), U32(basePos), U16(1), U32(400), U32(50)));
			e.Add(Cat(U16(7), U16(0), U16(0), U32(basePos), U16(1), U32(450), U32(60)));
			e.Add(Cat(U16(8), U16(0), U16(0), U32(basePos), U16(1), U32(510), U32(exif.Length)));
			e.Add(Cat(U16(9), U16(0), U16(0), U32(basePos), U16(1), U32(510 + exif.Length), U32(xmp.Length)));
			var iloc = Full("iloc", 1, 0, U8(0x44), U8(0x40), U16(e.Count), Cat(e.ToArray()));
			return Full("meta", 0, 0, Hdlr("pict", ""), Full("pitm", 0, 0, U16(1)), iinf, iloc, iref, idat, Box("iprp", ipco, ipma));
		};
		var ftyp = Ftyp("heic", "mif1", "heic");
		var meta = make(0);
		long mdatPayload = ftyp.Length + meta.Length + 8;
		meta = make(mdatPayload);
		return Cat(ftyp, meta, Box("mdat", payload));
	}

	// ---- (b) AVIF with av1C, a1lx, lsel, a1op ----
	static byte[] Avif()
	{
		var data = Fill(300, 0x44);
		var ipco = Box("ipco", Box("av1C", Hex("81200c00")), Full("ispe", 0, 0, U32(64), U32(64)), Full("pixi", 0, 0, U8(3), U8(10), U8(10), U8(10)),
			Box("a1lx", U8(0), U16(100), U16(100), U16(50)), Box("lsel", U16(0xffff)), Box("a1op", U8(0)),
			Box("colr", Fcc("nclx"), U16(9), U16(16), U16(9), U8(0)), Box("pasp", U32(1), U32(1)), Box("clap", U32(64), U32(1), U32(64), U32(1), U32(0), U32(1), U32(0), U32(1)));
		var ipma = Full("ipma", 0, 0, U32(1), U16(1), U8(9), U8(0x81), U8(2), U8(3), U8(4), U8(0x85), U8(6), U8(7), U8(8), U8(0x89));
		var ftyp = Ftyp("avif", "avif", "mif1", "miaf");
		Func<long, byte[]> make = delegate(long pos) {
			return Full("meta", 0, 0, Hdlr("pict", "AVIF"), Full("pitm", 0, 0, U16(1)),
				Full("iinf", 0, 0, U16(1), Full("infe", 2, 0, U16(1), U16(0), Fcc("av01"), Str("Color"))),
				Full("iloc", 0, 0, U8(0x44), U8(0x00), U16(1), U16(1), U16(0), U16(1), U32(pos), U32(data.Length)),
				Box("iprp", ipco, ipma));
		};
		var meta = make(0);
		meta = make(ftyp.Length + meta.Length + 8);
		return Cat(ftyp, meta, Box("mdat", data));
	}

	// ---- (c) codec configurations and loudness ----
	static byte[] VvcC()
	{
		var sps = Hex("00790000"); var pps = Hex("00810000");
		return Full("vvcC", 0, 0, U8(0xff), U16(0x0011), U8(0x5f), U8(0x01), U8(0x02), U8(83), U8(0x00), U8(0), U16(1920), U16(1080), U16(0),
			U8(2), U8(0x80 | 15), U16(1), U16(sps.Length), sps, U8(0x80 | 16), U16(1), U16(pps.Length), pps);
	}
	static byte[] EvcC() { var sps = Hex("320000"); return Box("evcC", U8(1), U8(1), U8(90), U32(0x001fffff), U32(0), U8(0x52), U16(1920), U16(1080), U8(0xff), U8(1), U8(0x80 | 24), U16(1), U16(sps.Length), sps); }
	static byte[] Ddts()
	{
		var b = new Bits().Put(2, 1).Put(5, 0).Put(1, 1).Put(6, 9).Put(14, 2012).Put(1, 0).Put(3, 0).Put(16, 0x000f).Put(1, 0).Put(1, 0).Put(1, 0).Put(5, 0).Get();
		return Box("ddts", U32(48000), U32(1536000), U32(1509000), U8(24), b);
	}
	static byte[] Codecs()
	{
		var ftyp = Ftyp("isom", "isom", "mp41");
		var tracks = new string[] { "vvc1", "evc1", "uncv", "dtsl", "mlpa", "mha1", "iamf" };
		var sizes = Sizes(10, 20);
		long pos = ftyp.Length + 8;
		var mdat = Box("mdat", Zeros(sizes.Length * 20 * tracks.Length));
		var traks = new List<byte[]>();
		var iacbObus = Cat(U8(31 << 3), U8(6), Fcc("iamf"), U8(0), U8(0), U8(0), U8(4), Fcc("Opus"));
		for (int t = 0; t < tracks.Length; t++) {
			byte[] entry;
			switch (tracks[t]) {
			case "vvc1": entry = VisualEntry("vvc1", 1920, 1080, VvcC()); break;
			case "evc1": entry = VisualEntry("evc1", 1920, 1080, EvcC()); break;
			case "uncv": entry = VisualEntry("uncv", 64, 64,
				Full("uncC", 0, 0, Fcc("rgb3"), U32(3), U16(0), U8(7), U8(0), U8(0), U16(1), U8(7), U8(0), U8(0), U16(2), U8(7), U8(0), U8(0),
					U8(0), U8(1), U8(0), U8(0), U32(0), U32(0), U32(0), U32(0), U32(0)),
				Box("cmpd", U32(4), U16(4), U16(5), U16(6), U16(0x8000), Str("urn:example:infrared"))); break;
			case "dtsl": entry = AudioEntry("dtsl", 6, 48000, Ddts()); break;
			case "mlpa": entry = AudioEntry("mlpa", 8, 48000, Box("dmlp", U32(0x0f3c0000), U16(9000 << 1), U32(0))); break;
			case "mha1": entry = AudioEntry("mha1", 6, 48000, Box("mhaC", U8(1), U8(0x0d), U8(6), U16(4), Hex("deadbeef"))); break;
			default: entry = AudioEntry("iamf", 0, 48000, Box("iacb", U8(1), U8(iacbObus.Length), iacbObus)); break;
			}
			string handler = t < 3 ? "vide" : "soun";
			traks.Add(Trak(t + 1, handler, entry, handler == "vide" ? 25 * 10 : 48000, sizes, pos + t * 200));
		}
		var tlou = Full("tlou", 0, 0, U16(0), U24((704 << 12) | 672), U8(0x23), U8(2), U8(1), U8(139), U8(0x23), U8(6), U8(32), U8(0x23));
		var alou = Full("alou", 1, 0, U8(1), U8(0), U16(0), U24(0), U8(0x00), U8(1), U8(2), U8(131), U8(0x13));
		var udta = Box("udta", Box("ludt", tlou, alou));
		var moov = Box("moov", Mvhd(tracks.Length + 1, 1000), Cat(traks.ToArray()), udta);
		return Cat(ftyp, mdat, moov);
	}

	// ---- (d) metadata: Nero + QuickTime chapters, location, kind, XMP, GPMF, camm, pdin ----
	static byte[] Klv(string key, char type, int size, int repeat, byte[] data)
	{
		int pad = (4 - data.Length % 4) % 4;
		return Cat(Fcc(key), U8(type), U8(size), U16(repeat), data, Zeros(pad));
	}
	static byte[] Gpmf()
	{
		var strmGps = Cat(Klv("STNM", 'c', 43, 1, Encoding.ASCII.GetBytes("GPS (Lat., Long., Alt., 2D speed, 3D speed)")),
			Klv("UNIT", 'c', 3, 5, Encoding.ASCII.GetBytes("degdegm  m/sm/s")),
			Klv("SCAL", 'l', 4, 5, Cat(U32(10000000), U32(10000000), U32(1000), U32(1000), U32(100))),
			Klv("GPS5", 'l', 20, 2, Cat(U32(481351000), U32(115820000), U32(520000), U32(1500), U32(160), U32(481351100), U32(115820100), U32(520100), U32(1600), U32(170))));
		var strmAcc = Cat(Klv("STNM", 'c', 13, 1, Encoding.ASCII.GetBytes("Accelerometer")), Klv("SIUN", 'c', 4, 1, Encoding.ASCII.GetBytes("m/s2")),
			Klv("SCAL", 's', 2, 1, U16(418)), Klv("TSMP", 'L', 4, 1, U32(200)), Klv("ACCL", 's', 6, 2, Cat(U16(4100), U16(65535 - 100), U16(200), U16(4090), U16(0), U16(210))));
		var devc = Cat(Klv("DVID", 'L', 4, 1, U32(1)), Klv("DVNM", 'c', 9, 1, Encoding.ASCII.GetBytes("Hero Test")),
			Klv("STRM", '\0', 1, strmGps.Length, strmGps), Klv("STRM", '\0', 1, strmAcc.Length, strmAcc));
		return Klv("DEVC", '\0', 1, devc.Length, devc);
	}
	static byte[] Camm(int type)
	{
		switch (type) {
		case 2: return Cat(LE16(0), LE16(2), LEF(0.1f), LEF(-0.2f), LEF(0.3f));
		case 5: return Cat(LE16(0), LE16(5), LED(48.1351), LED(11.582), LED(520.5));
		default: return Cat(LE16(0), LE16(1), LE32(1000000), LE32(20000));
		}
	}
	static byte[] Chapter(byte[] text) { return Cat(U16(text.Length), text); }
	static byte[] Metadata()
	{
		var ftyp = Ftyp("mp42", "mp42", "isom");
		var pdin = Full("pdin", 0, 0, U32(100000), U32(2000), U32(500000), U32(300));
		var video = Fill(5 * 100, 0x55);
		var ch = new byte[][] { Chapter(Utf8("Kapitel 1")), Chapter(Utf8("\u00DCbersicht")), Chapter(Cat(Hex("feff"), Encoding.BigEndianUnicode.GetBytes("Ende"))) };
		var gpmf = Gpmf();
		var camm = new byte[][] { Camm(2), Camm(5), Camm(1) };
		var payload = Cat(video, Cat(ch), gpmf, Cat(camm));
		long pos = ftyp.Length + pdin.Length + 8;
		var chSizes = new int[] { ch[0].Length, ch[1].Length, ch[2].Length };
		var cammSizes = new int[] { camm[0].Length, camm[1].Length, camm[2].Length };
		long posCh = pos + video.Length, posGpmf = posCh + Sum(chSizes), posCamm = posGpmf + gpmf.Length;
		var xmp = Utf8("<x:xmpmeta xmlns:x=\"adobe:ns:meta/\"><rdf:RDF><rdf:Description dc:title=\"Test\"/></rdf:RDF></x:xmpmeta>");
		var trakV = Trak(1, "vide", VisualEntry("avc1", 320, 240), 250, Sizes(5, 100), pos, Box("tref", Box("chap", U32(2))),
			Box("udta", Full("kind", 0, 0, Str("urn:mpeg:dash:role:2011"), Str("main"))));
		var trakC = Trak(2, "text", Tx3gEntry(), 1000, chSizes, posCh);
		var trakG = Trak(3, "meta", PlainEntry("gpmd"), 1000, new int[] { gpmf.Length }, posGpmf);
		var trakM = Trak(4, "camm", PlainEntry("camm"), 1000, cammSizes, posCamm);
		var chpl = Full("chpl", 1, 0, U32(0), U8(3), U64(0), U8(9), Utf8("Kapitel 1"), U64(1000000), U8(10), Utf8("\u00DCbersicht"), U64(3000000), U8(4), Utf8("Ende"));
		var loci = Full("loci", 0, 0, U16(0x15c7), Str("M\u00FCnchen"), U8(0), U32((long)(11.582 * 65536)), U32((long)(48.1351 * 65536)), U32(520 * 65536), Str("earth"), Str("Marienplatz"));
		var xyz = Box("\u00A9xyz", U16(18), U16(0x15c7), Encoding.ASCII.GetBytes("+48.1351+011.5820/"));
		var udta = Box("udta", chpl, loci, xyz, Full("yrrc", 0, 0, U16(2026)), Full("albm", 0, 0, U16(0x15c7), Str("Testalbum"), U8(3)), Box("XMP_", xmp));
		var moov = Box("moov", Mvhd(5, 500), trakV, trakC, trakG, trakM, udta);
		var uuid = Box("uuid", Hex("be7acfcb97a942e89c71999491e3afac"), xmp);
		return Cat(ftyp, pdin, Box("mdat", payload), moov, uuid);
	}

	// ---- (e) inconsistent sample tables, inconsistent fragments ----
	static byte[] Inconsistent()
	{
		var ftyp = Ftyp("isom", "isom");
		long pos = ftyp.Length + 8;
		var mdat = Box("mdat", Zeros(1000));
		var sz = new List<byte[]>(); for (int i = 0; i < 12; i++) sz.Add(U32(50));
		var stbl = Box("stbl", Full("stsd", 0, 0, U32(1), VisualEntry("avc1", 320, 240)),
			Full("stts", 0, 0, U32(1), U32(10), U32(100)),                  // 10 samples, duration 1000
			Full("stss", 0, 0, U32(4), U32(1), U32(6), U32(5), U32(15)),     // not ascending, beyond the sample count
			Full("stsc", 0, 0, U32(1), U32(1), U32(4), U32(1)),
			Full("stsz", 0, 0, U32(0), U32(12), Cat(sz.ToArray())),          // 12 samples
			Full("stco", 0, 0, U32(3), U32(pos), U32(pos + 2000), U32(5000000))); // 2nd behind the 'mdat' (in 'moov'), 3rd beyond the end of the file
		var trak = Box("trak", Tkhd(1, 320, 240, 1000), Box("mdia", Mdhd(1000, 2000), Hdlr("vide", ""), Box("minf", Vmhd(), Dinf(), stbl)));
		return Cat(ftyp, mdat, Box("moov", Mvhd(2, 1000), trak, Box("free", Zeros(3000))));
	}
	static byte[] Moof(int seq, int track, long tfdt, int samples, bool withTfdt)
	{
		var szs = new List<byte[]>(); for (int i = 0; i < samples; i++) szs.Add(U32(10));
		var trun = Full("trun", 0, 0x000200, U32(samples), Cat(szs.ToArray()));
		var traf = withTfdt ? Box("traf", Full("tfhd", 0, 0x020000, U32(track)), Full("tfdt", 1, 0, U64((ulong)tfdt)), trun)
			: Box("traf", Full("tfhd", 0, 0x020000, U32(track)), trun);
		return Cat(Box("moof", Full("mfhd", 0, 0, U32(seq)), traf), Box("mdat", Zeros(samples * 10)));
	}
	static byte[] FragBad()
	{
		var stbl = Box("stbl", Full("stsd", 0, 0, U32(1), VisualEntry("avc1", 320, 240)), Full("stts", 0, 0, U32(0)), Full("stsc", 0, 0, U32(0)), Full("stsz", 0, 0, U32(0), U32(0)), Full("stco", 0, 0, U32(0)));
		var trak = Box("trak", Tkhd(1, 320, 240, 0), Box("mdia", Mdhd(1000, 0), Hdlr("vide", ""), Box("minf", Vmhd(), Dinf(), stbl)));
		var moov = Box("moov", Mvhd(2, 0), Box("mvex", Full("trex", 0, 0, U32(1), U32(1), U32(1000), U32(0), U32(0))), trak);
		return Cat(Ftyp("iso6", "iso6"), moov,
			Moof(1, 1, 0, 5, true), Moof(3, 1, 7000, 5, true), Moof(2, 1, 12000, 5, true), Moof(4, 9, 0, 3, false));
	}

	// ---- (f) hostile files ----
	static byte[] HostileHeif()
	{
		var iinf = Full("iinf", 0, 0, U16(3), Full("infe", 2, 0, U16(1), U16(0), Fcc("hvc1"), Fcc("noterm")), // unterminated name
			Full("infe", 3, 0, U32(2), U16(0), Fcc("mime"), Fcc("abc")),                                       // unterminated, content type missing
			Full("infe", 2, 0, U16(3), U16(0)));                                                                 // too short
		var iloc = Full("iloc", 1, 0, U8(0x88), U8(0x80), U16(65535),
			U16(1), U16(0), U16(0), U64(0xfffffffffffffff0UL), U16(65535), U64(0x100), U64(0x10),  // base + offset overflows
			U16(2), U16(1), U16(0), U64(0), U16(1), U64(1000000), U64(16));                           // idat beyond
		var iloc2 = Full("iloc", 2, 0, U8(0x00), U8(0x00), U32(100000), U32(7), U16(0), U16(0), U16(65535)); // nothing per extent
		var ilocBad = Full("iloc", 1, 0, U8(0x35), U8(0x30), U16(1));                                // invalid field sizes
		var ipma = Full("ipma", 1, 1, U32(0x7fffffff), U32(77), U8(2), U16(0x8000 | 300), U16(5), U32(1), U8(200), U16(1));
		var iref = Full("iref", 1, 0, Box("dimg", U32(1), U16(1000), U32(99)), Box("thmb", U32(55), U16(1), U32(1)), U32(3), Fcc("xxxx"));
		var ipco = Box("ipco", Full("ispe", 0, 0, U32(1)), U32(0xffff), Fcc("ispe"));
		var grid = Full("iinf", 0, 0, U16(1), Full("infe", 2, 0, U16(10), U16(0), Fcc("grid"), Str("")));
		var meta = Full("meta", 0, 0, Hdlr("pict", ""), Full("pitm", 0, 0, U16(42)), iinf, iloc, iloc2, ilocBad, iref, Box("iprp", ipco, ipma), grid,
			Full("iloc", 0, 0, U8(0x44), U8(0x00), U16(1), U16(10), U16(0), U16(1), U32(0), U32(3)), Box("idat", Hex("00")));
		return Cat(Ftyp("heic", "mif1"), meta, Box("mdat", Zeros(16)));
	}
	static byte[] HostileGpmf()
	{
		var inner = Klv("GPS5", 'l', 255, 65535, Zeros(8));     // repeat far beyond the data
		for (int i = 0; i < 20; i++) inner = Klv("DEVC", '\0', 1, inner.Length, inner); // deep nesting
		var many = new List<byte[]>(); for (int i = 0; i < 3000; i++) many.Add(Klv("TMPC", 'f', 4, 1, U32(0x41c80000)));
		var sample1 = Cat(inner, Klv("DEVC", '\0', 1, 1000, Zeros(4)));
		var sample2 = Klv("DEVC", '\0', 4, Cat(many.ToArray()).Length / 4, Cat(many.ToArray()));
		var ftyp = Ftyp("mp41", "mp41");
		long pos = ftyp.Length + 8;
		var trak = Trak(1, "meta", PlainEntry("gpmd", Zeros(4)), 1000, new int[] { sample1.Length, sample2.Length }, pos);
		var chpl = Full("chpl", 0, 0, U8(200), U64(0), U8(4), Utf8("Eins"), U64(10000000), U8(250), Utf8("Zwei"));
		return Cat(ftyp, Box("mdat", sample1, sample2), Box("moov", Mvhd(2, 200), trak, Box("udta", chpl)));
	}

	// ---- (g) sample entry extensions: spatial video, QuickTime sound parameters, timecode/text media information ----
	static byte[] Extensions()
	{
		QtHdlr = true;
		var ftyp = Ftyp("qt  ", "qt  ");
		long pos = ftyp.Length + 8;
		var lhvc = Box("lhvC", U8(1), U16(0xf000), U8(0xfc), U8(0xcb), U8(2), U8(0xa1), U16(1), U16(4), Hex("42090e82"), U8(0xa2), U16(1), U16(3), Hex("440948"));
		var vexu = Box("vexu", Box("eyes", Full("stri", 0, 0, U8(3)), Full("hero", 0, 0, U8(1)), Box("cams", Full("blin", 0, 0, U32(63000))),
			Box("cmfy", Full("dadj", 0, 0, U32(-150)))), Box("proj", Full("prji", 0, 0, Fcc("rect"))), Box("pack", Full("pkin", 0, 0, Fcc("side"))));
		var sv3d = Box("sv3d", Full("svhd", 0, 0, Str("AVIMaster")), Box("proj", Full("prhd", 0, 0, U32(90 << 16), U32(0), U32(0)), Full("equi", 0, 0, U32(0), U32(0), U32(0), U32(0))));
		var video = VisualEntry("hvc1", 320, 240, lhvc, vexu, Box("hfov", U32(63400)), Full("st3d", 0, 0, U8(2)), sv3d,
			Full("taic", 0, 0, U64(1000), U32(10), U32(0x7fffffff), U8(0x80)),
			Cat(U32(8), U32(0x99)),                                            // empty box with a type which is no text
			Box("free", Zeros(3)));
		// composition offsets (version 0, one negative) and a media duration up to the composition end
		var vstbl = Box("stbl", Full("stsd", 0, 0, U32(1), video), Full("stts", 0, 0, U32(1), U32(4), U32(100)),
			Full("ctts", 0, 0, U32(2), U32(2), U32(200), U32(2), U32(-100)),
			Full("stsc", 0, 0, U32(1), U32(1), U32(4), U32(1)), Full("stsz", 0, 0, U32(50), U32(4)), Full("stco", 0, 0, U32(1), U32(pos)));
		var trakV = Box("trak", Tkhd(1, 320, 240, 600), Box("mdia", Mdhd(1000, 600), Hdlr("vide", ""), Box("minf", Vmhd(), Dinf(), vstbl)),
			Full("meta", 0, 0, Hdlr("null", ""), Full("iinf", 0, 0, U16(0))));      // track meta box without image items
		// QuickTime 'wave': raw ALAC configuration, raw iLBC parameters, regular atoms with terminator
		var alacCfg = Cat(U32(4096), U8(0), U8(16), U8(40), U8(10), U8(14), U8(2), U16(255), U32(0), U32(0), U32(44100));
		var alac = AudioEntry("alac", 2, 44100, Full("chan", 0, 0, U32(0x00650002), U32(0), U32(0), Zeros(20)), Box("wave", alacCfg, Zeros(8)));
		var ilbc = AudioEntry("ilbc", 1, 8000, Box("wave", U32(160), U32(0)));
		var mp4a = AudioEntry("mp4a", 2, 48000, Box("wave", Box("frma", Fcc("mp4a")), Box("mp4a", U32(0)),
			Full("esds", 0, 0, Hex("03 19 0001 00 04 11 40 15 000000 00000000 00000000 05 02 1190 06 01 02")), U32(8), U32(0)));
		var tmcd = PlainEntry("tmcd", U32(0), U32(0), U32(25), U32(1), U8(25), U8(0));
		var traks = Cat(trakV, Trak(2, "soun", alac, 44100, Sizes(2, 20), pos + 200), Trak(3, "soun", ilbc, 8000, Sizes(2, 20), pos + 240),
			Trak(4, "soun", mp4a, 48000, Sizes(2, 20), pos + 280), Trak(5, "tmcd", tmcd, 25, Sizes(1, 4), pos + 320), Trak(6, "text", Tx3gEntry(), 1000, Sizes(1, 10), pos + 330));
		// 'meta' with a handler without name and an ID3v2 tag
		var id3 = Cat(Fcc("ID3"), U8(4), U8(0), U8(0), U32(5), Zeros(5));
		var meta = Full("meta", 0, 0, Full("hdlr", 0, 0, U32(0), Fcc("ID32"), Zeros(12)), Full("ID32", 0, 0, U16(0x15c7), id3));
		QtHdlr = false;
		return Cat(ftyp, Box("mdat", Zeros(400)), Box("moov", Mvhd(7, 600), meta, traks));
	}
	// edit list in a track fragment (not standard, seen in the wild), track extension properties
	static byte[] FragExt()
	{
		var stbl = Box("stbl", Full("stsd", 0, 0, U32(1), VisualEntry("avc1", 320, 240)), Full("stts", 0, 0, U32(0)), Full("stsc", 0, 0, U32(0)), Full("stsz", 0, 0, U32(0), U32(0)), Full("stco", 0, 0, U32(0)));
		var trak = Box("trak", Tkhd(1, 320, 240, 0), Box("mdia", Mdhd(1000, 0), Hdlr("vide", ""), Box("minf", Vmhd(), Dinf(), stbl)));
		var mvex = Box("mvex", Full("trex", 0, 0, U32(1), U32(1), U32(100), U32(0), U32(0)), Full("trep", 0, 0, U32(1), Full("assp", 0, 0, U32(0))));
		var traf = Box("traf", Full("tfhd", 0, 0x020000, U32(1)), Full("tfdt", 1, 0, U64(0)),
			Box("edts", Full("elst", 1, 0, U32(1), U64(200), U64(0xffffffffffffffffUL), U16(1), U16(0))), Full("trun", 0, 0x000200, U32(2), U32(10), U32(10)));
		return Cat(Ftyp("iso6", "iso6"), Box("moov", Mvhd(2, 0), mvex, trak), Box("moof", Full("mfhd", 0, 0, U32(1)), traf), Box("mdat", Zeros(20)));
	}

	public static void Generate(string dir)
	{
		Directory.CreateDirectory(dir);
		File.WriteAllBytes(Path.Combine(dir, "grid.heic"), Heic());
		File.WriteAllBytes(Path.Combine(dir, "image.avif"), Avif());
		File.WriteAllBytes(Path.Combine(dir, "codecs.mp4"), Codecs());
		File.WriteAllBytes(Path.Combine(dir, "metadata.mp4"), Metadata());
		File.WriteAllBytes(Path.Combine(dir, "inconsistent.mp4"), Inconsistent());
		File.WriteAllBytes(Path.Combine(dir, "fragments-bad.mp4"), FragBad());
		File.WriteAllBytes(Path.Combine(dir, "hostile.heic"), HostileHeif());
		File.WriteAllBytes(Path.Combine(dir, "hostile-gpmf.mp4"), HostileGpmf());
		File.WriteAllBytes(Path.Combine(dir, "extensions.mov"), Extensions());
		File.WriteAllBytes(Path.Combine(dir, "fragments-ext.mp4"), FragExt());
	}
}
'@

Add-Type -TypeDefinition $source -Language CSharp
$dir = [IO.Path]::GetFullPath($OutDir)
[MovGen]::Generate($dir)
Get-ChildItem $dir -File | Select-Object Name, Length
