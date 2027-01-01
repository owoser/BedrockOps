#Requires -Version 5.1
param([string]$Filter = '')
$prefixes = @()
if ($PSBoundParameters.ContainsKey('Filter')) {
    $prefixes = @($Filter.Split(',') | ForEach-Object { $_.Trim() })
    if (@($prefixes -cnotmatch '^[a-z0-9_]+$').Count -ne 0) { throw 'Filter requires comma-separated test name prefixes.' }
}
Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

function Resolve-ClangCl {
    $cmd = Get-Command clang-cl -ErrorAction SilentlyContinue
    if ($cmd) {
        return $cmd.Source
    }
    $candidates = @(
        (Join-Path $env:LOCALAPPDATA 'Programs\LLVM*\LLVM\bin\clang-cl.exe'),
        (Join-Path $env:ProgramFiles 'LLVM\bin\clang-cl.exe')
    )
    foreach ($pattern in $candidates) {
        $hit = Get-Item -Path $pattern -ErrorAction SilentlyContinue | Sort-Object FullName -Descending | Select-Object -First 1
        if ($hit) {
            return $hit.FullName
        }
    }
    throw 'Could not locate clang-cl.exe on PATH or standard LLVM directories.'
}

function Initialize-MsvcEnvironment {
    # Keep a preconfigured developer shell and add the matching SDK's WRL include if needed.
    $hasMsvcInclude = $false
    if ($env:INCLUDE) {
        foreach ($dir in ($env:INCLUDE -split ';')) {
            if ($dir -and (Test-Path (Join-Path $dir 'vcruntime.h'))) {
                $hasMsvcInclude = $true
                break
            }
        }
    }
    if ($hasMsvcInclude -and $env:LIB) {
        $sdkUm = $env:INCLUDE -split ';' | Where-Object {
            $_ -and (Test-Path -LiteralPath (Join-Path $_ 'wincodec.h'))
        } | Select-Object -First 1
        if ($sdkUm) {
            $winrt = Join-Path (Split-Path -Parent $sdkUm) 'winrt'
            if (Test-Path -LiteralPath (Join-Path $winrt 'wrl\client.h')) {
                if (($env:INCLUDE -split ';') -notcontains $winrt) { $env:INCLUDE += ";$winrt" }
                return
            }
        }
    }

    $pf86 = [Environment]::GetFolderPath('ProgramFilesX86')
    $pf64 = [Environment]::GetFolderPath('ProgramFiles')

    $vcInstallRoot = $null
    $vswhere = Join-Path $pf86 'Microsoft Visual Studio\Installer\vswhere.exe'
    if (Test-Path $vswhere) {
        $vsPath = & $vswhere -all -products * -latest -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath 2>$null
        if ($vsPath -and (Test-Path (Join-Path $vsPath 'VC\Tools\MSVC'))) {
            $vcInstallRoot = $vsPath.Trim()
        }
    }

    if (-not $vcInstallRoot) {
        $scanPatterns = @(
            (Join-Path $pf64 'Microsoft Visual Studio\*\*\VC\Tools\MSVC'),
            (Join-Path $pf86 'Microsoft Visual Studio\*\*\VC\Tools\MSVC')
        )
        foreach ($pat in $scanPatterns) {
            $hit = Get-Item -Path $pat -ErrorAction SilentlyContinue | Sort-Object FullName -Descending | Select-Object -First 1
            if ($hit) {
                $vcInstallRoot = Split-Path (Split-Path (Split-Path $hit.FullName -Parent) -Parent) -Parent
                break
            }
        }
    }

    if (-not $vcInstallRoot) {
        throw 'Could not locate Visual Studio / MSVC Build Tools installation.'
    }

    $msvcDir = Get-ChildItem -Path (Join-Path $vcInstallRoot 'VC\Tools\MSVC') -Directory |
        Sort-Object Name -Descending |
        Select-Object -First 1
    if (-not $msvcDir) {
        throw "No MSVC toolset found under $vcInstallRoot\VC\Tools\MSVC"
    }

    $winKitsRoot = Join-Path $pf86 'Windows Kits\10'
    $sdkIncRoot = Join-Path $winKitsRoot 'Include'
    $sdkLibRoot = Join-Path $winKitsRoot 'Lib'
    if (-not (Test-Path $sdkIncRoot) -or -not (Test-Path $sdkLibRoot)) {
        throw "Windows 10/11 SDK not found under $winKitsRoot"
    }

    $sdkVer = Get-ChildItem -Path $sdkIncRoot -Directory |
        Where-Object {
            (Test-Path (Join-Path $_.FullName 'ucrt\stdio.h')) -and
            (Test-Path (Join-Path $_.FullName 'winrt\wrl\client.h')) -and
            (Test-Path (Join-Path $sdkLibRoot "$($_.Name)\ucrt\x64\ucrt.lib")) -and
            (Test-Path (Join-Path $sdkLibRoot "$($_.Name)\um\x64\kernel32.lib"))
        } |
        Sort-Object Name -Descending |
        Select-Object -First 1
    if (-not $sdkVer) {
        throw "No complete Windows SDK (Include + Lib x64) found under $winKitsRoot"
    }

    $includePaths = @(
        (Join-Path $msvcDir.FullName 'include'),
        (Join-Path $sdkIncRoot "$($sdkVer.Name)\ucrt"),
        (Join-Path $sdkIncRoot "$($sdkVer.Name)\um"),
        (Join-Path $sdkIncRoot "$($sdkVer.Name)\shared"),
        (Join-Path $sdkIncRoot "$($sdkVer.Name)\winrt")
    )
    $libPaths = @(
        (Join-Path $msvcDir.FullName 'lib\x64'),
        (Join-Path $sdkLibRoot "$($sdkVer.Name)\ucrt\x64"),
        (Join-Path $sdkLibRoot "$($sdkVer.Name)\um\x64")
    )

    $env:INCLUDE = ($includePaths -join ';') + $(if ($env:INCLUDE) { ';' + $env:INCLUDE } else { '' })
    $env:LIB = ($libPaths -join ';') + $(if ($env:LIB) { ';' + $env:LIB } else { '' })

    $msvcBin = Join-Path $msvcDir.FullName 'bin\Hostx64\x64'
    if (Test-Path $msvcBin) {
        $env:PATH = "$msvcBin;$env:PATH"
    }
}

function Find-XmakeNlohmannJson {
    param([string]$PackagesRoot)

    $root = Join-Path $PackagesRoot 'n\nlohmann_json'
    if (-not (Test-Path $root)) {
        throw "nlohmann_json xmake package cache not found under: $root"
    }

    $candidates = Get-ChildItem -Path $root -Directory |
        Sort-Object Name -Descending |
        ForEach-Object {
            Get-ChildItem -Path $_.FullName -Directory
        } |
        Where-Object { Test-Path (Join-Path $_.FullName 'include\nlohmann\json.hpp') }

    $selected = $candidates | Select-Object -First 1
    if (-not $selected) {
        throw "Could not find nlohmann/json.hpp under: $root"
    }
    return (Join-Path $selected.FullName 'include')
}

function Find-XmakeStaticPackage {
    param([string]$PackagesRoot, [string]$Name, [string]$Header)

    $root = Join-Path $PackagesRoot "$($Name[0])\$Name"
    if (-not (Test-Path $root)) {
        throw "$Name xmake package cache not found under: $root"
    }

    $scored = @()
    foreach ($verDir in (Get-ChildItem -Path $root -Directory | Sort-Object Name -Descending)) {
        foreach ($hashDir in (Get-ChildItem -Path $verDir.FullName -Directory)) {
            $incPath = Join-Path $hashDir.FullName 'include'
            $libPath = Join-Path $hashDir.FullName "lib\$Name.lib"
            $manifestPath = Join-Path $hashDir.FullName 'manifest.txt'
            if (-not (Test-Path (Join-Path $incPath $Header)) -or -not (Test-Path $libPath) -or
                -not (Test-Path $manifestPath)) {
                continue
            }

            # An import lib or a MinGW / debug / static-CRT build is not a suitable fallback.
            $manifest = Get-Content -LiteralPath $manifestPath -Raw
            if ($manifest -notmatch '\bplat\s*=\s*"windows"' -or $manifest -notmatch '\barch\s*=\s*"x64"' -or
                $manifest -notmatch '\bruntimes\s*=\s*"MD"' -or $manifest -notmatch '\bshared\s*=\s*false' -or
                $manifest -match '\bdebug\s*=\s*true') {
                continue
            }
            $score = if ($manifest -match '\btoolchains\s*=\s*"clang-cl"') { 2 }
                     elseif ($manifest -match '\btoolchains\s*=\s*"msvc"') { 1 }
                     else { 0 }

            $scored += [pscustomobject]@{
                Score   = $score
                Version = $verDir.Name
                Include = $incPath
                Lib     = $libPath
            }
        }
    }

    $best = $scored | Sort-Object -Property @{ Expression = 'Score'; Descending = $true }, @{ Expression = 'Version'; Descending = $true } | Select-Object -First 1
    if (-not $best) {
        throw "Could not find a Windows x64 static /MD $Name package (include\$Header + lib\$Name.lib) under: $root"
    }
    return $best
}

$repoRoot = (Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path
$packagesRoot = Join-Path $env:LOCALAPPDATA '.xmake\packages'

$clangCl = Resolve-ClangCl
Initialize-MsvcEnvironment

$nlohmannInc = Find-XmakeNlohmannJson -PackagesRoot $packagesRoot
$sqlitePkg = Find-XmakeStaticPackage -PackagesRoot $packagesRoot -Name sqlite3 -Header 'sqlite3.h'
$minizPkg = Find-XmakeStaticPackage -PackagesRoot $packagesRoot -Name miniz -Header 'miniz\miniz.h'
$fmtPkg = Find-XmakeStaticPackage -PackagesRoot $packagesRoot -Name fmt -Header 'fmt\format.h'

$stb = Get-ChildItem -Path (Join-Path $packagesRoot 's\stb\2025.03.14\*\include\stb\stb_vorbis.c') -File |
    Sort-Object FullName | Select-Object -First 1
if (-not $stb) { throw 'Missing stb 2025.03.14. Configure the client target with xmake first.' }

$sources = @(
    'tests\unit\test_core.cpp',
    'tests\unit\test_throw_stock.cpp',
    'tests\unit\test_bot_flash.cpp',
    'tests\unit\test_bot_aim.cpp',
    'tests\unit\test_combat_sounds.cpp',
    'src-client\ui\CombatSounds.cpp',
    'tests\unit\test_room_forfeit_afk.cpp',
    'tests\unit\test_spectate_flight.cpp',
    'src-server\core\Base64.cpp',
    'src-server\core\Config.cpp',
    'src-server\core\I18n.cpp',
    'src-server\arena\SgpkTemplateCodec.cpp',
    'src-server\arena\MapCoverStore.cpp',
    'src-server\arena\SlotPool.cpp',
    'src-server\arena\DirtyBlockTracker.cpp',
    'src-server\items\FunctionalItems.cpp',
    'src-server\economy\EconomyStore.cpp',
    'src-server\economy\EconomyService.cpp',
    'src-server\economy\ShopCatalogFile\CatalogFile.cpp',
    'src-common\covers\CoverValidation.cpp',
    'src-server\mode\SpawnSelector.cpp',
    'src-server\mode\ObjectiveRules.cpp',
    'src-server\storage\JsonStorage.cpp',
    'src-server\storage\SqliteDb.cpp'
) | ForEach-Object { Join-Path $repoRoot $_ }

foreach ($src in $sources) {
    if (-not (Test-Path -LiteralPath $src -PathType Leaf)) {
        throw "Required source file missing: $src"
    }
}

$sgpkSources = @(Get-ChildItem -LiteralPath (Join-Path $repoRoot 'third_party\sgpk\src') -Filter '*.cpp' -File |
    Sort-Object Name)
if ($sgpkSources.Count -eq 0) {
    throw 'No SGPK source files found under third_party/sgpk/src.'
}

# Each invocation owns its build directory and an empty data root for all fixtures.
$scratch = [System.IO.Path]::GetTempPath()
$runName = 'bedrockops-unit-' + [guid]::NewGuid().ToString('N')
$tempDir = (New-Item -ItemType Directory -Path (Join-Path $scratch $runName)).FullName
$oldTemp = $env:TEMP
$oldTmp = $env:TMP
$exitCode = 1
try {
    $dataDir = (New-Item -ItemType Directory -Path (Join-Path $tempDir 'data')).FullName
    $env:TEMP = $tempDir
    $env:TMP = $tempDir
    $testExe = Join-Path $tempDir 'test_core.exe'
    $shopInclude = Join-Path $tempDir 'BedrockOpsDefaultShop.inc'
    & python -B -E (Join-Path $repoRoot 'scripts\embed-shop.py') (Join-Path $repoRoot 'resources\server\shop.json') $shopInclude
    if ($LASTEXITCODE -ne 0 -or -not (Test-Path -LiteralPath $shopInclude -PathType Leaf)) {
        throw "Embedded default shop generation failed (exit code $LASTEXITCODE)"
    }
    $commonArgs = @(
        '/nologo',
        '/std:c++23preview',
        '/utf-8',
        '/EHs',
        '/MD',
        '/DNOMINMAX',
        '/DGAMEMOD_UNIT_TEST',
        '/DMINIZ_STATIC_DEFINE',
        "/I$(Join-Path $repoRoot 'third_party\sgpk\include')",
        '/imsvc', $minizPkg.Include
    )

    Write-Host "[UnitTests] Using clang-cl, sqlite3 $($sqlitePkg.Version), miniz $($minizPkg.Version), fmt $($fmtPkg.Version)"

    # Compile only vendored translation units at /W0. Project code remains /W4 /WX.
    $sgpkObjects = @()
    foreach ($src in $sgpkSources) {
        $obj = Join-Path $tempDir "vendor_$($src.BaseName).obj"
        & $clangCl @commonArgs /W0 /c "/Fo$obj" $src.FullName
        if ($LASTEXITCODE -ne 0) {
            throw "SGPK compilation failed for $($src.Name) (exit code $LASTEXITCODE)"
        }
        $sgpkObjects += $obj
    }

    $clangArgs = $commonArgs + @(
        '/W4',
        '/WX',
        "/I$(Join-Path $repoRoot 'src-server')",
        "/I$(Join-Path $repoRoot 'src-client')",
        "/I$(Join-Path $repoRoot 'src-common')",
        "/I$tempDir",
        '/imsvc', $nlohmannInc,
        '/imsvc', $stb.Directory.Parent.FullName,
        '/imsvc', $sqlitePkg.Include,
        '/imsvc', $fmtPkg.Include,
        "/Fo$tempDir\",
        "/Fe$testExe"
    ) + $sources + $sgpkObjects + @(
        '/link', '/WX',
        $sqlitePkg.Lib, $minizPkg.Lib, $fmtPkg.Lib,
        'WindowsCodecs.lib', 'Ole32.lib', 'Bcrypt.lib'
    )

    Write-Host '[UnitTests] Building the unit test suite...'
    & $clangCl @clangArgs
    if ($LASTEXITCODE -ne 0) {
        throw "L0 compilation or link failed (exit code $LASTEXITCODE)"
    }

    Write-Host '[UnitTests] Running L0 unit test suite...'
    Push-Location -LiteralPath $tempDir
    try {
        & $testExe $dataDir $repoRoot @prefixes
        $exitCode = $LASTEXITCODE
    } finally {
        Pop-Location
    }
} finally {
    $env:TEMP = $oldTemp
    $env:TMP = $oldTmp
    $target = (Resolve-Path -LiteralPath $tempDir).Path
    $expected = [System.IO.Path]::GetFullPath((Join-Path $scratch $runName))
    if ($target -ne $expected -or (Get-Item -LiteralPath $target).Attributes -band [IO.FileAttributes]::ReparsePoint) {
        throw "Unexpected unit test directory: $target"
    }
    Remove-Item -LiteralPath $target -Recurse -Force
}

exit $exitCode
