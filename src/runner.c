#include "runner.h"
#include "i18n.h"

#include <stdlib.h>
#include <string.h>

#ifndef CREATE_NO_WINDOW
#define CREATE_NO_WINDOW 0x08000000
#endif

#define WM_USER_LOCAL 0x0400
#ifndef EM_REPLACESEL
#define EM_REPLACESEL (WM_USER_LOCAL + 84)
#endif
#ifndef EM_SETREADONLY
#define EM_SETREADONLY (WM_USER_LOCAL + 207)
#endif

void RunnerInit(JRunner *runner)
{
    if (runner == NULL) return;
    ZeroMemory(runner, sizeof(*runner));
    runner->outRead = INVALID_HANDLE_VALUE;
    runner->inWrite = INVALID_HANDLE_VALUE;
}

static void AppendBytes(HWND output, const char *data, DWORD size)
{
    char *buffer;
    DWORD length;

    if (output == NULL || data == NULL || size == 0) return;

    buffer = (char *)malloc((size_t)size + 1);
    if (buffer == NULL) return;
    memcpy(buffer, data, size);
    buffer[size] = '\0';

    length = (DWORD)SendMessageA(output, WM_GETTEXTLENGTH, 0, 0);
    SendMessageA(output, EM_SETREADONLY, FALSE, 0);
    SendMessageA(output, EM_SETSEL, (WPARAM)length, (LPARAM)length);
    SendMessageA(output, EM_REPLACESEL, TRUE, (LPARAM)buffer);
    SendMessageA(output, EM_SETREADONLY, TRUE, 0);
    SendMessageA(output, WM_VSCROLL, SB_BOTTOM, 0);

    free(buffer);
}

BOOL RunnerStart(JRunner *runner, const char *commandLine,
                 const char *workingDirectory)
{
    SECURITY_ATTRIBUTES sa;
    HANDLE outWrite = INVALID_HANDLE_VALUE;
    HANDLE inRead = INVALID_HANDLE_VALUE;
    STARTUPINFOA si;
    PROCESS_INFORMATION pi;
    char *mutableCommand;
    size_t len;

    if (runner == NULL || commandLine == NULL || RunnerIsRunning(runner)) {
        return FALSE;
    }

    ZeroMemory(&sa, sizeof(sa));
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;

    if (!CreatePipe(&runner->outRead, &outWrite, &sa, 0)) {
        return FALSE;
    }
    SetHandleInformation(runner->outRead, HANDLE_FLAG_INHERIT, 0);

    if (!CreatePipe(&inRead, &runner->inWrite, &sa, 0)) {
        CloseHandle(runner->outRead);
        CloseHandle(outWrite);
        runner->outRead = INVALID_HANDLE_VALUE;
        return FALSE;
    }
    SetHandleInformation(runner->inWrite, HANDLE_FLAG_INHERIT, 0);

    ZeroMemory(&si, sizeof(si));
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = inRead;
    si.hStdOutput = outWrite;
    si.hStdError = outWrite;

    ZeroMemory(&pi, sizeof(pi));
    len = strlen(commandLine);
    mutableCommand = (char *)malloc(len + 1);
    if (mutableCommand == NULL) {
        CloseHandle(runner->outRead);
        CloseHandle(outWrite);
        CloseHandle(inRead);
        CloseHandle(runner->inWrite);
        runner->outRead = INVALID_HANDLE_VALUE;
        runner->inWrite = INVALID_HANDLE_VALUE;
        return FALSE;
    }
    memcpy(mutableCommand, commandLine, len + 1);

    if (!CreateProcessA(NULL, mutableCommand, NULL, NULL, TRUE,
                        CREATE_NO_WINDOW, NULL, workingDirectory,
                        &si, &pi)) {
        free(mutableCommand);
        CloseHandle(runner->outRead);
        CloseHandle(outWrite);
        CloseHandle(inRead);
        CloseHandle(runner->inWrite);
        runner->outRead = INVALID_HANDLE_VALUE;
        runner->inWrite = INVALID_HANDLE_VALUE;
        return FALSE;
    }

    free(mutableCommand);
    CloseHandle(outWrite);
    CloseHandle(inRead);
    CloseHandle(pi.hThread);

    runner->process = pi.hProcess;
    runner->processId = pi.dwProcessId;
    runner->running = TRUE;
    return TRUE;
}

static void DrainPipe(JRunner *runner, HWND output, BOOL waitForData)
{
    char buffer[4096];
    DWORD available = 0;
    DWORD read = 0;

    if (runner->outRead == INVALID_HANDLE_VALUE) return;

    for (;;) {
        if (!PeekNamedPipe(runner->outRead, NULL, 0, NULL, &available, NULL)) {
            break;
        }
        if (available == 0) {
            if (waitForData) {
                if (!ReadFile(runner->outRead, buffer, sizeof(buffer),
                              &read, NULL) || read == 0) {
                    break;
                }
                AppendBytes(output, buffer, read);
                continue;
            }
            break;
        }

        if (available > sizeof(buffer)) available = sizeof(buffer);
        if (!ReadFile(runner->outRead, buffer, available, &read, NULL) ||
            read == 0) {
            break;
        }
        AppendBytes(output, buffer, read);
    }
}

void RunnerPump(JRunner *runner, HWND outputEdit)
{
    DWORD exitCode = 0;
    char message[128];

    if (runner == NULL || !runner->running) return;

    DrainPipe(runner, outputEdit, FALSE);

    if (WaitForSingleObject(runner->process, 0) == WAIT_OBJECT_0) {
        DrainPipe(runner, outputEdit, TRUE);
        GetExitCodeProcess(runner->process, &exitCode);

        wsprintfA(message,
                  I18n_T("run.exit_code",
                         "\r\n[Process exited with code %lu]\r\n"),
                  (unsigned long)exitCode);
        if (outputEdit != NULL) {
            SendMessageA(outputEdit, EM_SETREADONLY, FALSE, 0);
            {
                DWORD len = (DWORD)SendMessageA(outputEdit,
                                                WM_GETTEXTLENGTH, 0, 0);
                SendMessageA(outputEdit, EM_SETSEL, len, len);
                SendMessageA(outputEdit, EM_REPLACESEL, TRUE,
                             (LPARAM)message);
                SendMessageA(outputEdit, EM_SETREADONLY, TRUE, 0);
            }
        }

        CloseHandle(runner->process);
        CloseHandle(runner->outRead);
        CloseHandle(runner->inWrite);
        runner->process = NULL;
        runner->outRead = INVALID_HANDLE_VALUE;
        runner->inWrite = INVALID_HANDLE_VALUE;
        runner->running = FALSE;
    }
}

void RunnerWriteInput(JRunner *runner, const char *text)
{
    DWORD written;
    size_t len;

    if (runner == NULL || !runner->running ||
        runner->inWrite == INVALID_HANDLE_VALUE || text == NULL) {
        return;
    }

    len = strlen(text);
    if (len > 0) {
        WriteFile(runner->inWrite, text, (DWORD)len, &written, NULL);
    }
    WriteFile(runner->inWrite, "\r\n", 2, &written, NULL);
}

void RunnerStop(JRunner *runner)
{
    if (runner == NULL || !runner->running) return;
    TerminateProcess(runner->process, 1);
    RunnerPump(runner, NULL);
}

BOOL RunnerIsRunning(const JRunner *runner)
{
    return runner != NULL && runner->running;
}
