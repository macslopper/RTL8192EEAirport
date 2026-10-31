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
#include <pexpert/pexpert.h>
#include "RTL8192EEAirportInterface.hpp"

#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IORegistryEntry.h>
#include <IOKit/network/IOEthernetInterface.h>
#include <IOKit/network/IOOutputQueue.h>
#include <IOKit/IOCommandGate.h>
#include <IOKit/IOTimerEventSource.h>
#include <kern/thread.h>
#include <kern/clock.h>
#include <net/if.h>
#include <string.h>
#include <stdarg.h>
#include <sys/vnode.h>
#include <sys/vnode_if.h>
#include <sys/uio.h>
#include <sys/fcntl.h>
#include <sys/mount.h>
#include <sys/proc.h>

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
    fIsAttach = false;
    return true;
}

IOReturn RTL8192EEAirportEthInterface::attachToDataLinkLayer(
        IOOptionBits options, void *parameter) {
    // Subtype 3 is the native Wi-Fi/airport subtype. Without it the BSD
    // interface looks like generic Ethernet to System Settings.
    if (!setInterfaceSubType(3)) {
        RTL8192EENativeTrace("RTL8192EEAirport: setInterfaceSubType(3) failed\n");
        return kIOReturnNotReady;
    }

    IOReturn ret = IOEthernetInterface::attachToDataLinkLayer(options, parameter);
    if (ret != kIOReturnSuccess) {
        RTL8192EENativeTrace("RTL8192EEAirport: attachToDataLinkLayer failed 0x%x\n", ret);
        return ret;
    }
    if (!fSkywalk)
        return kIOReturnNotReady;

    // Publish the BSD identity on the skywalk interface so airportd links
    // the two objects and the UI shows the right enX name.
    UInt8 builtIn = 0;
    fSkywalk->setProperty("built-in", OSData::withBytes(&builtIn, sizeof(builtIn)));

    char infName[IFNAMSIZ];
    snprintf(infName, sizeof(infName), "%s%u",
             ifnet_name(getIfnet()), ifnet_unit(getIfnet()));
    fSkywalk->setProperty("IOInterfaceName", OSString::withCString(infName));
    fSkywalk->setProperty(kIOInterfaceUnit,
                          OSNumber::withNumber(ifnet_unit(getIfnet()), 8));
    fSkywalk->setProperty(kIOInterfaceNamePrefix,
                          OSString::withCString(ifnet_name(getIfnet())));

    IOEthernetAddress addr;
    IOEthernetController *eth = OSDynamicCast(IOEthernetController, getController());
    if (eth && eth->getHardwareAddress(&addr) == kIOReturnSuccess)
        setProperty(kIOMACAddress, &addr, kIOEthernetAddressSize);

    // prepareBSDInterface() must run while the driver's command gate is
    // held, but not on the workloop thread (upstream checks exactly that).
    RTL8192EE *rtl = OSDynamicCast(RTL8192EE, getController());
    IOCommandGate *gate = rtl ? rtl->getNativeGate() : nullptr;
    if (!gate && getController())
        gate = getController()->getCommandGate();
    IOReturn prep = gate
        ? gate->runAction(prepareBSDAction, this, nullptr, nullptr, nullptr)
        : fSkywalk->prepareBSDInterface(getIfnet(), 0);
    if (prep != kIOReturnSuccess) {
        RTL8192EENativeTrace("RTL8192EEAirport: prepareBSDInterface failed 0x%x\n", prep);
        IOEthernetInterface::detachFromDataLinkLayer(options, parameter);
        fIsAttach = false;
        return prep;
    }

    fIsAttach = true;
    fSkywalk->registerService();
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
        RTL8192EENativeTrace("RTL8192EEAirport: interface provider is not RTL8192EE\n");
        return false;
    }
    fScanReported = false;
    fLastJoinOk = false;
    fAuthLower = APPLE80211_AUTHTYPE_OPEN;
    fAuthUpper = APPLE80211_AUTHTYPE_NONE;
    fVoluntaryDisconnect = false;
    return true;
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
    od->op_mode = APPLE80211_AP_MODE_INFRA;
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
    if (instance && instance->fAssocRsnLen > 0 &&
        instance->fAssocRsnLen <= APPLE80211_MAX_RSN_IE_LEN) {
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
        apple80211_hw_mac_address *) {
    /* Struct is opaque in the public headers; the BSD interface carries the
       hardware address. Match the upstream reference's non-WCL behaviour. */
    return kIOReturnUnsupported;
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
    sr->asr_rssi = instance->fNativeRssi;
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
    if (!instance)
        return kIOReturnBadArgument;
    if (instance->fNativeScanBusy)
        return kIOReturnBusy;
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
    if (!ad || !instance)
        return kIOReturnBadArgument;
    if (instance->fNativeJoinBusy)
        return kIOReturnBusy;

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
    const char *v = "RTL8192EE native 0.12.0";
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
    return kIOReturnSuccess;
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
    return fNativeLogger;
}

IO80211WorkQueue *RTL8192EE::getWorkQueue() const {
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

// --- crash-surviving trace and stage gate --------------------------------
// This machine does not keep a panic log: a native load reboots with no
// panic-full report, no aapl,panic-info, and IOLog never reaches the unified
// log, so a crash leaves no evidence at all. The breadcrumbs therefore go to
// a file on the data volume, which survives the crash.
//
// Two rules learned from the loads that left no trace at all:
//   * no VFS call from init(). init() runs inside service matching, and a
//     gate of 1 (log only) still crashed with no file. The trace file is
//     opened only from start(), after super::start() has returned.
//   * the gate is not a file either. It is read from the device tree
//     /options node, which is exactly what "sudo nvram rtlstage=N" updates;
//     that read is a memory lookup, not a vnode lookup.
#define RTL_NATIVE_TRACE_PATH "/private/var/tmp/rtl8192ee-native.log"

static int rtlNativeWriteFile(const char *path, const char *data, int len) {
    vfs_context_t ctx = vfs_context_create(NULL);
    vnode_t vp = NULL;
    // Rewrite the whole file rather than append: O_APPEND is applied by the
    // write(2) syscall, not by vn_rdwr(), which writes at the offset it is
    // given. Rewriting from an in-memory copy keeps the file consistent and
    // leaves a complete prefix if the machine dies mid-write.
    errno_t err = vnode_open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644, 0,
                             &vp, ctx);
    if (err != 0 || vp == NULL) {
        vfs_context_rele(ctx);
        return -1;
    }
    int resid = 0;
    err = vn_rdwr(UIO_WRITE, vp, (caddr_t)data, len, 0, UIO_SYSSPACE,
                  IO_NOCACHE, vfs_context_ucred(ctx), &resid, NULL);
    (void)VNOP_FSYNC(vp, MNT_WAIT, ctx);
    vnode_close(vp, FWRITE, ctx);
    vfs_context_rele(ctx);
    return err;
}

// The trace is small and written whole; 8 KB holds a full start() plus the
// stop path. If it ever overflows, the oldest half is dropped.
#define RTL_NATIVE_TRACE_MAX 8192
static char gNativeTraceBuf[RTL_NATIVE_TRACE_MAX];
static int  gNativeTraceLen = 0;
// Off until RTL8192EENativeTraceEnable() runs in start(): init() and the
// matching path must not touch the VFS.
static bool gNativeTraceFile = false;

// Decodes the gate value from the property bytes. "nvram rtlstage=5" stores
// the ASCII byte '5'; OpenCore and typed NVRAM writers store a big-endian
// integer instead, so accept both. A leading zero byte can only be a typed
// integer: an ASCII number never starts with NUL, and reading 0x00000035 as
// the ASCII digit '5' would silently turn stage 53 into stage 5.
static bool rtlNativeParseGate(const unsigned char *p, unsigned int len,
                               int *out) {
    if (p == NULL || len == 0)
        return false;
    bool binaryWidth = (len == 1 || len == 2 || len == 4 || len == 8);
    if (binaryWidth && p[0] == 0) {
        unsigned long long val = 0;
        for (unsigned int i = 0; i < len; i++)
            val = (val << 8) | p[i];
        if (val > 1000000ULL)
            return false;
        *out = (int)val;
        return true;
    }
    int v = 0;
    bool digits = false;
    bool printable = false;
    for (unsigned int i = 0; i < len; i++) {
        if (p[i] >= '0' && p[i] <= '9') {
            v = v * 10 + (p[i] - '0');
            digits = true;
            if (v > 1000000)
                break;
        } else if (digits) {
            break;
        } else if (p[i] != ' ' && p[i] != '\t' && p[i] != 0) {
            // Not an ASCII number: try the binary form below.
            if (p[i] >= 0x20 && p[i] < 0x7F)
                printable = true;
            break;
        }
    }
    if (digits) {
        *out = v;
        return true;
    }
    if (!printable && binaryWidth) {
        unsigned long long val = 0;
        for (unsigned int i = 0; i < len; i++)
            val = (val << 8) | p[i];
        if (val <= 1000000ULL) {
            *out = (int)val;
            return true;
        }
    }
    return false;
}

// Reads an integer NVRAM variable from the device tree /options node. This is
// the same node AppleEFINVRAM updates when the user runs "nvram name=value",
// so the gate is runtime-settable without a reboot and without a file read.
// The node is reached through the IORegistry, not the pexpert DTLookupEntry()
// API: that API is not exported to kexts (kmutil reports it unresolved),
// while IORegistryEntry::fromPath() is part of com.apple.kpi.iokit.
// AppleEFINVRAM publishes a value as OSString when it is a known string
// variable and as OSData otherwise, so both types are accepted.
static bool rtlNativeOptionInt(const char *name, int *out) {
    IORegistryEntry *options = IORegistryEntry::fromPath("/options", gIODTPlane);
    if (!options)
        return false;
    OSObject *prop = options->getProperty(name);
    bool ok = false;
    if (OSData *data = OSDynamicCast(OSData, prop)) {
        ok = rtlNativeParseGate(
            (const unsigned char *)data->getBytesNoCopy(),
            data->getLength(), out);
    } else if (OSString *str = OSDynamicCast(OSString, prop)) {
        const char *c = str->getCStringNoCopy();
        ok = rtlNativeParseGate((const unsigned char *)c,
                                c ? (unsigned int)strlen(c) : 0, out);
    }
    options->release();
    return ok;
}

void RTL8192EENativeTrace(const char *fmt, ...) {
    char line[320];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(line, sizeof(line) - 2, fmt, ap);
    va_end(ap);
    if (n < 0)
        return;
    if (n > (int)sizeof(line) - 2)
        n = (int)sizeof(line) - 2;
    // Some callers still carry their own newline.
    if (n == 0 || line[n - 1] != '\n')
        line[n++] = '\n';
    line[n] = '\0';
    IOLog("%s", line);
    if (gNativeTraceLen + n > RTL_NATIVE_TRACE_MAX) {
        int drop = RTL_NATIVE_TRACE_MAX / 2;
        if (drop > gNativeTraceLen)
            drop = gNativeTraceLen;
        memmove(gNativeTraceBuf, gNativeTraceBuf + drop,
                (size_t)(gNativeTraceLen - drop));
        gNativeTraceLen -= drop;
    }
    memcpy(gNativeTraceBuf + gNativeTraceLen, line, (size_t)n);
    gNativeTraceLen += n;
    if (gNativeTraceFile)
        rtlNativeWriteFile(RTL_NATIVE_TRACE_PATH, gNativeTraceBuf,
                           gNativeTraceLen);
}

void RTL8192EENativeTraceReset() {
    // Buffer only: init() runs in the matching path and must not touch the
    // VFS. The file is created by RTL8192EENativeTraceEnable() in start().
    const char *header = "=== RTL8192EEAirport native load ===\n";
    int n = (int)strlen(header);
    if (n > RTL_NATIVE_TRACE_MAX)
        n = RTL_NATIVE_TRACE_MAX;
    memcpy(gNativeTraceBuf, header, (size_t)n);
    gNativeTraceLen = n;
    IOLog("%s", header);
}

// First VFS call of a load, made from start() after super::start() returned.
// Until this runs, NTRACE only reaches IOLog.
void RTL8192EENativeTraceEnable() {
    gNativeTraceFile = true;
    rtlNativeWriteFile(RTL_NATIVE_TRACE_PATH, gNativeTraceBuf,
                       gNativeTraceLen);
}

// Called from the bundle's kmod_start (build-native.sh, kmod_info.c) before
// any IOService instance exists. Since 0.12.6 it only resets the in-memory
// trace and emits one IOLog line: the trace file is not opened before
// start:4, so that the first VFS call of a load has its own checkpoint and
// the evidence file is never the thing that decides whether a load crashed.
extern "C" void RTL8192EEAirportKextLoadMarker(void) {
    RTL8192EENativeTraceReset();
    IOLog("RTL8192EEAirport: kmod_start reached, bundle linked\n");
}

int RTL8192EE::nativeStageLimit() {
    int stage = 0;
    const char *source = "safe default";
    if (rtlNativeOptionInt("rtlstage", &stage)) {
        source = "NVRAM rtlstage";
    } else if (PE_parse_boot_argn("rtlstage", &stage, sizeof(stage))) {
        source = "boot-arg";
    } else {
        stage = 0;
    }
    // No gate anywhere means the safest gate, never the full path: a load
    // nobody prepared must stop before the hardware, not crash the machine.
    // An out-of-range value is treated the same way rather than clamped up
    // to the full bring-up, so a corrupted or mistyped gate cannot turn a
    // gated load into a hardware run.
    if (stage < 0 || stage > 13) {
        IOLog("RTL8192EEAirport: gate %d out of range 0..13 from %s, using 0\n",
              stage, source);
        stage = 0;
    }
    IOLog("RTL8192EEAirport: stage limit %d from %s\n", stage, source);
    return stage;
}

bool RTL8192EE::nativeInitLogs() {
    // IO80211Controller::start() needs both of these before it runs:
    //   getLogger()    -> IO80211ControllerMonitor::initWithControllerAndProvider
    //                     bails out when ivars->fLogger is null;
    //   getWorkQueue() -> addReporterLegend(), the IO80211 command gate,
    //                     the reporter-calming timer and the timer factory
    //                     all take an IO80211WorkQueue and fail when it is
    //                     null.
    // The reference driver creates an IO80211WorkQueue and a corecapture
    // log pipe/stream in start() before calling super::start().
    RTL8192EENativeTrace("RTL8192EEAirport: logs:a work queue\n");
    // createWorkLoop() normally created this already; reuse it so the base,
    // the corecapture reporter and the data path share one queue.
    if (!fNativeWorkQueue)
        fNativeWorkQueue = IO80211WorkQueue::workQueue();
    if (!fNativeWorkQueue) {
        RTL8192EENativeTrace("RTL8192EEAirport: IO80211WorkQueue::workQueue failed\n");
        return false;
    }
    fWorkLoop = fNativeWorkQueue;
    RTL8192EENativeTrace("RTL8192EEAirport: logs:b work queue ok\n");

    // Keep each CCPipeOptions/CCStreamOptions in its own small frame. A
    // single function holding all of them exceeds the 4 KB x86_64 stack
    // probe threshold, which makes clang emit a call to
    // ___chkstk_darwin; that symbol is a weak import in the kernel and
    // kmutil refuses to stage a kext "Has weak references but does not test
    // for them".
    RTL8192EENativeTrace("RTL8192EEAirport: logs:c log pipe\n");
    if (!nativeCreateLogPipe())
        return false;
    RTL8192EENativeTrace("RTL8192EEAirport: logs:d log pipe ok\n");
    RTL8192EENativeTrace("RTL8192EEAirport: logs:e datapath pipe\n");
    if (!nativeCreateDataPathPipe())
        return false;
    RTL8192EENativeTrace("RTL8192EEAirport: logs:f datapath pipe ok\n");
    RTL8192EENativeTrace("RTL8192EEAirport: logs:g snapshot reporter\n");
    if (!nativeCreateSnapshotReporter())
        return false;
    RTL8192EENativeTrace("RTL8192EEAirport: logs:h snapshot reporter ok\n");

    RTL8192EENativeTrace("RTL8192EEAirport: log pipe, fault reporter and IO80211 work queue ready\n");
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

    RTL8192EENativeTrace("RTL8192EEAirport: logs:c1 CCPipe create\n");
    fNativeLogPipe = CCPipe::withOwnerNameCapacity(
        this, "com.macslopper.RTL8192EEAirport", "DriverLogs", &pipeOptions);
    if (!fNativeLogPipe) {
        RTL8192EENativeTrace("RTL8192EEAirport: CCPipe create failed\n");
        return false;
    }
    // The factory only initializes the pipe; startPipe() creates its event
    // sources. Qualify the native method, as the reference does: the
    // legacy CCPipe header describes a different vtable layout.
    RTL8192EENativeTrace("RTL8192EEAirport: logs:c2 startPipe\n");
    fNativeLogPipeStarted = fNativeLogPipe->CCPipe::startPipe();
    if (!fNativeLogPipeStarted) {
        RTL8192EENativeTrace("RTL8192EEAirport: CCPipe startPipe failed\n");
        return false;
    }

    RTL8192EENativeTrace("RTL8192EEAirport: logs:c3 CCLogStream create\n");
    CCStreamOptions logOptions = {};
    CCStream *logger =
        CCStream::withPipeAndName(fNativeLogPipe, "RTL8192EE", &logOptions);
    fNativeLogger = OSDynamicCast(CCLogStream, logger);
    if (!fNativeLogger) {
        RTL8192EENativeTrace("RTL8192EEAirport: CCLogStream create failed\n");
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
        RTL8192EENativeTrace("RTL8192EEAirport: data path pipe create failed\n");
        return false;
    }
    fNativeDataPathPipeStarted = fNativeDataPathPipe->CCPipe::startPipe();
    if (!fNativeDataPathPipeStarted) {
        RTL8192EENativeTrace("RTL8192EEAirport: data path pipe startPipe failed\n");
        return false;
    }
    return true;
}

bool RTL8192EE::nativeCreateSnapshotReporter() {
    // IO80211Controller::findAndAttachToFaultReporter() panics when
    // getFaultReporterFromDriver() returns null ("No ivars->_faultReporter"
    // at IO80211Controller.cpp:0xB3D). Build the same corecapture chain as
    // the reference: a state-snapshot pipe, a CCDataStream on it, a
    // CCFaultReporter bound to the IO80211 work queue, and the
    // IO80211FaultReporter wrapper the controller stores.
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
        RTL8192EENativeTrace("RTL8192EEAirport: snapshot pipe create failed\n");
        return false;
    }
    fNativeSnapshotsPipeStarted = fNativeSnapshotsPipe->CCPipe::startPipe();
    if (!fNativeSnapshotsPipeStarted) {
        RTL8192EENativeTrace("RTL8192EEAirport: snapshot pipe startPipe failed\n");
        return false;
    }

    RTL8192EENativeTrace("RTL8192EEAirport: logs:g1 fault stream\n");
    CCStreamOptions faultOptions = {};
    faultOptions.stream_type = 1;
    faultOptions.console_level = 0xFFFFFFFFFFFFFFFFULL;
    fNativeFaultStream = CCStream::withPipeAndName(
        fNativeSnapshotsPipe, "FaultReporter", &faultOptions);
    CCDataStream *dataStream = OSDynamicCast(CCDataStream, fNativeFaultStream);
    if (!dataStream) {
        RTL8192EENativeTrace("RTL8192EEAirport: fault stream create failed\n");
        return false;
    }
    RTL8192EENativeTrace("RTL8192EEAirport: logs:g2 CCFaultReporter\n");
    fNativeCoreFaultReporter = CCFaultReporter::withStreamWorkloop(
        dataStream, fNativeWorkQueue);
    if (!fNativeCoreFaultReporter) {
        RTL8192EENativeTrace("RTL8192EEAirport: CCFaultReporter create failed\n");
        return false;
    }
    RTL8192EENativeTrace("RTL8192EEAirport: logs:g3 IO80211FaultReporter\n");
    fNativeFaultReporter =
        IO80211FaultReporter::allocWithParams(fNativeCoreFaultReporter);
    if (!OSDynamicCast(CommonFaultReporter, fNativeFaultReporter)) {
        RTL8192EENativeTrace("RTL8192EEAirport: IO80211FaultReporter create failed\n");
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
    } else {
        IOLog("RTL8192EEAirport: power state on, re-initialising\n");
        fNativePower = true;
        reinitHardware();
        nativePostDriverAvailable(true);
    }
    return ret;
}

SInt32 RTL8192EE::nativeSetInterfaceEnable(bool enable) {
    IOLog("RTL8192EEAirport: setInterfaceEnable(%d)\n", enable ? 1 : 0);
    fNativePower = enable;
    fEnabled = enable;
    if (!enable) {
        nativeLinkUp(false);
        return kIOReturnSuccess;
    }
    if (fRegs && fFirmwareLoaded)
        regWrite32(REG_RCR, RCR_ACCEPT_ALL);
    if (IOOutputQueue *q = getOutputQueue())
        q->start();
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
    if (fMacAddr.bytes[0] || fMacAddr.bytes[1] || fMacAddr.bytes[2])
        netif->setProperty(kIOMACAddress, OSData::withBytes(fMacAddr.bytes, 6));
    return true;
}

// ---------------------------------------------------------------------------
// Controller: native attach/detach and request completion.
// ---------------------------------------------------------------------------

bool RTL8192EE::nativeAttachSkywalk() {
    RTL8192EENativeTrace("RTL8192EEAirport: nativeAttachSkywalk\n");

    fAirIf = new RTL8192EEAirportInterface;
    if (!fAirIf)
        return false;
    if (!fAirIf->init(this)) {
        RTL8192EENativeTrace("RTL8192EEAirport: interface init failed\n");
        fAirIf->release();
        fAirIf = nullptr;
        return false;
    }
    fAirIf->setInterfaceRole(1);
    fAirIf->setInterfaceId(1);

    if (!fAirIf->attach(this)) {
        RTL8192EENativeTrace("RTL8192EEAirport: skywalk attach failed\n");
        return false;
    }
    RTL8192EENativeTrace("RTL8192EEAirport: sky:1 attached\n");
    if (nativeStageLimit() < 10) {
        RTL8192EENativeTrace("RTL8192EEAirport: stage limit stops after sky:1\n");
        return false;
    }
    if (!attachInterface(fAirIf, this)) {
        RTL8192EENativeTrace("RTL8192EEAirport: IO80211 attachInterface failed\n");
        return false;
    }
    RTL8192EENativeTrace("RTL8192EEAirport: sky:2 IO80211 attachInterface ok\n");
    if (nativeStageLimit() < 11) {
        RTL8192EENativeTrace("RTL8192EEAirport: stage limit stops after sky:2\n");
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
        RTL8192EENativeTrace("RTL8192EEAirport: BSD attachInterface failed\n");
        return false;
    }
    RTL8192EENativeTrace("RTL8192EEAirport: sky:3 BSD interface attached\n");
    if (nativeStageLimit() < 12) {
        RTL8192EENativeTrace("RTL8192EEAirport: stage limit stops after sky:3\n");
        return false;
    }
    fEthIf = OSDynamicCast(IOEthernetInterface, fNetIf);

    IOSkywalkEthernetInterface::RegistrationInfo registInfo;
    memset(&registInfo, 0, sizeof(registInfo));
    if (!fAirIf->initRegistrationInfo(&registInfo, 1, sizeof(registInfo))) {
        RTL8192EENativeTrace("RTL8192EEAirport: initRegistrationInfo failed\n");
        return false;
    }

    // The skywalk base keeps its own copy of the registration info; the
    // driver must fill both expansion slots before start().
    fAirIf->mExpansionData->fRegistrationInfo =
        (IOSkywalkNetworkInterface::RegistrationInfo *)IOMalloc(
            sizeof(IOSkywalkNetworkInterface::RegistrationInfo));
    fAirIf->mExpansionData2->fRegistrationInfo =
        (IOSkywalkEthernetInterface::RegistrationInfo *)IOMalloc(
            sizeof(IOSkywalkEthernetInterface::RegistrationInfo));
    if (!fAirIf->mExpansionData->fRegistrationInfo ||
        !fAirIf->mExpansionData2->fRegistrationInfo) {
        RTL8192EENativeTrace("RTL8192EEAirport: registration info alloc failed\n");
        return false;
    }
    memcpy(fAirIf->mExpansionData->fRegistrationInfo, &registInfo,
           sizeof(registInfo));
    memcpy(fAirIf->mExpansionData2->fRegistrationInfo, &registInfo,
           sizeof(registInfo));

    // Defer the BSD attach so we can finish wiring the registration info;
    // start() then triggers attachToDataLinkLayer() on our wrapper.
    fAirIf->deferBSDAttach(true);
    RTL8192EENativeTrace("RTL8192EEAirport: sky:4 skywalk start begin\n");
    if (!fAirIf->start(this)) {
        RTL8192EENativeTrace("RTL8192EEAirport: skywalk start failed\n");
        return false;
    }
    RTL8192EENativeTrace("RTL8192EEAirport: sky:5 skywalk start ok\n");
    if (nativeStageLimit() < 13) {
        RTL8192EENativeTrace("RTL8192EEAirport: stage limit stops after sky:5\n");
        return false;
    }

    setProperty("built-in", kOSBooleanTrue);
    setProperty("IONetworkRootType", "airport");
    if (fNetIf)
        fNetIf->registerService();
    setLinkStatus(kIONetworkLinkValid);

    // Beacon-loss watchdog: airportd only re-joins after the link is
    // reported down. A rebooted AP (new BSSID/channel) otherwise leaves the
    // UI "connected" on a dead link forever.
    fBeaconTimer = IOTimerEventSource::timerEventSource(
        this,
        OSMemberFunctionCast(IOTimerEventSource::Action, this,
                             &RTL8192EE::beaconWatchdog));
    if (fBeaconTimer && fWorkLoop &&
        fWorkLoop->addEventSource(fBeaconTimer) == kIOReturnSuccess) {
        fBeaconTimer->setTimeoutMS(2000);
    } else {
        RTL8192EENativeTrace("RTL8192EEAirport: beacon watchdog unavailable\n");
        if (fBeaconTimer) {
            fBeaconTimer->release();
            fBeaconTimer = nullptr;
        }
    }
    return true;
}

void RTL8192EE::nativeDetachSkywalk() {
    if (fNativeGate) {
        if (IO80211WorkQueue *wq = getWorkQueue())
            wq->removeEventSource(fNativeGate);
        fNativeGate->release();
        fNativeGate = nullptr;
    }
    if (fBeaconTimer) {
        fBeaconTimer->cancelTimeout();
        if (fWorkLoop)
            fWorkLoop->removeEventSource(fBeaconTimer);
        fBeaconTimer->release();
        fBeaconTimer = nullptr;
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
    if (fAirIf) {
        apple80211_scan_data msg;
        memset(&msg, 0, sizeof(msg));
        msg.version = APPLE80211_VERSION;
        fAirIf->setScanningState(0, false, &msg, ok ? 0 : 1);
        fAirIf->postMessage(APPLE80211_M_SCAN_DONE, nullptr, 0, false);
    }
}

void RTL8192EE::nativeAssocDone(bool ok) {
    fNativeJoinBusy = false;
    fNativeJoinOk = ok;
    if (fAirIf) {
        apple80211_assoc_result_data msg;
        memset(&msg, 0, sizeof(msg));
        msg.version = APPLE80211_VERSION;
        msg.result = ok ? 0 : APPLE80211_RESULT_UNAVAILABLE;
        fAirIf->postMessage(APPLE80211_M_ASSOC_DONE, &msg, sizeof(msg),
                            false);
    }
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
    if (fNativeAssociated) {
        if (fApBeacons != fLastApBeacons) {
            fLastApBeacons = fApBeacons;
            fBeaconIdle = 0;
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
        }
    } else {
        fLastApBeacons = fApBeacons;
        fBeaconIdle = 0;
    }
    if (fBeaconTimer)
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

enum {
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
    kWclFlagRssiValid       = 1U << 14,
};

} // namespace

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

void RTL8192EE::nativePostLinkEvent(bool up, UInt32 reason) {
    if (!fAirIf)
        return;
    WclLinkStatusEvent link;
    memset(&link, 0, sizeof(link));
    memcpy(link.bssid, fNativeBssid, 6);
    link.up = up ? 1 : 0;
    link.reason = reason;
    postMessage(fAirIf, kWclMsgLinkStatus, &link, sizeof(link), true);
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
    if (!instance)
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
    if (!instance)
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
        instance->postMessage(instance->fAirIf, kWclMsgJoinAbortComplete,
                              nullptr, 0, true);
    return kIOReturnSuccess;
}

IOReturn RTL8192EEAirportInterface::setWCL_LEAVE_NETWORK(
        apple80211_leave_network *) {
    if (!instance)
        return kIOReturnNotReady;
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

void RTL8192EE::nativeWclScanThread(void *arg) {
    RTL8192EE *dev = (RTL8192EE *)arg;
    if (!dev)
        return;
    dev->sweepChannels(120);
    dev->nativeWclScanComplete();
    dev->release();
}

void RTL8192EE::nativeWclScanComplete() {
    fNativeScanBusy = false;
    if (!fAirIf)
        return;

    RTL8192EEScan scan;
    memset(&scan, 0, sizeof(scan));
    copyScan(&scan);
    for (UInt32 i = 0; i < scan.count; i++) {
        RTL8192EEBss *b = &scan.bss[i];
        WclBeaconMetadata md;
        memset(&md, 0, sizeof(md));
        md.channelSpec = (uint16_t)((b->channel <= 14 ? 0x1000 : 0x5000) |
                                    (b->channel & 0xff));
        md.ssidLength = b->ssidLen;
        memcpy(md.ssid, b->ssid, b->ssidLen);
        md.channel = (uint8_t)b->channel;
        memcpy(md.bssid, b->bssid, 6);
        md.rssi = -55;
        md.noise = -95;
        md.snr = 40;
        md.interval = 100;
        md.capability = (i < 32) ? fBssCap[i] : 0x0411;
        md.flags = kWclFlagSsidPresent | kWclFlagRssiValid;

        // airportd classifies a BSS from the IEs that follow the fixed
        // metadata, not from a flag. Without the RSN IE a WPA2 AP looks
        // open to the Wi-Fi UI and saved-network matching. Append the RSN
        // element captured by the beacon parser (id 0x30).
        uint8_t frame[sizeof(WclBeaconMetadata) + 2 + 64];
        memcpy(frame, &md, sizeof(md));
        size_t frameLen = sizeof(md);
        if (i < 32 && fBssRsnLen[i] > 0 && fBssRsnLen[i] <= 64) {
            frame[frameLen++] = 0x30;
            frame[frameLen++] = fBssRsnLen[i];
            memcpy(frame + frameLen, fBssRsnIe[i], fBssRsnLen[i]);
            frameLen += fBssRsnLen[i];
        }
        ((WclBeaconMetadata *)frame)->ieLength = (uint32_t)(frameLen - sizeof(md));
        postMessage(fAirIf, kWclMsgScanResult, frame, (unsigned long)frameLen, true);
    }
    int32_t status = 0;
    postMessage(fAirIf, kWclMsgScanDone, &status, sizeof(status), true);
    IOLog("RTL8192EEAirport: WCL scan done (%u BSS)\n", scan.count);
}

void RTL8192EE::nativeWclJoinThread(void *arg) {
    RTL8192EE *dev = (RTL8192EE *)arg;
    if (!dev)
        return;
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
    fNativeJoinBusy = false;
    if (!fAirIf)
        return;
    if (ok) {
        fNativeAssociated = true;
        fNativeKeyInstalled = fKeysInstalled;
        fLastApBeacons = fApBeacons;
        fBeaconIdle = 0;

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
        bss->channelSpec = (uint16_t)((fNativeChannel <= 14 ? 0x1000 : 0x5000) |
                                      (fNativeChannel & 0xff));
        bss->ssidLength = fNativeSsidLen;
        memcpy(bss->ssid, fNativeSsid, fNativeSsidLen);
        bss->channel = (uint8_t)fNativeChannel;
        memcpy(bss->bssid, fNativeBssid, 6);
        bss->rssi = -55;
        bss->noise = -95;
        bss->snr = 40;
        bss->interval = 100;
        bss->capability = 0x0411;
        for (UInt32 i = 0; i < fBssCount; i++) {
            if (memcmp(fBssCache[i].bssid, fNativeBssid, 6) == 0) {
                bss->capability = fBssCap[i];
                break;
            }
        }
        bss->flags = kWclFlagSsidPresent | kWclFlagRssiValid;
        UInt32 len = sizeof(*bss);
        if (fNativeRsnLen > 0 && fNativeRsnLen <= 64 &&
            len + 2 + fNativeRsnLen <= sizeof(fWclBssInfo)) {
            fWclBssInfo[len++] = 0x30;
            fWclBssInfo[len++] = (UInt8)fNativeRsnLen;
            memcpy(fWclBssInfo + len, fNativeRsnIe, fNativeRsnLen);
            len += fNativeRsnLen;
        }
        bss->ieLength = len - sizeof(*bss);
        fWclBssInfoLen = len;

        WclAssociationEvent assoc;
        memset(&assoc, 0, sizeof(assoc));
        memcpy(assoc.bssid, fNativeBssid, 6);
        postMessage(fAirIf, kWclMsgAssocComplete, &assoc, sizeof(assoc), true);

        WclLinkStatusEvent link;
        memset(&link, 0, sizeof(link));
        memcpy(link.bssid, fNativeBssid, 6);
        link.up = 1;
        link.reason = 255;
        postMessage(fAirIf, kWclMsgLinkStatus, &link, sizeof(link), true);

        WclFirstBeaconEvent beacon;
        memset(&beacon, 0, sizeof(beacon));
        memcpy(beacon.peer.bssid, fNativeBssid, 6);
        postMessage(fAirIf, kWclMsgFirstBeacon, &beacon, sizeof(beacon), true);

        WclConnectionEvent conn;
        memset(&conn, 0, sizeof(conn));
        memcpy(conn.peers[0].bssid, fNativeBssid, 6);
        postMessage(fAirIf, kWclMsgConnectComplete, &conn, sizeof(conn), true);

        // Publish the interface as running only after the WCL join events,
        // then let BSD start queueing DHCP/ARP.
        nativeLinkUp(true);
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
        postMessage(fAirIf, kWclMsgConnectComplete, &conn, sizeof(conn), true);
        nativeLinkUp(false);
        IOLog("RTL8192EEAirport: WCL join failed (state %u)\n", fWpaState);
    }
}

void RTL8192EE::nativePostDriverAvailable(bool ready) {
    if (!fAirIf)
        return;
    uint32_t reset = ready ? 1 : 0;
    postMessage(fAirIf, kWclMsgResetInterface, &reset, sizeof(reset), true);

    WclDriverAvailability avail;
    memset(&avail, 0, sizeof(avail));
    avail.version = 3;
    avail.available = ready ? 1 : 0;
    avail.reason = ready ? 0xe0821803 : 0xe0821804;
    postMessage(fAirIf, kWclMsgDriverAvailable, &avail, sizeof(avail), true);
    IOLog("RTL8192EEAirport: WCL driver available=%d\n", ready ? 1 : 0);
}
