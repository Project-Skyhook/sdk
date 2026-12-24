#ifndef DEDICATED
#include "core/stdafx.h"
#include "gameui/skyhook_ui.h"
#include "gameui/imgui_system.h"
#include "imgui/misc/fonts/codicons.h"
#include <cmath>
#include <unordered_map>

namespace SkyhookUI
{
    namespace
    {
        std::unordered_map<ImGuiID, float> s_animState;
        std::unordered_map<ImGuiID, bool>  s_dragState;

        void DrawTextCentered(ImDrawList* dl, const ImVec2& rMin, const ImVec2& rMax, ImU32 col, const char* text, const char* textEnd)
        {
            const ImVec2 sz = ImGui::CalcTextSize(text, textEnd, false);
            const ImVec2 pos(
                floorf(rMin.x + (rMax.x - rMin.x - sz.x) * 0.5f),
                floorf(rMin.y + (rMax.y - rMin.y - sz.y) * 0.5f));
            dl->AddText(pos, col, text, textEnd);
        }

        const char* FindDisplayEnd(const char* label)
        {
            const char* end = strstr(label, "##");
            return end ? end : (label + strlen(label));
        }

        void DrawFocusUnderline(ImDrawList* dl, const ImVec2& rMin, const ImVec2& rMax, ImGuiID id, bool active, float alpha)
        {
            const float t = AnimFloat(id ^ 0x51A7F0C5u, active ? 1.0f : 0.0f, 16.0f);
            if (t <= 0.01f)
                return;
            const float midX = (rMin.x + rMax.x) * 0.5f;
            const float halfW = ((rMax.x - rMin.x) * 0.5f - 6.0f) * t;
            dl->AddRectFilled(
                ImVec2(midX - halfW, rMax.y - 2.0f),
                ImVec2(midX + halfW, rMax.y),
                ToU32(kCrimson, 0.90f * t * alpha), 1.0f);
        }
    }

    float AnimFloat(ImGuiID id, float target, float speed)
    {
        auto it = s_animState.find(id);
        if (it == s_animState.end())
        {
            s_animState[id] = target;
            return target;
        }
        const float dt = ImClamp(ImGui::GetIO().DeltaTime, 0.0f, 0.05f);
        const float factor = 1.0f - expf(-speed * dt);
        it->second += (target - it->second) * factor;
        if (fabsf(target - it->second) < 0.001f)
            it->second = target;
        return it->second;
    }

    ImU32 ToU32(const ImVec4& col, float alphaMul)
    {
        return ImGui::ColorConvertFloat4ToU32(ImVec4(col.x, col.y, col.z, ImClamp(col.w * alphaMul, 0.0f, 1.0f)));
    }

    ImVec4 LerpCol(const ImVec4& a, const ImVec4& b, float t)
    {
        return ImVec4(
            a.x + (b.x - a.x) * t,
            a.y + (b.y - a.y) * t,
            a.z + (b.z - a.z) * t,
            a.w + (b.w - a.w) * t);
    }

    bool Button(const char* label, const ImVec2& sizeArg, ButtonStyle style, float alpha, float rounding)
    {
        const char* textEnd = FindDisplayEnd(label);
        const ImVec2 textSz = ImGui::CalcTextSize(label, textEnd, false);

        ImVec2 size = sizeArg;
        if (size.x == 0.0f) size.x = textSz.x + 24.0f;
        else if (size.x < 0.0f) size.x = ImMax(1.0f, ImGui::GetContentRegionAvail().x + size.x + 1.0f);
        if (size.y <= 0.0f) size.y = 32.0f;

        const ImVec2 pos = ImGui::GetCursorScreenPos();
        const ImVec2 maxPos(pos.x + size.x, pos.y + size.y);

        const bool clicked = ImGui::InvisibleButton(label, size);
        const ImGuiID id = ImGui::GetItemID();
        const bool hovered = ImGui::IsItemHovered();
        const bool held = ImGui::IsItemActive();

        const float hT = AnimFloat(id, hovered ? 1.0f : 0.0f, 16.0f);
        const float pT = AnimFloat(id ^ 0xA11CEu, held ? 1.0f : 0.0f, 22.0f);

        ImVec4 baseBg, hoverBg, pressBg, textCol = kTextPrimary;
        bool useGradient = false;

        switch (style)
        {
        case ButtonStyle::Crimson:
            baseBg  = kCrimson;
            hoverBg = kCrimsonHover;
            pressBg = kCrimsonDark;
            useGradient = true;
            break;
        case ButtonStyle::CrimsonSoft:
            baseBg  = ImVec4(kCrimson.x, kCrimson.y, kCrimson.z, 0.16f);
            hoverBg = ImVec4(kCrimson.x, kCrimson.y, kCrimson.z, 0.26f);
            pressBg = ImVec4(kCrimson.x, kCrimson.y, kCrimson.z, 0.34f);
            textCol = ImVec4(0.98f, 0.90f, 0.90f, 1.00f);
            break;
        case ButtonStyle::Danger:
            baseBg  = ImVec4(0.710f, 0.173f, 0.165f, 1.00f);
            hoverBg = ImVec4(0.835f, 0.220f, 0.208f, 1.00f);
            pressBg = ImVec4(0.560f, 0.133f, 0.125f, 1.00f);
            useGradient = true;
            break;
        case ButtonStyle::SuccessSoft:
            baseBg  = ImVec4(kGreen.x, kGreen.y, kGreen.z, 0.14f);
            hoverBg = ImVec4(kGreen.x, kGreen.y, kGreen.z, 0.24f);
            pressBg = ImVec4(kGreen.x, kGreen.y, kGreen.z, 0.32f);
            textCol = kGreenSoftText;
            break;
        case ButtonStyle::Ghost:
            baseBg  = ImVec4(1.0f, 1.0f, 1.0f, 0.00f);
            hoverBg = ImVec4(1.0f, 1.0f, 1.0f, 0.07f);
            pressBg = ImVec4(1.0f, 1.0f, 1.0f, 0.12f);
            textCol = LerpCol(kTextMuted, kTextPrimary, hT);
            break;
        case ButtonStyle::Neutral:
        default:
            baseBg  = ImVec4(0.114f, 0.137f, 0.184f, 1.00f); // #1D232F
            hoverBg = ImVec4(0.153f, 0.184f, 0.247f, 1.00f); // #272F3F
            pressBg = ImVec4(0.184f, 0.220f, 0.294f, 1.00f);
            break;
        }

        ImVec4 bg = LerpCol(LerpCol(baseBg, hoverBg, hT), pressBg, pT);
        ImDrawList* const dl = ImGui::GetWindowDrawList();

        if (bg.w > 0.001f)
        {
            dl->AddRectFilled(pos, maxPos, ToU32(bg, alpha), rounding);
            if (useGradient)
            {
                // Subtle top highlight sheen for primary CTAs
                dl->AddRectFilledMultiColor(
                    ImVec2(pos.x + 1.0f, pos.y + 1.0f),
                    ImVec2(maxPos.x - 1.0f, pos.y + size.y * 0.45f),
                    ToU32(ImVec4(1.0f, 1.0f, 1.0f, 0.10f), alpha),
                    ToU32(ImVec4(1.0f, 1.0f, 1.0f, 0.10f), alpha),
                    ToU32(ImVec4(1.0f, 1.0f, 1.0f, 0.00f), alpha),
                    ToU32(ImVec4(1.0f, 1.0f, 1.0f, 0.00f), alpha));
            }
        }

        DrawTextCentered(dl, pos, maxPos, ToU32(textCol, alpha), label, textEnd);
        return clicked;
    }

    bool CloseButton(const char* id, float size, float alpha)
    {
        const ImVec2 pos = ImGui::GetCursorScreenPos();
        const ImVec2 maxPos(pos.x + size, pos.y + size);
        const bool clicked = ImGui::InvisibleButton(id, ImVec2(size, size));
        const ImGuiID wid = ImGui::GetItemID();
        const float hT = AnimFloat(wid, ImGui::IsItemHovered() ? 1.0f : 0.0f, 18.0f);

        ImDrawList* const dl = ImGui::GetWindowDrawList();
        if (hT > 0.01f)
        {
            dl->AddRectFilled(pos, maxPos, ToU32(ImVec4(kCrimson.x, kCrimson.y, kCrimson.z, 0.22f * hT), alpha), 6.0f);
        }

        const ImVec4 xCol = LerpCol(kTextMuted, ImVec4(1.0f, 0.95f, 0.95f, 1.0f), hT);
        const ImVec2 center((pos.x + maxPos.x) * 0.5f, (pos.y + maxPos.y) * 0.5f);
        const float r = 4.2f;
        const ImU32 ucol = ToU32(xCol, alpha);
        dl->AddLine(ImVec2(center.x - r, center.y - r), ImVec2(center.x + r, center.y + r), ucol, 1.5f);
        dl->AddLine(ImVec2(center.x + r, center.y - r), ImVec2(center.x - r, center.y + r), ucol, 1.5f);
        return clicked;
    }

    void HandleWindowHeaderDrag(const ImVec2& headerMin, const ImVec2& headerMax, bool anyHeaderItemHovered)
    {
        ImGuiWindow* const win = ImGui::GetCurrentWindow();
        if (!win)
            return;

        const ImGuiID dragId = win->ID ^ 0xD4A6001u;
        bool& dragging = s_dragState[dragId];

        const bool inHeader = ImGui::IsMouseHoveringRect(headerMin, headerMax, false);
        if (inHeader && !anyHeaderItemHovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left) && !ImGui::IsAnyItemActive())
        {
            dragging = true;
        }

        if (dragging)
        {
            if (ImGui::IsMouseDown(ImGuiMouseButton_Left))
            {
                const ImVec2 delta = ImGui::GetIO().MouseDelta;
                if (delta.x != 0.0f || delta.y != 0.0f)
                {
                    ImGui::SetWindowPos(win, ImVec2(win->Pos.x + delta.x, win->Pos.y + delta.y), ImGuiCond_Always);
                }
            }
            else
            {
                dragging = false;
            }
        }
    }

    bool TabStrip(const char* id, const char* const* labels, int count, int* activeIdx, float height, float alpha, int greenDotIdx)
    {
        if (count <= 0)
            return false;

        if (*activeIdx < 0 || *activeIdx >= count)
            *activeIdx = 0;

        ImGui::PushID(id);
        ImDrawList* const dl = ImGui::GetWindowDrawList();
        const ImGuiID stripId = ImGui::GetID("##TabStripSlide");

        float targetX = 0.0f;
        float targetW = 0.0f;
        float stripY = ImGui::GetCursorScreenPos().y;
        bool changed = false;

        for (int i = 0; i < count; ++i)
        {
            if (i > 0) ImGui::SameLine(0.0f, 4.0f);

            const char* textEnd = FindDisplayEnd(labels[i]);
            const ImVec2 textSz = ImGui::CalcTextSize(labels[i], textEnd, false);
            const bool hasDot = (i == greenDotIdx);
            const float dotExtra = hasDot ? 14.0f : 0.0f;
            const float tabW = textSz.x + 26.0f + dotExtra;

            const ImVec2 pos = ImGui::GetCursorScreenPos();
            const ImVec2 maxPos(pos.x + tabW, pos.y + height);

            char btnId[32];
            V_snprintf(btnId, sizeof(btnId), "##Tab_%d", i);
            if (ImGui::InvisibleButton(btnId, ImVec2(tabW, height)))
            {
                if (*activeIdx != i)
                {
                    *activeIdx = i;
                    changed = true;
                }
            }

            const bool isActive = (*activeIdx == i);
            const float hT = AnimFloat(ImGui::GetItemID(), ImGui::IsItemHovered() ? 1.0f : 0.0f, 16.0f);

            if (isActive)
            {
                targetX = pos.x + 8.0f;
                targetW = tabW - 16.0f;
                stripY = maxPos.y;
            }

            if (hT > 0.01f && !isActive)
            {
                dl->AddRectFilled(
                    ImVec2(pos.x + 2.0f, pos.y + 6.0f),
                    ImVec2(maxPos.x - 2.0f, maxPos.y - 6.0f),
                    ToU32(ImVec4(1.0f, 1.0f, 1.0f, 0.05f * hT), alpha), 6.0f);
            }

            const ImVec4 col = isActive ? kTextPrimary : LerpCol(kTextMuted, kTextPrimary, hT);
            const float contentStartX = pos.x + (tabW - (textSz.x + dotExtra)) * 0.5f;
            const float textY = floorf(pos.y + (height - textSz.y) * 0.5f);

            if (hasDot)
            {
                const float dotCx = contentStartX + 4.0f;
                const float dotCy = pos.y + height * 0.5f;
                dl->AddCircleFilled(ImVec2(dotCx, dotCy), 6.5f, ToU32(ImVec4(kGreen.x, kGreen.y, kGreen.z, 0.22f), alpha));
                dl->AddCircleFilled(ImVec2(dotCx, dotCy), 3.5f, ToU32(kGreen, alpha));
            }

            dl->AddText(ImVec2(floorf(contentStartX + dotExtra), textY), ToU32(col, alpha), labels[i], textEnd);
        }

        // Smooth sliding crimson bottom indicator bar
        const float curX = AnimFloat(stripId ^ 0x11u, targetX, 18.0f);
        const float curW = AnimFloat(stripId ^ 0x22u, targetW, 18.0f);
        if (curW > 2.0f)
        {
            dl->AddRectFilled(
                ImVec2(curX, stripY - 2.5f),
                ImVec2(curX + curW, stripY),
                ToU32(kCrimson, alpha), 1.5f);
        }

        ImGui::PopID();
        return changed;
    }

    bool SegmentedControl(const char* id, const char* const* labels, int count, int* currentIdx, float width, float height, float alpha, bool solidCrimson)
    {
        if (count <= 0)
            return false;

        if (*currentIdx < 0 || *currentIdx >= count)
            *currentIdx = 0;

        if (width <= 0.0f)
            width = ImGui::GetContentRegionAvail().x;

        ImGui::PushID(id);
        const ImVec2 pos = ImGui::GetCursorScreenPos();
        const ImVec2 maxPos(pos.x + width, pos.y + height);
        ImDrawList* const dl = ImGui::GetWindowDrawList();

        // Single recessed track (no borders between items!)
        dl->AddRectFilled(pos, maxPos, ToU32(kRecessedBg, alpha), 7.0f);

        constexpr float inset = 3.0f;
        const float innerW = width - inset * 2.0f;
        const float segW = innerW / static_cast<float>(count);

        // Smooth sliding active pill
        const ImGuiID slideId = ImGui::GetID("##SegSlide");
        const float targetIdx = static_cast<float>(*currentIdx);
        const float animIdx = AnimFloat(slideId, targetIdx, 18.0f);

        const ImVec2 pillMin(pos.x + inset + animIdx * segW, pos.y + inset);
        const ImVec2 pillMax(pillMin.x + segW, maxPos.y - inset);
        const ImVec4 pillCol = solidCrimson
            ? kCrimson
            : ImVec4(kCrimson.x, kCrimson.y, kCrimson.z, 0.22f);
        dl->AddRectFilled(pillMin, pillMax, ToU32(pillCol, alpha), 5.0f);

        bool changed = false;
        for (int i = 0; i < count; ++i)
        {
            const ImVec2 sMin(pos.x + inset + i * segW, pos.y + inset);
            const ImVec2 sMax(sMin.x + segW, maxPos.y - inset);
            ImGui::SetCursorScreenPos(sMin);

            char itemId[32];
            V_snprintf(itemId, sizeof(itemId), "##Seg_%d", i);
            if (ImGui::InvisibleButton(itemId, ImVec2(segW, height - inset * 2.0f)))
            {
                if (*currentIdx != i)
                {
                    *currentIdx = i;
                    changed = true;
                }
            }

            const bool selected = (*currentIdx == i);
            const float hT = AnimFloat(ImGui::GetItemID(), ImGui::IsItemHovered() ? 1.0f : 0.0f, 16.0f);

            if (!selected && hT > 0.01f)
            {
                dl->AddRectFilled(sMin, sMax, ToU32(ImVec4(1.0f, 1.0f, 1.0f, 0.05f * hT), alpha), 5.0f);
            }

            const ImVec4 tCol = selected ? kTextPrimary : LerpCol(kTextMuted, kTextPrimary, hT);
            const char* textEnd = FindDisplayEnd(labels[i]);
            DrawTextCentered(dl, sMin, sMax, ToU32(tCol, alpha), labels[i], textEnd);
        }

        // Advance cursor as a single (width x height) block so SameLine() aligns properly
        ImGui::SetCursorScreenPos(pos);
        ImGui::Dummy(ImVec2(width, height));
        ImGui::PopID();
        return changed;
    }

    static bool SliderCore(const char* id, float* normVal, float width, float alpha)
    {
        if (width <= 0.0f)
            width = ImGui::GetContentRegionAvail().x;

        constexpr float hitH = 22.0f;
        constexpr float trackH = 5.0f;
        const ImVec2 pos = ImGui::GetCursorScreenPos();
        const ImVec2 maxPos(pos.x + width, pos.y + hitH);

        ImGui::InvisibleButton(id, ImVec2(width, hitH));
        const ImGuiID wid = ImGui::GetItemID();
        const bool hovered = ImGui::IsItemHovered();
        const bool active = ImGui::IsItemActive();

        bool changed = false;
        const float padX = 8.0f;
        const float trackX0 = pos.x + padX;
        const float trackX1 = maxPos.x - padX;
        const float trackLen = ImMax(1.0f, trackX1 - trackX0);

        if (active)
        {
            const float mx = ImGui::GetIO().MousePos.x;
            const float next = ImClamp((mx - trackX0) / trackLen, 0.0f, 1.0f);
            if (fabsf(next - *normVal) > 0.0001f)
            {
                *normVal = next;
                changed = true;
            }
        }

        const float focusT = AnimFloat(wid, (hovered || active) ? 1.0f : 0.0f, 18.0f);
        const float midY = pos.y + hitH * 0.5f;
        const float knobX = trackX0 + (*normVal) * trackLen;

        ImDrawList* const dl = ImGui::GetWindowDrawList();

        // Recessed track
        dl->AddRectFilled(
            ImVec2(trackX0, midY - trackH * 0.5f),
            ImVec2(trackX1, midY + trackH * 0.5f),
            ToU32(ImVec4(0.145f, 0.173f, 0.224f, 1.00f), alpha), trackH * 0.5f);

        // Filled crimson progress bar
        if (knobX > trackX0 + 1.0f)
        {
            dl->AddRectFilled(
                ImVec2(trackX0, midY - trackH * 0.5f),
                ImVec2(knobX, midY + trackH * 0.5f),
                ToU32(kCrimson, alpha), trackH * 0.5f);
        }

        // Animated soft halo on hover/drag
        if (focusT > 0.01f)
        {
            dl->AddCircleFilled(ImVec2(knobX, midY), 7.5f + 4.5f * focusT,
                ToU32(ImVec4(kCrimson.x, kCrimson.y, kCrimson.z, 0.24f * focusT), alpha));
        }

        // Crisp circular knob (crimson ring + bright inner core)
        const float knobR = 6.2f + 0.8f * focusT;
        dl->AddCircleFilled(ImVec2(knobX, midY), knobR, ToU32(kCrimson, alpha));
        dl->AddCircleFilled(ImVec2(knobX, midY), knobR - 2.3f, ToU32(kTextPrimary, alpha));

        return changed;
    }

    bool SliderInt(const char* id, int* v, int vMin, int vMax, float width, float alpha)
    {
        const float range = static_cast<float>(ImMax(1, vMax - vMin));
        float norm = ImClamp(static_cast<float>(*v - vMin) / range, 0.0f, 1.0f);
        if (SliderCore(id, &norm, width, alpha))
        {
            const int next = vMin + static_cast<int>(roundf(norm * range));
            if (next != *v)
            {
                *v = next;
                return true;
            }
        }
        return false;
    }

    bool SliderFloat(const char* id, float* v, float vMin, float vMax, float width, float alpha)
    {
        const float range = ImMax(0.0001f, vMax - vMin);
        float norm = ImClamp((*v - vMin) / range, 0.0f, 1.0f);
        if (SliderCore(id, &norm, width, alpha))
        {
            const float next = vMin + norm * range;
            if (fabsf(next - *v) > 0.0001f)
            {
                *v = next;
                return true;
            }
        }
        return false;
    }

    bool ToggleSwitchRow(const char* id, const char* label, const char* sublabel, bool* value, float alpha)
    {
        const float w = ImGui::GetContentRegionAvail().x;
        constexpr float h = 38.0f;
        const ImVec2 pos = ImGui::GetCursorScreenPos();
        const ImVec2 maxPos(pos.x + w, pos.y + h);

        bool changed = false;
        if (ImGui::InvisibleButton(id, ImVec2(w, h)))
        {
            *value = !(*value);
            changed = true;
        }

        const ImGuiID wid = ImGui::GetItemID();
        const float hT = AnimFloat(wid, ImGui::IsItemHovered() ? 1.0f : 0.0f, 16.0f);
        const float onT = AnimFloat(wid ^ 0x5017C4u, *value ? 1.0f : 0.0f, 16.0f);

        ImDrawList* const dl = ImGui::GetWindowDrawList();
        const ImVec4 rowBg = LerpCol(kRecessedBg, kRecessedHover, hT);
        dl->AddRectFilled(pos, maxPos, ToU32(rowBg, alpha), 7.0f);

        const ImVec2 lblSz = ImGui::CalcTextSize(label);
        const float textY = floorf(pos.y + (h - lblSz.y) * 0.5f);
        dl->AddText(ImVec2(pos.x + 12.0f, textY), ToU32(kTextPrimary, alpha), label);

        if (sublabel && sublabel[0])
        {
            dl->AddText(ImVec2(pos.x + 12.0f + lblSz.x + 6.0f, textY), ToU32(kTextDim, alpha), sublabel);
        }

        // Smoothly animated 36x20 pill toggle (zero border)
        constexpr float swW = 36.0f;
        constexpr float swH = 20.0f;
        const ImVec2 swMin(maxPos.x - swW - 12.0f, pos.y + (h - swH) * 0.5f);
        const ImVec2 swMax(swMin.x + swW, swMin.y + swH);

        const ImVec4 trackOff(0.145f, 0.173f, 0.224f, 1.00f);
        const ImVec4 trackOn(kCrimson.x, kCrimson.y, kCrimson.z, 0.88f);
        dl->AddRectFilled(swMin, swMax, ToU32(LerpCol(trackOff, trackOn, onT), alpha), swH * 0.5f);

        const float knobR = 7.0f;
        const float xOff = swMin.x + 3.0f + knobR;
        const float xOn  = swMax.x - 3.0f - knobR;
        const float knobX = xOff + (xOn - xOff) * onT;
        const float knobY = swMin.y + swH * 0.5f;
        const ImVec4 knobCol = LerpCol(ImVec4(0.68f, 0.72f, 0.79f, 1.0f), ImVec4(1.0f, 1.0f, 1.0f, 1.0f), onT);
        dl->AddCircleFilled(ImVec2(knobX, knobY), knobR, ToU32(knobCol, alpha));

        return changed;
    }

    bool BeginCombo(const char* id, const char* previewValue, float width, float alpha)
    {
        if (width <= 0.0f)
            width = ImGui::GetContentRegionAvail().x;

        constexpr float h = 32.0f;
        const ImVec2 pos = ImGui::GetCursorScreenPos();
        const ImVec2 maxPos(pos.x + width, pos.y + h);

        char popupId[96];
        V_snprintf(popupId, sizeof(popupId), "%s_popup", id);

        const bool clicked = ImGui::InvisibleButton(id, ImVec2(width, h));
        const ImGuiID wid = ImGui::GetItemID();
        const bool popupOpen = ImGui::IsPopupOpen(popupId);
        const float hT = AnimFloat(wid, (ImGui::IsItemHovered() || popupOpen) ? 1.0f : 0.0f, 16.0f);

        if (clicked)
            ImGui::OpenPopup(popupId);

        ImDrawList* const dl = ImGui::GetWindowDrawList();
        const ImVec4 bg = LerpCol(kRecessedBg, kRecessedHover, hT);
        dl->AddRectFilled(pos, maxPos, ToU32(bg, alpha), 6.0f);
        DrawFocusUnderline(dl, pos, maxPos, wid, popupOpen, alpha);

        // Clipped preview text
        const float textPadX = 11.0f;
        const float rightZone = 26.0f;
        const ImVec2 textSz = ImGui::CalcTextSize(previewValue);
        const ImVec2 textPos(pos.x + textPadX, floorf(pos.y + (h - textSz.y) * 0.5f));
        dl->PushClipRect(ImVec2(pos.x + textPadX, pos.y), ImVec2(maxPos.x - rightZone, maxPos.y), true);
        dl->AddText(textPos, ToU32(kTextPrimary, alpha), previewValue);
        dl->PopClipRect();

        // Thin clean Codicon chevron (no ugly ImGui arrow box!)
        const char* chev = popupOpen ? ICON_CI_CHEVRON_UP : ICON_CI_CHEVRON_DOWN;
        const ImVec2 chevSz = ImGui::CalcTextSize(chev);
        dl->AddText(
            ImVec2(maxPos.x - chevSz.x - 10.0f, floorf(pos.y + (h - chevSz.y) * 0.5f)),
            ToU32(LerpCol(kTextDim, kTextPrimary, hT), alpha), chev);

        ImGui::SetNextWindowPos(ImVec2(pos.x, maxPos.y + 4.0f));
        ImGui::SetNextWindowSizeConstraints(ImVec2(width, 0.0f), ImVec2(ImMax(width, 280.0f), 260.0f));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(6.0f, 6.0f));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 8.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_PopupBorderSize, 0.0f);
        ImGui::PushStyleColor(ImGuiCol_PopupBg, ToU32(kPopupBg, alpha));

        const bool open = ImGui::BeginPopup(popupId);
        if (!open)
        {
            ImGui::PopStyleColor(1);
            ImGui::PopStyleVar(3);
        }
        return open;
    }

    bool ComboItem(const char* label, bool selected, float alpha)
    {
        const float w = ImGui::GetContentRegionAvail().x;
        constexpr float h = 28.0f;
        const ImVec2 pos = ImGui::GetCursorScreenPos();
        const ImVec2 maxPos(pos.x + w, pos.y + h);

        const bool clicked = ImGui::InvisibleButton(label, ImVec2(w, h));
        const bool hovered = ImGui::IsItemHovered();
        const float hT = AnimFloat(ImGui::GetItemID(), hovered ? 1.0f : 0.0f, 18.0f);

        ImDrawList* const dl = ImGui::GetWindowDrawList();
        if (selected)
        {
            dl->AddRectFilled(pos, maxPos, ToU32(ImVec4(kCrimson.x, kCrimson.y, kCrimson.z, 0.18f), alpha), 5.0f);
            dl->AddCircleFilled(ImVec2(pos.x + 10.0f, pos.y + h * 0.5f), 3.0f, ToU32(kCrimson, alpha));
        }
        else if (hT > 0.01f)
        {
            dl->AddRectFilled(pos, maxPos, ToU32(ImVec4(1.0f, 1.0f, 1.0f, 0.06f * hT), alpha), 5.0f);
        }

        const char* textEnd = FindDisplayEnd(label);
        const ImVec2 textSz = ImGui::CalcTextSize(label, textEnd, false);
        const ImVec4 tCol = selected ? kTextPrimary : LerpCol(kTextMuted, kTextPrimary, hT);
        dl->AddText(ImVec2(pos.x + 20.0f, floorf(pos.y + (h - textSz.y) * 0.5f)), ToU32(tCol, alpha), label, textEnd);

        if (clicked)
            ImGui::CloseCurrentPopup();
        return clicked;
    }

    void EndCombo()
    {
        ImGui::EndPopup();
        ImGui::PopStyleColor(1);
        ImGui::PopStyleVar(3);
    }

    bool InputTextWithHint(const char* id, const char* hint, char* buf, size_t bufSize, float width, float alpha, ImGuiInputTextFlags flags)
    {
        ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 6.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(11.0f, 7.0f));
        ImGui::PushStyleColor(ImGuiCol_FrameBg, kRecessedBg);
        ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, kRecessedHover);
        ImGui::PushStyleColor(ImGuiCol_FrameBgActive, kRecessedHover);

        ImGui::SetNextItemWidth(width);
        const bool res = ImGui::InputTextWithHint(id, hint, buf, bufSize, flags);
        DrawFocusUnderline(ImGui::GetWindowDrawList(), ImGui::GetItemRectMin(), ImGui::GetItemRectMax(), ImGui::GetItemID(), ImGui::IsItemActive(), alpha);

        ImGui::PopStyleColor(3);
        ImGui::PopStyleVar(3);
        return res;
    }

    bool InputTextWithHint(const char* id, const char* hint, std::string* str, float width, float alpha, ImGuiInputTextFlags flags)
    {
        ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 6.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(11.0f, 7.0f));
        ImGui::PushStyleColor(ImGuiCol_FrameBg, kRecessedBg);
        ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, kRecessedHover);
        ImGui::PushStyleColor(ImGuiCol_FrameBgActive, kRecessedHover);

        ImGui::SetNextItemWidth(width);
        const bool res = ImGui::InputTextWithHint(id, hint, str, flags);
        DrawFocusUnderline(ImGui::GetWindowDrawList(), ImGui::GetItemRectMin(), ImGui::GetItemRectMax(), ImGui::GetItemID(), ImGui::IsItemActive(), alpha);

        ImGui::PopStyleColor(3);
        ImGui::PopStyleVar(3);
        return res;
    }

    void DrawCapacityBar(const ImVec2& pos, float width, float height, int cur, int maxVal, float alpha)
    {
        const float frac = (maxVal > 0) ? ImClamp(static_cast<float>(cur) / static_cast<float>(maxVal), 0.0f, 1.0f) : 0.0f;
        const bool isFull = (maxVal > 0 && cur >= maxVal);
        ImDrawList* const dl = ImGui::GetWindowDrawList();

        dl->AddRectFilled(pos, ImVec2(pos.x + width, pos.y + height),
            ToU32(ImVec4(1.0f, 1.0f, 1.0f, 0.08f), alpha), height * 0.5f);
        if (frac > 0.0f)
        {
            const ImVec4 fill = isFull ? ImVec4(0.941f, 0.267f, 0.220f, 1.0f) : kCrimson;
            dl->AddRectFilled(pos, ImVec2(pos.x + ImMax(height, width * frac), pos.y + height),
                ToU32(fill, alpha), height * 0.5f);
        }
    }

    bool BeginCard(const char* id, const ImVec2& size, float alpha, ImVec2 padding, ImVec4 bg)
    {
        ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(bg.x, bg.y, bg.z, bg.w * alpha));
        ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 8.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_ChildBorderSize, 0.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, padding);
        return ImGui::BeginChild(id, size, ImGuiChildFlags_AlwaysUseWindowPadding, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    }

    void EndCard()
    {
        ImGui::EndChild();
        ImGui::PopStyleVar(3);
        ImGui::PopStyleColor(1);
    }
}
#endif // !DEDICATED
