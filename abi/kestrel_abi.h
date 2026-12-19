#pragma once

#ifdef __cplusplus
extern "C" {
#endif

/* KestrelOS user<->kernel ABI. Shared by the kernel and libc.
 *
 * Syscall convention: int 0x80
 *   rax = syscall number, args in rdi, rsi, rdx, r10
 *   return value in rax (negative = error, usually -1)
 */

#include <stdint.h>

#define SYS_EXIT      0   /* (code) */
#define SYS_WRITE     1   /* (fd, buf, len) -> written; fd 1/2 = console */
#define SYS_READ      2   /* (fd, buf, len) -> read; fd 0 = console, blocks */
#ifdef _WIN32
#undef SYS_OPEN           /* Windows UCRT <stdio.h> defines SYS_OPEN */
#endif
#define SYS_OPEN      3   /* (path, flags, exclude_fd if O_DISTINCT) -> fd */
#define SYS_CLOSE     4   /* (fd) */
#define SYS_SPAWN     5   /* (path, argv) -> pid */
#define SYS_WAITPID   6   /* (pid) -> exit code, blocks */
#define SYS_GETPID    7   /* () -> pid */
#define SYS_SLEEP_MS  8   /* (ms) */
#define SYS_YIELD     9   /* () */
#define SYS_READDIR   10  /* (path, index, struct k_dirent*) -> 0 / -1 end */
#define SYS_UNLINK    11  /* (path) */
#define SYS_MKDIR     12  /* (path) */
#define SYS_STAT      13  /* (path, struct k_stat*) */
#define SYS_BRK       14  /* (addr; 0=query) -> current break */
#define SYS_UPTIME_MS 15  /* () -> ms since boot */
#define SYS_MEMINFO   16  /* (u64* total_kb, u64* free_kb) */
#define SYS_PSINFO    17  /* (index, struct k_psinfo*) -> 0 / -1 end */
#define SYS_DNS       18  /* (name, u32* ip_be) */
#define SYS_PING      19  /* (ip_be, timeout_ms) -> rtt ms / -1 */
#define SYS_UDP_SEND  20  /* (ip_be, dport<<16|sport, buf, len) */
#define SYS_UDP_RECV  21  /* (port, buf, maxlen, timeout_ms) -> len / -1 */
#define SYS_NETINFO   22  /* (struct k_netinfo*) -> 0 / -1 if no nic */
#define SYS_SEEK      23  /* (fd, off, whence 0|1|2) -> new pos */
#define SYS_READ_NB   24  /* (fd, buf, len) -> read, 0 if none ready */
#define SYS_RTC       25  /* (struct k_rtc*) -> 0/-1 */
#define SYS_POWER     26  /* (0 = reboot, 1 = halt) */
#define SYS_SPAWN_IO  27  /* (path, argv, struct k_spawn_io*) -> pid */

/* --- descriptors and processes --- */
#define SYS_PIPE      28  /* (int fd[2]) -> 0/-1; fd[0] read, fd[1] write */
#define SYS_DUP2      29  /* (oldfd, newfd) -> newfd/-1 */
#define SYS_KILL      30  /* (pid, sig) -> 0/-1; sig 0 probes permission */
#define SYS_WAITANY   31  /* (int *pid_out) -> exit code, blocks */
#define SYS_EXEC      32  /* (path, argv) -> does not return on success */

/* --- users and permissions --- */
#define SYS_GETUID    33  /* () -> uid */
#define SYS_GETGID    34  /* () -> gid */
#define SYS_SETUID    35  /* (uid) -> 0/-1; root only */
#define SYS_CHMOD     36  /* (path, mode) -> 0/-1 */
#define SYS_CHOWN     37  /* (path, uid, gid) -> 0/-1 */

/* --- time and logging --- */
#define SYS_TIME      38  /* () -> seconds since the Unix epoch */
#define SYS_LOG       39  /* (level, msg) -> 0; writes the kernel log ring */
#define SYS_LOGREAD   40  /* (index, struct k_logent*) -> 0/-1 at end */

/* --- graphics, input, windows --- */
#define SYS_FBINFO    41  /* (struct k_fbinfo*) -> 0/-1 */
#define SYS_MOUSE     42  /* (struct k_mouse*) -> 0/-1 */
#define SYS_WIN_CREATE  43 /* (struct k_wincreate*, struct k_wininfo*) -> 0/-1 */
#define SYS_WIN_DESTROY 44 /* (wid) -> 0/-1 */
#define SYS_WIN_FLUSH   45 /* (wid) -> 0/-1; publish the window's pixels */
#define SYS_WIN_EVENT   46 /* (wid, struct k_event*, timeout_ms) -> 1/0/-1 */
#define SYS_WIN_MOVE    47 /* (wid, x, y) -> 0/-1 */

/* --- TCP --- */
#define SYS_TCP_CONNECT 48 /* (ip_be, port, timeout_ms) -> handle/-1 */
#define SYS_TCP_SEND    49 /* (handle, buf, len) -> sent/-1 */
#define SYS_TCP_RECV    50 /* (handle, buf, max, timeout_ms) -> n, 0 = closed, -1 = error, -2 = timeout */
#define SYS_TCP_CLOSE   51 /* (handle) -> 0/-1 */
#define SYS_SYNC        52 /* () -> flush filesystem caches */

/* --- loadable kernel modules --- */
#define SYS_INSMOD      53 /* (path) -> 0/-1; root only */
#define SYS_RMMOD       54 /* (name) -> 0/-1; root only */
#define SYS_MODLIST     55 /* (index, struct k_modinfo*) -> 0 / -1 at end */

/* --- mounts, block devices, device tree --- */
#define SYS_MOUNT       56 /* (path, fstype, devname) -> 0/-1; root only */
#define SYS_UMOUNT      57 /* (path) -> 0/-1; root only */
#define SYS_BLKLIST     58 /* (index, struct k_blkinfo*) -> 0 / -1 at end */
#define SYS_DEVLIST     59 /* (index, struct k_devinfo*) -> 0 / -1 at end */
#define SYS_MOUNTLIST   60 /* (index, struct k_mountinfo*) -> 0 / -1 at end */
#define SYS_GETRANDOM   61 /* (buf, len, flags) -> bytes/-1 */
#define SYS_SWAPINFO    62 /* (u64* total_kb, u64* used_kb) -> 0/-1 */
#define SYS_SIGACTION   63 /* (sig, act, oldact) -> 0/-1 */
#define SYS_SIGPROCMASK 64 /* (how, set, oldset) -> 0/-1 */
#define SYS_SIGRETURN   65 /* internal signal restorer; no ordinary return */
#define SYS_CPUINFO     66 /* (struct k_cpuinfo*) -> 0/-1 */
#define SYS_WIN_LIST    67 /* (index, struct k_winsummary*) -> 0/-1 */
#define SYS_WIN_CTL     68 /* (wid, K_WIN_CTL_*) -> 0/-1 */

/* --- KestrelOS capability, pulse, parcel & desktop extensions -------- */
#define SYS_SPAWN_CAPS  69 /* (path, argv, struct k_spawn_caps*) -> pid/-1 */
#define SYS_SANDBOX     70 /* (drop_caps, unveil_prefix_or_NULL) -> 0/-1 */
#define SYS_RENAME      71 /* (oldpath, newpath) -> 0/-1 */
#define SYS_PULSE_POLL  72 /* (u64 *seq_inout, topic_mask, struct k_pulse* + pack) -> n/-1 */
#define SYS_PARCEL_PUT  73 /* (meta_packed_or_info, data, len) -> id/-1 */
#define SYS_PARCEL_GET  74 /* (slot_or_id, struct k_parcel_info*, buf, bufsz) -> bytes/-1 */
#define SYS_PARCEL_LIST 75 /* (index, struct k_parcel_info*) -> 0/-1 */
#define SYS_WM_THEME    76 /* (const struct k_wm_theme*) -> 0/-1 */
#define SYS_WIN_RESIZE  77 /* (wid, new_w, new_h) -> 0/-1 */
/* 78..82 stay reserved for IPv6 (see docs/ABI.md); Hangar takes 83. */
#define SYS_HANGAR      83 /* (op, a, b, c): park/resume, see K_HANGAR_* */
#define SYS_SLIP_OPEN   84 /* (const struct k_slip_open*) -> handle (>0) / -1 */
#define SYS_SLIP_SEND   85 /* (handle, const struct k_slip_send*) -> msg_id / -1 err / -2 full */
#define SYS_SLIP_RECV   86 /* (handle, const struct k_slip_recv*, struct k_slip_msg*) -> bytes / -2 timeout / -1 */
#define SYS_SLIP_CLOSE  87 /* (handle) -> 0/-1 */
#define SYS_SLIP_LIST   88 /* (index, struct k_slip_port_info*) -> 0/-1 end */
#define SYS_WM_CONFIG   89 /* (K_WM_CFG_*, struct k_wm_config/k_wm_bind_table*) -> 0/-1 */
#define SYS_MISSION_SPAWN 90 /* (path, argv, const struct k_mission_grant*, u32 *id_or_NULL) -> pid/-1 */
#define SYS_MISSION_CTL   91 /* (id, op, arg) -> 0/-1 */
#define SYS_MISSION_INFO  92 /* (index, struct k_mission_info*) -> 0/-1 */

/* --- IPv6: addresses are 16 network-order bytes passed by pointer --- */
#define SYS_NETINFO6     78 /* (struct k_netinfo6*) -> 0 / -1 if no nic */
#define SYS_DNS6         79 /* (name, u8 ip6[16]) -> 0/-1 (AAAA or literal) */
#define SYS_PING6        80 /* (const u8 ip6[16], timeout_ms) -> rtt ms / -1 */
#define SYS_TCP_CONNECT6 81 /* (const u8 ip6[16], port, timeout_ms) -> handle/-1 */
#define SYS_UDP_SEND6    82 /* (const u8 ip6[16], dport<<16|sport, buf, len) */

/* SYS_GETRANDOM flags. Both devices use the same ChaCha20 CSPRNG after its
 * initial seed threshold; GRND_RANDOM requests the blocking random policy. */
#define GRND_NONBLOCK 0x01
#define GRND_RANDOM   0x02

/* Signals. Masks use bit (signal_number - 1). Kestrel supports the
 * traditional 1..31 range; pending signals coalesce. */
#define K_NSIG   32
#define SIGHUP    1
#define SIGINT    2
#define SIGQUIT   3
#define SIGILL    4
#define SIGTRAP   5
#define SIGABRT   6
#define SIGBUS    7
#define SIGFPE    8
#define SIGKILL   9
#define SIGUSR1  10
#define SIGSEGV  11
#define SIGUSR2  12
#define SIGPIPE  13
#define SIGALRM  14
#define SIGTERM  15
#define SIGCHLD  17
#define SIGCONT  18
#define SIGSTOP  19
#define SIGTSTP  20
#define SIGTTIN  21
#define SIGTTOU  22
#define SIGURG   23
#define SIGXCPU  24
#define SIGXFSZ  25
#define SIGVTALRM 26
#define SIGPROF  27
#define SIGWINCH 28
#define SIGIO    29
#define SIGSYS   31

#define SIG_DFL 0ULL
#define SIG_IGN 1ULL

#define SIG_BLOCK   0
#define SIG_UNBLOCK 1
#define SIG_SETMASK 2

#define SA_NODEFER   0x01ULL
#define SA_RESETHAND 0x02ULL
#define SA_RESTART   0x04ULL /* accepted; blocking calls are not restarted yet */

struct k_sigaction {
    uint64_t handler;
    uint64_t mask;
    uint64_t flags;
    uint64_t restorer;
};

/* open() flags */
#define O_RDONLY 0x000
#define O_WRONLY 0x001
#define O_RDWR   0x002
#define O_CREAT  0x040
#define O_TRUNC  0x200
#define O_APPEND 0x400
#define O_DISTINCT 0x800 /* reject the file already open at exclude_fd */

#define K_OPEN_SAME_FILE (-2)

/* task states reported by SYS_PSINFO */
#define K_STATE_RUNNABLE 0
#define K_STATE_RUNNING  1
#define K_STATE_SLEEPING 2
#define K_STATE_ZOMBIE   3
#define K_STATE_STOPPED  4

/* File mode bits (permission bits only; there is no setuid bit). */
#define K_IRUSR 0400
#define K_IWUSR 0200
#define K_IXUSR 0100
#define K_IRGRP 0040
#define K_IWGRP 0020
#define K_IXGRP 0010
#define K_IROTH 0004
#define K_IWOTH 0002
#define K_IXOTH 0001

struct k_stat {
    uint32_t size;
    uint32_t is_dir;
    uint32_t mode;         /* permission bits, e.g. 0755 */
    uint32_t uid;
    uint32_t gid;
    uint32_t mtime;        /* seconds since the Unix epoch, 0 if unknown */
};

struct k_dirent {
    char name[60];
    uint32_t size;
    uint32_t is_dir;
    uint32_t mode;
    uint32_t uid;
    uint32_t gid;
    uint32_t mtime;
};

struct k_psinfo {
    int32_t pid;
    char name[32];
    int32_t state;
    uint32_t uid;
    int32_t ppid;
};

struct k_cpuinfo {
    uint32_t online;
    uint32_t discovered;
    uint32_t current_cpu;
    uint32_t apic_id;
};

/* SYS_SPAWN_IO: where the child's stdin (fd 0) and stdout (fd 1) go.
 * An empty path leaves that fd on the console; fd 2 always stays on the
 * console. Each path must be NUL-terminated within its field. */
struct k_spawn_io {
    char in_path[128];    /* "" = inherit console */
    char out_path[128];   /* "" = inherit console */
    uint32_t out_append;  /* 0 = truncate, 1 = append */
    uint32_t _pad;
};

/* SYS_POWER actions */
#define K_POWER_REBOOT 0
#define K_POWER_HALT   1

/* Wall-clock time from the CMOS RTC. wday is 0 = Sunday .. 6 = Saturday,
 * computed from the date rather than read from the chip. */
struct k_rtc {
    uint16_t year;
    uint8_t mon, day, hour, min, sec, wday, pad;
};

struct k_netinfo {
    uint32_t ip;      /* all addresses big-endian (network order) */
    uint32_t netmask;
    uint32_t gateway;
    uint32_t dns;
    uint8_t mac[6];
    uint8_t up;       /* 1 if the NIC was found and initialized */
    uint8_t _pad;
};

#define K_NET6_LINKLOCAL 0x01 /* link_local is configured */
#define K_NET6_GLOBAL    0x02 /* global was formed by SLAAC */
#define K_NET6_ROUTER    0x04 /* router is a usable default route */
#define K_NET6_DNS       0x08 /* dns came from an RA RDNSS option */

struct k_netinfo6 {
    uint8_t link_local[16];
    uint8_t global[16];
    uint8_t router[16];
    uint8_t dns[16];
    uint8_t prefix_len;   /* on-link prefix length of global */
    uint8_t flags;        /* K_NET6_* */
    uint8_t _pad[6];
};

/* Special key codes delivered through SYS_READ on fd 0 (values >= 0x80).
 * Regular keys arrive as ASCII (ctrl-X as 1..26, ESC as 27). */
#define KEY_UP     0x80
#define KEY_DOWN   0x81
#define KEY_LEFT   0x82
#define KEY_RIGHT  0x83
#define KEY_HOME   0x84
#define KEY_END    0x85
#define KEY_PGUP   0x86
#define KEY_PGDN   0x87
#define KEY_DELETE 0x88
/* Window-manager action events. Applications ordinarily never see the first
 * two: the compositor consumes them. Desktop-routed actions arrive as KEV_KEY
 * events on the desktop window. */
#define KEY_WM_NEXT  0x89  /* Alt-Tab */
#define KEY_WM_CLOSE 0x8A  /* Alt-F4 */
#define KEY_LAUNCHER 0x8B  /* Super key; routed to the desktop shell */
#define KEY_WM_WS1   0x8C  /* Alt-1 */
#define KEY_WM_WS2   0x8D  /* Alt-2 */
#define KEY_WM_WS3   0x8E  /* Alt-3 */
#define KEY_WM_WS4   0x8F  /* Alt-4 */
#define KEY_WM_FORMATION 0x91 /* Alt-F */
#define KEY_WM_TERM       0x92  /* Alt-Enter */
#define KEY_WM_FOCUS_PREV 0x93  /* Alt-K */
#define KEY_WM_FOCUS_NEXT 0x94  /* Alt-J */
#define KEY_WM_MASTER_DEC 0x95  /* Alt-H */
#define KEY_WM_MASTER_INC 0x96  /* Alt-L */
#define KEY_WM_SWAP       0x97  /* Alt-Shift-Enter/K */
#define KEY_WM_FLOAT      0x98  /* Alt-V */
#define KEY_WM_FULLSCREEN 0x99  /* Alt-M */
#define KEY_WM_RELOAD     0x9A  /* Alt-Shift-R */
#define KEY_WM_MOVE_WS1   0x9B  /* Alt-Shift-1 */
#define KEY_WM_MOVE_WS2   0x9C  /* Alt-Shift-2 */
#define KEY_WM_MOVE_WS3   0x9D  /* Alt-Shift-3 */
#define KEY_WM_MOVE_WS4   0x9E  /* Alt-Shift-4 */
#define KEY_MISSION  0x90  /* Ctrl-M */
/* Routed to the desktop for a user exec binding; the event's x field is the
 * kernel binding-table index so the command string never enters the kernel. */
#define KEY_WM_EXEC  0x9F

/* --- kernel log ---------------------------------------------------- */

#define K_LOG_DEBUG 0
#define K_LOG_INFO  1
#define K_LOG_WARN  2
#define K_LOG_ERR   3

struct k_logent {
    uint32_t seq;          /* monotonically increasing */
    uint32_t time;         /* Unix seconds */
    uint32_t level;
    uint32_t pid;
    char tag[16];
    char msg[112];
};

/* --- modules, block devices, mounts, devices ------------------------ */

/* module state reported by SYS_MODLIST */
#define K_MOD_LOADING   0
#define K_MOD_LIVE      1
#define K_MOD_UNLOADING 2

struct k_modinfo {
    char name[32];
    char desc[64];
    uint32_t size;         /* bytes of module memory in use */
    uint32_t refs;
    uint32_t state;        /* K_MOD_* */
};

struct k_blkinfo {
    char name[16];
    uint32_t block_size;
    uint64_t blocks;
};

struct k_mountinfo {
    char path[64];
    char fstype[16];
    char device[16];
    uint64_t blocks;       /* 0 when the filesystem cannot report it */
    uint64_t free_blocks;
    uint32_t block_size;
    uint32_t _pad;
};

struct k_devinfo {
    char bus[16];
    char name[24];
    char driver[24];       /* "" when nothing is bound */
    uint32_t bound;        /* 1 if a driver claimed it */
    uint32_t vendor;       /* PCI vendor id, 0 on other buses */
    uint32_t device;       /* PCI device id, 0 on other buses */
    uint32_t class_id;     /* PCI class << 8 | subclass, else 0 */
};

/* --- framebuffer, mouse, windows ------------------------------------ */

struct k_fbinfo {
    uint32_t width;
    uint32_t height;
    uint32_t pitch;        /* bytes per scanline of the real device */
    uint32_t bpp;
    uint32_t present;      /* 0 = text mode only, no graphics */
    uint32_t _pad;
};

#define K_MOUSE_LEFT   1
#define K_MOUSE_RIGHT  2
#define K_MOUSE_MIDDLE 4

struct k_mouse {
    int32_t x, y;
    uint32_t buttons;      /* bitmask of K_MOUSE_* */
    uint32_t present;
};

/* Window creation. Pixels are 32-bit 0x00RRGGBB, row-major, `width` per
 * row (no padding). The kernel maps the buffer into the caller and keeps
 * it until SYS_WIN_DESTROY or process exit. */
#define K_WIN_NODECOR 1    /* no title bar or border (desktop, panels) */
#define K_WIN_OVERLAY 4    /* above normal windows; never takes keyboard focus */
#define K_WIN_DESKTOP 2    /* full-screen background layer, never focused */

struct k_wincreate {
    int32_t x, y;
    uint32_t width, height;
    uint32_t flags;
    char title[64];
};

struct k_wininfo {
    uint32_t wid;
    uint32_t width, height;   /* client area actually granted */
    uint64_t buffer;          /* user virtual address of the pixel buffer */
};

/* Desktop-shell view of one ordinary application window. The compositor
 * exposes these records only to a process that owns a K_WIN_DESKTOP window,
 * and only for windows belonging to the same uid. */
#define K_WIN_STATE_FOCUSED         0x01U
#define K_WIN_STATE_MINIMIZED       0x02U
#define K_WIN_STATE_PINNED          0x04U
#define K_WIN_STATE_MAXIMIZED       0x08U
#define K_WIN_STATE_FLOATING        0x10U
#define K_WIN_STATE_SCRATCHPAD      0x20U  /* in the scratchpad, hidden or shown */
#define K_WIN_STATE_SCRATCHPAD_SHOWN 0x40U /* currently shown from the scratchpad */
#define K_WIN_STATE_WS_SHIFT        8
#define K_WIN_STATE_WS_MASK         0x03U
#define K_WIN_STATE_ACTIVE_WS_SHIFT 10
#define K_WIN_STATE_FORM_SHIFT 12
#define K_WIN_STATE_FORM_MASK  0x07U

struct k_winsummary {
    uint32_t wid;
    int32_t pid;
    int32_t x, y;
    uint32_t width, height;
    uint32_t flags;
    uint32_t state;
    char title[64];
};

/* Spatial directions shared by K_WIN_CTL_FOCUS_SPATIAL/MOVE_SPATIAL and the
 * K_WM_BIND_ACT_FOCUS_DIR/MOVE_DIR binding arguments. */
#define K_WIN_DIR_LEFT   0U
#define K_WIN_DIR_RIGHT  1U
#define K_WIN_DIR_UP     2U
#define K_WIN_DIR_DOWN   3U

#define K_WIN_CTL_FOCUS      0
#define K_WIN_CTL_MINIMIZE   1
#define K_WIN_CTL_RESTORE    2
#define K_WIN_CTL_CLOSE      3
#define K_WIN_CTL_MAXIMIZE   4
#define K_WIN_CTL_SWITCH_WS  5  /* wid = target workspace 0..3, or one of the
                                 * K_WIN_WS_* sentinels below */
#define K_WIN_WS_BACK  0xFFFFFFF0U  /* previous workspace */
#define K_WIN_WS_NEXT  0xFFFFFFF1U  /* next workspace, wrapping */
#define K_WIN_WS_PREV  0xFFFFFFF2U  /* previous workspace, wrapping */
#define K_WIN_CTL_MOVE_WS    6  /* action = K_WIN_CTL_MOVE_WS | (ws << 8) */
#define K_WIN_CTL_TOGGLE_PIN 7
#define K_WIN_CTL_SET_FORMATION   8
#define K_WIN_CTL_CYCLE_FORMATION 9
#define K_WIN_CTL_FOCUS_DIR         10  /* wid = 0 previous, 1 next */
#define K_WIN_CTL_SWAP_MASTER       11  /* wid target or 0xFFFFFFFF focused */
#define K_WIN_CTL_MASTER_DELTA      12  /* wid = (uint32_t)(int32_t)delta */
#define K_WIN_CTL_TOGGLE_FLOAT      13  /* wid target or 0xFFFFFFFF focused */
#define K_WIN_CTL_TOGGLE_FULLSCREEN 14  /* wid target or 0xFFFFFFFF focused */
#define K_WIN_CTL_CENTER            15  /* center the target frame on the work area */
#define K_WIN_CTL_SET_SIZE          16  /* width in bits 8..19, height in 20..31 */
#define K_WIN_CTL_SIZE_ACTION(w, h) \
    ((uint32_t)K_WIN_CTL_SET_SIZE | (((uint32_t)(w) & 0xFFFU) << 8) | \
     (((uint32_t)(h) & 0xFFFU) << 20))
#define K_WIN_CTL_FOCUS_SPATIAL     17  /* wid = K_WIN_DIR_* */
#define K_WIN_CTL_MOVE_SPATIAL      18  /* wid = K_WIN_DIR_*; acts on the
                                        * focused window */

#define K_WM_FORM_FREE    0U
#define K_WM_FORM_WINGMAN 1U
#define K_WM_FORM_GRID    2U
#define K_WM_FORM_DECK    3U
#define K_WM_FORM_BSP     4U
#define K_WM_FORM_MONOCLE 5U
#define K_WM_FORM_COUNT   6U

#define K_WM_TITLE_FULL    0U
#define K_WM_TITLE_COMPACT 1U
#define K_WM_TITLE_NONE    2U

/* Kernel compositor caption/titlebar scale, in percent of the normal
 * 8x16 face. These deliberately mirror libgui's discrete UI tiers; zero
 * in k_wm_config is treated as normal for compatibility with zeroed
 * configuration structs. */
#define K_WM_FONT_SCALE_SMALL   75U
#define K_WM_FONT_SCALE_NORMAL  100U
#define K_WM_FONT_SCALE_LARGE   150U
#define K_WM_FONT_SCALE_HUGE    200U

#define K_WM_CFG_GET       0U
#define K_WM_CFG_SET       1U
#define K_WM_CFG_BIND_GET  2U
#define K_WM_CFG_BIND_SET  3U
#define K_WM_CFG_WS_GET    4U  /* struct k_wm_ws_info* -> 0/-1 */

/* Configurable WM key bindings. `key` is a PC scancode-set-1 make code in
 * bits 0..7, with K_WM_BIND_KEY_EXTENDED set for E0-prefixed keys. Both
 * super keys are normalized to K_WM_BIND_KEY_SUPER. Modifier matching is
 * exact: extra modifiers do not activate a chord. */
#define K_WM_BIND_MOD_SHIFT 0x01U
#define K_WM_BIND_MOD_CTRL  0x02U
#define K_WM_BIND_MOD_ALT   0x04U
#define K_WM_BIND_MOD_SUPER 0x08U
#define K_WM_BIND_MOD_MASK  0x0FU

#define K_WM_BIND_KEY_EXTENDED 0x0100U
#define K_WM_BIND_KEY_SUPER    (K_WM_BIND_KEY_EXTENDED | 0x5BU)

#define K_WM_BIND_ACT_NONE             0U
#define K_WM_BIND_ACT_FOCUS_CYCLE      1U  /* Alt-Tab style stack cycling */
#define K_WM_BIND_ACT_FOCUS_PREV       2U
#define K_WM_BIND_ACT_FOCUS_NEXT       3U
#define K_WM_BIND_ACT_CLOSE            4U
#define K_WM_BIND_ACT_FORMATION_CYCLE  5U
#define K_WM_BIND_ACT_FORMATION_SET    6U  /* arg = K_WM_FORM_* */
#define K_WM_BIND_ACT_WORKSPACE_SWITCH 7U  /* arg = workspace 0..3 */
#define K_WM_BIND_ACT_WORKSPACE_MOVE   8U  /* arg = workspace 0..3 */
#define K_WM_BIND_ACT_MASTER_INC       9U
#define K_WM_BIND_ACT_MASTER_DEC       10U
#define K_WM_BIND_ACT_SWAP_MASTER      11U
#define K_WM_BIND_ACT_TOGGLE_FLOAT     12U
#define K_WM_BIND_ACT_TOGGLE_FULLSCREEN 13U
#define K_WM_BIND_ACT_LAUNCHER         14U
#define K_WM_BIND_ACT_MISSION_CONTROL  15U
#define K_WM_BIND_ACT_RELOAD_CONFIG    16U
#define K_WM_BIND_ACT_EXEC_TERMINAL    17U
#define K_WM_BIND_ACT_EXEC             18U  /* desktop owns the command string */
#define K_WM_BIND_ACT_SCRATCHPAD_MOVE  19U
#define K_WM_BIND_ACT_SCRATCHPAD_SHOW  20U
#define K_WM_BIND_ACT_WORKSPACE_BACK   21U  /* jump to the previous workspace */
#define K_WM_BIND_ACT_WORKSPACE_NEXT   22U  /* next workspace, wrapping */
#define K_WM_BIND_ACT_WORKSPACE_PREV   23U  /* previous workspace, wrapping */
#define K_WM_BIND_ACT_FOCUS_DIR        24U  /* arg = K_WIN_DIR_* */
#define K_WM_BIND_ACT_MOVE_DIR         25U  /* arg = K_WIN_DIR_* */
#define K_WM_BIND_ACT_COUNT            26U

#define K_WM_BIND_MAX 48U

struct k_wm_bind {
    uint16_t key;
    uint8_t mods;
    uint8_t action;
    uint32_t arg;
};

struct k_wm_bind_table {
    uint32_t count;
    uint32_t reserved;
    struct k_wm_bind entries[K_WM_BIND_MAX];
};

struct k_wm_config {
    uint32_t default_formation;
    uint32_t gaps_inner;
    uint32_t gaps_outer;
    uint32_t border_width;
    uint32_t corner_radius;
    uint32_t titlebar_mode;
    uint32_t master_ratio_pct;
    uint32_t focus_follows_mouse;
    uint32_t hide_dock;
    uint32_t top_inset;
    uint32_t bottom_inset;
    uint32_t anim_ms;
    uint32_t border_active_rgb;
    uint32_t border_inactive_rgb;
    uint32_t font_scale;       /* K_WM_FONT_SCALE_* percent; 0 = normal */
    uint32_t ws_auto_back_and_forth; /* nonzero: switching to the active
                                      * workspace jumps to the previous one */
    uint32_t new_window_stack;  /* 0: a new tiled window becomes master;
                                 * 1: it is appended to the end of the stack */
};

/* Window event types */
#define KEV_NONE        0
#define KEV_KEY         1  /* key in .key (ASCII or KEY_* code) */
#define KEV_MOUSE_MOVE  2
#define KEV_MOUSE_DOWN  3
#define KEV_MOUSE_UP    4
#define KEV_CLOSE       5  /* the user clicked the close box */
#define KEV_FOCUS       6  /* .key 1 = gained focus, 0 = lost */
#define KEV_RESIZE      7  /* .x = new_w, .y = new_h */
#define KEV_MOUSE_WHEEL 8  /* .x/.y client coords, (int32_t).key = delta (+ up) */
#define KEV_THEME       9  /* compositor/system theme updated */
#define KEV_HANGAR      10 /* desktop only: park requested for window .key */

struct k_event {
    uint32_t type;
    int32_t  x, y;         /* client-relative for mouse events */
    uint32_t key;
    uint32_t buttons;
};

/* --- Hangar: park a running app to disk, resume it later ------------
 * SYS_HANGAR(op, a, b, c). A parked app keeps its memory, registers, FPU
 * state, open files, signal state and windows; it survives reboots.
 * Ops that can fail for a reason the user should see fill `reason`
 * (K_HANGAR_REASON_MAX bytes, NUL-terminated) and return -1. */
#define K_HANGAR_PARK    0  /* (pid, reason) -> bay / -1              */
#define K_HANGAR_LIST    1  /* (index, struct k_hangar_info *) -> 0/-1 */
#define K_HANGAR_THUMB   2  /* (bay, uint32_t[W*H]) -> 0/-1            */
#define K_HANGAR_RESUME  3  /* (bay, reason) -> pid / -1               */
#define K_HANGAR_DISCARD 4  /* (bay) -> 0/-1                           */

#define K_HANGAR_BAYS       12
#define K_HANGAR_THUMB_W    160
#define K_HANGAR_THUMB_H    100
#define K_HANGAR_REASON_MAX 128

struct k_hangar_info {
    uint32_t bay;
    uint32_t uid;
    uint32_t parked_at;     /* Unix seconds */
    uint32_t pages;         /* resident pages stored */
    uint64_t bytes;         /* image size on disk */
    int32_t  orig_pid;
    uint32_t nwins;
    uint32_t nfiles;
    int32_t  x, y;          /* first window's client origin */
    uint32_t width, height;
    char     name[32];      /* process name */
    char     title[64];     /* first window's title */
};

/* --- capabilities & capability spawn -------------------------------- */

#define KCAP_FS_READ   (1ULL << 0)
#define KCAP_FS_WRITE  (1ULL << 1)
#define KCAP_NET       (1ULL << 2)
#define KCAP_WM        (1ULL << 3)
#define KCAP_SPAWN     (1ULL << 4)
#define KCAP_IPC       (1ULL << 5)
#define KCAP_ADMIN     (1ULL << 6)
#define KCAP_ALL       0x7FULL
#define KCAP_USER_DEF  (KCAP_ALL & ~KCAP_ADMIN)

#define K_SPAWN_CAPS_MAX_FDS 8
#define K_SPAWN_CLOSE_OTHER  0x01U

struct k_spawn_fd {
    int32_t child_fd;
    int32_t parent_fd;
};

struct k_spawn_caps {
    struct k_spawn_fd fds[K_SPAWN_CAPS_MAX_FDS];
    uint32_t n_fds;
    uint32_t flags;
    uint64_t cap_mask;     /* 0 = inherit caller caps unchanged */
    char cwd[128];         /* "" = do not append --cwd= */
};

/* --- Kernel Pulses (monotonic event stream) ------------------------- */

#define K_TOPIC_PROC   0x01U
#define K_TOPIC_WIN    0x02U
#define K_TOPIC_THEME  0x04U
#define K_TOPIC_FS     0x08U
#define K_TOPIC_NET    0x10U
#define K_TOPIC_PARCEL 0x20U
#define K_TOPIC_MISSION 0x40U
#define K_TOPIC_SLIP   0x80U
#define K_TOPIC_ALL    0xFFU

#define K_PULSE_PROC_SPAWN  1
#define K_PULSE_PROC_EXIT   2
#define K_PULSE_WIN_OPEN    3
#define K_PULSE_WIN_CLOSE   4
#define K_PULSE_WIN_FOCUS   5
#define K_PULSE_WIN_WS      6
#define K_PULSE_WIN_FORM    19
#define K_PULSE_THEME_SET   7
#define K_PULSE_FS_CHANGE   8
#define K_PULSE_NET_CHANGE  9
#define K_PULSE_PARCEL_NEW  10
#define K_PULSE_MISSION_START  11
#define K_PULSE_MISSION_USE    12
#define K_PULSE_MISSION_DENY   13
#define K_PULSE_MISSION_REVOKE 14
#define K_PULSE_MISSION_END    15
#define K_PULSE_SLIP_BIND      16
#define K_PULSE_SLIP_MSG       17
#define K_PULSE_SLIP_CLOSE     18
#define K_PULSE_WM_CONFIG      20

#define K_MISSION_MAX 16
#define K_MISSION_PATHS 8
#define K_MISSION_HOSTS 4
#define K_MISSION_PIDS 32
#define K_MISSION_READ 1U
#define K_MISSION_WRITE 2U
#define K_MISSION_NET_NONE 0U
#define K_MISSION_NET_ANY 1U
#define K_MISSION_NET_HOSTS 2U
#define K_MISSION_IPC_TALON  1U
#define K_MISSION_IPC_PULSE  2U
#define K_MISSION_IPC_SIGNAL 4U
#define K_MISSION_IPC_PIPE   8U
#define K_MISSION_IPC_SLIP   16U
#define K_MISSION_IPC_ALL    31U
enum k_mission_channel {
    K_MISSION_FS_READ, K_MISSION_FS_WRITE, K_MISSION_NET,
    K_MISSION_DISPLAY, K_MISSION_SPAWN, K_MISSION_IPC,
    K_MISSION_AUDIO, K_MISSION_CAMERA, K_MISSION_INPUT, K_MISSION_RANDOM,
    K_MISSION_CHANNELS
};
#define K_MISSION_DEVICE_AUDIO  1U
#define K_MISSION_DEVICE_CAMERA 2U
#define K_MISSION_DEVICE_INPUT  4U
#define K_MISSION_DEVICE_RANDOM 8U
#define K_MISSION_REVOKE_CAP  1
#define K_MISSION_REVOKE_PATH 2
#define K_MISSION_REVOKE_HOST 3
#define K_MISSION_END         4

struct k_mission_path {
    char prefix[64];
    uint32_t mode;
    uint32_t revoked;
};
struct k_mission_host {
    uint32_t ip_be;
    uint32_t revoked;
};
struct k_mission_grant {
    char app[24];
    char title[48];
    uint64_t cap_mask;
    uint32_t path_count;
    uint32_t net_mode;
    uint32_t host_count;
    uint32_t device_bits;
    uint32_t ipc_bits;
    uint32_t reserved;
    struct k_mission_path paths[K_MISSION_PATHS];
    struct k_mission_host hosts[K_MISSION_HOSTS];
};
struct k_mission_counter {
    uint64_t uses, denies, last_use_tick, last_deny_tick;
};
struct k_mission_info {
    uint32_t id, owner_uid;
    struct k_mission_grant grant;
    uint64_t revoked; /* channel bitmap */
    struct k_mission_counter counters[K_MISSION_CHANNELS];
    char last_deny[40];
    uint32_t task_count, pid_count;
    int32_t pids[K_MISSION_PIDS]; /* truncated at K_MISSION_PIDS */
};

struct k_pulse {
    uint64_t seq;
    uint32_t topic;
    uint32_t kind;
    uint32_t arg0;
    uint32_t arg1;
    char tag[24];
};

struct k_pulse_query {
    uint64_t seq;          /* in: last seen seq; out: latest seq */
    uint32_t topic_mask;
    uint32_t max_out;
    uint32_t timeout_ms;   /* 0 = non-blocking poll */
    uint32_t _pad;
};

/* --- Talon typed clipboard parcels ---------------------------------- */

#define K_PARCEL_NONE      0
#define K_PARCEL_TEXT      1
#define K_PARCEL_PATH      2
#define K_PARCEL_URL       3
#define K_PARCEL_COLOR     4
#define K_PARCEL_NUMBER    5
#define K_PARCEL_KREC      6
#define K_PARCEL_IMAGE     7
#define K_PARCEL_MAX_SLOTS 8
#define K_PARCEL_MAX_BYTES 65536

struct k_parcel_info {
    uint32_t id;
    uint32_t type;
    uint32_t size;
    uint32_t time;
    int32_t src_pid;
    char mime[24];
    char label[48];
};

struct k_parcel_put {
    uint32_t type;
    uint32_t size;
    uint64_t data;         /* user pointer to payload bytes */
    char mime[24];
    char label[48];
};

/* --- Slipstream typed capability message bus ------------------------- */

#define K_SLIP_MAX_PORTS    24
#define K_SLIP_QUEUE_DEPTH  16
#define K_SLIP_MAX_PAYLOAD  2048
#define K_SLIP_NAME_MAX     48
#define K_SLIP_SCHEMA_MAX   48
#define K_SLIP_VERB_MAX     24

#define K_SLIP_OP_BIND      1U
#define K_SLIP_OP_CONNECT   2U
#define K_SLIP_FLAG_SAME_UID 0U
#define K_SLIP_FLAG_PUBLIC   1U

#define K_SLIP_TEXT   1U
#define K_SLIP_KREC   2U
#define K_SLIP_JSON   3U
#define K_SLIP_BIN    4U
#define K_SLIP_CMD    5U
#define K_SLIP_REPLY  6U

#define K_SLIP_E_FULL    (-2)
#define K_SLIP_E_TIMEOUT (-2)

struct k_slip_open {
    uint32_t op;
    uint32_t flags;
    char name[K_SLIP_NAME_MAX];
    char schema[K_SLIP_SCHEMA_MAX];
};

struct k_slip_send {
    uint32_t kind;
    uint32_t reply_handle;
    uint32_t size;
    uint32_t _pad;
    uint64_t data;         /* user pointer to payload bytes */
    char verb[K_SLIP_VERB_MAX];
};

struct k_slip_recv {
    uint64_t buf;          /* user payload destination */
    uint32_t bufsz;
    uint32_t timeout_ms;
};

struct k_slip_msg {
    uint64_t seq;
    uint32_t msg_id;
    uint32_t reply_handle;
    int32_t sender_pid;
    uint32_t sender_uid;
    uint32_t kind;
    uint32_t size;
    char verb[K_SLIP_VERB_MAX];
};

struct k_slip_port_info {
    uint32_t handle;
    int32_t owner_pid;
    uint32_t owner_uid;
    uint32_t flags;
    uint32_t queued;
    uint32_t rx_msgs;
    uint32_t tx_msgs;
    uint32_t drops;
    char name[K_SLIP_NAME_MAX];
    char schema[K_SLIP_SCHEMA_MAX];
};

/* --- Compositor theme sync ------------------------------------------ */

#define K_WM_MAX_WORKSPACES 4

/* Read-only workspace snapshot returned by K_WM_CFG_WS_GET. `windows[i]`
 * counts live, non-dying, decorated, non-pinned windows assigned to
 * workspace i that are not scratchpad-hidden. */
struct k_wm_ws_info {
    uint32_t active;                          /* 0-based */
    uint32_t previous;                        /* 0-based; == active until
                                               * the first switch */
    uint32_t formation[K_WM_MAX_WORKSPACES];  /* K_WM_FORM_* */
    uint32_t windows[K_WM_MAX_WORKSPACES];
};

struct k_wm_theme {
    uint32_t desktop_bg;
    uint32_t title_active;
    uint32_t title_inactive;
    uint32_t border_active;
    uint32_t border_inactive;
    uint32_t accent;
    uint32_t text_active;
    uint32_t text_inactive;
    uint32_t btn_bg;
    uint32_t close_bg;
    uint32_t close_fg;
    uint32_t _pad;
};

/* Userspace virtual memory layout */
#define USER_LOAD_BASE  0x400000ULL
#define USER_STACK_TOP  0x00007FFFFFFFE000ULL
#define USER_STACK_PAGES 16

/* Window pixel buffers are mapped here, one 16 MiB slot per window, well
 * clear of both the program image and the stack. */
#define USER_WIN_BASE   0x0000200000000000ULL
#define USER_WIN_STRIDE 0x0000000001000000ULL
#define USER_WIN_MAX    16

#ifdef __cplusplus
}
#endif
