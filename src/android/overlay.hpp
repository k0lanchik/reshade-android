#pragma once

#include <jni.h>

#include <string>

namespace ra::android {

// Starts the background thread that waits for the Android Application object, initializes the
// engine (config/effects), loads the embedded overlay DEX and attaches the touch overlay View.
void overlay_start(JavaVM *vm, const std::string &moduleDir, bool zygisk);

// Drains queued MotionEvents into the current ImGui IO (must be called from the render thread,
// after io.DisplaySize has been set for the frame).
void overlay_apply_touches(float fbWidth, float fbHeight);

// Drops all queued touches and arms an input reset for the next visible menu frame.
void overlay_clear_touches();

// Called by the Vulkan layer (which has no overlay of its own) to initialize its engine copy.
void layer_engine_bootstrap();

} // namespace ra::android
