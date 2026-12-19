# KestrelOS build. Run from Linux/WSL: make, make run, make test
CC      ?= gcc
CXX     ?= g++
LD      ?= ld
OBJCOPY ?= objcopy
NASM    ?= nasm
PY      ?= $(shell command -v python3 >/dev/null 2>&1 && echo python3 || echo python)
QEMU    ?= qemu-system-x86_64
QEMU_FLAGS ?=
GDB     ?= gdb
GDB_FLAGS ?=
AR      ?= ar
RUSTC   ?= rustc

IS_CLANG := $(findstring clang,$(shell $(CC) --version 2>/dev/null))
IS_CLANGXX := $(findstring clang,$(shell $(CXX) --version 2>/dev/null))
TARGET_FLAGS := $(if $(IS_CLANG),--target=x86_64-unknown-none-elf,) -march=x86-64 -mtune=generic
KREG_FLAGS   := $(if $(IS_CLANG),-mgeneral-regs-only,-mno-mmx -mno-sse -mno-sse2)
LD_NOWARN_RWX := $(if $(shell $(LD) --help 2>&1 | grep -F -- '--no-warn-rwx-segments'),--no-warn-rwx-segments,)

BUILD := build

.DEFAULT_GOAL := all

# Build configuration. `config` (repo root) generates kernel/include/config.h
# and this fragment; it is included above the wildcards so the object and app
# lists can be filtered. GNU make remakes an included file and restarts
# itself, so the rule further down keeps it current on its own.
-include $(BUILD)/config.mk

CFLAGS := $(TARGET_FLAGS) -m64 -ffreestanding -nostdlib -fno-stack-protector \
          -fno-pic -fno-pie -fno-builtin -mno-red-zone $(KREG_FLAGS) \
          -mcmodel=kernel -fno-omit-frame-pointer -Wall -Wextra -O2 -g \
          -Ikernel/include -Iabi -MMD -MP
LDFLAGS := -nostdlib -z max-page-size=0x1000 --gc-sections $(LD_NOWARN_RWX)

UCFLAGS := $(TARGET_FLAGS) -m64 -ffreestanding -nostdlib -fno-stack-protector \
           -fno-pic -fno-pie -fno-builtin -mno-red-zone -Wall -Wextra -O2 -g \
           -Ilibc/include -Iabi -Ilibgui \
           -Ilibz -Ilibtls -Ilibimg -Ilibweb -Ilibjs -Irust/kestrel_wasm/include -Irust/kestrel_h2/include -MMD -MP

UCXXFLAGS := $(TARGET_FLAGS) -m64 -std=c++20 -ffreestanding -nostdlib \
             -fno-exceptions -fno-rtti -fno-threadsafe-statics \
             -fno-stack-protector -fno-pic -fno-pie -fno-builtin \
             -mno-red-zone -Wall -Wextra -O2 -g \
             -Ilibc/include -Iabi -Ilibgui \
             -Ilibz -Ilibtls -Ilibimg -Ilibweb -Ilibjs -Irust/kestrel_wasm/include -Irust/kestrel_h2/include -MMD -MP

KERNEL_CSRC := $(filter-out $(CONFIG_KERNEL_EXCLUDE), $(sort $(wildcard kernel/*.c)))
KERNEL_ASRC := $(sort $(wildcard kernel/*.asm))
KERNEL_OBJS := $(BUILD)/kernel/entry.o \
               $(filter-out $(BUILD)/kernel/entry.o, \
                 $(patsubst kernel/%.asm,$(BUILD)/kernel/%.o,$(KERNEL_ASRC))) \
               $(patsubst kernel/%.c,$(BUILD)/kernel/%.o,$(KERNEL_CSRC))


# The bare-metal x86_64-unknown-none target already disables MMX/SSE and uses
# soft-float; keep the redundant SSE mask explicit without re-requesting the
# deprecated feature names that new rustc versions diagnose.
RUST_SLIPSTREAM := $(BUILD)/rust/libkestrel_slipstream.a
RUST_SLIPSTREAM_SRC := rust/kestrel_slipstream/src/lib.rs
RUST_WASM := $(BUILD)/rust/libkestrel_wasm.a
RUST_WASM_SRC := $(wildcard rust/kestrel_wasm/src/*.rs)
RUST_H2 := $(BUILD)/rust/libkestrel_h2.rlib
RUST_H2_SRC := $(wildcard rust/kestrel_h2/src/*.rs) $(wildcard rust/kestrel_h2/src/conn/*.rs)

$(RUST_SLIPSTREAM): $(RUST_SLIPSTREAM_SRC) rust/kestrel_slipstream/Cargo.toml
	@mkdir -p $(dir $@)
	$(RUSTC) --edition=2021 --target=x86_64-unknown-none --crate-type=staticlib \
	  -C opt-level=s -C panic=abort -C relocation-model=static \
	  -C code-model=kernel -C target-feature=-sse,-sse2 -D warnings \
	  $(RUST_SLIPSTREAM_SRC) -o $@

$(RUST_WASM): $(RUST_WASM_SRC) rust/kestrel_wasm/Cargo.toml
	@mkdir -p $(dir $@)
	$(RUSTC) --edition=2021 --target=x86_64-unknown-none --crate-type=staticlib \
	  --cfg kestrel_nostd -C opt-level=s -C panic=abort \
	  -C relocation-model=static -C code-model=small -D warnings \
	  rust/kestrel_wasm/src/lib.rs -o $@

# kestrel_h2 is an rlib rather than a staticlib because the browser already
# links kestrel_wasm: rustc requires every standalone staticlib to carry its
# own allocation/panic shim, and duplicate shims cannot be linked.  This rlib
# omits that shim and deliberately reuses kestrel_wasm's equivalent one.
$(RUST_H2): $(RUST_H2_SRC) rust/kestrel_h2/Cargo.toml
	@mkdir -p $(dir $@)
	$(RUSTC) --edition=2021 --target=x86_64-unknown-none --crate-type=rlib --crate-name kestrel_h2 \
	  --cfg kestrel_nostd --cfg kestrel_h2_shared_rust_runtime \
	  -C opt-level=s -C panic=abort \
	  -C relocation-model=static -C code-model=small -D warnings \
	  rust/kestrel_h2/src/lib.rs -o $@

# crt0 is linked explicitly first on every app, so it stays out of the
# archive; everything else is pulled in on demand by the linker.
CRT0      := $(BUILD)/libc/crt0.o
LIBC_OBJS := $(filter-out $(CRT0), \
               $(patsubst libc/%.c,$(BUILD)/libc/%.o,$(wildcard libc/*.c)) \
               $(patsubst libc/%.cc,$(BUILD)/libc/%.o,$(wildcard libc/*.cc)) \
               $(patsubst libc/%.asm,$(BUILD)/libc/%.o,$(wildcard libc/*.asm)))
LIBC_A    := $(BUILD)/libc.a

LIBGUI_OBJS := $(patsubst libgui/%.c,$(BUILD)/libgui/%.o,$(wildcard libgui/*.c))
LIBGUI_A    := $(BUILD)/libgui.a

# Browser stack. Each is its own archive so a program that does not use a
# library does not carry it: only the browser links libweb, and only https
# pulls in libtls.
BROWSER_LIBS := libz libtls libimg libweb libjs
BROWSER_ARCHIVES := $(foreach l,$(BROWSER_LIBS),$(BUILD)/$(l).a)

define BROWSER_LIB_RULE
$(BUILD)/$(1)/%.o: $(1)/%.c
	@mkdir -p $$(dir $$@)
	$(CC) $(UCFLAGS) -c $$< -o $$@

$(BUILD)/$(1).a: $$(patsubst $(1)/%.c,$(BUILD)/$(1)/%.o,$$(wildcard $(1)/*.c))
	@mkdir -p $(BUILD)
	$$(if $$^,$(AR) rcs $$@ $$^,$(AR) rcs $$@)
endef
$(foreach l,$(BROWSER_LIBS),$(eval $(call BROWSER_LIB_RULE,$(l))))

# The cascade's DOM binding (css_dom_ops / css_style_dom_sink) is compiled
# in only here, so the CSS engine stays usable without a DOM.
$(BUILD)/libweb/style.o: libweb/style.c
	@mkdir -p $(dir $@)
	$(CC) $(UCFLAGS) -DCSS_WITH_DOM -c $< -o $@

APP_NAMES := $(filter-out $(CONFIG_APPS_EXCLUDE), \
               $(sort $(patsubst apps/%.c,%,$(wildcard apps/*.c)) \
                      $(patsubst apps/%.cc,%,$(wildcard apps/*.cc))))
APP_BINS  := $(patsubst %,$(BUILD)/apps/%,$(APP_NAMES))
DYNAMIC_APP := $(BUILD)/apps/dynhello
DYNAMIC_LIB := $(BUILD)/lib/libgreet.so
APP_BINS += $(DYNAMIC_APP)

# Packages are built like apps but staged into .kpkg archives instead of /bin.
PKG_NAMES := $(notdir $(wildcard packages/*))
PKG_SRC   := $(wildcard packages/*/src/*.c)
KPKGS     := $(patsubst %,$(BUILD)/repo/%.kpkg,$(PKG_NAMES))
PKG_PROGS := $(foreach s,$(PKG_SRC),\
               $(BUILD)/pkg/$(word 2,$(subst /, ,$(s)))/root/bin/$(notdir $(basename $(s))))
PKG_DATA  := $(shell $(PY) -c "import os; print(' '.join(os.path.join(r,f).replace(os.sep,'/') for r,_,fs in os.walk('packages') if '/root' in r.replace(os.sep,'/') for f in fs))" 2>/dev/null)

ROOTFS_SRC := $(shell $(PY) -c "import os; print(' '.join(os.path.join(r,f).replace(os.sep,'/') for r,_,fs in os.walk('rootfs') for f in fs))" 2>/dev/null)


QEMU_BASE := -drive file=$(BUILD)/os.img,format=raw -no-reboot -smp 2 \
             -device rtl8139,netdev=n0 -netdev user,id=n0

.PHONY: all run run-headless debug gdb profile test test-e1000 test-net test-tcp test-checksum test-dns \
        test-console-scroll test-hangar test-hangar-host test-usb-hid \
        test-random test-mission test-jpeg-prog test-img-formats test-browser-host test-gui-host \
        test-kfs test-kfs-readdir test-kfs-journal test-kfs-boot-recovery smoke smoke-e1000 fsck \
        test-libc-string test-wasm test-h2 test-http-h2 \
        screenshot vm-images clean help reconfig checkconfig

all: $(BUILD)/os.img

# ---------------- kernel ----------------

$(BUILD)/kernel/%.o: kernel/%.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD)/kernel/%.o: kernel/%.asm
	@mkdir -p $(dir $@)
	$(NASM) -f elf64 $< -o $@

$(BUILD)/kernel.elf: $(KERNEL_OBJS) $(RUST_SLIPSTREAM) kernel/linker.ld
	$(LD) $(LDFLAGS) -T kernel/linker.ld -o $@ $(KERNEL_OBJS) $(RUST_SLIPSTREAM)

$(BUILD)/kernel.bin: $(BUILD)/kernel.elf
	$(OBJCOPY) -O binary $< $@

# ---------------- kernel modules ----------------
# Built exactly like the kernel but never linked: the ET_REL object *is*
# the .kmod. -fno-common keeps SHN_COMMON symbols out (the loader refuses
# them) and -fno-asynchronous-unwind-tables keeps .eh_frame -- which is
# SHF_ALLOC, so it would be copied and relocated for nothing -- out.
MODCFLAGS := $(TARGET_FLAGS) -m64 -ffreestanding -nostdlib -fno-stack-protector \
             -fno-pic -fno-pie -fno-builtin -mno-red-zone $(KREG_FLAGS) \
             -mcmodel=kernel -fno-common -fno-asynchronous-unwind-tables \
             -Wall -Wextra -O2 -Ikernel/include -Iabi -MMD -MP

MOD_NAMES := $(patsubst modules/%.c,%,$(wildcard modules/*.c))
MOD_BINS  := $(patsubst %,$(BUILD)/modules/%.kmod,$(MOD_NAMES))

$(BUILD)/modules/%.kmod: modules/%.c
	@mkdir -p $(dir $@)
	$(CC) $(MODCFLAGS) -c $< -o $@

# ---------------- configuration ----------------

# One mkconfig run writes both outputs; the header rule only orders them.
# Outputs are rewritten only when their content changes, so regenerating
# the configuration does not force a needless kernel rebuild.
$(BUILD)/config.mk: config tools/mkconfig.py
	@mkdir -p $(BUILD)
	$(PY) tools/mkconfig.py --config config \
	  --header kernel/include/config.h --mk $@ --quiet

kernel/include/config.h: $(BUILD)/config.mk
	@:

reconfig:
	$(PY) tools/mkconfig.py --config config \
	  --header kernel/include/config.h --mk $(BUILD)/config.mk

checkconfig:
	$(PY) tools/mkconfig.py --config config --check

# ---------------- bootloader ----------------

$(BUILD)/stage1.bin: boot/stage1.asm
	@mkdir -p $(BUILD)
	$(NASM) -f bin $< -o $@

$(BUILD)/stage2.bin: boot/stage2.asm $(BUILD)/kernel.bin
	$(NASM) -f bin \
	  -DKERNEL_SECTORS=$$($(PY) -c "import os; print((os.path.getsize('$(BUILD)/kernel.bin')+511)//512)") \
	  $< -o $@

# ---------------- userspace ----------------

$(BUILD)/libc/%.o: libc/%.c
	@mkdir -p $(dir $@)
	$(CC) $(UCFLAGS) -c $< -o $@

$(BUILD)/libc/%.o: libc/%.cc
	@mkdir -p $(dir $@)
	$(CXX) $(UCXXFLAGS) -c $< -o $@

$(BUILD)/libc/%.o: libc/%.asm
	@mkdir -p $(dir $@)
	$(NASM) -f elf64 $< -o $@

$(BUILD)/libgui/%.o: libgui/%.c
	@mkdir -p $(dir $@)
	$(CC) $(UCFLAGS) -c $< -o $@

# Archives, so an app links only the objects it actually references.
$(LIBC_A): $(LIBC_OBJS)
	$(AR) rcs $@ $^

$(LIBGUI_A): $(LIBGUI_OBJS)
	$(AR) rcs $@ $^

$(BUILD)/apps/%.o: apps/%.c
	@mkdir -p $(dir $@)
	$(CC) $(UCFLAGS) -c $< -o $@

$(BUILD)/apps/%.o: apps/%.cc
	@mkdir -p $(dir $@)
	$(CXX) $(UCXXFLAGS) -c $< -o $@

USER_LINK = $(LD) -nostdlib -z max-page-size=0x1000 --gc-sections -T apps/user.ld -o $@

$(BUILD)/apps/%: $(BUILD)/apps/%.o $(CRT0) $(LIBC_A) $(LIBGUI_A) apps/user.ld
	$(USER_LINK) $(CRT0) $< $(LIBGUI_A) $(LIBC_A)

# Minimal ELF64 dynamic-linking fixture. The executable is ET_DYN and carries
# DT_NEEDED=libgreet.so plus eager PLT relocations; it intentionally links no
# static libc, so a successful run proves that the dependency was mapped and
# its symbols resolved.
DYN_COMMON_CFLAGS := $(TARGET_FLAGS) -m64 -ffreestanding -nostdlib \
                     -fno-stack-protector -fno-builtin -mno-red-zone \
                     -Wall -Wextra -O2 -g

$(BUILD)/dynamic/libgreet.o: dynamic/libgreet.c
	@mkdir -p $(dir $@)
	$(CC) $(DYN_COMMON_CFLAGS) -fPIC -c $< -o $@

$(BUILD)/dynamic/dynhello.o: dynamic/dynhello.c
	@mkdir -p $(dir $@)
	$(CC) $(DYN_COMMON_CFLAGS) -fPIE -c $< -o $@

$(DYNAMIC_LIB): $(BUILD)/dynamic/libgreet.o
	@mkdir -p $(dir $@)
	$(LD) -nostdlib -z max-page-size=0x1000 -shared --hash-style=sysv -soname libgreet.so -o $@ $<

$(DYNAMIC_APP): $(BUILD)/dynamic/dynhello.o $(DYNAMIC_LIB)
	@mkdir -p $(dir $@)
	$(LD) -nostdlib -z max-page-size=0x1000 -pie --hash-style=sysv -e _start -L$(BUILD)/lib \
	  -o $@ $(BUILD)/dynamic/dynhello.o -lgreet

# The browser also needs its rendering engine and the whole web stack.
# Archive order matters: libweb calls libz/libtls/libimg/libjs, so those
# follow it on the line, and libc is last because everything calls it.
$(BUILD)/apps/browser: $(BUILD)/apps/browser.o $(CRT0) $(LIBC_A) \
                       $(LIBGUI_A) $(BROWSER_ARCHIVES) $(RUST_H2) $(RUST_WASM) apps/user.ld
	$(USER_LINK) $(CRT0) $(BUILD)/apps/browser.o \
	  $(BUILD)/libweb.a $(RUST_H2) $(BUILD)/libjs.a $(BUILD)/libimg.a \
	  $(BUILD)/libtls.a $(BUILD)/libz.a $(LIBGUI_A) $(RUST_WASM) $(LIBC_A)

# gview links the clean-room image decoders; PNG pulls in libz inflate.
$(BUILD)/apps/gview: $(BUILD)/apps/gview.o $(CRT0) $(LIBC_A) \
                     $(LIBGUI_A) $(BUILD)/libimg.a $(BUILD)/libz.a apps/user.ld
	$(USER_LINK) $(CRT0) $(BUILD)/apps/gview.o \
	  $(BUILD)/libimg.a $(BUILD)/libz.a $(LIBGUI_A) $(LIBC_A)

# tlstest is the only non-browser program that needs the TLS stack.
$(BUILD)/apps/tlstest: $(BUILD)/apps/tlstest.o $(CRT0) $(LIBC_A) \
                       $(LIBGUI_A) $(BUILD)/libtls.a apps/user.ld
	$(USER_LINK) $(CRT0) $(BUILD)/apps/tlstest.o $(LIBGUI_A) \
	  $(BUILD)/libtls.a $(LIBC_A)

# kjs links libjs for CLI and immediate-mode native GUI JS scripting.
$(BUILD)/apps/kjs: $(BUILD)/apps/kjs.o $(CRT0) $(LIBC_A) \
                   $(LIBGUI_A) $(BUILD)/libjs.a $(RUST_WASM) apps/user.ld
	$(USER_LINK) $(CRT0) $(BUILD)/apps/kjs.o $(BUILD)/libjs.a \
	  $(LIBGUI_A) $(RUST_WASM) $(LIBC_A)

# kwasm is the standalone WebAssembly runtime.
$(BUILD)/apps/kwasm: $(BUILD)/apps/kwasm.o $(CRT0) $(LIBC_A) \
                     $(LIBGUI_A) $(RUST_WASM) apps/user.ld
	$(USER_LINK) $(CRT0) $(BUILD)/apps/kwasm.o \
	  $(LIBGUI_A) $(RUST_WASM) $(LIBC_A)

# libc/http.c supports both TCP and verified TLS. These clients pull that
# object from libc.a, so resolve the intentional libc<->libtls references
# as one archive group.
HTTP_TLS_APPS := curl wget kpkg
define HTTP_TLS_APP_RULE
$(BUILD)/apps/$(1): $(BUILD)/apps/$(1).o $(CRT0) $(LIBC_A) \
                    $(LIBGUI_A) $(BUILD)/libtls.a apps/user.ld
	$(LD) -nostdlib -z max-page-size=0x1000 --gc-sections -T apps/user.ld -o $$@ \
	  $(CRT0) $(BUILD)/apps/$(1).o $(LIBGUI_A) \
	  --start-group $(LIBC_A) $(BUILD)/libtls.a --end-group
endef
$(foreach a,$(HTTP_TLS_APPS),$(eval $(call HTTP_TLS_APP_RULE,$(a))))

# ---------------- packages ----------------

define PKG_PROG_RULE
$(BUILD)/pkgobj/$(1)/$(2).o: packages/$(1)/src/$(2).c
	@mkdir -p $$(dir $$@)
	$(CC) $(UCFLAGS) -c $$< -o $$@

$(BUILD)/pkg/$(1)/root/bin/$(2): $(BUILD)/pkgobj/$(1)/$(2).o $(CRT0) $(LIBC_A) \
                                 $(LIBGUI_A) apps/user.ld
	@mkdir -p $$(dir $$@)
	$(LD) -nostdlib -z max-page-size=0x1000 --gc-sections -T apps/user.ld -o $$@ \
	  $(CRT0) $(BUILD)/pkgobj/$(1)/$(2).o $(LIBGUI_A) $(LIBC_A)
	$(OBJCOPY) --strip-debug $$@
endef
$(foreach p,$(PKG_NAMES),$(foreach s,$(wildcard packages/$(p)/src/*.c),\
  $(eval $(call PKG_PROG_RULE,$(p),$(notdir $(basename $(s)))))))

$(BUILD)/repo/%.kpkg: packages/%/manifest $(PKG_PROGS) tools/mkpkg.py $(PKG_DATA)
	@mkdir -p $(BUILD)/pkg/$*/root $(BUILD)/repo
	if [ -d packages/$*/root ]; then cp -r packages/$*/root/. $(BUILD)/pkg/$*/root/; fi
	$(PY) tools/mkpkg.py --manifest packages/$*/manifest \
	  --root $(BUILD)/pkg/$*/root --out $@

$(BUILD)/repo/index.kpi: $(KPKGS) tools/mkrepo.py
	$(PY) tools/mkrepo.py --repo $(BUILD)/repo --out $@

# ---------------- filesystem image ----------------

$(BUILD)/fs.img: $(APP_BINS) $(DYNAMIC_LIB) $(MOD_BINS) tools/mkfs.py $(ROOTFS_SRC) $(KPKGS) \
                 $(BUILD)/repo/index.kpi tools/mkaudio.py tools/mkchime.py
	rm -rf $(BUILD)/rootfs
	mkdir -p $(BUILD)/rootfs/bin $(BUILD)/rootfs/dev $(BUILD)/rootfs/run $(BUILD)/rootfs/media \
	         $(BUILD)/rootfs/tmp $(BUILD)/rootfs/var/log \
	         $(BUILD)/rootfs/lib/modules \
	         $(BUILD)/rootfs/var/pkg/repo $(BUILD)/rootfs/var/pkg/db \
	         $(BUILD)/rootfs/var/pkg/cache
	if [ -d rootfs ]; then cp -r rootfs/. $(BUILD)/rootfs/; fi
	$(PY) tools/mkaudio.py $(BUILD)/rootfs/doc/tone.pcm
	$(PY) tools/mkchime.py $(BUILD)/rootfs/media/chime.wav
	cp $(APP_BINS) $(BUILD)/rootfs/bin/
	# Keep symbol-bearing build artifacts for debugging, but do not spend KFS
	# file blocks on DWARF sections that the target loader never reads.
	for app in $(notdir $(APP_BINS)); do \
	  $(OBJCOPY) --strip-debug $(BUILD)/rootfs/bin/$$app; \
	done
	cp $(DYNAMIC_LIB) $(BUILD)/rootfs/lib/
	$(OBJCOPY) --strip-debug $(BUILD)/rootfs/lib/libgreet.so
	cp $(MOD_BINS) $(BUILD)/rootfs/lib/modules/
	cp $(KPKGS) $(BUILD)/repo/index.kpi $(BUILD)/rootfs/var/pkg/repo/
	$(PY) tools/mkfs.py --mode /etc/shadow:0600 --mode /var/pkg/db:0700 \
	  --mode /tmp:0777 --mode /run:0755 \
	  $(BUILD)/rootfs $@ 64

# ---------------- disk image ----------------

$(BUILD)/os.img: $(BUILD)/stage1.bin $(BUILD)/stage2.bin $(BUILD)/kernel.bin \
                 $(BUILD)/fs.img tools/mkimage.py
	$(PY) tools/mkimage.py $(BUILD)/stage1.bin $(BUILD)/stage2.bin \
	  $(BUILD)/kernel.bin $@ $(BUILD)/fs.img

run: all
	$(QEMU) $(QEMU_BASE) -serial stdio

run-headless: all
	$(QEMU) $(QEMU_BASE) -display none -serial stdio

debug: all
	$(QEMU) $(QEMU_BASE) -display none -serial stdio -s -S $(QEMU_FLAGS)

profile: all
	$(PY) tools/profile.py $(PROFILE_FLAGS)

gdb:
	$(GDB) -nx -x tools/.gdbinit $(GDB_FLAGS)

test: all
	$(PY) tools/e2e.py

test-e1000: all
	$(PY) tools/e2e.py --nic e1000

test-tcp:
	sh tools/run-tcp-tests.sh

test-checksum:
	sh tools/run-net-checksum-tests.sh

test-dns:
	sh tools/run-dns-tests.sh

test-net: test-tcp test-checksum test-dns

test-random:
	sh tools/run-random-tests.sh

test-console-scroll:
	@mkdir -p $(BUILD)
	$(CC) -std=c11 -Wall -Wextra -Werror -O2 -g \
	  -fsanitize=address,undefined -fno-omit-frame-pointer \
	  -Ikernel/include -Iabi -ffunction-sections -fdata-sections \
	  tools/test_console_scroll.c -Wl,--gc-sections -o $(BUILD)/test_console_scroll
	$(BUILD)/test_console_scroll

test-mission:
	@mkdir -p $(BUILD)/host-tests
	$(CC) -std=c11 -Wall -Wextra -Werror -O2 -g -fsanitize=address,undefined -fno-omit-frame-pointer -Ikernel/include -Iabi kernel/mission_core.c tools/test_mission.c -o $(BUILD)/host-tests/test_mission
	$(BUILD)/host-tests/test_mission
	$(CC) -std=c11 -Wall -Wextra -Werror -O2 -g -fsanitize=address,undefined -fno-omit-frame-pointer -Iabi -idirafter libc/include libc/mission.c tools/test_mission_manifest.c -o $(BUILD)/host-tests/test_mission_manifest
	$(BUILD)/host-tests/test_mission_manifest

test-hangar-host:
	sh tools/run-hangar-tests.sh

test-hangar: all test-hangar-host
	$(PY) tools/test_hangar_reboot.py

test-usb-hid:
	@mkdir -p $(BUILD)
	$(CC) -std=c11 -Wall -Wextra -Werror -O2 -g -fsanitize=address,undefined \
	  -Ikernel/include kernel/usb_hid_core.c tools/test_usb_hid.c -o $(BUILD)/test_usb_hid
	$(BUILD)/test_usb_hid

.PHONY: test-virtio
test-virtio:
	@mkdir -p $(BUILD)/host-tests
	$(CC) -std=c11 -Wall -Wextra -Werror -O2 -g -fsanitize=address,undefined -Ikernel/include kernel/virtio_ring.c kernel/virtio_net_core.c tools/test_virtio_ring.c -o $(BUILD)/host-tests/test_virtio_ring
	$(BUILD)/host-tests/test_virtio_ring

test-jpeg-prog:
	@mkdir -p $(BUILD)
	$(CC) -std=c11 -Wall -Wextra -Werror -O2 -Ilibimg -Ilibz \
	  -o $(BUILD)/test_jpeg_prog tools/test_jpeg_prog.c \
	  libimg/*.c libz/inflate.c libz/adler32.c libz/crc32.c
	$(BUILD)/test_jpeg_prog

test-img-formats:
	@mkdir -p $(BUILD)
	$(CC) -std=c11 -Wall -Wextra -Werror -O2 -Ilibimg -Ilibz \
	  -o $(BUILD)/test_img_formats tools/test_img_formats.c \
	  libimg/*.c libz/inflate.c libz/adler32.c libz/crc32.c
	$(BUILD)/test_img_formats

test-browser-host: test-jpeg-prog test-img-formats
	sh tools/run-jsdom-tests.sh
	sh tools/run-browser-stack.sh

.PHONY: test-play
test-play:
	mkdir -p $(BUILD)/host-tests
	$(CC) -std=c11 -Wall -Wextra -Werror -O2 -g -fsanitize=address,undefined \
	  -fno-omit-frame-pointer tools/test_play.c -o $(BUILD)/host-tests/test_play
	$(BUILD)/host-tests/test_play

test-gui-host:
	sh tools/run-gui-tests.sh

.PHONY: test-libc-string
test-libc-string:
	@mkdir -p $(BUILD)/host-tests
	$(CC) -std=c11 -Wall -Wextra -Werror -O2 -g -fsanitize=address,undefined \
	  -fno-omit-frame-pointer -fno-builtin -Ilibc/include -Iabi \
	  tools/test_libc_string.c -o $(BUILD)/host-tests/test_libc_string
	$(BUILD)/host-tests/test_libc_string

.PHONY: test-kxx
test-kxx:
	@mkdir -p $(BUILD)/host-tests
	$(CXX) -std=c++20 -Wall -Wextra -Werror -DKXX_HOST -Ilibc/include -Iabi \
	  tools/test_kxx.cc -o $(BUILD)/host-tests/test_kxx
	$(BUILD)/host-tests/test_kxx

.PHONY: test-wm-formation
test-wm-formation:
	@mkdir -p $(BUILD)/host-tests
	$(CC) -std=c11 -Wall -Wextra -Werror -O2 -g -fsanitize=address,undefined \
	  -fno-omit-frame-pointer -Ikernel/include -Iabi \
	  kernel/wm_formation.c tools/test_wm_formation.c -o $(BUILD)/host-tests/test_wm_formation
	$(BUILD)/host-tests/test_wm_formation

.PHONY: test-wm-scratchpad
test-wm-scratchpad:
	@mkdir -p $(BUILD)/host-tests
	$(CC) -std=c11 -Wall -Wextra -Werror -O2 -g -fsanitize=address,undefined \
	  -fno-omit-frame-pointer -Ikernel/include -Iabi \
	  tools/test_wm_scratchpad.c -o $(BUILD)/host-tests/test_wm_scratchpad
	$(BUILD)/host-tests/test_wm_scratchpad

.PHONY: test-wm-bindings
test-wm-bindings:
	@mkdir -p $(BUILD)/host-tests
	$(CC) -std=c11 -Wall -Wextra -Werror -O2 -g -fsanitize=address,undefined \
	  -fno-omit-frame-pointer -DWM_BINDINGS_HOST_TEST -Ikernel/include -Iabi \
	  -idirafter libc/include \
	  kernel/wm_bindings.c libc/wmkeys.c tools/test_wm_bindings.c -o $(BUILD)/host-tests/test_wm_bindings
	$(BUILD)/host-tests/test_wm_bindings

.PHONY: test-wm-rules
test-wm-rules:
	@mkdir -p $(BUILD)/host-tests
	$(CC) -std=c11 -Wall -Wextra -Werror -O2 -g -fsanitize=address,undefined \
	  -fno-omit-frame-pointer -Iabi -idirafter libc/include \
	  libc/wmkeys.c tools/test_wm_rules.c -o $(BUILD)/host-tests/test_wm_rules
	$(BUILD)/host-tests/test_wm_rules

.PHONY: test-wm-anim
test-wm-anim:
	@mkdir -p $(BUILD)/host-tests
	$(CC) -std=c11 -Wall -Wextra -Werror -O2 -g -fsanitize=address,undefined \
	  -fno-omit-frame-pointer -Ikernel/include -Iabi \
	  kernel/wm_anim.c tools/test_wm_anim.c -o $(BUILD)/host-tests/test_wm_anim
	$(BUILD)/host-tests/test_wm_anim

.PHONY: test-input-ring
test-input-ring:
	@mkdir -p $(BUILD)/host-tests
	$(CC) -std=c11 -Wall -Wextra -Werror -O2 -g -fsanitize=address,undefined \
	  -fno-omit-frame-pointer -Ikernel/include -Iabi \
	  tools/test_input_ring.c -o $(BUILD)/host-tests/test_input_ring
	$(BUILD)/host-tests/test_input_ring

.PHONY: test-wm-tile
test-wm-tile:
	@mkdir -p $(BUILD)/host-tests
	$(CC) -std=c11 -Wall -Wextra -Werror -O2 -g -fsanitize=address,undefined \
	  -fno-omit-frame-pointer -Ikernel/include -Iabi \
	  tools/test_wm_tile.c -o $(BUILD)/host-tests/test_wm_tile
	$(BUILD)/host-tests/test_wm_tile

.PHONY: test-gui-undo
test-gui-undo:
	@mkdir -p $(BUILD)/host-tests
	$(CC) -std=c11 -Wall -Wextra -Werror -O2 -g -fsanitize=address,undefined \
	  -fno-omit-frame-pointer -Ilibgui \
	  libgui/undo.c tools/test_gui_undo.c -o $(BUILD)/host-tests/test_gui_undo
	$(BUILD)/host-tests/test_gui_undo

.PHONY: test-http-h2
test-http-h2:
	@mkdir -p $(BUILD)/host-tests
	$(RUSTC) --edition=2021 --crate-type=staticlib --cfg kestrel_nostd \
	  -C opt-level=s -C panic=abort -D warnings \
	  rust/kestrel_h2/src/lib.rs -o $(BUILD)/host-tests/libkestrel_h2_host.a
	$(CC) -std=c11 -Wall -Wextra -Werror -O2 -g -fsanitize=address,undefined \
	  -fno-omit-frame-pointer -DHTTP_HOST -DHTTP_HOST_H2 -Ilibweb \
	  -Irust/kestrel_h2/include tools/test_http_h2.c libweb/http.c \
	  libweb/url.c libweb/cookie.c libweb/cache.c \
	  tools/hostcompat/rust_eh_personality.c \
	  $(BUILD)/host-tests/libkestrel_h2_host.a -o $(BUILD)/host-tests/test_http_h2
	$(BUILD)/host-tests/test_http_h2

.PHONY: test-slipstream
test-slipstream:
	cargo test --manifest-path rust/kestrel_slipstream/Cargo.toml

.PHONY: test-wasm
test-wasm:
	cargo test --manifest-path rust/kestrel_wasm/Cargo.toml

.PHONY: test-h2
test-h2:
	cargo test --manifest-path rust/kestrel_h2/Cargo.toml

test-kfs-journal:
	$(PY) tools/test_kfs_journal.py

test-kfs-readdir:
	$(PY) tools/test_kfs_readdir.py --cc "$(CC)"

test-kfs-boot-recovery: all
	$(PY) tools/test_kfs_boot_recovery.py

test-kfs: test-kfs-readdir test-kfs-journal test-kfs-boot-recovery

.PHONY: test-kstring
test-kstring:
	@mkdir -p $(BUILD)/host-tests
	$(CC) -std=c11 -Wall -Wextra -Werror -O2 -g \
	  -fsanitize=address,undefined -fno-omit-frame-pointer -fno-builtin \
	  -Ilibc/include tools/test_kstring.c -o $(BUILD)/host-tests/test_kstring
	$(BUILD)/host-tests/test_kstring

.PHONY: test-libz
test-libz:
	@mkdir -p $(BUILD)/host-tests
	$(CC) -std=c11 -Wall -Wextra -Werror -O2 -g \
	  -fsanitize=address,undefined -fno-omit-frame-pointer -Ilibz \
	  tools/test_libz.c libz/inflate.c libz/adler32.c libz/crc32.c \
	  -o $(BUILD)/host-tests/test_libz
	$(BUILD)/host-tests/test_libz

.PHONY: test-kcrypto
test-kcrypto:
	@mkdir -p $(BUILD)/host-tests
	$(CC) -std=c11 -Wall -Wextra -Werror -O2 -g \
	  -fsanitize=address,undefined -fno-omit-frame-pointer -Ilibtls \
	  tools/test_kcrypto.c libtls/bignum.c libtls/ecc.c \
	  -o $(BUILD)/host-tests/test_kcrypto
	$(BUILD)/host-tests/test_kcrypto

smoke: all
	$(PY) tools/e2e.py --smoke

smoke-e1000: all
	$(PY) tools/e2e.py --smoke --nic e1000

fsck: $(BUILD)/fs.img
	$(PY) tools/kfsck.py -l $<

screenshot: all
	sh tools/screenshot.sh $(BUILD)/shots/kestrel.png 8 $(CMD)

vm-images: all
	sh tools/mkvm.sh

help:
	@echo "KestrelOS build targets:"
	@echo "  make            build build/os.img (bootable raw disk image)"
	@echo "  make run        boot it in QEMU (window + serial on stdio)"
	@echo "  make run-headless   boot it with serial only"
	@echo "  make debug      boot headless, paused with GDB stub on localhost:1234"
	@echo "  make profile    profile a guest command (PROFILE_FLAGS for options)"
	@echo "  make gdb        load kernel symbols and attach (GDB_FLAGS for batch options)"
	@echo "  make test       run the end-to-end suite in headless QEMU"
	@echo "  make test-e1000 run the end-to-end suite with the Intel NIC"
	@echo "  make test-tcp   run host TCP reassembly and RST tests with sanitizers"
	@echo "  make test-dns   run host DNS response validation tests with sanitizers"
	@echo "  make test-net   run host TCP + network checksum + DNS tests"
	@echo "  make test-random   run SHA-256 and ChaCha20 CSPRNG core vectors"
	@echo "  make test-console-scroll   run host console scroll regression tests"
	@echo "  make test-mission  run mission grant and enforcement core tests"
	@echo "  make test-slipstream  run Rust Slipstream unit tests"
	@echo "  make test-h2     run Rust HTTP/2 + HPACK unit tests"
	@echo "  make test-hangar-host  run Hangar image codec/validator host tests"
	@echo "  make test-hangar   park apps, power-cycle QEMU, resume them (E2E)"
	@echo "  make test-gui-host   run libgui raster regression tests"
	@echo "  make test-kfs-journal   run KFS crash-recovery tests"
	@echo "  make test-kfs-readdir   run KFS indexed enumeration regression and benchmark"
	@echo "  make test-kfs-boot-recovery   boot a committed journal through recovery"
	@echo "  make test-kfs   run KFS enumeration and recovery suites"
	@echo "  make smoke      boot-only quick check"
	@echo "  make smoke-e1000   boot-only check with the Intel NIC"
	@echo "  make fsck       validate + list the generated KFS image"
	@echo "  make screenshot capture the VGA console to a PNG"
	@echo "  make vm-images  convert to VirtualBox/VMware disk formats"
	@echo "  make clean      remove build/"

clean:
	rm -rf $(BUILD)

-include $(wildcard $(BUILD)/modules/*.d) \
         $(wildcard $(BUILD)/kernel/*.d) $(wildcard $(BUILD)/libc/*.d) \
         $(wildcard $(BUILD)/libgui/*.d) \
         $(foreach l,$(BROWSER_LIBS),$(wildcard $(BUILD)/$(l)/*.d)) \
         $(wildcard $(BUILD)/apps/*.d)
