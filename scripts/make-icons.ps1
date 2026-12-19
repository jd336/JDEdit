param(
    [string]$AssetsDir = ""
)
$ErrorActionPreference = "Stop"
if (-not $AssetsDir) {
    $AssetsDir = Join-Path (Split-Path $PSScriptRoot -Parent) "assets"
}
Add-Type -AssemblyName System.Drawing

$sourcePath = Join-Path $AssetsDir "jdeedit-source.png"
if (-not (Test-Path -LiteralPath $sourcePath)) {
    throw "Icon source not found: $sourcePath"
}

$scanCode = @'
using System;
using System.Drawing;
using System.Drawing.Imaging;
using System.Runtime.InteropServices;
public static class JDEditAlphaBounds {
    public static int[] Find(string path, int alphaThreshold) {
        using (var bmp = new Bitmap(path)) {
            int w = bmp.Width, h = bmp.Height;
            var d = bmp.LockBits(new Rectangle(0, 0, w, h),
                ImageLockMode.ReadOnly, PixelFormat.Format32bppArgb);
            byte[] bytes = new byte[d.Stride * h];
            Marshal.Copy(d.Scan0, bytes, 0, bytes.Length);
            bmp.UnlockBits(d);
            int minX = w, minY = h, maxX = -1, maxY = -1;
            for (int y = 0; y < h; y++) {
                int row = y * d.Stride;
                for (int x = 0; x < w; x++) {
                    if (bytes[row + x * 4 + 3] > alphaThreshold) {
                        if (x < minX) minX = x;
                        if (x > maxX) maxX = x;
                        if (y < minY) minY = y;
                        if (y > maxY) maxY = y;
                    }
                }
            }
            if (maxX < minX || maxY < minY) {
                return new int[] { 0, 0, w - 1, h - 1, w, h };
            }
            return new int[] { minX, minY, maxX, maxY, w, h };
        }
    }
}
'@
Add-Type -TypeDefinition $scanCode -ReferencedAssemblies System.Drawing

$bounds = [JDEditAlphaBounds]::Find($sourcePath, 8)
$minX = $bounds[0]
$minY = $bounds[1]
$maxX = $bounds[2]
$maxY = $bounds[3]
$imgW = $bounds[4]
$imgH = $bounds[5]
$contentW = $maxX - $minX + 1
$contentH = $maxY - $minY + 1
$side = [Math]::Max($contentW, $contentH)
$cropX = [int][Math]::Round(($minX + $maxX + 1) / 2.0 - $side / 2.0)
$cropY = [int][Math]::Round(($minY + $maxY + 1) / 2.0 - $side / 2.0)
if ($cropX -lt 0) { $cropX = 0 }
if ($cropY -lt 0) { $cropY = 0 }
if ($cropX + $side -gt $imgW) { $cropX = $imgW - $side }
if ($cropY + $side -gt $imgH) { $cropY = $imgH - $side }

# Keep the full-resolution transparent master in sync with the source artwork.
$transparentPath = Join-Path $AssetsDir "jdeedit-logo-transparent.png"
if ([IO.Path]::GetFullPath($sourcePath) -ne [IO.Path]::GetFullPath($transparentPath)) {
    Copy-Item -LiteralPath $sourcePath -Destination $transparentPath -Force
}

$source = [System.Drawing.Bitmap]::FromFile($sourcePath)
try {
    foreach ($size in @(48, 32, 16)) {
        $bmp = New-Object System.Drawing.Bitmap $size, $size, ([System.Drawing.Imaging.PixelFormat]::Format32bppArgb)
        $g = [System.Drawing.Graphics]::FromImage($bmp)
        try {
            $g.SmoothingMode = [System.Drawing.Drawing2D.SmoothingMode]::HighQuality
            $g.InterpolationMode = [System.Drawing.Drawing2D.InterpolationMode]::HighQualityBicubic
            $g.PixelOffsetMode = [System.Drawing.Drawing2D.PixelOffsetMode]::HighQuality
            $g.CompositingMode = [System.Drawing.Drawing2D.CompositingMode]::SourceCopy
            $g.CompositingQuality = [System.Drawing.Drawing2D.CompositingQuality]::HighQuality
            $g.Clear([System.Drawing.Color]::Transparent)
            $dest = New-Object System.Drawing.RectangleF 0, 0, $size, $size
            $src = New-Object System.Drawing.RectangleF $cropX, $cropY, $side, $side
            $g.DrawImage($source, $dest, $src, [System.Drawing.GraphicsUnit]::Pixel)
        }
        finally {
            $g.Dispose()
        }
        $outPath = Join-Path $AssetsDir ("jdeedit-{0}.png" -f $size)
        try {
            $bmp.Save($outPath, [System.Drawing.Imaging.ImageFormat]::Png)
        }
        finally {
            $bmp.Dispose()
        }
    }
}
finally {
    $source.Dispose()
}
Write-Host ("Generated transparent JDEdit icons from jdeedit-source.png: alpha bbox {0},{1}..{2},{3}, crop {4},{5} side {6}" -f $minX,$minY,$maxX,$maxY,$cropX,$cropY,$side)