#define COBJMACROS
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <shellapi.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_DROPS 128
#define MAX_PATH_UTF8 2048
#define WM_NAVAJA_TRAY (WM_APP + 42)
#define WM_NAVAJA_RESTORE (WM_APP + 43)
#define NAVAJA_CLOUD_ONLY (0x00001000u | 0x00040000u | 0x00400000u)

static HWND g_hwnd = NULL;
static WNDPROC g_orig_proc = NULL;
static int g_tray_mode = 0;
static int g_tray_added = 0;
static int g_hidden_in_tray = 0;
static int g_close_requested = 0;
static int g_fullscreen = 0;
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

static void video_stop_audio_active(void);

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

static LRESULT CALLBACK navaja_subclass_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_DROPFILES) {
        HDROP hdrop = (HDROP)wp;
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
    if (msg == WM_CLOSE) {
        if (g_tray_mode) {
            g_hidden_in_tray = 1;
            video_stop_audio_active();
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
    if (msg == WM_DESTROY) {
        tray_remove();
    }
    if (g_orig_proc) {
        return CallWindowProcW(g_orig_proc, hwnd, msg, wp, lp);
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

/* Proteccion OneDrive fail-closed con soporte de rutas largas (\\?\ y \\?\UNC\). */
int32_t navaja_win32_is_cloud_only(const uint8_t *path_utf8, size_t len) {
    if (!path_utf8 || len == 0) return 0;
    int wlen = MultiByteToWideChar(CP_UTF8, 0, (const char *)path_utf8, (int)len, NULL, 0);
    if (wlen <= 0 || wlen >= 32000) return 1;
    wchar_t *raw = (wchar_t *)malloc((size_t)(wlen + 1) * sizeof(wchar_t));
    if (!raw) return 1;
    MultiByteToWideChar(CP_UTF8, 0, (const char *)path_utf8, (int)len, raw, wlen);
    raw[wlen] = L'\0';
    for (int i = 0; i < wlen; i++) {
        if (raw[i] == L'/') raw[i] = L'\\';
    }

    DWORD full_cap = GetFullPathNameW(raw, 0, NULL, NULL);
    wchar_t *full = raw;
    if (full_cap > 0 && full_cap < 32700) {
        wchar_t *tmp = (wchar_t *)malloc((size_t)(full_cap + 1) * sizeof(wchar_t));
        if (tmp) {
            if (GetFullPathNameW(raw, full_cap + 1, tmp, NULL) > 0) {
                full = tmp;
            } else {
                free(tmp);
            }
        }
    }

    size_t flen = wcslen(full);
    wchar_t *ext = NULL;
    const wchar_t *query = full;
    if (flen >= 4 && wcsncmp(full, L"\\\\?\\", 4) == 0) {
        query = full;
    } else if (flen >= 2 && full[0] == L'\\' && full[1] == L'\\') {
        ext = (wchar_t *)malloc((flen + 9) * sizeof(wchar_t));
        if (ext) {
            wcscpy_s(ext, flen + 9, L"\\\\?\\UNC\\");
            wcscat_s(ext, flen + 9, full + 2);
            query = ext;
        }
    } else {
        ext = (wchar_t *)malloc((flen + 6) * sizeof(wchar_t));
        if (ext) {
            wcscpy_s(ext, flen + 6, L"\\\\?\\");
            wcscat_s(ext, flen + 6, full);
            query = ext;
        }
    }

    DWORD attrs = GetFileAttributesW(query);
    DWORD err = (attrs == INVALID_FILE_ATTRIBUTES) ? GetLastError() : 0;
    if (ext) free(ext);
    if (full != raw) free(full);
    free(raw);

    if (attrs == INVALID_FILE_ATTRIBUTES) {
        if (err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND || err == ERROR_INVALID_NAME) {
            return 0;
        }
        return 1; /* fail-closed ante errores de atributos */
    }
    return (attrs & NAVAJA_CLOUD_ONLY) != 0 ? 1 : 0;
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
    video_stop_audio_active();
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

static const wchar_t *get_ffplay_exe(void) {
    static wchar_t cached[2048];
    static LONG state = 0;
    if (state == 0) {
        state = resolve_tool_from_path(L"ffplay.exe", cached, 2048) ? 1 : -1;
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
 * Decodificador de video GPU nativo con VideoSession con contador de referencias
 * y Job Object (KILL_ON_JOB_CLOSE):
 *   1) Via rapida sin procesos externos: Windows Media Foundation (IMFSourceReader)
 *   2) Fallback automatico solapado: ffmpeg RGBA pipe (HEVC sin extension MS, MKV, WebM)
 * ========================================================================= */

typedef struct VideoSession {
    volatile LONG refs;
    volatile LONG stop;
    volatile LONG paused;
    HANDLE resume_ev;
    HANDLE job;
    HANDLE aud_proc;
    wchar_t path[2048];
    uint32_t max_w;
    uint32_t max_h;
    int muted;
} VideoSession;

static CRITICAL_SECTION g_vid_lock;
static INIT_ONCE g_vid_lock_once = INIT_ONCE_STATIC_INIT;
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
static char g_vid_codec[32] = {0};

static BOOL CALLBACK init_vid_lock_cb(PINIT_ONCE once, PVOID param, PVOID *ctx) {
    (void)once; (void)param; (void)ctx;
    InitializeCriticalSection(&g_vid_lock);
    return TRUE;
}

static void ensure_vid_lock(void) {
    InitOnceExecuteOnce(&g_vid_lock_once, init_vid_lock_cb, NULL, NULL);
}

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
        if (s->aud_proc) CloseHandle(s->aud_proc);
        if (s->job) CloseHandle(s->job);
        if (s->resume_ev) CloseHandle(s->resume_ev);
        free(s);
    }
}

static void session_kill_audio_locked(VideoSession *s) {
    if (s && s->aud_proc) {
        TerminateProcess(s->aud_proc, 0);
        CloseHandle(s->aud_proc);
        s->aud_proc = NULL;
    }
}

static void video_stop_audio_active(void) {
    ensure_vid_lock();
    EnterCriticalSection(&g_vid_lock);
    if (g_active_session) {
        session_kill_audio_locked(g_active_session);
    }
    LeaveCriticalSection(&g_vid_lock);
}

static int check_non_blank_rgba(const uint8_t *rgba, size_t nbytes) {
    for (size_t i = 0; i + 3 < nbytes; i += 256) {
        if (rgba[i] > 18 || rgba[i + 1] > 18 || rgba[i + 2] > 18) return 1;
    }
    return 0;
}

static void publish_rgba_frame(VideoSession *s, const uint8_t *rgba, uint32_t w, uint32_t h, int non_blank) {
    size_t nbytes = (size_t)w * (size_t)h * 4;
    EnterCriticalSection(&g_vid_lock);
    if (g_active_session == s && !s->stop) {
        if (g_vid_frame_bytes != nbytes) {
            uint8_t *next = (uint8_t *)realloc(g_vid_front, nbytes);
            if (!next) {
                LeaveCriticalSection(&g_vid_lock);
                return;
            }
            g_vid_front = next;
            g_vid_frame_bytes = nbytes;
        }
        g_vid_w = w;
        g_vid_h = h;
        memcpy(g_vid_front, rgba, nbytes);
        g_vid_seq++;
        if (non_blank) g_vid_non_blank = 1;
    }
    LeaveCriticalSection(&g_vid_lock);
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
        EnterCriticalSection(&g_vid_lock);
        if (g_active_session == s && !s->stop) {
            if (codec[0]) {
                strncpy_s(g_vid_codec, sizeof(g_vid_codec), codec, _TRUNCATE);
                g_vid_is_hevc = (_stricmp(g_vid_codec, "hevc") == 0 || _stricmp(g_vid_codec, "h265") == 0) ? 1 : 0;
            }
            g_vid_duration_ms = dur;
        }
        LeaveCriticalSection(&g_vid_lock);
    }
    session_release(s);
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
        *stride = (LONG)(*w * 4);
    }
    UINT32 r = 0;
    if (SUCCEEDED(IMFMediaType_GetUINT32(cur_mt, &MF_MT_VIDEO_ROTATION, &r)) && *rot == 0) {
        *rot = r % 360;
    }
    IMFMediaType_Release(cur_mt);
    return ok;
}

static int run_mf_video_loop(VideoSession *s) {
    HRESULT co_hr = CoInitializeEx(NULL, COINIT_MULTITHREADED);
    HRESULT mf_hr = MFStartup(MF_VERSION, MFSTARTUP_NOSOCKET);
    if (FAILED(mf_hr)) {
        if (SUCCEEDED(co_hr)) CoUninitialize();
        return 0;
    }

    IMFAttributes *attrs = NULL;
    MFCreateAttributes(&attrs, 2);
    if (attrs) {
        IMFAttributes_SetUINT32(attrs, &MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, TRUE);
        IMFAttributes_SetUINT32(attrs, &MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING, TRUE);
    }

    IMFSourceReader *reader = NULL;
    HRESULT hr = MFCreateSourceReaderFromURL(s->path, attrs, &reader);
    if (attrs) IMFAttributes_Release(attrs);
    if (FAILED(hr) || !reader) {
        MFShutdown();
        if (SUCCEEDED(co_hr)) CoUninitialize();
        return 0;
    }

    const char *codec_name = "mf";
    int is_hevc = 0;
    UINT32 rotation = 0;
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
        if (SUCCEEDED(IMFMediaType_GetUINT32(native_mt, &MF_MT_VIDEO_ROTATION, &r))) {
            rotation = r % 360;
        }
        IMFMediaType_Release(native_mt);
    }

    IMFMediaType *out_mt = NULL;
    MFCreateMediaType(&out_mt);
    IMFMediaType_SetGUID(out_mt, &MF_MT_MAJOR_TYPE, &MFMediaType_Video);
    IMFMediaType_SetGUID(out_mt, &MF_MT_SUBTYPE, &MFVideoFormat_RGB32);
    hr = IMFSourceReader_SetCurrentMediaType(reader, (DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, NULL, out_mt);
    IMFMediaType_Release(out_mt);
    if (FAILED(hr)) {
        IMFSourceReader_Release(reader);
        MFShutdown();
        if (SUCCEEDED(co_hr)) CoUninitialize();
        return 0;
    }

    UINT32 vis_w = 0, vis_h = 0;
    LONG default_stride = 0;
    if (!read_mf_type_info(reader, &vis_w, &vis_h, &default_stride, &rotation)) {
        IMFSourceReader_Release(reader);
        MFShutdown();
        if (SUCCEEDED(co_hr)) CoUninitialize();
        return 0;
    }
    UINT32 buf_w = vis_w, buf_h = vis_h;
    int swap_wh = (rotation == 90 || rotation == 270);
    uint32_t disp_w = swap_wh ? vis_h : vis_w;
    uint32_t disp_h = swap_wh ? vis_w : vis_h;

    uint32_t out_w = disp_w;
    uint32_t out_h = disp_h;
    if (out_w > s->max_w || out_h > s->max_h) {
        double sw = (double)s->max_w / (double)disp_w;
        double sh = (double)s->max_h / (double)disp_h;
        double sc = sw < sh ? sw : sh;
        out_w = (uint32_t)(disp_w * sc) & ~1u;
        out_h = (uint32_t)(disp_h * sc) & ~1u;
        if (out_w < 16) out_w = 16;
        if (out_h < 16) out_h = 16;
    }

    EnterCriticalSection(&g_vid_lock);
    if (g_active_session == s && !s->stop) {
        strncpy_s(g_vid_codec, sizeof(g_vid_codec), codec_name, _TRUNCATE);
        g_vid_is_hevc = is_hevc;
    }
    LeaveCriticalSection(&g_vid_lock);

    size_t out_bytes = (size_t)out_w * (size_t)out_h * 4;
    uint8_t *rgba = (uint8_t *)malloc(out_bytes);
    if (!rgba) {
        IMFSourceReader_Release(reader);
        MFShutdown();
        if (SUCCEEDED(co_hr)) CoUninitialize();
        return 0;
    }

    LARGE_INTEGER qfreq, qstart;
    QueryPerformanceFrequency(&qfreq);
    QueryPerformanceCounter(&qstart);
    LONGLONG first_ts = -1;
    int decoded_any = 0;

    while (!s->stop) {
        if (s->paused) {
            WaitForSingleObject(s->resume_ev, 50);
            QueryPerformanceCounter(&qstart);
            first_ts = -1;
            continue;
        }
        DWORD flags = 0;
        LONGLONG ts = 0;
        IMFSample *sample = NULL;
        hr = IMFSourceReader_ReadSample(reader, (DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0, NULL, &flags, &ts, &sample);
        if (flags & MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED) {
            UINT32 nw = 0, nh = 0;
            LONG ns = 0;
            if (read_mf_type_info(reader, &nw, &nh, &ns, &rotation)) {
                buf_w = nw;
                buf_h = nh;
                default_stride = ns;
            }
        }
        if (FAILED(hr) || (flags & MF_SOURCE_READERF_ENDOFSTREAM)) {
            EnterCriticalSection(&g_vid_lock);
            if (g_active_session == s) g_vid_eof = 1;
            LeaveCriticalSection(&g_vid_lock);
            if (sample) IMFSample_Release(sample);
            break;
        }
        if (!sample) continue;

        IMFMediaBuffer *buf = NULL;
        if (SUCCEEDED(IMFSample_ConvertToContiguousBuffer(sample, &buf)) && buf) {
            BYTE *ptr = NULL;
            DWORD max_len = 0, cur_len = 0;
            if (SUCCEEDED(IMFMediaBuffer_Lock(buf, &ptr, &max_len, &cur_len))) {
                int bottom_up = (default_stride < 0);
                uint32_t crop_w = vis_w < buf_w ? vis_w : buf_w;
                uint32_t crop_h = vis_h < buf_h ? vis_h : buf_h;
                size_t abs_stride = default_stride != 0 ? (size_t)(bottom_up ? -default_stride : default_stride) : (size_t)buf_w * 4;
                if (abs_stride < (size_t)crop_w * 4) abs_stride = (size_t)crop_w * 4;
                size_t needed = (buf_h > 0 && crop_w > 0) ? (abs_stride * (size_t)(buf_h - 1u) + (size_t)crop_w * 4) : 0;

                int copied = 0;
                if (ptr && crop_w > 0 && crop_h > 0 && (size_t)cur_len >= needed) {
                    if (rotation == 0 && out_w == crop_w && out_h == crop_h) {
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
                            for (uint32_t x = 0; x < out_w; x++) {
                                uint32_t dx = (uint32_t)(((uint64_t)x * disp_w) / out_w);
                                uint32_t dy = (uint32_t)(((uint64_t)y * disp_h) / out_h);
                                uint32_t sx = dx, sy_top = dy;
                                if (rotation == 90) {
                                    sx = dy;
                                    sy_top = (crop_h - 1u) - dx;
                                } else if (rotation == 180) {
                                    sx = (crop_w - 1u) - dx;
                                    sy_top = (crop_h - 1u) - dy;
                                } else if (rotation == 270) {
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

                if (copied) {
                    if (first_ts < 0) {
                        first_ts = ts;
                        QueryPerformanceCounter(&qstart);
                    } else if (ts > first_ts) {
                        double target_ms = (double)(ts - first_ts) / 10000.0;
                        LARGE_INTEGER qnow;
                        QueryPerformanceCounter(&qnow);
                        double elapsed_ms = (double)(qnow.QuadPart - qstart.QuadPart) * 1000.0 / (double)qfreq.QuadPart;
                        if (target_ms > elapsed_ms + 2.0) {
                            DWORD sleep_ms = (DWORD)(target_ms - elapsed_ms);
                            if (sleep_ms > 200) sleep_ms = 200;
                            Sleep(sleep_ms);
                        }
                    }
                    int nb = check_non_blank_rgba(rgba, out_bytes);
                    publish_rgba_frame(s, rgba, out_w, out_h, nb);
                    decoded_any = 1;
                }
            }
            IMFMediaBuffer_Release(buf);
        }
        IMFSample_Release(sample);
    }

    free(rgba);
    IMFSourceReader_Release(reader);
    MFShutdown();
    if (SUCCEEDED(co_hr)) CoUninitialize();
    return decoded_any;
}

static void run_ffmpeg_fallback_loop(VideoSession *s) {
    const wchar_t *ffmpeg = get_ffmpeg_exe();
    if (!ffmpeg || s->stop) return;

    uint32_t out_w = (s->max_w >= 64 ? s->max_w : 960) & ~1u;
    uint32_t out_h = (s->max_h >= 64 ? s->max_h : 540) & ~1u;
    size_t fbytes = (size_t)out_w * (size_t)out_h * 4;
    uint8_t *back = (uint8_t *)malloc(fbytes);
    if (!back) return;

    SECURITY_ATTRIBUTES sa;
    ZeroMemory(&sa, sizeof(sa));
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;
    HANDLE rd = NULL, wr = NULL;
    if (!CreatePipe(&rd, &wr, &sa, (DWORD)(fbytes * 2))) {
        free(back);
        return;
    }
    SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);

    wchar_t cmd[4608];
    _snwprintf_s(
        cmd, 4608, _TRUNCATE,
        L"\"%ls\" -hide_banner -loglevel error -nostdin -probesize 262144 -analyzeduration 200000 -re -i \"%ls\" -an -vf \"scale=%u:%u:force_original_aspect_ratio=decrease:flags=fast_bilinear,pad=%u:%u:(ow-iw)/2:(oh-ih)/2:color=#0b0b0c\" -pix_fmt rgba -f rawvideo pipe:1",
        ffmpeg, s->path, out_w, out_h, out_w, out_h
    );

    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    ZeroMemory(&si, sizeof(si));
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    si.hStdOutput = wr;
    si.hStdError = NULL;
    ZeroMemory(&pi, sizeof(pi));

    BOOL ok = CreateProcessW(ffmpeg, cmd, NULL, NULL, TRUE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi);
    CloseHandle(wr);
    if (!ok) {
        CloseHandle(rd);
        free(back);
        return;
    }
    CloseHandle(pi.hThread);
    if (s->job) AssignProcessToJobObject(s->job, pi.hProcess);
    if (s->stop) {
        TerminateProcess(pi.hProcess, 0);
        CloseHandle(pi.hProcess);
        CloseHandle(rd);
        free(back);
        return;
    }

    /* Lanzar ffprobe con su propia referencia a la sesion */
    session_addref(s);
    HANDLE pt = CreateThread(NULL, 0, video_probe_thread, s, 0, NULL);
    if (pt) {
        CloseHandle(pt);
    } else {
        session_release(s);
    }

    while (!s->stop) {
        if (s->paused) {
            WaitForSingleObject(s->resume_ev, 50);
            continue;
        }
        size_t got_total = 0;
        while (got_total < fbytes && !s->stop) {
            DWORD chunk = 0;
            BOOL rok = ReadFile(rd, back + got_total, (DWORD)(fbytes - got_total), &chunk, NULL);
            if (!rok || chunk == 0) {
                EnterCriticalSection(&g_vid_lock);
                if (g_active_session == s) g_vid_eof = 1;
                LeaveCriticalSection(&g_vid_lock);
                goto done;
            }
            got_total += chunk;
        }
        if (s->stop) break;
        int nb = check_non_blank_rgba(back, fbytes);
        publish_rgba_frame(s, back, out_w, out_h, nb);
    }

done:
    TerminateProcess(pi.hProcess, 0);
    CloseHandle(pi.hProcess);
    CloseHandle(rd);
    free(back);
}

static DWORD WINAPI video_master_thread(LPVOID param) {
    VideoSession *s = (VideoSession *)param;
    if (!run_mf_video_loop(s) && !s->stop) {
        run_ffmpeg_fallback_loop(s);
    }
    session_release(s);
    return 0;
}

/* No bloqueante en el hilo de UI: invalida la sesion, mata el Job Object y suelta la ref. */
int32_t navaja_win32_video_close(void) {
    ensure_vid_lock();
    VideoSession *old = NULL;
    EnterCriticalSection(&g_vid_lock);
    old = g_active_session;
    g_active_session = NULL;
    if (old) {
        old->stop = 1;
        old->paused = 0;
        session_kill_audio_locked(old);
    }
    if (g_vid_front) {
        free(g_vid_front);
        g_vid_front = NULL;
    }
    g_vid_frame_bytes = 0;
    g_vid_w = 0;
    g_vid_h = 0;
    g_vid_seq = 0;
    g_vid_last_polled = 0;
    g_vid_is_hevc = 0;
    g_vid_non_blank = 0;
    g_vid_eof = 0;
    g_vid_duration_ms = 0;
    g_vid_codec[0] = '\0';
    LeaveCriticalSection(&g_vid_lock);

    if (old) {
        if (old->resume_ev) SetEvent(old->resume_ev);
        if (old->job) TerminateJobObject(old->job, 0);
        session_release(old);
    }
    return 1;
}

int32_t navaja_win32_video_open(const uint8_t *path_utf8, size_t len, uint32_t max_w, uint32_t max_h, int32_t muted) {
    if (!path_utf8 || len == 0) return 0;
    navaja_win32_video_close();

    VideoSession *s = (VideoSession *)calloc(1, sizeof(VideoSession));
    if (!s) return 0;
    s->refs = 1; /* referencia de g_active_session */
    s->resume_ev = CreateEventW(NULL, TRUE, TRUE, NULL);
    s->job = create_kill_job();
    s->max_w = (max_w >= 64 ? max_w : 960) & ~1u;
    s->max_h = (max_h >= 64 ? max_h : 540) & ~1u;
    s->muted = muted ? 1 : 0;

    int wlen = MultiByteToWideChar(CP_UTF8, 0, (const char *)path_utf8, (int)len, NULL, 0);
    if (wlen <= 0 || wlen >= 2048) {
        session_release(s);
        return 0;
    }
    MultiByteToWideChar(CP_UTF8, 0, (const char *)path_utf8, (int)len, s->path, wlen);
    s->path[wlen] = L'\0';

    if (!s->muted) {
        const wchar_t *ffplay = get_ffplay_exe();
        if (ffplay) {
            wchar_t acmd[4608];
            _snwprintf_s(acmd, 4608, _TRUNCATE, L"\"%ls\" -hide_banner -loglevel error -nodisp -autoexit -vn \"%ls\"", ffplay, s->path);
            STARTUPINFOW asi;
            PROCESS_INFORMATION api;
            ZeroMemory(&asi, sizeof(asi));
            asi.cb = sizeof(asi);
            asi.dwFlags = STARTF_USESHOWWINDOW;
            asi.wShowWindow = SW_HIDE;
            ZeroMemory(&api, sizeof(api));
            if (CreateProcessW(ffplay, acmd, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL, &asi, &api)) {
                CloseHandle(api.hThread);
                if (s->job) AssignProcessToJobObject(s->job, api.hProcess);
                s->aud_proc = api.hProcess;
            }
        }
    }

    EnterCriticalSection(&g_vid_lock);
    g_active_session = s;
    g_vid_seq = 0;
    g_vid_last_polled = 0;
    g_vid_eof = 0;
    g_vid_non_blank = 0;
    g_vid_duration_ms = 0;
    strncpy_s(g_vid_codec, sizeof(g_vid_codec), "video", _TRUNCATE);
    g_vid_is_hevc = 0;
    LeaveCriticalSection(&g_vid_lock);

    session_addref(s);
    HANDLE vt = CreateThread(NULL, 0, video_master_thread, s, 0, NULL);
    if (vt) {
        CloseHandle(vt);
    } else {
        session_release(s);
        return 0;
    }
    return 1;
}

int32_t navaja_win32_video_poll(uint8_t *out_rgba, size_t cap, uint64_t *meta_out, size_t meta_len) {
    ensure_vid_lock();
    int32_t res = 0;
    EnterCriticalSection(&g_vid_lock);
    int paused = (g_active_session && g_active_session->paused) ? 1 : 0;
    if (meta_out && meta_len >= 8) {
        meta_out[0] = g_vid_w;
        meta_out[1] = g_vid_h;
        meta_out[2] = g_vid_seq;
        meta_out[3] = (uint64_t)g_vid_is_hevc;
        meta_out[4] = (uint64_t)(paused ? 0 : 1);
        meta_out[5] = (uint64_t)g_vid_non_blank;
        meta_out[6] = (uint64_t)g_vid_eof;
        meta_out[7] = g_vid_duration_ms;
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
    LeaveCriticalSection(&g_vid_lock);
    return res;
}

int32_t navaja_win32_video_toggle_pause(void) {
    ensure_vid_lock();
    int playing = 0;
    EnterCriticalSection(&g_vid_lock);
    if (g_active_session) {
        if (g_active_session->paused) {
            g_active_session->paused = 0;
            if (g_active_session->resume_ev) SetEvent(g_active_session->resume_ev);
            playing = 1;
        } else {
            g_active_session->paused = 1;
            if (g_active_session->resume_ev) ResetEvent(g_active_session->resume_ev);
            session_kill_audio_locked(g_active_session);
            playing = 0;
        }
    }
    LeaveCriticalSection(&g_vid_lock);
    return playing;
}

int32_t navaja_win32_video_codec(uint8_t *out, size_t cap) {
    ensure_vid_lock();
    if (!out || cap == 0) return 0;
    int32_t n = 0;
    EnterCriticalSection(&g_vid_lock);
    size_t len = strlen(g_vid_codec);
    if (len > cap) len = cap;
    if (len > 0) memcpy(out, g_vid_codec, len);
    n = (int32_t)len;
    LeaveCriticalSection(&g_vid_lock);
    return n;
}
