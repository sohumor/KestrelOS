#include "slipstream.h"

#include "flight.h"
#include "kernel.h"
#include "kheap.h"
#include "proc.h"
#include "pulse.h"
#include "spinlock.h"
#include "string.h"
#include "timer.h"

extern void slip_rs_init(void);
extern int64_t slip_rs_open(const struct k_slip_open* req, int32_t pid,
                            uint32_t uid, uint32_t* slot_out);
extern int64_t slip_rs_send(uint32_t handle, const struct k_slip_send* req,
                            const uint8_t* data, int32_t pid, uint32_t uid,
                            uint32_t* slot_out);
extern int64_t slip_rs_try_recv(uint32_t handle, uint8_t* buf, uint32_t bufsz,
                                struct k_slip_msg* hdr, int32_t pid,
                                uint32_t* slot_out);
extern int64_t slip_rs_close(uint32_t handle, int32_t pid, uint32_t uid,
                             uint32_t* slot_out);
extern int64_t slip_rs_list(uint32_t index, uint32_t uid,
                            struct k_slip_port_info* out);
extern int64_t slip_rs_cleanup_pid(int32_t pid, uint32_t* closed_slots,
                                   size_t max_out);
extern int64_t slip_rs_snapshot_krec(uint8_t* buf, size_t cap, uint32_t uid);

static spinlock_t slip_lock = SPINLOCK_INIT;
static struct task_event_channel slip_channels[K_SLIP_MAX_PORTS];

__attribute__((noreturn)) void kestrel_rust_panic(const uint8_t* msg,
                                                  size_t len) {
  char text[96];
  size_t n = len < sizeof(text) - 1 ? len : sizeof(text) - 1;

  for (size_t i = 0; i < n; i++)
    text[i] = msg[i] >= 0x20 && msg[i] < 0x7f ? (char)msg[i] : '?';
  text[n] = '\0';
  panic("rust slipstream: %s", text);
}

static void fixed_tag(char out[24], const char* src, size_t cap) {
  size_t i = 0;

  memset(out, 0, 24);
  if (!src) return;
  for (; i + 1 < 24 && i < cap && src[i]; i++) out[i] = src[i];
}

static int32_t current_pid(void) { return current ? current->pid : 0; }

static uint32_t current_uid(void) { return current ? current->uid : 0; }

void slipstream_init(void) {
  uint64_t f = spin_lock_irqsave(&slip_lock);
  slip_rs_init();
  spin_unlock_irqrestore(&slip_lock, f);
  kprintf("slipstream: rust typed capability bus online\n");
}

long slipstream_open(const struct k_slip_open* req) {
  uint32_t slot = 0;
  int64_t rc;
  char tag[24];

  if (!req) return -1;
  fixed_tag(tag, req->name[0] ? req->name : "anon",
            req->name[0] ? sizeof(req->name) : 4);
  uint64_t f = spin_lock_irqsave(&slip_lock);
  rc = slip_rs_open(req, current_pid(), current_uid(), &slot);
  spin_unlock_irqrestore(&slip_lock, f);
  if (rc > 0) {
    pulse_emit(K_TOPIC_SLIP, K_PULSE_SLIP_BIND, (uint32_t)rc, req->op, tag);
    flight_record(FLIGHT_CAT_PULSE, "slip_open", (int16_t)current_pid(),
                  (uint64_t)rc, req->op, tag);
  }
  return (long)rc;
}

long slipstream_send(uint32_t handle, const struct k_slip_send* req,
                     const void* payload) {
  uint32_t slot = 0;
  int64_t rc;
  char tag[24];

  if (!req) return -1;
  fixed_tag(tag, req->verb, sizeof(req->verb));
  uint64_t f = spin_lock_irqsave(&slip_lock);
  rc = slip_rs_send(handle, req, payload, current_pid(), current_uid(), &slot);
  if (rc > 0 && slot < K_SLIP_MAX_PORTS)
    task_event_notify(&slip_channels[slot], 1);
  spin_unlock_irqrestore(&slip_lock, f);
  if (rc > 0) {
    pulse_emit(K_TOPIC_SLIP, K_PULSE_SLIP_MSG, (uint32_t)rc, req->kind, tag);
    flight_record(FLIGHT_CAT_PULSE, "slip_send", (int16_t)current_pid(),
                  (uint64_t)rc, req->kind, tag);
  }
  return (long)rc;
}

long slipstream_recv(uint32_t handle, void* buf, uint32_t bufsz,
                     struct k_slip_msg* hdr, uint32_t timeout_ms) {
  uint32_t slot = 0;
  int64_t rc;
  uint64_t timeout = timeout_ms;
  uint64_t ticks;
  uint64_t deadline;

  if (!hdr || (bufsz && !buf)) return -1;
  if (timeout > (1ULL << 40)) timeout = 1ULL << 40;
  ticks = (timeout * TIMER_HZ + 999) / 1000;
  if (ticks == 0 && timeout) ticks = 1;
  deadline = timer_ticks() + ticks;

  uint64_t f = spin_lock_irqsave(&slip_lock);
  for (;;) {
    rc = slip_rs_try_recv(handle, buf, bufsz, hdr, current_pid(), &slot);
    if (rc != -2 || timeout_ms == 0 || timer_ticks() >= deadline) break;
    if (slot >= K_SLIP_MAX_PORTS) break;
    if (task_event_wait_locked(&slip_channels[slot], 1, deadline, &slip_lock,
                               f) < 0)
      return -1;
    f = spin_lock_irqsave(&slip_lock);
  }
  spin_unlock_irqrestore(&slip_lock, f);
  return (long)rc;
}

long slipstream_close(uint32_t handle) {
  uint32_t slot = 0;
  int64_t rc;

  uint64_t f = spin_lock_irqsave(&slip_lock);
  rc = slip_rs_close(handle, current_pid(), current_uid(), &slot);
  if (rc == 1 && slot < K_SLIP_MAX_PORTS)
    task_event_notify(&slip_channels[slot], 1);
  spin_unlock_irqrestore(&slip_lock, f);
  if (rc >= 0) {
    pulse_emit(K_TOPIC_SLIP, K_PULSE_SLIP_CLOSE, handle, (uint32_t)rc, "");
    flight_record(FLIGHT_CAT_PULSE, "slip_close", (int16_t)current_pid(),
                  handle, (uint64_t)rc, "");
  }
  return rc == 1 ? 0 : (long)rc;
}

long slipstream_list(uint32_t index, struct k_slip_port_info* out) {
  int64_t rc;

  if (!out) return -1;
  uint64_t f = spin_lock_irqsave(&slip_lock);
  rc = slip_rs_list(index, current_uid(), out);
  spin_unlock_irqrestore(&slip_lock, f);
  return (long)rc;
}

void slipstream_on_task_exit(int pid) {
  uint32_t slots[K_SLIP_MAX_PORTS];
  int64_t count;

  memset(slots, 0, sizeof(slots));
  uint64_t f = spin_lock_irqsave(&slip_lock);
  count = slip_rs_cleanup_pid(pid, slots, K_SLIP_MAX_PORTS);
  for (int64_t i = 0; i < count && i < K_SLIP_MAX_PORTS; i++)
    if (slots[i] < K_SLIP_MAX_PORTS)
      task_event_notify(&slip_channels[slots[i]], 1);
  spin_unlock_irqrestore(&slip_lock, f);

  for (int64_t i = 0; i < count && i < K_SLIP_MAX_PORTS; i++) {
    pulse_emit(K_TOPIC_SLIP, K_PULSE_SLIP_CLOSE, slots[i], 1, "exit");
    flight_record(FLIGHT_CAT_PULSE, "slip_exit", (int16_t)pid, slots[i], 1,
                  "exit");
  }
}

uint32_t slipstream_snapshot_krec(char* buf, uint32_t cap) {
  int64_t n;

  if (cap == 0) return 0;
  if (!buf) {
    char* measure = kmalloc(cap);
    uint32_t out = 0;

    if (!measure) return 0;
    out = slipstream_snapshot_krec(measure, cap);
    kfree(measure);
    return out;
  }
  uint64_t f = spin_lock_irqsave(&slip_lock);
  n = slip_rs_snapshot_krec((uint8_t*)buf, cap, current_uid());
  spin_unlock_irqrestore(&slip_lock, f);
  return n < 0 ? 0 : (uint32_t)n;
}
