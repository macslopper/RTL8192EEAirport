# RTL8192EE Firmware

`rtl8192eefw.bin` is the redistributable Realtek RTL8192EE binary firmware blob
from Linux `linux-firmware` (`rtlwifi/rtl8192eefw.bin`), governed by
[`LICENCE.rtlwifi_firmware.txt`](LICENCE.rtlwifi_firmware.txt)
(Copyright (c) 2010, Realtek Semiconductor Corporation).

`build.sh` embeds this file into `RTL8192EEAirport.kext` as a C array because
the kernel cannot read files at runtime. The same blob is also copied to
`RTL8192EEAirport.kext/Contents/Resources/rtl8192eefw.bin` for reference.

Source: Linux `linux-firmware` / `rtlwifi` firmware tree.
