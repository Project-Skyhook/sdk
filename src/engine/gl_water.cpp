//=============================================================================//
//
// Purpose: loads the water from the level, and draws it as part of the scene
//
//=============================================================================//
#include "core/stdafx.h"
#include "tier1/cvar.h"
#include "tier1/keyvalues.h"
#include "mathlib/vmatrix.h"
#include "public/globalvars_base.h"
#include "filesystem/filesystem.h"
#include "windows/id3dx.h"
#include "materialsystem/cmatqueuedrendercontext.h"
#include "materialsystem/waterrender.h"
#include "engine/modelloader.h"
#include "engine/client/clientstate.h"
#include "game/client/viewrender.h"
#include "gl_water.h"

static ConVar r_water_rendering_enabled("r_water_rendering_enabled", "1", FCVAR_RELEASE, "Render the water surface on levels that have one.");
static ConVar r_water_wireframe("r_water_wireframe", "0", FCVAR_DEVELOPMENTONLY | FCVAR_CHEAT, "Render the water surface as wireframe.");
static ConVar r_water_draw_mode("r_water_draw_mode", "0", FCVAR_DEVELOPMENTONLY | FCVAR_CHEAT, "Water debug view.", true, 0.0f, true, 3.0f, "0 = shaded; 1 = normals; 2 = wave data; 3 = level of detail");
static ConVar r_water_use_game_camera("r_water_use_game_camera", "1", FCVAR_DEVELOPMENTONLY, "Use the camera and light data the game has bound for its own shaders.");
static ConVar r_water_opacity("r_water_opacity", "0.8", FCVAR_DEVELOPMENTONLY, "Opacity of the water when looking straight down.", true, 0.0f, true, 1.0f);
static ConVar r_water_brightness("r_water_brightness", "1", FCVAR_DEVELOPMENTONLY, "Brightness of the water.", true, 0.0f, false, 0.0f);
static ConVar r_water_wave_height("r_water_wave_height", "1", FCVAR_DEVELOPMENTONLY, "Scale of the simulated waves.", true, 0.0f, true, 4.0f);
static ConVar r_water_shore_wave_height("r_water_shore_wave_height", "36", FCVAR_DEVELOPMENTONLY, "Height of the waves that roll in to the shore.", true, 0.0f, true, 40.0f);

static ConVar r_watersim_enabled_override("r_watersim_enabled_override", "-1", FCVAR_DEVELOPMENTONLY, "Override for the water simulation.", true, -1.0f, true, 1.0f, "-1 = level default; 0 = frozen; 1 = enabled");
static ConVar r_watersim_debug("r_watersim_debug", "0", FCVAR_DEVELOPMENTONLY, "Print the number of water patches drawn, once every second.");

extern CGlobalVarsBase* gpGlobals;

//-----------------------------------------------------------------------------
// The water of a level. The renderer belongs to the render thread, everything
// else doesn't change after loading.
//-----------------------------------------------------------------------------
struct WaterLevel_s
{
	WaterLevelData_s data;
	CWaterRenderer renderer;
	bool rendererFailed = false;
	float nextPrintTime = 0.0f;
};

// The draws that are still in the render queue hold a reference, so the level can
// be let go of at any time.
static std::mutex s_waterLevelMutex;
static std::shared_ptr<WaterLevel_s> s_waterLevel;

struct WaterDrawQueue_s
{
	std::shared_ptr<WaterLevel_s> level;
	WaterDrawParams_s params;
};

//-----------------------------------------------------------------------------
// Purpose: reads a lump of the level that's currently being loaded
//-----------------------------------------------------------------------------
static std::vector<unsigned char> Water_ReadLump(const int lumpId, const size_t maxSize)
{
	std::vector<unsigned char> data;

	if (lumpId > s_MapHeader->lastLump)
		return data;

	const lump_t& lump = s_MapHeader->lumps[lumpId];

	if (lump.filelen <= 0 || static_cast<size_t>(lump.filelen) > maxSize)
		return data;

	char lumpPathBuf[MAX_PATH];
	V_snprintf(lumpPathBuf, sizeof(lumpPathBuf), "%s.%.4X.bsp_lump", s_szMapPathName, lumpId);

	const FileHandle_t lumpFile = FileSystem()->Open(lumpPathBuf, "rb");
	const bool isExternal = lumpFile != FILESYSTEM_INVALID_HANDLE;
	const FileHandle_t file = isExternal ? lumpFile : *s_MapFileHandle;

	if (file == FILESYSTEM_INVALID_HANDLE)
		return data;

	if (!isExternal)
		FileSystem()->Seek(file, lump.fileofs, FILESYSTEM_SEEK_HEAD);

	data.resize(lump.filelen);

	if (FileSystem()->ReadEx(data.data(), lump.filelen, lump.filelen, file) != lump.filelen)
		data.clear();

	if (isExternal)
		FileSystem()->Close(lumpFile);

	return data;
}

//-----------------------------------------------------------------------------
// Purpose: gets the value for a key of the first entity with the given class
// Input  : &entities - contents of the entity lump
//          *className -
//          *key -
//          defaultValue -
//-----------------------------------------------------------------------------
static float Water_GetEntityFloat(const std::string& entities, const char* const className, const char* const key, const float defaultValue)
{
	const size_t classPos = entities.find(Format("\"classname\" \"%s\"", className));

	if (classPos == std::string::npos)
		return defaultValue;

	const size_t blockStart = entities.rfind('{', classPos);
	const size_t blockEnd = entities.find('}', classPos);

	if (blockStart == std::string::npos || blockEnd == std::string::npos)
		return defaultValue;

	const std::string search = Format("\"%s\" \"", key);
	const size_t keyPos = entities.find(search, blockStart);

	if (keyPos == std::string::npos || keyPos > blockEnd)
		return defaultValue;

	return static_cast<float>(atof(entities.c_str() + keyPos + search.length()));
}

//-----------------------------------------------------------------------------
// Purpose: loads the water of the level that's currently being loaded
//-----------------------------------------------------------------------------
void Water_LevelLoad()
{
	std::shared_ptr<WaterLevel_s> level;
	const std::vector<unsigned char> bodyLump = Water_ReadLump(LUMP_WATER_BODIES, MAX_MAP_WATER_BODIES * sizeof(dwaterbody_t));

	if (!bodyLump.empty())
	{
		level = std::make_shared<WaterLevel_s>();

		if (!level->data.Parse(bodyLump, Water_ReadLump(LUMP_WATER_BODY_PATCHES, 16 * 1024 * 1024), Water_ReadLump(LUMP_WATER_WAVE_DATA, WATER_WAVE_ATLAS_BYTES)))
		{
			Warning(eDLL_T::ENGINE, "Level '%s' has invalid water data; water is disabled\n", s_szMapPathName);
			level.reset();
		}
	}

	if (level)
	{
		const std::vector<unsigned char> entityLump = Water_ReadLump(LUMP_ENTITIES, 64 * 1024 * 1024);
		const std::string entities(entityLump.begin(), entityLump.end());

		level->data.waveSpeed = Water_GetEntityFloat(entities, "water_global_settings", "wavespeed", level->data.waveSpeed);
		const float waveScale = Water_GetEntityFloat(entities, "water_global_settings", "wavescale", 0.0f);

		if (waveScale > 0.0f)
			level->data.invWaveScale = 1.0f / waveScale;

		DevMsg(eDLL_T::ENGINE, "Loaded %zu water bodies for level '%s'\n", level->data.bodies.size(), s_szMapPathName);
	}

	const std::lock_guard<std::mutex> lock(s_waterLevelMutex);
	s_waterLevel = std::move(level);
}

//-----------------------------------------------------------------------------
// Purpose: releases the GPU resources. The level data is kept as the engine
//          doesn't load the level again if it's restarted.
//-----------------------------------------------------------------------------
void Water_LevelShutdown()
{
	const std::lock_guard<std::mutex> lock(s_waterLevelMutex);

	if (!s_waterLevel)
		return;

	std::shared_ptr<WaterLevel_s> level = std::make_shared<WaterLevel_s>();
	level->data = s_waterLevel->data;

	s_waterLevel = std::move(level);
}

//-----------------------------------------------------------------------------
// Purpose: draws the water, runs on the render thread
//-----------------------------------------------------------------------------
static void Water_DrawInternal(WaterLevel_s& level, const WaterDrawParams_s& params)
{
	if (level.rendererFailed)
		return;

	if (!level.renderer.IsInitialized() && !level.renderer.Init(D3D11Device(), level.data))
	{
		Warning(eDLL_T::MS, "Failed to create the water resources; water is disabled for this level\n");
		level.rendererFailed = true;

		return;
	}

	const WaterDrawStats_s stats = level.renderer.Draw(D3D11DeviceContext(), level.data, params);

	if (r_watersim_debug.GetBool() && (params.curTime >= level.nextPrintTime || params.curTime < level.nextPrintTime - 1.0f))
	{
		Msg(eDLL_T::MS, "Water: %u grid patches, %u flat patches\n", stats.gridPatches, stats.flatPatches);
		level.nextPrintTime = params.curTime + 1.0f;
	}
}

//-----------------------------------------------------------------------------
// Purpose: process and advance the water render queue
//-----------------------------------------------------------------------------
static void Water_DrawQueueFunctor(CallQueue_s* const queue)
{
	WaterDrawQueue_s* const item = static_cast<WaterDrawQueue_s*>(queue->GetCurrentCallItem());

	Water_DrawInternal(*item->level, item->params);
	item->~WaterDrawQueue_s();

	// Advance the queue.
	queue->currentCallIndex += sizeof(WaterDrawQueue_s);
}

//-----------------------------------------------------------------------------
// Purpose: draws the water for the main view
//-----------------------------------------------------------------------------
void Water_Draw()
{
	if (!r_water_rendering_enabled.GetBool() || !g_pClientState->IsActive())
		return;

	std::shared_ptr<WaterLevel_s> level;
	{
		const std::lock_guard<std::mutex> lock(s_waterLevelMutex);
		level = s_waterLevel;
	}

	if (!level)
		return;

	const VMatrix* const worldToClip = g_pViewRender->GetViewProjectionMatrix(VMATRIX_TYPE_VIEW);

	if (!worldToClip)
		return;

	WaterDrawParams_s params{};
	memcpy(params.worldToClip, worldToClip->Base(), sizeof(params.worldToClip));

	const Vector3D& cameraOrigin = MainViewOrigin();
	params.cameraOrigin[0] = cameraOrigin.x;
	params.cameraOrigin[1] = cameraOrigin.y;
	params.cameraOrigin[2] = cameraOrigin.z;

	params.curTime = gpGlobals->curTime;
	params.opacity = r_water_opacity.GetFloat();
	params.brightness = r_water_brightness.GetFloat();
	params.waveHeight = r_water_wave_height.GetFloat();
	params.shoreWaveHeight = r_water_shore_wave_height.GetFloat();
	params.drawMode = r_water_draw_mode.GetInt();
	params.simulate = r_watersim_enabled_override.GetInt() != 0;
	params.wireframe = r_water_wireframe.GetBool();
	params.useGameCamera = r_water_use_game_camera.GetBool();

	// Queue it off if this is called outside the render thread.
	if ((*g_fnHasRenderCallQueue)())
	{
		CallQueue_s* const queue = (*g_fnAddRenderCallQueueItem)(Water_DrawQueueFunctor, sizeof(WaterDrawQueue_s), 7);
		new (queue->GetCurrentAllocatedItem()) WaterDrawQueue_s{ std::move(level), params };

		(*g_fnAdvanceRenderCallQueue)(sizeof(WaterDrawQueue_s));
		return;
	}

	Water_DrawInternal(*level, params);
}
