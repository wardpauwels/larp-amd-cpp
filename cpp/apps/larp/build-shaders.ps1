# Compile the replacement shaders using the same inputs and switches as apps/larp/build.rs.
$ErrorActionPreference = 'Stop'
$root = (Resolve-Path "$PSScriptRoot\..\..\..").Path
$shaders = Join-Path $root 'shaders'
$sources = Join-Path $shaders 'replace'
if (!(Test-Path -LiteralPath $sources -PathType Container)) { exit 0 }
$out = Join-Path $root 'target\shader-replace'
[void][IO.Directory]::CreateDirectory($out)
$profiles = @{ compute = 'cs_6_6'; pixel = 'ps_6_6'; vertex = 'vs_6_6'; mesh = 'ms_6_6' }

function Find-Dxc {
    if ($env:DXC) { return $env:DXC }
    $kits = 'C:\Program Files (x86)\Windows Kits\10\bin'
    $versions = @(Get-ChildItem -LiteralPath $kits -Directory -ErrorAction SilentlyContinue |
        ForEach-Object Name)
    [Array]::Sort($versions, [StringComparer]::Ordinal)
    for ($i = $versions.Count - 1; $i -ge 0; --$i) {
        $exe = Join-Path $kits "$($versions[$i])\x64\dxc.exe"
        if ([IO.File]::Exists($exe)) { return $exe }
    }
    return 'dxc'
}

$include = [DateTime]::MinValue
foreach ($file in Get-ChildItem -LiteralPath $shaders -Recurse -File) {
    if ($file.Extension -cin '.hlsli', '.h' -and $file.LastWriteTimeUtc -gt $include) {
        $include = $file.LastWriteTimeUtc
    }
}
$files = @(Get-ChildItem -LiteralPath $sources | ForEach-Object FullName)
[Array]::Sort($files, [StringComparer]::Ordinal)
$compiler = $null
$failures = [Collections.Generic.List[string]]::new()
foreach ($source in $files) {
    $file = Get-Item -LiteralPath $source
    if ($file.Extension -cnotin '.hlsl', '.views', '.interface') { continue }
    if ($file.BaseName -cnotmatch '^[0-9a-f]{16}\.(compute|pixel|vertex|mesh)$') {
        $failures.Add("$source is not named <16 hex digits>.<compute|pixel|vertex|mesh>$($file.Extension)")
        continue
    }
    $profile = $profiles[$Matches[1]]
    try {
        if ($file.Extension -cne '.hlsl') {
            $dest = Join-Path $out $file.Name
            if ([IO.File]::GetLastWriteTimeUtc($dest) -lt $file.LastWriteTimeUtc) {
                [IO.File]::Copy($source, $dest, $true)
            }
            continue
        }
        $dest = Join-Path $out "$($file.BaseName).dxil"
        $made = [IO.File]::GetLastWriteTimeUtc($dest)
        if ([IO.File]::Exists($dest) -and $made -ge $file.LastWriteTimeUtc -and $made -ge $include) { continue }

        if (!$compiler) { $compiler = Find-Dxc }
        $part = "$dest.part"
        $start = [Diagnostics.ProcessStartInfo]::new()
        $start.FileName = $compiler
        $start.Arguments = "-nologo -T $profile -E main -HV 2021 -O3 -Qstrip_reflect `"$source`" -Fo `"$part`""
        $start.UseShellExecute = $false
        $start.RedirectStandardOutput = $true
        $start.RedirectStandardError = $true
        try {
            $proc = [Diagnostics.Process]::Start($start)
        } catch {
            throw "dxc ($compiler) did not start. Name the compiler in DXC. $($_.Exception.Message)"
        }
        try {
            $stdout = $proc.StandardOutput.ReadToEndAsync()
            $stderr = $proc.StandardError.ReadToEndAsync()
            $proc.WaitForExit()
            [void]$stdout.GetAwaiter().GetResult()
            $diagnostic = $stderr.GetAwaiter().GetResult()
            if ($proc.ExitCode -ne 0) { throw $diagnostic }
        } finally {
            $proc.Dispose()
        }
        if ([IO.File]::Exists($dest)) {
            [IO.File]::Replace($part, $dest, [NullString]::Value)
        } else {
            [IO.File]::Move($part, $dest)
        }
    } catch {
        $failures.Add("$source - $($_.Exception.Message)")
    }
}
if ($failures.Count) {
    throw ("replacement shaders:" + [Environment]::NewLine + ($failures -join [Environment]::NewLine))
}
