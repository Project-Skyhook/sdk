/******************************************************************************
-------------------------------------------------------------------------------
File   : IConsole.cpp
Date   : 15:06:2021
Author : Kawe Mazidjatari
Purpose: Implements the in-game console front-end
-------------------------------------------------------------------------------
History:
- 15:06:2021 | 14:56 : Created by Kawe Mazidjatari
- 07:08:2021 | 15:22 : Multi-thread 'CommandExecute' operations to prevent deadlock in render thread
- 07:08:2021 | 15:25 : Fix a race condition that occurred when detaching the 'CommandExecute' thread

******************************************************************************/

#include "core/stdafx.h"
#include "core/init.h"
#include "core/resource.h"
#include "tier0/frametask.h"
#include "tier0/commandline.h"
#include "windows/id3dx.h"
#include "windows/console.h"
#include "windows/resource.h"
#include "engine/cmd.h"
#include "gameui/IConsole.h"
#include "gameui/IBrowser.h"
#include "gameui/skyhook_ui.h"
#include "imgui_system.h"
#include "imgui/misc/fonts/codicons.h"

//-----------------------------------------------------------------------------
// Console variables
//-----------------------------------------------------------------------------
static ConVar con_max_lines("con_max_lines", "1024", FCVAR_DEVELOPMENTONLY | FCVAR_ACCESSIBLE_FROM_THREADS, "Maximum number of lines in the console before cleanup starts", true, 1.f, false, 0.f);
static ConVar con_max_history("con_max_history", "512", FCVAR_DEVELOPMENTONLY, "Maximum number of command submission items before history cleanup starts", true, 0.f, false, 0.f);
static ConVar con_max_suggest("con_max_suggest", "128", FCVAR_DEVELOPMENTONLY, "Maximum number of suggestions the autocomplete panel can hold for the console", true, 0.f, false, 0.f);

static ConVar con_suggest_helptext("con_suggest_helptext", "1", FCVAR_RELEASE, "Show CommandBase help text in autocomplete panel");
static ConVar con_suggest_textures("con_suggest_textures", "1", FCVAR_RELEASE, "Show help textures in autocomplete panel");

static ConVar con_suggest_panel_width("con_suggest_panel_width", "0.0f", FCVAR_RELEASE, "The maximum width of the console's autocomplete panel", true, 0.f, false, 0.f);
static ConVar con_suggest_panel_height("con_suggest_panel_height", "258.0f", FCVAR_RELEASE, "The maximum height of the console's autocomplete panel", true, 0.f, false, 0.f);

static ConVar con_suggest_scroll_snap_adjust_min("con_suggest_scroll_snap_adjust_min", "2.0f", FCVAR_RELEASE, "The adjustment value subtracted from the item's min bounds to correct scroll snapping in the autocomplete panel");
static ConVar con_suggest_scroll_snap_adjust_max("con_suggest_scroll_snap_adjust_max", "1.0f", FCVAR_RELEASE, "The adjustment value subtracted from the item's max bounds to correct scroll snapping in the autocomplete panel");

//-----------------------------------------------------------------------------
// Console commands
//-----------------------------------------------------------------------------
static ConCommand toggleconsole("toggleconsole", CConsole::ToggleConsole_f, "Show/hide the developer console.", FCVAR_CLIENTDLL | FCVAR_RELEASE);

static ConCommand con_history("con_history", CConsole::LogHistory_f, "Shows the developer console submission history", FCVAR_CLIENTDLL | FCVAR_RELEASE);
static ConCommand con_removeline("con_removeline", CConsole::RemoveLine_f, "Removes a range of lines from the developer console", FCVAR_CLIENTDLL | FCVAR_RELEASE);
static ConCommand con_clearlines("con_clearlines", CConsole::ClearLines_f, "Clears all lines from the developer console", FCVAR_CLIENTDLL | FCVAR_RELEASE);
static ConCommand con_clearhistory("con_clearhistory", CConsole::ClearHistory_f, "Clears all submissions from the developer console history", FCVAR_CLIENTDLL | FCVAR_RELEASE);

//-----------------------------------------------------------------------------
// Purpose: 
//-----------------------------------------------------------------------------
CConsole::CConsole(void) 
    : m_loggerLabel("LoggingRegion")
    , m_historyPos(ConAutoCompletePos_e::kPark)
    , m_suggestPos(ConAutoCompletePos_e::kPark)
    , m_scrollBackAmount(0)
    , m_selectBackAmount(0)
    , m_selectedSuggestionTextLen(0)
    , m_lastFrameScrollPos(0.f, 0.f)
    , m_inputTextBufModified(false)
    , m_canAutoComplete(false)
    , m_autoCompleteActive(false)
    , m_autoCompletePosMoved(false)
{
    m_surfaceLabel = ICON_CI_TERMINAL "  Console###Console";

    memset(m_inputTextBuf, '\0', sizeof(m_inputTextBuf));
    snprintf(m_summaryTextBuf, sizeof(m_summaryTextBuf), "%zu history items", m_vecHistory.size());
}

//-----------------------------------------------------------------------------
// Purpose: 
//-----------------------------------------------------------------------------
CConsole::~CConsole(void)
{
    Shutdown();
}

//-----------------------------------------------------------------------------
// Purpose: game console initialization
// Output : true on success, false otherwise
//-----------------------------------------------------------------------------
bool CConsole::Init(void)
{
    SetStyleVar();
    return LoadFlagIcons();
}

//-----------------------------------------------------------------------------
// Purpose: game console shutdown
//-----------------------------------------------------------------------------
void CConsole::Shutdown(void)
{
    for (MODULERESOURCE& flagIcon : m_vecFlagIcons)
    {
        if (flagIcon.m_idIcon)
        {
            flagIcon.m_idIcon->Release();
        }
    }
}

//-----------------------------------------------------------------------------
// Purpose: game console main render loop
//-----------------------------------------------------------------------------
void CConsole::RunFrame(void)
{
    // Uncomment these when adjusting the theme or layout.
    {
        //ImGui::ShowStyleEditor();
        //ImGui::ShowDemoWindow();
    }

    /**************************
     * BASE PANEL SETUP       *
     **************************/
    if (!m_initialized)
    {
        Init();
        m_initialized = true;
    }

    Animate();

    int baseWindowStyleVars = 0;
    ImVec2 minBaseWindowRect;

    if (m_surfaceStyle == ImGuiStyle_t::LEGACY)
    {
        minBaseWindowRect = ImVec2(619.f, 530.f);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2{ 6.f, 6.f }); baseWindowStyleVars++;
    }
    else
    {
        minBaseWindowRect = ImVec2(640.f, 380.f);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2{ 0.f, 0.f }); baseWindowStyleVars++;
    }

    ImGui::PushStyleVar(ImGuiStyleVar_Alpha, m_fadeAlpha);                     baseWindowStyleVars++;
    ImGui::PushStyleVar(ImGuiStyleVar_WindowMinSize, minBaseWindowRect);       baseWindowStyleVars++;

    const bool drawn = DrawSurface();
    ImGui::PopStyleVar(baseWindowStyleVars);

    // If we didn't draw the console, don't draw the suggest panel
    if (!drawn)
        return;

    /**************************
     * SUGGESTION PANEL SETUP *
     **************************/
    if (RunAutoComplete())
    {
        ImGui::SetNextWindowPos(m_autoCompleteWindowPos);
        ImGui::SetNextWindowSize(m_autoCompleteWindowRect);

        int autoCompleteStyleVars = 0;

        ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 1.0f);          autoCompleteStyleVars++;
        ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 2.0f);            autoCompleteStyleVars++;
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(4.f, 4.f)); autoCompleteStyleVars++;
        ImGui::PushStyleVar(ImGuiStyleVar_Alpha, m_fadeAlpha);              autoCompleteStyleVars++;
        ImGui::PushStyleColor(ImGuiCol_WindowBg, SkyhookUI::kCardBg);
        ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(1.0f, 1.0f, 1.0f, 0.08f));

        DrawAutoCompletePanel();

        ImGui::PopStyleColor(2);
        ImGui::PopStyleVar(autoCompleteStyleVars);
    }
}

//-----------------------------------------------------------------------------
// Purpose: draws the console's main surface (minimal Source 2 / s&box layout)
// Output : true if a frame has been drawn, false otherwise
//-----------------------------------------------------------------------------
bool CConsole::DrawSurface(void)
{
    if (!IsVisible())
        return false;

    const ImGuiWindowFlags winFlags =
        ImGuiWindowFlags_NoTitleBar |
        ImGuiWindowFlags_NoScrollbar |
        ImGuiWindowFlags_NoScrollWithMouse;

    ImGui::PushStyleColor(ImGuiCol_WindowBg, SkyhookUI::kWindowBg);
    const bool opened = ImGui::Begin(m_surfaceLabel, &m_activated, winFlags, &ResetInput);
    ImGui::PopStyleColor(1);

    if (!opened)
    {
        ImGui::End();
        return false;
    }

    SetRect(1140.f, 560.f, 60.f, 44.f);
    m_mainWindow = ImGui::GetCurrentWindow();

    const bool isLegacyStyle = (m_surfaceStyle == ImGuiStyle_t::LEGACY);
    ImFont* const monoFont = ImguiSystem()->GetMonoFont();
    const ImVec2 fontSize = monoFont->CalcTextSizeA(monoFont->LegacySize > 0.f ? monoFont->LegacySize : ImGui::GetFontSize(), FLT_MAX, -1.0f, "#", nullptr, nullptr);

    int errorCount = 0;
    int warningCount = 0;
    int infoCount = 0;
    {
        AUTO_LOCK(m_colorTextLoggerMutex);
        m_colorTextLogger.GetSeverityCounts(errorCount, warningCount, infoCount);
    }

    constexpr float kTopBarH = 38.0f;
    constexpr float kPromptBarH = 38.0f;
    const float winRounding = ImGui::GetStyle().WindowRounding;

    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0.0f, 0.0f));

    ///////////////////////////////////////////////////////////////////////
    // 1. Sleek Single-Row Unified Top Bar (Title + Filters + Actions + Close)
    ///////////////////////////////////////////////////////////////////////
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(12.0f, 6.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_ChildBorderSize, 0.0f);
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));

    if (ImGui::BeginChild("##ConsoleTopBar", ImVec2(0.0f, kTopBarH), ImGuiChildFlags_AlwaysUseWindowPadding,
        ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse))
    {
        const ImVec2 barMin = ImGui::GetWindowPos();
        const float barW = ImGui::GetWindowWidth();
        const ImVec2 barMax(barMin.x + barW, barMin.y + kTopBarH);
        ImDrawList* const dl = ImGui::GetWindowDrawList();

        // Sleek matte top surface + crisp 1px bottom hairline separating log viewport
        dl->AddRectFilled(barMin, barMax, SkyhookUI::ToU32(SkyhookUI::kToolbarBg, m_fadeAlpha), winRounding, ImDrawFlags_RoundCornersTop);
        dl->AddLine(ImVec2(barMin.x, barMax.y - 1.0f), ImVec2(barMax.x, barMax.y - 1.0f),
            SkyhookUI::ToU32(ImVec4(1.0f, 1.0f, 1.0f, 0.07f), m_fadeAlpha), 1.0f);

        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(6.0f, 0.0f));

        if (ImGui::BeginPopup("Options##Console_DrawSurface"))
        {
            DrawOptionsPanel();
        }

        bool anyHovered = false;
        constexpr float ctrlH = 26.0f;
        const float barMidY = barMin.y + kTopBarH * 0.5f;

        // Compact understated title (doubles as window drag handle)
        ImGui::PushFont(ImguiSystem()->GetBoldFont());
        const char* titleTxt = "CONSOLE";
        const ImVec2 titleSz = ImGui::CalcTextSize(titleTxt);
        dl->AddText(ImVec2(barMin.x + 12.0f, floorf(barMidY - titleSz.y * 0.5f)),
            SkyhookUI::ToU32(SkyhookUI::kTextPrimary, 0.90f * m_fadeAlpha), titleTxt);
        ImGui::PopFont();

        // Subtle vertical hairline divider after title
        const float titleSepX = barMin.x + 12.0f + titleSz.x + 10.0f;
        dl->AddLine(ImVec2(titleSepX, barMidY - 7.0f), ImVec2(titleSepX, barMidY + 7.0f),
            SkyhookUI::ToU32(ImVec4(1.0f, 1.0f, 1.0f, 0.10f), m_fadeAlpha), 1.0f);

        // Compact recessed Filter input (26px tall, flush with all top-bar controls)
        const float filterX = (titleSepX - barMin.x) + 10.0f;
        ImGui::SetCursorPos(ImVec2(filterX, 6.0f));
        ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 2.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(8.0f, 5.0f));
        ImGui::PushStyleColor(ImGuiCol_FrameBg, SkyhookUI::kRecessedBg);
        ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, SkyhookUI::kRecessedHover);
        ImGui::PushStyleColor(ImGuiCol_FrameBgActive, SkyhookUI::kRecessedHover);

        const float filterW = (barW >= 820.0f) ? 175.0f : 145.0f;
        ImGui::SetNextItemWidth(filterW);
        if (ImGui::InputTextWithHint("##ConsoleFilter", ICON_CI_SEARCH "  Filter...",
            m_colorTextLogger.GetFilter().InputBuf, IM_ARRAYSIZE(m_colorTextLogger.GetFilter().InputBuf)))
        {
            m_colorTextLogger.GetFilter().Build();
        }
        if (ImGui::IsItemHovered() || ImGui::IsItemActive())
            anyHovered = true;
        {
            const float fT = SkyhookUI::AnimFloat(ImGui::GetItemID() ^ 0x51A7F0C5u, ImGui::IsItemActive() ? 1.0f : 0.0f, 18.0f);
            if (fT > 0.01f)
            {
                const ImVec2 rMin = ImGui::GetItemRectMin();
                const ImVec2 rMax = ImGui::GetItemRectMax();
                const float midX = (rMin.x + rMax.x) * 0.5f;
                const float halfW = ((rMax.x - rMin.x) * 0.5f) * fT;
                dl->AddRectFilled(ImVec2(midX - halfW, rMax.y - 1.5f), ImVec2(midX + halfW, rMax.y),
                    SkyhookUI::ToU32(SkyhookUI::kAccent, 0.85f * fT * m_fadeAlpha), 0.0f);
            }
        }
        ImGui::PopStyleColor(3);
        ImGui::PopStyleVar(3);

        // Flat monochrome channel selector (All | Server | Client | UI | Steam)
        if (barW >= 780.0f)
        {
            ImGui::SameLine(0.0f, 8.0f);
            static const char* kChLabels[] = { "All", "Server", "Client", "UI", "Steam" };
            int curCh = static_cast<int>(m_colorTextLogger.m_ChannelFilter);
            const ImVec2 segPos = ImGui::GetCursorScreenPos();
            constexpr float segW = 246.0f;
            if (SkyhookUI::SegmentedControl("##ConsoleChSeg", kChLabels, 5, &curCh, segW, ctrlH, m_fadeAlpha, false))
            {
                m_colorTextLogger.m_ChannelFilter = static_cast<CTextLogger::ChannelFilter>(curCh);
            }
            if (ImGui::IsMouseHoveringRect(segPos, ImVec2(segPos.x + segW, segPos.y + ctrlH)))
                anyHovered = true;
        }

        // Compact inline severity toggles (dot + count only — ultra-clean, full tooltip on hover)
        if (barW >= 960.0f)
        {
            auto drawSevToggle = [&](const char* id, int count, const ImVec4& dotCol, bool& enabled, const char* tooltip)
            {
                char buf[16];
                V_snprintf(buf, sizeof(buf), "%d", count);
                const ImVec2 sz = ImGui::CalcTextSize(buf);
                const float w = sz.x + 20.0f;
                const ImVec2 pos = ImGui::GetCursorScreenPos();
                if (ImGui::InvisibleButton(id, ImVec2(w, ctrlH)))
                    enabled = !enabled;

                const bool hovered = ImGui::IsItemHovered();
                if (hovered)
                {
                    anyHovered = true;
                    ImGui::SetTooltip("%s: %d (%s)", tooltip, count, enabled ? "visible - click to hide" : "hidden - click to show");
                }

                const float hT = SkyhookUI::AnimFloat(ImGui::GetItemID(), hovered ? 1.0f : 0.0f, 16.0f);
                if (hT > 0.01f)
                    dl->AddRectFilled(pos, ImVec2(pos.x + w, pos.y + ctrlH), SkyhookUI::ToU32(ImVec4(1.0f, 1.0f, 1.0f, 0.07f * hT), m_fadeAlpha), 2.0f);

                const float dim = !enabled ? 0.30f : (count > 0 ? 1.0f : 0.55f);
                dl->AddCircleFilled(ImVec2(pos.x + 7.5f, pos.y + ctrlH * 0.5f), 2.6f, SkyhookUI::ToU32(dotCol, dim * m_fadeAlpha));
                dl->AddText(ImVec2(pos.x + 14.5f, floorf(pos.y + (ctrlH - sz.y) * 0.5f)),
                    SkyhookUI::ToU32(SkyhookUI::kTextMuted, dim * m_fadeAlpha), buf);
            };

            ImGui::SameLine(0.0f, 8.0f);
            drawSevToggle("##SevErr", errorCount, SkyhookUI::kCrimson, m_colorTextLogger.m_bShowErrors, "Errors");
            ImGui::SameLine(0.0f, 2.0f);
            drawSevToggle("##SevWarn", warningCount, SkyhookUI::kAmber, m_colorTextLogger.m_bShowWarnings, "Warnings");
            ImGui::SameLine(0.0f, 2.0f);
            drawSevToggle("##SevInfo", infoCount, SkyhookUI::kTextDim, m_colorTextLogger.m_bShowInfo, "Info logs");
        }

        // Right-aligned flat monochrome icon actions + subtle divider + Close
        constexpr int kNumIcons = 5;
        constexpr float kIconBtnW = 26.0f;
        constexpr float kIconGap = 2.0f;
        constexpr float kCloseW = 26.0f;
        constexpr float kSepPad = 13.0f; // 6px + 1px line + 6px
        const float iconsBlockW = kNumIcons * kIconBtnW + (kNumIcons - 1) * kIconGap;
        const float rightBlockW = iconsBlockW + kSepPad + kCloseW;
        const float rightStartX = barW - rightBlockW - 10.0f;

        if (rightStartX > ImGui::GetCursorPosX() + 8.0f)
            ImGui::SameLine(rightStartX);
        else
            ImGui::SameLine(0.0f, 8.0f);

        auto drawIconBtn = [&](const char* iconId, const char* tooltip, bool active = false) -> bool
        {
            const bool clicked = SkyhookUI::Button(iconId, ImVec2(kIconBtnW, ctrlH),
                active ? SkyhookUI::ButtonStyle::CrimsonSoft : SkyhookUI::ButtonStyle::Ghost, m_fadeAlpha, 2.0f);
            if (ImGui::IsItemHovered())
            {
                anyHovered = true;
                ImGui::SetTooltip("%s", tooltip);
            }
            return clicked;
        };

        if (drawIconBtn(ICON_CI_GLOBE "##Console_OpenBrowser", "Toggle Server Browser", g_Browser.IsActivated()))
            g_Browser.ToggleActive();
        ImGui::SameLine(0.0f, kIconGap);

        if (drawIconBtn(ICON_CI_COPY "##Console_Copy", "Copy all logs"))
        {
            AUTO_LOCK(m_colorTextLoggerMutex);
            m_colorTextLogger.Copy(true);
        }
        ImGui::SameLine(0.0f, kIconGap);

        if (drawIconBtn(ICON_CI_TRASH "##Console_Clear", "Clear console"))
            ClearLog();
        ImGui::SameLine(0.0f, kIconGap);

        if (drawIconBtn(ICON_CI_ARROW_DOWN "##Console_AutoScroll",
            m_colorTextLogger.m_bAutoScroll ? "Auto-scroll: ON" : "Auto-scroll: OFF",
            m_colorTextLogger.m_bAutoScroll))
        {
            m_colorTextLogger.m_bAutoScroll = !m_colorTextLogger.m_bAutoScroll;
        }
        ImGui::SameLine(0.0f, kIconGap);

        if (drawIconBtn(ICON_CI_SETTINGS_GEAR "##Console_DrawSurface", "Options & Hotkeys"))
            ImGui::OpenPopup("Options##Console_DrawSurface");

        // Subtle vertical divider before Close
        ImGui::SameLine(0.0f, 6.0f);
        const float sepScreenX = ImGui::GetCursorScreenPos().x;
        dl->AddLine(ImVec2(sepScreenX, barMidY - 7.0f), ImVec2(sepScreenX, barMidY + 7.0f),
            SkyhookUI::ToU32(ImVec4(1.0f, 1.0f, 1.0f, 0.10f), m_fadeAlpha), 1.0f);

        ImGui::SameLine(0.0f, 7.0f);
        if (SkyhookUI::CloseButton("##ConsoleClose", kCloseW, m_fadeAlpha))
            m_activated = false;
        if (ImGui::IsItemHovered())
            anyHovered = true;

        SkyhookUI::HandleWindowHeaderDrag(barMin, barMax, anyHovered);

        ImGui::PopStyleVar(1); // Inner toolbar ItemSpacing
    }
    ImGui::EndChild();
    ImGui::PopStyleColor(1);
    ImGui::PopStyleVar(3);

    ///////////////////////////////////////////////////////////////////////
    // 3. Full-Bleed CS2 Matte Charcoal Monospace Log Viewport (#212325)
    ///////////////////////////////////////////////////////////////////////
    if (!m_colorTextLogger.IsScrolledToBottom() && m_scrollBackAmount > 0)
    {
        const ImGuiID windowId = m_mainWindow->GetID(m_loggerLabel);

        char windowName[128];
        snprintf(windowName, sizeof(windowName), "%s/%s_%08X", m_mainWindow->Name, m_loggerLabel, windowId);

        ImGui::SetWindowScrollY(windowName, m_lastFrameScrollPos.y - m_scrollBackAmount * fontSize.y);
    }
    m_scrollBackAmount = 0;

    const static int colorLoggerWindowFlags =
        ImGuiWindowFlags_NoMove                    |
        ImGuiWindowFlags_HorizontalScrollbar       |
        ImGuiWindowFlags_NoNavInputs               |
        ImGuiWindowFlags_OverlayHorizontalScrollbar;

    ImGui::PushStyleVar(ImGuiStyleVar_Alpha, m_fadeAlpha);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, isLegacyStyle ? ImVec2{ 1.f, 1.f } : ImVec2{ 12.f, 8.f });
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_ChildBorderSize, 0.0f);
    ImGui::PushStyleColor(ImGuiCol_ChildBg, SkyhookUI::kWindowBg);

    ImGui::BeginChild(m_loggerLabel, ImVec2(0.0f, -kPromptBarH), ImGuiChildFlags_AlwaysUseWindowPadding, colorLoggerWindowFlags);

    ImGui::PushFont(monoFont);
    {
        AUTO_LOCK(m_colorTextLoggerMutex);
        m_colorTextLogger.Render(m_fadeAlpha);
    }
    ImGui::PopFont();

    m_lastFrameScrollPos = ImVec2(ImGui::GetScrollX(), ImGui::GetScrollY());

    ImGui::EndChild();
    ImGui::PopStyleColor(1);
    ImGui::PopStyleVar(4);

    ///////////////////////////////////////////////////////////////////////
    // 4. Sleek Recessed Command Prompt Bar (#17191B + Animated Focus Edge)
    ///////////////////////////////////////////////////////////////////////
    const static int inputTextFieldFlags =
        ImGuiInputTextFlags_EnterReturnsTrue       |
        ImGuiInputTextFlags_CallbackCompletion     |
        ImGuiInputTextFlags_CallbackHistory        |
        ImGuiInputTextFlags_CallbackAlways         |
        ImGuiInputTextFlags_CallbackCharFilter     |
        ImGuiInputTextFlags_CallbackEdit           |
        ImGuiInputTextFlags_AutoCaretEnd;

    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(12.0f, 6.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_ChildBorderSize, 0.0f);
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));

    if (ImGui::BeginChild("##ConsolePromptBar", ImVec2(0.0f, kPromptBarH), ImGuiChildFlags_AlwaysUseWindowPadding,
        ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse))
    {
        const ImVec2 pMin = ImGui::GetWindowPos();
        const float barW = ImGui::GetWindowWidth();
        const ImVec2 pMax(pMin.x + barW, pMin.y + kPromptBarH);
        ImDrawList* const dl = ImGui::GetWindowDrawList();

        dl->AddRectFilled(pMin, pMax, SkyhookUI::ToU32(SkyhookUI::kRecessedBg, m_fadeAlpha), winRounding, ImDrawFlags_RoundCornersBottom);
        dl->AddLine(ImVec2(pMin.x, pMin.y), ImVec2(pMax.x, pMin.y),
            SkyhookUI::ToU32(ImVec4(1.0f, 1.0f, 1.0f, 0.07f), m_fadeAlpha), 1.0f);

        const ImGuiID promptFocusId = ImGui::GetID("##ConsolePromptFocusAnim");
        static bool s_promptWasActive = false;
        const float focusT = SkyhookUI::AnimFloat(promptFocusId, s_promptWasActive ? 1.0f : 0.0f, 18.0f);
        if (focusT > 0.01f)
        {
            const float midX = (pMin.x + pMax.x) * 0.5f;
            const float halfW = ((pMax.x - pMin.x) * 0.5f) * focusT;
            dl->AddRectFilled(ImVec2(midX - halfW, pMin.y), ImVec2(midX + halfW, pMin.y + 1.5f),
                SkyhookUI::ToU32(SkyhookUI::kAccent, 0.55f * focusT * m_fadeAlpha), 0.0f);
        }

        // Crisp vertically centered prompt chevron (brightens smoothly on focus)
        const ImVec4 chevCol = SkyhookUI::LerpCol(SkyhookUI::kTextDim, SkyhookUI::kTextPrimary, focusT);
        const char* chevGlyph = ICON_CI_CHEVRON_RIGHT;
        const ImVec2 chevSz = ImGui::CalcTextSize(chevGlyph);
        dl->AddText(ImVec2(pMin.x + 11.0f, floorf(pMin.y + (kPromptBarH - chevSz.y) * 0.5f)),
            SkyhookUI::ToU32(chevCol, m_fadeAlpha), chevGlyph);

        const bool hasText = (m_inputTextBuf[0] != '\0');
        const bool hasConVarHint = (hasText && m_summaryTextBuf[0] == '(');
        const bool showIdleHints = (!hasText && barW >= 760.0f);

        const char* idleHintTxt = "Tab complete  |  Up/Down history";
        float rightReservedW = 0.0f;
        if (hasConVarHint)
            rightReservedW += ImGui::CalcTextSize(m_summaryTextBuf).x + 14.0f;
        if (hasText)
            rightReservedW += 34.0f; // Compact submit button
        else if (showIdleHints)
            rightReservedW += ImGui::CalcTextSize(idleHintTxt).x + 14.0f;

        ImGui::SetCursorPos(ImVec2(28.0f, 6.0f));
        ImGui::PushFont(monoFont);
        ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(4.0f, 5.0f));
        ImGui::PushStyleColor(ImGuiCol_FrameBg, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
        ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
        ImGui::PushStyleColor(ImGuiCol_FrameBgActive, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
        ImGui::PushItemWidth(ImMax(120.0f, ImGui::GetContentRegionAvail().x - rightReservedW));

        if (ImGui::InputTextWithHint("##Console_DrawSurface_Input", "Enter command...",
            m_inputTextBuf, IM_ARRAYSIZE(m_inputTextBuf), inputTextFieldFlags, &TextEditCallbackStub, reinterpret_cast<void*>(this)))
        {
            if (m_suggestPos > ConAutoCompletePos_e::kPark)
                HandleSuggest();
            else
                HandleCommand();
        }
        s_promptWasActive = ImGui::IsItemActive();

        ImGui::PopItemWidth();
        ImGui::PopStyleColor(3);
        ImGui::PopStyleVar(2);
        ImGui::PopFont();

        if (ImGui::IsKeyPressed(ImGuiKey_Tab))
            HandleSuggest();

        ImGui::SetItemDefaultFocus();
        if (m_reclaimFocus)
        {
            ImGui::SetKeyboardFocusHere(-1);
            m_reclaimFocus = false;
        }

        DetermineAutoCompleteWindowPosAndWidth();

        // Right-aligned contextual hint / Run button
        if (hasConVarHint)
        {
            const ImVec2 hintSz = ImGui::CalcTextSize(m_summaryTextBuf);
            dl->AddText(ImVec2(pMax.x - 44.0f - hintSz.x, floorf(pMin.y + (kPromptBarH - hintSz.y) * 0.5f)),
                SkyhookUI::ToU32(SkyhookUI::kTextMuted, 0.85f * m_fadeAlpha), m_summaryTextBuf);
        }

        if (hasText)
        {
            ImGui::SetCursorPos(ImVec2(barW - 36.0f, 6.0f));
            if (SkyhookUI::Button(ICON_CI_ARROW_RIGHT "##ConsoleRunCmd", ImVec2(26.0f, 26.0f),
                SkyhookUI::ButtonStyle::Neutral, m_fadeAlpha, 2.0f))
            {
                if (m_suggestPos > ConAutoCompletePos_e::kPark)
                    HandleSuggest();
                else
                    HandleCommand();
            }
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Execute command (Enter)");
        }
        else if (showIdleHints)
        {
            const ImVec2 hintSz = ImGui::CalcTextSize(idleHintTxt);
            dl->AddText(ImVec2(pMax.x - 12.0f - hintSz.x, floorf(pMin.y + (kPromptBarH - hintSz.y) * 0.5f)),
                SkyhookUI::ToU32(SkyhookUI::kTextDim, 0.55f * m_fadeAlpha), idleHintTxt);
        }
    }
    ImGui::EndChild();
    ImGui::PopStyleColor(1);
    ImGui::PopStyleVar(3);

    ImGui::PopStyleVar(1); // Outer flush ItemSpacing

    ImGui::End();
    return true;
}

//-----------------------------------------------------------------------------
// Purpose: draws the options panel
//-----------------------------------------------------------------------------
void CConsole::DrawOptionsPanel(void)
{
    ImGui::Checkbox("Auto-scroll##Console_DrawOptionsPanel", &m_colorTextLogger.m_bAutoScroll);

    ImGui::SameLine();
    ImGui::Spacing();
    ImGui::SameLine();

    if (ImGui::SmallButton("Clear Text##Console_DrawOptionsPanel"))
    {
        ClearLog();
    }

    ImGui::SameLine();
    ImGui::Spacing();
    ImGui::SameLine();

    // Copies all logged text to the clip board
    if (ImGui::SmallButton("Copy Text##Console_DrawOptionsPanel"))
    {
        AUTO_LOCK(m_colorTextLoggerMutex);
        m_colorTextLogger.Copy(true);
    }

    ImGui::TextEx("Console HotKey:", nullptr, ImGuiTextFlags_NoWidthForLargeClippedText);
    ImGui::SameLine();

    int selected = g_ImGuiConfig.m_ConsoleConfig.m_nBind0;

    if (ImGui::Hotkey("##Console_DrawOptionsPanel_ToggleConsolePrimary", &selected, ImVec2(80, 80)) &&
        !g_ImGuiConfig.KeyUsed(selected))
    {
        g_ImGuiConfig.m_ConsoleConfig.m_nBind0 = selected;
        g_ImGuiConfig.Save();
    }

    ImGui::SameLine();
    selected = g_ImGuiConfig.m_ConsoleConfig.m_nBind1;

    if (ImGui::Hotkey("##Console_DrawOptionsPanel_ToggleConsoleSecondary", &selected, ImVec2(80, 80)) &&
        !g_ImGuiConfig.KeyUsed(selected))
    {
        g_ImGuiConfig.m_ConsoleConfig.m_nBind1 = selected;
        g_ImGuiConfig.Save();
    }

    ImGui::TextEx("Browser HotKey:", nullptr, ImGuiTextFlags_NoWidthForLargeClippedText);
    ImGui::SameLine();

    selected = g_ImGuiConfig.m_BrowserConfig.m_nBind0;

    if (ImGui::Hotkey("##Console_DrawOptionsPanel_ToggleBrowserPrimary", &selected, ImVec2(80, 80)) &&
        !g_ImGuiConfig.KeyUsed(selected))
    {
        g_ImGuiConfig.m_BrowserConfig.m_nBind0 = selected;
        g_ImGuiConfig.Save();
    }

    ImGui::SameLine();
    selected = g_ImGuiConfig.m_BrowserConfig.m_nBind1;

    if (ImGui::Hotkey("##Console_DrawOptionsPanel_ToggleBrowserSecondary", &selected, ImVec2(80, 80)) &&
        !g_ImGuiConfig.KeyUsed(selected))
    {
        g_ImGuiConfig.m_BrowserConfig.m_nBind1 = selected;
        g_ImGuiConfig.Save();
    }

    ImGui::EndPopup();
}

//-----------------------------------------------------------------------------
// Purpose: returns a sleek compact scope/type badge label + colors for a command/cvar
//-----------------------------------------------------------------------------
static void GetSuggestBadgeInfo(const int flags, const bool isCommand, const char*& outLabel, ImVec4& outBg, ImVec4& outFg)
{
    if (flags == COMMAND_COMPLETION_MARKER)
    {
        outLabel = "ARG";
        outBg = ImVec4(0.26f, 0.28f, 0.31f, 0.70f);
        outFg = SkyhookUI::kTextPrimary;
        return;
    }
    if (flags & FCVAR_CHEAT)
    {
        outLabel = "CHT";
        outBg = ImVec4(0.72f, 0.23f, 0.23f, 0.22f);
        outFg = SkyhookUI::kRoseText;
        return;
    }
    if (flags & FCVAR_DEVELOPMENTONLY)
    {
        outLabel = "DEV";
        outBg = ImVec4(0.88f, 0.69f, 0.28f, 0.18f);
        outFg = SkyhookUI::kAmber;
        return;
    }
    if (flags & FCVAR_REPLICATED)
    {
        outLabel = "REP";
        outBg = ImVec4(0.35f, 0.56f, 0.78f, 0.20f);
        outFg = ImVec4(0.65f, 0.80f, 0.95f, 1.00f);
        return;
    }
    if (flags & FCVAR_GAMEDLL)
    {
        outLabel = "SV";
        outBg = ImVec4(0.35f, 0.56f, 0.78f, 0.18f);
        outFg = ImVec4(0.65f, 0.80f, 0.95f, 1.00f);
        return;
    }
    if (flags & FCVAR_CLIENTDLL)
    {
        outLabel = "CL";
        outBg = ImVec4(0.32f, 0.72f, 0.47f, 0.18f);
        outFg = SkyhookUI::kGreenSoftText;
        return;
    }

    outLabel = isCommand ? "CMD" : "VAR";
    outBg = ImVec4(1.00f, 1.00f, 1.00f, 0.06f);
    outFg = SkyhookUI::kTextMuted;
}

//-----------------------------------------------------------------------------
// Purpose: draws the autocomplete panel with results based on user input
//-----------------------------------------------------------------------------
void CConsole::DrawAutoCompletePanel(void)
{
    const static int autoCompleteWindowFlags =
        ImGuiWindowFlags_NoTitleBar          |
        ImGuiWindowFlags_NoMove              |
        ImGuiWindowFlags_NoSavedSettings     |
        ImGuiWindowFlags_NoFocusOnAppearing  |
        ImGuiWindowFlags_NoResize;

    ImGui::Begin("##Console_DrawAutoCompletePanel_Suggest", nullptr, autoCompleteWindowFlags);
    ImFont* const monoFont = ImguiSystem()->GetMonoFont();
    ImGui::PushItemFlag(ImGuiItemFlags_NoTabStop, true);
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0.0f, 1.0f));

    ImGuiWindow* const autocompleteWindow = ImGui::GetCurrentWindow();

    // Keep autocomplete panel paired directly with the console window z-order.
    ImGui::BringWindowToDisplayBehind(autocompleteWindow, m_mainWindow);

    const float startY = ImGui::GetCursorScreenPos().y;
    const float rowW = ImGui::GetContentRegionAvail().x;
    constexpr float kRowH = 24.0f;
    const bool showBadges = con_suggest_textures.GetBool();
    const bool showHelp = con_suggest_helptext.GetBool();
    const size_t queryLen = strlen(m_inputTextBuf);

    ImDrawList* const dl = ImGui::GetWindowDrawList();

    for (size_t i = 0, ns = m_vecSuggest.size(); i < ns; i++)
    {
        const ConAutoCompleteSuggest_s& suggest = m_vecSuggest[i];
        const bool isIndexActive = (m_suggestPos == ssize_t(i));

        ImGui::PushID(static_cast<int>(i));

        const ImVec2 rowMin = ImGui::GetCursorScreenPos();
        const ImVec2 rowMax(rowMin.x + rowW, rowMin.y + kRowH);

        const bool clicked = ImGui::InvisibleButton("##SuggestRow", ImVec2(rowW, kRowH));
        const bool hovered = ImGui::IsItemHovered();
        const float hT = SkyhookUI::AnimFloat(ImGui::GetItemID(), hovered ? 1.0f : 0.0f, 18.0f);

        // Row background + keyboard-selection left bar
        if (isIndexActive)
        {
            dl->AddRectFilled(rowMin, rowMax, SkyhookUI::ToU32(ImVec4(1.0f, 1.0f, 1.0f, 0.11f), m_fadeAlpha), 2.0f);
            dl->AddRectFilled(ImVec2(rowMin.x, rowMin.y + 3.0f), ImVec2(rowMin.x + 2.0f, rowMax.y - 3.0f),
                SkyhookUI::ToU32(SkyhookUI::kAccent, m_fadeAlpha), 0.0f);
        }
        else if (hT > 0.01f)
        {
            dl->AddRectFilled(rowMin, rowMax, SkyhookUI::ToU32(ImVec4(1.0f, 1.0f, 1.0f, 0.06f * hT), m_fadeAlpha), 2.0f);
        }

        float curX = rowMin.x + 8.0f;
        const float midY = rowMin.y + kRowH * 0.5f;

        // Clean compact scope/type micro-tag (replaces raw checkerbox textures)
        if (showBadges)
        {
            const char* badgeLbl = "VAR";
            ImVec4 badgeBg, badgeFg;
            GetSuggestBadgeInfo(suggest.flags, suggest.isCommand, badgeLbl, badgeBg, badgeFg);

            constexpr float badgeW = 34.0f;
            constexpr float badgeH = 16.0f;
            const ImVec2 bMin(curX, floorf(midY - badgeH * 0.5f));
            const ImVec2 bMax(bMin.x + badgeW, bMin.y + badgeH);
            dl->AddRectFilled(bMin, bMax, SkyhookUI::ToU32(badgeBg, m_fadeAlpha), 2.0f);

            const ImVec2 lblSz = ImGui::CalcTextSize(badgeLbl);
            dl->AddText(ImVec2(floorf(bMin.x + (badgeW - lblSz.x) * 0.5f), floorf(bMin.y + (badgeH - lblSz.y) * 0.5f)),
                SkyhookUI::ToU32(badgeFg, m_fadeAlpha), badgeLbl);

            curX += badgeW + 10.0f;
        }

        // Monospace Name + Value + Right-clipped Help Description
        ImGui::PushFont(monoFont);

        const char* nameStr = suggest.name.c_str();
        const ImVec2 nameSz = ImGui::CalcTextSize(nameStr);
        const float monoY = floorf(midY - nameSz.y * 0.5f);

        // Subtle highlight under the matched query substring
        if (queryLen > 0 && suggest.flags != COMMAND_COMPLETION_MARKER)
        {
            const char* matchPtr = V_stristr(nameStr, m_inputTextBuf);
            if (matchPtr)
            {
                const float preW = ImGui::CalcTextSize(nameStr, matchPtr).x;
                const float matchW = ImGui::CalcTextSize(matchPtr, matchPtr + queryLen).x;
                dl->AddRectFilled(
                    ImVec2(curX + preW - 1.0f, monoY),
                    ImVec2(curX + preW + matchW + 1.0f, monoY + nameSz.y),
                    SkyhookUI::ToU32(ImVec4(1.0f, 1.0f, 1.0f, 0.11f), m_fadeAlpha), 1.5f);
            }
        }

        dl->PushClipRect(ImVec2(curX, rowMin.y), ImVec2(rowMax.x - 10.0f, rowMax.y), true);

        const ImVec4 nameCol = isIndexActive ? ImVec4(0.98f, 0.99f, 1.0f, 1.0f) : SkyhookUI::kTextPrimary;
        dl->AddText(ImVec2(curX, monoY), SkyhookUI::ToU32(nameCol, m_fadeAlpha), nameStr);
        curX += nameSz.x;

        // Current ConVar value in clean subtle recessed pill (no clunky "= [0]")
        if (!suggest.isCommand && !suggest.value.empty() && curX < rowMax.x - 24.0f)
        {
            curX += 10.0f;
            const char* valStr = suggest.value.c_str();
            const ImVec2 valSz = ImGui::CalcTextSize(valStr);
            const float chipW = ImMin(valSz.x + 10.0f, ImMax(24.0f, rowMax.x - curX - 12.0f));
            const ImVec2 vMin(curX, floorf(midY - 8.5f));
            const ImVec2 vMax(curX + chipW, floorf(midY + 8.5f));
            dl->AddRectFilled(vMin, vMax, SkyhookUI::ToU32(SkyhookUI::kRecessedBg, 0.85f * m_fadeAlpha), 2.0f);
            dl->AddText(ImVec2(curX + 5.0f, monoY), SkyhookUI::ToU32(SkyhookUI::kAmber, 0.90f * m_fadeAlpha), valStr);
            curX += chipW;
        }

        // Subtle muted help description (clipped cleanly without horizontal scrollbar)
        if (showHelp && !suggest.help.empty() && curX < rowMax.x - 40.0f)
        {
            curX += 14.0f;
            dl->AddText(ImVec2(curX, monoY), SkyhookUI::ToU32(SkyhookUI::kTextDim, 0.90f * m_fadeAlpha), suggest.help.c_str());
        }

        dl->PopClipRect();
        ImGui::PopFont();

        // Clean hover tooltip with full flags + full help description
        if (hovered && suggest.flags != COMMAND_COMPLETION_MARKER)
        {
            ImGui::BeginTooltip();
            ImGui::PushTextWrapPos(420.0f);
            ImGui::TextColored(SkyhookUI::kTextPrimary, "%s", suggest.name.c_str());
            if (!suggest.isCommand && !suggest.value.empty())
            {
                ImGui::SameLine(0.0f, 8.0f);
                ImGui::TextColored(SkyhookUI::kAmber, "= %s", suggest.value.c_str());
            }
            if (!suggest.help.empty())
            {
                ImGui::TextColored(SkyhookUI::kTextMuted, "%s", suggest.help.c_str());
            }

            string flagSummary;
            for (int j = IM_ARRAYSIZE(g_ConVarFlags.m_FlagsToDesc); (j--) > 0;)
            {
                const ConVarFlags::FlagDesc_t& info = g_ConVarFlags.m_FlagsToDesc[j];
                if (suggest.flags & info.bit)
                {
                    if (!flagSummary.empty()) flagSummary += "  |  ";
                    flagSummary += info.shortdesc;
                }
            }
            if (!flagSummary.empty())
            {
                ImGui::TextColored(SkyhookUI::kTextDim, "%s", flagSummary.c_str());
            }
            ImGui::PopTextWrapPos();
            ImGui::EndTooltip();
        }

        if (clicked)
        {
            string newInputText;

            DetermineInputTextFromSelectedSuggestion(suggest, newInputText);
            memmove(m_inputTextBuf, newInputText.data(), newInputText.size() + 1);

            m_canAutoComplete = true;
            m_reclaimFocus = true;

            BuildSummaryText(newInputText.c_str(), newInputText.size());
        }

        ImGui::PopID();

        // Update scroll position when navigating with Up/Down arrows
        if (m_autoCompletePosMoved)
        {
            if (isIndexActive)
            {
                ImRect imRect(rowMin, rowMax);
                imRect.Min.x = autocompleteWindow->InnerRect.Min.x;
                imRect.Max.x = autocompleteWindow->InnerRect.Max.x;
                imRect.Min.y -= con_suggest_scroll_snap_adjust_min.GetFloat();
                imRect.Max.y -= con_suggest_scroll_snap_adjust_max.GetFloat();

                ImGui::ScrollToRect(autocompleteWindow, imRect);
                m_autoCompletePosMoved = false;
            }
            else if (m_suggestPos == ConAutoCompletePos_e::kPark)
            {
                ImGui::SetScrollX(0.0f);
                ImGui::SetScrollY(0.0f);
                m_autoCompletePosMoved = false;
            }
        }
    }

    DetermineAutoCompleteWindowHeight(startY);

    ImGui::PopStyleVar(1);
    ImGui::PopItemFlag();
    ImGui::End();
}

//-----------------------------------------------------------------------------
// Purpose: runs the auto complete for the console
// Output : true if auto complete is performed, false otherwise
//-----------------------------------------------------------------------------
bool CConsole::RunAutoComplete(void)
{
    // Don't suggest if user tries to assign value to ConVar or execute ConCommand.
    if (!m_inputTextBuf[0] || strstr(m_inputTextBuf, ";"))
    {
        if (m_autoCompleteActive)
        {
            ResetAutoCompleteData();
        }

        return false;
    }

    if (!strstr(m_inputTextBuf, " "))
    {
        if (m_canAutoComplete)
        {
            CreateSuggestionsFromPartial();
        }
    }
    else if (m_canAutoComplete) // Command completion callback.
    {
        ResetAutoCompleteData();

        char szCommand[sizeof(m_inputTextBuf)];
        size_t i = 0;

        // Truncate everything past (and including) the space to get the
        // command string.
        for (; i < sizeof(m_inputTextBuf); i++)
        {
            const char c = m_inputTextBuf[i];

            if (c == '\0' || V_isspace(c))
            {
                break;
            }

            szCommand[i] = c;
        }

        szCommand[i] = '\0';
        ConCommand* const pCommand = g_pCVar->FindCommand(szCommand);

        if (pCommand && pCommand->CanAutoComplete())
        {
            CUtlVector< CUtlString > commands;
            const int iret = pCommand->AutoCompleteSuggest(m_inputTextBuf, commands);

            if (!iret)
            {
                return false;
            }

            for (int j = 0; j < iret; ++j)
            {
                const CUtlString& cmdToAdd = commands[j];
                m_vecSuggest.emplace_back(cmdToAdd.String(), cmdToAdd.Length(), COMMAND_COMPLETION_MARKER);
            }
        }
        else
        {
            return false;
        }
    }

    if (m_vecSuggest.empty())
    {
        return false;
    }

    m_autoCompleteActive = true;
    return true;
}

//-----------------------------------------------------------------------------
// Purpose: resets the auto complete window
//-----------------------------------------------------------------------------
void CConsole::ResetAutoCompleteData(void)
{
    m_suggestPos = ConAutoCompletePos_e::kPark;
    m_canAutoComplete = false;
    m_autoCompleteActive = false;
    m_autoCompletePosMoved = true;
    m_vecSuggest.clear();
}

template <size_t N1, size_t N2>
static void EncaseAppendString(string& targetString, const char* toEncase, const char(&open)[N1], const char(&close)[N2])
{
    const size_t appLen = strlen(toEncase);
    const size_t newLen = targetString.length() + (N1-1) + (N2-1) + appLen+1;

    targetString.reserve(newLen);

    targetString.append(open, N1-1);
    targetString.append(toEncase, appLen);
    targetString.append(close, N2-1);
}

//-----------------------------------------------------------------------------
// Purpose: format appends the value string
//-----------------------------------------------------------------------------
static void AppendValueString(string& targetString, const char* const toAppend)
{
    EncaseAppendString(targetString, toAppend, " = [", "]");
}

//-----------------------------------------------------------------------------
// Purpose: format appends the doc string
//-----------------------------------------------------------------------------
static void AppendDocString(string& targetString, const char* const toAppend)
{
    if (!VALID_CHARSTAR(toAppend))
    {
        return;
    }

    EncaseAppendString(targetString, toAppend, " - \"", "\"");
}

//-----------------------------------------------------------------------------
// Purpose: find ConVars/ConCommands from user input and add to vector
// - Ignores ConVars marked FCVAR_HIDDEN
//-----------------------------------------------------------------------------
void CConsole::CreateSuggestionsFromPartial(void)
{
    ResetAutoCompleteData();

    const size_t queryLen = strlen(m_inputTextBuf);
    const size_t maxSuggest = static_cast<size_t>(ImMax(1, con_max_suggest.GetInt()));
    size_t prefixCount = 0;
    size_t subCount = 0;

    ICvar::Iterator iter(g_pCVar);
    for (iter.SetFirst(); iter.IsValid(); iter.Next())
    {
        if (prefixCount >= maxSuggest)
        {
            break;
        }

        const ConCommandBase* const commandBase = iter.Get();

        if (commandBase->IsFlagSet(FCVAR_HIDDEN))
        {
            continue;
        }

        const char* const commandName = commandBase->GetName();
        const char* const matchPos = V_stristr(commandName, m_inputTextBuf);

        if (!matchPos)
        {
            continue;
        }

        const bool isPrefix = (queryLen > 0 && matchPos == commandName);
        if (!isPrefix && subCount >= maxSuggest)
        {
            continue;
        }

        if (std::find(m_vecSuggest.begin(), m_vecSuggest.end(),
            commandName) == m_vecSuggest.end())
        {
            if (isPrefix)
                ++prefixCount;
            else
                ++subCount;

            const bool isCmd = commandBase->IsCommand();
            string docString;
            string valStr;
            string helpStr;

            // Assign current value if its a ConVar.
            if (!isCmd)
            {
                const ConVar* const conVar = reinterpret_cast<const ConVar*>(commandBase);
                valStr = conVar->GetString();
                AppendValueString(docString, valStr.c_str());
            }
            if (con_suggest_helptext.GetBool())
            {
                const char* const hTxt = commandBase->GetHelpText();
                const char* const uTxt = commandBase->GetUsageText();
                if (VALID_CHARSTAR(hTxt))
                    helpStr = hTxt;
                if (VALID_CHARSTAR(uTxt))
                {
                    if (!helpStr.empty())
                        helpStr += "  ";
                    helpStr += uTxt;
                }
                AppendDocString(docString, hTxt);
                AppendDocString(docString, uTxt);
            }
            m_vecSuggest.emplace_back(commandName + docString, commandName, valStr, helpStr,
                commandBase->GetFlags(), isCmd, isPrefix);
        }
        else
        {
            // Trying to push a duplicate ConCommandBase in the vector; code bug.
            Assert(0);
        }
    }

    // Keep the server script command discoverable without intercepting its dispatch.
    const char* const ammoCommand = "givecurrentammo";
    const char* const ammoMatch = V_stristr(ammoCommand, m_inputTextBuf);
    if (ammoMatch && !g_pCVar->FindCommandBase(ammoCommand))
    {
        const char* const help = con_suggest_helptext.GetBool() ? "Give reserve ammo for the active gun." : "";
        m_vecSuggest.emplace_back(ammoCommand, ammoCommand, "", help, FCVAR_CHEAT, true, ammoMatch == ammoCommand);
    }

    std::sort(m_vecSuggest.begin(), m_vecSuggest.end());
    if (m_vecSuggest.size() > maxSuggest)
        m_vecSuggest.erase(m_vecSuggest.begin() + maxSuggest, m_vecSuggest.end());
}

//-----------------------------------------------------------------------------
// Purpose: processes submitted commands for the main thread
// Input  : inputText - 
//-----------------------------------------------------------------------------
void CConsole::ProcessCommand(const char* const inputText)
{
    string commandFormatted(inputText);
    StringRTrim(commandFormatted, " "); // Remove trailing white space characters to prevent history duplication.

    const ImU32 commandColor = ImGui::ColorConvertFloat4ToU32(ImVec4(1.00f, 0.80f, 0.60f, 1.00f));
    AddLog(commandColor, "%s] %s\n", Plat_GetProcessUpTime(), commandFormatted.c_str());

    Cbuf_AddText(Cbuf_GetCurrentPlayer(), commandFormatted.c_str(), cmd_source_t::kCommandSrcCode);
    m_historyPos = ConAutoCompletePos_e::kPark;

    AddHistory(commandFormatted.c_str());

    m_colorTextLogger.ShouldScrollToStart(true);
    m_colorTextLogger.ShouldScrollToBottom(true);
}

//-----------------------------------------------------------------------------
// Purpose: builds the console summary, this function will attempt to search
//          for a ConVar first, from which it formats the current and default
//          value. If the string is empty, or no ConVar is found, the function
//          formats the number of history items instead
// Input  : inputText - 
//-----------------------------------------------------------------------------
void CConsole::BuildSummaryText(const char* const inputText, const size_t textLen)
{
    if (textLen > 0)
    {
        string conVarFormatted(inputText, textLen);

        // Remove trailing space and/or semicolon before we call 'g_pCVar->FindVar(..)'.
        StringRTrim(conVarFormatted, " ;", true);
        const ConVar* const conVar = g_pCVar->FindVar(conVarFormatted.c_str());

        if (conVar && !conVar->IsFlagSet(FCVAR_HIDDEN))
        {
            // Display the current and default value of ConVar if found.
            snprintf(m_summaryTextBuf, sizeof(m_summaryTextBuf), "(\"%s\", default \"%s\")", 
                conVar->GetString(), conVar->GetDefault());

            return;
        }
    }

    snprintf(m_summaryTextBuf, sizeof(m_summaryTextBuf), "%zu history items", m_vecHistory.size());
}

//-----------------------------------------------------------------------------
// Purpose: creates the selected suggestion for input field
// Input  : &suggest - 
//-----------------------------------------------------------------------------
void CConsole::DetermineInputTextFromSelectedSuggestion(const ConAutoCompleteSuggest_s& suggest, string& svInput)
{
    if (suggest.flags == COMMAND_COMPLETION_MARKER)
    {
        svInput = suggest.text + ' ';
    }
    else // Remove the default value from ConVar before assigning it to the input buffer.
    {
        svInput = suggest.text.substr(0, suggest.text.find(' ')) + ' ';
    }
}

//-----------------------------------------------------------------------------
// Purpose: determines the autocomplete window position and width
//-----------------------------------------------------------------------------
void CConsole::DetermineAutoCompleteWindowPosAndWidth(void)
{
    const size_t itemCount = m_vecSuggest.size();

    if (itemCount == 0 || !m_mainWindow)
        return; // No items, no rect bounds to calculate.

    // Flush edge-to-edge directly beneath the main console window (CS2 style).
    m_autoCompleteWindowPos.x = m_mainWindow->Pos.x;
    m_autoCompleteWindowPos.y = m_mainWindow->Pos.y + m_mainWindow->Size.y + 1.0f;

    const float maxWindowWidth = con_suggest_panel_width.GetFloat();
    const float flWindowWidth = maxWindowWidth > 0.0f
        ? ImMin(maxWindowWidth, m_mainWindow->Size.x)
        : m_mainWindow->Size.x;

    m_autoCompleteWindowRect.x = flWindowWidth;
}

//-----------------------------------------------------------------------------
// Purpose: determines the autocomplete window height
//-----------------------------------------------------------------------------
void CConsole::DetermineAutoCompleteWindowHeight(const float startPos)
{
    const size_t itemCount = m_vecSuggest.size();

    if (itemCount == 0)
        return; // No items, no rect bounds to calculate.

    const ImGuiStyle& style = ImGui::GetStyle();
    const float contentHeight = (ImGui::GetCursorScreenPos().y - startPos) + style.WindowPadding.y * 2.0f;

    m_autoCompleteWindowRect.y = ImMin(contentHeight, con_suggest_panel_height.GetFloat());
}

//-----------------------------------------------------------------------------
// Purpose: loads flag images from resource section (must be aligned with resource.h!)
// Output : true on success, false on failure 
//-----------------------------------------------------------------------------
bool CConsole::LoadFlagIcons(void)
{
    HMODULE sdkModule = reinterpret_cast<HMODULE>(g_SDKDll.GetModuleBase());
    bool ret = false;

    // Get all flag image resources for displaying flags.
    for (int i = IDB_PNG3, k = NULL; i <= IDB_PNG32; i++, k++)
    {
        m_vecFlagIcons.emplace_back(GetModuleResource(sdkModule, i));
        MODULERESOURCE& rFlagIcon = m_vecFlagIcons[k];

        ret = LoadTextureBuffer(reinterpret_cast<unsigned char*>(rFlagIcon.m_pData), // !TODO: Fall-back texture.
            static_cast<int>(rFlagIcon.m_nSize), &rFlagIcon.m_idIcon, &rFlagIcon.m_nWidth, &rFlagIcon.m_nHeight);

        Assert(ret, "Texture flags load failed for %i", i);
    }

    m_autoCompleteTexturesLoaded = ret;
    return ret;
}

//-----------------------------------------------------------------------------
// Purpose: console input box callback
// Input  : *iData - 
// Output : 
//-----------------------------------------------------------------------------
int CConsole::TextEditCallback(ImGuiInputTextCallbackData* iData)
{
    switch (iData->EventFlag)
    {
    case ImGuiInputTextFlags_CallbackCompletion:
    {
        // Locate beginning of current word.
        const char* pszWordEnd = iData->Buf + iData->CursorPos;
        const char* pszWordStart = pszWordEnd;
        while (pszWordStart > iData->Buf)
        {
            const char c = pszWordStart[-1];
            if (c == ' ' || c == '\t' || c == ',' || c == ';')
            {
                break;
            }
            pszWordStart--;
        }
        break;
    }
    case ImGuiInputTextFlags_CallbackHistory:
    {
        if (m_autoCompleteActive)
        {
            if (iData->EventKey == ImGuiKey_UpArrow && m_suggestPos > - 1)
            {
                m_suggestPos--;
                m_autoCompletePosMoved = true;
            }
            else if (iData->EventKey == ImGuiKey_DownArrow)
            {
                if (m_suggestPos < static_cast<int>(m_vecSuggest.size()) - 1)
                {
                    m_suggestPos++;
                    m_autoCompletePosMoved = true;
                }
            }
        }
        else // Allow user to navigate through the history if suggest panel isn't drawn.
        {
            const int prevHistoryPos = m_historyPos;

            if (iData->EventKey == ImGuiKey_UpArrow)
            {
                if (m_historyPos == ConAutoCompletePos_e::kPark)
                {
                    m_historyPos = static_cast<int>(m_vecHistory.size()) - 1;
                }
                else if (m_historyPos > 0)
                {
                    m_historyPos--;
                }
            }
            else if (iData->EventKey == ImGuiKey_DownArrow)
            {
                if (m_historyPos != ConAutoCompletePos_e::kPark)
                {
                    if (++m_historyPos >= static_cast<int>(m_vecHistory.size()))
                    {
                        m_historyPos = ConAutoCompletePos_e::kPark;
                    }
                }
            }

            if (prevHistoryPos != m_historyPos)
            {
                string historyText = (m_historyPos >= 0) ? m_vecHistory[m_historyPos] : "";

                if (!historyText.empty())
                {
                    if (historyText.find(' ') == string::npos)
                    {
                        // Append whitespace to previous entered command if 
                        // absent or no parameters where passed. This is to
                        // the user could directly start adding their own
                        // params without needing to hit the space bar first.
                        historyText.append(" ");
                    }
                }

                iData->DeleteChars(0, iData->BufTextLen);
                iData->InsertChars(0, historyText.c_str());
            }
        }

        BuildSummaryText(iData->Buf, iData->BufTextLen);
        break;
    }
    case ImGuiInputTextFlags_CallbackAlways:
    {
        m_selectedSuggestionTextLen = iData->BufTextLen;

        if (m_inputTextBufModified) // User entered a value in the input field.
        {
            iData->DeleteChars(0, m_selectedSuggestionTextLen);

            if (!m_selectedSuggestionText.empty()) // User selected a ConVar from the suggestion window, copy it to the buffer.
            {
                iData->InsertChars(0, m_selectedSuggestionText.c_str());
                m_selectedSuggestionText.clear();

                m_canAutoComplete = true;
                m_reclaimFocus = true;
            }

            m_inputTextBufModified = false;
        }

        break;
    }
    case ImGuiInputTextFlags_CallbackCharFilter:
    {
        const ImWchar c = iData->EventChar;

        if (!m_selectedSuggestionTextLen)
        {
            if (c == '~') // Discard tilde character as first input.
            {
                iData->EventChar = 0;
                return 1;
            }
        }

        if (c == '`') // Discard back quote character (default console invoke key).
        {
            iData->EventChar = 0;
            return 1;
        }

        return 0;
    }
    case ImGuiInputTextFlags_CallbackEdit:
    {
        // If user selected all text in the input field and replaces it with
        // a tilde or space character, it will be set as the first character
        // in the input field as m_nInputTextLen is set before the actual edit.
        while (iData->Buf[0] == '~' || iData->Buf[0] == ' ')
        {
            iData->DeleteChars(0, 1);
        }

        if (iData->BufTextLen)
        {
            m_canAutoComplete = true;
        }
        else // Reset state and enable history scrolling when buffer is empty.
        {
            ResetAutoCompleteData();
        }

        BuildSummaryText(iData->Buf, iData->BufTextLen);
        break;
    }
    }

    return 0;
}

//-----------------------------------------------------------------------------
// Purpose: console input box callback stub
// Input  : *iData - 
// Output : 
//-----------------------------------------------------------------------------
int CConsole::TextEditCallbackStub(ImGuiInputTextCallbackData* iData)
{
    CConsole* const pConsole = reinterpret_cast<CConsole*>(iData->UserData);
    return pConsole->TextEditCallback(iData);
}

//-----------------------------------------------------------------------------
// Purpose: handle anything in the command buffer
//-----------------------------------------------------------------------------
void CConsole::HandleCommand()
{
    if (m_inputTextBuf[0])
    {
        ProcessCommand(m_inputTextBuf);
        ResetAutoCompleteData();

        m_inputTextBufModified = true;
    }

    BuildSummaryText("", 0);
    m_reclaimFocus = true;
}

//-----------------------------------------------------------------------------
// Purpose: handle the suggested item that was selected
//-----------------------------------------------------------------------------
void CConsole::HandleSuggest()
{
    const bool parked = m_suggestPos == ConAutoCompletePos_e::kPark;

    if (parked && m_vecSuggest.empty())
    {
        return;
    }

    // Note: we should never be able to move the suggest pos
    // if the suggest list is empty. Suggest pos must always
    // be cleared if the list is cleared.
    Assert(!m_vecSuggest.empty());

    // Use the first item if the suggest position is parked.
    const int vecIndex = parked ? 0 : m_suggestPos;

    DetermineInputTextFromSelectedSuggestion(m_vecSuggest[vecIndex], m_selectedSuggestionText);
    BuildSummaryText(m_selectedSuggestionText.c_str(), m_selectedSuggestionText.size());

    m_inputTextBufModified = true;
    m_reclaimFocus = true;
}

//-----------------------------------------------------------------------------
// Purpose: adds logs to the console; this is the only place text is added to
// the vector, do not call 'm_Logger.InsertText' elsewhere as we also manage
// the size of the vector here !!!
// Input  : &conLog - 
//-----------------------------------------------------------------------------
void CConsole::AddLog(const char* const text, const ImU32 color)
{
    if (!ImguiSystem()->IsEnabled())
    {
        return;
    }

    AUTO_LOCK(m_colorTextLoggerMutex);

    m_colorTextLogger.InsertText(text, color);
    ClampLogSize();
}

//-----------------------------------------------------------------------------
// Purpose: adds logs to the console (internal)
// Input  : &color - 
//          *fmt - 
//          ... - 
//-----------------------------------------------------------------------------
void CConsole::AddLog(const ImU32 color, const char* fmt, ...) /*IM_FMTARGS(2)*/
{
    va_list args;
    va_start(args, fmt);

    string result = FormatV(fmt, args);
    va_end(args);

    AddLog(result.c_str(), color);
}

//-----------------------------------------------------------------------------
// Purpose: removes lines from console with sanitized start and end indices
// Input  : nStart - 
//          nEnd - 
//-----------------------------------------------------------------------------
void CConsole::RemoveLog(int nStart, int nEnd)
{
    AUTO_LOCK(m_colorTextLoggerMutex);

    const int numLines = m_colorTextLogger.GetTotalLines();

    if (nEnd >= numLines)
    {
        // Sanitize for last array elem.
        nEnd = (numLines - 1);
    }

    if (nStart >= nEnd)
    {
        if (nEnd > 0)
        {
            nStart = (nEnd - 1);
        }
        else
        {
            // First elem cannot be removed!
            return;
        }
    }
    else if (nStart < 0)
    {
        nStart = 0;
    }

    // User wants to remove everything.
    if (numLines <= (nStart - nEnd))
    {
        ClearLog();
        return;
    }

    m_colorTextLogger.RemoveLine(nStart, nEnd);
}

//-----------------------------------------------------------------------------
// Purpose: clears the entire log vector
//-----------------------------------------------------------------------------
void CConsole::ClearLog(void)
{
    AUTO_LOCK(m_colorTextLoggerMutex);
    m_colorTextLogger.RemoveLine(0, (m_colorTextLogger.GetTotalLines() - 1));
}

//-----------------------------------------------------------------------------
// Purpose: clamps the size of the log vector
//-----------------------------------------------------------------------------
void CConsole::ClampLogSize(void)
{
    // +1 since the first row is a dummy
    const int maxLines = con_max_lines.GetInt() + 1;

    if (m_colorTextLogger.GetTotalLines() > maxLines)
    {
        while (m_colorTextLogger.GetTotalLines() > maxLines)
        {
            m_colorTextLogger.RemoveLine(0);

            m_scrollBackAmount++;
            m_selectBackAmount++;
        }

        m_colorTextLogger.MoveSelection(m_selectBackAmount, false);
        m_colorTextLogger.MoveCursor(m_selectBackAmount, false);

        m_selectBackAmount = 0;
    }
}

//-----------------------------------------------------------------------------
// Purpose: adds a command to the history vector; this is the only place text 
// is added to the vector, do not call 'm_History.emplace_back' elsewhere as we
// also manage the size of the vector here !!!
//-----------------------------------------------------------------------------
void CConsole::AddHistory(const char* const command)
{
    // If this command was already in the history, remove it so when we push it
    // in, it would appear all the way at the top of the list
    for (size_t i = m_vecHistory.size(); i-- > 0;)
    {
        if (m_vecHistory[i].compare(command) == 0)
        {
            m_vecHistory.erase(m_vecHistory.begin() + i);
            break;
        }
    }

    m_vecHistory.emplace_back(command);
    ClampHistorySize();
}

//-----------------------------------------------------------------------------
// Purpose: gets all console submissions
// Output : vector of strings
//-----------------------------------------------------------------------------
const vector<string>& CConsole::GetHistory(void) const
{
    return m_vecHistory;
}

//-----------------------------------------------------------------------------
// Purpose: clears the entire submission history vector
//-----------------------------------------------------------------------------
void CConsole::ClearHistory(void)
{
    m_vecHistory.clear();
    BuildSummaryText("", 0);
}

//-----------------------------------------------------------------------------
// Purpose: clamps the size of the history vector
//-----------------------------------------------------------------------------
void CConsole::ClampHistorySize(void)
{
    while (m_vecHistory.size() > con_max_history.GetInt())
    {
        m_vecHistory.erase(m_vecHistory.begin());
    }
}

//-----------------------------------------------------------------------------
// Purpose: toggles the console
//-----------------------------------------------------------------------------
void CConsole::ToggleConsole_f()
{
    g_Console.m_activated ^= true;
    ResetInput(); // Disable input to game when console is drawn.
}

//-----------------------------------------------------------------------------
// Purpose: shows the game console submission history.
//-----------------------------------------------------------------------------
void CConsole::LogHistory_f()
{
    const vector<string>& vHistory = g_Console.GetHistory();
    for (size_t i = 0, nh = vHistory.size(); i < nh; i++)
    {
        Msg(eDLL_T::COMMON, "%3d: %s\n", i, vHistory[i].c_str());
    }
}

//-----------------------------------------------------------------------------
// Purpose: removes a range of lines from the console.
//-----------------------------------------------------------------------------
void CConsole::RemoveLine_f(const CCommand& args)
{
    if (args.ArgC() < 3)
    {
        Msg(eDLL_T::CLIENT, "Usage 'con_removeline': start(int) end(int)\n");
        return;
    }

    const int start = atoi(args[1]);
    const int end = atoi(args[2]);

    g_Console.RemoveLog(start, end);
}

//-----------------------------------------------------------------------------
// Purpose: clears all lines from the developer console.
//-----------------------------------------------------------------------------
void CConsole::ClearLines_f()
{
    g_Console.ClearLog();
}

//-----------------------------------------------------------------------------
// Purpose: clears all submissions from the developer console history.
//-----------------------------------------------------------------------------
void CConsole::ClearHistory_f()
{
    g_Console.ClearHistory();
}

CConsole g_Console;
