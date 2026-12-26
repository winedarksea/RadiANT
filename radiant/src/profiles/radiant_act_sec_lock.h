/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_act_sec_lock.h - the Equipment Component code's calls into radiant_sec,
 * in an image that also has CONFIG_RADIANT_SEC.
 *
 * radiant_sec_aes.c keeps one AES key schedule for the whole image. RADIANT_SEC uses
 * it under api_lock, and this code under its application's own lock, so either could
 * change the key in the middle of the other's block. With CONFIG_RADIANT_ACT_SEC_LOCK
 * each call here takes api_lock too (radiant_ant.c). Nothing inside calls back, so
 * api_lock is always the last lock taken, as in every radiant_ant_*() call.
 *
 * Include it after radiant_sec.h, in every ACT file that uses a key.
 */
#ifndef RADIANT_ACT_SEC_LOCK_H_
#define RADIANT_ACT_SEC_LOCK_H_

#include <radiant/radiant_sec.h>

#if defined(CONFIG_RADIANT_ACT_SEC_LOCK)

void radiant_act_port_sec_lock(void);
void radiant_act_port_sec_unlock(void);

static inline int act_sec_unlock(int rc)
{
	radiant_act_port_sec_unlock();
	return rc;
}

/* A macro's own name inside it is not expanded again: these are the real functions. */
#define radiant_sec_key_import(...)                                                  \
	(radiant_act_port_sec_lock(), act_sec_unlock(radiant_sec_key_import(__VA_ARGS__)))
#define radiant_sec_cmac(...)                                                        \
	(radiant_act_port_sec_lock(), act_sec_unlock(radiant_sec_cmac(__VA_ARGS__)))
#define radiant_sec_cmac_init(...)                                                   \
	(radiant_act_port_sec_lock(), act_sec_unlock(radiant_sec_cmac_init(__VA_ARGS__)))
#define radiant_sec_cmac_update(...)                                                 \
	(radiant_act_port_sec_lock(), act_sec_unlock(radiant_sec_cmac_update(__VA_ARGS__)))
#define radiant_sec_cmac_final(...)                                                  \
	(radiant_act_port_sec_lock(), act_sec_unlock(radiant_sec_cmac_final(__VA_ARGS__)))
#define radiant_sec_kdf(...)                                                         \
	(radiant_act_port_sec_lock(), act_sec_unlock(radiant_sec_kdf(__VA_ARGS__)))
#define radiant_sec_ctr_xor(...)                                                     \
	(radiant_act_port_sec_lock(), act_sec_unlock(radiant_sec_ctr_xor(__VA_ARGS__)))
#define radiant_sec_key_destroy(k)                                                   \
	(radiant_act_port_sec_lock(), radiant_sec_key_destroy(k),                    \
	 radiant_act_port_sec_unlock())

#endif /* CONFIG_RADIANT_ACT_SEC_LOCK */

#endif /* RADIANT_ACT_SEC_LOCK_H_ */
