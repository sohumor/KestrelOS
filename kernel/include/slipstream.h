#ifndef KERNEL_INCLUDE_SLIPSTREAM_H_
#define KERNEL_INCLUDE_SLIPSTREAM_H_

#include <stddef.h>
#include <stdint.h>

#include "kestrel_abi.h"

void slipstream_init(void);
long slipstream_open(const struct k_slip_open* req);
long slipstream_send(uint32_t handle, const struct k_slip_send* req,
                     const void* payload);
long slipstream_recv(uint32_t handle, void* buf, uint32_t bufsz,
                     struct k_slip_msg* hdr, uint32_t timeout_ms);
long slipstream_close(uint32_t handle);
long slipstream_list(uint32_t index, struct k_slip_port_info* out);
void slipstream_on_task_exit(int pid);
uint32_t slipstream_snapshot_krec(char* buf, uint32_t cap);

#endif  // KERNEL_INCLUDE_SLIPSTREAM_H_
