# KestrelOS architecture

How the pieces fit together, from the first instruction the BIOS runs to
a ring-3 process making a system call.

Related documents: [RUNNING.md](RUNNING.md) (build and boot),
[ABI.md](ABI.md) (userspace ABI in detail), [kfs.md](kfs.md) (filesystem
on-disk format), [net.md](net.md) (network stack), [testing.md](testing.md)
(end-to-end harness).

- [Ten-thousand-foot view](#ten-thousand-foot-view)
- [Boot chain](#boot-chain)
- [Disk image layout](#disk-image-layout)
- [Kernel subsystem map](#kernel-subsystem-map)
- [Virtual memory layout](#virtual-memory-layout)
- [Processes and scheduling](#processes-and-scheduling)
- [Process lifecycle](#process-lifecycle)
- [System calls](#system-calls)
- [Filesystem](#filesystem)
- [Network stack](#network-stack)
- [Userspace](#userspace)
- [HOWTO: add a new system call](#howto-add-a-new-system-call)
- [HOWTO: add a new application](#howto-add-a-new-application)

---

## Ten-thousand-foot view

```
   ring 3   +-------------------------------------------------------+
            |  init -> desktop / terminal / sh / browser / apps ... |
            |  libc/ (@krec), libgui/ 2.0, libweb/, libjs/, libtls/ |
            +---------------------------|---------------------------+
                                        |  int 0x80 (syscalls 0..92)
   ring 0   +---------------------------v---------------------------+
            |  syscall.c  (dispatch, caps/sandbox, copy-in/out)     |
            |                                                       |
            |  uproc.c/elf.c   proc.c/smp.c     vfs.c/kfs.c (v3)    |
            |  (ELF64/ET_DYN)  (SMP scheduler)  (33-blk journal)    |
            |                                                       |
            |  pmm/vmm/vm/kheap  wm.c/pulse/parcel  net/dhcp/tcp.c  |
            |  (paging + swap)   (compositor/IPC)   (TCP SACK+DNS)  |
            |                                                       |
            |  gdt/idt/isr/pic/timer/fpu/fb/mouse/keyboard/serial   |
            |  ata.c  blockdev.c  pci/bus_pci/device  rtl8139/e1000 |
            +---------------------------|---------------------------+
                                        |
            +---------------------------v---------------------------+
            |  hardware: x86-64 SMP, PIT, 8259 PIC, LAPIC, VBE FB,  |
            |  PS/2 kbd/mouse, COM1, ATA primary, PCI, RTL8139/e1000|
            +-------------------------------------------------------+
```

## Boot chain

```
 BIOS
   |  reads LBA 0 into 0x7C00, DL = boot drive, jumps there
   v
 boot/stage1.asm            16-bit real mode, ORG 0x7C00, exactly 512 bytes
   |  - checks for INT 13h extensions (LBA reads)
   |  - INT 13h AH=42h: LBA 1..63  ->  0x7E00
   v  - far jump 0x0000:0x7E00
 boot/stage2.asm            16-bit -> 32-bit -> 64-bit
   |  1. enable A20, enter unreal mode (32-bit segment limits in real mode)
   |  2. INT 15h E820 memory map  -> bootinfo block at 0x6000
   |        u16 e820_count; u8 boot_drive; entries (24 B each) at +8
   |  3. load the kernel: INT 13h reads from LBA 64 in 32-sector chunks
   |     into the 16 KiB buffer at 0x20000, copied up to 0x100000 (1 MiB)
   |  4. build identity + higher-half page tables with 2 MiB pages:
   |        PML4    0x70000
   |        PDPT_LO 0x71000    identity map of low memory
   |        PD_LO   0x72000
   |        PDPT_HI 0x73000    0xFFFFFFFF80000000 -> phys 0
   |  5. load GDT, set CR4.PAE, EFER.LME, CR0.PG -> long mode
   v  6. jump to 0xFFFFFFFF80100000 with rdi = 0x6000 (bootinfo phys)
 kernel/entry.asm           _start: set up the boot stack, zero .bss,
   |                        call kmain(bootinfo_phys)
   v
 kernel/main.c  kmain()
```

`kmain()` brings subsystems up in a fixed order — each one depends on
everything above it:

```
serial_init(); console_init(); klog_init();   early logs and output
   |
random_init() + E820 entropy_pool_add()       ChaCha20 CSPRNG seed from boot_info
   |
gdt_init()          64-bit GDT + TSS (kernel/user code/data, ring-3 entry)
idt_init()          256-entry IDT, exception + IRQ stubs from isr.asm
pic_init()          8259 remapped: IRQ 0-15 -> vectors 0x20-0x2F
timer_init(100)     PIT at TIMER_HZ = 100 Hz, drives preemption
keyboard_init()     PS/2 scancode set 1 -> the shared input queue
serial_init_irq()   COM1 RX interrupts: the serial line is a real console
sti()
   |
fpu_init()          x87 + SSE on, FXSAVE area saved/restored per task
pmm_init()          physical page bitmap built from the E820 map
vmm_init()          real 4-level page tables: kernel higher half + direct map
smp_init()          ACPI MADT discovery, BSP local APIC + per-CPU GS state
kheap_init()        kernel heap on top of the pmm
fb_init()           map VBE linear framebuffer and switch console output
   |
proc_init()         the boot context becomes task 0; scheduler armed
initcall_run_level(INITCALL_EARLY / CORE)   bus and platform registration
   |
ata_init()          identify the ATA primary master
swap_init()         size raw swap extent dynamically past the KFS v3 superblock
vfs_init()          mount KFS v3 from LBA 2048 (replays 33-block redo journal)
devfs_init()        mount random, log, console and registry devices at /dev
mouse_init()        PS/2 mouse coordinates bounded to framebuffer geometry
initcall_run_level(INITCALL_DRIVER)         PCI + block/NIC driver binding
   |
net_init()          PCI NIC bring-up (RTL8139/e1000), DHCP with static fallback
tcp_init()          client TCP state, out-of-order reassembly and SACK
wm_init()           Avionics compositor (4 workspaces, resize, live theme state)
syscall_init()      install int 0x80 dispatcher (0..92) and user_fault()
initcall_run_level(INITCALL_LATE)
smp_start_aps()     INIT/SIPI application processors into pinned idle tasks
klog_hook_kprintf()
   |
"KESTREL READY"
   |
kthread_create(housekeeper); kthread_create(init_launcher -> "/bin/init")
   |
boot task parks in  for (;;) { sti; hlt; yield(); }
```

## Disk image layout

Built by `tools/mkimage.py` from the stage binaries, `kernel.bin` and
`fs.img`. Sectors are 512 bytes.

```
 LBA 0        +-------------------------------+
              | stage 1 boot sector (MBR)     |  exactly 512 B, ends 0xAA55
 LBA 1        +-------------------------------+
              | stage 2 loader                |  <= 63 sectors
 LBA 64       +-------------------------------+
              | kernel.bin (flat binary)      |  <= 1984 sectors (992 KiB)
 LBA 2048     +-------------------------------+  FS_START_LBA (kernel/include/ata.h)
              | KFS v3 filesystem             |  4096-byte blocks = 8 sectors
              +-------------------------------+
              | Dynamic swap extent           |  starts past sb->total_blocks
              +-------------------------------+  (up to SWAP_MAX_PAGES = 4096)
```

## Kernel subsystem map

| Area | Files | Responsibility |
|------|-------|----------------|
| Entry / CPU | `entry.asm`, `ap_trampoline.asm`, `smp.c`, `cpu.asm`, `isr.asm`, `switch.asm`, `usermode.asm` | long-mode/AP entry, ACPI/xAPIC SMP, per-CPU GS, port/CR helpers, ISR stubs, context switch, `iretq` into ring 3 |
| Descriptors | `gdt.c`, `idt.c` | per-CPU GDT/TSS with current kernel stack, 256 IDT gates, vector `0x80` at DPL 3 |
| Interrupts / Clocks | `pic.c`, `timer.c`, `rtc.c`, `smp.c` | 8259 remap to `0x20`–`0x2F`, PIT at 100 Hz on BSP, CMOS RTC, LAPIC EOI and reschedule IPIs |
| Console / Log / Mon | `console.c`, `fb.c`, `font.c`, `serial.c`, `output.c`, `kprintf.c`, `klog.c`, `kmon.c`, `flight.c`, `power.c` | framebuffer & VGA text consoles, 8×16 font, COM1 I/O, `kprintf`/`panic`, kernel log ring, Avionics Flight Recorder (`/dev/flight`), rescue console, ACPI/reboot |
| Input | `keyboard.c`, `mouse.c`, `input.c` | PS/2 keyboard + mouse and COM1 keys into shared event/input queues (`KEY_*`) |
| FPU / Memory | `fpu.c`, `pmm.c`, `vmm.c`, `vm.c`, `kheap.c` | x87/SSE FXSAVE; E820 page bitmap; 4-level paging; lazy ELF/heap/stack faults + dynamic swap; kernel heap |
| Processes / IPC | `proc.c`, `signal.c`, `pipe.c`, `pulse.c`, `parcel.c`, `switch.asm` | SMP-safe circular run queue, per-CPU current/slices, `proc_mark_current_idle()`, sleep/wake, signals, pipes, 128-slot Kernel Pulses ring, Talon typed parcels, Aerie `/dev/{procs,caps,parcels}` `@krec` views |
| Userspace / Modules | `uproc.c`, `elf.c`, `usermode.asm`, `syscall.c`, `module.c`, `ksyms.c` | static/`ET_DYN` ELF64 loading, capability masks & path prefix unveiling (`SYS_SPAWN_CAPS`, `SYS_SANDBOX`), ring-3 dispatch (`0..92`), `.ko` modules |
| Compositor | `wm.c` | kernel window objects (`USER_WIN_BASE`..), 4 workspaces, pinning, live `SYS_WIN_RESIZE` remapping, `SYS_WM_THEME` broadcast |
| Devices / Storage | `initcall.c`, `device.c`, `bus_pci.c`, `bus_platform.c`, `pci.c`, `ata.c`, `blockdev.c`, `kfs.c`, `vfs.c`, `mount.c`, `devfs.c` | unified initcall/bus/device model, ATA PIO + block devices, KFS v3 (33-block data+metadata redo journal, FIFO ticket `fs_lock`, atomic rename), VFS mounts + `/dev` devices and `@krec` tables |
| Network | `rtl8139.c`, `e1000.c`, `net.c`, `net_checksum.c`, `dhcp.c`, `udp.c`, `dns.c`, `tcp.c`, `tcp_reassembly.c` | two PCI NICs, Ethernet/ARP/IPv4/ICMP/UDP/DNS (with Wave 9 TTL cache)/DHCP, full TCP with out-of-order reassembly, retransmission and SACK, `/dev/sockets` + Wave 9 `/dev/{net,arp,dns}` telemetry |
| Random / Tests | `random.c`, `random_core.c`, `sched_test.c`, `string.c` | hardware/timing entropy, SHA-256 mixing pool, ChaCha20 CSPRNG, scheduler self-test, freestanding string/memory helpers |

Headers live in `kernel/include/`, one per subsystem, plus `kernel.h`
(`P2V`/`V2P`, `PAGE_SIZE`, `KERNEL_VERSION`) and `bootinfo.h` (the layout
stage 2 writes at 0x6000).

## Virtual memory layout

The kernel builds proper 4-level page tables in `vmm_init()`, replacing
the bootstrap tables. Every address space (`vmm_new_pml4()`) shares the
kernel half; only the user half is private.

| Virtual range | Contents | Flags |
|---------------|----------|-------|
| `0x0000000000400000` and `ET_DYN` bases | lazy user ELF segments and dependencies | user, permissions from `PT_LOAD` |
| ... `user_brk` | heap range grown by `SYS_BRK`, populated on fault | user, RW |
| `0x0000200000000000` (`USER_WIN_BASE`) | window compositor shared pixel buffers (`16 MiB` stride `USER_WIN_STRIDE`) | user, RW, mapped per window (`wid`) |
| `0x00007FFFFFFFE000` | `USER_STACK_TOP`; 16-page range populated on fault | user, RW |
| *non-canonical hole* | | |
| `0xFFFF800000000000` | `PHYS_MAP_BASE` — direct map of all physical memory; `P2V(p)`/`V2P(v)` | kernel, RW |
| `0xFFFFFFFF80000000` | `KERNEL_OFFSET` — the higher-half window onto physical 0 | kernel |
| `0xFFFFFFFF80100000` | kernel image (physical 1 MiB), `kernel/linker.ld` | kernel |

The direct map is why the kernel can hand out "virtual pointers" to page
tables and DMA buffers: any physical frame is reachable at
`PHYS_MAP_BASE + phys` without a temporary mapping.

```
 0x0000000000000000  +----------------------+
                     |  (unmapped, NULL)    |
 0x0000000000400000  +----------------------+  user text/data
                     |  user heap (brk)     |
                     |          .           |
 0x0000200000000000  +----------------------+  USER_WIN_BASE (16 MiB/win)
                     |          .           |
                     |          ^           |
                     |  user stack, 16 pg   |
 0x00007FFFFFFFE000  +----------------------+  USER_STACK_TOP
                     ::  non-canonical     ::
 0xFFFF800000000000  +----------------------+  direct map of RAM
                     |                      |
 0xFFFFFFFF80100000  +----------------------+  kernel .text/.data/.bss
                     |  kheap, kstacks      |
                     +----------------------+
```

## Processes and scheduling

`struct task` (`kernel/include/proc.h`) is the only execution abstraction;
kernel threads and user processes are the same type, distinguished by the
`user` flag and a populated user half in `pml4`.

```
struct task {
    int pid; char name[32]; enum task_state state;
    uint32_t uid, gid;
    uint64_t rsp;             /* saved kernel stack pointer   */
    uint8_t *kstack;          /* 16 KiB kernel stack          */
    uint64_t kernel_rsp0;     /* top used by this CPU's TSS   */
    void *fpu_state;          /* 16-byte-aligned FXSAVE area  */
    uint64_t *pml4;           /* address space                */
    bool user; uint64_t sleep_until; int exit_code;
    int kill_pending;
    uint64_t sig_pending, sig_mask;
    struct k_sigaction sig_actions[K_NSIG];
    int parent_pid; int wait_child_pid;
    uint64_t user_heap_start, user_brk;
    struct vm_area vm_areas[VM_MAX_AREAS];
    struct file *files[MAX_OPEN_FILES];   /* 16 fds           */
    struct task *qnext, *allnext, *reapnext;
    int cpu, affinity; bool idle;
    uint64_t cap_mask;        /* monotonic KCAP_* capabilities */
    char unveil_prefix[64];   /* optional filesystem path jail */
};
```

States: `TASK_RUNNABLE`, `TASK_RUNNING`, `TASK_SLEEPING`, `TASK_STOPPED`,
`TASK_ZOMBIE`
(mirrored to userspace as `K_STATE_*` through `SYS_PSINFO`).

Scheduling is preemptive round robin over one spin-locked circular run ring.
The BSP PIT tick broadcasts a LAPIC reschedule IPI; every CPU tracks its own
five-tick slice (`SCHED_QUANTUM = 5`) and selects a runnable task that is not
already running elsewhere. The context-switch assembly drops `sched_lock` only
after switching to the incoming kernel stack. Address-space and FPU state
follow the task; idle tasks are pinned per CPU (`proc_mark_current_idle()`
marks the BSP boot task idle in `kmain()` after spawning `housekeep` and
`launcher`) and ordinary tasks may migrate.

## Process lifecycle

```
  sh:  spawn("/bin/ls", argv)                       [ring 3]
   |     int 0x80, rax = SYS_SPAWN
   v
  syscall_dispatch  ->  uproc_spawn_from_user()     [ring 0]
   |   copy path + up to UPROC_MAX_ARGS (16) args of UPROC_ARG_MAX (128)
   |   bytes each out of user memory into a kernel package
   v
  uproc_spawn()
   |   kthread_create(user_task_thunk, pkg)  -> new task, RUNNABLE
   |   returns the new pid to the caller immediately
   v
  ... scheduler eventually runs the new task ...
   |
  user_task_thunk()
   |   vfs_open + vfs_read the executable into a kernel buffer
   |   pml4 = vmm_new_pml4()          (kernel half pre-populated)
   |   elf_load(task, ...)            record lazy PT_LOAD areas, load
   |                                  ET_DYN dependencies and relocations
   |   reserve USER_STACK_PAGES (16) below USER_STACK_TOP
   |   current->pml4 = pml4; vmm_switch(pml4)
   |   build_user_stack(): argv strings + pointer array on the user stack
   v
  enter_usermode(entry, rsp, argc, argv)     kernel/usermode.asm
   |   iretq with SEL_UCODE/SEL_UDATA (RPL 3), IF set
   v
  libc/crt0.asm _start:  rdi = argc, rsi = argv
   |   align rsp, call main(argc, argv)
   v
  main() returns  ->  crt0 does  int 0x80 with rax = SYS_EXIT
   |
  syscall_dispatch: uproc_record_exit(pid, code); task_exit(code)
   |   state = TASK_ZOMBIE, exit code kept in the waitpid ring,
   |   parent blocked in SYS_WAITPID / SYS_WAITANY is woken
   v
  the scheduler reaps the zombie: free kernel stack, FPU area,
  and vmm_destroy_user(pml4) releases the user half and its page tables
```

A ring-3 exception never reaches `panic()`: `user_fault()` in
`kernel/syscall.c` prints the vector, error code, `rip` (and CR2 for page
faults), records exit code `-1` and calls `task_exit(-1)`, so a crashing
process dies alone.

PID 1 is `/bin/init` (`apps/init.c`): it parses `/etc/inittab`, orders
services by `after=`/`requires=`, polls readiness files without stalling the
boot loop (`POLL_MS` / `START_POLL_MS`), applies per-unit restart policy and
crash backoff, exposes the `/run` service control protocol, and performs
reverse-order shutdown. The login console is one supervised unit rather than a
special case.

## System calls

Convention (`abi/kestrel_abi.h`, `libc/syscall.asm`): `int 0x80`,
`rax` = number, arguments in `rdi`, `rsi`, `rdx`, `r10`, return value in
`rax`. A negative return (normally `-1`) is an error. Vector `0x80` is an
interrupt gate at DPL 3, so `IF` is clear on entry; the dispatcher
re-enables interrupts immediately because syscalls may block.

| # | Name | Group / Arguments | Returns |
|---|------|-------------------|---------|
| 0 | `SYS_EXIT` | `code` | does not return |
| 1 | `SYS_WRITE` | `fd, buf, len` | bytes written; fd 1/2 = console |
| 2 | `SYS_READ` | `fd, buf, len` | bytes read; fd 0 = console, blocks |
| 3 | `SYS_OPEN` | `path, flags, exclude_fd` (third arg used only with `O_DISTINCT`) | fd / -1 / `K_OPEN_SAME_FILE` |
| 4 | `SYS_CLOSE` | `fd` | 0 / -1 |
| 5 | `SYS_SPAWN` | `path, argv` | pid |
| 6 | `SYS_WAITPID` | `pid` | exit code, blocks |
| 7 | `SYS_GETPID` | — | pid |
| 8 | `SYS_SLEEP_MS` | `ms` | 0 |
| 9 | `SYS_YIELD` | — | 0 |
| 10 | `SYS_READDIR` | `path, index, struct k_dirent*` | 0, -1 at end |
| 11 | `SYS_UNLINK` | `path` | 0 / -1 |
| 12 | `SYS_MKDIR` | `path` | 0 / -1 |
| 13 | `SYS_STAT` | `path, struct k_stat*` | 0 / -1 |
| 14 | `SYS_BRK` | `addr` (0 = query) | current break |
| 15 | `SYS_UPTIME_MS` | — | ms since boot |
| 16 | `SYS_MEMINFO` | `u64* total_kb, u64* free_kb` | 0 / -1 |
| 17 | `SYS_PSINFO` | `index, struct k_psinfo*` | 0, -1 at end |
| 18 | `SYS_DNS` | `name, u32* ip_be` | 0 / -1 |
| 19 | `SYS_PING` | `ip_be, timeout_ms` | rtt ms / -1 |
| 20 | `SYS_UDP_SEND` | `ip_be, dport<<16\|sport, buf, len` | 0 / -1 |
| 21 | `SYS_UDP_RECV` | `port, buf, maxlen, timeout_ms` | len / -1 |
| 22 | `SYS_NETINFO` | `struct k_netinfo*` | 0, -1 if no NIC |
| 23 | `SYS_SEEK` | `fd, off, whence (0\|1\|2)` | new position |
| 24 | `SYS_READ_NB` | `fd, buf, len` | bytes read, 0 if none ready |
| 25 | `SYS_RTC` | `struct k_rtc*` | 0 / -1 |
| 26 | `SYS_POWER` | `action (0 = reboot, 1 = halt)` | does not return on success |
| 27–32 | `SYS_SPAWN_IO`, `SYS_PIPE`, `SYS_DUP2`, `SYS_KILL`, `SYS_WAITANY`, `SYS_EXEC` | pipes, fd redirection, signals, `waitany`, `exec` | fd / pid / status |
| 33–37 | `SYS_GETUID`, `SYS_GETGID`, `SYS_SETUID`, `SYS_CHMOD`, `SYS_CHOWN` | credentials and VFS ownership/mode | uid/gid or 0/-1 |
| 38–40 | `SYS_TIME`, `SYS_LOG`, `SYS_LOGREAD` | epoch seconds and kernel log ring | time or log entry |
| 41–47 | `SYS_FBINFO`, `SYS_MOUSE`, `SYS_WIN_CREATE`, `SYS_WIN_DESTROY`, `SYS_WIN_FLUSH`, `SYS_WIN_EVENT`, `SYS_WIN_MOVE` | framebuffer, mouse, and core WM surfaces | 0/-1 or event status |
| 48–51 | `SYS_TCP_CONNECT`, `SYS_TCP_SEND`, `SYS_TCP_RECV`, `SYS_TCP_CLOSE` | kernel TCP socket handle lifecycle | handle / bytes / -1 |
| 52–60 | `SYS_SYNC`, `SYS_INSMOD`, `SYS_RMMOD`, `SYS_MODLIST`, `SYS_MOUNT`, `SYS_UMOUNT`, `SYS_BLKLIST`, `SYS_DEVLIST`, `SYS_MOUNTLIST` | disk sync, `.ko` modules, mounts, `/dev`/block registries | 0 / -1 |
| 61–66 | `SYS_GETRANDOM`, `SYS_SWAPINFO`, `SYS_SIGACTION`, `SYS_SIGPROCMASK`, `SYS_SIGRETURN`, `SYS_CPUINFO` | ChaCha20 CSPRNG, swap usage, POSIX signal handlers, SMP CPU info | bytes / 0 / -1 |
| 67–68 | `SYS_WIN_LIST`, `SYS_WIN_CTL` | enumerate same-uid windows; focus/min/max/pin/workspace/close | 0 / -1 |
| 69–70 | `SYS_SPAWN_CAPS`, `SYS_SANDBOX` | spawn with `KCAP_*` mask/fds/cwd; monotonic cap drop + `unveil_prefix` | pid / 0 / -1 |
| 71 | `SYS_RENAME` | `oldpath, newpath` (atomic cross-dir KFS v3 rename) | 0 / -1 |
| 72 | `SYS_PULSE_POLL` | `u64 *seq_inout, topic_mask, out, packed` (128-entry telemetry ring) | count / -1 |
| 73–75 | `SYS_PARCEL_PUT`, `SYS_PARCEL_GET`, `SYS_PARCEL_LIST` | Talon typed clipboard parcels (8 MRU slots/uid, up to 64 KiB) | id / bytes / -1 |
| 76–77 | `SYS_WM_THEME`, `SYS_WIN_RESIZE` | update/broadcast compositor theme (`KEV_THEME`); live resize (`KEV_RESIZE`) | 0 / -1 |

`open()` flags: `O_RDONLY 0x000`, `O_WRONLY 0x001`, `O_RDWR 0x002`,
`O_CREAT 0x040`, `O_TRUNC 0x200`, `O_APPEND 0x400`.

Every pointer that crosses the boundary goes through the bounded helpers
in `kernel/syscall.c` — `user_range_ok()`, `copy_from_user()`,
`copy_to_user()`, `copy_str_from_user()` — which walk `current->pml4` and
return `-1` on an unmapped or non-user address instead of faulting.

Special keys arriving on fd 0 or window events use values `>= 0x80` (`KEY_UP`
.. `KEY_SUPER`, `KEY_ALT_*`); ordinary keys are ASCII, with ctrl-X as 1..26 and
ESC as 27.

Full details, struct layouts and error semantics: [ABI.md](ABI.md).

## Filesystem

```
  app:  open/read/write/seek/readdir/unlink/mkdir/rename/stat
          |  int 0x80
  syscall.c: capability/unveil check + per-task fd table (MAX_OPEN_FILES = 16)
          v
  vfs.c    absolute paths only; permissions/mode check; struct file
          v
  kfs.c    KFS v3 ("KFS3"): superblock, block bitmap, 64-byte inodes
           (10 direct + 1 indirect block), directory entries, atomic rename,
           and a checksummed 33-block data + metadata redo journal
          v
  ata.c    PIO reads/writes of 512-byte sectors on the primary master;
           FS block B  ->  LBA 2048 + 8*B
```

KFS v3 is a fixed-layout inode filesystem with 4096-byte blocks: block 0 is
the superblock (`KFS_MAGIC = 0x3353464B`), then the block bitmap, a checksummed
33-block redo journal (up to 32 transaction blocks plus commit record covering
both file data and metadata), inode table, and data blocks. Public `kfs_*` entry
points serialize through a recursive FIFO ticket mutex (`fs_lock` in
`kernel/kfs.c`) so 4-CPU contention makes forward progress without starvation.
Committed transactions replay cleanly on mount, and `SYS_RENAME` atomically
updates source and target directory entries within one journaled transaction.
Host-side tools `tools/mkfs.py` (build a KFS v3 image from a directory tree)
and `tools/kfsck.py` (validate, replay, and list) implement the exact format.

Full on-disk format: [kfs.md](kfs.md).

### Kernel `@krec` introspection devices (`/dev/*`)

`kernel/devfs.c` renders consistent read-only (`0444`) `@krec` snapshots at
`open()` time (supporting `read()` and `seek()`):

| Device | Kernel source | `@krec` schema / role |
|---|---|---|
| `/dev/flight` (`DEV_FLIGHT = 11`) | `flight_render_krec()` (`kernel/flight.c`) | `@krec tick:u64 cpu:int pid:int cat:str event:str arg0:hex detail:str` (256-entry BSS ring across `proc`, `fs`, `vm`, `pulse`, `talon`, `net`; read by `/bin/flight` and `sysmon` Flight Deck) |
| `/dev/procs` (`DEV_PROCS = 12`) | `proc_snapshot_krec()` (`kernel/proc.c`) | `@krec pid:int ppid:int uid:int cpu:int state:str name:str caps:hex` |
| `/dev/sockets` (`DEV_SOCKETS = 13`) | `tcp_snapshot_krec()` (`kernel/tcp.c`) | `@krec slot:int pid:int state:str local_port:int peer_ip:str peer_port:int rx_bytes:int tx_bytes:int` |
| `/dev/caps` (`DEV_CAPS = 14`) | `proc_caps_snapshot_krec()` (`kernel/proc.c`) | `@krec pid:int uid:int cap_mask:hex caps:str unveil:str` |
| `/dev/parcels` (`DEV_PARCELS = 15`) | `parcel_snapshot_krec()` (`kernel/parcel.c`) | `@krec id:int uid:int pid:int type:str size:int mime:str label:str` |
| `/dev/net`, `/dev/arp`, `/dev/dns` | Wave 9 network stack | Live RX/TX/protocol counters, ARP cache entries, and DNS TTL cache `@krec` telemetry consumed by `/bin/netstat` |

Snapshotting collects compact records under the subsystem spinlock into a
preallocated buffer (or bounded lock-free pass) and formats `@krec` text after
dropping the lock so kernel locks never sleep or allocate while held.

## Network stack

```
     task context                              IRQ context
  tcp / udp / dns / ping                     RTL8139 / e1000 IRQ
        |  syscalls                                |
        v                                          v
  tcp_* / net_icmp_ping / dns / udp           rx_drain -> net_rx
        |                                          |
        v                                    +-----+-----+
   net_ip_send  --> arp_resolve              |           |
        |            (wait + retry)        ARP         IPv4
        v                                  reply     demux
   nic_tx (RTL8139 or e1000 TX ring)          +------+------+------+
                                              |      |      |      |
                                            ICMP    UDP   DHCP   TCP + SACK
                                                              (reassembly.c)
```

Layers: PCI enumeration (`pci.c` / `bus_pci.c`) binds either RTL8139
(`rtl8139.c`) or Intel e1000 (`e1000.c`) behind a shared NIC interface;
`net.c` demultiplexes Ethernet, implements ARP (cache, request, reply), IPv4
build/parse and ICMP echo in both directions; `dhcp.c` acquires IPv4/gateway/DNS
leases over DHCP with static QEMU user-mode fallback (`10.0.2.15/24`, gateway
`10.0.2.2`, DNS `10.0.2.3`); `udp.c` provides send plus 16 port bindings with
short queues; `dns.c` resolves A records (compression-pointer aware, with a
Wave 9 TTL cache); `tcp.c` and `tcp_reassembly.c` implement stateful TCP with
out-of-order segment reassembly, exponential backoff retransmission, SACK, and
`/dev/sockets` `@krec` snapshots alongside Wave 9 `/dev/net`, `/dev/arp`, and
`/dev/dns` telemetry used by `/bin/netstat`.

Full details, including the IRQ-context constraints: [net.md](net.md).

## Userspace

`libc/` is a freestanding C library built entirely from this tree:

| Module | Contents |
|---|---|
| `libc/` | `crt0.asm`, `syscall.asm`, `kestrel.c` (syscalls 0..92 + helpers), `stdio.c`, `stdlib.c` (`SYS_BRK` allocator), `string.c`, `krec.c` (`@krec` typed structured record parser/formatter) |
| `libgui/` | Avionics 2.0 immediate-mode widget toolkit: rounded surfaces, gradients, shadows, sparklines, AA bitmap fonts, live `KEV_THEME`/`KEV_RESIZE` handling, Talon clipboard, and `gui_editor` (`editor.c`) |
| `libweb/` | HTML5 parser, mutable DOM, CSS cascade/variables/`calc()`/`light-dark()`/`@media`/Grid/Flexbox/`aspect-ratio`/`object-fit`/`outline`/2D `transform`/`text-overflow`, layout, multi-subpath SVG & paint, HTTP/1.1 Keep-Alive and HTTP/2 over TLS 1.3 ALPN connection pooling, RFC 6455 WebSocket transport/jsdom binding, Web Storage, Canvas 2D (`CanvasGradient`, `ImageData`) + rich Web APIs |
| `libjs/` | ES6+/modern AST interpreter (`let`/`const` block scope + TDZ, `class`/`extends`/`super`, `async`/`await`, generators, `Proxy`/`Reflect`, templates, destructuring, `Symbol`, `Map`/`Set`/`WeakMap`/`WeakSet`, all 9 TypedArrays + `DataView`, WHATWG `URL`, `structuredClone`, ES2022/2023 helpers, WebAssembly 1.0 via `kestrel_wasm`, standalone `crypto.c` SHA-1/256/384/512 + `randomUUID`/`getRandomValues`, `AbortController`, `Blob`/`FormData`) |
| `libtls/` | TLS 1.3 client, X.509 certificate validator (up to 128 SANs), SHA-2, ChaCha20/Poly1305, AES-GCM |
| `rust/` | `kestrel_slipstream` kernel typed capability message bus, `kestrel_wasm` WebAssembly 1.0 core engine used by `libjs`, and `kestrel_h2` HTTP/2 + HPACK client core used by `libweb` |
| `libimg/` & `libz/` | PNG, GIF, BMP, baseline + progressive (`SOF2`) JPEG, ICO/CUR (PNG + 1/4/8/24/32-bpp DIB), standalone fixed-point SVG rasterizer, QOI, and Netpbm (`P1`–`P6`) decoders; deflate/inflate, CRC32, Adler32 |

Headers live under `libc/include/` (plus library headers in `lib*/`).
Applications in `apps/*.c` compile into static or dynamically linked (`ET_DYN`
via `/lib/ld.so`) ELF64 binaries installed at `/bin/<name>`, including graphical
applications (`desktop`, `terminal`, `browser`, `sysmon` with Flight Deck tab,
`settings`, `gfiles`, `gpaint`, `gcalc`, `gclock`, `notes`, `sight`, `about`)
and 70+ CLI utilities with `@krec` `-r` record pipelines (`where`, `sortby`,
`pick`, `talon`, `inspect`, `flight`, `netstat`, `kjs`).

The shell (`apps/sh.c`) supports pipe-backed multi-stage pipelines and appends
`--cwd=<cwd>` to spawned commands so path-taking utilities can resolve relative
arguments cleanly; each such utility uses a small `strip_cwd_arg()` helper.

## HOWTO: add a new system call

Worked example: a hypothetical `SYS_HOSTNAME` that copies a string out to
userspace.

1. **Reserve the number in the ABI** — `abi/kestrel_abi.h`, which both
   sides include. Append at the end of the table; never renumber, the numbers
   are baked into compiled binaries.

   ```c
   #define SYS_HOSTNAME  93  /* (buf, len) -> length copied */
   ```

   Add any new struct here too, so kernel and libc always agree.

2. **Implement the kernel side** — `kernel/syscall.c`. Write a `static
   long sys_hostname(uint64_t ubuf, uint64_t len)` next to its siblings
   and validate *everything* that came from userspace:

   ```c
   static long sys_hostname(uint64_t ubuf, uint64_t len)
   {
       const char *name = "kestrel";
       unsigned long n = strlen(name) + 1;

       if (len < n)
           return -1;
       if (copy_to_user((void *)ubuf, name, n) < 0)
           return -1;
       return (long)n - 1;
   }
   ```

   Never dereference a user pointer directly — use `user_range_ok()`,
   `copy_from_user()`, `copy_to_user()` or `copy_str_from_user()`, and
   bound every length before allocating anything.

3. **Wire it into the dispatcher** — add a `case` to the `switch` in
   `syscall_dispatch()`:

   ```c
   case SYS_HOSTNAME:
       ret = sys_hostname(a1, a2);
       break;
   ```

   Arguments arrive as `a1 = rdi`, `a2 = rsi`, `a3 = rdx`, `a4 = r10`.
   The `default` case already prints and returns `-1` for unknown numbers.

4. **Add the libc wrapper** — declare it in `libc/include/kestrel.h` and
   define it in `libc/kestrel.c`:

   ```c
   int hostname(char *buf, unsigned long len)
   {
       return (int)syscall(SYS_HOSTNAME, (long)buf, (long)len, 0, 0);
   }
   ```

5. **Document it** — the syscall table above and `docs/ABI.md`.

6. **Test it** — add a step to `tools/e2e.py` that drives an application
   using it and expects the output, then run `python3 tools/build.py e2e` or
   `make test`.

Constraints worth remembering: the dispatcher runs with interrupts
enabled and is preemptible, so anything it touches must tolerate a
context switch; a syscall may block (input, sleep, waitpid, network
timeouts) but must never `panic()` on user-supplied input.

## HOWTO: add a new application

1. **Create `apps/<name>.c`** with a `main(int argc, char **argv)`. Both
   `tools/build.py` and the `Makefile` discover `apps/*.c`, so no build file
   needs editing for standard utilities.

   ```c
   /* greet.c - say hello. */

   #include <kestrel.h>
   #include <stdio.h>
   #include <string.h>

   int main(int argc, char **argv)
   {
       /* The shell appends "--cwd=<path>"; drop it if you ignore it. */
       if (argc > 1 && strncmp(argv[argc - 1], "--cwd=", 6) == 0)
           argc--;

       printf("hello, %s\n", argc > 1 ? argv[1] : "world");
       return 0;
   }
   ```

2. **Respect the environment**: only `libc/include/*` (plus `libgui`/`libweb`/etc.
   if linked) and `abi/kestrel_abi.h` are available — no host headers, no libm,
   and no floating point inside the kernel. Return 0 for success; the shell prints
   `[exit N]` for anything else.

3. **Handle paths** if the app takes filenames: parse the trailing
   `--cwd=<path>` argument and join relative paths against it, the way
   `apps/cat.c` and `apps/ls.c` do. Absolute paths always work.

4. **Build and run**:

   ```sh
   python3 tools/build.py build   # or: make
   python3 tools/build.py e2e     # or: make run / make test
   ```

   ```
   kestrel:/$ greet kestrel
   hello, kestrel
   ```

   A new binary only appears after the filesystem image is rebuilt, so a
   plain rebuild plus a fresh boot is required — there is no way to add a
   binary to a running system.

5. **List it in `help`** — add a row to the `commands[]` table in
   `apps/help.c` so `/bin/help` stays complete.

6. **Test it** — add a case to `tools/e2e.py` and a row to the command
   table in [RUNNING.md](RUNNING.md).

Limits to design against: argv is capped at `UPROC_MAX_ARGS` (16)
arguments of `UPROC_ARG_MAX` (128) bytes; a process may hold
`MAX_OPEN_FILES` (16) descriptors; the user stack is 16 pages, so large
buffers belong on the heap (`malloc`, i.e. `SYS_BRK`) rather than on the
stack.
