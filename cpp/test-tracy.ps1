# Tests the C++ larp-tracy against the Rust crate. test-tracy.cmd builds the
# tools and runs this. Each tracy-dump is built twice, without Tracy and with
# it (Rust: the `tracy` feature; C++: LARP_TRACY). Every case runs the Rust
# and the C++ tool with the same arguments and environment and compares
# stdout and stderr byte for byte; with a profiler (cpp\out\tracy-catch.exe,
# a small one of our own) also everything the profiler was sent. Exits 0 on
# PASS, 1 on FAIL.
param(
    [string]$Work = "$env:TEMP\larp-tracy-test"
)
$ErrorActionPreference = 'Stop'
$Root = (Resolve-Path "$PSScriptRoot\..").Path
$Off = @("$Root\target\release\examples\tracy-dump.exe", "$PSScriptRoot\out\tracy-dump.exe")
$On = @("$Root\target\release\examples\tracy-dump-on.exe", "$PSScriptRoot\out\tracy-dump-on.exe")
$Catcher = "$PSScriptRoot\out\tracy-catch.exe"
$Latin1 = [Text.Encoding]::GetEncoding(28591)
if (Test-Path $Work) { Remove-Item -Recurse -Force $Work }
New-Item -ItemType Directory $Work | Out-Null

# The variables a case may set; all are removed first, then the case's own.
$Owned = 'LARP_TRACY_WAIT', 'LARP_TRACY_FINE', 'TRACY_PORT', 'TRACY_NO_EXIT', 'TRACY_NO_INVARIANT_CHECK'

function Start-Tool([string]$exe, [string[]]$argv, [hashtable]$vars) {
    $psi = New-Object Diagnostics.ProcessStartInfo $exe
    $psi.Arguments = ($argv | ForEach-Object { if ($_ -match '[\s"]' -or $_ -eq '') { '"' + $_ + '"' } else { $_ } }) -join ' '
    $psi.UseShellExecute = $false
    $psi.WorkingDirectory = $Root
    $psi.RedirectStandardOutput = $true
    $psi.RedirectStandardError = $true
    $psi.StandardOutputEncoding = $Latin1
    $psi.StandardErrorEncoding = $Latin1
    foreach ($k in $Owned) { $psi.EnvironmentVariables.Remove($k) }
    # Tracy loads symbols (SymInitialize) on a thread of its own when it
    # starts; a tool that ends at once can end in the middle of it, and Tracy
    # then prints "SymInitialize FAILED", in either language. Nothing here
    # sends call stacks, so the symbols are left for later.
    $psi.EnvironmentVariables['TRACY_SYMBOL_OFFLINE_RESOLVE'] = '1'
    foreach ($k in $vars.Keys) { $psi.EnvironmentVariables[$k] = $vars[$k] }
    $p = [Diagnostics.Process]::Start($psi)
    [pscustomobject]@{ P = $p; Err = $p.StandardError.ReadToEndAsync(); Out = $p.StandardOutput.ReadToEndAsync() }
}

function Wait-Tool($t, [int]$seconds = 60) {
    if (-not $t.P.WaitForExit($seconds * 1000)) {
        $t.P.Kill()
        throw "a tool took more than $seconds s"
    }
    $t.P.WaitForExit()
    "exit $($t.P.ExitCode)`n$($t.Out.Result)`n--- stderr`n$($t.Err.Result)"
}

$script:Cases = 0
$script:Lines = 0
$script:Port = 18000 + (Get-Random -Maximum 1000)
function Compare-Case([string]$name, [string[]]$pair, [string[]]$argv, [hashtable]$vars = @{}, [switch]$profiler,
    [switch]$timed) {
    $texts = foreach ($exe in $pair) {
        $v = @{} + $vars
        $catch = $null
        if ($profiler) {
            $script:Port++
            $v['TRACY_PORT'] = "$script:Port"
            $catch = Start-Tool $Catcher @("$script:Port", '30') @{}
        }
        $text = Wait-Tool (Start-Tool $exe $argv $v)
        if ($catch) { $text += "`n--- profiler`n" + (Wait-Tool $catch) }
        # How long a wait took is not the same twice.
        if ($timed) { $text = $text -replace 'after \d+\.\d s', 'after N s' }
        $text
    }
    $safe = $name -replace '[^\w.-]', '_'
    [IO.File]::WriteAllText("$Work\$safe-rust.txt", $texts[0], $Latin1)
    [IO.File]::WriteAllText("$Work\$safe-cpp.txt", $texts[1], $Latin1)
    if ($texts[0] -cne $texts[1]) {
        Write-Host "FAIL: $name differs. See:"
        Write-Host "  fc /b `"$Work\$safe-rust.txt`" `"$Work\$safe-cpp.txt`""
        exit 1
    }
    $n = ($texts[0] -split "`n").Count
    $script:Cases++
    $script:Lines += $n
    Write-Host ("      {0}: {1} lines, same output." -f $name, $n)
}

# --- LARP_TRACY_WAIT as an f64 --------------------------------------------------
$numbers = @(
    '0', '1', '-1', '+1', '1.', '1.5', '.5', '+.5', '-.5', '.', '', '+', '-', 'e5', '1e5', '1E5', '1e+5', '1e-5',
    '1e', '1e+', '1e-', 'inf', '-inf', '+inf', 'INF', 'iNf', 'infinity', 'Infinity', '-infinity', 'infinit', 'infinityy',
    'nan', 'NaN', 'NAN', '-nan', '+nan', 'nan(1)', ' 1', '1 ', '1_0', '0x10', '1e400', '-1e400', '1e-400', '-1e-400',
    '2.2250738585072011e-308', '2.2250738585072014e-308', '4.9e-324', '2.5e-324', '2.4703282292062328e-324',
    '2.4703282292062327e-324', '0.1', '0.30000000000000004', '9007199254740993', '1.7976931348623157e308',
    '1.7976931348623158e308', '1.7976931348623159e308', ('1' + '0' * 400), ('0.' + '0' * 400 + '1'),
    ('1' * 800 + 'e-780'), '00001', '1.0e0010', '1e5.5', '1.2.3', '--1', '+-1', 'e', 'E', 'in', 'na', [string][char]0x663, [string][char]0xFF11,
    '1e+0', '0e0', '-0', '-0.0', '+0.0', '0.000000000000000000000000000000000000000000001e45', '1e2147483648',
    '1e-2147483649', '123456789012345678901234567890'
)
[IO.File]::WriteAllText("$Work\numbers.txt", ($numbers -join "`n") + "`n", (New-Object Text.UTF8Encoding $false))
Compare-Case 'parse' $Off @('parse', "$Work\numbers.txt")

# --- without Tracy: nothing happens ---------------------------------------------
Compare-Case 'off' $Off @('run')
Compare-Case 'off-wait-fine' $Off @('run') @{ LARP_TRACY_WAIT = '5'; LARP_TRACY_FINE = '1' }

# --- with Tracy, no profiler ----------------------------------------------------
$quiet = @{ TRACY_PORT = '18999' }
Compare-Case 'on' $On @('run') $quiet
foreach ($wait in '0', '-1', 'nan', '-inf', 'abc', '', ' 0', '1e-400', '+0.0', '-0', '0.000001') {
    Compare-Case "on-wait-[$wait]" $On @('run') ($quiet + @{ LARP_TRACY_WAIT = $wait })
}
Compare-Case 'on-wait-0.3' $On @('run') ($quiet + @{ LARP_TRACY_WAIT = '0.3' }) -timed
foreach ($fine in '1', '0', '', '1 ', ' 1', 'true', '11') {
    Compare-Case "on-fine-[$fine]" $On @('run') ($quiet + @{ LARP_TRACY_FINE = $fine })
}

# --- with Tracy and a profiler: what it is sent ----------------------------------
Compare-Case 'profiled' $On @('run') @{ LARP_TRACY_WAIT = '20' } -profiler -timed
Compare-Case 'profiled-fine' $On @('run') @{ LARP_TRACY_WAIT = '20'; LARP_TRACY_FINE = '1' } -profiler -timed

Write-Host ''
Write-Host "PASS: the C++ larp-tracy gives exactly what the Rust one gives ($script:Cases cases, $script:Lines lines)."
Write-Host "(The outputs are in $Work)"
exit 0
