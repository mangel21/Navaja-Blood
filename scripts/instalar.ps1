<#
.SYNOPSIS
    Instalador portable sin permisos de administrador para Navaja-Blood (CLI + App GPU D3D12 sin WebView2).
.EXAMPLE
    pwsh -File scripts\instalar.ps1
    pwsh -File scripts\instalar.ps1 -Escritorio -MenuContextual -InicioRapido
    pwsh -File scripts\instalar.ps1 -Desinstalar
#>
param(
    [string]$Destino = "$env:LOCALAPPDATA\Programs\Navaja-Blood",
    [switch]$Escritorio,
    [switch]$MenuContextual,
    [switch]$InicioRapido,
    [switch]$SoloCarpeta,
    [switch]$Desinstalar
)

$ErrorActionPreference = "Stop"
$RepoRoot = Split-Path -Parent $PSScriptRoot
$StartMenuDir = Join-Path $env:APPDATA "Microsoft\Windows\Start Menu\Programs"
$StartupDir = Join-Path $env:APPDATA "Microsoft\Windows\Start Menu\Programs\Startup"
$DesktopDir = [Environment]::GetFolderPath("Desktop")

function Remove-FromUserPath([string]$Dir) {
    $cur = [Environment]::GetEnvironmentVariable("Path", "User")
    if (-not $cur) { return }
    $parts = $cur -split ';' | Where-Object { $_ -and ($_.TrimEnd('\') -ine $Dir.TrimEnd('\')) }
    [Environment]::SetEnvironmentVariable("Path", ($parts -join ';'), "User")
}

function Add-ToUserPath([string]$Dir) {
    $cur = [Environment]::GetEnvironmentVariable("Path", "User")
    $parts = @()
    if ($cur) { $parts = $cur -split ';' | Where-Object { $_ } }
    if (-not ($parts | Where-Object { $_.TrimEnd('\') -ieq $Dir.TrimEnd('\') })) {
        $parts += $Dir
        [Environment]::SetEnvironmentVariable("Path", ($parts -join ';'), "User")
    }
}

function New-Shortcut([string]$LnkPath, [string]$Target, [string]$Args, [string]$WorkDir, [string]$Desc) {
    $shell = New-Object -ComObject WScript.Shell
    $sc = $shell.CreateShortcut($LnkPath)
    $sc.TargetPath = $Target
    if ($Args) { $sc.Arguments = $Args }
    if ($WorkDir) { $sc.WorkingDirectory = $WorkDir }
    $sc.Description = $Desc
    $sc.IconLocation = "$Target,0"
    $sc.Save()
}

if ($Desinstalar) {
    if (-not $SoloCarpeta) {
        Remove-FromUserPath $Destino
        Remove-Item (Join-Path $StartMenuDir "Navaja (Blood).lnk") -Force -ErrorAction SilentlyContinue
        Remove-Item (Join-Path $DesktopDir "Navaja (Blood).lnk") -Force -ErrorAction SilentlyContinue
        Remove-Item (Join-Path $StartupDir "Navaja (Blood) - Inicio rapido.lnk") -Force -ErrorAction SilentlyContinue
        Remove-Item "HKCU:\Software\Classes\*\shell\NavajaBloodOpen" -Recurse -Force -ErrorAction SilentlyContinue
        Remove-Item "HKCU:\Software\Classes\Directory\shell\NavajaBloodOpen" -Recurse -Force -ErrorAction SilentlyContinue
    }
    if (Test-Path $Destino) {
        Remove-Item $Destino -Recurse -Force -ErrorAction SilentlyContinue
    }
    Write-Host "Navaja-Blood desinstalada limpiamente." -ForegroundColor Green
    exit 0
}

$candidatesCli = @(
    (Join-Path $PSScriptRoot "navaja-blood.exe"),
    (Join-Path $RepoRoot "navaja-blood.exe")
)
$candidatesGui = @(
    (Join-Path $PSScriptRoot "navaja-blood-ui.exe"),
    (Join-Path $RepoRoot "ui_spike\navaja-blood-ui.exe")
)
$cliSrc = $candidatesCli | Where-Object { Test-Path $_ } | Select-Object -First 1
$guiSrc = $candidatesGui | Where-Object { Test-Path $_ } | Select-Object -First 1

if (-not $cliSrc -or -not $guiSrc) {
    $env:PATH = "$env:LOCALAPPDATA\Programs\Blood\bin;$env:LOCALAPPDATA\Programs\LLVM\bin;$env:PATH"
    if (Get-Command blood -ErrorAction SilentlyContinue) {
        Write-Host "Compilando Navaja-Blood en modo release..." -ForegroundColor Cyan
        Push-Location $RepoRoot
        try {
            blood pkg fetch
            if ($LASTEXITCODE -ne 0) { throw "blood pkg fetch fallo" }
            blood build navaja.main --release --opt 3 --lto thin -o navaja-blood.exe
            if ($LASTEXITCODE -ne 0) { throw "blood build navaja.main fallo" }
            blood build navaja.ui_spike.main --release --opt 3 --lto thin -o ui_spike/navaja-blood-ui.exe
            if ($LASTEXITCODE -ne 0) { throw "blood build navaja.ui_spike.main fallo" }
        } finally {
            Pop-Location
        }
        $cliSrc = Join-Path $RepoRoot "navaja-blood.exe"
        $guiSrc = Join-Path $RepoRoot "ui_spike\navaja-blood-ui.exe"
    } else {
        throw "No se encontraron navaja-blood.exe / navaja-blood-ui.exe ni blood en PATH. Descarga la release portable o ejecuta scripts\setup-blood-windows.ps1."
    }
}

New-Item -ItemType Directory -Path $Destino -Force | Out-Null
Copy-Item $cliSrc (Join-Path $Destino "navaja-blood.exe") -Force
Copy-Item $guiSrc (Join-Path $Destino "navaja-blood-ui.exe") -Force

$guiDst = Join-Path $Destino "navaja-blood-ui.exe"
if (-not $SoloCarpeta) {
    Add-ToUserPath $Destino
    New-Shortcut (Join-Path $StartMenuDir "Navaja (Blood).lnk") $guiDst "" $Destino "Navaja (Blood) - App nativa GPU D3D12 sin WebView2"

    if ($Escritorio) {
        New-Shortcut (Join-Path $DesktopDir "Navaja (Blood).lnk") $guiDst "" $Destino "Navaja (Blood)"
    }
    if ($InicioRapido) {
        New-Shortcut (Join-Path $StartupDir "Navaja (Blood) - Inicio rapido.lnk") $guiDst "--precargar" $Destino "Precarga en bandeja de Navaja (Blood)"
    }
    if ($MenuContextual) {
        foreach ($rootKey in @("HKCU:\Software\Classes\*\shell\NavajaBloodOpen", "HKCU:\Software\Classes\Directory\shell\NavajaBloodOpen")) {
            New-Item -Path "$rootKey\command" -Force | Out-Null
            Set-ItemProperty -Path $rootKey -Name "(default)" -Value "Abrir con Navaja (Blood)"
            Set-ItemProperty -Path $rootKey -Name "Icon" -Value "`"$guiDst`",0"
            Set-ItemProperty -Path "$rootKey\command" -Name "(default)" -Value "`"$guiDst`" --abrir `"%1`""
        }
    }
}

Write-Host "Navaja-Blood instalada en: $Destino" -ForegroundColor Green
Write-Host "  CLI: navaja-blood formatos (abre una terminal nueva para refrescar PATH)"
Write-Host "  GUI: $guiDst"
