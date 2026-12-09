# Downloads the C libraries the C++ port uses in place of Rust crates, from
# their official releases, into cpp\out\deps (not in git). Each archive is
# checked against the SHA-256 written here before it is unpacked; a mismatch
# stops. Already unpacked libraries are kept. build.cmd runs this.
#
#   zlib 1.4           for zlib-rs (inflate: larp-shader, larp-game)
#   Zydis 4.1.1        for iced-x86 (larp-loader), with the Zycore it pins
#   libopus 1.5.2      for opus-pure (larp-hle)
param([string]$Deps = "$PSScriptRoot\out\deps")
$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'
[Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12

$libs = @(
    @{ Name = 'zlib'; Url = 'https://github.com/madler/zlib/releases/download/v1.4/zlib-1.4.tar.gz'
       Sha = '02dd159783677a749c04adbdd02b55b8a2bcc7e054f51b76b549199a916ad584'; Top = 'zlib-1.4' },
    @{ Name = 'zydis'; Url = 'https://github.com/zyantific/zydis/archive/refs/tags/v4.1.1.tar.gz'
       Sha = '45c6d4d499a1cc80780f7834747c637509777c01dca1e98c5e7c0bfaccdb1514'; Top = 'zydis-4.1.1'; Exclude = 'zydis-4.1.1/subprojects' },
    @{ Name = 'zycore'; Url = 'https://github.com/zyantific/zycore-c/archive/0b2432ced0884fd152b471d97ecf0258ff4d859f.tar.gz'
       Sha = '698e4623e661db312eb9da327519f53f0a9dd7fbbfacf02159687bca62369467'; Top = 'zycore-c-0b2432ced0884fd152b471d97ecf0258ff4d859f' },
    @{ Name = 'opus'; Url = 'https://github.com/xiph/opus/releases/download/v1.5.2/opus-1.5.2.tar.gz'
       Sha = '65c1d2f78b9f2fb20082c38cbe47c951ad5839345876e46941612ee87f9a7ce1'; Top = 'opus-1.5.2' }
)

New-Item -ItemType Directory -Force $Deps | Out-Null
foreach ($lib in $libs) {
    $dir = Join-Path $Deps $lib.Name
    if (Test-Path "$dir\.ok") { continue }
    if (Test-Path $dir) { Remove-Item -Recurse -Force $dir }
    $archive = Join-Path $Deps "$($lib.Name).tar.gz"
    Write-Host "Downloading $($lib.Url)"
    Invoke-WebRequest -UseBasicParsing -Uri $lib.Url -OutFile $archive
    $sha = (Get-FileHash -Algorithm SHA256 $archive).Hash.ToLower()
    if ($sha -ne $lib.Sha) {
        Remove-Item $archive
        throw "$($lib.Name): SHA-256 $sha, expected $($lib.Sha)"
    }
    $tmp = Join-Path $Deps "$($lib.Name).unpack"
    if (Test-Path $tmp) { Remove-Item -Recurse -Force $tmp }
    New-Item -ItemType Directory $tmp | Out-Null
    # A symlink (Meson's subprojects in Zydis) cannot be unpacked without rights.
    $skip = if ($lib.Exclude) { @('--exclude', $lib.Exclude) } else { @() }
    & "$env:SystemRoot\System32\tar.exe" @skip -xzf $archive -C $tmp
    if ($LASTEXITCODE) { throw "$($lib.Name): tar failed" }
    Move-Item (Join-Path $tmp $lib.Top) $dir
    Remove-Item -Recurse -Force $tmp
    Remove-Item $archive
    Set-Content "$dir\.ok" $lib.Sha
}
