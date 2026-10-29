//
//  RTL8192EE_wpa.cpp
//  v0.11.0: WPA2-PSK / AES-CCMP supplicant for the 92EE.
//
//  macOS treats this driver as an Ethernet controller, so the OS Wi-Fi
//  supplicant never sees the 802.11 association or the EAPOL 4-way
//  handshake.  Everything below runs in the kext:
//
//    * PBKDF2-HMAC-SHA1(SSID, passphrase) -> PMK
//    * PRF-512(PMK, ANonce, SNonce, ...)  -> PTK
//    * EAPOL-Key 2/4 and 4/4 with HMAC-SHA1 MIC
//    * RFC 3394 AES key unwrap for the GTK in message 3
//    * RTL92EE CAM entries + SECCFG; TX/RX CCMP is done by the MAC
//
//  Only WPA2-PSK with CCMP is accepted.  TKIP, WPA1 and 802.1X/EAP are
//  deliberately rejected rather than silently installing a key the MAC
//  cannot use.
//

#include "RTL8192EE.h"

#include <IOKit/IOLib.h>
#include <libkern/crypto/rand.h>
#include <libkern/crypto/sha1.h>

#define EAPOL_TYPE_KEY          3
#define EAPOL_DESC_RSN          2
#define EAPOL_KEY_PAIRWISE      0x0008
#define EAPOL_KEY_INSTALL       0x0040
#define EAPOL_KEY_ACK           0x0080
#define EAPOL_KEY_MIC           0x0100
#define EAPOL_KEY_SECURE        0x0200
#define EAPOL_KEY_ERROR         0x0400
#define EAPOL_KEY_REQUEST       0x0800
#define EAPOL_KEY_ENCRYPTED     0x1000

#define WPA_KEY_INFO_MSG2       0x010a
#define WPA_KEY_INFO_MSG4       0x030a
#define WPA_GROUP_MSG2          0x0302

static UInt16 wpaGetBe16(const UInt8 *p) {
    return (UInt16)(((UInt16)p[0] << 8) | p[1]);
}

// RSN element counts and capabilities are little-endian (unlike EAPOL).
static UInt16 wpaGetLe16(const UInt8 *p) {
    return (UInt16)(((UInt16)p[1] << 8) | p[0]);
}

static UInt64 wpaGetBe64(const UInt8 *p) {
    UInt64 v = 0;
    for (int i = 0; i < 8; i++)
        v = (v << 8) | p[i];
    return v;
}

static void wpaPutBe64(UInt8 *p, UInt64 v) {
    for (int i = 7; i >= 0; i--) {
        p[i] = (UInt8)(v & 0xFF);
        v >>= 8;
    }
}

static void wpaHmacSha1(const UInt8 *key, UInt32 keyLen,
                        const UInt8 *data, UInt32 dataLen, UInt8 out[20]) {
    UInt8 k[64], ipad[64], opad[64], inner[20];
    SHA1_CTX c;

    bzero(k, sizeof(k));
    if (keyLen > 64) {
        SHA1Init(&c);
        SHA1Update(&c, key, keyLen);
        SHA1Final(k, &c);
    } else if (keyLen && key) {
        memcpy(k, key, keyLen);
    }
    for (UInt32 i = 0; i < 64; i++) {
        ipad[i] = (UInt8)(k[i] ^ 0x36);
        opad[i] = (UInt8)(k[i] ^ 0x5c);
    }

    SHA1Init(&c);
    SHA1Update(&c, ipad, sizeof(ipad));
    if (dataLen && data)
        SHA1Update(&c, data, dataLen);
    SHA1Final(inner, &c);

    SHA1Init(&c);
    SHA1Update(&c, opad, sizeof(opad));
    SHA1Update(&c, inner, sizeof(inner));
    SHA1Final(out, &c);

    bzero(k, sizeof(k));
    bzero(ipad, sizeof(ipad));
    bzero(opad, sizeof(opad));
    bzero(inner, sizeof(inner));
}

static void wpaPbkdf2Sha1(const UInt8 *pass, UInt32 passLen,
                          const UInt8 *salt, UInt32 saltLen,
                          UInt32 iterations, UInt8 *out, UInt32 outLen) {
    UInt8 saltBlock[128];
    UInt8 u[20], t[20];
    UInt32 blocks = (outLen + 19) / 20;

    if (!out || saltLen > sizeof(saltBlock) - 4)
        return;
    for (UInt32 b = 1; b <= blocks; b++) {
        memcpy(saltBlock, salt, saltLen);
        saltBlock[saltLen + 0] = (UInt8)(b >> 24);
        saltBlock[saltLen + 1] = (UInt8)(b >> 16);
        saltBlock[saltLen + 2] = (UInt8)(b >> 8);
        saltBlock[saltLen + 3] = (UInt8)b;

        wpaHmacSha1(pass, passLen, saltBlock, saltLen + 4, u);
        memcpy(t, u, sizeof(t));
        for (UInt32 i = 1; i < iterations; i++) {
            wpaHmacSha1(pass, passLen, u, sizeof(u), u);
            for (UInt32 j = 0; j < sizeof(t); j++)
                t[j] ^= u[j];
        }
        UInt32 remain = outLen - (b - 1) * 20;
        UInt32 n = remain > 20 ? 20 : remain;
        memcpy(out + (b - 1) * 20, t, n);
    }
    bzero(saltBlock, sizeof(saltBlock));
    bzero(u, sizeof(u));
    bzero(t, sizeof(t));
}

// AES-128 decryption for RFC 3394 key unwrap.  The kernel exports AES
// primitives, but they are not in a KPI library kext, so a kext cannot link
// them.  This is a compact, table-driven decrypt-only implementation.
static const UInt8 wpaAesSbox[256] = {
    0x63,0x7c,0x77,0x7b,0xf2,0x6b,0x6f,0xc5,0x30,0x01,0x67,0x2b,0xfe,0xd7,0xab,0x76,
    0xca,0x82,0xc9,0x7d,0xfa,0x59,0x47,0xf0,0xad,0xd4,0xa2,0xaf,0x9c,0xa4,0x72,0xc0,
    0xb7,0xfd,0x93,0x26,0x36,0x3f,0xf7,0xcc,0x34,0xa5,0xe5,0xf1,0x71,0xd8,0x31,0x15,
    0x04,0xc7,0x23,0xc3,0x18,0x96,0x05,0x9a,0x07,0x12,0x80,0xe2,0xeb,0x27,0xb2,0x75,
    0x09,0x83,0x2c,0x1a,0x1b,0x6e,0x5a,0xa0,0x52,0x3b,0xd6,0xb3,0x29,0xe3,0x2f,0x84,
    0x53,0xd1,0x00,0xed,0x20,0xfc,0xb1,0x5b,0x6a,0xcb,0xbe,0x39,0x4a,0x4c,0x58,0xcf,
    0xd0,0xef,0xaa,0xfb,0x43,0x4d,0x33,0x85,0x45,0xf9,0x02,0x7f,0x50,0x3c,0x9f,0xa8,
    0x51,0xa3,0x40,0x8f,0x92,0x9d,0x38,0xf5,0xbc,0xb6,0xda,0x21,0x10,0xff,0xf3,0xd2,
    0xcd,0x0c,0x13,0xec,0x5f,0x97,0x44,0x17,0xc4,0xa7,0x7e,0x3d,0x64,0x5d,0x19,0x73,
    0x60,0x81,0x4f,0xdc,0x22,0x2a,0x90,0x88,0x46,0xee,0xb8,0x14,0xde,0x5e,0x0b,0xdb,
    0xe0,0x32,0x3a,0x0a,0x49,0x06,0x24,0x5c,0xc2,0xd3,0xac,0x62,0x91,0x95,0xe4,0x79,
    0xe7,0xc8,0x37,0x6d,0x8d,0xd5,0x4e,0xa9,0x6c,0x56,0xf4,0xea,0x65,0x7a,0xae,0x08,
    0xba,0x78,0x25,0x2e,0x1c,0xa6,0xb4,0xc6,0xe8,0xdd,0x74,0x1f,0x4b,0xbd,0x8b,0x8a,
    0x70,0x3e,0xb5,0x66,0x48,0x03,0xf6,0x0e,0x61,0x35,0x57,0xb9,0x86,0xc1,0x1d,0x9e,
    0xe1,0xf8,0x98,0x11,0x69,0xd9,0x8e,0x94,0x9b,0x1e,0x87,0xe9,0xce,0x55,0x28,0xdf,
    0x8c,0xa1,0x89,0x0d,0xbf,0xe6,0x42,0x68,0x41,0x99,0x2d,0x0f,0xb0,0x54,0xbb,0x16
};

static const UInt8 wpaAesInvSbox[256] = {
    0x52,0x09,0x6a,0xd5,0x30,0x36,0xa5,0x38,0xbf,0x40,0xa3,0x9e,0x81,0xf3,0xd7,0xfb,
    0x7c,0xe3,0x39,0x82,0x9b,0x2f,0xff,0x87,0x34,0x8e,0x43,0x44,0xc4,0xde,0xe9,0xcb,
    0x54,0x7b,0x94,0x32,0xa6,0xc2,0x23,0x3d,0xee,0x4c,0x95,0x0b,0x42,0xfa,0xc3,0x4e,
    0x08,0x2e,0xa1,0x66,0x28,0xd9,0x24,0xb2,0x76,0x5b,0xa2,0x49,0x6d,0x8b,0xd1,0x25,
    0x72,0xf8,0xf6,0x64,0x86,0x68,0x98,0x16,0xd4,0xa4,0x5c,0xcc,0x5d,0x65,0xb6,0x92,
    0x6c,0x70,0x48,0x50,0xfd,0xed,0xb9,0xda,0x5e,0x15,0x46,0x57,0xa7,0x8d,0x9d,0x84,
    0x90,0xd8,0xab,0x00,0x8c,0xbc,0xd3,0x0a,0xf7,0xe4,0x58,0x05,0xb8,0xb3,0x45,0x06,
    0xd0,0x2c,0x1e,0x8f,0xca,0x3f,0x0f,0x02,0xc1,0xaf,0xbd,0x03,0x01,0x13,0x8a,0x6b,
    0x3a,0x91,0x11,0x41,0x4f,0x67,0xdc,0xea,0x97,0xf2,0xcf,0xce,0xf0,0xb4,0xe6,0x73,
    0x96,0xac,0x74,0x22,0xe7,0xad,0x35,0x85,0xe2,0xf9,0x37,0xe8,0x1c,0x75,0xdf,0x6e,
    0x47,0xf1,0x1a,0x71,0x1d,0x29,0xc5,0x89,0x6f,0xb7,0x62,0x0e,0xaa,0x18,0xbe,0x1b,
    0xfc,0x56,0x3e,0x4b,0xc6,0xd2,0x79,0x20,0x9a,0xdb,0xc0,0xfe,0x78,0xcd,0x5a,0xf4,
    0x1f,0xdd,0xa8,0x33,0x88,0x07,0xc7,0x31,0xb1,0x12,0x10,0x59,0x27,0x80,0xec,0x5f,
    0x60,0x51,0x7f,0xa9,0x19,0xb5,0x4a,0x0d,0x2d,0xe5,0x7a,0x9f,0x93,0xc9,0x9c,0xef,
    0xa0,0xe0,0x3b,0x4d,0xae,0x2a,0xf5,0xb0,0xc8,0xeb,0xbb,0x3c,0x83,0x53,0x99,0x61,
    0x17,0x2b,0x04,0x7e,0xba,0x77,0xd6,0x26,0xe1,0x69,0x14,0x63,0x55,0x21,0x0c,0x7d
};

static UInt8 wpaAesXtime(UInt8 x) {
    return (UInt8)((x << 1) ^ ((x & 0x80) ? 0x1b : 0x00));
}

static UInt8 wpaAesMul(UInt8 x, UInt8 y) {
    UInt8 r = 0;
    while (y) {
        if (y & 1)
            r ^= x;
        x = wpaAesXtime(x);
        y >>= 1;
    }
    return r;
}

static void wpaAesExpandKey(const UInt8 key[16], UInt8 rk[176]) {
    memcpy(rk, key, 16);
    UInt8 rcon = 1;
    for (UInt32 i = 16; i < 176; i += 4) {
        UInt8 t[4] = { rk[i - 4], rk[i - 3], rk[i - 2], rk[i - 1] };
        if ((i & 15) == 0) {
            UInt8 tmp = t[0];
            t[0] = (UInt8)(wpaAesSbox[t[1]] ^ rcon);
            t[1] = wpaAesSbox[t[2]];
            t[2] = wpaAesSbox[t[3]];
            t[3] = wpaAesSbox[tmp];
            rcon = wpaAesXtime(rcon);
        }
        rk[i + 0] = (UInt8)(rk[i - 16 + 0] ^ t[0]);
        rk[i + 1] = (UInt8)(rk[i - 16 + 1] ^ t[1]);
        rk[i + 2] = (UInt8)(rk[i - 16 + 2] ^ t[2]);
        rk[i + 3] = (UInt8)(rk[i - 16 + 3] ^ t[3]);
    }
}

static void wpaAesAddRoundKey(UInt8 s[16], const UInt8 *rk) {
    for (int i = 0; i < 16; i++)
        s[i] ^= rk[i];
}

static void wpaAesInvShiftRows(UInt8 s[16]) {
    UInt8 t;
    t = s[13]; s[13] = s[9]; s[9] = s[5]; s[5] = s[1]; s[1] = t;
    t = s[2]; s[2] = s[10]; s[10] = t;
    t = s[6]; s[6] = s[14]; s[14] = t;
    t = s[3]; s[3] = s[7]; s[7] = s[11]; s[11] = s[15]; s[15] = t;
}

static void wpaAesInvSubBytes(UInt8 s[16]) {
    for (int i = 0; i < 16; i++)
        s[i] = wpaAesInvSbox[s[i]];
}

static void wpaAesInvMixColumns(UInt8 s[16]) {
    for (int c = 0; c < 4; c++) {
        UInt8 *p = s + c * 4;
        UInt8 a0 = p[0], a1 = p[1], a2 = p[2], a3 = p[3];
        p[0] = (UInt8)(wpaAesMul(a0, 14) ^ wpaAesMul(a1, 11) ^
                       wpaAesMul(a2, 13) ^ wpaAesMul(a3, 9));
        p[1] = (UInt8)(wpaAesMul(a0, 9) ^ wpaAesMul(a1, 14) ^
                       wpaAesMul(a2, 11) ^ wpaAesMul(a3, 13));
        p[2] = (UInt8)(wpaAesMul(a0, 13) ^ wpaAesMul(a1, 9) ^
                       wpaAesMul(a2, 14) ^ wpaAesMul(a3, 11));
        p[3] = (UInt8)(wpaAesMul(a0, 11) ^ wpaAesMul(a1, 13) ^
                       wpaAesMul(a2, 9) ^ wpaAesMul(a3, 14));
    }
}

static void wpaAesDecryptBlock(const UInt8 rk[176], const UInt8 in[16],
                               UInt8 out[16]) {
    UInt8 s[16];
    memcpy(s, in, 16);
    wpaAesAddRoundKey(s, rk + 160);
    for (int round = 9; round >= 1; round--) {
        wpaAesInvShiftRows(s);
        wpaAesInvSubBytes(s);
        wpaAesAddRoundKey(s, rk + round * 16);
        wpaAesInvMixColumns(s);
    }
    wpaAesInvShiftRows(s);
    wpaAesInvSubBytes(s);
    wpaAesAddRoundKey(s, rk);
    memcpy(out, s, 16);
    bzero(s, sizeof(s));
}

static bool wpaAesUnwrap(const UInt8 *kek, const UInt8 *in, UInt32 inLen,
                         UInt8 *out, UInt32 *outLen) {
    // RFC 3394 key unwrap; WPA2 GTK Key Data is AES-128 wrapped with the KEK.
    if (!kek || !in || !out || !outLen || inLen < 24 || (inLen & 7))
        return false;
    UInt32 n = inLen / 8 - 1;
    if (n == 0 || n > 32)
        return false;

    UInt8 a[8];
    UInt8 r[32][8];
    memcpy(a, in, 8);
    for (UInt32 i = 0; i < n; i++)
        memcpy(r[i], in + 8 + i * 8, 8);

    UInt8 rk[176];
    wpaAesExpandKey(kek, rk);

    UInt8 block[16], plain[16];
    for (int j = 5; j >= 0; j--) {
        for (UInt32 i = n; i >= 1; i--) {
            UInt64 t = (UInt64)n * (UInt64)j + i;
            memcpy(block, a, 8);
            for (int k = 0; k < 8; k++)
                block[k] ^= (UInt8)(t >> (8 * (7 - k)));
            memcpy(block + 8, r[i - 1], 8);
            wpaAesDecryptBlock(rk, block, plain);
            memcpy(a, plain, 8);
            memcpy(r[i - 1], plain + 8, 8);
        }
    }
    bzero(rk, sizeof(rk));
    bzero(block, sizeof(block));
    bzero(plain, sizeof(plain));

    static const UInt8 defaultIv[8] =
        { 0xa6, 0xa6, 0xa6, 0xa6, 0xa6, 0xa6, 0xa6, 0xa6 };
    if (memcmp(a, defaultIv, 8) != 0)
        return false;

    for (UInt32 i = 0; i < n; i++)
        memcpy(out + i * 8, r[i], 8);
    *outLen = n * 8;
    return true;
}

static bool wpaSuiteIs(const UInt8 *p, UInt8 oui0, UInt8 oui1, UInt8 oui2,
                       UInt8 type) {
    return p[0] == oui0 && p[1] == oui1 && p[2] == oui2 && p[3] == type;
}

// Parse an RSN element (the whole element, including id/len).  We accept a
// CCMP pairwise suite and PSK AKM.  groupCcmp reports whether the group cipher
// is CCMP; the caller decides whether to tolerate anything else.
bool RTL8192EE::rsnIeSupportsCcmpPsk(const UInt8 *ie, UInt32 len,
                                     bool *groupCcmp) {
    if (groupCcmp)
        *groupCcmp = false;
    if (!ie || len < 2 || ie[0] != 48)
        return false;
    UInt32 elen = ie[1];
    if (elen < 18 || 2 + elen > len)
        return false;
    const UInt8 *p = ie + 2;
    UInt32 left = elen;

    if (left < 2 || p[0] != 1 || p[1] != 0)
        return false;
    p += 2; left -= 2;

    if (left < 4)
        return false;
    bool gc = wpaSuiteIs(p, 0x00, 0x0f, 0xac, 0x04);
    p += 4; left -= 4;

    if (left < 2)
        return false;
    UInt16 pairwiseCount = wpaGetLe16(p);
    p += 2; left -= 2;
    bool pairwiseCcmp = false;
    for (UInt32 i = 0; i < pairwiseCount; i++) {
        if (left < 4)
            return false;
        if (wpaSuiteIs(p, 0x00, 0x0f, 0xac, 0x04))
            pairwiseCcmp = true;
        p += 4; left -= 4;
    }

    if (left < 2)
        return false;
    UInt16 akmCount = wpaGetLe16(p);
    p += 2; left -= 2;
    bool psk = false;
    for (UInt32 i = 0; i < akmCount; i++) {
        if (left < 4)
            return false;
        if (wpaSuiteIs(p, 0x00, 0x0f, 0xac, 0x02))
            psk = true;
        p += 4; left -= 4;
    }

    if (groupCcmp)
        *groupCcmp = gc;
    return pairwiseCcmp && psk;
}

// Standard WPA2-PSK/CCMP RSN IE: group CCMP, one pairwise CCMP, one PSK AKM.
UInt32 RTL8192EE::buildRsnIe(UInt8 *out, UInt32 maxLen) {
    static const UInt8 ie[22] = {
        48, 20,
        1, 0,                       // RSN version 1
        0x00, 0x0f, 0xac, 0x04,     // group: CCMP
        1, 0,                       // pairwise count 1
        0x00, 0x0f, 0xac, 0x04,     // pairwise: CCMP
        1, 0,                       // AKM count 1
        0x00, 0x0f, 0xac, 0x02,     // AKM: PSK
        0, 0                        // RSN capabilities
    };
    if (!out || maxLen < sizeof(ie))
        return 0;
    memcpy(out, ie, sizeof(ie));
    return sizeof(ie);
}

void RTL8192EE::clearWpaState() {
    bzero(fPmk, sizeof(fPmk));
    bzero(fAnonce, sizeof(fAnonce));
    bzero(fSnOnce, sizeof(fSnOnce));
    bzero(fPtk, sizeof(fPtk));
    bzero(fGtk, sizeof(fGtk));
    bzero(fAssocRsnIe, sizeof(fAssocRsnIe));
    fPmkValid       = false;
    fGtkLen         = 0;
    fGtkIndex       = 0;
    fEapolReplay    = 0;
    fEapolRx        = 0;
    fEapolTx        = 0;
    fKeysInstalled  = false;
    fGtkInstalled   = false;
    fWpa2Active     = false;
    fAssocRsnLen    = 0;
    fTxPn           = 0;
    fWpaState       = kRTL8192EEWpaIdle;
    fWpaStatus      = 0;
}

void RTL8192EE::clearKeys() {
    if (fRegs) {
        regWrite32(REG_CAMCMD, (1U << 31) | (1U << 30));
        // Restore the open-network RX layout: without keys there is no MIC
        // to retain, and leaving APP_MIC/APP_ICV set across an open connect
        // would change the frame layout the proven open path expects.
        UInt32 rcr = regRead32(REG_RCR);
        // 0xEAEAEAEA means the WMAC is unclocked (the reinit-required
        // pattern); do not write a derived value back into that state.
        if (rcr != 0xEAEAEAEA)
            regWrite32(REG_RCR, rcr & ~(RCR_APP_MIC | RCR_APP_ICV));
        IODelay(20);
    }
    fKeysInstalled = false;
    fGtkInstalled  = false;
    fTxPn          = 0;
}

void RTL8192EE::enableHwSecurity() {
    if (!fRegs)
        return;
    UInt8 cr1 = regRead8(REG_CR + 1);
    regWrite8(REG_CR + 1, (UInt8)(cr1 | 0x02)); // SEC_EN
    // TX/RX encryption plus broadcast/multicast default-key lookup.
    regWrite8(REG_SECCFG, SCR_TXENCENABLE | SCR_RXDECENABLE |
                          SCR_TXBCUSEDK | SCR_RXBCUSEDK);
    // Keep the MIC/ICV in the RX DMA buffer. The RTL92EE security engine
    // decrypts and verifies in hardware, but with APP_MIC clear it also
    // removes the MIC; mac80211 (and this driver) expects the 8-byte MIC to
    // remain so the pre-decryption frame length stays valid.
    regWrite32(REG_RCR, regRead32(REG_RCR) | RCR_APP_MIC | RCR_APP_ICV);
    IODelay(20);
    IOLog("RTL8192EE: WPA SECCFG=0x%02x CR+1=0x%02x RCR=0x%08x\n",
          regRead8(REG_SECCFG), regRead8(REG_CR + 1), regRead32(REG_RCR));
}

// CAM entry layout (Linux rtlwifi cam.c): 8 dwords.
//   dword 0 = MAC[0] << 16 | MAC[1] << 24 | config
//   dword 1 = MAC[2..5]
//   dwords 2..5 = 128-bit key, little endian
//   dwords 6..7 = reserved (TKIP MIC); zero for CCMP
void RTL8192EE::camWriteEntry(UInt32 entry, const UInt8 mac[6],
                              const UInt8 *key, UInt32 keyLen,
                              UInt16 config) {
    if (!fRegs || !mac || entry >= TOTAL_CAM_ENTRY)
        return;
    for (int i = 7; i >= 0; i--) {
        UInt32 content = 0;
        if (i == 0) {
            content = ((UInt32)mac[0] << 16) | ((UInt32)mac[1] << 24) |
                      (UInt32)config;
        } else if (i == 1) {
            content = (UInt32)mac[2] | ((UInt32)mac[3] << 8) |
                      ((UInt32)mac[4] << 16) | ((UInt32)mac[5] << 24);
        } else if (i >= 2 && i <= 5) {
            UInt32 offset = (UInt32)(i - 2) * 4;
            for (UInt32 b = 0; b < 4; b++) {
                UInt8 v = (key && offset + b < keyLen) ? key[offset + b] : 0;
                content |= (UInt32)v << (8 * b);
            }
        }
        regWrite32(REG_CAMWRITE, content);
        regWrite32(REG_CAMCMD, (UInt32)i + 8 * entry |
                               (1U << 31) | (1U << 16));
        IODelay(5);
    }
    IOLog("RTL8192EE: CAM entry %u programmed config=0x%04x\n", entry, config);
}

void RTL8192EE::installPairwiseKey() {
    if (!fRegs || !fPmkValid)
        return;
    UInt8 mac[6];
    memcpy(mac, fAssocBssid, sizeof(mac));
    fTxPn = 0;
    // CFG_VALID | CAM_AES << 2 | key id 0
    camWriteEntry(CAM_PAIRWISE_KEY_POSITION, mac, fPtk + 32, 16,
                  (UInt16)(CAM_VALID | (CAM_AES << 2)));
    IOLog("RTL8192EE: pairwise CCMP key installed (CAM %u, AP %02x:%02x:%02x:%02x:%02x:%02x)\n",
          CAM_PAIRWISE_KEY_POSITION, mac[0], mac[1], mac[2], mac[3], mac[4],
          mac[5]);
}

void RTL8192EE::installGroupKey() {
    if (!fRegs || fGtkLen != 16)
        return;
    UInt8 mac[6] = { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff };
    UInt8 idx = (UInt8)(fGtkIndex & 0x03);
    // A GTK rotation moves to a new key id.  Invalidate the other group
    // entries so RX cannot keep selecting the previous key for broadcast
    // frames.  Entry 4 is the pairwise slot and is never touched here.
    for (UInt8 j = 0; j < 4; j++) {
        if (j == idx)
            continue;
        camWriteEntry(j, mac, nullptr, 0, 0);
    }
    camWriteEntry(idx, mac, fGtk, fGtkLen,
                  (UInt16)(CAM_VALID | (CAM_AES << 2) | idx));
    fGtkInstalled = true;
    IOLog("RTL8192EE: group CCMP key installed (CAM %u, len=%u)\n",
          idx, fGtkLen);
}

bool RTL8192EE::derivePmk(const char *passphrase, UInt8 passLen,
                          const UInt8 *ssid, UInt8 ssidLen) {
    fPmkValid = false;
    if (!passphrase || !ssid || ssidLen == 0 || ssidLen > 32)
        return false;

    UInt8 pmk[32];
    if (passLen == 64) {
        // A 64-character hex string is already the 256-bit PSK.
        UInt8 nibble = 0;
        for (UInt8 i = 0; i < 64; i++) {
            UInt8 c = (UInt8)passphrase[i], v;
            if (c >= '0' && c <= '9') v = (UInt8)(c - '0');
            else if (c >= 'a' && c <= 'f') v = (UInt8)(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') v = (UInt8)(c - 'A' + 10);
            else return false;
            if ((i & 1) == 0) nibble = v;
            else pmk[i >> 1] = (UInt8)((nibble << 4) | v);
        }
    } else {
        if (passLen < 8 || passLen > 63)
            return false;
        wpaPbkdf2Sha1((const UInt8 *)passphrase, passLen, ssid, ssidLen,
                      4096, pmk, sizeof(pmk));
    }

    memcpy(fPmk, pmk, sizeof(fPmk));
    fPmkValid = true;
    bzero(pmk, sizeof(pmk));
    IOLog("RTL8192EE: WPA PMK derived for SSID len=%u\n", ssidLen);
    return true;
}

bool RTL8192EE::derivePtk() {
    if (!fPmkValid)
        return false;

    UInt8 data[76];
    const UInt8 *ap = fAssocBssid;
    const UInt8 *sta = fMacAddr.bytes;
    bool apFirst = memcmp(ap, sta, 6) < 0;
    memcpy(data + 0,  apFirst ? ap : sta, 6);
    memcpy(data + 6,  apFirst ? sta : ap, 6);
    bool anFirst = memcmp(fAnonce, fSnOnce, 32) < 0;
    memcpy(data + 12, anFirst ? fAnonce : fSnOnce, 32);
    memcpy(data + 44, anFirst ? fSnOnce : fAnonce, 32);

    static const char label[] = "Pairwise key expansion";
    UInt8 input[128];
    UInt32 pos = 0;
    memcpy(input + pos, label, sizeof(label) - 1);
    pos += sizeof(label) - 1;
    input[pos++] = 0;                 // label terminator
    memcpy(input + pos, data, sizeof(data));
    pos += sizeof(data);

    UInt8 ptk[48];
    for (UInt8 i = 0; i < 3; i++) {
        input[pos] = i;
        UInt8 mac[20];
        wpaHmacSha1(fPmk, sizeof(fPmk), input, pos + 1, mac);
        UInt32 n = (i == 2) ? 8 : 20;
        memcpy(ptk + i * 20, mac, n);
    }
    memcpy(fPtk, ptk, sizeof(fPtk));
    bzero(ptk, sizeof(ptk));
    bzero(input, sizeof(input));
    return true;
}

bool RTL8192EE::verifyEapolMic(const UInt8 *eapol, UInt32 len) {
    if (!eapol || len < 99 || len > 512 || !fPmkValid)
        return false;
    UInt8 tmp[512];
    UInt8 mac[20];
    memcpy(tmp, eapol, len);
    bzero(tmp + 81, 16);             // Key MIC field is zeroed for the HMAC
    wpaHmacSha1(fPtk, 16, tmp, len, mac);
    UInt8 diff = 0;
    for (int i = 0; i < 16; i++)
        diff |= (UInt8)(mac[i] ^ eapol[81 + i]);
    bzero(tmp, sizeof(tmp));
    bzero(mac, sizeof(mac));
    return diff == 0;
}

// Build and transmit one EAPOL-Key frame.  EAPOL data frames are never
// encrypted: the 4-way handshake itself is protected only by the Key MIC.
bool RTL8192EE::sendEapolKey(UInt16 keyInfo, UInt64 replay,
                             const UInt8 *nonce,
                             const UInt8 *keyData, UInt16 keyDataLen) {
    if (keyDataLen > 128)
        return false;

    UInt8 eapol[4 + 95 + 128];
    bzero(eapol, sizeof(eapol));
    UInt32 bodyLen = 95 + keyDataLen;
    eapol[0] = 2;                    // EAPOL version 2
    eapol[1] = EAPOL_TYPE_KEY;
    eapol[2] = (UInt8)(bodyLen >> 8);
    eapol[3] = (UInt8)bodyLen;
    eapol[4] = EAPOL_DESC_RSN;
    eapol[5] = (UInt8)(keyInfo >> 8);
    eapol[6] = (UInt8)keyInfo;
    eapol[7] = 0; eapol[8] = 0;      // RSN EAPOL-Key frames use key length 0
    wpaPutBe64(eapol + 9, replay);
    if (nonce)
        memcpy(eapol + 17, nonce, 32);
    eapol[97] = (UInt8)(keyDataLen >> 8);
    eapol[98] = (UInt8)keyDataLen;
    if (keyDataLen && keyData)
        memcpy(eapol + 99, keyData, keyDataLen);

    if (keyInfo & EAPOL_KEY_MIC) {
        // HMAC-SHA1 produces 20 bytes, but the EAPOL-Key MIC field is only
        // 16 bytes. Writing the full digest at eapol+81 would overwrite the
        // Key Data Length (97..98) and the first two RSN IE bytes (99..100)
        // after the MIC was computed, so the AP would see a malformed msg 2.
        UInt8 mic[20];
        wpaHmacSha1(fPtk, 16, eapol, 4 + bodyLen, mic);
        memcpy(eapol + 81, mic, 16);
        bzero(mic, sizeof(mic));
    }

    IOLog("RTL8192EE: WPA EAPOL key TX info=0x%04x replay=%llu kd=%u\n",
          keyInfo, (unsigned long long)replay, keyDataLen);
    return sendEapolFrame(eapol, 4 + bodyLen);
}

bool RTL8192EE::sendEapolFrame(const UInt8 *eapol, UInt32 len) {
    if (!eapol || len == 0 || len > 400)
        return false;
    UInt8 frame[24 + 8 + 400];
    bzero(frame, sizeof(frame));
    UInt16 seq = fTxMgmtSeq;
    frame[0] = 0x08;                // data
    frame[1] = 0x01;                // ToDS, not protected
    memcpy(frame + 4, fConnectBssid, 6);
    memcpy(frame + 10, fMacAddr.bytes, 6);
    memcpy(frame + 16, fConnectBssid, 6);
    frame[22] = (UInt8)((seq << 4) & 0xF0);
    frame[23] = (UInt8)((seq >> 4) & 0xFF);
    static const UInt8 llc[8] = { 0xaa, 0xaa, 0x03, 0, 0, 0, 0x88, 0x8e };
    memcpy(frame + 24, llc, sizeof(llc));
    memcpy(frame + 32, eapol, len);

    IOReturn kr = txMgmtFrame(frame, 32 + len, true);
    if (kr == kIOReturnSuccess) {
        fTxMgmtSeq = (UInt16)((seq + 1) & 0xFFF);
        fEapolTx++;
    } else {
        IOLog("RTL8192EE: WPA EAPOL TX failed kr=0x%x\n", kr);
    }
    return kr == kIOReturnSuccess;
}

void RTL8192EE::handleEapolFrame(const UInt8 *eapol, UInt32 len) {
    if (!eapol || len < 99)
        return;
    // 802.1X-2001 (1) and 802.1X-2004 (2) are both accepted. Replies use
    // version 2, which WPA2 APs understand; everything after this point is
    // identical for the two versions.
    if ((eapol[0] != 1 && eapol[0] != 2) ||
        eapol[1] != EAPOL_TYPE_KEY || eapol[4] != EAPOL_DESC_RSN)
        return;

    UInt32 bodyLen = wpaGetBe16(eapol + 2);
    if (bodyLen < 95 || 4 + bodyLen > len)
        return;
    UInt16 keyInfo = wpaGetBe16(eapol + 5);
    UInt16 keyDataLen = wpaGetBe16(eapol + 97);
    if (99 + keyDataLen > 4 + bodyLen)
        return;
    fEapolRx++;
    IOLog("RTL8192EE: WPA EAPOL key RX info=0x%04x replay=%llu kd=%u state=%u\n",
          keyInfo, (unsigned long long)wpaGetBe64(eapol + 9),
          keyDataLen, fWpaState);

    if (keyInfo & EAPOL_KEY_ERROR) {
        fWpaStatus = 0x10;
        fWpaState = kRTL8192EEWpaFailed;
        return;
    }

    if (keyInfo & EAPOL_KEY_PAIRWISE) {
        if (!(keyInfo & EAPOL_KEY_MIC)) {
            // Message 1/4: AP -> STA, ANonce, replay counter.
            if (fWpaState != kRTL8192EEWpaWaitMsg1 &&
                fWpaState != kRTL8192EEWpaWaitMsg3)
                return;
            if (!fPmkValid) {
                fWpaStatus = 0x11;
                fWpaState = kRTL8192EEWpaFailed;
                return;
            }
            UInt64 rxReplay = wpaGetBe64(eapol + 9);
            if (fWpaState == kRTL8192EEWpaWaitMsg3 &&
                memcmp(fAnonce, eapol + 17, 32) == 0) {
                // Message 1 retransmission: resend the same message 2, but
                // always echo this message's replay counter. A retransmit
                // carries a new replay value even when the ANonce is the
                // same, and the AP discards a msg2 that echoes the old one.
                fEapolReplay = rxReplay;
                sendEapolKey(WPA_KEY_INFO_MSG2, fEapolReplay, fSnOnce,
                             fAssocRsnIe, fAssocRsnLen);
                return;
            }
            memcpy(fAnonce, eapol + 17, 32);
            if (random_buf(fSnOnce, sizeof(fSnOnce)) != 0) {
                fWpaStatus = 0x12;
                fWpaState = kRTL8192EEWpaFailed;
                return;
            }
            fEapolReplay = rxReplay;
            if (!derivePtk()) {
                fWpaStatus = 0x13;
                fWpaState = kRTL8192EEWpaFailed;
                return;
            }
            if (!sendEapolKey(WPA_KEY_INFO_MSG2, fEapolReplay, fSnOnce,
                              fAssocRsnIe, fAssocRsnLen)) {
                fWpaStatus = 0x14;
                fWpaState = kRTL8192EEWpaFailed;
                return;
            }
            fWpaState = kRTL8192EEWpaWaitMsg3;
            fWpaStatus = 2;
            return;
        }

        if (keyInfo & (EAPOL_KEY_ACK | EAPOL_KEY_SECURE)) {
            // Message 3/4.  Some APs omit the Install bit and a few omit
            // ACK; ACK-or-SECURE plus the MIC is the reliable discriminator
            // from a retransmitted message 1 (which has no MIC at all).
            // Validate the MIC before touching any key state.
            if (fWpaState != kRTL8192EEWpaWaitMsg3 &&
                fWpaState != kRTL8192EEWpaDone)
                return;
            if (keyDataLen > 256) {
                fWpaStatus = 0x20;
                fWpaState = kRTL8192EEWpaFailed;
                return;
            }
            if (!verifyEapolMic(eapol, 4 + bodyLen)) {
                IOLog("RTL8192EE: WPA message 3 MIC verification FAILED\n");
                fWpaStatus = 0x21;
                fWpaState = kRTL8192EEWpaFailed;
                return;
            }
            if (fWpaState == kRTL8192EEWpaDone) {
                // Retransmitted message 3; acknowledge it again.
                sendEapolKey(WPA_KEY_INFO_MSG4, wpaGetBe64(eapol + 9),
                             nullptr, nullptr, 0);
                return;
            }

            UInt8 kd[256];
            UInt32 kdLen = keyDataLen;
            bzero(kd, sizeof(kd));
            if (keyDataLen == 0) {
                kdLen = 0;
            } else if (keyInfo & EAPOL_KEY_ENCRYPTED) {
                UInt32 unwrapped = 0;
                if (!wpaAesUnwrap(fPtk + 16, eapol + 99, keyDataLen,
                                  kd, &unwrapped)) {
                    IOLog("RTL8192EE: WPA message 3 key unwrap FAILED\n");
                    fWpaStatus = 0x22;
                    fWpaState = kRTL8192EEWpaFailed;
                    return;
                }
                kdLen = unwrapped;
            } else if (keyDataLen) {
                memcpy(kd, eapol + 99, keyDataLen);
            }

            // Find the GTK KDE: DD <len> 00 0F AC 01 <keyid> <reserved> GTK
            fGtkLen = 0;
            fGtkIndex = 0;
            for (UInt32 p = 0; p + 2 <= kdLen; ) {
                UInt8 id = kd[p];
                UInt8 elen = kd[p + 1];
                if (p + 2 + elen > kdLen)
                    break;
                if (id == 0xdd && elen >= 6 &&
                    kd[p + 2] == 0x00 && kd[p + 3] == 0x0f &&
                    kd[p + 4] == 0xac && kd[p + 5] == 0x01) {
                    UInt8 keyId = kd[p + 6];
                    UInt32 gtkLen = (UInt32)elen - 6;
                    if (gtkLen == 16) {
                        memcpy(fGtk, kd + p + 8, gtkLen);
                        fGtkLen = (UInt8)gtkLen;
                        fGtkIndex = (UInt8)(keyId & 0x03);
                    }
                }
                p += 2 + elen;
            }
            bzero(kd, sizeof(kd));

            enableHwSecurity();
            installPairwiseKey();
            if (fGtkLen >= 16)
                installGroupKey();
            fKeysInstalled = true;
            fEapolReplay = wpaGetBe64(eapol + 9);

            if (!sendEapolKey(WPA_KEY_INFO_MSG4, fEapolReplay,
                              nullptr, nullptr, 0)) {
                fWpaStatus = 0x23;
                fWpaState = kRTL8192EEWpaFailed;
                return;
            }
            fWpaState = kRTL8192EEWpaDone;
            fWpaStatus = 3;
            IOLog("RTL8192EE: WPA 4-way complete, keys installed (group=%d)\n",
                  fGtkInstalled ? 1 : 0);
            return;
        }
    } else {
        // Group-key handshake (GTK rotation).  Support it after the initial
        // 4-way so a rotating AP does not silently lose multicast.
        if ((keyInfo & (EAPOL_KEY_ACK | EAPOL_KEY_MIC)) &&
            fWpaState == kRTL8192EEWpaDone && keyDataLen <= 256) {
            if (!verifyEapolMic(eapol, 4 + bodyLen))
                return;
            UInt8 kd[256];
            UInt32 kdLen = keyDataLen;
            bzero(kd, sizeof(kd));
            if (keyDataLen == 0) {
                kdLen = 0;       // GTK-less group message 1 (still ACK it)
            } else if (keyInfo & EAPOL_KEY_ENCRYPTED) {
                UInt32 unwrapped = 0;
                if (!wpaAesUnwrap(fPtk + 16, eapol + 99, keyDataLen,
                                  kd, &unwrapped))
                    return;
                kdLen = unwrapped;
            } else if (keyDataLen) {
                memcpy(kd, eapol + 99, keyDataLen);
            }
            for (UInt32 p = 0; p + 2 <= kdLen; ) {
                UInt8 id = kd[p], elen = kd[p + 1];
                if (p + 2 + elen > kdLen)
                    break;
                if (id == 0xdd && elen >= 6 &&
                    kd[p + 2] == 0x00 && kd[p + 3] == 0x0f &&
                    kd[p + 4] == 0xac && kd[p + 5] == 0x01) {
                    UInt32 gtkLen = (UInt32)elen - 6;
                    if (gtkLen == 16) {
                        memcpy(fGtk, kd + p + 8, gtkLen);
                        fGtkLen = (UInt8)gtkLen;
                        fGtkIndex = (UInt8)(kd[p + 6] & 0x03);
                        installGroupKey();
                    }
                }
                p += 2 + elen;
            }
            bzero(kd, sizeof(kd));
            sendEapolKey(WPA_GROUP_MSG2, wpaGetBe64(eapol + 9),
                         nullptr, nullptr, 0);
        }
    }
}
