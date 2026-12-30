# Work with local ZIPs so this test can run before a release exists.
$ErrorActionPreference = 'Stop'
$installer = Join-Path $PSScriptRoot '../../install.ps1'
$root = Join-Path ([IO.Path]::GetTempPath()) ('curuk-test-' + [guid]::NewGuid())
$payload = Join-Path $root 'payload'
$null = [IO.Directory]::CreateDirectory($payload)
$env:CURUK_INSTALL_DIR = Join-Path $root 'install with spaces'
$env:PROCESSOR_ARCHITEW6432 = ''
function Invoke-WebRequest($Uri, $OutFile, [switch]$UseBasicParsing) {
    $prefix = 'https://github.com/arianao19/curuk/releases/latest/download/'
    if (!$Uri.StartsWith($prefix)) { throw "Unexpected release URL: $Uri" }
    Copy-Item -LiteralPath (Join-Path $root $Uri.Substring($prefix.Length)) -Destination $OutFile
}
try {
    foreach ($case in @('x86/i686', 'AMD64/x86_64', 'ARM64/aarch64')) {
        $env:PROCESSOR_ARCHITECTURE, $suffix = $case.Split('/')
        $asset = "curuk-windows-$suffix.zip"
        foreach ($name in 'curuk.exe', 'curukw.exe') {
            [IO.File]::WriteAllText((Join-Path $payload $name), "$suffix/$name")
        }
        $zip = Join-Path $root $asset
        Compress-Archive -Path "$payload/*" -DestinationPath $zip
        $hash = (Get-FileHash -LiteralPath $zip -Algorithm SHA256).Hash
        $manifest = Join-Path $root 'SHA256SUMS'
        [IO.File]::WriteAllText($manifest, "$hash  $asset")
        & $installer
        foreach ($name in 'curuk.exe', 'curukw.exe') {
            $actual = [IO.File]::ReadAllText((Join-Path $env:CURUK_INSTALL_DIR $name))
            if ($actual -ne "$suffix/$name") { throw "Wrong payload for $name." }
        }
    }
    # Upgrading must work while the old curuk.exe runs. ping.exe stands in for it.
    Copy-Item "$env:SystemRoot/System32/ping.exe" (Join-Path $env:CURUK_INSTALL_DIR 'curuk.exe') -Force
    $running = Start-Process (Join-Path $env:CURUK_INSTALL_DIR 'curuk.exe') '-n 60 127.0.0.1' -PassThru -WindowStyle Hidden
    try { & $installer } finally { Stop-Process -Id $running.Id; $running.WaitForExit() }
    & $installer
    if (Get-ChildItem $env:CURUK_INSTALL_DIR -Filter '.curuk-install-*' -Force) { throw 'Old files were left behind.' }
    [IO.File]::AppendAllText($zip, 'damaged')
    $rejected = $false
    try { & $installer } catch { $rejected = $_.Exception.Message -like '*Checksum mismatch*' }
    if (!$rejected) { throw 'Expected checksum rejection.' }
    foreach ($name in 'curuk.exe', 'curukw.exe') {
        if ([IO.File]::ReadAllText((Join-Path $env:CURUK_INSTALL_DIR $name)) -ne "aarch64/$name") {
            throw "Checksum failure changed $name."
        }
    }
    Write-Output 'Windows installer checks passed.'
} finally { Remove-Item -LiteralPath $root -Recurse -Force }
