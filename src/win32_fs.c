#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shellapi.h>
#pragma comment(lib, "shell32.lib")
#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>

#define NAVAJA_CLOUD_ONLY (0x00001000u | 0x00040000u | 0x00400000u)

#define FLAG_DIR    1u
#define FLAG_HIDDEN 2u
#define FLAG_CLOUD  4u
#define FLAG_LINK   8u
#define RECORD_HEAD 19u
#define UNIX_EPOCH_100NS 116444736000000000LL

static void put_u64_le(uint8_t *dst, uint64_t v) {
    for (int i = 0; i < 8; i++) dst[i] = (uint8_t)(v >> (8 * i));
}

static int64_t filetime_to_unix_ms(FILETIME ft) {
    int64_t t = (int64_t)(((uint64_t)ft.dwHighDateTime << 32) | ft.dwLowDateTime);
    return t < UNIX_EPOCH_100NS ? 0 : (t - UNIX_EPOCH_100NS) / 10000;
}

/*
 * Lista un directorio de Windows en un unico pase Win32 usando FindFirstFileExW
 * (FindExInfoBasic + FIND_FIRST_EX_LARGE_FETCH), devolviendo nombre UTF-8, tamano
 * exacto, fecha de modificacion y banderas (dir/hidden/cloud_only/link) sin ningun stat() adicional.
 *
 * Formato binario empaquetado por entrada:
 *   [flags: u8][name_len: u16 LE][size: u64 LE][mtime: i64 LE, ms Unix UTC][name_utf8: name_len bytes]
 *
 * Valor de retorno:
 *   >= 0 : bytes escritos en `out_buf`
 *   -1   : error al abrir la carpeta
 *   < -1 : bufer insuficiente; -(ret) es el tamano recomendado o se debe duplicar
 */
int64_t navaja_fs_list_dir(
    const uint8_t *dir_utf8,
    size_t dir_len,
    uint8_t *out_buf,
    size_t out_cap
) {
    if (!dir_utf8 || dir_len == 0 || !out_buf || out_cap < 16) return -1;

    int wlen = MultiByteToWideChar(CP_UTF8, 0, (const char *)dir_utf8, (int)dir_len, NULL, 0);
    if (wlen <= 0 || wlen >= 32700) return -1;

    wchar_t stack_pat[1024];
    wchar_t *pat = stack_pat;
    size_t pat_cap = (size_t)wlen + 8;
    if (pat_cap > 1024) {
        pat = (wchar_t *)HeapAlloc(GetProcessHeap(), 0, pat_cap * sizeof(wchar_t));
        if (!pat) return -1;
    }

    MultiByteToWideChar(CP_UTF8, 0, (const char *)dir_utf8, (int)dir_len, pat, wlen);
    size_t pos = (size_t)wlen;
    if (pos > 0 && pat[pos - 1] != L'\\' && pat[pos - 1] != L'/') {
        pat[pos++] = L'\\';
    }
    pat[pos++] = L'*';
    pat[pos] = L'\0';

    WIN32_FIND_DATAW ffd;
    HANDLE h = FindFirstFileExW(
        pat,
        FindExInfoBasic,
        &ffd,
        FindExSearchNameMatch,
        NULL,
        FIND_FIRST_EX_LARGE_FETCH
    );
    if (pat != stack_pat) {
        HeapFree(GetProcessHeap(), 0, pat);
    }
    if (h == INVALID_HANDLE_VALUE) {
        DWORD err = GetLastError();
        if (err == ERROR_FILE_NOT_FOUND || err == ERROR_NO_MORE_FILES) {
            return 0;
        }
        return -1;
    }

    size_t used = 0;
    int overflow = 0;
    do {
        const wchar_t *name = ffd.cFileName;
        if (name[0] == L'.' && (name[1] == L'\0' || (name[1] == L'.' && name[2] == L'\0'))) {
            continue;
        }
        char u8[1024];
        int n = WideCharToMultiByte(CP_UTF8, 0, name, -1, u8, sizeof(u8), NULL, NULL);
        if (n <= 1) continue;
        size_t nlen = (size_t)(n - 1);
        if (nlen > 65535) continue;

        size_t rec_len = RECORD_HEAD + nlen;
        if (used + rec_len > out_cap) {
            overflow = 1;
            used += rec_len;
            continue;
        }

        DWORD attrs = ffd.dwFileAttributes;
        uint8_t flags = 0;
        if (attrs & FILE_ATTRIBUTE_DIRECTORY) flags |= FLAG_DIR;
        if ((attrs & FILE_ATTRIBUTE_HIDDEN) || u8[0] == '.') flags |= FLAG_HIDDEN;
        if (attrs & NAVAJA_CLOUD_ONLY) flags |= FLAG_CLOUD;
        /* Solo marcar enlaces simbolicos/uniones reales (no placeholders OneDrive) */
        if ((attrs & FILE_ATTRIBUTE_REPARSE_POINT) &&
            (ffd.dwReserved0 == IO_REPARSE_TAG_SYMLINK || ffd.dwReserved0 == IO_REPARSE_TAG_MOUNT_POINT)) {
            flags |= FLAG_LINK;
        }

        uint64_t sz = (attrs & FILE_ATTRIBUTE_DIRECTORY)
            ? 0ULL
            : (((uint64_t)ffd.nFileSizeHigh << 32) | (uint64_t)ffd.nFileSizeLow);

        uint8_t *dst = out_buf + used;
        dst[0] = flags;
        dst[1] = (uint8_t)(nlen & 0xFFu);
        dst[2] = (uint8_t)((nlen >> 8) & 0xFFu);
        put_u64_le(dst + 3, sz);
        put_u64_le(dst + 11, (uint64_t)filetime_to_unix_ms(ffd.ftLastWriteTime));
        memcpy(dst + RECORD_HEAD, u8, nlen);
        used += rec_len;
    } while (FindNextFileW(h, &ffd));

    DWORD last_err = GetLastError();
    FindClose(h);
    if (last_err != ERROR_NO_MORE_FILES) {
        return -1;
    }
    if (overflow) {
        return -(int64_t)(used + 64);
    }
    return (int64_t)used;
}

/* UTF-8 -> ruta absoluta con prefijo \\?\ o \\?\UNC\ (rutas largas). La libera quien llama; NULL si no se puede. */
wchar_t *navaja_fs_extended_path(const uint8_t *path_utf8, size_t len) {
    if (!path_utf8 || len == 0 || len > 0x7FFFFFFF) return NULL;
    int wlen = MultiByteToWideChar(CP_UTF8, 0, (const char *)path_utf8, (int)len, NULL, 0);
    if (wlen <= 0 || wlen >= 32000) return NULL;
    wchar_t *raw = (wchar_t *)malloc((size_t)(wlen + 1) * sizeof(wchar_t));
    if (!raw) return NULL;
    MultiByteToWideChar(CP_UTF8, 0, (const char *)path_utf8, (int)len, raw, wlen);
    raw[wlen] = L'\0';
    for (int i = 0; i < wlen; i++) {
        if (raw[i] == L'/') raw[i] = L'\\';
    }

    DWORD cap = GetFullPathNameW(raw, 0, NULL, NULL);
    wchar_t *full = (cap > 0 && cap < 32700) ? (wchar_t *)malloc((size_t)(cap + 1) * sizeof(wchar_t)) : NULL;
    DWORD n = full ? GetFullPathNameW(raw, cap + 1, full, NULL) : 0;
    free(raw);
    if (n == 0 || n > cap) {
        free(full);
        return NULL;
    }

    const wchar_t *prefix = L"\\\\?\\";
    const wchar_t *rest = full;
    if (wcsncmp(full, L"\\\\?\\", 4) == 0 || wcsncmp(full, L"\\\\.\\", 4) == 0) return full;
    if (full[0] == L'\\' && full[1] == L'\\') {
        prefix = L"\\\\?\\UNC\\";
        rest = full + 2;
    }
    size_t out_cap = wcslen(prefix) + wcslen(rest) + 1;
    wchar_t *out = (wchar_t *)malloc(out_cap * sizeof(wchar_t));
    if (out) {
        wcscpy_s(out, out_cap, prefix);
        wcscat_s(out, out_cap, rest);
    }
    free(full);
    return out;
}

/* Proteccion OneDrive fail-closed: si no se puede saber, se trata como solo en la nube. */
int32_t navaja_fs_is_cloud_only(const uint8_t *path_utf8, size_t len) {
    if (!path_utf8 || len == 0) return 0;
    wchar_t *query = navaja_fs_extended_path(path_utf8, len);
    if (!query) return 1;
    DWORD attrs = GetFileAttributesW(query);
    DWORD err = (attrs == INVALID_FILE_ATTRIBUTES) ? GetLastError() : 0;
    free(query);

    if (attrs == INVALID_FILE_ATTRIBUTES) {
        if (err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND || err == ERROR_INVALID_NAME) {
            return 0;
        }
        return 1; /* fail-closed ante errores de atributos */
    }
    return (attrs & NAVAJA_CLOUD_ONLY) != 0 ? 1 : 0;
}

/* Hora local de `utc_ms` con el horario de verano de esa fecha, tambien en ms desde 1970. */
int64_t navaja_fs_local_ms(int64_t utc_ms) {
    ULARGE_INTEGER t;
    t.QuadPart = (ULONGLONG)(utc_ms * 10000 + UNIX_EPOCH_100NS);
    FILETIME ft = { t.LowPart, t.HighPart };
    FILETIME out;
    SYSTEMTIME utc, local;
    if (!FileTimeToSystemTime(&ft, &utc) || !SystemTimeToTzSpecificLocalTime(NULL, &utc, &local) ||
        !SystemTimeToFileTime(&local, &out)) {
        return utc_ms;
    }
    return filetime_to_unix_ms(out);
}

/* SHFileOperationW no admite el prefijo largo y exige doble NUL. Solo se
 * permiten archivos en volumenes fijos, sin comodines, ADS ni enlaces. */
int32_t navaja_fs_trash_path(const uint8_t *path, size_t len, int32_t simulate) {
    wchar_t *full = navaja_fs_extended_path(path, len);
    if (!full) return ERROR_INVALID_NAME;
    wchar_t from[MAX_PATH + 1] = {0};
    size_t n = wcslen(full);
    if (n < 8 || n - 4 >= MAX_PATH || wcsncmp(full, L"\\\\?\\", 4) ||
        full[5] != L':' || full[6] != L'\\' || wcspbrk(full + 7, L"*?:") ||
        full[n-1] == L'.' || full[n-1] == L' ') {
        free(full);
        return ERROR_INVALID_NAME;
    }
    wcscpy_s(from, MAX_PATH + 1, full + 4);
    free(full);
    wchar_t root[MAX_PATH];
    if (!GetVolumePathNameW(from, root, MAX_PATH)) return (int32_t)GetLastError();
    if (GetDriveTypeW(root) != DRIVE_FIXED) return ERROR_NOT_SUPPORTED;
    WIN32_FIND_DATAW data;
    HANDLE h = FindFirstFileW(from, &data);
    if (h == INVALID_HANDLE_VALUE) return (int32_t)GetLastError();
    FindClose(h);
    if ((data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ||
        ((data.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) &&
         IsReparseTagNameSurrogate(data.dwReserved0))) return ERROR_ACCESS_DENIED;
    if (simulate) return 0;
    SHFILEOPSTRUCTW op = {0};
    op.wFunc = FO_DELETE;
    op.pFrom = from;
    op.fFlags = FOF_ALLOWUNDO | FOF_SILENT | FOF_NOCONFIRMATION | FOF_WANTNUKEWARNING;
    int result = SHFileOperationW(&op);
    return op.fAnyOperationsAborted ? ERROR_CANCELLED : result;
}

/* Solo se publica la copia completa, con un rename exclusivo en destino.
 * No hay una transaccion entre volumenes: si falla el borrado se intenta
 * retirar la copia y el original sigue intacto. */
static DWORD move_across_volumes(const wchar_t *from, const wchar_t *to) {
    WIN32_FIND_DATAW src;
    HANDLE find = FindFirstFileW(from, &src);
    if (find == INVALID_HANDLE_VALUE) return GetLastError();
    FindClose(find);
    if ((src.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_DEVICE | NAVAJA_CLOUD_ONLY)) ||
        ((src.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) &&
         IsReparseTagNameSurrogate(src.dwReserved0))) return ERROR_NOT_SUPPORTED;
    const wchar_t *leaf = wcsrchr(to, L'\\');
    if (!leaf || !leaf[1]) return ERROR_INVALID_NAME;
    size_t prefix = (size_t)(leaf + 1 - to);
    wchar_t *tmp = malloc((prefix + 64) * sizeof(*tmp));
    if (!tmp) return ERROR_OUTOFMEMORY;
    memcpy(tmp, to, prefix * sizeof(*tmp));
    swprintf_s(tmp + prefix, 64, L".navaja-%lu-%lu-%llu.tmp",
               GetCurrentProcessId(), GetCurrentThreadId(), GetTickCount64());
    DWORD err = 0;
    WIN32_FILE_ATTRIBUTE_DATA copy;
    if (!CopyFileW(from, tmp, TRUE)) {
        err = GetLastError();
    } else {
        if (!GetFileAttributesExW(tmp, GetFileExInfoStandard, &copy)) err = GetLastError();
        else if (src.nFileSizeHigh != copy.nFileSizeHigh || src.nFileSizeLow != copy.nFileSizeLow)
            err = ERROR_WRITE_FAULT;
        else if (!MoveFileExW(tmp, to, 0)) err = GetLastError();
        if (err) DeleteFileW(tmp);
        else if (!DeleteFileW(from)) {
            err = GetLastError();
            DeleteFileW(to);
        }
    }
    free(tmp);
    return err;
}

typedef enum { PAIR_MOVE, PAIR_COPY } PairOp;

static int32_t run_pair(PairOp op, const uint8_t *src, size_t src_len, const uint8_t *dst, size_t dst_len) {
    wchar_t *from = navaja_fs_extended_path(src, src_len);
    wchar_t *to = navaja_fs_extended_path(dst, dst_len);
    int32_t err = ERROR_INVALID_NAME;
    if (from && to) {
        BOOL ok = op == PAIR_MOVE
            ? MoveFileExW(from, to, 0)
            : CopyFileExW(from, to, NULL, NULL, NULL, COPY_FILE_FAIL_IF_EXISTS);
        err = ok ? 0 : (int32_t)GetLastError();
        if (op == PAIR_MOVE && err == ERROR_NOT_SAME_DEVICE)
            err = (int32_t)move_across_volumes(from, to);
    }
    free(from);
    free(to);
    return err;
}

/* Las tres devuelven 0 o el error de Win32. Mover y copiar nunca reemplazan: lo garantiza el sistema. */
int32_t navaja_fs_move_new(const uint8_t *src, size_t src_len, const uint8_t *dst, size_t dst_len) {
    return run_pair(PAIR_MOVE, src, src_len, dst, dst_len);
}

int32_t navaja_fs_copy_new(const uint8_t *src, size_t src_len, const uint8_t *dst, size_t dst_len) {
    return run_pair(PAIR_COPY, src, src_len, dst, dst_len);
}

int32_t navaja_fs_remove_empty_dir(const uint8_t *path, size_t len) {
    wchar_t *dir = navaja_fs_extended_path(path, len);
    if (!dir) return ERROR_INVALID_NAME;
    int32_t err = RemoveDirectoryW(dir) ? 0 : (int32_t)GetLastError();
    free(dir);
    return err;
}

/* Bit 0 = A:, bit 1 = B:... No toca las unidades, asi que una de red caida no bloquea. */
uint32_t navaja_fs_drive_mask(void) {
    return GetLogicalDrives();
}

#ifdef NAVAJA_TEST_CROSS_VOLUME
/* Prueba el fallback con E/S real incluso en CI con una sola unidad.
 * Ejecutar en una carpeta de pruebas, con -DNAVAJA_TEST_CROSS_VOLUME. */
#include <assert.h>
int main(void) {
    wchar_t src[MAX_PATH], dst[MAX_PATH];
    assert(GetTempFileNameW(L".", L"nvs", 0, src));
    assert(GetTempFileNameW(L".", L"nvd", 0, dst));
    HANDLE file = CreateFileW(src, GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
    assert(file != INVALID_HANDLE_VALUE);
    DWORD written;
    assert(WriteFile(file, "abc", 3, &written, NULL) && written == 3);
    CloseHandle(file);
    DWORD err = move_across_volumes(src, dst);
    assert(err == ERROR_ALREADY_EXISTS || err == ERROR_FILE_EXISTS);
    WIN32_FILE_ATTRIBUTE_DATA attrs;
    assert(GetFileAttributesExW(dst, GetFileExInfoStandard, &attrs) && attrs.nFileSizeLow == 0);
    assert(DeleteFileW(dst));
    file = CreateFileW(src, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    assert(file != INVALID_HANDLE_VALUE);
    assert(move_across_volumes(src, dst) != ERROR_SUCCESS);
    CloseHandle(file);
    assert(GetFileAttributesW(dst) == INVALID_FILE_ATTRIBUTES);
    assert(move_across_volumes(src, dst) == ERROR_SUCCESS);
    assert(GetFileAttributesW(src) == INVALID_FILE_ATTRIBUTES);
    assert(GetFileAttributesExW(dst, GetFileExInfoStandard, &attrs) && attrs.nFileSizeLow == 3);
    assert(DeleteFileW(dst));
    return 0;
}
#endif
