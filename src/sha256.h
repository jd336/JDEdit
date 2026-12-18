#ifndef JDEDIT_SHA256_H
#define JDEDIT_SHA256_H

#include <windows.h>

#ifdef __cplusplus
extern "C" {
#endif

#define J_SHA256_HEX_SIZE 65

void JSha256(const unsigned char *data, DWORD size, char hex[J_SHA256_HEX_SIZE]);

#ifdef __cplusplus
}
#endif

#endif
