# Generates small synthetic RIFF/RF64/AIFF and MP3 (ID3v2/ID3v1/APEv2/Lyrics3v2) files for testing
# the RIFF and ID3 parsers of AVIMaster. Audio data is silence/dummy content.
#
#   powershell -ExecutionPolicy Bypass -File tests\make-riff-id3-testfiles.ps1 [-OutDir build\testfiles\riffid3]

param([string]$OutDir = (Join-Path $PSScriptRoot '..\build\testfiles\riffid3'))

$source = @'
using System;
using System.Collections.Generic;
using System.IO;
using System.Text;

public static class RiffId3Gen
{
	// ---- helpers ----
	static byte[] Cat(params byte[][] parts) { var l = new List<byte>(); foreach (var p in parts) l.AddRange(p); return l.ToArray(); }
	static byte[] U8(int v) { return new byte[] { (byte)v }; }
	static byte[] L16(int v) { return new byte[] { (byte)v, (byte)(v >> 8) }; }
	static byte[] L32(long v) { return new byte[] { (byte)v, (byte)(v >> 8), (byte)(v >> 16), (byte)(v >> 24) }; }
	static byte[] L64(ulong v) { return Cat(L32((long)(v & 0xffffffff)), L32((long)(v >> 32))); }
	static byte[] B16(int v) { return new byte[] { (byte)(v >> 8), (byte)v }; }
	static byte[] B24(int v) { return new byte[] { (byte)(v >> 16), (byte)(v >> 8), (byte)v }; }
	static byte[] B32(long v) { return new byte[] { (byte)(v >> 24), (byte)(v >> 16), (byte)(v >> 8), (byte)v }; }
	static byte[] SS(long v) { return new byte[] { (byte)((v >> 21) & 0x7f), (byte)((v >> 14) & 0x7f), (byte)((v >> 7) & 0x7f), (byte)(v & 0x7f) }; } // ID3 syncsafe
	static byte[] LF(float f) { var b = BitConverter.GetBytes(f); return b; }
	static byte[] BF(float f) { var b = BitConverter.GetBytes(f); Array.Reverse(b); return b; }
	static byte[] A(string s) { return Encoding.GetEncoding(28591).GetBytes(s); } // Latin-1, no terminator
	static byte[] Z(string s) { return Cat(A(s), new byte[] { 0 }); } // Latin-1, NUL terminated
	static byte[] U8Z(string s) { return Cat(Encoding.UTF8.GetBytes(s), new byte[] { 0 }); }
	static byte[] Fix(string s, int n) { var b = new byte[n]; var a = A(s); Array.Copy(a, b, Math.Min(n, a.Length)); return b; }
	static byte[] Zeros(int n) { return new byte[n]; }
	static byte[] Fill(int n, byte v) { var b = new byte[n]; for (int i = 0; i < n; i++) b[i] = v; return b; }
	static byte[] Ramp(int n) { var b = new byte[n]; for (int i = 0; i < n; i++) b[i] = (byte)i; return b; }

	// RIFF chunk (little endian size, padded to even size)
	static byte[] Ck(string fcc, params byte[][] parts) { var p = Cat(parts); return Cat(A(fcc), L32(p.Length), p, (p.Length & 1) != 0 ? Zeros(1) : new byte[0]); }
	static byte[] CkSize(string fcc, long size, params byte[][] parts) { var p = Cat(parts); return Cat(A(fcc), L32(size), p, (p.Length & 1) != 0 ? Zeros(1) : new byte[0]); }
	// AIFF chunk (big endian size)
	static byte[] Bk(string fcc, params byte[][] parts) { var p = Cat(parts); return Cat(A(fcc), B32(p.Length), p, (p.Length & 1) != 0 ? Zeros(1) : new byte[0]); }
	static byte[] Riff(params byte[][] chunks) { var p = Cat(chunks); return Cat(A("RIFF"), L32(p.Length + 4), A("WAVE"), p); }

	static byte[] FmtPcm() { return Ck("fmt ", L16(1), L16(2), L32(48000), L32(192000), L16(4), L16(16)); }
	static byte[] FmtExt(int mask) { return Ck("fmt ", L16(0xFFFE), L16(2), L32(48000), L32(192000), L16(4), L16(16), L16(22), L16(16), L32(mask), new byte[] { 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x10, 0x00, 0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71 }); }

	// ---- ID3v2 ----
	static byte[] F23(string id, params byte[][] parts) { var p = Cat(parts); return Cat(A(id), B32(p.Length), B16(0), p); }
	static byte[] F23Flags(string id, int flags, params byte[][] parts) { var p = Cat(parts); return Cat(A(id), B32(p.Length), B16(flags), p); }
	static byte[] F24(string id, params byte[][] parts) { var p = Cat(parts); return Cat(A(id), SS(p.Length), B16(0), p); }
	static byte[] F24Flags(string id, int flags, params byte[][] parts) { var p = Cat(parts); return Cat(A(id), SS(p.Length), B16(flags), p); }
	static byte[] F22(string id, params byte[][] parts) { var p = Cat(parts); return Cat(A(id), B24(p.Length), p); }
	static byte[] Tag(int ver, int flags, byte[] body) { return Cat(A("ID3"), U8(ver), U8(0), U8(flags), SS(body.Length), body); }
	static byte[] Unsync(byte[] b)
	{
		var l = new List<byte>();
		for (int i = 0; i < b.Length; i++) {
			l.Add(b[i]);
			if (b[i] == 0xFF && (i + 1 == b.Length || b[i + 1] >= 0xE0 || b[i + 1] == 0x00))
				l.Add(0x00);
		}
		return l.ToArray();
	}
	static byte[] Txt(string s) { return Cat(U8(0), A(s)); }
	static byte[] Utf16(string s) { return Cat(new byte[] { 0xFF, 0xFE }, Encoding.Unicode.GetBytes(s)); }
	static readonly byte[] Jpeg = { 0xFF, 0xD8, 0xFF, 0xE0, 0x00, 0x10, 0x4A, 0x46, 0x49, 0x46, 0x00, 0x01, 0x01, 0x00, 0x00, 0x01, 0x00, 0x01, 0x00, 0x00, 0xFF, 0xD9 };
	static readonly byte[] Png = { 0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A, 0x00, 0x00, 0x00, 0x0D, 0x49, 0x48, 0x44, 0x52, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x08, 0x06, 0x00, 0x00, 0x00 };

	// MPEG-1 Layer III, 128 kbit/s, 44.1 kHz, no padding: 417 bytes per frame
	static byte[] Mp3Frames(int n) { var l = new List<byte>(); for (int i = 0; i < n; i++) { l.AddRange(new byte[] { 0xFF, 0xFB, 0x90, 0x00 }); l.AddRange(Zeros(413)); } return l.ToArray(); }

	// ---- trailing tags ----
	static byte[] ApeItem(string key, string value) { var v = Encoding.UTF8.GetBytes(value); return Cat(L32(v.Length), L32(0), Z(key), v); }
	static byte[] Ape(params byte[][] items)
	{
		var p = Cat(items);
		var hdr = Cat(A("APETAGEX"), L32(2000), L32(p.Length + 32), L32(items.Length), L32(0xA0000000), Zeros(8));
		var ftr = Cat(A("APETAGEX"), L32(2000), L32(p.Length + 32), L32(items.Length), L32(0x80000000), Zeros(8));
		return Cat(hdr, p, ftr);
	}
	static byte[] Lyr3Field(string id, string value) { var v = A(value); return Cat(A(id), A(v.Length.ToString("D5")), v); }
	static byte[] Lyrics3(params byte[][] fields) { var p = Cat(A("LYRICSBEGIN"), Cat(fields)); return Cat(p, A(p.Length.ToString("D6")), A("LYRICS200")); }
	static byte[] Id3v1(string title, string artist, string album, string year, string comment, int track, int genre)
	{
		return Cat(A("TAG"), Fix(title, 30), Fix(artist, 30), Fix(album, 30), Fix(year, 4), Fix(comment, 28), U8(0), U8(track), U8(genre));
	}
	static byte[] Id3v1Ext(string title, string artist, string album, int speed, string genre) { return Cat(A("TAG+"), Fix(title, 60), Fix(artist, 60), Fix(album, 60), U8(speed), Fix(genre, 30), Fix("00:05", 6), Fix("03:25", 6)); }
	static byte[] Trailer() { return Trailer(new byte[0]); }
	static byte[] Trailer(byte[] beforeV1) // Enhanced TAG+ must directly precede the ID3v1 tag
	{
		return Cat(Ape(ApeItem("Title", "APE Title"), ApeItem("Artist", "APE Artist"), ApeItem("Comment", "Line 1\nLine 2")),
			Lyrics3(Lyr3Field("IND", "10"), Lyr3Field("ETT", "Lyrics Title"), Lyr3Field("EAR", "Lyrics Artist"), Lyr3Field("LYR", "[00:01]Hello\r\n[00:02]World")), beforeV1,
			Id3v1("Title v1.1 with 30 characters", "Artist v1", "Album v1", "2026", "Comment v1", 7, 17));
	}

	static void W(string dir, string name, byte[] b) { File.WriteAllBytes(Path.Combine(dir, name), b); }

	public static void Generate(string dir)
	{
		Directory.CreateDirectory(dir);
		var pcm = Zeros(400);

		// ---- RF64 / BW64 ----
		{
			var fmt = FmtPcm();
			var data = CkSize("data", 0xFFFFFFFF, pcm);
			long riff = 4 + 8 + 28 + fmt.Length + data.Length;
			var ds64 = Ck("ds64", L64((ulong)riff), L64((ulong)pcm.Length), L64(100), L32(0));
			W(dir, "rf64_ds64.wav", Cat(A("RF64"), L32(0xFFFFFFFF), A("WAVE"), ds64, fmt, data));

			var axmlBody = U8Z("<ebuCoreMain><coreMetadata><format formatID=\"FF_00000001\"/></coreMetadata></ebuCoreMain>");
			var axml = CkSize("axml", 0xFFFFFFFF, axmlBody);
			riff = 4 + 8 + 40 + fmt.Length + axml.Length + data.Length;
			ds64 = Ck("ds64", L64((ulong)riff), L64((ulong)pcm.Length), L64(100), L32(1), A("axml"), L64((ulong)axmlBody.Length));
			W(dir, "bw64_ds64_table.wav", Cat(A("BW64"), L32(0xFFFFFFFF), A("WAVE"), ds64, fmt, axml, data));
		}

		// ---- WAV with metadata chunks ----
		{
			var id3 = Tag(3, 0, Cat(F23("TIT2", Txt("WAV ID3 Title")), F23("TPE1", Txt("WAV ID3 Artist")), Zeros(10)));
			var ixml = Encoding.UTF8.GetBytes("<?xml version=\"1.0\" encoding=\"UTF-8\"?>\r\n<BWFXML>\r\n  <IXML_VERSION>2.10</IXML_VERSION>\r\n  <PROJECT>Gr?n ? Test</PROJECT>\r\n  <SCENE>1A</SCENE>\r\n</BWFXML>\r\n");
			var axml = Encoding.UTF8.GetBytes("<?xml version=\"1.0\"?><ebuCoreMain><coreMetadata><title>aXML</title></coreMetadata></ebuCoreMain>");
			var acid = Ck("acid", L32(0x06), L16(60), L16(0x8000), LF(0), L32(8), L16(4), L16(4), LF(120.0f));
			var levl = Ck("levl", L32(1), L32(2), L32(2), L32(256), L32(2), L32(2), L32(0xFFFFFFFF), L32(128), Fix("2026:12:08:13:00:00:00", 28), Zeros(60), Ramp(16));
			var peak = Ck("PEAK", L32(1), L32(1765195200), LF(0.5f), L32(10), LF(1.0f), L32(20));
			var chna = Ck("chna", L16(2), L16(2),
				L16(1), A("ATU_00000001"), A("AT_00031001_01"), A("AP_00031001"), Zeros(1),
				L16(2), A("ATU_00000002"), A("AT_00031002_01"), A("AP_00031002"), Zeros(1),
				Zeros(40));
			var umid = Cat(new byte[] { 0x06, 0x0A, 0x2B, 0x34, 0x01, 0x01, 0x01, 0x05, 0x01, 0x01, 0x0D, 0x20, 0x13, 0x00, 0x00, 0x00 }, Ramp(16), Zeros(32));
			var bext = Ck("bext", Fix("bext v2 description", 256), Fix("AVIMaster", 32), Fix("REF-0001", 32), A("2026-12-08"), A("13:00:00"),
				L32(0x12345678), L32(0), L16(2), umid, L16(-2300), L16(700), L16(-100), L16(0x7FFF), L16(-2000), Zeros(180),
				A("A=PCM,F=48000,W=16,M=stereo,T=original\r\nA=PCM,F=48000,W=16,M=stereo,T=AVIMaster test\r\n"));
			W(dir, "wav_meta.wav", Riff(CkSize("JUNK", 28, Zeros(28)), FmtPcm(), bext, Ck("iXML", ixml), Ck("axml", axml), acid, levl, peak, chna,
				Ck("strc", L32(1), L32(2)), Ck("DGDA", Ramp(10)), Ck("minf", Ramp(4)), Ck("elm1", Ramp(4)), Ck("regn", Ramp(4)), Ck("umid", Ramp(24)), Ck("Fake", Zeros(6)),
				Ck("id3 ", id3), Ck("data", pcm)));
			W(dir, "wav_extensible.wav", Riff(FmtExt(0x3), Ck("data", pcm)));
		}

		// ---- AIFF with ID3 and PEAK (big endian) ----
		{
			var comm = Bk("COMM", B16(2), B32(100), B16(16), new byte[] { 0x40, 0x0E, 0xAC, 0x44, 0, 0, 0, 0, 0, 0 });
			var peak = Bk("PEAK", B32(1), B32(1765195200), BF(0.25f), B32(5), BF(0.75f), B32(6));
			var id3 = Bk("ID3 ", Tag(4, 0, Cat(F24("TIT2", Txt("AIFF ID3 Title")), F24("TCON", Txt("Jazz")))));
			var ssnd = Bk("SSND", B32(0), B32(0), pcm);
			var body = Cat(A("AIFF"), comm, peak, id3, ssnd);
			W(dir, "aiff_id3_peak.aif", Cat(A("FORM"), B32(body.Length), body));
		}

		// ---- MP3: ID3v2.2 ----
		{
			var body = Cat(F22("TT2", Txt("Title v2.2")), F22("TP1", Txt("Artist v2.2")), F22("COM", U8(0), A("eng"), Z("short"), A("Comment v2.2")),
				F22("PIC", U8(0), A("PNG"), U8(3), Z("Cover"), Png), F22("TCO", Txt("(17)Rock")), Zeros(16));
			W(dir, "mp3_id3v22.mp3", Cat(Tag(2, 0, body), Mp3Frames(4), Trailer()));
		}

		// ---- MP3: ID3v2.3 with unsynchronisation ----
		{
			var body = Cat(F23("TIT2", Txt("Title v2.3")), F23("TCON", Txt("(17)")), F23("COMM", U8(1), A("deu"), Utf16("Beschreibung"), new byte[] { 0, 0 }, Utf16("Kommentar ???")),
				F23("TXXX", U8(0), Z("CATALOG"), A("CAT-123")), F23("APIC", U8(0), Z("image/jpeg"), U8(3), Z("Front"), Jpeg),
				F23("PRIV", Z("www.example.com"), Ramp(8)), F23("POPM", Z("user@example.com"), U8(196), B32(42)), F23("WOAR", A("https://example.com/artist")),
				F23("UFID", Z("http://musicbrainz.org"), A("12345678-abcd")), F23("PCNT", B32(17)), F23("USLT", U8(0), A("eng"), Z(""), A("Line 1\nLine 2")),
				F23("WXXX", U8(0), Z("Shop"), A("https://example.com/shop")), F23("GEOB", U8(0), Z("text/plain"), Z("a.txt"), Z("Object"), A("hello")), Zeros(10));
			var u = Unsync(body);
			W(dir, "mp3_id3v23_unsync.mp3", Cat(Tag(3, 0x80, u), Mp3Frames(4), Trailer(Id3v1Ext("Enhanced Title", "Enhanced Artist", "Enhanced Album", 2, "Rock"))));
		}

		// ---- MP3: ID3v2.4 with multi-value text, data length indicator, chapters ----
		{
			var tit2 = Cat(U8(3), Encoding.UTF8.GetBytes("Title v2.4 ?"));
			var body = Cat(F24("TPE1", U8(3), U8Z("Artist A"), Encoding.UTF8.GetBytes("Artist B")),
				F24Flags("TIT2", 0x0001, SS(tit2.Length), tit2),
				F24("TCON", U8(0), Z("17"), Z("RX"), A("Synthwave")),
				F24("CTOC", Z("toc"), U8(0x03), U8(2), Z("ch1"), Z("ch2"), F24("TIT2", Txt("Table of Contents"))),
				F24("CHAP", Z("ch1"), B32(0), B32(1000), B32(0xFFFFFFFF), B32(0xFFFFFFFF), F24("TIT2", Txt("Chapter 1"))),
				F24("CHAP", Z("ch2"), B32(1000), B32(2000), B32(0xFFFFFFFF), B32(0xFFFFFFFF), F24("TIT2", Txt("Chapter 2"))),
				F24Flags("TALB", 0x4000, Txt("Grouped? no: tag alter preservation")), Zeros(20));
			W(dir, "mp3_id3v24_chap.mp3", Cat(Tag(4, 0, body), Mp3Frames(4), Trailer()));
		}

		// ---- hostile files ----
		var h = Path.Combine(dir, "hostile");
		Directory.CreateDirectory(h);
		{
			var fmt = FmtPcm();
			W(h, "rf64_no_ds64.wav", Cat(A("RF64"), L32(0xFFFFFFFF), A("WAVE"), fmt, CkSize("data", 0xFFFFFFFF, pcm)));
			W(h, "rf64_table_overflow.wav", Cat(A("RF64"), L32(0xFFFFFFFF), A("WAVE"), Ck("ds64", L64(0xFFFFFFFFFFFFUL), L64(0x4000000000000000UL), L64(0xFFFFFFFFFFFFFFFFUL), L32(0x7FFFFFFF)), fmt, CkSize("data", 0xFFFFFFFF, pcm)));
			W(h, "rf64_huge_chunk.wav", Cat(A("RF64"), L32(0xFFFFFFFF), A("WAVE"), Ck("ds64", L64(1000), L64(400), L64(100), L32(1), A("LIST"), L64(0x100000000000UL)), fmt, CkSize("LIST", 0xFFFFFFFF, A("INFO")), CkSize("data", 0xFFFFFFFF, pcm)));
			W(h, "rf64_ds64_short.wav", Cat(A("RF64"), L32(0xFFFFFFFF), A("WAVE"), Ck("ds64", Zeros(10))));
			W(h, "wav_short_chunks.wav", Riff(fmt, Ck("bext", Zeros(100)), Ck("acid", Zeros(10)), Ck("levl", Zeros(20)), Ck("PEAK", Zeros(13)), Ck("chna", L16(5), L16(1000), Zeros(40)), Ck("chna", Zeros(2)), Ck("ds64", Zeros(28)), Ck("data", pcm)));
			W(h, "wav_levl_badcount.wav", Riff(fmt, Ck("levl", L32(1), L32(2), L32(2), L32(256), L32(0xFFFFFFFF), L32(0xFFFFFFFF), L32(5), L32(0), Zeros(88), Ramp(8)), Ck("data", pcm)));
			W(h, "wav_ixml_bad_utf8.wav", Riff(fmt, Ck("iXML", new byte[] { 0x3C, 0x61, 0x3E, 0xC3, 0x28, 0xFF, 0xFE, 0xE2, 0x82, 0x3C, 0x2F, 0x61, 0x3E }), Ck("axml", Zeros(5)), Ck("data", pcm)));
			W(h, "wav_id3_chunk_trunc.wav", Riff(fmt, Ck("id3 ", Cat(A("ID3"), U8(3), U8(0), U8(0), SS(1000000), F23("TIT2", Txt("x")))), Ck("id3 ", A("NOTID3")), Ck("data", pcm)));
			W(h, "wav_chunk_size_ffffffff.wav", Cat(A("RIFF"), L32(1000), A("WAVE"), fmt, CkSize("iXML", 0xFFFFFFFF, A("<a/>"))));
			var aiffBody = Cat(A("AIFF"), Bk("COMM", B16(2), B32(100), B16(16), new byte[] { 0x40, 0x0E, 0xAC, 0x44, 0, 0, 0, 0, 0, 0 }), Bk("PEAK", B32(1), B32(0), BF(-1.0f)), Bk("ID3 ", Zeros(3)));
			W(h, "aiff_bad_peak_id3.aif", Cat(A("FORM"), B32(aiffBody.Length), aiffBody));

			W(h, "id3_huge_size.mp3", Cat(Tag(3, 0, F23("TIT2", Txt("x"))).Take(6), SS(0x0FFFFFFF), F23("TIT2", Txt("x")), Mp3Frames(2)));
			W(h, "id3_frame_overflow.mp3", Cat(Tag(3, 0, Cat(A("TIT2"), B32(0x7FFFFFFF), B16(0), Txt("x"), Zeros(10))), Mp3Frames(2)));
			var nest = F24("TIT2", Txt("deep"));
			for (int i = 0; i < 12; i++) nest = F24("CHAP", Z("c" + i), B32(0), B32(1), B32(0), B32(0), nest);
			W(h, "id3_chap_recursion.mp3", Cat(Tag(4, 0, Cat(nest, F24("CTOC", Z("t"), U8(3), U8(200), Z("a")), F24("CHAP", Z("x")))), Mp3Frames(2)));
			W(h, "id3_bad_encodings.mp3", Cat(Tag(3, 0, Cat(F23("TIT2", U8(9), A("bad encoding")), F23("TPE1", U8(1), new byte[] { 0xFF, 0xFE, 0x41, 0x00, 0x42 }), F23("TALB", U8(2), new byte[] { 0x00, 0x41 }),
				F23("APIC", U8(1), Z("image/png")), F23("COMM", U8(0), A("en")), F23("POPM", A("no terminator")), F23("TXXX", U8(3)), F23("GEOB", U8(0)), F23("PCNT", Zeros(2)), F23("WXXX", U8(1), new byte[] { 0xFF }), F23("TCON", Txt("(999)(abc")), F23("ABCD", Ramp(4)))), Mp3Frames(2)));
			W(h, "id3_v22_compressed.mp3", Cat(Tag(2, 0x40, Cat(F22("TT2", Txt("x")), Zeros(4))), Mp3Frames(2)));
			W(h, "id3_v24_flags.mp3", Cat(Tag(4, 0x50, Cat(SS(6), U8(1), U8(0), F24Flags("TIT2", 0x000C, SS(100), Ramp(10)), F24Flags("TPE1", 0x0003, Txt("unsync+dli without dli")), F24Flags("TALB", 0x0040, U8(7), Txt("grouped")))), Mp3Frames(2)));
			W(h, "id3_unsync_trailing_ff.mp3", Cat(Tag(3, 0x80, Cat(F23("TIT2", Txt("x")), new byte[] { 0xFF })), Mp3Frames(2)));
			W(h, "ape_huge.mp3", Cat(Tag(3, 0, F23("TIT2", Txt("x"))), Mp3Frames(2), A("APETAGEX"), L32(2000), L32(0x7FFFFFFF), L32(0xFFFFFFFF), L32(0x80000000), Zeros(8), Id3v1("t", "a", "b", "2026", "c", 1, 200)));
			W(h, "ape_bad_items.mp3", Cat(Tag(3, 0, F23("TIT2", Txt("x"))), Mp3Frames(2), Ape(Cat(L32(0x7FFFFFFF), L32(0), Z("Big"), A("v")), ApeItem("NoTerm", "v")), Id3v1("t", "a", "b", "2026", "c", 0, 255)));
			W(h, "lyrics3_bad_size.mp3", Cat(Tag(3, 0, F23("TIT2", Txt("x"))), Mp3Frames(2), A("LYRICSBEGINLYR00099short"), A("999999"), A("LYRICS200"), Id3v1("t", "a", "b", "2026", "c", 1, 2)));
			W(h, "id3v1_only_tiny.mp3", Cat(Mp3Frames(1), Id3v1("t", "a", "b", "2026", "c", 1, 2)));
			W(h, "tag_only.mp3", Id3v1("only", "tag", "", "", "", 0, 0));
		}
	}

	static byte[] Take(this byte[] b, int n) { var r = new byte[n]; Array.Copy(b, r, n); return r; }
}
'@

Add-Type -TypeDefinition $source -Language CSharp
$full = [IO.Path]::GetFullPath($OutDir)
[RiffId3Gen]::Generate($full)
Get-ChildItem $full -Recurse -File | Select-Object @{n='File';e={$_.FullName.Substring($full.Length + 1)}}, Length | Format-Table -AutoSize
