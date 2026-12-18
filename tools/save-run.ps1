# Keeps one test run's logs before the next game start rotates them away.
#
# The mod keeps only HitmanCoop.log and HitmanCoop-previous.log, so a paired run is gone two starts
# later. Run this on each PC right after the run, with the same -Label on both:
#
#   ./tools/save-run.ps1 -GameDir "D:\SteamLibrary\steamapps\common\HITMAN 3" -Label story-p50 -Who max
#
# Out comes local/log-backups/<date>-<label>/<who>-HitmanCoop.log (and -previous), plus
# <who>-build.txt with the DLL's SHA-256 and the protocol the log reports, so two PCs can check
# they ran the same build. Then: uv run tools/analyze-story-run.py <host log> <client log>

param(
    [Parameter(Mandatory)] [string]$GameDir,
    [Parameter(Mandatory)] [ValidatePattern('^[A-Za-z0-9._-]+$')] [string]$Label,
    [Parameter(Mandatory)] [ValidatePattern('^[A-Za-z0-9._-]+$')] [string]$Who,
    [string]$OutDir = (Join-Path $PSScriptRoot "..\local\log-backups")
)

$ErrorActionPreference = "Stop"

$Mods = Join-Path $GameDir "Retail\mods"
$Log = Join-Path $Mods "HitmanCoop.log"
$Dll = Join-Path $Mods "HitmanCoop.dll"
if (-not (Test-Path $Log)) { throw "No HitmanCoop.log in $Mods. Is -GameDir the game's folder?" }
if (-not (Test-Path $Dll)) { throw "No HitmanCoop.dll in $Mods." }

$Target = Join-Path $OutDir ("{0}-{1}" -f (Get-Date -Format "yyyyMMdd"), $Label)
New-Item -ItemType Directory -Force $Target | Out-Null

$Saved = Join-Path $Target "$Who-HitmanCoop.log"
if (Test-Path $Saved) { throw "$Saved exists already. Pick another -Label, or move the earlier run away." }

Copy-Item $Log $Saved
$Previous = Join-Path $Mods "HitmanCoop-previous.log"
if (Test-Path $Previous) { Copy-Item $Previous (Join-Path $Target "$Who-HitmanCoop-previous.log") }

$Hash = (Get-FileHash $Dll -Algorithm SHA256).Hash.ToLowerInvariant()
$Start = Select-String -Path $Log -Pattern "protocol \d+" | Select-Object -First 1
@(
    "label: $Label"
    "who: $Who"
    "dll sha256: $Hash"
    "dll written: $((Get-Item $Dll).LastWriteTime.ToString('yyyy-MM-dd HH:mm:ss'))"
    "log start: $(if ($Start) { $Start.Line.Trim() } else { 'no startup line with a protocol' })"
) | Set-Content -Encoding utf8 (Join-Path $Target "$Who-build.txt")

Write-Host "Saved to $Target"
Write-Host "DLL SHA-256 $Hash (must match on both PCs)"
