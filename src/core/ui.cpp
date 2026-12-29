#include "core/ui.hpp"

#include <imgui.h>
#include <imgui_impl_android.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <deque>
#include <mutex>
#include <string>
#include <vector>

#include "core/engine.hpp"
#include "core/log.hpp"

namespace ra::ui {

namespace {

struct TouchEvent {
    int action = 0;
    int pointerId = 0;
    float nx = 0.0f;
    float ny = 0.0f;
};

// Android MotionEvent actions.
constexpr int kActionDown = 0;
constexpr int kActionUp = 1;
constexpr int kActionMove = 2;
constexpr int kActionCancel = 3;
constexpr int kActionPointerDown = 5;
constexpr int kActionPointerUp = 6;

std::mutex g_touch_mutex;
std::deque<TouchEvent> g_touch_queue;
std::atomic<bool> g_context_created {false};
std::atomic<bool> g_touch_down {false};
std::atomic<bool> g_clear_mouse {false};
float g_last_mouse_x = 0.0f;
float g_last_mouse_y = 0.0f;
bool g_have_mouse = false;

double g_last_time = 0.0;
double g_fps_accum = 0.0;
int g_fps_frames = 0;
float g_smoothed_fps = 0.0f;
float g_scale = 0.0f;
float g_last_w = 0.0f;
float g_last_h = 0.0f;

double now_seconds() {
    using namespace std::chrono;
    return duration_cast<duration<double>>(steady_clock::now().time_since_epoch()).count();
}

std::vector<std::string> split_ui_items(const std::string &items) {
    std::vector<std::string> out;
    std::string cur;
    for (char c : items) {
        if (c == '\0') {
            out.push_back(cur);
            cur.clear();
        } else {
            cur.push_back(c);
        }
    }
    if (!cur.empty()) out.push_back(cur);
    // A trailing separator is normal ("A\0B\0"), drop empty entries.
    std::vector<std::string> filtered;
    for (auto &s : out) {
        if (!s.empty()) filtered.push_back(std::move(s));
    }
    return filtered;
}

void apply_style(float scale) {
    if (std::fabs(scale - g_scale) < 0.001f) return;
    g_scale = scale;
    ImGuiStyle &style = ImGui::GetStyle();
    style = ImGuiStyle();
    style.WindowRounding = 8.0f;
    style.ChildRounding = 6.0f;
    style.FrameRounding = 5.0f;
    style.PopupRounding = 5.0f;
    style.ScrollbarRounding = 6.0f;
    style.GrabRounding = 5.0f;
    style.TabRounding = 5.0f;
    style.WindowBorderSize = 1.0f;
    style.FrameBorderSize = 0.0f;
    style.WindowPadding = ImVec2(12.0f, 12.0f);
    style.FramePadding = ImVec2(9.0f, 7.0f);
    style.ItemSpacing = ImVec2(9.0f, 8.0f);
    style.ItemInnerSpacing = ImVec2(6.0f, 5.0f);
    style.ScrollbarSize = 22.0f;
    style.GrabMinSize = 20.0f;

    ImVec4 *colors = style.Colors;
    colors[ImGuiCol_Text] = ImVec4(0.95f, 0.96f, 0.98f, 1.00f);
    colors[ImGuiCol_TextDisabled] = ImVec4(0.55f, 0.58f, 0.64f, 1.00f);
    colors[ImGuiCol_WindowBg] = ImVec4(0.075f, 0.082f, 0.105f, 0.94f);
    colors[ImGuiCol_ChildBg] = ImVec4(0.10f, 0.11f, 0.14f, 0.65f);
    colors[ImGuiCol_PopupBg] = ImVec4(0.10f, 0.11f, 0.14f, 0.96f);
    colors[ImGuiCol_Border] = ImVec4(0.30f, 0.34f, 0.42f, 0.70f);
    colors[ImGuiCol_FrameBg] = ImVec4(0.17f, 0.19f, 0.24f, 0.95f);
    colors[ImGuiCol_FrameBgHovered] = ImVec4(0.24f, 0.29f, 0.38f, 0.95f);
    colors[ImGuiCol_FrameBgActive] = ImVec4(0.28f, 0.40f, 0.58f, 1.00f);
    colors[ImGuiCol_TitleBg] = ImVec4(0.10f, 0.12f, 0.16f, 1.00f);
    colors[ImGuiCol_TitleBgActive] = ImVec4(0.14f, 0.24f, 0.38f, 1.00f);
    colors[ImGuiCol_Button] = ImVec4(0.20f, 0.34f, 0.55f, 0.95f);
    colors[ImGuiCol_ButtonHovered] = ImVec4(0.26f, 0.45f, 0.72f, 1.00f);
    colors[ImGuiCol_ButtonActive] = ImVec4(0.18f, 0.50f, 0.85f, 1.00f);
    colors[ImGuiCol_CheckMark] = ImVec4(0.35f, 0.80f, 0.95f, 1.00f);
    colors[ImGuiCol_SliderGrab] = ImVec4(0.32f, 0.66f, 0.92f, 1.00f);
    colors[ImGuiCol_SliderGrabActive] = ImVec4(0.45f, 0.82f, 1.00f, 1.00f);
    colors[ImGuiCol_Header] = ImVec4(0.18f, 0.30f, 0.48f, 0.85f);
    colors[ImGuiCol_HeaderHovered] = ImVec4(0.24f, 0.40f, 0.62f, 0.90f);
    colors[ImGuiCol_HeaderActive] = ImVec4(0.20f, 0.46f, 0.74f, 1.00f);
    colors[ImGuiCol_Separator] = ImVec4(0.32f, 0.36f, 0.45f, 0.70f);
    colors[ImGuiCol_ScrollbarBg] = ImVec4(0.06f, 0.07f, 0.09f, 0.60f);
    colors[ImGuiCol_ScrollbarGrab] = ImVec4(0.33f, 0.38f, 0.48f, 0.85f);
    colors[ImGuiCol_ScrollbarGrabHovered] = ImVec4(0.42f, 0.50f, 0.64f, 0.95f);
    colors[ImGuiCol_ScrollbarGrabActive] = ImVec4(0.38f, 0.62f, 0.88f, 1.00f);
    colors[ImGuiCol_PlotLines] = ImVec4(0.40f, 0.85f, 0.65f, 1.00f);
    style.ScaleAllSizes(scale);

    ImGuiIO &io = ImGui::GetIO();
    io.FontGlobalScale = scale;
    io.MouseDrawCursor = false;
}

void handle_touch_down(float x, float y) {
    ImGuiIO &io = ImGui::GetIO();
    io.AddMousePosEvent(x, y);
    io.AddMouseButtonEvent(0, true);
    g_last_mouse_x = x;
    g_last_mouse_y = y;
    g_have_mouse = true;
    g_touch_down = true;
}

void handle_touch_move(float x, float y) {
    ImGuiIO &io = ImGui::GetIO();
    io.AddMousePosEvent(x, y);
    g_last_mouse_x = x;
    g_last_mouse_y = y;
    g_have_mouse = true;
}

void handle_touch_up(float x, float y) {
    ImGuiIO &io = ImGui::GetIO();
    io.AddMousePosEvent(x, y);
    io.AddMouseButtonEvent(0, false);
    g_last_mouse_x = x;
    g_last_mouse_y = y;
    g_have_mouse = true;
    g_touch_down = false;
}

const char *base_label(const UniformDesc &u) {
    return u.displayName.empty() ? u.sourceName.c_str() : u.displayName.c_str();
}

void draw_tooltip(const std::string &text) {
    if (!text.empty() && ImGui::IsItemHovered()) {
        ImGui::SetTooltip("%s", text.c_str());
    }
}

void draw_uniform(Engine &engine, int effectIndex, EffectSlot &slot, int uniformIndex) {
    const UniformDesc &u = slot.compiled.uniforms[static_cast<size_t>(uniformIndex)];
    std::string id_suffix = "##" + slot.name + "." + u.name;
    const int totalElems = u.isArray ? u.arrayLength : 1;
    const int comps = std::max(1, u.components());

    if (u.ui.hasMin || u.ui.hasMax || u.ui.hasStep) {
        // Tooltips / bounds exist; components are drawn below.
    }

    auto &data = slot.uniformData;
    const int typeComps = std::min(4, comps);

    for (int elem = 0; elem < totalElems; ++elem) {
        std::string label = base_label(u);
        if (totalElems > 1) label += " [" + std::to_string(elem) + "]";
        std::string hidden = id_suffix + (totalElems > 1 ? "." + std::to_string(elem) : "");
        std::string full_label = label + hidden;

        const int base = elem * comps;

        if (u.base == UniformDesc::Base::Bool) {
            std::string item_label = label + hidden;
            if (u.isArray || comps > 1) {
                ImGui::TextUnformatted(label.c_str());
            }
            for (int c = 0; c < comps; ++c) {
                bool v = uniform_read_bool(u, data, base + c);
                std::string lbl = (comps > 1 ? ("##b" + std::to_string(c)) : item_label);
                if (comps > 1) ImGui::SameLine();
                if (ImGui::Checkbox(lbl.c_str(), &v)) {
                    engine.setUniformBool(effectIndex, uniformIndex, base + c, v);
                }
                if (c == 0) draw_tooltip(u.ui.tooltip);
            }
            continue;
        }

        if (u.base == UniformDesc::Base::Int || u.base == UniformDesc::Base::UInt) {
            if (u.ui.type == "combo" || (!u.ui.items.empty() && comps == 1)) {
                std::vector<std::string> items = split_ui_items(u.ui.items);
                std::string current_text;
                int cur = uniform_read_int(u, data, base);
                if (cur >= 0 && static_cast<size_t>(cur) < items.size()) current_text = items[static_cast<size_t>(cur)];
                else current_text = std::to_string(cur);
                if (ImGui::BeginCombo(full_label.c_str(), current_text.c_str())) {
                    for (size_t i = 0; i < items.size(); ++i) {
                        bool selected = static_cast<int>(i) == cur;
                        if (ImGui::Selectable(items[i].c_str(), selected)) {
                            engine.setUniformInt(effectIndex, uniformIndex, base, static_cast<int32_t>(i));
                        }
                        if (selected) ImGui::SetItemDefaultFocus();
                    }
                    ImGui::EndCombo();
                }
                draw_tooltip(u.ui.tooltip);
                continue;
            }

            int comps_to_edit = comps;
            if (comps_to_edit == 1) {
                int v = uniform_read_int(u, data, base);
                bool changed = false;
                if (u.ui.hasMin && u.ui.hasMax) {
                    int mn = static_cast<int>(u.ui.minv[0]);
                    int mx = static_cast<int>(u.ui.maxv[0]);
                    if (mx < mn) std::swap(mn, mx);
                    if (mx == mn) mx = mn + 1;
                    changed = ImGui::SliderInt(full_label.c_str(), &v, mn, mx, "%d");
                } else {
                    changed = ImGui::InputInt(full_label.c_str(), &v, 1, 10);
                }
                if (changed) engine.setUniformInt(effectIndex, uniformIndex, base, v);
                draw_tooltip(u.ui.tooltip);
            } else {
                int vals[4] = {0, 0, 0, 0};
                for (int c = 0; c < comps_to_edit; ++c) vals[c] = uniform_read_int(u, data, base + c);
                std::string lbl = label + hidden;
                bool changed = false;
                if (comps_to_edit == 2) changed = ImGui::DragInt2(lbl.c_str(), vals, 1.0f);
                else if (comps_to_edit == 3) changed = ImGui::DragInt3(lbl.c_str(), vals, 1.0f);
                else changed = ImGui::DragInt4(lbl.c_str(), vals, 1.0f);
                if (changed) {
                    for (int c = 0; c < comps_to_edit; ++c) {
                        engine.setUniformInt(effectIndex, uniformIndex, base + c, vals[c]);
                    }
                }
                draw_tooltip(u.ui.tooltip);
            }
            continue;
        }

        // Float base.
        const bool is_color = (u.ui.type == "color" || u.ui.type == "coloralpha") && comps >= 3;
        if (is_color && comps <= 4) {
            float vals[4] = {0, 0, 0, 1};
            for (int c = 0; c < typeComps; ++c) vals[c] = uniform_read_float(u, data, base + c);
            std::string lbl = label + hidden;
            bool changed = false;
            if (comps == 4) changed = ImGui::ColorEdit4(lbl.c_str(), vals, ImGuiColorEditFlags_Float);
            else changed = ImGui::ColorEdit3(lbl.c_str(), vals);
            if (changed) {
                for (int c = 0; c < comps; ++c) {
                    engine.setUniformFloat(effectIndex, uniformIndex, base + c, vals[c]);
                }
            }
            draw_tooltip(u.ui.tooltip);
            continue;
        }

        float vals[4] = {0, 0, 0, 0};
        for (int c = 0; c < typeComps; ++c) vals[c] = uniform_read_float(u, data, base + c);

        float minv[4] = {-1e30f, -1e30f, -1e30f, -1e30f};
        float maxv[4] = {1e30f, 1e30f, 1e30f, 1e30f};
        bool has_bounds = false;
        if (u.ui.hasMin && u.ui.hasMax) {
            has_bounds = true;
            for (int c = 0; c < typeComps; ++c) {
                minv[c] = u.ui.minv[std::min(c, 3)];
                maxv[c] = u.ui.maxv[std::min(c, 3)];
                if (maxv[c] < minv[c]) std::swap(minv[c], maxv[c]);
                if (maxv[c] == minv[c]) maxv[c] = minv[c] + 1.0f;
            }
        }
        float step = 0.01f;
        if (u.ui.hasStep) {
            step = std::max(0.0001f, std::fabs(u.ui.step[0]));
        } else if (has_bounds) {
            float range = std::fabs(u.ui.maxv[0] - u.ui.minv[0]);
            step = range > 0.0f ? range / 500.0f : 0.01f;
        }
        const bool use_slider = has_bounds && u.ui.type != "drag" && u.ui.type != "input";
        const bool use_input = u.ui.type == "input";
        std::string lbl = label + hidden;
        bool changed = false;

        if (comps == 1) {
            int fmtlen = std::snprintf(nullptr, 0, "%.3f", vals[0]);
            char fmt[32];
            fmtlen = std::max(3, std::min(fmtlen + 1, 20));
            std::snprintf(fmt, sizeof(fmt), "%%.%df", std::max(0, std::min(fmtlen, 6)));
            if (use_input) changed = ImGui::InputFloat(lbl.c_str(), &vals[0], step, step * 10.0f, fmt);
            else if (use_slider) changed = ImGui::SliderFloat(lbl.c_str(), &vals[0], minv[0], maxv[0], fmt);
            else changed = ImGui::DragFloat(lbl.c_str(), &vals[0], step, has_bounds ? minv[0] : 0.0f, has_bounds ? maxv[0] : 0.0f, fmt);
        } else {
            const ImGuiSliderFlags flags = ImGuiSliderFlags_AlwaysClamp;
            if (u.ui.type == "input") {
                if (comps == 2) changed = ImGui::InputFloat2(lbl.c_str(), vals, "%.3f");
                else if (comps == 3) changed = ImGui::InputFloat3(lbl.c_str(), vals, "%.3f");
                else changed = ImGui::InputFloat4(lbl.c_str(), vals, "%.3f");
            } else if (use_slider) {
                if (comps == 2) changed = ImGui::SliderFloat2(lbl.c_str(), vals, minv[0], maxv[0], "%.3f", flags);
                else if (comps == 3) changed = ImGui::SliderFloat3(lbl.c_str(), vals, minv[0], maxv[0], "%.3f", flags);
                else changed = ImGui::SliderFloat4(lbl.c_str(), vals, minv[0], maxv[0], "%.3f", flags);
            } else {
                if (comps == 2) changed = ImGui::DragFloat2(lbl.c_str(), vals, step, has_bounds ? minv[0] : 0.0f, has_bounds ? maxv[0] : 0.0f, "%.3f", flags);
                else if (comps == 3) changed = ImGui::DragFloat3(lbl.c_str(), vals, step, has_bounds ? minv[0] : 0.0f, has_bounds ? maxv[0] : 0.0f, "%.3f", flags);
                else changed = ImGui::DragFloat4(lbl.c_str(), vals, step, has_bounds ? minv[0] : 0.0f, has_bounds ? maxv[0] : 0.0f, "%.3f", flags);
            }
        }
        if (changed) {
            for (int c = 0; c < comps; ++c) {
                engine.setUniformFloat(effectIndex, uniformIndex, base + c, vals[c]);
            }
        }
        draw_tooltip(u.ui.tooltip);
    }
}

void draw_effect(Engine &engine, int index, EffectSlot &slot) {
    bool enabled = slot.enabled;
    // Keep IDs unique when two effects happen to share the same display label.
    std::string check_label = slot.name + "###effect_" + slot.name;
    if (ImGui::Checkbox(check_label.c_str(), &enabled)) {
        engine.setEffectEnabled(index, enabled);
        slot.enabled = enabled;
    }
    if (slot.enabled) {
        ImGui::SameLine();
        if (!slot.compileAttempted) {
            ImGui::TextDisabled("(compiles when enabled)");
        } else if (!slot.compiled.ok) {
            ImGui::TextColored(ImVec4(1.0f, 0.42f, 0.42f, 1.0f), "compile failed");
        } else {
            const size_t pass_count = slot.compiled.techniques.empty() ? 0 : slot.compiled.techniques[0].passes.size();
            ImGui::TextDisabled("%zu pass%s", pass_count, pass_count == 1 ? "" : "es");
        }
    }

    if (slot.compileAttempted && !slot.compiled.ok && !slot.compiled.error.empty()) {
        ImGui::Indent();
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.55f, 0.48f, 1.0f));
        ImGui::TextWrapped("%s", slot.compiled.error.c_str());
        ImGui::PopStyleColor();
        if (ImGui::SmallButton(("Reset uniforms##" + slot.name).c_str())) {
            engine.resetUniforms(index);
        }
        ImGui::Unindent();
        ImGui::Separator();
        return;
    }
    if (!slot.enabled || !slot.compiled.ok) {
        ImGui::Separator();
        return;
    }

    ImGui::Indent();
    const std::string lastCategory = "";
    std::string current_category;
    bool first_in_category = true;

    ImGui::BeginGroup();
    for (size_t u = 0; u < slot.compiled.uniforms.size(); ++u) {
        const UniformDesc &ud = slot.compiled.uniforms[u];
        if (!ud.ui.category.empty() && ud.ui.category != current_category) {
            current_category = ud.ui.category;
            ImGui::SeparatorText(current_category.c_str());
            first_in_category = true;
        }
        const float before = ImGui::GetCursorPosY();
        draw_uniform(engine, index, slot, static_cast<int>(u));
        // draw_uniform always emits at least one item; ensure vertical spacing if it did not.
        (void)before;
        (void)first_in_category;
    }
    if (slot.compiled.uniforms.empty()) {
        ImGui::TextDisabled("No adjustable uniforms");
    }
    ImGui::EndGroup();

    if (ImGui::SmallButton(("Reset uniforms##reset_" + slot.name).c_str())) {
        engine.resetUniforms(index);
    }
    ImGui::Unindent();
    ImGui::Separator();
}

void draw_menu(Engine &engine) {
    ImGuiIO &io = ImGui::GetIO();
    const float w = io.DisplaySize.x;
    const float h = io.DisplaySize.y;
    const float pad = 16.0f * g_scale;

    ImGui::SetNextWindowPos(ImVec2(pad, pad * 2.5f), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize(ImVec2(std::min(w - pad * 2.0f, 600.0f * g_scale), h - pad * 4.0f), ImGuiCond_FirstUseEver);

    bool open = true;
    ImGuiWindowFlags flags = ImGuiWindowFlags_NoCollapse;
    if (ImGui::Begin("ReShade Android", &open, flags)) {
        if (!open) {
            engine.setMenuVisible(false);
        }

        ImGui::Text("Renderer: %s", engine.rendererName().c_str());
        if (engine.compileWidth() > 0 && engine.compileHeight() > 0) {
            ImGui::SameLine();
            ImGui::TextDisabled("| %dx%d", engine.compileWidth(), engine.compileHeight());
        }
        ImGui::Text("FPS: %.1f", g_smoothed_fps);
        ImGui::SameLine();
        ImGui::TextDisabled("| %.0f ms", g_smoothed_fps > 0.01f ? 1000.0f / g_smoothed_fps : 0.0f);

        bool global_on = engine.globalEnabled();
        if (ImGui::Checkbox("Enable ReShade", &global_on)) {
            engine.setGlobalEnabled(global_on);
        }
        ImGui::SameLine();
        bool fps_on = engine.showFps();
        if (ImGui::Checkbox("Show FPS", &fps_on)) {
            engine.setShowFps(fps_on);
        }

        if (ImGui::Button("Reload shaders")) {
            engine.reloadEffects();
        }
        ImGui::SameLine();
        if (ImGui::Button("Save config")) {
            engine.saveConfig(true);
        }
        ImGui::SameLine();
        if (ImGui::Button("Close")) {
            engine.setMenuVisible(false);
        }

        ImGui::Separator();
        {
            std::lock_guard<std::recursive_mutex> lock(engine.mutex());
            if (!engine.globalEnabled()) {
                ImGui::TextColored(ImVec4(1.0f, 0.78f, 0.35f, 1.0f), "ReShade is disabled globally. Effects keep their settings.");
            }
            if (engine.effects().empty()) {
                ImGui::TextWrapped("No .fx effects were found. Put ReShade FX shaders into one of the shader directories and press Reload shaders.");
            }
            for (size_t i = 0; i < engine.effects().size(); ++i) {
                ImGui::PushID(static_cast<int>(i));
                draw_effect(engine, static_cast<int>(i), engine.effects()[i]);
                ImGui::PopID();
            }
        }

        ImGui::Separator();
        ImGui::TextDisabled("Config: %s", engine.configPath().c_str());
        const std::string &status = engine.lastStatus();
        if (!status.empty()) {
            ImGui::TextWrapped("Status: %s", status.c_str());
        }
        ImGui::TextDisabled("Touch: 3-finger swipe or floating FX button toggles this menu.");
    }
    ImGui::End();
}

void draw_fps_overlay(Engine &engine) {
    if (!engine.showFps()) return;
    ImDrawList *dl = ImGui::GetForegroundDrawList();
    if (!dl) return;
    char text[160];
    if (g_smoothed_fps > 0.0f) {
        std::snprintf(text, sizeof(text), "ReShade %s | %.1f FPS", engine.globalEnabled() ? "ON" : "OFF", g_smoothed_fps);
    } else {
        std::snprintf(text, sizeof(text), "ReShade %s", engine.globalEnabled() ? "ON" : "OFF");
    }
    const ImVec2 ts = ImGui::CalcTextSize(text);
    const float pad = 8.0f * g_scale;
    const float x = 12.0f * g_scale;
    const float y = 12.0f * g_scale;
    dl->AddRectFilled(ImVec2(x - pad, y - pad * 0.6f), ImVec2(x + ts.x + pad, y + ts.y + pad * 0.6f),
                      IM_COL32(10, 14, 22, 165), 6.0f * g_scale);
    dl->AddText(ImVec2(x, y), IM_COL32(235, 245, 255, 235), text);
}

} // namespace

void touch_event(int action, int pointerId, float nx, float ny) {
    if (action == kActionCancel) {
        std::lock_guard<std::mutex> lock(g_touch_mutex);
        g_touch_queue.clear();
        g_touch_queue.push_back(TouchEvent {kActionCancel, pointerId, nx, ny});
        return;
    }
    // MotionEvent.ACTION_POINTER_DOWN/UP are only relevant for non-primary pointers.
    if (action == kActionPointerDown || action == kActionPointerUp) return;
    if (action != kActionDown && action != kActionUp && action != kActionMove) return;
    std::lock_guard<std::mutex> lock(g_touch_mutex);
    if (g_touch_queue.size() > 256) g_touch_queue.pop_front();
    g_touch_queue.push_back(TouchEvent {action, pointerId, nx, ny});
}

void touch_clear() {
    std::lock_guard<std::mutex> lock(g_touch_mutex);
    g_touch_queue.clear();
    g_clear_mouse.store(true);
}

void create_context() {
    if (g_context_created.exchange(true)) return;
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO &io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.LogFilename = nullptr;
    io.BackendFlags |= ImGuiBackendFlags_HasMouseCursors;
    io.ConfigFlags |= ImGuiConfigFlags_NoMouseCursorChange;
    ImGui_ImplAndroid_Init(nullptr);
    g_last_time = now_seconds();
    RA_LOGI("ImGui context created (%s)", IMGUI_VERSION);
}

bool context_created() {
    return g_context_created.load();
}

void shutdown_context() {
    if (!g_context_created.exchange(false)) return;
    ImGui_ImplAndroid_Shutdown();
    ImGui::DestroyContext();
    g_scale = 0.0f;
}

void begin_frame(float fbWidth, float fbHeight) {
    if (!g_context_created.load()) create_context();
    if (fbWidth <= 0.0f || fbHeight <= 0.0f) return;
    ImGuiIO &io = ImGui::GetIO();
    io.DisplaySize = ImVec2(fbWidth, fbHeight);
    io.DisplayFramebufferScale = ImVec2(1.0f, 1.0f);

    const double now = now_seconds();
    double dt = now - g_last_time;
    g_last_time = now;
    if (dt <= 0.0 || dt > 0.5) dt = 1.0 / 60.0;
    io.DeltaTime = static_cast<float>(dt);

    g_fps_accum += dt;
    ++g_fps_frames;
    if (g_fps_accum >= 0.25) {
        const float fps = static_cast<float>(g_fps_frames / g_fps_accum);
        g_smoothed_fps = g_smoothed_fps <= 0.0f ? fps : (g_smoothed_fps * 0.65f + fps * 0.35f);
        g_fps_accum = 0.0;
        g_fps_frames = 0;
    }
    if (g_smoothed_fps > 0.0f) Engine::get().reportFps(g_smoothed_fps);

    // ImGui needs a fresh keyboard/mouse state frame even if no events arrived.
    const float scale = std::max(1.0f, std::min(fbWidth, fbHeight) / 480.0f);
    if (std::fabs(scale - g_scale) > 0.001f || g_last_w != fbWidth || g_last_h != fbHeight) {
        apply_style(scale);
    }
    g_last_w = fbWidth;
    g_last_h = fbHeight;

    if (g_clear_mouse.exchange(false) && g_touch_down.exchange(false)) {
        io.AddMouseButtonEvent(0, false);
    }

    std::deque<TouchEvent> events;
    {
        std::lock_guard<std::mutex> lock(g_touch_mutex);
        events.swap(g_touch_queue);
    }
    for (const TouchEvent &ev : events) {
        const float x = std::max(0.0f, std::min(fbWidth, ev.nx * fbWidth));
        const float y = std::max(0.0f, std::min(fbHeight, ev.ny * fbHeight));
        if (ev.action == kActionDown) {
            // If we missed the previous UP (e.g. menu just opened), release first.
            if (g_touch_down) handle_touch_up(g_last_mouse_x, g_last_mouse_y);
            handle_touch_down(x, y);
        } else if (ev.action == kActionMove) {
            handle_touch_move(x, y);
        } else if (ev.action == kActionUp) {
            handle_touch_up(x, y);
        } else if (ev.action == kActionCancel) {
            if (g_touch_down) {
                ImGuiIO &io2 = ImGui::GetIO();
                io2.AddMouseButtonEvent(0, false);
                g_touch_down = false;
            }
        }
    }

    ImGui::NewFrame();
}

void draw() {
    if (!g_context_created.load()) return;
    Engine &engine = Engine::get();
    draw_fps_overlay(engine);
    if (engine.menuVisible()) {
        draw_menu(engine);
    }
}

} // namespace ra::ui
