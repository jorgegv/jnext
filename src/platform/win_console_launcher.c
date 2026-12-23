/* jnext.com: console-subsystem launcher for the GUI-subsystem jnext.exe.
 *
 * cmd.exe does not wait for a GUI-subsystem program started from a prompt, so
 * `jnext` typed there returned the prompt at once and jnext's output landed
 * after it. cmd and PowerShell resolve a bare `jnext` through PATHEXT, which
 * lists .COM before .EXE, so this console program runs instead; it starts the
 * jnext.exe beside it with the same command line and standard handles, waits
 * for it, and returns its exit status. cmd waits for a console program, in
 * interactive use and in batch files alike, so the prompt comes back by itself
 * and redirection and `||` / `&&` behave as for any command.
 *
 * JNEXT_CONSOLE_LAUNCHER=1 is set for the child: it tells jnext.exe that its
 * caller waits, so it must not post the Enter keystroke it posts when a shell
 * does not wait (src/platform/win_console.cpp).
 *
 * Plain C, Windows XP+ APIs only, imports KERNEL32 and msvcrt. Not part of any
 * jnext library: it is built as its own target (CMakeLists.txt).
 */
#include <windows.h>
#include <stdlib.h>
#include <wchar.h>

#define PATH_CAP 32768

/* Swallow Ctrl+C / Ctrl+Break here: the console delivers them to every process
 * attached to it, jnext.exe included, which ends itself. Not
 * SetConsoleCtrlHandler(NULL, TRUE): that "ignore Ctrl+C" flag is inherited by
 * the child and would make jnext.exe deaf to it. */
static BOOL WINAPI ctrl_handler(DWORD type) {
    return type == CTRL_C_EVENT || type == CTRL_BREAK_EVENT;
}

/* One error line on stderr, in wide characters: the path and the system text
 * can hold any character. A console takes UTF-16 directly; a redirected
 * stderr gets UTF-8. (The CRT's fwprintf drops the spaces on a narrow stream.) */
static void put_err(const wchar_t *text) {
    HANDLE h = GetStdHandle(STD_ERROR_HANDLE);
    DWORD wrote, mode;
    int len = (int)wcslen(text);
    if (!h || h == INVALID_HANDLE_VALUE)
        return;
    if (GetConsoleMode(h, &mode)) {
        WriteConsoleW(h, text, (DWORD)len, &wrote, NULL);
        return;
    }
    int n = WideCharToMultiByte(CP_UTF8, 0, text, len, NULL, 0, NULL, NULL);
    char *u8 = n > 0 ? (char *)malloc((size_t)n) : NULL;
    if (u8 && WideCharToMultiByte(CP_UTF8, 0, text, len, u8, n, NULL, NULL) > 0)
        WriteFile(h, u8, (DWORD)n, &wrote, NULL);
    free(u8);
}

static int fail(const wchar_t *target, DWORD err) {
    wchar_t *msg = NULL;
    FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM |
                   FORMAT_MESSAGE_IGNORE_INSERTS, NULL, err, 0,
                   (LPWSTR)&msg, 0, NULL);
    if (msg) {
        size_t m = wcslen(msg);
        while (m && (msg[m - 1] == L'\r' || msg[m - 1] == L'\n' || msg[m - 1] == L' '))
            msg[--m] = 0;
    }
    size_t cap = wcslen(target) + (msg ? wcslen(msg) : 0) + 64;
    wchar_t *line = (wchar_t *)malloc(cap * sizeof(wchar_t));
    if (line) {
        _snwprintf(line, cap, L"jnext: cannot start %ls: %ls (error %lu)\r\n",
                   target, msg ? msg : L"", (unsigned long)err);
        line[cap - 1] = 0;
        put_err(line);
        free(line);
    }
    if (msg)
        LocalFree(msg);
    return 1;
}

int main(void) {
    wchar_t *target = (wchar_t *)malloc(PATH_CAP * sizeof(wchar_t));
    if (!target)
        return 1;
    DWORD n = GetModuleFileNameW(NULL, target, PATH_CAP);
    if (n == 0 || n >= PATH_CAP) {
        put_err(L"jnext: cannot determine the launcher's own path\r\n");
        return 1;
    }
    /* Swap the extension of the file-name part for .exe (foo.com -> foo.exe). */
    wchar_t *name = wcsrchr(target, L'\\');
    wchar_t *dot = wcsrchr(name ? name : target, L'.');
    size_t keep = dot ? (size_t)(dot - target) : wcslen(target);
    if (keep + 5 > PATH_CAP) {
        put_err(L"jnext: the launcher's own path is too long\r\n");
        return 1;
    }
    wcscpy(target + keep, L".exe");

    /* The command line goes through verbatim, writable as CreateProcessW wants. */
    const wchar_t *cl = GetCommandLineW();
    wchar_t *cmd = (wchar_t *)malloc((wcslen(cl) + 1) * sizeof(wchar_t));
    if (!cmd)
        return 1;
    wcscpy(cmd, cl);

    /* Windows gives a GUI-subsystem child the console's standard handles only
     * through STARTF_USESTDHANDLES, and CreateProcess documents that those
     * handles must be inheritable and bInheritHandles TRUE. Wine copies them
     * anyway, so no row under wine can pin this; it matters on real Windows. */
    HANDLE h[3] = { GetStdHandle(STD_INPUT_HANDLE), GetStdHandle(STD_OUTPUT_HANDLE),
                    GetStdHandle(STD_ERROR_HANDLE) };
    for (int i = 0; i < 3; ++i)
        if (h[i] && h[i] != INVALID_HANDLE_VALUE)
            SetHandleInformation(h[i], HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT);

    STARTUPINFOW si;
    ZeroMemory(&si, sizeof si);
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = h[0];
    si.hStdOutput = h[1];
    si.hStdError = h[2];
    PROCESS_INFORMATION pi;

    SetConsoleCtrlHandler(ctrl_handler, TRUE);
    SetEnvironmentVariableW(L"JNEXT_CONSOLE_LAUNCHER", L"1");
    /* The environment is inherited on purpose (LANG=C rule exempt for cause):
     * the child is jnext itself, nothing here reads its output, LANG is not how
     * Windows localises a program, and a launch through jnext.com must see the
     * same environment as a direct jnext.exe launch (as src/core/win_process.h). */
    if (!CreateProcessW(target, cmd, NULL, NULL, TRUE, 0, NULL, NULL, &si, &pi))
        return fail(target, GetLastError());

    CloseHandle(pi.hThread);
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess);
    return (int)code;
}
