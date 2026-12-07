#pragma once
/* Minimal Windows substitution for the small subset of POSIX unistd/open
 * used by libweb's host harnesses.  build.py adds this directory only for
 * Windows host-test builds; POSIX hosts use their real system header. */
#include <io.h>
#include <fcntl.h>
#ifndef O_RDONLY
#define O_RDONLY _O_RDONLY
#define O_WRONLY _O_WRONLY
#define O_CREAT _O_CREAT
#define O_TRUNC _O_TRUNC
#endif
#ifndef open
#define open _open
#endif
#ifndef close
#define close _close
#endif
#ifndef read
#define read _read
#endif
#ifndef write
#define write _write
#endif
