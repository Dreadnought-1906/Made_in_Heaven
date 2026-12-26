param(
    [string]$BuildDir = 'build-v1.0.2'
)

$ErrorActionPreference = 'Stop'

$root = Split-Path -Parent $MyInvocation.MyCommand.Path
$buildPath = if ([System.IO.Path]::IsPathRooted($BuildDir)) { $BuildDir } else { Join-Path $root $BuildDir }

function Find-VcVarsX86 {
    $editions = @('BuildTools', 'Community', 'Professional', 'Enterprise')
    $bases = @(
        ${env:ProgramFiles(x86)},
        $env:ProgramFiles
    ) | Where-Object { $_ }
    foreach ($base in $bases) {
        foreach ($ed in $editions) {
            $candidate = Join-Path $base "Microsoft Visual Studio\2022\$ed\VC\Auxiliary\Build\vcvarsamd64_x86.bat"
            if (Test-Path $candidate) { return $candidate }
        }
    }
    return $null
}

function Find-CMake {
    $cmd = Get-Command cmake -ErrorAction SilentlyContinue
    if ($cmd) { return $cmd.Source }
    if ($env:LOCALAPPDATA) {
        $winget = Join-Path $env:LOCALAPPDATA 'Microsoft\WinGet\Packages'
        if (Test-Path $winget) {
            $found = Get-ChildItem -Path $winget -Directory -Filter 'Kitware.CMake*' -ErrorAction SilentlyContinue |
                ForEach-Object { Get-ChildItem -Path $_.FullName -Recurse -Filter 'cmake.exe' -ErrorAction SilentlyContinue } |
                Select-Object -First 1
            if ($found) { return $found.FullName }
        }
    }
    $pf = Join-Path $env:ProgramFiles 'CMake\bin\cmake.exe'
    if (Test-Path $pf) { return $pf }
    return $null
}

function Find-Ninja {
    $cmd = Get-Command ninja -ErrorAction SilentlyContinue
    if ($cmd) { return $cmd.Source }
    $editions = @('BuildTools', 'Community', 'Professional', 'Enterprise')
    $bases = @(
        ${env:ProgramFiles(x86)},
        $env:ProgramFiles
    ) | Where-Object { $_ }
    foreach ($base in $bases) {
        foreach ($ed in $editions) {
            $candidate = Join-Path $base "Microsoft Visual Studio\2022\$ed\Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja\ninja.exe"
            if (Test-Path $candidate) { return $candidate }
        }
    }
    return $null
}

$vcvars = Find-VcVarsX86
$cmake = Find-CMake
$ninja = Find-Ninja

if (-not $vcvars) { throw "Visual Studio 2022 vcvarsamd64_x86.bat not found." }
if (-not $cmake)  { throw "cmake.exe not found." }
if (-not $ninja)  { throw "ninja.exe not found." }

Write-Host "Using vcvars: $vcvars"
Write-Host "Using cmake : $cmake"
Write-Host "Using ninja : $ninja"

$configureCmd = "call `"$vcvars`" && `"$cmake`" -S `"$root`" -B `"$buildPath`" -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_POLICY_DEFAULT_CMP0141=NEW -DCMAKE_MSVC_DEBUG_INFORMATION_FORMAT=Embedded -DCMAKE_MAKE_PROGRAM=`"$ninja`" && `"$cmake`" --build `"$buildPath`""
cmd.exe /c $configureCmd
if ($LASTEXITCODE -ne 0) {
    exit $LASTEXITCODE
}

Write-Host "Build completed successfully -> $buildPath\bin" -ForegroundColor Green
