#ifndef ORBISCAST_HOOK_JUMP_H
#define ORBISCAST_HOOK_JUMP_H

#include <stdint.h>
#include <string.h>

/* GoldHEN's x32 detour silently switches to hooking a leading jmp's target, so
 * follow it first and inspect the code that will really be patched. */
static inline const uint8_t *hook_follow_jumps(const uint8_t *fn) {
  for (int i = 0; i < 4 && fn[0] == 0xE9; i++) {
    int32_t rel;
    memcpy(&rel, fn + 1, sizeof(rel));
    fn += 5 + (intptr_t)rel;
  }
  return fn;
}

/* The SDK truncates a jmp rel32 displacement without checking its range. */
static inline int hook_rel32_reaches(uint64_t jump_at, uint64_t target) {
  int64_t disp = (int64_t)(target - (jump_at + 5u));
  return disp >= INT32_MIN && disp <= INT32_MAX;
}

#endif
