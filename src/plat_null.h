/* plat_null.h -- what the headless platform's renderer logged. For tests.
 * Public domain (CC0). */
#ifndef HXU_PLAT_NULL_H
#define HXU_PLAT_NULL_H

#include "hxu_internal.h"

enum { HXU_NULL_BEGIN, HXU_NULL_END, HXU_NULL_QUAD, HXU_NULL_SCISSOR, HXU_NULL_TARGET };

typedef struct {
    int      kind;
    int      target;      /* 0 = the screen, else a cache texture's id */
    hxu_quad q;
    int      r[4], has_r;
} hxu_null_entry;

#define HXU_NULL_LOG 4096
typedef struct {
    hxu_null_entry e[HXU_NULL_LOG];
    int n, dropped, frames, mask_updates, image_updates;
} hxu_null_log;

hxu_null_log *hxu_null_log_of(hxu *ui);
void          hxu_null_log_clear(hxu *ui);
int           hxu_null_presents(hxu *ui);

#endif
