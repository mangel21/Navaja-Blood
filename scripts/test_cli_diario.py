"""Regresiones en el sistema de archivos real. Solo usa la biblioteca estándar de Python."""

import csv
import json
from pathlib import Path
import subprocess
import tempfile
import zipfile
import zlib
import struct

EXE = Path(__file__).resolve().parents[1] / "navaja-blood.exe"


def png():
    def chunk(name, data):
        crc = zlib.crc32(name + data)
        return struct.pack(">I", len(data)) + name + data + struct.pack(">I", crc)

    header = struct.pack(">IIBBBBB", 1, 1, 8, 2, 0, 0, 0)
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", header)
            + chunk(b"IDAT", zlib.compress(b"\0\xff\0\0")) + chunk(b"IEND", b""))


def check(root):
    def run(*args, expected=0):
        proc = subprocess.run([EXE, "--json", *args], cwd=root, capture_output=True, timeout=30)
        assert proc.returncode == expected, (args, proc.returncode, proc.stdout, proc.stderr)
        return json.loads(proc.stdout)

    table = root / "señal.csv"
    before = "sep=;\r\nCódigo;Valor\r\n007;5 €\r\n".encode("utf-16")
    table.write_bytes(before)
    result = run("datos", table.name, "-a", "json", "-o", table, "--reemplazar")
    assert table.read_bytes() == before
    assert Path(result["dst"]).name == "señal (1).csv"
    assert json.loads((root / result["dst"]).read_bytes()) == [{"Código": "007", "Valor": "5 €"}]

    (root / "señal.jsonl").write_text('{"id":"007"}\n{"media":"2,5"}\n', encoding="utf-8")
    converted = run("datos", "señal.jsonl", "-a", "csv")
    with (root / converted["dst"]).open(encoding="utf-8", newline="") as stream:
        assert list(csv.reader(stream)) == [["id", "media"], ["007", ""], ["", "2,5"]]

    # Ambas entradas se llaman «señal». Solo la primera puede reemplazar el destino.
    out = root / "salida"
    out.mkdir()
    (out / "señal.tsv").write_bytes(b"previo")
    jobs = run("convertir", table.name, "señal.jsonl", "-a", "tsv", "-o", out, "--reemplazar")
    assert [Path(job["dst"]).name for job in jobs] == ["señal.tsv", "señal (1).tsv"]
    assert "5 €" in (out / "señal.tsv").read_text(encoding="utf-8")
    assert "2,5" in (out / "señal (1).tsv").read_text(encoding="utf-8")

    src = root / "lote"
    src.mkdir()
    (src / "foto.png").write_bytes(png())
    (src / "roto.png").write_bytes(b"roto")
    report = run("convertir", "lote/foto.png", "lote/roto.png", "-a", "jpg", expected=1)
    assert not report["ok"] and [item["ok"] for item in report["items"]] == [True, False]
    assert (root / report["items"][0]["dst"]).read_bytes().startswith(b"\xff\xd8")
    assert not (src / "roto.jpg").exists()

    old = src / "archivo.zip"
    old.write_bytes(b"previo")
    archive = run("zip", "crear", src.name, "-o", old)
    assert old.read_bytes() == b"previo"
    with zipfile.ZipFile(root / archive["dst"]) as z:
        assert z.testzip() is None
        assert sorted(z.namelist()) == ["lote/foto.jpg", "lote/foto.png", "lote/roto.png"]


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(prefix="nv-cli-") as work:
        check(Path(work))
    print("OK: UTF-16, JSONL, nombres, errores parciales y ZIP")
