#include "sha256.h"

#include <string.h>

typedef struct {
    DWORD state[8];
    ULONGLONG bitCount;
    unsigned char buffer[64];
} JSha256Ctx;

static const DWORD K[64] = {
    0x428a2f98,0x71374491,0xb5c0fbcf,0xe9b5dba5,0x3956c25b,0x59f111f1,0x923f82a4,0xab1c5ed5,
    0xd807aa98,0x12835b01,0x243185be,0x550c7dc3,0x72be5d74,0x80deb1fe,0x9bdc06a7,0xc19bf174,
    0xe49b69c1,0xefbe4786,0x0fc19dc6,0x240ca1cc,0x2de92c6f,0x4a7484aa,0x5cb0a9dc,0x76f988da,
    0x983e5152,0xa831c66d,0xb00327c8,0xbf597fc7,0xc6e00bf3,0xd5a79147,0x06ca6351,0x14292967,
    0x27b70a85,0x2e1b2138,0x4d2c6dfc,0x53380d13,0x650a7354,0x766a0abb,0x81c2c92e,0x92722c85,
    0xa2bfe8a1,0xa81a664b,0xc24b8b70,0xc76c51a3,0xd192e819,0xd6990624,0xf40e3585,0x106aa070,
    0x19a4c116,0x1e376c08,0x2748774c,0x34b0bcb5,0x391c0cb3,0x4ed8aa4a,0x5b9cca4f,0x682e6ff3,
    0x748f82ee,0x78a5636f,0x84c87814,0x8cc70208,0x90befffa,0xa4506ceb,0xbef9a3f7,0xc67178f2
};

#define ROTR(x,n) (((x) >> (n)) | ((x) << (32 - (n))))

static void ShaTransform(JSha256Ctx *ctx, const unsigned char block[64])
{
    DWORD w[64];
    DWORD a,b,c,d,e,f,g,h;
    int i;

    for (i = 0; i < 16; ++i) {
        w[i] = ((DWORD)block[i * 4] << 24) |
               ((DWORD)block[i * 4 + 1] << 16) |
               ((DWORD)block[i * 4 + 2] << 8) |
               ((DWORD)block[i * 4 + 3]);
    }
    for (i = 16; i < 64; ++i) {
        DWORD s0 = ROTR(w[i-15],7) ^ ROTR(w[i-15],18) ^ (w[i-15] >> 3);
        DWORD s1 = ROTR(w[i-2],17) ^ ROTR(w[i-2],19) ^ (w[i-2] >> 10);
        w[i] = w[i-16] + s0 + w[i-7] + s1;
    }

    a=ctx->state[0]; b=ctx->state[1]; c=ctx->state[2]; d=ctx->state[3];
    e=ctx->state[4]; f=ctx->state[5]; g=ctx->state[6]; h=ctx->state[7];

    for (i = 0; i < 64; ++i) {
        DWORD S1 = ROTR(e,6) ^ ROTR(e,11) ^ ROTR(e,25);
        DWORD ch = (e & f) ^ ((~e) & g);
        DWORD t1 = h + S1 + ch + K[i] + w[i];
        DWORD S0 = ROTR(a,2) ^ ROTR(a,13) ^ ROTR(a,22);
        DWORD maj = (a & b) ^ (a & c) ^ (b & c);
        DWORD t2 = S0 + maj;
        h=g; g=f; f=e; e=d+t1; d=c; c=b; b=a; a=t1+t2;
    }

    ctx->state[0]+=a; ctx->state[1]+=b; ctx->state[2]+=c; ctx->state[3]+=d;
    ctx->state[4]+=e; ctx->state[5]+=f; ctx->state[6]+=g; ctx->state[7]+=h;
}

static void ShaInit(JSha256Ctx *ctx)
{
    ctx->state[0]=0x6a09e667; ctx->state[1]=0xbb67ae85;
    ctx->state[2]=0x3c6ef372; ctx->state[3]=0xa54ff53a;
    ctx->state[4]=0x510e527f; ctx->state[5]=0x9b05688c;
    ctx->state[6]=0x1f83d9ab; ctx->state[7]=0x5be0cd19;
    ctx->bitCount=0;
}

static void ShaUpdate(JSha256Ctx *ctx, const unsigned char *data, DWORD size)
{
    DWORD used = (DWORD)((ctx->bitCount >> 3) & 63);
    DWORD i = 0;

    ctx->bitCount += ((ULONGLONG)size) << 3;
    if (used) {
        DWORD need = 64 - used;
        if (size < need) {
            memcpy(ctx->buffer + used, data, size);
            return;
        }
        memcpy(ctx->buffer + used, data, need);
        ShaTransform(ctx, ctx->buffer);
        i = need;
    }
    while (size - i >= 64) {
        ShaTransform(ctx, data + i);
        i += 64;
    }
    if (i < size) memcpy(ctx->buffer, data + i, size - i);
}

static void ShaFinal(JSha256Ctx *ctx, unsigned char digest[32])
{
    unsigned char pad[64];
    DWORD used = (DWORD)((ctx->bitCount >> 3) & 63);
    DWORD padLen = (used < 56) ? (56 - used) : (120 - used);
    ULONGLONG bits = ctx->bitCount;
    int i;

    ZeroMemory(pad, sizeof(pad));
    pad[0] = 0x80;
    ShaUpdate(ctx, pad, padLen);

    for (i = 0; i < 8; ++i)
        pad[i] = (unsigned char)((bits >> (56 - i * 8)) & 0xff);
    ShaUpdate(ctx, pad, 8);

    for (i = 0; i < 8; ++i) {
        digest[i*4]   = (unsigned char)(ctx->state[i] >> 24);
        digest[i*4+1] = (unsigned char)(ctx->state[i] >> 16);
        digest[i*4+2] = (unsigned char)(ctx->state[i] >> 8);
        digest[i*4+3] = (unsigned char)(ctx->state[i]);
    }
}

void JSha256(const unsigned char *data, DWORD size, char hex[J_SHA256_HEX_SIZE])
{
    static const char digits[] = "0123456789abcdef";
    JSha256Ctx ctx;
    unsigned char digest[32];
    int i;

    if (!hex) return;
    hex[0] = '\0';
    ShaInit(&ctx);
    if (data && size) ShaUpdate(&ctx, data, size);
    ShaFinal(&ctx, digest);
    for (i = 0; i < 32; ++i) {
        hex[i*2] = digits[digest[i] >> 4];
        hex[i*2+1] = digits[digest[i] & 15];
    }
    hex[64] = '\0';
}
