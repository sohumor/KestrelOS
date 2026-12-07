#include "kernel.h"
#include "bootinfo.h"
#include "console.h"
#include "serial.h"
#include "string.h"
#include "gdt.h"
#include "interrupts.h"
#include "timer.h"
#include "keyboard.h"
#include "input.h"
#include "pmm.h"
#include "vmm.h"
#include "kheap.h"
#include "proc.h"
#include "ata.h"
#include "ahci.h"
#include "virtio_blk.h"
#include "vfs.h"
#include "net.h"
#include "uproc.h"
#include "fpu.h"
#include "rtc.h"
#include "kmon.h"
#include "fb.h"
#include "font.h"
#include "mouse.h"
#include "tcp.h"
#include "klog.h"
#include "devfs.h"
#include "wm.h"
#include "slipstream.h"
#include "initcall.h"
#include "device.h"
#include "random.h"
#include "vm.h"
#include "smp.h"
#include "flight.h"
#include "hangar.h"
#include "hda.h"
#include "testmode.h"

struct bootinfo *boot_info;

/* Start userspace. uproc_spawn only creates the task — the ELF load
 * happens on that task, so a missing or corrupt /bin/init shows up as an
 * immediate exit rather than a spawn failure. Either way we land in the
 * kernel rescue console instead of a dead machine. */
static void init_launcher(void *arg)
{
    (void)arg;
    char *argv[] = { "/bin/init", NULL };
    struct k_stat st;
    int pid;

    if (vfs_stat("/bin/init", &st) < 0 || st.is_dir) {
        kprintf("init: /bin/init is missing\n");
        kmon_run(NULL);
    }

    pid = uproc_spawn("/bin/init", argv, 1);
    if (pid < 0) {
        kprintf("init: cannot spawn /bin/init\n");
        kmon_run(NULL);
    }
    flight_record(FLIGHT_CAT_PROC, "spawn", (int16_t)pid, 0, 0, "init");

    long code = uproc_waitpid(pid);
    kprintf("init: /bin/init exited (%ld)\n", code);
    kmon_run(NULL);
}

/* Periodic kernel work that must not run in an interrupt handler:
 * TCP retransmission and the compositor's frame pass. */
static void housekeeper(void *arg)
{
    (void)arg;
    for (;;) {
        tcp_tick();
        hda_poll();
        wm_tick();
        task_sleep_ticks(1);         /* 100 Hz compositor tick */
    }
}

void kmain(uint64_t bootinfo_phys)
{
    serial_init();
    testmode_init();
    console_init();
    klog_init();
    flight_init();

    console_set_color(VGA_LIGHT_CYAN, VGA_BLACK);
    kprintf("\n  KestrelOS %s (x86-64)\n", KERNEL_VERSION);
    console_set_color(VGA_LIGHT_GREY, VGA_BLACK);
    kprintf("  from-scratch kernel booted in long mode\n\n");

    boot_info = P2V(bootinfo_phys);
    random_init(boot_info->boot_seed);
    entropy_pool_add(ENTROPY_BOOT, boot_info,
                     sizeof(*boot_info) +
                         (size_t)boot_info->e820_count *
                             sizeof(struct e820_entry),
                     0);

    uint64_t usable = 0;
    for (int i = 0; i < boot_info->e820_count; i++)
        if (boot_info->e820[i].type == E820_USABLE)
            usable += boot_info->e820[i].len;
    kprintf("mem: %lu MiB usable (%u E820 entries)\n",
            usable / (1024 * 1024), boot_info->e820_count);

    gdt_init();
    idt_init();
    pic_init();
    timer_init(TIMER_HZ);
    keyboard_init();
    serial_init_irq();
    sti();
    kprintf("irq: gdt/idt/pic up, timer %u Hz, keyboard + serial input\n",
            TIMER_HZ);

    fpu_init();
    pmm_init(boot_info);
    vmm_init();
    smp_init(boot_info);
    kheap_init();
    kprintf("mem: pmm %lu pages free, paging rebuilt, heap ready\n",
            pmm_free_pages());

    /* Needs the physical allocator (shadow buffer) and paging (the
     * aperture is outside the direct map), so it cannot run any earlier.
     * On success the console switches itself to the framebuffer. */
    fb_init(boot_info);

    proc_init();
    kprintf("proc: scheduler online\n");

    /* Buses register and enumerate here; drivers bind at INITCALL_DRIVER
     * below, once the filesystem and log are up. A driver arriving later
     * in a loadable module binds against this same device list. */
    initcall_run_level(INITCALL_EARLY);
    initcall_run_level(INITCALL_CORE);

    ata_init();
    hda_init();
    ahci_init();
    virtio_blk_init();
    swap_init();
    vfs_init();              /* reports success or failure itself */
    devfs_init();

    if (fb_present())
        mouse_init((int)fb_width(), (int)fb_height());
    else
        mouse_init(80 * FONT_W, 25 * FONT_H);

    initcall_run_level(INITCALL_DRIVER);

    net_init();
    tcp_init();
    wm_init();
    slipstream_init();
    hangar_init();
    syscall_init();
    initcall_run_level(INITCALL_LATE);
    smp_start_aps();

    char when[40];
    if (rtc_format(when, sizeof(when)) == 0)
        kprintf("rtc: %s\n", when);

    /* From here the log ring captures kernel output too. */
    klog_hook_kprintf();

    kprintf("\nKESTREL READY\n\n");
    testmode_ready();

    kthread_create(housekeeper, NULL, "housekeep");
    kthread_create(init_launcher, NULL, "launcher");

    proc_mark_current_idle();

    /* Boot task parks; all life now happens via IRQs and the scheduler. */
    for (;;) {
        __asm__ volatile("sti; hlt");
        yield();
    }
}
