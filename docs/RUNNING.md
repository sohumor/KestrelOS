# Building and running KestrelOS

Everything here is verified against the sources in this repository:
`Makefile`, `tools/e2e.py`, `kernel/main.c`, `kernel/net.c` and `apps/*.c`.

- [Prerequisites](#prerequisites)
- [Building](#building)
- [Running in QEMU](#running-in-qemu)
- [Debugging on Linux/WSL](#debugging-on-linuxwsl)
- [Profiling](#profiling)
- [Running in VirtualBox](#running-in-virtualbox)
- [Running in VMware](#running-in-vmware)
- [Running in Bochs](#running-in-bochs)
- [Running the tests](#running-the-tests)
- [Expected first-boot output](#expected-first-boot-output)
- [Shell commands](#shell-commands)
- [Troubleshooting](#troubleshooting)

---

## Prerequisites

### QEMU test exit status

`python3 tools/e2e.py --smoke` (also `make smoke` and
`python3 tools/build.py smoke`) uses TCG and checks boot readiness, login
and the shell prompt over serial, then sends `halt` and requires QEMU
exit **33** for success. Panic at any stage fails immediately with exit **35**.
Timeouts still bound guests that hang without reporting a result.

The harness supplies `-device isa-debug-exit,iobase=0xf4,iosize=0x04`
and `-fw_cfg name=opt/kestrel-test,string=2`. The custom BIOS boot protocol
has no kernel command line, so the kernel reads this runtime option from
QEMU's fw_cfg directory. Value `1` exits successfully at readiness; value
`2` keeps running for interactive tests and reports success on `halt`.
Both modes report panic/fatal kernel exceptions as exit **35**. Other
exit statuses are errors. Serial assertions still validate test content;
both smoke and the full suite request `halt` after their assertions and check exit 33.
Normal boots without the option are unchanged. No new userspace syscall
is needed: the existing privileged halt path reports completion.

The guest writes `0x10` (success) or `0x11` (failure) to port `0xf4`;
QEMU returns `(value << 1) | 1`. The debug-exit device alone does not
enable test mode.

The build is a Linux build. On Windows use **WSL2 with Ubuntu**; the
repository can live on the Windows filesystem and be built from
`/mnt/c/...`.

```sh
sudo apt update
sudo apt install build-essential nasm make python3 qemu-system-x86
```

| Package            | Provides                                    |
|--------------------|---------------------------------------------|
| `build-essential`  | `gcc`, `ld`, `objcopy`, `make`              |
| `nasm`             | assembles the bootloader, ISR stubs, `crt0` |
| `make`             | drives the build                            |
| `python3`          | `tools/mkfs.py`, `mkimage.py`, `e2e.py`, `kfsck.py` |
| `qemu-system-x86`  | `qemu-system-x86_64` for `make run` / `make test` |

Optional extras:

| Package        | Needed for                                             |
|----------------|--------------------------------------------------------|
| `qemu-utils`   | `qemu-img`, used by `tools/mkvm.sh` to make a VMDK      |
| `gdb`          | kernel debugging with `make debug` / `make gdb`          |
| `zip`          | the compressed image produced by `tools/mkvm.sh`        |
| VirtualBox     | `VBoxManage`, used by `tools/mkvm.sh` to make a VDI      |

No third-party libraries are used or needed — the kernel, the C library
and every application in this tree are built from source in this
repository.

## Building

From the repository root, inside Linux/WSL:

```sh
make                # -> build/os.img, a raw bootable disk image
```

From Windows PowerShell without entering a WSL shell:

```powershell
wsl -d Ubuntu -- sh -c 'cd /mnt/c/Users/<you>/OperatingSystem && make'
```

What `make` does, in order:

1. compiles `kernel/*.c` and assembles `kernel/*.asm`, links them with
   `kernel/linker.ld` into `build/kernel.elf`, then `objcopy -O binary`
   into `build/kernel.bin`;
2. assembles `boot/stage1.asm` (exactly 512 bytes) and `boot/stage2.asm`
   (told the kernel size in sectors via `-DKERNEL_SECTORS=`);
3. compiles `libc/*` and every `apps/*.c` into a static ELF64 binary
   linked at `0x400000` with `apps/user.ld`;
4. copies `rootfs/` plus the app binaries (into `/bin`) into a staging
   tree and runs `tools/mkfs.py` to build a 32 MiB `build/fs.img`;
5. concatenates stage 1, stage 2, the kernel and the filesystem into
   `build/os.img` with `tools/mkimage.py`.

Useful targets (`make help` prints the same list):

| Target             | Effect                                                |
|--------------------|-------------------------------------------------------|
| `make`             | build `build/os.img`                                  |
| `make run`         | boot in QEMU, VGA window plus serial on stdio         |
| `make run-headless`| boot in QEMU, serial only                             |
| `make debug`       | headless QEMU, paused, GDB stub on port 1234           |
| `make gdb`         | load kernel symbols and attach to the debug VM        |
| `make test`        | full end-to-end suite in headless QEMU                |
| `make smoke`       | boot, login, shell prompt and guest exit status        |
| `make fsck`        | validate and list `build/fs.img`                      |
| `make screenshot`  | capture the VGA console to a PNG                      |
| `make vm-images`   | run `tools/mkvm.sh` (VDI / VMDK / zip)                |
| `make clean`       | remove `build/`                                       |

## Debugging on Linux/WSL

Install `gdb` (`sudo apt install gdb`) in addition to the build prerequisites.
No Windows MCP servers or GDB auto-load safe-path changes are required.
From the repository root, use two terminals:

```sh
# Terminal 1: builds the image, starts headless QEMU paused at reset
make debug
# Terminal 2: loads build/kernel.elf and connects to localhost:1234
make gdb
```

The equivalent Python runner commands are `python3 tools/build.py debug`
and `python3 tools/build.py gdb`. The debug targets use the same disk,
two CPUs and RTL8139 networking as `make run`, plus `-display none -s -S`.
Both GDB targets use `-nx -x tools/.gdbinit` explicitly, so local/user
initialization files are not needed. Start only one debug VM at a time;
QEMU's `-s` opens TCP port 1234, so use it only on a trusted machine/network
(do not expose the stub to untrusted clients).

At the GDB prompt:

```gdb
hbreak kmain
continue
bt
```

Use a **hardware** breakpoint for the initial stop: the higher-half kernel
address is not mapped at reset, so a software breakpoint may fail to insert.
The kernel is built with `-g`; optimized locals may still be unavailable.
The CPU remains paused until `continue`. After the breakpoint, `continue`
boots normally. Ctrl-C in GDB interrupts execution; `detach` resumes the VM
and `quit` exits GDB. Stop QEMU with Ctrl-C in its terminal after detaching.
Do not rebuild the image/symbols while a debugging session is running.

For a noninteractive breakpoint/backtrace check (with the debug VM running):

```sh
make gdb GDB_FLAGS="-batch -ex 'hbreak kmain' -ex continue -ex bt -ex detach"
# Or, with python3 tools/build.py debug running instead:
python3 tools/build.py gdb --gdb-flags="-batch -ex 'hbreak kmain' -ex continue -ex bt -ex detach"
```

`GDB` and `QEMU` override executable paths in both runners. `GDB_FLAGS`
adds GDB arguments; `QEMU_FLAGS` adds debug QEMU arguments, e.g.
`QEMU_FLAGS='-d int,cpu_reset -D build/int.log'`. Python also accepts
`--gdb-flags` and `--qemu-flags`. A connection error usually means the
debug VM has not started or another process occupies port 1234; a missing
`build/kernel.elf` means you need to build/start the debug target first.

## Profiling

Build and profile a fresh headless TCG guest with one command:

```sh
make profile
make profile PROFILE_FLAGS='--cmd "ls /bin" --window all --hz 200 --top 20 --json build/profile.json --out build/profile.txt'
python3 tools/build.py profile --profile-flags "--window boot"
```

Both entry points build first; the Python runner also accepts the
`PROFILE_FLAGS` environment variable. To use an existing build directly,
run `python3 tools/profile.py`. The default command is `ls /bin`.
`--window cmd` (default) samples only the command; `boot` samples from CPU
start through the first logged-in shell prompt, and `all` samples both.
Phase timings always cover QEMU launch, first serial byte, `KESTREL READY`,
login prompt, shell prompt, and command start/end. Times are host monotonic
wall time, not guest CPU time; the command-end delta is its end-to-end latency.
Boot/login/command timeouts honor `KESTREL_E2E_TIMEOUT_SCALE` (default 1).
QEMU always exits afterward and guest disk writes use a temporary snapshot.

Each QMP round reads all CPUs' RIP, CS privilege level, and halted state.
Halted CPUs count as idle; remaining samples count as kernel (CPL 0) or user.
Percentages, including function percentages, use **all CPU samples** as the
denominator. A short command may yield few or no user samples; increase the
workload or frequency before drawing conclusions. `--hz` is the requested
round frequency, not a guaranteed rate. QMP register sampling perturbs TCG
and can materially slow it down; this is a statistical hotspot guide, not
a cycle-accurate benchmark. Idle samples include waiting secondary CPUs.

Kernel symbols come from `build/kernel.elf`, and the command's first word
selects `build/apps/<binary>` when present (these ELFs retain their symbol
tables, as do the `--strip-debug` rootfs copies). Add repeatable
`--user-elf PATH` options for other binaries. `nm` (or `$NM`) must be on PATH.
Only addresses inside text-symbol ranges are attributed. Unknown user
addresses appear as `[user 0x...]`. This sampler does not track processes or
load bias: shell/login/other processes can share virtual addresses with the
command, and multiple matching ELF symbols are shown separated by `|`.
Treat user attribution as candidate symbols, especially in the boot window,
for shell builtins, pipelines, or dynamically loaded code.
`--top` limits each function table; `--json` and `--out` save the same report
data and text respectively.

## Running in QEMU

QEMU is the reference target: it emulates the RTL8139 NIC the network
stack drives, so networking works there.

```sh
make run
```

or explicitly:

```sh
qemu-system-x86_64 \
    -drive file=build/os.img,format=raw -m 256M -no-reboot \
    -device rtl8139,netdev=n0 -netdev user,id=n0 \
    -serial stdio
```

Convenience launchers are provided that print the exact command before
running it:

```sh
sh run-qemu.sh                    # Linux / WSL2
sh run-qemu.sh --headless
sh run-qemu.sh --memory 512M --image build/os.img
```

```powershell
.\run-qemu.ps1                    # Windows PowerShell
.\run-qemu.ps1 -Headless
.\run-qemu.ps1 -Memory 512M
```

`run-qemu.ps1` looks for `qemu-system-x86_64` on `PATH`, then in
`C:\Program Files\qemu`, and tells you how to install it if it is
missing. The image itself still has to be built from WSL.

Both launchers pass any additional arguments straight through to QEMU,
so e.g. `sh run-qemu.sh -- -monitor telnet:127.0.0.1:4444,server,nowait`
works.

On Linux, `run-qemu.sh` and `tools/e2e.py` try KVM when `/dev/kvm` is
readable and writable and fall back to TCG if KVM is unavailable. To force
software emulation, use `sh run-qemu.sh -- -accel tcg` or
`python3 tools/e2e.py --accel tcg`.

Notes on the flags:

- `-serial stdio` attaches the serial console to your terminal. The
  kernel mirrors all console output to COM1 and accepts input from it,
  so the OS is fully usable over serial (this is how the test harness
  drives it).
- `-device rtl8139,netdev=n0 -netdev user,id=n0` gives the guest the one
  NIC it knows how to drive, behind QEMU user-mode networking.
- `-no-reboot` makes a triple fault stop QEMU instead of looping.
- `-m 256M` is plenty; the kernel sizes itself from the E820 map.

Ctrl-C in the terminal kills QEMU. In the VGA window use the QEMU menu
or close the window.

## Running in VirtualBox

Convert the raw image, then attach it to a new VM of type
**Other / Unknown (64-bit)** with an IDE controller:

```sh
sh tools/mkvm.sh          # or: make vm-images
# -> build/kestrel.vdi
```

or by hand:

```sh
VBoxManage convertfromraw build/os.img build/kestrel.vdi --format VDI
```

Settings that matter:

- System -> Enable I/O APIC: fine either way; the kernel uses the legacy
  8259 PIC.
- Storage: attach `kestrel.vdi` to the **IDE** controller as the primary
  master. The disk driver is ATA PIO on the primary bus (`kernel/ata.c`)
  and will not find a SATA/AHCI or NVMe disk.
- Network: Select **Intel PRO/1000 MT (82540EM)** as the network adapter.
  The kernel's `e1000` driver will initialize the device and use DHCP to configure
  networking automatically.

## Running in VMware

```sh
sh tools/mkvm.sh          # or: make vm-images
# -> build/kestrel.vmdk
```

or by hand:

```sh
qemu-img convert -O vmdk build/os.img build/kestrel.vmdk
```

Create a VM with **BIOS/legacy firmware** (not UEFI) and guest type
"Other 64-bit", remove the default disk and attach `kestrel.vmdk` as an
**IDE** disk. For networking, select an **e1000 / Intel PRO/1000 MT
(82540EM)** adapter; the kernel does not drive VMXNET3. Re-run the
`qemu-img convert` command (or `make vm-images`) after
rebuilding `build/os.img` to regenerate `build/kestrel.vmdk`.

## Running in Bochs

Bochs is useful because its built-in debugger can single-step the
bootloader. A minimal `bochsrc`:

```
megs: 256
romimage: file=/usr/share/bochs/BIOS-bochs-latest
vgaromimage: file=/usr/share/bochs/VGABIOS-lgpl-latest
ata0-master: type=disk, path="build/os.img", mode=flat
boot: disk
com1: enabled=1, mode=file, dev=bochs-serial.log
display_library: x
```

```sh
bochs -q -f bochsrc
```

Bochs has no RTL8139 either, so networking is unavailable there too.

## Running the tests

On slow TCG/CI runners, set `KESTREL_E2E_TIMEOUT_SCALE` to a finite positive
multiplier (default `1`). It scales every guest serial wait, including
explicit per-test overrides, boot/login, network/package tests, QEMU serial
connection setup, monitor connections and guest exit waits. For example:

```sh
KESTREL_E2E_TIMEOUT_SCALE=10 python3 tools/e2e.py --only ls-bin
KESTREL_E2E_TIMEOUT_SCALE=10 make smoke
KESTREL_E2E_TIMEOUT_SCALE=10 python3 tools/build.py smoke
```

Both build entry points inherit the same environment variable; no extra
flags are needed. The 20-second default guest wait becomes 200 seconds at
scale 10. Serial waits use that timeout as an **idle limit**, reset whenever
raw serial bytes arrive (including partial lines and ANSI escapes). Thus
slow commands that keep producing output can complete without configuring
the environment variable. Each serial assertion also has a hard cap of
**10 times its scaled idle limit**, measured from the start of that wait,
so endless output cannot keep a broken test alive indefinitely. A silent
guest still times out after the idle limit. Guest failure/EOF is reported
immediately. Connection and guest-exit waits retain absolute deadlines.
Host fixture HTTP/TLS behavior (including `/compat`) and forced process
cleanup deadlines are deliberately unchanged. Invalid scales are rejected
before starting QEMU. Choose a scale appropriate to the runner; no automatic
boot calibration is used because boot speed need not predict directory or
network test speed.

```sh
make test           # equivalent to: python3 tools/e2e.py
make smoke          # boot + login + shell prompt + guest exit status
python3 tools/e2e.py --list      # list test names
python3 tools/e2e.py --selftest  # check the harness itself, no image needed
```

`tools/e2e.py` boots `build/os.img` in headless QEMU
(`-display none -serial stdio`), waits for `KESTREL READY`, then drives
the shell over the serial console. It is pure Python 3 standard library.
Exit code 0 means everything passed (SKIPs allowed); 1 means a failure,
in which case the last 40 lines of serial output are printed.

The suite covers boot, the shell prompt, `help`, `echo`, `ls /bin`,
`cat /etc/motd`, a `writefile`/`cat` filesystem round trip, `ps`,
`free`, `ping`, `nslookup` and `uptime`. Network tests report SKIP
rather than FAIL when the host has no outbound connectivity.

See [docs/testing.md](testing.md) for the harness internals.

To validate the generated filesystem image on its own:

```sh
make fsck           # python3 tools/kfsck.py -l build/fs.img
```

## Expected first-boot output

On the serial console (and, in colour, on the VGA text console) a
healthy boot looks like this. Numbers vary with the machine; the exact
strings come from `kernel/main.c` and the subsystem initialisers.

```
  KestrelOS 0.1.0 (x86-64)
  from-scratch kernel booted in long mode

mem: 255 MiB usable (6 E820 entries)
irq: gdt/idt/pic up, timer 100 Hz, keyboard + serial input
fpu: x87 + SSE enabled (FXSAVE state per task)
mem: pmm 64000 pages free, paging rebuilt, heap ready
proc: scheduler online
ata: primary master: QEMU HARDDISK, 65536 sectors (32 MiB)
vfs: root filesystem mounted
pci: 00:00.0 vendor 8086 device 1237 class 06.00
...
pci: 5 device function(s) found
rtl8139: io 0xc000 irq 11 mac 52:54:00:12:34:56
net: up, mac 52:54:00:12:34:56
net: ip 10.0.2.15/24 gw 10.0.2.2 dns 10.0.2.3 (static)
syscall: int 0x80 dispatcher + user fault handler installed

KESTREL READY

```

Then PID 1 (`/bin/init`) prints `/etc/motd` — an ASCII kestrel and the
line `KestrelOS -- a from-scratch x86-64 OS` — and spawns `/bin/sh`,
which gives you:

```
kestrel:/$
```

Type `help` for the command list. `init` restarts the shell whenever it
exits, so `exit` (or ctrl-D on an empty line) just gives you a fresh
prompt.

The networking addresses above are static, hard-coded in
`kernel/net.c` to match QEMU user-mode networking defaults
(guest 10.0.2.15/24, gateway 10.0.2.2, DNS 10.0.2.3). There is no DHCP
client. On a hypervisor without an RTL8139 you will instead see
`net: no rtl8139 found, networking disabled` and the boot continues
normally.

## Shell commands

The shell (`apps/sh.c`) prompts with `kestrel:<cwd>$`, splits the line on
whitespace into at most 16 tokens (double quotes group words), and
resolves a command name as an absolute path, then `<cwd>/name`, then
`/bin/name`. Paths may be absolute or relative to the current directory.

On top of that it offers:

- **Line editing** — insert anywhere on the line; left/right, home/end
  (also ctrl-A/ctrl-E), backspace, delete, ctrl-U (kill line), ctrl-K
  (kill to end); ctrl-C cancels the line, ctrl-D on an empty line exits.
- **History** — up/down recall the last 32 commands; the `history`
  builtin lists them.
- **Tab completion** — command names from `/bin` in the first word,
  file and directory names elsewhere.
- **I/O redirection** — `cmd > file` truncates, `cmd >> file` appends,
  `cmd < file` feeds the file to the command's stdin. External commands
  get the files opened onto fd 0/1 by the kernel (`SYS_SPAWN_IO`), so
  every program's normal output/input is redirected; builtin output
  works with `>`/`>>` too. A quoted `">"` is a literal argument.
- **Syntax** — `;` separates commands on one line, `#` starts a
  comment, `$?` expands to the last exit status and `$PWD` to the
  current directory.

A minimal fallback shell without any of this is kept as `/bin/minsh`
(run `minsh`, leave with `exit`).

`/bin/help` is the authoritative in-system list; run it after any change
to `apps/`.

### Builtins

| Builtin       | Description                                          |
|---------------|------------------------------------------------------|
| `cd [dir]`    | change directory; no argument means `/`              |
| `pwd`         | print the current directory                          |
| `exit [code]` | leave the shell (init immediately restarts it)       |
| `help`        | summary of builtins, editing keys and shell syntax   |
| `history`     | list the remembered commands, oldest first           |
| `clear`       | clear the screen                                     |
| `which <cmd>` | show what a name resolves to (builtin or path)       |
| `set`         | print the shell variables (`PWD`, `?`)               |

### Programs in `/bin`

| Command                              | Description                                             |
|--------------------------------------|---------------------------------------------------------|
| `help`                               | list every command with a one-line description          |
| `minsh`                              | minimal fallback shell; `exit` returns to `/bin/sh`     |
| `ls [dir]`                           | list a directory: type, size, name; directories first   |
| `cat <file>...`                      | print file contents                                     |
| `head [-n N] [file...]`              | first N lines (default 10); reads the console with no file |
| `wc [-l] [-w] [-c] [file...]`        | count lines, words and bytes                            |
| `hexdump <file>...`                  | canonical hex + ASCII dump, 16 bytes per row            |
| `echo <words...>`                    | print the arguments joined by spaces                    |
| `touch <file>...`                    | create empty files (KFS has no timestamps)              |
| `cp <src> <dst>`                     | copy a file; `<dst>` may be a directory                 |
| `mv <src> <dst>`                     | move/rename a file (copy + unlink; KFS has no rename)   |
| `rm <path>...`                       | remove files                                            |
| `mkdir <path>...`                    | create directories                                      |
| `writefile <path>`                   | type text into a file, finish with ctrl-D               |
| `edit [file]`                        | full-screen text editor; ctrl-Z/ctrl-Y undo/redo, ctrl-S saves, ctrl-Q quits |
| `ps`                                 | list processes: PID, state, name                        |
| `free`                               | physical memory usage in KiB and MiB                    |
| `uptime`                             | time since boot as `h:mm:ss`                            |
| `sysinfo`                            | neofetch-style summary: logo, kernel, memory, net, uptime |
| `clear`                              | clear the screen                                        |
| `ping <host> [count]`                | ICMP echo round-trip time (default 4 packets)           |
| `nslookup <name>`                    | resolve a hostname via DNS                              |
| `udp send <ip> <port> <message...>`  | send one UDP datagram (source port 40000)               |
| `udp listen <port>`                  | print incoming datagrams until `q`                      |
| `snake`                              | the classic snake game; arrows steer, `q` quits, `r` restarts |

`init` is also in `/bin` but is PID 1, started by the kernel; you do not
run it from the shell.

Two applications take over the whole screen:

- **`edit`** — rows 1-23 are text with horizontal scrolling, row 24 is an
  inverse status bar, row 25 is the message line. Ctrl-S saves, ctrl-Q
  quits (press twice if the buffer is modified).
- **`snake`** — a bordered 78x22 playfield on an 80 ms tick. Arrow keys
  steer, walls kill, food grows the snake, `q` quits, `r` restarts after
  death.

Both work on the VGA console and over serial, since the console layer
understands the ANSI sequences the libc `term_*` helpers emit.

## Troubleshooting

### Black screen / nothing happens after "Booting from Hard Disk"

- **Wrong disk controller.** The ATA PIO driver only probes the primary
  bus. Attach the image as an IDE primary master; SATA/AHCI, SCSI, USB
  and NVMe are not supported. In QEMU this is what plain
  `-drive file=...,format=raw` gives you.
- **Stale or partial image.** Run `make clean && make`. `tools/mkimage.py`
  refuses to build an oversized image, so a successful build means stage 1
  is exactly 512 bytes, stage 2 fits in LBA 1-63 and the kernel fits in
  LBA 64-2047.
- **No serial output either.** Boot with `-serial stdio` and look at the
  first lines. If not even `KestrelOS 0.1.0` appears, the failure is in
  the bootloader; Bochs with its debugger is the fastest way to see where.
- **A 32-bit-only host or emulator.** The kernel requires x86-64 long
  mode. `qemu-system-x86_64` (not `qemu-system-i386`) is required.
- **VM refuses to boot the disk.** Make sure the VM is set to boot from
  hard disk and that the firmware is **BIOS/legacy**, not pure UEFI —
  there is no UEFI loader, only an MBR boot sector.

### No network / `ping` and `nslookup` fail

- **No supported NIC found.** Look for
  `net: no NIC found, networking disabled` in the boot log. Ensure the hypervisor
  is configured to use either an RTL8139 (QEMU default) or Intel PRO/1000 MT / 82540EM
  (VirtualBox default `e1000`).
- **DHCP configuration.** `kernel/net.c` attempts DHCP auto-configuration at boot and falls
  back to standard static defaults (`10.0.2.15/24`, gateway `10.0.2.2`, DNS `10.0.2.3`).
  Check the boot log for the acquired lease or the fallback notice when
  diagnosing a non-default network topology.
- **`ping` to an outside host times out.** QEMU user-mode networking does
  not forward ICMP to the internet on every host/platform. `ping 10.0.2.2`
  (the built-in gateway) is the reliable check; the test harness treats an
  external ping failure as a SKIP for the same reason.
- **Check what the kernel thinks.** `sysinfo` prints the NIC MAC and the
  configured addresses, so you can tell "no NIC" from "NIC but no route".

### `vfs: WARNING: no root filesystem` / disk not found

- The kernel could not read a valid KFS superblock from LBA 2048 of the
  primary master. Confirm the boot log line
  `ata: primary master: ..., N sectors` is present: if it says
  `ata: primary master not present` or `ata: no controller on primary bus`,
  the problem is the controller attachment (see above), not the filesystem.
- If ATA is fine but the FS is not, the image may have been built without
  the filesystem stage. Rebuild with `make clean && make` and verify with
  `make fsck`, which runs `tools/kfsck.py` over `build/fs.img` and lists
  the tree.
- A diskless boot is survivable: the kernel prints
  `vfs: no root filesystem, running diskless` and continues, but `init`
  cannot be loaded, so you get no shell.

### `sh: command not found: <name>`

The binary is not in `/bin`. `ls /bin` shows what was baked into the
image; every `apps/*.c` becomes `/bin/<name>` at build time, so a new app
needs a rebuild of the filesystem image (`make`) and a fresh boot.

### The keyboard behaves strangely after using ctrl

Prefer the serial console (`-serial stdio`) if the VGA keyboard gets into
a bad state; a reboot clears it.

### `make test` fails but the OS boots fine by hand

- Make sure `qemu-system-x86_64` is on `PATH` — `tools/e2e.py` invokes it
  by name.
- Run it from the repository root; the harness uses paths relative to the
  current directory.
- `python3 tools/e2e.py --selftest` verifies the harness plumbing without
  an image; if that fails, the problem is the host, not the OS.
