# Navaja-Blood

Exploración y reescritura nativa de **Navaja** (explora, busca, convierte imágenes y manipula PDFs en Windows) en el lenguaje de programación **Blood** ([`anomalyco/blood`](https://github.com/anomalyco/blood), objetivo `v0.0.25`).

Este repositorio combina un núcleo puro sin FFI (`navaja`, con capacidades explícitas mínimas y pruebas deterministas sobre `std.sys.MemFs`, `std.tasks.Tasks.Deterministic` y `std.Tape`) con una aplicación de escritorio nativa GPU (`ui_spike/navaja-blood-ui.exe`) sobre **Direct3D 12 + DirectWrite** y **cero WebView2**.

Consulta [ARCHITECTURE.md](ARCHITECTURE.md) para el análisis de ingeniería completo, las capacidades verificadas de Blood `v0.0.25`, las brechas reales en Windows y la hoja de ruta por fases.

## Novedades en v0.4 (arranque D3D12 sin consola, `WM_DROPFILES`, EXIF y estabilidad visual)

- **`SUBSYSTEM:WINDOWS` nativo en Blood `v0.0.25` (`ui_spike/package.blood` + `ui_spike/win32_bridge.c`):** verificado `ld_flags: ["-Wl,/SUBSYSTEM:WINDOWS"]` → PE `Subsystem == 2` (`IMAGE_SUBSYSTEM_WINDOWS_GUI`), **cero ventana de consola adjunta** al abrir desde el lanzador o el Explorador.
- **Primer `Present` útil con teclado y arrastre desde el fotograma 1:** el bucle propio `ui.Window.open` + `ui.Scene.open` pinta el primer fotograma antes de escanear la carpeta inicial y activa `DragAcceptFiles(hwnd, TRUE)` (`WM_DROPFILES` UTF-16 → UTF-8 con deduplicación y preservación de `ñ` y tildes).
- **Estabilidad visual, visor GPU, EXIF y OneDrive:**
  - Barra superior fija de **34 pt lógicos** reservada desde el primer fotograma (sin saltos al cambiar entre visor y herramientas).
  - Mismo `HWND` en pantalla completa (`F11`), bandeja (`Shell_NotifyIconW`, `NAVAJA_TRAY=1`) y cambio de vistas, más segundo visor independiente (`CreateProcessW --abrir`) y cierre limpio en el primer pintado (`WM_CLOSE` → salida `0`).
  - **Orientación EXIF pura en Blood (cero FFI)** en `src/image_engine.blood` (`exif_orientation` JPEG APP1 / PNG `eXIf` + `apply_exif_orientation` 1..8), aplicada tanto en `convertir` como en el visor GPU D3D12 (`sh.upload_image`).
  - Guardia Win32 `GetFileAttributesW` (`CLOUD_ONLY`) en el puente de escritorio para no descargar archivos de OneDrive solo en la nube al previsualizar.
- **Investigación de `mapa` 10.000 archivos en Blood puro:** paralelización por lotes de `stat()` en carpetas planas y eliminación de ~10.000 asignaciones de `human_size` en `src/agent.blood`. Resultado verificado: en 10.000 archivos (20×500) Blood marca **204,6 ms** (min 190,7 / pico 210,0 ms) frente a **44,1 ms** de Rust (`FindFirstFileExW`); el suelo de ~190–205 ms sin FFI se debe a que `std.sys.DirEntry` en Blood `v0.0.25` solo expone `{ name, kind, hidden }` y no el tamaño ni atributos Win32 del propio directorio.

## Novedades en v0.3

- **Toolkit CLI para agentes de IA (`src/agent.blood` + [`skills/navaja/SKILL.md`](skills/navaja/SKILL.md), cero FFI):**
  - `navaja mapa <carpeta> [--top 15] [--json]`: radiografía paralela (`par_map_dynamic`) con conteo/peso por familia y archivos más pesados.
  - `navaja duplicados <carpeta> [--min-kb 1] [--limite 200] [--json]`: detector exacto en 3 fases (tamaño → prefijo 4 KB → **BLAKE3** paralelo en `std.hash.blake3`).
  - `navaja mover <rutas...> -d <destino> [--simular] [--reemplazar] [--json]`: organización protegida contra colisiones (`unique_path`) con previsualización `--simular`.
- **Motor PDF puro en Blood (`src/pdf_engine.blood`, `pkg/pdf`, `caps: []`, sin FFI):**
  - `pdf_info`: validación estructural completa (`pdf.check_doc`), recuento de páginas, versión PDF, objetos, streams y tamaño.
  - `pdf_merge`: unión de múltiples PDFs con reserva atómica `unique_path` (`unido (1).pdf`).
  - `pdf_extract`: extracción de rangos de páginas reutilizando `parse_pages` (`"1-3, 5, 8-"`, `"impares"`, `"pares"`, `"todas"`).
  - Nuevas subórdenes CLI: `navaja pdf info`, `navaja pdf unir` y `navaja pdf extraer`.
- **Explorador optimizado y operaciones seguras (`src/explorer.blood`):**
  - Búsqueda recursiva paralela con *work-stealing* dinámico (`std.tasks.par_map_dynamic`), cero clonados de `ListedEntry` (`for x in move`), bucles sobre vistas `[u8]` sin comprobación por byte, y `PoolTasks` reservado únicamente a las órdenes paralelas (`buscar`, `convertir`).
  - `format_list_dir_into` con reserva previa (`raw.len() * 28`) para escritura única.
  - `filter_entries`: filtrado instantáneo en memoria (<1 ms).
  - Operaciones seguras sobre `std.sys.Fs`: `create_dir`, `rename_entry` (valida separadores y nombres reservados de Windows) y `delete_file_safe` (solo archivos regulares, nunca borrados recursivos de carpetas).
- **Aplicación nativa Direct3D 12 + DirectWrite (`ui_spike/main.blood`, sin WebView2):**
  - **Lista virtualizada O(1)** con `ui.View.list` + `ui.ListAt` + rueda de ratón (`on_input`): carpetas con miles de archivos materializan únicamente la ventana visible (~36 filas por fotograma).
  - **3 vistas en el *rail* plegable:** **Archivos** (`1`), **Convertir** (`2`) y **PDF** (`3`).
  - **4 temas oficiales de `DESIGN.md`:** **Negro** (`#0b0b0c`), **Grafito**, **Claro** y **Crema**, con cambio en vivo e inversión real de `--paper`/`--ink` en los temas claros.
  - **Archivos avanzado:** pestañas de carpeta (`+ Nueva`, `×`), filtro instantáneo en memoria al escribir + búsqueda recursiva paralela en subcarpetas, multiselección con envío a Convertir/PDF y copia `CF_HDROP` (`Ctrl+V`), además de nueva carpeta, renombrado y borrado en dos pasos dentro del inspector.
  - **Vista PDF nativa:** selección múltiple, inspección real de páginas/tamaño, reordenación (`↑`/`↓`), unión y extracción de rangos con cronómetro real (`std.perf.now_ns()`), copia al portapapeles y mostrar en Explorador.

## Estado experimental y verificación real (Windows 11 x86-64)

> **Aviso honesto (Blood `0.x` pre-alpha):** Blood no garantiza retrocompatibilidad antes de `1.0` y el objetivo `x86_64-pc-windows-msvc` es **experimental**. `std.crypto` y `pkg/tls` siguen sin auditoría; las descargas externas siguen delegando en `yt-dlp`.

- **Entorno verificado:** Windows 11 x86-64 (16 hilos), LLVM 23.1.7 + Blood `v0.0.25`, `--release --opt 3 --lto thin`.
- `blood check`: **OK** en todo el workspace.
- `blood lint`: **0 avisos** (`ok: 0 lint findings`) en todo el workspace (`navaja` + `navaja.ui_spike`).
- `blood test`: **24/24 pruebas en verde** (19 pruebas del núcleo con `MemFs`, `Tasks.Deterministic`, `pkg/image` + orientación EXIF-6, `pkg/pdf`, `agent.blood` y propiedad `std.Tape` + 5 pruebas deterministas end-to-end de la interfaz con `Host.Memory`, `ui.Scene` y `ui.FakeShell`, incluyendo arrastre temprano con `Dársena — ñ.txt`, búsqueda durante carga `Lápiz azul` y lista virtualizada de 2.000 filas sobre los 4 temas).
- **Binarios compilados (`--release --opt 3 --lto thin`):**
  - `navaja-blood.exe`: **2,16 MiB** (2.269.696 bytes, núcleo puro sin FFI).
  - `ui_spike/navaja-blood-ui.exe`: **3,40 MiB** (3.561.472 bytes, PE `SUBSYSTEM:WINDOWS` sin consola, Direct3D 12 + DirectWrite + puente mínimo `win32_bridge.c` para `WM_DROPFILES`/bandeja/pantalla completa/OneDrive, cero WebView2).
- **Benchmarks gráficos v0.4 en esta máquina (perfiles independientes, alternancia A/B y B/A, mediana y pico máximo):**
  - Proceso creado: **24,5 ms** (pico 26,9 ms).
  - Ventana principal · entrada disponible (1er `Present` + `WM_DROPFILES` + teclado): **561,9 ms** (pico **581,4 ms**; perfil nuevo 584,1 ms) · base v0.3: 639,9 ms (con consola) · Python: 996 ms.
  - Ventana principal · desde lanzador real (`ShellExecuteExW`): **603,9 ms** (pico **638,7 ms**; todo montado **649,2 ms**, pico 693,3 ms).
  - Ventana principal · todas las herramientas listas: **593,9 ms** (pico **609,0 ms**) frente a 1.560,2 ms Rust y 2.640 ms Python.
  - JPEG 1200×800 en visor GPU (EXIF + subida D3D12): **573,4 ms** (pico **584,2 ms**; perfil nuevo 599,4 ms; todo montado 584,6 ms) frente a 980 ms Python (visor 2.440 ms) y 1.678,0 ms Rust.
  - Agente `mapa` 10.000 archivos (20×500): **204,6 ms** (min 190,7 / pico 210,0 ms) vs 44,1 ms Rust (`FindFirstFileExW`) y 284,7 ms Python.
- **Benchmarks CLI y motores v0.3 (mediana, 16 hilos):**
  - Arranque frío CLI (`formatos`): **17,0 ms** (vs 21,8 ms Rust / 174,7 ms Python).
  - Listar 10.000 archivos (`ls`): **42,5 ms** (vs 40,3 ms Rust / 184,1 ms Python).
  - Búsqueda recursiva paralela en 10.000 archivos (`buscar`, 250×40): **35,9 ms** (vs 29,3 ms Rust / 214,7 ms Python).
  - Convertir 24 PNG (1600×1200) → JPG q=85 en paralelo: **139,1 ms** (vs 113,6 ms Rust SIMD / 577,0 ms Python).
  - PDF unir (20 × 2 pág = 40 pág): **24,2 ms** (**73,5×** vs Python 1.776,6 ms; más rápido que Rust 29,8 ms).
  - PDF extraer (`1-10, 20-30`): **25,6 ms** (**54,4×** vs Python 1.392,4 ms; más rápido que Rust 29,5 ms).
  - Agente `duplicados` (600 archivos, 30 grupos, BLAKE3): **55,5 ms** (vs 42,4 ms Rust / 159,8 ms Python).
  - Agente `mapa` (10.000 archivos): **192,6 ms** (cuello de botella identificado: `std.sys.DirEntry` de Blood `v0.0.25` no incluye tamaño de archivo, obligando a 10.000 `stat()` frente a `FindFirstFileExW` en 1 pase de Rust en 29,4 ms).

## Requisitos previos en Windows

1. **Windows 10 u 11 de 64 bits** (`x86_64`; si la CPU no tiene AVX2, definir `$env:BLOOD_CPU = "x86-64"`).
2. **LLVM (Clang 16+ y `lld-link.exe`)** en `PATH` (o apuntando `$env:BLOOD_CC` a `clang.exe`).
3. **Visual Studio Build Tools** con la carga de trabajo **Desarrollo de escritorio con C++** y un **Windows 10/11 SDK**.
4. **Blood `v0.0.25`** instalado con el instalador oficial (`tools/install/install.ps1`).
5. **Finales de línea LF** (`core.autocrlf=false`, `core.eol=lf`), exigidos por Blood en Windows y reforzados por [`.gitattributes`](.gitattributes).

### Comprobación e instalación asistida

```powershell
# Solo comprobar qué falta en el equipo (no modifica nada)
pwsh -File scripts/setup-blood-windows.ps1 -CheckOnly

# Instalar Blood v0.0.25 (requiere LLVM y VS Build Tools ya presentes)
pwsh -File scripts/setup-blood-windows.ps1 -Version 0.0.25

# Instalar también LLVM con winget si falta clang / lld-link
pwsh -File scripts/setup-blood-windows.ps1 -Version 0.0.25 -InstallLlvm
```

## Inicio rápido

Desde la raíz del repositorio (`Navaja-Blood`):

```powershell
# Comprobar tipos, ownership, capacidades y estilo en todo el workspace
blood check
blood lint

# Ejecutar las 20 pruebas deterministas (núcleo + interfaz headless)
blood test

# Compilar CLI y aplicación de escritorio nativa GPU
blood build navaja.main --release --opt 3 --lto full -o navaja-blood.exe
blood build navaja.ui_spike.main --release --opt 3 --lto full -o ui_spike/navaja-blood-ui.exe
```

### Ejemplos de CLI

```powershell
# Listar familias de archivo y extensiones soportadas
.\navaja-blood.exe formatos
.\navaja-blood.exe formatos image

# Resolver rangos de páginas PDF
.\navaja-blood.exe paginas "1-3, 5, 8-" 10

# Listar carpeta y buscar en subcarpetas en paralelo
.\navaja-blood.exe ls .
.\navaja-blood.exe buscar . "*.blood"

# Convertir imágenes en lote en paralelo
.\navaja-blood.exe convertir foto1.png foto2.png -a jpg -o salida --calidad 85

# Inspeccionar, unir y extraer páginas de PDFs (Blood puro, sin FFI)
.\navaja-blood.exe pdf info documento.pdf
.\navaja-blood.exe pdf unir parte1.pdf parte2.pdf -o completo.pdf
.\navaja-blood.exe pdf extraer completo.pdf "1-3, 5" -o seleccion.pdf

# Toolkit para agentes de IA (JSON + BLAKE3 + --simular)
.\navaja-blood.exe mapa . --top 15 --json
.\navaja-blood.exe duplicados . --min-kb 10 --json
.\navaja-blood.exe mover a.pdf b.pdf -d C:\Archivo --simular --json
```

## Estructura del repositorio

| Ruta | Descripción |
|---|---|
| [`workspace.blood`](workspace.blood) | Workspace de Blood (`navaja` + `navaja.ui_spike`, toolchain `0.0.25`) |
| [`package.blood`](package.blood) | Manifiesto del núcleo puro (`navaja`, sin FFI, `image` + `pdf`) |
| [`src/registry.blood`](src/registry.blood) | Familias de archivo (`Kind`), `ext_of`, `kind_of`, `viewer_kind`, `parse_pages` y pruebas (`std.Tape`) |
| [`src/jobs.blood`](src/jobs.blood) | `human_size`, `size_change` y reserva atómica `unique_path` sobre `std.sys.Fs` |
| [`src/explorer.blood`](src/explorer.blood) | Comodines `*`/`?`, `list_dir`, `filter_entries`, `search_dir_par` (`par_map_dynamic`), `create_dir`, `rename_entry` y `delete_file_safe` |
| [`src/image_engine.blood`](src/image_engine.blood) | Conversión de imágenes en lote paralelo con `pkg/image` puro |
| [`src/pdf_engine.blood`](src/pdf_engine.blood) | Motor PDF puro (`pdf_info`, `pdf_merge`, `pdf_extract`) con `pkg/pdf` sin FFI |
| [`src/agent.blood`](src/agent.blood) | Toolkit CLI para agentes (`map_folder_par`, `find_duplicates_par` BLAKE3, `move_entries_safe` con `--simular`) |
| [`skills/navaja/SKILL.md`](skills/navaja/SKILL.md) | Skill lista para instalar en agentes de IA |
| [`src/main.blood`](src/main.blood) | Entrada CLI (`formatos`, `paginas`, `ls`, `buscar`, `convertir`, `pdf`, `visor`, `reservar`, `cambio`) |
| [`ui_spike/main.blood`](ui_spike/main.blood) | App de escritorio nativa Direct3D 12 + DirectWrite (3 vistas, 4 temas, lista virtualizada, pestañas, multiselección, PDF y pruebas `FakeShell`) |
| [`scripts/setup-blood-windows.ps1`](scripts/setup-blood-windows.ps1) | Verificación de requisitos e instalación de LLVM + Blood `v0.0.25` en Windows |
| [`ARCHITECTURE.md`](ARCHITECTURE.md) | Análisis técnico de viabilidad, brechas y plan de migración por fases |
