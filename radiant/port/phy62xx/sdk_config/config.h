/* SPDX-License-Identifier: Apache-2.0 */
/*
 * config.h - the application settings header that the PHY62xx SDK's own
 * headers include (components/inc/version.h). RadiANT's PHY62xx builds need
 * none of its settings, so this only names the chip package, which picks
 * the SDK's transmit power table. Ours, not the vendor's.
 */
#ifndef RADIANT_PHY62XX_SDK_CONFIG_H_
#define RADIANT_PHY62XX_SDK_CONFIG_H_

/* The PB-03F's PHY6252 is the QFN32 package; for a TSOP16 part,
 * pass this as 2 (__DEF_CHIP_TSOP16__) and RADIANT_PHY62XX_POWER_TSOP16 to the
 * compiler. Nothing in this repository does. */
#ifndef SDK_VER_CHIP
#define SDK_VER_CHIP 1
#endif

#endif /* RADIANT_PHY62XX_SDK_CONFIG_H_ */
