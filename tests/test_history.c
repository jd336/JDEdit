#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../src/history.h"
#include "../src/sha256.h"

static int failures = 0;

static void Check(int condition, const char *name)
{
    if (condition) printf("[PASS] %s\n", name);
    else { printf("[FAIL] %s\n", name); ++failures; }
}

int main(void)
{
    char expected[65];
    char h1[65], h2[65], child[65], got[65];
    char dir[MAX_PATH];
    JVersionInfo info;
    unsigned char *blob = NULL;
    DWORD blobSize = 0;
    const char *text1 = "first version\r\n";
    const char *text2 = "second version\r\n";

    GetTempPathA(sizeof(dir), dir);
    lstrcatA(dir, "jdeedit-history-test");
    HistInit(dir);

    JSha256((const unsigned char *)"abc", 3, expected);
    Check(strcmp(expected,
        "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad") == 0,
        "SHA-256 known vector");

    HistHashData((const unsigned char *)text1, (DWORD)strlen(text1), h1);
    HistHashData((const unsigned char *)text2, (DWORD)strlen(text2), h2);

    ZeroMemory(&info, sizeof(info));
    info.encoding = 0;
    info.eol = 0;
    lstrcpyA(info.path, "C:\\tmp\\a.txt");
    Check(HistCommit((const unsigned char *)text1,
                     (DWORD)strlen(text1), &info),
          "commit first snapshot");

    ZeroMemory(&info, sizeof(info));
    lstrcpyA(info.parent, h1);
    info.encoding = 0;
    info.eol = 1;
    lstrcpyA(info.path, "C:\\tmp\\a.txt");
    Check(HistCommit((const unsigned char *)text2,
                     (DWORD)strlen(text2), &info),
          "commit child snapshot");

    Check(HistLastChild(h1, child) && strcmp(child, h2) == 0,
          "parent stores latest child hash");

    Check(HistLoadBlob(h2, &blob, &blobSize) &&
          blobSize == strlen(text2) &&
          memcmp(blob, text2, blobSize) == 0,
          "blob restores exact bytes");
    free(blob);

    ZeroMemory(&info, sizeof(info));
    Check(HistLoadInfo(h2, &info) &&
          strcmp(info.parent, h1) == 0 &&
          info.eol == 1 &&
          strstr(info.path, "a.txt") != NULL,
          "metadata stores parent, EOL and path");

    Check(HistSetPathHead("D:\\moved\\b.txt", h2),
          "path head index writes");
    Check(HistGetPathHead("D:\\moved\\b.txt", got) &&
          strcmp(got, h2) == 0,
          "path head index reads");

    printf(failures ? "\n%d test(s) failed.\n" : "\nAll history tests passed.\n",
           failures);
    return failures ? 1 : 0;
}
