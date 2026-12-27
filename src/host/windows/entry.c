#include <windows.h>
#ifdef EVIL_DEAD_PLAYTEST
#include <shlobj.h>
#endif
#include <dbghelp.h>
#include "debug_menu.h"
#include "frontend_settings.h"
#include "game_window.h"
#include "host/host.h"
#include "controller_input.h"
#include <stdio.h>
#include <stdlib.h>
#include <stdbool.h>
#include <string.h>
#include <math.h>

/* xboxrecomp runtime headers */
#include <xbox/xboxrecomp.h>

static BOOL CALLBACK find_game_window(HWND window, LPARAM result)
{
    char name[64];
    DWORD pid;
    GetWindowThreadProcessId(window, &pid);
    if (pid == GetCurrentProcessId() && GetClassNameA(window, name, sizeof name) &&
        !strcmp(name, "XboxRecompFramebuffer")) {
        *(HWND *)result = window;
        return FALSE;
    }
    return TRUE;
}

HWND recomp_game_window(void)
{
    HWND window = NULL;
    EnumWindows(find_game_window, (LPARAM)&window);
    return window;
}

void recomp_quit_to_desktop(void)
{
    HWND window = recomp_game_window();
    if (window)
        PostMessageW(window, WM_CLOSE, 0, 0);
}

/* The exception handler needs the faulting thread's guest registers. */
extern RECOMP_TLS uint32_t g_eax, g_ecx, g_edx, g_esp;
extern RECOMP_TLS uint32_t g_ebx, g_esi, g_edi;
extern ptrdiff_t g_xbox_mem_offset;

/* Name the guest function a fault happened in, and recover the call chain.
 *
 * Recompiled code faults as ordinary native code, so the exception record
 * carries a host RIP and nothing else -- there is no guest program counter to
 * report, and the host address changes every build. Two things recover the
 * guest view:
 *
 *   - every generated function is a real symbol in the image (sub_005A03C0
 *     and so on), so the linker's PDB already maps host address back to guest
 *     function. dbghelp turns an anonymous RIP into that name.
 *
 *   - every lifted call pushes its guest return address onto the guest stack
 *     before jumping, so the stack still holds the chain. Scanning up from esp
 *     for values inside the code sections recovers it.
 *
 * ponytail: the stack scan is a scan, not a frame walk -- these are FPO frames
 * with no reliable ebp chain, so there is nothing to walk. It over-reports,
 * since addresses from returned-from calls linger below esp, but naming the
 * guest function is the whole question at a fault.
 *
 * Requires linking dbghelp and keeping the .pdb beside the .exe.
 */
static void print_guest_context(void *rip)
{
    /* SYMBOL_INFO is variable-length: the name is written past the struct, so
     * it must be over-allocated with MaxNameLen set to the slack. */
    char buf[sizeof(SYMBOL_INFO) + 256];
    SYMBOL_INFO *sym = (SYMBOL_INFO *)buf;
    DWORD64 disp = 0;

    memset(buf, 0, sizeof(buf));
    sym->SizeOfStruct = sizeof(SYMBOL_INFO);
    sym->MaxNameLen = 255;
    if (SymFromAddr(GetCurrentProcess(), (DWORD64)(uintptr_t)rip, &disp, sym))
        fprintf(stderr, "  in %s+0x%llX\n",
                sym->Name, (unsigned long long)disp);

    if (g_xbox_mem_offset && g_esp) {
        const uint32_t *sp =
            (const uint32_t *)((uintptr_t)g_xbox_mem_offset + g_esp);
        int shown = 0, i;
        fprintf(stderr, "  guest stack (return addresses, innermost first):\n");
        for (i = 0; i < 256 && shown < 24; i++) {
            uint32_t v = sp[i];
            if (v > g_xbox_code_lo && v < g_xbox_code_hi) {
                fprintf(stderr, "    [esp+%-4d] 0x%08X\n", i * 4, v);
                shown++;
            }
        }
        /* When the frame is gone, say so, and fall back on what is left.
         *
         * A fault inside a block copy leaves no return address in range: the
         * copy is a host memmove and its caller's frame is further up than
         * this reaches. Worse, a copy that ran past its buffer overwrites the
         * stack itself, so the list comes out empty exactly when it is most
         * needed -- and an empty list under a promising heading reads like
         * "nothing to see" rather than "the evidence is destroyed". */
        if (!shown)
            fprintf(stderr, "    (no return addresses in range)\n");

        /* Everything below only pays for itself when the scan came back
         * empty. A crash where the chain was recovered already says what
         * happened, and burying that under another twenty lines makes the
         * common report worse to read. */
        if (!shown) {
            uint32_t k;

            /* The indirect-call history, which the stack cannot overwrite.
             * recomp_manual.c prints this too, but only from
             * recomp_icall_fail_log -- a page fault inside a block copy
             * never reaches that path, and this is the same information by
             * the route the fault actually took.
             *
             * Declared here rather than included: main.c does not pull in
             * recomp_types.h, and recomp_manual.c spells it the same way. */
            extern volatile uint32_t g_icall_trace[16];
            extern volatile uint32_t g_icall_trace_idx;

            fprintf(stderr, "  recent ICALL targets:");
            for (k = 0; k < 16; k++)
                fprintf(stderr, " %08X",
                        g_icall_trace[(g_icall_trace_idx + k) & 15]);
            fprintf(stderr, "\n");

            /* The frame unfiltered. The pointers and lengths handed to
             * whatever faulted live here and look nothing like code, so the
             * filter above drops exactly what is wanted. On the crash this
             * was written for, one of these words was the end of the mapped
             * RAM mirror -- which is what identified the fault as a copy
             * running off its buffer rather than a stray pointer. */
            for (i = 0; i < 20; i++)
                fprintf(stderr, "    raw[esp+%-4d] 0x%08X\n", i * 4, sp[i]);
        }
    }
}

static LONG CALLBACK veh_handler(PEXCEPTION_POINTERS ep)
{
    if (ep->ExceptionRecord->ExceptionCode != EXCEPTION_ACCESS_VIOLATION)
        return EXCEPTION_CONTINUE_SEARCH;

    if (ep->ExceptionRecord->ExceptionCode == EXCEPTION_ACCESS_VIOLATION) {
        uintptr_t fault_addr = ep->ExceptionRecord->ExceptionInformation[1];

        /*
         * GPU register probe at 0xFD000000 range.
         * Some games probe NV2A registers directly. On real hardware this
         * returns GPU state; here we just skip the instruction.
         * TODO: Implement mini x86-64 decoder for instruction skipping,
         * or connect to the xbox_nv2a library for proper handling.
         */
        if (fault_addr >= 0xFD000000 && fault_addr < 0xFE000000) {
            return EXCEPTION_CONTINUE_SEARCH;
        }

        /* Trapped hardware registers (APU, USB OHCI) -> their models.
         *
         * The other half of RECOMP_AC97_READY: reporting the codec ready is
         * what lets DirectSoundCreate past its first gate, and from there it
         * drives the APU directly, so the registers have to fault to be seen.
         * "Handled" means the access was decoded and the instruction stepped
         * over, so execution resumes instead of unwinding. */
        if (xbox_VehMmioFault(ep))
            return EXCEPTION_CONTINUE_EXECUTION;

        fprintf(stderr, "[CRASH] Access violation at RIP=0x%llX, fault addr=0x%llX (%s)\n",
            (unsigned long long)ep->ContextRecord->Rip,
            (unsigned long long)fault_addr,
            ep->ExceptionRecord->ExceptionInformation[0] ? "write" : "read");
        fprintf(stderr, "  Xbox regs: eax=0x%08X ecx=0x%08X edx=0x%08X esp=0x%08X\n",
            g_eax, g_ecx, g_edx, g_esp);
        fprintf(stderr, "  Xbox regs: ebx=0x%08X esi=0x%08X edi=0x%08X\n",
            g_ebx, g_esi, g_edi);
        fprintf(stderr, "  Xbox VA of fault: 0x%08X\n",
            (uint32_t)(fault_addr - (uintptr_t)g_xbox_mem_offset));
        print_guest_context((void *)ep->ContextRecord->Rip);

        /* Print native stack return addresses for debugging */
        {
            uintptr_t *sp = (uintptr_t *)ep->ContextRecord->Rsp;
            fprintf(stderr, "  Native stack (first 8 return addrs):\n");
            for (int i = 0; i < 64 && sp[i]; i++) {
                if (sp[i] >= 0x140000000ULL && sp[i] < 0x150000000ULL) {
                    fprintf(stderr, "    [%d] 0x%llX\n", i, (unsigned long long)sp[i]);
                }
            }
        }
        fflush(stderr);
    }

    return EXCEPTION_CONTINUE_SEARCH;
}

static BOOL game_files_exist_in(const char *directory)
{
    char xbe_path[MAX_PATH];
    int length;
    DWORD attributes;

    length = snprintf(xbe_path, sizeof(xbe_path), "%s\\game\\Default.xbe", directory);
    if (length < 0 || (size_t)length >= sizeof(xbe_path))
        return FALSE;

    attributes = GetFileAttributesA(xbe_path);
    return attributes != INVALID_FILE_ATTRIBUTES
        && !(attributes & FILE_ATTRIBUTE_DIRECTORY);
}

/* Resolve the game data from the executable's location so launching the EXE
 * from Explorer or a shortcut does not depend on the caller's working folder.
 * The project root contains both the game/ junction and the build/ directory. */
static BOOL set_project_working_directory(void)
{
    char module_path[MAX_PATH];
    DWORD length;
    char *slash;
    unsigned level;

    /* The portable host starts the shipped binary in the prepared content
     * folder. Never walk up into a different install in this mode. */
    const wchar_t *data = _wgetenv(L"RECOMPLAUNCHER_DATA");
    if (data && *data) {
        wchar_t home[MAX_PATH];
        return _snwprintf_s(home, MAX_PATH, _TRUNCATE, L"%ls\\Boomstick", data) > 0
            && SetCurrentDirectoryW(home) && game_files_exist_in(".");
    }

    length = GetModuleFileNameA(NULL, module_path, (DWORD)sizeof(module_path));
    if (!length || length >= sizeof(module_path))
        return FALSE;

    slash = strrchr(module_path, '\\');
    if (!slash)
        slash = strrchr(module_path, '/');
    if (!slash)
        return FALSE;
    *slash = '\0';

    for (level = 0; level < 8; level++) {
        if (game_files_exist_in(module_path)) {
            if (SetCurrentDirectoryA(module_path))
                return TRUE;
            fprintf(stderr, "[BOOT] SetCurrentDirectoryA(%s) failed: error %lu\n",
                    module_path, (unsigned long)GetLastError());
            return FALSE;
        }

        /* An unprepared kit must not silently borrow data from a parent install. */
        char setup[MAX_PATH];
        int count = snprintf(setup, sizeof(setup), "%s\\Setup.cmd", module_path);
        if (count > 0 && (size_t)count < sizeof(setup) &&
            GetFileAttributesA(setup) != INVALID_FILE_ATTRIBUTES)
            return FALSE;

        slash = strrchr(module_path, '\\');
        if (!slash || slash <= module_path + 2)
            break;
        *slash = '\0';
    }

    /* Standalone development executables may run from a supplied project root. */
    return game_files_exist_in(".");
}
#ifdef EVIL_DEAD_PLAYTEST
static BOOL prepare_playtest_profile(wchar_t directory[MAX_PATH], char utf8[MAX_PATH * 4])
{
    wchar_t local[MAX_PATH];
    if (FAILED(SHGetFolderPathW(NULL, CSIDL_LOCAL_APPDATA, NULL, SHGFP_TYPE_CURRENT, local)))
        return FALSE;
    int length = _snwprintf_s(directory, MAX_PATH, _TRUNCATE, L"%ls\\EvilDeadRecomp\\Playtest", local);
    /* The runtime reserves 96 characters for Xbox slot names and filenames. */
    if (length < 0 || length + 1 > MAX_PATH - 96)
        return FALSE;
    int error = SHCreateDirectoryExW(NULL, directory, NULL);
    if (error != ERROR_SUCCESS && error != ERROR_ALREADY_EXISTS)
        return FALSE;
    DWORD attributes = GetFileAttributesW(directory);
    if (attributes == INVALID_FILE_ATTRIBUTES || !(attributes & FILE_ATTRIBUTE_DIRECTORY))
        return FALSE;
    if (!WideCharToMultiByte(CP_UTF8, 0, directory, -1, utf8, MAX_PATH * 4, NULL, NULL))
        return FALSE;
    /* Explicit user storage also disables the runtime's legacy game-folder save lookup. */
    return _putenv_s("RECOMP_SAVE_DIR", utf8) == 0;
}
#endif

int WINAPI WinMain(HINSTANCE hInstance, HINSTANCE hPrevInstance,
                   LPSTR lpCmdLine, int nCmdShow)
{
    const wchar_t *settings_directory = NULL;
    const char *save_directory = NULL;
#ifdef EVIL_DEAD_PLAYTEST
    wchar_t playtest_directory[MAX_PATH];
    char playtest_utf8[MAX_PATH * 4];
    if (!prepare_playtest_profile(playtest_directory, playtest_utf8)) {
        MessageBoxW(NULL, L"Could not open the playtest save folder under Local AppData.",
                    L"Evil Dead Playtest", MB_ICONERROR);
        return 1;
    }
    settings_directory = playtest_directory;
    save_directory = playtest_utf8;
#else
    /* Keep the sparse Xbox partition images separate from the small player
     * profile (RECOMP_SAVE_DIR). The kernel resolves this from Boomstick/. */
    const wchar_t *portable_data = _wgetenv(L"RECOMPLAUNCHER_DATA");
    if (portable_data && *portable_data)
        save_directory = "..\\cache";
#endif

    (void)hInstance;
    (void)hPrevInstance;
    (void)lpCmdLine;
    (void)nCmdShow;

    /* Unbuffered output for immediate visibility during debugging */
    setvbuf(stdout, NULL, _IONBF, 0);
    setvbuf(stderr, NULL, _IONBF, 0);

    printf("=== Evil Dead - A Fistful of Boomstick - Static Recompilation ===\n");
    if (!set_project_working_directory() || GetFileAttributesA(".setup-incomplete") != INVALID_FILE_ATTRIBUTES) {
        fprintf(stderr, "[BOOT] Game files missing or setup incomplete\n");
        MessageBoxA(NULL, "Run Setup.cmd first and select the extracted Xbox folder containing Default.xbe.", "Recomp", MB_ICONERROR);
        return 1;
    }

    boomstick_defaults();
    /* Use the switchable DXGI presenter. Start unpaced like the title's
     * previous default window, and honor explicit launcher preferences. */
    const int default_presenter = !getenv("RECOMP_D3D_PRESENT");
    if (default_presenter)
        _putenv_s("RECOMP_D3D_PRESENT", "1");
    SetProcessDPIAware();
    if (!getenv("RECOMP_VIDEO_WIDESCREEN"))
        _putenv_s("RECOMP_VIDEO_WIDESCREEN", "1");
    if (!getenv("RECOMP_FULLSCREEN"))
        _putenv_s("RECOMP_FULLSCREEN", "1");
    extern int recomp_init_level_renderer(void);
    recomp_debug_init(settings_directory);
    if (default_presenter && !getenv("RECOMP_PRESENT_VSYNC"))
        _putenv_s("RECOMP_PRESENT_VSYNC", "0");
    if (!getenv("RECOMP_SOFTWARE_RENDERER"))
        recomp_init_level_renderer();
    /* Install VEH handler (first handler in chain) */
    /* Load symbols up front rather than from inside the handler: at fault
     * time the process is already in a bad way, and SymInitialize
     * allocates. Failure is not fatal -- the handler prints no name. */
    SymSetOptions(SYMOPT_DEFERRED_LOADS | SYMOPT_UNDNAME);
    SymInitialize(GetCurrentProcess(), NULL, TRUE);
    AddVectoredExceptionHandler(1, veh_handler);

    return boomstick_run(save_directory);
}

void host_default(const char *key, const char *value)
{
    if (!getenv(key)) _putenv_s(key, value);
}

void host_error(const char *message)
{
    MessageBoxA(NULL, message, "Recomp", MB_ICONERROR);
}

int host_pad_connected(void)
{
    return ed_poll_pad(NULL) != PAD_NONE;
}

/* Console entry point (for debugging -- lets you see printf output) */
int main(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    return WinMain(GetModuleHandle(NULL), NULL, GetCommandLineA(), SW_SHOW);
}
