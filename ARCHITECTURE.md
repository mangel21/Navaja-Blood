# Arquitectura de Navaja-Blood (v1.2)

**Navaja-Blood** es una implementación nativa en **Blood (`v0.0.26`)** sobre **Direct3D 12 + DirectWrite** (cero WebView2, cero navegador Chromium embebido, cero DLLs externas de terceros; el ZIP portable incluye `vcruntime140.dll` junto a los binarios y se audita con `scripts/audit-imports.ps1`).

## Principios de diseño

1. **Núcleo puro testable en memoria + frontera FFI mínima y aislada:**
   - El paquete raíz `navaja` declara capacidades mínimas y ejecuta toda su lógica de registro, exploración, conversión de imágenes (`pkg/image` + EXIF puro), manipulación PDF (`pkg/pdf`), datos/documentos/ZIP (`convert_engine.blood`) y CLI de agentes sobre servicios sustituibles (`std.sys.MemFs`, `std.tasks.Tasks.Deterministic`, `std.Tape`).
   - En Windows añade un puente C mínimo (`src/win32_fs.c`, solo `kernel32` `FindFirstFileExW`) para listar y mapear 10.000 archivos en ~37 ms con detección OneDrive `CLOUD_ONLY` y prevención de bucles en enlaces/uniones (`IO_REPARSE_TAG_SYMLINK` / `IO_REPARSE_TAG_MOUNT_POINT`), conservando el modo `--portable`.
2. **Aplicación de escritorio nativa GPU (`ui_spike/navaja-blood-ui.exe`, ~3,5 MiB, `PE SUBSYSTEM:WINDOWS`):**
   - **Direct3D 12 + DirectWrite (`pkg/ui`):** lista virtualizada O(1), 4 temas oficiales de `DESIGN.md` (**Negro**, **Grafito**, **Claro**, **Crema**), barra superior fija de **34 pt lógicos**, mismo `HWND` en vistas, pantalla completa (`F11`), fijar delante (`P`) y bandeja del sistema (`Shell_NotifyIconW`).
   - **Multimedia 100 % nativo sin `ffplay` ni DLLs externas (`ui_spike/win32_bridge.c`):**
     - **Vídeo H.264:** `IMFSourceReader` en **NV12** + audio sincronizado por **WASAPI** (`IAudioClient` / `IAudioRenderClient`) con pausa/reanudar y *seek* exacto (`IMFSourceReader_SetCurrentPosition`). Fallback automático en Job Object (`KILL_ON_JOB_CLOSE`) a `ffmpeg` si el códec (p. ej. HEVC sin extensión de Microsoft Store) no está en Media Foundation.
     - **Audio nativo:** reproductor integrado MP3/FLAC/WAV/M4A/AAC/WMA vía Media Foundation + WASAPI con forma de onda, pausa, *seek* y volumen.
     - **Lector PDF nativo:** `Windows.Data.Pdf.dll` en hilo MTA propio (enlazando solo `ole32`, `runtimeobject`, `shcore`), renderizando páginas a RGBA directo a GPU D3D12 con tema papel claro / modo oscuro invertido (`T`) y zoom nítido.
   - **Integración Shell Win32:** Papelera reversible (`SHFileOperationW` `FOF_ALLOWUNDO` + `FOF_WANTNUKEWARNING`), `WM_DROPFILES` desde el primer fotograma, arrastre nativo hacia fuera (`DoDragDrop`), iconos/DWM Windows 11, e **Inicio rápido** (`--precargar`) autenticado con mutex con nombre + token por usuario.

## Mapa de módulos

| Ruta | Responsabilidad |
|---|---|
| `src/registry.blood` | Familias de archivo (`Kind`), `ext_of`, `kind_of`, `viewer_kind`, `parse_pages` y pruebas de propiedades (`std.Tape`). |
| `src/jobs.blood` | `human_size`, `size_change` y reserva atómica `unique_path`. |
| `src/explorer.blood` | Listado, orden natural, búsqueda recursiva paralela (`par_map_dynamic`), renombrado en lote atómico, deshacer seguro y operaciones sobre `std.sys.Fs`. |
| `src/image_engine.blood` | Conversión paralela en 8 formatos (`pkg/image`: JPG/PNG/WebP/BMP/QOI/GIF/TIFF/TGA) + lectura/rasterizado **SVG** (`pkg/svg`) + Foto → PDF (`/DCTDecode` passthrough), lectura rápida de dimensiones (`image.probe`/`svg.probe_svg_viewport`), IDCT escalado (`jpeg_decode_with`) y orientación EXIF pura (`@overflow(wrap)`). |
| `src/pdf_engine.blood` | Motor PDF puro (`pkg/pdf`): `pdf_info` (incluidos PDFs con `/DCTDecode`), `pdf_merge`, `pdf_extract`. |
| `src/convert_engine.blood` | Motor puro de datos (`CSV ⇄ JSON ⇄ TSV ⇄ Markdown ⇄ HTML` con `pkg/csv` SIMD y ruta streaming directa CSV→JSON), documentos (`MD → HTML` vía `pkg/md` CommonMark/GFM SIMD seguro, `HTML → TXT`) y `ZIP` con protección *anti zip-slip*. |
| `src/agent.blood` + `src/win32_fs.c` | Toolkit para agentes (`mapa`, `duplicados` y `hash` con BLAKE3 en streaming de 256 KiB, `mover --simular`) en un pase Win32 con guardia OneDrive `CLOUD_ONLY`. |
| `src/mcp_server.blood` | Servidor MCP nativo por stdio (`navaja-blood mcp`) sobre `pkg/mcp` y `pkg/mcp.stdio` (8 herramientas tipadas). |
| `src/space.blood` | Mapa de espacio: árbol de tamaños (local y solo en OneDrive), sectores de los tres anillos, acierto polar y zoom. Sin interfaz ni hilos. `ui_spike/space_scan.blood` lo llena desde otro hilo y `ui_spike/views_space.blood` lo dibuja. |
| `src/places.blood` | Lugares, recientes, vistas fijadas por carpeta y ranking `Ctrl+P` con `pkg/fuzzy`. |
| `src/main.blood` | CLI nativa `navaja-blood.exe` (con icono y `VERSIONINFO`). |
| `ui_spike/` (`main`, `theme`, `styles`, `views_*`, `main_tests`, `win32_bridge.c`) | App GPU Direct3D 12 + DirectWrite (`navaja-blood-ui.exe`) separada por vistas (`views_chrome`, `views_files`, `views_convert`, `views_pdf`, `views_viewer`, `views_overlays`) con tipografía sans-serif `Segoe UI Variable`, `replace_image`, reposo real (0 % CPU en bandeja + `PostMessageW`), vigilancia automática de carpetas, `WM_GETMINMAXINFO` y 85 pruebas deterministas sobre `ui.Scene` + `FakeShell`. |
| `scripts/instalar.ps1` | Instalador portable sin administrador (`PATH`, accesos directos, menú contextual e Inicio rápido opcional). |
