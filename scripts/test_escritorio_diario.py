"""Prueba de integración D3D12 con Windows y Python 3, sin dependencias externas.

Envía mensajes a la ventana de la prueba. No mueve el puntero ni escribe en el
portapapeles. Necesita un escritorio capaz de mostrar 1160 x 720 puntos lógicos.
"""
import ctypes as c
import ctypes.wintypes as wt
import json
import os
from pathlib import Path
import socket
import struct
import subprocess
import tempfile
import time

EXE = Path(__file__).resolve().parents[1] / "ui_spike" / "navaja-blood-ui.exe"
user = c.windll.user32
kernel = c.windll.kernel32
user.PostMessageW.argtypes = [wt.HWND, wt.UINT, wt.WPARAM, wt.LPARAM]
user.GetDpiForWindow.argtypes = [wt.HWND]
kernel.GlobalAlloc.restype = kernel.GlobalLock.restype = wt.HANDLE
kernel.GlobalLock.argtypes = kernel.GlobalUnlock.argtypes = kernel.GlobalFree.argtypes = [wt.HANDLE]


def wait_for(predicate, label):
    end = time.monotonic() + 15
    while time.monotonic() < end:
        if predicate():
            return
        time.sleep(0.06)
    raise AssertionError(f"Tiempo agotado esperando {label}")


def drop(hwnd, paths):
    # DROPFILES seguido de rutas UTF-16 y un NUL adicional. El receptor libera el bloque.
    names = ("\0".join(str(p) for p in paths) + "\0\0").encode("utf-16le")
    data = struct.pack("<IiiII", 20, 40, 40, 0, 1) + names
    mem = kernel.GlobalAlloc(0x42, len(data))
    ptr = kernel.GlobalLock(mem)
    if not ptr:
        kernel.GlobalFree(mem)
        raise c.WinError()
    c.memmove(ptr, data, len(data))
    kernel.GlobalUnlock(mem)
    if not user.PostMessageW(hwnd, 0x233, mem, 0):
        kernel.GlobalFree(mem)
        raise c.WinError()


def run(home, files, test):
    log = home / "arranque.log"
    log.unlink(missing_ok=True)
    with socket.socket() as sock:
        sock.bind(("127.0.0.1", 0))
        port = sock.getsockname()[1]
    env = dict(os.environ, NAVAJA_HOME=str(home), NAVAJA_START_DIR=str(files),
               NAVAJA_IPC_PORT=str(port), NAVAJA_TIMING="1", NAVAJA_TRAY="0", NAVAJA_MUTED="1")
    app = subprocess.Popen([EXE], cwd=files, env=env)
    try:
        wait_for(lambda: log.exists() and "todo montado" in log.read_text(encoding="utf-8"), "el primer pintado")
        windows = []

        @c.WINFUNCTYPE(wt.BOOL, wt.HWND, wt.LPARAM)
        def collect(hwnd, _):
            pid = wt.DWORD()
            user.GetWindowThreadProcessId(hwnd, c.byref(pid))
            if pid.value == app.pid and user.IsWindowVisible(hwnd):
                windows.append(hwnd)
            return True

        user.EnumWindows(collect, 0)
        hwnd, = windows
        scale = user.GetDpiForWindow(hwnd) / 96
        area = wt.RECT()
        user.GetClientRect(hwnd, c.byref(area))
        assert abs(area.right / scale - 1160) <= 1 and abs(area.bottom / scale - 720) <= 1, area

        def click(x, y):
            point = round(x * scale) | (round(y * scale) << 16)
            for msg, flags in [(0x200, 0), (0x201, 1), (0x202, 0)]:
                if app.poll() is not None or not user.PostMessageW(hwnd, msg, flags, point):
                    raise AssertionError("La ventana de prueba se cerró antes de tiempo")
                time.sleep(0.06)

        time.sleep(0.3)
        test(hwnd, click)
        user.PostMessageW(hwnd, 0x10, 0, 0)
        assert app.wait(10) == 0
    finally:
        if app.poll() is None:
            app.terminate()
            app.wait(10)


def check(root):
    home = root / "perfil"
    files = root / "Área"
    home.mkdir()
    files.mkdir()
    book = home / "vistas.txt"
    good = files / "medición.csv"
    bad = files / "errores.jsonl"
    good.write_text("sep=;\nCódigo;Ciudad\n007;Málaga\n", encoding="utf-16")
    bad.write_text('{"n":1}\n{"n":', encoding="utf-8")

    def views(*lines):
        wait_for(lambda: book.exists() and book.read_text(encoding="utf-8").splitlines() == list(lines), lines)

    def pin(_, click):
        click(816, 144)  # candado (a la izquierda del icono de Mapa de espacio)
        views("001 *", f"001 {files}")
        click(668, 144)  # tamaño
        views("001 *", f"211 {files}")
        click(770, 144)  # carpetas primero
        views("001 *", f"210 {files}")

    def restart(hwnd, click):
        click(668, 144)
        views("001 *", f"200 {files}")
        click(816, 144)
        views("001 *")
        print("OK candado, reinicio y vista general", flush=True)
        drop(hwnd, [good, bad])
        time.sleep(0.6)
        click(1018, 685)  # convertir
        result = good.with_suffix(".json")
        wait_for(result.is_file, result)
        time.sleep(0.6)
        assert json.loads(result.read_bytes()) == [{"Código": "007", "Ciudad": "Málaga"}]
        before = result.stat().st_mtime_ns
        assert not bad.with_suffix(".json").exists()
        bad.write_text('{"n":1}\n{"n":2}\n', encoding="utf-8")
        click(1018, 647)  # reintentar
        wait_for(bad.with_suffix(".json").is_file, "la conversión del JSONL corregido")
        assert len(json.loads(bad.with_suffix(".json").read_bytes())) == 2
        assert result.stat().st_mtime_ns == before and not (files / "medición (1).json").exists()
        print("OK arrastre, CSV de Excel, JSONL y reintento sin repetir aciertos", flush=True)

    run(home, files, pin)
    run(home, files, restart)


if __name__ == "__main__":
    user.SetProcessDpiAwarenessContext(c.c_void_p(-4))
    with tempfile.TemporaryDirectory(prefix="nv-d3d-") as tmp:
        check(Path(tmp))
