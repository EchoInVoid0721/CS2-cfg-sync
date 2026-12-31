#Requires -Version 5.1
<#
.SYNOPSIS
    构建 CS2CfgSync.exe，可选运行 tests 目录下的回归测试。

.EXAMPLE
    .\build.ps1                 自动挑选编译器，输出 dist\CS2CfgSync.exe
    .\build.ps1 -Test           构建并运行全部测试
    .\build.ps1 -Compiler mingw 强制使用 MinGW g++
    .\build.ps1 -Clean          先清空 dist\
#>
[CmdletBinding()]
param(
    [ValidateSet('auto', 'msvc', 'mingw')]
    [string]$Compiler = 'auto',
    [switch]$Test,
    [switch]$Clean
)

$ErrorActionPreference = 'Stop'

$root     = Split-Path -Parent $MyInvocation.MyCommand.Path
$src      = Join-Path $root 'main.cpp'
$testsDir = Join-Path $root 'tests'
$dist     = Join-Path $root 'dist'
$exe      = Join-Path $dist 'CS2CfgSync.exe'

if (-not (Test-Path -LiteralPath $src)) { throw "找不到 main.cpp: $src" }

function Invoke-Native {
    param([string]$FilePath, [string[]]$Arguments, [string]$What)

    $old = $ErrorActionPreference
    $ErrorActionPreference = 'Continue'   # 避免原生命令写 stderr 时被当成异常
    try {
        & $FilePath @Arguments
        $code = $LASTEXITCODE
    } finally {
        $ErrorActionPreference = $old
    }
    if ($code -ne 0) { throw "$What 失败 (exit $code)" }
}

function Invoke-Cmd {
    param([string]$Command, [string]$What)

    $old = $ErrorActionPreference
    $ErrorActionPreference = 'Continue'
    try {
        & $env:ComSpec /c $Command
        $code = $LASTEXITCODE
    } finally {
        $ErrorActionPreference = $old
    }
    if ($code -ne 0) { throw "$What 失败 (exit $code)" }
}

function Get-MsvcVcvars {
    $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
    if (-not (Test-Path -LiteralPath $vswhere)) { return $null }
    $old = $ErrorActionPreference
    $ErrorActionPreference = 'Continue'
    try {
        $paths = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
    } finally {
        $ErrorActionPreference = $old
    }
    foreach ($p in @($paths)) {
        if (-not $p) { continue }
        $bat = Join-Path $p 'VC\Auxiliary\Build\vcvars64.bat'
        if (Test-Path -LiteralPath $bat) { return $bat }
    }
    return $null
}

function Get-MinGWGxx {
    $found = Get-Command 'g++.exe' -ErrorAction SilentlyContinue
    if ($found) { return $found.Source }
    foreach ($p in 'C:\mingw64\bin\g++.exe', 'C:\msys64\mingw64\bin\g++.exe', 'C:\TDM-GCC-64\bin\g++.exe') {
        if (Test-Path -LiteralPath $p) { return $p }
    }
    return $null
}

if ($Clean -and (Test-Path -LiteralPath $dist)) {
    Remove-Item -Recurse -Force -LiteralPath $dist
    Write-Host '[clean] 已清空 dist\'
}

$vcvars = Get-MsvcVcvars
$gxx    = Get-MinGWGxx

if ($Compiler -eq 'auto') {
    if ($vcvars) { $Compiler = 'msvc' }
    elseif ($gxx) { $Compiler = 'mingw' }
    else { throw '未找到 MSVC (cl) 或 MinGW (g++)，请先安装其中之一。' }
}
if ($Compiler -eq 'msvc' -and -not $vcvars) { throw '未找到 MSVC 工具链 (vcvars64.bat)。' }
if ($Compiler -eq 'mingw' -and -not $gxx)  { throw '未找到 MinGW g++。' }

New-Item -ItemType Directory -Force -Path $dist | Out-Null

if ($Compiler -eq 'msvc') {
    Write-Host '[build] 编译器: MSVC (x64, /MT 静态运行时)'
    $cl = 'cl /nologo /std:c++17 /utf-8 /MT /EHsc /O2 /W4 /Fe:"' + $exe + '" "' + $src + '"'
    Invoke-Cmd ('call "' + $vcvars + '" >nul && cd /d "' + $dist + '" && ' + $cl) 'MSVC 构建'
} else {
    Write-Host "[build] 编译器: MinGW ($gxx)"
    Invoke-Native $gxx @('-std=c++17', '-O2', '-Wall', '-Wextra', '-static', '-o', $exe, $src, '-lwinhttp', '-ladvapi32') 'MinGW 构建'
}

if ($Test) {
    Write-Host '[test] 编译并运行 tests\ ...'
    $tmp = Join-Path ([System.IO.Path]::GetTempPath()) ('cs2cfgsync_test_' + [Guid]::NewGuid().ToString('N').Substring(0, 8))
    New-Item -ItemType Directory -Force -Path $tmp | Out-Null
    try {
        $cases = @(
            @{ Name = 'parse_id_test';    Src = (Join-Path $testsDir 'parse_id_test.cpp') },
            @{ Name = 'cloud_check_test'; Src = (Join-Path $testsDir 'cloud_check_test.cpp') }
        )

        if ($Compiler -eq 'msvc') {
            $obj = Join-Path $tmp 'main.obj'
            Invoke-Cmd ('call "' + $vcvars + '" >nul && cd /d "' + $tmp + '" && cl /nologo /std:c++17 /utf-8 /EHsc /Dmain=app_main /c "' + $src + '" /Fo:"' + $obj + '"') '编译 main.obj'
            foreach ($c in $cases) {
                $texe = Join-Path $tmp ($c.Name + '.exe')
                Invoke-Cmd ('call "' + $vcvars + '" >nul && cd /d "' + $tmp + '" && cl /nologo /std:c++17 /utf-8 /EHsc /Fe:"' + $texe + '" "' + $c.Src + '" "' + $obj + '" winhttp.lib advapi32.lib') ("编译 " + $c.Name)
                Invoke-Native $texe @() ("运行 " + $c.Name)
            }
        } else {
            $obj = Join-Path $tmp 'main.o'
            Invoke-Native $gxx @('-std=c++17', '-Dmain=app_main', '-c', '-o', $obj, $src) '编译 main.o'
            foreach ($c in $cases) {
                $texe = Join-Path $tmp ($c.Name + '.exe')
                Invoke-Native $gxx @('-std=c++17', '-O1', '-o', $texe, $c.Src, $obj, '-lwinhttp', '-ladvapi32') ("编译 " + $c.Name)
                Invoke-Native $texe @() ("运行 " + $c.Name)
            }
        }
    } finally {
        Remove-Item -Recurse -Force -LiteralPath $tmp -ErrorAction SilentlyContinue
    }
    Write-Host '[test] 全部通过'
}

$info = Get-Item -LiteralPath $exe
Write-Host ''
Write-Host ("[完成] {0} ({1:N0} 字节)" -f $info.FullName, $info.Length)
