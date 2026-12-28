#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shellapi.h>
#include <stdint.h>
#include <stddef.h>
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
