# Tests the C++ larp-core against the Rust crate. test-core.cmd builds both
# core-dump tools and runs this; it can also be run on its own once they are
# built. Every case runs both tools with the same arguments and environment and
# compares stdout and stderr byte for byte (log timestamps excepted: they are
# replaced by TS first). Exits 0 on PASS, 1 on FAIL.
param(
    [string]$Rust = "$PSScriptRoot\..\target\release\examples\core-dump.exe",
    [string]$Cpp = "$PSScriptRoot\out\core-dump.exe",
    # The same tools built with diagnostics (Rust feature / C++ LARP_DIAGNOSTICS).
    [string]$RustDiag = "$PSScriptRoot\..\target\release\examples\core-dump-diag.exe",
    [string]$CppDiag = "$PSScriptRoot\out\core-dump-diag.exe",
    [string]$Work = "$env:TEMP\larp-core-test"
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
# A value of '' is set as an empty variable, which cmd and $env: cannot do.
$Owned = 'LARP_LOG', 'RUST_LOG', 'NO_COLOR', 'LARP_LANGUAGE', 'LARP_GAME_DIR',
    'LARP_CACHE_DIR', 'LARP_DATA_DIR', 'LOCALAPPDATA', 'XDG_CACHE_HOME', 'HOME'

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

# --- pad and i18n -------------------------------------------------------------
Compare-Case 'pad' @('pad')
$keys = (Get-Content -Raw -Encoding UTF8 "$Root\locales\en.json" | ConvertFrom-Json).messages.PSObject.Properties.Name
$keys += 'missing.key', '', 'advisor', 'ADVISOR.NV_HEAP_FIX'
[IO.File]::WriteAllLines("$Work\keys.txt", [string[]]$keys)
Compare-Case 'i18n' @('i18n', "$Work\keys.txt")
Compare-Case 'i18n-lang-env' @('i18n', "$Work\keys.txt") @{ LARP_LANGUAGE = 'de' }

# --- policy -------------------------------------------------------------------
New-Item -ItemType Directory "$Work\outside" | Out-Null
$paths = @(
    $Root, "$Root\", "$Root\cpp", "$Root\cpp\nonexistent\deeper", "$Root\..", "$Root\..\larp-amd\crates",
    $Root.ToLower(), $Root.Replace('\', '/'), "\\?\$Root\crates", "\\?\$Root\crates\..\..",
    '.', '..', 'crates', 'nonexistent', 'crates\..\..', '', 'C:', 'C:\', 'C:\nope\a\..', 'C:\nope\..\nope2',
    "$Work\outside", "$Work\outside\new\dir", "$Work\outside\..\..", 'NUL', '\\.\pipe\none', '\\localhost\c$\Windows',
    "$Root\Cargo.toml", "$Root\Cargo.toml\x", 'with space', "$env:SystemRoot", 'Z:\no\such\drive'
)
Compare-Case 'policy' (@('policy') + $paths)

# --- config -------------------------------------------------------------------
$subs = @('shaders', 'a\b', 'a/b/c', '..', '', '.', '..\x', "$Root\crates", "$Work\outside\abs", 'nul', 'x:y')
$fresh = { if (Test-Path $Sandbox) { Remove-Item -Recurse -Force $Sandbox }; New-Item -ItemType Directory $Sandbox | Out-Null }
$S = $Sandbox
# The sandbox seen from the repository root (the tools' working directory).
Push-Location $Root
$RelSandbox = Resolve-Path -Relative $Work
Pop-Location
$RelSandbox = "$RelSandbox\sandbox"
$configs = [ordered]@{
    'config-local'     = @{ LOCALAPPDATA = "$S\local" }
    'config-xdg'       = @{ XDG_CACHE_HOME = "$S\xdg" }
    'config-home'      = @{ HOME = "$S\home" }
    'config-none'      = @{}
    'config-empty-local' = @{ LOCALAPPDATA = ''; HOME = "$S\home" }
    'config-explicit'  = @{ LARP_CACHE_DIR = "$S\cache"; LARP_DATA_DIR = "$S\data"; LARP_GAME_DIR = "$S\game" }
    'config-empty'     = @{ LARP_CACHE_DIR = ''; LARP_DATA_DIR = ''; LARP_GAME_DIR = ''; LOCALAPPDATA = "$S\local" }
    'config-in-repo'   = @{ LARP_CACHE_DIR = "$Root\target\x"; LARP_DATA_DIR = "$S\data" }
    'config-relative'  = @{ LARP_CACHE_DIR = 'rel-cache'; LARP_DATA_DIR = "$RelSandbox\rel-data" }
    'config-file'      = @{ LARP_CACHE_DIR = "$Root\Cargo.toml"; LARP_DATA_DIR = "$S\file.txt\under" }
    'config-bad-drive' = @{ LARP_CACHE_DIR = 'Z:\no\such\drive'; LARP_DATA_DIR = "$S\data" }
}
$withFile = { & $fresh; Set-Content "$Sandbox\file.txt" 'x' }
foreach ($name in $configs.Keys) {
    $vars = $configs[$name]
    $setup = if ($name -eq 'config-file') { $withFile } else { $fresh }
    Compare-Case $name (@('config') + $subs) $vars $setup
}
# rel-cache is inside the repository, so policy refuses it before creating it.
if (Test-Path "$Root\rel-cache") { throw 'rel-cache was created inside the repository' }

# --- log ----------------------------------------------------------------------
$logs = [ordered]@{
    'log-unset'      = @{}
    'log-no-color'   = @{ NO_COLOR = '1' }
    'log-no-color-empty' = @{ NO_COLOR = '' }
    'log-empty'      = @{ LARP_LOG = '' }
    'log-trace'      = @{ LARP_LOG = 'trace' }
    'log-warn'       = @{ LARP_LOG = 'warn' }
    'log-target'     = @{ LARP_LOG = 'larp_loader=error,info' }
    'log-off'        = @{ LARP_LOG = 'larp=off,title=warn' }
    'log-bogus'      = @{ LARP_LOG = 'bogus=foo' }
    'log-rust-log'   = @{ RUST_LOG = 'error' }
    'log-both'       = @{ RUST_LOG = 'error'; LARP_LOG = 'warn' }
    'log-many'       = @{ LARP_LOG = 'larp_loader::pe=off,larp_loader=warn,,off' }
    'log-span'       = @{ LARP_LOG = '[span]=trace,larp' }
    'log-field'      = @{ LARP_LOG = 'larp[{hash}]=error,info' }
    'log-space'      = @{ LARP_LOG = ' larp=warn' }
    'log-trailing'   = @{ LARP_LOG = 'larp=warn ' }
    'log-plus'       = @{ LARP_LOG = '+2' }
    'log-numbers'    = @{ LARP_LOG = '5,larp=0' }
    'log-case'       = @{ LARP_LOG = 'LARP=Debug,Title=TRACE' }
    'log-prefix'     = @{ LARP_LOG = 'larp_gpu=warn,larp=error,larp_gpu::frame=info,larpx=trace' }
    'log-count'      = @{ LARP_LOG = '[{count}]=error' }
    'log-message'    = @{ LARP_LOG = '[{message}]=error' }
    'log-value'      = @{ LARP_LOG = 'larp[{hash=42}]=trace,warn' }
    'log-garbage'    = @{ LARP_LOG = 'larp=warn=x' }
    'log-debug'      = @{ LARP_LOG = 'larp=debug,title=trace' }
}
foreach ($name in $logs.Keys) { Compare-Case $name @('log') $logs[$name] }
# The diagnostics build: debug for larp by default, and every level allowed.
foreach ($name in $logs.Keys) {
    Compare-Case ($name -replace '^log-', 'diag-') @('log') $logs[$name] -pair @($RustDiag, $CppDiag)
}

Write-Host ''
Write-Host "PASS: the C++ larp-core gives exactly what the Rust one gives ($script:Cases cases, $script:Lines lines)."
Write-Host "(The outputs are in $Work)"
exit 0
