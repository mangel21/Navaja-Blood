# Arquitectura y análisis de reescritura de Navaja en Blood (`v0.0.25`)

Este documento recoge un análisis de ingeniería objetivo sobre la viabilidad de reescribir **Navaja** (actualmente Python 3.13 + WebView2 + `pywin32` + motores nativos/externos) en **Blood `v0.0.25`** (`anomalyco/blood`). Todas las capacidades y limitaciones citadas se han contrastado directamente contra el árbol fuente de `anomalyco/blood` en la etiqueta `v0.0.25`.

---

## 1. Qué aporta Blood `v0.0.25` de serie

Blood combina un binario nativo sin *runtime* pesado, seguridad de memoria sin recolector de basura ni anotaciones de *lifetimes*, y una biblioteca estándar + ecosistema de paquetes propios (`pkg/`) notablemente completo para herramientas de escritorio y procesado de archivos.

### 1.1 Lenguaje, rendimiento y pruebas deterministas

- **Comprobación incremental ultrarrápida (~0,2 s):** el compilador trabaja respaldado por un *store* persistente (`%LOCALAPPDATA%\blood\cache`); en los 3,6 millones de líneas del propio repositorio de Blood, comprobar un cambio puntual tarda ~0,2 s y `blood test` omite pruebas cuyos resultados no han podido variar.
- **Propiedad (*ownership*) sin *lifetimes* ni GC:** `buf<T>` ocupa 24 bytes (`{ ptr, len, cap }`), `str` almacena hasta 23 bytes *inline* (SSO), los tipos `linear` (como `std.os.Fd`, `watch.Watch` o `Task`) obligan a consumir recursos exactamente una vez en tiempo de compilación, y `@budget(max_heap_allocs: 0)` permite verificar rutas calientes sin asignaciones en *heap*.
- **Servicios y efectos algebraicos (`needs` / `provide`):** cualquier acceso al sistema se declara en la firma (`needs { std.sys.Fs }`, `needs { std.sys.Env }`, `needs { std.sys.Process }`) y se inyecta con `provide`:
  - El código de producción usa `provide { std.sys.Host }`.
  - Las pruebas sustituyen el disco real por `provide { std.sys.MemFs }`, el reloj por `std.sys.Clock.Fixed`, las tareas concurrentes por `std.tasks.Tasks.Deterministic` y los clientes HTTP por `http.Client.Stub(.empty())`.
  - El manifiesto `package.blood` restringe de forma estática qué capacidades (`caps`) y qué símbolos FFI (`allow_ffi`, `allow_callbacks`) puede usar cada paquete y cada dependencia transitiva (`grants`).
- **Pruebas de propiedades con *shrinking* (`std.Tape`):** las pruebas `(seed: u64, mut random: std.Tape)` generan entradas aleatorias reproducibles y reducen automáticamente los fallos a contraejemplos mínimos (`blood test --fuzz` / `--replay`).
- **Concurrencia estructurada:** `scope`, `all`, `race`, `fork`, `CancelToken` y `PoolTasks` encajan de forma natural con la cola de trabajos y cancelaciones de `navaja/jobs.py`.

### 1.2 Paquetes propios verificados relevantes para Navaja

| Área de Navaja | Paquete de Blood (`v0.0.25`) | Qué cubre realmente hoy |
|---|---|---|
| Interfaz de escritorio | `pkg/ui` + `pkg/ui/app` + `pkg/ui/desktop` | Ventanas nativas en GPU con **Win32 + DirectComposition + Direct3D 12 + DirectWrite + IMM32 + UIA** en Windows (cero WebView2, cero DLL externas), controles (`ui.kit`), memoización por regiones (`begin_memo`/`col_rev`), pruebas deterministas sin ventana (`ui.Scene` + `ui.FakeShell` + `ui.OutlineText`), y diálogos de archivo/portapapeles PNG básicos en `ui.desktop` (`desktop_win.c`). |
| Imágenes | `pkg/image` | Decodificación y codificación puras en Blood para **7 formatos**: **PNG** (1/2/4/8/16 bits, tRNS, Adam7, modo libpng y modo compatible con Pillow 13), **JPEG** (secuencial, progresivo, 4:4:4 y 4:2:0, decodificación escalada), **GIF** (animaciones fotograma a fotograma), **WebP** (VP8/VP8L/ALPH; escritura VP8L sin pérdida), **BMP**, **QOI** y **PPM**. Incluye remuestreo (`Lanczos`, `Bicubic`, `Bilinear`, `Box`, `Nearest` alineado con Pillow 13), `flatten_rgba`, `LodCache` con BLAKE3 y límites previos a la asignación (`Caps`). |
| Vectores SVG | `pkg/svg` | Parser SVG 1.1 y rasterizador CPU analítico antialias a RGBA8 puro (`caps: []`, sin FFI). Combina directamente con `pkg/image` para exportar a PNG/JPEG/WebP. |
| PDF básico | `pkg/pdf` | Lexer/parser PDF 1.4–1.7 puro (`caps: []`, sin FFI), validación estructural (`check_doc`), recuento rápido de páginas, extracción básica de texto ASCII y **división/unión de páginas** (`Writer`, `append_doc_pages`, `parse_page_spec`) con límites de seguridad integrados. |
| Explorador y búsqueda | `pkg/walk` | Recorrido iterativo sin recursión (pila explícita, tope 4096), matcher *glob* lineal sin *backtracking* exponencial, reglas `.gitignore`/`.ignore` y recorrido paralelo *work-stealing* (`par_walk.blood`, hasta 32 trabajadores). |
| Vigilancia de carpetas | `pkg/watch` | Observador recursivo en Blood puro (**cero archivos C**): en Windows usa `ReadDirectoryChangesExW` (con *fallback* automático a `ReadDirectoryChangesW`) + IOCP privado, decodificación UTF-16LE segura, filtrado de *streams* ADS y coalescencia de eventos. Reemplaza directamente a `DirWatcher` de `navaja/files.py`. |
| Audio sin compresión | `pkg/audio`, `pkg/flac` | `pkg/audio`: WAV PCM 8/16/24/32 y float32, FFT radix-2, remuestreo polifásico y métricas de nivel (útil para formas de onda y análisis). `pkg/flac`: decodificador y codificador RFC 9639 completos (4–32 bits, 1–8 canales) en memoria. |
| Archivos comprimidos y datos | `pkg/zip`, `pkg/csv`, `pkg/xml`, `pkg/md`, `pkg/html`, `std.json` | Lectura y escritura determinista de ZIP/ZIP64 (con validación anti-bombas de descompresión), CSV/TSV por *streaming* de alto rendimiento, XML, Markdown, HTML y JSON (`@derive(std.Json)` y `Cursor` sin asignaciones). |
| Red local / servidor embebido | `pkg/http` | Servidor y cliente HTTP/1.1 y HTTP/2 en Blood puro (`@derive(http.Api)`, `http.serve` en `127.0.0.1`), útil si se mantiene algún puente local o modo híbrido con Darkline. |

---

## 2. Brechas reales y riesgos en Windows hoy

Reescribir Navaja por completo hoy en Blood `v0.0.25` conlleva riesgos y carencias concretas que deben afrontarse explícitamente en el diseño:

### 2.1 Madurez del objetivo Windows (`0.x` experimental)

- **CI parcial en Windows:** según `docs/windows-bootstrap.md` (`v0.0.25`), el compilador, `std` y la CLI sí están verificados en Windows CI (bootstrap de etapas idénticas byte a byte), pero **`pkg/ui`, las suites completas y las pruebas de C ABI no se han vuelto a ejecutar en CI de Windows desde la reescritura del *store***. Cabe esperar roces puntuales al compilar o abrir ventanas D3D12/DirectWrite en Windows.
- **Sin autoactualización ni gestión automática de toolchains en Windows:** `blood update` y `blood toolchain install/default` no funcionan aún en Windows; las actualizaciones requieren volver a ejecutar `install.ps1`.
- **Requisitos de cadena de herramientas:** compilar en Windows requiere Clang 16+, `lld-link.exe`, Visual Studio Build Tools (C++ Desktop + Windows SDK) y finales de línea LF estrictos.
- **Roturas pre-1.0:** el lenguaje y `std` evolucionan rápido entre versiones `0.0.x` sin compatibilidad hacia atrás (aunque `blood rewrite`, `UPGRADE.md` y `api-diff.txt` amortiguan la migración).

### 2.2 Seguridad: TLS y criptografía sin auditar

- Blood advierte explícitamente que `std.crypto`, `pkg/tls`, `pkg/tls/io` y `pkg/http/tls` son **pre-alpha y no están auditados**.
- **Consecuencia directa para Navaja:** el módulo **Descargar** no debe implementar descargas HTTPS de producción con `pkg/http` + `pkg/tls`. Navaja debe seguir orquestando **`yt-dlp`** como proceso externo (`std.sys.Process`), o bien usar las APIs TLS nativas del sistema operativo (WinHTTP/Schannel vía FFI) para peticiones externas simples.

### 2.3 Formatos multimedia y documentos no cubiertos por `pkg/`

Navaja Python soporta 7 familias de archivos muy amplias. Blood `v0.0.25` cubre bien el subconjunto central, pero faltan piezas importantes:

| Brecha respecto a Navaja actual | Situación en Blood `v0.0.25` | Estrategia pragmática |
|---|---|---|
| **Imágenes modernas y profesionales** (`HEIC`/`HEIF`, `AVIF`, `TIFF`, `TGA`, `PSD`, `ICO`, `JP2`, metadatos EXIF y orientación automática) | `pkg/image` solo soporta PNG, JPEG, GIF, WebP (escritura solo *lossless* VP8L), BMP, QOI y PPM, y no aplica rotación EXIF ni gestión ICC. | Mantener `pkg/image` para la vía rápida nativa (PNG/JPEG/WebP/GIF/BMP) y delegar HEIC/AVIF/TIFF/EXIF/PSD en FFI (`libheif`, `libavif`, `libwebp`) o herramientas externas en fases iniciales. |
| **SVG completo** (`<text>`, `<filter>`, `<clipPath>`, gradientes radiales, hojas `<style>`) | `pkg/svg` no soporta texto, filtros ni `clipPath`. | Útil para iconos y vectores simples; para SVG arbitrarios con texto se necesita *fallback* externo o FFI (`resvg`). |
| **Lector y editor PDF completo** (rasterización de páginas a imagen, contraseñas AES-256, anotaciones incrementales, texto Unicode/ToUnicode, recompresión de imágenes internas) | `pkg/pdf` **no rasteriza páginas**, no soporta `/Encrypt`, no edita anotaciones ni guarda actualizaciones incrementales, y rechaza fuentes Type0/ToUnicode en extracción de texto. | Usar `pkg/pdf` para operaciones estructurales rápidas (unir, dividir, extraer, contar páginas en PDFs sin cifrar) y enlazar **MuPDF** o **PDFium** mediante C FFI (`allow_ffi: true`) para renderizado, contraseñas y anotaciones (y conservar Darkline para OCR/edición avanzada). |
| **Vídeo y audio comprimido** (`MP4`, `MKV`, `MOV`, `MP3`, `AAC`, `Opus`, `M4A`, `Ajustar a MB`, fotogramas y miniaturas de vídeo) | Solo existen `pkg/audio` (WAV/DSP), `pkg/flac` y `pkg/ffv1`. | Igual que en Navaja Python: invocar **`FFmpeg` / `FFprobe`** mediante `std.sys.Process` (`spawn_io` + cancelación estructurada). |
| **Documentos, hojas de cálculo y modelos 3D** (`DOCX`, `PPTX`, `XLSX`, `ODT`, `EPUB`, `STL`, `OBJ`, `GLB`, `3MF`) | Solo `pkg/zip`, `pkg/xml`, `pkg/csv` y `pkg/md`. | Delegar en **Pandoc**, LibreOffice/COM de Office para conversión documental y librerías C/C++ por FFI (o *sidecar* dedicado) para mallas 3D. |

### 2.4 Integración profunda con el Shell de Windows (`navaja/files.py` y `capture.py`)

`pkg/ui/desktop` (`win/desktop_win.c`) ya resuelve diálogos de archivo, abrir URLs, mostrar en el Explorador y lectura/escritura básica de portapapeles (archivos/PNG), pero **no** cubre las capacidades Win32 que hacen que Navaja se sienta nativa en Windows:

- **`SHFileOperationW` / `IFileOperation`:** mover a la Papelera con deshacer real, diálogos de conflicto de Windows, respeto de archivos *cloud-only* de OneDrive (`ATTR_OFFLINE | ATTR_RECALL_OPEN | ATTR_RECALL_DATA`, `SyncRootManager`) y restauración desde Papelera.
- **Portapapeles del Explorador (`CF_HDROP` + `Preferred DropEffect`):** cortar/pegar bidireccional con control de número de secuencia (`GetClipboardSequenceNumber`).
- **Miniaturas y metadatos del Shell:** `IShellItemImageFactory` (miniaturas nativas rápidas sin decodificar archivos *cloud-only*), `IShellLink` (resolución de `.lnk`), `ShellExecuteEx` («Propiedades»), `GetCompressedFileSizeW` y atributos NTFS (`SetFileAttributesW`).
- **Ventanas flotantes y barra de título:** `DwmSetWindowAttribute` (color de barra DWM acorde a los 4 temas de `DESIGN.md`, esquinas redondeadas Windows 11, *always-on-top*, bandeja del sistema).
- **Captura de pantalla congelada y atajo global:** DXGI Desktop Duplication / BitBlt multimonitor + `RegisterHotKey` global (`Ctrl+Mayús+X`).

**Implicación de arquitectura:** todo este bloque debe encapsularse en un único paquete FFI aislado (`navaja.winshell`) con `allow_ffi: true` y código C23 mínimo contra la SDK de Windows, expuesto al resto de la aplicación como un **servicio Blood** (`service WinShell`) con una capa `WinShell.Memory` para pruebas deterministas sin tocar el escritorio ni el portapapeles reales.

---

## 3. Arquitectura propuesta para `Navaja-Blood`

El principio rector es **núcleo puro + servicios sustituibles + FFI acotado en los bordes**:

```mermaid
flowchart TD
    CLI["navaja.main (CLI)"] --> Core
    UI["navaja.ui (pkg/ui D3D12 + DirectWrite)"] --> Core
    Core["Nucleo puro: registry, jobs, explorer (caps minimos, sin FFI)"]
    Core --> FsSvc["std.sys.Fs (SystemFs / MemFs)"]
    Core --> ProcSvc["std.sys.Process (FFmpeg, Pandoc, yt-dlp)"]
    Core --> PureEngines["Motores Blood puros: pkg/image, pkg/pdf, pkg/zip, pkg/csv, pkg/flac, pkg/walk, pkg/watch"]
    UI --> WinShell["navaja.winshell (FFI C23 aislado: SHFileOperation, CF_HDROP, DWM, DXGI)"]
    Core --> PdfNative["navaja.pdf_render (FFI aislado: MuPDF / PDFium)"]
```

### Separación de paquetes y capacidades (`caps`)

1. **`navaja` (este paquete raíz — sin FFI):**
   - `caps: [.Env, .Fs, .Stdio]`.
   - Contiene el catálogo de formatos y reglas (`registry.blood`), formateo de tamaños y reserva atómica de salidas (`jobs.blood`), búsqueda/comodines/filtrado de carpetas (`explorer.blood`) y la CLI (`main.blood`).
   - 100 % comprobable y testeable con `MemFs` y `std.Tape`, sin tocar disco real ni depender de la GPU.
2. **`ui_spike` (prototipo independiente de `pkg/ui`):**
   - Paquete separado para no acoplar las pruebas del núcleo puro al enlazado Win32/D3D12 (`allow_ffi: true`, `allow_callbacks: ["blood_ui_live_relayout_cb"]`).
   - Implementa la paleta monocroma de `DESIGN.md` (`Negro`: `#0b0b0c` / `#0e0e0f` / `#111112` / `#ededeb` / `#f2f2ef`) y el diseño de 3 paneles (*rail* 208/62 px, lista central con etiqueta de formato, inspector lateral con acción primaria papel).
3. **Paquetes futuros en un `workspace.blood`:**
   - `navaja.engines`: adaptadores sobre `pkg/image`, `pkg/pdf`, `pkg/zip`, `pkg/csv`, `pkg/flac`, `pkg/svg` y ejecutor externo (`FFmpeg`, `Pandoc`, `yt-dlp`).
   - `navaja.winshell`: única frontera `allow_ffi: true` para Shell Win32, portapapeles `CF_HDROP`, miniaturas `IShellItemImageFactory`, DWM y captura DXGI, siempre detrás de un `service` testeable en memoria.
   - `navaja.pdf_render`: enlace C FFI acotado a MuPDF/PDFium para renderizado de páginas, cifrado y guardado incremental de anotaciones.

---

## 4. Hoja de ruta de reescritura por fases

| Fase | Alcance concreto | Criterio de salida |
|---|---|---|
| **Fase 0 — Cimiento puro (actual)** | Andamiaje del repo, `registry`, `jobs`, `explorer`, CLI básica (`formatos`, `paginas`, `ls`, `buscar`), pruebas con `MemFs` y `std.Tape`, spike visual `ui_spike`, script de entorno Windows. | Estructura completa, sintaxis v0.0.25 validada, documentación honesta y commit inicial en `main`. |
| **Fase 1 — Validación nativa en Windows** | Instalar LLVM + VS Build Tools + Blood `v0.0.25`, ejecutar `blood test`, `blood check`, `blood lint` y `blood build` sobre `navaja` y compilar/ejecutar `ui_spike` en D3D12 + DirectWrite. | Binario `navaja.exe` pasando 100 % de pruebas y ventana D3D12 abriendo (o informe de incidencias concretas de `pkg/ui` en Windows). |
| **Fase 2 — Motores y cola de trabajos** | Añadir `JobManager` sobre `std.tasks.PoolTasks` + `CancelToken`; conectar `pkg/image`, `pkg/pdf` (split/merge), `pkg/zip`, `pkg/csv`, `pkg/flac`, `pkg/walk` y `pkg/watch`; integrar `FFmpeg`, `Pandoc` y `yt-dlp` vía `std.sys.Process`. | CLI con paridad en `convertir`, `op` e `info` con salida `--json` y códigos `0`/`1`/`2`. |
| **Fase 3 — Puente `navaja.winshell` (FFI C23)** | Implementar `service WinShell` (`SHFileOperation`, `CF_HDROP`, `IShellItemImageFactory`, `DwmSetWindowAttribute`, `RegisterHotKey`, captura DXGI) + capa `WinShell.Memory` para tests. | Explorador de archivos funcional con Papelera, portapapeles compatible con Windows y detección segura de OneDrive. |
| **Fase 4 — Interfaz completa y visores** | Llevar el diseño de `DESIGN.md` (los 4 temas, lista virtualizada `v.list`, reproductor de audio con *waveform* en `v.canvas`, visor de imágenes con zoom/rejilla de píxeles, visor PDF vía FFI, ventanas flotantes). | Arranque en frío significativamente inferior a WebView2 (< 150 ms) y sin consumo de memoria de Chromium. |

## 5. Conclusión técnica

Blood `v0.0.25` es **muy prometedor** como candidato técnico para reemplazar Python + WebView2 en Navaja: el encaje con `pkg/ui` (D3D12 nativo), `pkg/watch`, `pkg/walk`, `pkg/image`, los servicios testeables en memoria y la ausencia de GC/WebView2 atacan exactamente los mayores costes actuales de Navaja (arranque de WebView2, consumo de RAM y empaquetado de Python). Sin embargo, **hoy no sustituye a Navaja en producción**: la inmadurez de Windows CI para `pkg/ui`, la necesidad de FFI C23 para el Shell de Windows y el renderizado PDF, y la ausencia de TLS auditado recomiendan avanzar de forma incremental —validando primero el núcleo CLI y el prototipo `ui_spike` en Windows antes de migrar los visores completos.
