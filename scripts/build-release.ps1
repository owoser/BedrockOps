param(
    [switch]$ValidateOnly,
    [switch]$PackageOnly,
    [ValidateSet('client','server','both')]
    [string]$Side = 'both'
)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest

$root = [IO.Path]::GetFullPath((Split-Path $PSScriptRoot -Parent))
$versionPath = Join-Path $root 'version.json'
$lipPath = Join-Path $root 'lip.toml'
$release = Get-Content -LiteralPath $versionPath -Raw | ConvertFrom-Json
$taczRange = '>=1.2.0-beta.3 <2.0.0'
$bedrockThrowRange = '>=1.0.2 <2.0.0'

$parts = $release.leviLaminaVersion -split '\.'
if ($parts.Count -ne 3 -or $release.leviLaminaVersion -notmatch '^\d+\.\d+\.\d+$' -or
    ($release.revision -isnot [int] -and $release.revision -isnot [long]) -or
    $release.revision -lt 1 -or $release.revision -gt 999) {
    throw 'Expected a three-part LL version and integer release revision 1..999'
}

$baseVersion = "$($parts[0]).$($parts[1]).$([int]$parts[2] * 1000 + $release.revision)"
if ($taczRange -cnotmatch '^>=(\d+)\.(\d+)\.(\d+)(?:-beta\.(\d+))? ') {
    throw 'Unsupported TaCZ version range'
}
$suffix = $Matches[1] + $Matches[2] + $Matches[3]
if ($Matches.ContainsKey(4)) { $suffix += "beta$($Matches[4])" }
if ($release.prerelease -isnot [string] -or $release.prerelease -cne $suffix) {
    throw "Expected TaCZ suffix $suffix"
}
$expectedVersion = "$baseVersion-$suffix"
if ($release.version -cne $expectedVersion) {
    throw "version.json mismatch: got '$($release.version)', expected '$expectedVersion'"
}

function Invoke-Checked([string]$Exe, [string[]]$Arguments) {
    & $Exe @Arguments
    if ($LASTEXITCODE -ne 0) {
        throw "$Exe failed with exit code $LASTEXITCODE"
    }
}

function Assert-TaczDependency($Manifest, [string]$Context) {
    $found = @($Manifest.dependencies | Where-Object { $_.name -ceq 'tacz' })
    if ($found.Count -ne 1 -or $found[0].version -cne $taczRange) {
        throw "${Context}: expected exactly one required tacz dependency with version '$taczRange'"
    }
}

function Assert-BedrockThrowDependency($Manifest, [string]$Context) {
    $found = @($Manifest.dependencies | Where-Object { $_.name -ceq 'BedrockThrow' })
    if ($found.Count -ne 1 -or $found[0].version -cne $bedrockThrowRange) {
        throw "${Context}: expected exactly one required BedrockThrow dependency with version '$bedrockThrowRange'"
    }
}

# Validate lip.toml format=4, version, logo, dependencies, asset URLs, and pinned SDK bytes.
$lipCheckScript = @'
import hashlib, pathlib, sys, tomllib

root = pathlib.Path(sys.argv[1])
expected_ver = sys.argv[2]
tacz_range = sys.argv[3]
bedrock_throw_range = sys.argv[4]
data = tomllib.loads((root / "lip.toml").read_text(encoding="utf-8"))
assert data.get("format") == 4, f"expected lip format=4, got {data.get('format')}"
assert data.get("id") == "github.com/owoser/BedrockOps", f"unexpected lip id: {data.get('id')}"
assert data.get("version") == expected_ver, f"lip.toml version '{data.get('version')}' != version.json '{expected_ver}'"
info = data.get("info", {})
if "logo" in info:
    logo = info["logo"]
    assert isinstance(logo, str) and logo.startswith("https://"), f"expected an HTTPS lip info.logo, got {logo!r}"

variants = data.get("variants", {}).get("", [])
assert list(data["variants"]) == [""], "expected only default variants"
assert len(variants) == 2, f"expected 2 variants, got {len(variants)}"

for side in ("client", "server"):
    matched = [v for v in variants if v.get("side") == side and v.get("platform") == "win-x64"]
    assert len(matched) == 1, f"missing win-x64 {side} variant in lip.toml"
    deps = matched[0].get("deps", {})
    assert deps.get("github.com/LiteLDev/LeviLamina") == ">=26.60.14 <26.61.0", f"unexpected {side} LL dep: {deps}"
    assert deps.get("github.com/MRUIAW/TACZ-Bedrock") == tacz_range, f"unexpected {side} TaCZ dep: {deps}"
    assert deps.get("github.com/owoser/BedrockThrow") == bedrock_throw_range, f"unexpected {side} BedrockThrow dep: {deps}"
    assert ("github.com/Ieckseyr/HologramLib" in deps) == (side == "server"), "incorrect HologramLib platform"
    keep = matched[0].get("preserve", [])
    for folder in ["config", "data" if side == "server" else "soundpacks"]:
        assert any(f"mods/BedrockOps/{folder}/" + tail in keep for tail in ("", "**")), f"missing preserve for {side}/{folder}"
    assets = matched[0].get("assets", [])
    assert len(assets) == 1, f"expected 1 asset entry for {side}"
    if side == "server":
        assert assets[0].get("place") == [{"src":"BedrockOps/", "dest":"mods/BedrockOps/"}], "incorrect server archive placement"
    else:
        assert "place" not in assets[0], "let Lip place the client mcmod"
    ext = "mcmod" if side == "client" else "zip"
    expected_type = "mcmod" if side == "client" else "zip"
    assert assets[0].get("type") == expected_type, f"unexpected {side} asset type: {assets[0].get('type')}"
    expected_url = f"https://{{{{id}}}}/releases/download/v{{{{version}}}}/BedrockOps-{side}-v{{{{version}}}}.{ext}"
    assert assets[0].get("urls", [None])[0] == expected_url, f"unexpected {side} asset url: {assets[0].get('urls')}"
# These pins were measured against the official v1.2.0-beta.3 SDK asset
# (ZIP SHA-256 e6156951e0e8f319922c81700c9157f7b1df64b9257bdd34bc30b7e4dd88d82e).
# Include the sorted, case-sensitive relative paths and LF-normalized header
# hash bytes; compare import libraries without normalization.
def sdk_text(path):
    return path.read_bytes().replace(b"\r\n", b"\n")

sdk = root / "third_party" / "tacz-sdk"
headers = sorted(p.relative_to(sdk).as_posix() for p in (sdk / "include").rglob("*") if p.is_file())
assert len(headers) == 73, f"expected 73 TaCZ SDK headers, got {len(headers)}"
inventory = hashlib.sha256()
for name in headers:
    inventory.update(name.encode("ascii") + b"\x00" + hashlib.sha256(sdk_text(sdk / name)).digest())
assert inventory.hexdigest() == "ecb44844c6eba30d1ce61e0afd326384e1fa46750cb1cca18c5c6a762b9d57f5", "TaCZ SDK header inventory mismatch"
assert sorted(p.relative_to(sdk).as_posix() for p in (sdk / "lib").rglob("*") if p.is_file()) == ["lib/client/tacz.lib", "lib/server/tacz.lib"], "unexpected TaCZ SDK import library inventory"
for side in ("client", "server"):
    assert hashlib.sha256((sdk / "lib" / side / "tacz.lib").read_bytes()).hexdigest() == "0d8be083c4b21390edfce1cc23e9875b1841225f66511cbcd6556d97552c8969", f"TaCZ {side} import library mismatch"
assert hashlib.sha256(sdk_text(sdk / "README.md")).hexdigest() == "32338697ab48d02313a0d66a533a7eb26c1622d4772fa910dd9eb036a3ba9854", "TaCZ SDK README mismatch"
assert not any(p.suffix.lower() == ".dll" for p in sdk.rglob("*")), "TaCZ SDK must not contain runtime DLLs"
# https://github.com/curl/curl/blob/curl-8_21_0/COPYING
assert hashlib.sha256(sdk_text(root / "third_party" / "curl" / "COPYING")).hexdigest() == "82f2f4427d6545ee5aaac4f0b80428da6cc8ba41c2cf5da3a03680ec327b9681", "curl 8.21.0 license notice mismatch"
print("lip.toml, BedrockThrow dependency, official TaCZ beta.3 SDK, and curl notice validation OK")
'@

# -E ignores PYTHONOPTIMIZE so the validation assertions cannot be disabled by the environment.
$lipCheckScript | & python -E - $root $release.version $taczRange $bedrockThrowRange
if ($LASTEXITCODE -ne 0) {
    throw 'lip.toml, dependency, TaCZ SDK or curl notice validation failed'
}

foreach ($manifestName in @('manifest-client.json', 'manifest-server.json')) {
    $template = Get-Content -LiteralPath (Join-Path $root $manifestName) -Raw | ConvertFrom-Json
    if ($manifestName -cne "manifest-$($template.platform).json" -or
        $template.extraInfo.supportedLeviLaminaVersions -cne '>=26.60.14 <26.61.0' -or
        $template.extraInfo.minimumLeviLaminaVersion -cne $release.leviLaminaVersion) {
        throw "Incorrect platform or LL version in $manifestName"
    }
    $holograms = @($template.dependencies | Where-Object { $_.name -ceq 'HologramLib' })
    if ($holograms.Count -ne [int]($template.platform -eq 'server')) {
        throw "HologramLib is required only on the server"
    }
    Assert-TaczDependency $template $manifestName
    Assert-BedrockThrowDependency $template $manifestName
}
Write-Host "Release metadata validated: v$($release.version), LL $($release.leviLaminaVersion)"
if ($ValidateOnly) { return }

Add-Type -AssemblyName System.IO.Compression

function Remove-ScopedItem([string]$Path, [string]$Parent) {
    $target = [IO.Path]::GetFullPath($Path).TrimEnd([char[]]@([char]92, [char]47))
    $expectedParent = [IO.Path]::GetFullPath($Parent).TrimEnd([char[]]@([char]92, [char]47))
    if (-not [string]::Equals([IO.Path]::GetDirectoryName($target), $expectedParent, [StringComparison]::OrdinalIgnoreCase)) {
        throw "Refusing to remove an item outside $expectedParent"
    }
    if (Test-Path -LiteralPath $target) {
        if ((Get-Item -LiteralPath $target -Force).Attributes -band [IO.FileAttributes]::ReparsePoint) {
            throw "Refusing to remove a directory link: $target"
        }
        Remove-Item -LiteralPath $target -Recurse -Force
    }
}

function Assert-NoRuntimeData([string]$ModDir) {
    $base = [IO.Path]::GetFullPath($ModDir).TrimEnd([char[]]@([char]92, [char]47)) + [IO.Path]::DirectorySeparatorChar
    if ((Get-Item -LiteralPath $ModDir -Force).Attributes -band [IO.FileAttributes]::ReparsePoint) {
        throw "Refusing to package a reparse point: $ModDir"
    }
    # Walk directories ourselves so a link is rejected before any traversal/copy.
    $pending = [System.Collections.Generic.Stack[string]]::new()
    $pending.Push($ModDir)
    while ($pending.Count -gt 0) {
        foreach ($item in (Get-ChildItem -LiteralPath ($pending.Pop()) -Force)) {
            $rel = $item.FullName.Substring($base.Length).Replace([char]92, [char]47)
            if ($item.Attributes -band [IO.FileAttributes]::ReparsePoint) {
                throw "Refusing to package a reparse point: $rel"
            }
            if ($rel -imatch '\A(?:data|config)(?:/|\z)' -or
                $item.Name -imatch '\Ashop\.json(?:\..*)?\z' -or
                $item.Name -imatch '\.(?:db|sqlite|sqlite3)(?:-wal|-shm|-journal)?\z') {
                throw "Runtime data is forbidden in release artifacts: $rel. Rebuild the clean output; do not copy server data into it."
            }
            if ($item.PSIsContainer) { $pending.Push($item.FullName) }
        }
    }
}

function Assert-CurlNotice([string]$ModDir, [string]$Platform) {
    $notice = Join-Path $ModDir 'licenses/curl.txt'
    if ($Platform -eq 'client') {
        $original = Join-Path $root 'third_party/curl/COPYING'
        if (-not (Test-Path -LiteralPath $notice -PathType Leaf) -or
            (Get-FileHash -LiteralPath $notice -Algorithm SHA256).Hash -cne (Get-FileHash -LiteralPath $original -Algorithm SHA256).Hash) {
            throw 'Client release payload must include the unmodified curl 8.21.0 notice at licenses/curl.txt'
        }
    } elseif (Test-Path -LiteralPath $notice) {
        throw 'Server release payload must not include client-only curl content'
    }
}

function New-DeterministicZip([string]$StageRoot, [string]$Destination) {
    $base = [IO.Path]::GetFullPath($StageRoot).TrimEnd([char[]]@([char]92, [char]47)) + [IO.Path]::DirectorySeparatorChar
    if (Test-Path -LiteralPath $Destination) {
        Remove-Item -LiteralPath $Destination -Force
    }
    $output = [IO.File]::Open($Destination, [IO.FileMode]::CreateNew)
    $archive = $null
    try {
        $archive = [IO.Compression.ZipArchive]::new($output, [IO.Compression.ZipArchiveMode]::Create, $false)
        foreach ($file in (Get-ChildItem -LiteralPath $StageRoot -Recurse -File | Sort-Object FullName)) {
            $entryName = $file.FullName.Substring($base.Length).Replace([char]92, [char]47)
            $entry = $archive.CreateEntry($entryName, [IO.Compression.CompressionLevel]::Optimal)
            $entry.LastWriteTime = [DateTimeOffset]'2000-01-01T00:00:00Z'
            $inStream = [IO.File]::OpenRead($file.FullName)
            try {
                $outStream = $entry.Open()
                try { $inStream.CopyTo($outStream) } finally { $outStream.Dispose() }
            } finally { $inStream.Dispose() }
        }
    } finally {
        if ($null -ne $archive) { $archive.Dispose() }
        $output.Dispose()
    }
}

$sides = if ($Side -eq 'both') { @('client', 'server') } else { @($Side) }
$distDir = Join-Path $root 'dist'
$tempParent = Join-Path $root 'build'
$tempRoot = Join-Path $tempParent ('.package-' + [Guid]::NewGuid().ToString('N'))

New-Item -ItemType Directory -Force $distDir | Out-Null
New-Item -ItemType Directory -Force $tempParent | Out-Null

# This script never bumps versions, tags, commits, pushes, or publishes a GitHub Release.
try {
    New-Item -ItemType Directory -Force $tempRoot | Out-Null
    $producedArchives = @()

    foreach ($currentSide in $sides) {
        if (-not $PackageOnly) {
            $previousConfig = $env:XMAKE_CONFIGDIR
            $buildDir = Join-Path $tempParent $currentSide
            New-Item -ItemType Directory -Force $buildDir | Out-Null
            Push-Location $root
            try {
                $env:XMAKE_CONFIGDIR = $buildDir
                Invoke-Checked 'xmake' @('f', '-P', $root, '-p', 'windows', '-a', 'x64', '-m', 'release',
                    '-o', "build/$currentSide", "--target_type=$currentSide", '-y')
                # LeviBuildScript removes its import library after linking. Re-run prelink for releases.
                Invoke-Checked 'xmake' @('build', '-P', $root, '-r', '-y', '-j', '8')
            } finally {
                $env:XMAKE_CONFIGDIR = $previousConfig
                Pop-Location
            }
        }

        $builtDir = Join-Path $root "bin/$currentSide/BedrockOps"
        $builtManifestPath = Join-Path $builtDir 'manifest.json'
        if (-not (Test-Path -LiteralPath $builtManifestPath)) {
            throw "Missing built manifest for ${currentSide}: $builtManifestPath"
        }
        Assert-NoRuntimeData $builtDir
        Assert-CurlNotice $builtDir $currentSide
        Invoke-Checked 'python' @('-E', (Join-Path $PSScriptRoot 'verify-payload.py'), $currentSide, $builtDir)
        $builtManifest = Get-Content -LiteralPath $builtManifestPath -Raw | ConvertFrom-Json
        if ($builtManifest.version -cne $release.version -or $builtManifest.platform -cne $currentSide -or
            $builtManifest.name -cne 'BedrockOps' -or $builtManifest.entry -cne 'BedrockOps.dll') {
            throw "Stale or mismatched $currentSide manifest (got version=$($builtManifest.version), platform=$($builtManifest.platform))"
        }
        Assert-TaczDependency $builtManifest "Built $currentSide manifest"
        Assert-BedrockThrowDependency $builtManifest "Built $currentSide manifest"
        $expectedDll = Join-Path $builtDir 'BedrockOps.dll'
        $dlls = @(Get-ChildItem -LiteralPath $builtDir -Recurse -File -Force -Filter '*.dll')
        if ($dlls.Count -ne 1 -or $dlls[0].FullName -ine $expectedDll) {
            throw "Expected only $expectedDll; do not bundle runtime dependency DLLs"
        }

        # Mirror ServerListEnhancer's packaging contract:
        # - Client (.mcmod): mod files sit directly at archive root (manifest.json, DLL, assets)
        #   so LeviLauncher and lip install the archive directly as mods/<manifest.name>/.
        # - Server (.zip): wrapped in a top-level BedrockOps/ folder matching lip.toml place rules.
        $stageRoot = Join-Path $tempRoot $currentSide
        $stageModDir = if ($currentSide -eq 'client') { $stageRoot } else { Join-Path $stageRoot 'BedrockOps' }
        New-Item -ItemType Directory -Force $stageModDir | Out-Null

        foreach ($item in (Get-ChildItem -LiteralPath $builtDir -Force)) {
            if ($item.Extension -ieq '.pdb') { continue }
            Copy-Item -LiteralPath $item.FullName -Destination (Join-Path $stageModDir $item.Name) -Recurse -Force
        }
        $notices = @{
            'GPL-3.0.txt' = 'LICENSE'
            'BedrockOps-MIT.txt' = 'LICENSES/BedrockOps-MIT.txt'
            'THIRD_PARTY_NOTICES.md' = 'THIRD_PARTY_NOTICES.md'
            'nlohmann-json.txt' = 'LICENSES/nlohmann-json.txt'
            'miniz.txt' = 'LICENSES/miniz.txt'
        }
        if ($currentSide -eq 'client') {
            $notices['stb.txt'] = 'LICENSES/stb.txt'
        } else {
            foreach ($dep in @('sgpk', 'hologramlib', 'bedrock-throw-sdk')) {
                $notices["$dep.txt"] = "third_party/$dep/LICENSE"
            }
        }
        $noticeDir = Join-Path $stageModDir 'licenses'
        New-Item -ItemType Directory -Force $noticeDir | Out-Null
        foreach ($notice in $notices.GetEnumerator()) {
            Copy-Item -LiteralPath (Join-Path $root $notice.Value) -Destination (Join-Path $noticeDir $notice.Key)
        }
        Assert-NoRuntimeData $stageModDir
        Assert-CurlNotice $stageModDir $currentSide
        $stagedManifest = Get-Content -LiteralPath (Join-Path $stageModDir 'manifest.json') -Raw | ConvertFrom-Json
        Assert-BedrockThrowDependency $stagedManifest "Staged $currentSide manifest"

        # Replace the mirror on each run. Copy-Item would otherwise merge stale files
        # and nest source directories inside pre-existing destination directories.
        $unpackedParent = Join-Path $distDir $currentSide
        $unpackedDir = Join-Path $unpackedParent 'BedrockOps'
        foreach ($parent in @($distDir, $unpackedParent)) {
            if ((Test-Path -LiteralPath $parent) -and
                ((Get-Item -LiteralPath $parent -Force).Attributes -band [IO.FileAttributes]::ReparsePoint)) {
                throw "Refusing to replace an unpacked mirror through a directory link: $parent"
            }
        }
        Remove-ScopedItem $unpackedDir $unpackedParent
        New-Item -ItemType Directory -Force $unpackedDir | Out-Null
        foreach ($item in (Get-ChildItem -LiteralPath $stageModDir -Force)) {
            Copy-Item -LiteralPath $item.FullName -Destination (Join-Path $unpackedDir $item.Name) -Recurse -Force
        }

        $ext = if ($currentSide -eq 'client') { 'mcmod' } else { 'zip' }
        $archiveName = "BedrockOps-$currentSide-v$($release.version).$ext"
        $archivePath = Join-Path $distDir $archiveName
        # Only generated archives for the side being rebuilt; no recursion or cross-side cleanup.
        $versionPattern = '\d+\.\d+\.\d+(?:-[0-9A-Za-z-]+(?:\.[0-9A-Za-z-]+)*)?'
        $archivePattern = "\ABedrockOps-$currentSide-v$versionPattern\.$ext\z"
        foreach ($oldArchive in (Get-ChildItem -LiteralPath $distDir -File -Force -Filter "BedrockOps-$currentSide-v*.$ext")) {
            if ($oldArchive.Name -ine $archiveName -and $oldArchive.Name -match $archivePattern) {
                Remove-ScopedItem $oldArchive.FullName $distDir
            }
        }
        New-DeterministicZip $stageRoot $archivePath
        $producedArchives += $archiveName
    }

    $checksumLines = foreach ($name in $producedArchives) {
        $file = Join-Path $distDir $name
        $hash = (Get-FileHash -LiteralPath $file -Algorithm SHA256).Hash.ToLowerInvariant()
        "$hash  $name"
    }
    $checksumLines | Set-Content -LiteralPath (Join-Path $distDir 'SHA256SUMS.txt') -Encoding ascii

    Write-Host 'Release artifacts packaged to dist/ (not committed or published):'
    Get-ChildItem -LiteralPath $distDir -File | Select-Object Name, Length | Format-Table -AutoSize
    $checksumLines
} finally {
    Remove-ScopedItem $tempRoot $tempParent
}
