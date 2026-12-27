<#
.SYNOPSIS
  Robin Hood: The Legend of Sherwood - static recompilation, start to finish, on
  Windows 10/11.

.DESCRIPTION
  1. Checks what the build needs and says how to get anything missing
     (-InstallMissing gets it with winget and pip).
  2. Finds your game: -GameDir, else the GOG install, else the GOG installer
     in cd\ (unpacked with innoextract into extract\en or extract\pl, never run).
  3. Recompiles Game.exe to C and builds the 32-bit host:
     rebase -> catalog -> lift -> build. A stage whose inputs have not
     changed since its last run is skipped (-Force redoes them all).
  4. Checks the new exe: it maps the game and binds every import.
  5. Replaces the game's Game.exe with the recompiled one. The original is
     kept beside it as Game.original.exe; -Restore puts it back.
  6. Adds the other language (English or Polish) when extract\ or cd\ has that
     edition too: F10, Language, in the game. -OneLanguage leaves it out.

  Nothing of the game is downloaded or uploaded: the C is made from your copy
  and stays on this machine.

.EXAMPLE
  .\build.ps1 -CheckOnly
.EXAMPLE
  .\build.ps1                                   # find the game, build, install
.EXAMPLE
  .\build.ps1 -GameDir "C:\GOG Games\Robin Hood"
.EXAMPLE
  .\build.ps1 -Language pl                      # the Polish installer in cd\
.EXAMPLE
  .\build.ps1 -NoInstall                        # build only
.EXAMPLE
  .\build.ps1 -Restore -GameDir "C:\GOG Games\Robin Hood"
#>
[CmdletBinding()]
param(
    [string]$GameDir,             # the folder with Game.exe
    [string]$Installer,           # a GOG setup_robin_hood_*.exe to unpack instead
    [ValidateSet('en', 'pl')]
    [string]$Language,            # which edition, when cd\ or extract\ has both (en first)
    [switch]$OneLanguage,         # do not add the other edition's language to the game
    [switch]$CheckOnly,           # the requirements, nothing else
    [switch]$InstallMissing,      # winget/pip what is missing
    [switch]$NoInstall,           # build, do not touch the game folder
    [switch]$Restore,             # put the original exe back
    [switch]$Force,               # redo every stage
    [switch]$AllowUnknownExe,     # build from an exe that is not the known GOG one
    [ValidateSet('RelWithDebInfo', 'Release', 'Debug')]
    [string]$BuildType = 'RelWithDebInfo'
)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version 2.0

$Root    = Split-Path -Parent $MyInvocation.MyCommand.Path
$Proj    = Join-Path $Root 'robin-recomp'
$Work    = Join-Path $Proj 'work'
$Logs    = Join-Path $Work 'logs'
$BuildDir = Join-Path $Proj 'build'
$HostExe = Join-Path $BuildDir 'robin.exe'

$ExeName   = 'Game.exe'
$OrigName  = 'Game.original.exe'
$ImageName = 'game.recomp.img'      # the name host.c looks for beside itself
$Manifest  = 'game.recomp.json'
$KnownSha  = 'b0963242470d96cdd8021e2cb81ccbc5e26b4fb2cb122febdec50ad30774f08e'   # v1.1, GOG 80557, English and Polish
$GogId     = '1207659008'
$MinFreeGB = 4

# ---------------------------------------------------------------- output ----
function Step($t)  { Write-Host ''; Write-Host "== $t" -ForegroundColor Cyan }
function Ok($t)    { Write-Host "  [ ok ] $t" -ForegroundColor Green }
function Warn($t)  { Write-Host "  [warn] $t" -ForegroundColor Yellow }
function Bad($t)   { Write-Host "  [MISS] $t" -ForegroundColor Red }
function Info($t)  { Write-Host "         $t" -ForegroundColor DarkGray }
function Die($t)   { Write-Host ''; Write-Host "error: $t" -ForegroundColor Red; exit 1 }

function Sha256($path) { (Get-FileHash -Algorithm SHA256 -LiteralPath $path).Hash.ToLower() }

# -------------------------------------------------------- the game folder ----
# Game.exe or, after an install that was cut short, only the original kept.
function Test-GameDir($d) {
    return $d -and (Test-Path -LiteralPath (Join-Path $d 'DATA')) -and
        ((Test-Path -LiteralPath (Join-Path $d $ExeName)) -or (Test-Path -LiteralPath (Join-Path $d $OrigName)))
}

function Find-GogGame {
    foreach ($k in @("HKLM:\SOFTWARE\WOW6432Node\GOG.com\Games\$GogId", "HKLM:\SOFTWARE\GOG.com\Games\$GogId")) {
        try { $p = (Get-ItemProperty -LiteralPath $k -ErrorAction Stop).path; if (Test-GameDir $p) { return $p } } catch {}
    }
    return $null
}

function Resolve-GameDir {
    if ($GameDir) {
        $d = (Resolve-Path -LiteralPath $GameDir -ErrorAction SilentlyContinue)
        if (-not $d -or -not (Test-GameDir $d.Path)) { Die "$GameDir has no $ExeName and DATA\ folder" }
        return $d.Path
    }
    if ($Installer) {
        $x = Get-UnpackDir (Get-Installer)
        if (Test-GameDir $x) { Info "unpacked installer: $x"; return $x }
        return $null
    }
    if (-not $Language) { $g = Find-GogGame; if ($g) { Info "GOG install: $g"; return $g } }
    foreach ($l in (Get-Languages)) {
        $x = Join-Path $Root "extract\$l"
        if (Test-GameDir $x) { Info "unpacked installer: $x"; return $x }
    }
    return $null
}

# ------------------------------------------------------------ the tools ----
$script:Py = $null
$script:VS = $null
$script:Missing = @()

# A native program, its stderr not an error: Windows PowerShell 5.1 turns
# stderr output into a terminating error under -ErrorAction Stop.
function Invoke-Quiet([scriptblock]$cmd) {
    $old = $ErrorActionPreference
    $ErrorActionPreference = 'Continue'
    try { & $cmd 2>$null } finally { $ErrorActionPreference = $old }
}

function Find-Python {
    foreach ($c in @(@('py', '-3'), @('python'), @('python3'))) {
        $exe = Get-Command $c[0] -ErrorAction SilentlyContinue
        if (-not $exe) { continue }
        # the Microsoft Store's python.exe stub prints nothing useful
        if ($exe.Source -like '*\WindowsApps\*') { continue }
        $pre = @($c | Select-Object -Skip 1)
        # no quotes inside: 5.1 drops them on the way to a native program
        $v = Invoke-Quiet { & $exe.Source @pre -c 'import sys;print(sys.version.split()[0])' }
        if ($LASTEXITCODE -eq 0 -and $v) {
            return @{ Exe = $exe.Source; Args = $pre; Version = [version](($v | Select-Object -First 1).Trim() -replace '[^0-9.].*$', '') }
        }
    }
    return $null
}

function Invoke-Py {
    param([Parameter(ValueFromRemainingArguments = $true)] $Rest)
    & $script:Py.Exe @($script:Py.Args + $Rest)
}

function Find-VS {
    $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
    if (-not (Test-Path -LiteralPath $vswhere)) { return $null }
    $p = Invoke-Quiet { & $vswhere -latest -products * -version '[16.0,)' `
           -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath }
    if ($p) {
        $p = @($p)[0]
        $ver = Invoke-Quiet { & $vswhere -latest -products * -version '[16.0,)' `
                 -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property catalog_productDisplayVersion }
        return @{ Path = $p; Version = @($ver)[0] }
    }
    return $null
}

function Need($what, $fix, $winget) {
    Bad $what
    Info "fix: $fix"
    $script:Missing += @{ What = $what; Winget = $winget }
}

function Test-Requirements($game) {
    Step 'Requirements'
    $script:Missing = @()

    # Windows 10/11, 64-bit
    $os = [Environment]::OSVersion.Version
    $caption = (Get-CimInstance Win32_OperatingSystem -ErrorAction SilentlyContinue).Caption
    if ($os.Major -ge 10 -and [Environment]::Is64BitOperatingSystem) { Ok "$caption ($os), 64-bit" }
    else { Need "Windows 10 or 11, 64-bit (found $os)" 'this build runs on 64-bit Windows 10/11 only' $null }

    # disk
    $drive = (Get-Item -LiteralPath $Root).PSDrive
    $free = [math]::Round($drive.Free / 1GB, 1)
    if ($free -ge $MinFreeGB) { Ok "$free GB free on $($drive.Name):" }
    else { Need "$MinFreeGB GB free on $($drive.Name): for the generated C and the build (have $free GB)" 'free some space' $null }

    # Python 3.10+ with pefile and capstone
    $script:Py = Find-Python
    if (-not $script:Py) {
        Need 'Python 3.10+' 'winget install Python.Python.3.12  (then open a new terminal)' 'Python.Python.3.12'
    } elseif ($script:Py.Version -lt [version]'3.10') {
        Need "Python 3.10+ (found $($script:Py.Version))" 'winget install Python.Python.3.12' 'Python.Python.3.12'
    } else {
        Ok "Python $($script:Py.Version) ($($script:Py.Exe))"
        foreach ($mod in @('pefile', 'capstone')) {
            Invoke-Quiet { Invoke-Py -c "import $mod" } | Out-Null
            if ($LASTEXITCODE -eq 0) { Ok "Python module $mod" }
            else { Need "Python module $mod" "$($script:Py.Exe) $($script:Py.Args -join ' ') -m pip install --user pefile capstone" "pip:$mod" }
        }
    }

    # Visual Studio 2019/2022 (or Build Tools) with the C++ x86/x64 tools, CMake, Ninja
    $script:VS = Find-VS
    if (-not $script:VS) {
        Need 'Visual Studio 2022 (or its Build Tools) with "Desktop development with C++"' `
             'winget install Microsoft.VisualStudio.2022.BuildTools --override "--passive --wait --add Microsoft.VisualStudio.Workload.VCTools --includeRecommended"' `
             'vs'
    } else {
        Ok "Visual Studio $($script:VS.Version) C++ tools ($($script:VS.Path))"
        $cm = Join-Path $script:VS.Path 'Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe'
        $nj = Join-Path $script:VS.Path 'Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja\ninja.exe'
        if ((Test-Path $cm) -or (Get-Command cmake -ErrorAction SilentlyContinue)) { Ok 'CMake' }
        else { Need 'CMake 3.20+' 'add the "C++ CMake tools for Windows" component, or: winget install Kitware.CMake' 'Kitware.CMake' }
        if ((Test-Path $nj) -or (Get-Command ninja -ErrorAction SilentlyContinue)) { Ok 'Ninja' }
        else { Need 'Ninja' 'add the "C++ CMake tools for Windows" component, or: winget install Ninja-build.Ninja' 'Ninja-build.Ninja' }
    }

    # the game
    if (-not $game) {
        $inst = Get-Installer
        if ($inst) {
            $ie = Get-Command innoextract -ErrorAction SilentlyContinue
            if ($ie) { Ok "GOG installer $(Split-Path -Leaf $inst) (will be unpacked with innoextract)" }
            else { Need 'innoextract, to unpack the GOG installer' 'winget install dscharrer.innoextract' 'dscharrer.innoextract' }
        } else {
            Need 'the game: no GOG install found, no installer in cd\' `
                 'pass -GameDir "<folder with Game.exe>", or put setup_robin_hood_*.exe and its .bin in cd\' $null
        }
    } else {
        $exe = Join-Path $game $ExeName
        $orig = Join-Path $game $OrigName
        $src = $exe
        if (Test-Path -LiteralPath $orig) { $src = $orig; Info 'the recompiled exe is installed; reading the original beside it' }
        $h = Sha256 $src
        if ($h -eq $KnownSha) { Ok "$ExeName is the known GOG build ($game)" }
        elseif ($AllowUnknownExe) { Warn "$ExeName is not the known build (sha256 $h); -AllowUnknownExe given" }
        else {
            Need "$ExeName is not the known GOG build (sha256 $h)" `
                 'this project was made with that build; -AllowUnknownExe tries anyway (addresses may differ)' $null
        }
    }

    if ($script:Missing.Count) {
        Write-Host ''
        Write-Host "  $($script:Missing.Count) requirement(s) missing." -ForegroundColor Red
        return $false
    }
    Write-Host ''
    Write-Host '  everything needed is here.' -ForegroundColor Green
    return $true
}

function Install-Missing {
    Step 'Installing what is missing'
    $winget = Get-Command winget -ErrorAction SilentlyContinue
    foreach ($m in $script:Missing) {
        $id = $m.Winget
        if (-not $id) { Warn "cannot install by itself: $($m.What)"; continue }
        if ($id -like 'pip:*') {
            Info "pip install $($id.Substring(4))"
            Invoke-Py -m pip install --user $id.Substring(4)
        } elseif (-not $winget) {
            Warn "winget is not available; install by hand: $($m.What)"
        } elseif ($id -eq 'vs') {
            Info 'Visual Studio 2022 Build Tools with the C++ workload (several GB, takes a while)'
            winget install --id Microsoft.VisualStudio.2022.BuildTools -e --accept-package-agreements --accept-source-agreements `
                --override '--passive --wait --add Microsoft.VisualStudio.Workload.VCTools --includeRecommended'
        } else {
            Info "winget install $id"
            winget install --id $id -e --accept-package-agreements --accept-source-agreements
        }
    }
    # a fresh PATH for what winget just added
    $env:Path = [Environment]::GetEnvironmentVariable('Path', 'Machine') + ';' + [Environment]::GetEnvironmentVariable('Path', 'User')
}

function Get-Languages { if ($Language) { return @($Language) } else { return @('en', 'pl') } }

# The two editions' installers differ by "(polish)" in the name.
function Get-UnpackDir($inst) {
    $l = 'en'
    if ((Split-Path -Leaf $inst) -like '*(polish)*') { $l = 'pl' }
    return Join-Path $Root "extract\$l"
}

function Get-Installer {
    if ($Installer) {
        $p = Resolve-Path -LiteralPath $Installer -ErrorAction SilentlyContinue
        if (-not $p) { Die "no installer $Installer" }
        return $p.Path
    }
    $all = @(Get-ChildItem -LiteralPath (Join-Path $Root 'cd') -Filter 'setup_robin_hood_*.exe' -ErrorAction SilentlyContinue)
    foreach ($l in (Get-Languages)) {
        foreach ($c in $all) { if ((Split-Path -Leaf (Get-UnpackDir $c.FullName)) -eq $l) { return $c.FullName } }
    }
    return $null
}

function Expand-Installer($inst = (Get-Installer)) {
    $out = Get-UnpackDir $inst
    $part = "$out.part"            # renamed when complete: a run cut short is not taken for the game
    Step "Unpacking $(Split-Path -Leaf $inst)"
    if (Test-Path -LiteralPath $out) { Die "$out exists but is not the game; move it away first" }
    if (Test-Path -LiteralPath $part) { Remove-Item -LiteralPath $part -Recurse -Force }
    New-Item -ItemType Directory -Force (Join-Path $Root 'extract') | Out-Null
    $log = Join-Path $Root 'extract\innoextract.log'
    Invoke-Logged $log { innoextract --gog --output-dir $part $inst }
    if ($LASTEXITCODE -ne 0) { Die "innoextract failed; see $log (the .bin file must be beside the installer)" }
    if (-not (Test-GameDir $part)) { Die "no $ExeName in what innoextract unpacked; see $log" }
    Move-Item -LiteralPath $part -Destination $out
    Ok "unpacked to $out"
    return $out
}

# ------------------------------------------------------------ the stages ----
# A stage is skipped when a stamp file holds the same key as now: the hashes
# of its inputs. The keys chain (each stage's key includes the one before),
# so a new exe or a new toolkit redoes everything after it.
function Get-TreeKey($paths) {
    $sb = New-Object System.Text.StringBuilder
    foreach ($p in $paths) {
        if (Test-Path -LiteralPath $p -PathType Container) {
            Get-ChildItem -LiteralPath $p -Recurse -File -Include *.py, *.c, *.cpp, *.h, *.cmake, *.json, *.txt, *.cmd |
                Where-Object { $_.FullName.Substring($Root.Length) -notmatch '\\(__pycache__|build|work|gen)\\' } |
                Sort-Object FullName | ForEach-Object { [void]$sb.Append($_.FullName.Substring($Root.Length)).Append((Sha256 $_.FullName)) }
        } elseif (Test-Path -LiteralPath $p) {
            [void]$sb.Append($p.Substring($Root.Length)).Append((Sha256 $p))
        }
    }
    $bytes = [Text.Encoding]::UTF8.GetBytes($sb.ToString())
    $sha = [Security.Cryptography.SHA256]::Create()
    return ([BitConverter]::ToString($sha.ComputeHash($bytes)) -replace '-', '').ToLower()
}

function Invoke-Stage($name, $key, $outputs, [scriptblock]$body) {
    $stamp = Join-Path $Work "$name.stamp"
    $have = $true
    foreach ($o in $outputs) { if (-not (Test-Path -LiteralPath $o)) { $have = $false } }
    if (-not $Force -and $have -and (Test-Path -LiteralPath $stamp) -and ((Get-Content -Raw -LiteralPath $stamp).Trim() -eq $key)) {
        Ok "$name : up to date, skipped"
        return
    }
    $log = Join-Path $Logs "$name.log"
    Info "$name ... (log: $log)"
    $t = [Diagnostics.Stopwatch]::StartNew()
    & $body $log
    if ($LASTEXITCODE -ne 0) {
        Get-Content -LiteralPath $log -Tail 25 -ErrorAction SilentlyContinue | ForEach-Object { Info $_ }
        Die "$name failed (exit $LASTEXITCODE); the whole log is $log"
    }
    foreach ($o in $outputs) { if (-not (Test-Path -LiteralPath $o)) { Die "$name made no $o; see $log" } }
    Set-Content -LiteralPath $stamp -Value $key -Encoding ASCII
    Ok ("$name : done in {0:n0} s" -f $t.Elapsed.TotalSeconds)
}

function Invoke-Logged($log, [scriptblock]$cmd) {
    # Python and MSVC write progress to stderr: both streams go to the log,
    # and the exit code is the tool's, not PowerShell's.
    $old = $ErrorActionPreference
    $ErrorActionPreference = 'Continue'
    try { & $cmd *>&1 | ForEach-Object { "$_" } | Out-File -LiteralPath $log -Encoding utf8 }
    finally { $ErrorActionPreference = $old }
}

function Build-All($game) {
    Step 'Recompiling'
    New-Item -ItemType Directory -Force $Logs | Out-Null
    $env:ROBIN_GAME = $game
    $env:PCRECOMP = Join-Path $Root 'pcrecomp'
    $src = Join-Path $game $ExeName
    if (Test-Path -LiteralPath (Join-Path $game $OrigName)) { $src = Join-Path $game $OrigName }

    $toolkit = Get-TreeKey @((Join-Path $Root 'pcrecomp\tools'))
    # the exe by its contents alone: the same game in another folder is no change
    $kRebase  = (Sha256 $src) + (Get-TreeKey @(Join-Path $Proj 'tools\rebase.py'))
    $kCatalog = $kRebase + (Get-TreeKey @((Join-Path $Proj 'tools\catalog.py'), (Join-Path $Proj 'tools\seeds'))) + $toolkit
    $kLift    = $kCatalog + (Get-TreeKey @((Join-Path $Proj 'run_lift.py')))
    $kBuild   = $kLift + (Get-TreeKey @((Join-Path $Proj 'src\runtime'), (Join-Path $Proj 'CMakeLists.txt'),
                                        (Join-Path $Root 'pcrecomp\runtime'), (Join-Path $Root 'pcrecomp\cmake'))) + $BuildType

    Push-Location $Proj
    try {
        Invoke-Stage 'rebase' $kRebase @((Join-Path $Work "rebased\$ExeName")) {
            param($log) Invoke-Logged $log { Invoke-Py tools\rebase.py }
        }
        Invoke-Stage 'catalog' $kCatalog @((Join-Path $Work "$ExeName.functions.json")) {
            param($log) Invoke-Logged $log { Invoke-Py tools\catalog.py --force }
        }
        Invoke-Stage 'lift' $kLift @((Join-Path $Proj 'src\recomp\gen\recomp_dispatch.c')) {
            param($log) Invoke-Logged $log { Invoke-Py run_lift.py }
        }
        Invoke-Stage 'resources' $kRebase @((Join-Path $Work 'robin.rc')) {
            param($log) Invoke-Logged $log { Invoke-Py tools\resources.py }
        }
        Invoke-Stage 'build' $kBuild @($HostExe) {
            param($log)
            $env:BUILD_TYPE = $BuildType
            # a new build type or toolchain needs a fresh configure
            $cache = Join-Path $BuildDir 'CMakeCache.txt'
            if ((Test-Path $cache) -and -not (Select-String -LiteralPath $cache -SimpleMatch "CMAKE_BUILD_TYPE:STRING=$BuildType" -Quiet)) {
                Remove-Item -LiteralPath $cache
                Remove-Item -LiteralPath (Join-Path $BuildDir 'build.ninja') -ErrorAction SilentlyContinue
            }
            Invoke-Logged $log { cmd /c (Join-Path $Proj 'build.cmd') }
        }
    } finally { Pop-Location }
    $lift = Get-Content -Raw (Join-Path $Work 'lift_stats.json') | ConvertFrom-Json
    $s = $lift.$ExeName
    Info ("lifted {0} functions, {1} lift errors, {2} files; host {3:n0} MB" -f $s.lifted, $s.errors, $s.files, ((Get-Item $HostExe).Length / 1MB))
}

function Test-Host($game) {
    Step 'Checking the new exe'
    $img = Join-Path $Work "rebased\$ExeName"
    $old = $ErrorActionPreference; $ErrorActionPreference = 'Continue'
    $out = & $HostExe --dry-run --game $game --rebased (Split-Path $img) 2>&1 | ForEach-Object { "$_" }
    $ErrorActionPreference = $old
    $code = $LASTEXITCODE
    $out | Where-Object { $_ -match 'mapped|imports|dispatch|ddraw' } | ForEach-Object { Info $_.Trim() }
    if ($code -ne 0) { $out | ForEach-Object { Info $_ }; Die 'the recompiled exe did not map and bind the game (see above)' }
    Ok 'maps the game and binds every import'
}

# ------------------------------------------------------- install, restore ----
function Assert-NotRunning($game) {
    $exe = (Join-Path $game $ExeName).ToLower()
    $p = Get-Process -Name Game -ErrorAction SilentlyContinue | Where-Object { $_.Path -and $_.Path.ToLower() -eq $exe }
    if ($p) { Die 'Robin Hood is running from that folder; quit it first' }
}

function Assert-Writable($game) {
    $probe = Join-Path $game ".recomp-write-test-$PID"
    try { [IO.File]::WriteAllText($probe, 'x'); Remove-Item -LiteralPath $probe }
    catch { Die "cannot write to $game. Run this from a terminal opened as administrator (Program Files needs it)." }
}

# The game works in a folder named by language. A second edition's folder goes
# beside it, with that edition's own version of the few files both keep in DATA in
# <folder>\Edition: the host (language_start in host.c) reads those while that
# language is on. An Edition folder also marks what was added here, for -Restore.
$LanguageDirs = @{ en = '2047'; pl = '1045' }
$EditionFiles = @('Interface\Default.res', 'Levels\H09_Not_VL.rhm', 'Levels\H09_Not_VL.scb',
                  'Levels\S05_Yrk_EC.scb', 'Levels\Str02_Der_MP.scb')

function Add-Language($game) {
    foreach ($l in @('en', 'pl')) {
        $name = $LanguageDirs[$l]
        $dst = Join-Path $game $name
        if (Test-Path -LiteralPath $dst) { continue }
        $src = Join-Path $Root "extract\$l"
        if (-not (Test-GameDir $src)) {
            $inst = @(Get-ChildItem -LiteralPath (Join-Path $Root 'cd') -Filter 'setup_robin_hood_*.exe' -ErrorAction SilentlyContinue |
                      Where-Object { (Split-Path -Leaf (Get-UnpackDir $_.FullName)) -eq $l })
            if (-not $inst.Count) { continue }
            if (-not (Get-Command innoextract -ErrorAction SilentlyContinue)) {
                Warn "the other language is in $($inst[0].Name), but innoextract is not installed; left out"
                continue
            }
            $src = Expand-Installer $inst[0].FullName
        }
        if (-not (Test-Path -LiteralPath (Join-Path $src $name))) { Warn "no folder $name in $src; that language is left out"; continue }
        $part = "$dst.part"        # renamed when complete
        if (Test-Path -LiteralPath $part) { Remove-Item -LiteralPath $part -Recurse -Force }
        Copy-Item -LiteralPath (Join-Path $src $name) -Destination $part -Recurse
        $ed = Join-Path $part 'Edition'
        New-Item -ItemType Directory -Force (Join-Path $ed 'Interface'), (Join-Path $ed 'Levels') | Out-Null
        Copy-Item -LiteralPath (Join-Path $src 'DATA\Interface\Fonts') -Destination (Join-Path $ed 'Interface\Fonts') -Recurse
        foreach ($f in $EditionFiles) { Copy-Item -LiteralPath (Join-Path $src "DATA\$f") -Destination (Join-Path $ed $f) }
        Move-Item -LiteralPath $part -Destination $dst
        Ok "language added: $(@{ en = 'English'; pl = 'Polish' }[$l]) (F10, Language, in the game)"
    }
}

function Install-Recomp($game) {
    Step "Installing into $game"
    Assert-NotRunning $game
    Assert-Writable $game
    $exe  = Join-Path $game $ExeName
    $orig = Join-Path $game $OrigName
    if (-not (Test-Path -LiteralPath $orig)) {
        $h = Sha256 $exe
        if ($h -ne $KnownSha -and -not $AllowUnknownExe) { Die "$exe is not the original GOG exe (sha256 $h); not replacing it" }
        Move-Item -LiteralPath $exe -Destination $orig
        Ok "original kept as $OrigName"
    } else {
        Ok "original already kept as $OrigName"
    }
    Copy-Item -LiteralPath $HostExe -Destination $exe -Force
    Copy-Item -LiteralPath (Join-Path $Work "rebased\$ExeName") -Destination (Join-Path $game $ImageName) -Force
    $pdb = [IO.Path]::ChangeExtension($HostExe, '.pdb')      # names in a crash report
    if (Test-Path -LiteralPath $pdb) { Copy-Item -LiteralPath $pdb -Destination (Join-Path $game 'robin.pdb') -Force }
    # GOG's ddraw.dll (a wrapper, set with dxcfg.exe) is for the original game;
    # the recompiled one wraps the system's DirectDraw and must not load it. It
    # is renamed, not deleted; -Restore puts it back.
    $dd = Join-Path $game 'ddraw.dll'
    if (Test-Path -LiteralPath $dd) {
        Move-Item -LiteralPath $dd -Destination (Join-Path $game 'ddraw.gog.dll') -Force
        Ok "ddraw.dll (GOG's wrapper) set aside as ddraw.gog.dll"
    }
    if (-not $OneLanguage) { Add-Language $game }
    [ordered]@{
        installed    = (Get-Date).ToString('s')
        original     = $OrigName
        original_sha = Sha256 $orig
        recomp_sha   = Sha256 $exe
        image        = $ImageName
        build_type   = $BuildType
        source       = $Root
    } | ConvertTo-Json | Set-Content -LiteralPath (Join-Path $game $Manifest) -Encoding UTF8
    Ok "$ExeName is now the recompiled game (with $ImageName beside it)"
    Info "start it as before (GOG Galaxy, the shortcut, or $exe)."
    Info 'in the game: F10 the picture settings and the language, F11 full screen.'
    Info "undo: .\build.ps1 -Restore -GameDir `"$game`""
}

function Restore-Original($game) {
    Step "Restoring the original exe in $game"
    $orig = Join-Path $game $OrigName
    if (-not (Test-Path -LiteralPath $orig)) { Ok 'nothing to restore: no Game.original.exe there'; return }
    Assert-NotRunning $game
    Assert-Writable $game
    Move-Item -LiteralPath $orig -Destination (Join-Path $game $ExeName) -Force
    $dd = Join-Path $game 'ddraw.gog.dll'
    if (Test-Path -LiteralPath $dd) {
        Move-Item -LiteralPath $dd -Destination (Join-Path $game 'ddraw.dll') -Force
        Ok "GOG's ddraw.dll put back"
    }
    foreach ($f in @($ImageName, $Manifest, 'robin.pdb', 'robin_recomp.log', 'robin_crash.log', 'robin.reg', 'robin_recomp.ini')) {
        Remove-Item -LiteralPath (Join-Path $game $f) -ErrorAction SilentlyContinue
    }
    foreach ($name in $LanguageDirs.Values) {      # a language added by Add-Language, never the game's own
        $dir = Join-Path $game $name
        if (Test-Path -LiteralPath (Join-Path $dir 'Edition')) {
            Remove-Item -LiteralPath $dir -Recurse -Force
            Ok "the added language $name taken out"
        }
    }
    $h = Sha256 (Join-Path $game $ExeName)
    if ($h -eq $KnownSha) { Ok 'the original Game.exe is back (checksum matches); your saves are untouched' }
    else { Ok "Game.exe put back (sha256 $h)" }
}

# ------------------------------------------------------------------ main ----
Write-Host 'Robin Hood: The Legend of Sherwood - static recompilation for Windows' -ForegroundColor White

if ($Restore) {
    $g = Resolve-GameDir
    if (-not $g) { Die 'no game folder found; pass -GameDir' }
    Restore-Original $g
    exit 0
}

$game = Resolve-GameDir
$ready = Test-Requirements $game
if (-not $ready -and $InstallMissing) {
    Install-Missing
    $ready = Test-Requirements $game
}
if ($CheckOnly) { if ($ready) { exit 0 } else { exit 1 } }
if (-not $ready) { Die 'requirements missing (above). -InstallMissing gets what winget and pip can.' }

if (-not $game) { $game = Expand-Installer }
Build-All $game
Test-Host $game
if ($NoInstall) {
    Write-Host ''
    Ok "built $HostExe (not installed: -NoInstall)"
    Info "run it in place:  $HostExe --run --game `"$game`""
    exit 0
}
Install-Recomp $game
