//
//  RTL8192EE.h
//  v0.2: bring-up + DMA ring allocation + interrupt source + UserClient.
//

#ifndef RTL8192EE_H
#define RTL8192EE_H

#include <IOKit/network/IOEthernetController.h>
#include <IOKit/network/IOEthernetInterface.h>
#ifdef RTL8192EE_NATIVE
#include "native/RTL8192EEAirportPrefix.h"
#define RTL8192EE_BASE IO80211Controller
class RTL8192EEAirportInterface;
class IOTimerEventSource;
#else
#define RTL8192EE_BASE IOEthernetController
#endif
#include <IOKit/network/IONetworkMedium.h>
#include <IOKit/pci/IOPCIDevice.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOInterruptEventSource.h>
#include <IOKit/IOUserClient.h>

#include "RTL8192EE_regs.h"

// Forward for UserClient getters.
class RTL8192EEUserClient;

// TX ring is zeroed/OWN-clear (paused) until the v0.4 TX path owns it.
// RX uses 64 x 16-byte new-flow buffer descriptors + 64 x 4K buffers.
// The shared BCN/VO/VI/BK placeholder ring is described to the MAC as 256
// BDs x 4 segments (SEG_NUM=1) = 64 B per BD. v0.10.10 sizes it correctly;
// the old 256*32 left the top half of the descriptor window outside the
// allocation once the DMA prefetched past BD 127.
#define RTL8192EE_TX_RING_BYTES     (256 * 64)

struct RTL8192EEStatus {
    UInt32 fwLoaded;
    UInt32 enabled;
    UInt32 chipVersion;
    UInt32 fwVersion;
    UInt32 intrCount;
    UInt32 rxOkCount;
    UInt32 rxFrames;
    UInt32 beacons;
    UInt32 drops;
    UInt32 probeRespForUs;
    UInt32 ownProbe;
    UInt32 connected;
    UInt32 txDataOk;
    UInt32 rxData;
    UInt32 dataMode;
    UInt32 dataTxThrottled;   // v0.10.13: mode-2 frames dropped to protect MGNT queue
    // v0.11.0 WPA2-PSK/CCMP supplicant state.
    UInt32 wpaState;
    UInt32 wpaStatus;
    UInt32 eapolRx;
    UInt32 eapolTx;
    UInt32 keysInstalled;
};

// Passive/active scan cache entry: BSSID + SSID + sightings.
struct RTL8192EEBss {
    UInt8  bssid[6];
    UInt8  ssidLen;
    char   ssid[33];
    UInt32 count;
    UInt32 channel;
};

struct RTL8192EEScan {
    UInt32 count;
    RTL8192EEBss bss[32];
};

// Last-connect diagnostics (selector 6): readable without unified log.
struct RTL8192EEConnect {
    UInt8  bssid[6];
    UInt32 candidates;
    UInt32 sightings;
    UInt32 txKr;
    UInt32 authDone;
    UInt32 authStatus;
    UInt32 assocDone;
    UInt32 assocStatus;
    UInt32 aid;
    UInt32 notForUs;
    UInt32 channel;
    UInt32 wpaState;
    UInt32 wpaStatus;
    UInt32 keysInstalled;
};

// WPA2 supplicant states exposed through the status tool.
enum {
    kRTL8192EEWpaIdle     = 0,
    kRTL8192EEWpaWaitMsg1 = 1,
    kRTL8192EEWpaWaitMsg3 = 2,
    kRTL8192EEWpaDone     = 3,
    kRTL8192EEWpaFailed   = 4
};

// Snapshot of live RX-related registers for remote diagnosis.
struct RTL8192EEDebug {
    UInt32 rcr;
    UInt32 hisr;
    UInt32 himr;
    UInt32 rfmod;
    UInt32 rfCtrl;
    UInt32 sysFuncEn;
    UInt32 trxdma;
    UInt32 desc0w0;
    UInt32 rp;
    UInt32 rxbdnum;
    UInt32 txpause;
    UInt32 mcuwdl;
    // v0.9.5 RX ring diagnostics
    UInt32 rxReg;      // raw 0x3B4 (hi = HW write ptr, lo = host read ptr)
    UInt32 rxIdx;      // driver descriptor index
    UInt32 rxWp;       // HW write pointer extracted from rxReg
    UInt32 rduCount;   // total RDU interrupts
    UInt32 resyncs;    // RX ring watchdog recoveries
    // v0.10.12 RX race/stall diagnostics
    UInt32 rxWaitTimeouts; // desc pointer moved before descriptor published
    UInt32 rokStalls;      // ROK interrupts that drained zero frames
};

#ifdef RTL8192EE_NATIVE
// Breadcrumbs for a boot that survives. IOLog reaches the unified log, but the
// kernel mirror lags and loses the last second before a hard reset, so these
// lines are not crash evidence; the stage bisect uses binary survival plus the
// synced attempt file from install_native.sh. No VFS and no os_log here: the
// trace file that earlier versions wrote from start() was itself the crash.
void RTL8192EENativeTrace(const char *fmt, ...);

// Bisect stage, fixed at build time: -DRTL_NATIVE_STAGE=N stops the driver
// after checkpoint N (13 is the full bring-up). It is deliberately not a
// runtime knob: NVRAM is managed by OpenCore on this machine and a runtime
// gate that silently disappeared mid-run already cost one misread crash.
// The default is 0, so a build nobody prepared stops before the hardware
// instead of starting a radio by accident.
#ifndef RTL_NATIVE_STAGE
#define RTL_NATIVE_STAGE 0
#endif
#endif

class RTL8192EE : public RTL8192EE_BASE {
    OSDeclareDefaultStructors(RTL8192EE);

private:
    IOPCIDevice *             fPciDevice;
    IOMemoryMap *             fBar0Map;
    volatile UInt8 *          fRegs;
    UInt32                    fBar0Size;

    IOEthernetAddress         fMacAddr;
    bool                      fHasMac;
    bool                      fEnabled;
    bool                      fFirmwareLoaded;
    UInt16                    fFwVersion;
    UInt16                    fChipVersion;

    IONetworkInterface *      fNetIf;
    IOWorkLoop *              fWorkLoop;
    IOInterruptEventSource *  fInterruptSrc;
    bool                      fInterruptArmed;
    UInt32                    fIntrCount;

    IOBufferMemoryDescriptor *fTxRingMem;
    IOBufferMemoryDescriptor *fRxRingMem;
    UInt64                    fTxRingPhys;
    UInt64                    fRxRingPhys;
    IOBufferMemoryDescriptor *fTxMgmtDescMem;
    IOMemoryMap               *fTxMgmtDescMap;
    UInt8                     *fTxMgmtDescVA;
    UInt64                    fTxMgmtDescPhys;
    IOBufferMemoryDescriptor *fTxMgmtBdMem;
    IOMemoryMap               *fTxMgmtBdMap;
    UInt8                     *fTxMgmtBdVA;
    UInt64                    fTxMgmtBdPhys;
    IOBufferMemoryDescriptor *fTxMgmtPktMem;
    IOMemoryMap               *fTxMgmtPktMap;
    UInt8                     *fTxMgmtPktVA;
    UInt64                    fTxMgmtPktPhys;
    UInt16                    fTxMgmtWp;
    UInt16                    fTxMgmtSeq;
    IOBufferMemoryDescriptor *fTxDataDescMem;
    IOMemoryMap               *fTxDataDescMap;
    UInt8                     *fTxDataDescVA;
    UInt64                    fTxDataDescPhys;
    IOBufferMemoryDescriptor *fTxDataBdMem;
    IOMemoryMap               *fTxDataBdMap;
    UInt8                     *fTxDataBdVA;
    UInt64                    fTxDataBdPhys;
    IOBufferMemoryDescriptor *fTxDataPktMem;
    IOMemoryMap               *fTxDataPktMap;
    UInt8                     *fTxDataPktVA;
    UInt64                    fTxDataPktPhys;
    UInt16                    fTxDataWp;
    UInt16                    fTxDataSeq;
    // 48-bit CCMP packet number for pairwise TX. mac80211/Linux rtlwifi
    // requires the driver to supply the 8-byte CCMP header; hardware only
    // encrypts the payload and appends the MIC.
    UInt64                    fTxPn;
    UInt32                    fTxDataOk;
    UInt32                    fTxBeDone;      // BEDOK completions
    UInt32                    fRxData;
    UInt32                    fDataMode;
    bool                      fTxOff;        // RX-only soak: all TX paths refuse
    UInt32                    fStormCount;
    bool                      fStormMasked;
    UInt8                     fH2CBoxNum;
    UInt32                    fTxProbes;
    UInt32                    fTxMgmtOk;
    UInt32                    fTxMgmtSubmitted;
    UInt32                    fDataTxThrottled; // v0.10.13 mode-2 burst guard
    bool                      fDataTxInFlight;  // v0.10.14: one MGNT data frame
    bool                      fDataBeInFlight;  // v0.11.3: one BE data frame
    bool                      fAssociated;
    UInt8                     fAssocBssid[6];
    UInt16                    fAssocAid;
    volatile bool             fAuthDone;
    volatile UInt16           fAuthStatus;
    volatile bool             fAssocDone;
    volatile UInt16           fAssocStatus;
    IOBufferMemoryDescriptor **fRxBufs;     // 64 x 4K packet buffers
    UInt64                    *fRxBufPhys;
    IOMemoryMap               *fRxRingMap;   // persistent desc-ring mapping
    IOMemoryMap               **fRxBufMaps;  // persistent buffer mappings
    UInt8                     **fRxBufVA;
    UInt32                    fChannel;
    UInt32                    fConnectChannel;
    UInt32                    fRxIdx;
    UInt32                    fRxOkCount;
    UInt32                    fRduCount;
    SInt32                    fRduStall;      // empty drains since last valid frame
    UInt32                    fRduResyncs;    // consecutive resyncs without progress
    UInt32                    fRxResyncs;    // watchdog recoveries
    UInt32                    fRokStall;     // consecutive ROK interrupts with no drain
    UInt32                    fRokStalls;    // ROK stall thresholds hit (total)
    UInt32                    fRxWaitTimeouts; // desc not published after 20 reads
    unsigned                  fLastDrainFrames;
    UInt32                    fRxFrames;
    UInt32                    fRxDrop;
    UInt32                    fProbeRespForUs;
    UInt32                    fRxOwnProbe;
    UInt32                    fTxMacId;
    UInt32                    fTxRate;
    UInt32                    fTxRateId;
    UInt32                    fTxPause;
    UInt32                    fBeacons;
    RTL8192EEBss              fBssCache[32];
    UInt32                    fBssCount;
    // Per-BSS security metadata kept beside the public scan cache. The public
    // RTL8192EEBss layout stays unchanged so the status tool remains usable.
    UInt16                    fBssCap[32];
    UInt8                     fBssRsnLen[32];
    UInt8                     fBssRsnIe[32][64];
    // WPA2-PSK/CCMP supplicant state.
    UInt8                     fPmk[32];
    bool                      fPmkValid;
    UInt8                     fAnonce[32];
    UInt8                     fSnOnce[32];
    UInt8                     fPtk[48];
    UInt8                     fGtk[32];
    UInt8                     fGtkLen;
    UInt8                     fGtkIndex;
    UInt64                    fEapolReplay;
    volatile UInt32           fWpaState;
    volatile UInt32           fWpaStatus;
    UInt32                    fEapolRx;
    UInt32                    fEapolTx;
    bool                      fKeysInstalled;
    bool                      fGtkInstalled;
    bool                      fWpa2Active;
    UInt8                     fAssocRsnIe[64];
    UInt8                     fAssocRsnLen;
    UInt8                     fConnectBssid[6];
    UInt32                    fConnectCandidates;
    UInt32                    fConnectSightings;
    UInt32                    fConnectTxKr;
    UInt32                    fNotForUs;

public:
    // IOService
    virtual bool          init(OSDictionary *properties) APPLE_KEXT_OVERRIDE;
    virtual void          free() APPLE_KEXT_OVERRIDE;
    virtual IOService *   probe(IOService *provider, SInt32 *score) APPLE_KEXT_OVERRIDE;
    virtual bool          start(IOService *provider) APPLE_KEXT_OVERRIDE;
    virtual void          stop(IOService *provider) APPLE_KEXT_OVERRIDE;
    virtual IOReturn      newUserClient(task_t owningTask, void *securityID,
                                        UInt32 type,
                                        IOUserClient **handler) APPLE_KEXT_OVERRIDE;

    // IONetworkController (via IOEthernetController)
    virtual IOReturn      enable(IONetworkInterface *netif) APPLE_KEXT_OVERRIDE;
    virtual IOReturn      disable(IONetworkInterface *netif) APPLE_KEXT_OVERRIDE;
    virtual UInt32        outputPacket(mbuf_t m, void *param) APPLE_KEXT_OVERRIDE;
    virtual IOOutputQueue *createOutputQueue() APPLE_KEXT_OVERRIDE;
    virtual IOReturn      getHardwareAddress(IOEthernetAddress *addr) APPLE_KEXT_OVERRIDE;
    virtual IOReturn      setHardwareAddress(const IOEthernetAddress *addr) APPLE_KEXT_OVERRIDE;
    virtual IOReturn      setMulticastMode(bool active) APPLE_KEXT_OVERRIDE;
    virtual IOReturn      setPromiscuousMode(bool active) APPLE_KEXT_OVERRIDE;
    virtual IOReturn      setMulticastList(IOEthernetAddress *addrs, UInt32 count) APPLE_KEXT_OVERRIDE;
    virtual IOReturn      getPacketFilters(UInt32 *filters) const APPLE_KEXT_OVERRIDE;
    virtual IOReturn      selectMedium(const IONetworkMedium *medium) APPLE_KEXT_OVERRIDE;
    virtual bool          createWorkLoop() APPLE_KEXT_OVERRIDE;
    virtual IOWorkLoop *  getWorkLoop() const APPLE_KEXT_OVERRIDE;

    // Accessors for UserClient
    void                  fillStatus(RTL8192EEStatus *s);
    void                  fillDebug(RTL8192EEDebug *d);
    bool                  copyMac(UInt8 out6[6]);
    // Lab access (v0.9.9): live register I/O + TX parameter overrides so
    // the RF fault can be found without a reload per experiment.
    IOReturn              regIo(UInt32 op, UInt32 space, UInt32 addr,
                                UInt32 value, UInt32 *out);
    void                  setTxKnobs(UInt32 macid, UInt32 rate, UInt32 rateId,
                                     SInt32 txpause, SInt32 txoff);
    void                  setLoopback(UInt32 mode);
    // v0.10: data path + channel sweep.
    bool                  sweepChannels(UInt32 dwellMs);
    void                  setDataLink(bool up);
    // Staged data-path bring-up: 0 = assoc only, 1 = RX delivery,
    // 2 = full (link up + RX + TX). Default 0 until each stage is proven.
    void                  setDataMode(UInt32 mode);
    // v0.10.16 one-shot diagnostic: program the link-up registers, send one
    // 88-byte IPv6-multicast data frame on the MGNT ring, then restore them.
    // The BSD link is never brought up and no mbuf/output queue is involved.
    IOReturn              labProbe(UInt32 mode);
    IOReturn              labProbeLinked(UInt32 mode);
    bool                  copyScan(RTL8192EEScan *out);
    void                  copyConnect(RTL8192EEConnect *out);
    IOReturn              reinitHardware();

private:
    // PCI / MMIO
    bool                  pciInit();
    void                  pciRelease();
    UInt8                 regRead8(UInt32 off);
    UInt16                regRead16(UInt32 off);
    UInt32                regRead32(UInt32 off);
    void                  regWrite8(UInt32 off, UInt8 val);
    void                  regWrite16(UInt32 off, UInt16 val);
    void                  regWrite32(UInt32 off, UInt32 val);

    // Bring-up steps
    bool                  chipPowerOn();
    void                  chipReset();
    UInt16                readChipVersion();
    bool                  readMacAddress();
    bool                  readMacFromEfuse();
    void                  programMacAddress(const UInt8 mac6[6]);
    void                  efusePower(bool on);
    bool                  efuseReadPhysical(UInt16 addr, UInt8 *out);
    bool                  efuseReadSection(UInt8 section, UInt8 out8[8]);
    bool                  isValidEthernetAddress(const UInt8 *a);
    void                  makeLocalMacFallback();

    // Firmware (ported from Linux rtl8192ee/fw.c)
    bool                  downloadFirmware();
    void                  firmwareSelfReset();
    void                  enableFwDownload(bool enable);
    bool                  fwPageWrite(UInt32 page, const UInt8 *buf, UInt32 size);
    bool                  fwFreeToGo();
    static void           fillDummy(UInt8 *buf, UInt32 *size);

    // MAC bring-up, v0.3 (ported from _rtl92ee_llt_table_init +
    // _rtl92ee_hw_configure; RCR forced to 0 = accept nothing yet)
    bool                  lltInit();
    void                  hwConfigureMac();

    // RF bring-up, v0.5 (BB/RF serial + minimal radio-on from Linux
    // rtl92ee_phy_bb_config prologue + rtl92ee_hw_init tail)
    bool                  rfEnable();
    UInt32                bbRead(UInt32 off, UInt32 mask);
    void                  bbWrite(UInt32 off, UInt32 mask, UInt32 data);
    UInt32                rfSerialRead(int path, UInt32 offset);
    void                  rfSerialWrite(int path, UInt32 offset, UInt32 data);
    UInt32                rfRead(int path, UInt32 addr, UInt32 mask);
    void                  rfWrite(int path, UInt32 addr, UInt32 mask, UInt32 data);
    static UInt32         bitShift(UInt32 mask);
    void                  rfFinishRadio();
    void                  setChannel(UInt32 ch);

    // Table-driven PHY bring-up, v0.6 (data in RTL8192EE_tables_gen.h)
    bool                  macTables();
    bool                  bbTables();
    bool                  rfTables();
    void                  cfgBbReg(UInt32 addr, UInt32 data);
    void                  cfgRfReg(int path, UInt32 addr, UInt32 data);
    static bool           checkTableCondition(UInt32 cond);
    void                  applyBbArray(const UInt32 *a, unsigned nPairs,
                                       const char *name);
    void                  applyRfArray(int path, const UInt32 *a,
                                       unsigned nPairs, const char *name);

    // DMA rings (allocated + адрес programmed, DMA kept disabled until v0.3)
    bool                  allocDmaRings();
    void                  freeDmaRings();
    bool                  allocTxMgmtRings();
    void                  freeTxMgmtRings();
    bool                  allocTxDataRings();
    void                  freeTxDataRings();
    bool                  sendH2C(UInt8 elementId, UInt32 len,
                                  const UInt8 *data);
    void                  setFwPowerModeActive();
    void                  setFwMediaStatus(bool connected);
    IOReturn              txDataFrame(const UInt8 *frame, UInt32 len);
    void                  handleDataFrame(const UInt8 *mpdu, UInt32 len,
                                          bool decrypted, bool icvErr);
    void                  programDescriptorAddresses();
    void                  resetTxRingState();
    void                  maskInterrupts();
    IOReturn              sendProbeRequest();
    IOReturn              labSendArp(UInt32 targetIp, UInt32 sourceIp, UInt32 qsel,
                                     UInt32 protect, UInt32 unicast, UInt32 qos,
                                     UInt32 ring);
    IOReturn              labSendDhcp(UInt32 qsel);
    IOReturn              txMgmtFrame(const UInt8 *frame, UInt32 len, bool unicast);
    IOReturn              txMgmtFrameQ(const UInt8 *frame, UInt32 len, bool unicast,
                                       UInt8 qsel);
    IOReturn              connectSsid(const char *ssid, UInt8 ssidLen,
                                      UInt32 *aidOut);
    IOReturn              connectSsidWpa2(const char *ssid, UInt8 ssidLen,
                                          const char *passphrase,
                                          UInt8 passLen, UInt32 *aidOut);
    IOReturn              connectSsidInternal(const char *ssid, UInt8 ssidLen,
                                              const char *passphrase,
                                              UInt8 passLen, UInt32 *aidOut);
    static void           txDescRMW(volatile UInt32 *d, unsigned idx, UInt32 mask, UInt32 val);

    // WPA2-PSK supplicant (RTL8192EE_wpa.cpp)
    void                  clearKeys();
    void                  clearWpaState();
    void                  enableHwSecurity();
    void                  camWriteEntry(UInt32 entry, const UInt8 mac[6],
                                        const UInt8 *key, UInt32 keyLen,
                                        UInt16 config);
    void                  installPairwiseKey();
    void                  installGroupKey();
    bool                  derivePmk(const char *passphrase, UInt8 passLen,
                                    const UInt8 *ssid, UInt8 ssidLen);
    bool                  derivePtk();
    bool                  verifyEapolMic(const UInt8 *eapol, UInt32 len);
    bool                  sendEapolKey(UInt16 keyInfo, UInt64 replay,
                                      const UInt8 *nonce,
                                      const UInt8 *keyData, UInt16 keyDataLen);
    bool                  sendEapolFrame(const UInt8 *eapol, UInt32 len);
    void                  handleEapolFrame(const UInt8 *eapol, UInt32 len);
    bool                  rsnIeSupportsCcmpPsk(const UInt8 *ie, UInt32 len,
                                               bool *groupCcmp);
    UInt32                buildRsnIe(UInt8 *out, UInt32 maxLen);

    // Interrupts (registered, masked until enable())
    bool                  createInterruptSource();
    void                  destroyInterruptSource();
    void                  enableInterrupts();
    static void           interruptAction(OSObject *owner,
                                          IOInterruptEventSource *sender,
                                          int count);
    void                  handleInterrupt();
    void                  drainRx();
    void                  drainRxForensic(UInt32 idx, UInt32 w0);
    void                  parseRxBuffer(UInt32 idx);
    void                  noteBss(const UInt8 *bssid, const UInt8 *ssid,
                                  UInt8 ssidLen, UInt32 channel, UInt16 cap,
                                  const UInt8 *rsnIe, UInt8 rsnLen);

    // v0.9.3: hardware lifecycle (quiesce on unload, deterministic re-init)
    void                  hwQuiesce();
    bool                  hwBringUp();
    void                  resetRxRing();
    void                  resyncRxRing();

    // Net interface
    bool                  publishOurMediumDictionary();
    bool                  attachNetInterface();

#ifdef RTL8192EE_NATIVE
public:
    // --- IO80211Controller native path (macOS 26 / Tahoe) --------------
    virtual bool     isCommandProhibited(int command) APPLE_KEXT_OVERRIDE;
    virtual SInt32   handleCardSpecific(IO80211SkywalkInterface *iface,
                                        unsigned long cmd, void *data,
                                        bool set) APPLE_KEXT_OVERRIDE;
    virtual SInt32   enableFeature(IO80211FeatureCode code,
                                   void *data) APPLE_KEXT_OVERRIDE;
    virtual IOReturn getDRIVER_VERSION(IO80211SkywalkInterface *iface,
                                       apple80211_version_data *data) APPLE_KEXT_OVERRIDE;
    virtual IOReturn getHARDWARE_VERSION(IO80211SkywalkInterface *iface,
                                         apple80211_version_data *data) APPLE_KEXT_OVERRIDE;
    virtual IOReturn getCARD_CAPABILITIES(IO80211SkywalkInterface *iface,
                                          apple80211_capability_data *data) APPLE_KEXT_OVERRIDE;
    virtual IOReturn getPOWER(IO80211SkywalkInterface *iface,
                              apple80211_power_data *data) APPLE_KEXT_OVERRIDE;
    virtual IOReturn setPOWER(IO80211SkywalkInterface *iface,
                              apple80211_power_data *data) APPLE_KEXT_OVERRIDE;
    virtual IOReturn getCOUNTRY_CODE(IO80211SkywalkInterface *iface,
                                     apple80211_country_code_data *data) APPLE_KEXT_OVERRIDE;
    virtual IOReturn setCOUNTRY_CODE(IO80211SkywalkInterface *iface,
                                     apple80211_country_code_data *data) APPLE_KEXT_OVERRIDE;
    virtual IOReturn setGET_DEBUG_INFO(IO80211SkywalkInterface *iface,
                                       apple80211_debug_command *data) APPLE_KEXT_OVERRIDE;
    virtual CCLogStream *getLogger() const APPLE_KEXT_OVERRIDE;
    // The macOS 26 WCL base calls commandSleep/commandWakeup/
    // enableAllInterrupts through getWorkLoop(); those slots only exist on
    // IO80211WorkQueue, so getWorkLoop() (declared above) returns that
    // object in the native build instead of a plain IOWorkLoop.
    virtual bool     createWorkQueue() APPLE_KEXT_OVERRIDE;
    virtual IO80211WorkQueue *getWorkQueue() const APPLE_KEXT_OVERRIDE;
    virtual CommonFaultReporter *getFaultReporterFromDriver() APPLE_KEXT_OVERRIDE;
    virtual bool     getLogPipes(CCPipe **logPipe, CCPipe **eventPipe,
                                 CCPipe **snapshotsPipe) APPLE_KEXT_OVERRIDE;
    virtual IONetworkInterface *createInterface() APPLE_KEXT_OVERRIDE;
    virtual bool     configureInterface(IONetworkInterface *netif) APPLE_KEXT_OVERRIDE;
    virtual IO80211SkywalkInterface *getPrimarySkywalkInterface() APPLE_KEXT_OVERRIDE;
    IOCommandGate *  getNativeGate() const { return fNativeGate; }

    // Native request helpers (RTL8192EEAirport.cpp).
    // RTL_NATIVE_STAGE (fixed at build time, see above) stops start() after
    // checkpoint N so a crash can be attributed without a readable panic log.
    // 13 = full bring-up, 0 = load-only.
    int              nativeStageLimit() const;
    bool             nativeInitLogs();
    bool             nativeCreateLogPipe();
    bool             nativeCreateDataPathPipe();
    bool             nativeCreateSnapshotReporter();
    void             nativeReleaseLogs();
    bool             nativeAttachSkywalk();
    void             nativeDetachSkywalk();
    IOReturn         nativeSetKey(const UInt8 *key, UInt32 keyLen, UInt32 index,
                                  bool pairwise, const UInt8 *rsc, UInt32 rscLen);
    void             nativeScanDone(bool ok);
    void             nativeAssocDone(bool ok);
    bool             nativeJoin(const UInt8 *ssid, UInt8 ssidLen,
                                const UInt8 *bssid, UInt32 channel);
    void             nativeLinkUp(bool up);
    void             nativePostLinkEvent(bool up, UInt32 reason);
    SInt32           nativeSetInterfaceEnable(bool enable);
    virtual IOReturn setPowerState(unsigned long powerStateOrdinal,
                                   IOService *device) APPLE_KEXT_OVERRIDE;
    bool             setPmk(const UInt8 *pmk);
    IOReturn         nativeWclJoin(const UInt8 *ssid, UInt8 ssidLen,
                                   const UInt8 *bssid, UInt32 channel,
                                   const UInt8 *rsnIe, UInt32 rsnLen);
    void             nativeWclScanComplete();
    void             beaconWatchdog();
    void             nativeWclJoinComplete(bool ok, UInt16 reason);
    void             nativePostDriverAvailable(bool ready);
    static void      nativeWclScanThread(void *arg);
    static void      nativeWclJoinThread(void *arg);
    static void      nativeScanThread(void *arg);
    static void      nativeJoinThread(void *arg);

    RTL8192EEAirportInterface *fAirIf;
    IOEthernetInterface       *fEthIf;
    IOCommandGate             *fNativeGate;
    IO80211WorkQueue          *fNativeWorkQueue;
    CCPipe                    *fNativeLogPipe;
    CCLogStream               *fNativeLogger;
    bool                       fNativeLogPipeStarted;
    CCPipe                    *fNativeDataPathPipe;
    bool                       fNativeDataPathPipeStarted;
    CCPipe                    *fNativeSnapshotsPipe;
    CCStream                  *fNativeFaultStream;
    CCFaultReporter           *fNativeCoreFaultReporter;
    IO80211FaultReporter      *fNativeFaultReporter;
    bool                       fNativeSnapshotsPipeStarted;
    bool                       fNativePower;
    // Stage 1: init() completed, start() must refuse. Set at the end of
    // init() instead of returning false there, because failing init() after
    // IO80211Controller::init() succeeded leaves the family's controller
    // behind and the later kmutil unload reboots the machine (0.12.6).
    bool                       fNativeStopBeforeStart;

    // Native station state (no in-kext supplicant: macOS owns 802.11i).
    UInt8                      fNativeSsid[33];
    UInt8                      fNativeSsidLen;
    UInt8                      fNativeBssid[6];
    UInt32                     fNativeChannel;
    SInt32                     fNativeRssi;
    bool                       fNativeAssociated;
    bool                       fNativeLinkUp;
    UInt32                     fNativeScanIndex;
    volatile bool              fNativeScanBusy;
    volatile bool              fNativeJoinBusy;
    bool                       fNativeJoinOk;
    bool                       fNativeKeyInstalled;

    // macOS 26 WCL control path.
    UInt8                      fNativePmk[32];
    UInt8                      fNativeRsnIe[257];
    UInt32                     fNativeRsnLen;
    UInt32                     fNativeAuthUpper;
    bool                       fNativePmkJoin;
    UInt8                      fWclBssInfo[0x844];
    UInt32                     fWclBssInfoLen;
    IOTimerEventSource        *fBeaconTimer;
    UInt32                     fApBeacons;
    UInt32                     fLastApBeacons;
    UInt32                     fBeaconIdle;

    friend class RTL8192EEAirportInterface;
#endif

    friend class RTL8192EEUserClient;
};

#endif /* RTL8192EE_H */
