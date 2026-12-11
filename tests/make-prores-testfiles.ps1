# Generates Apple ProRes and VC-3 (Avid DNxHD/DNxHR) test files with ffmpeg for the ProRes/VC-3 frame analysis of AVIMaster,
# in MOV, Matroska, MXF and AVI, plus defective variants (bytes of the first frame patched).
#
#   powershell -ExecutionPolicy Bypass -File tests\make-prores-testfiles.ps1 [-OutDir build\testfiles\prores]
#
#   pr_proxy.mov, pr_hq.mov    prores_ks profile 0/3 (pr_hq.mov with BT.709 colour)
#   pr_4444a.mov               prores_ks profile 4, 4:4:4 with alpha
#   pr_aw.mov                  prores_aw profile 2
#   pr_int.mov                 interlaced (+ildct, top field first): two field pictures per frame
#   pr_hq.mkv, .mxf, .avi      the same in other containers (Matroska: frames without frame size and 'icpf')
#   dnxhd_1235/1238/1243i.mov  DNxHD 1080p 10 bit, 1080p 8 bit, 1080i 8 bit
#   dnxhd_1237.mxf             DNxHD 1080p 8 bit 120 in MXF
#   dnxhd_1238.avi             DNxHD with FourCC 'AVdn' in AVI
#   dnxhr_hq.mov, dnxhr_444.mov, dnxhr_lb.mkv   DNxHR (Matroska: V_QUICKTIME)
#
# Defects (Errors/Warnings expected):
#   pr_bad_framesize.mov       frame_size of the first frame + 1
#   pr_bad_slices.mov          deprecated_number_of_slices of the first picture = 1
#   pr_bad_slicesum.mov        first slice size of the first picture + 1
#   pr_4444_as_apcn.mov        4:4:4 with alpha in an 'apcn' (ProRes 422) sample entry
#   dnx_bad_cid.mov            CID 1237 in a CID 1238 frame: other frame size
#   dnx_bad_height.mov         height 720 in a 1080p frame
#   dnx_no_eof.mov             end of frame marker of the first frame overwritten
param(
	[string]$OutDir = ''
)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
if (-not $OutDir) { $OutDir = Join-Path $root 'build\testfiles\prores' }
if (-not [IO.Path]::IsPathRooted($OutDir)) { $OutDir = Join-Path (Get-Location).Path $OutDir }
New-Item -ItemType Directory -Force $OutDir | Out-Null
if (-not (Get-Command ffmpeg -ErrorAction SilentlyContinue)) { throw 'ffmpeg not found' }

function Make([string]$name, [string[]]$args2) {
	$out = Join-Path $OutDir $name
	$a = @('-hide_banner', '-loglevel', 'error', '-y', '-f', 'lavfi', '-i', 'testsrc2=size=1920x1080:rate=25', '-t', '0.4') + $args2 + @($out)
	& ffmpeg @a
	if (-not (Test-Path $out) -or (Get-Item $out).Length -eq 0) { Write-Warning "$name not written" } else { $name }
}
function Remux([string]$src, [string]$name, [string[]]$args2) {
	$out = Join-Path $OutDir $name
	$a = @('-hide_banner', '-loglevel', 'error', '-y', '-i', (Join-Path $OutDir $src), '-c', 'copy') + $args2 + @($out)
	& ffmpeg @a
	if (-not (Test-Path $out) -or (Get-Item $out).Length -eq 0) { Write-Warning "$name not written" } else { $name }
}
function Find-Bytes([byte[]]$d, [byte[]]$pat) {
	for ($i = 0; $i -le $d.Length - $pat.Length; $i++) {
		$ok = $true
		for ($k = 0; $k -lt $pat.Length; $k++) { if ($d[$i + $k] -ne $pat[$k]) { $ok = $false; break } }
		if ($ok) { return $i }
	}
	return -1
}
function Get-BE16([byte[]]$d, [int]$o) { return ([int]$d[$o] -shl 8) -bor $d[$o + 1] }
function Get-BE32([byte[]]$d, [int]$o) { return ([long]$d[$o] -shl 24) -bor ([long]$d[$o + 1] -shl 16) -bor ([long]$d[$o + 2] -shl 8) -bor $d[$o + 3] }
function Set-BE16([byte[]]$d, [int]$o, [int]$v) { $d[$o] = ($v -shr 8) -band 255; $d[$o + 1] = $v -band 255 }
function Set-BE32([byte[]]$d, [int]$o, [long]$v) { for ($k = 0; $k -lt 4; $k++) { $d[$o + $k] = ($v -shr (24 - 8 * $k)) -band 255 } }
# copies $src to $name and lets $patch change the bytes; $patch gets the data and the offset of the first frame
function Patch([string]$src, [string]$name, [byte[]]$pat, [scriptblock]$patch) {
	$d = [IO.File]::ReadAllBytes((Join-Path $OutDir $src))
	$o = Find-Bytes $d $pat
	if ($o -lt 0) { Write-Warning "$name : frame not found in $src"; return }
	& $patch $d $o
	[IO.File]::WriteAllBytes((Join-Path $OutDir $name), $d)
	$name
}

$p10 = @('-pix_fmt', 'yuv422p10le')
Make 'pr_proxy.mov' (@('-c:v', 'prores_ks', '-profile:v', '0') + $p10)
Make 'pr_hq.mov' (@('-c:v', 'prores_ks', '-profile:v', '3', '-color_primaries', 'bt709', '-color_trc', 'bt709', '-colorspace', 'bt709') + $p10)
Make 'pr_4444a.mov' @('-c:v', 'prores_ks', '-profile:v', '4', '-pix_fmt', 'yuva444p10le')
Make 'pr_aw.mov' (@('-c:v', 'prores_aw', '-profile:v', '2') + $p10)
Make 'pr_int.mov' (@('-c:v', 'prores_ks', '-profile:v', '2', '-flags', '+ildct', '-vf', 'setfield=tff') + $p10)
foreach ($c in 'mkv', 'mxf', 'avi') { Make "pr_hq.$c" (@('-c:v', 'prores_ks', '-profile:v', '3') + $p10) }
Make 'dnxhd_1235.mov' @('-c:v', 'dnxhd', '-b:v', '185M', '-pix_fmt', 'yuv422p10le')
Make 'dnxhd_1238.mov' @('-c:v', 'dnxhd', '-b:v', '185M', '-pix_fmt', 'yuv422p')
Make 'dnxhd_1243i.mov' @('-c:v', 'dnxhd', '-b:v', '185M', '-pix_fmt', 'yuv422p', '-flags', '+ildct', '-vf', 'setfield=tff')
Make 'dnxhd_1237.mxf' @('-c:v', 'dnxhd', '-b:v', '120M', '-pix_fmt', 'yuv422p')
Make 'dnxhr_hq.mov' @('-c:v', 'dnxhd', '-profile:v', 'dnxhr_hq', '-pix_fmt', 'yuv422p')
Make 'dnxhr_444.mov' @('-c:v', 'dnxhd', '-profile:v', 'dnxhr_444', '-pix_fmt', 'yuv444p10le')
Make 'dnxhr_lb.mkv' @('-c:v', 'dnxhd', '-profile:v', 'dnxhr_lb', '-pix_fmt', 'yuv422p')
Make 'dnxhd_1238.avi' @('-c:v', 'dnxhd', '-b:v', '185M', '-pix_fmt', 'yuv422p', '-tag:v', 'AVdn')

# defects
$icpf = [byte[]][char[]]'icpf'
Patch 'pr_hq.mov' 'pr_bad_framesize.mov' $icpf { param($d, $o) Set-BE32 $d ($o - 4) ((Get-BE32 $d ($o - 4)) + 1) }
Patch 'pr_hq.mov' 'pr_bad_slices.mov' $icpf { param($d, $o) $pic = $o + 4 + (Get-BE16 $d ($o + 4)); Set-BE16 $d ($pic + 5) 1 }
Patch 'pr_hq.mov' 'pr_bad_slicesum.mov' $icpf { param($d, $o) $pic = $o + 4 + (Get-BE16 $d ($o + 4)); $t = $pic + ($d[$pic] -shr 3); Set-BE16 $d $t ((Get-BE16 $d $t) + 1) }
Remux 'pr_4444a.mov' 'pr_4444_as_apcn.mov' @('-tag:v', 'apcn')
$vc3 = [byte[]](0, 0, 2, 0x80, 1)
Patch 'dnxhd_1238.mov' 'dnx_bad_cid.mov' $vc3 { param($d, $o) Set-BE32 $d ($o + 0x28) 1237 }
Patch 'dnxhd_1238.mov' 'dnx_bad_height.mov' $vc3 { param($d, $o) Set-BE16 $d ($o + 0x18) 720 }
Patch 'dnxhd_1238.mov' 'dnx_no_eof.mov' $vc3 { param($d, $o) Set-BE32 $d ($o + 917504 - 4) 0 }
