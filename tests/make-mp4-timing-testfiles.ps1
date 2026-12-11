# Generates defective variants of an H.264 MP4 of the ffprobe corpus for the composition time checks of AVIMaster
# (composition times against the picture order count of the bitstream, edit list against the reorder delay,
# max_num_reorder_frames). Needs mp4_h264_aac.mp4 from make-ffprobe-corpus.ps1 (High profile, B-pyramid, 'ctts'
# offsets 1024/2560/1024/0/512/..., edit list media time 1024) and a built AVIMasterCL.exe.
#
#   powershell -ExecutionPolicy Bypass -File tests\make-mp4-timing-testfiles.ps1 -Exe Release64\AVIMasterCL.exe
#              [-Src build\cmp\corpus\mp4_h264_aac.mp4] [-SrcHevc build\cmp\corpus\mp4_hevc_aac.mp4] [-OutDir build\testfiles\timing]
#
#   timing_ctts_order.mp4     'ctts' offsets of samples 2 and 3 swapped: the composition order differs from the POC order
#   timing_ctts_same.mp4      sample 4 gets the composition time of sample 3: two pictures with the same composition time
#   timing_no_ctts.mp4        'ctts' renamed to 'free': B-frames without composition offsets
#   timing_elst_zero.mp4      edit list of the video track starts at media time 0 instead of the reorder delay (80 ms)
#   timing_reorder_over.mp4   max_num_reorder_frames 2 -> 1 in the SPS of the 'avcC' (the stream reorders 2 pictures)
#   timing_fps_stts.mp4       'stts' delta 512 -> 500: the sample durations give 25.6 fps, the VUI timing 25 fps
#   timing_vfr.mp4            every fifth frame dropped and encoded with -fps_mode vfr: variable sample durations (needs ffmpeg)
#
# From the HEVC MP4 of the corpus (mp4_hevc_aac.mp4, -SrcHevc; 'moov' after 'mdat', 'sdtp' written by ffmpeg):
#   timing_sdtp.mp4           'sdtp': the P picture of sample 2 marked as disposable, the B picture of sample 3 as independent
#   timing_groups_ok.mp4      'sgpd'/'sbgp' 'sync' (IDR_N_LP, as x265 writes it) and 'rap ' for sample 1 added to the video 'stbl': no alert
#   timing_groups_bad.mp4     'sync' entry with NAL unit type 21 (CRA) for the IDR, 'rap ' for samples 1-2, 'roll' for sample 3
param(
	[Parameter(Mandatory = $true)][string]$Exe,
	[string]$Src = '',
	[string]$SrcHevc = '',
	[string]$OutDir = ''
)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
if (-not $Src) { $Src = Join-Path $root 'build\cmp\corpus\mp4_h264_aac.mp4' }
if (-not $SrcHevc) { $SrcHevc = Join-Path $root 'build\cmp\corpus\mp4_hevc_aac.mp4' }
if (-not $OutDir) { $OutDir = Join-Path $root 'build\testfiles\timing' }
function Get-FullPath([string]$p) { if ([IO.Path]::IsPathRooted($p)) { return [IO.Path]::GetFullPath($p) }; return [IO.Path]::GetFullPath((Join-Path (Get-Location).Path $p)) }
$Src = Get-FullPath $Src
$SrcHevc = Get-FullPath $SrcHevc
$OutDir = Get-FullPath $OutDir
$Exe = Get-FullPath $Exe
New-Item -ItemType Directory -Force $OutDir | Out-Null
$orig = [IO.File]::ReadAllBytes($Src)

function Find-All([byte[]]$b, [string]$fcc) {
	$t = [Text.Encoding]::ASCII.GetBytes($fcc); $r = @()
	for ($i = 4; $i -le $b.Length - 4; $i++) {
		if ($b[$i] -eq $t[0] -and $b[$i + 1] -eq $t[1] -and $b[$i + 2] -eq $t[2] -and $b[$i + 3] -eq $t[3]) { $r += ($i - 4) }
	}
	return $r
}
function Get-U32([byte[]]$b, [int]$p) { return ([uint32]$b[$p] -shl 24) -bor ([uint32]$b[$p + 1] -shl 16) -bor ([uint32]$b[$p + 2] -shl 8) -bor [uint32]$b[$p + 3] }
function Set-U32([byte[]]$b, [int]$p, [uint32]$v) { $b[$p] = [byte](($v -shr 24) -band 255); $b[$p + 1] = [byte](($v -shr 16) -band 255); $b[$p + 2] = [byte](($v -shr 8) -band 255); $b[$p + 3] = [byte]($v -band 255) }
function Save([byte[]]$b, [string]$name) { [IO.File]::WriteAllBytes((Join-Path $OutDir $name), $b); $name }

$ctts = (Find-All $orig 'ctts')[0]
$e = $ctts + 16 # first entry: sample count, offset

$b = $orig.Clone(); $o2 = Get-U32 $b ($e + 12); $o3 = Get-U32 $b ($e + 20); Set-U32 $b ($e + 12) $o3; Set-U32 $b ($e + 20) $o2
Save $b 'timing_ctts_order.mp4'

$b = $orig.Clone(); Set-U32 $b ($e + 28) ((Get-U32 $b ($e + 28)) + 512)
Save $b 'timing_ctts_same.mp4'

$b = $orig.Clone(); [Text.Encoding]::ASCII.GetBytes('free').CopyTo($b, $ctts + 4)
Save $b 'timing_no_ctts.mp4'

$b = $orig.Clone()
foreach ($p in (Find-All $b 'elst')) { if ((Get-U32 $b ($p + 20)) -eq 1024) { Set-U32 $b ($p + 20) 0 } }
Save $b 'timing_elst_zero.mp4'

# max_num_reorder_frames is ue(v) 011 (2); 010 (1) has the same length. The bit is found by flipping the bits of the
# SPS from its end and asking AVIMaster which variant reads "max_num_reorder_frames 1" with everything else unchanged.
$avcc = (Find-All $orig 'avcC')[0]
$spsLen = ([int]$orig[$avcc + 14] -shl 8) -bor $orig[$avcc + 15]
$sps = $avcc + 16
$tmp = Join-Path $OutDir 'probe.tmp.mp4'
$found = $false
for ($byte = $sps + $spsLen - 1; $byte -gt $sps + 4 -and -not $found; $byte--) {
	for ($bit = 0; $bit -lt 8 -and -not $found; $bit++) {
		$b = $orig.Clone(); $b[$byte] = $b[$byte] -bxor (1 -shl $bit)
		[IO.File]::WriteAllBytes($tmp, $b)
		$o = & $Exe -v3 $tmp 2>&1 | Out-String
		if ($o -match 'max_num_reorder_frames 1 .*max_dec_frame_buffering 4') { Save $b 'timing_reorder_over.mp4'; $found = $true }
	}
}
Remove-Item $tmp -ErrorAction SilentlyContinue
if (-not $found) { Write-Warning 'max_num_reorder_frames not found in the SPS, timing_reorder_over.mp4 not written' }

$b = $orig.Clone(); $stts = (Find-All $b 'stts')[0]; Set-U32 $b ($stts + 20) 500
Save $b 'timing_fps_stts.mp4'

if (Get-Command ffmpeg -ErrorAction SilentlyContinue) {
	$vfr = Join-Path $OutDir 'timing_vfr.mp4'
	& ffmpeg -hide_banner -loglevel error -y -i $Src -vf "select='not(eq(mod(n\,5)\,4))'" -fps_mode vfr -c:v libx264 -preset veryfast -an $vfr
	'timing_vfr.mp4'
} else { Write-Warning 'ffmpeg not found, timing_vfr.mp4 not written' }

# --- HEVC: 'sdtp' and sample groups ---
$hevc = [IO.File]::ReadAllBytes($SrcHevc)
$sdtp = (Find-All $hevc 'sdtp')[0]
$b = $hevc.Clone()
$b[$sdtp + 12 + 1] = [byte]($b[$sdtp + 12 + 1] -bor 0x08)                 # sample 2: sample_is_depended_on 2 (disposable)
$b[$sdtp + 12 + 2] = [byte](($b[$sdtp + 12 + 2] -band 0xCF) -bor 0x20)    # sample 3: sample_depends_on 2 (independent)
Save $b 'timing_sdtp.mp4'

function New-Box([string]$fcc, [byte[]]$payload) {
	$r = New-Object byte[] (8 + $payload.Length); Set-U32 $r 0 ([uint32]$r.Length)
	[Text.Encoding]::ASCII.GetBytes($fcc).CopyTo($r, 4); $payload.CopyTo($r, 8); return ,$r
}
function U32Bytes([uint32[]]$v) { $r = New-Object byte[] (4 * $v.Length); for ($i = 0; $i -lt $v.Length; $i++) { Set-U32 $r (4 * $i) $v[$i] }; return ,$r }
function Fcc([string]$f) { return Get-U32 ([Text.Encoding]::ASCII.GetBytes($f)) 0 }
# sgpd version 1 (default_length) with one entry, sbgp version 0 with (sample count, index) pairs
function New-Sgpd([string]$type, [byte[]]$entry) { return ,(New-Box 'sgpd' ((U32Bytes @(0x01000000, (Fcc $type), [uint32]$entry.Length, 1)) + $entry)) }
function New-Sbgp([string]$type, [uint32[]]$map) { return ,(New-Box 'sbgp' (U32Bytes (@(0, (Fcc $type), [uint32]($map.Length / 2)) + $map))) }
# insert boxes at the end of the first 'stbl' (video track); 'moov' must follow 'mdat' (no chunk offsets to fix)
function Add-ToStbl([byte[]]$src, [byte[]]$boxes) {
	$stbl = (Find-All $src 'stbl')[0]
	if ((Find-All $src 'moov')[0] -lt (Find-All $src 'mdat')[0]) { throw "'moov' before 'mdat': chunk offsets would have to be fixed" }
	$end = $stbl + (Get-U32 $src $stbl)
	$r = New-Object byte[] ($src.Length + $boxes.Length)
	[Array]::Copy($src, 0, $r, 0, $end); $boxes.CopyTo($r, $end); [Array]::Copy($src, $end, $r, $end + $boxes.Length, $src.Length - $end)
	foreach ($f in 'moov', 'trak', 'mdia', 'minf', 'stbl') { # enclosing boxes grow
		foreach ($q in (Find-All $src $f)) { if ($q -le $stbl -and $q + (Get-U32 $src $q) -ge $end) { Set-U32 $r $q ((Get-U32 $src $q) + $boxes.Length) } }
	}
	return ,$r
}
$ok = (New-Sgpd 'sync' @([byte]20)) + (New-Sbgp 'sync' @(1, 1)) + (New-Sgpd 'rap ' @([byte]0x80)) + (New-Sbgp 'rap ' @(1, 1))
Save (Add-ToStbl $hevc $ok) 'timing_groups_ok.mp4'
$bad = (New-Sgpd 'sync' @([byte]21)) + (New-Sbgp 'sync' @(1, 1)) + (New-Sgpd 'rap ' @([byte]0x80)) + (New-Sbgp 'rap ' @(2, 1)) `
	+ (New-Sgpd 'roll' @([byte]0xFF, [byte]0xFF)) + (New-Sbgp 'roll' @(2, 0, 1, 1))
Save (Add-ToStbl $hevc $bad) 'timing_groups_bad.mp4'