#include "imgui_surface.h"

//-----------------------------------------------------------------------------
// Purpose: 
//-----------------------------------------------------------------------------
CImguiSurface::CImguiSurface()
	: m_surfaceLabel("Surface")
	, m_fadeAlpha(0.0f)
	, m_surfaceStyle(ImGuiStyle_t::NONE)
	, m_initialized(false)
	, m_activated(false)
	, m_rectSet(false)
	, m_reclaimFocus(false)
{}

//-----------------------------------------------------------------------------
// Purpose: fade surface in and out smoothly
//-----------------------------------------------------------------------------
void CImguiSurface::Animate()
{
	const float deltaTime = ImGui::GetIO().DeltaTime;
	const float animSpeed = m_activated 
		? IMGUI_SURFACE_FADE_ANIM_SPEED 
		: -IMGUI_SURFACE_FADE_ANIM_SPEED;

	m_fadeAlpha += animSpeed * deltaTime;
	m_fadeAlpha = ImClamp(m_fadeAlpha, 0.0f, 1.0f);

	// Reclaim focus the next time we activate the panel
	if (!m_activated)
		m_reclaimFocus = true;
}

//-----------------------------------------------------------------------------
// Purpose: sets the surface front-end style
//-----------------------------------------------------------------------------
void CImguiSurface::SetStyleVar()
{
	m_surfaceStyle = g_ImGuiConfig.InitStyle();
}

//-----------------------------------------------------------------------------
// Purpose: sets the surface rect
//-----------------------------------------------------------------------------
void CImguiSurface::SetRect(const float width, const float height,
	const float x, const float y)
{
	if (m_rectSet)
		return;

	ImGui::SetWindowSize(ImVec2(width, height), ImGuiCond_FirstUseEver);
	ImGui::SetWindowPos(ImVec2(x, y), ImGuiCond_FirstUseEver);

	// Ensure saved windows from imgui.ini remain reachable after resolution changes
	const ImGuiViewport* const vp = ImGui::GetMainViewport();
	if (vp && vp->Size.x > 200.0f && vp->Size.y > 200.0f)
	{
		ImVec2 curPos = ImGui::GetWindowPos();
		ImVec2 curSize = ImGui::GetWindowSize();
		const float maxW = ImMax(480.0f, vp->Size.x - 40.0f);
		const float maxH = ImMax(320.0f, vp->Size.y - 40.0f);

		bool adjusted = false;
		if (curSize.x > maxW) { curSize.x = maxW; adjusted = true; }
		if (curSize.y > maxH) { curSize.y = maxH; adjusted = true; }

		if (curPos.x + curSize.x < vp->Pos.x + 120.0f || curPos.x > vp->Pos.x + vp->Size.x - 120.0f)
		{
			curPos.x = vp->Pos.x + ImMax(20.0f, (vp->Size.x - curSize.x) * 0.5f);
			adjusted = true;
		}
		if (curPos.y < vp->Pos.y || curPos.y > vp->Pos.y + vp->Size.y - 80.0f)
		{
			curPos.y = vp->Pos.y + ImMax(20.0f, (vp->Size.y - curSize.y) * 0.5f);
			adjusted = true;
		}

		if (adjusted)
		{
			ImGui::SetWindowSize(curSize, ImGuiCond_Always);
			ImGui::SetWindowPos(curPos, ImGuiCond_Always);
		}
	}

	m_rectSet = true;
}
