# Install the console and windowed executables from the latest Curuk release.
$ErrorActionPreference = 'Stop'

$machine = $env:PROCESSOR_ARCHITECTURE
if ($env:PROCESSOR_ARCHITEW6432) { $machine = $env:PROCESSOR_ARCHITEW6432 }
$arch = switch ($machine) {
    'AMD64' { 'x86_64' }
    'ARM64' { 'aarch64' }
    'x86'   { 'i686' }
    default { throw "No Windows release binary for architecture '$machine'." }
}
$asset = "curuk-windows-$arch.zip"
$release = 'https://github.com/arianao19/curuk/releases/latest/download'
$dest = $env:CURUK_INSTALL_DIR
if (!$dest) { $dest = Join-Path $env:LOCALAPPDATA 'Programs/Curuk' }
if (![IO.Path]::IsPathRooted($dest)) { throw 'Use an absolute install directory.' }
$null = [IO.Directory]::CreateDirectory($dest)
$stage = Join-Path $dest ('.curuk-install-' + [guid]::NewGuid())
$null = [IO.Directory]::CreateDirectory($stage)
$installed = @()
$backups = @()
$cleanup = $true
try {
    $zip = Join-Path $stage $asset
    $manifest = Join-Path $stage 'SHA256SUMS'
    Invoke-WebRequest -UseBasicParsing -Uri "$release/$asset" -OutFile $zip
    Invoke-WebRequest -UseBasicParsing -Uri "$release/SHA256SUMS" -OutFile $manifest
    $pattern = '^([0-9a-fA-F]{64})  ' + [regex]::Escape($asset) + '$'
    $entries = @(Select-String -LiteralPath $manifest -Pattern $pattern -CaseSensitive)
    if ($entries.Count -ne 1) { throw "Expected one checksum for $asset." }
    if ((Get-FileHash -LiteralPath $zip -Algorithm SHA256).Hash -ne $entries[0].Matches[0].Groups[1].Value) {
        throw "Checksum mismatch for $asset."
    }

    Add-Type -AssemblyName System.IO.Compression.FileSystem
    $names = @('curuk.exe', 'curukw.exe')
    $archive = [IO.Compression.ZipFile]::OpenRead($zip)
    try {
        foreach ($name in $names) {
            $entry = $archive.GetEntry($name)
            if (!$entry) { throw "The release archive is missing $name." }
            [IO.Compression.ZipFileExtensions]::ExtractToFile($entry, (Join-Path $stage $name))
        }
    } finally { $archive.Dispose() }

    try {
        foreach ($name in $names) {
            $target = Join-Path $dest $name
            if ([IO.File]::Exists($target)) {
                [IO.File]::Move($target, (Join-Path $stage "$name.old"))
                $backups += $name
            }
            [IO.File]::Move((Join-Path $stage $name), $target)
            $installed += $name
        }
    } catch {
        $cleanup = $false
        foreach ($name in $installed) { [IO.File]::Delete((Join-Path $dest $name)) }
        foreach ($name in $backups) {
            [IO.File]::Move((Join-Path $stage "$name.old"), (Join-Path $dest $name))
        }
        $cleanup = $true
        throw
    }
    Write-Output "Installed curuk.exe and curukw.exe in $dest"
    # Windows cannot delete a running .exe, so an earlier upgrade may have left one.
    Get-ChildItem -LiteralPath $dest -Filter '.curuk-install-*' -Directory -Force |
        Where-Object { $_.FullName -ne $stage } |
        Remove-Item -Recurse -Force -ErrorAction SilentlyContinue
} finally {
    if ($cleanup) { Remove-Item -LiteralPath $stage -Recurse -Force -ErrorAction SilentlyContinue }
    else { Write-Warning "Recovery files are in $stage" }
}
