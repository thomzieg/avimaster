# Generates small synthetic MXF (SMPTE ST 377-1) files for testing the MXF parser of AVIMaster.
# The KLV/partition/metadata/index structure is valid (unless stated otherwise), the essence is dummy content
# (MPEG-2 frames carry real sequence/GOP/picture headers, the sound elements are silent AES3/BWF PCM).
#
#   powershell -ExecutionPolicy Bypass -File tests\make-mxf-testfiles.ps1 [-OutDir build\testfiles\mxf]
#
#   mxf_op1a_mpeg2_aes3.mxf          OP1a, header/body/footer partitions, primer, Preface tree (material package with
#                                    timecode/picture/sound tracks, file package with MultipleDescriptor -> CDCI MPEG-2 +
#                                    AES3PCMDescriptor), 5 frame-wrapped content packages (I P P P P), VBE index table with
#                                    one slice and a DeltaEntryArray in the footer, RIP
#   mxf_op1a_runin.mxf               the same file after a 1000 byte run-in
#   mxf_opatom_bwf.mxf               OP-Atom, one clip-wrapped BWF sound element, CBE index table in the footer, RIP
#   mxf_errors_partitions.mxf        wrong ThisPartition/PreviousPartition/FooterPartition, wrong HeaderByteCount and
#                                    IndexByteCount, wrong BodyOffset, RIP with an entry pointing into the essence and one
#                                    beyond the end of the file, wrong RIP overall length
#   mxf_errors_metadata.mxf          dangling strong references, a self reference, a circular reference (Track -> Sequence ->
#                                    Track), duplicate InstanceUID, local item exceeding its set, tag not in the primer,
#                                    unreachable set, wrong track duration
#   mxf_errors_index.mxf             index entries with wrong stream offsets, wrong flags, temporal/key frame offsets
#                                    pointing outside the segment, IndexEntryArray count/length mismatch
#   mxf_hostile_huge_ber.mxf         KLV with an 8 byte BER length 0x7fffffffffffffff after the header partition pack
#   mxf_hostile_ber9.mxf             BER length with 9 length bytes (0x89)
#   mxf_hostile_truncated_md.mxf     file cut in the middle of the header metadata
#   mxf_hostile_fill100k.mxf         100000 KLV fill items after the header metadata
#   mxf_hostile_deep.mxf             200 MultipleDescriptors nested via SubDescriptorUIDs, 2000 sets referencing themselves
#   mxf_hostile_counts.mxf           primer with count 0xFFFFFFFF, index arrays with count 0xFFFFFFFF, batch counts too large
#   mxf_hostile_garbage.mxf          valid header partition pack followed by 300 KB random data
#   mxf_hostile_rip_only.mxf         only a RIP-like tail pointing everywhere (partition key at offset 0, nothing else valid)

param([string]$OutDir = (Join-Path $PSScriptRoot '..\build\testfiles\mxf'))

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
	public byte[] Bytes() { var r = new List<byte>(b); if (n > 0) r.Add((byte)(cur << (8 - n))); return r.ToArray(); }
}

public static class U
{
	public static byte[] Cat(params byte[][] parts) { var l = new List<byte>(); foreach (var p in parts) l.AddRange(p); return l.ToArray(); }
	public static byte[] Cat(IEnumerable<byte[]> parts) { return Cat(parts.ToArray()); }
	public static byte[] B(params int[] v) { return v.Select(x => (byte)x).ToArray(); }
	public static byte[] BE16(int v) { return new byte[] { (byte)(v >> 8), (byte)v }; }
	public static byte[] BE32(long v) { return new byte[] { (byte)(v >> 24), (byte)(v >> 16), (byte)(v >> 8), (byte)v }; }
	public static byte[] BE64(ulong v) { return Cat(BE32((long)(v >> 32)), BE32((long)(v & 0xffffffff))); }
	public static byte[] Fill(int n, int v) { var r = new byte[n]; for (int i = 0; i < n; i++) r[i] = (byte)v; return r; }
	public static byte[] Hex(string s) { s = s.Replace(".", "").Replace(" ", ""); var r = new byte[s.Length / 2]; for (int i = 0; i < r.Length; i++) r[i] = Convert.ToByte(s.Substring(i * 2, 2), 16); return r; }
	public static byte[] U16(string s) { return Encoding.BigEndianUnicode.GetBytes(s); }
	static Random rnd = new Random(4711);
	public static byte[] Rnd(int n) { var r = new byte[n]; rnd.NextBytes(r); return r; }
	public static byte[] Rational(int num, int den) { return Cat(BE32(num), BE32(den)); }
	public static byte[] Timestamp() { return B(0x07, 0xea, 12, 8, 10, 30, 0, 0); }
}

public static class M
{
	// keys
	public static byte[] PartitionKey(int kind, int status) { return U.Hex("06.0e.2b.34.02.05.01.01.0d.01.02.01.01." + kind.ToString("x2") + "." + status.ToString("x2") + ".00"); }
	public static readonly byte[] PrimerKey = U.Hex("06.0e.2b.34.02.05.01.01.0d.01.02.01.01.05.01.00");
	public static readonly byte[] IndexKey = U.Hex("06.0e.2b.34.02.53.01.01.0d.01.02.01.01.10.01.00");
	public static readonly byte[] RIPKey = U.Hex("06.0e.2b.34.02.05.01.01.0d.01.02.01.01.11.01.00");
	public static readonly byte[] FillKey = U.Hex("06.0e.2b.34.01.01.01.02.03.01.02.10.01.00.00.00");
	public static byte[] SetKey(int type) { return U.Hex("06.0e.2b.34.02.53.01.01.0d.01.01.01.01.01." + type.ToString("x2") + ".00"); }
	public static byte[] ElementKey(uint track) { return U.Cat(U.Hex("06.0e.2b.34.01.02.01.01.0d.01.03.01"), U.BE32(track)); }
	// labels
	public static readonly byte[] OP1a = U.Hex("06.0e.2b.34.04.01.01.01.0d.01.02.01.01.01.09.00");
	public static readonly byte[] OPAtom = U.Hex("06.0e.2b.34.04.01.01.02.0d.01.02.01.10.00.00.00");
	public static readonly byte[] ECMpegFrame = U.Hex("06.0e.2b.34.04.01.01.02.0d.01.03.01.02.04.60.01");
	public static readonly byte[] ECAES3Frame = U.Hex("06.0e.2b.34.04.01.01.01.0d.01.03.01.02.06.03.00");
	public static readonly byte[] ECBWFClip = U.Hex("06.0e.2b.34.04.01.01.01.0d.01.03.01.02.06.02.00");
	public static readonly byte[] ECMultiple = U.Hex("06.0e.2b.34.04.01.01.03.0d.01.03.01.02.7f.01.00");
	public static readonly byte[] CodingMPEG2MPML = U.Hex("06.0e.2b.34.04.01.01.03.04.01.02.02.01.01.11.00");
	public static readonly byte[] DDPicture = U.Hex("06.0e.2b.34.04.01.01.01.01.03.02.02.01.00.00.00");
	public static readonly byte[] DDSound = U.Hex("06.0e.2b.34.04.01.01.01.01.03.02.02.02.00.00.00");
	public static readonly byte[] DDTimecode = U.Hex("06.0e.2b.34.04.01.01.01.01.03.02.01.01.00.00.00");

	static readonly Dictionary<int, string> s_primer = new Dictionary<int, string> {
		{ 0x0201, "06.0e.2b.34.01.01.01.02.04.07.01.00.00.00.00.00" }, { 0x0202, "06.0e.2b.34.01.01.01.02.07.02.02.01.01.03.00.00" },
		{ 0x1001, "06.0e.2b.34.01.01.01.02.06.01.01.04.06.09.00.00" }, { 0x1101, "06.0e.2b.34.01.01.01.02.06.01.01.03.01.00.00.00" },
		{ 0x1102, "06.0e.2b.34.01.01.01.02.06.01.01.03.02.00.00.00" }, { 0x1201, "06.0e.2b.34.01.01.01.02.07.02.01.03.01.04.00.00" },
		{ 0x1501, "06.0e.2b.34.01.01.01.02.07.02.01.03.01.05.00.00" }, { 0x1502, "06.0e.2b.34.01.01.01.02.04.04.01.01.02.06.00.00" },
		{ 0x1503, "06.0e.2b.34.01.01.01.01.04.04.01.01.05.00.00.00" }, { 0x1901, "06.0e.2b.34.01.01.01.02.06.01.01.04.05.01.00.00" },
		{ 0x1902, "06.0e.2b.34.01.01.01.02.06.01.01.04.05.02.00.00" }, { 0x2701, "06.0e.2b.34.01.01.01.02.06.01.01.06.01.00.00.00" },
		{ 0x3001, "06.0e.2b.34.01.01.01.01.04.06.01.01.00.00.00.00" }, { 0x3002, "06.0e.2b.34.01.01.01.01.04.06.01.02.00.00.00.00" },
		{ 0x3004, "06.0e.2b.34.01.01.01.02.06.01.01.04.01.02.00.00" }, { 0x3006, "06.0e.2b.34.01.01.01.05.06.01.01.03.05.00.00.00" },
		{ 0x3201, "06.0e.2b.34.01.01.01.02.04.01.06.01.00.00.00.00" }, { 0x3202, "06.0e.2b.34.01.01.01.01.04.01.05.02.01.00.00.00" },
		{ 0x3203, "06.0e.2b.34.01.01.01.01.04.01.05.02.02.00.00.00" }, { 0x320c, "06.0e.2b.34.01.01.01.01.04.01.03.01.04.00.00.00" },
		{ 0x320e, "06.0e.2b.34.01.01.01.01.04.01.01.01.01.00.00.00" }, { 0x3301, "06.0e.2b.34.01.01.01.02.04.01.05.03.0a.00.00.00" },
		{ 0x3302, "06.0e.2b.34.01.01.01.01.04.01.05.01.05.00.00.00" }, { 0x3308, "06.0e.2b.34.01.01.01.02.04.01.05.01.10.00.00.00" },
		{ 0x3b02, "06.0e.2b.34.01.01.01.02.07.02.01.10.02.04.00.00" }, { 0x3b03, "06.0e.2b.34.01.01.01.02.06.01.01.04.02.01.00.00" },
		{ 0x3b05, "06.0e.2b.34.01.01.01.02.03.01.02.01.05.00.00.00" }, { 0x3b06, "06.0e.2b.34.01.01.01.02.06.01.01.04.06.04.00.00" },
		{ 0x3b09, "06.0e.2b.34.01.01.01.05.01.02.02.03.00.00.00.00" }, { 0x3b0a, "06.0e.2b.34.01.01.01.05.01.02.02.10.02.01.00.00" },
		{ 0x3b0b, "06.0e.2b.34.01.01.01.05.01.02.02.10.02.02.00.00" }, { 0x3c01, "06.0e.2b.34.01.01.01.02.05.20.07.01.02.01.00.00" },
		{ 0x3c02, "06.0e.2b.34.01.01.01.02.05.20.07.01.03.01.00.00" }, { 0x3c04, "06.0e.2b.34.01.01.01.02.05.20.07.01.05.01.00.00" },
		{ 0x3c05, "06.0e.2b.34.01.01.01.02.05.20.07.01.07.00.00.00" }, { 0x3c06, "06.0e.2b.34.01.01.01.02.07.02.01.10.02.03.00.00" },
		{ 0x3c09, "06.0e.2b.34.01.01.01.02.05.20.07.01.01.00.00.00" }, { 0x3c0a, "06.0e.2b.34.01.01.01.01.01.01.15.02.00.00.00.00" },
		{ 0x3d01, "06.0e.2b.34.01.01.01.04.04.02.03.03.04.00.00.00" }, { 0x3d02, "06.0e.2b.34.01.01.01.04.04.02.03.01.04.00.00.00" },
		{ 0x3d03, "06.0e.2b.34.01.01.01.05.04.02.03.01.01.01.00.00" }, { 0x3d07, "06.0e.2b.34.01.01.01.05.04.02.01.01.04.00.00.00" },
		{ 0x3d09, "06.0e.2b.34.01.01.01.05.04.02.03.03.05.00.00.00" }, { 0x3d0a, "06.0e.2b.34.01.01.01.05.04.02.03.02.01.00.00.00" },
		{ 0x3f01, "06.0e.2b.34.01.01.01.04.06.01.01.04.06.0b.00.00" }, { 0x3f05, "06.0e.2b.34.01.01.01.04.04.06.02.01.00.00.00.00" },
		{ 0x3f06, "06.0e.2b.34.01.01.01.04.01.03.04.05.00.00.00.00" }, { 0x3f07, "06.0e.2b.34.01.01.01.04.01.03.04.04.00.00.00.00" },
		{ 0x3f08, "06.0e.2b.34.01.01.01.04.04.04.04.01.01.00.00.00" }, { 0x3f09, "06.0e.2b.34.01.01.01.05.04.04.04.01.06.00.00.00" },
		{ 0x3f0a, "06.0e.2b.34.01.01.01.05.04.04.04.02.05.00.00.00" }, { 0x3f0b, "06.0e.2b.34.01.01.01.05.05.30.04.06.00.00.00.00" },
		{ 0x3f0c, "06.0e.2b.34.01.01.01.05.07.02.01.03.01.0a.00.00" }, { 0x3f0d, "06.0e.2b.34.01.01.01.05.07.02.02.01.01.02.00.00" },
		{ 0x3f0e, "06.0e.2b.34.01.01.01.05.04.04.04.01.07.00.00.00" }, { 0x4401, "06.0e.2b.34.01.01.01.01.01.01.15.10.00.00.00.00" },
		{ 0x4402, "06.0e.2b.34.01.01.01.01.01.03.03.02.01.00.00.00" }, { 0x4403, "06.0e.2b.34.01.01.01.02.06.01.01.04.06.05.00.00" },
		{ 0x4404, "06.0e.2b.34.01.01.01.02.07.02.01.10.02.05.00.00" }, { 0x4405, "06.0e.2b.34.01.01.01.02.07.02.01.10.01.03.00.00" },
		{ 0x4701, "06.0e.2b.34.01.01.01.02.06.01.01.04.02.03.00.00" }, { 0x4801, "06.0e.2b.34.01.01.01.02.01.07.01.01.00.00.00.00" },
		{ 0x4802, "06.0e.2b.34.01.01.01.02.01.07.01.02.01.00.00.00" }, { 0x4803, "06.0e.2b.34.01.01.01.02.06.01.01.04.02.04.00.00" },
		{ 0x4804, "06.0e.2b.34.01.01.01.02.01.04.01.03.00.00.00.00" }, { 0x4b01, "06.0e.2b.34.01.01.01.02.05.30.04.05.00.00.00.00" },
		{ 0x4b02, "06.0e.2b.34.01.01.01.02.07.02.01.03.01.03.00.00" },
	};

	public static byte[] Ber(long len) { return len < 0x1000000 ? U.Cat(U.B(0x83), U.BE32(len).Skip(1).ToArray()) : U.Cat(U.B(0x88), U.BE64((ulong)len)); }
	public static byte[] Klv(byte[] key, byte[] value) { return U.Cat(key, Ber(value.Length), value); }
	public static byte[] Fill(int total) { return Klv(FillKey, new byte[total - 20]); } // total >= 20
	public static byte[] Item(int tag, byte[] v) { return U.Cat(U.BE16(tag), U.BE16(v.Length), v); }
	public static byte[] Batch(int size, IEnumerable<byte[]> items) { var a = items.ToArray(); return U.Cat(U.BE32(a.Length), U.BE32(size), U.Cat(a)); }
	public static byte[] Uid(int n) { return U.Cat(U.Hex("a1b2c3d4.0000.4000.8000"), U.BE16(0x1234), U.BE32(n)); }
	public static byte[] Umid(int n) { return U.Cat(U.Hex("06.0a.2b.34.01.01.01.05.01.01.0f.20.13.00.00.00"), U.Hex("5ca1ab1e.0000.4000.8000.0000"), U.BE16(n)); }
	public static byte[] Set(int type, int uid, params byte[][] items) { return Klv(SetKey(type), U.Cat(Item(0x3c0a, Uid(uid)), U.Cat(items))); }
	public static byte[] Primer() { return Klv(PrimerKey, Batch(18, s_primer.Select(x => U.Cat(U.BE16(x.Key), U.Hex(x.Value))))); }
	public static int PackSize(int nEC) { return 16 + 4 + 88 + 16 * nEC; }
	public static byte[] Pack(int kind, int status, long kag, long thisP, long prev, long footer, long hbc, long ibc, long indexSid, long bodyOffset, long bodySid, byte[] op, byte[][] ecs)
	{
		return Klv(PartitionKey(kind, status), U.Cat(U.BE16(1), U.BE16(3), U.BE32(kag), U.BE64((ulong)thisP), U.BE64((ulong)prev), U.BE64((ulong)footer), U.BE64((ulong)hbc),
			U.BE64((ulong)ibc), U.BE32(indexSid), U.BE64((ulong)bodyOffset), U.BE32(bodySid), op, Batch(16, ecs)));
	}
	public static byte[] Rip(IEnumerable<long[]> entries, int lengthDelta)
	{
		var v = U.Cat(entries.Select(e => U.Cat(U.BE32(e[0]), U.BE64((ulong)e[1]))));
		int total = 16 + 4 + v.Length + 4;
		return Klv(RIPKey, U.Cat(v, U.BE32(total + lengthDelta)));
	}

	// MPEG-2 frame with real headers (720x576, MP@ML, 25 fps)
	public static byte[] Mpeg2Frame(int type, int tref, bool seq, int size)
	{
		var l = new List<byte>();
		if (seq) {
			var w = new BitW(); w.Put(0x1B3, 32); w.Put(720, 12); w.Put(576, 12); w.Put(2, 4); w.Put(3, 4); w.Put(15000000 / 400, 18); w.Put(1, 1); w.Put(112, 10); w.Put(0, 3);
			l.AddRange(w.Bytes());
			var e = new BitW(); e.Put(0x1B5, 32); e.Put(1, 4); e.Put(0x48, 8); e.Put(0, 1); e.Put(1, 2); e.Put(0, 4); e.Put(0, 12); e.Put(1, 1); e.Put(0, 8); e.Put(0, 1); e.Put(0, 7);
			l.AddRange(e.Bytes());
			var g = new BitW(); g.Put(0x1B8, 32); g.Put(1u << 24, 25); g.Put(1, 1); g.Put(0, 1); g.Put(0, 5);
			l.AddRange(g.Bytes());
		}
		var p = new BitW(); p.Put(0x100, 32); p.Put((ulong)tref, 10); p.Put((ulong)type, 3); p.Put(0xffff, 16); if (type >= 2) p.Put(0x7, 4); p.Put(0, 1);
		l.AddRange(p.Bytes());
		var x = new BitW(); x.Put(0x1B5, 32); x.Put(8, 4); x.Put(0xffff, 16); x.Put(0, 2); x.Put(3, 2); x.Put(1, 1); x.Put(1, 1); x.Put(0, 5); x.Put(0, 1); x.Put(1, 1); x.Put(0, 1); x.Put(0, 1); x.Put(0, 4);
		l.AddRange(x.Bytes());
		l.AddRange(U.B(0, 0, 1, 1, 0x0a));
		while (l.Count < size) l.Add((byte)(0x55 ^ (l.Count & 0x0f)));
		return l.ToArray();
	}
}

public class Op1a
{
	// options for the error variants
	public int Frames = 5;
	public bool ErrPartitions, ErrMetadata, ErrIndex;
	public byte[] RunIn = new byte[0];
	public int[] Types = { 1, 2, 2, 2, 2 };
	const uint TrackPic = 0x15010500, TrackSnd = 0x16010300;

	byte[] Metadata()
	{
		var sets = new List<byte[]>();
		int dur = Frames + (ErrMetadata ? 3 : 0);
		var ecs = new[] { M.ECMpegFrame, M.ECAES3Frame };
		sets.Add(M.Set(0x2f, 1, M.Item(0x3b02, U.Timestamp()), M.Item(0x3b05, U.BE16(0x0103)), M.Item(0x3b06, M.Batch(16, new[] { M.Uid(2) })), M.Item(0x3b03, M.Uid(3)),
			M.Item(0x3b09, M.OP1a), M.Item(0x3b0a, M.Batch(16, ecs)), M.Item(0x3b0b, M.Batch(16, new byte[0][]))));
		sets.Add(M.Set(0x30, 2, M.Item(0x3c09, M.Uid(100)), M.Item(0x3c01, U.U16("thozie")), M.Item(0x3c02, U.U16("make-mxf-testfiles")), M.Item(0x3c04, U.U16("1.0")),
			M.Item(0x3c05, M.Uid(101)), M.Item(0x3c06, U.Timestamp())));
		var pkgs = new List<byte[]> { M.Uid(10), M.Uid(20) };
		if (ErrMetadata) pkgs.Add(M.Uid(999)); // dangling
		sets.Add(M.Set(0x18, 3, M.Item(0x1901, M.Batch(16, pkgs)), M.Item(0x1902, M.Batch(16, new[] { M.Uid(4) }))));
		sets.Add(M.Set(0x23, 4, M.Item(0x2701, M.Umid(2)), M.Item(0x3f06, U.BE32(2)), M.Item(0x3f07, U.BE32(1))));
		// material package: timecode, picture, sound
		sets.Add(M.Set(0x36, 10, M.Item(0x4401, M.Umid(1)), M.Item(0x4402, U.U16("synthetic clip")), M.Item(0x4405, U.Timestamp()), M.Item(0x4404, U.Timestamp()),
			M.Item(0x4403, M.Batch(16, new[] { M.Uid(11), M.Uid(12), M.Uid(13) }))));
		sets.Add(M.Set(0x3b, 11, M.Item(0x4801, U.BE32(1)), M.Item(0x4802, U.U16("TC")), M.Item(0x4804, U.BE32(0)), M.Item(0x4b01, U.Rational(25, 1)), M.Item(0x4b02, U.BE64(0)), M.Item(0x4803, M.Uid(14))));
		sets.Add(M.Set(0x0f, 14, M.Item(0x0201, M.DDTimecode), M.Item(0x0202, U.BE64((ulong)Frames)), M.Item(0x1001, M.Batch(16, new[] { M.Uid(15) }))));
		sets.Add(M.Set(0x14, 15, M.Item(0x0201, M.DDTimecode), M.Item(0x0202, U.BE64((ulong)Frames)), M.Item(0x1502, U.BE16(25)), M.Item(0x1501, U.BE64(90000)), M.Item(0x1503, U.B(0))));
		for (int i = 0; i < 2; i++) {
			bool pic = (i == 0);
			sets.Add(M.Set(0x3b, 12 + i, M.Item(0x4801, U.BE32(2 + i)), M.Item(0x4804, U.BE32(0)), M.Item(0x4b01, U.Rational(25, 1)), M.Item(0x4b02, U.BE64(0)), M.Item(0x4803, M.Uid(16 + 2 * i))));
			sets.Add(M.Set(0x0f, 16 + 2 * i, M.Item(0x0201, pic ? M.DDPicture : M.DDSound), M.Item(0x0202, U.BE64((ulong)Frames)), M.Item(0x1001, M.Batch(16, new[] { M.Uid(17 + 2 * i) }))));
			sets.Add(M.Set(0x11, 17 + 2 * i, M.Item(0x0201, pic ? M.DDPicture : M.DDSound), M.Item(0x0202, U.BE64((ulong)Frames)), M.Item(0x1201, U.BE64(0)), M.Item(0x1101, M.Umid(2)), M.Item(0x1102, U.BE32(2 + i))));
		}
		// file package
		sets.Add(M.Set(0x37, 20, M.Item(0x4401, M.Umid(2)), M.Item(0x4405, U.Timestamp()), M.Item(0x4404, U.Timestamp()), M.Item(0x4403, M.Batch(16, new[] { M.Uid(21), M.Uid(22) })), M.Item(0x4701, M.Uid(30))));
		for (int i = 0; i < 2; i++) {
			bool pic = (i == 0);
			if (ErrMetadata && !pic) {
				// circular: Track -> Sequence -> Track
				sets.Add(M.Set(0x3b, 22, M.Item(0x4801, U.BE32(3)), M.Item(0x4804, U.BE32(TrackSnd)), M.Item(0x4b01, U.Rational(25, 1)), M.Item(0x4b02, U.BE64(0)), M.Item(0x4803, M.Uid(25))));
				sets.Add(M.Set(0x0f, 25, M.Item(0x0201, M.DDSound), M.Item(0x0202, U.BE64((ulong)dur)), M.Item(0x1001, M.Batch(16, new[] { M.Uid(22), M.Uid(26) }))));
				sets.Add(M.Set(0x11, 26, M.Item(0x0201, M.DDSound), M.Item(0x0202, U.BE64((ulong)dur)), M.Item(0x1201, U.BE64(0)), M.Item(0x1101, new byte[32]), M.Item(0x1102, U.BE32(0))));
				continue;
			}
			sets.Add(M.Set(0x3b, 21 + i, M.Item(0x4801, U.BE32(2 + i)), M.Item(0x4804, U.BE32(pic ? TrackPic : TrackSnd)), M.Item(0x4b01, U.Rational(25, 1)), M.Item(0x4b02, U.BE64(0)), M.Item(0x4803, M.Uid(23 + 2 * i))));
			sets.Add(M.Set(0x0f, 23 + 2 * i, M.Item(0x0201, pic ? M.DDPicture : M.DDSound), M.Item(0x0202, U.BE64((ulong)dur)), M.Item(0x1001, M.Batch(16, new[] { M.Uid(24 + 2 * i) }))));
			sets.Add(M.Set(0x11, 24 + 2 * i, M.Item(0x0201, pic ? M.DDPicture : M.DDSound), M.Item(0x0202, U.BE64((ulong)dur)), M.Item(0x1201, U.BE64(0)), M.Item(0x1101, new byte[32]), M.Item(0x1102, U.BE32(0))));
		}
		var subs = new List<byte[]> { M.Uid(31), M.Uid(32) };
		if (ErrMetadata) { subs.Add(M.Uid(30)); subs.Add(M.Uid(998)); } // self reference, dangling
		sets.Add(M.Set(0x44, 30, M.Item(0x3001, U.Rational(25, 1)), M.Item(0x3004, M.ECMultiple), M.Item(0x3f01, M.Batch(16, subs))));
		sets.Add(M.Set(0x28, 31, M.Item(0x3006, U.BE32(2)), M.Item(0x3001, U.Rational(25, 1)), M.Item(0x3002, U.BE64((ulong)Frames)), M.Item(0x3004, M.ECMpegFrame), M.Item(0x320c, U.B(1)),
			M.Item(0x3203, U.BE32(720)), M.Item(0x3202, U.BE32(288)), M.Item(0x320e, U.Rational(4, 3)), M.Item(0x3201, M.CodingMPEG2MPML), M.Item(0x3301, U.BE32(8)), M.Item(0x3302, U.BE32(2)), M.Item(0x3308, U.BE32(2))));
		sets.Add(M.Set(0x47, 32, M.Item(0x3006, U.BE32(3)), M.Item(0x3001, U.Rational(25, 1)), M.Item(0x3002, U.BE64((ulong)Frames)), M.Item(0x3004, M.ECAES3Frame), M.Item(0x3d03, U.Rational(48000, 1)),
			M.Item(0x3d02, U.B(1)), M.Item(0x3d07, U.BE32(2)), M.Item(0x3d01, U.BE32(24)), M.Item(0x3d0a, U.BE16(6)), M.Item(0x3d09, U.BE32(288000))));
		if (ErrMetadata) {
			sets.Add(M.Set(0x47, 32, M.Item(0x3006, U.BE32(9)))); // duplicate InstanceUID
			sets.Add(M.Klv(M.SetKey(0x42), U.Cat(M.Item(0x3c0a, M.Uid(40)), U.BE16(0x3d07), U.BE16(200), U.BE32(2)))); // local item exceeds the set
			sets.Add(M.Set(0x42, 41, M.Item(0x3d77, U.BE32(1)))); // tag not in the primer, unreachable
		}
		return U.Cat(M.Primer(), U.Cat(sets));
	}

	public byte[] Build()
	{
		// essence: content packages (picture + sound)
		var cps = new List<byte[]>();
		var cpOffsets = new List<long>();
		var picLens = new List<long>();
		long stream = 0;
		for (int i = 0; i < Frames; i++) {
			int type = Types[i % Types.Length];
			var pic = M.Klv(M.ElementKey(TrackPic), M.Mpeg2Frame(type, i, i == 0, 3000 + 700 * (i % 3)));
			var snd = M.Klv(M.ElementKey(TrackSnd), new byte[1920 * 6]);
			cpOffsets.Add(stream);
			picLens.Add(pic.Length);
			cps.Add(U.Cat(pic, snd));
			stream += pic.Length + snd.Length;
		}
		var essence = U.Cat(cps);
		// index table: VBE, one slice (sound element after the variable size picture)
		var entries = new List<byte[]>();
		for (int i = 0; i < Frames; i++) {
			int type = Types[i % Types.Length];
			int flags = (type == 1 ? 0xc0 : type == 2 ? 0x20 : 0x30);
			int keyOffset = -(i % 5);
			long off = cpOffsets[i];
			int temporal = 0;
			if (ErrIndex && i == 2) { off += 7; flags = 0x30; }
			if (ErrIndex && i == 3) { temporal = 50; keyOffset = 10; }
			entries.Add(U.Cat(U.B(temporal & 0xff, keyOffset & 0xff, flags), U.BE64((ulong)off), U.BE32(picLens[i])));
		}
		var deltas = M.Batch(6, new[] { U.Cat(U.B(0, 0), U.BE32(0)), U.Cat(U.B(0, 1), U.BE32(0)) });
		var entryArray = M.Batch(15, entries);
		if (ErrIndex) entryArray = U.Cat(U.BE32(Frames + 2), U.BE32(15), U.Cat(entries));
		var index = M.Klv(M.IndexKey, U.Cat(M.Item(0x3c0a, M.Uid(500)), M.Item(0x3f0b, U.Rational(25, 1)), M.Item(0x3f0c, U.BE64(0)), M.Item(0x3f0d, U.BE64((ulong)Frames)),
			M.Item(0x3f05, U.BE32(0)), M.Item(0x3f06, U.BE32(2)), M.Item(0x3f07, U.BE32(1)), M.Item(0x3f08, U.B(1)), M.Item(0x3f0e, U.B(0)), M.Item(0x3f09, deltas), M.Item(0x3f0a, entryArray)));
		var md = Metadata();
		var fill = M.Fill(64);
		var ecs = new[] { M.ECMpegFrame, M.ECAES3Frame };
		int pack = M.PackSize(2);
		long hdrLen = pack + md.Length + fill.Length;
		long bodyPos = hdrLen, footerPos = bodyPos + pack + essence.Length;
		long hbc = md.Length + fill.Length, ibc = index.Length;
		var header = M.Pack(2, 4, 1, 0, 0, ErrPartitions ? footerPos + 3 : footerPos, ErrPartitions ? hbc + 100 : hbc, 0, 0, 0, 0, M.OP1a, ecs);
		var body = M.Pack(3, 4, 1, ErrPartitions ? bodyPos + 1000 : bodyPos, ErrPartitions ? 77 : 0, footerPos, 0, 0, 0, ErrPartitions ? 123 : 0, 1, M.OP1a, ecs);
		var footer = M.Pack(4, 4, 1, footerPos, bodyPos, footerPos, 0, ErrPartitions ? ibc - 10 : ibc, 2, 0, 0, M.OP1a, ecs);
		var rip = new List<long[]> { new long[] { 0, 0 }, new long[] { 1, bodyPos }, new long[] { 0, footerPos } };
		if (ErrPartitions) { rip.Add(new long[] { 1, bodyPos + pack + 100 }); rip.Add(new long[] { 5, 1L << 40 }); }
		return U.Cat(RunIn, header, md, fill, body, essence, footer, index, M.Rip(rip, ErrPartitions ? 8 : 0));
	}
}

public static class OpAtom
{
	public static byte[] Build()
	{
		const uint Track = 0x16010201;
		int samples = 48000 / 2;
		var sets = new List<byte[]>();
		var ecs = new[] { M.ECBWFClip };
		sets.Add(M.Set(0x2f, 1, M.Item(0x3b02, U.Timestamp()), M.Item(0x3b05, U.BE16(0x0103)), M.Item(0x3b06, M.Batch(16, new[] { M.Uid(2) })), M.Item(0x3b03, M.Uid(3)),
			M.Item(0x3b09, M.OPAtom), M.Item(0x3b0a, M.Batch(16, ecs)), M.Item(0x3b0b, M.Batch(16, new byte[0][]))));
		sets.Add(M.Set(0x30, 2, M.Item(0x3c09, M.Uid(100)), M.Item(0x3c01, U.U16("thozie")), M.Item(0x3c02, U.U16("make-mxf-testfiles")), M.Item(0x3c05, M.Uid(101)), M.Item(0x3c06, U.Timestamp())));
		sets.Add(M.Set(0x18, 3, M.Item(0x1901, M.Batch(16, new[] { M.Uid(10), M.Uid(20) })), M.Item(0x1902, M.Batch(16, new[] { M.Uid(4) }))));
		sets.Add(M.Set(0x23, 4, M.Item(0x2701, M.Umid(2)), M.Item(0x3f06, U.BE32(2)), M.Item(0x3f07, U.BE32(1))));
		sets.Add(M.Set(0x36, 10, M.Item(0x4401, M.Umid(1)), M.Item(0x4405, U.Timestamp()), M.Item(0x4404, U.Timestamp()), M.Item(0x4403, M.Batch(16, new[] { M.Uid(11) }))));
		sets.Add(M.Set(0x3b, 11, M.Item(0x4801, U.BE32(1)), M.Item(0x4804, U.BE32(0)), M.Item(0x4b01, U.Rational(48000, 1)), M.Item(0x4b02, U.BE64(0)), M.Item(0x4803, M.Uid(12))));
		sets.Add(M.Set(0x0f, 12, M.Item(0x0201, M.DDSound), M.Item(0x0202, U.BE64((ulong)samples)), M.Item(0x1001, M.Batch(16, new[] { M.Uid(13) }))));
		sets.Add(M.Set(0x11, 13, M.Item(0x0201, M.DDSound), M.Item(0x0202, U.BE64((ulong)samples)), M.Item(0x1201, U.BE64(0)), M.Item(0x1101, M.Umid(2)), M.Item(0x1102, U.BE32(1))));
		sets.Add(M.Set(0x37, 20, M.Item(0x4401, M.Umid(2)), M.Item(0x4405, U.Timestamp()), M.Item(0x4404, U.Timestamp()), M.Item(0x4403, M.Batch(16, new[] { M.Uid(21) })), M.Item(0x4701, M.Uid(30))));
		sets.Add(M.Set(0x3b, 21, M.Item(0x4801, U.BE32(1)), M.Item(0x4804, U.BE32(Track)), M.Item(0x4b01, U.Rational(48000, 1)), M.Item(0x4b02, U.BE64(0)), M.Item(0x4803, M.Uid(22))));
		sets.Add(M.Set(0x0f, 22, M.Item(0x0201, M.DDSound), M.Item(0x0202, U.BE64((ulong)samples)), M.Item(0x1001, M.Batch(16, new[] { M.Uid(23) }))));
		sets.Add(M.Set(0x11, 23, M.Item(0x0201, M.DDSound), M.Item(0x0202, U.BE64((ulong)samples)), M.Item(0x1201, U.BE64(0)), M.Item(0x1101, new byte[32]), M.Item(0x1102, U.BE32(0))));
		sets.Add(M.Set(0x48, 30, M.Item(0x3006, U.BE32(1)), M.Item(0x3001, U.Rational(48000, 1)), M.Item(0x3002, U.BE64((ulong)samples)), M.Item(0x3004, M.ECBWFClip), M.Item(0x3d03, U.Rational(48000, 1)),
			M.Item(0x3d02, U.B(1)), M.Item(0x3d07, U.BE32(2)), M.Item(0x3d01, U.BE32(16)), M.Item(0x3d0a, U.BE16(4)), M.Item(0x3d09, U.BE32(192000))));
		var md = U.Cat(M.Primer(), U.Cat(sets));
		var essence = M.Klv(M.ElementKey(Track), new byte[samples * 4]);
		var index = M.Klv(M.IndexKey, U.Cat(M.Item(0x3c0a, M.Uid(500)), M.Item(0x3f0b, U.Rational(48000, 1)), M.Item(0x3f0c, U.BE64(0)), M.Item(0x3f0d, U.BE64((ulong)samples)),
			M.Item(0x3f05, U.BE32(4)), M.Item(0x3f06, U.BE32(2)), M.Item(0x3f07, U.BE32(1))));
		int pack = M.PackSize(1);
		long bodyPos = pack + md.Length, footerPos = bodyPos + pack + essence.Length;
		var header = M.Pack(2, 4, 1, 0, 0, footerPos, md.Length, 0, 0, 0, 0, M.OPAtom, ecs);
		var body = M.Pack(3, 4, 1, bodyPos, 0, footerPos, 0, 0, 0, 0, 1, M.OPAtom, ecs);
		var footer = M.Pack(4, 4, 1, footerPos, bodyPos, footerPos, 0, index.Length, 2, 0, 0, M.OPAtom, ecs);
		return U.Cat(header, md, body, essence, footer, index, M.Rip(new[] { new long[] { 0, 0 }, new long[] { 1, bodyPos }, new long[] { 0, footerPos } }, 0));
	}
}

public static class Gen
{
	static void W(string dir, string name, byte[] data) { System.IO.File.WriteAllBytes(Path.Combine(dir, name), data); }

	public static void Write(string dir)
	{
		Directory.CreateDirectory(dir);
		var ok = new Op1a().Build();
		W(dir, "mxf_op1a_mpeg2_aes3.mxf", ok);
		W(dir, "mxf_op1a_runin.mxf", new Op1a { RunIn = U.Fill(1000, 0x20) }.Build());
		W(dir, "mxf_opatom_bwf.mxf", OpAtom.Build());
		W(dir, "mxf_errors_partitions.mxf", new Op1a { ErrPartitions = true }.Build());
		W(dir, "mxf_errors_metadata.mxf", new Op1a { ErrMetadata = true }.Build());
		W(dir, "mxf_errors_index.mxf", new Op1a { ErrIndex = true, Types = new[] { 1, 2, 3, 3, 2 } }.Build());

		var ecs = new[] { M.ECMpegFrame };
		var hp = M.Pack(2, 1, 1, 0, 0, 0, 0, 0, 0, 0, 0, M.OP1a, ecs);
		W(dir, "mxf_hostile_huge_ber.mxf", U.Cat(hp, M.Primer(), M.SetKey(0x2f), U.B(0x88, 0x7f, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff), U.Fill(1000, 0)));
		W(dir, "mxf_hostile_ber9.mxf", U.Cat(hp, M.Primer(), M.FillKey, U.B(0x89, 0, 0, 0, 0, 0, 0, 0, 0, 0x10), U.Fill(16, 0), M.Fill(100)));
		W(dir, "mxf_hostile_truncated_md.mxf", ok.Take(M.PackSize(2) + 2500).ToArray());

		var fills = new List<byte[]> { hp, M.Primer() };
		var f20 = M.Fill(20);
		for (int i = 0; i < 100000; i++) fills.Add(f20);
		W(dir, "mxf_hostile_fill100k.mxf", U.Cat(fills));

		// deep nesting and self references
		var deep = new List<byte[]> { hp, M.Primer() };
		deep.Add(M.Set(0x2f, 1, M.Item(0x3b03, M.Uid(3)), M.Item(0x3b09, M.OP1a)));
		deep.Add(M.Set(0x18, 3, M.Item(0x1901, M.Batch(16, new[] { M.Uid(20) }))));
		deep.Add(M.Set(0x37, 20, M.Item(0x4401, M.Umid(2)), M.Item(0x4403, M.Batch(16, new byte[0][])), M.Item(0x4701, M.Uid(1000))));
		for (int i = 0; i < 200; i++)
			deep.Add(M.Set(0x44, 1000 + i, M.Item(0x3001, U.Rational(25, 1)), M.Item(0x3f01, M.Batch(16, new[] { M.Uid(1001 + i) }))));
		for (int i = 0; i < 2000; i++)
			deep.Add(M.Set(0x0f, 5000 + i, M.Item(0x1001, M.Batch(16, new[] { M.Uid(5000 + i), M.Uid(5000 + (i + 1) % 2000) }))));
		W(dir, "mxf_hostile_deep.mxf", U.Cat(deep));

		// huge counts in batches and arrays
		var counts = U.Cat(hp, M.Klv(M.PrimerKey, U.Cat(U.BE32(0xFFFFFFFF), U.BE32(18), U.Fill(36, 1))),
			M.Set(0x2f, 1, M.Item(0x3b06, U.Cat(U.BE32(0xFFFFFFFF), U.BE32(16), M.Uid(2))), M.Item(0x3b0a, U.Cat(U.BE32(0x10000000), U.BE32(0x10000000)))),
			M.Klv(M.IndexKey, U.Cat(M.Item(0x3c0a, M.Uid(500)), M.Item(0x3f0b, U.Rational(25, 1)), M.Item(0x3f0d, U.BE64(0xFFFFFFFFFFFFFFFF)), M.Item(0x3f06, U.BE32(2)),
				M.Item(0x3f08, U.B(255)), M.Item(0x3f0e, U.B(255)), M.Item(0x3f09, U.Cat(U.BE32(0xFFFFFFFF), U.BE32(6), U.Fill(12, 0))), M.Item(0x3f0a, U.Cat(U.BE32(0xFFFFFFFF), U.BE32(0xFFFFFFFF), U.Fill(30, 0))))),
			M.Rip(new[] { new long[] { 0, 0 } }, 1000000));
		W(dir, "mxf_hostile_counts.mxf", counts);

		W(dir, "mxf_hostile_garbage.mxf", U.Cat(hp, U.Rnd(300000)));
		W(dir, "mxf_hostile_rip_only.mxf", U.Cat(M.PartitionKey(2, 4), U.B(0x10), U.Fill(16, 0xee), U.Rnd(5000),
			M.Rip(Enumerable.Range(0, 50).Select(i => new long[] { i, (long)i * 997 }), 0)));
	}
}
'@

Add-Type -TypeDefinition $source -Language CSharp
$full = [IO.Path]::GetFullPath($OutDir)
[Gen]::Write($full)
Get-ChildItem $full | Select-Object Name, Length | Format-Table -AutoSize
