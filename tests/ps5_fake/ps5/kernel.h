#ifndef ORBISCAST_FAKE_PS5_KERNEL_H
#define ORBISCAST_FAKE_PS5_KERNEL_H

#include <stdint.h>
#include <sys/types.h>

/* The part of the PS5 payload SDK that ps5/ uses. test_ps5_capture.c implements it on the host. */
uint32_t kernel_get_fw_version(void);
int kernel_dynlib_handle(pid_t pid, const char *basename, uint32_t *handle);
intptr_t kernel_dynlib_dlsym(pid_t pid, uint32_t handle, const char *sym);
intptr_t kernel_dynlib_resolve(pid_t pid, uint32_t handle, const char *nid);

#endif
