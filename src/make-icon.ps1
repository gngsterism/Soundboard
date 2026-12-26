# Draws icon.ico: three level bars on a rounded square.
Add-Type -AssemblyName System.Drawing
$pngs = foreach ($s in 16, 24, 32, 48, 256) {
    $b = New-Object Drawing.Bitmap $s, $s; $g = [Drawing.Graphics]::FromImage($b); $g.SmoothingMode = 'AntiAlias'
    $p = New-Object Drawing.Drawing2D.GraphicsPath; $d = $s * 0.44; $e = $s - $d
    $p.AddArc(0, 0, $d, $d, 180, 90); $p.AddArc($e, 0, $d, $d, 270, 90); $p.AddArc($e, $e, $d, $d, 0, 90); $p.AddArc(0, $e, $d, $d, 90, 90); $p.CloseFigure()
    $g.FillPath((New-Object Drawing.SolidBrush ([Drawing.Color]::FromArgb(88, 101, 242))), $p)
    $i = 0; foreach ($h in 0.32, 0.6, 0.44) { $w = $s * 0.13; $g.FillRectangle([Drawing.Brushes]::White, [single]($s * (0.235 + 0.2 * $i)), [single]($s * (0.5 - $h / 2)), [single]$w, [single]($s * $h)); $i++ }
    $g.Dispose(); $m = New-Object IO.MemoryStream; $b.Save($m, 'Png'); , @($s, $m.ToArray())
}
$o = New-Object IO.MemoryStream; $w = New-Object IO.BinaryWriter $o
$w.Write([uint16]0); $w.Write([uint16]1); $w.Write([uint16]$pngs.Count); $off = 6 + 16 * $pngs.Count
foreach ($p in $pngs) { $n = $p[0] % 256; $w.Write([byte]$n); $w.Write([byte]$n); $w.Write([uint16]0); $w.Write([uint16]1); $w.Write([uint16]32); $w.Write([uint32]$p[1].Length); $w.Write([uint32]$off); $off += $p[1].Length }
foreach ($p in $pngs) { $w.Write([byte[]]$p[1]) }
[IO.File]::WriteAllBytes("$PSScriptRoot\icon.ico", $o.ToArray())
