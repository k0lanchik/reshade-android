#pragma once

#include <cstdint>

namespace ra::ui {

// Creates the global ImGui context and initializes the Android platform backend
// (ImGui_ImplAndroid_Init(nullptr)); renderer backends call this before init.
void create_context();
bool context_created();

// Queues a touch event whose coordinates are already normalized to [0,1].
// action is a masked Android MotionEvent action (ACTION_DOWN/UP/MOVE/CANCEL).
void touch_event(int action, int pointerId, float nx, float ny);
void touch_clear();

// Starts a frame: updates timing, DisplaySize, scaling and feeds the touch queue.
void begin_frame(float fbWidth, float fbHeight);

// Draws the FPS overlay and the settings menu (if visible).
void draw();

// Destroys platform/renderer-agnostic ImGui state (called at process shutdown only).
void shutdown_context();

} // namespace ra::ui
