# RTL8192EE firmware

`rtl8192eefw.bin` is the RTL8192EE firmware blob used by the Linux
`rtlwifi`/`rtl8192ee` driver (GPLv2, © Realtek / Larry Finger et al.).

`build.sh` embeds this file into the kext as a C array because the kernel
cannot read files at runtime. The same blob is also copied to
`RTL8192EE.kext/Contents/Resources/rtl8192eefw.bin` for reference.

Source: Linux `linux-firmware` / `rtlwifi` firmware tree.
