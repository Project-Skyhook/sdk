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
		// Skyhook Minimal Obsidian / Source 2 Monochrome Dark Theme
		colors[ImGuiCol_Text]                   = ImVec4(0.90f, 0.91f, 0.93f, 1.00f);
		colors[ImGuiCol_TextDisabled]           = ImVec4(0.47f, 0.49f, 0.55f, 1.00f);
		colors[ImGuiCol_TextSelectedBg]         = ImVec4(0.42f, 0.45f, 0.52f, 0.42f);

		colors[ImGuiCol_WindowBg]               = ImVec4(0.086f, 0.090f, 0.106f, 0.98f);
		colors[ImGuiCol_ChildBg]                = ImVec4(0.047f, 0.051f, 0.063f, 0.99f);
		colors[ImGuiCol_PopupBg]                = ImVec4(0.094f, 0.100f, 0.118f, 0.98f);

		colors[ImGuiCol_Border]                 = ImVec4(0.153f, 0.161f, 0.192f, 0.92f);
		colors[ImGuiCol_BorderShadow]           = ImVec4(0.00f, 0.00f, 0.00f, 0.40f);

		colors[ImGuiCol_FrameBg]                = ImVec4(0.055f, 0.059f, 0.075f, 1.00f);
		colors[ImGuiCol_FrameBgHovered]         = ImVec4(0.090f, 0.096f, 0.118f, 1.00f);
		colors[ImGuiCol_FrameBgActive]          = ImVec4(0.118f, 0.125f, 0.153f, 1.00f);

		colors[ImGuiCol_TitleBg]                = ImVec4(0.086f, 0.090f, 0.106f, 1.00f);
		colors[ImGuiCol_TitleBgActive]          = ImVec4(0.098f, 0.104f, 0.122f, 1.00f);
		colors[ImGuiCol_TitleBgCollapsed]       = ImVec4(0.086f, 0.090f, 0.106f, 0.88f);
		colors[ImGuiCol_MenuBarBg]              = ImVec4(0.086f, 0.090f, 0.106f, 1.00f);

		colors[ImGuiCol_ScrollbarBg]            = ImVec4(0.047f, 0.051f, 0.063f, 0.40f);
		colors[ImGuiCol_ScrollbarGrab]          = ImVec4(0.184f, 0.196f, 0.231f, 1.00f);
		colors[ImGuiCol_ScrollbarGrabHovered]   = ImVec4(0.263f, 0.278f, 0.325f, 1.00f);
		colors[ImGuiCol_ScrollbarGrabActive]    = ImVec4(0.353f, 0.373f, 0.431f, 1.00f);

		colors[ImGuiCol_CheckMark]              = ImVec4(0.92f, 0.94f, 0.97f, 1.00f);
		colors[ImGuiCol_CheckboxSelectedBg]     = ImVec4(0.224f, 0.239f, 0.282f, 1.00f);
		colors[ImGuiCol_SliderGrab]             = ImVec4(0.55f, 0.58f, 0.65f, 1.00f);
		colors[ImGuiCol_SliderGrabActive]       = ImVec4(0.80f, 0.83f, 0.88f, 1.00f);

		colors[ImGuiCol_Button]                 = ImVec4(0.125f, 0.133f, 0.161f, 1.00f);
		colors[ImGuiCol_ButtonHovered]          = ImVec4(0.173f, 0.184f, 0.220f, 1.00f);
		colors[ImGuiCol_ButtonActive]           = ImVec4(0.224f, 0.239f, 0.282f, 1.00f);

		colors[ImGuiCol_Header]                 = ImVec4(1.00f, 1.00f, 1.00f, 0.08f);
		colors[ImGuiCol_HeaderHovered]          = ImVec4(1.00f, 1.00f, 1.00f, 0.13f);
		colors[ImGuiCol_HeaderActive]           = ImVec4(1.00f, 1.00f, 1.00f, 0.19f);

		colors[ImGuiCol_Separator]              = ImVec4(0.153f, 0.161f, 0.192f, 0.85f);
		colors[ImGuiCol_SeparatorHovered]       = ImVec4(0.290f, 0.306f, 0.357f, 0.90f);
		colors[ImGuiCol_SeparatorActive]        = ImVec4(0.420f, 0.443f, 0.510f, 1.00f);

		colors[ImGuiCol_ResizeGrip]             = ImVec4(1.00f, 1.00f, 1.00f, 0.08f);
		colors[ImGuiCol_ResizeGripHovered]      = ImVec4(1.00f, 1.00f, 1.00f, 0.26f);
		colors[ImGuiCol_ResizeGripActive]       = ImVec4(1.00f, 1.00f, 1.00f, 0.45f);

		colors[ImGuiCol_Tab]                    = ImVec4(0.086f, 0.090f, 0.106f, 1.00f);
		colors[ImGuiCol_TabHovered]             = ImVec4(0.149f, 0.157f, 0.188f, 1.00f);
		colors[ImGuiCol_TabActive]              = ImVec4(0.165f, 0.176f, 0.212f, 1.00f);
		colors[ImGuiCol_TabUnfocused]           = ImVec4(0.075f, 0.078f, 0.094f, 1.00f);
		colors[ImGuiCol_TabUnfocusedActive]     = ImVec4(0.125f, 0.133f, 0.161f, 1.00f);

		colors[ImGuiCol_TableHeaderBg]          = ImVec4(0.094f, 0.098f, 0.118f, 1.00f);
		colors[ImGuiCol_TableBorderStrong]      = ImVec4(0.153f, 0.161f, 0.192f, 0.90f);
		colors[ImGuiCol_TableBorderLight]       = ImVec4(0.125f, 0.133f, 0.161f, 0.65f);
		colors[ImGuiCol_TableRowBg]             = ImVec4(0.00f, 0.00f, 0.00f, 0.00f);
		colors[ImGuiCol_TableRowBgAlt]          = ImVec4(1.00f, 1.00f, 1.00f, 0.02f);

		colors[ImGuiCol_NavHighlight]           = ImVec4(0.75f, 0.78f, 0.84f, 0.85f);
		colors[ImGuiCol_ModalWindowDimBg]       = ImVec4(0.02f, 0.02f, 0.03f, 0.60f);

		style.WindowBorderSize   = 1.0f;
		style.FrameBorderSize    = 1.0f;
		style.ChildBorderSize    = 1.0f;
		style.PopupBorderSize    = 1.0f;
		style.TabBorderSize      = 0.0f;
		style.TabBarBorderSize   = 1.0f;

		style.WindowRounding     = 6.0f;
		style.ChildRounding      = 4.0f;
		style.FrameRounding      = 4.0f;
		style.PopupRounding      = 6.0f;
		style.ScrollbarRounding  = 5.0f;
		style.GrabRounding       = 4.0f;
		style.TabRounding        = 4.0f;

		style.WindowPadding      = ImVec2(12.0f, 10.0f);
		style.FramePadding       = ImVec2(8.0f, 5.0f);
		style.ItemSpacing        = ImVec2(8.0f, 6.0f);
		style.ItemInnerSpacing   = ImVec2(6.0f, 4.0f);
		style.CellPadding        = ImVec2(10.0f, 6.0f);
		style.ScrollbarSize      = 9.0f;
		style.GrabMinSize        = 10.0f;
		style.WindowTitleAlign   = ImVec2(0.0f, 0.5f);
		style.WindowMenuButtonPosition = ImGuiDir_None;
		break;
	}
	}
}
