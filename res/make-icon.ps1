# Dessine l'icône (trois feuilles superposées sur fond sombre) et l'écrit en .ico multi-tailles.
Add-Type -AssemblyName System.Drawing
$imgs = foreach ($s in 16,20,24,32,40,48,64,128,256) {
  $b = New-Object Drawing.Bitmap $s,$s; $g = [Drawing.Graphics]::FromImage($b); $g.SmoothingMode = 'AntiAlias'; $k = $s/256.0
  $p = New-Object Drawing.Drawing2D.GraphicsPath; $r = 112*$k; $e = $s-1-$r
  $p.AddArc(0,0,$r,$r,180,90); $p.AddArc($e,0,$r,$r,270,90); $p.AddArc($e,$e,$r,$r,0,90); $p.AddArc(0,$e,$r,$r,90,90); $p.CloseFigure()
  $bg = New-Object Drawing.Drawing2D.LinearGradientBrush ([Drawing.PointF]::new(0,0)),([Drawing.PointF]::new(0,$s)),([Drawing.Color]::FromArgb(38,44,52)),([Drawing.Color]::FromArgb(18,20,24))
  $g.FillPath($bg,$p)
  # trois feuilles décalées, de la plus lointaine à la plus proche
  foreach ($f in @(@(92,44,40,84,124),@(68,68,62,140,200),@(44,92,140,214,255))) {
    $x=$f[0]*$k; $y=$f[1]*$k; $t=120*$k; $q=44*$k; $z=New-Object Drawing.Drawing2D.GraphicsPath
    $z.AddArc($x,$y,$q,$q,180,90); $z.AddArc($x+$t-$q,$y,$q,$q,270,90); $z.AddArc($x+$t-$q,$y+$t-$q,$q,$q,0,90); $z.AddArc($x,$y+$t-$q,$q,$q,90,90); $z.CloseFigure()
    $g.FillPath((New-Object Drawing.SolidBrush ([Drawing.Color]::FromArgb($f[2],$f[3],$f[4]))),$z)
  }
  $g.Dispose()
  $m = New-Object IO.MemoryStream; $b.Save($m,'Png'); ,@($s,$m.ToArray())
}
$o = New-Object IO.MemoryStream; $w = New-Object IO.BinaryWriter $o; $w.Write([uint16]0); $w.Write([uint16]1); $w.Write([uint16]$imgs.Count); $ofs = 6+16*$imgs.Count
foreach ($i in $imgs) { $d = [byte]($i[0] % 256); $w.Write($d); $w.Write($d); $w.Write([uint16]0); $w.Write([uint16]1); $w.Write([uint16]32); $w.Write([uint32]$i[1].Length); $w.Write([uint32]$ofs); $ofs += $i[1].Length }
foreach ($i in $imgs) { $w.Write([byte[]]$i[1]) }
[IO.File]::WriteAllBytes("$PSScriptRoot\filo.ico",$o.ToArray())
