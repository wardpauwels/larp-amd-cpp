# Tests the C++ port of apps/larp against the Rust program, byte for byte:
#  1. the command line: help screens, errors and exit codes of both programs on
#     a list of command lines (apps\larp\tests\cli-cases.txt), plain and in colour,
#     and the commands that need nothing the C++ port lacks, on real files;
#  2. app-dump (C++ and Rust) on real PE files and import libraries, on the names
#     nv-profile goes by, on LARP_VIEW_LIMIT readings, on generated SMBIOS tables,
#     on zip-logs from a prepared tree and on the mod loaders from a prepared tree;
#  3. the unit tests of the Rust modules, ported (app-dump selftest).
# The Rust programs must be built (cargo build --release -p larp, and with
# --example app-dump); pass -BuildRust to build them here.
param([switch]$BuildRust)
$ErrorActionPreference = 'Stop'
$root = (Resolve-Path "$PSScriptRoot\..").Path
$work = Join-Path $env:TEMP "larp-app-test-$PID"
New-Item -ItemType Directory $work | Out-Null
$fails = 0
function Fail($msg) { Write-Host "FAIL: $msg"; $script:fails++ }

if ($BuildRust) {
    Write-Host '[1/5] Building the Rust larp and app-dump...'
    Push-Location $root
    cargo build -q --release -p larp --example app-dump
    if ($LASTEXITCODE) { Pop-Location; throw 'Rust build failed' }
    cargo build -q --release -p larp
    if ($LASTEXITCODE) { Pop-Location; throw 'Rust build failed' }
    Pop-Location
}
$rustLarp = "$root\target\release\larp.exe"
$rustDump = "$root\target\release\examples\app-dump.exe"
foreach ($f in $rustLarp, $rustDump) { if (-not (Test-Path $f)) { throw "$f is missing: run with -BuildRust" } }

# The version both programs print: the Rust one's.
$version = ((& $rustLarp -V) -replace '^larp ', '').Trim()
Write-Host "[2/5] Building the C++ larp-partial and app-dump (version $version)..."
$env:LARP_RELEASE_VERSION = $version
cmd /c "`"$root\cpp\apps\larp\build.cmd`" >`"$work\build.log`" 2>&1"
if ($LASTEXITCODE) { Get-Content "$work\build.log" | Select-Object -Last 40; throw 'C++ build failed' }
Remove-Item Env:LARP_RELEASE_VERSION
$cppLarp = "$root\cpp\out\larp-partial.exe"
$cppDump = "$root\cpp\out\app-dump.exe"

# Each program under the name larp.exe, in a folder of its own (the usage lines carry it).
New-Item -ItemType Directory "$work\rust", "$work\cpp" | Out-Null
Copy-Item $rustLarp "$work\rust\larp.exe"
Copy-Item $cppLarp "$work\cpp\larp.exe"

function Quote($a) {
    if ($a -eq '' -or $a -match '[\s"]') { return '"' + ($a -replace '(\\*)"', '$1$1\"' -replace '(\\+)$', '$1$1') + '"' }
    return $a
}
$counter = 0
function Run($exe, [string[]]$arguments, $dir = $work) {
    $script:counter++
    $o = "$work\o$counter.txt"; $e = "$work\e$counter.txt"
    $argString = ($arguments | ForEach-Object { Quote $_ }) -join ' '
    $start = New-Object Diagnostics.ProcessStartInfo
    $start.FileName = $exe
    $start.Arguments = $argString
    $start.WorkingDirectory = $dir
    $start.UseShellExecute = $false
    $start.RedirectStandardOutput = $true
    $start.RedirectStandardError = $true
    $p = [Diagnostics.Process]::Start($start)
    $stdout = [IO.File]::Create($o)
    $stderr = [IO.File]::Create($e)
    try {
        $tasks = @($p.StandardOutput.BaseStream.CopyToAsync($stdout),
                   $p.StandardError.BaseStream.CopyToAsync($stderr))
        [Threading.Tasks.Task]::WaitAll([Threading.Tasks.Task[]]$tasks)
        $p.WaitForExit()
        $code = $p.ExitCode
    } finally {
        $stdout.Dispose()
        $stderr.Dispose()
        $p.Dispose()
    }
    [pscustomobject]@{ Code = $code; Out = [IO.File]::ReadAllBytes($o); Err = [IO.File]::ReadAllBytes($e); OutFile = $o; ErrFile = $e }
}
function Same($a, $b) {
    return $a.Code -eq $b.Code -and
        [Convert]::ToBase64String($a.Out) -eq [Convert]::ToBase64String($b.Out) -and
        [Convert]::ToBase64String($a.Err) -eq [Convert]::ToBase64String($b.Err)
}
function Split-Case($line) {
    $tokens = @()
    foreach ($m in [regex]::Matches($line, '"([^"]*)"|(\S+)')) {
        if ($m.Groups[1].Success) { $tokens += $m.Groups[1].Value } else { $tokens += $m.Groups[2].Value }
    }
    return , $tokens
}

# --- 1. the command line ---
Write-Host '[3/5] Comparing the command line...'
$cases = 0; $skipped = 0
Remove-Item Env:CLICOLOR_FORCE -ErrorAction SilentlyContinue
$env:LARP_GAME_DIR = ''
foreach ($line in Get-Content "$root\cpp\apps\larp\tests\cli-cases.txt") {
    if ($line -match '^\s*#' -or $line.Trim() -eq '') { continue }
    if ($line -eq '@color') { $env:CLICOLOR_FORCE = '1'; continue }
    if ($line -eq '@plain') { Remove-Item Env:CLICOLOR_FORCE -ErrorAction SilentlyContinue; continue }
    $tokens = Split-Case $line
    $a = Run "$work\rust\larp.exe" $tokens
    $b = Run "$work\cpp\larp.exe" $tokens
    if ([Text.Encoding]::UTF8.GetString($b.Err) -match 'is not in the C\+\+ port yet') { $skipped++; continue }
    $cases++
    if (-not (Same $a $b)) {
        Fail "command line: larp $line"
        Write-Host "  rust: $($a.OutFile) $($a.ErrFile) exit $($a.Code)"
        Write-Host "  cpp:  $($b.OutFile) $($b.ErrFile) exit $($b.Code)"
    }
}
Remove-Item Env:CLICOLOR_FORCE -ErrorAction SilentlyContinue
Write-Host "      $cases command lines compared, $skipped need crates not ported yet."

# Commands on real files.
$sys = "$env:SystemRoot\System32"
$lib = Get-ChildItem "${env:ProgramFiles(x86)}\Windows Kits\10\Lib" -Recurse -Filter kernel32.lib -ErrorAction SilentlyContinue | Select-Object -First 1
$real = @(
    @('inspect', "$sys\kernel32.dll"), @('inspect', "$sys\kernel32.dll", '--imports', '--exports'),
    @('inspect', "$sys\notepad.exe", '--imports'), @('inspect', "$sys\drivers\etc\hosts"), @('inspect', "$work\nothere.dll"),
    @('inspect', $work), @('--lang', 'de', 'inspect', "$sys\d3d12.dll"),
    @('config'), @('--lang', 'fr', 'config'), @('--lang', 'zh-CN', 'config'), @('--lang', 'auto', 'config'),
    @('nv-profile'), @('nv-profile', '--exe', 'foo', '--exe', 'bar.EXE')
)
if ($lib) { $real += , @('lib-exports', $lib.FullName); $real += , @('lib-exports', $lib.FullName, '--list') }
$real += , @('lib-exports', "$sys\kernel32.dll")
$shaderFixtures = Get-ChildItem "$root\target\shader-replace" -Filter *.dxil -ErrorAction SilentlyContinue |
    Select-Object -First 4 -ExpandProperty FullName
foreach ($fixture in $shaderFixtures) {
    $real += , @('shader-info', '--disasm', $fixture)
}
foreach ($envset in @(@{ G = ''; C = ''; D = '' }, @{ G = $work; C = "$work\c"; D = "$work\d" }, @{ G = "$work\nope"; C = ''; D = '' }, @{ G = $root; C = ''; D = '' })) {
    $env:LARP_GAME_DIR = $envset.G; $env:LARP_CACHE_DIR = $envset.C; $env:LARP_DATA_DIR = $envset.D
    foreach ($c in $real) {
        if ($c[0] -ne 'config' -and $c.Count -gt 0 -and $envset.G -ne '') { continue }
        $a = Run "$work\rust\larp.exe" $c
        $b = Run "$work\cpp\larp.exe" $c
        if (-not (Same $a $b)) { Fail "larp $($c -join ' ') (game '$($envset.G)')"; Write-Host "  $($a.OutFile) $($b.OutFile) / $($a.ErrFile) $($b.ErrFile)" }
    }
}
Remove-Item Env:LARP_GAME_DIR, Env:LARP_CACHE_DIR, Env:LARP_DATA_DIR -ErrorAction SilentlyContinue

# --- 2. app-dump ---
Write-Host '[4/5] Comparing app-dump...'
$files = @()
$files += Get-ChildItem $sys -Filter *.dll | Select-Object -First 500 | ForEach-Object FullName
$files += Get-ChildItem $sys -Filter *.exe | Select-Object -First 100 | ForEach-Object FullName
$files += "$root\Cargo.toml", "$work\nothere.dll", $work
New-Item -ItemType File "$work\empty.bin" | Out-Null
$files += "$work\empty.bin"
Set-Content "$work\files.txt" $files
$libs = @(Get-ChildItem "${env:ProgramFiles(x86)}\Windows Kits\10\Lib" -Recurse -Filter *.lib -ErrorAction SilentlyContinue | Where-Object { $_.FullName -match '\\um\\x64\\' } | Select-Object -First 80 | ForEach-Object FullName)
$libs += "$sys\kernel32.dll"
Set-Content "$work\libs.txt" $libs
function Dump($mode, $arguments, $label) {
    $a = Run $rustDump (@($mode) + $arguments)
    $b = Run $cppDump (@($mode) + $arguments)
    if (-not (Same $a $b)) { Fail "app-dump $label"; Write-Host "  $($a.OutFile) $($b.OutFile) / $($a.ErrFile) $($b.ErrFile)" }
    else { Write-Host ("      app-dump {0}: same ({1:N0} bytes)" -f $label, $a.Out.Length) }
}
Dump 'inspect' @("@$work\files.txt") "inspect on $($files.Count) files"
Dump 'lib' @("@$work\libs.txt") "lib-exports on $($libs.Count) files"
Dump 'names' @('-') 'names (no own)'
Dump 'names' @('larp.exe', 'a', 'B.EXE', 'b.exe', 'C:\x\y\z', 'q/r.EXE', '  s  ', '', ' ', 'larp', 'LARP.EXE', '.exe', 'é') 'names (many)'
Dump 'names' @('C:\Games\Other.exe', '--', 'one two') 'names (own)'
Dump 'limit' @(' 1024 ', '1024', '+5', '-1', '', ' ', 'abc', '4294967295', '4294967296', "`t7`n", '1 2', '0x10', '00012', '٣', '+', '1_0') 'limit'
foreach ($seed in 1, 77, 4242) { Dump 'smbios' @("$seed", '20000') "smbios seed $seed" }
Dump 'ui-pool' @('1920', '1080', '2560', '1440', '3840', '2160', '1664', '936',
    '1280', '720', '0', '0', '128', '129', '3440', '1440', '4294967295', '4294967295') 'UI pool byte sizes'

# zip-logs from a prepared tree.
function Prepare-Tree($name) {
    $t = "$work\$name"
    New-Item -ItemType Directory "$t\bin", "$t\logs", "$t\data\TITLE1", "$t\data\T2", "$t\data\EMPTY" | Out-Null
    $user = $env:USERNAME
    $utf16le = [Text.Encoding]::Unicode.GetPreamble() + [Text.Encoding]::Unicode.GetBytes("INFO mods: C:\Users\$user\Larp\bin\larp.exe`r`nc:\users\$user\x C:/Users/$user/y`r`nERROR device removed`r`n")
    [IO.File]::WriteAllBytes("$t\logs\play.log", $utf16le)
    [IO.File]::WriteAllBytes("$t\logs\b.LOG", [Text.Encoding]::UTF8.GetBytes("utf8 log C:\Users\$user\here é`n"))
    [IO.File]::WriteAllBytes("$t\logs\c.log", [byte[]](0x63, 0x61, 0x66, 0xE9, 0x20, 0x63, 0x72, 0x61, 0x73, 0x68))
    [IO.File]::WriteAllBytes("$t\logs\d.log", [Text.Encoding]::BigEndianUnicode.GetPreamble() + [Text.Encoding]::BigEndianUnicode.GetBytes("big endian é ok"))
    [IO.File]::WriteAllBytes("$t\logs\e.log", [byte[]](0xFF, 0xFE, 0x6F, 0x00, 0x6B, 0x00, 0x21))
    [IO.File]::WriteAllBytes("$t\logs\f.log", [byte[]](0xEF, 0xBB, 0xBF) + [Text.Encoding]::UTF8.GetBytes('key = 1'))
    Set-Content "$t\logs\ignored.txt" 'not a log'
    New-Item -ItemType Directory "$t\logs\sub.log" | Out-Null
    Set-Content "$t\options.ini" "[a]`nb=1`nC:\Users\$user\x"
    Set-Content "$t\controls.ini" 'x=y'
    Set-Content "$t\data\TITLE1\crashes.log" "crash at +0x19f4f58 in C:\Users\$user\z"
    Set-Content "$t\data\TITLE1\settings.ini" 'k=v'
    [IO.File]::WriteAllBytes("$t\data\T2\settings.ini", [Text.Encoding]::BigEndianUnicode.GetPreamble() + [Text.Encoding]::BigEndianUnicode.GetBytes('big=1'))
    return $t
}
foreach ($pair in @(@('rust', $rustDump), @('cpp', $cppDump))) {
    $t = Prepare-Tree "zip-$($pair[0])"
    Copy-Item $pair[1] "$t\bin\app-dump.exe"
}
$env:LARP_RELEASE_VERSION = $null
$za = Run "$work\zip-rust\bin\app-dump.exe" @('zip-logs')
$zb = Run "$work\zip-cpp\bin\app-dump.exe" @('zip-logs')
$norm = { param($r, $t) ([Text.Encoding]::UTF8.GetString($r.Out) -replace [regex]::Escape($t), '<root>' -replace 'larp-logs-\d+\.zip', 'larp-logs-N.zip') }
$na = & $norm $za "$work\zip-rust"; $nb = & $norm $zb "$work\zip-cpp"
$zipA = Get-ChildItem "$work\zip-rust\logs\larp-logs-*.zip" | Select-Object -First 1
$zipB = Get-ChildItem "$work\zip-cpp\logs\larp-logs-*.zip" | Select-Object -First 1
if ($na -ne $nb -or $za.Code -ne $zb.Code) { Fail 'zip-logs output'; Write-Host $na; Write-Host $nb }
elseif (-not $zipA -or -not $zipB) { Fail 'zip-logs wrote no zip' }
elseif ([Convert]::ToBase64String([IO.File]::ReadAllBytes($zipA.FullName)) -ne [Convert]::ToBase64String([IO.File]::ReadAllBytes($zipB.FullName))) { Fail "zip-logs: the zips differ ($($zipA.FullName), $($zipB.FullName))" }
else { Write-Host "      zip-logs: same output and the same zip ($($zipA.Length) bytes)" }
# the zip in the root when there is no logs folder, and LARP_DATA_DIR elsewhere
foreach ($pair in @(@('rust', $rustDump), @('cpp', $cppDump))) {
    $t = "$work\zip2-$($pair[0])"
    New-Item -ItemType Directory "$t\bin", "$t\elsewhere\X" | Out-Null
    Set-Content "$t\elsewhere\X\settings.ini" 'moved=1'
    Copy-Item $pair[1] "$t\bin\app-dump.exe"
    $env:LARP_DATA_DIR = "$t\elsewhere"
    $r = Run "$t\bin\app-dump.exe" @('zip-logs')
    Remove-Item Env:LARP_DATA_DIR
    New-Item -ItemType File "$t\code.txt" -Value ([string]$r.Code) | Out-Null
    [IO.File]::WriteAllBytes("$t\stdout.txt", [Text.Encoding]::UTF8.GetBytes(([Text.Encoding]::UTF8.GetString($r.Out) -replace [regex]::Escape($t), '<root>' -replace 'larp-logs-\d+\.zip', 'larp-logs-N.zip')))
}
$z1 = Get-ChildItem "$work\zip2-rust\larp-logs-*.zip" | Select-Object -First 1
$z2 = Get-ChildItem "$work\zip2-cpp\larp-logs-*.zip" | Select-Object -First 1
if (-not $z1 -or -not $z2 -or [Convert]::ToBase64String([IO.File]::ReadAllBytes($z1.FullName)) -ne [Convert]::ToBase64String([IO.File]::ReadAllBytes($z2.FullName)) -or
    (Get-Content "$work\zip2-rust\stdout.txt" -Raw) -ne (Get-Content "$work\zip2-cpp\stdout.txt" -Raw)) { Fail 'zip-logs without a logs folder, LARP_DATA_DIR elsewhere' }
else { Write-Host '      zip-logs (no logs folder, LARP_DATA_DIR elsewhere): same' }

# the mod loaders from a prepared tree
$dllA = "$sys\msimg32.dll"; $dllB = "$sys\version.dll"
foreach ($scenario in @(
        @{ Name = 'mods'; Env = @{ LARP_LOG = 'info' } },
        @{ Name = 'mfg-dll'; Env = @{ LARP_LOG = 'info'; MFG = 'dll' } },
        @{ Name = 'mfg-bad'; Env = @{ LARP_LOG = 'info'; MFG = 'bad' } },
        @{ Name = 'mfg-flag'; Env = @{ LARP_LOG = 'info'; LARP_MFG_UNLOCKER = ' 1 ' } },
        @{ Name = 'mfg-flag-found'; Env = @{ LARP_LOG = 'info'; LARP_MFG_UNLOCKER = '1'; FOUND = '1' } },
        @{ Name = 'no-mods'; Env = @{ LARP_LOG = 'info'; LARP_NO_MODS = '1' } })) {
    $res = @{}
    foreach ($pair in @(@('rust', $rustDump), @('cpp', $cppDump))) {
        $t = "$work\mods-$($scenario.Name)-$($pair[0])"
        New-Item -ItemType Directory "$t\bin\mods", "$t\mods", "$t\lad\larp\mods", "$t\lad\larp\mfg" | Out-Null
        Copy-Item $pair[1] "$t\bin\app-dump.exe"
        Copy-Item $dllA "$t\mods\one.dll"; Copy-Item $dllB "$t\mods\Two.ASI"
        Set-Content "$t\mods\bad.dll" 'not a dll'
        Set-Content "$t\mods\ignored.txt" 'x'
        Copy-Item $dllA "$t\bin\mods\ONE.dll"; Copy-Item $dllB "$t\bin\mods\three.asi"
        Copy-Item $dllB "$t\lad\larp\mods\four.DLL"; Copy-Item $dllA "$t\lad\larp\mods\two.asi"
        $saved = @{}
        foreach ($k in 'LARP_LOG', 'LARP_MFG_UNLOCKER', 'LARP_NO_MODS', 'LARP_MFG_UNLOCKER_DLL', 'LOCALAPPDATA') { $saved[$k] = [Environment]::GetEnvironmentVariable($k) }
        $env:LOCALAPPDATA = "$t\lad"
        foreach ($k in $scenario.Env.Keys) { if ($k -notin 'MFG', 'FOUND') { [Environment]::SetEnvironmentVariable($k, $scenario.Env[$k]) } }
        if ($scenario.Env.MFG -eq 'dll') { $env:LARP_MFG_UNLOCKER_DLL = $dllB }
        if ($scenario.Env.MFG -eq 'bad') { $env:LARP_MFG_UNLOCKER_DLL = "$t\mods\bad.dll" }
        if ($scenario.Env.FOUND) { Copy-Item $dllA "$t\lad\larp\mfg\winmm.dll" }
        $r = Run "$t\bin\app-dump.exe" @('mods')
        foreach ($k in $saved.Keys) { [Environment]::SetEnvironmentVariable($k, $saved[$k]) }
        $res[$pair[0]] = @{ Code = $r.Code; Out = ([Text.Encoding]::UTF8.GetString($r.Out) -replace [regex]::Escape($t), '<root>'); Err = ([Text.Encoding]::UTF8.GetString($r.Err) -replace [regex]::Escape($t), '<root>' -replace 'T\d\d:\d\d:\d\d\.\d+Z', 'T00:00:00.0Z' -replace '\d{4}-\d{2}-\d{2}T00:00:00\.0Z', '<time>' -replace 'app_dump::mods', 'larp::mods') }
    }
    if ($res.rust.Code -ne $res.cpp.Code -or $res.rust.Out -ne $res.cpp.Out -or $res.rust.Err -ne $res.cpp.Err) {
        Fail "mod loaders: $($scenario.Name)"
        Write-Host "--- rust`n$($res.rust.Out)`n$($res.rust.Err)`n--- cpp`n$($res.cpp.Out)`n$($res.cpp.Err)"
    } else { Write-Host ("      mod loaders ({0}): same ({1} lines of output)" -f $scenario.Name, ($res.rust.Err -split "`n").Count) }
}

# --- 3. the ported unit tests ---
# the ultrawide patches, applied to an image made of the stock bytes the C++ port lists
$uwStock = "$work\uw-stock.txt"
& $cppDump ultrawide-stock $uwStock
foreach ($c in @('3440 1440 0', '2560 1080 0', '3840 1600 0', '5120 1440 0', '5120 1440 1', '2560 1440 0', '3840 2160 0', '7680 2160 0', '1280 540 0', '0 0 0', '10 3 0')) {
    $res = @{}
    foreach ($pair in @(@('rust', $rustDump), @('cpp', $cppDump))) {
        $saved = $env:LARP_LOG; $env:LARP_LOG = 'info'
        $r = Run $pair[1] (@('ultrawide') + $c.Split(' ') + @($uwStock))
        $env:LARP_LOG = $saved
        $res[$pair[0]] = @{ Code = $r.Code; Out = [Text.Encoding]::UTF8.GetString($r.Out); Err = ([Text.Encoding]::UTF8.GetString($r.Err) -replace '\x1b\[\d+(;\d+)*m', '' -replace '\d{4}-\d\d-\d\dT[\d:.]+Z', '' -replace '(app_dump|larp)::ultrawide', 'T') }
    }
    if ($res.rust.Code -ne $res.cpp.Code -or $res.rust.Out -ne $res.cpp.Out -or $res.rust.Err -ne $res.cpp.Err) { Fail "ultrawide patches at $c" }
    else { Write-Host "      ultrawide $c : same patched bytes and log" }
}

Write-Host '[5/5] The unit tests of the Rust modules, ported...'
$st = Run $cppDump @('selftest')
if ($st.Code -ne 0) { Fail 'selftest'; [Text.Encoding]::UTF8.GetString($st.Out) | Write-Host } else { Write-Host '      selftest: ALL PASS' }

Write-Host ''
if ($fails -eq 0) { Write-Host 'PASS: the C++ larp command line and the logic of apps/larp match the Rust program.'; Write-Host "(The outputs are in $work)" }
else { Write-Host "FAIL: $fails differences (the outputs are in $work)"; exit 1 }
