param([Parameter(Mandatory=$true)][string]$Source, [Parameter(Mandatory=$true)][string]$Output)
$ErrorActionPreference = 'Stop'
if ((Get-Content -LiteralPath (Join-Path $Source 'package_version') -Raw).Trim() -ne 'PACKAGE_VERSION="1.5.2"') {
    throw 'Expected libopus 1.5.2 from cpp\fetch-deps.ps1'
}
$lists = @(
    @{ File = 'opus_sources.mk'; Names = @('OPUS_SOURCES', 'OPUS_SOURCES_FLOAT') },
    @{ File = 'celt_sources.mk'; Names = @('CELT_SOURCES') },
    @{ File = 'silk_sources.mk'; Names = @('SILK_SOURCES', 'SILK_SOURCES_FLOAT') }
)
$sources = foreach ($list in $lists) {
    $make = (Get-Content -LiteralPath (Join-Path $Source $list.File) -Raw) -replace '\\\r?\n', ' '
    foreach ($name in $list.Names) {
        $match = [regex]::Match($make, "(?m)^$name\s*=[^\S\r\n]*([^\r\n]+)")
        if (!$match.Success) { throw "Missing $name in $($list.File)" }
        foreach ($file in ($match.Groups[1].Value.Trim() -split '\s+')) {
            '"' + (Join-Path $Source $file) + '"'
        }
    }
}
$objects = Join-Path $Output 'obj\opus'
New-Item -ItemType Directory -Force $objects | Out-Null
$rsp = Join-Path $objects 'compile.rsp'
@('/nologo /c /O2 /MD /W0 /fp:precise /DOPUS_BUILD /DUSE_ALLOCA /DPACKAGE_VERSION=\"1.5.2\"') +
    @('include','celt','silk','silk\float').ForEach({ '/I"' + (Join-Path $Source $_) + '"' }) +
    @('/Fo"' + $objects + '\\"') + @($sources) | Set-Content -Encoding ascii $rsp
& cl.exe "@$rsp"
if ($LASTEXITCODE) { exit $LASTEXITCODE }
$rsp = Join-Path $objects 'archive.rsp'
@('/nologo', ('/OUT:"' + (Join-Path $Output 'opus.lib') + '"')) +
    @(Get-ChildItem -LiteralPath $objects -Filter '*.obj' | ForEach-Object { '"' + $_.FullName + '"' }) |
    Set-Content -Encoding ascii $rsp
& lib.exe "@$rsp"
exit $LASTEXITCODE
