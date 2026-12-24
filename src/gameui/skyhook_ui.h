#pragma once
#ifndef DEDICATED
#include "imgui.h"
#include "imgui_internal.h"
#include <string>

namespace SkyhookUI
{
    // Tonal surface hierarchy (zero hard borders)
    inline constexpr ImVec4 kWindowBg       = ImVec4(0.043f, 0.051f, 0.067f, 1.00f); // #0B0D11
    inline constexpr ImVec4 kHeaderBg       = ImVec4(0.055f, 0.067f, 0.090f, 1.00f); // #0E1117
    inline constexpr ImVec4 kCardBg         = ImVec4(0.075f, 0.090f, 0.122f, 1.00f); // #13171F
    inline constexpr ImVec4 kCardHoverBg    = ImVec4(0.094f, 0.114f, 0.153f, 1.00f); // #181D27
    inline constexpr ImVec4 kRecessedBg     = ImVec4(0.039f, 0.047f, 0.067f, 1.00f); // #0A0C11
    inline constexpr ImVec4 kRecessedHover  = ImVec4(0.059f, 0.071f, 0.098f, 1.00f); // #0F1219
    inline constexpr ImVec4 kPopupBg        = ImVec4(0.086f, 0.106f, 0.145f, 1.00f); // #161B25

    inline constexpr ImVec4 kTextPrimary    = ImVec4(0.941f, 0.953f, 0.973f, 1.00f); // #F0F3F8
    inline constexpr ImVec4 kTextMuted      = ImVec4(0.557f, 0.600f, 0.678f, 1.00f); // #8E99AD
    inline constexpr ImVec4 kTextDim        = ImVec4(0.376f, 0.412f, 0.482f, 1.00f); // #60697B

    inline constexpr ImVec4 kCrimson        = ImVec4(0.882f, 0.255f, 0.255f, 1.00f); // #E14141
    inline constexpr ImVec4 kCrimsonHover   = ImVec4(0.949f, 0.329f, 0.329f, 1.00f); // #F25454
    inline constexpr ImVec4 kCrimsonDark    = ImVec4(0.710f, 0.180f, 0.180f, 1.00f); // #B52E2E
    inline constexpr ImVec4 kGreen          = ImVec4(0.196f, 0.835f, 0.514f, 1.00f); // #32D583
    inline constexpr ImVec4 kGreenSoftText  = ImVec4(0.424f, 0.914f, 0.651f, 1.00f); // #6CE9A6
    inline constexpr ImVec4 kAmber          = ImVec4(0.961f, 0.725f, 0.259f, 1.00f); // #F5B942
    inline constexpr ImVec4 kRoseText       = ImVec4(0.992f, 0.635f, 0.608f, 1.00f); // #FDA29B

    enum class ButtonStyle
    {
        Neutral,
        Crimson,
        CrimsonSoft,
        Danger,
        SuccessSoft,
        Ghost
    };

    // Frame-rate-independent smooth exponential interpolation stored per ImGuiID
    float AnimFloat(ImGuiID id, float target, float speed = 14.0f);

    // Helpers
    ImU32 ToU32(const ImVec4& col, float alphaMul = 1.0f);
    ImVec4 LerpCol(const ImVec4& a, const ImVec4& b, float t);

    // Draws a sleek borderless rounded button with smooth hover/press animation
    bool Button(const char* label, const ImVec2& size = ImVec2(0, 0), ButtonStyle style = ButtonStyle::Neutral, float alpha = 1.0f, float rounding = 6.0f);

    // Draws a circular/rounded close button (typically in top-right of integrated header)
    bool CloseButton(const char* id, float size, float alpha = 1.0f);

    // Handles dragging a NoTitleBar window when dragging inside headerRect (without stealing clicks from header widgets)
    void HandleWindowHeaderDrag(const ImVec2& headerMin, const ImVec2& headerMax, bool anyHeaderItemHovered);

    // Draws an animated underline tab strip (returns true if activeIdx changed)
    bool TabStrip(const char* id, const char* const* labels, int count, int* activeIdx, float height, float alpha = 1.0f, int greenDotIdx = -1);

    // Draws a borderless recessed segmented control with a smoothly sliding active pill
    bool SegmentedControl(const char* id, const char* const* labels, int count, int* currentIdx, float width, float height, float alpha = 1.0f, bool solidCrimson = false);

    // Custom slim rounded progress slider (zero rectangular box)
    bool SliderInt(const char* id, int* v, int vMin, int vMax, float width, float alpha = 1.0f);
    bool SliderFloat(const char* id, float* v, float vMin, float vMax, float width, float alpha = 1.0f);

    // Borderless recessed toggle row with smoothly gliding pill switch
    bool ToggleSwitchRow(const char* id, const char* label, const char* sublabel, bool* value, float alpha = 1.0f);

    // Borderless modern dropdown (replaces ImGui::BeginCombo's boxy white arrow)
    bool BeginCombo(const char* id, const char* previewValue, float width, float alpha = 1.0f);
    bool ComboItem(const char* label, bool selected, float alpha = 1.0f);
    void EndCombo();

    // Borderless recessed input with animated crimson focus underline
    bool InputTextWithHint(const char* id, const char* hint, char* buf, size_t bufSize, float width, float alpha = 1.0f, ImGuiInputTextFlags flags = 0);
    bool InputTextWithHint(const char* id, const char* hint, std::string* str, float width, float alpha = 1.0f, ImGuiInputTextFlags flags = 0);

    // Slim rounded progress/capacity bar
    void DrawCapacityBar(const ImVec2& pos, float width, float height, int cur, int maxVal, float alpha = 1.0f);

    // Borderless tonal elevation card
    bool BeginCard(const char* id, const ImVec2& size, float alpha = 1.0f, ImVec2 padding = ImVec2(16.0f, 14.0f), ImVec4 bg = kCardBg);
    void EndCard();
}
#endif // !DEDICATED
