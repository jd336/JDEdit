#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../src/jutil.h"

static int failures = 0;

static void Check(int condition, const char *name)
{
    if (condition) {
        printf("[PASS] %s\n", name);
    } else {
        printf("[FAIL] %s\n", name);
        ++failures;
    }
}

int main(void)
{
    /* "JDEdit" plus UTF-8 bytes for Chinese JingDang. */
    const unsigned char utf8[] = {
        'J', 'D', 'E', 'd', 'i', 't', '-',
        0xE4, 0xBA, 0xAC, 0xE5, 0xBD, 0x93, 0
    };
    char *ansi;
    unsigned char *encoded;
    DWORD encodedSize = 0;
    char *crlf;
    char *lf;
    char *cr;
    const char *mixed = "a\nb\rc\r\n";

    ansi = JDecodeToAnsi(utf8, sizeof(utf8) - 1, JENC_UTF8);
    Check(ansi != NULL && strlen(ansi) > 0, "UTF-8 decode to system ANSI");

    encoded = JEncodeFromAnsi(ansi, JENC_UTF8, JEOL_LF, &encodedSize);
    Check(encoded != NULL && encodedSize == sizeof(utf8) - 1 &&
          memcmp(encoded, utf8, encodedSize) == 0,
          "UTF-8 round trip preserves bytes and LF");
    free(encoded);
    free(ansi);

    encoded = JEncodeFromAnsi("", JENC_UTF8, JEOL_CRLF, &encodedSize);
    Check(encoded != NULL && encodedSize == 0,
          "empty UTF-8 buffer encodes as zero bytes");
    free(encoded);

    encoded = JEncodeFromAnsi("", JENC_UTF8_BOM, JEOL_CRLF, &encodedSize);
    Check(encoded != NULL && encodedSize == 3 &&
          encoded[0] == 0xEF && encoded[1] == 0xBB && encoded[2] == 0xBF,
          "empty UTF-8 BOM buffer retains BOM");
    free(encoded);

    Check(JDetectEncoding(utf8, sizeof(utf8) - 1) == JENC_UTF8,
          "UTF-8 without BOM detection");

    {
        unsigned char bom[] = {0xEF, 0xBB, 0xBF, 'A', 0};
        Check(JDetectEncoding(bom, sizeof(bom) - 1) == JENC_UTF8_BOM,
              "UTF-8 BOM detection");
    }

    {
        unsigned char utf16[] = {0xFF, 0xFE, 'A', 0, 'B', 0};
        Check(JDetectEncoding(utf16, sizeof(utf16)) == JENC_UTF16LE,
              "UTF-16LE BOM detection");
    }

    {
        /* GBK bytes for Chinese text ("ZhongWen") are not valid UTF-8. */
        unsigned char gbk[] = {'J', 'D', 0xD6, 0xD0, 0xCE, 0xC4, '\r', '\n', 0};
        char *decodedAnsi;
        unsigned char *encodedAnsi;
        DWORD ansiSize = 0;
        Check(JDetectEncoding(gbk, sizeof(gbk) - 1) == JENC_ANSI,
              "GBK/ANSI without BOM detection");
        const unsigned char utf8cn[] = {
            'J', 'D', 0xE4, 0xB8, 0xAD, 0xE6, 0x96, 0x87, '\r', '\n', 0
        };
        decodedAnsi = JDecodeToAnsi(gbk, sizeof(gbk) - 1, JENC_ANSI);
        Check(decodedAnsi != NULL &&
              memcmp(decodedAnsi, utf8cn, sizeof(utf8cn) - 1) == 0,
              "ANSI decode converts GBK bytes to internal UTF-8");
        encodedAnsi = JEncodeFromAnsi(decodedAnsi, JENC_ANSI, JEOL_CRLF, &ansiSize);
        Check(encodedAnsi != NULL && ansiSize == sizeof(gbk) - 1 &&
              memcmp(encodedAnsi, gbk, ansiSize) == 0,
              "ANSI encode converts internal UTF-8 back to GBK bytes");
        free(decodedAnsi);
        free(encodedAnsi);
    }

    {
        unsigned char invalid[] = {0xC0, 0xAF, 0};
        Check(JDetectEncoding(invalid, sizeof(invalid) - 1) == JENC_ANSI,
              "invalid UTF-8 sequence treated as ANSI");
    }

    crlf = JNormalizeEolToCrlf(mixed);
    Check(crlf != NULL && strcmp(crlf, "a\r\nb\r\nc\r\n") == 0,
          "mixed line endings normalize to CRLF");

    lf = JConvertCrlfToEol(crlf, JEOL_LF);
    Check(lf != NULL && strcmp(lf, "a\nb\nc\n") == 0,
          "CRLF converts to LF");

    cr = JConvertCrlfToEol(crlf, JEOL_CR);
    Check(cr != NULL && strcmp(cr, "a\rb\rc\r") == 0,
          "CRLF converts to CR");

    free(crlf);
    free(lf);
    free(cr);

    Check(strcmp(JPathExt("C:\\tmp\\a.CPP"), ".CPP") == 0,
          "extension extraction preserves case");
    Check(strcmp(JFileTypeName("a.py"), "Python") == 0,
          "Python file type name");

    printf(failures ? "\n%d test(s) failed.\n" : "\nAll tests passed.\n",
           failures);
    return failures ? 1 : 0;
}
