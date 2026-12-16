# Compile Filo avec MSVC, sans aucune autre dépendance.
#   .\build.ps1            -> bin\Filo.exe
#   .\build.ps1 -Run       -> compile puis lance
#   .\build.ps1 -Test      -> compile et lance les tests du moteur
#   .\build.ps1 -Debug     -> symboles, sans optimisation
param([switch]$Run, [switch]$Test, [switch]$Debug, [switch]$BenchOnly)
$ErrorActionPreference = 'Stop'
$root = $PSScriptRoot
$sw = [Diagnostics.Stopwatch]::StartNew()

$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
$vs = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (-not $vs) { throw "MSVC introuvable. Installez « Visual Studio Build Tools » avec la charge de travail C++." }
$vcvars = Join-Path $vs 'VC\Auxiliary\Build\vcvars64.bat'

New-Item -ItemType Directory -Force "$root\bin", "$root\obj" | Out-Null
# un .exe en cours d'exécution est verrouillé mais peut être renommé : on compile sans fermer Filo
Remove-Item "$root\obj\*.old" -ErrorAction SilentlyContinue
if (-not $BenchOnly -and (Test-Path "$root\bin\Filo.exe")) { $old = "$root\obj\$([guid]::NewGuid()).old"; Move-Item "$root\bin\Filo.exe" $old -Force }
$opt = if ($Debug) { '/Od /Zi /MTd /D_DEBUG' } else { '/O2 /GL /Gy /MT /DNDEBUG' }
$link = if ($Debug) { '/DEBUG' } else { '/LTCG /OPT:REF /OPT:ICF' }
$cc = "cl /nologo /std:c++20 /utf-8 /permissive- /EHsc /W3 /MP $opt"
$engine = 'src\util.cpp src\lang.cpp src\index.cpp src\search.cpp src\scan.cpp src\watch.cpp'
$libs = 'user32.lib gdi32.lib shell32.lib ole32.lib advapi32.lib winhttp.lib netapi32.lib'

$cmds = @()
if (-not $BenchOnly) {
    $cmds += 'rc /nologo /fo obj\app.res res\app.rc'
    $cmds += "$cc /Foobj\ $engine src\remote.cpp src\sftp.cpp src\ftp.cpp src\zip.cpp src\render.cpp src\shell.cpp src\ui.cpp src\options.cpp src\app.cpp src\servers.cpp src\transfers.cpp src\views.cpp src\main.cpp obj\app.res /Febin\Filo.exe /link $link /SUBSYSTEM:WINDOWS $libs"
}
if ($Test -or $BenchOnly) {
    New-Item -ItemType Directory -Force "$root\obj\bench" | Out-Null
    $cmds += "$cc /Foobj\bench\ $engine src\remote.cpp src\zip.cpp tests\bench.cpp /Febin\filo-bench.exe /link $link /SUBSYSTEM:CONSOLE $libs"
}
# un petit .bat évite de dépendre de l'environnement du terminal courant
$bat = "$root\obj\build.bat"
$lines = @('@echo off', 'chcp 65001 >nul', "set `"PATH=%PATH%;$(Split-Path $vswhere)`"", "call `"$vcvars`" >nul", "cd /d `"%~dp0..`"") + ($cmds | ForEach-Object { "$_ || exit /b 1" })
[IO.File]::WriteAllLines($bat, $lines, (New-Object Text.UTF8Encoding $false))
& cmd.exe /c "`"$bat`""
if ($LASTEXITCODE) {
    if ($old -and -not (Test-Path "$root\bin\Filo.exe")) { Move-Item $old "$root\bin\Filo.exe" }  # garde la dernière version valide
    throw "Échec de la compilation."
}
Write-Host ("Compilé en {0:n1} s" -f $sw.Elapsed.TotalSeconds) -ForegroundColor Green
Get-ChildItem "$root\bin\*.exe" | ForEach-Object { Write-Host ("  {0}  {1:n0} Ko" -f $_.Name, ($_.Length / 1KB)) }
if ($Test) { & "$root\bin\filo-bench.exe" test; if ($LASTEXITCODE) { throw 'Tests en échec.' } }
if ($Run) { Start-Process "$root\bin\Filo.exe" }
