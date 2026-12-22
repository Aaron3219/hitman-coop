# The paired test on one PC: installs the test build in one of its modes, saves a run's log, and puts
# the player's own files back. Run without arguments for a menu. Both PCs need the same kit.
#
#   paired.ps1 old|compare|new   install the test build in that mode (the game must be closed)
#   paired.ps1 save              keep the logs of the run just played (before the game starts again)
#   paired.ps1 restore           put back everything this script replaced
#
# The player's own files wait in the game's folder (Retail\HitmanCoop-paired-backup), so any copy of the
# kit finds them and none takes a test build for the player's own.
#
# old: mission sync as it is on main. compare: the same, and the guest's log names every mission value
# that differs between the games; nothing is changed. new: the host's values and the guest's actions
# go through the new mission sync.
param([string]$Do = "", [string]$GameDir = "", [string]$Name = "")
$ErrorActionPreference = "Stop"
$Kit = $PSScriptRoot
$StateFile = Join-Path $Kit "state.json"
$Modes = @{ old = @(0, 0, 0); compare = @(1, 0, 0); new = @(0, 1, 1) }   # [sync] shadow, full, acts
$State = if (Test-Path -LiteralPath $StateFile) { Get-Content -LiteralPath $StateFile -Raw | ConvertFrom-Json } else { [pscustomobject]@{ game = ""; name = ""; mode = ""; since = "0"; saved = "0" } }

function Save-State { $State | ConvertTo-Json | Set-Content -Encoding utf8 -LiteralPath $StateFile }

function Get-Retail {
    if ($GameDir) { $State.game = $GameDir }
    while (-not $State.game -or -not (Test-Path -LiteralPath (Join-Path $State.game "Retail\HITMAN3.exe"))) {
        if ($State.game) { Write-Host "No Retail\HITMAN3.exe in '$($State.game)'." }
        if ([Console]::IsInputRedirected) { throw "Pass -GameDir: the game's folder, the one with Retail in it." }
        $State.game = (Read-Host "The game's folder (the one with Retail in it)").Trim('"', ' ')
    }
    Save-State
    Join-Path $State.game "Retail"
}

function Assert-Closed([string]$Retail) {
    # A path that cannot be read counts: better one refusal too many than files replaced under a running game.
    $Exe = Join-Path $Retail "HITMAN3.exe"
    if (Get-Process HITMAN3 -ErrorAction SilentlyContinue | Where-Object { -not $_.Path -or $_.Path -ieq $Exe }) { throw "HITMAN is running. Close it first." }
}

# A game folder only an administrator can write to (Epic's default place can be one): the mod writes its
# log in there as well.
function Assert-Writable([string]$Retail) {
    $Probe = Join-Path $Retail ("HitmanCoop-write-test-" + [guid]::NewGuid().ToString("n"))
    try { [IO.File]::WriteAllText($Probe, ""); [IO.File]::Delete($Probe) }
    catch { throw "Windows does not let this script write into the game's folder. Right-click Paired.cmd and choose 'Run as administrator'. Start the launcher of the game as administrator too this evening, or the mod cannot write its log." }
}

function Get-Hash([string]$Path) { if (Test-Path -LiteralPath $Path) { (Get-FileHash -LiteralPath $Path).Hash.ToLower() } else { "" } }

# What the kit did in this game's folder: the files it added, and the builds of the mod it put in.
function Read-Info([string]$Backup) {
    $File = Join-Path $Backup "kit.json"
    if (Test-Path -LiteralPath $File) { Get-Content -LiteralPath $File -Raw | ConvertFrom-Json } else { [pscustomobject]@{ added = @(); builds = @(); since = "$((Get-Date).ToUniversalTime().Ticks)" } }
}
function Save-Info([string]$Backup, $Info) { $Info | ConvertTo-Json | Set-Content -Encoding utf8 -LiteralPath (Join-Path $Backup "kit.json") }

function Test-Changed([string]$Retail, [string]$Backup, $Info) {
    if (-not (Test-Path -LiteralPath (Join-Path $Backup "kit.json"))) { return $false }   # not installed yet
    $Now = Get-Hash (Join-Path $Retail "mods\HitmanCoop.dll")
    $Now -and $Now -notin (@($Info.builds) + (Get-Hash (Join-Path $Backup "mods\HitmanCoop.dll")))
}

# What the mod wrote since the mode was picked and since the last save: a run's log, the log before a
# restart, and what a crash left. Anything older belongs to another run.
function Get-NewLogs([string]$Retail) {
    if (-not $State.mode) { return }
    $After = [Math]::Max([long]$State.since, [long]$State.saved)
    $Names = "HitmanCoop.log", "HitmanCoop-previous.log", "HitmanCoop-crash.txt", "HitmanCoop-crash-previous.txt",
             "HitmanCoop-blackbox-crash.txt", "HitmanCoop-blackbox-crash-previous.txt"
    $Names | ForEach-Object { Join-Path $Retail "mods\$_" } | Where-Object { Test-Path -LiteralPath $_ } | ForEach-Object { Get-Item -LiteralPath $_ } | Where-Object { $_.LastWriteTimeUtc.Ticks -gt $After }
}

# A run whose log was not saved is saved under the mode it was played in, before that changes.
function Save-Pending([string]$Retail) {
    if (Get-NewLogs $Retail) { Write-Host "The last run's log was not saved yet."; Save-Run }
}

function Set-Ini([string]$Path, [string]$Section, [string]$Key, [string]$Value, [switch]$IfMissing) {
    $Lines = [System.Collections.Generic.List[string]]::new()
    if (Test-Path -LiteralPath $Path) { [IO.File]::ReadAllLines($Path) | ForEach-Object { $Lines.Add($_) } }
    $At = -1; $In = $false; $End = -1
    for ($i = 0; $i -lt $Lines.Count; $i++) {
        $Line = $Lines[$i].Trim()
        if ($Line.StartsWith("[")) { if ($In) { break }; $In = $Line -ieq "[$Section]" }
        if ($In) { $End = $i; if ($Line.Split("=")[0].Trim() -ieq $Key) { $At = $i; break } }
    }
    if ($At -ge 0) { if ($IfMissing) { return }; $Lines[$At] = "$Key = $Value" }
    elseif ($End -ge 0) { $Lines.Insert($End + 1, "$Key = $Value") }
    else { $Lines.Add("[$Section]"); $Lines.Add("$Key = $Value") }
    [IO.File]::WriteAllLines($Path, $Lines)
}

function Install-Mode([string]$Mode) {
    $Retail = Get-Retail
    Assert-Closed $Retail
    Assert-Writable $Retail
    if ((Get-Item -LiteralPath (Join-Path $Retail "HITMAN3.exe")).VersionInfo.FileVersion -like "3.280.*") { throw "This kit is for game 3.290 and newer; this game is 3.280." }
    Save-Pending $Retail
    $Files = Join-Path $Kit "files"
    $Backup = Join-Path $Retail "HitmanCoop-paired-backup"
    $Rel = @(Get-ChildItem -LiteralPath $Files -Recurse -File | ForEach-Object { $_.FullName.Substring($Files.Length + 1) })
    $Info = Read-Info $Backup
    if (Test-Changed $Retail $Backup $Info) { throw "The mod in the game's folder was changed after the kit was installed (an update?). Run restore first; it keeps a copy of what it replaces." }
    New-Item -ItemType Directory -Force $Backup | Out-Null
    foreach ($r in $Rel + @("mods\HitmanCoop.ini", "mods.ini")) {
        # Each file is kept once, before it is first replaced: later installs only find their own files here.
        $From = Join-Path $Retail $r
        $To = Join-Path $Backup $r
        if ($r -in $Info.added -or (Test-Path -LiteralPath $To)) { continue }
        if (Test-Path -LiteralPath $From) {
            New-Item -ItemType Directory -Force (Split-Path -LiteralPath $To) | Out-Null
            Copy-Item -LiteralPath $From "$To.part" -Force
            Move-Item -LiteralPath "$To.part" $To
        }
        else { $Info.added = @($Info.added) + $r }
    }
    $Info.builds = @(@($Info.builds) + (Get-Hash (Join-Path $Files "mods\HitmanCoop.dll")) | Select-Object -Unique)
    Save-Info $Backup $Info
    foreach ($r in $Rel) {
        New-Item -ItemType Directory -Force (Split-Path -LiteralPath (Join-Path $Retail $r)) | Out-Null
        Copy-Item -LiteralPath (Join-Path $Files $r) (Join-Path $Retail $r) -Force
    }
    $ModsIni = Join-Path $Retail "mods.ini"
    if (-not (Test-Path -LiteralPath $ModsIni) -or -not (Select-String -Quiet -LiteralPath $ModsIni -Pattern "^\s*\[HitmanCoop\]\s*$")) { Add-Content -LiteralPath $ModsIni "`r`n[HitmanCoop]" }
    # The mod loader's own questions at the first start, answered as the setup does (installer/setup/Engine.cs):
    # the first leaves the game paused under its box, a yes to the second replaces the loader.
    Set-Ini $ModsIni "sdk" "crash_reporting" "false" -IfMissing
    Set-Ini $ModsIni "sdk" "disable_update_check" "true" -IfMissing
    $Ini = Join-Path $Retail "mods\HitmanCoop.ini"
    Set-Ini $Ini "sync" "shadow" $Modes[$Mode][0]
    Set-Ini $Ini "sync" "full" $Modes[$Mode][1]
    Set-Ini $Ini "sync" "acts" $Modes[$Mode][2]
    Set-Ini $Ini "log" "level" "debug"
    Set-Ini $Ini "general" "auto_update" "false"   # an update would replace the test build
    $State.mode = $Mode; $State.since = "$((Get-Date).ToUniversalTime().Ticks)"; Save-State
    $Hash = (Get-FileHash -LiteralPath (Join-Path $Retail "mods\HitmanCoop.dll")).Hash.Substring(0, 12).ToLower()
    Write-Host "Installed, mode '$Mode'. Build $Hash - your partner must see the same letters and the same mode."
}

function Save-Run {
    $Retail = Get-Retail
    Assert-Closed $Retail
    $Mods = Join-Path $Retail "mods"
    if (-not $State.mode) { throw "Nothing to save: install a mode first." }
    $Logs = @(Get-NewLogs $Retail)
    if (-not $Logs) { Write-Host "Nothing new to save: no game was played in mode '$($State.mode)' since the last save."; return }
    if ($Name) { $State.name = $Name }
    if (-not $State.name) { $State.name = if ([Console]::IsInputRedirected) { "player" } else { Read-Host "Your name (for the file)" } }
    $State.name = $State.name -replace "[^A-Za-z0-9_-]", ""
    Save-State
    $Out = Join-Path $Kit ("runs\{0}-{1}-{2}" -f (Get-Date -Format "yyyyMMdd-HHmmss"), $State.mode, $State.name)
    New-Item -ItemType Directory -Force $Out | Out-Null
    $Logs | Copy-Item -Destination $Out
    @("mode: $($State.mode)", "who: $($State.name)", "build: $((Get-FileHash -LiteralPath (Join-Path $Mods 'HitmanCoop.dll')).Hash.ToLower())") | Set-Content -Encoding utf8 -LiteralPath (Join-Path $Out "run.txt")
    Add-Type -AssemblyName System.IO.Compression.FileSystem
    [IO.Compression.ZipFile]::CreateFromDirectory($Out, "$Out.zip")   # (Compress-Archive cannot read a path with brackets)
    $State.saved = "$($Logs | ForEach-Object { $_.LastWriteTimeUtc.Ticks } | Sort-Object | Select-Object -Last 1)"; Save-State   # (Measure-Object would round it)
    Write-Host "Saved: $Out.zip"
}

function Restore-Files {
    $Retail = Get-Retail
    Assert-Closed $Retail
    $Backup = Join-Path $Retail "HitmanCoop-paired-backup"
    if (-not (Test-Path -LiteralPath (Join-Path $Backup "kit.json"))) { Write-Host "Nothing to put back."; return }
    Save-Pending $Retail
    $Info = Read-Info $Backup
    $Changed = Test-Changed $Retail $Backup $Info
    $Kept = Join-Path $Kit ("replaced-" + (Get-Date -Format "yyyyMMdd-HHmmss"))
    $Own = @(Get-ChildItem -LiteralPath $Backup -Recurse -File | ForEach-Object { $_.FullName.Substring($Backup.Length + 1) } | Where-Object { $_ -ne "kit.json" -and $_ -notlike "*.part" })
    foreach ($r in @($Info.added) + $Own) {
        # Nothing is lost: what is there now stays in the kit's folder.
        $There = Join-Path $Retail $r
        if (-not $r -or -not (Test-Path -LiteralPath $There)) { continue }
        New-Item -ItemType Directory -Force (Split-Path -LiteralPath (Join-Path $Kept $r)) | Out-Null
        Copy-Item -LiteralPath $There (Join-Path $Kept $r)
    }
    foreach ($r in @($Info.added)) { if ($r -and (Test-Path -LiteralPath (Join-Path $Retail $r))) { Remove-Item -LiteralPath (Join-Path $Retail $r) } }
    foreach ($r in $Own) {
        New-Item -ItemType Directory -Force (Split-Path -LiteralPath (Join-Path $Retail $r)) | Out-Null
        Copy-Item -LiteralPath (Join-Path $Backup $r) (Join-Path $Retail $r) -Force
        if ((Get-Hash (Join-Path $Retail $r)) -ne (Get-Hash (Join-Path $Backup $r))) { throw "$r was not put back correctly. Your files are still in $Backup." }
    }
    # What the test build wrote itself: logs, crash reports, a dump. Older ones are the player's.
    $Mods = Join-Path $Retail "mods"
    if ($Info.since -and (Test-Path -LiteralPath $Mods)) {
        New-Item -ItemType Directory -Force (Join-Path $Kept "mods") | Out-Null
        Get-ChildItem -LiteralPath $Mods -File -Filter "HitmanCoop*" | Where-Object { "mods\$($_.Name)" -notin $Own -and $_.LastWriteTimeUtc.Ticks -gt [long]$Info.since } |
            ForEach-Object { Move-Item -LiteralPath $_.FullName (Join-Path $Kept "mods") -Force }
        if (-not (Get-ChildItem -LiteralPath $Mods -Force)) { Remove-Item -LiteralPath $Mods }
    }
    Remove-Item -Recurse -Force -LiteralPath $Backup
    $State.mode = ""; Save-State
    Write-Host "Your own files are back. What they replaced is in $Kept."
    if ($Changed) { Write-Host "The mod had been changed after the kit was installed (an update?): that newer version is in there too. Install it again if you want it." }
}

if (-not $Do) {
    Write-Host "1  old      mission sync as it is today`n2  compare  the same, and the log names what differs`n3  new      the new mission sync`n4  save     keep the log of the run just played`n5  restore  put my own files back"
    $Do = (Read-Host "Which").Trim()
    $Menu = @{ "1" = "old"; "2" = "compare"; "3" = "new"; "4" = "save"; "5" = "restore" }
    if ($Menu.ContainsKey($Do)) { $Do = $Menu[$Do] }
}
$Do = $Do.Trim().ToLower()
try {
    switch ($Do) {
        { $Modes.ContainsKey([string]$_) } { Install-Mode $Do }
        "save" { Save-Run }
        "restore" { Restore-Files }
        default { throw "Pick old, compare, new, save or restore." }
    }
}
catch {
    Write-Host $_.Exception.Message -ForegroundColor Red
    exit 1
}
