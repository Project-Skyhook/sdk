//=============================================================================//
// 
// Purpose: Dear ImGui engine implementation (Skyhook Source 2-style overlay)
// 
//=============================================================================//

#include "imgui/misc/imgui_snapshot.h"
#include "engine/sys_mainwind.h"
#include "windows/id3dx.h"

#include "tier1/keyvalues.h"
#include "filesystem/filesystem.h"
#include "inputsystem/inputsystem.h"
#include "imgui_system.h"
#include "skyhook_ui.h"
#include "imgui/misc/ImGuiNotify.hpp"
#include "networksystem/hostmigration.h"

static ConVar cl_opt_imgui_idle_skip("cl_opt_imgui_idle_skip", "1", FCVAR_RELEASE,
	"Skip Dear ImGui per-frame setup, Win32 polling, and main-thread DXGI_PRESENT_TEST when no overlay or notification is active.");

//-----------------------------------------------------------------------------
// Constructors/Destructors.
//-----------------------------------------------------------------------------
CImguiSystem::CImguiSystem()
	: m_uiFont(nullptr)
	, m_boldFont(nullptr)
	, m_monoFont(nullptr)
	, m_enabled(false)
	, m_initialized(false)
	, m_isOccluded(false)
	, m_hasActiveSurfaceThisFrame(false)
	, m_hasInputFocus(false)
	, m_wantsMouseDuringLastClick(true)
	, m_skippedIdleFrame(false)
	, m_idleGraceFrames(2)
	, m_hasNewFrame(false)
	, m_repeatFrame(false)
{
}

//-----------------------------------------------------------------------------
// Initializes the imgui system. If this fails, false would be returned and the
// implementation won't run.
//-----------------------------------------------------------------------------
bool CImguiSystem::Init()
{
	Assert(ThreadInMainThread(), "CImguiSystem::Init() should only be called from the main thread!");
	Assert(!IsInitialized(), "CImguiSystem::Init() called recursively?");

	Assert(IsEnabled(), "CImguiSystem::Init() called while system was disabled!");

	///////////////////////////////////////////////////////////////////////////
	IMGUI_CHECKVERSION();
	ImGuiContext* const context = ImGui::CreateContext();

	if (!context)
	{
		m_enabled = false;
		return false;
	}

	AUTO_LOCK(m_snapshotBufferMutex);
	AUTO_LOCK(m_inputEventQueueMutex);

	// This is required to disable the ctrl+tab menu as some users use this
	// shortcut for other things in-game. See: https://github.com/ocornut/imgui/issues/4828
	context->ConfigNavWindowingKeyNext = 0;
	context->ConfigNavWindowingKeyPrev = 0;

	ImGuiViewport* const vp = ImGui::GetMainViewport();
	vp->PlatformHandleRaw = g_pGame->GetWindow();

	SetupIO();

	if (!ImGui_ImplWin32_Init(g_pGame->GetWindow()))
	{
		Assert(0);
		ImGui::DestroyContext(context);

		m_enabled = false;
		return false;
	}

	if (!ImGui_ImplDX11_Init(D3D11Device(), D3D11DeviceContext()))
	{
		Assert(0);

		ImGui_ImplWin32_Shutdown();
		ImGui::DestroyContext(context);

		m_enabled = false;
		return false;
	}

	m_initialized = true;
	m_hasNewFrame = false;

	return true;
}

//-----------------------------------------------------------------------------
// Shuts the imgui system down, frees all allocated buffers.
//-----------------------------------------------------------------------------
void CImguiSystem::Shutdown()
{
	Assert(ThreadInMainThread(), "CImguiSystem::Shutdown() should only be called from the main thread!");
	Assert(IsInitialized(), "CImguiSystem::Shutdown() called recursively?");

	Assert(IsEnabled(), "CImguiSystem::Shutdown() called while system was disabled!");

	AUTO_LOCK(m_snapshotBufferMutex);
	AUTO_LOCK(m_inputEventQueueMutex);

	ImGui_ImplDX11_Shutdown();
	ImGui_ImplWin32_Shutdown();

	m_snapshotData.Clear();
	ImGui::DestroyContext();

	m_uiFont = nullptr;
	m_boldFont = nullptr;
	m_monoFont = nullptr;

	m_initialized = false;
	m_hasNewFrame = false;

	m_surfaceList.Purge();
}

//-----------------------------------------------------------------------------
// Sets the imgui system IO up.
//-----------------------------------------------------------------------------
void CImguiSystem::SetupIO()
{
	ImGuiIO& io = ImGui::GetIO();
	io.ConfigFlags |= ImGuiConfigFlags_IsSRGB;

	io.IniFilename = "platform\\cfg\\user\\imgui.ini";
	io.LogFilename = "platform\\logs\\imgui_log.txt";

	SetupFonts();
}

//-----------------------------------------------------------------------------
// Retrieves glyph range by name
//-----------------------------------------------------------------------------
static const ImWchar* ImguiSystem_GetGlyphRangeForName(const char* const range, ImGuiIO& io)
{
	if (V_strcmp(range, "latin") == 0)
		return io.Fonts->GetGlyphRangesDefault();
	if (V_strcmp(range, "greek") == 0)
		return io.Fonts->GetGlyphRangesGreek();
	if (V_strcmp(range, "korean") == 0)
		return io.Fonts->GetGlyphRangesKorean();
	if (V_strcmp(range, "japanese") == 0)
		return io.Fonts->GetGlyphRangesJapanese();
	if (V_strcmp(range, "tchinese") == 0)
		return io.Fonts->GetGlyphRangesChineseFull();
	if (V_strcmp(range, "schinese") == 0)
		return io.Fonts->GetGlyphRangesChineseSimplifiedCommon();
	if (V_strcmp(range, "cyrillic") == 0)
		return io.Fonts->GetGlyphRangesCyrillic();
	if (V_strcmp(range, "thai") == 0)
		return io.Fonts->GetGlyphRangesThai();
	if (V_strcmp(range, "vietnamese") == 0)
		return io.Fonts->GetGlyphRangesVietnamese();

	return nullptr;
}

static ImFont* LoadSystemFontWithCodicons(ImGuiIO& io, const char* const* candidates, size_t numCandidates, float sizePx, float iconSizePx)
{
	char winDir[MAX_PATH]{};
	if (GetWindowsDirectoryA(winDir, sizeof(winDir)) == 0)
		return nullptr;

	ImFont* loaded = nullptr;
	for (size_t i = 0; i < numCandidates; ++i)
	{
		char fullPath[MAX_PATH];
		V_snprintf(fullPath, sizeof(fullPath), "%s\\Fonts\\%s", winDir, candidates[i]);
		if (GetFileAttributesA(fullPath) != INVALID_FILE_ATTRIBUTES)
		{
			ImFontConfig cfg;
			cfg.OversampleH = 2;
			cfg.OversampleV = 2;
			cfg.PixelSnapH = true;

			loaded = io.Fonts->AddFontFromFileTTF(fullPath, sizePx, &cfg);
			if (loaded)
				break;
		}
	}

	if (loaded)
	{
		static const ImWchar kCodiconRanges[] = { ICON_MIN_CI, ICON_MAX_16_CI, 0 };
		ImFontConfig iconCfg;
		iconCfg.MergeMode = true;
		iconCfg.OversampleH = 2;
		iconCfg.OversampleV = 2;
		iconCfg.PixelSnapH = true;
		iconCfg.GlyphMinAdvanceX = iconSizePx;
		iconCfg.GlyphOffset = ImVec2(0.0f, 2.0f);

		io.Fonts->AddFontFromMemoryCompressedBase85TTF(Codicons_compressed_data, iconSizePx, &iconCfg, kCodiconRanges);
	}

	return loaded;
}

//-----------------------------------------------------------------------------
// Parses the font configuration and sets it up for the imgui system
//-----------------------------------------------------------------------------
void CImguiSystem::SetupFonts()
{
	static const char* const configFilePath = "resource/imgui_fonts.txt";
	KeyValues configKV("ImguiFonts");
	ImGuiIO& io = ImGui::GetIO();

	if (configKV.LoadFromFile(FileSystem(), configFilePath, "GAME"))
	{
		ImVector<ImWchar> rangesArray[IMGUI_SYSTEM_MAX_FONTS];

		int i = 0;
		bool ranFirst = false;

		for (KeyValues* pSubKey = configKV.GetFirstSubKey(); pSubKey != nullptr; pSubKey = pSubKey->GetNextKey())
		{
			if (i >= IMGUI_SYSTEM_MAX_FONTS)
				Error(eDLL_T::ENGINE, EXIT_FAILURE, "%s: file \"%s\" lists too many fonts; increase IMGUI_SYSTEM_MAX_FONTS!\n", __FUNCTION__, configFilePath);

			const char* const fontFileName = pSubKey->GetName();
			const float fontSizePixels = pSubKey->GetFloat("size", 15);

			ImVector<ImWchar>& ranges = rangesArray[i++]; bool hasRange = false;
			KeyValues* const rangesKV = pSubKey->FindKey("ranges");

			if (rangesKV)
			{
				ImFontGlyphRangesBuilder builder;

				for (KeyValues* pSubRange = rangesKV->GetFirstSubKey(); pSubRange != nullptr; pSubRange = pSubRange->GetNextKey())
				{
					const char* const rangeName = pSubRange->GetString();
					const ImWchar* const range = ImguiSystem_GetGlyphRangeForName(rangeName, io);

					if (!range)
						Error(eDLL_T::ENGINE, EXIT_FAILURE, "%s: glyph range \"%s\" doesn't exist!\n", __FUNCTION__, rangeName);

					builder.AddRanges(range);
					hasRange = true;
				}

				if (hasRange)
					builder.BuildRanges(&ranges);
			}

			LoadFont(fontFileName, ranFirst, fontSizePixels, hasRange ? ranges.Data : nullptr);
			ranFirst = true;
		}

		ImFontConfig config;
		config.MergeMode = true;
		config.OversampleH = 2;
		config.OversampleV = 2;
		io.Fonts->AddFontFromMemoryCompressedBase85TTF(Codicons_compressed_data, 15.f, &config);

		m_uiFont = io.Fonts->Fonts.Size > 0 ? io.Fonts->Fonts[0] : nullptr;
		m_boldFont = m_uiFont;
		m_monoFont = m_uiFont;
		return;
	}

	// Modern Source 2 / Windows native typography with merged Codicons.
	static const char* const kUiCandidates[] = { "segoeui.ttf", "arial.ttf" };
	static const char* const kBoldCandidates[] = { "segoeuib.ttf", "arialbd.ttf" };
	static const char* const kMonoCandidates[] = { "CascadiaMono.ttf", "consola.ttf", "lucon.ttf" };

	m_uiFont = LoadSystemFontWithCodicons(io, kUiCandidates, SDK_ARRAYSIZE(kUiCandidates), 15.5f, 14.5f);
	if (!m_uiFont)
	{
		m_uiFont = io.Fonts->AddFontDefault();
		static const ImWchar kCodiconRanges[] = { ICON_MIN_CI, ICON_MAX_16_CI, 0 };
		ImFontConfig iconCfg;
		iconCfg.MergeMode = true;
		iconCfg.OversampleH = 2;
		iconCfg.OversampleV = 2;
		io.Fonts->AddFontFromMemoryCompressedBase85TTF(Codicons_compressed_data, 14.0f, &iconCfg, kCodiconRanges);
	}

	m_boldFont = LoadSystemFontWithCodicons(io, kBoldCandidates, SDK_ARRAYSIZE(kBoldCandidates), 15.5f, 14.5f);
	m_monoFont = LoadSystemFontWithCodicons(io, kMonoCandidates, SDK_ARRAYSIZE(kMonoCandidates), 13.5f, 13.5f);

	io.FontDefault = m_uiFont;
}

//-----------------------------------------------------------------------------
// Loads the font to be used for the imgui system.
//-----------------------------------------------------------------------------
void CImguiSystem::LoadFont(const char* const fontPath, const bool mergeMode, const float sizePixels, ImWchar* const ranges) const
{
	FileHandle_t fontFile = FileSystem()->Open(fontPath, "rb", "GAME");

	if (fontFile == FILESYSTEM_INVALID_HANDLE)
		Error(eDLL_T::ENGINE, EXIT_FAILURE, "%s: font file \"%s\" couldn't be opened!\n", __FUNCTION__, fontPath);

	const ssize_t fontSize = FileSystem()->Size(fontFile);

	if (fontSize <= 100)
		Error(eDLL_T::ENGINE, EXIT_FAILURE, "%s: font file \"%s\" appears truncated!\n", __FUNCTION__, fontPath);

	// NOTE: shouldn't be deleted! Dear ImGui needs it internally.
	u8* const fontBuf = new u8[fontSize];

	FileSystem()->Read(fontBuf, fontSize, fontFile);
	FileSystem()->Close(fontFile);

	ImFontConfig config;
	config.MergeMode = mergeMode;
	config.OversampleH = 2;
	config.OversampleV = 2;

	ImGuiIO& io = ImGui::GetIO();
	io.Fonts->AddFontFromMemoryTTF(fontBuf, (int)fontSize, sizePixels, &config, ranges);
}

//-----------------------------------------------------------------------------
// Add an imgui surface.
//-----------------------------------------------------------------------------
void CImguiSystem::AddSurface(CImguiSurface* const surface)
{
	Assert(IsInitialized());
	m_surfaceList.AddToTail(surface);
}

//-----------------------------------------------------------------------------
// Remove an imgui surface.
//-----------------------------------------------------------------------------
void CImguiSystem::RemoveSurface(CImguiSurface* const surface)
{
	Assert(!IsInitialized());
	const int idx = m_surfaceList.Find(surface);

	if (idx != m_surfaceList.InvalidIndex())
		m_surfaceList.Remove(idx);
	else
		Assert(0);
}

inline void ImGuiSystem_RenderNotifications()
{
	ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 3.f);
	ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.f);
	ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.208f, 0.220f, 0.235f, 1.00f));
	ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0.00f, 0.00f, 0.00f, 0.00f));

	ImGui::RenderNotifications();

	ImGui::PopStyleColor(2);
	ImGui::PopStyleVar(2);
}

//-----------------------------------------------------------------------------
// Draws the ImGui panels and applies all queued input events.
//-----------------------------------------------------------------------------
void CImguiSystem::SampleFrame()
{
	Assert(ThreadInMainThread(), "CImguiSystem::SampleFrame() should only be called from the main thread!");
	Assert(IsInitialized());

	m_skippedIdleFrame = false;

	// Fast zero-overhead idle path during normal gameplay when no overlay surface,
	// host migration banner, or toast notification is visible. Avoids per-frame
	// ImGui_ImplWin32_NewFrame (20+ Win32 syscalls), input mutex contention, and
	// ImGui::NewFrame/Render work at 144-300 FPS.
	if (cl_opt_imgui_idle_skip.GetBool() && !m_hasInputFocus && !g_HostMigration.IsMigrating() && ImGui::notifications.empty())
	{
		bool anySurfaceNeedsRender = false;
		FOR_EACH_VEC(m_surfaceList, i)
		{
			CImguiSurface* const surface = m_surfaceList[i];
			surface->RunIdleTick();
			if (surface->IsActivated() || surface->IsVisible())
				anySurfaceNeedsRender = true;
		}

		if (!anySurfaceNeedsRender)
		{
			if (m_idleGraceFrames <= 0)
			{
				m_hasActiveSurfaceThisFrame = false;
				m_skippedIdleFrame = true;
				return;
			}
			--m_idleGraceFrames;
		}
		else
		{
			m_idleGraceFrames = 2;
		}
	}
	else
	{
		m_idleGraceFrames = 2;
	}

	UpdateOcclusionStatus();

	if (m_isOccluded)
	{
		bool active = false;

		FOR_EACH_VEC(m_surfaceList, i)
		{
			if ((m_surfaceList[i])->IsActivated())
			{
				active = true;
				break;
			}
		}

		m_hasActiveSurfaceThisFrame = active;
		return;
	}

	ImGui_ImplDX11_NewFrame();

	{
		AUTO_LOCK(m_inputEventQueueMutex);

		ImGui_ImplWin32_NewFrame();
		ImGui::NewFrame();
	}

	ClampActiveWindowToScreenRect();

	const ImGuiIO& io = ImGui::GetIO();
	bool closeAll = false;

	if (ImGui::IsMouseClicked(ImGuiMouseButton_Left))
	{
		m_wantsMouseDuringLastClick = io.WantCaptureMouse;
	}
	else if (!m_wantsMouseDuringLastClick && ImGui::IsMouseReleased(ImGuiMouseButton_Left))
	{
		m_wantsMouseDuringLastClick = true;
		closeAll = true;
	}

	int numActiveSurfaces = 0;

	FOR_EACH_VEC(m_surfaceList, i)
	{
		CImguiSurface* const surface = m_surfaceList[i];
		surface->RunFrame();

		if (surface->IsActivated())
		{
			if (closeAll)
				surface->SetActive(false);
			else
				numActiveSurfaces++;
		}
	}

	m_hasActiveSurfaceThisFrame = numActiveSurfaces > 0;
	const bool shouldHaveInputFocus = m_hasActiveSurfaceThisFrame;

	if (m_hasInputFocus != shouldHaveInputFocus)
	{
		g_pInputSystem->EnableInput(!shouldHaveInputFocus);
		m_hasInputFocus = shouldHaveInputFocus;

		DevMsg(eDLL_T::ENGINE, "%s: input focus to imgui system has been %s\n",
			__FUNCTION__, shouldHaveInputFocus ? "enabled" : "disabled");
	}

	// Render sleek CS2/Source 2 Panorama Host Migration panel matching Skyhook console & server browser
	// directly over the frozen live 3D frame.
	{
		const HostMigrationOverlayInfo_t info = g_HostMigration.GetOverlayInfo();
		if (info.active)
		{
			const ImVec2 disp = io.DisplaySize;
			if (disp.x > 1.0f && disp.y > 1.0f)
			{
				if (info.canCancel && ImGui::IsKeyPressed(ImGuiKey_Escape, false))
				{
					g_HostMigration.AbortToLobby("Cancelled by player");
				}
				else if (ImDrawList* const dl = ImGui::GetForegroundDrawList())
				{
					// Subtle matte dim scrim so the frozen 3D match frame stays visible behind the panel.
					dl->AddRectFilled(ImVec2(0.0f, 0.0f), disp, IM_COL32(10, 12, 15, 118));

					const float cardW = (std::min)(500.0f, disp.x - 48.0f);
					const float headerH = 38.0f;
					const float footerH = 34.0f;
					const float bodyH = 114.0f;
					const float cardH = headerH + bodyH + footerH;
					const float rounding = 4.0f;

					const ImVec2 cMin(std::floor((disp.x - cardW) * 0.5f), std::floor((disp.y - cardH) * 0.5f));
					const ImVec2 cMax(cMin.x + cardW, cMin.y + cardH);

					// Soft multi-pass elevation shadow (zero hard outline, matching browser/console).
					dl->AddRectFilled(ImVec2(cMin.x - 10.0f, cMin.y - 6.0f), ImVec2(cMax.x + 10.0f, cMax.y + 14.0f), IM_COL32(0, 0, 0, 52), rounding + 6.0f);
					dl->AddRectFilled(ImVec2(cMin.x - 4.0f, cMin.y - 2.0f), ImVec2(cMax.x + 4.0f, cMax.y + 6.0f), IM_COL32(0, 0, 0, 88), rounding + 3.0f);

					// Main matte charcoal body (#212325)
					dl->AddRectFilled(cMin, cMax, SkyhookUI::ToU32(SkyhookUI::kWindowBg, 0.97f), rounding);

					// CS2-style elevated header bar (#383A3D)
					const ImVec2 hMax(cMax.x, cMin.y + headerH);
					dl->AddRectFilled(cMin, hMax, SkyhookUI::ToU32(SkyhookUI::kHeaderBg, 1.0f), rounding, ImDrawFlags_RoundCornersTop);

					// Header left: "SKYHOOK  |  HOST MIGRATION"
					ImFont* const boldF = m_boldFont ? m_boldFont : ImGui::GetFont();
					ImFont* const uiF   = m_uiFont   ? m_uiFont   : ImGui::GetFont();
					ImFont* const monoF = m_monoFont ? m_monoFont : uiF;

					const float hTextY = cMin.y + (headerH - 14.0f) * 0.5f;
					dl->AddText(boldF, 13.5f, ImVec2(cMin.x + 16.0f, hTextY), SkyhookUI::ToU32(SkyhookUI::kTextPrimary), "SKYHOOK");
					const ImVec2 brandSz = boldF->CalcTextSizeA(13.5f, FLT_MAX, 0.0f, "SKYHOOK");
					const float sepX = cMin.x + 16.0f + brandSz.x + 11.0f;
					dl->AddLine(ImVec2(sepX, cMin.y + 11.0f), ImVec2(sepX, hMax.y - 11.0f), SkyhookUI::ToU32(SkyhookUI::kTextDim, 0.55f), 1.0f);
					dl->AddText(uiF, 13.5f, ImVec2(sepX + 11.0f, hTextY), SkyhookUI::ToU32(SkyhookUI::kTextMuted), "HOST MIGRATION");

					// Header right: SDR badge + elapsed timer
					char timeBuf[32];
					V_snprintf(timeBuf, sizeof(timeBuf), "%.1fs", info.elapsedSeconds);
					const ImVec2 timeSz = monoF->CalcTextSizeA(12.5f, FLT_MAX, 0.0f, timeBuf);
					const float timeX = cMax.x - 16.0f - timeSz.x;
					dl->AddText(monoF, 12.5f, ImVec2(timeX, cMin.y + (headerH - timeSz.y) * 0.5f), SkyhookUI::ToU32(SkyhookUI::kTextMuted), timeBuf);

					const ImVec2 sdrSz = boldF->CalcTextSizeA(11.5f, FLT_MAX, 0.0f, "SDR");
					const float pillW = sdrSz.x + 18.0f;
					const float pillH = 20.0f;
					const ImVec2 pillMin(timeX - 12.0f - pillW, cMin.y + (headerH - pillH) * 0.5f);
					const ImVec2 pillMax(pillMin.x + pillW, pillMin.y + pillH);
					dl->AddRectFilled(pillMin, pillMax, SkyhookUI::ToU32(SkyhookUI::kRecessedBg, 0.90f), 3.0f);
					dl->AddCircleFilled(ImVec2(pillMin.x + 7.5f, (pillMin.y + pillMax.y) * 0.5f), 2.8f, SkyhookUI::ToU32(SkyhookUI::kGreen));
					dl->AddText(boldF, 11.5f, ImVec2(pillMin.x + 13.5f, pillMin.y + (pillH - sdrSz.y) * 0.5f), SkyhookUI::ToU32(SkyhookUI::kGreenSoftText), "SDR");

					// Body section
					const float bodyTop = hMax.y;
					const float t = static_cast<float>(ImGui::GetTime());

					// Crisp animated ring spinner in neutral white-silver accent
					const ImVec2 spinCenter(cMin.x + 28.0f, bodyTop + 31.0f);
					const float spinR = 10.5f;
					dl->AddCircle(spinCenter, spinR, SkyhookUI::ToU32(SkyhookUI::kAccentFill, 0.85f), 24, 2.2f);
					dl->PathArcTo(spinCenter, spinR, t * 4.2f, t * 4.2f + 2.15f, 20);
					const bool isRestoring = (info.state == HostMigrationState_e::HM_RESTORING);
					const ImVec4 activeCol = isRestoring ? SkyhookUI::kGreen : SkyhookUI::kAccent;
					dl->PathStroke(SkyhookUI::ToU32(activeCol), 0, 2.4f);

					// Headline + status detail
					dl->AddText(boldF, 16.5f, ImVec2(cMin.x + 50.0f, bodyTop + 14.0f), SkyhookUI::ToU32(SkyhookUI::kTextPrimary), info.headline.c_str());
					dl->AddText(uiF, 13.5f, ImVec2(cMin.x + 50.0f, bodyTop + 36.0f), SkyhookUI::ToU32(SkyhookUI::kTextMuted), info.detail.c_str());

					// Recessed info + progress strip (#17191B)
					const ImVec2 stripMin(cMin.x + 16.0f, bodyTop + 62.0f);
					const ImVec2 stripMax(cMax.x - 16.0f, bodyTop + 100.0f);
					dl->AddRectFilled(stripMin, stripMax, SkyhookUI::ToU32(SkyhookUI::kRecessedBg, 1.0f), 3.0f);

					char metaBuf[192];
					V_snprintf(metaBuf, sizeof(metaBuf), "%s  /  %s",
						info.mapName.empty() ? "match" : info.mapName.c_str(),
						info.playlistName.empty() ? "survival" : info.playlistName.c_str());
					dl->AddText(monoF, 12.0f, ImVec2(stripMin.x + 10.0f, stripMin.y + 6.0f), SkyhookUI::ToU32(SkyhookUI::kTextMuted), metaBuf);

					const int pct = static_cast<int>(clamp(info.progress, 0.05f, 0.99f) * 100.0f);
					char pctBuf[16];
					V_snprintf(pctBuf, sizeof(pctBuf), "%d%%", pct);
					const ImVec2 pctSz = monoF->CalcTextSizeA(12.0f, FLT_MAX, 0.0f, pctBuf);
					dl->AddText(monoF, 12.0f, ImVec2(stripMax.x - 10.0f - pctSz.x, stripMin.y + 6.0f), SkyhookUI::ToU32(SkyhookUI::kTextPrimary), pctBuf);

					// Slim rounded progress bar matching SkyhookUI::DrawCapacityBar
					const ImVec2 barMin(stripMin.x + 10.0f, stripMax.y - 10.0f);
					const ImVec2 barMax(stripMax.x - 10.0f, stripMax.y - 6.0f);
					dl->AddRectFilled(barMin, barMax, SkyhookUI::ToU32(SkyhookUI::kCardBg, 1.0f), 2.0f);

					const float pulse = 0.02f * std::sin(t * 4.5f);
					const float frac = clamp(info.progress + pulse, 0.08f, 0.99f);
					const float fillW = (barMax.x - barMin.x) * frac;
					dl->AddRectFilled(barMin, ImVec2(barMin.x + fillW, barMax.y), SkyhookUI::ToU32(activeCol), 2.0f);

					// Subtle footer toolbar (#2B2D30)
					const ImVec2 fMin(cMin.x, cMax.y - footerH);
					dl->AddRectFilled(fMin, cMax, SkyhookUI::ToU32(SkyhookUI::kToolbarBg, 1.0f), rounding, ImDrawFlags_RoundCornersBottom);

					const char* leftNote = "Zero-reload handoff  -  BSP & RPaks pinned in memory";
					const ImVec2 leftSz = uiF->CalcTextSizeA(12.0f, FLT_MAX, 0.0f, leftNote);
					dl->AddText(uiF, 12.0f, ImVec2(fMin.x + 16.0f, fMin.y + (footerH - leftSz.y) * 0.5f), SkyhookUI::ToU32(SkyhookUI::kTextDim), leftNote);

					if (info.canCancel)
					{
						const char* cancelTxt = "Cancel";
						const ImVec2 cancelSz = uiF->CalcTextSizeA(12.0f, FLT_MAX, 0.0f, cancelTxt);
						const float cancelX = cMax.x - 16.0f - cancelSz.x;
						dl->AddText(uiF, 12.0f, ImVec2(cancelX, fMin.y + (footerH - cancelSz.y) * 0.5f), SkyhookUI::ToU32(SkyhookUI::kTextMuted), cancelTxt);

						const ImVec2 escSz = monoF->CalcTextSizeA(11.0f, FLT_MAX, 0.0f, "ESC");
						const float kW = escSz.x + 10.0f;
						const float kH = 18.0f;
						const ImVec2 kMin(cancelX - 6.0f - kW, fMin.y + (footerH - kH) * 0.5f);
						const ImVec2 kMax(kMin.x + kW, kMin.y + kH);
						dl->AddRectFilled(kMin, kMax, SkyhookUI::ToU32(SkyhookUI::kRecessedBg, 1.0f), 2.5f);
						dl->AddText(monoF, 11.0f, ImVec2(kMin.x + 5.0f, kMin.y + (kH - escSz.y) * 0.5f), SkyhookUI::ToU32(SkyhookUI::kTextPrimary), "ESC");
					}
				}
			}
		}
	}

	ImGuiSystem_RenderNotifications();

	ImGui::EndFrame();
	ImGui::Render();
}

//-----------------------------------------------------------------------------
// Copies currently drawn data into the snapshot buffer which is queued to be
// rendered in the render thread.
//-----------------------------------------------------------------------------
void CImguiSystem::SwapBuffers()
{
	Assert(ThreadInMainThread(), "CImguiSystem::SwapBuffers() should only be called from the main thread!");
	Assert(IsInitialized());

	if (m_skippedIdleFrame || m_isOccluded)
		return;

	ImDrawData* const drawData = ImGui::GetDrawData();
	Assert(drawData);

	if (!drawData->CmdListsCount)
		return;

	AUTO_LOCK(m_snapshotBufferMutex);

	m_snapshotData.SnapUsingSwap(drawData, ImGui::GetTime());

	m_hasNewFrame = true;
	m_repeatFrame = true;
}

//-----------------------------------------------------------------------------
// Renders the drawn frame out which has been swapped to the snapshot buffer.
//-----------------------------------------------------------------------------
void CImguiSystem::RenderFrame()
{
	Assert(IsInitialized());

	const bool migrating = g_HostMigration.IsMigrating();
	if (!m_hasNewFrame.exchange(false) && !m_repeatFrame.exchange(false) && !migrating)
		return;

	AUTO_LOCK(m_snapshotBufferMutex);
	if (m_snapshotData.DrawData.CmdListsCount > 0)
		ImGui_ImplDX11_RenderDrawData(&m_snapshotData.DrawData);
}

//-----------------------------------------------------------------------------
// Checks whether we have an active surface.
//-----------------------------------------------------------------------------
bool CImguiSystem::IsSurfaceActive() const
{
	return m_hasActiveSurfaceThisFrame;
}

//-----------------------------------------------------------------------------
// Checks whether our window has been occluded.
//-----------------------------------------------------------------------------
bool CImguiSystem::IsOccluded() const
{
	HWND window = g_pGame->GetWindow();
	return IsIconic(window);
}

//-----------------------------------------------------------------------------
// Updates the window occlusion state.
//-----------------------------------------------------------------------------
void CImguiSystem::UpdateOcclusionStatus()
{
	m_isOccluded = !IsInitialized()
		? true
		: IsOccluded();
}

//-----------------------------------------------------------------------------
// Clamps the cursor to the rect of the game window
//-----------------------------------------------------------------------------
void CImguiSystem::ClampActiveWindowToScreenRect() const
{
	if (!ImGui::IsAnyItemActive() || !ImGui::IsMouseDragging(ImGuiMouseButton_Left))
		return;

	RECT rect;
	if (!GetClientRect(g_pGame->GetWindow(), &rect))
		return;

	POINT pt;
	if (!GetCursorPos(&pt))
		return;

	if (!ScreenToClient(g_pGame->GetWindow(), &pt))
		return;

	if (pt.x < 0 || pt.y < 0 || pt.x >= rect.right || pt.y >= rect.bottom)
		ImGui::ClearActiveID();
}

//-----------------------------------------------------------------------------
// Window procedure handler.
//-----------------------------------------------------------------------------
LRESULT CImguiSystem::MessageHandler(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam)
{
	if (!ImguiSystem()->IsInitialized())
		return NULL;

	AUTO_LOCK(ImguiSystem()->m_inputEventQueueMutex);

	extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);
	return ImGui_ImplWin32_WndProcHandler(hwnd, msg, wParam, lParam);
}

static CImguiSystem s_imguiSystem;

CImguiSystem* ImguiSystem()
{
	return &s_imguiSystem;
}
