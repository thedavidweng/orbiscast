// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
/* Normal worker builds discover gate addresses at runtime and exclude the
 * legacy table below. Explicit firmware diagnostics retain their measured
 * private ABI. Every kernel patch is checked before the first write. */
#include <stdint.h>
#include <stddef.h>

#define PBS_PS4_GATE_COUNT 6u
#define PBS_PS4_ACMGR_SIGNATURE_MAX 8u
#define PBS_PS4_LATCH_SITE_COUNT 1u

typedef enum {
  PBS_PS4_LAYOUT_GENERIC = 0,
  PBS_PS4_LAYOUT_672 = 1,
} pbs_ps4_layout_variant;

#define PBS_PS4_WORKER_CAVE_LEGACY (1u << 0)
#define PBS_PS4_WORKER_CAVE_EXEC   (1u << 1)
#define PBS_PS4_WORKER_MMAP        (1u << 2)

typedef struct {
  unsigned offset;
  unsigned char before[8], after[8];
  size_t size;
} pbs_ps4_gate;
typedef struct {
  unsigned offset, size;
  unsigned char before[16], after[16];
} pbs_ps4_text_site;

typedef struct pbs_ps4_firmware {
  const char *name;
  uint32_t version, version_mask;
  unsigned acmgr_offset;
  unsigned char acmgr_signature_size;
  unsigned char acmgr_signature[PBS_PS4_ACMGR_SIGNATURE_MAX];
  pbs_ps4_gate gates[PBS_PS4_GATE_COUNT];
  unsigned avcap_init_offset, avcap_trap_offset;
  unsigned ready_delta, dequeue_delta, consume_delta;
  unsigned ring_state_offset;
  unsigned rp_nn_socket, rp_vtable, rp_data, rp_data_size, rp_ensure_open;
  /* Read-only SceAvCapture diagnostics, never patch targets. */
  unsigned capture_flags, capture_slots, capture_check, capture_caps;
  unsigned capture_object_head, capture_profile2_vtable; /* read-only failure snapshot */
  unsigned char capture_check_signature[16], capture_caps_signature[16];
  pbs_ps4_text_site capture_latch_sites[PBS_PS4_LATCH_SITE_COUNT]; /* experimental Open-only patch */
  unsigned layout_variant;
  unsigned worker_caps;
} pbs_ps4_firmware;

const pbs_ps4_firmware *pbs_ps4_firmware_find(uint32_t version);

static inline intptr_t pbs_ps4_firmware_trap(const pbs_ps4_firmware *p,
                                            intptr_t init) {
  (void)p; (void)init;
  return 0; /* Must be discovered from live import stubs, never guessed. */
}
