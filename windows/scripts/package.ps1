#Requires -Version 7.0
<#
.SYNOPSIS
    Builds the green (portable) NopeView zip from an existing build tree.

.DESCRIPTION
    Packages the runtime artefacts, the import libraries and the bundled plugins
    into out/package. The archive keeps the bin/, lib/ and plugins/ layout, so
    extracting it produces a folder that runs as is: nopeview.exe resolves its
    DLLs from its own directory.

    The build tree must exist: run scripts/build.ps1 first.

.PARAMETER Configuration
    Build configuration to package: Debug or Release (default).

.EXAMPLE
    pwsh -File scripts/package.ps1 -Configuration Release
#>
[CmdletBinding()]
param(
    [ValidateSet('Debug', 'Release')]
    [string]$Configuration = 'Release'
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

$scriptDir = Split-Path -Parent $PSCommandPath
$windowsRoot = Split-Path -Parent $scriptDir
$preset = 'windows-x64-' + $Configuration.ToLowerInvariant()
$buildDir = Join-Path $windowsRoot ('out\' + $preset)
$binDir = Join-Path $buildDir 'bin'
$libDir = Join-Path $buildDir 'lib'

if (-not (Test-Path -LiteralPath (Join-Path $binDir 'nopeview.exe'))) {
    throw ("No build found in {0}. Run scripts/build.ps1 -Configuration {1} first." -f $buildDir, $Configuration)
}

$cmakeLists = Get-Content -LiteralPath (Join-Path $windowsRoot 'CMakeLists.txt') -Raw
$versionMatch = [regex]::Match($cmakeLists, 'project\s*\(\s*nopeview\s+VERSION\s+([0-9]+\.[0-9]+\.[0-9]+\.[0-9]+)')
if (-not $versionMatch.Success) {
    throw 'Unable to read the project version from CMakeLists.txt.'
}
$version = $versionMatch.Groups[1].Value

$packageName = 'NopeView-{0}-windows-x64-{1}' -f $version, $Configuration.ToLowerInvariant()
$packageRoot = Join-Path $windowsRoot 'out\package'
$stagingDir = Join-Path $packageRoot $packageName
$zipPath = Join-Path $packageRoot ($packageName + '.zip')

if (Test-Path -LiteralPath $stagingDir) {
    Remove-Item -LiteralPath $stagingDir -Recurse -Force
}
if (Test-Path -LiteralPath $zipPath) {
    Remove-Item -LiteralPath $zipPath -Force
}

$stagingBin = Join-Path $stagingDir 'bin'
$stagingLib = Join-Path $stagingDir 'lib'
$stagingPlugins = Join-Path $stagingDir 'plugins'
New-Item -ItemType Directory -Force -Path $stagingBin, $stagingLib, $stagingPlugins | Out-Null

# Test binaries and their symbols never ship.
$excludedNames = @('nopeview_tests.exe', 'nopeview_tests.lib', 'nopeview_tests.pdb')

# Runtime: executables, DLLs and symbols when a debug build produced them.
foreach ($pattern in @('*.exe', '*.dll', '*.pdb')) {
    Get-ChildItem -LiteralPath $binDir -Filter $pattern -File -ErrorAction SilentlyContinue |
        Where-Object { $excludedNames -notcontains $_.Name } |
        ForEach-Object { Copy-Item -LiteralPath $_.FullName -Destination (Join-Path $stagingBin $_.Name) -Force }
}

# Import libraries and linker symbols, kept for plugin authors.
if (Test-Path -LiteralPath $libDir) {
    foreach ($pattern in @('*.lib', '*.pdb')) {
        Get-ChildItem -LiteralPath $libDir -Filter $pattern -File -ErrorAction SilentlyContinue |
            Where-Object { $excludedNames -notcontains $_.Name } |
            ForEach-Object { Copy-Item -LiteralPath $_.FullName -Destination (Join-Path $stagingLib $_.Name) -Force }
    }
}

# Bundled plugins; the directory stays present even while it is empty.
$pluginSource = Join-Path $windowsRoot 'plugins'
if (Test-Path -LiteralPath $pluginSource) {
    Get-ChildItem -LiteralPath $pluginSource -File -Recurse -ErrorAction SilentlyContinue | ForEach-Object {
        Copy-Item -LiteralPath $_.FullName -Destination $stagingPlugins -Force
    }
}

$required = @('nopeview.exe', 'nopeview_kernel.dll', 'nopeview_ui.dll')
foreach ($name in $required) {
    if (-not (Test-Path -LiteralPath (Join-Path $stagingBin $name))) {
        throw ("Package is incomplete, missing bin\{0}." -f $name)
    }
}

Add-Type -AssemblyName System.IO.Compression.FileSystem
[System.IO.Compression.ZipFile]::CreateFromDirectory(
    $stagingDir,
    $zipPath,
    [System.IO.Compression.CompressionLevel]::Optimal,
    $true)

$archive = [System.IO.Compression.ZipFile]::OpenRead($zipPath)
try {
    $entryCount = $archive.Entries.Count
    $entryNames = $archive.Entries | ForEach-Object { $_.FullName } | Sort-Object
} finally {
    $archive.Dispose()
}

$zipInfo = Get-Item -LiteralPath $zipPath
Write-Host ("Package: {0}" -f $zipPath)
Write-Host ("Size:    {0:N0} bytes, {1} entries" -f $zipInfo.Length, $entryCount)
Write-Host 'Entries:'
foreach ($name in $entryNames) {
    Write-Host ('  ' + $name)
}

Write-Host 'Packaging finished.'
exit 0
