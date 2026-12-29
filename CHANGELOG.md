# Changelog · Navaja-Blood

Todos los hitos verificados del repositorio **`mangel21/Navaja-Blood`** (Blood `v0.0.26`, Direct3D 12 + DirectWrite, cero WebView2, cero DLLs externas de terceros).

## v1.2.0 — Blood v0.0.26, rediseño modular D3D12, Ajustes, Vinilo/CD, arrastre Onda B y Mapa de espacio

- **Mapa de espacio (`Ctrl+E`, `src/space.blood` + `ui_spike/space_scan.blood` + `ui_spike/views_space.blood`):** tres anillos que enseñan qué ocupa una carpeta, con la lista al lado. Separa lo que está en este equipo de lo que solo está en OneDrive, sin descargar nada ni seguir enlaces. Mide en un hilo propio que solo nace al abrir el mapa y se cancela al cambiar de carpeta. Desde ahí se puede abrir la carpeta en Archivos o enviar un archivo a la Papelera, siempre con confirmación.
- **Textos de la interfaz:** cantidades concordadas («1 archivo», «3 archivos»), «Enviar a la Papelera…» en lugar de «Eliminar…», «Vaciar la cola», «Vaciar la lista», «Renombrar N» y «Buscar en subcarpetas». El tamaño de los archivos llega hasta TB.
- **Corregido:** el visor solo consulta el códec hasta conocerlo, conserva la última imagen válida si la GPU no admite la siguiente, y la ventana se vuelve a pintar al cambiar de tamaño con un diálogo abierto.
- **Rediseño visual, vista Ajustes, reproductor Vinilo/CD/Sencillo y arrastre Onda B (`ui_spike/`):** tipografía sans-serif `Segoe UI Variable` en toda la interfaz (monoespaciada tabular solo en fechas/tamaños/tiempos), paleta cálida con acento ámbar contenido en los 4 temas (`Negro`, `Grafito`, `Claro`, `Crema`), filas planas sin bordes redundantes, iconos vectoriales y revelación progresiva de «Renombrar» (`F2`) y «Nueva carpeta» en el inspector. Nueva vista **Ajustes** (`Ctrl+,`) con persistencia atómica en `ajustes.txt` (cargada antes de crear la ventana para evitar destellos), **reproductor de audio con 3 modos** (**Vinilo** LP `33⅓` / Single `45` automático con brazo animado y giro manual, **CD** iridiscente y **Sencillo**, atajo `D`), onda silenciable (`hush`), etiqueta `EXT → DEST` con tinta invertida al convertir, colofón de arranque, y **arrastre interno con barra de carga horizontal** en carpetas/pestañas/Lugares/Subir, **Onda B** de micropuntos detrás del texto, aterrizaje suave (250 ms, `Ctrl+Z` reversible) y relevo automático al `DoDragDrop` de Windows. Modularización en `theme.blood`, `styles.blood`, `prefs.blood`, `views_chrome.blood`, `views_files.blood`, `views_drag.blood`, `views_space.blood`, `space_scan.blood`, `views_convert.blood`, `views_pdf.blood`, `views_viewer.blood`, `views_disc.blood`, `views_settings.blood`, `views_overlays.blood`, `main.blood` y `main_tests.blood`.
- **Markdown `pkg/md` SIMD y soporte nativo SVG (`pkg/svg`):** `markdown_to_html` sustituye ~555 líneas manuales por `pkg/md` (CommonMark + GFM con SIMD, HTML crudo escapado y bloqueo de URLs peligrosas); `probe_oriented_dims`, `convertir` y el visor D3D12 añaden lectura y rasterizado puro de **SVG** (con papel automático detrás si la tinta se pierde sobre fondo oscuro).
- **Blood `v0.0.26` y GPU sin atascos:** actualización del toolchain y dependencias a `v0.0.26`; vídeo, PDF, fotos e iconos sustituyen `release_image` + `upload_image` por `sh.replace_image` (retirada por *fences* sin `wait_gpu_idle`), más vista previa IDCT progresiva en JPEGs > 2400 px.
- **Reposo real (0 % CPU en bandeja) y vigilancia de carpeta:** espera adaptativa hasta 2.000 ms con despertares por `PostMessageW` desde hilos C (`win32_bridge.c`), vigilancia automática de la carpeta abierta en Explorador (`FindFirstChangeNotificationW` con debounce de 150 ms y 0 % CPU en reposo), límite mínimo de ventana escalado por DPI (`WM_GETMINMAXINFO` 640×480) y `MessageBoxW` si falla la inicialización D3D12.
- **Rendimiento y memoria en CLI y motores puros:**
  - `hash` y `duplicados` calculan BLAKE3 en streaming por bloques de 256 KiB (`std.hash.Blake3.new`, memoria acotada ~4–7 MiB incluso con vídeos de varios GB).
  - `info` lee dimensiones orientadas EXIF desde la cabecera (`image.probe`, ~4,6× más rápido sin decodificar píxeles).
  - Conversión de imágenes acelerada con decodificación IDCT escalada (`jpeg_decode_with` con `--max-lado`) y bucles EXIF optimizados (`@inline(always) @overflow(wrap)` + `Vec.zeroed_u8`); nuevos formatos de salida **TIFF**, **TGA** y **Foto → PDF** con passthrough `/DCTDecode` sin recodificar; `pdf info` admite ahora PDFs con imágenes JPEG `/DCTDecode`.
  - Conversión CSV/TSV acelerada con `pkg/csv` SIMD (ruta directa en streaming a JSON sin tabla intermedia) y `Ctrl+P` enriquecido con búsqueda difusa `pkg/fuzzy`.
- **Servidor MCP nativo (`navaja-blood mcp`):** 8 herramientas listas por stdio sobre `pkg/mcp` + `pkg/mcp.stdio` (`navaja_mapa`, `navaja_buscar`, `navaja_duplicados`, `navaja_info`, `navaja_hash`, `navaja_pdf_info`, `navaja_convertir`, `navaja_mover`).
- **Portabilidad Windows y modularidad:** empaquetado automático de `vcruntime140.dll` en CI/Release e instalador, auditoría de importaciones PE (`scripts/audit-imports.ps1`), icono y `VERSIONINFO` en la CLI, y separación de `ui_spike` en `main.blood`, `theme.blood` y `main_tests.blood`.
- El instalador comprueba si la aplicación o la CLI de destino siguen en uso antes de actualizar o desinstalar. Los trabajos en curso siguen abiertos. Si Rust y Blood comparten carpeta, la desinstalación conserva la DLL compartida hasta retirar la última versión y respeta las copias ajenas.
- Convertir guarda los aciertos al reintentar o continuar tras cancelar. Las acciones de la cola se bloquean mientras dura el lote.
- El explorador conserva los filtros, retira de la selección los archivos ocultos y permite detener duplicados entre archivos.
- «Fijar vista», con un candado, hace que una carpeta conserve su último orden, el sentido y «Carpetas primero», también al reiniciar, renombrarla, moverla o deshacerlo desde Navaja. Las demás comparten la última vista general, que ahora también se guarda (`vistas.txt`).
- Una escritura común para fotos, tablas, documentos, PDF y ZIP protege originales y limpia las reservas fallidas. El plan de sobrescritura incluye todos los orígenes y los resultados de intentos anteriores.
- Compatibilidad con UTF-16, separadores de Excel y lectura de JSONL por líneas.
- La CLI admite lotes de tablas y documentos. En un fallo parcial, los agentes reciben las rutas de los resultados correctos y el error de cada archivo. La integración continua prueba el ejecutable sobre archivos temporales con `python scripts/test_cli_diario.py`.

## v1.1.0 — CLI 10/10 con `--json` global, edición de imágenes, UI asíncrona e instalador PS 5.1
- **CLI 10/10 para agentes (`src/main.blood` + `skills/navaja/SKILL.md`):**
  - `--json` global real en todos los subcomandos (incluyendo errores estructurados) y alias en inglés (`map`, `search`, `dupes`, `move`, `rename`, `trash`, `convert`, `data`, `--dry-run`, `--overwrite`, `--limit`, `--sort`).
  - Nuevos subcomandos: `info`, `hash` (BLAKE3), `renombrar --simular` y `papelera --simular` (Papelera reversible Win32 `SHFileOperationW`).
  - Paginación/ordenación en `ls` (`--orden`, `--limite`, `--offset`, `--solo-local`) y filtros en `buscar` (`--ext`, `--min-kb`, `--max-kb`, `--solo-local`, `--limite`).
- **Edición cotidiana de imágenes en Blood puro (`src/image_engine.blood` + UI D3D12):** giro horario (0°/90°/180°/270°), volteo horizontal/vertical y recorte rectangular (`--rotar`, `--voltear-h`, `--voltear-v`, `--recortar x,y,w,h`) tras orientación EXIF.
- **UI D3D12 fluida y sin bloqueos (`ui_spike/main.blood`):** conversión y duplicado por lotes ejecutados de forma incremental por fotograma con progreso vivo y botón **Cancelar** (conservando 100 % de pruebas deterministas en `MemFs`).
- **Mover entre unidades seguro (`src/win32_fs.c`):** fallback atómico `CopyFileW(..., TRUE)` + verificación de tamaño + `DeleteFileW` ante `ERROR_NOT_SAME_DEVICE` (17) sin sobrescribir nunca.
- **Instalador cero fricción:** `scripts/instalar.ps1` compatible con Windows PowerShell 5.1 (preserva variables en `PATH`, cierra `navaja-blood-ui.exe` antes de actualizar/desinstalar y limpia solo archivos propios) + lanzador `scripts/instalar.cmd` empaquetado en `ci-release.yml`.

## v1.0.0 — Entrega portable cero fricción y cierre
- **Instalador portable sin administrador (`scripts/instalar.ps1`):** instala `navaja-blood.exe` y `navaja-blood-ui.exe` en `%LOCALAPPDATA%\Programs\Navaja-Blood`, añade la CLI al `PATH`, crea accesos directos y permite activar menú contextual «Abrir con Navaja (Blood)» e Inicio rápido (`--precargar`), más `-Desinstalar` limpio.
- **CI y Releases portables automáticas (`.github/workflows/ci-release.yml`):** validación LF, `blood check`, `blood lint`, `blood test`, `SUBSYSTEM:WINDOWS` y `.zip` portable en Windows al publicar una etiqueta `v*`.
- Licencia MIT (`LICENSE`), `ARCHITECTURE.md` v1.0, pruebas pesadas (PDF 100 pág., CSV 50k filas, ZIP 100 archivos + anti *zip-slip*) y benchmarks finales A/B y B/A.

## v0.9.0 — Explorador nivel File Pilot, integración Shell Win32 y ventanas flotantes
- **Explorador D3D12 avanzado:** paleta «Ir a carpeta» (`Ctrl+P`), hoja de atajos (`F1`), renombrado en lote atómico en dos fases (`F2` con plantilla), deshacer reversible seguro (`Ctrl+Z`), duplicar (`Ctrl+D`), reabrir pestaña (`Ctrl+Mayús+T`), arrastre nativo hacia fuera (`DoDragDrop`), «Carpetas primero» y ordenación por fecha/tamaño/nombre.
- **Ventanas flotantes y Windows 11 DWM:** fijar siempre delante (`P`, `HWND_TOPMOST` en el mismo `HWND`), «Mostrar en la carpeta» desde el visor y color de barra de título DWM (`DWMWA_USE_IMMERSIVE_DARK_MODE` + `DWMWA_CAPTION_COLOR`) sincronizado con los 4 temas de `DESIGN.md`.

## v0.8.0 — Lector PDF nativo (`Windows.Data.Pdf.dll`), motor puro de datos/documentos/ZIP y Papelera en Explorador
- **Lector PDF nativo en GPU D3D12 (cero DLLs externas):** hilo MTA propio sobre `Windows.Data.Pdf.dll` del sistema Windows (`ole32`, `runtimeobject`, `shcore`) con precalentamiento solapado, tema papel claro / `T` oscuro invertido, navegación de páginas (`←`/`→`/`RePág`/`AvPág`), zoom nítido y botón «Editar páginas…».
- **Motor puro Blood (`src/convert_engine.blood`, testable en `MemFs`):** `CSV ⇄ JSON ⇄ TSV ⇄ Markdown ⇄ HTML`, `Markdown → HTML`, `HTML → texto` y `ZIP` con protección *anti zip-slip*, disponible en CLI (`datos`, `doc`, `zip`) y en la interfaz GPU.
- **Papelera reversible (`SHFileOperationW`)** integrada también al eliminar archivos desde el Explorador.

## v0.7.0 — Audio nativo Media Foundation + WASAPI (cero `ffplay`), vídeo NV12 + *seek* y visor Zeiger
- **Motor de audio nativo MF + WASAPI (`ui_spike/win32_bridge.c`):** elimina por completo `ffplay.exe`; vídeo H.264 en **NV12** (~10× más rápido por fotograma que RGB32) con audio sincronizado, pausa/reanudar y *seek* exacto; reproductor de audio nativo MP3/FLAC/WAV/M4A/AAC/WMA con forma de onda; ASan limpio y 0 fugas de handles.
- **Visor de fotos Zeiger en D3D12:** vecinos de carpeta (saltando `CLOUD_ONLY`), zoom, rotación (`R`) y envío reversible a Papelera (`Supr` con `FOF_WANTNUKEWARNING`).

## v0.6.0 — Reproductor continuo Media Foundation, `VideoSession` + Job Objects y endurecimiento Win32
- Reproducción viva H.264 en **654,9 ms** (cero `ffmpeg`), `CURRENTMEDIATYPECHANGED`, rotación 90/180/270°, sesiones con contador de referencias y Job Objects (`KILL_ON_JOB_CLOSE`) no bloqueantes, `SearchPathW` estricto en `PATH`, IPC autenticado con mutex con nombre + `WM_NAVAJA_RESTORE`, OneDrive `\\?\` *fail-closed* y protección contra bucles de enlaces en `win32_fs.c`.

## v0.5.0 — `FindFirstFileExW` en un pase (`mapa` 10k en ~37–40 ms), vídeo GPU D3D12 e Inicio rápido
- Puente mínimo `src/win32_fs.c` (`FindFirstFileExW` + OneDrive `CLOUD_ONLY`, conservando `--portable`), visor de vídeo GPU D3D12 H.264/HEVC e Inicio rápido `--precargar` (foto en ~93 ms sobre el mismo `HWND`).

## v0.1.0 – v0.4.0 — Núcleo puro Blood, `pkg/pdf`, `pkg/image` + EXIF puro y App GPU D3D12 sin consola
- `SUBSYSTEM:WINDOWS` sin consola adjunta, primer `Present` con `WM_DROPFILES`, barra fija de 34 pt, orientación EXIF pura en Blood, lista virtualizada O(1), 4 temas `DESIGN.md`, `pkg/pdf` puro (unir/extraer/info), CLI para agentes (`mapa`, `duplicados` BLAKE3, `mover --simular`) y pruebas deterministas sobre `MemFs`/`FakeShell`/`std.Tape`.
