// Minimal freestanding C++ runtime support for userspace objects.

#include <kestrel.h>
#include <stdlib.h>

void* operator new(__SIZE_TYPE__ size) { return malloc(size); }

void* operator new[](__SIZE_TYPE__ size) { return malloc(size); }

void operator delete(void* ptr) noexcept { free(ptr); }

void operator delete[](void* ptr) noexcept { free(ptr); }

void operator delete(void* ptr, __SIZE_TYPE__) noexcept { free(ptr); }

void operator delete[](void* ptr, __SIZE_TYPE__) noexcept { free(ptr); }

extern "C" void __cxa_pure_virtual(void) {
  syscall(SYS_EXIT, 127, 0, 0, 0);
  for (;;) {
  }
}

extern "C" int __cxa_atexit(void (*)(void*), void*, void*) { return 0; }

void* __dso_handle = nullptr;
