# Packs the paired-session kit (docs/paired-session.md): this tree's own build of the mod, with the mod
# loader's files from a staged version (tools/package.ps1):
#   tools\paired\make-kit.ps1 -Stage _dist\HitmanCoop-<version> [-Build _build] [-Out _dist\HitmanCoop-paired-p<protocol>.zip]
param([Parameter(Mandatory)] [string]$Stage, [string]$Build = "", [string]$Out = "")
$ErrorActionPreference = "Stop"
$Root = (Resolve-Path (Join-Path $PSScriptRoot "..\..")).Path
if (-not $Build) { $Build = Join-Path $Root "_build" }
$Loader = Join-Path $Stage "files"
if (-not (Test-Path (Join-Path $Loader "dinput8.dll"))) { throw "No mod loader (files\dinput8.dll) in $Stage." }
$Dll = Join-Path $Build "plugin\RelWithDebInfo\HitmanCoop.dll"
$Pdb = [IO.Path]::ChangeExtension($Dll, ".pdb")
foreach ($File in $Dll, $Pdb) { if (-not (Test-Path $File)) { throw "No $File. Build the mod first." } }
# The kit is named after the protocol in the source, so the build must not be older than it.
$Newest = Get-ChildItem (Join-Path $Root "core"), (Join-Path $Root "plugin\Src") -Recurse -File -Include *.h, *.cpp | Where-Object FullName -NotMatch "\\(tests|nettest)\\" |
    Sort-Object LastWriteTimeUtc | Select-Object -Last 1
if ($Newest.LastWriteTimeUtc -gt (Get-Item $Dll).LastWriteTimeUtc) { throw "$($Newest.Name) is newer than the build. Build the mod first." }
$Protocol = [regex]::Match((Get-Content (Join-Path $Root "core\include\coop\Protocol.h") -Raw), 'kProtocolVersion = (\d+)').Groups[1].Value
if (-not $Out) { $Out = Join-Path $Root "_dist\HitmanCoop-paired-p$Protocol.zip" }
$Kit = Join-Path ([IO.Path]::GetTempPath()) ("hitman-coop-kit-" + [guid]::NewGuid().ToString("n"))
try {
    New-Item -ItemType Directory $Kit | Out-Null
    Copy-Item $Loader $Kit -Recurse
    $Mods = Join-Path $Kit "files\mods"
    New-Item -ItemType Directory -Force $Mods | Out-Null
    Copy-Item $Dll $Mods -Force
    # A crash report then names the mod's own functions; the player's own table belongs to another build.
    uv run python -I (Join-Path $Root "tools\symbolize.py") $Dll $Pdb --export (Join-Path $Mods "HitmanCoop.sym")
    if ($LASTEXITCODE -ne 0) { throw "Could not write HitmanCoop.sym." }
    Copy-Item (Join-Path $PSScriptRoot "Paired.cmd"), (Join-Path $PSScriptRoot "paired.ps1") $Kit
    Copy-Item (Join-Path $Root "docs\paired-session.md") (Join-Path $Kit "README.md")
    if (Test-Path $Out) { Remove-Item $Out }
    Compress-Archive -Path (Join-Path $Kit "*") -DestinationPath $Out
    Write-Host "$Out  ($((Get-FileHash $Dll).Hash.Substring(0, 12).ToLower()), protocol $Protocol)"
}
finally { Remove-Item -Recurse -Force $Kit -ErrorAction SilentlyContinue }
