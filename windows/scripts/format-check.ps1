#Requires -Version 7.0
<#
.SYNOPSIS
    Checks NopeView sources against the repository .clang-format.

.DESCRIPTION
    Mirrors the pull request format gate: it only reports violations and never
    rewrites files unless -Fix is given explicitly. Exits with 1 when any file
    deviates from the style, 2 when clang-format itself is unavailable.

.PARAMETER Fix
    Rewrites files in place instead of reporting violations.

.EXAMPLE
    pwsh -File scripts/format-check.ps1
#>
[CmdletBinding()]
param(
    [switch]$Fix
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

$scriptDir = Split-Path -Parent $PSCommandPath
$windowsRoot = Split-Path -Parent $scriptDir

function Resolve-ClangFormat {
    if ($env:NOPEVIEW_CLANG_FORMAT) {
        if (Test-Path -LiteralPath $env:NOPEVIEW_CLANG_FORMAT) {
            return $env:NOPEVIEW_CLANG_FORMAT
        }

        throw "NOPEVIEW_CLANG_FORMAT points at a missing file: $env:NOPEVIEW_CLANG_FORMAT"
    }

    $command = Get-Command clang-format -ErrorAction SilentlyContinue
    if ($command) {
        return $command.Source
    }

    $candidates = @(
        'C:\Program Files\LLVM\bin\clang-format.exe',
        (Join-Path $env:LOCALAPPDATA 'Programs\LLVM\bin\clang-format.exe')
    )

    $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
    if (Test-Path -LiteralPath $vswhere) {
        $vsRoot = (& $vswhere -latest -products * -property installationPath).Trim()
        if ($vsRoot) {
            $candidates += @(
                (Join-Path $vsRoot 'VC\Tools\Llvm\x64\bin\clang-format.exe'),
                (Join-Path $vsRoot 'VC\Tools\Llvm\bin\clang-format.exe')
            )
        }
    }

    foreach ($candidate in $candidates) {
        if (Test-Path -LiteralPath $candidate) {
            return $candidate
        }
    }

    Write-Host 'clang-format was not found.' -ForegroundColor Red
    Write-Host 'Install LLVM, add clang-format to PATH, or set NOPEVIEW_CLANG_FORMAT to its full path.'
    exit 2
}

$clangFormat = Resolve-ClangFormat
$styleFile = Join-Path $windowsRoot '.clang-format'
if (-not (Test-Path -LiteralPath $styleFile)) {
    throw "Style file not found: $styleFile"
}

$sourceRoots = @('include', 'src', 'tests') | ForEach-Object { Join-Path $windowsRoot $_ }
$extensions = @('.h', '.hpp', '.c', '.cpp')

$files = foreach ($root in $sourceRoots) {
    if (-not (Test-Path -LiteralPath $root)) {
        continue
    }

    Get-ChildItem -LiteralPath $root -Recurse -File | Where-Object { $extensions -contains $_.Extension }
}

if (-not $files) {
    Write-Host 'No C/C++ sources found.'
    exit 0
}

$violations = @()
foreach ($file in $files) {
    if ($Fix) {
        & $clangFormat -i --style=file $file.FullName
        if ($LASTEXITCODE -ne 0) {
            $violations += $file.FullName
        }
        continue
    }

    $output = & $clangFormat --dry-run --Werror --style=file $file.FullName 2>&1
    if ($LASTEXITCODE -ne 0) {
        $violations += [pscustomobject]@{
            File   = $file.FullName
            Detail = ($output | Select-Object -First 5) -join [Environment]::NewLine
        }
    }
}

if ($Fix) {
    Write-Host ("Formatted {0} file(s) with {1}" -f @($files).Count, $clangFormat)
    if ($violations.Count -gt 0) {
        Write-Host ("clang-format failed on {0} file(s):" -f $violations.Count) -ForegroundColor Red
        $violations | ForEach-Object { Write-Host ("  {0}" -f $_) }
        exit 1
    }

    exit 0
}

Write-Host ("Checked {0} files with {1}" -f @($files).Count, $clangFormat)

if ($violations.Count -eq 0) {
    Write-Host 'Formatting is clean.'
    exit 0
}

Write-Host ("{0} file(s) need formatting:" -f $violations.Count) -ForegroundColor Yellow
foreach ($violation in $violations) {
    Write-Host ("  {0}" -f $violation.File)
    if ($violation.Detail) {
        Write-Host $violation.Detail
    }
}

exit 1
