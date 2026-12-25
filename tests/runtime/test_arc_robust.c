/* Isolated robustness checks for ARC failure paths.
 * Expected aborts run in a child process so the test runner itself does
 * not take the invalid access or count-error trap. */

#include "memory/arc.h"
#include "memory/native_class.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>
#else
#include <sys/wait.h>
#include <unistd.h>
#endif

static int failures;

static int run_child(const char* self, const char* mode) {
#ifdef _WIN32
    char cmd[1024];
    STARTUPINFOA si;
    PROCESS_INFORMATION pi;
    DWORD code = 1;
    snprintf(cmd, sizeof(cmd), "\"%s\" %s", self, mode);
    memset(&si, 0, sizeof(si));
    si.cb = sizeof(si);
    if (!CreateProcessA(self, cmd, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi))
        return -1;
    WaitForSingleObject(pi.hProcess, 15000);
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    return (int)code;
#else
    pid_t pid = fork();
    int status = 0;
    if (pid < 0) return -1;
    if (pid == 0) {
        execl(self, self, mode, (char*)NULL);
        _exit(127);
    }
    if (waitpid(pid, &status, 0) < 0) return -1;
    if (WIFSIGNALED(status)) return 128 + WTERMSIG(status);
    return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
#endif
}

static int child_mode(const char* mode) {
    if (strcmp(mode, "null") == 0) {
        casprix_native_arc_retain(NULL);
        casprix_native_arc_release(NULL);
        return 0;
    }
    if (strcmp(mode, "invalid_layout") == 0) {
        int bad[1] = { 4 };
        (void)casprix_native_obj_alloc(16, 1, bad, "Bad");
        return 0;
    }
    return 2;
}

int main(int argc, char** argv) {
    int rc;
    if (argc > 1) return child_mode(argv[1]);

    rc = run_child(argv[0], "null");
    if (rc != 0) {
        fprintf(stderr, "FAIL null retain/release child rc=%d\n", rc);
        failures++;
    }

    /* A second release after the allocation is freed is a use-after-free,
     * not a reliably detectable over-release. That path is unsupported. */

    rc = run_child(argv[0], "invalid_layout");
    if (rc == 0) {
        fprintf(stderr, "FAIL invalid layout did not abort\n");
        failures++;
    }

    {
        void* obj = casprix_native_obj_alloc(16, 0, NULL, "Leaf");
        casprix_native_arc_release(obj);
        if (casprix_native_live_objects() != 0) {
            fprintf(stderr, "FAIL robustness leftover live objects\n");
            failures++;
        }
    }

    if (failures) {
        fprintf(stderr, "arc robustness: %d failure(s)\n", failures);
        return 1;
    }
    printf("arc robustness: ok\n");
    return 0;
}
