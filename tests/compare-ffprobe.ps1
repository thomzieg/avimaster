# Compares AVIMaster's analysis with ffprobe's for every file of a corpus (see make-ffprobe-corpus.ps1).
# For each stream ffprobe reports, the values it determined (dimensions, frame rate, frame count,
# sample rate, channels) are looked up in AVIMaster's output. Every value AVIMaster does not show,
# and every warning/error AVIMaster prints for these (valid) files, ends up in the report.
#
#   powershell -ExecutionPolicy Bypass -File tests\compare-ffprobe.ps1 -Exe <AVIMasterCL.exe> -FFmpegDir <dir with ffprobe.exe>
#              [-Corpus build\cmp\corpus] [-OutDir build\cmp]

param(
	[Parameter(Mandatory = $true)][string]$Exe,
	[Parameter(Mandatory = $true)][string]$FFmpegDir,
	[string]$Corpus = '',
	[string]$OutDir = ''
)

$root = Join-Path (Split-Path -Parent $MyInvocation.MyCommand.Path) '..\build\cmp'
if (-not $Corpus) { $Corpus = Join-Path $root 'corpus' }
if (-not $OutDir) { $OutDir = $root }
$Corpus = [IO.Path]::GetFullPath($Corpus); $OutDir = [IO.Path]::GetFullPath($OutDir)
$ffprobe = Join-Path $FFmpegDir 'ffprobe.exe'
$amDir = Join-Path $OutDir 'am'; $fpDir = Join-Path $OutDir 'fp'
New-Item -ItemType Directory -Force $amDir, $fpDir | Out-Null
$inv = [Globalization.CultureInfo]::InvariantCulture

function Format-Num([double]$v) { return $v.ToString('0.###', $inv) }

$report = New-Object Collections.Generic.List[string]
$nFiles = 0; $nChecks = 0; $nMissing = 0; $nWarnFiles = 0

foreach ($f in Get-ChildItem $Corpus -File | Sort-Object Name) {
	$nFiles++
	$amFile = Join-Path $amDir ($f.Name + '.txt')
	$fpFile = Join-Path $fpDir ($f.Name + '.json')
	cmd /c "`"$Exe`" `"$($f.FullName)`" > `"$amFile`" 2>&1 < nul"
	& $ffprobe -v error -count_frames -count_packets -show_streams -show_format -of json $f.FullName | Set-Content -Encoding UTF8 $fpFile

	$am = [IO.File]::ReadAllText($amFile, [Text.Encoding]::UTF8)
	$nul = ($am.IndexOf([char]0) -ge 0)
	$am = $am.Replace([string][char]0, '')
	$fp = Get-Content -Raw $fpFile | ConvertFrom-Json

	$lines = New-Object Collections.Generic.List[string]
	if ($nul) { $lines.Add('  [output] contains NUL characters') }
	foreach ($s in $fp.streams) {
		$checks = @()   # @(label, regex)
		$tag = "#$($s.index) $($s.codec_type) $($s.codec_name)"
		if ($s.codec_type -eq 'video') {
			if ($s.width) { $checks += , @("size $($s.width)x$($s.height)", "\b$($s.width)x$($s.height)\b|(?s)Width: $($s.width)\b.{0,200}Height: $($s.height)\b") }
			$rate = $s.avg_frame_rate; if (-not $rate -or $rate -eq '0/0') { $rate = $s.r_frame_rate }
			if ($rate -and $rate -ne '0/0') {
				$n, $d = $rate.Split('/'); $fps = [double]$n / [double]$d
				$t = Format-Num $fps; $t2 = $fps.ToString('0.00', $inv)
				$checks += , @("fps $t", "(?<![\d.])($([regex]::Escape($t))|$([regex]::Escape($t2))|$([regex]::Escape($fps.ToString('0.000', $inv))))( \(\d+/\d+\))? (fps|frames/s)")
			}
			$nf = $s.nb_read_frames
			if ($nf) { $checks += , @("frames $nf", "(?<![\d.])$nf (frames|pictures|samples|blocks)\b|(Frames|frames|Pictures):? $nf\b") }
		}
		elseif ($s.codec_type -eq 'audio') {
			if ($s.sample_rate) { $checks += , @("rate $($s.sample_rate)", "(?<![\d.])$($s.sample_rate)(/1)? Hz|(SampleRate|Samples/sec \(fps\)|Rate|SamplesPerSec):? $($s.sample_rate)\b") }
			$ch = [int]$s.channels
			if ($ch) {
				$alt = @("$ch channel", "$ch ch\b", "channels:? $ch\b", "Channels: $ch\b", "ChannelCount:? $ch\b")
				if ($ch -eq 1) { $alt += 'mono', '1/0' }
				if ($ch -eq 2) { $alt += 'stereo', '2/0' }
				if ($ch -eq 6) { $alt += '5\.1', '3/2', 'L R C LFE Ls Rs', 'L C R Ls Rs LFE' }
				$checks += , @("channels $ch", ($alt -join '|'))
			}
			if ($s.codec_name -notlike 'pcm_*') {
				$np = $s.nb_read_packets; $nf = $s.nb_read_frames
				$checks += , @("frames $np/$nf", "(?<![\d.])($np|$nf) (frames|packets|samples|blocks|media objects)\b|(Frames|frames):? ($np|$nf)\b")
			}
		}
		foreach ($c in $checks) {
			$nChecks++
			if ($am -notmatch $c[1]) { $nMissing++; $lines.Add("  [missing] $tag : $($c[0])") }
		}
	}
	$warn = [regex]::Matches($am, '(?m)^.*\*\*\* (Warning|Error|ERROR|Fatal).*$') | ForEach-Object { $_.Value.Trim() } | Select-Object -Unique
	if ($warn) { $nWarnFiles++; foreach ($w in $warn) { $lines.Add("  [avimaster] $w") } }
	if ($lines.Count) { $report.Add($f.Name); $report.AddRange($lines) }
}

$summary = "Files: $nFiles, checks: $nChecks, missing in AVIMaster output: $nMissing, files with AVIMaster warnings/errors: $nWarnFiles"
$report.Insert(0, $summary); $report.Insert(1, '')
$out = Join-Path $OutDir 'compare-report.txt'
[IO.File]::WriteAllLines($out, $report, (New-Object Text.UTF8Encoding $false))
$summary
"Report: $out"
