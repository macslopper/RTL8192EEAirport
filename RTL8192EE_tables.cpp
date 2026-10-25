//
//  RTL8192EE_tables.cpp
//  PHY/MAC/RF configuration tables for v0.6 RX bring-up.
//
//  Table data: generated into RTL8192EE_tables_gen.h from Linux rtlwifi
//  rtl8192ee/table.c (GPLv2). Application logic below mirrors
//  _rtl92ee_phy_config_mac_with_headerfile / phy_config_bb_with_hdr_file /
//  the RADIO apply loops, with two deliberate omissions noted at each site:
//  the PG (power-group) file (TX power only) and crystal-cap programming
//  done separately in bbTables() from live EFUSE data.
//

#include "RTL8192EE.h"
#include "RTL8192EE_tables_gen.h"

#include <IOKit/IOLib.h>

void RTL8192EE::cfgBbReg(UInt32 addr, UInt32 data) {
    // Verbatim _rtl92ee_config_bb_reg (mdelay -> IOSleep, udelay -> IODelay).
    if (addr == 0xFE)
        IOSleep(50);
    else if (addr == 0xFD)
        IOSleep(5);
    else if (addr == 0xFC)
        IOSleep(1);
    else if (addr == 0xFB)
        IODelay(50);
    else if (addr == 0xFA)
        IODelay(5);
    else if (addr == 0xF9)
        IODelay(1);
    else
        bbWrite(addr, MASKDWORD, data);
    IODelay(1);
}

void RTL8192EE::cfgRfReg(int path, UInt32 addr, UInt32 data) {
    // Verbatim _rtl92ee_config_rf_reg (delays mapped as above).
    if (addr == 0xFE || addr == 0xFFE) {
        IOSleep(50);
        return;
    }
    rfWrite(path, addr, RFREG_OFFSET_MASK, data);
    IODelay(1);
    if (addr == 0xB6) {
        UInt32 getvalue;
        UInt8 count = 0;
        getvalue = rfRead(path, addr, MASKDWORD);
        IODelay(1);
        while ((getvalue >> 8) != (data >> 8)) {
            count++;
            rfWrite(path, addr, RFREG_OFFSET_MASK, data);
            IODelay(1);
            getvalue = rfRead(path, addr, MASKDWORD);
            if (count > 5)
                break;
        }
        if (count > 0)
            IOLog("RTL8192EE: RF 0xB6 path %d settled after %u retries\n",
                  path, count);
    }
    if (addr == 0xB2) {
        UInt32 getvalue;
        UInt8 count = 0;
        getvalue = rfRead(path, addr, MASKDWORD);
        IODelay(1);
        while (getvalue != data) {
            count++;
            rfWrite(path, addr, RFREG_OFFSET_MASK, data);
            IODelay(1);
            rfWrite(path, 0x18, RFREG_OFFSET_MASK, 0x0FC07);
            IODelay(1);
            getvalue = rfRead(path, addr, MASKDWORD);
            if (count > 5)
                break;
        }
        if (count > 0)
            IOLog("RTL8192EE: RF 0xB2 path %d settled after %u retries (channel reasserted after)\n",
                  path, count);
    }
}

bool RTL8192EE::checkTableCondition(UInt32 cond) {
    // All 12 branch openers in these tables are 0xCDCDCDCD (always true,
    // verified at generation). Anything else is skipped rather than risk
    // applying a board-specific branch to the wrong card.
    return cond == 0xCDCDCDCD;
}

void RTL8192EE::applyBbArray(const UInt32 *a, unsigned nPairs, const char *name) {
    unsigned applied = 0, skipped = 0;
    unsigned n = nPairs * 2;
    unsigned i = 0;
    while (i + 1 < n) {
        UInt32 v1 = a[i], v2 = a[i + 1];
        if (v1 < 0xCDCDCDCD) {
            cfgBbReg(v1, v2);
            applied++;
            i += 2;
        } else if (!checkTableCondition(v1)) {
            i += 2;
            while (i + 1 < n && a[i + 1] != 0xDEAD)
                i += 2;
            i += 2;
            skipped++;
        } else {
            i += 2;
            while (i + 1 < n && a[i + 1] != 0xDEAD &&
                   a[i + 1] != 0xCDEF && a[i + 1] != 0xCDCD) {
                cfgBbReg(a[i], a[i + 1]);
                applied++;
                i += 2;
            }
            while (i + 1 < n && a[i + 1] != 0xDEAD)
                i += 2;
            i += 2;
        }
    }
    IOLog("RTL8192EE: BB table %s: applied %u pairs\n", name, applied);
}

void RTL8192EE::applyRfArray(int path, const UInt32 *a, unsigned nPairs,
                             const char *name) {
    unsigned applied = 0;
    unsigned n = nPairs * 2;
    unsigned i = 0;
    while (i + 1 < n) {
        UInt32 v1 = a[i], v2 = a[i + 1];
        if (v1 < 0xCDCDCDCD) {
            cfgRfReg(path, v1, v2);
            applied++;
            i += 2;
        } else if (!checkTableCondition(v1)) {
            i += 2;
            while (i + 1 < n && a[i + 1] != 0xDEAD)
                i += 2;
            i += 2;
        } else {
            i += 2;
            while (i + 1 < n && a[i + 1] != 0xDEAD &&
                   a[i + 1] != 0xCDEF && a[i + 1] != 0xCDCD) {
                cfgRfReg(path, a[i], a[i + 1]);
                applied++;
                i += 2;
            }
            while (i + 1 < n && a[i + 1] != 0xDEAD)
                i += 2;
            i += 2;
        }
    }
    IOLog("RTL8192EE: RF table %s: applied %u pairs\n", name, applied);
}

bool RTL8192EE::macTables() {
    // Verbatim _rtl92ee_phy_config_mac_with_headerfile: plain byte writes.
    for (unsigned i = 0; i < kMacArrayPairsCount; i++) {
        UInt32 off = kMacArrayPairs[i * 2];
        UInt32 val = kMacArrayPairs[i * 2 + 1];
        if (off >= fBar0Size) {
            IOLog("RTL8192EE: MAC table offset 0x%x out of BAR, aborting\n", off);
            return false;
        }
        regWrite8(off, (UInt8)(val & 0xFF));
    }
    IOLog("RTL8192EE: MAC table done (%u pairs)\n", kMacArrayPairsCount);
    return true;
}

bool RTL8192EE::bbTables() {
    // PHY_REG + AGC_TAB (PG power file skipped: TX-only; crystal from EFUSE).
    applyBbArray(kPhyRegArrayPairs, kPhyRegArrayPairsCount, "PHY_REG");
    applyBbArray(kAgcTabArrayPairs, kAgcTabArrayPairsCount, "AGC_TAB");
    UInt8 sec[8];
    if (efuseReadSection(23, sec)) {
        UInt8 cap = (UInt8)(sec[1] & 0x3F); // EEPROM_XTAL_92E = 0xB9
        bbWrite(REG_MAC_PHY_CTRL, 0xFFF000, cap | (cap << 6));
        IOLog("RTL8192EE: crystal cap 0x%02x from EFUSE\n", cap);
    } else {
        IOLog("RTL8192EE: crystal cap unreadable, keeping default\n");
    }
    return true;
}

bool RTL8192EE::rfTables() {
    applyRfArray(0, kRadioaArrayPairs, kRadioaArrayPairsCount, "RADIO_A");
    applyRfArray(1, kRadiobArrayPairs, kRadiobArrayPairsCount, "RADIO_B");
    return true;
}
