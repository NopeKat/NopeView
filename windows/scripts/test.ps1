#Requires -Version 7.0
<#
.SYNOPSIS
    Runs the NopeView unit test suite through CTest.

.DESCRIPTION
    Uses the GoogleTest discovery written at build time. The build directory must
    already exist; run scripts/build.ps1 first when it does not.

.PARAMETER Configuration
    Build configuration to test: Debug (default) or Release.

.PARAMETER Filter
    GoogleTest filter forwarded to CTest as a regular expression (-R).

.PARAMETER List
    Only lists the discovered tests.

.EXAMPLE
    pwsh -File scripts/test.ps1 -Configuration Debug
#>
[CmdletBinding()]
param(
    [ValidateSet('Debug', 'Release')]
    [string]$Configuration = 'Debug',

    [string]$Filter = '',

    [switch]$List
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

$scriptDir = Split-Path -Parent $PSCommandPath
$windowsRoot = Split-Path -Parent $scriptDir
$preset = 'windows-x64-' + $Configuration.ToLowerInvariant()
$buildDir = Join-Path $windowsRoot ('out\' + $preset)

if (-not (Test-Path -LiteralPath (Join-Path $buildDir 'build.ninja'))) {
    throw ("No build found in {0}. Run scripts/build.ps1 -Configuration {1} first." -f $buildDir, $Configuration)
}

function Resolve-CTest {
    $command = Get-Command ctest -ErrorAction SilentlyContinue
    if ($command) {
        return $command.Source
    }

    $cmake = Get-Command cmake -ErrorAction SilentlyContinue
    if ($cmake) {
        $candidate = Join-Path (Split-Path -Parent $cmake.Source) 'ctest.exe'
        if (Test-Path -LiteralPath $candidate) {
            return $candidate
        }
    }

    $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
    if (Test-Path -LiteralPath $vswhere) {
        $vsRoot = (& $vswhere -latest -products * -property installationPath).Trim()
        $candidate = Join-Path $vsRoot 'Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\ctest.exe'
        if (Test-Path -LiteralPath $candidate) {
            return $candidate
        }
    }

    throw 'ctest not found. Install CMake or add it to PATH.'
}

$ctest = Resolve-CTest
$testArgs = @('--preset', $preset)
if ($Filter) {
    $testArgs += @('-R', $Filter)
}
if ($List) {
    $testArgs += '-N'
}

Push-Location -LiteralPath $windowsRoot
try {
    & $ctest @testArgs
    $exitCode = $LASTEXITCODE
} finally {
    Pop-Location
}

if ($exitCode -ne 0) {
    throw ("Tests failed with exit code {0}." -f $exitCode)
}

Write-Host 'All tests passed.'
exit 0
