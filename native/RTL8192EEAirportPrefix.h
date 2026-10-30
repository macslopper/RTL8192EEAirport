//
//  RTL8192EEAirportPrefix.h
//
//  Include order required by the reverse-engineered IO80211Family v2
//  (macOS 26 / Tahoe) headers. The headers in native/include/Airport come
//  from the GPL-2.0 AirportItlwm project's Tahoe branch (qcwap/钟先耀,
//  kgp-macPro fork). They are declarations only; this driver implementation
//  is ours.
//
//  Order matters:
//    apple80211_*   -> IO80211LinkState, apple80211_channel, key structs
//    apple_private_spi.h -> ifnet_init_eparams (removed from the public KPI)
//    Skywalk class chain -> InfraInterface -> ControllerV2 (forward decls)
//    -> InfraProtocol (needs the complete InfraInterface base)
//

#ifndef RTL8192EE_AIRPORT_PREFIX_H
#define RTL8192EE_AIRPORT_PREFIX_H

#include <IOKit/IOService.h>
#include <net/ethernet.h>
#include <net/if_ether.h>

#include <Airport/apple80211_ioctl.h>
#include <Airport/apple80211_var.h>
#include <Airport/apple_private_spi.h>

#include <Airport/CCLogStream.h>
#include <Airport/macOS26/FaultReporter.h>
#include <Airport/macOS26/IO80211SkywalkInterface.h>
#include <Airport/macOS26/IO80211InfraInterface.h>
#include <Airport/macOS26/IO80211ControllerV2.h>
#include <Airport/macOS26/IO80211InfraProtocol.h>

#endif /* RTL8192EE_AIRPORT_PREFIX_H */
