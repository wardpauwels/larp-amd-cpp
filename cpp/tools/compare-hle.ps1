param(
    [Parameter(Mandatory = $true)][string]$Reference,
    [Parameter(Mandatory = $true)][string]$Candidate
)

$ErrorActionPreference = 'Stop'
$encoding = [Text.Encoding]::GetEncoding(28591) # Preserve every byte.
$marker = "`nopus`n"
$sections = foreach ($path in @($Reference, $Candidate)) {
    $dump = $encoding.GetString([IO.File]::ReadAllBytes((Resolve-Path -LiteralPath $path).Path))
    $start = $dump.LastIndexOf($marker, [StringComparison]::Ordinal)
    if ($start -lt 0 -or -not $dump.EndsWith("`n", [StringComparison]::Ordinal)) {
        throw "Missing or truncated Opus section in $path"
    }
    $lines = $dump.Substring($start + $marker.Length).Split([char]10)
    if ($lines[0] -cnotmatch '^[1-9][0-9]{0,3}$' -or
        [int]$lines[0] -gt 5760 -or $lines.Count -ne [int]$lines[0] + 2) {
        throw "Invalid Opus frame count in $path"
    }
    @{
        Exact = $dump.Substring(0, $start + $marker.Length)
        Count = [int]$lines[0]
        Lines = $lines
    }
}

$rust, $cpp = $sections
if (-not [string]::Equals($rust.Exact, $cpp.Exact, [StringComparison]::Ordinal)) {
    throw 'Non-Opus output differs'
}
if ($rust.Count -ne $cpp.Count) {
    throw "Opus frame count differs ($($rust.Count) vs $($cpp.Count))"
}

function Read-Sample([string]$Hex) {
    if ($Hex -cnotmatch '^[0-9a-f]{8}$') {
        throw "Invalid Opus sample bits '$Hex'"
    }
    $value = [BitConverter]::ToSingle([BitConverter]::GetBytes([Convert]::ToUInt32($Hex, 16)), 0)
    if ([float]::IsNaN($value) -or [float]::IsInfinity($value)) {
        throw "Non-finite Opus sample '$Hex'"
    }
    return [double]$value
}

# One float32 epsilon on the normalized PCM scale. Compare in double so the
# subtraction itself cannot round a difference down to the limit.
$tolerance = 1.1920928955078125e-7
$maximum = 0.0
for ($i = 1; $i -le $rust.Count; ++$i) {
    $difference = [Math]::Abs((Read-Sample $rust.Lines[$i]) - (Read-Sample $cpp.Lines[$i]))
    if ($difference -gt $tolerance) {
        throw "Opus sample $($i - 1) differs by $difference (limit $tolerance)"
    }
    $maximum = [Math]::Max($maximum, $difference)
}
Write-Output ([string]::Format([Globalization.CultureInfo]::InvariantCulture,
    'Opus {0} frames, max absolute error {1:G9} (limit {2:G9})', $rust.Count, $maximum, $tolerance))
