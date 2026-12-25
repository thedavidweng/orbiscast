// SPDX-License-Identifier: GPL-3.0-or-later
/* One short ptrace attachment that starts the worker in SceRemotePlay.
 * PS4 11.00 gate sites follow MemDBG (SeregonWar, GPL-3.0-or-later). */
#include "platform/ps4/system/control.h"
#include "common/process/inject.h"
#include "platform/ps4/system/credentials.h"
#include "platform/ps4/system/kernel_write.h"
#include "platform/ps4/system/layout.h"
#include "platform/ps4/worker/boot.h"
#include <ps4/kernel.h>
#include <string.h>

/* Only patches made by this process, so a patch owned by another one is never
 * reverted. A failed restore stays pending and is retried by the next call. */
static int restore_pending[PBS_PS4_GATE_COUNT];

static int layout_read_target(void *opaque, uint64_t at, void *out, size_t size) {
  return pbs_inject_read_at((pbs_inject_t *)opaque,(intptr_t)at,out,size);
}

int pbs_ps4_gates_restore(FILE *log) {
  const pbs_ps4_firmware *fw = pbs_ps4_firmware_find(kernel_get_fw_version());
  int failed = 0;
  unsigned char current[16];
  if (!fw) return -1;
  for (unsigned i = PBS_PS4_GATE_COUNT; i-- > 0;) {
    if (!restore_pending[i]) continue;
    const pbs_ps4_gate *gate = &fw->gates[i];
    if (!gate->size) { restore_pending[i]=0; continue; }
    intptr_t address = KERNEL_ADDRESS_IMAGE_BASE + gate->offset;
    if (kernel_copyout(address, current, gate->size)) { failed = -1; continue; }
    if (!memcmp(current, gate->before, gate->size)) {
      restore_pending[i] = 0;
      continue;
    }
    if (memcmp(current, gate->after, gate->size) ||
        kernel_copyin(gate->before, address, gate->size) ||
        kernel_copyout(address, current, gate->size) ||
        memcmp(current, gate->before, gate->size)) {
      failed = -1;
      continue;
    }
    restore_pending[i] = 0;
  }
  if (failed) fprintf(log, "WARNING: PS4 debug gates could not be restored\n");
  return failed;
}

/* Arm the verified profile debug gates without attaching. PT_ATTACH is gated by
 * this kernel policy: without the gates the attach is denied no matter what
 * credentials the payload carries. Safe to call repeatedly; already patched
 * sites are left alone and recorded for pbs_ps4_gates_restore(). */
static int gates_arm(FILE *log) {
  const pbs_ps4_firmware *fw = pbs_ps4_firmware_find(kernel_get_fw_version());
  if (!fw) {
    fprintf(log, "gates: unsupported firmware\n");
    return -1;
  }
  unsigned char current[16], acmgr[PBS_PS4_ACMGR_SIGNATURE_MAX];
  if (!fw->acmgr_signature_size || fw->acmgr_signature_size>sizeof acmgr ||
      kernel_copyout(KERNEL_ADDRESS_IMAGE_BASE + fw->acmgr_offset, acmgr,
                     fw->acmgr_signature_size) ||
      memcmp(acmgr, fw->acmgr_signature, fw->acmgr_signature_size)) {
    fprintf(log, "gates: ACMGR stub mismatch\n");
    return -1;
  }
  for (unsigned i = 0; i < PBS_PS4_GATE_COUNT; ++i) {
    if (!fw->gates[i].size) continue;
    if (kernel_copyout(KERNEL_ADDRESS_IMAGE_BASE + fw->gates[i].offset, current,
                       fw->gates[i].size) ||
        (memcmp(current, fw->gates[i].before, fw->gates[i].size) &&
         memcmp(current, fw->gates[i].after, fw->gates[i].size))) {
      fprintf(log, "gates: site %u unexpected bytes\n", i);
      return -1;
    }
  }
  for (unsigned i = 0; i < PBS_PS4_GATE_COUNT; ++i) {
    const pbs_ps4_gate *gate = &fw->gates[i];
    if (!gate->size) continue;
    const intptr_t address = KERNEL_ADDRESS_IMAGE_BASE + gate->offset;
    if (kernel_copyout(address, current, gate->size)) return -1;
    if (!memcmp(current, gate->after, gate->size)) {
      fprintf(log, "gates: site %u already armed\n", i);
      continue;
    }
    /* A wrong-direction copyin silently overwrites the source instead of the
     * kernel, which used to make this loop "verify" its own clobbered bytes.
     * Refuse to treat that as success. */
    unsigned char want[sizeof gate->after];
    memcpy(want, gate->after, gate->size);
    restore_pending[i] = 1;
    if (kernel_copyin(gate->after, address, gate->size) ||
        memcmp(want, gate->after, gate->size) ||
        kernel_copyout(address, current, gate->size) ||
        memcmp(current, want, gate->size)) {
      fprintf(log, "gates: site %u patch failed\n", i);
      return -1;
    }
    fprintf(log, "gates: site %u armed (+%x)\n", i, gate->offset);
  }
  fprintf(log, "gates: armed\n");
  return 0;
}

static int start_worker(pbs_worker_link *link, FILE *log) {
  static pbs_inject_t ctx;
  const pbs_ps4_firmware *fw = pbs_ps4_firmware_find(kernel_get_fw_version());
  if (!fw) return -1;
  if (pbs_ps4_kernel_write_init(log)) {
    fprintf(log, "RemotePlay attach refused: kernel copyin unavailable\n");
    return -1;
  }
  if (pbs_ps4_cred_elevate(log)) {
    fprintf(log, "RemotePlay attach refused: unable to adopt the loader ptrace identity\n");
    return -1;
  }
  if (gates_arm(log)) return -1;
  if (pbs_inject_begin("SceRemotePlay", &ctx)) {
    fprintf(log, "RemotePlay attach failed stage=%s errno=%d pid=%d\n",
            ctx.call_stage ? ctx.call_stage : "find-process", ctx.call_errno, (int)ctx.pid);
    return -1;
  }
  ctx.firmware = fw;
  int rc = -1;
  intptr_t init = pbs_resolve_in(ctx.pid, "libSceAvcap.sprx", "sceVshAvcapInit");
  /* Entry for the FP-preserving trampoline in validated import padding.
   * The injector restores every changed padding slot before returning;
   * import JMPs remain untouched. A current-RIP trap is not a safe fallback. */
  if (init) ctx.trap = pbs_ps4_layout_trap(layout_read_target, &ctx, init);
  if (!ctx.trap)
    fprintf(log, "RemotePlay import-padding discovery failed; no remote call attempted\n");
  else
    rc = pbs_ps4_worker_boot(&ctx, link, log);
  pbs_inject_end(&ctx);
  return rc;
}

int pbs_ps4_control_start_worker(pbs_worker_link *link, FILE *log) {
  int rc = start_worker(link, log);
  /* The worker needs neither the patched kernel nor the ptrace identity. */
  if (pbs_ps4_gates_restore(log)) fprintf(log, "Gate restore will be retried at exit\n");
  if (pbs_ps4_cred_restore(log)) fprintf(log, "WARNING: identity restore failed\n");
  return rc;
}
