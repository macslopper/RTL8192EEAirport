//
//  RTL8192EEAirport.cpp
//  Native macOS IO80211Family station path for the RTL8192EE (10EC:818B).
//
//  This file is only compiled into RTL8192EEAirport.kext
//  (-DRTL8192EE_NATIVE). The same hardware/MLME implementation in
//  RTL8192EE.cpp is shared with the validated Ethernet-mode kext; only the
//  service/control plane differs. The macOS 26 (Tahoe) IO80211 ABI used here
//  is declared by the reverse-engineered headers in native/include/Airport
//  (GPL-2.0, AirportItlwm project, qcwap/钟先耀). The implementation below
//  was written for this driver.
//
//  Design: macOS (airportd) owns scanning policy, 802.11i/RSNA, Keychain
//  storage, auto-join and roaming. This kext executes scan/join/key-install
//  requests and moves frames; it does not run its own supplicant.
//

#include "RTL8192EE.h"
#include "RTL8192EEAirportInterface.hpp"

#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IOLib.h>
#include <IOKit/IORegistryEntry.h>
#include <IOKit/network/IOEthernetInterface.h>
#include <IOKit/network/IOOutputQueue.h>
#include <IOKit/IOCommandGate.h>
#include <IOKit/IOTimerEventSource.h>
#include <kern/thread.h>
#include <kern/clock.h>
#include <net/if.h>
#include <string.h>

// ---------------------------------------------------------------------------
// Ethernet wrapper handed to the BSD stack.
//
// IO80211Family v2 keeps the BSD interface (enX) separate from the Skywalk
// interface used for control. This wrapper is what IONetworkController
// attaches/registers; the controller delivers RX mbufs through it exactly
// like the validated Ethernet path does.
// ---------------------------------------------------------------------------

class RTL8192EEAirportEthInterface : public IOEthernetInterface {
    OSDeclareDefaultStructors(RTL8192EEAirportEthInterface)

public:
    virtual bool initWithSkywalk(IONetworkController *controller,
                                 IO80211SkywalkInterface *skywalk);
    virtual void free() APPLE_KEXT_OVERRIDE;
    virtual IOReturn attachToDataLinkLayer(IOOptionBits options,
                                           void *parameter) APPLE_KEXT_OVERRIDE;
    virtual void detachFromDataLinkLayer(IOOptionBits options,
                                         void *parameter) APPLE_KEXT_OVERRIDE;
    virtual IOService *getProvider() const APPLE_KEXT_OVERRIDE;
    virtual bool setLinkState(IO80211LinkState state);

    static IOReturn prepareBSDAction(OSObject *owner, void *arg0,
                                     void *arg1, void *arg2, void *arg3);

    IO80211SkywalkInterface *fSkywalk;
    bool fIsAttach;
};

OSDefineMetaClassAndStructors(RTL8192EEAirportEthInterface, IOEthernetInterface);

bool RTL8192EEAirportEthInterface::initWithSkywalk(
        IONetworkController *controller, IO80211SkywalkInterface *skywalk) {
    if (!IOEthernetInterface::init(controller))
        return false;
    fSkywalk = skywalk;
    if (fSkywalk)
        fSkywalk->retain();
    fIsAttach = false;
    return true;
}

void RTL8192EEAirportEthInterface::free() {
    fIsAttach = false;
    OSSafeReleaseNULL(fSkywalk);
    IOEthernetInterface::free();
}

IOReturn RTL8192EEAirportEthInterface::attachToDataLinkLayer(
        IOOptionBits options, void *parameter) {
    // Subtype 3 is the native Wi-Fi/airport subtype. Without it the BSD
    // interface looks like generic Ethernet to System Settings.
    if (!setInterfaceSubType(3)) {
        IOLog("RTL8192EEAirport: setInterfaceSubType(3) failed\n");
        return kIOReturnNotReady;
    }

    IOReturn ret = IOEthernetInterface::attachToDataLinkLayer(options, parameter);
    if (ret != kIOReturnSuccess) {
        IOLog("RTL8192EEAirport: attachToDataLinkLayer failed 0x%x\n", ret);
        return ret;
    }
    if (!fSkywalk)
        return kIOReturnNotReady;

    // Publish the BSD identity on the skywalk interface so airportd links
    // the two objects and the UI shows the right enX name.
    UInt8 builtIn = 0;
    if (OSData *d = OSData::withBytes(&builtIn, sizeof(builtIn))) {
        fSkywalk->setProperty("built-in", d);
        d->release();
    }

    char infName[IFNAMSIZ];
    snprintf(infName, sizeof(infName), "%s%u",
             ifnet_name(getIfnet()), ifnet_unit(getIfnet()));
    fSkywalk->setProperty("IOInterfaceName", infName);
    fSkywalk->setProperty(kIOInterfaceUnit, ifnet_unit(getIfnet()), 8);
    fSkywalk->setProperty(kIOInterfaceNamePrefix, ifnet_name(getIfnet()));

    IOEthernetAddress addr;
    IOEthernetController *eth = OSDynamicCast(IOEthernetController, getController());
    if (eth && eth->getHardwareAddress(&addr) == kIOReturnSuccess)
        setProperty(kIOMACAddress, &addr, kIOEthernetAddressSize);

    // prepareBSDInterface() must run while the IO80211 work queue gate is
    // held, and off the workloop thread.
    RTL8192EE *rtl = OSDynamicCast(RTL8192EE, getController());
    IOCommandGate *gate = rtl ? rtl->getNativeGate() : nullptr;
    if (!gate && getController())
        gate = getController()->getCommandGate();
    IOReturn prep = gate
        ? gate->runAction(prepareBSDAction, this, nullptr, nullptr, nullptr)
        : fSkywalk->prepareBSDInterface(getIfnet(), 0);
    if (prep != kIOReturnSuccess) {
        IOLog("RTL8192EEAirport: prepareBSDInterface failed 0x%x\n", prep);
        IOEthernetInterface::detachFromDataLinkLayer(options, parameter);
        fIsAttach = false;
        return prep;
    }

    fIsAttach = true;
    fSkywalk->registerService();
    if (rtl && !rtl->fNativeDriverAnnounced && !rtl->fNativeStopping) {
        rtl->fNativeDriverAnnounced = true;
        rtl->nativePostDriverAvailable(true);
    }
    return kIOReturnSuccess;
}

void RTL8192EEAirportEthInterface::detachFromDataLinkLayer(
        IOOptionBits options, void *parameter) {
    IOEthernetInterface::detachFromDataLinkLayer(options, parameter);
    fIsAttach = false;
}

IOService *RTL8192EEAirportEthInterface::getProvider() const {
    // SkywalkFamily casts the provider to IOSkywalkNetworkInterface during
    // detach; report the skywalk object once the BSD link is attached.
    return fIsAttach ? fSkywalk : IOEthernetInterface::getProvider();
}

IOReturn RTL8192EEAirportEthInterface::prepareBSDAction(
        OSObject *, void *arg0, void *, void *, void *) {
    RTL8192EEAirportEthInterface *self =
        static_cast<RTL8192EEAirportEthInterface *>(arg0);
    if (!self || !self->fSkywalk || !self->getIfnet())
        return kIOReturnNotReady;
    return self->fSkywalk->prepareBSDInterface(self->getIfnet(), 0);
}

bool RTL8192EEAirportEthInterface::setLinkState(IO80211LinkState state) {
    ifnet_t ifp = getIfnet();
    if (!ifp)
        return false;
    if (state == kIO80211NetworkLinkUp) {
        ifnet_set_flags(ifp, ifnet_flags(ifp) | (IFF_UP | IFF_RUNNING),
                        (IFF_UP | IFF_RUNNING));
    } else {
        ifnet_set_flags(ifp, ifnet_flags(ifp) & ~(IFF_UP | IFF_RUNNING), 0);
    }
    return true;
}

// ---------------------------------------------------------------------------
// Skywalk/control interface.
// ---------------------------------------------------------------------------

#define super IO80211InfraProtocol
OSDefineMetaClassAndStructors(RTL8192EEAirportInterface, IO80211InfraProtocol);

bool RTL8192EEAirportInterface::init(IOService *provider) {
    if (!IO80211InfraInterface::init())
        return false;
    instance = OSDynamicCast(RTL8192EE, provider);
    if (!instance) {
        IOLog("RTL8192EEAirport: interface provider is not RTL8192EE\n");
        return false;
    }
    fOwnedNetRegInfo = nullptr;
    fOwnedEthRegInfo = nullptr;
    fScanReported = false;
    fLastJoinOk = false;
    fAuthLower = APPLE80211_AUTHTYPE_OPEN;
    fAuthUpper = APPLE80211_AUTHTYPE_NONE;
    fVoluntaryDisconnect = false;
    return true;
}

bool RTL8192EEAirportInterface::prepareRegistrationInfo() {
    IOSkywalkEthernetInterface::RegistrationInfo registInfo;
    memset(&registInfo, 0, sizeof(registInfo));
    if (!initRegistrationInfo(&registInfo, 1, sizeof(registInfo))) {
        IOLog("RTL8192EEAirport: initRegistrationInfo failed\n");
        return false;
    }
    if (!mExpansionData || !mExpansionData2) {
        IOLog("RTL8192EEAirport: skywalk expansion data missing\n");
        return false;
    }

    releaseRegistrationInfo();

    fOwnedNetRegInfo = (IOSkywalkNetworkInterface::RegistrationInfo *)IOMalloc(
        sizeof(IOSkywalkNetworkInterface::RegistrationInfo));
    fOwnedEthRegInfo = (IOSkywalkEthernetInterface::RegistrationInfo *)IOMalloc(
        sizeof(IOSkywalkEthernetInterface::RegistrationInfo));
    if (!fOwnedNetRegInfo || !fOwnedEthRegInfo) {
        IOLog("RTL8192EEAirport: registration info alloc failed\n");
        releaseRegistrationInfo();
        return false;
    }
    memcpy(fOwnedNetRegInfo, &registInfo, sizeof(registInfo));
    memcpy(fOwnedEthRegInfo, &registInfo, sizeof(registInfo));
    mExpansionData->fRegistrationInfo = fOwnedNetRegInfo;
    mExpansionData2->fRegistrationInfo = fOwnedEthRegInfo;
    return true;
}

void RTL8192EEAirportInterface::releaseRegistrationInfo() {
    // IOSkywalkNetworkInterface::deregisterNetworkInterface() and
    // IOSkywalkEthernetInterface::free() free fRegistrationInfo via
    // kfree_type(), which panics on macOS 26 if given an IOMalloc() buffer.
    // Clear both expansion pointers and IOFree our allocations before the
    // superclass teardown sees them.
    if (fOwnedNetRegInfo) {
        if (mExpansionData && mExpansionData->fRegistrationInfo == fOwnedNetRegInfo)
            mExpansionData->fRegistrationInfo = nullptr;
        IOFree(fOwnedNetRegInfo, sizeof(*fOwnedNetRegInfo));
        fOwnedNetRegInfo = nullptr;
    }
    if (fOwnedEthRegInfo) {
        if (mExpansionData2 && mExpansionData2->fRegistrationInfo == fOwnedEthRegInfo)
            mExpansionData2->fRegistrationInfo = nullptr;
        IOFree(fOwnedEthRegInfo, sizeof(*fOwnedEthRegInfo));
        fOwnedEthRegInfo = nullptr;
    }
}

void RTL8192EEAirportInterface::stop(IOService *provider) {
    releaseRegistrationInfo();
    super::stop(provider);
    instance = nullptr;
}

void RTL8192EEAirportInterface::free() {
    releaseRegistrationInfo();
    instance = nullptr;
    super::free();
}

IOReturn RTL8192EEAirportInterface::getSSID(apple80211_ssid_data *sd) {
    if (!sd)
        return kIOReturnBadArgument;
    memset(sd, 0, sizeof(*sd));
    sd->version = APPLE80211_VERSION;
    if (instance && instance->fNativeAssociated) {
        UInt8 len = instance->fNativeSsidLen;
        if (len > APPLE80211_MAX_SSID_LEN)
            len = APPLE80211_MAX_SSID_LEN;
        memcpy(sd->ssid_bytes, instance->fNativeSsid, len);
        sd->ssid_len = len;
    }
    return kIOReturnSuccess;
}

IOReturn RTL8192EEAirportInterface::getAUTH_TYPE(apple80211_authtype_data *ad) {
    if (!ad)
        return kIOReturnBadArgument;
    memset(ad, 0, sizeof(*ad));
    ad->version = APPLE80211_VERSION;
    ad->authtype_lower = fAuthLower;
    ad->authtype_upper = fAuthUpper;
    return kIOReturnSuccess;
}

IOReturn RTL8192EEAirportInterface::getCHANNEL(apple80211_channel_data *cd) {
    if (!cd)
        return kIOReturnBadArgument;
    memset(cd, 0, sizeof(*cd));
    cd->version = APPLE80211_VERSION;
    cd->channel.version = APPLE80211_VERSION;
    cd->channel.channel = instance ? instance->fNativeChannel : 0;
    cd->channel.flags = APPLE80211_C_FLAG_2GHZ | APPLE80211_C_FLAG_20MHZ |
                        APPLE80211_C_FLAG_ACTIVE;
    return kIOReturnSuccess;
}

IOReturn RTL8192EEAirportInterface::getBSSID(apple80211_bssid_data *bd) {
    if (!bd)
        return kIOReturnBadArgument;
    memset(bd, 0, sizeof(*bd));
    bd->version = APPLE80211_VERSION;
    if (instance)
        memcpy(bd->bssid.octet, instance->fNativeBssid, 6);
    return kIOReturnSuccess;
}

IOReturn RTL8192EEAirportInterface::getSTATE(apple80211_state_data *sd) {
    if (!sd)
        return kIOReturnBadArgument;
    sd->version = APPLE80211_VERSION;
    sd->state = (instance && instance->fNativeAssociated)
                    ? APPLE80211_S_RUN : APPLE80211_S_INIT;
    return kIOReturnSuccess;
}

IOReturn RTL8192EEAirportInterface::getPHY_MODE(apple80211_phymode_data *pd) {
    if (!pd)
        return kIOReturnBadArgument;
    memset(pd, 0, sizeof(*pd));
    pd->version = APPLE80211_VERSION;
    pd->phy_mode = APPLE80211_MODE_11B | APPLE80211_MODE_11G |
                   APPLE80211_MODE_11N;
    pd->active_phy_mode = APPLE80211_MODE_11N;
    return kIOReturnSuccess;
}

IOReturn RTL8192EEAirportInterface::getOP_MODE(apple80211_opmode_data *od) {
    if (!od)
        return kIOReturnBadArgument;
    od->version = APPLE80211_VERSION;
    od->op_mode = (instance && instance->fNativeAssociated)
                      ? APPLE80211_M_STA
                      : APPLE80211_M_NONE;
    return kIOReturnSuccess;
}

IOReturn RTL8192EEAirportInterface::getRSSI(apple80211_rssi_data *rd) {
    if (!rd)
        return kIOReturnBadArgument;
    memset(rd, 0, sizeof(*rd));
    rd->version = APPLE80211_VERSION;
    rd->num_radios = 1;
    rd->rssi_unit = APPLE80211_UNIT_DBM;
    rd->rssi[0] = instance ? instance->fNativeRssi : -95;
    rd->aggregate_rssi = rd->rssi[0];
    rd->rssi_ext[0] = rd->rssi[0];
    rd->aggregate_rssi_ext = rd->rssi[0];
    return kIOReturnSuccess;
}

IOReturn RTL8192EEAirportInterface::getNOISE(apple80211_noise_data *nd) {
    if (!nd)
        return kIOReturnBadArgument;
    memset(nd, 0, sizeof(*nd));
    nd->version = APPLE80211_VERSION;
    nd->num_radios = 1;
    nd->noise[0] = -95;
    nd->aggregate_noise = -95;
    return kIOReturnSuccess;
}

IOReturn RTL8192EEAirportInterface::getTXPOWER(apple80211_txpower_data *td) {
    if (!td)
        return kIOReturnBadArgument;
    memset(td, 0, sizeof(*td));
    td->version = APPLE80211_VERSION;
    td->txpower_unit = APPLE80211_UNIT_DBM;
    td->txpower = 20;
    return kIOReturnSuccess;
}

IOReturn RTL8192EEAirportInterface::getPOWERSAVE(
        apple80211_powersave_data *pd) {
    if (!pd)
        return kIOReturnBadArgument;
    pd->version = APPLE80211_VERSION;
    pd->powersave_level = 0;
    return kIOReturnSuccess;
}

IOReturn RTL8192EEAirportInterface::getRATE(apple80211_rate_data *rd) {
    if (!rd)
        return kIOReturnBadArgument;
    memset(rd, 0, sizeof(*rd));
    rd->version = APPLE80211_VERSION;
    rd->num_radios = 1;
    rd->rate[0] = 144;   /* 2x2 MCS15, 20 MHz, long GI: informational */
    return kIOReturnSuccess;
}

IOReturn RTL8192EEAirportInterface::getSUPPORTED_CHANNELS(
        apple80211_sup_channel_data *sd) {
    if (!sd)
        return kIOReturnBadArgument;
    memset(sd, 0, sizeof(*sd));
    sd->version = APPLE80211_VERSION;
    for (UInt32 ch = 1; ch <= 13 && ch <= APPLE80211_MAX_CHANNELS; ch++) {
        sd->supported_channels[sd->num_channels].version = APPLE80211_VERSION;
        sd->supported_channels[sd->num_channels].channel = ch;
        sd->supported_channels[sd->num_channels].flags =
            APPLE80211_C_FLAG_2GHZ | APPLE80211_C_FLAG_20MHZ |
            APPLE80211_C_FLAG_ACTIVE;
        sd->num_channels++;
    }
    return kIOReturnSuccess;
}

IOReturn RTL8192EEAirportInterface::getLOCALE(apple80211_locale_data *ld) {
    if (!ld)
        return kIOReturnBadArgument;
    ld->version = APPLE80211_VERSION;
    ld->locale = 0;   /* FCC */
    return kIOReturnSuccess;
}

IOReturn RTL8192EEAirportInterface::getDEAUTH(apple80211_deauth_data *dd) {
    if (!dd)
        return kIOReturnBadArgument;
    memset(dd, 0, sizeof(*dd));
    dd->version = APPLE80211_VERSION;
    return kIOReturnSuccess;
}

IOReturn RTL8192EEAirportInterface::getRATE_SET(
        apple80211_rate_set_data *rs) {
    if (!rs)
        return kIOReturnBadArgument;
    memset(rs, 0, sizeof(*rs));
    rs->version = APPLE80211_VERSION;
    static const UInt32 mbps[] = { 1, 2, 5, 6, 9, 11, 12, 18, 24, 36, 48, 54,
                                   65, 130, 144 };
    for (UInt32 i = 0; i < sizeof(mbps)/sizeof(mbps[0]) &&
                       rs->num_rates < APPLE80211_MAX_RATES; i++) {
        rs->rates[rs->num_rates].version = APPLE80211_VERSION;
        rs->rates[rs->num_rates].rate = mbps[i];
        rs->rates[rs->num_rates].flags = 0;
        rs->num_rates++;
    }
    return kIOReturnSuccess;
}

IOReturn RTL8192EEAirportInterface::getRSN_IE(apple80211_rsn_ie_data *rd) {
    if (!rd)
        return kIOReturnBadArgument;
    memset(rd, 0, sizeof(*rd));
    rd->version = APPLE80211_VERSION;
    if (instance && instance->fAssocRsnLen > 0) {
        rd->len = instance->fAssocRsnLen;
        memcpy(rd->ie, instance->fAssocRsnIe, instance->fAssocRsnLen);
        return kIOReturnSuccess;
    }
    return kIOReturnNotFound;
}

IOReturn RTL8192EEAirportInterface::getAP_IE_LIST(apple80211_ap_ie_data *ap) {
    if (!ap)
        return kIOReturnBadArgument;
    memset(ap, 0, sizeof(*ap));
    ap->version = APPLE80211_VERSION;
    return kIOReturnSuccess;
}

IOReturn RTL8192EEAirportInterface::getASSOCIATION_STATUS(
        apple80211_assoc_status_data *as) {
    if (!as)
        return kIOReturnBadArgument;
    as->version = APPLE80211_VERSION;
    as->status = (instance && instance->fNativeAssociated) ? 0 :
                 APPLE80211_RESULT_UNAVAILABLE;
    return kIOReturnSuccess;
}

IOReturn RTL8192EEAirportInterface::getMCS(apple80211_mcs_data *md) {
    if (!md)
        return kIOReturnBadArgument;
    md->version = APPLE80211_VERSION;
    md->index = 15;
    return kIOReturnSuccess;
}

IOReturn RTL8192EEAirportInterface::getMCS_INDEX_SET(
        apple80211_mcs_index_set_data *ms) {
    if (!ms)
        return kIOReturnBadArgument;
    memset(ms, 0, sizeof(*ms));
    ms->version = APPLE80211_VERSION;
    /* MCS 0-15 for each of two spatial streams. */
    for (UInt32 i = 0; i < 16; i++)
        ms->mcs_set_map[i / 8] |= (UInt8)(1U << (i % 8));
    return kIOReturnSuccess;
}

IOReturn RTL8192EEAirportInterface::getVHT_MCS_INDEX_SET(
        apple80211_vht_mcs_index_set_data *v) {
    if (!v)
        return kIOReturnBadArgument;
    memset(v, 0, sizeof(*v));
    v->version = APPLE80211_VERSION;
    return kIOReturnUnsupported;
}

IOReturn RTL8192EEAirportInterface::getMCS_VHT(apple80211_mcs_vht_data *m) {
    if (!m)
        return kIOReturnBadArgument;
    memset(m, 0, sizeof(*m));
    m->version = APPLE80211_VERSION;
    return kIOReturnUnsupported;
}

IOReturn RTL8192EEAirportInterface::getNSS(apple80211_nss_data *n) {
    if (!n)
        return kIOReturnBadArgument;
    n->version = APPLE80211_VERSION;
    n->nss = 2;
    return kIOReturnSuccess;
}

IOReturn RTL8192EEAirportInterface::getHW_ADDR(
        apple80211_hw_mac_address *data) {
    // WCLConfigManager::loadHwMacAddr() issues APPLE80211_IOC_HW_ADDR with a
    // 12-byte buffer: u32 version, 6-byte MAC, 2 bytes pad.
    struct WclHwMacAddress {
        uint32_t version;
        uint8_t  mac[6];
        uint16_t pad;
    } __attribute__((packed));
    static_assert(sizeof(WclHwMacAddress) == 0xc, "WCL HW_ADDR ABI");

    if (!instance || !data)
        return kIOReturnBadArgument;
    const UInt8 *src = instance->fNativeHwMacAddr.bytes;
    if (!(src[0] | src[1] | src[2] | src[3] | src[4] | src[5]))
        src = instance->fMacAddr.bytes;
    if (!(src[0] | src[1] | src[2] | src[3] | src[4] | src[5]))
        return kIOReturnNotReady;
    WclHwMacAddress out;
    memset(&out, 0, sizeof(out));
    out.version = APPLE80211_VERSION;
    memcpy(out.mac, src, 6);
    memcpy(data, &out, sizeof(out));
    return kIOReturnSuccess;
}

IOReturn RTL8192EEAirportInterface::setMacAddress(mloAddrArray &addrs) {
    // IO80211MacAddressAgent hands over an mloAddrArray whose first six bytes
    // are the primary (private or hardware) station address. Failing here
    // aborts APPLE80211_IOC_ASSOCIATE before setWCL_ASSOCIATE is reached.
    if (!instance || instance->fNativeStopping)
        return kIOReturnNotReady;
    const UInt8 *mac = reinterpret_cast<const UInt8 *>(&addrs);
    if ((mac[0] & 1) || !(mac[0] | mac[1] | mac[2] | mac[3] | mac[4] | mac[5]))
        return kIOReturnBadArgument;

    if (instance->fRegs)
        instance->programMacAddress(mac);
    else
        memcpy(instance->fMacAddr.bytes, mac, 6);

    if (instance->fEthIf) {
        if (OSData *d = OSData::withBytes(mac, 6)) {
            instance->fEthIf->setProperty(kIOMACAddress, d);
            d->release();
        }
        if (ifnet_t ifp = instance->fEthIf->getIfnet())
            ifnet_set_lladdr(ifp, mac, 6);
    }
    IOLog("RTL8192EEAirport: setMacAddress %02x:%02x:%02x:%02x:%02x:%02x\n",
          mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    return kIOReturnSuccess;
}

IOReturn RTL8192EEAirportInterface::enable(unsigned int) {
    if (!instance)
        return kIOReturnNotReady;
    // airportd brings the interface up before its first scan. Run the same
    // hardware/output-queue enable as the Ethernet path so fEnabled, the
    // output queue and the RX filter are ready.
    instance->fNativePower = true;
    if (instance->fNetIf)
        instance->enable(instance->fNetIf);
    return kIOReturnSuccess;
}

IOReturn RTL8192EEAirportInterface::disable(unsigned int) {
    if (!instance)
        return kIOReturnNotReady;
    instance->fNativePower = false;
    if (instance->fNetIf)
        instance->disable(instance->fNetIf);
    instance->nativeLinkUp(false);
    return kIOReturnSuccess;
}

SInt32 RTL8192EEAirportInterface::setInterfaceEnable(bool enable) {
    if (!instance)
        return kIOReturnNotReady;
    return instance->nativeSetInterfaceEnable(enable);
}

IOReturn RTL8192EEAirportInterface::getCOLOCATED_NETWORK_SCOPE_ID(
        apple80211_colocated_network_scope_id *c) {
    if (!c)
        return kIOReturnBadArgument;
    memset(c, 0, sizeof(*c));
    c->version = APPLE80211_VERSION;
    return kIOReturnSuccess;
}

/* One cached BSS per call; airportd walks the list until NotFound. */
IOReturn RTL8192EEAirportInterface::getSCAN_RESULT(
        apple80211_scan_result *sr) {
    if (!sr || !instance)
        return kIOReturnBadArgument;
    // 2026-11-29 (live, tail.cur): airportd issues exactly ONE
    // APPLE80211_IOC_SCAN_RESULT pull, 1.3 ms after the request, while the
    // sweep still has ~1.6 s of per-channel dwell to run. Answering NotFound
    // there reads as "no networks found" and the pull is never retried, so a
    // scan that later cached 4 BSS still produced an empty Wi-Fi list.
    // Busy is the accurate transient: the scan is still running.
    if (instance->fNativeScanBusy)
        return kIOReturnBusy;
    RTL8192EEScan scan;
    memset(&scan, 0, sizeof(scan));
    if (!instance->copyScan(&scan))
        return kIOReturnNotFound;
    if (instance->fNativeScanIndex >= scan.count) {
        instance->fNativeScanIndex = 0;
        return kIOReturnNotFound;
    }
    RTL8192EEBss *b = &scan.bss[instance->fNativeScanIndex++];
    memset(sr, 0, sizeof(*sr));
    sr->version = APPLE80211_VERSION;
    sr->asr_channel.version = APPLE80211_VERSION;
    sr->asr_channel.channel = b->channel;
    sr->asr_channel.flags = APPLE80211_C_FLAG_2GHZ |
                            APPLE80211_C_FLAG_20MHZ |
                            APPLE80211_C_FLAG_ACTIVE;
    sr->asr_noise = -95;
    sr->asr_rssi = -55;
    sr->asr_snr = 40;
    sr->asr_beacon_int = 100;
    sr->asr_cap = APPLE80211_CAPINFO_ESS |
                  APPLE80211_CAPINFO_PRIVACY;
    memcpy(sr->asr_bssid, b->bssid, 6);
    sr->asr_ssid_len = b->ssidLen;
    memcpy(sr->asr_ssid, b->ssid, b->ssidLen > APPLE80211_MAX_SSID_LEN ?
           APPLE80211_MAX_SSID_LEN : b->ssidLen);
    sr->asr_age = b->count ? 10 : 1000;
    sr->asr_nrates = 4;
    sr->asr_rates[0] = 1;
    sr->asr_rates[1] = 11;
    sr->asr_rates[2] = 54;
    sr->asr_rates[3] = 144;
    return kIOReturnSuccess;
}

IOReturn RTL8192EEAirportInterface::getCURRENT_NETWORK(
        apple80211_scan_result *sr) {
    if (!sr || !instance)
        return kIOReturnBadArgument;
    if (!instance->fNativeAssociated)
        return kIOReturnNotFound;
    memset(sr, 0, sizeof(*sr));
    sr->version = APPLE80211_VERSION;
    sr->asr_channel.version = APPLE80211_VERSION;
    sr->asr_channel.channel = instance->fNativeChannel;
    sr->asr_channel.flags = APPLE80211_C_FLAG_2GHZ |
                            APPLE80211_C_FLAG_20MHZ |
                            APPLE80211_C_FLAG_ACTIVE;
    sr->asr_noise = -95;
    sr->asr_rssi = (int16_t)instance->fNativeRssi;
    sr->asr_snr = 40;
    sr->asr_beacon_int = 100;
    sr->asr_cap = APPLE80211_CAPINFO_ESS |
                  (instance->fNativeKeyInstalled ? APPLE80211_CAPINFO_PRIVACY : 0);
    memcpy(sr->asr_bssid, instance->fNativeBssid, 6);
    sr->asr_ssid_len = instance->fNativeSsidLen;
    memcpy(sr->asr_ssid, instance->fNativeSsid, instance->fNativeSsidLen);
    return kIOReturnSuccess;
}

IOReturn RTL8192EEAirportInterface::getLINK_CHANGED_EVENT_DATA(
        apple80211_link_changed_event_data *le) {
    if (!le)
        return kIOReturnBadArgument;
    memset(le, 0, sizeof(*le));
    le->isLinkDown = !(instance && instance->fNativeLinkUp);
    le->rssi = instance ? (UInt32)instance->fNativeRssi : 0;
    le->snr = 40;
    le->nf = 95;
    le->voluntary = fVoluntaryDisconnect;
    le->reason = 0;
    return kIOReturnSuccess;
}

// --- setters ---------------------------------------------------------------

IOReturn RTL8192EEAirportInterface::setAUTH_TYPE(apple80211_authtype_data *ad) {
    if (!ad)
        return kIOReturnBadArgument;
    fAuthLower = ad->authtype_lower;
    fAuthUpper = ad->authtype_upper;
    return kIOReturnSuccess;
}

IOReturn RTL8192EEAirportInterface::setCIPHER_KEY(apple80211_key *key) {
    if (!key || !instance)
        return kIOReturnBadArgument;
    bool pairwise = (key->key_flags & APPLE80211_KEY_FLAG_UNICAST) != 0;
    bool group = (key->key_flags & APPLE80211_KEY_FLAG_MULTICAST) != 0;
    if (!pairwise && !group)
        pairwise = (key->key_index == 4);
    return instance->nativeSetKey(key->key, key->key_len, key->key_index,
                                  pairwise, key->key_rsc, key->key_rsc_len);
}

IOReturn RTL8192EEAirportInterface::setSCAN_REQ(apple80211_scan_data *sd) {
    if (!instance || instance->fNativeStopping)
        return kIOReturnNotReady;
    if (instance->fNativeScanBusy)
        return kIOReturnBusy;
    instance->ensureNativeRxReady();
    instance->fNativeScanIndex = 0;
    instance->fNativeScanBusy = true;
    /* sweepChannels() blocks for the dwell time on each channel; run it off
       the control path so airportd's ioctl does not time out. */
    instance->retain();
    if (!IOCreateThread((IOThreadFunc)RTL8192EE::nativeScanThread,
                        instance)) {
        instance->release();
        instance->fNativeScanBusy = false;
        return kIOReturnNoResources;
    }
    (void)sd;
    return kIOReturnSuccess;
}

IOReturn RTL8192EEAirportInterface::setASSOCIATE(apple80211_assoc_data *ad) {
    if (!ad || !instance || instance->fNativeStopping)
        return kIOReturnBadArgument;
    if (instance->fNativeJoinBusy)
        return kIOReturnBusy;
    instance->ensureNativeRxReady();

    UInt8 ssid[32];
    UInt8 ssidLen = (UInt8)(ad->ad_ssid_len > 32 ? 32 : ad->ad_ssid_len);
    memcpy(ssid, ad->ad_ssid, ssidLen);

    UInt8 bssid[6];
    memcpy(bssid, ad->ad_bssid.octet, 6);

    /* The RSN IE requested by the OS is what makes the AP treat us as a
       WPA2 station. Keep it for the association request and for
       getRSN_IE. */
    if (ad->ad_rsn_ie_len > 0 &&
        ad->ad_rsn_ie_len <= sizeof(instance->fAssocRsnIe)) {
        instance->fAssocRsnLen = (UInt8)ad->ad_rsn_ie_len;
        memcpy(instance->fAssocRsnIe, ad->ad_rsn_ie, ad->ad_rsn_ie_len);
    }

    instance->ensureNativeRxReady();
    instance->fNativeJoinBusy = true;
    instance->fNativeAssociated = false;
    instance->fNativeKeyInstalled = false;
    instance->fNativeSsidLen = ssidLen;
    memcpy(instance->fNativeSsid, ssid, ssidLen);
    memcpy(instance->fNativeBssid, bssid, 6);
    instance->fNativeChannel = 1;

    instance->retain();
    if (!IOCreateThread((IOThreadFunc)RTL8192EE::nativeJoinThread,
                        instance)) {
        instance->release();
        instance->fNativeJoinBusy = false;
        return kIOReturnNoResources;
    }
    return kIOReturnSuccess;
}

IOReturn RTL8192EEAirportInterface::setDISASSOCIATE(
        apple80211_disassoc_data *dd) {
    (void)dd;
    if (!instance)
        return kIOReturnBadArgument;
    fVoluntaryDisconnect = true;
    instance->fNativeAssociated = false;
    instance->fNativeKeyInstalled = false;
    instance->fAssociated = false;
    instance->fDataMode = 0;
    instance->fWpa2Active = false;
    instance->clearKeys();
    instance->nativeLinkUp(false);
    return kIOReturnSuccess;
}

IOReturn RTL8192EEAirportInterface::setDEAUTH(apple80211_deauth_data *dd) {
    (void)dd;
    if (!instance)
        return kIOReturnBadArgument;
    instance->fNativeAssociated = false;
    instance->fNativeKeyInstalled = false;
    instance->fAssociated = false;
    instance->fDataMode = 0;
    instance->fWpa2Active = false;
    instance->clearKeys();
    instance->nativeLinkUp(false);
    return kIOReturnSuccess;
}

IOReturn RTL8192EEAirportInterface::setRSN_IE(apple80211_rsn_ie_data *rd) {
    if (!rd || !instance)
        return kIOReturnBadArgument;
    if (rd->len <= sizeof(instance->fAssocRsnIe)) {
        instance->fAssocRsnLen = (UInt8)rd->len;
        memcpy(instance->fAssocRsnIe, rd->ie, rd->len);
    }
    return kIOReturnSuccess;
}

IOReturn RTL8192EEAirportInterface::setSCANCACHE_CLEAR(void *arg) {
    (void)arg;
    if (instance)
        instance->fNativeScanIndex = 0;
    return kIOReturnSuccess;
}

// ---------------------------------------------------------------------------
// Controller: device/service methods.
// ---------------------------------------------------------------------------

bool RTL8192EE::isCommandProhibited(int command) {
    (void)command;
    return false;
}

SInt32 RTL8192EE::handleCardSpecific(IO80211SkywalkInterface *iface,
                                     unsigned long cmd, void *data, bool set) {
    (void)iface; (void)cmd; (void)data; (void)set;
    return kIOReturnUnsupported;
}

SInt32 RTL8192EE::enableFeature(IO80211FeatureCode code, void *data) {
    (void)code; (void)data;
    return kIOReturnSuccess;
}

IOReturn RTL8192EE::getDRIVER_VERSION(IO80211SkywalkInterface *iface,
                                      apple80211_version_data *data) {
    (void)iface;
    if (!data)
        return kIOReturnBadArgument;
    memset(data, 0, sizeof(*data));
    data->version = APPLE80211_VERSION;
    const char *v = "RTL8192EEAirport 1.0.0";
    data->string_len = (UInt16)strlen(v);
    if (data->string_len >= APPLE80211_MAX_VERSION_LEN)
        data->string_len = APPLE80211_MAX_VERSION_LEN - 1;
    memcpy(data->string, v, data->string_len);
    return kIOReturnSuccess;
}

IOReturn RTL8192EE::getHARDWARE_VERSION(IO80211SkywalkInterface *iface,
                                        apple80211_version_data *data) {
    (void)iface;
    if (!data)
        return kIOReturnBadArgument;
    memset(data, 0, sizeof(*data));
    data->version = APPLE80211_VERSION;
    const char *v = "RTL8192EE 802.11n 2x2";
    data->string_len = (UInt16)strlen(v);
    if (data->string_len >= APPLE80211_MAX_VERSION_LEN)
        data->string_len = APPLE80211_MAX_VERSION_LEN - 1;
    memcpy(data->string, v, data->string_len);
    return kIOReturnSuccess;
}

IOReturn RTL8192EE::getCARD_CAPABILITIES(IO80211SkywalkInterface *iface,
                                         apple80211_capability_data *data) {
    (void)iface;
    if (!data)
        return kIOReturnBadArgument;
    memset(data, 0, sizeof(*data));
    data->version = APPLE80211_VERSION;
    /* Bit N of capabilities[] is capability N. */
    data->capabilities[APPLE80211_CAP_AES_CCM / 8] |=
        (UInt8)(1U << (APPLE80211_CAP_AES_CCM % 8));
    data->capabilities[APPLE80211_CAP_WPA2 / 8] |=
        (UInt8)(1U << (APPLE80211_CAP_WPA2 % 8));
    data->capabilities[APPLE80211_CAP_WME / 8] |=
        (UInt8)(1U << (APPLE80211_CAP_WME % 8));
    data->capabilities[APPLE80211_CAP_SHORT_GI_20MHZ / 8] |=
        (UInt8)(1U << (APPLE80211_CAP_SHORT_GI_20MHZ % 8));
    data->capabilities[APPLE80211_CAP_TXPMGT / 8] |=
        (UInt8)(1U << (APPLE80211_CAP_TXPMGT % 8));
    /* Bit 46 (capabilities[5] & 0x40): IO80211.framework's Apple80211Scan
     * checks this bit before waiting on its APPLE80211_M_SCAN_DONE semaphore
     * for live scans. Without it, Apple80211Scan logs "No scan done event
     * monitored for live scan" and immediately calls getSCAN_RESULT while our
     * async WCL sweep is still running, failing every live scan with
     * 0xe0820445 (-528350139). */
    data->capabilities[APPLE80211_CAP_ASYNC_SCAN / 8] |=
        (UInt8)(1U << (APPLE80211_CAP_ASYNC_SCAN % 8));
    return kIOReturnSuccess;
}

IOReturn RTL8192EE::getPOWER(IO80211SkywalkInterface *iface,
                             apple80211_power_data *data) {
    (void)iface;
    if (!data)
        return kIOReturnBadArgument;
    memset(data, 0, sizeof(*data));
    data->version = APPLE80211_VERSION;
    data->num_radios = 1;
    data->power_state[0] = fNativePower ? 1 : 0;
    return kIOReturnSuccess;
}

IOReturn RTL8192EE::setPOWER(IO80211SkywalkInterface *iface,
                             apple80211_power_data *data) {
    (void)iface;
    if (!data || data->num_radios == 0)
        return kIOReturnBadArgument;
    fNativePower = data->power_state[0] != 0;
    if (fNativePower)
        ensureNativeRxReady();
    return kIOReturnSuccess;
}

void RTL8192EE::ensureNativeRxReady() {
    if (fNativeStopping || !fRegs || !fFirmwareLoaded)
        return;
    bool wasEnabled = fEnabled;
    fNativePower = true;
    fEnabled = true;
    if (!wasEnabled || (regRead32(REG_RCR) & RCR_ACCEPT_ALL) != RCR_ACCEPT_ALL) {
        regWrite32(REG_RCR, RCR_ACCEPT_ALL);
        if (IOOutputQueue *q = getOutputQueue())
            q->start();
        IOLog("RTL8192EEAirport: RX armed (RCR=0x%08x)\n", regRead32(REG_RCR));
    }
}

IOReturn RTL8192EE::getCOUNTRY_CODE(IO80211SkywalkInterface *iface,
                                    apple80211_country_code_data *data) {
    (void)iface;
    if (!data)
        return kIOReturnBadArgument;
    memset(data, 0, sizeof(*data));
    data->version = APPLE80211_VERSION;
    data->cc[0] = 'U';
    data->cc[1] = 'S';
    return kIOReturnSuccess;
}

IOReturn RTL8192EE::setCOUNTRY_CODE(IO80211SkywalkInterface *iface,
                                    apple80211_country_code_data *data) {
    (void)iface; (void)data;
    return kIOReturnSuccess;
}

IOReturn RTL8192EE::setGET_DEBUG_INFO(IO80211SkywalkInterface *iface,
                                      apple80211_debug_command *data) {
    (void)iface; (void)data;
    return kIOReturnSuccess;
}

IO80211SkywalkInterface *RTL8192EE::getPrimarySkywalkInterface() {
    return fAirIf;
}

CCLogStream *RTL8192EE::getLogger() const {
#ifdef RTL8192EE_NATIVE
    // 0.12.14 form: no trace in the getter (the 0.12.15 traces coincide with
    // every load-transaction death and are absent from the survivors).
#endif
    return fNativeLogger;
}

IO80211WorkQueue *RTL8192EE::getWorkQueue() const {
#ifdef RTL8192EE_NATIVE
    // 0.12.14 form: no trace in the getter.
#endif
    return fNativeWorkQueue;
}

bool RTL8192EE::getLogPipes(CCPipe **logPipe, CCPipe **eventPipe,
                            CCPipe **snapshotsPipe) {
    bool ret = false;
    if (logPipe) {
        *logPipe = fNativeLogPipe;
        ret = true;
    }
    if (eventPipe) {
        *eventPipe = fNativeDataPathPipe;
        ret = true;
    }
    if (snapshotsPipe) {
        *snapshotsPipe = fNativeSnapshotsPipe;
        ret = true;
    }
    // All three handles are only meaningful once every pipe exists.
    return ret && fNativeLogPipe && fNativeDataPathPipe && fNativeSnapshotsPipe;
}

// --- breadcrumbs and stage gate -----------------------------------------
// This machine keeps no panic log for a native load: the reset leaves no
// panic-full report and no aapl,panic-info. IOLog does reach the unified log
// (the Ethernet personality proves it on this same machine), but logd loses
// the last second before a hard reset. Both IOLog and kprintf do reach
// kern.msgbuf here; the 2026-11-03 11:47 load showed every breadcrumb twice,
bool RTL8192EE::nativeInitLogs() {
    // IO80211Controller::start() needs both getLogger() and getWorkQueue()
    // before it runs. Create fWorkLoop up front so CCPipe::startPipe() sees
    // a valid getWorkLoop().
    if (!fWorkLoop && !createWorkLoop()) {
        IOLog("RTL8192EEAirport: IOWorkLoop::workLoop failed\n");
        return false;
    }
    if (!fNativeWorkQueue)
        fNativeWorkQueue = IO80211WorkQueue::workQueue();
    if (!fNativeWorkQueue) {
        IOLog("RTL8192EEAirport: IO80211WorkQueue::workQueue failed\n");
        return false;
    }

    // Keep each CCPipeOptions/CCStreamOptions in its own small frame so no
    // single frame exceeds the 4 KB stack probe threshold (____chkstk_darwin).
    if (!nativeCreateLogPipe())
        return false;
    if (!nativeCreateDataPathPipe())
        return false;
    if (!nativeCreateSnapshotReporter())
        return false;

    return true;
}

bool RTL8192EE::nativeCreateLogPipe() {
    CCPipeOptions pipeOptions = {};
    pipeOptions.pipe_type = 0;
    pipeOptions.log_data_type = 1;
    pipeOptions.pipe_size = 0x200000;
    pipeOptions.min_log_size_notify = 0xccccc;
    pipeOptions.notify_threshold = 1000;
    strlcpy(pipeOptions.file_name, "RTL8192EE_Logs",
            sizeof(pipeOptions.file_name));
    snprintf(pipeOptions.name, sizeof(pipeOptions.name), "wlan%d", 0);
    strlcpy(pipeOptions.directory_name, "WiFi",
            sizeof(pipeOptions.directory_name));
    pipeOptions.pad9 = 0x1000000;
    pipeOptions.pad10 = 2;
    pipeOptions.file_options = 0;
    pipeOptions.log_policy = 0;

    fNativeLogPipe = CCPipe::withOwnerNameCapacity(
        this, "com.macslopper.RTL8192EEAirport", "DriverLogs", &pipeOptions);
    if (!fNativeLogPipe) {
        IOLog("RTL8192EEAirport: CCPipe create failed\n");
        return false;
    }
    fNativeLogPipeStarted = fNativeLogPipe->CCPipe::startPipe();
    if (!fNativeLogPipeStarted) {
        IOLog("RTL8192EEAirport: CCPipe startPipe failed\n");
        return false;
    }

    CCStreamOptions logOptions = {};
    CCStream *logger =
        CCStream::withPipeAndName(fNativeLogPipe, "RTL8192EE", &logOptions);
    fNativeLogger = OSDynamicCast(CCLogStream, logger);
    if (!fNativeLogger) {
        IOLog("RTL8192EEAirport: CCLogStream create failed\n");
        if (logger)
            logger->release();
        return false;
    }
    return true;
}

bool RTL8192EE::nativeCreateDataPathPipe() {
    // IO80211Family's corecapture glue asks the controller for log, event
    // and snapshot pipes through getLogPipes(). The reference driver
    // publishes all three; a missing event pipe leaves the data-path traces
    // unattached.
    CCPipeOptions dataOptions = {};
    dataOptions.pipe_type = 0;
    dataOptions.log_data_type = 0;
    dataOptions.pipe_size = 0x200000;
    dataOptions.min_log_size_notify = 0xccccc;
    dataOptions.notify_threshold = 1000;
    strlcpy(dataOptions.file_name, "AppleBCMWLAN_Datapath",
            sizeof(dataOptions.file_name));
    snprintf(dataOptions.name, sizeof(dataOptions.name), "wlan%d", 0);
    strlcpy(dataOptions.directory_name, "WiFi",
            sizeof(dataOptions.directory_name));
    dataOptions.pad9 = (UInt32)(0x202800000ULL >> 32);            /* HIGHER32 */
    dataOptions.pad10 = (UInt32)(0x202800000ULL & 0xffffffffULL); /* LOWER32 */
    dataOptions.file_options = 0;
    dataOptions.log_policy = 0;

    fNativeDataPathPipe = CCPipe::withOwnerNameCapacity(
        this, "com.macslopper.RTL8192EEAirport", "DatapathEvents",
        &dataOptions);
    if (!fNativeDataPathPipe) {
        IOLog("RTL8192EEAirport: data path pipe create failed\n");
        return false;
    }
    fNativeDataPathPipeStarted = fNativeDataPathPipe->CCPipe::startPipe();
    if (!fNativeDataPathPipeStarted) {
        IOLog("RTL8192EEAirport: data path pipe startPipe failed\n");
        return false;
    }
    return true;
}

bool RTL8192EE::nativeCreateSnapshotReporter() {
    // IO80211Controller::findAndAttachToFaultReporter() panics when
    // getFaultReporterFromDriver() returns null ("No ivars->_faultReporter").
    CCPipeOptions snapshotOptions = {};
    snapshotOptions.pipe_type = 0x200000001;
    snapshotOptions.log_data_type = 2;
    strlcpy(snapshotOptions.file_name, "StateSnapshots",
            sizeof(snapshotOptions.file_name));
    strlcpy(snapshotOptions.name, "0", sizeof(snapshotOptions.name));
    strlcpy(snapshotOptions.directory_name, "WiFi",
            sizeof(snapshotOptions.directory_name));
    snapshotOptions.pipe_size = 128;

    fNativeSnapshotsPipe = CCPipe::withOwnerNameCapacity(
        this, "com.macslopper.RTL8192EEAirport", "StateSnapshots",
        &snapshotOptions);
    if (!fNativeSnapshotsPipe) {
        IOLog("RTL8192EEAirport: snapshot pipe create failed\n");
        return false;
    }
    fNativeSnapshotsPipeStarted = fNativeSnapshotsPipe->CCPipe::startPipe();
    if (!fNativeSnapshotsPipeStarted) {
        IOLog("RTL8192EEAirport: snapshot pipe startPipe failed\n");
        return false;
    }

    CCStreamOptions faultOptions = {};
    faultOptions.stream_type = 1;
    faultOptions.console_level = 0xFFFFFFFFFFFFFFFFULL;
    fNativeFaultStream = CCStream::withPipeAndName(
        fNativeSnapshotsPipe, "FaultReporter", &faultOptions);
    CCDataStream *dataStream = OSDynamicCast(CCDataStream, fNativeFaultStream);
    if (!dataStream) {
        IOLog("RTL8192EEAirport: fault stream create failed\n");
        return false;
    }
    fNativeCoreFaultReporter = CCFaultReporter::withStreamWorkloop(
        dataStream, fNativeWorkQueue);
    if (!fNativeCoreFaultReporter) {
        IOLog("RTL8192EEAirport: CCFaultReporter create failed\n");
        return false;
    }
    fNativeFaultReporter =
        IO80211FaultReporter::allocWithParams(fNativeCoreFaultReporter);
    if (!OSDynamicCast(CommonFaultReporter, fNativeFaultReporter)) {
        IOLog("RTL8192EEAirport: IO80211FaultReporter create failed\n");
        return false;
    }
    return true;
}

void RTL8192EE::nativeReleaseLogs() {
    OSSafeReleaseNULL(fNativeFaultReporter);
    OSSafeReleaseNULL(fNativeCoreFaultReporter);
    OSSafeReleaseNULL(fNativeFaultStream);
    OSSafeReleaseNULL(fNativeLogger);
    if (fNativeSnapshotsPipeStarted && fNativeSnapshotsPipe) {
        fNativeSnapshotsPipe->CCPipe::stopPipe();
        fNativeSnapshotsPipeStarted = false;
    }
    if (fNativeLogPipeStarted && fNativeLogPipe) {
        fNativeLogPipe->CCPipe::stopPipe();
        fNativeLogPipeStarted = false;
    }
    if (fNativeDataPathPipeStarted && fNativeDataPathPipe) {
        fNativeDataPathPipe->CCPipe::stopPipe();
        fNativeDataPathPipeStarted = false;
    }
    OSSafeReleaseNULL(fNativeSnapshotsPipe);
    OSSafeReleaseNULL(fNativeDataPathPipe);
    OSSafeReleaseNULL(fNativeLogPipe);
    // fWorkLoop is a separate IOWorkLoop owned by the IONetworkController
    // layer; clear the global default work queue pointer if it still refers
    // to our queue before dropping the last reference.
    if (fWorkLoop == (IOWorkLoop *)fNativeWorkQueue)
        fWorkLoop = nullptr;
    if (fNativeWorkQueue &&
        IO80211WorkQueue::getDefaultWorkQueue() == fNativeWorkQueue) {
        IO80211WorkQueue::setDefaultWorkQueue(nullptr);
    }
    OSSafeReleaseNULL(fNativeWorkQueue);
}

CommonFaultReporter *RTL8192EE::getFaultReporterFromDriver() {
    return fNativeFaultReporter;
}

IOReturn RTL8192EE::setPowerState(unsigned long powerStateOrdinal,
                                 IOService *device) {
    IOReturn ret = IO80211Controller::setPowerState(powerStateOrdinal, device);
    // Ordinal 0 is sleep/off. Quiesce the MAC so the chip is not left
    // mid-DMA across a system sleep; re-run the full bring-up on wake and
    // tell airportd the driver is available again so it can auto-join.
    if (powerStateOrdinal == 0) {
        IOLog("RTL8192EEAirport: power state off, quiescing\n");
        fNativePower = false;
        nativeLinkUp(false);
        hwQuiesce();
    } else if (!fNativeStopping) {
        IOLog("RTL8192EEAirport: power state on, re-initialising\n");
        fNativePower = true;
        reinitHardware();
        ensureNativeRxReady();
        if (fNativeDriverAnnounced)
            nativePostDriverAvailable(true);
    }
    return ret;
}

SInt32 RTL8192EE::nativeSetInterfaceEnable(bool enable) {
    IOLog("RTL8192EEAirport: setInterfaceEnable(%d)\n", enable ? 1 : 0);
    if (fNativeStopping && enable)
        return kIOReturnNotReady;
    fNativePower = enable;
    fEnabled = enable;
    if (!enable) {
        nativeLinkUp(false);
        return kIOReturnSuccess;
    }
    ensureNativeRxReady();
    if (fNativeDriverAnnounced)
        nativePostDriverAvailable(true);
    return kIOReturnSuccess;
}

IONetworkInterface *RTL8192EE::createInterface() {
    RTL8192EEAirportEthInterface *nif = new RTL8192EEAirportEthInterface;
    if (!nif)
        return nullptr;
    if (!fAirIf || !nif->initWithSkywalk(this, fAirIf)) {
        nif->release();
        return nullptr;
    }
    return nif;
}

bool RTL8192EE::configureInterface(IONetworkInterface *netif) {
    if (!IO80211Controller::configureInterface(netif))
        return false;
    if (fMacAddr.bytes[0] || fMacAddr.bytes[1] || fMacAddr.bytes[2]) {
        if (OSData *d = OSData::withBytes(fMacAddr.bytes, 6)) {
            netif->setProperty(kIOMACAddress, d);
            d->release();
        }
    }
    return true;
}

// ---------------------------------------------------------------------------
// Controller: native attach/detach and request completion.
// ---------------------------------------------------------------------------

bool RTL8192EE::nativeAttachSkywalk() {
    fAirIf = new RTL8192EEAirportInterface;
    if (!fAirIf)
        return false;
    if (!fAirIf->init(this)) {
        IOLog("RTL8192EEAirport: interface init failed\n");
        fAirIf->release();
        fAirIf = nullptr;
        return false;
    }
    fAirIf->setInterfaceRole(1);
    fAirIf->setInterfaceId(1);

    if (!fAirIf->attach(this)) {
        IOLog("RTL8192EEAirport: skywalk attach failed\n");
        return false;
    }
    if (!attachInterface(fAirIf, this)) {
        IOLog("RTL8192EEAirport: IO80211 attachInterface failed\n");
        return false;
    }

    // The native personality advertises an 802.11 medium so IONetworkStack
    // and the Wi-Fi UI treat this as a wireless interface.
    {
        OSDictionary *dict = OSDictionary::withCapacity(1);
        IONetworkMedium *medium =
            IONetworkMedium::medium(kIOMediumIEEE80211, 144000000);
        if (dict && medium && IONetworkMedium::addMedium(dict, medium)) {
            if (IO80211Controller::publishMediumDictionary(dict))
                setSelectedMedium(medium);
        }
        if (medium)
            medium->release();
        if (dict)
            dict->release();
    }

    /* Creates the BSD-facing IOEthernetInterface through createInterface().
       Register it only after the skywalk start(), like the reference: the
       deferred attach then has valid registration info to hand to BSD. */
    if (!IONetworkController::attachInterface(&fNetIf, false)) {
        IOLog("RTL8192EEAirport: BSD attachInterface failed\n");
        return false;
    }
    fEthIf = OSDynamicCast(IOEthernetInterface, fNetIf);

    if (!fAirIf->prepareRegistrationInfo())
        return false;

    // Defer the BSD attach so we can finish wiring the registration info;
    // start() then triggers attachToDataLinkLayer() on our wrapper.
    fAirIf->deferBSDAttach(true);
    if (!fAirIf->start(this)) {
        IOLog("RTL8192EEAirport: skywalk start failed\n");
        return false;
    }

    setProperty("built-in", kOSBooleanTrue);
    setProperty("IONetworkRootType", "airport");
    if (fNetIf)
        fNetIf->registerService();
    setLinkStatus(kIONetworkLinkValid);

    // Beacon-loss watchdog on fNativeWorkQueue so lock acquisition order
    // stays strictly fNativeWorkQueue -> fWorkLoop (never reversed).
    fBeaconTimer = IOTimerEventSource::timerEventSource(
        this,
        OSMemberFunctionCast(IOTimerEventSource::Action, this,
                             &RTL8192EE::beaconWatchdog));
    if (fBeaconTimer && fNativeWorkQueue &&
        fNativeWorkQueue->addEventSource(fBeaconTimer) == kIOReturnSuccess) {
        fBeaconTimer->setTimeoutMS(2000);
    } else {
        IOLog("RTL8192EEAirport: beacon watchdog unavailable\n");
        if (fBeaconTimer) {
            fBeaconTimer->release();
            fBeaconTimer = nullptr;
        }
    }
    return true;
}

void RTL8192EE::nativeDetachSkywalk() {
    if (fBeaconTimer) {
        fBeaconTimer->cancelTimeout();
        if (fNativeWorkQueue)
            fNativeWorkQueue->removeEventSource(fBeaconTimer);
        else if (fWorkLoop)
            fWorkLoop->removeEventSource(fBeaconTimer);
        fBeaconTimer->release();
        fBeaconTimer = nullptr;
    }
    if (fNativeGate) {
        if (IO80211WorkQueue *wq = getWorkQueue())
            wq->removeEventSource(fNativeGate);
        fNativeGate->release();
        fNativeGate = nullptr;
    }
    // The BSD interface's getProvider() returns the skywalk object while
    // attached, so detach BSD first and only then release the skywalk.
    if (fNetIf) {
        IONetworkController::detachInterface(fNetIf, true);
        fNetIf->release();
        fNetIf = nullptr;
    }
    fEthIf = nullptr;
    if (fAirIf) {
        fAirIf->releaseRegistrationInfo();
        IO80211Controller::detachInterface(fAirIf, true);
        fAirIf->detach(this);
        fAirIf->release();
        fAirIf = nullptr;
    }
}

IOReturn RTL8192EE::nativeSetKey(const UInt8 *key, UInt32 keyLen,
                                 UInt32 index, bool pairwise,
                                 const UInt8 *rsc, UInt32 rscLen) {
    if (!fRegs || !key || keyLen != 16)
        return kIOReturnBadArgument;
    (void)rsc; (void)rscLen;

    if (pairwise) {
        UInt8 mac[6];
        memcpy(mac, fNativeBssid, 6);
        fTxPn = 0;
        camWriteEntry(CAM_PAIRWISE_KEY_POSITION, mac, key, keyLen,
                      (UInt16)(CAM_VALID | (CAM_AES << 2)));
        fKeysInstalled = true;
        fNativeKeyInstalled = true;
        IOLog("RTL8192EEAirport: PTK installed via IO80211\n");
    } else {
        UInt8 mac[6] = { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff };
        UInt8 idx = (UInt8)(index & 0x03);
        for (UInt8 j = 0; j < 4; j++) {
            if (j != idx)
                camWriteEntry(j, mac, nullptr, 0, 0);
        }
        camWriteEntry(idx, mac, key, keyLen,
                      (UInt16)(CAM_VALID | (CAM_AES << 2) | idx));
        fGtkInstalled = true;
        IOLog("RTL8192EEAirport: GTK installed via IO80211 (idx %u)\n", idx);
    }
    enableHwSecurity();
    return kIOReturnSuccess;
}

void RTL8192EE::nativeScanDone(bool ok) {
    fNativeScanBusy = false;
    if (fNativeStopping || !fAirIf)
        return;
    apple80211_scan_data msg;
    memset(&msg, 0, sizeof(msg));
    msg.version = APPLE80211_VERSION;
    fAirIf->setScanningState(0, false, &msg, ok ? 0 : 1);
    wclPost(fAirIf, APPLE80211_M_SCAN_DONE, nullptr, 0, false);
}

void RTL8192EE::nativeAssocDone(bool ok) {
    fNativeJoinBusy = false;
    fNativeJoinOk = ok;
    if (fNativeStopping || !fAirIf)
        return;
    apple80211_assoc_result_data msg;
    memset(&msg, 0, sizeof(msg));
    msg.version = APPLE80211_VERSION;
    msg.result = ok ? 0 : APPLE80211_RESULT_UNAVAILABLE;
    wclPost(fAirIf, APPLE80211_M_ASSOC_DONE, &msg, sizeof(msg), false);
}

static IOReturn nativeLinkStateAction(OSObject *owner, void *arg0,
                                      void *, void *, void *) {
    RTL8192EE *self = OSDynamicCast(RTL8192EE, owner);
    if (!self || !self->fAirIf)
        return kIOReturnNotReady;
    bool up = (uintptr_t)arg0 != 0;
    RTL8192EEAirportEthInterface *eth =
        OSDynamicCast(RTL8192EEAirportEthInterface, self->fEthIf);
    if (eth)
        eth->setLinkState(up ? kIO80211NetworkLinkUp : kIO80211NetworkLinkDown);
    if (up) {
        ether_addr ea;
        memcpy(ea.octet, self->fNativeBssid, 6);
        self->fAirIf->setCurrentApAddress(&ea);
    } else {
        self->fAirIf->setCurrentApAddress(nullptr);
    }
    self->fAirIf->setRunningState(up);
    return kIOReturnSuccess;
}

void RTL8192EE::nativeLinkUp(bool up) {
    bool wasUp = fNativeLinkUp;
    fNativeLinkUp = up;
    if (!fAirIf)
        return;

    // The BSD interface owns a dedicated output thread on macOS 26; it must
    // be started before the interface is marked running or queued DHCP/ARP
    // frames never reach outputPacket().
    if (fEthIf) {
        if (up) {
            fEthIf->startOutputThread();
        } else {
            fEthIf->stopOutputThread();
            fEthIf->flushOutputQueue();
        }
    }

    // ifnet flags and the AP address are updated under the driver gate, as
    // the upstream driver does.
    IOCommandGate *gate = fNativeGate ? fNativeGate : getCommandGate();
    if (gate) {
        gate->runAction(nativeLinkStateAction,
                        (void *)(uintptr_t)(up ? 1 : 0),
                        nullptr, nullptr, nullptr);
    } else {
        nativeLinkStateAction(this, (void *)(uintptr_t)(up ? 1 : 0),
                              nullptr, nullptr, nullptr);
    }

    if (!up && wasUp)
        nativePostLinkEvent(false, 255);

    if (up)
        setLinkStatus(kIONetworkLinkActive | kIONetworkLinkValid, nullptr,
                      144000000ULL);
    else
        setLinkStatus(kIONetworkLinkValid, nullptr, 0);
}

void RTL8192EE::beaconWatchdog() {
    if (fNativeStopping)
        return;
    if (fNativeAssociated) {
        UInt32 bcnDelta = fApBeacons - fLastApBeacons;
        UInt32 txDelta = fTxDataOk - fLastLqmTx;
        UInt32 rxDelta = fRxData - fLastLqmRx;
        if (bcnDelta > 0) {
            fLastApBeacons = fApBeacons;
            fBeaconIdle = 0;
            fLastLqmTx = fTxDataOk;
            fLastLqmRx = fRxData;
            nativePostLqmUpdate(bcnDelta, txDelta, rxDelta);
        } else if (++fBeaconIdle >= 6) {
            // ~12 s without a beacon from the AP we joined. Declare the
            // link down so airportd rescans and re-associates; a rebooted
            // AP usually comes back on a different BSSID/channel.
            IOLog("RTL8192EEAirport: beacon loss, reporting link down\n");
            fBeaconIdle = 0;
            fNativeAssociated = false;
            fNativeKeyInstalled = false;
            fAssociated = false;
            fWpa2Active = false;
            clearKeys();
            nativeLinkUp(false);
        } else if (txDelta > 0 || rxDelta > 0) {
            fLastLqmTx = fTxDataOk;
            fLastLqmRx = fRxData;
            nativePostLqmUpdate(0, txDelta, rxDelta);
        }
    } else {
        fLastApBeacons = fApBeacons;
        fBeaconIdle = 0;
        fLastLqmTx = fTxDataOk;
        fLastLqmRx = fRxData;
    }
    if (fBeaconTimer && !fNativeStopping)
        fBeaconTimer->setTimeoutMS(2000);
}

bool RTL8192EE::nativeJoin(const UInt8 *ssid, UInt8 ssidLen,
                           const UInt8 *bssid, UInt32 channel) {
    if (!ssid || ssidLen == 0 || ssidLen > 32)
        return false;
    char name[33];
    memset(name, 0, sizeof(name));
    memcpy(name, ssid, ssidLen);

    if (bssid && (bssid[0] | bssid[1] | bssid[2] |
                  bssid[3] | bssid[4] | bssid[5]))
        memcpy(fNativeBssid, bssid, 6);
    if (channel)
        fNativeChannel = channel;

    UInt32 aid = 0;
    /* Open auth/assoc; the OS supplicant runs RSNA afterwards and installs
       the PTK/GTK through setCIPHER_KEY(). */
    IOReturn ret = connectSsidInternal(name, ssidLen, nullptr, 0, &aid);
    if (ret != kIOReturnSuccess) {
        IOLog("RTL8192EEAirport: join '%s' failed 0x%x\n", name, ret);
        return false;
    }
    fAssociated = true;
    fNativeAssociated = true;
    fAssocAid = (UInt16)aid;
    memcpy(fAssocBssid, fNativeBssid, 6);
    fNativeChannel = fConnectChannel ? fConnectChannel : fNativeChannel;
    fDataMode = 3;
    fWpa2Active = false;   /* no in-kext supplicant on this path */
    fTxOff = false;
    installPairwiseKey();   /* no-op until the OS installs the PTK */
    nativeLinkUp(true);
    return true;
}

void RTL8192EE::nativeScanThread(void *arg) {
    RTL8192EE *dev = (RTL8192EE *)arg;
    if (!dev)
        return;
    bool ok = dev->sweepChannels(120);
    dev->nativeScanDone(ok);
    dev->release();
}

void RTL8192EE::nativeJoinThread(void *arg) {
    RTL8192EE *dev = (RTL8192EE *)arg;
    if (!dev)
        return;
    bool ok = dev->nativeJoin(dev->fNativeSsid, dev->fNativeSsidLen,
                              dev->fNativeBssid, dev->fNativeChannel);
    dev->nativeAssocDone(ok);
    dev->release();
}

// ---------------------------------------------------------------------------
// macOS 26 WCL control plane.
//
// IO80211Family 1200.x no longer exposes getSSID/setASSOCIATE to third-party
// drivers: airportd drives Wi-Fi through the setWCL_* / getWCL_* methods and
// receives asynchronous events through IO80211Controller::postMessage().
// The wire layouts below follow the native interface (AppleG965-style); they
// are decoded by offset exactly like the reference does, because the structs
// are only forward-declared in the public headers.
//
// This bridge maps WCL scan/join requests onto the driver's existing
// scan/MLME/supplicant code. Personal (WPA2-PSK) joins receive the PMK from
// airportd and run the validated in-kext 4-way handshake.
// ---------------------------------------------------------------------------

namespace {

inline uint32_t wclRead32(const uint8_t *p) {
    uint32_t v;
    memcpy(&v, p, sizeof(v));
    return v;
}

inline uint16_t wclRead16(const uint8_t *p) {
    uint16_t v;
    memcpy(&v, p, sizeof(v));
    return v;
}

struct WclBeaconMetadata {
    uint32_t ieLength;
    uint16_t channelSpec;
    uint8_t  ssid[32];
    uint8_t  ssidLength;
    uint8_t  channel;
    uint8_t  reserved0;
    uint8_t  bssid[6];
    uint8_t  reserved1;
    int32_t  rssi;
    int16_t  noise;
    int16_t  snr;
    uint16_t interval;
    uint16_t capability;
    uint32_t reserved2;
    uint32_t flags;
} __attribute__((packed));

struct WclAssociationEvent {
    uint16_t status;
    uint16_t reason;
    uint8_t  mlo;
    uint8_t  bssid[6];
    uint8_t  reserved;
    uint32_t mloData[2];
    int32_t  driverStatus;
    int32_t  driverReason;
} __attribute__((packed));

struct WclConnectionPeer {
    uint8_t  bssid[6];
    uint16_t reserved;
    int32_t  driverStatus;
    int32_t  driverReason;
} __attribute__((packed));

struct WclConnectionEvent {
    uint16_t status;
    uint16_t reason;
    WclConnectionPeer peers[10];
} __attribute__((packed));

struct WclFirstBeaconEvent {
    uint16_t status;
    uint16_t reason;
    WclConnectionPeer peer;
} __attribute__((packed));

struct WclLinkStatusEvent {
    uint8_t  bssid[6];
    uint8_t  up;
    uint8_t  inSleep;
    uint32_t reason;
    uint32_t reserved;
} __attribute__((packed));

struct WclDeauthEvent {
    int32_t  driverStatus;
    int32_t  driverReason;
    uint16_t reason;
    uint8_t  bssid[6];
    uint8_t  disassociation;
    uint8_t  reserved[3];
} __attribute__((packed));

struct WclDriverAvailability {
    uint32_t version;
    uint32_t reserved0;
    uint32_t available;
    uint32_t reserved1;
    uint32_t reason;
    uint32_t subReason;
    uint8_t  reserved2[0xf8 - 24];
} __attribute__((packed));

// apple80211ChannelInfo: 400 packed 8-byte entries, then count/country.
struct WclChannelEntry {
    uint16_t channelSpec;
    uint8_t  reserved[4];
    uint8_t  channel;
    uint8_t  flags;
} __attribute__((packed));

struct WclChannelInfo {
    WclChannelEntry channels[400];
    uint16_t count;
    uint8_t  country[3];
    uint8_t  supports6GHz;
} __attribute__((packed));

// apple80211_channels_info: the native (Skywalk) channel table.
struct WclNativeChannelInfo {
    uint8_t  reserved0[8];
    uint8_t  country[4];
    uint16_t count;
    uint16_t channelSpec[400];
    uint8_t  channel[400];
    uint8_t  indoor[400];
    uint8_t  dfs[400];
    uint8_t  passive[400];
    uint8_t  supports40MHz[400];
    uint8_t  supports80MHz[400];
    uint8_t  reserved1[2];
    uint32_t firmwareChannelSpec[400];
    uint32_t channelBitmap[400];
    uint8_t  reserved2[0x2720 - 0x1910];
} __attribute__((packed));

struct WclTrafficCounters {
    uint64_t realtimeInfraTx;
    uint64_t realtimeInfraRx;
    uint64_t infraTx;
    uint64_t infraRx;
    uint64_t realtimeAwdlTx;
    uint64_t realtimeNanTx;
    uint64_t timestampNanoseconds;
} __attribute__((packed));

struct WclLqmEvent {
    uint8_t  rssiValid;         // 0x000
    uint8_t  pad0[3];           // 0x001
    int32_t  rssi;              // 0x004
    int8_t   perCoreRssi0;      // 0x008
    uint16_t perCoreRssi12;     // 0x009
    uint8_t  noiseValid;        // 0x00b
    int16_t  noise;             // 0x00c
    uint8_t  snrValid;          // 0x00e
    uint8_t  pad1;              // 0x00f
    int16_t  snr;               // 0x010
    uint8_t  ccaValid;          // 0x012
    uint8_t  cca;               // 0x013
    uint32_t txFail;            // 0x014
    uint32_t txRetry;           // 0x018
    uint32_t txFrames;          // 0x01c
    uint32_t rxRetry;           // 0x020
    uint32_t rxFrames;          // 0x024
    uint32_t beaconRecv;        // 0x028
    uint32_t beaconSched;       // 0x02c
    uint8_t  beaconValid;       // 0x030
    uint8_t  reserved1[0x1d8 - 0x031];
    uint8_t  lqmValid0;         // 0x1d8
    uint8_t  lqmValid1;         // 0x1d9
    uint8_t  reserved2[2];      // 0x1da
} __attribute__((packed));

enum {
    kWclMsgLqmEvent         = 39,
    kWclMsgResetInterface   = 49,
    kWclMsgDriverAvailable  = 55,
    kWclMsgScanResult       = 201,
    kWclMsgDeauth           = 203,
    kWclMsgAssocComplete    = 211,
    kWclMsgFirstBeacon      = 212,
    kWclMsgConnectComplete  = 213,
    kWclMsgJoinAbortComplete= 214,
    kWclMsgLinkStatus       = 216,
    kWclMsgScanDone         = 237,
    kWclFlagSsidPresent     = 1U << 1,
    kWclFlagSnrValid        = 1U << 13,
    kWclFlagRssiValid       = 1U << 14,
};

} // namespace

static_assert(sizeof(WclLqmEvent) == 0x1dc, "WCL LQM event ABI");
static_assert(offsetof(WclLqmEvent, rssi) == 0x04, "WCL LQM rssi offset");
static_assert(offsetof(WclLqmEvent, noiseValid) == 0x0b, "WCL LQM noiseValid offset");
static_assert(offsetof(WclLqmEvent, noise) == 0x0c, "WCL LQM noise offset");
static_assert(offsetof(WclLqmEvent, snrValid) == 0x0e, "WCL LQM snrValid offset");
static_assert(offsetof(WclLqmEvent, snr) == 0x10, "WCL LQM snr offset");
static_assert(offsetof(WclLqmEvent, txFail) == 0x14, "WCL LQM txFail offset");
static_assert(offsetof(WclLqmEvent, txFrames) == 0x1c, "WCL LQM txFrames offset");
static_assert(offsetof(WclLqmEvent, rxFrames) == 0x24, "WCL LQM rxFrames offset");
static_assert(offsetof(WclLqmEvent, beaconRecv) == 0x28, "WCL LQM beaconRecv offset");
static_assert(offsetof(WclLqmEvent, beaconValid) == 0x30, "WCL LQM beaconValid offset");
static_assert(offsetof(WclLqmEvent, lqmValid0) == 0x1d8, "WCL LQM lqmValid0 offset");
static_assert(offsetof(WclLqmEvent, lqmValid1) == 0x1d9, "WCL LQM lqmValid1 offset");
static_assert(sizeof(WclBeaconMetadata) == 0x44, "WCL beacon metadata ABI");
static_assert(offsetof(WclBeaconMetadata, bssid) == 0x29, "WCL bssid offset");
static_assert(offsetof(WclBeaconMetadata, rssi) == 0x30, "WCL rssi offset");
static_assert(offsetof(WclBeaconMetadata, flags) == 0x40, "WCL flags offset");
static_assert(sizeof(WclAssociationEvent) == 0x1c, "WCL assoc event ABI");
static_assert(sizeof(WclConnectionEvent) == 0xa4, "WCL connection event ABI");
static_assert(sizeof(WclLinkStatusEvent) == 0x10, "WCL link status ABI");
static_assert(sizeof(WclFirstBeaconEvent) == 0x14, "WCL first beacon ABI");
static_assert(sizeof(WclDeauthEvent) == 0x14, "WCL deauth ABI");
static_assert(sizeof(WclDriverAvailability) == 0xf8, "WCL driver availability ABI");
static_assert(sizeof(WclChannelInfo) == 0xc86, "WCL channel info ABI");
static_assert(sizeof(WclNativeChannelInfo) == 0x2720, "WCL native channel ABI");
static_assert(sizeof(WclTrafficCounters) == 0x38, "WCL traffic counters ABI");

void RTL8192EE::nativePostLqmUpdate(UInt32 beacons, UInt32 txFrames,
                                    UInt32 rxFrames) {
    if (fNativeStopping || !fAirIf || !fNativeAssociated)
        return;
    WclLqmEvent lqm;
    memset(&lqm, 0, sizeof(lqm));
    int32_t rssi = (fNativeRssi < 0 && fNativeRssi > -120) ? fNativeRssi : -55;
    int16_t noise = -95;
    int16_t snr = (int16_t)(rssi - noise);
    if (snr < 0)
        snr = 0;
    lqm.rssiValid = 1;
    lqm.rssi = rssi;
    lqm.noiseValid = 1;
    lqm.noise = noise;
    lqm.snrValid = 1;
    lqm.snr = snr;
    lqm.txFrames = txFrames;
    lqm.rxFrames = rxFrames;
    lqm.beaconRecv = beacons;
    lqm.beaconSched = beacons ? beacons : 20;
    lqm.beaconValid = beacons ? 1 : 0;
    lqm.lqmValid0 = 1;
    lqm.lqmValid1 = 1;
    wclPost(fAirIf, kWclMsgLqmEvent, &lqm, sizeof(lqm), true);
}

void RTL8192EE::nativePostLinkEvent(bool up, UInt32 reason) {
    if (!fAirIf)
        return;
    WclLinkStatusEvent link;
    memset(&link, 0, sizeof(link));
    memcpy(link.bssid, fNativeBssid, 6);
    link.up = up ? 1 : 0;
    link.reason = reason;
    wclPost(fAirIf, kWclMsgLinkStatus, &link, sizeof(link), true);
    if (!up)
        fWclBssInfoLen = 0;
}

bool RTL8192EE::setPmk(const UInt8 *pmk) {
    if (!pmk)
        return false;
    memcpy(fPmk, pmk, sizeof(fPmk));
#ifdef RTL8192EE_NATIVE
    // connectSsidInternal() clears all WPA state (including fPmk) before it
    // starts the association. Keep the airportd-supplied PMK here so it can
    // be restored for the in-kext 4-way handshake.
    memcpy(fNativePmk, pmk, sizeof(fNativePmk));
#endif
    fPmkValid = true;
    return true;
}

IOReturn RTL8192EEAirportInterface::setWCL_SCAN_REQ(
        apple80211ScanRequest *request) {
    if (!instance || instance->fNativeStopping)
        return kIOReturnNotReady;
    if (!request)
        return kIOReturnBadArgument;
    if (instance->fNativeScanBusy || instance->fNativeJoinBusy)
        return kIOReturnBusy;

    const uint8_t *p = reinterpret_cast<const uint8_t *>(request);
    uint32_t count    = wclRead32(p + 0x54);
    uint32_t ssidLen  = wclRead32(p + 0x1c);
    uint32_t type     = wclRead32(p + 0x40);
    if (count > 400 || ssidLen > 32 || type < 1 || type > 4)
        return kIOReturnBadArgument;

    instance->ensureNativeRxReady();
    IOLog("RTL8192EEAirport: WCL scan type=%u ssidLen=%u channels=%u\n",
          type, ssidLen, count);
    instance->fNativeScanIndex = 0;
    instance->fNativeScanBusy = true;
    instance->retain();
    if (!IOCreateThread((IOThreadFunc)RTL8192EE::nativeWclScanThread,
                        instance)) {
        instance->release();
        instance->fNativeScanBusy = false;
        return kIOReturnNoResources;
    }
    return kIOReturnSuccess;
}

IOReturn RTL8192EEAirportInterface::setWCL_SCAN_ABORT(void *) {
    if (!instance)
        return kIOReturnNotReady;
    instance->fNativeScanBusy = false;
    return kIOReturnSuccess;
}

IOReturn RTL8192EEAirportInterface::setWCL_ASSOCIATE(
        apple80211AssocCandidates *request) {
    if (!instance || instance->fNativeStopping)
        return kIOReturnNotReady;
    if (!request)
        return kIOReturnBadArgument;
    if (instance->fNativeJoinBusy || instance->fNativeScanBusy)
        return kIOReturnBusy;

    const uint8_t *p = reinterpret_cast<const uint8_t *>(request);
    uint32_t count     = wclRead32(p + 0x214);
    uint32_t lowerAuth = wclRead32(p + 0x10);
    uint32_t upperAuth = wclRead32(p + 0x14);
    uint32_t ssidLen   = wclRead32(p + 0x1c);
    uint32_t keyLen    = wclRead32(p + 0x44);
    uint32_t keyCipher = wclRead32(p + 0x48);
    uint16_t rsnLen    = wclRead16(p + 0xd4);
    uint16_t chanSpec  = wclRead16(p + 0x228);

    if (ssidLen == 0 || ssidLen > 32 || rsnLen > sizeof(instance->fNativeRsnIe))
        return kIOReturnBadArgument;
    if (count == 0 || count > 10)
        return kIOReturnBadArgument;
    if (lowerAuth != APPLE80211_AUTHTYPE_OPEN)
        return kIOReturnUnsupported;

    // The candidate address must be a real unicast BSSID.
    if (p[0x21c] & 1)
        return kIOReturnBadArgument;
    uint8_t addressBits = 0;
    for (unsigned i = 0; i < 6; i++)
        addressBits |= p[0x21c + i];
    if (!addressBits)
        return kIOReturnBadArgument;

    // The RSN override, when present, must be one well-formed element.
    if (rsnLen) {
        const uint8_t *ie = p + 0xd6;
        if (rsnLen < 2 || (size_t)ie[1] + 2 != rsnLen)
            return kIOReturnBadArgument;
        if (ie[0] != 0x30 && ie[0] != 0xdd)
            return kIOReturnBadArgument;
    }

    const uint32_t personal = (1U << 1) | (1U << 3) | (1U << 10);
    const uint32_t enterprise = (1U << 0) | (1U << 2) | (1U << 11);
    if ((upperAuth & personal) && (upperAuth & enterprise))
        return kIOReturnUnsupported;

    uint8_t ssid[32];
    uint8_t bssid[6];
    memcpy(ssid, p + 0x20, ssidLen);
    memcpy(bssid, p + 0x21c, 6);

    bool open = (upperAuth == 0 && keyLen == 0);
    bool personalJoin = (upperAuth & personal) && keyLen == 32 &&
                        (keyCipher == 6 || keyCipher == 7);
    if (!open && !personalJoin) {
        // WPA3-SAE, 802.1X/EAP and legacy WEP need handshake code that does
        // not exist yet; report honestly instead of half-joining.
        IOLog("RTL8192EEAirport: WCL join unsupported (auth 0x%x cipher %u len %u)\n",
              upperAuth, keyCipher, keyLen);
        return kIOReturnUnsupported;
    }

    instance->fNativeSsidLen = (UInt8)ssidLen;
    memset(instance->fNativeSsid, 0, sizeof(instance->fNativeSsid));
    memcpy(instance->fNativeSsid, ssid, ssidLen);
    memcpy(instance->fNativeBssid, bssid, 6);
    instance->fNativeChannel = chanSpec & 0xff;
    if (instance->fNativeChannel == 0 || instance->fNativeChannel > 14)
        instance->fNativeChannel = 1;
    instance->fNativeAuthUpper = upperAuth;
    instance->fNativeRsnLen = rsnLen;
    if (rsnLen)
        memcpy(instance->fNativeRsnIe, p + 0xd6, rsnLen);
    if (personalJoin && !instance->setPmk(p + 0x50))
        return kIOReturnBadArgument;

    // Make sure the MLME can resolve this BSSID even when the join arrives
    // before a scan (auto-join to a saved network).
    instance->noteBss(bssid, ssid, (UInt8)ssidLen, instance->fNativeChannel,
                      0x0411, rsnLen ? p + 0xd6 : nullptr, (UInt8)rsnLen);

    IOLog("RTL8192EEAirport: WCL join '%s' bssid %02x:%02x:%02x:%02x:%02x:%02x ch %u auth 0x%x\n",
          instance->fNativeSsid,
          bssid[0], bssid[1], bssid[2], bssid[3], bssid[4], bssid[5],
          instance->fNativeChannel, upperAuth);

    instance->ensureNativeRxReady();
    instance->fNativeJoinBusy = true;
    instance->fNativePmkJoin = personalJoin;
    instance->fNativeAssociated = false;
    instance->retain();
    if (!IOCreateThread((IOThreadFunc)RTL8192EE::nativeWclJoinThread,
                        instance)) {
        instance->release();
        instance->fNativeJoinBusy = false;
        instance->fNativePmkJoin = false;
        return kIOReturnNoResources;
    }
    return kIOReturnSuccess;
}

IOReturn RTL8192EEAirportInterface::setWCL_JOIN_ABORT(
        apple80211_wcl_abort_join *) {
    if (!instance)
        return kIOReturnNotReady;
    instance->fNativeJoinBusy = false;
    instance->fNativePmkJoin = false;
    if (instance->fAirIf)
        instance->wclPost(instance->fAirIf, kWclMsgJoinAbortComplete,
                              nullptr, 0, true);
    return kIOReturnSuccess;
}

IOReturn RTL8192EEAirportInterface::setWCL_LEAVE_NETWORK(
        apple80211_leave_network *) {
    if (!instance)
        return kIOReturnNotReady;
    IOLog("RTL8192EEAirport: WCL leave network\n");
    instance->fNativeAssociated = false;
    instance->fNativeKeyInstalled = false;
    instance->fNativeJoinBusy = false;
    instance->fNativePmkJoin = false;
    instance->fAssociated = false;
    instance->fDataMode = 0;
    instance->fWpa2Active = false;
    instance->clearKeys();
    instance->nativeLinkUp(false);
    return kIOReturnSuccess;
}

IOReturn RTL8192EEAirportInterface::setWCL_LINK_UP_DONE(void *) {
    return kIOReturnSuccess;
}

IOReturn RTL8192EEAirportInterface::getWCL_BSS_INFO(
        apple80211_beacon_msg *data) {
    if (!instance || !data)
        return kIOReturnBadArgument;
    if (instance->fWclBssInfoLen == 0 || !instance->fNativeAssociated)
        return kIOReturnNotReady;
    memset(data, 0, sizeof(instance->fWclBssInfo));
    memcpy(data, instance->fWclBssInfo, instance->fWclBssInfoLen);
    return kIOReturnSuccess;
}

IOReturn RTL8192EEAirportInterface::getWCL_EXTENDED_BSS_INFO(
        apple80211_extended_bss_info *data) {
    if (!instance || !data)
        return kIOReturnBadArgument;
    if (!instance->fNativeAssociated)
        return kIOReturnNotReady;

    // Layout matches the macOS 26 reference: rate set at 0x00, HT MCS set at
    // 0xbc, VHT map at 0xcc, HE map at 0xd4, RSN element at 0x113. WCL treats
    // a failure here as "Update Bss fail" and can tear the link down, so all
    // blocks are filled and the status is always success once associated.
    UInt8 *bytes = reinterpret_cast<UInt8 *>(data);
    memset(bytes, 0, 0x214);
    getRATE_SET(reinterpret_cast<apple80211_rate_set_data *>(bytes));
    getMCS_INDEX_SET(
        reinterpret_cast<apple80211_mcs_index_set_data *>(bytes + 0xbc));

    apple80211_vht_mcs_index_set_data vht;
    memset(&vht, 0, sizeof(vht));
    vht.version = APPLE80211_VERSION;
    vht.mcs_map = 0xffff;
    memcpy(bytes + 0xcc, &vht, sizeof(vht));

    UInt32 heVersion = APPLE80211_VERSION;
    UInt16 heMap = 0xffff;
    memcpy(bytes + 0xd4, &heVersion, sizeof(heVersion));
    memcpy(bytes + 0xd8, &heMap, sizeof(heMap));

    const UInt8 *rsn = instance->fNativeRsnLen ? instance->fNativeRsnIe
                                               : instance->fAssocRsnIe;
    UInt32 rsnLen = instance->fNativeRsnLen ? instance->fNativeRsnLen
                                            : instance->fAssocRsnLen;
    if (rsnLen >= 2 && rsnLen <= 257 && 0x113 + rsnLen <= 0x214)
        memcpy(bytes + 0x113, rsn, rsnLen);
    return kIOReturnSuccess;
}

IOReturn RTL8192EEAirportInterface::getWCL_CHANNELS_INFO(
        apple80211ChannelInfo *data) {
    if (!data)
        return kIOReturnBadArgument;
    WclChannelInfo *info = reinterpret_cast<WclChannelInfo *>(data);
    memset(info, 0, sizeof(*info));
    for (UInt32 ch = 1; ch <= 13 && info->count < 400; ch++) {
        WclChannelEntry &e = info->channels[info->count++];
        e.channelSpec = (UInt16)(0x1000 | ch);
        e.channel = (UInt8)ch;
        e.flags = 0;
    }
    info->country[0] = 'U';
    info->country[1] = 'S';
    info->country[2] = 0;
    info->supports6GHz = 0;
    return info->count ? kIOReturnSuccess : kIOReturnNotReady;
}

IOReturn RTL8192EEAirportInterface::getWCL_VALID_CHANNEL_COUNT(
        unsigned long *count) {
    if (!count)
        return kIOReturnBadArgument;
    *count = 13;
    return kIOReturnSuccess;
}

IOReturn RTL8192EEAirportInterface::getWCL_TRAFFIC_COUNTERS(
        apple80211_wcl_traffic_counters *data) {
    if (!data || !instance)
        return kIOReturnBadArgument;
    WclTrafficCounters *tc = reinterpret_cast<WclTrafficCounters *>(data);
    memset(tc, 0, sizeof(*tc));
    tc->realtimeInfraTx = instance->fTxDataOk;
    tc->realtimeInfraRx = instance->fRxData;
    tc->infraTx = instance->fTxDataOk;
    tc->infraRx = instance->fRxData;
    UInt64 now = 0;
    absolutetime_to_nanoseconds(mach_absolute_time(), &now);
    tc->timestampNanoseconds = now;
    return kIOReturnSuccess;
}

IOReturn RTL8192EEAirportInterface::getWCL_LOW_LATENCY_INFO(
        apple80211_low_latency_info *data) {
    if (!data)
        return kIOReturnBadArgument;
    memset(data, 0, 4);
    return kIOReturnSuccess;
}

IOReturn RTL8192EEAirportInterface::setWCL_UPDATE_FAST_LANE(
        apple80211_fastlane *data) {
    (void)data;
    // No fast-lane/TSF offload. Reporting failure makes WCL tear the link
    // down shortly after association, so accept and ignore the request.
    return kIOReturnSuccess;
}

IOReturn RTL8192EEAirportInterface::setWCL_SET_SCAN_HOME_AWAY_TIME(
        scanHomeAndAwayTime *data) {
    (void)data;
    return kIOReturnSuccess;
}

IOReturn RTL8192EEAirportInterface::setWCL_LINK_STATE_UPDATE(
        apple80211_wcl_update_link_state *data) {
    // The base class parses the update (AP address, link up/down, debounce)
    // and applies it to the interface; this adapter has nothing extra to do.
    return IO80211InfraInterface::setWCL_LINK_STATE_UPDATE(data);
}

IOReturn RTL8192EEAirportInterface::getCHANNELS_INFO(
        apple80211_channels_info *data) {
    if (!data)
        return kIOReturnBadArgument;
    WclNativeChannelInfo *info = reinterpret_cast<WclNativeChannelInfo *>(data);
    memset(info, 0, sizeof(*info));
    info->country[0] = 'U';
    info->country[1] = 'S';
    for (UInt32 ch = 1; ch <= 13 && info->count < 400; ch++) {
        UInt16 idx = info->count++;
        UInt16 spec = (UInt16)(0x1000 | ch);
        info->channelSpec[idx] = spec;
        info->firmwareChannelSpec[idx] = spec;
        info->channel[idx] = (UInt8)ch;
        info->supports40MHz[idx] = 1;
        info->channelBitmap[idx] = 3U;
    }
    return info->count ? kIOReturnSuccess : kIOReturnNotReady;
}

IOReturn RTL8192EEAirportInterface::getCOUNTRY_CHANNELS_INFO(
        apple80211_channels_info *data) {
    return getCHANNELS_INFO(data);
}

static size_t appendBeaconIes(uint8_t *dst, size_t cap,
                              const uint8_t *ssid, uint8_t ssidLen,
                              uint8_t channel,
                              const uint8_t *rsn, size_t rsnLen) {
    size_t pos = 0;
    if (ssidLen <= 32 && pos + 2 + ssidLen <= cap) {
        dst[pos++] = 0x00; // SSID
        dst[pos++] = ssidLen;
        if (ssidLen && ssid) {
            memcpy(dst + pos, ssid, ssidLen);
            pos += ssidLen;
        }
    }
    static const uint8_t kRates[] = {
        0x82, 0x84, 0x8b, 0x96, 0x12, 0x24, 0x48, 0x6c
    };
    if (pos + 2 + sizeof(kRates) <= cap) {
        dst[pos++] = 0x01; // Supported Rates
        dst[pos++] = (uint8_t)sizeof(kRates);
        memcpy(dst + pos, kRates, sizeof(kRates));
        pos += sizeof(kRates);
    }
    if (channel >= 1 && channel <= 14 && pos + 3 <= cap) {
        dst[pos++] = 0x03; // DS Parameter Set
        dst[pos++] = 1;
        dst[pos++] = channel;
    }
    if (rsn && rsnLen >= 2) {
        // fBssRsnIe and fNativeRsnIe already store the full TLV
        // [0x30/0xdd, elen, payload...]; copy verbatim without double-wrapping.
        if ((rsn[0] == 0x30 || rsn[0] == 0xdd) &&
            (size_t)rsn[1] + 2 == rsnLen) {
            if (pos + rsnLen <= cap) {
                memcpy(dst + pos, rsn, rsnLen);
                pos += rsnLen;
            }
        } else if (rsnLen <= 64 && pos + 2 + rsnLen <= cap) {
            dst[pos++] = 0x30;
            dst[pos++] = (uint8_t)rsnLen;
            memcpy(dst + pos, rsn, rsnLen);
            pos += rsnLen;
        }
    }
    return pos;
}

void RTL8192EE::nativeWclScanThread(void *arg) {
    RTL8192EE *dev = (RTL8192EE *)arg;
    if (!dev)
        return;
    if (!dev->fNativeStopping)
        dev->sweepChannels(120);
    dev->nativeWclScanComplete();
    dev->release();
}

void RTL8192EE::nativeWclScanComplete() {
    if (fNativeStopping || !fAirIf) {
        fNativeScanBusy = false;
        return;
    }

    RTL8192EEScan scan;
    memset(&scan, 0, sizeof(scan));
    copyScan(&scan);
    for (UInt32 i = 0; i < scan.count && !fNativeStopping; i++) {
        RTL8192EEBss *b = &scan.bss[i];
        uint8_t frame[sizeof(WclBeaconMetadata) + 128];
        memset(frame, 0, sizeof(WclBeaconMetadata));
        WclBeaconMetadata *md = reinterpret_cast<WclBeaconMetadata *>(frame);
        UInt8 ch = (b->channel >= 1 && b->channel <= 14) ? (UInt8)b->channel : 1;
        UInt8 sLen = (b->ssidLen <= 32) ? b->ssidLen : 32;
        md->channelSpec = (uint16_t)(0x1000 | ch);
        md->ssidLength = sLen;
        if (sLen)
            memcpy(md->ssid, b->ssid, sLen);
        md->channel = ch;
        memcpy(md->bssid, b->bssid, 6);
        md->rssi = -55;
        md->noise = -95;
        md->snr = 40;
        md->interval = 100;
        md->capability = (i < 32 && fBssCap[i]) ? fBssCap[i] : 0x0411;
        md->flags = kWclFlagSsidPresent | kWclFlagSnrValid | kWclFlagRssiValid;

        const uint8_t *rsn = (i < 32 && fBssRsnLen[i] > 0) ? fBssRsnIe[i] : nullptr;
        size_t rsnLen = (i < 32) ? fBssRsnLen[i] : 0;
        size_t ieLen = appendBeaconIes(frame + sizeof(WclBeaconMetadata),
                                       sizeof(frame) - sizeof(WclBeaconMetadata),
                                       reinterpret_cast<const uint8_t *>(b->ssid),
                                       sLen, ch, rsn, rsnLen);
        md->ieLength = (uint32_t)ieLen;
        size_t frameLen = sizeof(WclBeaconMetadata) + ieLen;
        wclPost(fAirIf, kWclMsgScanResult, frame, (unsigned long)frameLen, true);
    }
    if (!fNativeStopping && fAirIf) {
        int32_t status = 0;
        wclPost(fAirIf, kWclMsgScanDone, &status, sizeof(status), true);
        IOLog("RTL8192EEAirport: WCL scan done (%u BSS)\n", scan.count);
    }
    fNativeScanBusy = false;
}

void RTL8192EE::nativeWclJoinThread(void *arg) {
    RTL8192EE *dev = (RTL8192EE *)arg;
    if (!dev)
        return;
    if (dev->fNativeStopping) {
        dev->fNativePmkJoin = false;
        dev->fNativeJoinBusy = false;
        dev->release();
        return;
    }
    UInt32 aid = 0;
    static char noPassphrase = '\0';
    // A non-null passphrase is what makes connectSsidInternal() run the
    // WPA2/RSNA path. Open joins must pass nullptr or they fail PMK
    // derivation on an empty string.
    const char *pass = dev->fNativePmkJoin ? &noPassphrase : nullptr;
    IOReturn ret = dev->connectSsidInternal((const char *)dev->fNativeSsid,
                                            dev->fNativeSsidLen,
                                            pass, 0, &aid);
    dev->fNativePmkJoin = false;
    dev->nativeWclJoinComplete(ret == kIOReturnSuccess, 0);
    dev->release();
}

IOReturn RTL8192EE::nativeWclJoin(const UInt8 *ssid, UInt8 ssidLen,
                                  const UInt8 *bssid, UInt32 channel,
                                  const UInt8 *rsnIe, UInt32 rsnLen) {
    (void)ssid; (void)ssidLen; (void)bssid; (void)channel;
    (void)rsnIe; (void)rsnLen;
    return kIOReturnUnsupported;
}

void RTL8192EE::nativeWclJoinComplete(bool ok, UInt16 reason) {
    if (fNativeStopping || !fAirIf) {
        fNativeJoinBusy = false;
        return;
    }
    if (ok) {
        fNativeAssociated = true;
        fNativeKeyInstalled = fKeysInstalled;
        fLastApBeacons = fApBeacons;
        fBeaconIdle = 0;
        fLastLqmTx = fTxDataOk;
        fLastLqmRx = fRxData;

        // connectSsidInternal() completes the 4-way and leaves the link at
        // data mode 0 (association only) so no unprotected frame can leak
        // during the handshake. The OS path has no "setdata" step, so open
        // the proven MGNT-ring data path here (mode 2, not the BE ring).
        fAssociated = true;
        memcpy(fAssocBssid, fNativeBssid, 6);
        fConnectChannel = fNativeChannel;
        fTxOff = false;
        fWpa2Active = false;
        setDataMode(2);

        // Cache the associated BSS in the native beacon format. airportd
        // calls getWCL_BSS_INFO() to populate the current-network UI and
        // verify the link after association; returning not-ready here makes
        // it treat the join as failed.
        memset(fWclBssInfo, 0, sizeof(fWclBssInfo));
        WclBeaconMetadata *bss = (WclBeaconMetadata *)fWclBssInfo;
        UInt8 ch = (fNativeChannel >= 1 && fNativeChannel <= 14)
            ? (UInt8)fNativeChannel : 1;
        bss->channelSpec = (uint16_t)(0x1000 | ch);
        bss->ssidLength = fNativeSsidLen;
        memcpy(bss->ssid, fNativeSsid, fNativeSsidLen);
        bss->channel = ch;
        memcpy(bss->bssid, fNativeBssid, 6);
        bss->rssi = -55;
        bss->noise = -95;
        bss->snr = 40;
        bss->interval = 100;
        bss->capability = 0x0411;
        for (UInt32 i = 0; i < fBssCount; i++) {
            if (memcmp(fBssCache[i].bssid, fNativeBssid, 6) == 0) {
                if (fBssCap[i])
                    bss->capability = fBssCap[i];
                break;
            }
        }
        bss->flags = kWclFlagSsidPresent | kWclFlagSnrValid | kWclFlagRssiValid;
        const uint8_t *rsn = fNativeRsnLen ? fNativeRsnIe : fAssocRsnIe;
        size_t rsnLen = fNativeRsnLen ? fNativeRsnLen : fAssocRsnLen;
        size_t ieLen = appendBeaconIes(fWclBssInfo + sizeof(*bss),
                                       sizeof(fWclBssInfo) - sizeof(*bss),
                                       fNativeSsid, fNativeSsidLen, ch,
                                       rsn, rsnLen);
        bss->ieLength = (uint32_t)ieLen;
        fWclBssInfoLen = (UInt32)(sizeof(*bss) + ieLen);

        WclAssociationEvent assoc;
        memset(&assoc, 0, sizeof(assoc));
        memcpy(assoc.bssid, fNativeBssid, 6);
        wclPost(fAirIf, kWclMsgAssocComplete, &assoc, sizeof(assoc), true);

        WclLinkStatusEvent link;
        memset(&link, 0, sizeof(link));
        memcpy(link.bssid, fNativeBssid, 6);
        link.up = 1;
        link.reason = 255;
        wclPost(fAirIf, kWclMsgLinkStatus, &link, sizeof(link), true);

        WclFirstBeaconEvent beacon;
        memset(&beacon, 0, sizeof(beacon));
        memcpy(beacon.peer.bssid, fNativeBssid, 6);
        wclPost(fAirIf, kWclMsgFirstBeacon, &beacon, sizeof(beacon), true);

        WclConnectionEvent conn;
        memset(&conn, 0, sizeof(conn));
        memcpy(conn.peers[0].bssid, fNativeBssid, 6);
        wclPost(fAirIf, kWclMsgConnectComplete, &conn, sizeof(conn), true);

        // Publish the interface as running only after the WCL join events,
        // then let BSD start queueing DHCP/ARP.
        nativeLinkUp(true);
        nativePostLqmUpdate(1, 1, 1);
        IOLog("RTL8192EEAirport: WCL join complete\n");
    } else {
        fWclBssInfoLen = 0;
        fDataMode = 0;
        fAssociated = false;
        WclConnectionEvent conn;
        memset(&conn, 0, sizeof(conn));
        conn.status = reason ? reason : 1;
        conn.reason = reason;
        memcpy(conn.peers[0].bssid, fNativeBssid, 6);
        conn.peers[0].driverStatus = kIOReturnError;
        wclPost(fAirIf, kWclMsgConnectComplete, &conn, sizeof(conn), true);
        nativeLinkUp(false);
        IOLog("RTL8192EEAirport: WCL join failed (state %u)\n", fWpaState);
    }
    fNativeJoinBusy = false;
}

struct WclPostArgs {
    IO80211SkywalkInterface *ifp;
    unsigned int             msg;
    void                    *data;
    unsigned long            len;
    bool                     isSendToWcl;
};

IOReturn RTL8192EE::wclPostGated(OSObject *owner, void *arg0,
                                 void *, void *, void *) {
    RTL8192EE *self = OSDynamicCast(RTL8192EE, owner);
    WclPostArgs *a = static_cast<WclPostArgs *>(arg0);
    if (!self || !a || !a->ifp)
        return kIOReturnBadArgument;
    // Running inside fNativeWorkQueue's gate on the caller thread
    // (inGate() == true && onThread() == false), which satisfies both
    // IO80211PostOffice and IO80211Glue::sendIOUCToWcl().
    self->IO80211Controller::postMessageSync(a->ifp, a->msg, a->data, a->len,
                                             a->isSendToWcl);
    return kIOReturnSuccess;
}

void RTL8192EE::wclPost(IO80211SkywalkInterface *ifp, unsigned int msg,
                        void *data, unsigned long len, bool isSendToWcl) {
    if (!ifp || !fNativeWorkQueue)
        return;
#ifdef RTL8192EE_DEBUG
    IOLog("RTL8192EEAirport: wclPost msg=%u len=%lu wcl=%d\n",
          msg, (unsigned long)len, isSendToWcl ? 1 : 0);
#endif
    if (fNativeWorkQueue->inGate()) {
        if (!fNativeWorkQueue->onThread()) {
            IO80211Controller::postMessageSync(ifp, msg, data, len,
                                               isSendToWcl);
        } else {
            // Already on the IO80211 work queue thread (e.g. beaconWatchdog):
            // enqueue via PostOffice instead of calling sendIOUCToWcl paths.
            IOReturn r = IO80211Controller::postMessage(ifp, msg, data, len,
                                                        isSendToWcl);
            if (r != kIOReturnSuccess)
                IOLog("RTL8192EEAirport: postMessage(%u) failed 0x%x\n",
                      msg, r);
        }
        return;
    }

    WclPostArgs args = { ifp, msg, data, len, isSendToWcl };
    IOReturn r = kIOReturnNotReady;
    if (fNativeGate) {
        r = fNativeGate->runAction(wclPostGated, &args, nullptr, nullptr,
                                   nullptr);
    } else {
        r = fNativeWorkQueue->runAction(wclPostGated, this, &args, nullptr,
                                        nullptr, nullptr);
    }
    if (r != kIOReturnSuccess)
        IOLog("RTL8192EEAirport: wclPost(%u) gated failed 0x%x\n", msg, r);
}

void RTL8192EE::nativePostDriverAvailable(bool ready) {
    if (!fAirIf)
        return;
    if (ready) {
        uint32_t reset = 1;
        wclPost(fAirIf, kWclMsgResetInterface, &reset, sizeof(reset), true);
    }

    WclDriverAvailability avail;
    memset(&avail, 0, sizeof(avail));
    avail.version = 3;
    avail.available = ready ? 1 : 0;
    avail.reason = ready ? 0xe0821803 : 0xe0821804;
    wclPost(fAirIf, kWclMsgDriverAvailable, &avail, sizeof(avail), true);
    IOLog("RTL8192EEAirport: WCL driver available=%d\n", ready ? 1 : 0);
}
