/* SPDX-License-Identifier: Apache-2.0 */
#ifndef SCALE_PROVENANCE_H_
#define SCALE_PROVENANCE_H_
#include <stdbool.h>
#include <stdint.h>

int scale_provenance_init(uint16_t devnum, uint8_t resolution, uint8_t empty_threshold);
int scale_provenance_serve(void);
int scale_provenance_reading(uint32_t stable_c64, uint16_t weight_kg_100,
			     bool unloaded_between, bool zeroed_unloaded, bool loaded_tare);
int scale_provenance_zero(uint32_t zero_c64, bool unloaded);
void scale_provenance_invalidate(void);
void scale_provenance_unloaded(uint32_t at_c64);
int scale_provenance_calibrate(uint8_t method);

#endif
