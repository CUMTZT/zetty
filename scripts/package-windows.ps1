[CmdletBinding()]
param(
    [string]$QtPrefix = $env:ZERMINAL_QT_PREFIX,
    [string]$DepsPrefix = $env:ZERMINAL_DEPS_PREFIX,
    [string]$BuildDir = "build-win",
    [switch]$SkipBuild,
    [switch]$SkipTests,
    [string]$Version = "",
    [string]$OutputDir = "",
    [string]$WixPath = "",
    [string]$WixVersion = "6.0.2"
)

$ErrorActionPreference = "Stop"

$root = Split-Path -Parent $PSScriptRoot
if (![IO.Path]::IsPathRooted($BuildDir)) {
    $BuildDir = Join-Path $root $BuildDir
}
$BuildDir = [IO.Path]::GetFullPath($BuildDir)

if (!$SkipBuild) {
    $buildArgs = @{ BuildDir = $BuildDir }
    if ($QtPrefix) { $buildArgs.QtPrefix = $QtPrefix }
    if ($DepsPrefix) { $buildArgs.DepsPrefix = $DepsPrefix }
    if ($SkipTests) { $buildArgs.SkipTests = $true }
    Write-Host "==> Building and deploying zerminal"
    & (Join-Path $PSScriptRoot "build-windows.ps1") @buildArgs
}

$dist = Join-Path $BuildDir "dist"
$exe = Join-Path $dist "bin\zerminal.exe"
if (!(Test-Path -LiteralPath $exe)) {
    throw "Missing $exe. Run scripts\build-windows.ps1 first or omit -SkipBuild."
}

if (!$Version) {
    $cmakeText = [IO.File]::ReadAllText((Join-Path $root "CMakeLists.txt"))
    if ($cmakeText -match 'project\s*\(\s*zerminal\s+VERSION\s+([0-9]+(?:\.[0-9]+)+)') {
        $Version = $Matches[1]
    } else {
        throw "Cannot read the project version from CMakeLists.txt; pass -Version explicitly."
    }
}
if ($Version -notmatch '^[0-9]+(\.[0-9]+){1,3}$') {
    throw "Invalid version '$Version'; expected a numeric version such as 0.1.0."
}

if (!$OutputDir) {
    $OutputDir = Join-Path $BuildDir "installer"
}
if (![IO.Path]::IsPathRooted($OutputDir)) {
    $OutputDir = Join-Path $root $OutputDir
}
if (!(Test-Path -LiteralPath $OutputDir)) {
    New-Item -ItemType Directory -Path $OutputDir -Force | Out-Null
}
$OutputDir = (Resolve-Path -LiteralPath $OutputDir).Path
$workDir = Join-Path $OutputDir "work"
if (!(Test-Path -LiteralPath $workDir)) {
    New-Item -ItemType Directory -Path $workDir -Force | Out-Null
}
$msiPath = Join-Path $OutputDir ("Zerminal-{0}-x64.msi" -f $Version)

$WixPath = $WixPath.Trim()
if (!$WixPath) {
    $WixPath = Join-Path $root (".deps\wix\{0}\wix.exe" -f $WixVersion)
}
if (!(Test-Path -LiteralPath $WixPath)) {
    Write-Host "==> Downloading WiX Toolset $WixVersion from NuGet"
    if ($PSVersionTable.PSVersion.Major -lt 6) {
        try {
            [Net.ServicePointManager]::SecurityProtocol =
                [Net.ServicePointManager]::SecurityProtocol -bor [Net.SecurityProtocolType]::Tls12
        } catch {
        }
    }
    $temp = Join-Path ([IO.Path]::GetTempPath()) ("zerminal-wix-" + [guid]::NewGuid().ToString("N"))
    New-Item -ItemType Directory -Path $temp -Force | Out-Null
    try {
        $package = Join-Path $temp "wix.$WixVersion.nupkg"
        $url = "https://api.nuget.org/v3-flatcontainer/wix/$WixVersion/wix.$WixVersion.nupkg"
        try {
            Invoke-WebRequest -Uri $url -OutFile $package -UseBasicParsing
        } catch {
            throw "Failed to download WiX $WixVersion from $url : $($_.Exception.Message)"
        }
        $extracted = Join-Path $temp "x"
        Expand-Archive -LiteralPath $package -DestinationPath $extracted -Force
        $found = Get-ChildItem -LiteralPath $extracted -Recurse -File -Filter "wix.exe" |
            Select-Object -First 1
        if (!$found) {
            throw "The downloaded WiX package does not contain wix.exe."
        }
        $destination = Split-Path -Parent $WixPath
        New-Item -ItemType Directory -Path $destination -Force | Out-Null
        Copy-Item -Path (Join-Path $found.DirectoryName "*") -Destination $destination -Recurse -Force
    } finally {
        Remove-Item -LiteralPath $temp -Recurse -Force -ErrorAction SilentlyContinue
    }
}
if (!(Test-Path -LiteralPath $WixPath)) {
    throw "WiX executable not found: $WixPath"
}
$WixPath = (Resolve-Path -LiteralPath $WixPath).Path

$wixError = $null
try {
    $wixOutput = & $WixPath --version 2>&1
    if ($LASTEXITCODE -ne 0) {
        $wixError = ($wixOutput | Out-String).Trim()
    }
} catch {
    $wixError = $_.Exception.Message
}
if ($wixError) {
    throw "Cannot run WiX at $WixPath (a .NET 6 or newer runtime is required): $wixError"
}

$files = @()
$binDir = Join-Path $dist "bin"
$binRoot = (Resolve-Path -LiteralPath $binDir).Path
foreach ($file in Get-ChildItem -LiteralPath $binRoot -Recurse -File) {
    $relative = $file.FullName.Substring($binRoot.Length + 1)
    $files += [pscustomobject]@{ Source = $file.FullName; Target = $relative }
}
$docDir = Join-Path $dist "share\doc\zerminal"
if (Test-Path -LiteralPath $docDir) {
    $docRoot = (Resolve-Path -LiteralPath $docDir).Path
    foreach ($file in Get-ChildItem -LiteralPath $docRoot -Recurse -File) {
        $relative = $file.FullName.Substring($docRoot.Length + 1)
        $files += [pscustomobject]@{
            Source = $file.FullName
            Target = (Join-Path "doc" $relative)
        }
    }
}
$files = @($files | Sort-Object -Property Target)
if (-not ($files | Where-Object { $_.Target -ieq "zerminal.exe" })) {
    throw "The dist tree does not contain bin\zerminal.exe."
}

$uuidNamespace = [guid]"6ba7b810-9dad-11d1-80b4-00c04fd430c8"
function Get-StableGuid([string]$name) {
    $sha1 = [System.Security.Cryptography.SHA1]::Create()
    try {
        $namespaceBytes = $script:uuidNamespace.ToByteArray()
        $nameBytes = [System.Text.Encoding]::UTF8.GetBytes($name)
        $all = [System.Array]::CreateInstance([byte], $namespaceBytes.Length + $nameBytes.Length)
        [Array]::Copy($namespaceBytes, 0, $all, 0, $namespaceBytes.Length)
        [Array]::Copy($nameBytes, 0, $all, $namespaceBytes.Length, $nameBytes.Length)
        $hash = $sha1.ComputeHash($all)
    } finally {
        $sha1.Dispose()
    }
    $bytes = [System.Array]::CreateInstance([byte], 16)
    [Array]::Copy($hash, 0, $bytes, 0, 16)
    $bytes[6] = [byte](($bytes[6] -band 0x0F) -bor 0x50)
    $bytes[8] = [byte](($bytes[8] -band 0x3F) -bor 0x80)
    $guid = New-Object System.Guid -ArgumentList (,$bytes)
    return $guid.ToString("B").ToUpperInvariant()
}
function Get-ShortHash([string]$text) {
    $sha1 = [System.Security.Cryptography.SHA1]::Create()
    try {
        $hash = $sha1.ComputeHash([System.Text.Encoding]::UTF8.GetBytes($text))
    } finally {
        $sha1.Dispose()
    }
    return ([BitConverter]::ToString($hash).Replace("-", "").Substring(0, 16))
}

$dirSet = New-Object 'System.Collections.Generic.HashSet[string]' ([System.StringComparer]::OrdinalIgnoreCase)
[void]$dirSet.Add("")
foreach ($file in $files) {
    $directory = [IO.Path]::GetDirectoryName($file.Target)
    while ($directory) {
        [void]$dirSet.Add($directory)
        $directory = [IO.Path]::GetDirectoryName($directory)
    }
}
$dirIds = @{ "" = "INSTALLFOLDER" }
foreach ($directory in @($dirSet)) {
    if ($directory) {
        $dirIds[$directory] = "D_" + (Get-ShortHash ("dir:" + $directory.ToLowerInvariant()))
    }
}

function Get-DirectoryTreeXml([string]$parent, [string]$indent) {
    $builder = New-Object System.Text.StringBuilder
    $children = @($dirSet | Where-Object {
        $_ -and ([IO.Path]::GetDirectoryName($_) -ieq $parent)
    } | Sort-Object)
    foreach ($child in $children) {
        $name = [System.Security.SecurityElement]::Escape([IO.Path]::GetFileName($child))
        $id = $dirIds[$child]
        $hasChildren = @($dirSet | Where-Object {
            $_ -and ([IO.Path]::GetDirectoryName($_) -ieq $child)
        }).Count -gt 0
        if ($hasChildren) {
            [void]$builder.Append("$indent<Directory Id=`"$id`" Name=`"$name`">`n")
            [void]$builder.Append((Get-DirectoryTreeXml $child "$indent  "))
            [void]$builder.Append("$indent</Directory>`n")
        } else {
            [void]$builder.Append("$indent<Directory Id=`"$id`" Name=`"$name`" />`n")
        }
    }
    return $builder.ToString()
}

$grouped = @{}
foreach ($file in $files) {
    $directory = [IO.Path]::GetDirectoryName($file.Target)
    if (!$grouped.ContainsKey($directory)) {
        $grouped[$directory] = New-Object System.Collections.ArrayList
    }
    [void]$grouped[$directory].Add($file)
}

$groupsXml = New-Object System.Text.StringBuilder
$featureRefsXml = New-Object System.Text.StringBuilder
foreach ($directory in ($grouped.Keys | Sort-Object)) {
    $dirId = $dirIds[$directory]
    $groupId = "CG_" + $dirId
    [void]$groupsXml.Append("    <ComponentGroup Id=`"$groupId`" Directory=`"$dirId`">`n")
    foreach ($file in @($grouped[$directory] | Sort-Object -Property Target)) {
        $relative = $file.Target.Replace('\', '/').ToLowerInvariant()
        $hash = Get-ShortHash ("file:" + $relative)
        $fileId = "F_" + $hash
        $componentId = "C_" + $hash
        $guid = Get-StableGuid ("component:" + $relative)
        $source = [System.Security.SecurityElement]::Escape($file.Source)
        [void]$groupsXml.Append("      <Component Id=`"$componentId`" Guid=`"$guid`">`n")
        if ($relative -eq "zerminal.exe") {
            [void]$groupsXml.Append("        <File Id=`"$fileId`" Source=`"$source`" KeyPath=`"yes`">`n")
            [void]$groupsXml.Append("          <Shortcut Id=`"StartMenuShortcut`" Directory=`"ProgramMenuDir`" WorkingDirectory=`"INSTALLFOLDER`" Name=`"Zerminal`" Description=`"Zerminal Terminal`" Advertise=`"no`" />`n")
            [void]$groupsXml.Append("          <Shortcut Id=`"DesktopShortcut`" Directory=`"DesktopFolder`" WorkingDirectory=`"INSTALLFOLDER`" Name=`"Zerminal`" Description=`"Zerminal Terminal`" Advertise=`"no`" />`n")
            [void]$groupsXml.Append("        </File>`n")
        } else {
            [void]$groupsXml.Append("        <File Id=`"$fileId`" Source=`"$source`" KeyPath=`"yes`" />`n")
        }
        [void]$groupsXml.Append("      </Component>`n")
    }
    [void]$groupsXml.Append("    </ComponentGroup>`n")
    [void]$featureRefsXml.Append("      <ComponentGroupRef Id=`"$groupId`" />`n")
}

$iconFile = (Resolve-Path -LiteralPath (Join-Path $root "assets\zerminal.ico")).Path
$templatePath = Join-Path $root "installer\Zerminal.wxs.in"
$template = [IO.File]::ReadAllText($templatePath, [Text.Encoding]::UTF8)
$wxs = $template.
    Replace("@VERSION@", $Version).
    Replace("@ICON_FILE@", [System.Security.SecurityElement]::Escape($iconFile)).
    Replace("@DIRECTORY_TREE@", (Get-DirectoryTreeXml "" "        ")).
    Replace("@COMPONENT_GROUPS@", $groupsXml.ToString()).
    Replace("@FEATURE_REFS@", $featureRefsXml.ToString())
if ($wxs -match '@[A-Z_]+@') {
    throw "The generated WXS still contains an unresolved placeholder."
}
$wxsPath = Join-Path $workDir "Zerminal.wxs"
$utf8 = New-Object System.Text.UTF8Encoding -ArgumentList $false
[IO.File]::WriteAllText($wxsPath, $wxs, $utf8)

$extensionRef = "WixToolset.UI.wixext/{0}" -f $WixVersion
$extensionCache = Join-Path $workDir (".wix\extensions\WixToolset.UI.wixext\{0}" -f $WixVersion)
Push-Location $workDir
try {
    if (!(Test-Path -LiteralPath $extensionCache)) {
        Write-Host "==> Downloading WiX UI extension $WixVersion"
        & $WixPath extension add $extensionRef
        if ($LASTEXITCODE -ne 0) {
            throw "Failed to add the WiX UI extension ($extensionRef)."
        }
    }
    Write-Host "==> Building MSI $msiPath"
    & $WixPath build -arch x64 -culture zh-CN -ext $extensionRef -pdbtype none -o $msiPath $wxsPath
    if ($LASTEXITCODE -ne 0) {
        throw "WiX build failed ($LASTEXITCODE)."
    }
} finally {
    Pop-Location
}
if (!(Test-Path -LiteralPath $msiPath)) {
    throw "WiX did not produce $msiPath."
}
$msi = Get-Item -LiteralPath $msiPath
Write-Host ("Zerminal MSI: {0} ({1:N1} MB)" -f $msi.FullName, ($msi.Length / 1MB))
