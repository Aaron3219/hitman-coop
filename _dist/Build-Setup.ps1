# From the project root: .\_dist\Build-Setup.ps1 -FileName "MeinPatch.exe"
[CmdletBinding(SupportsShouldProcess)]
param(
    [Parameter(Mandatory, Position=0)]
    [ValidateNotNullOrEmpty()]
    [string]$FileName
)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$name = $FileName.Trim() -replace '(?i)\.exe$', ''
if (-not $name -or $name -match '[. ]$|[\\/:*?"<>|\[\]\x00-\x1f]|^(CON|PRN|AUX|NUL|COM[1-9]|LPT[1-9])(\.|$)') {
    throw 'Bitte nur einen gueltigen Dateinamen ohne Ordner angeben.'
}
$output = Join-Path $PSScriptRoot 'quest-patch'
$target = Join-Path $output "$name.exe"
if (Test-Path -LiteralPath $target) { throw "Datei existiert bereits: $target" }

# The preconfigured Ninja builds use the portable MSVC and Windows SDK.
$tools = Join-Path $env:TEMP 'hitman-coop-tools'
$msvc = Join-Path $tools 'toolchain\msvc\VC\Tools\MSVC\14.44.35207'
$kits = Join-Path $tools 'toolchain\msvc\Windows Kits\10'
$v = '10.0.26100.0'
$python = Join-Path $HOME '.local\bin\python3.11.exe'
$cmake = Join-Path $tools 'cmake-3.31.8-windows-x86_64\bin\cmake.exe'
$builds = @('_build','_build-3280')
foreach ($file in @($python, $cmake, "$msvc\bin\Hostx64\x64\cl.exe", "$tools\ninja\ninja.exe",
                    "$kits\bin\$v\x64\rc.exe", "$root\tools\package.ps1", "$root\_deps\sdk-release\dinput8.dll",
                    "$root\_deps\old-4.1.1\sdk-release\dinput8.dll", "$env:WINDIR\Microsoft.NET\Framework64\v4.0.30319\csc.exe")) {
    if (-not (Test-Path -LiteralPath $file -PathType Leaf)) { throw "Build-Datei fehlt: $file" }
}
foreach ($dir in $builds) {
    if (-not (Test-Path -LiteralPath "$root\$dir\CMakeCache.txt")) { throw "CMake-Konfiguration fehlt: $dir" }
}
if (-not $PSCmdlet.ShouldProcess($target, 'Beide Mod-Versionen kompilieren und Setup erstellen')) { return }

$oldPath, $oldInclude, $oldLib = $env:PATH, $env:INCLUDE, $env:LIB
$work = Join-Path $root ('_build\setup-' + [guid]::NewGuid().ToString('N'))
try {
    $env:PATH = "$(Split-Path -Parent $cmake);$tools\ninja;$msvc\bin\Hostx64\x64;$kits\bin\$v\x64;$kits\bin\$v\x64\ucrt;$oldPath"
    $env:INCLUDE = "$msvc\include;$kits\Include\$v\ucrt;$kits\Include\$v\shared;$kits\Include\$v\um;$kits\Include\$v\winrt;$kits\Include\$v\cppwinrt"
    $env:LIB = "$msvc\lib\x64;$kits\Lib\$v\ucrt\x64;$kits\Lib\$v\um\x64"
    foreach ($dir in $builds) {
        & $cmake --build "$root\$dir" --parallel 5 --target HitmanCoop coop_nettest
        if ($LASTEXITCODE) { throw "Kompilierung fehlgeschlagen: $dir" }
        & $cmake --install "$root\$dir" --prefix "$root\$dir\install"
        if ($LASTEXITCODE) { throw "Bereitstellung fehlgeschlagen: $dir" }
    }
    New-Item -ItemType Directory -Path $output -Force | Out-Null
    & "$root\tools\package.ps1" -SetupOnly -OutDir $work -Python $python -SymbolDir "$PSScriptRoot\symbols\$name"
    [IO.File]::Move("$work\Setup.exe", $target)
    Write-Host "Erstellt: $target"
}
finally {
    $env:PATH, $env:INCLUDE, $env:LIB = $oldPath, $oldInclude, $oldLib
}
