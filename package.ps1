# The archive for a release: dist/sosip-<version>-win64.zip, its SHA-256
# printed and written beside it.
#
#   ./package.ps1               # builds (build.ps1 -Dist), then packs
#   ./package.ps1 -AllowDirty   # also with uncommitted changes, for a try
#
#   1. Refuse a tree with uncommitted changes: the commit is in the exe.
#   2. Build, and check that the exe names this version and commit.
#   3. Pack a fixed list of files, so no .pdb, log or test gets in.
#   4. Read the archive back and look in every file for a folder or the user
#      name of this machine, as UTF-8 and as UTF-16. A hit deletes the archive.

param([switch]$AllowDirty)

$ErrorActionPreference = 'Stop'
$Root = $PSScriptRoot
$ThirdParty = Join-Path $Root 'third_party'
$DistBuild = Join-Path $Root 'build\dist'
$Exe = Join-Path $DistBuild 'sosip.exe'

$changes = git -C $Root status --porcelain
if ($LASTEXITCODE -ne 0) { throw 'git status failed: package from a git checkout.' }
if ($changes -and -not $AllowDirty) {
    throw "The tree has uncommitted changes (commit them, or pass -AllowDirty):`n$($changes -join "`n")"
}

& (Join-Path $Root 'build.ps1') -Dist

# --- Version -------------------------------------------------------------------
if ((Get-Content (Join-Path $Root 'CMakeLists.txt') -Raw) -notmatch '(?m)^project\(sosip VERSION (\d+\.\d+\.\d+) ') {
    throw 'No project(sosip VERSION x.y.z ...) in CMakeLists.txt.'
}
$Version = $Matches[1]
$commit = git -C $Root rev-parse --short=7 HEAD
if ($changes) { $commit += '-dirty' }
$printed = (& $Exe --version) | Select-Object -First 1
if ($printed -ne "sosip $Version ($commit)") {
    throw "The exe says '$printed', expected 'sosip $Version ($commit)'."
}

# --- Files: name in the archive -> file or text --------------------------------
$Name = "sosip-$Version$(if ($changes) { '-dirty' })-win64"
$files = [ordered]@{}
$files['sosip.exe'] = $Exe
$files['LICENSE'] = Join-Path $Root 'LICENSE'
foreach ($asset in git -C $Root ls-files assets/ui) { $files[$asset] = Join-Path $Root $asset }
$files['licenses/re.txt'] = Join-Path $ThirdParty 're\LICENSE'
$files['licenses/baresip.txt'] = Join-Path $ThirdParty 'baresip\LICENSE'
$files['licenses/rmlui.txt'] = Join-Path $ThirdParty 'rmlui\LICENSE.txt'
$files['licenses/rmlui-containers.txt'] = Join-Path $ThirdParty 'rmlui\Include\RmlUi\Core\Containers\LICENSE.txt'
$files['licenses/freetype.txt'] = Join-Path $ThirdParty 'freetype\LICENSE.TXT'
$files['licenses/freetype-FTL.txt'] = Join-Path $ThirdParty 'freetype\docs\FTL.TXT'
$files['licenses/freetype-bdf.txt'] = Join-Path $ThirdParty 'freetype\src\bdf\README'
$files['licenses/freetype-pcf.txt'] = Join-Path $ThirdParty 'freetype\src\pcf\README'
$files['licenses/openssl.txt'] = Join-Path $Root 'packaging\openssl.txt'

$texts = [ordered]@{}
$texts['README.txt'] = (Get-Content (Join-Path $Root 'packaging\README.txt') -Raw).Replace('@VERSION@', $Version)
$texts['licenses/THIRD-PARTY.txt'] =
    (Get-Content (Join-Path $Root 'packaging\THIRD-PARTY.txt') -Raw).Replace('@VERSION@', $Version)
# zlib's licence is the comment at the top of its header.
$zlib = Get-Content (Join-Path $ThirdParty 'freetype\src\gzip\zlib.h') -Raw
$texts['licenses/freetype-zlib.txt'] = $zlib.Substring(0, $zlib.IndexOf('*/') + 2) + "`n"

# --- Archive -------------------------------------------------------------------
Add-Type -AssemblyName System.IO.Compression, System.IO.Compression.FileSystem
$OutDir = Join-Path $Root 'dist'
New-Item -ItemType Directory -Force -Path $OutDir | Out-Null
$Zip = Join-Path $OutDir "$Name.zip"
if (Test-Path $Zip) { Remove-Item $Zip }
# Every entry has the commit's time, in UTC.
$time = [DateTimeOffset]::FromUnixTimeSeconds([long](git -C $Root log -1 --format=%ct))
$archive = [IO.Compression.ZipFile]::Open($Zip, 'Create')
try {
    foreach ($entryName in @($files.Keys) + @($texts.Keys)) {
        $bytes = if ($files.Contains($entryName)) { [IO.File]::ReadAllBytes($files[$entryName]) }
                 else { [Text.Encoding]::UTF8.GetBytes($texts[$entryName]) }
        $entry = $archive.CreateEntry("$Name/$entryName", 'Optimal')
        $entry.LastWriteTime = $time
        $stream = $entry.Open()
        $stream.Write($bytes, 0, $bytes.Length)
        $stream.Dispose()
    }
} finally {
    $archive.Dispose()
}

# --- Scan ----------------------------------------------------------------------
$needles = @()
foreach ($folder in @($Root, $env:USERPROFILE)) {
    $needles += $folder, $folder.Replace('\', '/'), $folder.Replace('\', '\\')
}
$needles += "\Users\$env:USERNAME", "/Users/$env:USERNAME"
# A short name alone would be found inside ordinary words.
if ($env:USERNAME.Length -ge 6) { $needles += $env:USERNAME }
# One char per byte, so a match does not depend on alignment.
$latin1 = [Text.Encoding]::GetEncoding(28591)
$patterns = foreach ($needle in $needles | Select-Object -Unique) {
    $latin1.GetString([Text.Encoding]::UTF8.GetBytes($needle))
    $latin1.GetString([Text.Encoding]::Unicode.GetBytes($needle))
}
$hits = @()
$count = 0
$unpacked = 0
$archive = [IO.Compression.ZipFile]::OpenRead($Zip)
try {
    foreach ($entry in $archive.Entries) {
        $memory = [IO.MemoryStream]::new()
        $stream = $entry.Open()
        $stream.CopyTo($memory)
        $stream.Dispose()
        $text = $latin1.GetString($memory.ToArray())
        $count++
        $unpacked += $memory.Length
        foreach ($pattern in $patterns) {
            $at = $text.IndexOf($pattern, [StringComparison]::OrdinalIgnoreCase)
            if ($at -ge 0) {
                $hits += "$($entry.FullName): " +
                    ($text.Substring($at, [Math]::Min(160, $text.Length - $at)) -replace '[^\x20-\x7e]', '')
            }
        }
        if ($entry.Name -eq 'sosip.exe' -and $text -match '(?i)(msvcp|vcruntime)\d+\w*\.dll') {
            $hits += "$($entry.FullName): needs $($Matches[0]), the C++ runtime is not linked in"
        }
    }
} finally {
    $archive.Dispose()
}
if ($count -ne $files.Count + $texts.Count) { $hits += "$count files in the archive, expected $($files.Count + $texts.Count)" }
if ($hits) {
    Remove-Item $Zip
    throw "The archive is refused:`n$($hits -join "`n")"
}

$hash = (Get-FileHash $Zip -Algorithm SHA256).Hash.ToLowerInvariant()
[IO.File]::WriteAllText("$Zip.sha256", "$hash  $Name.zip`n")
Write-Host "Scanned $count files: no folder or user name of this machine."
Write-Host ('{0}: {1:N1} MB, {2:N1} MB unpacked' -f $Zip, ((Get-Item $Zip).Length / 1MB), ($unpacked / 1MB))
Write-Host "SHA-256 $hash"
