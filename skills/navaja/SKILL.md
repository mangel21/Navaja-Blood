---
name: navaja
description: Ultra-fast local CLI toolkit in Blood (single-pass Win32 FindFirstFileExW + OneDrive CLOUD_ONLY safety, native parallel execution) for AI agents on Windows to map folders, find duplicates (BLAKE3), search, safely organize files with --simular dry-runs, and transform images (EXIF-aware), PDFs, tables (CSV/JSON/TSV/Markdown/HTML), documents and ZIP archives.
---

# Navaja-Blood CLI for AI Agents

Use `navaja-blood` when an agent needs blazing-fast local folder inspection (without hydrating OneDrive `CLOUD_ONLY` files), parallel file search, exact BLAKE3 duplicate detection, dry-run file moves, or pure-native image, PDF, table, document and ZIP transformations.

Pass `--json` anywhere on any command, including between a subcommand and its arguments. Read one JSON value from stdout. On failure it is `{"ok":false,"error":"..."}`. For conversion errors, the same object includes `items` with each input, output and outcome. Check the exit code and retry only failed items. Lists, searches, formats, file info and batch operations return arrays. Hashes, maps, duplicate reports and document operations return objects. Pages are one-based integers.

Exit code `0` = success, `1` = runtime error, `2` = invalid usage.

## Commands

```powershell
# Parallel single-pass folder x-ray (counts/bytes by family, cloud_only_files, top heaviest)
navaja-blood mapa "$env:USERPROFILE\Downloads" --top 15 --json

# 3-phase exact duplicate finder skipping OneDrive CLOUD_ONLY (size -> 4 KB prefix -> BLAKE3)
navaja-blood duplicados "$env:USERPROFILE\Downloads" --min-kb 10 --json

# Sort by natural name, size (largest first), or date (newest first).
# Offset skips matching entries. Search defaults to 500 matches.
navaja-blood --json ls . --orden tamano --offset 10 --limite 20 --solo-local
navaja-blood buscar . "*" --ext pdf,csv --min-kb 1 --max-kb 2048 --limite 50 --solo-local --json
navaja-blood formatos image --json
navaja-blood paginas "1-3,5" 8 --json
navaja-blood info "foto.png" "informe.pdf" --json
navaja-blood hash --json "informe.pdf"

# Recursive search also accepts name fragments and wildcards
navaja-blood ls "$env:USERPROFILE\Downloads"
navaja-blood buscar "C:\Proyectos" "*factura*.pdf"

# Collision-safe file organization (preview with --simular first!)
navaja-blood mover "a.pdf" "b.pdf" -d "C:\Archivo" --simular --json
navaja-blood mover "a.pdf" "b.pdf" -d "C:\Archivo" --json

# Rename takes a single new name in the same folder. Trash accepts files on fixed drives.
navaja-blood renombrar "foto.png" "portada.png" --simular --json
navaja-blood papelera "copia.txt" --simular --json

# Native parallel image batch conversion (jpg, png, webp, bmp, qoi, gif, tiff, tga, pdf)
navaja-blood convertir "foto1.png" "foto2.png" -a jpg -o "C:\Salida" --calidad 85

# Native stdio MCP server (exposes navaja_mapa, navaja_buscar, navaja_duplicados, navaja_info, navaja_hash, navaja_pdf_info, navaja_convertir, navaja_mover)
navaja-blood mcp

# EXIF orientation, crop (x,y,width,height), horizontal/vertical flips, clockwise rotation, resize.
# Coordinates start at zero. A zero width or height disables cropping. Angles: 0, 90, 180, 270.
navaja-blood convertir foto.png -a png --recortar 0,0,320,240 --voltear-h --rotar 90 --max-lado 200 -o salida --json

# Convert multiple tables to one target format. JSONL input expects one object per nonempty line.
navaja-blood --json convertir "medidas.csv" "registro.jsonl" -a tsv -o "salida"

# Tables between csv, json, tsv, md and html; Markdown -> HTML; HTML -> plain text
navaja-blood datos "notas.csv" -a json -o "notas.json"
navaja-blood doc "apuntes.md" -a html

# ZIP: extraction rejects the whole archive if any entry escapes the target folder, and never overwrites
navaja-blood zip crear "carpeta" "notas.csv" -o "copia.zip"
navaja-blood zip extraer "copia.zip" -o "destino"

# Native pure-Blood PDF engine (info, merge, extract page ranges)
navaja-blood pdf info "informe.pdf"
navaja-blood pdf unir "a.pdf" "b.pdf" -o "completo.pdf"
navaja-blood pdf extraer "completo.pdf" "1-3, 5, 8-" -o "resumen.pdf"
```

## English aliases

Use `formats`, `map`, `search`, `dupes` or `duplicates`, `move` or `mv`, `rename`, `trash`, `convert`, `data`, and `pages`. Equivalent flags include `--dry-run`, `--overwrite`, `--output`, `--dest`, `--limit`, `--sort name|size|date`, `--local-only`, `--quality`, `--max-side`, `--rotate`, `--flip-h`, `--flip-v`, and `--crop`. Use `-a` for the target format.

## Safety

Preview moves, renames and trash with `--dry-run`. Confirm the paths before applying them. A batch can partially succeed. Moves across volumes copy regular local files to an exclusive temporary file, verify size and publish without replacement before removing the source. Rename rejects collisions. Trash rejects directories, links and non-fixed volumes. Windows manages the Recycle Bin and can ask for confirmation if recovery is unavailable.

`info` reports `path`, `family`, `size` in bytes, `cloud_only` and applicable `width`, `height` or `pages`. Cloud-only items skip content inspection. `hash` returns `path` and the hexadecimal `blake3` digest and refuses cloud-only content. Use default Windows scanning for OneDrive because `--portable` lacks native cloud attributes.
