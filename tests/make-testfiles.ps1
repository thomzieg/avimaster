# Generates small synthetic MP4/MOV files for testing the MOV/MP4 parser of AVIMaster.
# The files only have a valid box structure, the media data is dummy content.
#
#   powershell -ExecutionPolicy Bypass -File tests\make-testfiles.ps1 [-OutDir build\testfiles]

param([string]$OutDir = (Join-Path $PSScriptRoot '..\build\testfiles'))

$source = @'
using System;
using System.Collections.Generic;
using System.IO;
using System.Text;

public static class Mp4Gen
{
	// ---- helpers ----
	static byte[] Cat(params byte[][] parts) { var l = new List<byte>(); foreach (var p in parts) l.AddRange(p); return l.ToArray(); }
	static byte[] U8(int v) { return new byte[] { (byte)v }; }
	static byte[] U16(int v) { return new byte[] { (byte)(v >> 8), (byte)v }; }
	static byte[] U24(int v) { return new byte[] { (byte)(v >> 16), (byte)(v >> 8), (byte)v }; }
	static byte[] U32(long v) { return new byte[] { (byte)(v >> 24), (byte)(v >> 16), (byte)(v >> 8), (byte)v }; }
	static byte[] U64(ulong v) { return Cat(U32((long)(v >> 32)), U32((long)(v & 0xffffffff))); }
	static byte[] Fcc(string s) { return Encoding.GetEncoding(28591).GetBytes(s); } // Latin-1: "\u00A9nam"
	static byte[] Str(string s) { return Cat(Encoding.UTF8.GetBytes(s), new byte[] { 0 }); }
	static byte[] Zeros(int n) { return new byte[n]; }
	static byte[] Hex(string s) { s = s.Replace(" ", ""); var b = new byte[s.Length / 2]; for (int i = 0; i < b.Length; i++) b[i] = Convert.ToByte(s.Substring(2 * i, 2), 16); return b; }
	static byte[] Box(string type, params byte[][] parts) { var p = Cat(parts); return Cat(U32(p.Length + 8), Fcc(type), p); }
	static byte[] Full(string type, int version, int flags, params byte[][] parts) { return Box(type, U8(version), U24(flags), Cat(parts)); }
	static byte[] Matrix() { return Cat(U32(0x10000), U32(0), U32(0), U32(0), U32(0x10000), U32(0), U32(0), U32(0), U32(0x40000000)); }

	static byte[] Ftyp(string major, params string[] compat) { var l = new List<byte[]> { Fcc(major), U32(0x200) }; foreach (var c in compat) l.Add(Fcc(c)); return Box("ftyp", l.ToArray()); }
	static byte[] Mvhd(int nextTrack) { return Full("mvhd", 0, 0, U32(0), U32(0), U32(1000), U32(10000), U32(0x10000), U16(0x100), Zeros(10), Matrix(), Zeros(24), U32(nextTrack)); }
	static byte[] Tkhd(int id, int w, int h) { return Full("tkhd", 0, 3, U32(0), U32(0), U32(id), U32(0), U32(10000), Zeros(8), U16(0), U16(0), U16(w == 0 ? 0x100 : 0), U16(0), Matrix(), U32(w << 16), U32(h << 16)); }
	static byte[] Mdhd(int timescale) { return Full("mdhd", 0, 0, U32(0), U32(0), U32(timescale), U32(timescale * 10), U16(0x55c4), U16(0)); }
	static byte[] HdlrIso(string type, string name) { return Full("hdlr", 0, 0, U32(0), Fcc(type), Zeros(12), Str(name)); }
	static byte[] Dinf() { return Box("dinf", Full("dref", 0, 0, U32(1), Full("url ", 0, 1))); }
	static byte[] Vmhd() { return Full("vmhd", 0, 1, U16(0), Zeros(6)); }
	static byte[] Smhd() { return Full("smhd", 0, 0, U16(0), U16(0)); }

	static byte[] VisualEntry(string format, int w, int h, params byte[][] children)
	{
		var name = new byte[32]; var n = Encoding.ASCII.GetBytes("AVIMaster Test"); name[0] = (byte)n.Length; Array.Copy(n, 0, name, 1, n.Length);
		return Box(format, Zeros(6), U16(1), U16(0), U16(0), Zeros(12), U16(w), U16(h), U32(0x480000), U32(0x480000), U32(0), U16(1), name, U16(0x18), U16(0xffff), Cat(children));
	}
	static byte[] AudioEntry(string format, int channels, int rate, params byte[][] children)
	{
		return Box(format, Zeros(6), U16(1), U16(0), U16(0), U32(0), U16(channels), U16(16), U16(0), U16(0), U32((long)rate << 16), Cat(children));
	}
	static byte[] Stsd(params byte[][] entries) { return Full("stsd", 0, 0, U32(entries.Length), Cat(entries)); }

	static byte[] AvcC()
	{
		var sps = Hex("6764002aacd940780227e5c05a808080a0000003002000000781e3064b2c");
		var pps = Hex("68ebecb22c");
		return Box("avcC", U8(1), U8(100), U8(0), U8(42), U8(0xff), U8(0xe1), U16(sps.Length), sps, U8(1), U16(pps.Length), pps, U8(0xfd), U8(0xf8), U8(0xf8), U8(0));
	}
	static byte[] HvcC()
	{
		var vps = Hex("40010c01ffff022000000300b0000003000003007b9809");
		var sps = Hex("420101022000000300b0000003000003007ba003c08010e59656924caf01010000030001000003001e08");
		var pps = Hex("4401c172b46240");
		return Box("hvcC", U8(1), U8(0x02), U32(0x20000000), Hex("900000000000"), U8(123), U16(0xf000), U8(0xfc), U8(0xfd), U8(0xfa), U8(0xfa), U16(0), U8(0x0f), U8(3),
			U8(0xa0), U16(1), U16(vps.Length), vps, U8(0xa1), U16(1), U16(sps.Length), sps, U8(0xa2), U16(1), U16(pps.Length), pps);
	}
	static byte[] Esds(int oti, byte[] dsi)
	{
		var dec = Cat(U8(oti), U8(0x15), U24(0x1800), U32(192000), U32(128000), U8(5), U8(dsi.Length), dsi);
		var es = Cat(U16(1), U8(0), U8(4), U8(dec.Length), dec, U8(6), U8(1), U8(2));
		return Full("esds", 0, 0, U8(3), U8(0x80), U8(0x80), U8(0x80), U8(es.Length), es); // with extended (4 byte) length
	}
	static byte[] Colr() { return Box("colr", Fcc("nclx"), U16(9), U16(16), U16(9), U8(0)); }
	static byte[] Sinf(string original, byte[] kid)
	{
		return Box("sinf", Box("frma", Fcc(original)), Full("schm", 0, 0, Fcc("cenc"), U32(0x10000)), Box("schi", Full("tenc", 0, 0, U8(0), U8(0), U8(1), U8(8), kid)));
	}

	// ---- files ----

	// classic (non fragmented) MP4: AVC video + AAC audio, sample tables, iTunes metadata
	static byte[] Classic()
	{
		var video = Box("trak", Tkhd(1, 1920, 1080), Box("mdia", Mdhd(90000), HdlrIso("vide", "VideoHandler"), Box("minf", Vmhd(), Dinf(), Box("stbl",
			Stsd(VisualEntry("avc1", 1920, 1080, AvcC(), Colr(), Box("pasp", U32(1), U32(1)), Box("btrt", U32(0), U32(8000000), U32(6000000)))),
			Full("stts", 0, 0, U32(1), U32(250), U32(3600)),
			Full("ctts", 0, 0, U32(2), U32(1), U32(7200), U32(1), U32(0)),
			Full("stss", 0, 0, U32(3), U32(1), U32(26), U32(51)),
			Full("stsc", 0, 0, U32(1), U32(1), U32(25), U32(1)),
			Full("stsz", 0, 0, U32(0), U32(4), U32(30000), U32(5000), U32(4000), U32(4500)),
			Full("stco", 0, 0, U32(2), U32(48), U32(9999999)),
			Full("sdtp", 0, 0, Hex("20101008")),
			Full("sgpd", 1, 0, Fcc("roll"), U32(2), U32(1), U16(0xffff)),
			Full("sbgp", 0, 0, Fcc("roll"), U32(1), U32(250), U32(1))))));
		var audio = Box("trak", Tkhd(2, 0, 0), Box("mdia", Mdhd(48000), HdlrIso("soun", "SoundHandler"), Box("minf", Smhd(), Dinf(), Box("stbl",
			Stsd(AudioEntry("mp4a", 2, 48000, Esds(0x40, Hex("1190")))),
			Full("stts", 0, 0, U32(1), U32(469), U32(1024)),
			Full("stsc", 0, 0, U32(1), U32(1), U32(469), U32(1)),
			Full("stsz", 0, 0, U32(371), U32(469)),
			Full("co64", 0, 0, U32(1), U64(64))))));
		var ilst = Box("ilst",
			Box("\u00A9nam", Box("data", U32(1), U32(0), Encoding.UTF8.GetBytes("Testfilm \u00E4\u00F6\u00FC"))),
			Box("trkn", Box("data", U32(0), U32(0), U16(0), U16(3), U16(12), U16(0))),
			Box("tmpo", Box("data", U32(21), U32(0), U16(120))),
			Box("----", Full("mean", 0, 0, Encoding.ASCII.GetBytes("com.apple.iTunes")), Full("name", 0, 0, Encoding.ASCII.GetBytes("iTunNORM")), Box("data", U32(1), U32(0), Encoding.ASCII.GetBytes(" 00000A2B"))));
		var udta = Box("udta", Full("meta", 0, 0, HdlrIso("mdir", ""), ilst));
		return Cat(Ftyp("isom", "isom", "iso2", "avc1", "mp41"), Box("moov", Mvhd(3), video, audio, udta), Box("mdat", Zeros(64)));
	}

	// fragmented MP4 (CMAF/DASH style) with Common Encryption, HEVC, Opus, AV1 and E-AC-3 sample entries
	static byte[] Fragmented()
	{
		var kid = Hex("00112233445566778899aabbccddeeff");
		var widevine = Full("pssh", 0, 0, Hex("edef8ba979d64acea3c827dcd51d21ed"), U32(8), Hex("1210001122334455"));
		var playready = Full("pssh", 1, 0, Hex("9a04f07998404286ab92e65be0885f95"), U32(1), kid, U32(4), Hex("deadbeef"));
		var video = Box("trak", Tkhd(1, 3840, 2160), Box("mdia", Mdhd(90000), HdlrIso("vide", "VideoHandler"), Box("minf", Vmhd(), Dinf(), Box("stbl",
			Stsd(VisualEntry("encv", 3840, 2160, HvcC(), Colr(), Box("mdcv", U16(13250), U16(34500), U16(7500), U16(3000), U16(34000), U16(16000), U16(15635), U16(16450), U32(10000000), U32(50)), Box("clli", U16(1000), U16(400)), Sinf("hvc1", kid)),
				 VisualEntry("av01", 1920, 1080, Box("av1C", Hex("81080c00")))),
			Full("stts", 0, 0, U32(0)), Full("stsc", 0, 0, U32(0)), Full("stsz", 0, 0, U32(0), U32(0)), Full("stco", 0, 0, U32(0))))));
		var audio = Box("trak", Tkhd(2, 0, 0), Box("mdia", Mdhd(48000), HdlrIso("soun", "SoundHandler"), Box("minf", Smhd(), Dinf(), Box("stbl",
			Stsd(AudioEntry("Opus", 2, 48000, Box("dOps", U8(0), U8(2), U16(312), U32(48000), U16(0), U8(0))),
				 AudioEntry("ec-3", 6, 48000, Box("dec3", U16(448 << 3), Hex("200f00"), U8(1), U8(16)))),
			Full("stts", 0, 0, U32(0)), Full("stsc", 0, 0, U32(0)), Full("stsz", 0, 0, U32(0), U32(0)), Full("stco", 0, 0, U32(0))))));
		var mvex = Box("mvex", Full("mehd", 1, 0, U64(900000)), Full("trex", 0, 0, U32(1), U32(1), U32(3600), U32(0), U32(0x01010000)), Full("trex", 0, 0, U32(2), U32(1), U32(960), U32(0), U32(0x02000000)));
		var moov = Box("moov", Mvhd(3), mvex, video, audio, widevine, playready);

		var styp = Box("styp", Fcc("msdh"), U32(0), Fcc("msdh"), Fcc("msix"));
		var sidx = Full("sidx", 0, 0, U32(1), U32(90000), U32(0), U32(0), U16(0), U16(2),
			U32(5000), U32(180000), U32(0x90000000), U32(6000), U32(180000), U32(0x90000000));
		var trun = Full("trun", 1, 0x000f05, U32(3), U32(200), U32(0x02000000), // data offset, first sample flags, size, flags, cto
			U32(3600), U32(3000), U32(0x02000000), U32(7200), U32(3600), U32(1200), U32(0x01010000), U32(unchecked((uint)-3600)), U32(3600), U32(800), U32(0x01010000), U32(0));
		var senc = Full("senc", 0, 2, U32(3), Hex("0102030405060708"), U16(1), U16(100), U32(2900), Hex("1112131415161718"), U16(1), U16(50), U32(1150), Hex("2122232425262728"), U16(1), U16(40), U32(760));
		var traf = Box("traf", Full("tfhd", 0, 0x020000, U32(1)), Full("tfdt", 1, 0, U64(900000)), trun,
			Full("saiz", 0, 0, U8(16), U32(3)), Full("saio", 0, 0, U32(1), U32(123)), senc,
			Full("sbgp", 0, 0, Fcc("seig"), U32(1), U32(3), U32(0x10001)),
			Full("sgpd", 1, 0, Fcc("seig"), U32(20), U32(1), U8(0), U8(0), U8(1), U8(8), kid));
		var moof = Box("moof", Full("mfhd", 0, 0, U32(1)), traf);
		var mdat = Box("mdat", Zeros(5000));
		var emsg = Full("emsg", 0, 0, Str("urn:scte:scte35:2013:bin"), Str("1"), U32(90000), U32(45000), U32(0xffffffff), U32(7), Hex("fc302000"));
		var prft = Full("prft", 1, 0, U32(1), U64(0xE9D3F2A000000000UL), U64(900000));
		var tfra = Full("tfra", 1, 0, U32(1), U32(0), U32(1), U64(900000), U64(1000), U8(1), U8(1), U8(1));
		var mfro = Full("mfro", 0, 0, U32(8 + tfra.Length + 16)); // size of the enclosing mfra
		var mfra = Box("mfra", tfra, mfro);
		return Cat(Ftyp("iso6", "iso6", "cmfc", "dash"), moov, styp, sidx, prft, emsg, moof, mdat, mfra);
	}

	// 64-bit 'mdat' (size 1 + largesize) with 'moov' behind it
	static byte[] Largesize()
	{
		var payload = Zeros(100);
		var mdat = Cat(U32(1), Fcc("mdat"), U64((ulong)(payload.Length + 16)), payload);
		var moov = Box("moov", Mvhd(2), Box("trak", Tkhd(1, 640, 480)));
		return Cat(Ftyp("mp42", "mp42", "isom"), mdat, moov);
	}

	// invalid atom sizes: nested (3) and on top level (5)
	static byte[] BadSize()
	{
		var trak = Box("trak", U32(3), Fcc("tkhd"), Zeros(20));
		var moov = Box("moov", Mvhd(2), trak, Box("udta", Box("\u00A9cmt", U16(5), U16(0), Encoding.ASCII.GetBytes("hello"))));
		return Cat(Ftyp("isom", "isom"), moov, U32(5), Fcc("free"), Zeros(12));
	}

	// QuickTime: 'mdta' metadata with keys, sound description version 1 with 'wave'
	static byte[] QuickTime()
	{
		var hdlrMhlr = Full("hdlr", 0, 0, Fcc("mhlr"), Fcc("soun"), U32(0), U32(0), U32(0), U8(12), Encoding.ASCII.GetBytes("SoundHandler"));
		var hdlrDhlr = Full("hdlr", 0, 0, Fcc("dhlr"), Fcc("alis"), U32(0), U32(0), U32(0), U8(0));
		var wave = Box("wave", Box("frma", Fcc("mp4a")), Box("mp4a", U32(0)), Esds(0x40, Hex("2b118800")), U32(8), U32(0)); // HE-AAC (SBR), terminator
		var entry = Box("mp4a", Zeros(6), U16(1), U16(1), U16(0), U32(0), U16(2), U16(16), U16(0xfffe), U16(0), U32(24000L << 16),
			U32(1024), U32(0), U32(0), U32(2), wave);
		var audio = Box("trak", Tkhd(1, 0, 0), Box("mdia", Mdhd(24000), hdlrMhlr, Box("minf", Smhd(), hdlrDhlr, Dinf(), Box("stbl",
			Stsd(entry), Full("stts", 0, 0, U32(1), U32(10), U32(1024)), Full("stsc", 0, 0, U32(1), U32(1), U32(10), U32(1)), Full("stsz", 0, 0, U32(100), U32(10)), Full("stco", 0, 0, U32(1), U32(36))))));
		var keys = Full("keys", 0, 0, U32(2), Box("mdta", Encoding.ASCII.GetBytes("com.apple.quicktime.make")), Box("mdta", Encoding.ASCII.GetBytes("com.apple.quicktime.model")));
		var ilst = Box("ilst", Cat(U32(8 + 8 + 8 + 5), U32(1), Box("data", U32(1), U32(0), Encoding.ASCII.GetBytes("Apple"))),
			Cat(U32(8 + 8 + 8 + 9), U32(2), Box("data", U32(1), U32(0), Encoding.ASCII.GetBytes("iPhone 15"))));
		var meta = Box("meta", Full("hdlr", 0, 0, U32(0), Fcc("mdta"), Zeros(12), U8(0)), keys, ilst); // QuickTime: no version/flags
		return Cat(Ftyp("qt  ", "qt  "), Box("wide"), Box("mdat", Zeros(1000)), Box("moov", Mvhd(2), audio, meta));
	}

	public static void Generate(string dir)
	{
		Directory.CreateDirectory(dir);
		File.WriteAllBytes(Path.Combine(dir, "classic.mp4"), Classic());
		File.WriteAllBytes(Path.Combine(dir, "fragmented.mp4"), Fragmented());
		File.WriteAllBytes(Path.Combine(dir, "largesize.mp4"), Largesize());
		File.WriteAllBytes(Path.Combine(dir, "badsize.mp4"), BadSize());
		File.WriteAllBytes(Path.Combine(dir, "quicktime.mov"), QuickTime());
		// wildcard test tree: *.mp4 must find a.mp4, B.MP4 and sub\d.mp4, but not c.txt or e.mov
		var w = Path.Combine(dir, "wildcard");
		Directory.CreateDirectory(Path.Combine(w, "sub"));
		foreach (var f in new[] { "a.mp4", "B.MP4", "c.txt", "e.mov", "sub\\d.mp4", "sub\\x.mp4.bak" })
			File.WriteAllBytes(Path.Combine(w, f), Largesize());
	}
}
'@

Add-Type -TypeDefinition $source -Language CSharp
$dir = [IO.Path]::GetFullPath($OutDir)
[Mp4Gen]::Generate($dir)
Get-ChildItem $dir -Recurse -File | Select-Object @{n='File';e={$_.FullName.Substring($dir.Length + 1)}}, Length
