// Compatibility shim for ShadowHook 2.0.1 on newer Android releases.
//
// shadowhook_init() installs invisible hooks on bionic's
// soinfo::call_constructors()/call_destructors() in sh_linker_init() to monitor
// dlopen()/dlclose(). On Android 16/17 the linker internals changed enough that
// this step fails and shadowhook_init() returns SHADOWHOOK_ERRNO_INIT_LINKER
// (12), disabling every hook.
//
// ReShade only calls shadowhook_hook_func_addr() on functions that are already
// loaded (libEGL.so / libGLESv2.so / libGLESv3.so), so the linker monitor is
// not needed. ShadowHook's static library compiles shadowhook.c with
// -Dsh_linker_init=ra_shadowhook_linker_init_skip; returning success lets the
// rest of shadowhook_init() (signal guards, islands, enter/exit trampolines and
// task table) initialize normally.

int ra_shadowhook_linker_init_skip(void) {
    return 0;
}
