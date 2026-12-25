/* SPDX-License-Identifier: Apache-2.0 */
/*
 * no_ch375.c - a stand-in for WCH's CH375DLL64.dll that finds no device.
 *
 * On 64-bit Windows wchisp asks that library first and stops if it is missing,
 * even when the bootloader has the WinUSB driver that wchisp would use next.
 * Next to wchisp.exe this one says "none here", and wchisp goes on to WinUSB.
 * Not needed where WCH's own driver is installed (README.md, "Set-up").
 *
 *   clang -target x86_64-pc-windows-msvc -O2 -ffreestanding -nostdlib -shared
 *         -fuse-ld=lld -Wl,-noentry -o CH375DLL64.dll no_ch375.c
 */

#define API __declspec(dllexport)

API unsigned int CH375GetVersion(void) { return 0u; }
API unsigned int CH375GetDrvVersion(void) { return 0u; }
API unsigned int CH375OpenDevice(unsigned int i) { (void)i; return 0xFFFFFFFFu; }
API void CH375CloseDevice(unsigned int i) { (void)i; }
API int CH375GetDeviceDescr(unsigned int i, void *d, unsigned int *n)
{
	(void)i;
	(void)d;
	(void)n;
	return 0;
}
