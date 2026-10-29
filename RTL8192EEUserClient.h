//
//  RTL8192EEUserClient.h
//  Control channel for a future HeliPort-style app.
//  Selectors: 0 = getStatus (RTL8192EEStatus out)
//             1 = getMac (6 bytes out)
//             2 = getDebug (RTL8192EEDebug out)
//             3 = sendProbe (no data; transmits one probe request)
//

#ifndef RTL8192EE_USERCLIENT_H
#define RTL8192EE_USERCLIENT_H

#include <IOKit/IOUserClient.h>

class RTL8192EE;

class RTL8192EEUserClient : public IOUserClient {
    OSDeclareDefaultStructors(RTL8192EEUserClient);

private:
    RTL8192EE *fProvider;
    task_t     fTask;

public:
    virtual bool start(IOService *provider) APPLE_KEXT_OVERRIDE;
    virtual IOReturn clientClose() APPLE_KEXT_OVERRIDE;
    virtual bool initWithTask(task_t owningTask, void *securityID,
                              UInt32 type) APPLE_KEXT_OVERRIDE;

#if __MAC_OS_X_VERSION_MIN_REQUIRED >= __MAC_10_5
    virtual IOReturn externalMethod(uint32_t selector,
                                    IOExternalMethodArguments *arguments,
                                    IOExternalMethodDispatch *dispatch = 0,
                                    OSObject *target = 0,
                                    void *reference = 0) APPLE_KEXT_OVERRIDE;
#endif

private:
    IOReturn getStatus(IOExternalMethodArguments *args);
    IOReturn getMac(IOExternalMethodArguments *args);
    IOReturn getDebug(IOExternalMethodArguments *args);
    IOReturn sendProbe(IOExternalMethodArguments *args);
    IOReturn getScan(IOExternalMethodArguments *args);
    IOReturn connectSsid(IOExternalMethodArguments *args);
    IOReturn connectSsidWpa2(IOExternalMethodArguments *args);
    IOReturn getConnect(IOExternalMethodArguments *args);
    IOReturn reinit(IOExternalMethodArguments *args);
    IOReturn regIo(IOExternalMethodArguments *args);
    IOReturn setKnobs(IOExternalMethodArguments *args);
    IOReturn loopback(IOExternalMethodArguments *args);
    IOReturn sweep(IOExternalMethodArguments *args);
    IOReturn setData(IOExternalMethodArguments *args);
    IOReturn labArp(IOExternalMethodArguments *args);
    IOReturn labDhcp(IOExternalMethodArguments *args);
    IOReturn labProbe(IOExternalMethodArguments *args);
};

enum {
    kRTL8192EEUCGetStatus = 0,
    kRTL8192EEUCGetMac    = 1,
    kRTL8192EEUCGetDebug  = 2,
    kRTL8192EEUCProbeRequest = 3,
    kRTL8192EEUCGetScan   = 4,
    kRTL8192EEUCConnect   = 5,
    kRTL8192EEUCGetConnect = 6,
    kRTL8192EEUCReinit   = 7,
    kRTL8192EEUCRegIo    = 8,
    kRTL8192EEUCSetKnobs = 9,
    kRTL8192EEUCLoopback = 10,
    kRTL8192EEUCSweep    = 11,
    kRTL8192EUCSetData   = 12,
    kRTL8192EULabArp     = 13,
    kRTL8192EULabDhcp    = 14,
    kRTL8192EULabProbe   = 15,
    kRTL8192EEUCConnectWpa2 = 16,
};

#endif /* RTL8192EE_USERCLIENT_H */
