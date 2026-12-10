# Generates a corpus of short, really encoded media files with ffmpeg (test pattern + sine tone),
# covering the container x codec combinations AVIMaster understands. Used by compare-ffprobe.ps1
# to compare AVIMaster's analysis with ffprobe's.
#
#   powershell -ExecutionPolicy Bypass -File tests\make-ffprobe-corpus.ps1 -FFmpegDir <dir with ffmpeg.exe> [-OutDir build\cmp\corpus]

param(
	[Parameter(Mandatory = $true)][string]$FFmpegDir,
	[string]$OutDir = '',
	[double]$Seconds = 2
)

$ffmpeg = Join-Path $FFmpegDir 'ffmpeg.exe'
if (-not $OutDir) { $OutDir = Join-Path (Split-Path -Parent $MyInvocation.MyCommand.Path) '..\build\cmp\corpus' }
$dir = [IO.Path]::GetFullPath($OutDir)
New-Item -ItemType Directory -Force $dir | Out-Null

# video sources
$V   = @('-f', 'lavfi', '-i', 'testsrc2=size=320x240:rate=25')
$V30 = @('-f', 'lavfi', '-i', 'testsrc2=size=352x288:rate=30000/1001')
$V50 = @('-f', 'lavfi', '-i', 'testsrc2=size=640x360:rate=50')
$VPAL = @('-f', 'lavfi', '-i', 'testsrc2=size=720x576:rate=25')
$VHD = @('-f', 'lavfi', '-i', 'testsrc2=size=1280x720:rate=25')
# audio sources
$A   = @('-f', 'lavfi', '-i', 'sine=frequency=440:sample_rate=48000', '-ac', '2')
$A44 = @('-f', 'lavfi', '-i', 'sine=frequency=440:sample_rate=44100', '-ac', '2')
$A1  = @('-f', 'lavfi', '-i', 'sine=frequency=440:sample_rate=48000', '-ac', '1')
$A6  = @('-f', 'lavfi', '-i', 'sine=frequency=440:sample_rate=48000', '-ac', '6')

$x264 = @('-c:v', 'libx264', '-preset', 'veryfast')
$x265 = @('-c:v', 'libx265', '-preset', 'ultrafast', '-x265-params', 'log-level=error')
$av1  = @('-c:v', 'libsvtav1', '-preset', '12', '-svtav1-params', 'log-level=1')
$vp9  = @('-c:v', 'libvpx-vp9', '-deadline', 'realtime', '-cpu-used', '8')
$vp8  = @('-c:v', 'libvpx', '-deadline', 'realtime', '-cpu-used', '8')

# name, inputs, codec/format arguments
$jobs = @(
	# ---- MP4 ----
	@('mp4_h264_aac.mp4',         ($V + $A),   ($x264 + @('-c:a', 'aac'))),
	@('mp4_h264_nobf_aac44.mp4',  ($V30 + $A44), ($x264 + @('-bf', '0', '-c:a', 'aac'))),
	@('mp4_h264_ac3_51.mp4',      ($V + $A6),  ($x264 + @('-c:a', 'ac3'))),
	@('mp4_h264_eac3.mp4',        ($V + $A),   ($x264 + @('-c:a', 'eac3'))),
	@('mp4_hevc_aac.mp4',         ($V + $A),   ($x265 + @('-tag:v', 'hvc1', '-c:a', 'aac'))),
	@('mp4_hevc10_aac.mp4',       ($V50 + $A), ($x265 + @('-pix_fmt', 'yuv420p10le', '-c:a', 'aac'))),
	@('mp4_av1_opus.mp4',         ($V + $A),   ($av1 + @('-c:a', 'libopus'))),
	@('mp4_vp9_opus.mp4',         ($V + $A),   ($vp9 + @('-c:a', 'libopus'))),
	@('mp4_mpeg4_mp3.mp4',        ($V + $A44), @('-c:v', 'mpeg4', '-bf', '2', '-c:a', 'libmp3lame')),
	@('mp4_mpeg2_mp2.mp4',        ($V + $A),   @('-c:v', 'mpeg2video', '-c:a', 'mp2')),
	@('mp4_h264_flac.mp4',        ($V + $A),   ($x264 + @('-c:a', 'flac'))),
	@('mp4_h264_alac.m4v',        ($V + $A),   ($x264 + @('-c:a', 'alac'))),
	@('mp4_aac_only.m4a',         $A,          @('-c:a', 'aac')),
	@('mp4_h264_aac_frag.mp4',    ($V + $A),   ($x264 + @('-c:a', 'aac', '-movflags', 'frag_keyframe+empty_moov'))),
	@('mp4_h264_aac_faststart.mp4', ($V + $A), ($x264 + @('-c:a', 'aac', '-movflags', 'faststart'))),
	# ---- MOV ----
	@('mov_h264_pcm16.mov',       ($V + $A),   ($x264 + @('-c:a', 'pcm_s16le'))),
	@('mov_prores_pcm24.mov',     ($V + $A),   @('-c:v', 'prores_ks', '-profile:v', '2', '-c:a', 'pcm_s24le')),
	@('mov_mjpeg_alac.mov',       ($V + $A),   @('-c:v', 'mjpeg', '-c:a', 'alac')),
	@('mov_dnxhd_pcm.mov',        ($VHD + $A), @('-c:v', 'dnxhd', '-b:v', '90M', '-pix_fmt', 'yuv422p', '-c:a', 'pcm_s16le')),
	@('mov_hevc_aac.mov',         ($V + $A),   ($x265 + @('-tag:v', 'hvc1', '-c:a', 'aac'))),
	# ---- Matroska / WebM ----
	@('mkv_h264_aac.mkv',         ($V + $A),   ($x264 + @('-c:a', 'aac'))),
	@('mkv_h264_interlaced_ac3.mkv', ($VPAL + $A), ($x264 + @('-flags', '+ildct+ilme', '-x264-params', 'tff=1', '-c:a', 'ac3'))),
	@('mkv_hevc_ac3_51.mkv',      ($V + $A6),  ($x265 + @('-c:a', 'ac3'))),
	@('mkv_mpeg2_mp2.mkv',        ($V + $A),   @('-c:v', 'mpeg2video', '-c:a', 'mp2')),
	@('mkv_h264_dts.mkv',         ($V + $A),   ($x264 + @('-c:a', 'dca', '-strict', '-2'))),
	@('mkv_h264_flac.mkv',        ($V + $A),   ($x264 + @('-c:a', 'flac'))),
	@('mkv_h264_truehd.mkv',      ($V + $A),   ($x264 + @('-c:a', 'truehd', '-strict', '-2'))),
	@('mkv_mpeg4_mp3.mkv',        ($V + $A44), @('-c:v', 'mpeg4', '-c:a', 'libmp3lame')),
	@('mkv_theora_vorbis.mkv',    ($V + $A),   @('-c:v', 'libtheora', '-c:a', 'libvorbis')),
	@('mkv_av1_opus.mkv',         ($V + $A),   ($av1 + @('-c:a', 'libopus'))),
	@('mkv_h264_eac3.mkv',        ($V + $A),   ($x264 + @('-c:a', 'eac3'))),
	@('webm_vp8_vorbis.webm',     ($V + $A),   ($vp8 + @('-c:a', 'libvorbis'))),
	@('webm_vp9_opus.webm',       ($V30 + $A), ($vp9 + @('-c:a', 'libopus'))),
	@('webm_av1_opus.webm',       ($V + $A1),  ($av1 + @('-c:a', 'libopus'))),
	# ---- AVI ----
	@('avi_xvid_mp3.avi',         ($V + $A44), @('-c:v', 'libxvid', '-c:a', 'libmp3lame')),
	@('avi_mpeg4_bf_mp3.avi',     ($V + $A44), @('-c:v', 'mpeg4', '-bf', '2', '-vtag', 'XVID', '-c:a', 'libmp3lame')),
	@('avi_h264_ac3.avi',         ($V + $A),   ($x264 + @('-bf', '0', '-c:a', 'ac3'))),
	@('avi_mjpeg_pcm.avi',        ($V + $A),   @('-c:v', 'mjpeg', '-c:a', 'pcm_s16le')),
	@('avi_dv_pcm.avi',           ($VPAL + $A), @('-c:v', 'dvvideo', '-pix_fmt', 'yuv420p', '-c:a', 'pcm_s16le')),
	@('avi_mpeg2_mp2.avi',        ($V + $A),   @('-c:v', 'mpeg2video', '-c:a', 'mp2')),
	@('avi_msmpeg4_mp3.avi',      ($V + $A44), @('-c:v', 'msmpeg4', '-c:a', 'libmp3lame')),
	# ---- MPEG-TS ----
	@('ts_h264_aac.ts',           ($V + $A),   ($x264 + @('-c:a', 'aac'))),
	@('ts_hevc_ac3.ts',           ($V + $A),   ($x265 + @('-c:a', 'ac3'))),
	@('ts_mpeg2_mp2.ts',          ($VPAL + $A), @('-c:v', 'mpeg2video', '-c:a', 'mp2')),
	@('ts_h264_eac3.ts',          ($V + $A),   ($x264 + @('-c:a', 'eac3'))),
	@('ts_h264_mp3.ts',           ($V + $A44), ($x264 + @('-c:a', 'libmp3lame'))),
	@('ts_h264_dts.ts',           ($V + $A),   ($x264 + @('-c:a', 'dca', '-strict', '-2'))),
	@('ts_h264_opus.ts',          ($V + $A),   ($x264 + @('-c:a', 'libopus'))),
	@('ts_h264_interlaced_aac.ts', ($VPAL + $A), ($x264 + @('-flags', '+ildct+ilme', '-x264-params', 'tff=1', '-c:a', 'aac'))),
	@('m2ts_h264_ac3.m2ts',       ($V + $A),   ($x264 + @('-c:a', 'ac3'))),
	# ---- MPEG-PS ----
	@('ps_mpeg2_ac3.vob',         ($VPAL + $A), @('-c:v', 'mpeg2video', '-c:a', 'ac3', '-f', 'vob')),
	@('ps_mpeg2_mp2.mpg',         ($VPAL + $A), @('-c:v', 'mpeg2video', '-c:a', 'mp2', '-f', 'vob')),
	@('ps_mpeg1_mp2.mpg',         ($V + $A44), @('-c:v', 'mpeg1video', '-c:a', 'mp2', '-f', 'mpeg')),
	@('ps_mpeg2_lpcm.vob',        ($VPAL + $A), @('-c:v', 'mpeg2video', '-c:a', 'pcm_dvd', '-f', 'dvd')),
	@('ps_h264_ac3.vob',          ($V + $A),   ($x264 + @('-c:a', 'ac3', '-f', 'vob'))),
	# ---- FLV ----
	@('flv_h264_aac.flv',         ($V + $A44), ($x264 + @('-c:a', 'aac'))),
	@('flv_flv1_mp3.flv',         ($V + $A44), @('-c:v', 'flv', '-c:a', 'libmp3lame')),
	@('flv_hevc_aac.flv',         ($V + $A44), ($x265 + @('-c:a', 'aac'))),
	# ---- ASF ----
	@('asf_wmv2_wma.wmv',         ($V + $A44), @('-c:v', 'wmv2', '-c:a', 'wmav2')),
	@('asf_msmpeg4_wma.asf',      ($V + $A44), @('-c:v', 'msmpeg4', '-c:a', 'wmav2')),
	# ---- Ogg ----
	@('ogg_theora_vorbis.ogv',    ($V + $A),   @('-c:v', 'libtheora', '-c:a', 'libvorbis')),
	@('ogg_opus.opus',            $A,          @('-c:a', 'libopus')),
	@('ogg_vorbis.ogg',           $A44,        @('-c:a', 'libvorbis')),
	@('ogg_flac.oga',             $A,          @('-c:a', 'flac')),
	# ---- MXF ----
	@('mxf_mpeg2_pcm.mxf',        ($VPAL + $A), @('-c:v', 'mpeg2video', '-b:v', '20M', '-pix_fmt', 'yuv422p', '-c:a', 'pcm_s16le', '-ac', '1')),
	@('mxf_dnxhd_pcm.mxf',        ($VHD + $A), @('-c:v', 'dnxhd', '-b:v', '90M', '-pix_fmt', 'yuv422p', '-c:a', 'pcm_s24le', '-ac', '1')),
	@('mxf_dv_pcm.mxf',           ($VPAL + $A), @('-c:v', 'dvvideo', '-pix_fmt', 'yuv420p', '-c:a', 'pcm_s16le', '-ac', '1')),
	@('mxf_h264_pcm.mxf',         ($V + $A),   ($x264 + @('-c:a', 'pcm_s16le', '-ac', '1'))),
	# ---- WAV / AIFF ----
	@('wav_pcm16.wav',            $A,          @('-c:a', 'pcm_s16le')),
	@('wav_pcm24_51.wav',         $A6,         @('-c:a', 'pcm_s24le')),
	@('wav_mp3.wav',              $A44,        @('-c:a', 'libmp3lame')),
	@('aiff_pcm16.aiff',          $A,          @('-c:a', 'pcm_s16be')),
	# ---- raw elementary streams ----
	@('es_h264.h264',             $V,          $x264),
	@('es_hevc.hevc',             $V,          $x265),
	@('es_mpeg2.m2v',             $V,          @('-c:v', 'mpeg2video')),
	@('es_mpeg1.m1v',             $V,          @('-c:v', 'mpeg1video', '-f', 'mpeg1video')),
	@('es_mpeg4.m4v',             $V,          @('-c:v', 'mpeg4', '-f', 'm4v')),
	@('es_vp8.ivf',               $V,          $vp8),
	@('es_vp9.ivf',               $V,          $vp9),
	@('es_av1.ivf',               $V,          $av1),
	@('es_av1.obu',               $V,          ($av1 + @('-f', 'obu'))),
	@('es_aac.aac',               $A,          @('-c:a', 'aac')),
	@('es_mp3.mp3',               $A44,        @('-c:a', 'libmp3lame')),
	@('es_mp2.mp2',               $A,          @('-c:a', 'mp2')),
	@('es_ac3.ac3',               $A6,         @('-c:a', 'ac3')),
	@('es_eac3.eac3',             $A,          @('-c:a', 'eac3')),
	@('es_dts.dts',               $A,          @('-c:a', 'dca', '-strict', '-2')),
	@('es_flac.flac',             $A,          @('-c:a', 'flac'))
)

$ok = 0; $fail = 0
foreach ($j in $jobs) {
	$name, $inputs, $codec = $j
	$out = Join-Path $dir $name
	$ffargs = @('-v', 'error', '-y') + $inputs + @('-t', "$Seconds") + $codec + @($out)
	& $ffmpeg @ffargs 2>&1 | ForEach-Object { "  $name : $_" }
	if ($LASTEXITCODE -eq 0 -and (Test-Path $out)) { $ok++ } else { $fail++; Write-Host "FAILED: $name" }
}
"Generated $ok files in $dir ($fail failed)"
