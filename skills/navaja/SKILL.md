---
name: navaja
description: Ultra-fast local CLI toolkit in Blood (single-pass Win32 FindFirstFileExW + OneDrive CLOUD_ONLY safety, native parallel execution) for AI agents on Windows to map folders, find duplicates (BLAKE3), search, safely organize files with --simular dry-runs, and transform images (EXIF-aware), PDFs, tables (CSV/JSON/TSV/Markdown/HTML), documents and ZIP archives.
---

# Navaja-Blood CLI for AI Agents

Use `navaja-blood` when an agent needs blazing-fast local folder inspection (without hydrating OneDrive `CLOUD_ONLY` files), parallel file search, exact BLAKE3 duplicate detection, dry-run file moves, or pure-native image, PDF, table, document and ZIP transformations.

Exit code `0` = success, `1` = runtime error, `2` = invalid usage.

## Commands

```powershell
# Parallel single-pass folder x-ray (counts/bytes by family, cloud_only_files, top heaviest)
navaja-blood mapa "$env:USERPROFILE\Downloads" --top 15 --json

# 3-phase exact duplicate finder skipping OneDrive CLOUD_ONLY (size -> 4 KB prefix -> BLAKE3)
navaja-blood duplicados "$env:USERPROFILE\Downloads" --min-kb 10 --json

# Fast buffered listing & parallel work-stealing recursive search
navaja-blood ls "$env:USERPROFILE\Downloads"
navaja-blood buscar "C:\Proyectos" "*factura*.pdf"

# Collision-safe file organization (preview with --simular first!)
navaja-blood mover "a.pdf" "b.pdf" -d "C:\Archivo" --simular --json
navaja-blood mover "a.pdf" "b.pdf" -d "C:\Archivo" --json

# Native parallel image batch conversion (jpg, png, webp, bmp, qoi, gif)
navaja-blood convertir "foto1.png" "foto2.png" -a jpg -o "C:\Salida" --calidad 85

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
