# Changelog · Navaja-Blood

Todos los hitos verificados del repositorio **`mangel21/Navaja-Blood`** (Blood `v0.0.25`, Direct3D 12 + DirectWrite, cero WebView2, cero DLLs externas de terceros).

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
