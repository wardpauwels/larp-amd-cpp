# Tests the C++ larp-pipeline against the Rust crate. test-pipeline.cmd builds
# both pipeline-dump tools and runs this; it can also be run on its own once
# they are built. Every case runs both tools with the same arguments and
# environment, on a cache directory set up the same way, and compares stdout,
# stderr (log timestamps replaced by TS) and the exit code byte for byte.
# Exits 0 on PASS, 1 on FAIL.
param(
    [string]$Rust = "$PSScriptRoot\..\target\release\examples\pipeline-dump.exe",
    [string]$Cpp = "$PSScriptRoot\out\pipeline-dump.exe",
    # The same tools with the diagnostics logger (Rust: larp-core/diagnostics).
    [string]$RustDiag = "$PSScriptRoot\..\target\release\examples\pipeline-dump-diag.exe",
    [string]$CppDiag = "$PSScriptRoot\out\pipeline-dump-diag.exe",
    [string]$Work = "$env:TEMP\larp-pipeline-test"
)
$ErrorActionPreference = 'Stop'
$Root = (Resolve-Path "$PSScriptRoot\..").Path
$Latin1 = [Text.Encoding]::GetEncoding(28591)
if (Test-Path $Work) { Remove-Item -Recurse -Force $Work }
New-Item -ItemType Directory $Work | Out-Null
$Sandbox = Join-Path $Work 'sandbox'

# Quotes one argument the way the MSVC runtime and Rust's std split them.
function Format-Arg([string]$a) {
    if ($a.Length -gt 0 -and $a -notmatch '[\s"]') { return $a }
    $sb = New-Object Text.StringBuilder '"'
    $slashes = 0
    foreach ($ch in $a.ToCharArray()) {
        if ($ch -eq '\') { $slashes++; continue }
        if ($ch -eq '"') { [void]$sb.Append('\', 2 * $slashes + 1) }
        elseif ($slashes) { [void]$sb.Append('\', $slashes) }
        $slashes = 0
        [void]$sb.Append($ch)
    }
    [void]$sb.Append('\', 2 * $slashes).Append('"')
    $sb.ToString()
}

# The variables a case may set; all are removed first, then the case's own set.
$Owned = 'LARP_LOG', 'RUST_LOG', 'NO_COLOR'

function Invoke-Dump([string]$exe, [string[]]$argv, [hashtable]$vars) {
    $psi = New-Object Diagnostics.ProcessStartInfo $exe
    $psi.Arguments = ($argv | ForEach-Object { Format-Arg $_ }) -join ' '
    $psi.UseShellExecute = $false
    $psi.WorkingDirectory = $Root
    $psi.RedirectStandardOutput = $true
    $psi.RedirectStandardError = $true
    $psi.StandardOutputEncoding = $Latin1
    $psi.StandardErrorEncoding = $Latin1
    foreach ($k in $Owned) { $psi.EnvironmentVariables.Remove($k) }
    foreach ($k in $vars.Keys) { $psi.EnvironmentVariables[$k] = $vars[$k] }
    $p = [Diagnostics.Process]::Start($psi)
    $err = $p.StandardError.ReadToEndAsync()
    $out = $p.StandardOutput.ReadToEnd()
    $p.WaitForExit()
    [pscustomobject]@{ Out = $out; Err = $err.Result; Code = $p.ExitCode }
}

$script:Cases = 0
$script:Lines = 0
function Compare-Case([string]$name, [string[]]$argv, [hashtable]$vars = @{}, [scriptblock]$setup = $null,
    [string[]]$pair = @($Rust, $Cpp)) {
    $results = foreach ($exe in $pair) {
        if ($setup) { & $setup }
        Invoke-Dump $exe $argv $vars
    }
    $ts = '\d{4}-\d\d-\d\dT\d\d:\d\d:\d\d\.\d{6}Z'
    $r = $results[0]; $c = $results[1]
    $rText = "exit $($r.Code)`n$($r.Out)`n--- stderr`n$($r.Err -replace $ts, 'TS')"
    $cText = "exit $($c.Code)`n$($c.Out)`n--- stderr`n$($c.Err -replace $ts, 'TS')"
    $safe = $name -replace '[^\w.-]', '_'
    [IO.File]::WriteAllText("$Work\$safe-rust.txt", $rText, $Latin1)
    [IO.File]::WriteAllText("$Work\$safe-cpp.txt", $cText, $Latin1)
    if ($rText -cne $cText) {
        Write-Host "FAIL: $name differs. See:"
        Write-Host "  fc /b `"$Work\$safe-rust.txt`" `"$Work\$safe-cpp.txt`""
        exit 1
    }
    $n = ($rText -split "`n").Count
    $script:Cases++
    $script:Lines += $n
    Write-Host ("      {0}: {1} lines, same output." -f $name, $n)
}

# --- keys and usage -----------------------------------------------------------
Compare-Case 'keys' @('keys')
Compare-Case 'usage' @()
Compare-Case 'usage-extra' @('cache', 'a', 'b')

# --- cache --------------------------------------------------------------------
# Each case sets the sandbox up afresh before each tool runs.
$S = $Sandbox
$fresh = { if (Test-Path $Sandbox) { Remove-Item -Recurse -Force $Sandbox }; New-Item -ItemType Directory $Sandbox | Out-Null }
# A cache the Rust tool has filled once: the conversions are now hits.
$filled = { & $fresh; Invoke-Dump $Rust @('cache', "$Sandbox\c") @{} | Out-Null }
$withFile = { & $fresh; Set-Content "$Sandbox\file.txt" 'x' }
Push-Location $Root
$RelSandbox = Resolve-Path -Relative $Work
Pop-Location
$RelSandbox = "$RelSandbox\sandbox"
$Uni = "$([char]0x8BBE)$([char]0x7F6E) $([char]0xE9)"
$caches = [ordered]@{
    'cache'            = @("$S\c", @{}, $fresh)
    'cache-trace'      = @("$S\c", @{ LARP_LOG = 'trace' }, $fresh)
    'cache-target'     = @("$S\c", @{ LARP_LOG = 'larp_pipeline::cache=trace,off' }, $fresh)
    'cache-no-color'   = @("$S\c", @{ LARP_LOG = 'trace'; NO_COLOR = '1' }, $fresh)
    'cache-filled'     = @("$S\c", @{ LARP_LOG = 'trace' }, $filled)
    'cache-deep'       = @("$S\a\b\c", @{ LARP_LOG = 'trace' }, $fresh)
    'cache-slash'      = @("$S\c\", @{ LARP_LOG = 'trace' }, $fresh)
    'cache-forward'    = @("$S/c/d", @{ LARP_LOG = 'trace' }, $fresh)
    'cache-verbatim'   = @("\\?\$S\c", @{ LARP_LOG = 'trace' }, $fresh)
    'cache-relative'   = @("$RelSandbox\c", @{ LARP_LOG = 'trace' }, $fresh)
    'cache-unicode'    = @("$S\$Uni", @{ LARP_LOG = 'trace' }, $fresh)
    'cache-in-repo'    = @("$Root\target\pipeline-cache", @{}, $fresh)
    'cache-repo-rel'   = @('target\pipeline-cache', @{}, $fresh)
    'cache-on-file'    = @("$S\file.txt", @{}, $withFile)
    'cache-under-file' = @("$S\file.txt\c", @{}, $withFile)
}
foreach ($name in $caches.Keys) {
    $dir, $vars, $setup = $caches[$name]
    Compare-Case $name @('cache', $dir) $vars $setup
}
# The diagnostics build lets the hit events (trace) through.
foreach ($name in $caches.Keys) {
    $dir, $vars, $setup = $caches[$name]
    Compare-Case ($name -replace '^cache', 'diag') @('cache', $dir) $vars $setup -pair @($RustDiag, $CppDiag)
}
if (Test-Path "$Root\target\pipeline-cache") { throw 'a cache was created inside the repository' }

Write-Host ''
Write-Host "PASS: the C++ larp-pipeline gives exactly what the Rust one gives ($script:Cases cases, $script:Lines lines)."
Write-Host "(The outputs are in $Work)"
exit 0
