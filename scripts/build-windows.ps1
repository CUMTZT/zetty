[CmdletBinding()]
param(
    [string]$QtPrefix = $env:ZETTY_QT_PREFIX,
    [string]$DepsPrefix = $env:ZETTY_DEPS_PREFIX,
    [string]$BuildDir = "build-win",
    [switch]$SkipTests
)

$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $PSScriptRoot
if (!$QtPrefix) { $QtPrefix = Join-Path $root ".deps" }
if (!$DepsPrefix) { $DepsPrefix = Join-Path $root ".deps\conda\Library" }
if (![IO.Path]::IsPathRooted($BuildDir)) { $BuildDir = Join-Path $root $BuildDir }

function Invoke-BuildStep {
    param([string]$Program, [string[]]$Arguments)
    & $Program @Arguments
    if ($LASTEXITCODE -ne 0) { throw "$Program failed ($LASTEXITCODE)" }
}

$qt = (Resolve-Path -LiteralPath $QtPrefix).Path
$deps = (Resolve-Path -LiteralPath $DepsPrefix).Path
$deploy = Join-Path $qt "bin\windeployqt.exe"
if (!(Test-Path -LiteralPath $deploy)) { throw "Missing $deploy" }

$oldPath = $env:Path
try {
    $env:Path = "$qt\bin;$deps\bin;$oldPath"
    $tests = if ($SkipTests) { "OFF" } else { "ON" }
    Invoke-BuildStep cmake @(
        "-S", $root, "-B", $BuildDir, "-G", "Visual Studio 17 2022", "-A", "x64",
        "-DCMAKE_PREFIX_PATH=$qt;$deps", "-DOPENSSL_ROOT_DIR=$deps",
        "-DZETTY_QT_MAJOR=6", "-DZETTY_BUILD_TESTS=$tests"
    )
    Invoke-BuildStep cmake @("--build", $BuildDir, "--config", "Release", "--parallel", "4")
    if (!$SkipTests) {
        Invoke-BuildStep ctest @("--test-dir", $BuildDir, "-C", "Release", "--output-on-failure")
    }

    $prefix = Join-Path $BuildDir "dist"
    $bin = Join-Path $prefix "bin"
    $exe = Join-Path $bin "zetty.exe"
    Invoke-BuildStep cmake @("--install", $BuildDir, "--config", "Release", "--prefix", $prefix)
    # CMake installs the MSVC runtime. Deploy Qt plugins and non-Qt DLLs separately.
    $deployArgs = @("--release", "--no-compiler-runtime", "--no-opengl-sw",
                    "--no-system-d3d-compiler", "--no-translations")
    if (& $deploy --help | Select-String -SimpleMatch "--no-system-dxc-compiler") {
        $deployArgs += "--no-system-dxc-compiler"
    }
    Invoke-BuildStep $deploy ($deployArgs + $exe)
    foreach ($qm in @("qtbase_zh_CN.qm", "qtbase_zh_TW.qm")) {
        $translation = Join-Path $qt "translations\$qm"
        if (Test-Path -LiteralPath $translation) {
            $translations = New-Item -ItemType Directory -Force -Path (Join-Path $bin "translations")
            Copy-Item -LiteralPath $translation -Destination $translations.FullName -Force
        }
    }
    $dlls = Get-ChildItem -LiteralPath (Join-Path $deps "bin") -File |
        Where-Object { $_.Name -match '^(libcrypto(-.*)?|(lib)?ssh2(-.*)?|zlib1?)\.dll$' }
    foreach ($dll in $dlls) {
        Copy-Item -LiteralPath $dll.FullName -Destination $bin -Force
    }
    Write-Host "Zetty: $exe"
} finally {
    $env:Path = $oldPath
}
