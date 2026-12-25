#ifndef ORBISCAST_TAP_PORTS_H
#define ORBISCAST_TAP_PORTS_H

#include <stdint.h>
#include <stdatomic.h>

typedef struct {
  int32_t handle;
  uint16_t grain;
  uint16_t fmt;
} tap_port_t;

#define TAP_PORT_COUNT 16
typedef _Atomic(tap_port_t) tap_ports_t[TAP_PORT_COUNT];

static inline int tap_register(tap_ports_t ports, tap_port_t port) {
  if (port.handle <= 0 || !port.grain || port.fmt > 7) return 0;
  for (int i = 0; i < TAP_PORT_COUNT; i++) {
    tap_port_t empty = {0};
    if (atomic_compare_exchange_strong(&ports[i], &empty, port)) return 1;
  }
  return 0;
}

static inline int tap_index(tap_ports_t ports, int32_t handle, tap_port_t *out) {
  for (int i = 0; i < TAP_PORT_COUNT; i++) {
    tap_port_t port = ports[i];
    if (port.handle == handle && port.grain) {
      if (out) *out = port;
      return i;
    }
  }
  return -1;
}

#endif
