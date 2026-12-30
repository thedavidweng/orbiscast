/* A daemon without capture, built as a library so that tests/test_ps4_handover.c can run several in one
 * process and unload each one when it returns, like BinLoader does. */
#include <pthread.h>
#include <stdio.h>
#include <unistd.h>

#include "common/http/server.h"
#include "platform/ps4/system/handover.h"

int daemon_run(const oc_handover_options *options, int release_fails, int leave_handler, volatile int *ready) {
  const unsigned char sps[] = {0, 0, 0, 1, 0x67, 0x64, 0, 0x1f}, pps[] = {0, 0, 0, 1, 0x68, 0xee};
  oc_handover_options o = *options;
  o.build = ORBISCAST_BUILD;
  oc_handover_result result = oc_handover(&o);
  if (result != OC_HANDOVER_CLEAR) return (int)result;
  FILE *log = fopen(o.log, "w");
  setvbuf(log, NULL, _IONBF, 0);
  oc_shutdown_handlers_install();
  if (pbs_h264_server_start(o.port, 1280, 720, sps, sizeof(sps), pps, sizeof(pps))) return -1;
  *ready = pbs_h264_server_port();
  while (!oc_shutdown_requested()) usleep(20000);
  fprintf(log, "Capture end -> %08x\n", release_fails ? 0xffffffffu : 0u);
  if (!leave_handler) oc_shutdown_handlers_restore();
  pbs_h264_server_stop();
  pbs_h264_server_wait();
  fprintf(log, "exit=0\nSUMMARY problems=0\n");
  fclose(log);
  return 0;
}
