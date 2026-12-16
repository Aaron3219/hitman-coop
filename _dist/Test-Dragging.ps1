# Run in Windows PowerShell from the project root. Zero seconds means continuous playback.
[CmdletBinding()]
param(
    [ValidateRange(0,86400)][int]$Seconds = 0,
    [switch]$Record,
    [switch]$Check
)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$python = Join-Path $HOME '.local\bin\python3.11.exe'
if (!(Test-Path -LiteralPath $python)) { $python = (Get-Command python.exe).Source }
$game = Get-Process -Name HITMAN3 -ErrorAction SilentlyContinue | Select-Object -First 1
if (!$game -or !$game.Path) { throw 'Bitte zuerst HITMAN starten und Dartmoor laden.' }
$params = @('-I','-u',"$root\tools\gametest\drag_test.py",$game.Path,'--seconds',"$Seconds")
if ($Check) { $params += '--check' }
if ($Record) { $params += '--record' }
& $python @params
if ($LASTEXITCODE) { throw 'Dragging-Test nicht abgeschlossen. Siehe Meldung oben.' }
