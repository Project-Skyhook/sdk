#include "imgui.h"
#include "imgui_style.h"

void ImGui_SetStyle(const ImGuiStyle_t imguiStyle)
{
	ImGuiStyle& style = ImGui::GetStyle();
	ImVec4* colors    = style.Colors;

	switch (imguiStyle)
	{
	case ImGuiStyle_t::LEGACY:
	{
		colors[ImGuiCol_Text]                   = ImVec4(0.81f, 0.81f, 0.81f, 1.00f);
		colors[ImGuiCol_TextDisabled]           = ImVec4(0.56f, 0.56f, 0.56f, 1.00f);
		colors[ImGuiCol_TextSelectedBg]         = ImVec4(0.12f, 0.37f, 0.75f, 0.50f);
		colors[ImGuiCol_WindowBg]               = ImVec4(0.27f, 0.27f, 0.27f, 1.00f);
		colors[ImGuiCol_ChildBg]                = ImVec4(0.00f, 0.00f, 0.00f, 1.00f);
		colors[ImGuiCol_PopupBg]                = ImVec4(0.27f, 0.27f, 0.27f, 1.00f);
		colors[ImGuiCol_Border]                 = ImVec4(0.41f, 0.41f, 0.41f, 1.00f);
		colors[ImGuiCol_BorderShadow]           = ImVec4(0.04f, 0.04f, 0.04f, 0.64f);
		colors[ImGuiCol_FrameBg]                = ImVec4(0.13f, 0.13f, 0.13f, 1.00f);
		colors[ImGuiCol_FrameBgHovered]         = ImVec4(0.19f, 0.19f, 0.19f, 1.00f);
		colors[ImGuiCol_FrameBgActive]          = ImVec4(0.24f, 0.24f, 0.24f, 1.00f);
		colors[ImGuiCol_TitleBg]                = ImVec4(0.22f, 0.22f, 0.22f, 1.00f);
		colors[ImGuiCol_TitleBgActive]          = ImVec4(0.27f, 0.27f, 0.27f, 1.00f);
		colors[ImGuiCol_TitleBgCollapsed]       = ImVec4(0.00f, 0.00f, 0.00f, 1.00f);
		colors[ImGuiCol_MenuBarBg]              = ImVec4(0.22f, 0.22f, 0.22f, 1.00f);
		colors[ImGuiCol_ScrollbarBg]            = ImVec4(0.10f, 0.10f, 0.10f, 1.00f);
		colors[ImGuiCol_ScrollbarGrab]          = ImVec4(0.41f, 0.41f, 0.41f, 1.00f);
		colors[ImGuiCol_ScrollbarGrabHovered]   = ImVec4(0.53f, 0.53f, 0.53f, 1.00f);
		colors[ImGuiCol_ScrollbarGrabActive]    = ImVec4(0.63f, 0.63f, 0.63f, 1.00f);
		colors[ImGuiCol_CheckMark]              = ImVec4(0.61f, 0.61f, 0.61f, 1.00f);
		colors[ImGuiCol_SliderGrab]             = ImVec4(0.41f, 0.41f, 0.41f, 1.00f);
		colors[ImGuiCol_SliderGrabActive]       = ImVec4(0.53f, 0.53f, 0.53f, 1.00f);
		colors[ImGuiCol_Button]                 = ImVec4(0.35f, 0.35f, 0.35f, 1.00f);
		colors[ImGuiCol_ButtonHovered]          = ImVec4(0.45f, 0.45f, 0.45f, 1.00f);
		colors[ImGuiCol_ButtonActive]           = ImVec4(0.52f, 0.52f, 0.52f, 1.00f);
		colors[ImGuiCol_Header]                 = ImVec4(0.35f, 0.35f, 0.35f, 1.00f);
		colors[ImGuiCol_HeaderHovered]          = ImVec4(0.45f, 0.45f, 0.45f, 1.00f);
		colors[ImGuiCol_HeaderActive]           = ImVec4(0.53f, 0.53f, 0.53f, 1.00f);
		colors[ImGuiCol_Separator]              = ImVec4(0.53f, 0.53f, 0.57f, 1.00f);
		colors[ImGuiCol_SeparatorHovered]       = ImVec4(0.53f, 0.53f, 0.53f, 1.00f);
		colors[ImGuiCol_SeparatorActive]        = ImVec4(0.63f, 0.63f, 0.63f, 1.00f);
		colors[ImGuiCol_ResizeGrip]             = ImVec4(0.41f, 0.41f, 0.41f, 1.00f);
		colors[ImGuiCol_ResizeGripHovered]      = ImVec4(0.52f, 0.52f, 0.52f, 1.00f);
		colors[ImGuiCol_ResizeGripActive]       = ImVec4(0.63f, 0.63f, 0.63f, 1.00f);
		colors[ImGuiCol_Tab]                    = ImVec4(0.18f, 0.18f, 0.18f, 1.00f);
		colors[ImGuiCol_TabHovered]             = ImVec4(0.39f, 0.39f, 0.39f, 1.00f);
		colors[ImGuiCol_TabActive]              = ImVec4(0.39f, 0.39f, 0.39f, 1.00f);

		style.WindowBorderSize  = 0.0f;
		style.FrameBorderSize   = 1.0f;
		style.ChildBorderSize   = 1.0f;
		style.PopupBorderSize   = 1.0f;
		style.TabBorderSize     = 1.0f;
		style.TabBarBorderSize  = 1.0f;

		style.WindowRounding    = 4.0f;
		style.ChildRounding     = 1.0f;
		style.FrameRounding     = 1.0f;
		style.PopupRounding     = 3.0f;
		style.ScrollbarRounding = 1.0f;
		style.TabRounding       = 1.0f;

		style.ItemSpacing       = ImVec2(5, 4);
		style.FramePadding      = ImVec2(4, 4);
		style.WindowPadding     = ImVec2(5, 4);
		break;
	}
	case ImGuiStyle_t::MODERN:
	default:
	{
		// Skyhook Borderless Tonal Elevation / Apex Crimson Theme (Zero Hard Lines)
		colors[ImGuiCol_Text]                   = ImVec4(0.941f, 0.953f, 0.973f, 1.00f);
		colors[ImGuiCol_TextDisabled]           = ImVec4(0.557f, 0.600f, 0.678f, 1.00f);
		colors[ImGuiCol_TextSelectedBg]         = ImVec4(0.882f, 0.255f, 0.255f, 0.30f);

		colors[ImGuiCol_WindowBg]               = ImVec4(0.043f, 0.051f, 0.067f, 1.00f);
		colors[ImGuiCol_ChildBg]                = ImVec4(0.075f, 0.090f, 0.122f, 1.00f);
		colors[ImGuiCol_PopupBg]                = ImVec4(0.086f, 0.106f, 0.145f, 1.00f);

		// Ultra-subtle glass rim on windows only; frames/cards use zero borders
		colors[ImGuiCol_Border]                 = ImVec4(1.00f, 1.00f, 1.00f, 0.055f);
		colors[ImGuiCol_BorderShadow]           = ImVec4(0.00f, 0.00f, 0.00f, 0.00f);

		colors[ImGuiCol_FrameBg]                = ImVec4(0.039f, 0.047f, 0.067f, 1.00f);
		colors[ImGuiCol_FrameBgHovered]         = ImVec4(0.059f, 0.071f, 0.098f, 1.00f);
		colors[ImGuiCol_FrameBgActive]          = ImVec4(0.075f, 0.090f, 0.125f, 1.00f);

		colors[ImGuiCol_TitleBg]                = ImVec4(0.055f, 0.067f, 0.090f, 1.00f);
		colors[ImGuiCol_TitleBgActive]          = ImVec4(0.055f, 0.067f, 0.090f, 1.00f);
		colors[ImGuiCol_TitleBgCollapsed]       = ImVec4(0.055f, 0.067f, 0.090f, 0.90f);
		colors[ImGuiCol_MenuBarBg]              = ImVec4(0.055f, 0.067f, 0.090f, 1.00f);

		colors[ImGuiCol_ScrollbarBg]            = ImVec4(0.00f, 0.00f, 0.00f, 0.00f);
		colors[ImGuiCol_ScrollbarGrab]          = ImVec4(1.00f, 1.00f, 1.00f, 0.14f);
		colors[ImGuiCol_ScrollbarGrabHovered]   = ImVec4(1.00f, 1.00f, 1.00f, 0.24f);
		colors[ImGuiCol_ScrollbarGrabActive]    = ImVec4(0.882f, 0.255f, 0.255f, 0.85f);

		colors[ImGuiCol_CheckMark]              = ImVec4(0.949f, 0.329f, 0.329f, 1.00f);
		colors[ImGuiCol_CheckboxSelectedBg]     = ImVec4(0.882f, 0.255f, 0.255f, 0.20f);
		colors[ImGuiCol_SliderGrab]             = ImVec4(0.882f, 0.255f, 0.255f, 1.00f);
		colors[ImGuiCol_SliderGrabActive]       = ImVec4(0.949f, 0.329f, 0.329f, 1.00f);

		colors[ImGuiCol_Button]                 = ImVec4(0.114f, 0.137f, 0.184f, 1.00f);
		colors[ImGuiCol_ButtonHovered]          = ImVec4(0.153f, 0.184f, 0.247f, 1.00f);
		colors[ImGuiCol_ButtonActive]           = ImVec4(0.184f, 0.220f, 0.294f, 1.00f);

		colors[ImGuiCol_Header]                 = ImVec4(0.882f, 0.255f, 0.255f, 0.16f);
		colors[ImGuiCol_HeaderHovered]          = ImVec4(1.00f, 1.00f, 1.00f, 0.06f);
		colors[ImGuiCol_HeaderActive]           = ImVec4(0.882f, 0.255f, 0.255f, 0.26f);

		colors[ImGuiCol_Separator]              = ImVec4(1.00f, 1.00f, 1.00f, 0.05f);
		colors[ImGuiCol_SeparatorHovered]       = ImVec4(0.882f, 0.255f, 0.255f, 0.45f);
		colors[ImGuiCol_SeparatorActive]        = ImVec4(0.882f, 0.255f, 0.255f, 0.80f);

		colors[ImGuiCol_ResizeGrip]             = ImVec4(1.00f, 1.00f, 1.00f, 0.00f);
		colors[ImGuiCol_ResizeGripHovered]      = ImVec4(0.882f, 0.255f, 0.255f, 0.45f);
		colors[ImGuiCol_ResizeGripActive]       = ImVec4(0.882f, 0.255f, 0.255f, 0.80f);

		colors[ImGuiCol_Tab]                    = ImVec4(0.055f, 0.067f, 0.090f, 1.00f);
		colors[ImGuiCol_TabHovered]             = ImVec4(0.114f, 0.137f, 0.184f, 1.00f);
		colors[ImGuiCol_TabActive]              = ImVec4(0.114f, 0.137f, 0.184f, 1.00f);
		colors[ImGuiCol_TabUnfocused]           = ImVec4(0.055f, 0.067f, 0.090f, 1.00f);
		colors[ImGuiCol_TabUnfocusedActive]     = ImVec4(0.094f, 0.114f, 0.153f, 1.00f);

		colors[ImGuiCol_TableHeaderBg]          = ImVec4(0.059f, 0.071f, 0.098f, 1.00f);
		colors[ImGuiCol_TableBorderStrong]      = ImVec4(0.00f, 0.00f, 0.00f, 0.00f);
		colors[ImGuiCol_TableBorderLight]       = ImVec4(1.00f, 1.00f, 1.00f, 0.04f);
		colors[ImGuiCol_TableRowBg]             = ImVec4(0.00f, 0.00f, 0.00f, 0.00f);
		colors[ImGuiCol_TableRowBgAlt]          = ImVec4(1.00f, 1.00f, 1.00f, 0.015f);

		colors[ImGuiCol_NavHighlight]           = ImVec4(0.882f, 0.255f, 0.255f, 0.70f);
		colors[ImGuiCol_ModalWindowDimBg]       = ImVec4(0.02f, 0.02f, 0.03f, 0.65f);

		// Zero hard borders on frames, cards, popups, tabs
		style.WindowBorderSize   = 1.0f;
		style.FrameBorderSize    = 0.0f;
		style.ChildBorderSize    = 0.0f;
		style.PopupBorderSize    = 0.0f;
		style.TabBorderSize      = 0.0f;
		style.TabBarBorderSize   = 0.0f;

		style.WindowRounding     = 10.0f;
		style.ChildRounding      = 8.0f;
		style.FrameRounding      = 6.0f;
		style.PopupRounding      = 8.0f;
		style.ScrollbarRounding  = 6.0f;
		style.GrabRounding       = 6.0f;
		style.TabRounding        = 6.0f;

		style.WindowPadding      = ImVec2(0.0f, 0.0f);
		style.FramePadding       = ImVec2(10.0f, 7.0f);
		style.ItemSpacing        = ImVec2(8.0f, 8.0f);
		style.ItemInnerSpacing   = ImVec2(6.0f, 4.0f);
		style.CellPadding        = ImVec2(10.0f, 7.0f);
		style.ScrollbarSize      = 7.0f;
		style.GrabMinSize        = 12.0f;
		style.WindowTitleAlign   = ImVec2(0.0f, 0.5f);
		style.WindowMenuButtonPosition = ImGuiDir_None;
		break;
	}
	}
}
