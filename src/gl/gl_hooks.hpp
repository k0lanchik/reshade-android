#pragma once

namespace ra::gl {

// Installs the inline ShadowHook interceptors for EGL and the GLES default
// framebuffer entry points. Safe to call multiple times.
bool install_gl_hooks();
bool gl_hooks_installed();

// Copies the original trampolines of all installed hooks into the g_gl table so
// internal rendering bypasses the interceptors. Called lazily by the renderer.
void refresh_gl_api_hooked_fields();

} // namespace ra::gl
