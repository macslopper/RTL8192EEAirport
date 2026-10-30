// rtl8192ee-status: query the driver's UserClient control channel.
// Usage: ./rtl8192ee-status [status|reinit|sweep|probe|scan|connect SSID|
//                            connect-wpa2 SSID PASSPHRASE|conninfo|setdata N|
//                            labarp TARGET [SOURCE [QSEL [PROTECT [UNICAST
//                                   [QOS [RING]]]]]]|
//                            labprobe [0-3]]
// Default prints firmware/link state + interrupt, RX and register snapshot.
// "reinit" power-cycles the MAC/FW and restores the descriptor rings (recovers
// a 0xEA unclocked MAC); "sweep" probes channels 1..13; "probe" transmits one
// broadcast probe request; "scan" prints the cached BSS list (BSSID, SSID,
// sightings); "connect SSID" associates to an open network in the scan cache;
// "connect-wpa2 SSID [PASSPHRASE]" associates with WPA2-PSK/CCMP and runs the
// 4-way handshake in the kext. Omit PASSPHRASE (or use "-") to read it from
// the terminal without echo, keeping it out of shell history/argv. The
// passphrase is sent through the UserClient and never printed.
// "setdata 2" raises the BSD link and data path, "setdata 0" drops it.
#include <IOKit/IOKitLib.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <unistd.h>

struct RTL8192EEStatus {
    uint32_t fwLoaded;
    uint32_t enabled;
    uint32_t chipVersion;
    uint32_t fwVersion;
    uint32_t intrCount;
    uint32_t rxOkCount;
    uint32_t rxFrames;
    uint32_t beacons;
    uint32_t drops;
    uint32_t probeRespForUs;
    uint32_t ownProbe;
    uint32_t connected;
    uint32_t txDataOk;
    uint32_t rxData;
    uint32_t dataMode;
    uint32_t dataTxThrottled;
    uint32_t wpaState;
    uint32_t wpaStatus;
    uint32_t eapolRx;
    uint32_t eapolTx;
    uint32_t keysInstalled;
};

struct RTL8192EEDebug {
    uint32_t rcr;
    uint32_t hisr;
    uint32_t himr;
    uint32_t rfmod;
    uint32_t rfCtrl;
    uint32_t sysFuncEn;
    uint32_t trxdma;
    uint32_t desc0w0;
    uint32_t rp;
    uint32_t rxbdnum;
    uint32_t txpause;
    uint32_t mcuwdl;
    uint32_t rxReg;
    uint32_t rxIdx;
    uint32_t rxWp;
    uint32_t rduCount;
    uint32_t resyncs;
    uint32_t rxWaitTimeouts;
    uint32_t rokStalls;
};

struct RTL8192EEBss {
    uint8_t bssid[6];
    uint8_t ssidLen;
    char ssid[33];
    uint32_t count;
    uint32_t channel;
};

struct RTL8192EEScan {
    uint32_t count;
    struct RTL8192EEBss bss[32];
};

struct RTL8192EEConnect {
    uint8_t bssid[6];
    uint32_t candidates;
    uint32_t sightings;
    uint32_t txKr;
    uint32_t authDone;
    uint32_t authStatus;
    uint32_t assocDone;
    uint32_t assocStatus;
    uint32_t aid;
    uint32_t notForUs;
    uint32_t channel;
    uint32_t wpaState;
    uint32_t wpaStatus;
    uint32_t keysInstalled;
};

int main(int argc, char **argv) {
    io_iterator_t it = IO_OBJECT_NULL;
    kern_return_t kr = IOServiceGetMatchingServices(kIOMainPortDefault,
        IOServiceMatching("RTL8192EE"), &it);
    if (kr != KERN_SUCCESS) {
        printf("match failed: 0x%x\n", kr);
        return 1;
    }
    io_service_t svc = IOIteratorNext(it);
    IOObjectRelease(it);
    if (svc == IO_OBJECT_NULL) {
        // Native IO80211 personality renames the class.
        kr = IOServiceGetMatchingServices(kIOMainPortDefault,
            IOServiceMatching("RTL8192EEAirport"), &it);
        if (kr == KERN_SUCCESS) {
            svc = IOIteratorNext(it);
            IOObjectRelease(it);
        }
    }
    if (svc == IO_OBJECT_NULL) {
        printf("no RTL8192EE/RTL8192EEAirport service (driver not attached)\n");
        return 1;
    }
    io_connect_t conn = IO_OBJECT_NULL;
    kr = IOServiceOpen(svc, mach_task_self(), 0, &conn);
    IOObjectRelease(svc);
    if (kr != KERN_SUCCESS) {
        printf("open UserClient failed: 0x%x\n", kr);
        return 1;
    }
    struct RTL8192EEStatus st;
    size_t outSize = sizeof(st);
    memset(&st, 0, sizeof(st));
    if (argc > 1 && strcmp(argv[1], "probe") == 0) {
        kr = IOConnectCallScalarMethod(conn, 3, NULL, 0, NULL, NULL);
        if (kr != KERN_SUCCESS) {
            printf("probe failed: 0x%x\n", kr);
            IOServiceClose(conn);
            return 1;
        }
        printf("probe submitted\n");
    }
    if (argc > 1 && strcmp(argv[1], "connect") == 0) {
        if (argc < 3 || strlen(argv[2]) == 0 || strlen(argv[2]) > 32) {
            printf("usage: %s connect SSID\n", argv[0]);
            IOServiceClose(conn);
            return 1;
        }
        uint8_t in[33];
        size_t inLen = strlen(argv[2]);
        in[0] = (uint8_t)inLen;
        memcpy(in + 1, argv[2], inLen);
        uint64_t out[2] = {0, 0};
        uint32_t outCount = 2;
        kr = IOConnectCallMethod(conn, 5, NULL, 0, in, inLen + 1,
                                 out, &outCount, NULL, NULL);
        printf("connect returned 0x%x (ok=%llu aid=%llu)\n", kr,
               (unsigned long long)out[0], (unsigned long long)out[1]);
        IOServiceClose(conn);
        return (kr == KERN_SUCCESS && out[0]) ? 0 : 1;
    }
    if (argc > 1 && strcmp(argv[1], "connect-wpa2") == 0) {
        if (argc < 3) {
            printf("usage: %s connect-wpa2 SSID [PASSPHRASE|-]\n", argv[0]);
            IOServiceClose(conn);
            return 1;
        }
        const char *pass = (argc >= 4 && strcmp(argv[3], "-") != 0)
                               ? argv[3] : NULL;
        char passbuf[128];
        char *prompted = NULL;
        bzero(passbuf, sizeof(passbuf));
        if (!pass) {
            if (!isatty(STDIN_FILENO)) {
                // "-" with a pipe: read one line from stdin. This is how a
                // GUI helper can hand over the secret without argv/history.
                if (!fgets(passbuf, sizeof(passbuf), stdin)) {
                    printf("connect-wpa2: no passphrase on stdin\n");
                    IOServiceClose(conn);
                    return 1;
                }
                size_t n = strlen(passbuf);
                while (n > 0 && (passbuf[n - 1] == '\n' ||
                                 passbuf[n - 1] == '\r'))
                    passbuf[--n] = 0;
                prompted = passbuf;
            } else {
                prompted = getpass("WPA2 passphrase: ");
            }
            if (!prompted || !prompted[0]) {
                printf("connect-wpa2: no passphrase entered\n");
                bzero(passbuf, sizeof(passbuf));
                IOServiceClose(conn);
                return 1;
            }
            pass = prompted;
        }
        size_t ssidLen = strlen(argv[2]);
        size_t passLen = strlen(pass);
        if (ssidLen == 0 || ssidLen > 32 || passLen < 8 || passLen > 64) {
            printf("connect-wpa2: SSID must be 1..32 chars, passphrase 8..63 chars (or 64 hex PSK)\n");
            if (prompted)
                memset(prompted, 0, strlen(prompted));
            bzero(passbuf, sizeof(passbuf));
            IOServiceClose(conn);
            return 1;
        }
        uint8_t in[1 + 32 + 1 + 64];
        size_t pos = 0;
        in[pos++] = (uint8_t)ssidLen;
        memcpy(in + pos, argv[2], ssidLen);
        pos += ssidLen;
        in[pos++] = (uint8_t)passLen;
        memcpy(in + pos, pass, passLen);
        pos += passLen;
        uint64_t out[2] = {0, 0};
        uint32_t outCount = 2;
        kr = IOConnectCallMethod(conn, 16, NULL, 0, in, pos,
                                 out, &outCount, NULL, NULL);
        printf("connect-wpa2 returned 0x%x (ok=%llu aid=%llu)\n", kr,
               (unsigned long long)out[0], (unsigned long long)out[1]);
        memset(in, 0, sizeof(in));
        if (prompted)
            memset(prompted, 0, strlen(prompted));
        bzero(passbuf, sizeof(passbuf));
        IOServiceClose(conn);
        return (kr == KERN_SUCCESS && out[0]) ? 0 : 1;
    }
    kr = IOConnectCallStructMethod(conn, 0, NULL, 0, &st, &outSize);
    if (kr != KERN_SUCCESS) {
        printf("getStatus failed: 0x%x\n", kr);
        IOServiceClose(conn);
        return 1;
    }
    uint8_t mac[6] = {0};
    size_t macSize = sizeof(mac);
    kr = IOConnectCallStructMethod(conn, 1, NULL, 0, mac, &macSize);
    if (kr != KERN_SUCCESS) {
        printf("getMac failed: 0x%x\n", kr);
        IOServiceClose(conn);
        return 1;
    }
    struct RTL8192EEDebug dbg;
    size_t dbgSize = sizeof(dbg);
    memset(&dbg, 0, sizeof(dbg));
    kr = IOConnectCallStructMethod(conn, 2, NULL, 0, &dbg, &dbgSize);
    if (kr != KERN_SUCCESS) {
        printf("getDebug failed: 0x%x\n", kr);
        IOServiceClose(conn);
        return 1;
    }
    if (argc > 1 && strcmp(argv[1], "reinit") == 0) {
        kr = IOConnectCallScalarMethod(conn, 7, NULL, 0, NULL, NULL);
        IOServiceClose(conn);
        printf("reinit returned 0x%x\n", kr);
        return kr == KERN_SUCCESS ? 0 : 1;
    }
    if (argc > 3 && strcmp(argv[1], "regread") == 0) {
        uint64_t in[4] = {0, strtoull(argv[2], NULL, 0), strtoull(argv[3], NULL, 0), 0};
        uint64_t out[1] = {0};
        uint32_t outCount = 1;
        kr = IOConnectCallScalarMethod(conn, 8, in, 4, out, &outCount);
        IOServiceClose(conn);
        if (kr != KERN_SUCCESS) {
            printf("regread failed: 0x%x\n", kr);
            return 1;
        }
        printf("space=%llu addr=0x%llx value=0x%08llx\n",
               (unsigned long long)in[1], (unsigned long long)in[2],
               (unsigned long long)out[0]);
        return 0;
    }
    if (argc > 4 && strcmp(argv[1], "regwrite") == 0) {
        uint64_t in[4] = {1, strtoull(argv[2], NULL, 0), strtoull(argv[3], NULL, 0),
                          strtoull(argv[4], NULL, 0)};
        uint64_t out[1] = {0};
        uint32_t outCount = 1;
        kr = IOConnectCallScalarMethod(conn, 8, in, 4, out, &outCount);
        IOServiceClose(conn);
        if (kr != KERN_SUCCESS) {
            printf("regwrite failed: 0x%x\n", kr);
            return 1;
        }
        printf("wrote space=%llu addr=0x%llx (was 0x%08llx)\n",
               (unsigned long long)in[1], (unsigned long long)in[2],
               (unsigned long long)out[0]);
        return 0;
    }
    if (argc > 4 && strcmp(argv[1], "settx") == 0) {
        uint64_t in[5] = {strtoull(argv[2], NULL, 0), strtoull(argv[3], NULL, 0),
                          strtoull(argv[4], NULL, 0),
                          (argc > 5) ? strtoull(argv[5], NULL, 0) : (uint64_t)-1,
                          (argc > 6) ? strtoull(argv[6], NULL, 0) : (uint64_t)-1};
        kr = IOConnectCallScalarMethod(conn, 9, in, 5, NULL, NULL);
        IOServiceClose(conn);
        printf("settx returned 0x%x\n", kr);
        return kr == KERN_SUCCESS ? 0 : 1;
    }
    if (argc > 2 && strcmp(argv[1], "txoff") == 0) {
        // 1 = refuse all TX (RX-only soak), 0 = enable. Other knobs kept.
        uint64_t in[5] = {0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu,
                          (uint64_t)-1, strtoull(argv[2], NULL, 0)};
        kr = IOConnectCallScalarMethod(conn, 9, in, 5, NULL, NULL);
        IOServiceClose(conn);
        printf("txoff %s returned 0x%x\n", argv[2], kr);
        return kr == KERN_SUCCESS ? 0 : 1;
    }
    if (argc > 2 && strcmp(argv[1], "loopback") == 0) {
        uint64_t in[1] = {strtoull(argv[2], NULL, 0)};
        kr = IOConnectCallScalarMethod(conn, 10, in, 1, NULL, NULL);
        IOServiceClose(conn);
        printf("loopback returned 0x%x\n", kr);
        return kr == KERN_SUCCESS ? 0 : 1;
    }
    if (argc > 2 && strcmp(argv[1], "setrate") == 0) {
        // Mgmt TX descriptor rate (macid stays 0, rateId 0x13 = MC).
        uint64_t in[4] = {0, strtoull(argv[2], NULL, 0), 0x13, (uint64_t)-1};
        kr = IOConnectCallScalarMethod(conn, 9, in, 4, NULL, NULL);
        IOServiceClose(conn);
        printf("setrate 0x%llx returned 0x%x\n",
               (unsigned long long)in[1], kr);
        return kr == KERN_SUCCESS ? 0 : 1;
    }
    if (argc > 2 && strcmp(argv[1], "setdata") == 0) {
        uint64_t in[1] = {strtoull(argv[2], NULL, 0)};
        kr = IOConnectCallScalarMethod(conn, 12, in, 1, NULL, NULL);
        IOServiceClose(conn);
        printf("setdata returned 0x%x\n", kr);
        return kr == KERN_SUCCESS ? 0 : 1;
    }
    if (argc > 2 && strcmp(argv[1], "labarp") == 0) {
        unsigned a = 0, b = 0, c = 0, d = 0;
        if (sscanf(argv[2], "%u.%u.%u.%u", &a, &b, &c, &d) != 4 ||
            a > 255 || b > 255 || c > 255 || d > 255) {
            printf("usage: %s labarp TARGET_IP [SOURCE_IP [QSEL "
                   "[PROTECT [UNICAST [QOS [RING]]]]]]\n", argv[0]);
            IOServiceClose(conn);
            return 1;
        }
        uint32_t tpa = (a << 24) | (b << 16) | (c << 8) | d;
        uint32_t spa = (192U << 24) | (168U << 16) | (43U << 8) | 42U;
        if (argc > 3) {
            unsigned e = 0, f = 0, g = 0, h = 0;
            if (sscanf(argv[3], "%u.%u.%u.%u", &e, &f, &g, &h) == 4)
                spa = (e << 24) | (f << 16) | (g << 8) | h;
        }
        uint64_t in[7] = {tpa, spa, 0x12, 0, 0, 0, 0};
        if (argc > 4)
            in[2] = strtoull(argv[4], NULL, 0);
        if (argc > 5)
            in[3] = strtoull(argv[5], NULL, 0);
        if (argc > 6)
            in[4] = strtoull(argv[6], NULL, 0);
        if (argc > 7)
            in[5] = strtoull(argv[7], NULL, 0);
        if (argc > 8)
            in[6] = strtoull(argv[8], NULL, 0);
        kr = IOConnectCallScalarMethod(conn, 13, in, 7, NULL, NULL);
        IOServiceClose(conn);
        printf("labarp %s from %u.%u.%u.%u qsel=0x%llx prot=%llu "
               "ucast=%llu qos=%llu ring=%llu returned 0x%x\n", argv[2],
               (spa >> 24) & 0xFF, (spa >> 16) & 0xFF,
               (spa >> 8) & 0xFF, spa & 0xFF,
               (unsigned long long)in[2], (unsigned long long)in[3],
               (unsigned long long)in[4], (unsigned long long)in[5],
               (unsigned long long)in[6], kr);
        return kr == KERN_SUCCESS ? 0 : 1;
    }
    if (argc > 1 && strcmp(argv[1], "labdhcp") == 0) {
        uint64_t in[1] = {0x12};
        int nin = 0;
        if (argc > 2) {
            in[0] = strtoull(argv[2], NULL, 0);
            nin = 1;
        }
        kr = IOConnectCallScalarMethod(conn, 14, in, nin, NULL, NULL);
        IOServiceClose(conn);
        printf("labdhcp qsel=0x%llx returned 0x%x\n",
               (unsigned long long)in[0], kr);
        return kr == KERN_SUCCESS ? 0 : 1;
    }
    if (argc > 1 && strcmp(argv[1], "labprobe") == 0) {
        // One-off linked-data diagnostic: mode 0/1/2/3 = no writes /
        // MACID+BSSID / RRSR / both. Sends one 88-byte IPv6-multicast frame
        // through the MGNT ring; the BSD link stays down.
        uint64_t in[1] = { (argc > 2) ? strtoull(argv[2], NULL, 0) : 3 };
        kr = IOConnectCallScalarMethod(conn, 15, in, 1, NULL, NULL);
        IOServiceClose(conn);
        printf("labprobe mode=%llu returned 0x%x\n",
               (unsigned long long)in[0], kr);
        return kr == KERN_SUCCESS ? 0 : 1;
    }
    if (argc > 1 && strcmp(argv[1], "sweep") == 0) {
        kr = IOConnectCallScalarMethod(conn, 11, NULL, 0, NULL, NULL);
        IOServiceClose(conn);
        printf("sweep returned 0x%x\n", kr);
        return kr == KERN_SUCCESS ? 0 : 1;
    }
    if (argc > 1 && strcmp(argv[1], "reinit") == 0) {
        kr = IOConnectCallScalarMethod(conn, 7, NULL, 0, NULL, NULL);
        IOServiceClose(conn);
        printf("reinit returned 0x%x\n", kr);
        return kr == KERN_SUCCESS ? 0 : 1;
    }
    if (argc > 1 && strcmp(argv[1], "conninfo") == 0) {        struct RTL8192EEConnect c;
        size_t cSize = sizeof(c);
        memset(&c, 0, sizeof(c));
        kr = IOConnectCallStructMethod(conn, 6, NULL, 0, &c, &cSize);
        IOServiceClose(conn);
        if (kr != KERN_SUCCESS) {
            printf("getConnect failed: 0x%x\n", kr);
            return 1;
        }
        printf("bssid=%02x:%02x:%02x:%02x:%02x:%02x candidates=%u sightings=%u txKr=0x%x\n",
               c.bssid[0], c.bssid[1], c.bssid[2],
               c.bssid[3], c.bssid[4], c.bssid[5],
               c.candidates, c.sightings, c.txKr);
        printf("authDone=%u authStatus=%u assocDone=%u assocStatus=%u aid=%u notForUs=%u ch=%u\n",
               c.authDone, c.authStatus, c.assocDone,
               c.assocStatus, c.aid, c.notForUs, c.channel);
        printf("wpaState=%u wpaStatus=0x%x keysInstalled=%u\n",
               c.wpaState, c.wpaStatus, c.keysInstalled);
        return 0;
    }
    if (argc > 1 && strcmp(argv[1], "scan") == 0) {
        struct RTL8192EEScan sc;
        size_t scSize = sizeof(sc);
        memset(&sc, 0, sizeof(sc));
        kr = IOConnectCallStructMethod(conn, 4, NULL, 0, &sc, &scSize);
        if (kr != KERN_SUCCESS) {
            printf("getScan failed: 0x%x\n", kr);
            IOServiceClose(conn);
            return 1;
        }
        IOServiceClose(conn);
        printf("BSS count: %u\n", sc.count);
        for (uint32_t i = 0; i < sc.count && i < 32; i++) {
            char ssid[34];
            uint32_t n = sc.bss[i].ssidLen <= 32 ? sc.bss[i].ssidLen : 0;
            memcpy(ssid, sc.bss[i].ssid, n);
            ssid[n] = 0;
            printf("%2u  %02x:%02x:%02x:%02x:%02x:%02x  ch=%-2u x%-5u  '%s'\n", i,
                   sc.bss[i].bssid[0], sc.bss[i].bssid[1], sc.bss[i].bssid[2],
                   sc.bss[i].bssid[3], sc.bss[i].bssid[4], sc.bss[i].bssid[5],
                   sc.bss[i].channel, sc.bss[i].count, ssid);
        }
        return 0;
    }
    IOServiceClose(conn);
    printf("fwLoaded=%u enabled=%u chip=0x%04x fwVer=%u\n",
           st.fwLoaded, st.enabled, st.chipVersion, st.fwVersion);
    printf("intr=%u rxOk=%u frames=%u beacons=%u drops=%u proberspForUs=%u ownProbe=%u\n",
           st.intrCount, st.rxOkCount, st.rxFrames, st.beacons, st.drops,
           st.probeRespForUs, st.ownProbe);
    printf("connected=%u txData=%u rxData=%u dataMode=%u txThrottled=%u\n",
           st.connected, st.txDataOk, st.rxData, st.dataMode,
           st.dataTxThrottled);
    printf("wpaState=%u wpaStatus=0x%x eapolRx=%u eapolTx=%u keysInstalled=%u\n",
           st.wpaState, st.wpaStatus, st.eapolRx, st.eapolTx,
           st.keysInstalled);
    printf("mac=%02x:%02x:%02x:%02x:%02x:%02x\n",
           mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    printf("rcr=0x%08x hisr=0x%08x himr=0x%08x rfmod=0x%08x\n",
           dbg.rcr, dbg.hisr, dbg.himr, dbg.rfmod);
    printf("rfCtrl=0x%02x sysFuncEn=0x%04x trxdma=0x%04x txpause=0x%02x mcu=0x%08x\n",
           dbg.rfCtrl, dbg.sysFuncEn, dbg.trxdma, dbg.txpause, dbg.mcuwdl);
    printf("rxbdnum=0x%04x rp=0x%04x desc0w0=0x%08x\n",
           dbg.rxbdnum, dbg.rp, dbg.desc0w0);
    printf("rxreg=0x%08x rxIdx=%u rxWp=%u rdu=%u resyncs=%u rxWait=%u rokStalls=%u\n",
           dbg.rxReg, dbg.rxIdx, dbg.rxWp, dbg.rduCount, dbg.resyncs,
           dbg.rxWaitTimeouts, dbg.rokStalls);
    return 0;
}
