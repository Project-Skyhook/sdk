//=====================================================================================//
//
// Purpose: Master for refresh, status bar, console, chat, notify, etc.
//
// $NoKeywords: $
//=====================================================================================//

#include <core/stdafx.h>
#include <engine/sys_dll.h>
#include <engine/gl_screen.h>
#include <vgui/vgui_baseui_interface.h>
#include <networksystem/hostmigration.h>

static __int64 Hk_SCR_BeginLoadingPlaque(void* a1)
{
	// During zero-reload live host migration, keep the frozen 3D world frame
	// visible behind our Host Migration overlay instead of flashing a loading screen.
	if (g_HostMigration.ShouldSuppressLoadingPlaque())
		return 0;

	return v_SCR_BeginLoadingPlaque(a1);
}

//-----------------------------------------------------------------------------
// Purpose: finished loading
//-----------------------------------------------------------------------------
void SCR_EndLoadingPlaque(void)
{
	if (*scr_drawloading)
	{
		*scr_engineevent_loadingstarted = 0;
		g_pEngineVGui->HideLoadingPlaque();
	}
	else if (*gfExtendedError)
	{
		g_pEngineVGui->ShowErrorMessage();
	}
}

void VGL_Screen::Detour(const bool bAttach) const
{
	DetourSetup(&v_SCR_BeginLoadingPlaque, &Hk_SCR_BeginLoadingPlaque, bAttach);
}
