#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <shellapi.h>
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_DROPS 128
#define MAX_PATH_UTF8 2048
#define WM_NAVAJA_TRAY (WM_APP + 42)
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
static int g_lock_ready = 0;

static void ensure_lock(void) {
    if (!g_lock_ready) {
        InitializeCriticalSection(&g_lock);
        g_lock_ready = 1;
    }
}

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
    g_nid.uID = 101;
    g_nid.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
    g_nid.uCallbackMessage = WM_NAVAJA_TRAY;
    g_nid.hIcon = LoadIconW(GetModuleHandleW(NULL), MAKEINTRESOURCEW(1));
    if (!g_nid.hIcon) {
        g_nid.hIcon = LoadIconW(NULL, MAKEINTRESOURCEW(32512));
    }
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
        UINT count = DragQueryFileW(hdrop, 0xFFFFFFFFu, NULL, 0);
        for (UINT i = 0; i < count; i++) {
            UINT wlen = DragQueryFileW(hdrop, i, NULL, 0);
            if (wlen > 0 && wlen < 1024) {
                wchar_t wbuf[1024];
                if (DragQueryFileW(hdrop, i, wbuf, 1024) > 0) {
                    char u8[MAX_PATH_UTF8];
                    int n = WideCharToMultiByte(CP_UTF8, 0, wbuf, -1, u8, MAX_PATH_UTF8, NULL, NULL);
                    if (n > 1) {
                        push_drop_utf8(u8, (size_t)(n - 1));
                    }
                }
            }
        }
        DragFinish(hdrop);
        return 0;
    }
    if (msg == WM_CLOSE) {
        if (g_tray_mode) {
            g_hidden_in_tray = 1;
            ShowWindow(hwnd, SW_HIDE);
            return 0;
        }
        g_close_requested = 1;
    }
    if (msg == WM_NAVAJA_TRAY) {
        if (lp == WM_LBUTTONDBLCLK || lp == WM_LBUTTONUP) {
            g_hidden_in_tray = 0;
            ShowWindow(hwnd, SW_SHOW);
            ShowWindow(hwnd, SW_RESTORE);
            SetForegroundWindow(hwnd);
        }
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

int32_t navaja_win32_is_cloud_only(const uint8_t *path_utf8, size_t len) {
    if (!path_utf8 || len == 0) return 0;
    int wlen = MultiByteToWideChar(CP_UTF8, 0, (const char *)path_utf8, (int)len, NULL, 0);
    if (wlen <= 0 || wlen >= 4096) return 0;
    wchar_t wpath[4096];
    MultiByteToWideChar(CP_UTF8, 0, (const char *)path_utf8, (int)len, wpath, wlen);
    wpath[wlen] = L'\0';
    DWORD attrs = GetFileAttributesW(wpath);
    if (attrs == INVALID_FILE_ATTRIBUTES) return 0;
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
    ShowWindow(g_hwnd, SW_HIDE);
    return 1;
}

int32_t navaja_win32_restore_from_tray(void) {
    if (!g_hwnd) return 0;
    g_hidden_in_tray = 0;
    ShowWindow(g_hwnd, SW_SHOW);
    ShowWindow(g_hwnd, SW_RESTORE);
    SetForegroundWindow(g_hwnd);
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
 * Inicio rapido / Instancia unica sobre loopback TCP (127.0.0.1:<puerto>)
 * ========================================================================= */

static SOCKET g_ipc_listen = INVALID_SOCKET;
static HANDLE g_ipc_thread = NULL;
static volatile LONG g_ipc_stop = 0;

static void ensure_winsock(void) {
    static int init = 0;
    if (!init) {
        WSADATA wsa;
        if (WSAStartup(MAKEWORD(2, 2), &wsa) == 0) init = 1;
    }
}

int32_t navaja_win32_try_handover(uint32_t port, const uint8_t *path_utf8, size_t len) {
    if (port == 0 || port > 65535) return 0;
    ensure_winsock();
    struct sockaddr_in addr;
    ZeroMemory(&addr, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = htons((u_short)port);

    SOCKET probe = socket(AF_INET, SOCK_STREAM, 0);
    if (probe == INVALID_SOCKET) return 0;
    int can_bind = (bind(probe, (struct sockaddr *)&addr, sizeof(addr)) == 0);
    closesocket(probe);
    if (can_bind) return 0;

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
        tv.tv_usec = 80000;
        if (select(0, NULL, &wset, NULL, &tv) <= 0) {
            closesocket(cli);
            return 0;
        }
    }
    nb = 0;
    ioctlsocket(cli, FIONBIO, &nb);
    AllowSetForegroundWindow(ASFW_ANY);
    if (path_utf8 && len > 0) {
        send(cli, (const char *)path_utf8, (int)len, 0);
    } else {
        send(cli, "\n", 1, 0);
    }
    closesocket(cli);
    return 1;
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
        char buf[MAX_PATH_UTF8];
        int total = 0;
        while (total < MAX_PATH_UTF8 - 1) {
            int n = recv(cli, buf + total, MAX_PATH_UTF8 - 1 - total, 0);
            if (n <= 0) break;
            total += n;
        }
        closesocket(cli);
        while (total > 0 && (buf[total - 1] == '\n' || buf[total - 1] == '\r')) total--;
        buf[total] = '\0';
        push_ipc_open_utf8(buf, (size_t)total);
        if (g_hwnd) {
            g_hidden_in_tray = 0;
            ShowWindow(g_hwnd, SW_SHOW);
            ShowWindow(g_hwnd, SW_RESTORE);
            SetForegroundWindow(g_hwnd);
            PostMessageW(g_hwnd, WM_NULL, 0, 0);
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
}

/* =========================================================================
 * Decodificador de video GPU (H.264 / HEVC / VP9 / AV1) hacia Direct3D 12
 * ========================================================================= */

static CRITICAL_SECTION g_vid_lock;
static int g_vid_lock_ready = 0;
static HANDLE g_vid_proc = NULL;
static HANDLE g_aud_proc = NULL;
static HANDLE g_vid_pipe = NULL;
static HANDLE g_vid_thread = NULL;
static HANDLE g_vid_resume_ev = NULL;
static volatile LONG g_vid_stop = 0;
static volatile LONG g_vid_paused = 0;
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

static void ensure_vid_lock(void) {
    if (!g_vid_lock_ready) {
        InitializeCriticalSection(&g_vid_lock);
        g_vid_resume_ev = CreateEventW(NULL, TRUE, TRUE, NULL);
        g_vid_lock_ready = 1;
    }
}

static int run_ffprobe_info(const wchar_t *wpath, uint32_t *out_w, uint32_t *out_h, char *codec, size_t codec_cap, uint64_t *dur_ms) {
    *out_w = 960;
    *out_h = 540;
    codec[0] = '\0';
    *dur_ms = 0;

    SECURITY_ATTRIBUTES sa;
    ZeroMemory(&sa, sizeof(sa));
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;

    HANDLE rd = NULL, wr = NULL;
    if (!CreatePipe(&rd, &wr, &sa, 0)) return 0;
    SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);

    wchar_t cmd[4096];
    _snwprintf_s(
        cmd, 4096, _TRUNCATE,
        L"ffprobe -v error -select_streams v:0 -show_entries stream=codec_name,width,height:format=duration -of default=noprint_wrappers=1:nokey=1 \"%ls\"",
        wpath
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

    BOOL ok = CreateProcessW(NULL, cmd, NULL, NULL, TRUE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi);
    CloseHandle(wr);
    if (!ok) {
        CloseHandle(rd);
        return 0;
    }

    char out[512];
    DWORD total = 0;
    while (total < sizeof(out) - 1) {
        DWORD got = 0;
        if (!ReadFile(rd, out + total, (DWORD)(sizeof(out) - 1 - total), &got, NULL) || got == 0) break;
        total += got;
    }
    out[total] = '\0';
    CloseHandle(rd);
    WaitForSingleObject(pi.hProcess, 2000);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);

    char *ctx = NULL;
    char *l1 = strtok_s(out, "\r\n", &ctx);
    char *l2 = l1 ? strtok_s(NULL, "\r\n", &ctx) : NULL;
    char *l3 = l2 ? strtok_s(NULL, "\r\n", &ctx) : NULL;
    char *l4 = l3 ? strtok_s(NULL, "\r\n", &ctx) : NULL;
    if (l1) {
        strncpy_s(codec, codec_cap, l1, _TRUNCATE);
    }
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

static DWORD WINAPI video_reader_thread(LPVOID param) {
    (void)param;
    size_t fbytes = g_vid_frame_bytes;
    uint8_t *back = (uint8_t *)malloc(fbytes);
    if (!back) return 0;

    while (!g_vid_stop) {
        if (g_vid_paused) {
            WaitForSingleObject(g_vid_resume_ev, 50);
            continue;
        }
        size_t got_total = 0;
        while (got_total < fbytes && !g_vid_stop) {
            DWORD chunk = 0;
            BOOL ok = ReadFile(g_vid_pipe, back + got_total, (DWORD)(fbytes - got_total), &chunk, NULL);
            if (!ok || chunk == 0) {
                g_vid_eof = 1;
                goto done;
            }
            got_total += chunk;
        }
        if (g_vid_stop) break;

        int non_blank = 0;
        size_t step = fbytes / 128;
        if (step < 4) step = 4;
        step &= ~(size_t)3;
        for (size_t i = 0; i + 3 < fbytes; i += step) {
            if (back[i] > 18 || back[i + 1] > 18 || back[i + 2] > 18) {
                non_blank = 1;
                break;
            }
        }

        EnterCriticalSection(&g_vid_lock);
        if (g_vid_front && fbytes == g_vid_frame_bytes) {
            memcpy(g_vid_front, back, fbytes);
            g_vid_non_blank = non_blank;
            g_vid_seq++;
        }
        LeaveCriticalSection(&g_vid_lock);
    }

done:
    free(back);
    return 0;
}

static HANDLE g_vid_probe_thread = NULL;
static wchar_t g_vid_probe_path[2048];

static DWORD WINAPI video_probe_thread(LPVOID param) {
    (void)param;
    uint32_t sw = 0, sh = 0;
    char codec[32] = {0};
    uint64_t dur = 0;
    if (run_ffprobe_info(g_vid_probe_path, &sw, &sh, codec, sizeof(codec), &dur) && !g_vid_stop) {
        EnterCriticalSection(&g_vid_lock);
        if (codec[0]) {
            strncpy_s(g_vid_codec, sizeof(g_vid_codec), codec, _TRUNCATE);
            g_vid_is_hevc = (_stricmp(g_vid_codec, "hevc") == 0 || _stricmp(g_vid_codec, "h265") == 0) ? 1 : 0;
        }
        g_vid_duration_ms = dur;
        LeaveCriticalSection(&g_vid_lock);
    }
    return 0;
}

int32_t navaja_win32_video_close(void) {
    ensure_vid_lock();
    g_vid_stop = 1;
    g_vid_paused = 0;
    if (g_vid_resume_ev) SetEvent(g_vid_resume_ev);

    if (g_vid_proc) {
        TerminateProcess(g_vid_proc, 0);
    }
    if (g_aud_proc) {
        TerminateProcess(g_aud_proc, 0);
        WaitForSingleObject(g_aud_proc, 500);
        CloseHandle(g_aud_proc);
        g_aud_proc = NULL;
    }
    if (g_vid_pipe) {
        CloseHandle(g_vid_pipe);
        g_vid_pipe = NULL;
    }
    if (g_vid_thread) {
        WaitForSingleObject(g_vid_thread, 1000);
        CloseHandle(g_vid_thread);
        g_vid_thread = NULL;
    }
    if (g_vid_probe_thread) {
        WaitForSingleObject(g_vid_probe_thread, 300);
        CloseHandle(g_vid_probe_thread);
        g_vid_probe_thread = NULL;
    }
    if (g_vid_proc) {
        WaitForSingleObject(g_vid_proc, 500);
        CloseHandle(g_vid_proc);
        g_vid_proc = NULL;
    }
    EnterCriticalSection(&g_vid_lock);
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
    return 1;
}

int32_t navaja_win32_video_open(const uint8_t *path_utf8, size_t len, uint32_t max_w, uint32_t max_h, int32_t muted) {
    if (!path_utf8 || len == 0) return 0;
    navaja_win32_video_close();

    int wlen = MultiByteToWideChar(CP_UTF8, 0, (const char *)path_utf8, (int)len, NULL, 0);
    if (wlen <= 0 || wlen >= 2048) return 0;
    wchar_t wpath[2048];
    MultiByteToWideChar(CP_UTF8, 0, (const char *)path_utf8, (int)len, wpath, wlen);
    wpath[wlen] = L'\0';

    /* Arrancar ffmpeg SIN esperar a ffprobe: letterbox 960x540 sobre #0b0b0c.
       ffprobe corre en paralelo en otro hilo para etiquetar H.264 / HEVC y duracion. */
    uint32_t out_w = (max_w >= 64 ? max_w : 960) & ~1u;
    uint32_t out_h = (max_h >= 64 ? max_h : 540) & ~1u;

    size_t fbytes = (size_t)out_w * (size_t)out_h * 4;
    uint8_t *front = (uint8_t *)calloc(1, fbytes);
    if (!front) return 0;

    SECURITY_ATTRIBUTES sa;
    ZeroMemory(&sa, sizeof(sa));
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;
    HANDLE rd = NULL, wr = NULL;
    if (!CreatePipe(&rd, &wr, &sa, (DWORD)(fbytes * 2))) {
        free(front);
        return 0;
    }
    SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);

    wchar_t cmd[4096];
    _snwprintf_s(
        cmd, 4096, _TRUNCATE,
        L"ffmpeg -hide_banner -loglevel error -nostdin -probesize 262144 -analyzeduration 200000 -re -i \"%ls\" -an -vf \"scale=%u:%u:force_original_aspect_ratio=decrease:flags=fast_bilinear,pad=%u:%u:(ow-iw)/2:(oh-ih)/2:color=#0b0b0c\" -pix_fmt rgba -f rawvideo pipe:1",
        wpath, out_w, out_h, out_w, out_h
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

    BOOL ok = CreateProcessW(NULL, cmd, NULL, NULL, TRUE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi);
    CloseHandle(wr);
    if (!ok) {
        CloseHandle(rd);
        free(front);
        return 0;
    }
    CloseHandle(pi.hThread);

    EnterCriticalSection(&g_vid_lock);
    g_vid_front = front;
    g_vid_frame_bytes = fbytes;
    g_vid_w = out_w;
    g_vid_h = out_h;
    g_vid_seq = 0;
    g_vid_last_polled = 0;
    g_vid_eof = 0;
    g_vid_non_blank = 0;
    g_vid_duration_ms = 0;
    strncpy_s(g_vid_codec, sizeof(g_vid_codec), "video", _TRUNCATE);
    g_vid_is_hevc = 0;
    g_vid_proc = pi.hProcess;
    g_vid_pipe = rd;
    g_vid_stop = 0;
    g_vid_paused = 0;
    if (g_vid_resume_ev) SetEvent(g_vid_resume_ev);
    LeaveCriticalSection(&g_vid_lock);

    g_vid_thread = CreateThread(NULL, 0, video_reader_thread, NULL, 0, NULL);

    /* Lanzar ffprobe solapado para detectar codec (H.264 / HEVC) sin frenar el primer fotograma */
    lstrcpynW(g_vid_probe_path, wpath, 2048);
    g_vid_probe_thread = CreateThread(NULL, 0, video_probe_thread, NULL, 0, NULL);

    if (!muted) {
        wchar_t acmd[4096];
        _snwprintf_s(acmd, 4096, _TRUNCATE, L"ffplay -hide_banner -loglevel error -nodisp -autoexit -vn \"%ls\"", wpath);
        STARTUPINFOW asi;
        PROCESS_INFORMATION api;
        ZeroMemory(&asi, sizeof(asi));
        asi.cb = sizeof(asi);
        asi.dwFlags = STARTF_USESHOWWINDOW;
        asi.wShowWindow = SW_HIDE;
        ZeroMemory(&api, sizeof(api));
        if (CreateProcessW(NULL, acmd, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL, &asi, &api)) {
            CloseHandle(api.hThread);
            g_aud_proc = api.hProcess;
        }
    }
    return 1;
}

int32_t navaja_win32_video_poll(uint8_t *out_rgba, size_t cap, uint64_t *meta_out, size_t meta_len) {
    ensure_vid_lock();
    int32_t res = 0;
    EnterCriticalSection(&g_vid_lock);
    if (meta_out && meta_len >= 8) {
        meta_out[0] = g_vid_w;
        meta_out[1] = g_vid_h;
        meta_out[2] = g_vid_seq;
        meta_out[3] = (uint64_t)g_vid_is_hevc;
        meta_out[4] = (uint64_t)(g_vid_paused ? 0 : 1);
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
    if (g_vid_paused) {
        g_vid_paused = 0;
        if (g_vid_resume_ev) SetEvent(g_vid_resume_ev);
    } else {
        g_vid_paused = 1;
        if (g_vid_resume_ev) ResetEvent(g_vid_resume_ev);
    }
    return g_vid_paused ? 0 : 1;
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
