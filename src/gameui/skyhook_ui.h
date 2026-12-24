#pragma once
#ifndef DEDICATED
#include "imgui.h"
#include "imgui_internal.h"
#include <string>

namespace SkyhookUI
{
    // CS2 / Source 2 Panorama neutral matte charcoal-grey surface hierarchy (zero hard borders)
    inline constexpr ImVec4 kWindowBg       = ImVec4(0.129f, 0.137f, 0.145f, 1.00f); // #212325 matte charcoal body
    inline constexpr ImVec4 kHeaderBg       = ImVec4(0.220f, 0.227f, 0.239f, 1.00f); // #383A3D CS2 title bar grey
    inline constexpr ImVec4 kToolbarBg      = ImVec4(0.169f, 0.176f, 0.188f, 1.00f); // #2B2D30 subtle sub-bar grey
    inline constexpr ImVec4 kCardBg         = ImVec4(0.165f, 0.173f, 0.184f, 1.00f); // #2A2C2F elevated panel
    inline constexpr ImVec4 kCardHoverBg    = ImVec4(0.200f, 0.212f, 0.227f, 1.00f); // #33363A hover / highlight panel
    inline constexpr ImVec4 kRecessedBg     = ImVec4(0.090f, 0.098f, 0.106f, 1.00f); // #17191B recessed input / prompt
    inline constexpr ImVec4 kRecessedHover  = ImVec4(0.118f, 0.125f, 0.137f, 1.00f); // #1E2023 hovered input
    inline constexpr ImVec4 kPopupBg        = ImVec4(0.208f, 0.220f, 0.235f, 0.99f); // #35383C CS2 dropdown grey

    inline constexpr ImVec4 kTextPrimary    = ImVec4(0.910f, 0.918f, 0.925f, 1.00f); // #E8EAEC
    inline constexpr ImVec4 kTextMuted      = ImVec4(0.612f, 0.631f, 0.659f, 1.00f); // #9CA1A8
    inline constexpr ImVec4 kTextDim        = ImVec4(0.455f, 0.475f, 0.502f, 1.00f); // #747980

    inline constexpr ImVec4 kAccent         = ImVec4(0.863f, 0.875f, 0.890f, 1.00f); // #DCDFE3 crisp white-silver active line
    inline constexpr ImVec4 kAccentFill     = ImVec4(0.267f, 0.282f, 0.302f, 1.00f); // #44484D neutral active pill/tab fill

    // Restrained semantic colors (only for high-signal actions & status)
    inline constexpr ImVec4 kCrimson        = ImVec4(0.722f, 0.231f, 0.231f, 1.00f); // #B83B3B muted tactical crimson
    inline constexpr ImVec4 kCrimsonHover   = ImVec4(0.800f, 0.278f, 0.278f, 1.00f); // #CC4747
    inline constexpr ImVec4 kCrimsonDark    = ImVec4(0.580f, 0.180f, 0.180f, 1.00f); // #942E2E
    inline constexpr ImVec4 kGreen          = ImVec4(0.322f, 0.718f, 0.471f, 1.00f); // #52B778 muted sage green
    inline constexpr ImVec4 kGreenSoftText  = ImVec4(0.561f, 0.847f, 0.659f, 1.00f); // #8FD8A8
    inline constexpr ImVec4 kAmber          = ImVec4(0.878f, 0.686f, 0.278f, 1.00f); // #E0AF47
    inline constexpr ImVec4 kRoseText       = ImVec4(0.925f, 0.533f, 0.510f, 1.00f); // #EC8882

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
    bool Button(const char* label, const ImVec2& size = ImVec2(0, 0), ButtonStyle style = ButtonStyle::Neutral, float alpha = 1.0f, float rounding = 3.0f);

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
