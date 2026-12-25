#ifndef ORBISCAST_FAKE_PS4_KERNEL_H
#define ORBISCAST_FAKE_PS4_KERNEL_H

#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

/* The part of the PS4 payload SDK that the capture lifecycle uses. test_ps4_lifecycle.c implements it on the host. */
#define KERNEL_ADDRESS_IMAGE_BASE ((intptr_t)0x10000000)
uint32_t kernel_get_fw_version(void);
int kernel_copyout(intptr_t address, void *data, size_t size);
int kernel_copyin(const void *data, intptr_t address, size_t size);
int kernel_dynlib_handle(pid_t pid, const char *basename, uint32_t *handle);

#endif
