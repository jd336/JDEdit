#ifndef JDEDIT_RUNNER_H
#define JDEDIT_RUNNER_H

#include <windows.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    HANDLE process;
    HANDLE outRead;
    HANDLE inWrite;
    DWORD processId;
    BOOL running;
    BOOL pty;
    PVOID pseudoConsole;
    char pending[8];
    int pendingLen;
} JRunner;

void RunnerInit(JRunner *runner);
BOOL RunnerStart(JRunner *runner, const char *commandLine,
                 const char *workingDirectory, int cols, int rows);
void RunnerPump(JRunner *runner, HWND outputTerminal);
void RunnerWriteInput(JRunner *runner, const char *text);
void RunnerWriteRaw(JRunner *runner, const void *data, int len);
void RunnerResize(JRunner *runner, int cols, int rows);
void RunnerInterrupt(JRunner *runner);
void RunnerStop(JRunner *runner);
BOOL RunnerIsRunning(const JRunner *runner);
BOOL RunnerIsPty(const JRunner *runner);
BOOL RunnerHasActiveChild(const JRunner *runner);

#ifdef __cplusplus
}
#endif

#endif