/*
 * Second Wind — LAA Launcher for Dragon Age: Origins (Steam)
 *
 * Launches the game with Large Address Aware (4 GB address space) enabled,
 * preserving Steam's ownership verification.
 *
 * Technique: creates a temporary copy with the LAA flag set, launches it
 * suspended with steam.exe as parent process, injects a stub that restores
 * the original module identity before SteamStub validates.
 *
 * Based on FEAR2VR (MIT, praydog). Adapted for DAO (AppID 47810).
 * Does NOT bypass ownership — relies on Steam environment and parent process.
 *
 * MIT License — see LICENSE in the project root.
 */

#define _CRT_SECURE_NO_WARNINGS
#define WIN32_LEAN_AND_MEAN
#define _WIN32_WINNT 0x0600
#include <windows.h>
#include <commctrl.h>
#include <tlhelp32.h>
#include <winternl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <shellapi.h>
#include <shlobj.h>

#pragma comment(lib, "ntdll.lib")
#pragma comment(lib, "comctl32.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(linker, "/manifestdependency:\"type='win32' name='Microsoft.Windows.Common-Controls' version='6.0.0.0' processorArchitecture='*' publicKeyToken='6595b64144ccf1df' language='*'\"")

#define STEAM_APP_ID     "47810"
#define EXE_NAME         L"DAOrigins.exe"
#define COPY_NAME        L"DAOrigins_laa.exe"
#define STUB_DONE_VALUE  0xC0FFEE01u
#define TIMEOUT_MS       15000
#define POLL_MS          20

#define DATA_FULLPATH_OFF  0x000
#define DATA_BASENAME_OFF  0x400
#define DATA_ORIGEP_OFF    0x600
#define DATA_STATUS_OFF    0xF00
#define DATA_GATE_OFF      0xF08

#define WND_WIDTH   460
#define WND_HEIGHT  396
#define IDC_STATUS  101
#define IDC_PROGRESS 102
#define IDC_BORDERLESS 103
#define IDC_LOCKMOUSE 104
#define WM_LAUNCH_DONE (WM_USER + 1)

typedef NTSTATUS (NTAPI *pNtQueryInformationProcess)(
    HANDLE, PROCESSINFOCLASS, PVOID, ULONG, PULONG);

/* --- GUI state --- */
static HWND g_hwnd;
static HWND g_listbox;
static HWND g_progress;
static HANDLE g_game_process;
static wchar_t g_copy_exe[MAX_PATH];
static int g_argc;
static wchar_t **g_argv;
static int g_dry_run;
static HWND g_checkbox;
static HWND g_lockbox;
static volatile LONG g_lock_mouse; /* borderless only; can change while playing */
static int g_borderless; /* choice in effect for this launch */

static void status(const wchar_t *fmt, ...) {
    wchar_t buf[512];
    va_list ap;
    va_start(ap, fmt);
    _vsnwprintf(buf, 512, fmt, ap);
    va_end(ap);
    SendMessageW(g_listbox, LB_ADDSTRING, 0, (LPARAM)buf);
    int count = (int)SendMessageW(g_listbox, LB_GETCOUNT, 0, 0);
    SendMessageW(g_listbox, LB_SETTOPINDEX, count - 1, 0);

    HDC hdc = GetDC(g_listbox);
    HFONT hf = (HFONT)SendMessageW(g_listbox, WM_GETFONT, 0, 0);
    HFONT old = SelectObject(hdc, hf);
    SIZE sz;
    GetTextExtentPoint32W(hdc, buf, (int)wcslen(buf), &sz);
    SelectObject(hdc, old);
    ReleaseDC(g_listbox, hdc);
    int cur = (int)SendMessageW(g_listbox, LB_GETHORIZONTALEXTENT, 0, 0);
    if (sz.cx + 8 > cur)
        SendMessageW(g_listbox, LB_SETHORIZONTALEXTENT, sz.cx + 8, 0);

    UpdateWindow(g_listbox);
}

static void step(int n) {
    SendMessageW(g_progress, PBM_SETPOS, n, 0);
}

static void fail_gui(const wchar_t *msg) {
    wchar_t buf[512];
    DWORD err = GetLastError();
    _snwprintf(buf, 512, L"Error: %ls (code %lu)", msg, err);
    status(buf);
    MessageBoxW(g_hwnd, buf, L"DAO 4GB Patch", MB_OK | MB_ICONERROR);
}

/* --- Core logic (identical to tested console version) --- */

static int find_game_dir(wchar_t *out, size_t out_len) {
    HKEY hk;
    wchar_t steam_path[MAX_PATH];
    DWORD sz = sizeof(steam_path);

    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Valve\\Steam", 0, KEY_READ, &hk) != ERROR_SUCCESS)
        return 0;
    LONG r = RegQueryValueExW(hk, L"SteamPath", NULL, NULL, (BYTE*)steam_path, &sz);
    RegCloseKey(hk);
    if (r != ERROR_SUCCESS) return 0;

    for (wchar_t *p = steam_path; *p; p++) if (*p == L'/') *p = L'\\';

    _snwprintf(out, out_len, L"%ls\\steamapps\\common\\Dragon Age Ultimate Edition\\bin_ship", steam_path);
    wchar_t test[MAX_PATH];
    _snwprintf(test, MAX_PATH, L"%ls\\%ls", out, EXE_NAME);
    if (GetFileAttributesW(test) != INVALID_FILE_ATTRIBUTES) return 1;

    wchar_t vdf_path[MAX_PATH];
    _snwprintf(vdf_path, MAX_PATH, L"%ls\\steamapps\\libraryfolders.vdf", steam_path);
    HANDLE hf = CreateFileW(vdf_path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (hf == INVALID_HANDLE_VALUE) return 0;

    DWORD fsz = GetFileSize(hf, NULL);
    char *buf = malloc(fsz + 1);
    DWORD rd;
    ReadFile(hf, buf, fsz, &rd, NULL);
    buf[rd] = 0;
    CloseHandle(hf);

    char *pos = buf;
    while ((pos = strstr(pos, "\"path\"")) != NULL) {
        pos += 6;
        char *q1 = strchr(pos, '"');
        if (!q1) break;
        q1++;
        char *q2 = strchr(q1, '"');
        if (!q2) break;
        *q2 = 0;

        wchar_t lib[MAX_PATH];
        MultiByteToWideChar(CP_UTF8, 0, q1, -1, lib, MAX_PATH);
        for (wchar_t *p = lib; *p; p++) if (*p == L'/') *p = L'\\';

        wchar_t clean[MAX_PATH];
        int ci = 0;
        for (int i = 0; lib[i] && ci < MAX_PATH-1; i++) {
            if (lib[i] == L'\\' && lib[i+1] == L'\\') continue;
            clean[ci++] = lib[i];
        }
        clean[ci] = 0;

        _snwprintf(out, out_len, L"%ls\\steamapps\\common\\Dragon Age Ultimate Edition\\bin_ship", clean);
        _snwprintf(test, MAX_PATH, L"%ls\\%ls", out, EXE_NAME);
        if (GetFileAttributesW(test) != INVALID_FILE_ATTRIBUTES) {
            free(buf);
            return 1;
        }
        pos = q2 + 1;
    }
    free(buf);
    return 0;
}

static DWORD find_steam_pid(void) {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return 0;
    PROCESSENTRY32W pe;
    pe.dwSize = sizeof(pe);
    DWORD pid = 0;
    if (Process32FirstW(snap, &pe)) {
        do {
            if (_wcsicmp(pe.szExeFile, L"steam.exe") == 0) { pid = pe.th32ProcessID; break; }
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
    return pid;
}

static int make_laa_copy(const wchar_t *orig, const wchar_t *copy,
                         uint16_t *orig_chars, uint32_t *ep_rva, uint32_t *chars_file_off) {
    if (!CopyFileW(orig, copy, FALSE)) return 0;
    HANDLE hf = CreateFileW(copy, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
    if (hf == INVALID_HANDLE_VALUE) return 0;
    DWORD fsz = GetFileSize(hf, NULL);
    BYTE *buf = malloc(fsz);
    DWORD rd;
    ReadFile(hf, buf, fsz, &rd, NULL);
    uint32_t pe_off = *(uint32_t*)(buf + 0x3C);
    if (buf[pe_off] != 'P' || buf[pe_off+1] != 'E') { free(buf); CloseHandle(hf); return 0; }
    *chars_file_off = pe_off + 22;
    *orig_chars = *(uint16_t*)(buf + *chars_file_off);
    *ep_rva = *(uint32_t*)(buf + pe_off + 24 + 16);
    *(uint16_t*)(buf + *chars_file_off) = *orig_chars | 0x0020;
    SetFilePointer(hf, 0, NULL, FILE_BEGIN);
    WriteFile(hf, buf, fsz, &rd, NULL);
    free(buf);
    CloseHandle(hf);
    return 1;
}

static int build_stub(uint8_t *code, size_t code_max, size_t *code_len,
                      uint32_t data_page, uint32_t orig_ep_va,
                      uint16_t orig_chars, uint32_t image_base, uint32_t chars_rva,
                      const wchar_t *orig_path, const wchar_t *orig_base) {
    uint8_t *p = code;
    uint8_t *end = code + code_max;

#define EMIT(b)   do { if (p >= end) return 0; *p++ = (uint8_t)(b); } while(0)
#define EMIT16(v) do { uint16_t _v=(v); EMIT(_v&0xFF); EMIT((_v>>8)&0xFF); } while(0)
#define EMIT32(v) do { uint32_t _v=(v); EMIT(_v&0xFF); EMIT((_v>>8)&0xFF); EMIT((_v>>16)&0xFF); EMIT((_v>>24)&0xFF); } while(0)

    uint32_t status_addr = data_page + DATA_STATUS_OFF;
    uint32_t gate_addr = data_page + DATA_GATE_OFF;
    uint32_t origep_data = data_page + DATA_ORIGEP_OFF;
    uint32_t fullpath_addr = data_page + DATA_FULLPATH_OFF;
    uint32_t basename_addr = data_page + DATA_BASENAME_OFF;
    size_t path_bytes = wcslen(orig_path) * 2;
    size_t base_bytes = wcslen(orig_base) * 2;
    uint16_t path_len = (uint16_t)path_bytes;
    uint16_t path_max = (uint16_t)(path_bytes + 2);
    uint16_t base_len = (uint16_t)base_bytes;
    uint16_t base_max = (uint16_t)(base_bytes + 2);
    uint32_t chars_va = image_base + chars_rva;

    EMIT(0x60);
    EMIT(0x64); EMIT(0xA1); EMIT32(0x30);
    EMIT(0x8B); EMIT(0x48); EMIT(0x10);
    EMIT(0x66); EMIT(0xC7); EMIT(0x41); EMIT(0x38); EMIT16(path_len);
    EMIT(0x66); EMIT(0xC7); EMIT(0x41); EMIT(0x3A); EMIT16(path_max);
    EMIT(0xC7); EMIT(0x41); EMIT(0x3C); EMIT32(fullpath_addr);
    EMIT(0x8B); EMIT(0x48); EMIT(0x0C);
    EMIT(0x8B); EMIT(0x49); EMIT(0x0C);
    EMIT(0x66); EMIT(0xC7); EMIT(0x41); EMIT(0x24); EMIT16(path_len);
    EMIT(0x66); EMIT(0xC7); EMIT(0x41); EMIT(0x26); EMIT16(path_max);
    EMIT(0xC7); EMIT(0x41); EMIT(0x28); EMIT32(fullpath_addr);
    EMIT(0x66); EMIT(0xC7); EMIT(0x41); EMIT(0x2C); EMIT16(base_len);
    EMIT(0x66); EMIT(0xC7); EMIT(0x41); EMIT(0x2E); EMIT16(base_max);
    EMIT(0xC7); EMIT(0x41); EMIT(0x30); EMIT32(basename_addr);
    EMIT(0x66); EMIT(0xC7); EMIT(0x05); EMIT32(chars_va); EMIT16(orig_chars);
    EMIT(0xC7); EMIT(0x05); EMIT32(status_addr);
    EMIT(0x01); EMIT(0xEE); EMIT(0xFF); EMIT(0xC0);
    uint8_t *spin_top = p;
    EMIT(0xF3); EMIT(0x90);
    EMIT(0x83); EMIT(0x3D); EMIT32(gate_addr); EMIT(0x00);
    int8_t jmp_off = (int8_t)(spin_top - (p + 2));
    EMIT(0x74); EMIT((uint8_t)jmp_off);
    EMIT(0xB8); EMIT32(origep_data);
    EMIT(0xB9); EMIT32(orig_ep_va);
    EMIT(0x8B); EMIT(0x10);
    EMIT(0x89); EMIT(0x11);
    EMIT(0x8A); EMIT(0x50); EMIT(0x04);
    EMIT(0x88); EMIT(0x51); EMIT(0x04);
    EMIT(0x61);
    EMIT(0x68); EMIT32(orig_ep_va);
    EMIT(0xC3);

    *code_len = p - code;
    return 1;
#undef EMIT
#undef EMIT16
#undef EMIT32
}

static int rpm(HANDLE hp, void *addr, void *buf, size_t len) {
    SIZE_T rd;
    return ReadProcessMemory(hp, addr, buf, len, &rd) && rd == len;
}
static int wpm(HANDLE hp, void *addr, void *buf, size_t len) {
    SIZE_T wr;
    return WriteProcessMemory(hp, addr, buf, len, &wr) && wr == len;
}

/* --- First-run setup --- */

/* Never overwrites a file the player already has in the game folder. */
static void install_companion_files(const wchar_t *game_dir) {
    static const wchar_t *files[] = { L"d3d9.dll", L"dxvk.conf" };
    wchar_t own_dir[MAX_PATH], from[MAX_PATH], to[MAX_PATH];
    GetModuleFileNameW(NULL, own_dir, MAX_PATH);
    wchar_t *slash = wcsrchr(own_dir, L'\\');
    if (!slash) return;
    *slash = 0;
    if (_wcsicmp(own_dir, game_dir) == 0) return;

    _snwprintf(to, MAX_PATH, L"%ls\\%ls", game_dir, files[0]);
    if (GetFileAttributesW(to) != INVALID_FILE_ATTRIBUTES) return;
    for (int i = 0; i < 2; i++) {
        _snwprintf(from, MAX_PATH, L"%ls\\%ls", own_dir, files[i]);
        _snwprintf(to, MAX_PATH, L"%ls\\%ls", game_dir, files[i]);
        if (GetFileAttributesW(from) == INVALID_FILE_ATTRIBUTES) continue;
        if (g_dry_run) status(L"[DRY RUN] Would add %ls to the game folder", files[i]);
        else if (CopyFileW(from, to, TRUE)) status(L"Added %ls to the game folder", files[i]);
        else status(L"Could not add %ls (code %lu)", files[i], GetLastError());
    }
}

static int settings_path(wchar_t *out, const wchar_t *file) {
    wchar_t docs[MAX_PATH];
    if (SHGetFolderPathW(NULL, CSIDL_PERSONAL, NULL, 0, docs) != S_OK) return 0;
    _snwprintf(out, MAX_PATH, L"%ls\\BioWare\\Dragon Age\\Settings\\%ls", docs, file);
    out[MAX_PATH - 1] = 0;
    return 1;
}

static int saved_borderless(void) {
    wchar_t marker[MAX_PATH];
    if (!settings_path(marker, L"dao-4gb-patch.ini")) return -1;
    return (int)GetPrivateProfileIntW(L"Setup", L"Borderless", -1, marker);
}

static int saved_lock_mouse(void) {
    wchar_t marker[MAX_PATH];
    return settings_path(marker, L"dao-4gb-patch.ini") &&
           GetPrivateProfileIntW(L"Setup", L"LockMouse", 0, marker);
}

static void save_lock_mouse(int on) {
    wchar_t marker[MAX_PATH];
    if (settings_path(marker, L"dao-4gb-patch.ini"))
        WritePrivateProfileStringW(L"Setup", L"LockMouse", on ? L"1" : L"0", marker);
}

static void save_borderless(int on) {
    wchar_t marker[MAX_PATH];
    if (settings_path(marker, L"dao-4gb-patch.ini"))
        WritePrivateProfileStringW(L"Setup", L"Borderless", on ? L"1" : L"0", marker);
}

/* The resolution is set on the first run and when borderless is turned on.
 * After that, a resolution the player picks in Options is kept. */
static void apply_display_settings(void) {
    wchar_t ini[MAX_PATH], backup[MAX_PATH], marker[MAX_PATH];
    if (!settings_path(ini, L"DragonAge.ini") ||
        !settings_path(backup, L"DragonAge.ini.before-4gb-patch") ||
        !settings_path(marker, L"dao-4gb-patch.ini")) return;

    if (GetFileAttributesW(ini) == INVALID_FILE_ATTRIBUTES) {
        if (g_borderless) status(L"Borderless starts from the second launch");
        g_borderless = 0;
        return;
    }

    int full_screen = GetPrivateProfileIntW(L"VideoOptions", L"FullScreen", 1, ini);
    int made_windowed = GetPrivateProfileIntW(L"Setup", L"WindowedByPatch", 0, marker);
    int res_done = GetPrivateProfileIntW(L"Setup", L"ResolutionSet", 0, marker);
    int was_borderless = GetPrivateProfileIntW(L"Setup", L"BorderlessApplied", 0, marker);
    int restore_full = !g_borderless && made_windowed;
    int start_borderless = g_borderless && (full_screen || !was_borderless);

    if (!g_borderless && was_borderless && !g_dry_run)
        WritePrivateProfileStringW(L"Setup", L"BorderlessApplied", L"0", marker);

    if (!restore_full && !start_borderless && (res_done || !full_screen)) {
        status(L"Using your own graphics settings");
        return;
    }

    /* The game's full screen mode always uses the primary monitor. */
    DEVMODEW dm = {0};
    dm.dmSize = sizeof(dm);
    if (!EnumDisplaySettingsW(NULL, ENUM_CURRENT_SETTINGS, &dm)) return;
    if (g_dry_run) {
        status(L"[DRY RUN] Would set %lu x %lu, %ls", dm.dmPelsWidth, dm.dmPelsHeight,
               g_borderless ? L"borderless window" : L"full screen");
        return;
    }

    CopyFileW(ini, backup, TRUE);
    if (start_borderless || !res_done) {
        wchar_t w[16], h[16];
        _snwprintf(w, 16, L"%lu", dm.dmPelsWidth);
        _snwprintf(h, 16, L"%lu", dm.dmPelsHeight);
        if (!WritePrivateProfileStringW(L"VideoOptions", L"ResolutionWidth", w, ini) ||
            !WritePrivateProfileStringW(L"VideoOptions", L"ResolutionHeight", h, ini)) {
            status(L"Could not set resolution (code %lu)", GetLastError());
            return;
        }
        WritePrivateProfileStringW(L"Setup", L"ResolutionSet", L"1", marker);
        status(L"Resolution set to %ls x %ls", w, h);
    }
    if (start_borderless) {
        if (full_screen) {
            WritePrivateProfileStringW(L"VideoOptions", L"FullScreen", L"0", ini);
            WritePrivateProfileStringW(L"Setup", L"WindowedByPatch", L"1", marker);
        }
        WritePrivateProfileStringW(L"Setup", L"BorderlessApplied", L"1", marker);
    } else if (restore_full) {
        WritePrivateProfileStringW(L"VideoOptions", L"FullScreen", L"1", ini);
        WritePrivateProfileStringW(L"Setup", L"WindowedByPatch", L"0", marker);
    }
    status(g_borderless ? L"Display: borderless window" : L"Display: full screen");
}

/* --- Borderless window --- */

typedef struct { DWORD pid; HWND hwnd; } FindGameWindow;

static BOOL CALLBACK find_game_window(HWND hwnd, LPARAM lp) {
    FindGameWindow *f = (FindGameWindow*)lp;
    DWORD pid = 0;
    wchar_t cls[32] = L"";
    RECT rc;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid != f->pid || !IsWindowVisible(hwnd) || GetWindow(hwnd, GW_OWNER)) return TRUE;
    GetClassNameW(hwnd, cls, 32);
    if (wcscmp(cls, L"#32770") == 0) return TRUE; /* message boxes */
    if (!IsIconic(hwnd) && (!GetClientRect(hwnd, &rc) || rc.right < 640 || rc.bottom < 480)) return TRUE;
    f->hwnd = hwnd;
    return FALSE;
}

/* Runs until the game exits. The game puts its border back after a resolution
 * change, so this keeps checking. The window is never stretched: the game reads
 * the mouse in its own resolution, so clicks would land in the wrong place. */
static void keep_borderless(HANDLE process, DWORD pid) {
    HWND ours = NULL;
    RECT target = {0}, last = {0};
    int clipped = 0;
    while (WaitForSingleObject(process, 100) == WAIT_TIMEOUT) {
        FindGameWindow f = { pid, NULL };
        EnumWindows(find_game_window, (LPARAM)&f);

        int active = f.hwnd && !IsIconic(f.hwnd) && GetForegroundWindow() == f.hwnd;
        if ((!active || !g_lock_mouse) && clipped) { ClipCursor(NULL); clipped = 0; }
        if (!f.hwnd || IsIconic(f.hwnd) || IsHungAppWindow(f.hwnd)) continue;

        MONITORINFO mi = { sizeof(mi) };
        POINT origin = {0, 0};
        GetMonitorInfoW(MonitorFromPoint(origin, MONITOR_DEFAULTTOPRIMARY), &mi);
        RECT m = mi.rcMonitor, client, rc;
        int mw = m.right - m.left, mh = m.bottom - m.top;

        LONG style = GetWindowLongW(f.hwnd, GWL_STYLE);
        LONG border = WS_CAPTION | WS_THICKFRAME | WS_SYSMENU | WS_MINIMIZEBOX | WS_MAXIMIZEBOX;
        if ((style & WS_CAPTION) == WS_CAPTION) {
            /* Wait until the game has finished sizing its window. */
            GetClientRect(f.hwnd, &client);
            if (!EqualRect(&client, &last)) { last = client; continue; }

            /* Windows can trim a bordered window that is as big as the screen. */
            int w = client.right, h = client.bottom;
            if (w > mw - 64 && h > mh - 64) { w = mw; h = mh; }
            target.left = m.left + (mw - w) / 2;
            target.top = m.top + (mh - h) / 2;
            target.right = target.left + w;
            target.bottom = target.top + h;
            SetWindowLongW(f.hwnd, GWL_STYLE, (style & ~border) | WS_POPUP);
            SetWindowPos(f.hwnd, NULL, target.left, target.top, w, h,
                         SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED | SWP_ASYNCWINDOWPOS);
            if (!ours) {
                /* A windowed game does not take focus from this window itself. */
                if (GetForegroundWindow() == g_hwnd) SetForegroundWindow(f.hwnd);
                ShowWindowAsync(g_hwnd, SW_SHOWMINNOACTIVE);
            }
            ours = f.hwnd;
        } else if (f.hwnd == ours) {
            SetRectEmpty(&last);
            GetWindowRect(f.hwnd, &rc);
            if (!EqualRect(&rc, &target))
                SetWindowPos(f.hwnd, NULL, target.left, target.top,
                             target.right - target.left, target.bottom - target.top,
                             SWP_NOZORDER | SWP_NOACTIVATE | SWP_ASYNCWINDOWPOS);
        } else {
            continue; /* real full screen: leave it alone */
        }

        /* Optional: keep the mouse off other monitors; Alt+Tab frees it. */
        if (active && g_lock_mouse) {
            RECT clip;
            GetClipCursor(&clip);
            if (clip.left < m.left || clip.top < m.top || clip.right > m.right || clip.bottom > m.bottom)
                ClipCursor(&m);
            clipped = 1;
        }
    }
    if (clipped) ClipCursor(NULL);
}
/* --- Launch thread --- */

static DWORD WINAPI launch_thread(LPVOID param) {
    (void)param;
    wchar_t game_dir[MAX_PATH];
    int have_dir = 0;

    for (int i = 1; i < g_argc; i++) {
        if (_wcsicmp(g_argv[i], L"--dir") == 0 && i + 1 < g_argc) {
            wcsncpy(game_dir, g_argv[++i], MAX_PATH);
            have_dir = 1;
        }
    }

    step(1);
    if (!have_dir) {
        status(L"Finding game...");
        if (!find_game_dir(game_dir, MAX_PATH)) {
            fail_gui(L"Dragon Age: Origins not found in Steam libraries");
            return 1;
        }
    }
    status(L"Found: %ls", game_dir);

    wchar_t orig_exe[MAX_PATH];
    _snwprintf(orig_exe, MAX_PATH, L"%ls\\%ls", game_dir, EXE_NAME);
    _snwprintf(g_copy_exe, MAX_PATH, L"%ls\\%ls", game_dir, COPY_NAME);

    if (GetFileAttributesW(orig_exe) == INVALID_FILE_ATTRIBUTES) {
        fail_gui(L"DAOrigins.exe not found"); return 1;
    }

    if (GetFileAttributesW(g_copy_exe) != INVALID_FILE_ATTRIBUTES) {
        DeleteFileW(g_copy_exe);
        status(L"Cleaned up stale copy from previous run");
    }

    install_companion_files(game_dir);

    int choice = saved_borderless();
    if (choice < 0 && !g_dry_run) {
        choice = MessageBoxW(g_hwnd,
            L"Use a borderless window?\n\n"
            L"Yes: fills the screen, and the game stays visible when you Alt+Tab.\n"
            L"No: normal full screen.\n\n"
            L"You can change this later with the tick box in the patch window.",
            L"DAO 4GB Patch", MB_YESNO | MB_ICONQUESTION) == IDYES;
        save_borderless(choice);
        SendMessageW(g_checkbox, BM_SETCHECK, choice ? BST_CHECKED : BST_UNCHECKED, 0);
    }
    g_borderless = choice > 0;
    apply_display_settings();

    step(2);
    status(L"Creating 4 GB copy...");
    uint16_t orig_chars;
    uint32_t ep_rva, chars_file_off;
    if (!make_laa_copy(orig_exe, g_copy_exe, &orig_chars, &ep_rva, &chars_file_off)) {
        fail_gui(L"Failed to create LAA copy"); return 1;
    }
    status(L"Address space: 2 GB \x2192 4 GB");

    if (g_dry_run) {
        step(7);
        status(L"");
        status(L"[DRY RUN] Would launch %ls with steam.exe as parent.", COPY_NAME);
        status(L"Entry point RVA: 0x%08X, Chars: 0x%04X", ep_rva, orig_chars);
        DeleteFileW(g_copy_exe);
        status(L"LAA copy cleaned up.");
        PostMessageW(g_hwnd, WM_LAUNCH_DONE, 0, 0);
        return 0;
    }

    step(3);
    status(L"Finding Steam...");
    DWORD steam_pid = find_steam_pid();
    if (!steam_pid) { fail_gui(L"Steam is not running"); DeleteFileW(g_copy_exe); return 1; }
    status(L"Steam PID: %lu", steam_pid);

    step(4);
    status(L"Launching game...");
    HANDLE h_steam = OpenProcess(PROCESS_CREATE_PROCESS, FALSE, steam_pid);
    if (!h_steam) { fail_gui(L"Cannot access Steam process"); DeleteFileW(g_copy_exe); return 1; }

    SIZE_T attr_size = 0;
    InitializeProcThreadAttributeList(NULL, 1, 0, &attr_size);
    LPPROC_THREAD_ATTRIBUTE_LIST attr_list = malloc(attr_size);
    InitializeProcThreadAttributeList(attr_list, 1, 0, &attr_size);
    UpdateProcThreadAttribute(attr_list, 0, PROC_THREAD_ATTRIBUTE_PARENT_PROCESS,
                              &h_steam, sizeof(h_steam), NULL, NULL);

    STARTUPINFOEXW si = {0};
    si.StartupInfo.cb = sizeof(si);
    si.lpAttributeList = attr_list;
    PROCESS_INFORMATION pi = {0};
    DWORD flags = CREATE_SUSPENDED | CREATE_UNICODE_ENVIRONMENT | EXTENDED_STARTUPINFO_PRESENT;

    wchar_t cmdline[4096];
    int cpos = _snwprintf(cmdline, 4096, L"\"%ls\"", g_copy_exe);
    int skip_next_dir = 0;
    for (int i = 1; i < g_argc && cpos < 4000; i++) {
        if (_wcsicmp(g_argv[i], L"--dry-run") == 0) continue;
        if (_wcsicmp(g_argv[i], L"--dir") == 0) { skip_next_dir = 1; continue; }
        if (skip_next_dir) { skip_next_dir = 0; continue; }
        if (wcsstr(g_argv[i], L"DAOrigins.exe") != NULL) continue;
        cpos += _snwprintf(cmdline + cpos, 4096 - cpos, L" %ls", g_argv[i]);
    }

    SetEnvironmentVariableA("SteamAppId", STEAM_APP_ID);
    SetEnvironmentVariableA("SteamGameId", STEAM_APP_ID);
    SetEnvironmentVariableA("SteamOverlayGameId", STEAM_APP_ID);
    /* Stops Windows display scaling from resizing the borderless window. */
    if (g_borderless) SetEnvironmentVariableA("__COMPAT_LAYER", "HighDpiAware");

    if (!CreateProcessW(g_copy_exe, cmdline, NULL, NULL, FALSE, flags,
                        NULL, game_dir, (STARTUPINFOW*)&si, &pi)) {
        fail_gui(L"CreateProcess failed"); DeleteFileW(g_copy_exe); return 1;
    }

    step(5);
    status(L"Patching entry point...");
    pNtQueryInformationProcess NtQIP = (pNtQueryInformationProcess)
        GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQueryInformationProcess");
    PROCESS_BASIC_INFORMATION pbi;
    ULONG ret_len;
    NtQIP(pi.hProcess, ProcessBasicInformation, &pbi, sizeof(pbi), &ret_len);

    uint32_t peb_addr = (uint32_t)(uintptr_t)pbi.PebBaseAddress;
    uint32_t image_base;
    rpm(pi.hProcess, (void*)(uintptr_t)(peb_addr + 8), &image_base, 4);
    uint32_t ep_va = image_base + ep_rva;

    uint8_t orig_ep_bytes[5];
    rpm(pi.hProcess, (void*)(uintptr_t)ep_va, orig_ep_bytes, 5);

    void *data_page = VirtualAllocEx(pi.hProcess, NULL, 0x1000, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    void *code_page = VirtualAllocEx(pi.hProcess, NULL, 0x1000, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);

    uint8_t stub_code[512];
    size_t stub_len;
    build_stub(stub_code, sizeof(stub_code), &stub_len,
               (uint32_t)(uintptr_t)data_page, ep_va,
               orig_chars, image_base, chars_file_off, orig_exe, EXE_NAME);

    size_t path_wide_len = (wcslen(orig_exe) + 1) * 2;
    size_t base_wide_len = (wcslen(EXE_NAME) + 1) * 2;
    wpm(pi.hProcess, (char*)data_page + DATA_FULLPATH_OFF, (void*)orig_exe, path_wide_len);
    wpm(pi.hProcess, (char*)data_page + DATA_BASENAME_OFF, (void*)EXE_NAME, base_wide_len);
    wpm(pi.hProcess, (char*)data_page + DATA_ORIGEP_OFF, orig_ep_bytes, 5);
    wpm(pi.hProcess, code_page, stub_code, stub_len);

    uint32_t chars_va = image_base + chars_file_off;
    DWORD old_prot;
    VirtualProtectEx(pi.hProcess, (void*)(uintptr_t)chars_va, 2, PAGE_READWRITE, &old_prot);
    DWORD ep_old_prot;
    VirtualProtectEx(pi.hProcess, (void*)(uintptr_t)ep_va, 5, PAGE_EXECUTE_READWRITE, &ep_old_prot);

    uint8_t hook[5];
    int32_t jmp_rel = (int32_t)((uintptr_t)code_page - (ep_va + 5));
    hook[0] = 0xE9;
    memcpy(hook + 1, &jmp_rel, 4);
    wpm(pi.hProcess, (void*)(uintptr_t)ep_va, hook, 5);
    FlushInstructionCache(pi.hProcess, (void*)(uintptr_t)ep_va, 5);

    step(6);
    status(L"Waiting for Steam validation...");
    ResumeThread(pi.hThread);

    DWORD deadline = GetTickCount() + TIMEOUT_MS;
    int stub_done = 0;
    uint32_t poll_val;
    while (GetTickCount() < deadline) {
        Sleep(POLL_MS);
        if (rpm(pi.hProcess, (char*)data_page + DATA_STATUS_OFF, &poll_val, 4)) {
            if (poll_val == STUB_DONE_VALUE) { stub_done = 1; break; }
        }
        DWORD exit_code;
        if (GetExitCodeProcess(pi.hProcess, &exit_code) && exit_code != STILL_ACTIVE) {
            status(L"Game exited prematurely (code %lu)", exit_code);
            break;
        }
    }

    if (!stub_done) {
        fail_gui(L"Launch failed \x2014 Steam may have rejected the process");
        TerminateProcess(pi.hProcess, 1);
        DeleteFileW(g_copy_exe);
        CloseHandle(pi.hThread); CloseHandle(pi.hProcess); CloseHandle(h_steam);
        return 1;
    }

    uint32_t gate_val = 1;
    wpm(pi.hProcess, (char*)data_page + DATA_GATE_OFF, &gate_val, 4);

    DWORD deadline2 = GetTickCount() + 5000;
    while (GetTickCount() < deadline2) {
        Sleep(POLL_MS);
        uint8_t current_ep[5];
        if (rpm(pi.hProcess, (void*)(uintptr_t)ep_va, current_ep, 5))
            if (memcmp(current_ep, orig_ep_bytes, 5) == 0) break;
    }

    VirtualProtectEx(pi.hProcess, (void*)(uintptr_t)ep_va, 5, ep_old_prot, &old_prot);

    CloseHandle(pi.hThread);
    CloseHandle(h_steam);
    DeleteProcThreadAttributeList(attr_list);
    free(attr_list);

    step(7);
    status(L"");
    status(L"\x2714 Game launched with 4 GB address space");
    status(L"   Steam ownership preserved");
    status(L"");
    status(L"This window will close when the game exits.");

    g_game_process = pi.hProcess;

    if (g_borderless) keep_borderless(pi.hProcess, pi.dwProcessId);
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD game_exit;
    GetExitCodeProcess(pi.hProcess, &game_exit);
    CloseHandle(pi.hProcess);
    g_game_process = NULL;
    DeleteFileW(g_copy_exe);

    PostMessageW(g_hwnd, WM_LAUNCH_DONE, game_exit, 0);
    return 0;
}

/* --- Window procedure --- */

static LRESULT CALLBACK wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_CREATE: {
        RECT cr;
        GetClientRect(hwnd, &cr);
        int cw = cr.right, ch = cr.bottom;
        int margin = cw / 23;  /* ~20px at 460 base */

        UINT dpi = 96;
        {
            typedef UINT (WINAPI *pGetDpiForWindow)(HWND);
            pGetDpiForWindow fn = (pGetDpiForWindow)
                GetProcAddress(GetModuleHandleW(L"user32.dll"), "GetDpiForWindow");
            if (fn) dpi = fn(hwnd);
            else { HDC hdc = GetDC(hwnd); if (hdc) { dpi = GetDeviceCaps(hdc, LOGPIXELSX); ReleaseDC(hwnd, hdc); } }
        }
        int font_body = -MulDiv(14, dpi, 96);
        int font_title = -MulDiv(16, dpi, 96);

        HFONT font = CreateFontW(font_body, 0, 0, 0, FW_NORMAL, 0, 0, 0,
                                  DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
        HFONT hfTitle = CreateFontW(font_title, 0, 0, 0, FW_SEMIBOLD, 0, 0, 0,
                                     DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");

        int y = margin;
        int inner = cw - margin * 2;

        HWND title = CreateWindowW(L"STATIC",
            L"Dragon Age: Origins 4GB Patch",
            WS_CHILD | WS_VISIBLE | SS_CENTER,
            margin, y, inner, MulDiv(24, dpi, 96), hwnd, NULL, NULL, NULL);
        SendMessageW(title, WM_SETFONT, (WPARAM)hfTitle, TRUE);
        y += MulDiv(24, dpi, 96);

        HWND subtitle = CreateWindowW(L"STATIC",
            L"Unofficial community patch",
            WS_CHILD | WS_VISIBLE | SS_CENTER,
            margin, y, inner, MulDiv(20, dpi, 96), hwnd, NULL, NULL, NULL);
        SendMessageW(subtitle, WM_SETFONT, (WPARAM)font, TRUE);
        y += MulDiv(30, dpi, 96);

        g_progress = CreateWindowW(PROGRESS_CLASSW, NULL,
            WS_CHILD | WS_VISIBLE | PBS_SMOOTH,
            margin, y, inner, MulDiv(18, dpi, 96), hwnd, (HMENU)IDC_PROGRESS, NULL, NULL);
        SendMessageW(g_progress, PBM_SETRANGE, 0, MAKELPARAM(0, 7));
        SendMessageW(g_progress, PBM_SETSTEP, 1, 0);
        y += MulDiv(28, dpi, 96);

        g_checkbox = CreateWindowW(L"BUTTON", L"Borderless window (easier Alt+Tab)",
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_AUTOCHECKBOX,
            margin, y, inner, MulDiv(22, dpi, 96), hwnd, (HMENU)IDC_BORDERLESS, NULL, NULL);
        SendMessageW(g_checkbox, WM_SETFONT, (WPARAM)font, TRUE);
        SendMessageW(g_checkbox, BM_SETCHECK, saved_borderless() > 0 ? BST_CHECKED : BST_UNCHECKED, 0);
        y += MulDiv(24, dpi, 96);

        g_lock_mouse = saved_lock_mouse();
        g_lockbox = CreateWindowW(L"BUTTON", L"Keep mouse on the game screen (borderless only)",
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_AUTOCHECKBOX,
            margin, y, inner, MulDiv(22, dpi, 96), hwnd, (HMENU)IDC_LOCKMOUSE, NULL, NULL);
        SendMessageW(g_lockbox, WM_SETFONT, (WPARAM)font, TRUE);
        SendMessageW(g_lockbox, BM_SETCHECK, g_lock_mouse ? BST_CHECKED : BST_UNCHECKED, 0);
        y += MulDiv(30, dpi, 96);

        g_listbox = CreateWindowW(L"LISTBOX", NULL,
            WS_CHILD | WS_VISIBLE | WS_VSCROLL | WS_HSCROLL | WS_BORDER | LBS_NOSEL | LBS_HASSTRINGS,
            margin, y, inner, ch - y - margin, hwnd, (HMENU)IDC_STATUS, NULL, NULL);
        SendMessageW(g_listbox, WM_SETFONT, (WPARAM)font, TRUE);

        CreateThread(NULL, 0, launch_thread, NULL, 0, NULL);
        return 0;
    }

    case WM_COMMAND:
        if (LOWORD(wp) == IDC_BORDERLESS && HIWORD(wp) == BN_CLICKED) {
            int on = SendMessageW(g_checkbox, BM_GETCHECK, 0, 0) == BST_CHECKED;
            save_borderless(on);
            status(L"Borderless %ls the next time you start the game", on ? L"on" : L"off");
        }
        if (LOWORD(wp) == IDC_LOCKMOUSE && HIWORD(wp) == BN_CLICKED) {
            g_lock_mouse = SendMessageW(g_lockbox, BM_GETCHECK, 0, 0) == BST_CHECKED;
            save_lock_mouse(g_lock_mouse);
            status(L"Mouse lock %ls", g_lock_mouse ? L"on" : L"off");
        }
        return 0;

    case WM_LAUNCH_DONE: {
        if (g_dry_run) {
            status(L"Dry run complete. Close this window when done.");
        } else {
            wchar_t buf[128];
            _snwprintf(buf, 128, L"Game exited (code %u). Closing...", (unsigned)wp);
            status(buf);
            SetTimer(hwnd, 1, 2000, NULL);
        }
        return 0;
    }

    case WM_TIMER:
        KillTimer(hwnd, 1);
        DestroyWindow(hwnd);
        return 0;

    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }

    return DefWindowProcW(hwnd, msg, wp, lp);
}

/* Scale a base value by the monitor's DPI (96 = 100%) */
static int dpi_scale(int base, UINT dpi) {
    return MulDiv(base, dpi, 96);
}

int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE hPrev, LPWSTR cmdLine, int nShow) {
    (void)hPrev; (void)cmdLine; (void)nShow;

    g_argv = CommandLineToArgvW(GetCommandLineW(), &g_argc);

    for (int i = 1; i < g_argc; i++) {
        if (_wcsicmp(g_argv[i], L"--dry-run") == 0) g_dry_run = 1;
    }

    /* DPI awareness — Per-Monitor V2 on Win10 1703+, falls back to system-wide */
    {
        typedef BOOL (WINAPI *pSetPMDpiAwarenessCtx)(DPI_AWARENESS_CONTEXT);
        pSetPMDpiAwarenessCtx fn = (pSetPMDpiAwarenessCtx)
            GetProcAddress(GetModuleHandleW(L"user32.dll"), "SetProcessDpiAwarenessContext");
        if (fn) {
            fn(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
        } else {
            typedef BOOL (WINAPI *pSetProcDpiAware)(void);
            pSetProcDpiAware fn2 = (pSetProcDpiAware)
                GetProcAddress(GetModuleHandleW(L"user32.dll"), "SetProcessDPIAware");
            if (fn2) fn2();
        }
    }

    InitCommonControls();

    /* Get DPI of the monitor where the window will appear */
    UINT dpi = 96;
    {
        typedef UINT (WINAPI *pGetDpiForSystem)(void);
        pGetDpiForSystem fn = (pGetDpiForSystem)
            GetProcAddress(GetModuleHandleW(L"user32.dll"), "GetDpiForSystem");
        if (fn) dpi = fn();
        else {
            HDC hdc = GetDC(NULL);
            if (hdc) { dpi = GetDeviceCaps(hdc, LOGPIXELSX); ReleaseDC(NULL, hdc); }
        }
    }

    int wnd_w = dpi_scale(WND_WIDTH, dpi);
    int wnd_h = dpi_scale(WND_HEIGHT, dpi);

    /* Center on the nearest monitor's work area, clamping to fit */
    POINT cursor;
    GetCursorPos(&cursor);
    HMONITOR hmon = MonitorFromPoint(cursor, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi = { sizeof(mi) };
    GetMonitorInfoW(hmon, &mi);
    RECT wa = mi.rcWork;
    int mon_w = wa.right - wa.left;
    int mon_h = wa.bottom - wa.top;

    if (wnd_w > mon_w) wnd_w = mon_w;
    if (wnd_h > mon_h) wnd_h = mon_h;

    int x = wa.left + (mon_w - wnd_w) / 2;
    int y = wa.top + (mon_h - wnd_h) / 2;

    WNDCLASSEXW wc = {0};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = wnd_proc;
    wc.hInstance = hInst;
    wc.hCursor = LoadCursor(NULL, IDC_ARROW);
    wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
    wc.lpszClassName = L"SecondWindLauncher";
    wc.hIcon = LoadIcon(NULL, IDI_APPLICATION);
    RegisterClassExW(&wc);

    g_hwnd = CreateWindowExW(0, L"SecondWindLauncher",
        L"DAO 4GB Patch",
        WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX,
        x, y, wnd_w, wnd_h,
        NULL, NULL, hInst, NULL);

    ShowWindow(g_hwnd, SW_SHOW);
    UpdateWindow(g_hwnd);

    MSG msg;
    while (GetMessageW(&msg, NULL, 0, 0)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    LocalFree(g_argv);
    return (int)msg.wParam;
}
