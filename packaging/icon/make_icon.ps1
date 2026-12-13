# Builds src/platform/apex.ico from src/platform/apex.png.
#
#   powershell -ExecutionPolicy Bypass -File packaging/icon/make_icon.ps1
#   powershell -ExecutionPolicy Bypass -File packaging/icon/make_icon.ps1 -Source artwork.png
#
# -Source re-cuts a new drawing: everything outside the rounded square becomes
# transparent, so no white frame stays around the icon. The result overwrites
# src/platform/apex.png and docs/icon.png.
#
# The .ico holds seven sizes. 16 to 128 are classic 32-bit bitmaps, because
# LoadIcon (window and taskbar icon) cannot read PNG entries; 256 is a PNG
# entry for Explorer's large views.

param(
    [string]$Source = ''
)

$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Drawing

$root = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$png = Join-Path $root 'src\platform\apex.png'
$ico = Join-Path $root 'src\platform\apex.ico'
$doc = Join-Path $root 'docs\icon.png'

if ($Source -ne '') {
    Add-Type -ReferencedAssemblies System.Drawing -TypeDefinition @'
using System;
using System.Drawing;
using System.Drawing.Imaging;

public static class ApexIconCut
{
    static bool Inside(double x, double y, double l, double t, double r, double b, double rad)
    {
        if (x < l || x > r || y < t || y > b) return false;
        double cx = Math.Min(Math.Max(x, l + rad), r - rad);
        double cy = Math.Min(Math.Max(y, t + rad), b - rad);
        double dx = x - cx, dy = y - cy;
        return dx * dx + dy * dy <= rad * rad;
    }

    public static string Run(string source, string target)
    {
        using (var src = new Bitmap(source))
        {
            int w = src.Width, h = src.Height;
            int minX = w, minY = h, maxX = -1, maxY = -1;
            for (int y = 0; y < h; y++)
                for (int x = 0; x < w; x++)
                {
                    Color c = src.GetPixel(x, y);
                    if (!(c.R > 232 && c.G > 232 && c.B > 232))
                    {
                        if (x < minX) minX = x;
                        if (y < minY) minY = y;
                        if (x > maxX) maxX = x;
                        if (y > maxY) maxY = y;
                    }
                }
            if (maxX < 0) { minX = 0; minY = 0; maxX = w - 1; maxY = h - 1; }

            // Square the drawing up around its centre, then step inside the
            // rounded square so the light edge of the drawing is cut away too.
            double left = minX, top = minY, right = maxX + 1.0, bottom = maxY + 1.0;
            double size = Math.Min(right - left, bottom - top);
            double cx = (left + right) / 2.0, cy = (top + bottom) / 2.0;
            left = cx - size / 2.0; right = cx + size / 2.0;
            top = cy - size / 2.0; bottom = cy + size / 2.0;
            double radius = size * 0.20;
            double inset = size * 0.022;
            left += inset; right -= inset; top += inset; bottom -= inset;

            using (var dst = new Bitmap(w, h, PixelFormat.Format32bppArgb))
            {
                for (int y = 0; y < h; y++)
                    for (int x = 0; x < w; x++)
                    {
                        double px = x + 0.5, py = y + 0.5;
                        double coverage = 0.0;
                        for (int sy = 0; sy < 3; sy++)
                            for (int sx = 0; sx < 3; sx++)
                            {
                                double qx = px + (sx - 1) / 3.0;
                                double qy = py + (sy - 1) / 3.0;
                                if (Inside(qx, qy, left, top, right, bottom, radius)) coverage += 1.0 / 9.0;
                            }
                        if (coverage <= 0.0)
                        {
                            // Navy, not white: scaling must never bleed a white
                            // halo back into the edge.
                            dst.SetPixel(x, y, Color.FromArgb(0, 12, 20, 62));
                            continue;
                        }
                        Color c = src.GetPixel(x, y);
                        dst.SetPixel(x, y, Color.FromArgb((int)Math.Round(coverage * 255), c.R, c.G, c.B));
                    }
                dst.Save(target, ImageFormat.Png);
            }
        }
        return "cut";
    }
}
'@

    Write-Output ("cutting " + $Source)
    [void][ApexIconCut]::Run((Resolve-Path $Source).Path, $png)
}

function Scale-Bitmap($image, $size) {
    $bmp = New-Object System.Drawing.Bitmap $size, $size, ([System.Drawing.Imaging.PixelFormat]::Format32bppArgb)
    $g = [System.Drawing.Graphics]::FromImage($bmp)
    $g.Clear([System.Drawing.Color]::Transparent)
    $g.InterpolationMode = [System.Drawing.Drawing2D.InterpolationMode]::HighQualityBicubic
    $g.PixelOffsetMode = [System.Drawing.Drawing2D.PixelOffsetMode]::HighQuality
    $g.DrawImage($image, 0, 0, $size, $size)
    $g.Dispose()
    return $bmp
}

# BITMAPINFOHEADER, BGRA rows bottom-up, then the AND mask (all zero: the alpha
# channel does the work).
function Get-Dib($bmp) {
    $w = $bmp.Width
    $h = $bmp.Height
    $ms = New-Object System.IO.MemoryStream
    $bw = New-Object System.IO.BinaryWriter $ms
    $bw.Write([UInt32]40)
    $bw.Write([Int32]$w)
    $bw.Write([Int32]($h * 2))
    $bw.Write([UInt16]1)
    $bw.Write([UInt16]32)
    $bw.Write([UInt32]0)
    $bw.Write([UInt32]($w * $h * 4))
    $bw.Write([Int32]0); $bw.Write([Int32]0)
    $bw.Write([UInt32]0); $bw.Write([UInt32]0)
    for ($y = $h - 1; $y -ge 0; $y--) {
        for ($x = 0; $x -lt $w; $x++) {
            $c = $bmp.GetPixel($x, $y)
            $bw.Write([Byte]$c.B); $bw.Write([Byte]$c.G); $bw.Write([Byte]$c.R); $bw.Write([Byte]$c.A)
        }
    }
    $maskStride = [int]([Math]::Ceiling($w / 32.0) * 4)
    $bw.Write((New-Object 'Byte[]' ($maskStride * $h)))
    $bw.Flush()
    $bytes = $ms.ToArray()
    $bw.Dispose(); $ms.Dispose()
    return , $bytes
}

$image = [System.Drawing.Image]::FromFile($png)
$payloads = @()
$widths = @()
foreach ($size in @(16, 24, 32, 48, 64, 128)) {
    $bmp = Scale-Bitmap $image $size
    $payloads += , (Get-Dib $bmp)
    $widths += $size
    $bmp.Dispose()
}
$big = Scale-Bitmap $image 256
$msBig = New-Object System.IO.MemoryStream
$big.Save($msBig, [System.Drawing.Imaging.ImageFormat]::Png)
$payloads += , $msBig.ToArray()
$widths += 256
$big.Dispose(); $msBig.Dispose()
$image.Dispose()

$stream = New-Object System.IO.MemoryStream
$writer = New-Object System.IO.BinaryWriter $stream
$writer.Write([UInt16]0)
$writer.Write([UInt16]1)
$writer.Write([UInt16]$widths.Count)
$offset = 6 + 16 * $widths.Count
for ($i = 0; $i -lt $widths.Count; $i++) {
    $size = $widths[$i]
    $dim = if ($size -ge 256) { 0 } else { $size }
    $writer.Write([Byte]$dim)
    $writer.Write([Byte]$dim)
    $writer.Write([Byte]0)
    $writer.Write([Byte]0)
    $writer.Write([UInt16]1)
    $writer.Write([UInt16]32)
    $writer.Write([UInt32]$payloads[$i].Length)
    $writer.Write([UInt32]$offset)
    $offset += $payloads[$i].Length
}
foreach ($data in $payloads) { $writer.Write($data) }
$writer.Flush()
[System.IO.File]::WriteAllBytes($ico, $stream.ToArray())
$writer.Dispose(); $stream.Dispose()

Copy-Item $png $doc -Force
Write-Output ("wrote " + $ico + " (" + (Get-Item $ico).Length + " bytes, sizes " + ($widths -join ',') + ")")
