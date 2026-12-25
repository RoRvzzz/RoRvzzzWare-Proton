#pragma once

#include <imgui/imgui.h>

namespace module::core::graphics::ui
{
inline void* platform_logo_texture = nullptr;

inline void draw_platform_logo(ImDrawList* dl, ImVec2 pos, float size, float alpha)
{
    if (!platform_logo_texture)
        return;
    const bool compact = size <= 36.0f;
    const ImVec2 uv0(compact ? 64.0f / 96.0f : 0.0f, 0.0f);
    const ImVec2 uv1(compact ? 1.0f : 64.0f / 96.0f, compact ? 0.5f : 1.0f);
    const float opacity = alpha < 0.0f ? 0.0f : (alpha > 1.0f ? 1.0f : alpha);
    const ImVec2 a(static_cast<float>(static_cast<int>(pos.x + 0.5f)), static_cast<float>(static_cast<int>(pos.y + 0.5f)));
    dl->AddImage(reinterpret_cast<ImTextureID>(platform_logo_texture), a, ImVec2(a.x + size, a.y + size), uv0, uv1,
                 IM_COL32(255, 255, 255, static_cast<int>(255.0f * opacity + 0.5f)));
}
}
