/* Host tests link no_std Rust staticlibs built with panic=abort. On
 * unwinding targets the prebuilt alloc/core objects still name
 * rust_eh_personality in their unwind tables, and without std nothing
 * defines it. No host test unwinds through Rust frames, so an empty
 * definition is enough to satisfy the linker. */
void rust_eh_personality(void);

void rust_eh_personality(void)
{
}
