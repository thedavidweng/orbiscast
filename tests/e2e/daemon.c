/* The console daemon's HTTP server and stream-address storage, without capture. Prints its port and
 * runs until stdin closes. */
#include "common/http/server.h"

#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

int main(int argc, char **argv) {
  const unsigned char sps[] = {0, 0, 0, 1, 0x67, 0x64, 0, 0x1f}, pps[] = {0, 0, 0, 1, 0x68, 0xee};
  if (argc != 2 || pbs_h264_server_start(atoi(argv[1]), 1280, 720, sps, sizeof(sps), pps, sizeof(pps)) != 0) {
    return 1;
  }
  printf("%d\n", pbs_h264_server_port());
  fflush(stdout);
  char byte;
  while (read(STDIN_FILENO, &byte, 1) > 0) {
  }
  return 0;
}
