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
#include "imgui/misc/ImGuiNotify.hpp"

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
		io.Fonts->Build();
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
	io.Fonts->Build();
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
	ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 6.f);
	ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 1.f);
	ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.086f, 0.090f, 0.106f, 0.97f));
	ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0.180f, 0.192f, 0.228f, 0.90f));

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

	if (m_isOccluded)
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

	if (!m_hasNewFrame.exchange(false) && !m_repeatFrame.exchange(false))
		return;

	AUTO_LOCK(m_snapshotBufferMutex);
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
