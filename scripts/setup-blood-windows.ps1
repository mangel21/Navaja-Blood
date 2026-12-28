#Requires -Version 5.1

<#
.SYNOPSIS
    Comprueba requisitos previos e instala Blood v0.0.25 en Windows (x86_64).

.DESCRIPTION
    Verifica las herramientas necesarias para compilar programas Blood en Windows:
      - LLVM Clang 16+ (`clang.exe`) y enlazador `lld-link.exe`
      - Visual Studio Build Tools (carga C++ Desktop + Windows 10/11 SDK)
      - Compilador `blood.exe` y configuracion de finales de linea LF en Git

    Opcionalmente instala LLVM mediante `winget` (-InstallLlvm) e instala Blood v0.0.25
    descargando el instalador oficial de Anomaly (`tools/install/install.ps1`), que
    verifica el archivo con SHA-256 antes de extraerlo.

.EXAMPLE
    pwsh -File scripts/setup-blood-windows.ps1 -CheckOnly

.EXAMPLE
    pwsh -File scripts/setup-blood-windows.ps1 -Version 0.0.25 -InstallLlvm
#>
[CmdletBinding()]
param(
    [string]$Version = "0.0.25",
    [switch]$InstallLlvm,
    [switch]$CheckOnly,
    [switch]$NoPathUpdate,
    [string]$InstallRoot = ""
)

Set-StrictMode -Version Latest
$ErrorActionPreference = "Stop"

function Find-ToolPath {
    param(
        [Parameter(Mandatory = $true)][string]$Name,
        [string[]]$FallbackPaths = @()
    )
    $cmd = Get-Command $Name -ErrorAction SilentlyContinue
    if ($cmd) { return $cmd.Source }
    foreach ($candidate in $FallbackPaths) {
        if ($candidate -and (Test-Path -LiteralPath $candidate)) {
            return $candidate
        }
    }
    return $null
}

function Get-ClangMajorVersion {
    param([string]$ClangPath)
    if (-not $ClangPath) { return 0 }
    try {
        $first = (& $ClangPath --version 2>$null | Select-Object -First 1)
        if ($first -match 'clang version (\d+)\.') {
            return [int]$Matches[1]
        }
    } catch {
        return 0
    }
    return 0
}

function Find-VsBuildTools {
    $vswhere = Join-Path ${env:ProgramFiles(x86)} "Microsoft Visual Studio\Installer\vswhere.exe"
    if (-not (Test-Path -LiteralPath $vswhere)) {
        return $null
    }
    try {
        $path = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath 2>$null
        if ($path) { return ($path | Select-Object -First 1).Trim() }
    } catch {
        return $null
    }
    return $null
}

function Write-CheckLine {
    param(
        [string]$Label,
        [bool]$Ok,
        [string]$Detail
    )
    $tag = if ($Ok) { "[OK]   " } else { "[FALTA]" }
    $color = if ($Ok) { "Green" } else { "Yellow" }
    Write-Host ("{0} {1,-24} {2}" -f $tag, $Label, $Detail) -ForegroundColor $color
}

$llvmBin = Join-Path $env:ProgramFiles "LLVM\bin"
$userLlvmBin = Join-Path $env:LOCALAPPDATA "Programs\LLVM\bin"
$clangPath = if ($env:BLOOD_CC -and (Test-Path -LiteralPath $env:BLOOD_CC)) {
    $env:BLOOD_CC
} else {
    Find-ToolPath -Name "clang.exe" -FallbackPaths @(
        (Join-Path $userLlvmBin "clang.exe"),
        (Join-Path $llvmBin "clang.exe"),
        (Join-Path $env:USERPROFILE "scoop\apps\llvm\current\bin\clang.exe")
    )
}
$clangMajor = Get-ClangMajorVersion -ClangPath $clangPath

$lldPath = Find-ToolPath -Name "lld-link.exe" -FallbackPaths @(
    (Join-Path $userLlvmBin "lld-link.exe"),
    (Join-Path $llvmBin "lld-link.exe"),
    (Join-Path $env:USERPROFILE "scoop\apps\llvm\current\bin\lld-link.exe")
)

$vsPath = Find-VsBuildTools
$bloodPath = Find-ToolPath -Name "blood.exe" -FallbackPaths @(
    (Join-Path $env:LOCALAPPDATA "Programs\Blood\bin\blood.exe")
)
$bloodVersion = ""
if ($bloodPath) {
    try {
        $bloodVersion = ((& $bloodPath --version 2>$null) | Select-Object -First 1).Trim()
    } catch {
        $bloodVersion = "(error al consultar version)"
    }
}

Write-Host ""
Write-Host "=== Comprobacion de entorno Blood para Windows (objetivo v$Version) ===" -ForegroundColor Cyan
Write-CheckLine "Clang 16+" ($clangMajor -ge 16) $(if ($clangPath) { "v$clangMajor en $clangPath" } else { "no encontrado (instala LLVM.LLVM o define BLOOD_CC)" })
Write-CheckLine "lld-link.exe" ([bool]$lldPath) $(if ($lldPath) { $lldPath } else { "no encontrado (incluido en LLVM.LLVM)" })
Write-CheckLine "VS C++ Build Tools" ([bool]$vsPath) $(if ($vsPath) { $vsPath } else { "no encontrado (instala carga C++ Desktop + Windows SDK)" })
Write-CheckLine "blood.exe" ([bool]$bloodPath) $(if ($bloodPath) { "$bloodVersion ($bloodPath)" } else { "no instalado todavia" })

$repoRoot = Split-Path -Parent $PSScriptRoot
if (Test-Path -LiteralPath (Join-Path $repoRoot ".git")) {
    $autocrlf = (& git -C $repoRoot config --get core.autocrlf 2>$null)
    $eol = (& git -C $repoRoot config --get core.eol 2>$null)
    $lfOk = ($autocrlf -eq "false") -and ($eol -eq "lf")
    Write-CheckLine "Git finales LF" $lfOk "core.autocrlf=$autocrlf, core.eol=$eol"
}
Write-Host ""

if ($CheckOnly) {
    $allReady = ($clangMajor -ge 16) -and [bool]$lldPath -and [bool]$vsPath -and [bool]$bloodPath
    if (-not $allReady) {
        Write-Host "Faltan requisitos. Ejecuta este script sin -CheckOnly (y opcionalmente -InstallLlvm)." -ForegroundColor Yellow
        exit 1
    }
    Write-Host "Entorno listo para ejecutar 'blood test', 'blood check' y 'blood build'." -ForegroundColor Green
    exit 0
}

if ($InstallLlvm -and (($clangMajor -lt 16) -or (-not $lldPath))) {
    Write-Host "Instalando LLVM portable en $userLlvmBin (sin permisos de administrador)..." -ForegroundColor Cyan
    $llvmVer = "23.1.7"
    $llvmTar = Join-Path ([System.IO.Path]::GetTempPath()) "clang-llvm-$llvmVer-win64.tar.xz"
    $llvmUrl = "https://github.com/llvm/llvm-project/releases/download/llvmorg-$llvmVer/clang+llvm-$llvmVer-x86_64-pc-windows-msvc.tar.xz"
    $llvmDest = Split-Path -Parent $userLlvmBin
    New-Item -ItemType Directory -Force -Path $llvmDest | Out-Null
    & curl.exe -fSL --retry 2 -o $llvmTar $llvmUrl
    if ($LASTEXITCODE -ne 0) {
        throw "curl termino con codigo $LASTEXITCODE al descargar LLVM $llvmVer."
    }
    $prefix = "clang+llvm-$llvmVer-x86_64-pc-windows-msvc"
    & "$env:SystemRoot\System32\tar.exe" -xf $llvmTar -C $llvmDest --strip-components=1 "$prefix/bin/clang.exe" "$prefix/bin/lld-link.exe" "$prefix/bin/lld.exe" "$prefix/bin/LLVM-C.dll" "$prefix/lib/clang"
    if ($LASTEXITCODE -ne 0) {
        throw "tar termino con codigo $LASTEXITCODE al extraer LLVM $llvmVer."
    }
    Remove-Item -LiteralPath $llvmTar -Force -ErrorAction SilentlyContinue
    if (-not $NoPathUpdate) {
        $userPath = [Environment]::GetEnvironmentVariable("Path", "User")
        if ($userPath -notlike "*$userLlvmBin*") {
            [Environment]::SetEnvironmentVariable("Path", "$userLlvmBin;$userPath", "User")
        }
    }
    $env:Path = "$userLlvmBin;$env:Path"
}

if (-not $vsPath) {
    Write-Warning "No se detecto Visual Studio C++ Build Tools. Blood necesita el Windows SDK y las bibliotecas UCRT para enlazar con lld-link.exe."
    Write-Host "Instala Visual Studio Build Tools con:" -ForegroundColor Yellow
    Write-Host '  winget install -e --id Microsoft.VisualStudio.2022.BuildTools --override "--quiet --wait --norestart --add Microsoft.VisualStudio.Workload.VCTools --includeRecommended"' -ForegroundColor Gray
}

# Descargar e invocar el instalador oficial de Anomaly para Blood v$Version.
# install.ps1 valida el archivo blood-$Version-windows-x86_64.zip contra SHA256SUMS.txt
# antes de extraer ningun byte (fail-closed) e instala en %LOCALAPPDATA%\Programs\Blood.
$tag = "v$Version"
$installerUrl = "https://raw.githubusercontent.com/anomalyco/blood/$tag/tools/install/install.ps1"
$stageDir = Join-Path ([System.IO.Path]::GetTempPath()) ("navaja-blood-setup-" + [guid]::NewGuid().ToString("N"))
New-Item -ItemType Directory -Force -Path $stageDir | Out-Null

try {
    $installerFile = Join-Path $stageDir "install.ps1"
    Write-Host "Descargando instalador oficial de Blood $tag..." -ForegroundColor Cyan
    Write-Host "  URL: $installerUrl" -ForegroundColor Gray
    Invoke-WebRequest -Uri $installerUrl -OutFile $installerFile -UseBasicParsing

    $scriptHash = (Get-FileHash -Path $installerFile -Algorithm SHA256).Hash.ToLowerInvariant()
    Write-Host "  SHA-256 de install.ps1: $scriptHash" -ForegroundColor Gray

    $installerParams = @{ Version = $Version }
    if ($NoPathUpdate) { $installerParams.NoPathUpdate = $true }
    if (-not [string]::IsNullOrWhiteSpace($InstallRoot)) {
        $installerParams.InstallRoot = $InstallRoot
    }

    Write-Host "Ejecutando install.ps1 (verificara SHA-256 del ZIP oficial antes de extraer)..." -ForegroundColor Cyan
    & $installerFile @installerParams
    if ($LASTEXITCODE -ne 0) {
        throw "El instalador oficial de Blood termino con codigo $LASTEXITCODE."
    }

    Write-Host ""
    Write-Host "Instalacion de Blood $tag completada." -ForegroundColor Green
    Write-Host "Abre una nueva terminal y ejecuta:" -ForegroundColor Cyan
    Write-Host "  blood --version"
    Write-Host "  blood test"
    Write-Host "  blood check"
} finally {
    if (Test-Path -LiteralPath $stageDir) {
        Remove-Item -LiteralPath $stageDir -Recurse -Force -ErrorAction SilentlyContinue
    }
}
