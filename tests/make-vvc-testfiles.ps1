# Generates H.266/VVC elementary streams with libvvenc (ffmpeg with --enable-libvvenc) for the VVC picture header,
# slice header, PPS and APS analysis of AVIMaster, plus a defective variant.
#
#   powershell -ExecutionPolicy Bypass -File tests\make-vvc-testfiles.ps1 [-OutDir build\testfiles\vvc]
#
#   vvc_default.266   preset faster, B pyramid with RASL/RADL, ALF/CCALF with APS
#   vvc_idr.266       DecodingRefreshType=idr, IntraPeriod=8: closed GOPs
#   vvc_noalf.266     ALF=0, CCALF=0: no APS
#   vvc_rpr.266       RPR=1: sps_ref_pic_resampling_enabled_flag 1
#   vvc_slower.266    preset slower: affine, LFNST, more ALF APS
#   vvc_tiles.266     1920x1080, Tiles=2x2: PPS with tiles and one rectangular slice
#   vvc_wpp.266       WaveFrontSynchro=1
#   vvc_no_aps.266    vvc_default.266 without its APS NAL units: the ALF references of the pictures are missing
#
# The slice types can be compared with: ffmpeg -i x.266 -c copy -bsf:v trace_headers -f null - 2>&1 | findstr sh_slice_type
param(
	[string]$OutDir = ''
)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
if (-not $OutDir) { $OutDir = Join-Path $root 'build\testfiles\vvc' }
if (-not [IO.Path]::IsPathRooted($OutDir)) { $OutDir = Join-Path (Get-Location).Path $OutDir }
New-Item -ItemType Directory -Force $OutDir | Out-Null
if (-not (Get-Command ffmpeg -ErrorAction SilentlyContinue)) { throw 'ffmpeg not found' }

function Encode([string]$name, [string]$size, [string]$preset, [string]$params) {
	$out = Join-Path $OutDir $name
	$a = @('-hide_banner', '-loglevel', 'error', '-y', '-f', 'lavfi', '-i', "testsrc2=size=$($size):rate=25", '-t', '1', '-pix_fmt', 'yuv420p10le', '-c:v', 'libvvenc', '-preset', $preset)
	if ($params) { $a += @('-vvenc-params', $params) }
	& ffmpeg @a $out
	if (-not (Test-Path $out) -or (Get-Item $out).Length -eq 0) { Write-Warning "$name not written (libvvenc missing or option not supported)" } else { $name }
}
Encode 'vvc_default.266' '640x352' 'faster' ''
Encode 'vvc_idr.266' '640x352' 'faster' 'DecodingRefreshType=idr:IntraPeriod=8'
Encode 'vvc_noalf.266' '640x352' 'faster' 'ALF=0:CCALF=0'
Encode 'vvc_rpr.266' '640x352' 'faster' 'RPR=1'
Encode 'vvc_slower.266' '640x352' 'slower' ''
Encode 'vvc_tiles.266' '1920x1080' 'faster' 'Tiles=2x2:level=5.1'
Encode 'vvc_wpp.266' '640x352' 'faster' 'WaveFrontSynchro=1'

# remove the APS NAL units (nal_unit_type 17/18: second header byte >> 3) from the Annex B stream
$src = Join-Path $OutDir 'vvc_default.266'
if (Test-Path $src) {
	$b = [IO.File]::ReadAllBytes($src)
	$starts = New-Object System.Collections.Generic.List[int]
	for ($i = 0; $i + 2 -lt $b.Length; $i++) { if ($b[$i] -eq 0 -and $b[$i + 1] -eq 0 -and $b[$i + 2] -eq 1) { $starts.Add($i); $i += 2 } }
	$ms = New-Object IO.MemoryStream
	for ($k = 0; $k -lt $starts.Count; $k++) {
		$s = $starts[$k]; $e = if ($k + 1 -lt $starts.Count) { $starts[$k + 1] } else { $b.Length }
		if ($k + 1 -lt $starts.Count -and $e -gt 0 -and $b[$e - 1] -eq 0) { $e-- } # 4 byte start code of the next NAL unit
		$t = if ($s + 4 -lt $b.Length) { $b[$s + 4] -shr 3 } else { 0 }
		if ($t -ne 17 -and $t -ne 18) { if ($k -gt 0 -or $s -gt 0) { $ms.WriteByte(0) }; $ms.Write($b, $s, $e - $s) }
	}
	[IO.File]::WriteAllBytes((Join-Path $OutDir 'vvc_no_aps.266'), $ms.ToArray())
	'vvc_no_aps.266'
}
