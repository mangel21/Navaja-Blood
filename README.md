# Navaja-Blood

Exploración y base de reescritura de **Navaja** (abre, busca y convierte archivos en Windows) en el lenguaje de programación **Blood** ([`anomalyco/blood`](https://github.com/anomalyco/blood), objetivo `v0.0.25`).

Este repositorio valida qué aporta Blood al núcleo de Navaja —comprobaciones incrementales, seguridad de memoria sin GC ni *lifetimes*, pruebas deterministas mediante servicios y capas (`needs { std.sys.Fs }` / `provide { std.sys.MemFs }`), pruebas de propiedades con `std.Tape` e interfaz nativa en GPU (`pkg/ui`)— manteniendo una visión realista sobre lo que todavía falta en Windows.

Consulta [ARCHITECTURE.md](ARCHITECTURE.md) para el análisis de ingeniería completo, las capacidades verificadas de Blood `v0.0.25`, las brechas reales en Windows y la hoja de ruta por fases.

## Estado experimental en Windows

> **Aviso honesto (Blood `0.x` pre-alpha):** Blood no garantiza retrocompatibilidad antes de `1.0` y el objetivo `x86_64-pc-windows-msvc` es **experimental**.

- **Compilador, `std` y CLI:** en `v0.0.25` existe paquete oficial de Windows (`blood-0.0.25-windows-x86_64.zip`) y el compilador ya completa *bootstrap* auto-hospedado en CI de Windows.
- **Interfaz nativa GPU (`pkg/ui`):** usa Win32, DirectComposition, Direct3D 12, DirectWrite y UIA sin WebView2 ni DLLs externas, pero tras la reescritura del *store* del compilador aún no se ha vuelto a validar en CI de Windows. Por eso el prototipo visual vive aislado en [`ui_spike/`](ui_spike/main.blood).
- **Criptografía y TLS:** `std.crypto`, `pkg/tls` y `pkg/http/tls` no están auditados y no deben usarse en producción. Las descargas seguirán delegando en `yt-dlp` externo.
- **Verificación real en este equipo (Windows 11 x86-64, LLVM 23.1.7 + Blood `v0.0.25`, `--release --opt 3 --lto full`):**
  - `blood check`: **OK** (comprobación incremental medida: **61 ms**).
  - `blood lint`: **0 avisos** tanto en el núcleo como en `ui_spike`.
  - `blood test`: **15/15 pruebas en verde** en el núcleo (incl. `std.sys.MemFs`, `std.tasks.Tasks.Deterministic`, `pkg/image` PNG→JPG en paralelo y test de propiedades con `std.Tape`) + **1/1 prueba headless en verde** en `ui_spike`.
  - `blood build --release --opt 3 --lto full`: compila **`navaja-blood.exe` (1,87 MB con `pkg/image` + `PoolTasks`)** y **`ui_spike/navaja-blood-ui.exe` (1,30 MB, Direct3D 12 + DirectWrite nativo sin WebView2)**.
  - Benchmarks medidos (mediana): arranque CLI **19,4 ms**, listar 10.000 archivos **32,7 ms**, búsqueda recursiva paralela en 10.000 archivos **31,6 ms** (bajando desde 101,5 ms), convertir 24 PNG (1600×1200) → JPG q=85 en paralelo **210,8 ms** (1,44× más rápido que Rust `image`+`rayon` y 5,0× más rápido que Python Pillow).

## Requisitos previos en Windows

1. **Windows 10 u 11 de 64 bits** (`x86_64`; si la CPU no tiene AVX2, definir `$env:BLOOD_CPU = "x86-64"`).
2. **LLVM (Clang 16+ y `lld-link.exe`)** en `PATH` (o apuntando `$env:BLOOD_CC` a `clang.exe`).
3. **Visual Studio Build Tools** con la carga de trabajo **Desarrollo de escritorio con C++** y un **Windows 10/11 SDK** (para las bibliotecas UCRT y del sistema al enlazar con `lld-link.exe`).
4. **Blood `v0.0.25`** instalado con el instalador oficial (`tools/install/install.ps1`, con verificación SHA-256).
5. **Finales de línea LF** (`core.autocrlf=false`, `core.eol=lf`), exigidos por Blood en Windows y reforzados por [`.gitattributes`](.gitattributes).

### Comprobación e instalación asistida

El repositorio incluye un script de PowerShell que comprueba los requisitos y, si lo deseas, instala LLVM (`winget`) y Blood `v0.0.25` desde el instalador oficial de Anomaly:

```powershell
# Solo comprobar qué falta en el equipo (no modifica nada)
pwsh -File scripts/setup-blood-windows.ps1 -CheckOnly

# Instalar Blood v0.0.25 (requiere LLVM y VS Build Tools ya presentes)
pwsh -File scripts/setup-blood-windows.ps1 -Version 0.0.25

# Instalar también LLVM con winget si falta clang / lld-link
pwsh -File scripts/setup-blood-windows.ps1 -Version 0.0.25 -InstallLlvm
```

Abre una terminal nueva después de instalar para que `blood.exe` esté disponible en el `PATH` del usuario (`%LOCALAPPDATA%\Programs\Blood\bin`).

## Inicio rápido

Desde la raíz del repositorio (`Navaja-Blood`):

```powershell
# Ejecutar pruebas unitarias, deterministas (MemFs) y de propiedades (std.Tape)
blood test

# Comprobar tipos, ownership y contratos en todo el paquete
blood check

# Revisar reglas de estilo y limpieza
blood lint

# Compilar el ejecutable nativo
blood build navaja.main -o navaja.exe
```

### Ejemplos de CLI

```powershell
# Listar familias de archivo y extensiones soportadas
blood run -- formatos
blood run -- formatos image

# Resolver rangos de páginas PDF (idéntico a navaja/engines/pdf.py)
blood run -- paginas "1-3, 5, 8-" 10

# Listar carpeta y clasificar familias
blood run -- ls .
blood run -- ls . --ocultos

# Buscar en subcarpetas con comodines (* y ?), omitiendo node_modules/.git/__pycache__
blood run -- buscar . "*.blood"
```

### Prototipo de interfaz nativa GPU (`ui_spike`)

El prototipo independiente usa `pkg/ui` con la paleta estrictamente monocroma de Navaja (`#0b0b0c`, `#0e0e0f`, `#111112`, `#ededeb`, acento papel `#f2f2ef`) y el diseño de tres columnas (*rail* lateral plegable, lista de archivos con etiqueta de formato e inspector con acción primaria):

```powershell
cd ui_spike
blood pkg lock
blood test      # Pruebas headless con ui.FakeShell + ui.OutlineText (sin abrir ventana)
blood run       # Ventana nativa Direct3D 12 + DirectWrite
```

## Estructura del repositorio

| Ruta | Descripción |
|---|---|
| [`package.blood`](package.blood) | Manifiesto del paquete principal (`navaja`, sin FFI, `caps: [.Env, .Fs, .Stdio]`) |
| [`src/registry.blood`](src/registry.blood) | Familias de archivo (`Kind`), `ext_of`, `kind_of`, `viewer_kind`, `parse_pages` y pruebas (`std.Tape`) |
| [`src/jobs.blood`](src/jobs.blood) | `human_size`, `size_change` y reserva atómica `unique_path` sobre `std.sys.Fs` con pruebas `std.sys.MemFs` |
| [`src/explorer.blood`](src/explorer.blood) | Comodines `*`/`?`, filtrado `SKIP_DIRS`, listado y búsqueda iterativa sobre `std.sys.Fs` con pruebas `std.sys.MemFs` |
| [`src/main.blood`](src/main.blood) | Entrada CLI (`formatos`, `paginas`, `ls`, `buscar`) sobre `std.sys.Host` |
| [`ui_spike/`](ui_spike/main.blood) | Prototipo nativo independiente con `pkg/ui` fiel al `DESIGN.md` de Navaja |
| [`scripts/setup-blood-windows.ps1`](scripts/setup-blood-windows.ps1) | Verificación de requisitos e instalación de LLVM + Blood `v0.0.25` en Windows |
| [`ARCHITECTURE.md`](ARCHITECTURE.md) | Análisis técnico de viabilidad, brechas y plan de migración por fases |
