# Generates small synthetic ASF (WMA/WMV) files for testing the ASF parser of AVIMaster.
# The files only have a valid object structure, the media data is dummy content.
#
#   powershell -ExecutionPolicy Bypass -File tests\make-asf-testfiles.ps1 [-OutDir build\testfiles\asf]

param([string]$OutDir = (Join-Path $PSScriptRoot '..\build\testfiles\asf'))

$source = @'
using System;
using System.Collections.Generic;
using System.IO;
using System.Text;

public static class AsfGen
{
	// ---- helpers (ASF is little endian, GUIDs in Microsoft byte order) ----
	static byte[] Cat(params byte[][] parts) { var l = new List<byte>(); foreach (var p in parts) l.AddRange(p); return l.ToArray(); }
	static byte[] U8(int v) { return new byte[] { (byte)v }; }
	static byte[] U16(int v) { return BitConverter.GetBytes((ushort)v); }
	static byte[] U32(long v) { return BitConverter.GetBytes((uint)v); }
	static byte[] U64(long v) { return BitConverter.GetBytes(v); }
	static byte[] G(string s) { return new Guid(s).ToByteArray(); }
	static byte[] W(string s) { return Encoding.Unicode.GetBytes(s); }
	static byte[] WZ(string s) { return Encoding.Unicode.GetBytes(s + "\0"); }
	static byte[] Zeros(int n) { return new byte[n]; }
	static byte[] Obj(string guid, params byte[][] parts) { var p = Cat(parts); return Cat(G(guid), U64(p.Length + 24), p); }

	// MSB first bit writer
	class BW
	{
		List<bool> bits = new List<bool>();
		public BW Put(long v, int n) { for (int i = n - 1; i >= 0; --i) bits.Add(((v >> i) & 1) != 0); return this; }
		public byte[] Bytes() { var b = new byte[(bits.Count + 7) / 8]; for (int i = 0; i < bits.Count; ++i) if (bits[i]) b[i / 8] |= (byte)(0x80 >> (i % 8)); return b; }
	}

	const string HEADER = "75B22630-668E-11CF-A6D9-00AA0062CE6C";
	const string FILEPROPS = "8CABDCA1-A947-11CF-8EE4-00C00C205365";
	const string STREAMPROPS = "B7DC0791-A9B7-11CF-8EE6-00C00C205365";
	const string HEADEREXT = "5FBF03B5-A92E-11CF-8EE3-00C00C205365";
	const string HEADEREXT_RESERVED = "ABD3D211-A9BA-11CF-8EE6-00C00C205365";
	const string CODECLIST = "86D15240-311D-11D0-A3A4-00A0C90348F6";
	const string CODECLIST_RESERVED = "86D15241-311D-11D0-A3A4-00A0C90348F6";
	const string EXTCONTENTDESC = "D2D0A440-E307-11D2-97F0-00A0C95EA850";
	const string EXTSTREAMPROPS = "14E6A5CB-C672-4332-8399-A96952065B5A";
	const string METADATALIB = "44231C94-9498-49D1-A141-1D134E457054";
	const string ACE = "43058533-6981-49E6-9B74-AD12CB86D58C";
	const string DATA = "75B22636-668E-11CF-A6D9-00AA0062CE6C";
	const string AUDIO = "F8699E40-5B4D-11CF-A8FD-00805F5C442B";
	const string VIDEO = "BC19EFC0-5B4D-11CF-A8FD-00805F5C442B";
	const string EC_SPREAD = "BFC3CD50-618F-11CF-8BB2-00AA00B4E220";
	const string EC_NONE = "20FB5700-5B55-11CF-A8FD-00805F5C442B";
	const string PLAYREADY = "9A04F079-9840-4286-AB92-E65BE0885F95";
	const string PLAYREADY_SYSTEM = "F4637010-03C3-42CD-B932-B48ADF3A6A54";
	const string PE_TIMECODE = "399595EC-8667-4E2D-8FDB-98814CE76C1E";
	const string PE_FILENAME = "E165EC0E-19ED-45D7-B4A7-25CBD1E28E9B";
	const string PE_CONTENTTYPE = "D590DC20-07BC-436C-9CF7-F3BBFBF1A4DC";
	const string PE_PAR = "1B1EE554-F9EA-4BC8-821A-376B74E4C4B8";
	const string PE_DURATION = "C6BD9450-867F-4907-83A3-C77921B733AD";
	const string PE_TEST_UNKNOWN = "11111111-2222-3333-4444-555555555555"; // test-only GUID
	const string FILEID = "01234567-89AB-CDEF-0123-456789ABCDEF";
	const int PACKETSIZE = 256;
	const int PACKETCOUNT = 30; // > 24, the parser derives the packet size from the Data Object size

	static byte[] FileProps(int packets) { return Obj(FILEPROPS, G(FILEID), U64(0), U64(0x01D0000000000000), U64(packets), U64(100000000), U64(90000000), U64(3000), U32(2), U32(PACKETSIZE), U32(PACKETSIZE), U32(128000)); }
	static byte[] StreamProps(string type, string ec, int stream, byte[] tsd, byte[] ecd)
	{
		return Obj(STREAMPROPS, G(type), G(ec), U64(0), U32(tsd.Length), U32(ecd.Length), U16(stream), U32(0), tsd, ecd);
	}
	static byte[] WmaTsd(int blockAlign) // WAVEFORMATEX 0x161 + WMAUDIO2 extra data
	{
		return Cat(U16(0x161), U16(2), U32(44100), U32(16000), U16(blockAlign), U16(16), U16(10), U32(2048), U16(0x000f), U32(8192));
	}
	static byte[] SpreadEcd(int blockAlign) { return Cat(U8(1), U16(blockAlign), U16(blockAlign), U16(1), U8(0)); }
	static byte[] Bih(string fcc, int w, int h, byte[] priv)
	{
		return Cat(U32(40 + priv.Length), U32(w), U32(h), U16(1), U16(24), Encoding.ASCII.GetBytes(fcc), U32(0), U32(0), U32(0), U32(0), U32(0), priv);
	}
	static byte[] VideoTsd(string fcc, int w, int h, byte[] priv) { var bih = Bih(fcc, w, h, priv); return Cat(U32(w), U32(h), U8(2), U16(bih.Length), bih); }
	static byte[] StructC() // WMV3 Main Profile STRUCT_C
	{
		return new BW().Put(1, 2).Put(0, 1).Put(0, 1).Put(7, 3).Put(31, 5).Put(1, 1).Put(0, 1).Put(0, 1).Put(1, 1).Put(0, 1).Put(0, 1)
			.Put(1, 2).Put(1, 1).Put(0, 1).Put(1, 1).Put(0, 1).Put(0, 1).Put(1, 3).Put(0, 2).Put(0, 1).Put(1, 1).Bytes();
	}
	static byte[] Wvc1Private() // optional prefix byte, sequence header (1920x1080, display ext, 25 fps), entry point header
	{
		var seq = new BW().Put(3, 2).Put(3, 3).Put(1, 2).Put(7, 3).Put(31, 5).Put(0, 1).Put(959, 12).Put(539, 12)
			.Put(0, 1).Put(1, 1).Put(1, 1).Put(0, 1).Put(1, 1).Put(0, 1).Put(1, 1)
			.Put(1919, 14).Put(1079, 14).Put(1, 1).Put(1, 4).Put(1, 1).Put(0, 1).Put(2, 8).Put(1, 4).Put(0, 1)
			.Put(1, 1).Put(1, 5).Put(5, 4).Put(4, 4).Put(20000, 16).Put(30000, 16).Put(1, 1).Bytes();
		return Cat(U8(0x24), new byte[] { 0, 0, 1, 0x0f }, seq, new byte[] { 0, 0, 1, 0x0e, 0x5a, 0xc0, 0x11, 0x80 });
	}
	static byte[] PayloadExt(string guid, int size) { return Cat(G(guid), U16(size), U32(0)); }
	static byte[] ExtStreamProps(int stream, params byte[][] extensions)
	{
		return Obj(EXTSTREAMPROPS, U64(0), U64(0), U32(128000), U32(3000), U32(3000), U32(128000), U32(3000), U32(3000), U32(0), U32(2),
			U16(stream), U16(0), U64(400000), U16(1), U16(extensions.Length), U16(0), U16(W("Main").Length), W("Main"), Cat(extensions));
	}
	static byte[] HeaderExt(params byte[][] objects) { var p = Cat(objects); return Obj(HEADEREXT, G(HEADEREXT_RESERVED), U16(6), U32(p.Length), p); }
	static byte[] CodecEntry(int type, string name, string desc, byte[] info) { return Cat(U16(type), U16(name.Length + 1), WZ(name), U16(desc.Length + 1), WZ(desc), U16(info.Length), info); }
	static byte[] CodecList(int count, params byte[][] entries) { return Obj(CODECLIST, G(CODECLIST_RESERVED), U32(count), Cat(entries)); }
	static byte[] Descriptor(string name, int type, byte[] value) { return Cat(U16(WZ(name).Length), WZ(name), U16(type), U16(value.Length), value); }
	static byte[] Picture(int type, string mime, string desc, byte[] data, long declaredLength)
	{
		return Cat(U8(type), U32(declaredLength), WZ(mime), WZ(desc), data);
	}
	static byte[] Jpeg() { return Cat(new byte[] { 0xff, 0xd8, 0xff, 0xe0, 0x00, 0x10 }, Encoding.ASCII.GetBytes("JFIF\0"), Zeros(9), new byte[] { 0xff, 0xd9 }); }
	static byte[] Png() { return Cat(new byte[] { 0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a }, Zeros(8)); }
	static byte[] Header(params byte[][] objects) { var p = Cat(objects); return Cat(G(HEADER), U64(p.Length + 30), U32(objects.Length), U8(1), U8(2), p); }

	// one packet: error correction data, single payload with replicated data, padding
	static byte[] Packet(int stream, int sendTime, byte[] rdExtensions, int payloadSize)
	{
		var rd = Cat(U32(payloadSize), U32(sendTime), rdExtensions);
		var head = Cat(new byte[] { 0x82, 0x00, 0x00 }, U8(0x08), U8(0x5d));
		var tail = Cat(U32(sendTime), U16(40), U8(0x80 | stream), U8(0), U32(0), U8(rd.Length), rd, Zeros(payloadSize));
		int padding = PACKETSIZE - head.Length - 1 - tail.Length;
		if (padding < 0) throw new Exception("packet too large");
		return Cat(head, U8(padding), tail, Zeros(padding));
	}
	static byte[] DataObject(Func<int, byte[]> packet)
	{
		var l = new List<byte[]>();
		for (int i = 0; i < PACKETCOUNT; ++i) l.Add(packet(i));
		var p = Cat(l.ToArray());
		return Cat(G(DATA), U64(50 + p.Length), G(FILEID), U64(PACKETCOUNT), U8(1), U8(1), p);
	}
	static byte[] Timecode(int tc) { return Cat(U16(0), U32(tc), U32(0x12345678), U32(0)); }

	// ---- round 2: languages, stream names, broadcast, ACE stream lists ----
	const string STREAMBITRATE = "7BF875CE-468D-11D1-8D82-006097C9A2B2";
	const string LANGLIST = "7C4346A9-EFE0-4BFC-B229-393EDE415C85";
	const string METADATA = "C5F8CBEA-5BAF-4877-8467-AA8C44FA4CCA";
	const string CONTENTDESC = "75B22633-668E-11CF-A6D9-00AA0062CE6C";
	const string ERRORCORRECTION = "75B22635-668E-11CF-A6D9-00AA0062CE6C";
	const string COMMAND = "59DACFC0-59E6-11D0-A3AC-00A0C90348F6";
	const string OTHER_SYSTEM = "7A079BB6-DAA4-4E12-A5CA-91D38DC11A8D";
	static byte[] FileProps2(int packets, int flags, int minSize, int maxSize) { return Obj(FILEPROPS, G(FILEID), U64(0), U64(0x01D0000000000000), U64(packets), U64(100000000), U64(90000000), U64(3000), U32(flags), U32(minSize), U32(maxSize), U32(128000)); }
	static byte[] StreamName(int lang, string name) { return Cat(U16(lang), U16(W(name).Length), W(name)); }
	// Extended Stream Properties with language index, AvgTimePerFrame and stream names (no payload extensions)
	static byte[] ExtStreamProps2(int stream, int lang, long avgTimePerFrame, params byte[][] names)
	{
		return Obj(EXTSTREAMPROPS, U64(1500), U64(61234), U32(500000), U32(2000), U32(1000), U32(600000), U32(2500), U32(1200), U32(0), U32(3),
			U16(stream), U16(lang), U64(avgTimePerFrame), U16(names.Length), U16(0), Cat(names));
	}
	static byte[] LanguageList(params string[] langs) { var l = new List<byte[]>(); l.Add(U16(langs.Length)); foreach (var s in langs) { l.Add(U8(WZ(s).Length)); l.Add(WZ(s)); } return Obj(LANGLIST, Cat(l.ToArray())); }
	static byte[] MetaRecord(int stream, string name, int type, byte[] data) { return Cat(U16(0), U16(stream), U16(WZ(name).Length), U16(type), U32(data.Length), WZ(name), data); }
	// packet with a WORD Packet Length field (variable size packets)
	static byte[] PacketL(int stream, int sendTime, int payloadSize, int packetLength)
	{
		var rd = Cat(U32(payloadSize), U32(sendTime));
		var head = Cat(new byte[] { 0x82, 0x00, 0x00 }, U8(0x48), U8(0x5d), U16(packetLength));
		var tail = Cat(U32(sendTime), U16(40), U8(0x80 | stream), U8(0), U32(0), U8(rd.Length), rd, Zeros(payloadSize));
		int padding = packetLength - head.Length - 1 - tail.Length;
		if (padding < 0) throw new Exception("packet too large");
		return Cat(head, U8(padding), tail, Zeros(padding));
	}
	// Data Object with unknown size and packet count (broadcast)
	static byte[] BroadcastDataObject(int count, Func<int, byte[]> packet)
	{
		var l = new List<byte[]>();
		for (int i = 0; i < count; ++i) l.Add(packet(i));
		return Cat(G(DATA), U64(0), G(FILEID), U64(0), U8(1), U8(1), Cat(l.ToArray()));
	}

	public static void Write(string dir)
	{
		Directory.CreateDirectory(dir);

		// ---- WMA: WMA2 audio with spread error correction, WM/Picture, codec list, payload extensions ----
		var wma = Cat(
			Header(
				FileProps(PACKETCOUNT),
				StreamProps(AUDIO, EC_SPREAD, 1, WmaTsd(2973), SpreadEcd(2973)),
				CodecList(1, CodecEntry(2, "Windows Media Audio 9.2", "128 kbps, 44 kHz, stereo 1-pass CBR", U16(0x161))),
				Obj(EXTCONTENTDESC, U16(4),
					Descriptor("WM/AlbumTitle", 0, WZ("Test Album")),
					Descriptor("WM/Picture", 1, Picture(3, "image/jpeg", "Front", Jpeg(), Jpeg().Length)),
					Descriptor("WM/MediaClassPrimaryID", 6, G("D1607DBC-E323-4BE2-86A1-48A42A28441E")),
					Descriptor("WM/WMRVEncodeTime", 4, U64(133000000000000000))),
				HeaderExt(
					ExtStreamProps(1, PayloadExt(PE_TIMECODE, 14), PayloadExt(PE_FILENAME, 0xffff), PayloadExt(PE_DURATION, 2)),
					Obj(METADATALIB, U16(1), U16(0), U16(0), U16(WZ("WM/Picture").Length), U16(1), U32(Picture(4, "image/png", "Back", Png(), Png().Length).Length),
						WZ("WM/Picture"), Picture(4, "image/png", "Back", Png(), Png().Length)))),
			DataObject(i => Packet(1, i * 100, Cat(Timecode(0x01020304 + i), U16(W("track01.wma").Length), W("track01.wma"), U16(46)), 64)));
		File.WriteAllBytes(Path.Combine(dir, "wma-features.wma"), wma);

		// ---- WMV3: video with STRUCT_C, two codec list entries, payload extensions incl. an unknown one ----
		Func<string, byte[], byte[]> wmv = (fcc, priv) => Cat(
			Header(
				FileProps(PACKETCOUNT),
				StreamProps(VIDEO, EC_NONE, 1, VideoTsd(fcc, 1920, 1080, priv), new byte[0]),
				StreamProps(AUDIO, EC_NONE, 2, WmaTsd(2973), new byte[0]),
				CodecList(2, CodecEntry(1, "Windows Media Video 9", "Main Profile", Encoding.ASCII.GetBytes(fcc)), CodecEntry(2, "Windows Media Audio 9.2", "", U16(0x161))),
				HeaderExt(ExtStreamProps(1, PayloadExt(PE_PAR, 2), PayloadExt(PE_CONTENTTYPE, 1), PayloadExt(PE_DURATION, 2), PayloadExt(PE_TEST_UNKNOWN, 4)))),
			DataObject(i => Packet(1, i * 40, Cat(new byte[] { 1, 1 }, U8(0xc0), U16(40), new byte[] { 0xde, 0xad, 0xbe, 0xef }), 64)));
		File.WriteAllBytes(Path.Combine(dir, "wmv3-structc.wmv"), wmv("WMV3", StructC()));
		File.WriteAllBytes(Path.Combine(dir, "wvc1-seqhdr.wmv"), wmv("WVC1", Wvc1Private()));

		// ---- PlayReady: Protection System Identifier object + Advanced Content Encryption object ----
		string xml = "<WRMHEADER xmlns=\"http://schemas.microsoft.com/DRM/2007/03/PlayReadyHeader\" version=\"4.0.0.0\"><DATA><PROTECTINFO><KEYLEN>16</KEYLEN><ALGID>AESCTR</ALGID></PROTECTINFO>"
			+ "<KID>AAECAwQFBgcICQoLDA0ODw==</KID><CHECKSUM>q0vO0sVbWQQ=</CHECKSUM><LA_URL>https://license.example.test/rightsmanager.asmx</LA_URL></DATA></WRMHEADER>";
		var rec = W(xml);
		var pro = Cat(U32(6 + 4 + rec.Length), U16(1), U16(1), U16(rec.Length), rec);
		string xml41 = "<WRMHEADER xmlns=\"http://schemas.microsoft.com/DRM/2007/03/PlayReadyHeader\" version=\"4.1.0.0\"><DATA><PROTECTINFO><KID ALGID=\"AESCTR\" VALUE=\"EBESExMUFRYXGBkaGxwdHg==\"></KID></PROTECTINFO></DATA></WRMHEADER>";
		var rec41 = W(xml41);
		var pro41 = Cat(U32(6 + 4 + rec41.Length), U16(1), U16(1), U16(rec41.Length), rec41);
		// Advanced Content Encryption record per ASF spec (SystemVersion DWORD, ObjectID with length, DataSize DWORD)
		var ace = Obj(ACE, U16(1), G(PLAYREADY_SYSTEM), U32(1), U16(1), U16(1), U16(2), U16(1), U32(pro41.Length), pro41);
		var pr = Cat(
			Header(
				FileProps(PACKETCOUNT),
				StreamProps(AUDIO, EC_NONE, 1, WmaTsd(2973), new byte[0]),
				Obj(PLAYREADY, G(PLAYREADY_SYSTEM), U32(1), U32(pro.Length), pro),
				HeaderExt(ace)),
			DataObject(i => Packet(1, i * 100, new byte[0], 64)));
		File.WriteAllBytes(Path.Combine(dir, "playready.wma"), pr);

		// ---- hostile: bogus lengths everywhere ----
		var badPicture = Cat(U8(3), U32(0x7fffffff), W("image/jpeg")); // MIME not terminated
		var badPicture2 = Picture(200, "image/jpeg", "x", Jpeg(), 0x7fffffff); // data length too large
		var badPro = Cat(U32(0x100), U16(1000), U16(1), U16(0xffff), W("<WRMHEADER>"));
		var hostile = Cat(
			Header(
				FileProps(PACKETCOUNT),
				StreamProps(AUDIO, EC_SPREAD, 1, Cat(U16(0x162), U16(6), U32(48000), U32(24000), U16(4096), U16(24), U16(0xffff), U16(24)), SpreadEcd(0)),
				StreamProps(VIDEO, EC_NONE, 2, VideoTsd("WMV3", 64, 64, new byte[] { 0x4f }), new byte[0]),
				StreamProps(VIDEO, EC_NONE, 3, VideoTsd("WVC1", 64, 64, new byte[] { 0, 0, 1, 0x0f, 0xff }), new byte[0]),
				StreamProps(VIDEO, EC_NONE, 4, VideoTsd("WMVA", 64, 64, new byte[] { 1, 2, 3 }), new byte[0]),
				StreamProps(VIDEO, EC_NONE, 5, Cat(U32(64), U32(64)), new byte[0]),
				CodecList(-1, CodecEntry(2, "Truncated", "x", U16(0x161)), U16(1), U16(0x7fff)),
				Obj(EXTCONTENTDESC, U16(2), Descriptor("WM/Picture", 1, badPicture), Descriptor("WM/Picture", 1, badPicture2)),
				Obj(PLAYREADY, G(PLAYREADY_SYSTEM), U32(1), U32(0x7fffffff), badPro),
				Obj(PLAYREADY, U32(0xffffffff), U16(0xffff)),
				HeaderExt(
					Obj(EXTSTREAMPROPS, U64(0), U64(0), Zeros(32), U16(1), U16(0), U64(0), U16(0), U16(50), PayloadExt(PE_FILENAME, 0xffff), G(PE_TIMECODE)),
					ExtStreamProps(1, PayloadExt(PE_TIMECODE, 14), PayloadExt(PE_FILENAME, 0xffff)))),
			DataObject(i => Packet(1, i, Cat(Timecode(i), U16(0x7fff), W("x")), 16)));
		File.WriteAllBytes(Path.Combine(dir, "hostile.asf"), hostile);

		// ---- truncated: the WMA file cut in the middle of the header and in the middle of the data ----
		File.WriteAllBytes(Path.Combine(dir, "truncated-header.wma"), Sub(wma, 400));
		File.WriteAllBytes(Path.Combine(dir, "truncated-data.wma"), Sub(wma, wma.Length - PACKETSIZE * PACKETCOUNT + PACKETSIZE + 100));

		// ---- languages: Language List after the Extended Stream Properties, stream names, frame rate, bitrates, attributes ----
		var lang = Cat(
			Header(
				FileProps(PACKETCOUNT),
				StreamProps(VIDEO, EC_NONE, 1, VideoTsd("WMV3", 1280, 720, StructC()), new byte[0]),
				StreamProps(AUDIO, EC_NONE, 2, WmaTsd(2973), new byte[0]),
				StreamProps(AUDIO, EC_NONE, 3, WmaTsd(2973), new byte[0]),
				Obj(STREAMBITRATE, U16(3), U16(1), U32(500000), U16(2), U32(128000), U16(3), U32(64000)),
				CodecList(3, CodecEntry(1, "Windows Media Video 9", "Main Profile", Encoding.ASCII.GetBytes("WMV3")),
					CodecEntry(2, "Windows Media Audio 9.2", "128 kbps", U16(0x161)), CodecEntry(2, "Windows Media Audio 9.2", "64 kbps", U16(0x161))),
				Obj(EXTCONTENTDESC, U16(7),
					Descriptor("WM/AlbumArtist", 0, WZ("Artist")),
					Descriptor("MyCustomAttribute", 0, WZ("custom")),
					Descriptor("WM/Year", 0, new byte[0]), // empty string
					Descriptor("IsVBR", 2, new byte[0]), // zero-length BOOL
					Descriptor("WM/TrackNumber", 3, U32(5)),
					Descriptor("WM/Picture", 1, new byte[0]), // zero-length byte array
					Descriptor("DeviceConformanceTemplate", 0, WZ("MP@HL"))),
				Obj(ERRORCORRECTION, G(EC_NONE), U32(0)), // zero-length Error Correction Data
				HeaderExt(
					ExtStreamProps2(1, 1, 400000, StreamName(0, "Main Video"), StreamName(1, "Hauptvideo")),
					ExtStreamProps2(2, 0, 0, StreamName(0, "English")),
					ExtStreamProps2(3, 1, 0, StreamName(1, "Deutsch")),
					Obj(METADATA, U16(3), MetaRecord(1, "WM/ToolName", 0, WZ("generator")), MetaRecord(2, "Empty", 3, new byte[0]), MetaRecord(0, "OtherName", 0, new byte[0])),
					LanguageList("en-US", "de-DE"))),
			DataObject(i => Packet(1 + i % 3, i * 40, new byte[0], 64)));
		File.WriteAllBytes(Path.Combine(dir, "languages.wmv"), lang);

		// ---- broadcast: Data Object size 0, TotalDataPackets 0, Broadcast flag, fixed packet size from File Properties ----
		var bc = Cat(
			Header(
				FileProps2(0, 1, PACKETSIZE, PACKETSIZE),
				StreamProps(AUDIO, EC_NONE, 1, WmaTsd(2973), new byte[0]),
				StreamProps(COMMAND, EC_NONE, 2, new byte[0], new byte[0])), // zero-length Type-Specific Data
			BroadcastDataObject(8, i => Packet(1, i * 100, new byte[0], 64)));
		File.WriteAllBytes(Path.Combine(dir, "broadcast.asf"), bc);
		// variable packet sizes with a Packet Length field
		var bcv = Cat(
			Header(FileProps2(0, 1, 0, 512), StreamProps(AUDIO, EC_NONE, 1, WmaTsd(2973), new byte[0])),
			BroadcastDataObject(6, i => PacketL(1, i * 100, 64 + 20 * i, 200 + 50 * (i % 3))));
		File.WriteAllBytes(Path.Combine(dir, "broadcast-varlen.asf"), bcv);
		// neither a Packet Length field nor a fixed packet size: parsing has to stop
		var bcu = Cat(
			Header(FileProps2(0, 1, 100, 300), StreamProps(AUDIO, EC_NONE, 1, WmaTsd(2973), new byte[0])),
			BroadcastDataObject(3, i => Packet(1, i * 100, new byte[0], 64)));
		File.WriteAllBytes(Path.Combine(dir, "broadcast-unknown.asf"), bcu);

		// ---- Advanced Content Encryption: stream number lists, 0x0000 = all streams, other ID type, zero-length Data ----
		var ace2 = Obj(ACE, U16(2),
			G(PLAYREADY_SYSTEM), U32(1), U16(2), U16(1), U16(4), U16(1), U16(2), U16(1), U16(2), U16(0), U32(pro41.Length), pro41,
			G(OTHER_SYSTEM), U32(2), U16(2), U16(2), U16(3), new byte[] { 0xaa, 0xbb, 0xcc }, U16(1), U16(3), new byte[] { 1, 0, 2 }, U32(0));
		var acef = Cat(
			Header(FileProps(PACKETCOUNT), StreamProps(AUDIO, EC_NONE, 1, WmaTsd(2973), new byte[0]), StreamProps(AUDIO, EC_NONE, 2, WmaTsd(2973), new byte[0]), HeaderExt(ace2)),
			DataObject(i => Packet(1, i * 100, new byte[0], 64)));
		File.WriteAllBytes(Path.Combine(dir, "ace-streams.wma"), acef);

		// ---- inconsistent string lengths and trailing data after count loops ----
		var bad = Cat(
			Header(
				FileProps(PACKETCOUNT),
				StreamProps(AUDIO, EC_NONE, 1, WmaTsd(2973), new byte[0]),
				Obj(CONTENTDESC, U16(WZ("Title").Length), U16(0x7ffe), U16(0), U16(0), U16(0), WZ("Title"), WZ("Author")), // Author length too large
				Obj(EXTCONTENTDESC, U16(2), Descriptor("WM/Genre", 0, WZ("Rock")), U16(7), W("odd")), // odd name length
				CodecList(1, CodecEntry(2, "Windows Media Audio", "x", U16(0x161)), U16(2), U16(3), W("abc"), U16(0x7fff)),
				HeaderExt(
					Cat(G(EXTSTREAMPROPS), U64(24 + 64 + 4 + 6), U64(0), U64(0), Zeros(32), U16(1), U16(0), U64(0), U16(1), U16(0), U16(0), U16(0x4000), W("abc")),
					Obj(LANGLIST, U16(1), U8(WZ("en").Length), WZ("en"), U32(0xdeadbeef)), // trailing data after the records
					Obj(METADATA, U16(1), MetaRecord(1, "Name", 0, WZ("v")), U32(0x12345678)))),
			DataObject(i => Packet(1, i * 100, new byte[0], 64)));
		File.WriteAllBytes(Path.Combine(dir, "inconsistent.asf"), bad);
		// Header Object too small, Header Extension too small
		File.WriteAllBytes(Path.Combine(dir, "tiny-header.asf"), Cat(G(HEADER), U64(26), U16(0)));
		File.WriteAllBytes(Path.Combine(dir, "tiny-headerext.asf"), Header(FileProps(0), Obj(HEADEREXT, G(HEADEREXT_RESERVED))));
		// truncated in the middle of the Extended Content Description and of the languages file
		File.WriteAllBytes(Path.Combine(dir, "truncated-attributes.wma"), Sub(wma, 700));
		File.WriteAllBytes(Path.Combine(dir, "truncated-languages.wmv"), Sub(lang, 1300));
	}
	static byte[] Sub(byte[] b, int n) { var r = new byte[n]; Array.Copy(b, r, n); return r; }
}
'@

Add-Type -TypeDefinition $source -Language CSharp
$OutDir = [IO.Path]::GetFullPath($OutDir)
[AsfGen]::Write($OutDir)
Get-ChildItem $OutDir | Select-Object Name, Length | Format-Table -AutoSize
