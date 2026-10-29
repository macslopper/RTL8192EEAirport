//
//  RTL8192EEUserClient.cpp
//

#include "RTL8192EEUserClient.h"
#include "RTL8192EE.h"
#include <IOKit/IOLib.h>

#define super IOUserClient
OSDefineMetaClassAndStructors(RTL8192EEUserClient, IOUserClient);

bool RTL8192EEUserClient::initWithTask(task_t owningTask, void *securityID,
                                       UInt32 type) {
    if (!super::initWithTask(owningTask, securityID, type))
        return false;
    fTask = owningTask;
    fProvider = nullptr;
    return true;
}

bool RTL8192EEUserClient::start(IOService *provider) {
    RTL8192EE *drv = OSDynamicCast(RTL8192EE, provider);
    if (!drv)
        return false;
    if (!super::start(provider))
        return false;
    fProvider = drv;
    fProvider->retain();
    return true;
}

IOReturn RTL8192EEUserClient::clientClose() {
    if (fProvider) {
        fProvider->release();
        fProvider = nullptr;
    }
    // super::clientClose() terminates us; do not touch `this` after.
    return super::clientClose();
}

#if __MAC_OS_X_VERSION_MIN_REQUIRED >= __MAC_10_5
IOReturn RTL8192EEUserClient::externalMethod(uint32_t selector,
                                             IOExternalMethodArguments *arguments,
                                             IOExternalMethodDispatch *dispatch,
                                             OSObject *target,
                                             void *reference) {
    if (!fProvider || !arguments)
        return kIOReturnNotAttached;
    switch (selector) {
        case kRTL8192EEUCGetStatus: return getStatus(arguments);
        case kRTL8192EEUCGetMac:    return getMac(arguments);
        case kRTL8192EEUCGetDebug:  return getDebug(arguments);
        case kRTL8192EEUCProbeRequest: return sendProbe(arguments);
        case kRTL8192EEUCGetScan:   return getScan(arguments);
        case kRTL8192EEUCConnect:   return connectSsid(arguments);
        case kRTL8192EEUCGetConnect: return getConnect(arguments);
        case kRTL8192EEUCReinit:    return reinit(arguments);
        case kRTL8192EEUCRegIo:     return regIo(arguments);
        case kRTL8192EEUCSetKnobs:  return setKnobs(arguments);
        case kRTL8192EEUCLoopback:  return loopback(arguments);
        case kRTL8192EEUCSweep:     return sweep(arguments);
        case kRTL8192EUCSetData:    return setData(arguments);
        case kRTL8192EULabArp:      return labArp(arguments);
        case kRTL8192EULabDhcp:     return labDhcp(arguments);
        case kRTL8192EULabProbe:    return labProbe(arguments);
        case kRTL8192EEUCConnectWpa2: return connectSsidWpa2(arguments);
        default:                    return kIOReturnUnsupported;
    }
}
#endif

IOReturn RTL8192EEUserClient::getStatus(IOExternalMethodArguments *args) {
    if (!args || !args->structureOutput ||
        args->structureOutputSize < sizeof(RTL8192EEStatus))
        return kIOReturnBadArgument;
    RTL8192EEStatus s;
    fProvider->fillStatus(&s);
    memcpy(args->structureOutput, &s, sizeof(s));
    return kIOReturnSuccess;
}

IOReturn RTL8192EEUserClient::getMac(IOExternalMethodArguments *args) {
    if (!args || !args->structureOutput || args->structureOutputSize < 6)
        return kIOReturnBadArgument;
    UInt8 mac[6];
    if (!fProvider->copyMac(mac))
        return kIOReturnNotReady;
    memcpy(args->structureOutput, mac, 6);
    return kIOReturnSuccess;
}

IOReturn RTL8192EEUserClient::getDebug(IOExternalMethodArguments *args) {
    if (!args || !args->structureOutput ||
        args->structureOutputSize < sizeof(RTL8192EEDebug))
        return kIOReturnBadArgument;
    RTL8192EEDebug d;
    fProvider->fillDebug(&d);
    memcpy(args->structureOutput, &d, sizeof(d));
    return kIOReturnSuccess;
}

IOReturn RTL8192EEUserClient::sendProbe(IOExternalMethodArguments *args) {
    if (!args)
        return kIOReturnBadArgument;
    return fProvider->sendProbeRequest();
}

IOReturn RTL8192EEUserClient::getScan(IOExternalMethodArguments *args) {
    if (!args || !args->structureOutput ||
        args->structureOutputSize < sizeof(RTL8192EEScan))
        return kIOReturnBadArgument;
    RTL8192EEScan s;
    if (!fProvider->copyScan(&s))
        return kIOReturnError;
    memcpy(args->structureOutput, &s, sizeof(s));
    return kIOReturnSuccess;
}

IOReturn RTL8192EEUserClient::connectSsid(IOExternalMethodArguments *args) {
    // Input: { UInt8 len; char ssid[32] }. Scalar outputs: [0] = success,
    // [1] = AID. Blocks up to ~4s for the two responses (control tool).
    if (!args || !args->structureInput || args->structureInputSize < 1)
        return kIOReturnBadArgument;
    const UInt8 *in = (const UInt8 *)args->structureInput;
    UInt8 len = in[0];
    if (len == 0 || len > 32 || args->structureInputSize < (uint32_t)(1 + len))
        return kIOReturnBadArgument;
    UInt32 aid = 0;
    IOReturn kr = fProvider->connectSsid((const char *)(in + 1), len, &aid);
    if (args->scalarOutput && args->scalarOutputCount >= 2) {
        args->scalarOutput[0] = (kr == kIOReturnSuccess) ? 1 : 0;
        args->scalarOutput[1] = aid;
    }
    return kr;
}

IOReturn RTL8192EEUserClient::connectSsidWpa2(IOExternalMethodArguments *args) {
    // Input: { UInt8 ssidLen; char ssid[ssidLen];
    //          UInt8 passLen; char passphrase[passLen] }.
    // The passphrase is never logged. Scalar outputs: [0] = success,
    // [1] = AID. Blocks through association and the EAPOL 4-way (<= ~6 s).
    if (!args || !args->structureInput || args->structureInputSize < 2)
        return kIOReturnBadArgument;
    const UInt8 *in = (const UInt8 *)args->structureInput;
    UInt32 size = args->structureInputSize;
    UInt8 ssidLen = in[0];
    if (ssidLen == 0 || ssidLen > 32 || 1 + (UInt32)ssidLen + 1 > size)
        return kIOReturnBadArgument;
    UInt32 passPos = 1 + (UInt32)ssidLen;
    UInt8 passLen = in[passPos];
    if (passLen < 8 || passLen > 64 ||
        passPos + 1 + (UInt32)passLen > size)
        return kIOReturnBadArgument;

    UInt32 aid = 0;
    IOReturn kr = fProvider->connectSsidWpa2(
        (const char *)(in + 1), ssidLen,
        (const char *)(in + passPos + 1), passLen, &aid);
    if (args->scalarOutput && args->scalarOutputCount >= 2) {
        args->scalarOutput[0] = (kr == kIOReturnSuccess) ? 1 : 0;
        args->scalarOutput[1] = aid;
    }
    return kr;
}

IOReturn RTL8192EEUserClient::getConnect(IOExternalMethodArguments *args) {
    if (!args || !args->structureOutput ||
        args->structureOutputSize < sizeof(RTL8192EEConnect))
        return kIOReturnBadArgument;
    RTL8192EEConnect c;
    fProvider->copyConnect(&c);
    memcpy(args->structureOutput, &c, sizeof(c));
    return kIOReturnSuccess;
}

IOReturn RTL8192EEUserClient::reinit(IOExternalMethodArguments *args) {
    // Full hardware re-init without unloading the kext. Blocks ~1s.
    return fProvider->reinitHardware();
}
IOReturn RTL8192EEUserClient::regIo(IOExternalMethodArguments *args) {
    // Scalars: [0]=op(0 read/1 write), [1]=space(0 MAC 1 BB 2 RF-A 3 RF-B),
    // [2]=addr, [3]=value. Scalar output [0] = previous value.
    if (!args || args->scalarInputCount < 4 || !args->scalarOutput ||
        args->scalarOutputCount < 1)
        return kIOReturnBadArgument;
    UInt32 prev = 0;
    IOReturn kr = fProvider->regIo((UInt32)args->scalarInput[0],
                                   (UInt32)args->scalarInput[1],
                                   (UInt32)args->scalarInput[2],
                                   (UInt32)args->scalarInput[3], &prev);
    args->scalarOutput[0] = prev;
    return kr;
}

IOReturn RTL8192EEUserClient::setKnobs(IOExternalMethodArguments *args) {
    // [0]=macid [1]=rate [2]=rateId [3]=txpause [4]=txoff
    // (-1 keeps the current value; [4] may be omitted)
    if (!args || args->scalarInputCount < 4)
        return kIOReturnBadArgument;
    SInt32 txoff = -1;
    if (args->scalarInputCount >= 5)
        txoff = (SInt32)args->scalarInput[4];
    fProvider->setTxKnobs((UInt32)args->scalarInput[0],
                          (UInt32)args->scalarInput[1],
                          (UInt32)args->scalarInput[2],
                          (SInt32)args->scalarInput[3], txoff);
    return kIOReturnSuccess;
}

IOReturn RTL8192EEUserClient::loopback(IOExternalMethodArguments *args) {
    if (!args || args->scalarInputCount < 1)
        return kIOReturnBadArgument;
    fProvider->setLoopback((UInt32)args->scalarInput[0]);
    return kIOReturnSuccess;
}

IOReturn RTL8192EEUserClient::sweep(IOExternalMethodArguments *args) {
    if (!fProvider->sweepChannels(110))
        return kIOReturnNotReady;
    return kIOReturnSuccess;
}

IOReturn RTL8192EEUserClient::setData(IOExternalMethodArguments *args) {
    if (!args || args->scalarInputCount < 1)
        return kIOReturnBadArgument;
    fProvider->setDataMode((UInt32)args->scalarInput[0]);
    return kIOReturnSuccess;
}

IOReturn RTL8192EEUserClient::labArp(IOExternalMethodArguments *args) {
    // [0]=target IPv4 (host order), [1]=source IPv4, [2]=qsel,
    // [3]=protected, [4]=unicast, [5]=QoS, [6]=ring (0=MGNT, 1=BE). Sends
    // one ARP request; no BSD link is brought up.
    if (!args || args->scalarInputCount < 1)
        return kIOReturnBadArgument;
    UInt32 tpa = (UInt32)args->scalarInput[0];
    UInt32 spa = (args->scalarInputCount > 1) ? (UInt32)args->scalarInput[1]
                                              : 0;
    UInt32 qsel = (args->scalarInputCount > 2) ? (UInt32)args->scalarInput[2]
                                               : 0x12;
    UInt32 protect = (args->scalarInputCount > 3) ? (UInt32)args->scalarInput[3]
                                                   : 0;
    UInt32 unicast = (args->scalarInputCount > 4) ? (UInt32)args->scalarInput[4]
                                                   : 0;
    UInt32 qos = (args->scalarInputCount > 5) ? (UInt32)args->scalarInput[5]
                                              : 0;
    UInt32 ring = (args->scalarInputCount > 6) ? (UInt32)args->scalarInput[6]
                                               : 0;
    return fProvider->labSendArp(tpa, spa, qsel, protect, unicast, qos, ring);
}

IOReturn RTL8192EEUserClient::labDhcp(IOExternalMethodArguments *args) {
    // Optional [0] = firmware queue select (default 0x12 = QSLT_MGNT, so a
    // data frame rides the MGNT ring exactly like a management frame; 0x00
    // = QSLT_BE, what Linux would use for data).
    UInt32 qsel = (args && args->scalarInputCount > 0)
                    ? (UInt32)args->scalarInput[0] : 0x12;
    return fProvider->labSendDhcp(qsel);
}

IOReturn RTL8192EEUserClient::labProbe(IOExternalMethodArguments *args) {
    // Optional [0] = probe mode (default 3 = MACID/BSSID + RRSR, the exact
    // setDataLink hardware state). Does not bring the BSD link up.
    UInt32 mode = (args && args->scalarInputCount > 0)
                    ? (UInt32)args->scalarInput[0] : 3;
    return fProvider->labProbe(mode);
}
