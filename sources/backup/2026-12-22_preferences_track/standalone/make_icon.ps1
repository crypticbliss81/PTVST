# make_icon.ps1 - draws ptvst.ico: a stylized tracker (screen, jog wheel, pads). Own drawing, no logos.
#   powershell -ExecutionPolicy Bypass -File sources\standalone\make_icon.ps1 [-Preview file.png]
param([string]$Preview)
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Drawing
function New-Brush($hex) { New-Object Drawing.SolidBrush ([Drawing.ColorTranslator]::FromHtml($hex)) }
function New-Round($x, $y, $w, $h, $r) {
    $p = New-Object Drawing.Drawing2D.GraphicsPath
    $d = [single](2 * $r)
    $p.AddArc($x, $y, $d, $d, 180, 90); $p.AddArc($x + $w - $d, $y, $d, $d, 270, 90)
    $p.AddArc($x + $w - $d, $y + $h - $d, $d, $d, 0, 90); $p.AddArc($x, $y + $h - $d, $d, $d, 90, 90)
    $p.CloseFigure(); $p
}
function New-Picture([int]$n) {
    $b = New-Object Drawing.Bitmap $n, $n, ([Drawing.Imaging.PixelFormat]::Format32bppArgb)
    $g = [Drawing.Graphics]::FromImage($b)
    $g.SmoothingMode = 'AntiAlias'; $g.PixelOffsetMode = 'HighQuality'
    $s = $n / 256.0
    function Box($x, $y, $w, $h, $r, $c) { $p = New-Round ($x * $s) ($y * $s) ($w * $s) ($h * $s) ([Math]::Max(0.4, $r * $s)); $g.FillPath((New-Brush $c), $p) }
    function Dot($cx, $cy, $r, $c) { $g.FillEllipse((New-Brush $c), [single](($cx - $r) * $s), [single](($cy - $r) * $s), [single](2 * $r * $s), [single](2 * $r * $s)) }
    # body
    Box 8 8 240 240 40 '#5a5a60'
    Box 14 14 228 228 35 '#26262b'
    $colors = '#00e8be', '#fef749', '#bb58f1', '#57f1ff'
    if ($n -ge 48) {
        Box 28 30 132 98 8 '#050505'                                        # screen
        Box 28 71 132 16 1 '#cd1818'                                        # playhead
        for ($r = 0; $r -lt 5; $r++) {
            $x = 38
            for ($c = 0; $c -lt 4; $c++) {
                $w = (30, 18, 26, 26)[$c]
                if ($r -eq 2) { $k = '#ffffff' } elseif ((($r * 3 + $c * 5) % 4) -eq 3) { $k = '#33333a' } else { $k = $colors[$c] }
                Box $x (39 + $r * 18) $w 8 2 $k
                $x += $w + 5
            }
        }
        Dot 203 79 35 '#0e0e10'; Dot 203 79 30 '#e9e9ec'; Dot 203 79 24 '#c9c9ce'; Dot 213 64 6 '#cd1818'   # jog wheel
        $lit = @{ 1 = '#cd1818'; 4 = '#fef749'; 9 = '#00e8be'; 12 = '#cd1818'; 14 = '#57f1ff' }
        for ($i = 0; $i -lt 18; $i++) {                                     # pads
            $k = if ($lit.ContainsKey($i)) { $lit[$i] } else { '#d6d6da' }
            Box (28 + ($i % 6) * 34.4) (146 + [Math]::Floor($i / 6) * 29) 28 23 5 $k
        }
    } else {                                                                # few, large shapes
        Box 32 36 124 100 6 '#050505'
        Box 44 48 56 18 1 $colors[0]; Box 108 48 36 18 1 $colors[1]
        Box 32 76 124 20 1 '#cd1818'
        Box 44 106 36 18 1 $colors[3]; Box 88 106 56 18 1 $colors[2]
        Dot 198 86 30 '#e9e9ec'
        for ($i = 0; $i -lt 8; $i++) {
            $k = if ($i -eq 1) { '#cd1818' } elseif ($i -eq 6) { '#00e8be' } else { '#d6d6da' }
            Box (32 + ($i % 4) * 50) (156 + [Math]::Floor($i / 4) * 36) 40 27 4 $k
        }
    }
    $g.Dispose(); $b
}
$images = foreach ($n in 256, 64, 48, 32, 24, 20, 16) {
    $b = New-Picture $n
    $ms = New-Object IO.MemoryStream
    if ($n -eq 256) { $b.Save($ms, [Drawing.Imaging.ImageFormat]::Png) }
    else {
        $w = New-Object IO.BinaryWriter $ms
        $w.Write([int]40); $w.Write([int]$n); $w.Write([int](2 * $n)); $w.Write([int16]1); $w.Write([int16]32)
        for ($i = 0; $i -lt 6; $i++) { $w.Write([int]0) }
        for ($y = $n - 1; $y -ge 0; $y--) { for ($x = 0; $x -lt $n; $x++) { $w.Write([int]$b.GetPixel($x, $y).ToArgb()) } }
        $w.Write((New-Object byte[] ([int]([Math]::Floor(($n + 31) / 32) * 4 * $n))))
        $w.Flush()
    }
    [pscustomobject]@{ N = $n; Data = $ms.ToArray(); Bitmap = $b }
}
$out = New-Object IO.MemoryStream
$w = New-Object IO.BinaryWriter $out
$w.Write([int16]0); $w.Write([int16]1); $w.Write([int16]$images.Count)
$at = 6 + 16 * $images.Count
foreach ($i in $images) {
    $w.Write([byte]($i.N % 256)); $w.Write([byte]($i.N % 256)); $w.Write([int16]0); $w.Write([int16]1); $w.Write([int16]32)
    $w.Write([int]$i.Data.Length); $w.Write([int]$at); $at += $i.Data.Length
}
foreach ($i in $images) { $w.Write($i.Data) }
$w.Flush()
[IO.File]::WriteAllBytes((Join-Path $PSScriptRoot 'ptvst.ico'), $out.ToArray())
if ($Preview) {
    $b = New-Object Drawing.Bitmap 700, 280; $g = [Drawing.Graphics]::FromImage($b); $g.Clear([Drawing.Color]::Gray)
    $x = 10; foreach ($i in $images) { $g.DrawImage($i.Bitmap, $x, 10, $i.N, $i.N); $x += $i.N + 12 }
    $g.InterpolationMode = 'NearestNeighbor'; $g.DrawImage($images[6].Bitmap, 290, 110, 128, 128); $g.DrawImage($images[3].Bitmap, 440, 110, 128, 128)
    $b.Save($Preview)
}
"icon written: $($out.Length) bytes"
