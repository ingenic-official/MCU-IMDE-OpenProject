#ifndef LDASH_INTERNAL_H
#define LDASH_INTERNAL_H

#include "ldash_layout.h"
#include "ldash_assets.h"

extern const uint8_t media_spectrum_a8[24][4];

/** Trigger warning animations from pull-based shell diagnostics. */
void ldash_warning_effect_highbeam(void);
void ldash_warning_effect_abs_tc(void);
void ldash_set_christmas_tell_tales(bool enabled, bool lowbeam,
                                    uint8_t aux);

#endif
