/* Runs the assembler, the C compiler and test programs for the native backend
 * tests. A tool that fails, or runs longer than the limit, says what was run,
 * how it ended, how long it took and what it printed. */
#ifndef CASPRIX_TEST_PROCESS_H
#define CASPRIX_TEST_PROCESS_H

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <sys/wait.h>
#endif

/* The same limits as in managed_harness.cmake: tools compete for the processor
 * with other tests, the small test programs hardly do. */
enum { TOOL_LIMIT_S = 120, PROGRAM_LIMIT_S = 30, PROCESS_TIMED_OUT = -2 };

/* Returns the exit code, 128 + the signal, PROCESS_TIMED_OUT, or -1 when the
 * program did not start. `cmd` can be changed by the system. */
static inline int run_process(const char* exe, char* cmd, const char* out_path,
                              const char* err_path, int limit_s) {
#ifdef _WIN32
    SECURITY_ATTRIBUTES sa = { sizeof(sa), NULL, TRUE };
    STARTUPINFOA si;
    PROCESS_INFORMATION pi;
    DWORD code = 1;
    HANDLE out = CreateFileA(out_path, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa,
                             CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    HANDLE err = strcmp(out_path, err_path) == 0 ? out
        : CreateFileA(err_path, GENERIC_WRITE, FILE_SHARE_READ, &sa,
                      CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    int result = -1;
    memset(&si, 0, sizeof(si));
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    si.hStdOutput = out;
    si.hStdError = err;
    if (out == INVALID_HANDLE_VALUE || err == INVALID_HANDLE_VALUE) {
        fprintf(stderr, "cannot write %s: error %lu\n", out_path, (unsigned long)GetLastError());
    } else if (!CreateProcessA(exe, cmd, NULL, NULL, TRUE, 0, NULL, NULL, &si, &pi)) {
        fprintf(stderr, "cannot start %s: error %lu\n", exe, (unsigned long)GetLastError());
    } else {
        if (WaitForSingleObject(pi.hProcess, (DWORD)limit_s * 1000u) == WAIT_TIMEOUT) {
            TerminateProcess(pi.hProcess, 1);
            WaitForSingleObject(pi.hProcess, 5000);
            result = PROCESS_TIMED_OUT;
        } else if (GetExitCodeProcess(pi.hProcess, &code)) {
            result = (int)code;
        }
        CloseHandle(pi.hProcess);
        CloseHandle(pi.hThread);
    }
    if (out != INVALID_HANDLE_VALUE) CloseHandle(out);
    if (err != out && err != INVALID_HANDLE_VALUE) CloseHandle(err);
    return result;
#else
    char line[4600];
    int rc;
    (void)exe;
    (void)limit_s; /* CTest limits the whole test */
    snprintf(line, sizeof(line), "%s > \"%s\" 2> \"%s\"", cmd, out_path, err_path);
    if (strcmp(out_path, err_path) == 0)
        snprintf(line, sizeof(line), "%s > \"%s\" 2>&1", cmd, out_path);
    rc = system(line);
    if (rc < 0) return -1;
    if (WIFSIGNALED(rc)) return 128 + WTERMSIG(rc);
    return WIFEXITED(rc) ? WEXITSTATUS(rc) : -1;
#endif
}

static inline void print_file(const char* path) {
    char part[1024];
    size_t n;
    FILE* file = fopen(path, "rb");
    if (!file) return;
    while ((n = fread(part, 1, sizeof(part), file)) > 0) fwrite(part, 1, n, stderr);
    fclose(file);
}

/* Runs a tool that has to succeed. */
static inline int run_tool(const char* exe, char* cmd) {
    char log[600], shown[4200];
    const time_t started = time(NULL);
    int rc;
    snprintf(log, sizeof(log), "%s/tool_output.txt", CFG_OUT_DIR);
    snprintf(shown, sizeof(shown), "%s", cmd);
    rc = run_process(exe, cmd, log, log, TOOL_LIMIT_S);
    if (rc != 0) {
        fprintf(stderr, "FAIL tool %s (%d) after %.0f s: %s\n",
                rc == PROCESS_TIMED_OUT ? "timed out" : "failed", rc,
                difftime(time(NULL), started), shown);
        print_file(log);
    }
    return rc;
}

static inline int run_captured(const char* exe, const char* out_path, const char* err_path) {
    char cmd[1200];
    int rc;
    snprintf(cmd, sizeof(cmd), "\"%s\"", exe);
    rc = run_process(exe, cmd, out_path, err_path, PROGRAM_LIMIT_S);
    if (rc == PROCESS_TIMED_OUT)
        fprintf(stderr, "FAIL %s ran longer than %d s\n", exe, PROGRAM_LIMIT_S);
    return rc;
}

#endif
