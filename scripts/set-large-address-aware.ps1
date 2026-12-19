param(
    [Parameter(Mandatory = $true)]
    [string]$Exe
)

$ErrorActionPreference = 'Stop'

if (!(Test-Path -LiteralPath $Exe)) {
    throw "Executable not found: $Exe"
}

$bytes = [System.IO.File]::ReadAllBytes($Exe)
if ($bytes.Length -lt 0x40) {
    throw "Invalid PE file: too small"
}

$peOffset = [BitConverter]::ToInt32($bytes, 0x3C)
if ($peOffset -lt 0 -or $peOffset + 24 -gt $bytes.Length) {
    throw "Invalid PE header offset"
}
if ($bytes[$peOffset] -ne 0x50 -or $bytes[$peOffset + 1] -ne 0x45 -or
    $bytes[$peOffset + 2] -ne 0 -or $bytes[$peOffset + 3] -ne 0) {
    throw "Missing PE signature"
}

$machine = [BitConverter]::ToUInt16($bytes, $peOffset + 4)
if ($machine -ne 0x014C) {
    Write-Output "Not a 32-bit x86 PE image; LAA flag not needed."
    exit 0
}

$optionalMagic = [BitConverter]::ToUInt16($bytes, $peOffset + 24)
if ($optionalMagic -ne 0x010B) {
    throw ("Unexpected PE optional header magic: 0x{0:X4}" -f $optionalMagic)
}

$charOffset = $peOffset + 22
$chars = [BitConverter]::ToUInt16($bytes, $charOffset)
if (($chars -band 0x0020) -eq 0) {
    $updated = [uint16](($chars -bor 0x0020) -band 0xFFFF)
    $bytes[$charOffset] = [byte]($updated -band 0xFF)
    $bytes[$charOffset + 1] = [byte](($updated -shr 8) -band 0xFF)
    [System.IO.File]::WriteAllBytes($Exe, $bytes)
    Write-Output "Enabled IMAGE_FILE_LARGE_ADDRESS_AWARE on $Exe"
}
else {
    Write-Output "IMAGE_FILE_LARGE_ADDRESS_AWARE already set on $Exe"
}
exit 0