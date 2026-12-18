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
} JRunner;

void RunnerInit(JRunner *runner);
BOOL RunnerStart(JRunner *runner, const char *commandLine,
                 const char *workingDirectory);
void RunnerPump(JRunner *runner, HWND outputEdit);
void RunnerWriteInput(JRunner *runner, const char *text);
void RunnerStop(JRunner *runner);
BOOL RunnerIsRunning(const JRunner *runner);

#ifdef __cplusplus
}
#endif

#endif
