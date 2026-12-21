#include "runner.h"
#include "term.h"
#include "i18n.h"

#include <stdlib.h>
#include <string.h>

#ifndef CREATE_NO_WINDOW
#define CREATE_NO_WINDOW 0x08000000
#endif
#ifndef CP_UTF8
#define CP_UTF8 65001U
#endif
#ifndef CP_OEMCP
#define CP_OEMCP 1U
#endif
#ifndef MB_ERR_INVALID_CHARS
#define MB_ERR_INVALID_CHARS 0x00000008U
#endif
#ifndef EXTENDED_STARTUPINFO_PRESENT
#define EXTENDED_STARTUPINFO_PRESENT 0x00080000U
#endif
/* ProcThreadAttributeValue(22, FALSE, TRUE, FALSE):
   number 22 (PSEUDOCONSOLE) | PROC_THREAD_ATTRIBUTE_INPUT (0x20000). */
#ifndef PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE
#define PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE 0x00020016u
#endif

WINBASEAPI int WINAPI MultiByteToWideChar(UINT CodePage, DWORD dwFlags,
    LPCCH lpMultiByteStr, int cbMultiByte, LPWSTR lpWideCharStr,
    int cchWideChar);
WINBASEAPI int WINAPI WideCharToMultiByte(UINT CodePage, DWORD dwFlags,
    LPCWCH lpWideCharStr, int cchWideChar, LPSTR lpMultiByteStr,
    int cbMultiByte, LPCCH lpDefaultChar, LPBOOL lpUsedDefaultChar);
WINBASEAPI UINT WINAPI GetOEMCP(void);
WINBASEAPI int WINAPI GetLocaleInfoA(LCID Locale, DWORD LCType,
                                     LPSTR lpLCData, int cchData);

#ifndef LOCALE_USER_DEFAULT
#define LOCALE_USER_DEFAULT 0x0400U
#endif
#ifndef LOCALE_IDEFAULTCODEPAGE
#define LOCALE_IDEFAULTCODEPAGE 0x0000000BU
#endif

/* ---- dynamic ConPTY API (Windows 10 1809+) ---- */
typedef struct {
    STARTUPINFOW StartupInfo;
    PVOID lpAttributeList;
} JD_STARTUPINFOEXW;

typedef BOOL (WINAPI *PtyInitAttrListFn)(PVOID, DWORD, DWORD, SIZE_T *);
typedef BOOL (WINAPI *PtyUpdateAttrFn)(PVOID, DWORD, DWORD_PTR, PVOID,
                                       SIZE_T, PVOID, SIZE_T *);
typedef VOID (WINAPI *PtyDeleteAttrListFn)(PVOID);
/* COORD is a 4-byte struct; pass it packed in a DWORD so the TCC x86
   calling convention matches the Windows API exactly. */
typedef HRESULT (WINAPI *CreatePseudoConsoleFn)(DWORD, HANDLE, HANDLE,
                                                 DWORD, PVOID *);
typedef HRESULT (WINAPI *ResizePseudoConsoleFn)(PVOID, DWORD);
typedef VOID (WINAPI *ClosePseudoConsoleFn)(PVOID);

typedef struct {
    BOOL tried;
    BOOL ok;
    PtyInitAttrListFn initAttr;
    PtyUpdateAttrFn updateAttr;
    PtyDeleteAttrListFn deleteAttr;
    CreatePseudoConsoleFn create;
    ResizePseudoConsoleFn resize;
    ClosePseudoConsoleFn close;
} PtyApi;

static PtyApi g_pty;

static FARPROC FindKernelProc(const char *name)
{
    HMODULE k = GetModuleHandleA("kernel32.dll");
    FARPROC p = k ? GetProcAddress(k, name) : NULL;
    if (!p) {
        HMODULE kb = GetModuleHandleA("kernelbase.dll");
        if (!kb) kb = LoadLibraryA("kernelbase.dll");
        if (kb) p = GetProcAddress(kb, name);
    }
    return p;
}

static BOOL LoadPtyApi(void)
{
    if (g_pty.tried) return g_pty.ok;
    g_pty.tried = TRUE;
    g_pty.initAttr = (PtyInitAttrListFn)
        FindKernelProc("InitializeProcThreadAttributeList");
    g_pty.updateAttr = (PtyUpdateAttrFn)
        FindKernelProc("UpdateProcThreadAttribute");
    g_pty.deleteAttr = (PtyDeleteAttrListFn)
        FindKernelProc("DeleteProcThreadAttributeList");
    g_pty.create = (CreatePseudoConsoleFn)
        FindKernelProc("CreatePseudoConsole");
    g_pty.resize = (ResizePseudoConsoleFn)
        FindKernelProc("ResizePseudoConsole");
    g_pty.close = (ClosePseudoConsoleFn)
        FindKernelProc("ClosePseudoConsole");
    g_pty.ok = (g_pty.initAttr && g_pty.updateAttr && g_pty.deleteAttr &&
                g_pty.create && g_pty.resize && g_pty.close) ? TRUE : FALSE;
    return g_pty.ok;
}

/* JDEdit's manifest declares the UTF-8 active code page, which also makes
   GetOEMCP() report 65001 even though cmd.exe still starts with the system
   OEM console code page (CP936 on Simplified Chinese Windows). Query the
   locale's real OEM code page so commands containing Chinese paths are
   encoded in the same code page cmd.exe actually reads. */
static UINT ConsoleOemCodePage(void)
{
    char buf[16];
    UINT cp = 0;
    int i;

    buf[0] = '\0';
    if (GetLocaleInfoA(LOCALE_USER_DEFAULT, LOCALE_IDEFAULTCODEPAGE,
                       buf, (int)sizeof(buf)) > 0) {
        for (i = 0; buf[i] >= '0' && buf[i] <= '9'; ++i) {
            cp = cp * 10u + (UINT)(buf[i] - '0');
        }
    }
    if (cp == 0) {
        cp = GetOEMCP();
        if (cp == 0) cp = 936;
    }
    return cp;
}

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

static void SendWideToOutput(HWND output, const WCHAR *wide, int length)
{
    if (output == NULL || wide == NULL) return;
    if (length < 0) length = (int)lstrlenW(wide);
    if (length <= 0) return;
    TermAppendWide(output, wide, length);
}

/* Decode a complete byte chunk from a child process into UTF-16 (pipe
   fallback only; ConPTY output is a UTF-8 VT stream handled by term.c). */
static WCHAR *DecodeOutputChunk(const char *data, int size, int *outLen)
{
    int n;
    WCHAR *wide;

    if (size <= 0) return NULL;

    n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, data, size, NULL, 0);
    if (n > 0) {
        wide = (WCHAR *)malloc(((size_t)n + 1) * sizeof(WCHAR));
        if (!wide) return NULL;
        MultiByteToWideChar(CP_UTF8, 0, data, size, wide, n);
        wide[n] = 0;
        *outLen = n;
        return wide;
    }

    {
        UINT cp = ConsoleOemCodePage();
        if (cp == CP_UTF8) cp = 936; /* legacy tools still emit GBK */
        n = MultiByteToWideChar(cp, 0, data, size, NULL, 0);
        if (n <= 0) n = MultiByteToWideChar(936, 0, data, size, NULL, 0);
        if (n <= 0) n = MultiByteToWideChar(CP_UTF8, 0, data, size, NULL, 0);
        if (n <= 0) return NULL;
        wide = (WCHAR *)malloc(((size_t)n + 1) * sizeof(WCHAR));
        if (!wide) return NULL;
        if (!MultiByteToWideChar(cp, 0, data, size, wide, n)) {
            if (!MultiByteToWideChar(936, 0, data, size, wide, n))
                MultiByteToWideChar(CP_UTF8, 0, data, size, wide, n);
        }
        wide[n] = 0;
        *outLen = n;
    }
    return wide;
}

static int IncompleteUtf8Tail(const unsigned char *p, int n)
{
    int i, need;
    unsigned char b;

    if (n <= 0) return 0;
    i = n - 1;
    while (i >= 0 && (p[i] & 0xC0) == 0x80 && n - i <= 4) --i;
    if (i < 0) return 0;
    b = p[i];
    if (b >= 0xC2 && b <= 0xDF) need = 2;
    else if (b >= 0xE0 && b <= 0xEF) need = 3;
    else if (b >= 0xF0 && b <= 0xF4) need = 4;
    else return 0;
    if (n - i < need) {
        int k;
        for (k = i + 1; k < n; ++k) {
            if ((p[k] & 0xC0) != 0x80) return 0;
        }
        return n - i;
    }
    return 0;
}

static void AppendBytes(JRunner *runner, HWND output, const char *data,
                        DWORD size)
{
    char combined[4200];
    int total = 0, tail, decodeLen;
    WCHAR *wide = NULL;
    int wlen = 0;

    if (output == NULL || data == NULL || size == 0) return;

    if (runner && runner->pendingLen > 0) {
        memcpy(combined, runner->pending, (size_t)runner->pendingLen);
        total = runner->pendingLen;
    }
    if ((DWORD)total + size > sizeof(combined) - 1)
        size = (DWORD)(sizeof(combined) - 1 - total);
    if (size > 0) {
        memcpy(combined + total, data, size);
        total += (int)size;
    }
    if (runner) runner->pendingLen = 0;
    if (total <= 0) return;

    tail = IncompleteUtf8Tail((const unsigned char *)combined, total);
    if (tail > 0 && tail < total) {
        decodeLen = total - tail;
    } else if (tail == total) {
        if (runner && tail <= (int)sizeof(runner->pending)) {
            memcpy(runner->pending, combined, (size_t)tail);
            runner->pendingLen = tail;
        }
        return;
    } else {
        decodeLen = total;
    }

    wide = DecodeOutputChunk(combined, decodeLen, &wlen);
    if (wide != NULL) {
        SendWideToOutput(output, wide, wlen);
        free(wide);
    }
    if (tail > 0 && tail < total && runner &&
        tail <= (int)sizeof(runner->pending)) {
        memcpy(runner->pending, combined + decodeLen, (size_t)tail);
        runner->pendingLen = tail;
    }
}

static void AppendMessageUtf8(HWND output, const char *utf8)
{
    if (output == NULL || utf8 == NULL || utf8[0] == '\0') return;
    TermAppendUtf8(output, utf8, -1);
}

static WCHAR *Utf8ToWideDup(const char *text)
{
    int n;
    WCHAR *w;
    if (!text) return NULL;
    n = MultiByteToWideChar(CP_UTF8, 0, text, -1, NULL, 0);
    if (n <= 0) return NULL;
    w = (WCHAR *)malloc((size_t)n * sizeof(WCHAR));
    if (!w) return NULL;
    MultiByteToWideChar(CP_UTF8, 0, text, -1, w, n);
    return w;
}

static BOOL WriteAll(HANDLE h, const void *data, DWORD len)
{
    const char *p = (const char *)data;
    DWORD total = 0;
    if (h == INVALID_HANDLE_VALUE || h == NULL) return FALSE;
    while (total < len) {
        DWORD written = 0;
        if (!WriteFile(h, p + total, len - total, &written, NULL) || written == 0)
            return FALSE;
        total += written;
    }
    return TRUE;
}

/* ---- ConPTY backend ---- */

static BOOL StartPty(JRunner *runner, const char *commandLine,
                     const char *workingDirectory, int cols, int rows)
{
    HANDLE inRead = INVALID_HANDLE_VALUE;
    HANDLE outWrite = INVALID_HANDLE_VALUE;
    PVOID hpc = NULL;
    HRESULT hr;
    SIZE_T attrSize = 0;
    PVOID attrList = NULL;
    JD_STARTUPINFOEXW siEx;
    PROCESS_INFORMATION pi;
    WCHAR *cmdW = NULL;
    WCHAR *cwdW = NULL;
    BOOL ok = FALSE;

    if (!LoadPtyApi()) return FALSE;

    if (cols < 1) cols = 80;
    if (rows < 1) rows = 24;

    if (!CreatePipe(&inRead, &runner->inWrite, NULL, 0))
        return FALSE;
    if (!CreatePipe(&runner->outRead, &outWrite, NULL, 0)) {
        CloseHandle(inRead);
        CloseHandle(runner->inWrite);
        runner->inWrite = INVALID_HANDLE_VALUE;
        return FALSE;
    }

    hr = g_pty.create((DWORD)((unsigned short)cols) |
                                  ((DWORD)(unsigned short)rows << 16),
                                  inRead, outWrite, 0, &hpc);
    CloseHandle(inRead);
    CloseHandle(outWrite);
    if (hr < 0 || !hpc) {
        CloseHandle(runner->outRead);
        CloseHandle(runner->inWrite);
        runner->outRead = INVALID_HANDLE_VALUE;
        runner->inWrite = INVALID_HANDLE_VALUE;
        return FALSE;
    }

    g_pty.initAttr(NULL, 1, 0, &attrSize);
    attrList = malloc(attrSize ? attrSize : sizeof(void *) * 8);
    if (!attrList) goto cleanup;
    if (!g_pty.initAttr(attrList, 1, 0, &attrSize)) goto cleanup;
    if (!g_pty.updateAttr(attrList, 0, PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE,
                          hpc, sizeof(hpc), NULL, NULL)) {
        g_pty.deleteAttr(attrList);
        goto cleanup;
    }

    cmdW = Utf8ToWideDup(commandLine);
    if (!cmdW) goto cleanup_attr;
    if (workingDirectory && workingDirectory[0]) {
        cwdW = Utf8ToWideDup(workingDirectory);
        if (!cwdW) goto cleanup_attr;
    }

    ZeroMemory(&siEx, sizeof(siEx));
    siEx.StartupInfo.cb = sizeof(JD_STARTUPINFOEXW);
    siEx.lpAttributeList = attrList;
    ZeroMemory(&pi, sizeof(pi));

    ok = CreateProcessW(NULL, cmdW, NULL, NULL, FALSE,
                        EXTENDED_STARTUPINFO_PRESENT, NULL, cwdW,
                        &siEx.StartupInfo, &pi);
    if (ok) {
        runner->process = pi.hProcess;
        runner->processId = pi.dwProcessId;
        runner->running = TRUE;
        runner->pty = TRUE;
        runner->pseudoConsole = hpc;
        runner->pendingLen = 0;
        CloseHandle(pi.hThread);
        hpc = NULL; /* owned by runner now */
        ok = TRUE;
    } else {
        ok = FALSE;
    }

cleanup_attr:
    if (attrList) g_pty.deleteAttr(attrList);
cleanup:
    if (attrList) free(attrList);
    if (cmdW) free(cmdW);
    if (cwdW) free(cwdW);
    if (hpc) g_pty.close(hpc);
    if (!ok) {
        if (runner->outRead != INVALID_HANDLE_VALUE) {
            CloseHandle(runner->outRead);
            runner->outRead = INVALID_HANDLE_VALUE;
        }
        if (runner->inWrite != INVALID_HANDLE_VALUE) {
            CloseHandle(runner->inWrite);
            runner->inWrite = INVALID_HANDLE_VALUE;
        }
    }
    return ok;
}

static BOOL StartPipeFallback(JRunner *runner, const char *commandLine,
                              const char *workingDirectory)
{
    SECURITY_ATTRIBUTES sa;
    HANDLE outWrite = INVALID_HANDLE_VALUE;
    HANDLE inRead = INVALID_HANDLE_VALUE;
    STARTUPINFOA si;
    PROCESS_INFORMATION pi;
    char *mutableCommand;
    size_t len;

    ZeroMemory(&sa, sizeof(sa));
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;

    if (!CreatePipe(&runner->outRead, &outWrite, &sa, 0)) return FALSE;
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
    runner->pty = FALSE;
    runner->pseudoConsole = NULL;
    runner->pendingLen = 0;
    return TRUE;
}

BOOL RunnerStart(JRunner *runner, const char *commandLine,
                 const char *workingDirectory, int cols, int rows)
{
    if (runner == NULL || commandLine == NULL || RunnerIsRunning(runner))
        return FALSE;
    if (StartPty(runner, commandLine, workingDirectory, cols, rows))
        return TRUE;
    return StartPipeFallback(runner, commandLine, workingDirectory);
}

static void DrainPty(JRunner *runner, HWND output, BOOL waitForData,
                     BOOL drainToClose)
{
    char buffer[8192];
    DWORD available = 0;
    DWORD read = 0;

    if (!runner || runner->outRead == INVALID_HANDLE_VALUE) return;
    for (;;) {
        if (!PeekNamedPipe(runner->outRead, NULL, 0, NULL, &available, NULL))
            break;
        if (available == 0) {
            if (drainToClose) {
                if (!ReadFile(runner->outRead, buffer, sizeof(buffer),
                              &read, NULL) || read == 0)
                    break;
                if (output) TermFeedBytes(output, buffer, (int)read);
                continue;
            }
            if (waitForData) {
                if (!ReadFile(runner->outRead, buffer, sizeof(buffer),
                              &read, NULL) || read == 0)
                    break;
                if (output) TermFeedBytes(output, buffer, (int)read);
                continue;
            }
            break;
        }
        if (available > sizeof(buffer)) available = sizeof(buffer);
        if (!ReadFile(runner->outRead, buffer, available, &read, NULL) ||
            read == 0)
            break;
        if (output) TermFeedBytes(output, buffer, (int)read);
    }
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
                AppendBytes(runner, output, buffer, read);
                continue;
            }
            break;
        }

        if (available > sizeof(buffer)) available = sizeof(buffer);
        if (!ReadFile(runner->outRead, buffer, available, &read, NULL) ||
            read == 0) {
            break;
        }
        AppendBytes(runner, output, buffer, read);
    }
}

static void ClosePtyHandles(JRunner *runner)
{
    if (runner->outRead != INVALID_HANDLE_VALUE) {
        CloseHandle(runner->outRead);
        runner->outRead = INVALID_HANDLE_VALUE;
    }
    if (runner->inWrite != INVALID_HANDLE_VALUE) {
        CloseHandle(runner->inWrite);
        runner->inWrite = INVALID_HANDLE_VALUE;
    }
    if (runner->pseudoConsole && g_pty.close) {
        g_pty.close(runner->pseudoConsole);
        runner->pseudoConsole = NULL;
    }
    if (runner->process) {
        CloseHandle(runner->process);
        runner->process = NULL;
    }
    runner->running = FALSE;
    runner->pty = FALSE;
}

void RunnerPump(JRunner *runner, HWND outputTerminal)
{
    DWORD exitCode = 0;
    char message[256];

    if (runner == NULL || !runner->running) return;

    if (runner->pty) {
        DrainPty(runner, outputTerminal, FALSE, FALSE);
        if (WaitForSingleObject(runner->process, 0) == WAIT_OBJECT_0) {
            int i;
            /* Give conhost a moment to flush its final VT bytes, then close
               the pseudoconsole without blocking on a still-open pipe. */
            for (i = 0; i < 4; ++i) {
                DrainPty(runner, outputTerminal, FALSE, FALSE);
                Sleep(10);
            }
            DrainPty(runner, outputTerminal, FALSE, FALSE);
            GetExitCodeProcess(runner->process, &exitCode);
            wsprintfA(message,
                      I18n_T("run.exit_code",
                             "\r\n[Process exited with code %lu]\r\n"),
                      (unsigned long)exitCode);
            AppendMessageUtf8(outputTerminal, message);
            ClosePtyHandles(runner);
        }
        return;
    }

    DrainPipe(runner, outputTerminal, FALSE);

    if (WaitForSingleObject(runner->process, 0) == WAIT_OBJECT_0) {
        DrainPipe(runner, outputTerminal, TRUE);
        if (runner->pendingLen > 0 && outputTerminal != NULL) {
            int wlen = 0;
            WCHAR *w = DecodeOutputChunk(runner->pending,
                                         runner->pendingLen, &wlen);
            if (w != NULL) {
                SendWideToOutput(outputTerminal, w, wlen);
                free(w);
            }
            runner->pendingLen = 0;
        }
        GetExitCodeProcess(runner->process, &exitCode);

        wsprintfA(message,
                  I18n_T("run.exit_code",
                         "\r\n[Process exited with code %lu]\r\n"),
                  (unsigned long)exitCode);
        AppendMessageUtf8(outputTerminal, message);

        CloseHandle(runner->process);
        CloseHandle(runner->outRead);
        CloseHandle(runner->inWrite);
        runner->process = NULL;
        runner->outRead = INVALID_HANDLE_VALUE;
        runner->inWrite = INVALID_HANDLE_VALUE;
        runner->running = FALSE;
    }
}

void RunnerWriteRaw(JRunner *runner, const void *data, int len)
{
    if (runner == NULL || !runner->running ||
        runner->inWrite == INVALID_HANDLE_VALUE || data == NULL || len <= 0)
        return;
    WriteAll(runner->inWrite, data, (DWORD)len);
}

void RunnerWriteInput(JRunner *runner, const char *text)
{
    DWORD written;
    size_t len;
    char *encoded = NULL;
    UINT cp;
    int wideLen;

    if (runner == NULL || !runner->running ||
        runner->inWrite == INVALID_HANDLE_VALUE || text == NULL) {
        return;
    }

    if (runner->pty) {
        len = strlen(text);
        if (len > 0) WriteAll(runner->inWrite, text, (DWORD)len);
        WriteAll(runner->inWrite, "\r", 1);
        return;
    }

    len = strlen(text);
    if (len == 0) {
        WriteFile(runner->inWrite, "\r\n", 2, &written, NULL);
        return;
    }

    cp = ConsoleOemCodePage();
    if (cp == CP_UTF8) {
        WriteFile(runner->inWrite, text, (DWORD)len, &written, NULL);
    } else {
        wideLen = MultiByteToWideChar(CP_UTF8, 0, text, (int)len, NULL, 0);
        if (wideLen > 0) {
            WCHAR *wide = (WCHAR *)malloc((size_t)wideLen * sizeof(WCHAR));
            if (wide) {
                MultiByteToWideChar(CP_UTF8, 0, text, (int)len, wide, wideLen);
                {
                    int n = WideCharToMultiByte(cp, 0, wide, wideLen,
                                                NULL, 0, NULL, NULL);
                    if (n > 0) {
                        encoded = (char *)malloc((size_t)n);
                        if (encoded) {
                            if (WideCharToMultiByte(cp, 0, wide, wideLen,
                                                    encoded, n, NULL, NULL) > 0)
                                WriteFile(runner->inWrite, encoded, (DWORD)n,
                                          &written, NULL);
                        }
                    }
                }
                free(wide);
            }
        }
        if (encoded) free(encoded);
    }
    WriteFile(runner->inWrite, "\r\n", 2, &written, NULL);
}

void RunnerResize(JRunner *runner, int cols, int rows)
{
    if (runner == NULL || !runner->pty || !runner->pseudoConsole ||
        !g_pty.resize)
        return;
    if (cols < 1) cols = 80;
    if (rows < 1) rows = 24;
    g_pty.resize(runner->pseudoConsole,
                 (DWORD)((unsigned short)cols) |
                 ((DWORD)(unsigned short)rows << 16));
}

typedef struct {
    DWORD pid;
    DWORD ppid;
} JdProcNode;

typedef struct {
    DWORD dwSize;
    DWORD cntUsage;
    DWORD th32ProcessID;
    DWORD th32DefaultHeapID;
    DWORD th32ModuleID;
    DWORD cntThreads;
    DWORD th32ParentProcessID;
    LONG pcPriClassBase;
    DWORD dwFlags;
    char szExeFile[MAX_PATH];
} JD_PROCESSENTRY32A;

#define JD_TH32CS_SNAPPROCESS 0x00000002u

static BOOL JdIsConsoleHostName(const char *name)
{
    return lstrcmpiA(name, "conhost.exe") == 0 ||
           lstrcmpiA(name, "OpenConsole.exe") == 0 ||
           lstrcmpiA(name, "WindowsTerminal.exe") == 0;
}

static BOOL JdKillShellChildren(DWORD shellPid)
{
    typedef HANDLE (WINAPI *SnapFn)(DWORD, DWORD);
    typedef BOOL (WINAPI *EnumFn)(HANDLE, LPVOID);
    SnapFn pSnap = (SnapFn)(void *)FindKernelProc("CreateToolhelp32Snapshot");
    EnumFn pFirst = (EnumFn)(void *)FindKernelProc("Process32First");
    EnumFn pNext = (EnumFn)(void *)FindKernelProc("Process32Next");
    JD_PROCESSENTRY32A *entries;
    JdProcNode *nodes;
    BOOL *marked;
    int count = 0, i, j, pass, killed = 0;
    HANDLE snap;

    if (!pSnap || !pFirst || !pNext || shellPid == 0)
        return FALSE;
    snap = pSnap(JD_TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE || snap == NULL) return FALSE;

    entries = (JD_PROCESSENTRY32A *)malloc(sizeof(JD_PROCESSENTRY32A) * 1024);
    nodes = (JdProcNode *)malloc(sizeof(JdProcNode) * 1024);
    marked = (BOOL *)malloc(sizeof(BOOL) * 1024);
    if (!entries || !nodes || !marked) {
        if (entries) free(entries);
        if (nodes) free(nodes);
        if (marked) free(marked);
        CloseHandle(snap);
        return FALSE;
    }

    entries[0].dwSize = sizeof(JD_PROCESSENTRY32A);
    if (pFirst(snap, entries)) {
        do {
            if (count >= 1024) break;
            if (entries[0].th32ProcessID == 0) continue;
            if (JdIsConsoleHostName(entries[0].szExeFile)) continue;
            nodes[count].pid = entries[0].th32ProcessID;
            nodes[count].ppid = entries[0].th32ParentProcessID;
            marked[count] = FALSE;
            count++;
            entries[0].dwSize = sizeof(JD_PROCESSENTRY32A);
        } while (pNext(snap, entries));
    }
    CloseHandle(snap);

    for (pass = 0; pass < count; ++pass) {
        BOOL changed = FALSE;
        for (i = 0; i < count; ++i) {
            if (marked[i]) continue;
            if (nodes[i].ppid == shellPid) {
                marked[i] = TRUE;
                changed = TRUE;
                continue;
            }
            for (j = 0; j < count; ++j) {
                if (marked[j] && nodes[i].ppid == nodes[j].pid) {
                    marked[i] = TRUE;
                    changed = TRUE;
                    break;
                }
            }
        }
        if (!changed) break;
    }

    /* Kill deepest descendants first so cmd.exe itself stays alive and can
       print its next prompt as soon as the foreground job exits. */
    for (pass = 0; pass < 2; ++pass) {
        for (i = count - 1; i >= 0; --i) {
            HANDLE proc;
            if (!marked[i]) continue;
            proc = OpenProcess(PROCESS_TERMINATE, FALSE, nodes[i].pid);
            if (proc) {
                if (TerminateProcess(proc, 1)) killed++;
                CloseHandle(proc);
            }
        }
        if (killed > 0) break;
    }

    free(entries);
    free(nodes);
    free(marked);
    return killed > 0;
}

void RunnerInterrupt(JRunner *runner)
{
    if (runner == NULL || !runner->running) return;
    /* In both ConPTY and pipe-fallback mode JDEdit's persistent shell is
       cmd.exe /K.  Terminate the foreground command's process tree while
       keeping cmd.exe alive so it prints its prompt again immediately. */
    JdKillShellChildren(runner->processId);
    return;
}

void RunnerStop(JRunner *runner)
{
    if (runner == NULL || !runner->running) return;
    if (runner->pty) {
        TerminateProcess(runner->process, 1);
        WaitForSingleObject(runner->process, 300);
        /* Close our read end first so conhost cannot block on a full pipe
           while ClosePseudoConsole tears the session down. */
        if (runner->outRead != INVALID_HANDLE_VALUE) {
            CloseHandle(runner->outRead);
            runner->outRead = INVALID_HANDLE_VALUE;
        }
        if (runner->inWrite != INVALID_HANDLE_VALUE) {
            CloseHandle(runner->inWrite);
            runner->inWrite = INVALID_HANDLE_VALUE;
        }
        if (runner->pseudoConsole && g_pty.close) {
            g_pty.close(runner->pseudoConsole);
            runner->pseudoConsole = NULL;
        }
        if (runner->process) {
            CloseHandle(runner->process);
            runner->process = NULL;
        }
        runner->running = FALSE;
        runner->pty = FALSE;
        return;
    }
    TerminateProcess(runner->process, 1);
    RunnerPump(runner, NULL);
}

BOOL RunnerIsRunning(const JRunner *runner)
{
    return runner != NULL && runner->running;
}

BOOL RunnerIsPty(const JRunner *runner)
{
    return runner != NULL && runner->pty;
}

/* The persistent cmd.exe shell stays alive at all times, so RunnerIsRunning
   cannot tell whether an actual foreground program is executing. Inspect the
   process tree for a non-console child of our shell process. */
BOOL RunnerHasActiveChild(const JRunner *runner)
{
    typedef HANDLE (WINAPI *SnapFn)(DWORD, DWORD);
    typedef BOOL (WINAPI *EnumFn)(HANDLE, LPVOID);
    SnapFn pSnap = (SnapFn)(void *)FindKernelProc("CreateToolhelp32Snapshot");
    EnumFn pFirst = (EnumFn)(void *)FindKernelProc("Process32First");
    EnumFn pNext = (EnumFn)(void *)FindKernelProc("Process32Next");
    JD_PROCESSENTRY32A *entries;
    HANDLE snap;
    BOOL found = FALSE;
    int count = 0;

    if (!runner || !runner->running || !runner->processId) return FALSE;
    if (!pSnap || !pFirst || !pNext) return FALSE;
    snap = pSnap(JD_TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE || snap == NULL) return FALSE;

    entries = (JD_PROCESSENTRY32A *)malloc(sizeof(JD_PROCESSENTRY32A) * 1024);
    if (!entries) {
        CloseHandle(snap);
        return FALSE;
    }
    entries[0].dwSize = sizeof(JD_PROCESSENTRY32A);
    if (pFirst(snap, entries)) {
        do {
            if (count >= 1024) break;
            ++count;
            if (entries[0].th32ProcessID != 0 &&
                entries[0].th32ParentProcessID == runner->processId &&
                !JdIsConsoleHostName(entries[0].szExeFile)) {
                found = TRUE;
                break;
            }
            entries[0].dwSize = sizeof(JD_PROCESSENTRY32A);
        } while (pNext(snap, entries));
    }
    free(entries);
    CloseHandle(snap);
    return found;
}