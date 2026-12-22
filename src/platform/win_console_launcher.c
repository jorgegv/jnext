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
#include <stdio.h>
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

static int fail(const wchar_t *target, DWORD err) {
    wchar_t *msg = NULL;
    FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM |
                   FORMAT_MESSAGE_IGNORE_INSERTS, NULL, err, 0,
                   (LPWSTR)&msg, 0, NULL);
    fwprintf(stderr, L"jnext: cannot start %ls: %ls (error %lu)\n", target,
             msg ? msg : L"", (unsigned long)err);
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
        fputs("jnext: cannot determine the launcher's own path\n", stderr);
        return 1;
    }
    /* Swap the extension of the file-name part for .exe (foo.com -> foo.exe). */
    wchar_t *name = wcsrchr(target, L'\\');
    wchar_t *dot = wcsrchr(name ? name : target, L'.');
    size_t keep = dot ? (size_t)(dot - target) : wcslen(target);
    if (keep + 5 > PATH_CAP) {
        fputs("jnext: the launcher's own path is too long\n", stderr);
        return 1;
    }
    wcscpy(target + keep, L".exe");

    /* The command line goes through verbatim, writable as CreateProcessW wants. */
    const wchar_t *cl = GetCommandLineW();
    wchar_t *cmd = (wchar_t *)malloc((wcslen(cl) + 1) * sizeof(wchar_t));
    if (!cmd)
        return 1;
    wcscpy(cmd, cl);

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
    if (!CreateProcessW(target, cmd, NULL, NULL, TRUE, 0, NULL, NULL, &si, &pi))
        return fail(target, GetLastError());

    CloseHandle(pi.hThread);
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess);
    return (int)code;
}
