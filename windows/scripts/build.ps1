#Requires -Version 7.0
<#
.SYNOPSIS
    Configures and builds NopeView for Windows x64 with Ninja and MSVC.

.DESCRIPTION
    Resolves Visual Studio, sets up the MSVC and Windows SDK environment in the
    current PowerShell process, then runs the CMake preset for the requested
    configuration. Nothing is installed and no global state is modified.

.PARAMETER Configuration
    Build configuration: Debug (default) or Release.

.PARAMETER Clean
    Deletes the preset build directory before configuring.

.PARAMETER NoTests
    Configures with NOPEVIEW_BUILD_TESTS=OFF.

.EXAMPLE
    pwsh -File scripts/build.ps1 -Configuration Debug
#>
[CmdletBinding()]
param(
    [ValidateSet('Debug', 'Release')]
    [string]$Configuration = 'Debug',

    [switch]$Clean,

    [switch]$NoTests
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

$scriptDir = Split-Path -Parent $PSCommandPath
$windowsRoot = Split-Path -Parent $scriptDir
$preset = 'windows-x64-' + $Configuration.ToLowerInvariant()
$buildDir = Join-Path $windowsRoot ('out\' + $preset)

function Get-VisualStudioRoot {
    $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
    if (-not (Test-Path -LiteralPath $vswhere)) {
        throw 'vswhere.exe not found. Install Visual Studio with the C++ desktop workload.'
    }

    $root = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
    if (-not $root) {
        throw 'No Visual Studio installation provides the MSVC x64 toolset.'
    }

    return $root.Trim()
}

function Get-LatestVersionDirectory {
    param(
        [Parameter(Mandatory = $true)][string]$Path,
        [Parameter(Mandatory = $true)][string]$Filter
    )

    $directories = Get-ChildItem -LiteralPath $Path -Directory -Filter $Filter -ErrorAction SilentlyContinue
    if (-not $directories) {
        return $null
    }

    return $directories | Sort-Object -Property { [version]$_.Name } -Descending | Select-Object -First 1
}

function Initialize-MsvcEnvironment {
    param([Parameter(Mandatory = $true)][string]$VisualStudioRoot)

    $toolsetRoot = Join-Path $VisualStudioRoot 'VC\Tools\MSVC'
    $toolset = Get-LatestVersionDirectory -Path $toolsetRoot -Filter '14.*'
    if (-not $toolset) {
        throw "No MSVC toolset found under $toolsetRoot."
    }

    $sdkRoot = (Get-ItemProperty -Path 'HKLM:\SOFTWARE\Microsoft\Windows Kits\Installed Roots' -Name KitsRoot10).KitsRoot10
    $sdk = Get-LatestVersionDirectory -Path (Join-Path $sdkRoot 'Include') -Filter '10.*'
    if (-not $sdk) {
        throw "No Windows 10/11 SDK found under $sdkRoot."
    }

    $msvcBin = Join-Path $toolset.FullName 'bin\Hostx64\x64'
    $sdkBin = Join-Path $sdkRoot ('bin\' + $sdk.Name + '\x64')
    foreach ($required in @($msvcBin, $sdkBin)) {
        if (-not (Test-Path -LiteralPath $required)) {
            throw "Required tool directory missing: $required"
        }
    }

    $include = @(
        (Join-Path $toolset.FullName 'include'),
        (Join-Path $sdkRoot ('Include\' + $sdk.Name + '\ucrt')),
        (Join-Path $sdkRoot ('Include\' + $sdk.Name + '\shared')),
        (Join-Path $sdkRoot ('Include\' + $sdk.Name + '\um')),
        # winrt carries wrl/client.h, the COM smart pointer header the kernel uses.
        (Join-Path $sdkRoot ('Include\' + $sdk.Name + '\winrt'))
    )
    $lib = @(
        (Join-Path $toolset.FullName 'lib\x64'),
        (Join-Path $sdkRoot ('Lib\' + $sdk.Name + '\ucrt\x64')),
        (Join-Path $sdkRoot ('Lib\' + $sdk.Name + '\um\x64'))
    )

    $env:Path = (@($msvcBin, $sdkBin) + $env:Path) -join ';'
    $env:INCLUDE = $include -join ';'
    $env:LIB = $lib -join ';'

    Write-Host ("MSVC {0}, Windows SDK {1}" -f $toolset.Name, $sdk.Name)
}

function Resolve-Ninja {
    param([Parameter(Mandatory = $true)][string]$VisualStudioRoot)

    $command = Get-Command ninja -ErrorAction SilentlyContinue
    if ($command) {
        return $command.Source
    }

    $bundled = Join-Path $VisualStudioRoot 'Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja\ninja.exe'
    if (Test-Path -LiteralPath $bundled) {
        return $bundled
    }

    throw 'Ninja not found. Install Ninja or add it to PATH.'
}

function Resolve-CMake {
    param([Parameter(Mandatory = $true)][string]$VisualStudioRoot)

    $command = Get-Command cmake -ErrorAction SilentlyContinue
    if ($command) {
        return $command.Source
    }

    $bundled = Join-Path $VisualStudioRoot 'Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe'
    if (Test-Path -LiteralPath $bundled) {
        return $bundled
    }

    throw 'CMake not found. Install CMake or add it to PATH.'
}

$visualStudioRoot = Get-VisualStudioRoot
Initialize-MsvcEnvironment -VisualStudioRoot $visualStudioRoot

$ninja = Resolve-Ninja -VisualStudioRoot $visualStudioRoot
$ninjaDir = Split-Path -Parent $ninja
if (($env:Path -split ';') -notcontains $ninjaDir) {
    $env:Path = $ninjaDir + ';' + $env:Path
}

$cmake = Resolve-CMake -VisualStudioRoot $visualStudioRoot

Write-Host ("cmake: {0}" -f $cmake)
Write-Host ("ninja: {0}" -f $ninja)

Push-Location -LiteralPath $windowsRoot
try {
    if ($Clean -and (Test-Path -LiteralPath $buildDir)) {
        Write-Host ("Cleaning {0}" -f $buildDir)
        Remove-Item -LiteralPath $buildDir -Recurse -Force
    }

    $configureArgs = @('--preset', $preset)
    if ($NoTests) {
        $configureArgs += '-DNOPEVIEW_BUILD_TESTS=OFF'
    }

    Write-Host ('== configure: ' + $preset + ' ==')
    & $cmake @configureArgs
    if ($LASTEXITCODE -ne 0) {
        throw ("Configure failed with exit code {0}." -f $LASTEXITCODE)
    }

    Write-Host ('== build: ' + $preset + ' ==')
    & $cmake --build --preset $preset
    if ($LASTEXITCODE -ne 0) {
        throw ("Build failed with exit code {0}." -f $LASTEXITCODE)
    }
} finally {
    Pop-Location
}

$binDir = Join-Path $buildDir 'bin'
if (Test-Path -LiteralPath $binDir) {
    Write-Host '== artefacts =='
    Get-ChildItem -LiteralPath $binDir -File | Sort-Object Name | ForEach-Object {
        Write-Host ("  {0,-24} {1,12:N0} bytes" -f $_.Name, $_.Length)
    }
}

Write-Host 'Build finished.'
exit 0
