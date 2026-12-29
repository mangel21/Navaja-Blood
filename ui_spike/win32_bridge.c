#define COBJMACROS
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <shellapi.h>
#include <ole2.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <dwmapi.h>
#include <roapi.h>
#include <winstring.h>
#include <shcore.h>
#include <windows.foundation.h>
#include <windows.storage.streams.h>
#include <windows.data.pdf.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_DROPS 128
#define MAX_PATH_UTF8 2048
#define WM_NAVAJA_TRAY (WM_APP + 42)
#define WM_NAVAJA_RESTORE (WM_APP + 43)
#define WM_NAVAJA_WAKE (WM_APP + 44)
#define NAVAJA_CLOUD_ONLY (0x00001000u | 0x00040000u | 0x00400000u)

static HWND g_hwnd = NULL;
static WNDPROC g_orig_proc = NULL;
static int g_tray_mode = 0;
static int g_tray_added = 0;
static int g_hidden_in_tray = 0;
static int g_close_requested = 0;
static int g_fullscreen = 0;
static int g_key_repeat = 0;
static int g_pinned = 0;
static int g_dropped_by_us = 0; /* 1 mientras dura un arrastre nuestro: su propia suelta se descarta */
static int g_caption_set = 0;
static BOOL g_caption_dark = TRUE;
static COLORREF g_caption_color = 0;
static LONG_PTR g_saved_style = 0;
static LONG_PTR g_saved_exstyle = 0;
static WINDOWPLACEMENT g_saved_placement;
static NOTIFYICONDATAW g_nid;

static char g_drop_queue[MAX_DROPS][MAX_PATH_UTF8];
static size_t g_drop_len[MAX_DROPS];
static size_t g_drop_head = 0;
static size_t g_drop_tail = 0;
static size_t g_drop_count = 0;

static char g_ipc_open_queue[32][MAX_PATH_UTF8];
static size_t g_ipc_open_len[32];
static size_t g_ipc_open_head = 0;
static size_t g_ipc_open_tail = 0;
static size_t g_ipc_open_count = 0;

static CRITICAL_SECTION g_lock;
static INIT_ONCE g_lock_once = INIT_ONCE_STATIC_INIT;

static BOOL CALLBACK init_lock_cb(PINIT_ONCE once, PVOID param, PVOID *ctx) {
    (void)once; (void)param; (void)ctx;
    InitializeCriticalSection(&g_lock);
    return TRUE;
}

static void ensure_lock(void) {
    InitOnceExecuteOnce(&g_lock_once, init_lock_cb, NULL, NULL);
}

static void media_pause_active(void);

static void push_drop_utf8(const char *s, size_t len) {
    if (!s || len == 0 || len >= MAX_PATH_UTF8) return;
    ensure_lock();
    EnterCriticalSection(&g_lock);
    if (g_drop_count < MAX_DROPS) {
        memcpy(g_drop_queue[g_drop_tail], s, len);
        g_drop_queue[g_drop_tail][len] = '\0';
        g_drop_len[g_drop_tail] = len;
        g_drop_tail = (g_drop_tail + 1) % MAX_DROPS;
        g_drop_count++;
    }
    LeaveCriticalSection(&g_lock);
}

static void push_ipc_open_utf8(const char *s, size_t len) {
    if (!s || len >= MAX_PATH_UTF8) return;
    ensure_lock();
    EnterCriticalSection(&g_lock);
    if (g_ipc_open_count < 32) {
        if (len > 0) memcpy(g_ipc_open_queue[g_ipc_open_tail], s, len);
        g_ipc_open_queue[g_ipc_open_tail][len] = '\0';
        g_ipc_open_len[g_ipc_open_tail] = len;
        g_ipc_open_tail = (g_ipc_open_tail + 1) % 32;
        g_ipc_open_count++;
    }
    LeaveCriticalSection(&g_lock);
}

static void restore_window_ui(HWND hwnd) {
    if (!hwnd) return;
    g_hidden_in_tray = 0;
    ShowWindow(hwnd, IsIconic(hwnd) ? SW_RESTORE : SW_SHOW);
    SetForegroundWindow(hwnd);
}

/* Despierta el bucle MsgWaitForMultipleObjectsEx desde hilos de fondo (video, audio, iconos). */
static void wake_ui(void) {
    HWND h = g_hwnd;
    if (h && IsWindow(h)) PostMessageW(h, WM_NAVAJA_WAKE, 0, 0);
}

/* Lo mismo para los hilos de Blood: el del Mapa de espacio avisa asi de que ha publicado. */
void navaja_win32_wake_ui(void) {
    wake_ui();
}

static BOOL CALLBACK find_thread_window_cb(HWND hwnd, LPARAM lparam) {
    wchar_t cls[128];
    if (GetClassNameW(hwnd, cls, 128) > 0) {
        if (wcsstr(cls, L"Blood") != NULL) {
            *(HWND *)lparam = hwnd;
            return FALSE;
        }
    }
    if (IsWindowVisible(hwnd)) {
        *(HWND *)lparam = hwnd;
        return FALSE;
    }
    return TRUE;
}

static void tray_install(HWND hwnd) {
    if (g_tray_added || !hwnd) return;
    ZeroMemory(&g_nid, sizeof(g_nid));
    g_nid.cbSize = sizeof(g_nid);
    g_nid.hWnd = hwnd;
    g_nid.uID = 1;
    g_nid.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
    g_nid.uCallbackMessage = WM_NAVAJA_TRAY;
    g_nid.hIcon = LoadIconW(NULL, MAKEINTRESOURCEW(32512));
    lstrcpynW(g_nid.szTip, L"Navaja (Blood D3D12)", 128);
    if (Shell_NotifyIconW(NIM_ADD, &g_nid)) {
        g_tray_added = 1;
    }
}

static void tray_remove(void) {
    if (!g_tray_added) return;
    Shell_NotifyIconW(NIM_DELETE, &g_nid);
    g_tray_added = 0;
}

/* Windows 10 no conoce el color de barra (35) y algunas versiones tampoco el modo oscuro (20): se ignora. */
static int32_t caption_apply(HWND hwnd) {
    int32_t accepted = 0;
    if (SUCCEEDED(DwmSetWindowAttribute(hwnd, 20, &g_caption_dark, sizeof(g_caption_dark)))) accepted |= 1;
    if (SUCCEEDED(DwmSetWindowAttribute(hwnd, 35, &g_caption_color, sizeof(g_caption_color)))) accepted |= 2;
    return accepted;
}

static LRESULT CALLBACK navaja_subclass_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_DROPFILES) {
        HDROP hdrop = (HDROP)wp;
        if (g_dropped_by_us) {
            DragFinish(hdrop);
            return 0;
        }
        UINT count = DragQueryFileW(hdrop, 0xFFFFFFFF, NULL, 0);
        for (UINT i = 0; i < count; i++) {
            UINT wlen = DragQueryFileW(hdrop, i, NULL, 0);
            if (wlen > 0 && wlen < 4096) {
                wchar_t *wbuf = (wchar_t *)malloc((size_t)(wlen + 1) * sizeof(wchar_t));
                if (wbuf) {
                    if (DragQueryFileW(hdrop, i, wbuf, wlen + 1) > 0) {
                        int u8len = WideCharToMultiByte(CP_UTF8, 0, wbuf, -1, NULL, 0, NULL, NULL);
                        if (u8len > 1 && u8len < MAX_PATH_UTF8) {
                            char u8[MAX_PATH_UTF8];
                            WideCharToMultiByte(CP_UTF8, 0, wbuf, -1, u8, u8len, NULL, NULL);
                            push_drop_utf8(u8, (size_t)(u8len - 1));
                        }
                    }
                    free(wbuf);
                }
            }
        }
        DragFinish(hdrop);
        return 0;
    }
    if (msg == WM_KEYDOWN) {
        g_key_repeat = (lp & 0x40000000) ? 1 : 0;
    } else if (msg == WM_KEYUP) {
        g_key_repeat = 0;
    }
    if (msg == WM_CLOSE) {
        if (g_tray_mode) {
            g_hidden_in_tray = 1;
            media_pause_active();
            ShowWindow(hwnd, SW_HIDE);
            return 0;
        }
        g_close_requested = 1;
    }
    if (msg == WM_NAVAJA_TRAY) {
        if (lp == WM_LBUTTONDBLCLK || lp == WM_LBUTTONUP) {
            restore_window_ui(hwnd);
        }
        return 0;
    }
    if (msg == WM_NAVAJA_RESTORE) {
        restore_window_ui(hwnd);
        return 0;
    }
    if (msg == WM_NAVAJA_WAKE) {
        return 0;
    }
    if (msg == WM_GETMINMAXINFO && !g_fullscreen) {
        LRESULT res = g_orig_proc ? CallWindowProcW(g_orig_proc, hwnd, msg, wp, lp) : DefWindowProcW(hwnd, msg, wp, lp);
        MINMAXINFO *mm = (MINMAXINFO *)lp;
        UINT dpi = GetDpiForWindow(hwnd);
        if (dpi < 96u) dpi = 96u;
        LONG min_w = (LONG)((640u * dpi) / 96u);
        LONG min_h = (LONG)((480u * dpi) / 96u);
        if (mm->ptMinTrackSize.x < min_w) mm->ptMinTrackSize.x = min_w;
        if (mm->ptMinTrackSize.y < min_h) mm->ptMinTrackSize.y = min_h;
        return res;
    }
    if (msg == WM_DESTROY) {
        tray_remove();
    }
    if (g_orig_proc) {
        LRESULT res = CallWindowProcW(g_orig_proc, hwnd, msg, wp, lp);
        /* Al cambiar el tema de Windows, la ventana recupera el modo oscuro de fabrica */
        if (msg == WM_SETTINGCHANGE && g_caption_set) caption_apply(hwnd);
        return res;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

uint64_t navaja_win32_attach(uint64_t raw_handle) {
    ensure_lock();
    HWND hwnd = (HWND)(uintptr_t)raw_handle;
    if (!hwnd || !IsWindow(hwnd)) {
        hwnd = NULL;
        EnumThreadWindows(GetCurrentThreadId(), find_thread_window_cb, (LPARAM)&hwnd);
    }
    if (!hwnd) return 0;
    g_hwnd = hwnd;
    DragAcceptFiles(hwnd, TRUE);
    if (!g_orig_proc) {
        g_orig_proc = (WNDPROC)SetWindowLongPtrW(hwnd, GWLP_WNDPROC, (LONG_PTR)navaja_subclass_proc);
    }
    return (uint64_t)(uintptr_t)hwnd;
}

uint64_t navaja_win32_current_hwnd(void) {
    return (uint64_t)(uintptr_t)g_hwnd;
}

int32_t navaja_win32_pop_drop(uint8_t *out, size_t cap) {
    if (!out || cap == 0) return 0;
    ensure_lock();
    int32_t res = 0;
    EnterCriticalSection(&g_lock);
    if (g_drop_count > 0) {
        size_t len = g_drop_len[g_drop_head];
        if (len > cap) len = cap;
        memcpy(out, g_drop_queue[g_drop_head], len);
        g_drop_head = (g_drop_head + 1) % MAX_DROPS;
        g_drop_count--;
        res = (int32_t)len;
    }
    LeaveCriticalSection(&g_lock);
    return res;
}

int32_t navaja_win32_pop_ipc_open(uint8_t *out, size_t cap) {
    if (!out || cap == 0) return -1;
    ensure_lock();
    int32_t res = -1;
    EnterCriticalSection(&g_lock);
    if (g_ipc_open_count > 0) {
        size_t len = g_ipc_open_len[g_ipc_open_head];
        if (len > cap) len = cap;
        if (len > 0) memcpy(out, g_ipc_open_queue[g_ipc_open_head], len);
        g_ipc_open_head = (g_ipc_open_head + 1) % 32;
        g_ipc_open_count--;
        res = (int32_t)len;
    }
    LeaveCriticalSection(&g_lock);
    return res;
}

/* Definidas en `src/win32_fs.c` del nucleo, que siempre se enlaza con la app. */
extern wchar_t *navaja_fs_extended_path(const uint8_t *path_utf8, size_t len);
extern int32_t navaja_fs_is_cloud_only(const uint8_t *path_utf8, size_t len);

int32_t navaja_win32_is_cloud_only(const uint8_t *path_utf8, size_t len) {
    return navaja_fs_is_cloud_only(path_utf8, len);
}

int32_t navaja_win32_set_tray_mode(int32_t enabled) {
    g_tray_mode = enabled ? 1 : 0;
    if (g_tray_mode && g_hwnd) {
        tray_install(g_hwnd);
    } else {
        tray_remove();
        g_hidden_in_tray = 0;
    }
    return g_tray_mode;
}

int32_t navaja_win32_hide_to_tray(void) {
    if (!g_hwnd) return 0;
    tray_install(g_hwnd);
    g_hidden_in_tray = 1;
    media_pause_active();
    ShowWindow(g_hwnd, SW_HIDE);
    return 1;
}

int32_t navaja_win32_restore_from_tray(void) {
    if (!g_hwnd) return 0;
    restore_window_ui(g_hwnd);
    return 1;
}

int32_t navaja_win32_is_hidden_in_tray(void) {
    return g_hidden_in_tray;
}

int32_t navaja_win32_close_requested(void) {
    return g_close_requested;
}

/* 1 mientras se mantiene pulsada una tecla (autorrepeticion): evita borrar fotos en cadena. */
int32_t navaja_win32_key_repeat(void) {
    return g_key_repeat;
}

int32_t navaja_win32_toggle_fullscreen(void) {
    if (!g_hwnd) return 0;
    if (!g_fullscreen) {
        g_saved_style = GetWindowLongPtrW(g_hwnd, GWL_STYLE);
        g_saved_exstyle = GetWindowLongPtrW(g_hwnd, GWL_EXSTYLE);
        g_saved_placement.length = sizeof(WINDOWPLACEMENT);
        GetWindowPlacement(g_hwnd, &g_saved_placement);
        MONITORINFO mi;
        mi.cbSize = sizeof(mi);
        if (GetMonitorInfoW(MonitorFromWindow(g_hwnd, MONITOR_DEFAULTTOPRIMARY), &mi)) {
            SetWindowLongPtrW(g_hwnd, GWL_STYLE, g_saved_style & ~WS_OVERLAPPEDWINDOW);
            SetWindowPos(
                g_hwnd,
                HWND_TOP,
                mi.rcMonitor.left,
                mi.rcMonitor.top,
                mi.rcMonitor.right - mi.rcMonitor.left,
                mi.rcMonitor.bottom - mi.rcMonitor.top,
                SWP_NOOWNERZORDER | SWP_FRAMECHANGED
            );
            g_fullscreen = 1;
        }
    } else {
        SetWindowLongPtrW(g_hwnd, GWL_STYLE, g_saved_style);
        SetWindowLongPtrW(g_hwnd, GWL_EXSTYLE, g_saved_exstyle);
        SetWindowPlacement(g_hwnd, &g_saved_placement);
        SetWindowPos(
            g_hwnd,
            NULL,
            0, 0, 0, 0,
            SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_FRAMECHANGED
        );
        g_fullscreen = 0;
        if (g_pinned) SetWindowPos(g_hwnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    }
    return g_fullscreen;
}

int32_t navaja_win32_is_fullscreen(void) {
    return g_fullscreen;
}

int32_t navaja_win32_spawn_viewer(const uint8_t *path_utf8, size_t len) {
    if (!path_utf8 || len == 0) return 0;
    wchar_t exe[2048];
    DWORD n = GetModuleFileNameW(NULL, exe, 2048);
    if (n == 0 || n >= 2048) return 0;

    int wlen = MultiByteToWideChar(CP_UTF8, 0, (const char *)path_utf8, (int)len, NULL, 0);
    if (wlen <= 0 || wlen >= 2048) return 0;
    wchar_t wpath[2048];
    MultiByteToWideChar(CP_UTF8, 0, (const char *)path_utf8, (int)len, wpath, wlen);
    wpath[wlen] = L'\0';

    wchar_t cmd[4608];
    lstrcpynW(cmd, L"\"", 4608);
    lstrcatW(cmd, exe);
    lstrcatW(cmd, L"\" --abrir \"");
    lstrcatW(cmd, wpath);
    lstrcatW(cmd, L"\"");

    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    ZeroMemory(&si, sizeof(si));
    si.cb = sizeof(si);
    ZeroMemory(&pi, sizeof(pi));
    if (!CreateProcessW(exe, cmd, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi)) {
        return 0;
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return (int32_t)pi.dwProcessId;
}

uint64_t navaja_win32_unix_us(void) {
    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    ULARGE_INTEGER uli;
    uli.LowPart = ft.dwLowDateTime;
    uli.HighPart = ft.dwHighDateTime;
    const uint64_t EPOCH_DIFF_100NS = 116444736000000000ULL;
    if (uli.QuadPart < EPOCH_DIFF_100NS) return 0;
    return (uli.QuadPart - EPOCH_DIFF_100NS) / 10ULL;
}

/* =========================================================================
 * Resolucion segura de binarios en PATH (nunca busca en el directorio actual)
 * ========================================================================= */

static int resolve_tool_from_path(const wchar_t *exe_name, wchar_t *out, DWORD cap) {
    if (!exe_name || !out || cap < 16) return 0;
    DWORD plen = GetEnvironmentVariableW(L"PATH", NULL, 0);
    if (plen == 0 || plen > 65536) return 0;
    wchar_t *path_env = (wchar_t *)malloc((size_t)(plen + 1) * sizeof(wchar_t));
    if (!path_env) return 0;
    DWORD got = GetEnvironmentVariableW(L"PATH", path_env, plen + 1);
    DWORD res = 0;
    if (got > 0 && got <= plen) {
        res = SearchPathW(path_env, exe_name, NULL, cap, out, NULL);
    }
    free(path_env);
    return (res > 0 && res < cap) ? 1 : 0;
}

static const wchar_t *get_ffmpeg_exe(void) {
    static wchar_t cached[2048];
    static LONG state = 0; /* 0=unset, 1=ok, -1=missing */
    if (state == 0) {
        state = resolve_tool_from_path(L"ffmpeg.exe", cached, 2048) ? 1 : -1;
    }
    return state == 1 ? cached : NULL;
}

static const wchar_t *get_ffprobe_exe(void) {
    static wchar_t cached[2048];
    static LONG state = 0;
    if (state == 0) {
        state = resolve_tool_from_path(L"ffprobe.exe", cached, 2048) ? 1 : -1;
    }
    return state == 1 ? cached : NULL;
}

/* =========================================================================
 * Inicio rapido / Instancia unica autenticada sobre loopback TCP (127.0.0.1)
 * ========================================================================= */

static SOCKET g_ipc_listen = INVALID_SOCKET;
static HANDLE g_ipc_thread = NULL;
static HANDLE g_ipc_mutex = NULL;
static volatile LONG g_ipc_stop = 0;
static char g_ipc_token[40] = {0};

static void ensure_winsock(void) {
    static int init = 0;
    if (!init) {
        WSADATA wsa;
        if (WSAStartup(MAKEWORD(2, 2), &wsa) == 0) init = 1;
    }
}

static void build_token_path(uint32_t port, wchar_t *out, size_t cap) {
    wchar_t base[1024];
    DWORD n = GetEnvironmentVariableW(L"NAVAJA_HOME", base, 1024);
    if (n > 0 && n < 1000) {
        _snwprintf_s(out, cap, _TRUNCATE, L"%ls\\ipc-blood-%u.token", base, port);
        return;
    }
    n = GetEnvironmentVariableW(L"LOCALAPPDATA", base, 1024);
    if (n > 0 && n < 980) {
        wchar_t dir[1024];
        _snwprintf_s(dir, 1024, _TRUNCATE, L"%ls\\Navaja", base);
        CreateDirectoryW(dir, NULL);
        _snwprintf_s(out, cap, _TRUNCATE, L"%ls\\ipc-blood-%u.token", dir, port);
        return;
    }
    _snwprintf_s(out, cap, _TRUNCATE, L"ipc-blood-%u.token", port);
}

static void generate_ipc_token(char *out, size_t cap) {
    LARGE_INTEGER qpc;
    QueryPerformanceCounter(&qpc);
    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    uint64_t a = (uint64_t)qpc.QuadPart ^ ((uint64_t)GetCurrentProcessId() << 32) ^ (uint64_t)ft.dwLowDateTime;
    uint64_t b = ((uint64_t)ft.dwHighDateTime << 32) ^ (uint64_t)(uintptr_t)&qpc ^ ((uint64_t)GetTickCount64() * 0x9e3779b97f4a7c15ULL);
    a ^= a >> 30; a *= 0xbf58476d1ce4e5b9ULL; a ^= a >> 27; a *= 0x94d049bb133111ebULL; a ^= a >> 31;
    b ^= b >> 30; b *= 0xbf58476d1ce4e5b9ULL; b ^= b >> 27; b *= 0x94d049bb133111ebULL; b ^= b >> 31;
    _snprintf_s(out, cap, _TRUNCATE, "%016llx%016llx", (unsigned long long)a, (unsigned long long)b);
}

static void write_ipc_token(uint32_t port, const char *token) {
    wchar_t path[1200];
    build_token_path(port, path, 1200);
    HANDLE h = CreateFileW(path, GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h != INVALID_HANDLE_VALUE) {
        DWORD written = 0;
        WriteFile(h, token, (DWORD)strlen(token), &written, NULL);
        CloseHandle(h);
    }
}

static int read_ipc_token(uint32_t port, char *out, size_t cap) {
    wchar_t path[1200];
    build_token_path(port, path, 1200);
    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return 0;
    DWORD got = 0;
    BOOL ok = ReadFile(h, out, (DWORD)(cap - 1), &got, NULL);
    CloseHandle(h);
    if (!ok || got < 16) return 0;
    while (got > 0 && (out[got - 1] == '\r' || out[got - 1] == '\n' || out[got - 1] == ' ')) got--;
    out[got] = '\0';
    return got >= 16 ? 1 : 0;
}

static void set_socket_timeouts(SOCKET s, DWORD ms) {
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (const char *)&ms, sizeof(ms));
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, (const char *)&ms, sizeof(ms));
    BOOL nodelay = TRUE;
    setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (const char *)&nodelay, sizeof(nodelay));
}

static int recv_line(SOCKET s, char *buf, int cap) {
    int total = 0;
    while (total < cap - 1) {
        int n = recv(s, buf + total, cap - 1 - total, 0);
        if (n <= 0) break;
        total += n;
        if (memchr(buf + total - n, '\n', (size_t)n) != NULL) break;
    }
    buf[total] = '\0';
    return total;
}

int32_t navaja_win32_try_handover(uint32_t port, const uint8_t *path_utf8, size_t len) {
    if (port == 0 || port > 65535) return 0;

    /* Comprobacion instantanea (<0,05 ms) con mutex con nombre: evita retardos en arranques frios */
    wchar_t mname[96];
    _snwprintf_s(mname, 96, _TRUNCATE, L"Local\\NavajaBloodResident-%u", port);
    HANDLE hm = OpenMutexW(SYNCHRONIZE, FALSE, mname);
    if (!hm) return 0;
    CloseHandle(hm);

    char expected_tok[40];
    if (!read_ipc_token(port, expected_tok, sizeof(expected_tok))) return 0;

    ensure_winsock();
    struct sockaddr_in addr;
    ZeroMemory(&addr, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = htons((u_short)port);

    SOCKET cli = socket(AF_INET, SOCK_STREAM, 0);
    if (cli == INVALID_SOCKET) return 0;
    u_long nb = 1;
    ioctlsocket(cli, FIONBIO, &nb);
    int rc = connect(cli, (struct sockaddr *)&addr, sizeof(addr));
    if (rc == SOCKET_ERROR) {
        if (WSAGetLastError() != WSAEWOULDBLOCK) {
            closesocket(cli);
            return 0;
        }
        fd_set wset;
        FD_ZERO(&wset);
        FD_SET(cli, &wset);
        struct timeval tv;
        tv.tv_sec = 0;
        tv.tv_usec = 150000;
        if (select(0, NULL, &wset, NULL, &tv) <= 0) {
            closesocket(cli);
            return 0;
        }
    }
    nb = 0;
    ioctlsocket(cli, FIONBIO, &nb);
    set_socket_timeouts(cli, 300);

    /* Verificar saludo y token del servidor antes de enviar la ruta */
    char banner[160];
    int blen = recv_line(cli, banner, sizeof(banner));
    if (blen <= 0 || strncmp(banner, "Navaja-Blood/2 ", 15) != 0) {
        closesocket(cli);
        return 0;
    }
    unsigned long srv_pid = 0;
    char srv_tok[64] = {0};
    if (sscanf_s(banner + 15, "%lu %63s", &srv_pid, srv_tok, (unsigned)sizeof(srv_tok)) != 2 ||
        strcmp(srv_tok, expected_tok) != 0) {
        closesocket(cli);
        return 0;
    }
    if (srv_pid > 0) {
        AllowSetForegroundWindow((DWORD)srv_pid);
    }

    char out[MAX_PATH_UTF8 + 64];
    int olen = _snprintf_s(
        out, sizeof(out), _TRUNCATE, "%s\t%.*s\n",
        expected_tok,
        (int)(path_utf8 && len < MAX_PATH_UTF8 ? len : 0),
        path_utf8 ? (const char *)path_utf8 : ""
    );
    if (olen <= 0 || send(cli, out, olen, 0) != olen) {
        closesocket(cli);
        return 0;
    }

    char ack[16];
    int alen = recv_line(cli, ack, sizeof(ack));
    closesocket(cli);
    return (alen >= 3 && strncmp(ack, "OK\n", 3) == 0) ? 1 : 0;
}

static DWORD WINAPI ipc_server_thread(LPVOID param) {
    (void)param;
    while (!g_ipc_stop && g_ipc_listen != INVALID_SOCKET) {
        fd_set rset;
        FD_ZERO(&rset);
        FD_SET(g_ipc_listen, &rset);
        struct timeval tv;
        tv.tv_sec = 0;
        tv.tv_usec = 100000;
        int sel = select(0, &rset, NULL, NULL, &tv);
        if (sel <= 0) continue;
        SOCKET cli = accept(g_ipc_listen, NULL, NULL);
        if (cli == INVALID_SOCKET) continue;
        set_socket_timeouts(cli, 300);

        char banner[128];
        int blen = _snprintf_s(
            banner, sizeof(banner), _TRUNCATE,
            "Navaja-Blood/2 %lu %s\n",
            (unsigned long)GetCurrentProcessId(),
            g_ipc_token
        );
        if (blen <= 0 || send(cli, banner, blen, 0) != blen) {
            closesocket(cli);
            continue;
        }

        char buf[MAX_PATH_UTF8 + 64];
        int total = recv_line(cli, buf, sizeof(buf));
        while (total > 0 && (buf[total - 1] == '\n' || buf[total - 1] == '\r')) total--;
        buf[total] = '\0';

        char *tab = strchr(buf, '\t');
        if (!tab) {
            closesocket(cli);
            continue;
        }
        *tab = '\0';
        if (strcmp(buf, g_ipc_token) != 0) {
            closesocket(cli);
            continue;
        }
        const char *payload = tab + 1;
        size_t plen = strlen(payload);
        push_ipc_open_utf8(payload, plen);
        send(cli, "OK\n", 3, 0);
        closesocket(cli);

        /* Solo PostMessageW desde hilo secundario (sin ShowWindow cruzado) */
        if (g_hwnd) {
            PostMessageW(g_hwnd, WM_NAVAJA_RESTORE, 0, 0);
        }
    }
    return 0;
}

int32_t navaja_win32_start_ipc_server(uint32_t port) {
    if (port == 0 || port > 65535 || g_ipc_listen != INVALID_SOCKET) return 0;
    ensure_winsock();
    SOCKET srv = socket(AF_INET, SOCK_STREAM, 0);
    if (srv == INVALID_SOCKET) return 0;
    struct sockaddr_in addr;
    ZeroMemory(&addr, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = htons((u_short)port);
    if (bind(srv, (struct sockaddr *)&addr, sizeof(addr)) != 0 || listen(srv, 8) != 0) {
        closesocket(srv);
        return 0;
    }

    generate_ipc_token(g_ipc_token, sizeof(g_ipc_token));
    write_ipc_token(port, g_ipc_token);
    wchar_t mname[96];
    _snwprintf_s(mname, 96, _TRUNCATE, L"Local\\NavajaBloodResident-%u", port);
    g_ipc_mutex = CreateMutexW(NULL, FALSE, mname);

    g_ipc_stop = 0;
    g_ipc_listen = srv;
    g_ipc_thread = CreateThread(NULL, 0, ipc_server_thread, NULL, 0, NULL);
    return 1;
}

void navaja_win32_stop_ipc_server(void) {
    g_ipc_stop = 1;
    if (g_ipc_listen != INVALID_SOCKET) {
        closesocket(g_ipc_listen);
        g_ipc_listen = INVALID_SOCKET;
    }
    if (g_ipc_thread) {
        WaitForSingleObject(g_ipc_thread, 500);
        CloseHandle(g_ipc_thread);
        g_ipc_thread = NULL;
    }
    if (g_ipc_mutex) {
        CloseHandle(g_ipc_mutex);
        g_ipc_mutex = NULL;
    }
}

/* =========================================================================
 * Motor multimedia nativo (cero reproductores externos):
 *   - Audio: IMFSourceReader (PCM) + WASAPI compartido. Su IAudioClock es el reloj maestro.
 *   - Video: IMFSourceReader (RGB32) sincronizado con ese reloj, o con QPC si no hay audio.
 *   - Fallback solo de imagen: ffmpeg RGBA por tuberia (HEVC sin extension MS, MKV, WebM).
 * Cada sesion lleva contador de referencias: cerrar nunca espera en el hilo de interfaz.
 * ========================================================================= */

#define AUDIO_PEAKS 240
#define AUDIO_BUFFER_100NS 1200000LL
#define AUDIO_SPARSE_PEAKS_100NS (15LL * 60LL * 10000000LL)
#define AUDIO_OPENING 0
#define AUDIO_READY 1
#define AUDIO_FAILED 2

static const GUID kClsidMMDeviceEnumerator = {0xBCDE0395, 0xE52F, 0x467C, {0x8E, 0x3D, 0xC4, 0x57, 0x92, 0x91, 0x69, 0x2E}};
static const GUID kIidIMMDeviceEnumerator = {0xA95664D2, 0x9614, 0x4F35, {0xA7, 0x46, 0xDE, 0x8D, 0xB6, 0x36, 0x17, 0xE6}};
static const GUID kIidIAudioClient = {0x1CB9AD4C, 0xDBFA, 0x4C32, {0xB1, 0x78, 0xC2, 0xF5, 0x68, 0xA7, 0x03, 0xB2}};
static const GUID kIidIAudioRenderClient = {0xF294ACFC, 0x3146, 0x4483, {0xA7, 0xBF, 0xAD, 0xDC, 0xA7, 0xC2, 0x60, 0xE2}};
static const GUID kIidIAudioClock = {0xCD63314F, 0x3FBA, 0x4A1B, {0x81, 0x2C, 0xEF, 0x96, 0x35, 0x87, 0x28, 0xE7}};

typedef struct AudioSession {
    volatile LONG refs;
    volatile LONG stop;
    volatile LONG paused;
    volatile LONG state;
    volatile LONG eof;
    volatile LONG gain_pct;
    volatile LONG seek_gen;
    volatile LONG done_gen;
    volatile LONG64 seek_ms;
    volatile LONG64 duration_ms;
    volatile LONG rate;
    volatile LONG channels;
    volatile LONG peaks_ready;
    CRITICAL_SECTION clk_lock;
    LONGLONG clk_pos;
    LONGLONG clk_qpc;
    int clk_running;
    HANDLE wake_ev;
    uint16_t peaks[AUDIO_PEAKS];
    wchar_t path[2048];
} AudioSession;

typedef struct VideoSession {
    volatile LONG refs;
    volatile LONG stop;
    volatile LONG paused;
    volatile LONG seek_gen;
    volatile LONG done_gen;
    volatile LONG64 seek_ms;
    HANDLE wake_ev;
    HANDLE job;
    AudioSession *aud; /* protegido por g_media_lock */
    wchar_t path[2048];
    uint32_t max_w;
    uint32_t max_h;
    uint32_t fps_num;
    uint32_t fps_den;
} VideoSession;

static CRITICAL_SECTION g_media_lock;
static INIT_ONCE g_media_lock_once = INIT_ONCE_STATIC_INIT;
static volatile LONG g_media_threads = 0;
static AudioSession *g_active_audio = NULL;
static VideoSession *g_active_session = NULL;
static uint8_t *g_vid_front = NULL;
static size_t g_vid_frame_bytes = 0;
static uint32_t g_vid_w = 0;
static uint32_t g_vid_h = 0;
static uint64_t g_vid_seq = 0;
static uint64_t g_vid_last_polled = 0;
static int g_vid_is_hevc = 0;
static int g_vid_non_blank = 0;
static int g_vid_eof = 0;
static uint64_t g_vid_duration_ms = 0;
static uint64_t g_vid_pos_ms = 0;
static char g_vid_codec[32] = {0};

static BOOL CALLBACK init_media_lock_cb(PINIT_ONCE once, PVOID param, PVOID *ctx) {
    (void)once; (void)param; (void)ctx;
    InitializeCriticalSection(&g_media_lock);
    return TRUE;
}

static void ensure_media_lock(void) {
    InitOnceExecuteOnce(&g_media_lock_once, init_media_lock_cb, NULL, NULL);
}

static LONGLONG now_100ns(void) {
    static LONGLONG freq = 0;
    LARGE_INTEGER q;
    if (freq == 0) {
        LARGE_INTEGER f;
        QueryPerformanceFrequency(&f);
        freq = f.QuadPart;
    }
    QueryPerformanceCounter(&q);
    return (q.QuadPart / freq) * 10000000LL + (q.QuadPart % freq) * 10000000LL / freq;
}

/* Media Foundation pierde handles si se reinicia tras abrir un formato sin codec: el primer hilo
 * toma una referencia extra que solo se suelta al salir. */
static volatile LONG g_mf_kept = 0;

static int media_mf_startup(void) {
    if (FAILED(MFStartup(MF_VERSION, MFSTARTUP_NOSOCKET))) return 0;
    if (InterlockedExchange(&g_mf_kept, 1) == 0) MFStartup(MF_VERSION, MFSTARTUP_NOSOCKET);
    return 1;
}

static int start_media_thread(LPTHREAD_START_ROUTINE fn, void *param, int priority) {
    InterlockedIncrement(&g_media_threads);
    HANDLE th = CreateThread(NULL, 0, fn, param, 0, NULL);
    if (!th) {
        InterlockedDecrement(&g_media_threads);
        return 0;
    }
    if (priority != THREAD_PRIORITY_NORMAL) SetThreadPriority(th, priority);
    CloseHandle(th);
    return 1;
}

static int copy_utf8_path(const uint8_t *path_utf8, size_t len, wchar_t *out, int cap) {
    if (!path_utf8 || len == 0 || len > 0x7FFF) return 0;
    int wlen = MultiByteToWideChar(CP_UTF8, 0, (const char *)path_utf8, (int)len, NULL, 0);
    if (wlen <= 0 || wlen >= cap) return 0;
    MultiByteToWideChar(CP_UTF8, 0, (const char *)path_utf8, (int)len, out, wlen);
    out[wlen] = L'\0';
    return 1;
}

static LONGLONG reader_duration_100ns(IMFSourceReader *reader) {
    PROPVARIANT pv;
    PropVariantInit(&pv);
    LONGLONG dur = 0;
    if (SUCCEEDED(IMFSourceReader_GetPresentationAttribute(reader, (DWORD)MF_SOURCE_READER_MEDIASOURCE, &MF_PD_DURATION, &pv))) {
        if (pv.vt == VT_UI8) dur = (LONGLONG)pv.uhVal.QuadPart;
    }
    PropVariantClear(&pv);
    return dur;
}

static HRESULT reader_seek_100ns(IMFSourceReader *reader, LONGLONG pos) {
    PROPVARIANT pv;
    PropVariantInit(&pv);
    pv.vt = VT_I8;
    pv.hVal.QuadPart = pos < 0 ? 0 : pos;
    return IMFSourceReader_SetCurrentPosition(reader, &GUID_NULL, &pv);
}

/* ---------------------------------------------------------------- Audio */

static AudioSession *audio_addref(AudioSession *a) {
    if (a) InterlockedIncrement(&a->refs);
    return a;
}

static void audio_release(AudioSession *a) {
    if (a && InterlockedDecrement(&a->refs) == 0) {
        if (a->wake_ev) CloseHandle(a->wake_ev);
        DeleteCriticalSection(&a->clk_lock);
        free(a);
    }
}

static void audio_clock_set(AudioSession *a, LONGLONG pos, int running) {
    EnterCriticalSection(&a->clk_lock);
    a->clk_pos = pos;
    a->clk_qpc = now_100ns();
    a->clk_running = running;
    LeaveCriticalSection(&a->clk_lock);
}

static LONGLONG audio_position(AudioSession *a) {
    EnterCriticalSection(&a->clk_lock);
    LONGLONG pos = a->clk_pos;
    if (a->clk_running) {
        LONGLONG extra = now_100ns() - a->clk_qpc;
        if (extra > 500000LL) extra = 500000LL;
        if (extra > 0) pos += extra;
    }
    LeaveCriticalSection(&a->clk_lock);
    return pos;
}

static int audio_is_pending(AudioSession *a) {
    return a->state == AUDIO_OPENING || (a->state == AUDIO_READY && a->seek_gen != a->done_gen);
}

static int audio_drives_clock(AudioSession *a) {
    return a->state == AUDIO_READY && a->seek_gen == a->done_gen && !a->eof;
}

static void audio_request_seek(AudioSession *a, uint64_t ms) {
    InterlockedExchange64(&a->seek_ms, (LONG64)ms);
    InterlockedExchange(&a->eof, 0);
    InterlockedIncrement(&a->seek_gen);
    SetEvent(a->wake_ev);
}

static void audio_request_pause(AudioSession *a, int paused) {
    InterlockedExchange(&a->paused, paused ? 1 : 0);
    SetEvent(a->wake_ev);
}

static void audio_request_stop(AudioSession *a) {
    InterlockedExchange(&a->stop, 1);
    SetEvent(a->wake_ev);
}

typedef struct PcmReader {
    IMFSourceReader *reader;
    DWORD rate;
    WORD channels;
    WORD bits;
    int is_float;
    DWORD mask;
    LONGLONG duration;
    float *buf;
    size_t cap;
} PcmReader;

static int pcm_read_format(PcmReader *p) {
    IMFMediaType *mt = NULL;
    if (FAILED(IMFSourceReader_GetCurrentMediaType(p->reader, (DWORD)MF_SOURCE_READER_FIRST_AUDIO_STREAM, &mt)) || !mt) return 0;
    GUID sub = {0};
    UINT32 rate = 0, ch = 0, bits = 0, mask = 0;
    IMFMediaType_GetGUID(mt, &MF_MT_SUBTYPE, &sub);
    IMFMediaType_GetUINT32(mt, &MF_MT_AUDIO_SAMPLES_PER_SECOND, &rate);
    IMFMediaType_GetUINT32(mt, &MF_MT_AUDIO_NUM_CHANNELS, &ch);
    IMFMediaType_GetUINT32(mt, &MF_MT_AUDIO_BITS_PER_SAMPLE, &bits);
    IMFMediaType_GetUINT32(mt, &MF_MT_AUDIO_CHANNEL_MASK, &mask);
    IMFMediaType_Release(mt);
    p->is_float = IsEqualGUID(&sub, &MFAudioFormat_Float);
    if (!p->is_float && !IsEqualGUID(&sub, &MFAudioFormat_PCM)) return 0;
    if (p->is_float && bits != 32) return 0;
    if (bits != 8 && bits != 16 && bits != 24 && bits != 32) return 0;
    if (rate < 1000 || rate > 768000 || ch == 0 || ch > 8) return 0;
    p->rate = rate;
    p->channels = (WORD)ch;
    p->bits = (WORD)bits;
    p->mask = mask;
    return 1;
}

static int pcm_open(PcmReader *p, const wchar_t *path) {
    ZeroMemory(p, sizeof(*p));
    if (FAILED(MFCreateSourceReaderFromURL(path, NULL, &p->reader)) || !p->reader) return 0;
    IMFSourceReader_SetStreamSelection(p->reader, (DWORD)MF_SOURCE_READER_ALL_STREAMS, FALSE);
    if (FAILED(IMFSourceReader_SetStreamSelection(p->reader, (DWORD)MF_SOURCE_READER_FIRST_AUDIO_STREAM, TRUE))) return 0;
    const GUID *subtypes[2] = {&MFAudioFormat_Float, &MFAudioFormat_PCM};
    for (int i = 0; i < 2; i++) {
        IMFMediaType *mt = NULL;
        if (FAILED(MFCreateMediaType(&mt))) return 0;
        IMFMediaType_SetGUID(mt, &MF_MT_MAJOR_TYPE, &MFMediaType_Audio);
        IMFMediaType_SetGUID(mt, &MF_MT_SUBTYPE, subtypes[i]);
        HRESULT hr = IMFSourceReader_SetCurrentMediaType(p->reader, (DWORD)MF_SOURCE_READER_FIRST_AUDIO_STREAM, NULL, mt);
        IMFMediaType_Release(mt);
        if (SUCCEEDED(hr) && pcm_read_format(p)) {
            p->duration = reader_duration_100ns(p->reader);
            return 1;
        }
    }
    return 0;
}

static void pcm_close(PcmReader *p) {
    if (p->reader) IMFSourceReader_Release(p->reader);
    free(p->buf);
    ZeroMemory(p, sizeof(*p));
}

/* Devuelve fotogramas PCM en p->buf (0 si aun no hay), -1 al acabar y -2 si cambio el formato. */
static int pcm_read(PcmReader *p, LONGLONG *ts) {
    DWORD flags = 0;
    IMFSample *sample = NULL;
    HRESULT hr = IMFSourceReader_ReadSample(p->reader, (DWORD)MF_SOURCE_READER_FIRST_AUDIO_STREAM, 0, NULL, &flags, ts, &sample);
    if (FAILED(hr) || (flags & (MF_SOURCE_READERF_ENDOFSTREAM | MF_SOURCE_READERF_ERROR))) {
        if (sample) IMFSample_Release(sample);
        return -1;
    }
    int result = 0;
    if (flags & MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED) {
        DWORD old_rate = p->rate;
        WORD old_ch = p->channels;
        if (!pcm_read_format(p)) {
            if (sample) IMFSample_Release(sample);
            return -1;
        }
        if (p->rate != old_rate || p->channels != old_ch) result = -2;
    }
    if (!sample) return result;
    IMFMediaBuffer *mb = NULL;
    if (result == 0 && SUCCEEDED(IMFSample_ConvertToContiguousBuffer(sample, &mb)) && mb) {
        BYTE *src = NULL;
        DWORD len = 0;
        if (SUCCEEDED(IMFMediaBuffer_Lock(mb, &src, NULL, &len))) {
            size_t bytes = p->bits / 8u;
            size_t frames = len / (bytes * p->channels);
            size_t n = frames * p->channels;
            if (n > p->cap) {
                float *next = (float *)realloc(p->buf, n * sizeof(float));
                if (next) {
                    p->buf = next;
                    p->cap = n;
                } else {
                    n = 0;
                    frames = 0;
                }
            }
            if (p->is_float) {
                if (n) memcpy(p->buf, src, n * sizeof(float));
            } else if (bytes == 2) {
                for (size_t i = 0; i < n; i++) p->buf[i] = (float)((const int16_t *)src)[i] / 32768.0f;
            } else if (bytes == 4) {
                for (size_t i = 0; i < n; i++) p->buf[i] = (float)((double)((const int32_t *)src)[i] / 2147483648.0);
            } else if (bytes == 3) {
                for (size_t i = 0; i < n; i++) {
                    const uint8_t *b = src + i * 3;
                    int32_t v = (int32_t)(((uint32_t)b[0] << 8) | ((uint32_t)b[1] << 16) | ((uint32_t)b[2] << 24));
                    p->buf[i] = (float)((double)v / 2147483648.0);
                }
            } else {
                for (size_t i = 0; i < n; i++) p->buf[i] = ((float)src[i] - 128.0f) / 128.0f;
            }
            IMFMediaBuffer_Unlock(mb);
            result = (int)frames;
        }
    }
    if (mb) IMFMediaBuffer_Release(mb);
    IMFSample_Release(sample);
    return result;
}

typedef struct WasapiOut {
    IAudioClient *client;
    IAudioRenderClient *render;
    IAudioClock *clock;
    UINT32 frames;
    UINT64 freq;
    int started;
} WasapiOut;

static void wasapi_close(WasapiOut *o) {
    if (o->client && o->started) IAudioClient_Stop(o->client);
    if (o->clock) IAudioClock_Release(o->clock);
    if (o->render) IAudioRenderClient_Release(o->render);
    if (o->client) IAudioClient_Release(o->client);
    ZeroMemory(o, sizeof(*o));
}

static int wasapi_open(WasapiOut *o, const PcmReader *p) {
    ZeroMemory(o, sizeof(*o));
    IMMDeviceEnumerator *en = NULL;
    IMMDevice *dev = NULL;
    HRESULT hr = CoCreateInstance(&kClsidMMDeviceEnumerator, NULL, CLSCTX_ALL, &kIidIMMDeviceEnumerator, (void **)&en);
    if (SUCCEEDED(hr)) hr = IMMDeviceEnumerator_GetDefaultAudioEndpoint(en, eRender, eMultimedia, &dev);
    if (SUCCEEDED(hr)) hr = IMMDevice_Activate(dev, &kIidIAudioClient, CLSCTX_ALL, NULL, (void **)&o->client);
    if (SUCCEEDED(hr)) {
        static const DWORD masks[9] = {0, 0x4, 0x3, 0x7, 0x33, 0x37, 0x3F, 0x13F, 0x63F};
        WAVEFORMATEXTENSIBLE wf;
        ZeroMemory(&wf, sizeof(wf));
        wf.Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
        wf.Format.nChannels = p->channels;
        wf.Format.nSamplesPerSec = p->rate;
        wf.Format.wBitsPerSample = 32;
        wf.Format.nBlockAlign = (WORD)(p->channels * 4);
        wf.Format.nAvgBytesPerSec = p->rate * wf.Format.nBlockAlign;
        wf.Format.cbSize = sizeof(wf) - sizeof(WAVEFORMATEX);
        wf.Samples.wValidBitsPerSample = 32;
        wf.dwChannelMask = p->mask ? p->mask : masks[p->channels];
        wf.SubFormat = MFAudioFormat_Float;
        hr = IAudioClient_Initialize(
            o->client, AUDCLNT_SHAREMODE_SHARED,
            AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY,
            AUDIO_BUFFER_100NS, 0, &wf.Format, NULL
        );
    }
    if (SUCCEEDED(hr)) hr = IAudioClient_GetBufferSize(o->client, &o->frames);
    if (SUCCEEDED(hr)) hr = IAudioClient_GetService(o->client, &kIidIAudioRenderClient, (void **)&o->render);
    if (SUCCEEDED(hr)) hr = IAudioClient_GetService(o->client, &kIidIAudioClock, (void **)&o->clock);
    if (SUCCEEDED(hr)) hr = IAudioClock_GetFrequency(o->clock, &o->freq);
    if (dev) IMMDevice_Release(dev);
    if (en) IMMDeviceEnumerator_Release(en);
    if (FAILED(hr) || o->freq == 0 || o->frames == 0) {
        wasapi_close(o);
        return 0;
    }
    return 1;
}

static void wasapi_pause(WasapiOut *o) {
    if (o->started) {
        IAudioClient_Stop(o->client);
        o->started = 0;
    }
}

static LONGLONG wasapi_played_100ns(WasapiOut *o) {
    UINT64 pos = 0;
    if (!o->clock || FAILED(IAudioClock_GetPosition(o->clock, &pos, NULL))) return 0;
    return (LONGLONG)((double)pos * 10000000.0 / (double)o->freq);
}

/* Reintenta el dispositivo por defecto (auriculares desenchufados, cambio de salida...). */
static int wasapi_reopen(AudioSession *a, WasapiOut *o, const PcmReader *p) {
    wasapi_close(o);
    for (int i = 0; i < 8 && !a->stop; i++) {
        if (wasapi_open(o, p)) return 1;
        WaitForSingleObject(a->wake_ev, 200);
    }
    return 0;
}

static void audio_play_loop(AudioSession *a, PcmReader *p, WasapiOut *o) {
    LONG gen_done = 0;
    LONGLONG base = 0;      /* instante del primer fotograma escrito desde el ultimo Reset */
    LONGLONG skip_to = 0;   /* se descarta todo lo anterior a este instante */
    int have_base = 0;
    int src_eof = 0;
    int format_changes = 0;
    size_t pend_at = 0, pend_n = 0;
    float gain = (float)a->gain_pct / 100.0f;

    while (!a->stop) {
        LONG gen = a->seek_gen;
        int reposition = gen != gen_done;
        LONGLONG target = reposition ? a->seek_ms * 10000LL : 0;
        int lost = 0;

        if (!reposition && a->paused) {
            if (o->started) {
                wasapi_pause(o);
                audio_clock_set(a, base + wasapi_played_100ns(o), 0);
            }
            WaitForSingleObject(a->wake_ev, 200);
            continue;
        }
        if (!reposition && a->eof) {
            WaitForSingleObject(a->wake_ev, 200);
            continue;
        }

        if (!reposition && pend_n == 0 && !src_eof) {
            LONGLONG ts = 0;
            int n = pcm_read(p, &ts);
            if (n == -1) {
                src_eof = 1;
            } else if (n == -2) {
                if (++format_changes > 8) src_eof = 1;
                else lost = 1;
            } else if (n > 0) {
                pend_at = 0;
                pend_n = (size_t)n;
                if (ts < skip_to) {
                    size_t drop = (size_t)(((skip_to - ts) * (LONGLONG)p->rate) / 10000000LL);
                    if (drop > pend_n) drop = pend_n;
                    pend_at = drop;
                    pend_n -= drop;
                    ts = skip_to;
                }
                if (pend_n == 0) continue;
                if (!have_base) {
                    base = ts;
                    have_base = 1;
                    audio_clock_set(a, base, 0);
                }
            } else {
                continue;
            }
        }

        UINT32 pad = 0;
        if (!reposition && !lost) {
            if (FAILED(IAudioClient_GetCurrentPadding(o->client, &pad))) {
                lost = 1;
            } else {
                UINT32 room = o->frames > pad ? o->frames - pad : 0;
                UINT32 n = pend_n < room ? (UINT32)pend_n : room;
                if (n > 0) {
                    BYTE *dst = NULL;
                    if (FAILED(IAudioRenderClient_GetBuffer(o->render, n, &dst))) {
                        lost = 1;
                    } else {
                        const float *src = p->buf + pend_at * p->channels;
                        float *out = (float *)dst;
                        float want = (float)a->gain_pct / 100.0f;
                        want *= want;
                        for (UINT32 i = 0; i < n; i++) {
                            gain += (want - gain) * 0.004f;
                            for (WORD c = 0; c < p->channels; c++) *out++ = *src++ * gain;
                        }
                        IAudioRenderClient_ReleaseBuffer(o->render, n, 0);
                        pend_at += n;
                        pend_n -= n;
                        pad += n;
                    }
                }
            }
        }

        if (lost) {
            target = audio_position(a);
            InterlockedExchange(&a->state, AUDIO_OPENING);
            if (!wasapi_reopen(a, o, p)) return;
            InterlockedExchange(&a->rate, (LONG)p->rate);
            InterlockedExchange(&a->channels, (LONG)p->channels);
            if (gen == a->seek_gen) reposition = 1;
        }

        if (reposition) {
            wasapi_pause(o);
            IAudioClient_Reset(o->client);
            if (p->duration > 0 && target > p->duration) target = p->duration;
            reader_seek_100ns(p->reader, target);
            pend_n = 0;
            src_eof = 0;
            have_base = 0;
            base = target;
            skip_to = target;
            audio_clock_set(a, target, 0);
            gen_done = gen;
            InterlockedExchange(&a->eof, 0);
            InterlockedExchange(&a->done_gen, gen);
            InterlockedExchange(&a->state, AUDIO_READY);
            continue;
        }

        if (!o->started && pad > 0 && (pad >= o->frames / 2 || src_eof)) {
            if (FAILED(IAudioClient_Start(o->client))) {
                WaitForSingleObject(a->wake_ev, 50);
                continue;
            }
            o->started = 1;
        }
        if (o->started) audio_clock_set(a, base + wasapi_played_100ns(o), 1);

        if (src_eof && pend_n == 0 && pad == 0) {
            wasapi_pause(o);
            audio_clock_set(a, base + wasapi_played_100ns(o), 0);
            InterlockedExchange(&a->eof, 1);
            wake_ui();
        } else if (pend_n > 0 || src_eof) {
            WaitForSingleObject(a->wake_ev, 10);
        }
    }
}

static DWORD WINAPI audio_thread(LPVOID param) {
    AudioSession *a = (AudioSession *)param;
    HRESULT co_hr = CoInitializeEx(NULL, COINIT_MULTITHREADED);
    if (media_mf_startup()) {
        PcmReader p;
        WasapiOut o;
        ZeroMemory(&o, sizeof(o));
        if (pcm_open(&p, a->path)) {
            InterlockedExchange(&a->rate, (LONG)p.rate);
            InterlockedExchange(&a->channels, (LONG)p.channels);
            InterlockedExchange64(&a->duration_ms, p.duration / 10000LL);
            if (!a->stop && wasapi_open(&o, &p)) {
                InterlockedExchange(&a->state, AUDIO_READY);
                wake_ui();
                audio_play_loop(a, &p, &o);
            }
        }
        wasapi_close(&o);
        pcm_close(&p);
        MFShutdown();
    }
    InterlockedExchange(&a->state, AUDIO_FAILED);
    wake_ui();
    if (SUCCEEDED(co_hr)) CoUninitialize();
    audio_release(a);
    InterlockedDecrement(&g_media_threads);
    return 0;
}

static float pcm_peak(const PcmReader *p, size_t from, size_t to) {
    float peak = 0.0f;
    for (size_t i = from * p->channels; i < to * p->channels; i++) {
        float v = p->buf[i] < 0.0f ? -p->buf[i] : p->buf[i];
        if (v > peak) peak = v;
    }
    return peak;
}

static void peak_store(AudioSession *a, int ix, float peak) {
    int v = (int)(peak * 65535.0f + 0.5f);
    if (v > 65535) v = 65535;
    if (v > a->peaks[ix]) a->peaks[ix] = (uint16_t)v;
}

/* Pistas normales: descodifica entera. Muy largas: toma una muestra corta por barra. */
static DWORD WINAPI audio_peaks_thread(LPVOID param) {
    AudioSession *a = (AudioSession *)param;
    while (a->state == AUDIO_OPENING && !a->stop) Sleep(10);
    HRESULT co_hr = CoInitializeEx(NULL, COINIT_MULTITHREADED);
    if (a->state == AUDIO_READY && media_mf_startup()) {
        PcmReader p;
        if (pcm_open(&p, a->path) && p.duration > 0) {
            LONGLONG ts = 0;
            if (p.duration > AUDIO_SPARSE_PEAKS_100NS) {
                for (int i = 0; i < AUDIO_PEAKS && !a->stop; i++) {
                    if (FAILED(reader_seek_100ns(p.reader, p.duration / AUDIO_PEAKS * i))) break;
                    size_t got = 0;
                    while (got < p.rate / 10 && !a->stop) {
                        int n = pcm_read(&p, &ts);
                        if (n < 0) break;
                        peak_store(a, i, pcm_peak(&p, 0, (size_t)n));
                        got += (size_t)n;
                    }
                    InterlockedExchange(&a->peaks_ready, i + 1);
                    if ((i & 7) == 7) wake_ui();
                }
            } else {
                while (!a->stop) {
                    int n = pcm_read(&p, &ts);
                    if (n == -1) break;
                    size_t at = 0;
                    while (n > 0 && at < (size_t)n) {
                        LONGLONG t = ts + (LONGLONG)at * 10000000LL / p.rate;
                        int ix = (int)(t * AUDIO_PEAKS / p.duration);
                        if (ix < 0) ix = 0;
                        if (ix >= AUDIO_PEAKS) ix = AUDIO_PEAKS - 1;
                        LONGLONG until = p.duration / AUDIO_PEAKS * (ix + 1);
                        size_t to = until > ts ? (size_t)((until - ts) * p.rate / 10000000LL) + 1 : at + 1;
                        if (to <= at) to = at + 1;
                        if (to > (size_t)n || ix == AUDIO_PEAKS - 1) to = (size_t)n;
                        peak_store(a, ix, pcm_peak(&p, at, to));
                        if (ix > a->peaks_ready) InterlockedExchange(&a->peaks_ready, ix);
                        at = to;
                    }
                }
            }
            if (!a->stop) {
                InterlockedExchange(&a->peaks_ready, AUDIO_PEAKS);
                wake_ui();
            }
        }
        pcm_close(&p);
        MFShutdown();
    }
    if (SUCCEEDED(co_hr)) CoUninitialize();
    audio_release(a);
    InterlockedDecrement(&g_media_threads);
    return 0;
}

/* Devuelve la sesion con una referencia para quien la pide. */
static AudioSession *audio_session_start(const wchar_t *path, uint32_t gain_pct, int paused, uint64_t start_ms, int with_peaks) {
    AudioSession *a = (AudioSession *)calloc(1, sizeof(AudioSession));
    if (!a) return NULL;
    a->refs = 1;
    InitializeCriticalSection(&a->clk_lock);
    a->wake_ev = CreateEventW(NULL, FALSE, FALSE, NULL);
    a->gain_pct = (LONG)(gain_pct > 100u ? 100u : gain_pct);
    a->paused = paused ? 1 : 0;
    lstrcpynW(a->path, path, 2048);
    if (start_ms > 0) {
        a->seek_ms = (LONG64)start_ms;
        a->seek_gen = 1;
    }
    audio_addref(a);
    if (!a->wake_ev || !start_media_thread(audio_thread, a, THREAD_PRIORITY_ABOVE_NORMAL)) {
        audio_release(a);
        audio_release(a);
        return NULL;
    }
    if (with_peaks) {
        audio_addref(a);
        if (!start_media_thread(audio_peaks_thread, a, THREAD_PRIORITY_BELOW_NORMAL)) audio_release(a);
    }
    return a;
}

int32_t navaja_win32_audio_close(void) {
    ensure_media_lock();
    EnterCriticalSection(&g_media_lock);
    AudioSession *old = g_active_audio;
    g_active_audio = NULL;
    LeaveCriticalSection(&g_media_lock);
    if (old) {
        audio_request_stop(old);
        audio_release(old);
    }
    return 1;
}

int32_t navaja_win32_audio_open(const uint8_t *path_utf8, size_t len, uint32_t volume_pct) {
    wchar_t path[2048];
    navaja_win32_audio_close();
    if (!copy_utf8_path(path_utf8, len, path, 2048)) return 0;
    AudioSession *a = audio_session_start(path, volume_pct, 0, 0, 1);
    if (!a) return 0;
    EnterCriticalSection(&g_media_lock);
    g_active_audio = a;
    LeaveCriticalSection(&g_media_lock);
    return 1;
}

/* Estado: -1 sin sesion o sin codec/dispositivo, 0 abriendo, 1 lista.
 * meta: pos_ms, duration_ms, sonando, fin, Hz, canales, volumen, barras listas. */
int32_t navaja_win32_audio_poll(uint64_t *meta_out, size_t meta_len) {
    ensure_media_lock();
    int32_t res = -1;
    EnterCriticalSection(&g_media_lock);
    AudioSession *a = g_active_audio;
    if (a) {
        res = a->state == AUDIO_READY ? 1 : (a->state == AUDIO_OPENING ? 0 : -1);
        if (meta_out && meta_len >= 8) {
            LONGLONG pos = a->seek_gen != a->done_gen ? a->seek_ms : audio_position(a) / 10000LL;
            meta_out[0] = (uint64_t)(pos < 0 ? 0 : pos);
            meta_out[1] = (uint64_t)a->duration_ms;
            meta_out[2] = (uint64_t)(!a->paused && !a->eof && res >= 0);
            meta_out[3] = (uint64_t)a->eof;
            meta_out[4] = (uint64_t)a->rate;
            meta_out[5] = (uint64_t)a->channels;
            meta_out[6] = (uint64_t)a->gain_pct;
            meta_out[7] = (uint64_t)a->peaks_ready;
        }
    }
    LeaveCriticalSection(&g_media_lock);
    return res;
}

int32_t navaja_win32_audio_toggle_pause(void) {
    ensure_media_lock();
    int32_t playing = 0;
    EnterCriticalSection(&g_media_lock);
    AudioSession *a = g_active_audio;
    if (a) {
        playing = (a->paused || a->eof) ? 1 : 0;
        if (playing && a->eof) audio_request_seek(a, 0);
        audio_request_pause(a, !playing);
    }
    LeaveCriticalSection(&g_media_lock);
    return playing;
}

int32_t navaja_win32_audio_seek(uint64_t pos_ms) {
    ensure_media_lock();
    int32_t ok = 0;
    EnterCriticalSection(&g_media_lock);
    AudioSession *a = g_active_audio;
    if (a && a->state != AUDIO_FAILED) {
        uint64_t dur = (uint64_t)a->duration_ms;
        audio_request_seek(a, dur > 0 && pos_ms > dur ? dur : pos_ms);
        ok = 1;
    }
    LeaveCriticalSection(&g_media_lock);
    return ok;
}

int32_t navaja_win32_audio_set_volume(uint32_t volume_pct) {
    ensure_media_lock();
    int32_t ok = 0;
    EnterCriticalSection(&g_media_lock);
    if (g_active_audio) {
        InterlockedExchange(&g_active_audio->gain_pct, (LONG)(volume_pct > 100u ? 100u : volume_pct));
        ok = 1;
    }
    LeaveCriticalSection(&g_media_lock);
    return ok;
}

/* Copia las barras listas (0..255, relativas a la mas alta hasta ahora) y devuelve cuantas son. */
int32_t navaja_win32_audio_peaks(uint8_t *out, size_t cap) {
    ensure_media_lock();
    int32_t ready = 0;
    EnterCriticalSection(&g_media_lock);
    AudioSession *a = g_active_audio;
    if (a && out) {
        ready = (int32_t)a->peaks_ready;
        if ((size_t)ready > cap) ready = (int32_t)cap;
        unsigned top = 64; /* por debajo es silencio: no amplificar el ruido */
        for (int32_t i = 0; i < ready; i++) if (a->peaks[i] > top) top = a->peaks[i];
        for (int32_t i = 0; i < ready; i++) out[i] = (uint8_t)((unsigned)a->peaks[i] * 255u / top);
    }
    LeaveCriticalSection(&g_media_lock);
    return ready;
}

/* ---------------------------------------------------------------- Video */

static HANDLE create_kill_job(void) {
    HANDLE job = CreateJobObjectW(NULL, NULL);
    if (!job) return NULL;
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION jeli;
    ZeroMemory(&jeli, sizeof(jeli));
    jeli.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    SetInformationJobObject(job, JobObjectExtendedLimitInformation, &jeli, sizeof(jeli));
    return job;
}

static VideoSession *session_addref(VideoSession *s) {
    if (s) InterlockedIncrement(&s->refs);
    return s;
}

static void session_release(VideoSession *s) {
    if (!s) return;
    if (InterlockedDecrement(&s->refs) == 0) {
        if (s->aud) {
            audio_request_stop(s->aud);
            audio_release(s->aud);
        }
        if (s->job) CloseHandle(s->job);
        if (s->wake_ev) CloseHandle(s->wake_ev);
        free(s);
    }
}

static AudioSession *session_audio(VideoSession *s) {
    EnterCriticalSection(&g_media_lock);
    AudioSession *a = audio_addref(s->aud);
    LeaveCriticalSection(&g_media_lock);
    return a;
}

static void session_set_paused_locked(VideoSession *s, int paused) {
    InterlockedExchange(&s->paused, paused ? 1 : 0);
    if (s->aud) audio_request_pause(s->aud, paused);
    SetEvent(s->wake_ev);
}

static void session_seek_locked(VideoSession *s, uint64_t ms) {
    /* El ultimo fotograma empieza antes del final: deja margen para que siempre haya imagen. */
    if (g_vid_duration_ms > 100 && ms > g_vid_duration_ms - 100) ms = g_vid_duration_ms - 100;
    InterlockedExchange64(&s->seek_ms, (LONG64)ms);
    InterlockedIncrement(&s->seek_gen);
    if (s->aud) audio_request_seek(s->aud, ms);
    g_vid_eof = 0;
    SetEvent(s->wake_ev);
}

static void media_pause_active(void) {
    ensure_media_lock();
    EnterCriticalSection(&g_media_lock);
    if (g_active_session) session_set_paused_locked(g_active_session, 1);
    if (g_active_audio) audio_request_pause(g_active_audio, 1);
    LeaveCriticalSection(&g_media_lock);
}

static int check_non_blank_rgba(const uint8_t *rgba, size_t nbytes) {
    for (size_t i = 0; i + 3 < nbytes; i += 256) {
        if (rgba[i] > 18 || rgba[i + 1] > 18 || rgba[i + 2] > 18) return 1;
    }
    return 0;
}

static void publish_rgba_frame(VideoSession *s, const uint8_t *rgba, uint32_t w, uint32_t h, LONGLONG pts) {
    size_t nbytes = (size_t)w * (size_t)h * 4;
    int non_blank = check_non_blank_rgba(rgba, nbytes);
    EnterCriticalSection(&g_media_lock);
    if (g_active_session == s && !s->stop) {
        if (g_vid_frame_bytes != nbytes) {
            uint8_t *next = (uint8_t *)realloc(g_vid_front, nbytes);
            if (!next) {
                LeaveCriticalSection(&g_media_lock);
                return;
            }
            g_vid_front = next;
            g_vid_frame_bytes = nbytes;
        }
        g_vid_w = w;
        g_vid_h = h;
        memcpy(g_vid_front, rgba, nbytes);
        g_vid_seq++;
        g_vid_pos_ms = (uint64_t)(pts > 0 ? pts / 10000LL : 0);
        if (non_blank) g_vid_non_blank = 1;
    }
    LeaveCriticalSection(&g_media_lock);
    wake_ui();
}

/* Reloj del hilo de video: sigue al audio y, si no hay, avanza con QPC desde el ultimo ancla. */
typedef struct VideoClock {
    LONGLONG base;
    LONGLONG qpc;
    LONGLONG give_up_audio_at;
    int dropped;
    HANDLE timer;
} VideoClock;

static void vclock_init(VideoClock *c) {
    ZeroMemory(c, sizeof(*c));
#ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
#define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x00000002
#endif
    c->timer = CreateWaitableTimerExW(NULL, NULL, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
}

static void vclock_free(VideoClock *c) {
    if (c->timer) CloseHandle(c->timer);
}

static void vclock_sleep(VideoClock *c, LONGLONG t100ns) {
    LARGE_INTEGER due;
    due.QuadPart = -t100ns;
    if (c->timer && SetWaitableTimer(c->timer, &due, 0, NULL, NULL, FALSE)) {
        WaitForSingleObject(c->timer, 100);
    } else {
        Sleep((DWORD)(t100ns / 10000LL) + 1);
    }
}

static void vclock_anchor(VideoClock *c, LONGLONG pts) {
    c->base = pts;
    c->qpc = now_100ns();
    c->give_up_audio_at = c->qpc + 20000000LL;
    c->dropped = 0;
}

static LONGLONG vclock_now(VideoSession *s, VideoClock *c) {
    LONGLONG now = now_100ns();
    AudioSession *a = session_audio(s);
    if (a) {
        if (audio_drives_clock(a)) {
            c->base = audio_position(a);
            c->qpc = now;
        } else if (audio_is_pending(a) && now < c->give_up_audio_at) {
            c->qpc = now;
        }
        audio_release(a);
    }
    return c->base + (now - c->qpc);
}

static int vclock_is_late(VideoSession *s, VideoClock *c, LONGLONG pts) {
    if (s->paused || c->dropped >= 8 || pts - vclock_now(s, c) >= -800000LL) {
        c->dropped = 0;
        return 0;
    }
    c->dropped++;
    return 1;
}

/* Espera hasta que toque mostrar `pts`; 0 si la sesion se cierra o salta mientras tanto. */
static int vclock_wait(VideoSession *s, VideoClock *c, LONGLONG pts, LONG gen) {
    for (;;) {
        if (s->stop || s->seek_gen != gen) return 0;
        LONGLONG diff = pts - vclock_now(s, c);
        if (s->paused) {
            c->base = pts - diff;
            WaitForSingleObject(s->wake_ev, 50);
            c->qpc = now_100ns();
            continue;
        }
        if (diff <= 10000LL) return 1;
        vclock_sleep(c, diff > 100000LL ? 100000LL : diff);
    }
}

/* Fin de la imagen: deja sonar la cola de audio y espera un salto o el cierre. */
static void session_wait_after_end(VideoSession *s, LONG gen) {
    while (!s->stop && s->seek_gen == gen) {
        AudioSession *a = session_audio(s);
        int sounding = a && audio_drives_clock(a);
        if (a) audio_release(a);
        if (!sounding) {
            int notify = 0;
            EnterCriticalSection(&g_media_lock);
            if (g_active_session == s && s->seek_gen == gen && !g_vid_eof) {
                g_vid_eof = 1;
                notify = 1;
            }
            LeaveCriticalSection(&g_media_lock);
            if (notify) wake_ui();
        }
        WaitForSingleObject(s->wake_ev, 100);
    }
}

static void session_publish_info(VideoSession *s, const char *codec, int is_hevc, uint64_t dur_ms) {
    EnterCriticalSection(&g_media_lock);
    if (g_active_session == s && !s->stop) {
        if (codec && codec[0]) {
            strncpy_s(g_vid_codec, sizeof(g_vid_codec), codec, _TRUNCATE);
            g_vid_is_hevc = is_hevc;
        }
        if (dur_ms > 0) g_vid_duration_ms = dur_ms;
    }
    LeaveCriticalSection(&g_media_lock);
}

static int run_ffprobe_info(VideoSession *s, uint32_t *out_w, uint32_t *out_h, char *codec, size_t codec_cap, uint64_t *dur_ms) {
    *out_w = 0;
    *out_h = 0;
    codec[0] = '\0';
    *dur_ms = 0;

    const wchar_t *ffprobe = get_ffprobe_exe();
    if (!ffprobe || s->stop) return 0;

    SECURITY_ATTRIBUTES sa;
    ZeroMemory(&sa, sizeof(sa));
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;

    HANDLE rd = NULL, wr = NULL;
    if (!CreatePipe(&rd, &wr, &sa, 0)) return 0;
    SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);

    wchar_t cmd[4608];
    _snwprintf_s(
        cmd, 4608, _TRUNCATE,
        L"\"%ls\" -v error -select_streams v:0 -show_entries stream=codec_name,width,height:format=duration -of default=noprint_wrappers=1:nokey=1 \"%ls\"",
        ffprobe, s->path
    );

    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    ZeroMemory(&si, sizeof(si));
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    si.hStdOutput = wr;
    si.hStdError = wr;
    ZeroMemory(&pi, sizeof(pi));

    BOOL ok = CreateProcessW(ffprobe, cmd, NULL, NULL, TRUE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi);
    CloseHandle(wr);
    if (!ok) {
        CloseHandle(rd);
        return 0;
    }
    if (s->job) AssignProcessToJobObject(s->job, pi.hProcess);
    if (s->stop) {
        TerminateProcess(pi.hProcess, 0);
        CloseHandle(rd);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        return 0;
    }

    char out[512];
    DWORD total = 0;
    while (total < sizeof(out) - 1 && !s->stop) {
        DWORD got = 0;
        if (!ReadFile(rd, out + total, (DWORD)(sizeof(out) - 1 - total), &got, NULL) || got == 0) break;
        total += got;
    }
    out[total] = '\0';
    CloseHandle(rd);
    WaitForSingleObject(pi.hProcess, 1500);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);

    char *ctx = NULL;
    char *l1 = strtok_s(out, "\r\n", &ctx);
    char *l2 = l1 ? strtok_s(NULL, "\r\n", &ctx) : NULL;
    char *l3 = l2 ? strtok_s(NULL, "\r\n", &ctx) : NULL;
    char *l4 = l3 ? strtok_s(NULL, "\r\n", &ctx) : NULL;
    if (l1) strncpy_s(codec, codec_cap, l1, _TRUNCATE);
    if (l2 && l3) {
        int w = atoi(l2);
        int h = atoi(l3);
        if (w > 0 && h > 0) {
            *out_w = (uint32_t)w;
            *out_h = (uint32_t)h;
        }
    }
    if (l4) {
        double d = atof(l4);
        if (d > 0.0) *dur_ms = (uint64_t)(d * 1000.0);
    }
    return 1;
}

static DWORD WINAPI video_probe_thread(LPVOID param) {
    VideoSession *s = (VideoSession *)param;
    uint32_t sw = 0, sh = 0;
    char codec[32] = {0};
    uint64_t dur = 0;
    if (run_ffprobe_info(s, &sw, &sh, codec, sizeof(codec), &dur) && !s->stop) {
        session_publish_info(s, codec, _stricmp(codec, "hevc") == 0 || _stricmp(codec, "h265") == 0, dur);
    }
    session_release(s);
    InterlockedDecrement(&g_media_threads);
    return 0;
}

static int read_mf_type_info(IMFSourceReader *reader, UINT32 *w, UINT32 *h, LONG *stride, UINT32 *rot) {
    IMFMediaType *cur_mt = NULL;
    if (FAILED(IMFSourceReader_GetCurrentMediaType(reader, (DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, &cur_mt)) || !cur_mt) {
        return 0;
    }
    UINT64 fsz = 0;
    int ok = 0;
    if (SUCCEEDED(IMFMediaType_GetUINT64(cur_mt, &MF_MT_FRAME_SIZE, &fsz))) {
        *w = (UINT32)(fsz >> 32);
        *h = (UINT32)(fsz & 0xFFFFFFFFu);
        ok = (*w > 0 && *h > 0);
    }
    UINT32 raw_stride = 0;
    if (SUCCEEDED(IMFMediaType_GetUINT32(cur_mt, &MF_MT_DEFAULT_STRIDE, &raw_stride))) {
        *stride = (LONG)raw_stride;
    } else {
        *stride = 0;
    }
    UINT32 r = 0;
    if (SUCCEEDED(IMFMediaType_GetUINT32(cur_mt, &MF_MT_VIDEO_ROTATION, &r)) && *rot == 0) {
        *rot = r % 360;
    }
    IMFMediaType_Release(cur_mt);
    return ok;
}

typedef struct FrameLayout {
    uint32_t vis_w, vis_h;   /* recorte visible original */
    uint32_t buf_w, buf_h;   /* tamano real del bufer (alineado) */
    LONG stride;
    uint32_t rotation;
    uint32_t disp_w, disp_h; /* tras rotar */
    uint32_t out_w, out_h;
    int nv12;
    const int *yuv;          /* {escala Y, base Y, V->R, U->G, V->G, U->B} en 1/256 */
    uint32_t *map;           /* por columna: luma y croma; por fila: luma y croma */
} FrameLayout;

static const int kYuvTables[3][2][6] = {
    {{298, 16, 409, -100, -208, 516}, {256, 0, 359, -88, -183, 454}},  /* BT.601 */
    {{298, 16, 459, -55, -136, 541}, {256, 0, 403, -48, -120, 475}},   /* BT.709 */
    {{298, 16, 430, -48, -167, 548}, {256, 0, 377, -42, -146, 482}},   /* BT.2020 */
};

static void read_yuv_colors(IMFSourceReader *reader, FrameLayout *f) {
    UINT32 matrix = 0, range = 0;
    IMFMediaType *mt = NULL;
    if (SUCCEEDED(IMFSourceReader_GetCurrentMediaType(reader, (DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, &mt)) && mt) {
        IMFMediaType_GetUINT32(mt, &MF_MT_YUV_MATRIX, &matrix);
        IMFMediaType_GetUINT32(mt, &MF_MT_VIDEO_NOMINAL_RANGE, &range);
        IMFMediaType_Release(mt);
    }
    int t = f->vis_h >= 720 || f->vis_w >= 1280;
    if (matrix == MFVideoTransferMatrix_BT709) t = 1;
    if (matrix == MFVideoTransferMatrix_BT601) t = 0;
    if (matrix == MFVideoTransferMatrix_BT2020_10 || matrix == MFVideoTransferMatrix_BT2020_12) t = 2;
    f->yuv = kYuvTables[t][range == MFNominalRange_0_255 ? 1 : 0];
}

/* Precalcula el origen de cada fila y columna de salida (escala + rotacion). */
static void build_nv12_map(FrameLayout *f, size_t stride) {
    uint32_t *lx = f->map, *cx = lx + f->out_w, *ly = cx + f->out_w, *cy = ly + f->out_h;
    uint32_t crop_w = f->vis_w, crop_h = f->vis_h, st = (uint32_t)stride;
    int swap = f->rotation == 90 || f->rotation == 270;
    for (uint32_t x = 0; x < f->out_w; x++) {
        uint32_t d = (uint32_t)(((uint64_t)x * f->disp_w) / f->out_w);
        uint32_t top = swap ? crop_h : crop_w;
        if (f->rotation == 90 || f->rotation == 180) d = top - 1u - d;
        lx[x] = swap ? d * st : d;
        cx[x] = swap ? (d / 2u) * st : (d & ~1u);
    }
    for (uint32_t y = 0; y < f->out_h; y++) {
        uint32_t d = (uint32_t)(((uint64_t)y * f->disp_h) / f->out_h);
        uint32_t top = swap ? crop_w : crop_h;
        if (f->rotation == 180 || f->rotation == 270) d = top - 1u - d;
        ly[y] = swap ? d : d * st;
        cy[y] = swap ? (d & ~1u) : (d / 2u) * st;
    }
}

static uint8_t clamp_u8(int v) {
    return (uint8_t)(v < 0 ? 0 : (v > 255 ? 255 : v));
}

static int convert_nv12_frame(FrameLayout *f, const uint8_t *src, size_t len, uint8_t *rgba) {
    size_t stride = f->stride > 0 ? (size_t)f->stride : (size_t)f->buf_w;
    if (stride < f->vis_w) return 0;
    size_t rows = f->buf_h;
    if (stride * rows * 3 / 2 > len) rows = len * 2 / 3 / stride;
    if (rows < f->vis_h) return 0;
    const uint8_t *chroma = src + stride * rows;
    const int *k = f->yuv;
    build_nv12_map(f, stride);
    const uint32_t *lx = f->map, *cx = lx + f->out_w, *ly = cx + f->out_w, *cy = ly + f->out_h;
    for (uint32_t y = 0; y < f->out_h; y++) {
        const uint8_t *lrow = src + ly[y];
        const uint8_t *crow = chroma + cy[y];
        uint8_t *d = rgba + (size_t)y * f->out_w * 4;
        for (uint32_t x = 0; x < f->out_w; x++, d += 4) {
            int l = (lrow[lx[x]] - k[1]) * k[0] + 128;
            int u = crow[cx[x]] - 128;
            int v = crow[cx[x] + 1u] - 128;
            d[0] = clamp_u8((l + k[2] * v) >> 8);
            d[1] = clamp_u8((l + k[3] * u + k[4] * v) >> 8);
            d[2] = clamp_u8((l + k[5] * u) >> 8);
            d[3] = 255;
        }
    }
    return 1;
}

static int convert_sample(IMFSample *sample, FrameLayout *f, uint8_t *rgba) {
    IMFMediaBuffer *buf = NULL;
    if (FAILED(IMFSample_ConvertToContiguousBuffer(sample, &buf)) || !buf) return 0;
    BYTE *ptr = NULL;
    DWORD max_len = 0, cur_len = 0;
    int copied = 0;
    if (f->nv12) {
        if (SUCCEEDED(IMFMediaBuffer_Lock(buf, &ptr, &max_len, &cur_len))) {
            copied = convert_nv12_frame(f, ptr, cur_len, rgba);
            IMFMediaBuffer_Unlock(buf);
        }
    } else if (SUCCEEDED(IMFMediaBuffer_Lock(buf, &ptr, &max_len, &cur_len))) {
        const uint32_t out_w = f->out_w, out_h = f->out_h, buf_h = f->buf_h;
        int bottom_up = (f->stride < 0);
        uint32_t crop_w = f->vis_w < f->buf_w ? f->vis_w : f->buf_w;
        uint32_t crop_h = f->vis_h < buf_h ? f->vis_h : buf_h;
        size_t abs_stride = f->stride != 0 ? (size_t)(bottom_up ? -f->stride : f->stride) : (size_t)f->buf_w * 4;
        if (abs_stride < (size_t)crop_w * 4) abs_stride = (size_t)crop_w * 4;
        size_t needed = (buf_h > 0 && crop_w > 0) ? (abs_stride * (size_t)(buf_h - 1u) + (size_t)crop_w * 4) : 0;

        if (ptr && crop_w > 0 && crop_h > 0 && (size_t)cur_len >= needed) {
            if (f->rotation == 0 && out_w == crop_w && out_h == crop_h) {
                for (uint32_t y = 0; y < out_h; y++) {
                    uint32_t sy = bottom_up ? (buf_h - 1u - y) : y;
                    const uint8_t *srow = ptr + (size_t)sy * abs_stride;
                    uint8_t *drow = rgba + (size_t)y * (size_t)out_w * 4;
                    for (uint32_t x = 0; x < out_w; x++) {
                        drow[x * 4 + 0] = srow[x * 4 + 2];
                        drow[x * 4 + 1] = srow[x * 4 + 1];
                        drow[x * 4 + 2] = srow[x * 4 + 0];
                        drow[x * 4 + 3] = 255;
                    }
                }
            } else {
                for (uint32_t y = 0; y < out_h; y++) {
                    uint8_t *drow = rgba + (size_t)y * (size_t)out_w * 4;
                    uint32_t dy = (uint32_t)(((uint64_t)y * f->disp_h) / out_h);
                    for (uint32_t x = 0; x < out_w; x++) {
                        uint32_t dx = (uint32_t)(((uint64_t)x * f->disp_w) / out_w);
                        uint32_t sx = dx, sy_top = dy;
                        if (f->rotation == 90) {
                            sx = dy;
                            sy_top = (crop_h - 1u) - dx;
                        } else if (f->rotation == 180) {
                            sx = (crop_w - 1u) - dx;
                            sy_top = (crop_h - 1u) - dy;
                        } else if (f->rotation == 270) {
                            sx = (crop_w - 1u) - dy;
                            sy_top = dx;
                        }
                        if (sx >= crop_w) sx = crop_w - 1u;
                        if (sy_top >= crop_h) sy_top = crop_h - 1u;
                        uint32_t sy = bottom_up ? (buf_h - 1u - sy_top) : sy_top;
                        const uint8_t *sp = ptr + (size_t)sy * abs_stride + (size_t)sx * 4;
                        drow[x * 4 + 0] = sp[2];
                        drow[x * 4 + 1] = sp[1];
                        drow[x * 4 + 2] = sp[0];
                        drow[x * 4 + 3] = 255;
                    }
                }
            }
            copied = 1;
        }
        /* Siempre desbloquear tras Lock exitoso */
        IMFMediaBuffer_Unlock(buf);
    }
    IMFMediaBuffer_Release(buf);
    return copied;
}

/* 0 si Media Foundation no puede con este video (y toca el fallback). */
static int play_mf_reader(VideoSession *s, IMFSourceReader *reader) {
    const char *codec_name = "mf";
    int is_hevc = 0;
    UINT32 rotation = 0;
    UINT32 native_w = 0, native_h = 0, interlace = 0;
    IMFSourceReader_SetStreamSelection(reader, (DWORD)MF_SOURCE_READER_ALL_STREAMS, FALSE);
    IMFSourceReader_SetStreamSelection(reader, (DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, TRUE);
    IMFMediaType *native_mt = NULL;
    if (SUCCEEDED(IMFSourceReader_GetNativeMediaType(reader, (DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0, &native_mt))) {
        GUID sub;
        if (SUCCEEDED(IMFMediaType_GetGUID(native_mt, &MF_MT_SUBTYPE, &sub))) {
            if (IsEqualGUID(&sub, &MFVideoFormat_H264)) {
                codec_name = "h264 (MF)";
            } else if (IsEqualGUID(&sub, &MFVideoFormat_HEVC)) {
                codec_name = "hevc (MF)";
                is_hevc = 1;
            } else if (IsEqualGUID(&sub, &MFVideoFormat_VP90)) {
                codec_name = "vp9 (MF)";
            } else if (IsEqualGUID(&sub, &MFVideoFormat_AV1)) {
                codec_name = "av1 (MF)";
            }
        }
        UINT32 r = 0;
        if (SUCCEEDED(IMFMediaType_GetUINT32(native_mt, &MF_MT_VIDEO_ROTATION, &r))) rotation = r % 360;
        UINT64 fps = 0, size = 0;
        if (SUCCEEDED(IMFMediaType_GetUINT64(native_mt, &MF_MT_FRAME_SIZE, &size))) {
            native_w = (UINT32)(size >> 32);
            native_h = (UINT32)(size & 0xFFFFFFFFu);
        }
        IMFMediaType_GetUINT32(native_mt, &MF_MT_INTERLACE_MODE, &interlace);
        if (SUCCEEDED(IMFMediaType_GetUINT64(native_mt, &MF_MT_FRAME_RATE, &fps))) {
            s->fps_num = (uint32_t)(fps >> 32);
            s->fps_den = (uint32_t)(fps & 0xFFFFFFFFu);
        }
        IMFMediaType_Release(native_mt);
    }
    session_publish_info(s, NULL, 0, (uint64_t)(reader_duration_100ns(reader) / 10000LL));

    /* NV12 sale directo del decodificador (unas 10 veces mas rapido que pedir RGB32);
     * RGB32 queda para lo entrelazado y los decodificadores sin NV12. */
    FrameLayout f;
    ZeroMemory(&f, sizeof(f));
    int fields = interlace >= MFVideoInterlace_FieldInterleavedUpperFirst && interlace <= MFVideoInterlace_FieldSingleLower;
    HRESULT hr = E_FAIL;
    for (int pass = fields ? 1 : 0; pass < 2 && FAILED(hr); pass++) {
        IMFMediaType *out_mt = NULL;
        if (FAILED(MFCreateMediaType(&out_mt))) return 0;
        IMFMediaType_SetGUID(out_mt, &MF_MT_MAJOR_TYPE, &MFMediaType_Video);
        IMFMediaType_SetGUID(out_mt, &MF_MT_SUBTYPE, pass == 0 ? &MFVideoFormat_NV12 : &MFVideoFormat_RGB32);
        hr = IMFSourceReader_SetCurrentMediaType(reader, (DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, NULL, out_mt);
        IMFMediaType_Release(out_mt);
        f.nv12 = pass == 0;
    }
    if (FAILED(hr)) return 0;
    if (!read_mf_type_info(reader, &f.buf_w, &f.buf_h, &f.stride, &rotation)) return 0;
    if (f.nv12 && f.stride > (LONG)f.buf_w * 3) f.stride = (LONG)f.buf_w;
    /* El bufer puede venir alineado a 16; el tamano visible es el del tipo nativo. */
    f.vis_w = native_w > 0 && native_w <= f.buf_w ? native_w : f.buf_w;
    f.vis_h = native_h > 0 && native_h <= f.buf_h ? native_h : f.buf_h;
    f.rotation = rotation;
    int swap_wh = (rotation == 90 || rotation == 270);
    f.disp_w = swap_wh ? f.vis_h : f.vis_w;
    f.disp_h = swap_wh ? f.vis_w : f.vis_h;
    f.out_w = f.disp_w;
    f.out_h = f.disp_h;
    if (f.out_w > s->max_w || f.out_h > s->max_h) {
        double sw = (double)s->max_w / (double)f.disp_w;
        double sh = (double)s->max_h / (double)f.disp_h;
        double sc = sw < sh ? sw : sh;
        f.out_w = (uint32_t)(f.disp_w * sc) & ~1u;
        f.out_h = (uint32_t)(f.disp_h * sc) & ~1u;
        if (f.out_w < 16) f.out_w = 16;
        if (f.out_h < 16) f.out_h = 16;
    }
    session_publish_info(s, codec_name, is_hevc, 0);

    read_yuv_colors(reader, &f);

    uint8_t *rgba = (uint8_t *)malloc((size_t)f.out_w * (size_t)f.out_h * 4);
    f.map = (uint32_t *)malloc(((size_t)f.out_w + f.out_h) * 2 * sizeof(uint32_t));
    if (!rgba || !f.map) {
        free(rgba);
        free(f.map);
        return 0;
    }

    VideoClock clk;
    vclock_init(&clk);
    LONG gen = 0;
    LONGLONG skip_to = -1;
    int decoded_any = 0;
    int preview = 0; /* arrastrando la barra: ensena ya el fotograma clave y luego afina */
    LONGLONG last_seek_at = 0;
    int fresh = 1; /* primer fotograma tras abrir o saltar: se muestra ya, tambien en pausa */

    while (!s->stop) {
        if (s->seek_gen != gen) {
            gen = s->seek_gen;
            skip_to = s->seek_ms * 10000LL;
            reader_seek_100ns(reader, skip_to);
            fresh = 1;
            preview = now_100ns() - last_seek_at < 4000000LL;
            last_seek_at = now_100ns();
        }
        DWORD flags = 0;
        LONGLONG ts = 0;
        IMFSample *sample = NULL;
        hr = IMFSourceReader_ReadSample(reader, (DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0, NULL, &flags, &ts, &sample);
        if (flags & MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED) {
            UINT32 nw = 0, nh = 0;
            LONG ns = 0;
            if (read_mf_type_info(reader, &nw, &nh, &ns, &rotation)) {
                f.buf_w = nw;
                f.buf_h = nh;
                f.stride = f.nv12 && ns > (LONG)nw * 3 ? (LONG)nw : ns;
                read_yuv_colors(reader, &f);
            }
        }
        if (FAILED(hr) || (flags & MF_SOURCE_READERF_ENDOFSTREAM)) {
            if (sample) IMFSample_Release(sample);
            if (!decoded_any) break;
            InterlockedExchange(&s->done_gen, gen);
            session_wait_after_end(s, gen);
            continue;
        }
        if (!sample) continue;

        LONGLONG frame_dur = 0;
        if (FAILED(IMFSample_GetSampleDuration(sample, &frame_dur)) || frame_dur <= 0) frame_dur = 333333LL;
        int skip = fresh && ts + frame_dur <= skip_to;
        if (skip && preview) {
            preview = 0;
            if (convert_sample(sample, &f, rgba)) publish_rgba_frame(s, rgba, f.out_w, f.out_h, ts);
        }
        if (!skip && !fresh) skip = vclock_is_late(s, &clk, ts);
        if (!skip && convert_sample(sample, &f, rgba)) {
            if (fresh) {
                vclock_anchor(&clk, ts);
            }
            if (fresh || vclock_wait(s, &clk, ts, gen)) {
                publish_rgba_frame(s, rgba, f.out_w, f.out_h, ts);
                decoded_any = 1;
                if (fresh) {
                    fresh = 0;
                    InterlockedExchange(&s->done_gen, gen);
                }
            }
        }
        IMFSample_Release(sample);
    }
    vclock_free(&clk);
    free(f.map);
    free(rgba);
    return decoded_any;
}

static int run_mf_video_loop(VideoSession *s) {
    HRESULT co_hr = CoInitializeEx(NULL, COINIT_MULTITHREADED);
    int played = 0;
    if (media_mf_startup()) {
        IMFAttributes *attrs = NULL;
        MFCreateAttributes(&attrs, 2);
        if (attrs) {
            IMFAttributes_SetUINT32(attrs, &MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, TRUE);
            IMFAttributes_SetUINT32(attrs, &MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING, TRUE);
        }
        IMFSourceReader *reader = NULL;
        HRESULT hr = MFCreateSourceReaderFromURL(s->path, attrs, &reader);
        if (attrs) IMFAttributes_Release(attrs);
        if (SUCCEEDED(hr) && reader) {
            played = play_mf_reader(s, reader);
            IMFSourceReader_Release(reader);
        }
        MFShutdown();
    }
    if (SUCCEEDED(co_hr)) CoUninitialize();
    return played;
}

/* Lanza ffmpeg desde `start_ms` con cadencia fija; el ritmo lo pone el reloj de la sesion. */
static HANDLE spawn_ffmpeg(VideoSession *s, const wchar_t *ffmpeg, uint32_t w, uint32_t h, uint64_t start_ms, HANDLE *out_rd) {
    SECURITY_ATTRIBUTES sa;
    ZeroMemory(&sa, sizeof(sa));
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;
    HANDLE rd = NULL, wr = NULL;
    if (!CreatePipe(&rd, &wr, &sa, (DWORD)((size_t)w * h * 8))) return NULL;
    SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);

    wchar_t cmd[4608];
    _snwprintf_s(
        cmd, 4608, _TRUNCATE,
        L"\"%ls\" -hide_banner -loglevel error -nostdin -probesize 262144 -analyzeduration 200000 -ss %u.%03u -i \"%ls\" -an -vf \"fps=%u/%u,scale=%u:%u:force_original_aspect_ratio=decrease:flags=fast_bilinear,pad=%u:%u:(ow-iw)/2:(oh-ih)/2:color=#0b0b0c\" -pix_fmt rgba -f rawvideo pipe:1",
        ffmpeg, (unsigned)(start_ms / 1000u), (unsigned)(start_ms % 1000u), s->path, s->fps_num, s->fps_den, w, h, w, h
    );

    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    ZeroMemory(&si, sizeof(si));
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    si.hStdOutput = wr;
    ZeroMemory(&pi, sizeof(pi));
    BOOL ok = CreateProcessW(ffmpeg, cmd, NULL, NULL, TRUE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi);
    CloseHandle(wr);
    if (!ok) {
        CloseHandle(rd);
        return NULL;
    }
    CloseHandle(pi.hThread);
    if (s->job) AssignProcessToJobObject(s->job, pi.hProcess);
    *out_rd = rd;
    return pi.hProcess;
}

static void run_ffmpeg_fallback_loop(VideoSession *s) {
    const wchar_t *ffmpeg = get_ffmpeg_exe();
    if (!ffmpeg || s->stop) {
        EnterCriticalSection(&g_media_lock);
        if (g_active_session == s) g_vid_eof = 1;
        LeaveCriticalSection(&g_media_lock);
        wake_ui();
        return;
    }
    uint32_t out_w = s->max_w, out_h = s->max_h;
    size_t fbytes = (size_t)out_w * (size_t)out_h * 4;
    uint8_t *back = (uint8_t *)malloc(fbytes);
    if (!back) return;
    if (s->fps_num == 0 || s->fps_den == 0 || s->fps_num / s->fps_den > 60 || s->fps_num / s->fps_den < 5) {
        s->fps_num = 30;
        s->fps_den = 1;
    }

    VideoClock clk;
    vclock_init(&clk);
    int probed = 0;
    while (!s->stop) {
        LONG gen = s->seek_gen;
        uint64_t start_ms = gen ? (uint64_t)s->seek_ms : 0;
        HANDLE rd = NULL;
        HANDLE proc = spawn_ffmpeg(s, ffmpeg, out_w, out_h, start_ms, &rd);
        if (!proc) break;
        if (!probed) {
            probed = 1;
            session_addref(s);
            if (!start_media_thread(video_probe_thread, s, THREAD_PRIORITY_NORMAL)) session_release(s);
        }
        int ended = 0;
        for (LONGLONG n = 0; !s->stop && s->seek_gen == gen; n++) {
            size_t got = 0;
            while (got < fbytes && !s->stop) {
                DWORD chunk = 0;
                if (!ReadFile(rd, back + got, (DWORD)(fbytes - got), &chunk, NULL) || chunk == 0) break;
                got += chunk;
            }
            if (got < fbytes) {
                ended = 1;
                break;
            }
            LONGLONG pts = (LONGLONG)start_ms * 10000LL + n * 10000000LL * s->fps_den / s->fps_num;
            if (n == 0) {
                vclock_anchor(&clk, pts);
            } else if (vclock_is_late(s, &clk, pts) || !vclock_wait(s, &clk, pts, gen)) {
                continue;
            }
            publish_rgba_frame(s, back, out_w, out_h, pts);
            if (n == 0) InterlockedExchange(&s->done_gen, gen);
        }
        TerminateProcess(proc, 0);
        CloseHandle(proc);
        CloseHandle(rd);
        if (ended) {
            InterlockedExchange(&s->done_gen, gen);
            session_wait_after_end(s, gen);
        }
    }
    vclock_free(&clk);
    free(back);
}

static DWORD WINAPI video_master_thread(LPVOID param) {
    VideoSession *s = (VideoSession *)param;
    if (!run_mf_video_loop(s) && !s->stop) {
        run_ffmpeg_fallback_loop(s);
    }
    session_release(s);
    InterlockedDecrement(&g_media_threads);
    return 0;
}

static void video_reset_globals_locked(void) {
    free(g_vid_front);
    g_vid_front = NULL;
    g_vid_frame_bytes = 0;
    g_vid_w = 0;
    g_vid_h = 0;
    g_vid_seq = 0;
    g_vid_last_polled = 0;
    g_vid_is_hevc = 0;
    g_vid_non_blank = 0;
    g_vid_eof = 0;
    g_vid_duration_ms = 0;
    g_vid_pos_ms = 0;
    g_vid_codec[0] = '\0';
}

/* No bloqueante en el hilo de UI: invalida la sesion, mata el Job Object y suelta la ref. */
int32_t navaja_win32_video_close(void) {
    ensure_media_lock();
    EnterCriticalSection(&g_media_lock);
    VideoSession *old = g_active_session;
    g_active_session = NULL;
    if (old) {
        InterlockedExchange(&old->stop, 1);
        if (old->aud) audio_request_stop(old->aud);
    }
    video_reset_globals_locked();
    LeaveCriticalSection(&g_media_lock);

    if (old) {
        SetEvent(old->wake_ev);
        if (old->job) TerminateJobObject(old->job, 0);
        session_release(old);
    }
    return 1;
}

int32_t navaja_win32_video_open(const uint8_t *path_utf8, size_t len, uint32_t max_w, uint32_t max_h, int32_t muted) {
    navaja_win32_video_close();
    VideoSession *s = (VideoSession *)calloc(1, sizeof(VideoSession));
    if (!s) return 0;
    s->refs = 1; /* referencia de g_active_session */
    s->wake_ev = CreateEventW(NULL, FALSE, FALSE, NULL);
    s->job = create_kill_job();
    s->max_w = (max_w >= 64 ? max_w : 960) & ~1u;
    s->max_h = (max_h >= 64 ? max_h : 540) & ~1u;
    if (!s->wake_ev || !copy_utf8_path(path_utf8, len, s->path, 2048)) {
        session_release(s);
        return 0;
    }
    if (!muted) s->aud = audio_session_start(s->path, 100, 0, 0, 0);

    EnterCriticalSection(&g_media_lock);
    g_active_session = s;
    strncpy_s(g_vid_codec, sizeof(g_vid_codec), "video", _TRUNCATE);
    LeaveCriticalSection(&g_media_lock);

    session_addref(s);
    if (!start_media_thread(video_master_thread, s, THREAD_PRIORITY_NORMAL)) {
        session_release(s);
        navaja_win32_video_close();
        return 0;
    }
    return 1;
}

static uint64_t video_position_locked(void) {
    VideoSession *s = g_active_session;
    if (s && s->seek_gen != s->done_gen) return (uint64_t)s->seek_ms;
    return g_vid_pos_ms;
}

/* meta: ancho, alto, secuencia, hevc, reproduciendo, no_negro, fin, duration_ms
 * y, si caben, pos_ms, hay_audio y silenciado. */
int32_t navaja_win32_video_poll(uint8_t *out_rgba, size_t cap, uint64_t *meta_out, size_t meta_len) {
    ensure_media_lock();
    int32_t res = 0;
    EnterCriticalSection(&g_media_lock);
    VideoSession *s = g_active_session;
    if (meta_out && meta_len >= 8) {
        meta_out[0] = g_vid_w;
        meta_out[1] = g_vid_h;
        meta_out[2] = g_vid_seq;
        meta_out[3] = (uint64_t)g_vid_is_hevc;
        meta_out[4] = (uint64_t)((s && (s->paused || g_vid_eof)) ? 0 : 1);
        meta_out[5] = (uint64_t)g_vid_non_blank;
        meta_out[6] = (uint64_t)g_vid_eof;
        meta_out[7] = g_vid_duration_ms;
    }
    if (meta_out && meta_len >= 11) {
        AudioSession *a = s ? s->aud : NULL;
        meta_out[8] = video_position_locked();
        meta_out[9] = (uint64_t)(a && a->state == AUDIO_READY);
        meta_out[10] = (uint64_t)(!a || a->gain_pct == 0);
    }
    if (!g_vid_front || g_vid_frame_bytes == 0) {
        res = -1;
    } else if (g_vid_seq != g_vid_last_polled) {
        if (out_rgba && cap >= g_vid_frame_bytes) {
            memcpy(out_rgba, g_vid_front, g_vid_frame_bytes);
            g_vid_last_polled = g_vid_seq;
            res = 1;
        } else {
            res = -2;
        }
    }
    LeaveCriticalSection(&g_media_lock);
    return res;
}

uint64_t navaja_win32_video_pos_ms(void) {
    ensure_media_lock();
    EnterCriticalSection(&g_media_lock);
    uint64_t pos = video_position_locked();
    LeaveCriticalSection(&g_media_lock);
    return pos;
}

int32_t navaja_win32_video_seek(uint64_t pos_ms) {
    ensure_media_lock();
    int32_t ok = 0;
    EnterCriticalSection(&g_media_lock);
    if (g_active_session) {
        session_seek_locked(g_active_session, pos_ms);
        ok = 1;
    }
    LeaveCriticalSection(&g_media_lock);
    return ok;
}

int32_t navaja_win32_video_toggle_pause(void) {
    ensure_media_lock();
    int32_t playing = 0;
    EnterCriticalSection(&g_media_lock);
    VideoSession *s = g_active_session;
    if (s) {
        playing = (s->paused || g_vid_eof) ? 1 : 0;
        if (playing && g_vid_eof) session_seek_locked(s, 0);
        session_set_paused_locked(s, !playing);
    }
    LeaveCriticalSection(&g_media_lock);
    return playing;
}

/* Un video abierto en silencio no tiene sesion de audio: se crea al quitar el silencio. */
int32_t navaja_win32_video_set_muted(int32_t muted) {
    ensure_media_lock();
    EnterCriticalSection(&g_media_lock);
    VideoSession *s = g_active_session;
    if (s) {
        if (s->aud) {
            InterlockedExchange(&s->aud->gain_pct, muted ? 0 : 100);
        } else if (!muted) {
            s->aud = audio_session_start(s->path, 100, s->paused || g_vid_eof, video_position_locked(), 0);
        }
    }
    LeaveCriticalSection(&g_media_lock);
    return muted ? 1 : 0;
}

int32_t navaja_win32_video_codec(uint8_t *out, size_t cap) {
    ensure_media_lock();
    if (!out || cap == 0) return 0;
    int32_t n = 0;
    EnterCriticalSection(&g_media_lock);
    size_t len = strlen(g_vid_codec);
    if (len > cap) len = cap;
    if (len > 0) memcpy(out, g_vid_codec, len);
    n = (int32_t)len;
    LeaveCriticalSection(&g_media_lock);
    return n;
}

/* =========================================================================
 * Lector de PDF con Windows.Data.Pdf (componente del sistema, sin DLL de terceros)
 *
 * El hilo de interfaz es STA o aun no tiene COM: iniciar ahi un MTA romperia los dialogos de
 * archivo. Todo WinRT vive en un hilo MTA propio y las llamadas esperan su respuesta.
 * ========================================================================= */

typedef __x_ABI_CWindows_CData_CPdf_CIPdfDocument PdfDoc;
typedef __x_ABI_CWindows_CData_CPdf_CIPdfDocumentStatics PdfDocStatics;
typedef __x_ABI_CWindows_CData_CPdf_CIPdfPage PdfPage;
typedef __x_ABI_CWindows_CData_CPdf_CIPdfPageRenderOptions PdfRenderOptions;
typedef __x_ABI_CWindows_CStorage_CStreams_CIRandomAccessStream RaStream;
typedef __FIAsyncOperation_1_Windows__CData__CPdf__CPdfDocument PdfLoadOp;

static const IID PDF_IID_IRandomAccessStream =
    {0x905a0fe1, 0xbc53, 0x11df, {0x8c, 0x49, 0x00, 0x1e, 0x4f, 0xc6, 0x86, 0xda}};
static const IID PDF_IID_IPdfDocumentStatics =
    {0x433a0b5f, 0xc007, 0x4788, {0x90, 0xf2, 0x08, 0x14, 0x3d, 0x92, 0x25, 0x99}};
static const IID PDF_IID_IPdfPageRenderOptions =
    {0x3c98056f, 0xb7cf, 0x4c29, {0x9a, 0x04, 0x52, 0xd9, 0x02, 0x67, 0xf4, 0x25}};
static const IID PDF_IID_IAsyncInfo =
    {0x00000036, 0x0000, 0x0000, {0xc0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46}};
static const GUID PDF_BMP_ENCODER_ID =
    {0x69be8bb4, 0xd66d, 0x47c8, {0x86, 0x5a, 0xed, 0x15, 0x89, 0x43, 0x37, 0x82}};

#define PDF_ERR (-1)
#define PDF_ERR_SMALL_BUFFER (-2)
#define PDF_ERR_CLOUD_ONLY (-3)
#define PDF_ERR_PASSWORD (-4)
#define PDF_ASYNC_TIMEOUT_MS 20000u
/* Lo que devuelve Windows.Data.Pdf ante un documento cifrado (medido; no figura en el SDK). */
#define PDF_E_NEEDS_PASSWORD ((HRESULT)0x80048040L)

typedef enum { PDF_JOB_NONE, PDF_JOB_OPEN, PDF_JOB_RENDER, PDF_JOB_CLOSE, PDF_JOB_QUIT } PdfJobKind;

typedef struct {
    PdfJobKind kind;
    const wchar_t *path;
    uint32_t page, max_w, max_h;
    int32_t dark;
    uint8_t *out;
    size_t cap;
    uint64_t *dims;
    int32_t result;
} PdfJob;

/* Solo los toca el hilo de interfaz (trabajo y eventos) o el hilo PDF (documento). */
static HANDLE g_pdf_thread = NULL;
static HANDLE g_pdf_request = NULL;
static HANDLE g_pdf_done = NULL;
static PdfJob g_pdf_job;
static RaStream *g_pdf_stream = NULL;
static PdfDoc *g_pdf_doc = NULL;
static uint32_t g_pdf_pages = 0;
/* Pixeles que devuelve Windows por cada unidad pedida: sigue al DPI y se corrige con lo medido. */
static double g_pdf_px_scale = 0.0;

static HRESULT pdf_wait_async(IUnknown *op) {
    IAsyncInfo *info = NULL;
    HRESULT hr = IUnknown_QueryInterface(op, &PDF_IID_IAsyncInfo, (void **)&info);
    if (FAILED(hr)) return hr;
    AsyncStatus st = Started;
    ULONGLONG deadline = GetTickCount64() + PDF_ASYNC_TIMEOUT_MS;
    int cancelled = 0;
    for (;;) {
        hr = IAsyncInfo_get_Status(info, &st);
        if (FAILED(hr) || st != Started) break;
        if (GetTickCount64() > deadline) {
            if (cancelled) break;
            IAsyncInfo_Cancel(info);
            cancelled = 1;
            deadline = GetTickCount64() + 1000;
        }
        Sleep(1);
    }
    if (SUCCEEDED(hr) && st == Error) {
        HRESULT code = E_FAIL;
        IAsyncInfo_get_ErrorCode(info, &code);
        hr = FAILED(code) ? code : E_FAIL;
    } else if (SUCCEEDED(hr) && st != Completed) {
        hr = E_ABORT;
    }
    IAsyncInfo_Release(info);
    return hr;
}

static void pdf_do_close(void) {
    if (g_pdf_doc) __x_ABI_CWindows_CData_CPdf_CIPdfDocument_Release(g_pdf_doc);
    if (g_pdf_stream) __x_ABI_CWindows_CStorage_CStreams_CIRandomAccessStream_Release(g_pdf_stream);
    g_pdf_doc = NULL;
    g_pdf_stream = NULL;
    g_pdf_pages = 0;
}

static int32_t pdf_do_open(const wchar_t *path) {
    pdf_do_close();
    HRESULT hr = CreateRandomAccessStreamOnFile(path, FileAccessMode_Read, &PDF_IID_IRandomAccessStream, (void **)&g_pdf_stream);
    if (FAILED(hr) || !g_pdf_stream) return PDF_ERR;

    static const wchar_t cls[] = L"Windows.Data.Pdf.PdfDocument";
    HSTRING_HEADER hdr;
    HSTRING name = NULL;
    PdfDocStatics *statics = NULL;
    PdfLoadOp *op = NULL;
    hr = WindowsCreateStringReference(cls, ARRAYSIZE(cls) - 1, &hdr, &name);
    if (SUCCEEDED(hr)) hr = RoGetActivationFactory(name, &PDF_IID_IPdfDocumentStatics, (void **)&statics);
    if (SUCCEEDED(hr)) {
        hr = __x_ABI_CWindows_CData_CPdf_CIPdfDocumentStatics_LoadFromStreamAsync(statics, g_pdf_stream, &op);
        __x_ABI_CWindows_CData_CPdf_CIPdfDocumentStatics_Release(statics);
    }
    if (SUCCEEDED(hr)) {
        hr = pdf_wait_async((IUnknown *)op);
        if (SUCCEEDED(hr)) hr = __FIAsyncOperation_1_Windows__CData__CPdf__CPdfDocument_GetResults(op, &g_pdf_doc);
        __FIAsyncOperation_1_Windows__CData__CPdf__CPdfDocument_Release(op);
    }
    UINT32 pages = 0;
    if (SUCCEEDED(hr) && g_pdf_doc) __x_ABI_CWindows_CData_CPdf_CIPdfDocument_get_PageCount(g_pdf_doc, &pages);
    if (pages == 0 || pages > 0x7FFFFFFF) {
        pdf_do_close();
        return hr == PDF_E_NEEDS_PASSWORD || hr == HRESULT_FROM_WIN32(ERROR_WRONG_PASSWORD) ? PDF_ERR_PASSWORD : PDF_ERR;
    }
    g_pdf_pages = pages;
    return (int32_t)pages;
}

static PdfRenderOptions *pdf_render_options(uint32_t w, uint32_t h) {
    static const wchar_t cls[] = L"Windows.Data.Pdf.PdfPageRenderOptions";
    HSTRING_HEADER hdr;
    HSTRING name = NULL;
    IInspectable *obj = NULL;
    PdfRenderOptions *opts = NULL;
    if (FAILED(WindowsCreateStringReference(cls, ARRAYSIZE(cls) - 1, &hdr, &name))) return NULL;
    if (FAILED(RoActivateInstance(name, &obj)) || !obj) return NULL;
    IInspectable_QueryInterface(obj, &PDF_IID_IPdfPageRenderOptions, (void **)&opts);
    IInspectable_Release(obj);
    if (!opts) return NULL;
    if (FAILED(__x_ABI_CWindows_CData_CPdf_CIPdfPageRenderOptions_put_DestinationWidth(opts, w)) ||
        FAILED(__x_ABI_CWindows_CData_CPdf_CIPdfPageRenderOptions_put_DestinationHeight(opts, h)) ||
        FAILED(__x_ABI_CWindows_CData_CPdf_CIPdfPageRenderOptions_put_BitmapEncoderId(opts, PDF_BMP_ENCODER_ID))) {
        __x_ABI_CWindows_CData_CPdf_CIPdfPageRenderOptions_Release(opts);
        return NULL;
    }
    return opts;
}

/* Pinta la pagina como BMP en memoria. Devuelve el IStream (lo libera quien llama) o NULL. */
static IStream *pdf_render_bmp(PdfPage *page, uint32_t w, uint32_t h) {
    PdfRenderOptions *opts = pdf_render_options(w, h);
    if (!opts) return NULL;
    IStream *mem = NULL;
    RaStream *ras = NULL;
    __x_ABI_CWindows_CFoundation_CIAsyncAction *op = NULL;
    HRESULT hr = CreateStreamOnHGlobal(NULL, TRUE, &mem);
    if (SUCCEEDED(hr)) hr = CreateRandomAccessStreamOverStream(mem, BSOS_DEFAULT, &PDF_IID_IRandomAccessStream, (void **)&ras);
    if (SUCCEEDED(hr)) hr = __x_ABI_CWindows_CData_CPdf_CIPdfPage_RenderWithOptionsToStreamAsync(page, ras, opts, &op);
    if (SUCCEEDED(hr)) {
        hr = pdf_wait_async((IUnknown *)op);
        __x_ABI_CWindows_CFoundation_CIAsyncAction_Release(op);
    }
    if (ras) __x_ABI_CWindows_CStorage_CStreams_CIRandomAccessStream_Release(ras);
    __x_ABI_CWindows_CData_CPdf_CIPdfPageRenderOptions_Release(opts);
    if (FAILED(hr) && mem) {
        IStream_Release(mem);
        mem = NULL;
    }
    return mem;
}

typedef struct {
    const uint8_t *px;
    uint32_t w, h, bpp;
    size_t stride;
    int bottom_up;
} BmpView;

static int bmp_parse(const uint8_t *b, size_t len, BmpView *v) {
    if (!b || len < 54 || b[0] != 'B' || b[1] != 'M') return 0;
    uint32_t off;
    int32_t w, h;
    uint16_t bits;
    memcpy(&off, b + 10, 4);
    memcpy(&w, b + 18, 4);
    memcpy(&h, b + 22, 4);
    memcpy(&bits, b + 28, 2);
    if (w <= 0 || h == 0 || h == INT32_MIN || w > 32768 || h > 32768 || h < -32768) return 0;
    if (bits != 24 && bits != 32) return 0;
    v->w = (uint32_t)w;
    v->h = (uint32_t)(h < 0 ? -h : h);
    v->bpp = bits / 8u;
    v->stride = ((size_t)v->w * v->bpp + 3u) & ~(size_t)3u;
    v->bottom_up = h > 0;
    if (off > len || v->stride * v->h > len - off) return 0;
    v->px = b + off;
    return 1;
}

static void bmp_to_rgba(const BmpView *v, int invert, uint8_t *out) {
    const uint8_t flip = invert ? 0xFF : 0x00;
    for (uint32_t y = 0; y < v->h; y++) {
        const uint8_t *src = v->px + (size_t)(v->bottom_up ? v->h - 1u - y : y) * v->stride;
        uint8_t *dst = out + (size_t)y * v->w * 4u;
        for (uint32_t x = 0; x < v->w; x++, src += v->bpp, dst += 4) {
            dst[0] = src[2] ^ flip;
            dst[1] = src[1] ^ flip;
            dst[2] = src[0] ^ flip;
            dst[3] = 255;
        }
    }
}

static double pdf_initial_px_scale(void) {
    UINT dpi = GetDpiForSystem();
    return dpi >= 96 ? dpi / 96.0 : 1.0;
}

static int32_t pdf_do_render(const PdfJob *job) {
    if (!g_pdf_doc || job->page >= g_pdf_pages) return PDF_ERR;
    PdfPage *page = NULL;
    if (FAILED(__x_ABI_CWindows_CData_CPdf_CIPdfDocument_GetPage(g_pdf_doc, job->page, &page)) || !page) return PDF_ERR;
    __x_ABI_CWindows_CFoundation_CSize size = {0, 0};
    __x_ABI_CWindows_CData_CPdf_CIPdfPage_get_Size(page, &size);

    int32_t result = PDF_ERR;
    if (g_pdf_px_scale <= 0.0) g_pdf_px_scale = pdf_initial_px_scale();
    /* Si la escala real no era la supuesta (otro monitor, otro DPI), el segundo intento la usa medida. */
    for (int attempt = 0; attempt < 3 && size.Width > 0.0f && size.Height > 0.0f; attempt++) {
        double fit_w = job->max_w / g_pdf_px_scale / size.Width;
        double fit_h = job->max_h / g_pdf_px_scale / size.Height;
        double fit = fit_w < fit_h ? fit_w : fit_h;
        uint32_t req_w = (uint32_t)(size.Width * fit);
        uint32_t req_h = (uint32_t)(size.Height * fit);
        if (req_w < 1) req_w = 1;
        if (req_h < 1) req_h = 1;

        IStream *mem = pdf_render_bmp(page, req_w, req_h);
        if (!mem) break;
        STATSTG stat;
        HGLOBAL block = NULL;
        ZeroMemory(&stat, sizeof(stat));
        HRESULT hr = IStream_Stat(mem, &stat, STATFLAG_NONAME);
        if (SUCCEEDED(hr)) hr = GetHGlobalFromStream(mem, &block);
        const uint8_t *bytes = SUCCEEDED(hr) ? (const uint8_t *)GlobalLock(block) : NULL;
        BmpView bmp;
        int again = 0;
        if (bmp_parse(bytes, (size_t)stat.cbSize.QuadPart, &bmp)) {
            double measured_w = (double)bmp.w / req_w;
            double measured_h = (double)bmp.h / req_h;
            double measured = measured_w > measured_h ? measured_w : measured_h;
            int too_big = bmp.w > job->max_w || bmp.h > job->max_h;
            int too_small = measured < g_pdf_px_scale * 0.95;
            if ((too_big || too_small) && attempt < 2 && req_w >= 32 && req_h >= 32) {
                g_pdf_px_scale = measured;
                again = 1;
            } else if (!too_big) {
                size_t needed = (size_t)bmp.w * bmp.h * 4u;
                job->dims[0] = bmp.w;
                job->dims[1] = bmp.h;
                if (needed > INT32_MAX) {
                    result = PDF_ERR;
                } else if (needed > job->cap) {
                    result = PDF_ERR_SMALL_BUFFER;
                } else {
                    bmp_to_rgba(&bmp, job->dark != 0, job->out);
                    result = (int32_t)needed;
                }
            }
        }
        if (bytes) GlobalUnlock(block);
        IStream_Release(mem);
        if (!again) break;
    }
    __x_ABI_CWindows_CData_CPdf_CIPdfPage_Release(page);
    return result;
}

/* El primer dibujo de Windows.Data.Pdf tarda ~250 ms (crea su dispositivo grafico). Se hace nada
 * mas abrir, sin bloquear a quien abrio, para que se solape con la creacion de la ventana. */
static void pdf_warm_up(void) {
    static int done = 0;
    static uint8_t px[64 * 64 * 4];
    if (done || !g_pdf_doc) return;
    done = 1;
    uint64_t dims[2];
    PdfJob job = {.kind = PDF_JOB_RENDER, .max_w = 64, .max_h = 64, .out = px, .cap = sizeof(px), .dims = dims};
    pdf_do_render(&job);
}

static DWORD WINAPI pdf_thread(LPVOID param) {
    (void)param;
    int ready = SUCCEEDED(RoInitialize(RO_INIT_MULTITHREADED));
    for (int quit = 0; !quit;) {
        WaitForSingleObject(g_pdf_request, INFINITE);
        g_pdf_job.result = ready ? 0 : PDF_ERR;
        if (ready && g_pdf_job.kind == PDF_JOB_OPEN) g_pdf_job.result = pdf_do_open(g_pdf_job.path);
        if (ready && g_pdf_job.kind == PDF_JOB_RENDER) g_pdf_job.result = pdf_do_render(&g_pdf_job);
        if (g_pdf_job.kind == PDF_JOB_CLOSE) pdf_do_close();
        if (g_pdf_job.kind == PDF_JOB_QUIT) {
            pdf_do_close();
            if (ready) RoUninitialize();
            quit = 1;
        }
        int opened = g_pdf_job.kind == PDF_JOB_OPEN;
        SetEvent(g_pdf_done);
        if (opened) pdf_warm_up();
    }
    return 0;
}

static int pdf_thread_start(void) {
    if (g_pdf_thread) return 1;
    if (!g_pdf_request) g_pdf_request = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (!g_pdf_done) g_pdf_done = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (!g_pdf_request || !g_pdf_done) return 0;
    g_pdf_thread = CreateThread(NULL, 0, pdf_thread, NULL, 0, NULL);
    return g_pdf_thread != NULL;
}

/* Las esperas de WinRT ya tienen tope, asi que el hilo siempre contesta. */
static int32_t pdf_run(PdfJob job) {
    if (!pdf_thread_start()) return PDF_ERR;
    g_pdf_job = job;
    SetEvent(g_pdf_request);
    WaitForSingleObject(g_pdf_done, INFINITE);
    int32_t result = g_pdf_job.result;
    ZeroMemory(&g_pdf_job, sizeof(g_pdf_job));
    return result;
}

/* Numero de paginas; <= 0 si falla (-3 solo en la nube, -4 con contrasena). */
int32_t navaja_win32_pdf_open(const uint8_t *path_utf8, size_t len) {
    if (!path_utf8 || len == 0) return PDF_ERR;
    if (navaja_win32_is_cloud_only(path_utf8, len) != 0) return PDF_ERR_CLOUD_ONLY;
    wchar_t *path = navaja_fs_extended_path(path_utf8, len);
    if (!path) return PDF_ERR;
    PdfJob job = {.kind = PDF_JOB_OPEN, .path = path};
    int32_t pages = pdf_run(job);
    free(path);
    return pages;
}

/* Bytes RGBA escritos, -2 si `cap` no llega (con las medidas en `dims_out`) o -1 si falla. */
int32_t navaja_win32_pdf_render_rgba(uint32_t page_index, uint32_t max_w, uint32_t max_h, int32_t dark_invert,
                                     uint8_t *out_rgba, size_t cap, uint64_t *dims_out, size_t dims_len) {
    if (!dims_out || dims_len < 2 || (!out_rgba && cap > 0) || max_w == 0 || max_h == 0 || !g_pdf_thread) return PDF_ERR;
    PdfJob job = {.kind = PDF_JOB_RENDER, .page = page_index, .max_w = max_w, .max_h = max_h,
                  .dark = dark_invert, .out = out_rgba, .cap = cap, .dims = dims_out};
    return pdf_run(job);
}

void navaja_win32_pdf_close(void) {
    if (!g_pdf_thread) return;
    PdfJob job = {.kind = PDF_JOB_CLOSE};
    pdf_run(job);
}

static void pdf_shutdown(void) {
    if (g_pdf_thread) {
        PdfJob job = {.kind = PDF_JOB_QUIT};
        pdf_run(job);
        WaitForSingleObject(g_pdf_thread, 2000);
        CloseHandle(g_pdf_thread);
        g_pdf_thread = NULL;
    }
    if (g_pdf_request) CloseHandle(g_pdf_request);
    if (g_pdf_done) CloseHandle(g_pdf_done);
    g_pdf_request = NULL;
    g_pdf_done = NULL;
}

static void icon_shutdown(void);
static void watch_shutdown(void);

/* Al salir (ventana ya cerrada): cierra todo y da un margen acotado a los hilos para soltar MF/WASAPI. */
int32_t navaja_win32_media_shutdown(void) {
    watch_shutdown();
    icon_shutdown();
    pdf_shutdown();
    navaja_win32_video_close();
    navaja_win32_audio_close();
    for (int i = 0; i < 150 && g_media_threads > 0; i++) Sleep(10);
    if (g_media_threads > 0) return 0;
    if (InterlockedExchange(&g_mf_kept, 0)) MFShutdown();
    return 1;
}

/* =========================================================================
 * Papelera reversible (nunca borra de forma permanente sin avisar)
 * ========================================================================= */

int32_t navaja_win32_trash_file(const uint8_t *path_utf8, size_t len) {
    wchar_t raw[2048];
    wchar_t full[2050];
    if (!copy_utf8_path(path_utf8, len, raw, 2048)) return 0;
    DWORD n = GetFullPathNameW(raw, 2048, full, NULL);
    if (n == 0 || n >= 2048) return 0;
    full[n] = L'\0';
    full[n + 1] = L'\0'; /* pFrom es una lista: exige doble terminador */
    DWORD attrs = GetFileAttributesW(full);
    if (attrs == INVALID_FILE_ATTRIBUTES || (attrs & FILE_ATTRIBUTE_DIRECTORY)) return 0;

    /* Las unidades de red y extraibles pueden no tener Papelera: ahi FOF_ALLOWUNDO borraria de verdad. */
    wchar_t root[MAX_PATH];
    if (!GetVolumePathNameW(full, root, MAX_PATH) || GetDriveTypeW(root) != DRIVE_FIXED) return 0;

    SHFILEOPSTRUCTW op;
    ZeroMemory(&op, sizeof(op));
    op.hwnd = g_hwnd;
    op.wFunc = FO_DELETE;
    op.pFrom = full;
    /* WANTNUKEWARNING: si no cabe en la Papelera, Windows pregunta en vez de destruirlo. */
    op.fFlags = FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_NOERRORUI | FOF_SILENT | FOF_WANTNUKEWARNING;
    if (SHFileOperationW(&op) != 0 || op.fAnyOperationsAborted) return 0;
    return GetFileAttributesW(full) == INVALID_FILE_ATTRIBUTES ? 1 : 0;
}

/* =========================================================================
 * Fijar delante, barra de titulo y carpetas conocidas
 * ========================================================================= */

/* Fija o suelta la misma ventana, sin recrearla. Devuelve el estado real (WS_EX_TOPMOST). */
int32_t navaja_win32_set_pinned(int32_t on) {
    if (!g_hwnd) return 0;
    SetWindowPos(g_hwnd, on ? HWND_TOPMOST : HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    g_pinned = (GetWindowLongPtrW(g_hwnd, GWL_EXSTYLE) & WS_EX_TOPMOST) ? 1 : 0;
    return g_pinned;
}

/* `rgb` es 0xRRGGBB. Devuelve lo aceptado: 1 modo oscuro, 2 color de la barra. */
int32_t navaja_win32_set_caption(uint32_t rgb, int32_t dark) {
    if (!g_hwnd) return 0;
    g_caption_dark = dark ? TRUE : FALSE;
    g_caption_color = RGB((rgb >> 16) & 0xFF, (rgb >> 8) & 0xFF, rgb & 0xFF);
    g_caption_set = 1;
    return caption_apply(g_hwnd);
}

/* Ruta real de una carpeta conocida, aunque OneDrive o el usuario la hayan movido.
 * 0 Escritorio, 1 Descargas, 2 Documentos, 3 Imagenes, 4 Videos, 5 Musica, 6 Inicio. */
int32_t navaja_win32_known_folder(uint32_t which, uint8_t *out, size_t cap) {
    static const GUID ids[7] = {
        {0xB4BFCC3A, 0xDB2C, 0x424C, {0xB0, 0x29, 0x7F, 0xE9, 0x9A, 0x87, 0xC6, 0x41}},
        {0x374DE290, 0x123F, 0x4565, {0x91, 0x64, 0x39, 0xC4, 0x92, 0x5E, 0x46, 0x7B}},
        {0xFDD39AD0, 0x238F, 0x46AF, {0xAD, 0xB4, 0x6C, 0x85, 0x48, 0x03, 0x69, 0xC7}},
        {0x33E28130, 0x4E1E, 0x4676, {0x83, 0x5A, 0x98, 0x39, 0x5C, 0x3B, 0xC3, 0xBB}},
        {0x18989B1D, 0x99B5, 0x455B, {0x84, 0x1C, 0xAB, 0x7C, 0x74, 0xE4, 0xDD, 0xFC}},
        {0x4BD8D571, 0x6D19, 0x48D3, {0xBE, 0x97, 0x42, 0x22, 0x20, 0x08, 0x0E, 0x43}},
        {0x5E6C858F, 0x0E22, 0x4760, {0x9A, 0xFE, 0xEA, 0x33, 0x17, 0xB6, 0x71, 0x73}},
    };
    if (which >= 7 || !out || cap == 0) return 0;
    PWSTR wide = NULL;
    int32_t res = 0;
    if (SUCCEEDED(SHGetKnownFolderPath(&ids[which], 0, NULL, &wide)) && wide) {
        int wlen = (int)wcslen(wide);
        int n = WideCharToMultiByte(CP_UTF8, 0, wide, wlen, NULL, 0, NULL, NULL);
        if (n > 0 && (size_t)n <= cap) res = WideCharToMultiByte(CP_UTF8, 0, wide, wlen, (char *)out, n, NULL, NULL);
    }
    CoTaskMemFree(wide);
    return res;
}

/* =========================================================================
 * Arrastrar archivos hacia otras aplicaciones
 * ========================================================================= */

static const GUID BHID_DATA_OBJECT = {0xb8c0bd9f, 0xed24, 0x455c, {0x83, 0xe6, 0xd5, 0x39, 0x0c, 0x4f, 0xe8, 0xc4}};
static const IID IID_NAVAJA_UNKNOWN = {0x00000000, 0x0000, 0x0000, {0xC0, 0, 0, 0, 0, 0, 0, 0x46}};
static const IID IID_NAVAJA_DROP_SOURCE = {0x00000121, 0x0000, 0x0000, {0xC0, 0, 0, 0, 0, 0, 0, 0x46}};
static const IID IID_NAVAJA_DATA_OBJECT = {0x0000010e, 0x0000, 0x0000, {0xC0, 0, 0, 0, 0, 0, 0, 0x46}};

static HRESULT STDMETHODCALLTYPE drop_source_qi(IDropSource *self, REFIID riid, void **out) {
    if (IsEqualIID(riid, &IID_NAVAJA_UNKNOWN) || IsEqualIID(riid, &IID_NAVAJA_DROP_SOURCE)) {
        *out = self;
        return S_OK;
    }
    *out = NULL;
    return E_NOINTERFACE;
}
/* Unico y estatico: vive tanto como el proceso */
static ULONG STDMETHODCALLTYPE drop_source_ref(IDropSource *self) { (void)self; return 1; }
static HRESULT STDMETHODCALLTYPE drop_source_continue(IDropSource *self, BOOL esc, DWORD keys) {
    (void)self;
    if (esc || (keys & MK_RBUTTON)) return DRAGDROP_S_CANCEL;
    return (keys & MK_LBUTTON) ? S_OK : DRAGDROP_S_DROP;
}
static HRESULT STDMETHODCALLTYPE drop_source_feedback(IDropSource *self, DWORD effect) {
    (void)self; (void)effect;
    return DRAGDROP_S_USEDEFAULTCURSORS;
}
static IDropSourceVtbl g_drop_source_vtbl = {
    drop_source_qi, drop_source_ref, drop_source_ref, drop_source_continue, drop_source_feedback
};
static IDropSource g_drop_source = { &g_drop_source_vtbl };

/* UTF-8 (no terminado en 0) -> ruta absoluta sin prefijo, que es la que entiende la Shell. */
static int shell_path(const uint8_t *path_utf8, size_t len, wchar_t *out, DWORD cap) {
    wchar_t raw[2048];
    if (!copy_utf8_path(path_utf8, len, raw, 2048)) return 0;
    DWORD n = GetFullPathNameW(raw, cap, out, NULL);
    return n > 0 && n < cap;
}

/* 1 si en ese punto del area cliente (pixeles) se ve esta ventana, barra de titulo incluida, y no otra encima. */
int32_t navaja_win32_is_ours_at(int32_t x, int32_t y) {
    POINT pt = {x, y};
    if (!g_hwnd || !ClientToScreen(g_hwnd, &pt)) return 1;
    return GetAncestor(WindowFromPoint(pt), GA_ROOT) == g_hwnd;
}

/* `paths` lleva `count` rutas UTF-8 separadas por un byte 0. Bloquea hasta soltar o cancelar.
 * 1 soltado, 0 cancelado, -1 no se pudo empezar. */
int32_t navaja_win32_drag_out(const uint8_t *paths, size_t len, uint32_t count) {
    if (!g_hwnd || !paths || len == 0 || count == 0 || count > 4096 || g_dropped_by_us) return -1;
    /* Sin el boton pulsado, Windows soltaria al instante donde estuviera el puntero */
    if (!(GetKeyState(VK_LBUTTON) & 0x8000)) return 0;
    static int ole_ready = 0;
    if (!ole_ready) {
        if (FAILED(OleInitialize(NULL))) return -1;
        ole_ready = 1;
    }
    PIDLIST_ABSOLUTE *ids = (PIDLIST_ABSOLUTE *)calloc(count, sizeof(PIDLIST_ABSOLUTE));
    if (!ids) return -1;

    UINT ready = 0;
    size_t pos = 0;
    while (pos < len && ready < count) {
        size_t end = pos;
        while (end < len && paths[end] != 0) end++;
        wchar_t full[2048];
        if (!shell_path(paths + pos, end - pos, full, 2048) ||
            FAILED(SHParseDisplayName(full, NULL, &ids[ready], 0, NULL)) || !ids[ready]) break;
        ready++;
        pos = end + 1;
    }

    int32_t res = -1;
    IShellItemArray *items = NULL;
    IDataObject *data = NULL;
    /* Todos o ninguno: soltar solo una parte de la seleccion pasaria desapercibido */
    if (ready == count && SUCCEEDED(SHCreateShellItemArrayFromIDLists(count, (LPCITEMIDLIST *)ids, &items)) &&
        SUCCEEDED(IShellItemArray_BindToHandler(items, NULL, &BHID_DATA_OBJECT, &IID_NAVAJA_DATA_OBJECT, (void **)&data))) {
        DWORD effect = 0;
        g_dropped_by_us = 1;
        HRESULT hr = DoDragDrop(data, &g_drop_source, DROPEFFECT_COPY | DROPEFFECT_MOVE | DROPEFFECT_LINK, &effect);
        /* Si se solto sobre nosotros, el aviso puede seguir en la cola */
        MSG m;
        while (PeekMessageW(&m, g_hwnd, WM_DROPFILES, WM_DROPFILES, PM_REMOVE)) DispatchMessageW(&m);
        g_dropped_by_us = 0;
        res = hr == DRAGDROP_S_DROP ? 1 : (hr == DRAGDROP_S_CANCEL ? 0 : -1);
        /* El arrastre se trago el fin de la pulsacion: que la interfaz no crea que sigue apretada */
        POINT pt;
        GetCursorPos(&pt);
        ScreenToClient(g_hwnd, &pt);
        PostMessageW(g_hwnd, WM_LBUTTONUP, 0, MAKELPARAM(pt.x, pt.y));
    }
    if (data) IDataObject_Release(data);
    if (items) IShellItemArray_Release(items);
    for (UINT i = 0; i < count; i++) CoTaskMemFree((void *)ids[i]);
    free(ids);
    return res;
}

/* =========================================================================
 * Iconos reales de Windows (.exe, .lnk, .msi, .url, .ico) en un hilo aparte
 * ========================================================================= */

#define ICON_PX 48
#define ICON_BYTES (ICON_PX * ICON_PX * 4)
#define ICON_SLOTS 64

static const IID IID_NAVAJA_IMAGE_FACTORY = {0xbcc18b79, 0xba16, 0x442f, {0x80, 0xc4, 0x8a, 0x59, 0xc3, 0x0c, 0x46, 0x3b}};

typedef enum { ICON_EMPTY = 0, ICON_WAITING, ICON_READY, ICON_FAILED } IconState;
typedef struct {
    wchar_t *path;
    IconState state;
    uint64_t used;
    uint8_t rgba[ICON_BYTES];
} IconSlot;

static IconSlot *g_icons = NULL; /* ICON_SLOTS; se reserva con el primer icono pedido */
static uint64_t g_icon_clock = 0;
static HANDLE g_icon_wake = NULL;
static HANDLE g_icon_thread = NULL;
static volatile LONG g_icon_stop = 0;

static int icon_extract(const wchar_t *path, uint8_t *rgba) {
    IShellItemImageFactory *factory = NULL;
    if (FAILED(SHCreateItemFromParsingName(path, NULL, &IID_NAVAJA_IMAGE_FACTORY, (void **)&factory)) || !factory) return 0;
    SIZE want = { ICON_PX, ICON_PX };
    HBITMAP bmp = NULL;
    HRESULT hr = IShellItemImageFactory_GetImage(factory, want, SIIGBF_ICONONLY, &bmp);
    IShellItemImageFactory_Release(factory);
    if (FAILED(hr) || !bmp) return 0;

    int ok = 0;
    BITMAP bm;
    HDC dc = GetDC(NULL);
    if (dc && GetObjectW(bmp, sizeof(bm), &bm) > 0 && bm.bmWidth == ICON_PX && bm.bmHeight == ICON_PX) {
        BITMAPINFO bi;
        ZeroMemory(&bi, sizeof(bi));
        bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bi.bmiHeader.biWidth = ICON_PX;
        bi.bmiHeader.biHeight = -ICON_PX;
        bi.bmiHeader.biPlanes = 1;
        bi.bmiHeader.biBitCount = 32;
        bi.bmiHeader.biCompression = BI_RGB;
        ok = GetDIBits(dc, bmp, 0, ICON_PX, rgba, &bi, DIB_RGB_COLORS) == ICON_PX;
    }
    if (dc) ReleaseDC(NULL, dc);
    DeleteObject(bmp);
    if (!ok) return 0;

    int any_alpha = 0;
    for (size_t i = 3; i < ICON_BYTES; i += 4) any_alpha |= rgba[i];
    for (size_t i = 0; i < ICON_BYTES; i += 4) {
        uint32_t a = any_alpha ? rgba[i + 3] : 255;
        uint8_t blue = rgba[i];
        rgba[i] = rgba[i + 2];
        rgba[i + 2] = blue;
        rgba[i + 3] = (uint8_t)a;
        /* La Shell entrega el color ya multiplicado por la opacidad */
        for (size_t c = 0; a > 0 && a < 255 && c < 3; c++) {
            uint32_t v = (rgba[i + c] * 255u + a / 2) / a;
            rgba[i + c] = (uint8_t)(v > 255 ? 255 : v);
        }
    }
    return 1;
}

static DWORD WINAPI icon_worker(LPVOID param) {
    (void)param;
    HRESULT co = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    static uint8_t rgba[ICON_BYTES];
    while (!g_icon_stop) {
        wchar_t *path = NULL;
        EnterCriticalSection(&g_lock);
        for (int i = 0; i < ICON_SLOTS && !path; i++) {
            if (g_icons[i].state == ICON_WAITING) path = _wcsdup(g_icons[i].path);
        }
        LeaveCriticalSection(&g_lock);
        if (path) {
            int ok = icon_extract(path, rgba);
            EnterCriticalSection(&g_lock);
            for (int i = 0; i < ICON_SLOTS; i++) {
                IconSlot *slot = &g_icons[i];
                if (slot->state != ICON_WAITING || wcscmp(slot->path, path) != 0) continue;
                if (ok) memcpy(slot->rgba, rgba, ICON_BYTES);
                slot->state = ok ? ICON_READY : ICON_FAILED;
            }
            LeaveCriticalSection(&g_lock);
            wake_ui();
            free(path);
            continue;
        }
        if (MsgWaitForMultipleObjects(1, &g_icon_wake, FALSE, INFINITE, QS_ALLINPUT) == WAIT_OBJECT_0 + 1) {
            MSG m;
            while (PeekMessageW(&m, NULL, 0, 0, PM_REMOVE)) DispatchMessageW(&m);
        }
    }
    if (SUCCEEDED(co)) CoUninitialize();
    return 0;
}

/* Icono de 48x48 en RGBA. 1 copiado en `out_rgba`, 0 en camino (volver a pedirlo), -1 no lo hay.
 * Nunca toca un archivo que solo este en OneDrive. */
int32_t navaja_win32_shell_icon(const uint8_t *path_utf8, size_t len, uint8_t *out_rgba, size_t cap) {
    wchar_t full[2048];
    if (!out_rgba || cap < ICON_BYTES || !shell_path(path_utf8, len, full, 2048)) return -1;
    if (navaja_fs_is_cloud_only(path_utf8, len)) return -1;
    ensure_lock();
    if (!g_icons) {
        g_icons = (IconSlot *)calloc(ICON_SLOTS, sizeof(IconSlot));
        g_icon_wake = CreateEventW(NULL, FALSE, FALSE, NULL);
        if (g_icons && g_icon_wake) g_icon_thread = CreateThread(NULL, 0, icon_worker, NULL, 0, NULL);
    }
    if (!g_icon_thread) return -1;

    int32_t res = 0;
    EnterCriticalSection(&g_lock);
    IconSlot *slot = NULL;
    IconSlot *oldest = &g_icons[0];
    for (int i = 0; i < ICON_SLOTS && !slot; i++) {
        if (g_icons[i].path && wcscmp(g_icons[i].path, full) == 0) slot = &g_icons[i];
        if (g_icons[i].used < oldest->used) oldest = &g_icons[i];
    }
    if (!slot) {
        slot = oldest;
        free(slot->path);
        slot->path = _wcsdup(full);
        slot->state = slot->path ? ICON_WAITING : ICON_EMPTY;
        SetEvent(g_icon_wake);
    }
    slot->used = ++g_icon_clock;
    if (slot->state == ICON_READY) {
        memcpy(out_rgba, slot->rgba, ICON_BYTES);
        res = 1;
    } else if (slot->state != ICON_WAITING) {
        res = -1;
    }
    LeaveCriticalSection(&g_lock);
    return res;
}

static void icon_shutdown(void) {
    if (!g_icon_thread) return;
    InterlockedExchange(&g_icon_stop, 1);
    SetEvent(g_icon_wake);
    /* Un disco de red parado puede retener el hilo: el proceso sale igual */
    WaitForSingleObject(g_icon_thread, 1000);
    CloseHandle(g_icon_thread);
    g_icon_thread = NULL;
}

/* Muestra un aviso grafico nativo si D3D12 no pudo abrir la ventana (en SUBSYSTEM:WINDOWS no hay consola). */
int32_t navaja_win32_alert_error(const uint8_t *msg_utf8, size_t len) {
    wchar_t wmsg[1024];
    if (!msg_utf8 || len == 0) return 0;
    int n = MultiByteToWideChar(CP_UTF8, 0, (const char *)msg_utf8, (int)len, wmsg, 1023);
    if (n <= 0) return 0;
    wmsg[n] = L'\0';
    MessageBoxW(NULL, wmsg, L"Navaja (Blood)", MB_OK | MB_ICONERROR);
    return 1;
}

/* =========================================================================
 * Vigilancia de carpeta activa en Explorador (0 % CPU en reposo)
 * ========================================================================= */

static wchar_t g_watch_dir[2048];
static volatile LONG g_watch_dirty = 0;
static volatile LONG g_watch_stop = 0;
static HANDLE g_watch_retarget = NULL;
static HANDLE g_watch_thread = NULL;

static DWORD WINAPI watch_worker(LPVOID param) {
    (void)param;
    wchar_t active[2048];
    active[0] = L'\0';
    HANDLE hchg = INVALID_HANDLE_VALUE;

    while (!g_watch_stop) {
        wchar_t want[2048];
        EnterCriticalSection(&g_lock);
        lstrcpynW(want, g_watch_dir, 2048);
        LeaveCriticalSection(&g_lock);

        if (wcscmp(want, active) != 0) {
            if (hchg != INVALID_HANDLE_VALUE) {
                FindCloseChangeNotification(hchg);
                hchg = INVALID_HANDLE_VALUE;
            }
            lstrcpynW(active, want, 2048);
            if (active[0] != L'\0') {
                hchg = FindFirstChangeNotificationW(
                    active,
                    FALSE,
                    FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_DIR_NAME |
                    FILE_NOTIFY_CHANGE_SIZE | FILE_NOTIFY_CHANGE_LAST_WRITE
                );
            }
        }

        if (hchg == INVALID_HANDLE_VALUE) {
            WaitForSingleObject(g_watch_retarget, INFINITE);
            continue;
        }

        HANDLE handles[2] = { g_watch_retarget, hchg };
        DWORD w = WaitForMultipleObjects(2, handles, FALSE, INFINITE);
        if (w == WAIT_OBJECT_0 + 1) {
            /* Agrupar rafagas de cambios durante 150 ms antes de refrescar la lista. */
            Sleep(150);
            if (!g_watch_stop) {
                InterlockedExchange(&g_watch_dirty, 1);
                wake_ui();
                if (!FindNextChangeNotification(hchg)) {
                    FindCloseChangeNotification(hchg);
                    hchg = INVALID_HANDLE_VALUE;
                }
            }
        }
    }
    if (hchg != INVALID_HANDLE_VALUE) FindCloseChangeNotification(hchg);
    return 0;
}

int32_t navaja_win32_watch_dir(const uint8_t *dir_utf8, size_t len) {
    ensure_lock();
    wchar_t next[2048];
    next[0] = L'\0';
    if (dir_utf8 && len > 0) {
        if (!copy_utf8_path(dir_utf8, len, next, 2048)) next[0] = L'\0';
    }
    EnterCriticalSection(&g_lock);
    int same = (wcscmp(g_watch_dir, next) == 0);
    if (!same) {
        lstrcpynW(g_watch_dir, next, 2048);
        InterlockedExchange(&g_watch_dirty, 0);
    }
    if (!g_watch_thread && next[0] != L'\0') {
        g_watch_stop = 0;
        g_watch_retarget = CreateEventW(NULL, FALSE, FALSE, NULL);
        if (g_watch_retarget) {
            g_watch_thread = CreateThread(NULL, 0, watch_worker, NULL, 0, NULL);
        }
    }
    LeaveCriticalSection(&g_lock);
    if (!same && g_watch_retarget) SetEvent(g_watch_retarget);
    return 1;
}

int32_t navaja_win32_take_watch_dirty(void) {
    return (int32_t)InterlockedExchange(&g_watch_dirty, 0);
}

static void watch_shutdown(void) {
    if (!g_watch_thread) return;
    InterlockedExchange(&g_watch_stop, 1);
    if (g_watch_retarget) SetEvent(g_watch_retarget);
    WaitForSingleObject(g_watch_thread, 1000);
    CloseHandle(g_watch_thread);
    g_watch_thread = NULL;
    if (g_watch_retarget) {
        CloseHandle(g_watch_retarget);
        g_watch_retarget = NULL;
    }
}
