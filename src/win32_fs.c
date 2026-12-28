#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdint.h>
#include <stddef.h>
#include <string.h>

#define NAVAJA_CLOUD_ONLY (0x00001000u | 0x00040000u | 0x00400000u)

#define FLAG_DIR    1u
#define FLAG_HIDDEN 2u
#define FLAG_CLOUD  4u
#define FLAG_LINK   8u

/*
 * Lista un directorio de Windows en un unico pase Win32 usando FindFirstFileExW
 * (FindExInfoBasic + FIND_FIRST_EX_LARGE_FETCH), devolviendo nombre UTF-8, tamano
 * exacto y banderas (dir/hidden/cloud_only/link) sin ningun stat() adicional.
 *
 * Formato binario empaquetado por entrada:
 *   [flags: u8][name_len: u16 LE][size: u64 LE][name_utf8: name_len bytes]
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

        size_t rec_len = 11 + nlen;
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
        dst[3] = (uint8_t)(sz & 0xFFu);
        dst[4] = (uint8_t)((sz >> 8) & 0xFFu);
        dst[5] = (uint8_t)((sz >> 16) & 0xFFu);
        dst[6] = (uint8_t)((sz >> 24) & 0xFFu);
        dst[7] = (uint8_t)((sz >> 32) & 0xFFu);
        dst[8] = (uint8_t)((sz >> 40) & 0xFFu);
        dst[9] = (uint8_t)((sz >> 48) & 0xFFu);
        dst[10] = (uint8_t)((sz >> 56) & 0xFFu);
        memcpy(dst + 11, u8, nlen);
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
