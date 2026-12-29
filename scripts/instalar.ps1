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
    [ValidateSet("es", "en")][string]$Idioma = "es",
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

$Destino = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Destino)
$guiDst = Join-Path $Destino "navaja-blood-ui.exe"
$cliDst = Join-Path $Destino "navaja-blood.exe"
$MenuKeys = @("Software\Classes\*\shell\NavajaBloodOpen", "Software\Classes\Directory\shell\NavajaBloodOpen")

function Get-Message([string]$Es, [string]$En) {
    if ($Idioma -eq "en") { return $En }
    return $Es
}

function Update-UserPath([bool]$Remove) {
    $key = [Microsoft.Win32.Registry]::CurrentUser.CreateSubKey("Environment")
    try {
        $raw = $key.GetValue("Path", "", [Microsoft.Win32.RegistryValueOptions]::DoNotExpandEnvironmentNames)
        $kind = [Microsoft.Win32.RegistryValueKind]::ExpandString
        if ($key.GetValueNames() -contains "Path") { $kind = $key.GetValueKind("Path") }
        $parts = @($raw -split ';' | Where-Object { $_ -and $_.Trim().Trim('"').TrimEnd('\') -ine $Destino.TrimEnd('\') })
        if ($Remove) {
            if ($parts.Count -eq @($raw -split ';' | Where-Object { $_ }).Count) { return }
        } else {
            if ($parts.Count -lt @($raw -split ';' | Where-Object { $_ }).Count) { return }
            $parts += $Destino
        }
        $key.SetValue("Path", ($parts -join ';'), $kind)
    } finally { $key.Dispose() }
    if (-not ("NavajaBlood.EnvironmentChange" -as [type])) {
        Add-Type -Namespace NavajaBlood -Name EnvironmentChange -MemberDefinition '
            [System.Runtime.InteropServices.DllImport("user32.dll", CharSet=System.Runtime.InteropServices.CharSet.Unicode)]
            public static extern IntPtr SendMessageTimeout(IntPtr h, uint msg, UIntPtr w, string text, uint flags, uint ms, out UIntPtr result);'
    }
    $result = [UIntPtr]::Zero
    [void][NavajaBlood.EnvironmentChange]::SendMessageTimeout([IntPtr]0xffff, 0x1a, [UIntPtr]::Zero, "Environment", 2, 2000, [ref]$result)
}

# Las dos variantes pueden compartir un destino. Solo gestionamos la copia de
# vcruntime que pusimos alli y que nadie ha cambiado desde entonces.
$RuntimePath = Join-Path $Destino "vcruntime140.dll"
$RuntimeReceipt = Join-Path $Destino ".navaja-vcruntime140.sha256"

function Test-NavajaRuntime {
    if (-not (Test-Path -LiteralPath $RuntimeReceipt -PathType Leaf)) { return $false }
    if (-not (Test-Path -LiteralPath $RuntimePath -PathType Leaf)) { return $false }
    $hash = (Get-FileHash -LiteralPath $RuntimePath -Algorithm SHA256).Hash
    return $hash -eq [IO.File]::ReadAllText($RuntimeReceipt).Trim()
}

function Install-NavajaRuntime([string]$Source) {
    if (-not $Source -or -not (Test-Path -LiteralPath $Source -PathType Leaf)) { return }
    if ($Source -ieq $RuntimePath) { return }
    if (Test-Path -LiteralPath $RuntimePath) {
        if (-not (Test-NavajaRuntime)) { return }
        if ((Get-Item -LiteralPath $RuntimePath).VersionInfo.FileVersionRaw -ge (Get-Item -LiteralPath $Source).VersionInfo.FileVersionRaw) { return }
    }
    Copy-Item -LiteralPath $Source -Destination $RuntimePath -Force
    [IO.File]::WriteAllText($RuntimeReceipt, (Get-FileHash -LiteralPath $RuntimePath -Algorithm SHA256).Hash)
}

function Remove-NavajaRuntime {
    foreach ($name in "navaja.exe", "navaja-desktop.exe", "navaja-blood.exe", "navaja-blood-ui.exe") {
        if (Test-Path -LiteralPath (Join-Path $Destino $name)) { return }
    }
    if (Test-NavajaRuntime) {
        Remove-Item -LiteralPath $RuntimePath -Force
        Remove-Item -LiteralPath $RuntimeReceipt -Force
    }
}

function Assert-NavajaIdle {
    foreach ($proc in Get-Process -Name "navaja-blood", "navaja-blood-ui" -ErrorAction SilentlyContinue) {
        if ($proc.Path -and ($proc.Path -ieq $cliDst -or $proc.Path -ieq $guiDst)) {
            throw (Get-Message "Navaja-Blood sigue en uso. Espera a que termine el trabajo, sal desde la bandeja y vuelve a intentarlo." "Navaja-Blood is running. Wait for work to finish, quit the app from the tray and try again.")
        }
    }
}

function Remove-OwnShortcut([string]$Link) {
    if (Test-Path -LiteralPath $Link -PathType Leaf) {
        $shell = New-Object -ComObject WScript.Shell
        if ($shell.CreateShortcut($Link).TargetPath -ieq $guiDst) {
            Remove-Item -LiteralPath $Link -Force
        }
    }
}

function New-Shortcut([string]$LnkPath, [string]$Target, [string]$Argumentos, [string]$WorkDir, [string]$Desc) {
    $shell = New-Object -ComObject WScript.Shell
    $sc = $shell.CreateShortcut($LnkPath)
    $sc.TargetPath = $Target
    if ($Argumentos) { $sc.Arguments = $Argumentos }
    if ($WorkDir) { $sc.WorkingDirectory = $WorkDir }
    $sc.Description = $Desc
    $sc.IconLocation = "$Target,0"
    $sc.Save()
}

if ($Desinstalar) {
    Assert-NavajaIdle
    if (-not $SoloCarpeta) {
        Update-UserPath $true
        Remove-OwnShortcut (Join-Path $StartMenuDir "Navaja (Blood).lnk")
        Remove-OwnShortcut (Join-Path $DesktopDir "Navaja (Blood).lnk")
        Remove-OwnShortcut (Join-Path $StartupDir "Navaja (Blood) - Inicio rapido.lnk")
        foreach ($name in $MenuKeys) {
            $key = [Microsoft.Win32.Registry]::CurrentUser.OpenSubKey("$name\command")
            if ($null -eq $key) { continue }
            try { $own = $key.GetValue("") -eq ('"{0}" --abrir "%1"' -f $guiDst) } finally { $key.Dispose() }
            if ($own) { [Microsoft.Win32.Registry]::CurrentUser.DeleteSubKeyTree($name, $false) }
        }
    }
    foreach ($file in @($cliDst, $guiDst)) {
        if (Test-Path -LiteralPath $file -PathType Leaf) { Remove-Item -LiteralPath $file -Force }
    }
    Remove-NavajaRuntime
    if ((Test-Path -LiteralPath $Destino -PathType Container) -and
        -not (Get-ChildItem -LiteralPath $Destino -Force | Select-Object -First 1)) {
        [IO.Directory]::Delete($Destino, $false)
    }
    Write-Host (Get-Message "Navaja-Blood desinstalada." "Navaja-Blood uninstalled.") -ForegroundColor Green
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
$cliSrc = $candidatesCli | Where-Object { Test-Path -LiteralPath $_ -PathType Leaf } | Select-Object -First 1
$guiSrc = $candidatesGui | Where-Object { Test-Path -LiteralPath $_ -PathType Leaf } | Select-Object -First 1

if (-not $cliSrc -or -not $guiSrc) {
    $env:PATH = "$env:LOCALAPPDATA\Programs\Blood\bin;$env:LOCALAPPDATA\Programs\LLVM\bin;$env:PATH"
    if (Get-Command blood -ErrorAction SilentlyContinue) {
        Write-Host (Get-Message "Compilando Navaja-Blood en modo release..." "Building Navaja-Blood in release mode...") -ForegroundColor Cyan
        Push-Location $RepoRoot
        try {
            blood pkg fetch
            if ($LASTEXITCODE -ne 0) { throw (Get-Message "blood pkg fetch fallo" "blood pkg fetch failed") }
            blood build navaja.main --release --opt 3 --lto thin -o navaja-blood.exe
            if ($LASTEXITCODE -ne 0) { throw (Get-Message "blood build navaja.main fallo" "blood build navaja.main failed") }
            blood build navaja.ui_spike.main --release --opt 3 --lto thin -o ui_spike/navaja-blood-ui.exe
            if ($LASTEXITCODE -ne 0) { throw (Get-Message "blood build navaja.ui_spike.main fallo" "blood build navaja.ui_spike.main failed") }
        } finally {
            Pop-Location
        }
        $cliSrc = Join-Path $RepoRoot "navaja-blood.exe"
        $guiSrc = Join-Path $RepoRoot "ui_spike\navaja-blood-ui.exe"
    } else {
        throw (Get-Message "No se encontraron navaja-blood.exe / navaja-blood-ui.exe ni blood en PATH. Descarga la release portable o ejecuta scripts\setup-blood-windows.ps1." "Missing binaries and Blood compiler. Download the portable release or run scripts\setup-blood-windows.ps1.")
    }
}

[void][IO.Directory]::CreateDirectory($Destino)
if ($cliSrc -ine $cliDst -or $guiSrc -ine $guiDst) { Assert-NavajaIdle }
if ($cliSrc -ine $cliDst) { Copy-Item -LiteralPath $cliSrc -Destination $cliDst -Force }
if ($guiSrc -ine $guiDst) { Copy-Item -LiteralPath $guiSrc -Destination $guiDst -Force }
$vcrtSrc = @(
    (Join-Path $PSScriptRoot "vcruntime140.dll"),
    (Join-Path (Split-Path -Parent $cliSrc) "vcruntime140.dll"),
    (Join-Path $RepoRoot "dist\vcruntime140.dll")
) | Where-Object { Test-Path -LiteralPath $_ -PathType Leaf } | Select-Object -First 1
Install-NavajaRuntime $vcrtSrc

if (-not $SoloCarpeta) {
    Update-UserPath $false
    New-Shortcut (Join-Path $StartMenuDir "Navaja (Blood).lnk") $guiDst "" $Destino "Navaja (Blood)"
    if ($Escritorio) {
        New-Shortcut (Join-Path $DesktopDir "Navaja (Blood).lnk") $guiDst "" $Destino "Navaja (Blood)"
    }
    if ($InicioRapido) {
        New-Shortcut (Join-Path $StartupDir "Navaja (Blood) - Inicio rapido.lnk") $guiDst "--precargar" $Destino (Get-Message "Precarga en bandeja de Navaja (Blood)" "Preload Navaja (Blood) in the system tray")
    }
    if ($MenuContextual) {
        foreach ($name in $MenuKeys) {
            $key = [Microsoft.Win32.Registry]::CurrentUser.CreateSubKey($name)
            try {
                $key.SetValue("", (Get-Message "Abrir con Navaja (Blood)" "Open with Navaja (Blood)"))
                $key.SetValue("Icon", ('"{0}",0' -f $guiDst))
                $command = $key.CreateSubKey("command")
                try { $command.SetValue("", ('"{0}" --abrir "%1"' -f $guiDst)) } finally { $command.Dispose() }
            } finally { $key.Dispose() }
        }
    }
}

Write-Host (Get-Message "Navaja-Blood instalada en $Destino" "Navaja-Blood installed in $Destino") -ForegroundColor Green
if (-not $SoloCarpeta) {
    Write-Host (Get-Message "Abre una terminal nueva y ejecuta navaja-blood formatos." "Open a new terminal and run navaja-blood formats.")
}
Write-Host "GUI: $guiDst"
