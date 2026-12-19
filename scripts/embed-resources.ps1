param(
    [string]$Exe = "",
    [string]$ManifestFile = ""
)

$ErrorActionPreference = "Stop"
$root = Split-Path $PSScriptRoot -Parent
if (-not $ManifestFile) { $ManifestFile = Join-Path $root "assets\jdeedit.manifest" }
$IcoPath = Join-Path $root "assets\jdeedit.ico"
$HeaderPath = Join-Path $root "src\icon_data.h"

Add-Type -AssemblyName System.Drawing

function New-RoundedRectanglePath {
    param([float]$X, [float]$Y, [float]$Width, [float]$Height, [float]$Radius)

    $path = New-Object System.Drawing.Drawing2D.GraphicsPath
    $d = $Radius * 2
    $path.AddArc($X, $Y, $d, $d, 180, 90)
    $path.AddArc($X + $Width - $d, $Y, $d, $d, 270, 90)
    $path.AddArc($X + $Width - $d, $Y + $Height - $d, $d, $d, 0, 90)
    $path.AddArc($X, $Y + $Height - $d, $d, $d, 90, 90)
    $path.CloseFigure()
    return $path
}

function New-JDEditBitmap {
    param([int]$Size)

    $bmp = New-Object System.Drawing.Bitmap($Size, $Size,
        [System.Drawing.Imaging.PixelFormat]::Format32bppArgb)
    $g = [System.Drawing.Graphics]::FromImage($bmp)
    $g.SmoothingMode = [System.Drawing.Drawing2D.SmoothingMode]::AntiAlias
    $g.InterpolationMode = [System.Drawing.Drawing2D.InterpolationMode]::HighQualityBicubic
    $g.PixelOffsetMode = [System.Drawing.Drawing2D.PixelOffsetMode]::HighQuality
    $g.TextRenderingHint = [System.Drawing.Text.TextRenderingHint]::AntiAliasGridFit
    $g.Clear([System.Drawing.Color]::Transparent)

    $pad = [single]([Math]::Max(0.5, $Size * 0.045))
    $tileSize = [single]($Size - 2.0 * $pad)
    $radius = [single]($Size * 0.22)
    $tileRect = New-Object System.Drawing.RectangleF(
        $pad, $pad, $tileSize, $tileSize)
    $tilePath = New-RoundedRectanglePath $tileRect.X $tileRect.Y `
        $tileRect.Width $tileRect.Height $radius

    $whiteBrush = New-Object System.Drawing.SolidBrush(
        [System.Drawing.Color]::FromArgb(255, 252, 252, 252))
    $g.FillPath($whiteBrush, $tilePath)

    $borderPen = New-Object System.Drawing.Pen(
        [System.Drawing.Color]::FromArgb(28, 0, 0, 0),
        [Math]::Max(0.6, $Size / 32.0))
    $g.DrawPath($borderPen, $tilePath)

    $penWidth = [single]([Math]::Max(1.4, $Size * 0.115))
    $redPen = New-Object System.Drawing.Pen(
        [System.Drawing.Color]::FromArgb(255, 224, 49, 49), $penWidth)
    $greenPen = New-Object System.Drawing.Pen(
        [System.Drawing.Color]::FromArgb(255, 22, 163, 74), $penWidth)
    $bluePen = New-Object System.Drawing.Pen(
        [System.Drawing.Color]::FromArgb(255, 37, 99, 235), $penWidth)
    foreach ($pen in @($redPen, $greenPen, $bluePen)) {
        $pen.StartCap = [System.Drawing.Drawing2D.LineCap]::Round
        $pen.EndCap = [System.Drawing.Drawing2D.LineCap]::Round
        $pen.LineJoin = [System.Drawing.Drawing2D.LineJoin]::Round
    }

    $topY = [single]($Size * 0.25)
    $leftX = [single]($Size * 0.34)
    $rightX = [single]($Size * 0.64)
    $stemEndY = [single]($Size * 0.59)
    $arcHeight = [single]($Size * 0.25)
    $arcY = [single]($stemEndY - $arcHeight / 2.0)

    $g.DrawLine($redPen, $leftX, $topY, $rightX, $topY)
    $g.DrawLine($greenPen, $rightX, $topY, $rightX, $stemEndY)
    $g.DrawArc($bluePen, $leftX, $arcY,
        [single]($rightX - $leftX), $arcHeight, 0, 180)

    $redPen.Dispose()
    $greenPen.Dispose()
    $bluePen.Dispose()
    $g.Dispose()
    return $bmp
}

function ConvertTo-IconImage {
    param([System.Drawing.Bitmap]$Bitmap)

    [int]$w = $Bitmap.Width
    [int]$h = $Bitmap.Height
    $rect = New-Object System.Drawing.Rectangle(0, 0, $w, $h)
    $data = $Bitmap.LockBits($rect,
        [System.Drawing.Imaging.ImageLockMode]::ReadOnly,
        [System.Drawing.Imaging.PixelFormat]::Format32bppArgb)
    $stride = $data.Stride
    $rawSize = $stride * $h
    $raw = New-Object byte[] $rawSize
    [System.Runtime.InteropServices.Marshal]::Copy(
        $data.Scan0, $raw, 0, $rawSize)
    $Bitmap.UnlockBits($data)

    $xorSize = $w * $h * 4
    $xor = New-Object byte[] $xorSize
    $maskRowSize = [int]([Math]::Ceiling($w / 32.0)) * 4
    $maskSize = $maskRowSize * $h
    $mask = New-Object byte[] $maskSize

    for ($y = 0; $y -lt $h; $y++) {
        $sourceRow = ($h - 1 - $y) * $stride
        $targetXorRow = $y * $w * 4
        [Array]::Copy($raw, $sourceRow, $xor, $targetXorRow, $w * 4)

        for ($x = 0; $x -lt $w; $x++) {
            $alpha = $raw[$sourceRow + $x * 4 + 3]
            if ($alpha -lt 128) {
                $byteIndex = [int][Math]::Floor($x / 8.0)
                $maskIndex = [int]($y * $maskRowSize + $byteIndex)
                if ($maskIndex -ge $mask.Length) {
                    throw "mask overflow w=$w h=$h stride=$stride row=$maskRowSize len=$($mask.Length) x=$x y=$y idx=$maskIndex"
                }
                $maskBit = [byte](0x80 -shr ($x % 8))
                $mask[$maskIndex] = [byte]($mask[$maskIndex] -bor $maskBit)
            }
        }
    }

    $ms = New-Object System.IO.MemoryStream
    $bw = New-Object System.IO.BinaryWriter($ms)
    $bw.Write([uint32]40)
    $bw.Write([int32]$w)
    $bw.Write([int32]($h * 2))
    $bw.Write([uint16]1)
    $bw.Write([uint16]32)
    $bw.Write([uint32]0)
    $bw.Write([uint32]($xorSize + $maskSize))
    $bw.Write([int32]0)
    $bw.Write([int32]0)
    $bw.Write([uint32]0)
    $bw.Write([uint32]0)
    $bw.Write($xor)
    $bw.Write($mask)
    $bw.Flush()
    $result = $ms.ToArray()
    $bw.Dispose()
    $ms.Dispose()
    return $result
}

$prebuiltIcons = @(
    @{ Size = 16; Path = (Join-Path $root "assets\jdeedit-16.png") },
    @{ Size = 32; Path = (Join-Path $root "assets\jdeedit-32.png") },
    @{ Size = 48; Path = (Join-Path $root "assets\jdeedit-48.png") }
)
$usePrebuiltIcons = $true
foreach ($item in $prebuiltIcons) {
    if (-not (Test-Path $item.Path)) { $usePrebuiltIcons = $false }
}
if (-not $usePrebuiltIcons) {
    $makeIcons = Join-Path $PSScriptRoot "make-icons.ps1"
    $sourceIcon = Join-Path $root "assets\jdeedit-source.png"
    if ((Test-Path $makeIcons) -and (Test-Path $sourceIcon)) {
        & $makeIcons
        $usePrebuiltIcons = $true
        foreach ($item in $prebuiltIcons) {
            if (-not (Test-Path $item.Path)) { $usePrebuiltIcons = $false }
        }
    }
}

$sizes = @()
$images = @()
$bitmaps = @{}

if ($usePrebuiltIcons) {
    Write-Host "Using prebuilt JDEdit PNG icon series."
    foreach ($item in $prebuiltIcons) {
        $bmp = [System.Drawing.Bitmap]::FromFile($item.Path)
        try {
            if ($bmp.Width -ne $item.Size -or $bmp.Height -ne $item.Size) {
                throw "Icon size mismatch: $($item.Path) is $($bmp.Width)x$($bmp.Height)"
            }
            [byte[]]$imageData = ConvertTo-IconImage $bmp
            $sizes += $item.Size
            $images += ,$imageData
        }
        finally {
            $bmp.Dispose()
        }
    }
} else {
    $sizes = @(16, 24, 32, 48)
    foreach ($size in $sizes) {
        $bmp = New-JDEditBitmap $size
        $bitmaps[$size] = $bmp
        [byte[]]$imageData = ConvertTo-IconImage $bmp
        $images += ,$imageData
    }
}

$fs = [System.IO.File]::Create($IcoPath)
$bw = New-Object System.IO.BinaryWriter($fs)
$bw.Write([uint16]0)
$bw.Write([uint16]1)
$bw.Write([uint16]$images.Count)
$offset = 6 + 16 * $images.Count
for ($i = 0; $i -lt $images.Count; $i++) {
    $size = $sizes[$i]
    $bw.Write([byte]($(if ($size -ge 256) { 0 } else { $size })))
    $bw.Write([byte]($(if ($size -ge 256) { 0 } else { $size })))
    $bw.Write([byte]0)
    $bw.Write([byte]0)
    $bw.Write([uint16]1)
    $bw.Write([uint16]32)
    $bw.Write([uint32]$images[$i].Length)
    $bw.Write([uint32]$offset)
    $offset += $images[$i].Length
}
foreach ($image in $images) { $bw.Write([byte[]]$image) }
$bw.Flush()
$bw.Dispose()
$fs.Dispose()

[byte[]]$headerBytes = [byte[]]$images[[Array]::IndexOf($sizes, 32)]
$header = New-Object System.Text.StringBuilder
[void]$header.AppendLine("/* Auto-generated from assets/jdeedit-*.png. Do not edit by hand. */")
[void]$header.AppendLine("static const unsigned char JDEditIconData[] = {")
for ($i = 0; $i -lt $headerBytes.Length; $i += 16) {
    [void]$header.Append("  ")
    $lineEnd = [Math]::Min($i + 15, $headerBytes.Length - 1)
    for ($j = $i; $j -le $lineEnd; $j++) {
        [void]$header.AppendFormat("0x{0:x2}", $headerBytes[$j])
        if ($j -ne $headerBytes.Length - 1) { [void]$header.Append(",") }
        if ($j -ne $lineEnd) { [void]$header.Append(" ") }
    }
    [void]$header.AppendLine()
}
[void]$header.AppendLine("};")
[System.IO.File]::WriteAllText($HeaderPath, $header.ToString(),
    [System.Text.Encoding]::ASCII)

$group = New-Object System.IO.MemoryStream
$gw = New-Object System.IO.BinaryWriter($group)
$gw.Write([uint16]0)
$gw.Write([uint16]1)
$gw.Write([uint16]$images.Count)
for ($i = 0; $i -lt $images.Count; $i++) {
    $size = $sizes[$i]
    $gw.Write([byte]$size)
    $gw.Write([byte]$size)
    $gw.Write([byte]0)
    $gw.Write([byte]0)
    $gw.Write([uint16]1)
    $gw.Write([uint16]32)
    $gw.Write([uint32]$images[$i].Length)
    $gw.Write([uint16]($i + 1))
}
$gw.Flush()
$groupBytes = $group.ToArray()
$gw.Dispose()
$group.Dispose()

foreach ($bmp in $bitmaps.Values) { $bmp.Dispose() }

if ($Exe -and (Test-Path $Exe)) {
    if (-not (Test-Path $ManifestFile)) {
        throw "Manifest not found: $ManifestFile"
    }
    $manifestBytes = [System.IO.File]::ReadAllBytes($ManifestFile)

    $native = @"
using System;
using System.Runtime.InteropServices;
public static class JDEditResources {
    [DllImport("kernel32.dll", SetLastError=true, CharSet=CharSet.Unicode)]
    public static extern IntPtr BeginUpdateResource(string fileName, bool deleteExisting);

    [DllImport("kernel32.dll", SetLastError=true, CharSet=CharSet.Unicode)]
    public static extern bool UpdateResource(IntPtr handle, IntPtr type, IntPtr name,
        ushort language, byte[] data, uint size);

    [DllImport("kernel32.dll", SetLastError=true, CharSet=CharSet.Unicode)]
    public static extern bool EndUpdateResource(IntPtr handle, bool discard);
}
"@
    Add-Type -TypeDefinition $native -Language CSharp

    $handle = [JDEditResources]::BeginUpdateResource($Exe, $false)
    if ($handle -eq [IntPtr]::Zero) {
        throw "BeginUpdateResource failed: $([Runtime.InteropServices.Marshal]::GetLastWin32Error())"
    }

    try {
        for ($i = 0; $i -lt $images.Count; $i++) {
            [byte[]]$resourceBytes = [byte[]]$images[$i]
            $ok = [JDEditResources]::UpdateResource(
                $handle, [IntPtr]3, [IntPtr]($i + 1), 1033,
                $resourceBytes, [uint32]$resourceBytes.Length)
            if (-not $ok) { throw "UpdateResource RT_ICON $($i+1) failed" }
        }

        $ok = [JDEditResources]::UpdateResource(
            $handle, [IntPtr]14, [IntPtr]1, 1033,
            $groupBytes, [uint32]$groupBytes.Length)
        if (-not $ok) { throw "UpdateResource RT_GROUP_ICON failed" }

        $ok = [JDEditResources]::UpdateResource(
            $handle, [IntPtr]24, [IntPtr]1, 1033,
            $manifestBytes, [uint32]$manifestBytes.Length)
        if (-not $ok) { throw "UpdateResource RT_MANIFEST failed" }
    }
    catch {
        [JDEditResources]::EndUpdateResource($handle, $true) | Out-Null
        throw
    }

    if (-not [JDEditResources]::EndUpdateResource($handle, $false)) {
        throw "EndUpdateResource failed: $([Runtime.InteropServices.Marshal]::GetLastWin32Error())"
    }

    Write-Host "Embedded icon and manifest: $Exe"
}

Write-Host "Generated ICO: $IcoPath"
Write-Host "Generated runtime icon header: $HeaderPath"
