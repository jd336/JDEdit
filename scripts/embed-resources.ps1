param(
    [string]$Exe = "",
    [string]$ManifestFile = ""
)

$ErrorActionPreference = "Stop"
$root = Split-Path $PSScriptRoot -Parent
if (-not $ManifestFile) { $ManifestFile = Join-Path $root "assets\jdeedit.manifest" }
$IcoPath = Join-Path $root "assets\jdeedit.ico"

Add-Type -AssemblyName System.Drawing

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

Write-Host "Using prebuilt JDEdit PNG icon series."
foreach ($item in $prebuiltIcons) {
    if (-not (Test-Path -LiteralPath $item.Path)) {
        throw "Missing icon resource: $($item.Path)"
    }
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
