//===========================================================================//
//
// Purpose: Model loading / unloading interface
//
// $NoKeywords: $
//===========================================================================//

#include "core/stdafx.h"
#include "tier0/memstd.h"
#include "engine/cmodel_bsp.h"
#include "engine/modelloader.h"
#include "datacache/mdlcache.h"
#include "networksystem/hostmigration.h"
#ifndef DEDICATED
#include <vgui/vgui_baseui_interface.h>
#include "engine/gl_water.h"
#endif // !DEDICATED
#include <filesystem/filesystem.h>

// Caches the flattened BSP entity lump string across same-map zero-reload
// host migrations. On initial load, CMapEntityLump_Flatten (0x1402222d0) frees
// and zeroes the raw partition pointers, and CL_FinishSignonState_Full
// (0x1402bf120) later frees the flattened buffer to save ~350 KB of RAM.
// When Host_ChangeLevel / Host_NewGame hot-boots on the pinned BSP without
// re-running Map_LoadModelGuts, restoring this cached string prevents
// memcpy(dst, NULL, len) crashes and lets CServerGameDLL::LevelInit spawn
// all world entities cleanly.
static std::string s_CachedFlattenedEntities;

static void Hk_MapEntityLump_Flatten(CMapEntityLump_t* lump)
{
	if (!lump)
		return;

	if (lump->isFlattened != 0)
		return;

	bool hasMissingPartition = false;
	const uint32_t count = (lump->numPartitions <= 16) ? lump->numPartitions : 16;
	for (uint32_t i = 0; i < count; ++i)
	{
		if (lump->partitions[i].size > 0 && lump->partitions[i].rawData == nullptr)
		{
			hasMissingPartition = true;
			break;
		}
	}

	if (hasMissingPartition && !s_CachedFlattenedEntities.empty())
	{
		const int64_t required = static_cast<int64_t>(s_CachedFlattenedEntities.size()) + 1;
		if (lump->capacity < required)
		{
			if (lump->flattenedBuf == nullptr)
			{
				lump->flattenedBuf = static_cast<char*>(MemAllocSingleton()->Alloc(static_cast<size_t>(required)));
			}
			else if (lump->growSizeOrFlags >= 0)
			{
				lump->flattenedBuf = static_cast<char*>(MemAllocSingleton()->Realloc(lump->flattenedBuf, static_cast<size_t>(required)));
			}
			lump->capacity = required;
		}

		if (lump->flattenedBuf)
		{
			memcpy(lump->flattenedBuf, s_CachedFlattenedEntities.data(), s_CachedFlattenedEntities.size());
			lump->flattenedBuf[s_CachedFlattenedEntities.size()] = '\0';
			lump->flattenedLen = required;
			lump->isFlattened = 1;
			Msg(eDLL_T::ENGINE, "[HostMigration] Restored cached BSP entity lump (%zu bytes)\n", s_CachedFlattenedEntities.size());
			return;
		}
	}

	v_MapEntityLump_Flatten(lump);

	if (lump->isFlattened != 0 && lump->flattenedBuf != nullptr && lump->flattenedLen > 0)
	{
		const size_t strLen = static_cast<size_t>(lump->flattenedLen - 1);
		s_CachedFlattenedEntities.assign(lump->flattenedBuf, strLen);
	}
}

// Preserves the collision BSP (submodel BVH/vcollides & collision hunk) across
// same-map zero-reload migrations when the world BSP is pinned in CModelLoader.
static void Hk_CM_FreeMap(uint8_t bForce)
{
	if (g_HostMigration.IsZeroReloadActive())
	{
		Msg(eDLL_T::ENGINE, "[HostMigration] Preserving collision BSP & hunk across zero-reload migration\n");
		return;
	}

	v_CM_FreeMap(bForce);
}

#ifndef DEDICATED
// Tracks whether the GPU world static vertex buffers + occluder buffers are
// currently live for the resident worldbrushdata_t. On a same-map zero-reload
// host migration or reconnect, R_LevelInit (0x140229d70) already freed the CPU
// copies of the 4 vertex arrays on initial load; reusing the live GPU buffers
// avoids both VRAM churn and the vanilla "Couldn't create a world static vertex buffer"
// fatal error.
static worldbrushdata_t* s_pLiveWorldBrushData = nullptr;
static bool s_bWorldStaticVBsLive = false;
static bool s_bUnloadingWorldBSP = false;

static void Hk_World_DestroyStaticVBs()
{
	worldbrushdata_t* const curBrush = g_pWorldBrushDataPtr ? *g_pWorldBrushDataPtr : nullptr;
	if (!s_bUnloadingWorldBSP && s_bWorldStaticVBsLive && curBrush != nullptr && curBrush == s_pLiveWorldBrushData)
	{
		// Same BSP is still resident — keep GPU world static VBs intact!
		return;
	}

	v_World_DestroyStaticVBs();
	s_bWorldStaticVBsLive = false;
	s_pLiveWorldBrushData = nullptr;
}

static uint64_t Hk_World_CreateStaticVBs()
{
	worldbrushdata_t* const curBrush = g_pWorldBrushDataPtr ? *g_pWorldBrushDataPtr : nullptr;
	if (s_bWorldStaticVBsLive && curBrush != nullptr && curBrush == s_pLiveWorldBrushData)
	{
		// Reuse existing GPU static VBs & occluder buffers without re-uploading from freed CPU arrays.
		if (g_pWorldVBsDirty)
			*g_pWorldVBsDirty = 1;
		return 0;
	}

	const uint64_t ret = v_World_CreateStaticVBs();
	if (curBrush != nullptr)
	{
		s_pLiveWorldBrushData = curBrush;
		s_bWorldStaticVBsLive = true;
	}
	return ret;
}
#endif // !DEDICATED

//model_t* pErrorMDL = nullptr;

//-----------------------------------------------------------------------------
// Purpose: returns whether or not the lump type could be loaded from cache
// Input  : lumpType - 
//-----------------------------------------------------------------------------
bool IsLumpTypeCachable(int lumpType)
{
	switch (lumpType)
	{
	case LUMP_PLANES:
	case LUMP_VERTICES:
	case LUMP_SHADOW_ENVIRONMENTS:
	case LUMP_SURFACE_NAMES:
	case LUMP_CONTENTS_MASKS:
	case LUMP_SURFACE_PROPERTIES:
	case LUMP_BVH_NODES:
	case LUMP_BVH_LEAF_DATA:
	case LUMP_PACKED_VERTICES:
	case LUMP_VERTEX_NORMALS:
	case LUMP_UNKNOWN_37:
	case LUMP_UNKNOWN_38:
	case LUMP_UNKNOWN_39:
	case LUMP_VERTEX_UNLIT:
	case LUMP_VERTEX_LIT_FLAT:
	case LUMP_VERTEX_LIT_BUMP:
	case LUMP_VERTEX_UNLIT_TS:
	case LUMP_MESH_INDICES:
	case LUMP_LIGHTMAP_DATA_SKY:
	case LUMP_CSM_AABB_NODES:
	case LUMP_CSM_OBJ_REFERENCES:
	case LUMP_LIGHTPROBES:
	case LUMP_LIGHTPROBE_TREE:
	case LUMP_LIGHTPROBE_REFERENCES:
	case LUMP_LIGHTMAP_DATA_REAL_TIME_LIGHTS:
	case LUMP_CELL_BSP_NODES:
	case LUMP_CELLS:
	case LUMP_PORTALS:
	case LUMP_PORTAL_VERTICES:
	case LUMP_PORTAL_EDGES:
	case LUMP_PORTAL_VERTEX_EDGES:
	case LUMP_PORTAL_VERTEX_REFERENCES:
	case LUMP_PORTAL_EDGE_REFERENCES:
	case LUMP_PORTAL_EDGE_INTERSECT_AT_EDGE:
	case LUMP_PORTAL_EDGE_INTERSECT_AT_VERTEX:
	case LUMP_PORTAL_EDGE_INTERSECT_HEADER:
	case LUMP_OCCLUSION_MESH_VERTICES:
	case LUMP_OCCLUSION_MESH_INDICES:
	case LUMP_CELL_AABB_NODES:
	case LUMP_OBJ_REFERENCES:
	case LUMP_OBJ_REFERENCE_BOUNDS:
	case LUMP_SHADOW_MESH_OPAQUE_VERTICES:
	case LUMP_SHADOW_MESH_INDICES:
	case LUMP_SHADOW_MESHES:
		return true;
	default:
		return false;
	}
}

//-----------------------------------------------------------------------------
// Purpose: returns whether or not the lump type can be treated as external in code
// Input  : lumpType - 
//-----------------------------------------------------------------------------
bool IsLumpTypeExternal(int lumpType)
{
	switch (lumpType)
	{
	case LUMP_VERTEX_UNLIT:
	case LUMP_VERTEX_LIT_FLAT:
	case LUMP_VERTEX_LIT_BUMP:
	case LUMP_VERTEX_UNLIT_TS:
	case LUMP_LIGHTPROBES:
		return false;
	default:
		return true;
	}
}

//-----------------------------------------------------------------------------
// Purpose: returns whether or not the lump type should be loaded on the server
// Input  : lumpType - 
//-----------------------------------------------------------------------------
bool IsLumpTypeForServer(int lumpType)
{
	switch (lumpType)
	{
	case LUMP_ENTITIES:
	case LUMP_PLANES:
	case LUMP_TEXTURE_DATA:
	case LUMP_VERTICES:
	case LUMP_MODELS:
	case LUMP_SURFACE_NAMES:
	case LUMP_CONTENTS_MASKS:
	case LUMP_SURFACE_PROPERTIES:
	case LUMP_BVH_NODES:
	case LUMP_BVH_LEAF_DATA:
	case LUMP_PACKED_VERTICES:
	case LUMP_ENTITY_PARTITIONS:
	case LUMP_GAME_LUMP:
	case LUMP_LEAF_WATER_DATA:
	case LUMP_PAKFILE:
	case LUMP_WORLD_LIGHTS:
	case LUMP_WORLD_LIGHT_PARENT_INFOS:
	case LUMP_MESHES:
	case LUMP_MATERIAL_SORT:
	case LUMP_TWEAK_LIGHTS:
	case LUMP_LEVEL_INFO:
		// Used on the server at [r5apex_ds + E05940] for sky_camera entity.
		// If this lump isn't loaded, the engine will freeze in a loop in a
		// function at [r5apex_ds + 3157F0] (called from CVEngineServer code).
	case LUMP_CELL_BSP_NODES:
		return true;
	default:
		return false;
	}
}

//-----------------------------------------------------------------------------
// Purpose: 
// Input  : *loader - 
//			*model - 
//-----------------------------------------------------------------------------
void CModelLoader::LoadModel(CModelLoader* loader, model_t* model)
{
	return CModelLoader__LoadModel(loader, model);
}

//-----------------------------------------------------------------------------
// Purpose: Pin the active world BSP (and inline brush submodels) in memory
//          during zero-reload host migration so CServer::SpawnServer and
//          CClientState::ProcessServerInfo skip BSP disk/lump reloading.
//-----------------------------------------------------------------------------
uint64_t CModelLoader::UnloadModel(CModelLoader* loader, model_t* model)
{
	if (model && model->type == modtype_t::mod_brush)
	{
		if (g_HostMigration.ShouldPinWorldBSP(model->szPathName))
		{
			model->nLoadFlags |= (IModelLoader::FMODELLOADER_LOADED | IModelLoader::FMODELLOADER_CLIENT);
			return 0;
		}
	}

	const bool isWorldBrush = (model && model->type == modtype_t::mod_brush);
#ifndef DEDICATED
	if (isWorldBrush)
		s_bUnloadingWorldBSP = true;
#endif // !DEDICATED

	const uint64_t ret = CModelLoader__UnloadModel(loader, model);

	if (isWorldBrush)
	{
		// Only clear cached entity lump when genuinely unloading the world BSP (not inline *N submodels).
		if (model->szPathName[0] != '*')
			s_CachedFlattenedEntities.clear();
#ifndef DEDICATED
		s_bUnloadingWorldBSP = false;
		s_bWorldStaticVBsLive = false;
		s_pLiveWorldBrushData = nullptr;
#endif // !DEDICATED
	}

	return ret;
}

//-----------------------------------------------------------------------------
// Purpose: 
// Input  : *loader - 
//			*model - 
//-----------------------------------------------------------------------------
uint64_t CModelLoader::Map_LoadModelGuts(CModelLoader* loader, model_t* model)
{
	return CModelLoader__Map_LoadModelGuts(loader, model);
}

void CMapLoadHelper::Constructor(CMapLoadHelper* loader, int lumpToLoad)
{
#ifndef DEDICATED
	g_pEngineVGui->UpdateProgressBar(PROGRESS_DEFAULT);

	// The engine has no code for the water lumps, so load them along with a lump
	// that every level has. The map header and file are available at this point.
	if (lumpToLoad == LUMP_MODELS)
		Water_LevelLoad();
#endif // !DEDICATED

	if (lumpToLoad > HEADER_LUMPS-1)
		Error(eDLL_T::ENGINE, EXIT_FAILURE, "Can't load lump %i, range is 0 to %i!!!\n", lumpToLoad, HEADER_LUMPS-1);

	loader->m_nLumpID = lumpToLoad;
	loader->m_nLumpSize = 0;
	loader->m_pData = nullptr;
	loader->m_pRawData = nullptr;
	loader->m_pUncompressedData = nullptr;
	loader->m_nUncompressedLumpSize = 0;
	loader->m_bUncompressedDataExternal = 0;
	loader->m_bExternal = false;
	loader->m_bUnk = false;
	loader->m_nLumpOffset = -1;

#ifdef DEDICATED
	// Some of the lump loading code that is specific to
	// the client is heavily inline in code, which makes
	// it hard to patch it out from there.. to fix this,
	// we just check from here and return if its cl only
	if (!IsLumpTypeForServer(lumpToLoad))
		return;
#endif // DEDICATED

	if (lumpToLoad <= s_MapHeader->lastLump)
	{
		const lump_t* lump = &s_MapHeader->lumps[lumpToLoad];

		const int lumpOffset = lump->fileofs;
		const int lumpSize = lump->filelen;

		if (lumpSize <= 0)
		{
			loader->m_nLumpSize = 0;
			loader->m_nLumpOffset = 0;
			loader->m_nLumpVersion = 0;

			// this lump has no data
			return;
		}

		loader->m_nLumpSize = lumpSize;
		loader->m_nLumpOffset = lumpOffset;
		loader->m_nLumpVersion = lump->version;

		FileHandle_t mapFileHandle = *s_MapFileHandle;

		if (mapFileHandle == FILESYSTEM_INVALID_HANDLE)
		{
			Error(eDLL_T::ENGINE, EXIT_FAILURE, "Can't load map from invalid handle!!!\n");
		}

		loader->m_nUncompressedLumpSize = lumpSize;

		FileSystemCache fileCache;
		fileCache.pBuffer = nullptr;

		char lumpPathBuf[MAX_PATH];
		V_snprintf(lumpPathBuf, sizeof(lumpPathBuf), "%s.%.4X.bsp_lump", s_szMapPathName, lumpToLoad);

		// Determine whether to load the lump from filesystem cache or disk.
		if (IsLumpTypeCachable(lumpToLoad) &&
			FileSystem()->ReadFromCache(lumpPathBuf, &fileCache))
		{
			loader->m_pRawData = nullptr;
			loader->m_pData = fileCache.pBuffer->pData;
			loader->m_bExternal = IsLumpTypeExternal(lumpToLoad);
			loader->m_bUnk = fileCache.pBuffer->nUnk0 == 0;
		}
		else
		{
			loader->m_pRawData = new byte[lumpSize];
			loader->m_pData = loader->m_pRawData;

			FileHandle_t hLumpFile = FileSystem()->Open(lumpPathBuf, "rb");
			if (hLumpFile != FILESYSTEM_INVALID_HANDLE)
			{
				DevMsg(eDLL_T::ENGINE, "Loading lump %.4x from file. Buffer: %p\n", lumpToLoad, loader->m_pRawData);
				FileSystem()->ReadEx(loader->m_pRawData, lumpSize, lumpSize, hLumpFile);
				FileSystem()->Close(hLumpFile);

				loader->m_pRawData = nullptr;
				loader->m_bExternal = IsLumpTypeExternal(lumpToLoad);
			}
			else // Seek to offset in packed BSP file to load the lump.
			{
				FileSystem()->Seek(mapFileHandle, loader->m_nLumpOffset, FILESYSTEM_SEEK_HEAD);
				FileSystem()->ReadEx(loader->m_pRawData, lumpSize, lumpSize, mapFileHandle);
			}
		}
	}
}

//-----------------------------------------------------------------------------
// Purpose: Hook 'AddGameLump' and load the external lump from the disk instead
// Input  : *loader - 
//			*model - 
//-----------------------------------------------------------------------------
void AddGameLump()
{
	char lumpPathBuf[MAX_PATH];
	V_snprintf(lumpPathBuf, sizeof(lumpPathBuf), "%s.%.4X.bsp_lump", s_szMapPathName, LUMP_GAME_LUMP);

	FileHandle_t hLumpFile = FileSystem()->Open(lumpPathBuf, "rb");

	if (hLumpFile != FILESYSTEM_INVALID_HANDLE)
	{
		// This function uses the 's_szMapPathName' internally to copy the map
		// path to another static buffer which is used as the game lump path.
		// We temporarily set the path to that of the game lump so that other
		// routines are loading the game lump instead of the packed BSP.
		char oldMapPathName[MAX_PATH];
		strcpy(oldMapPathName, s_szMapPathName);
		strcpy(s_szMapPathName, lumpPathBuf);

		// This function uses the 's_MapFileHandle' internally.
		// basically, the idea is to set this static filehandle
		// to that of the GAME_LUMP lump, so it reads that instead.
		FileHandle_t hOrigMapFileHandle = *s_MapFileHandle;
		*s_MapFileHandle = hLumpFile;

		// Set the file offset to 0, as we are loading it from
		// the external lump instead of the one packed in the BSP.
		lump_t* pLump = &s_MapHeader->lumps[LUMP_GAME_LUMP];
		pLump->fileofs = 0;

		v_AddGameLump();

		// Restore...
		strcpy(s_szMapPathName, oldMapPathName);
		*s_MapFileHandle = hOrigMapFileHandle;

		FileSystem()->Close(hLumpFile);
	}
	else
	{
		// Load the lump from the monolithic BSP file...
		v_AddGameLump();
	}
}

///////////////////////////////////////////////////////////////////////////////
void VModelLoader::Detour(const bool bAttach) const
{
	DetourSetup(&CModelLoader__LoadModel, &CModelLoader::LoadModel, bAttach);
	DetourSetup(&CModelLoader__UnloadModel, &CModelLoader::UnloadModel, bAttach);
	DetourSetup(&CModelLoader__Map_LoadModelGuts, &CModelLoader::Map_LoadModelGuts, bAttach);

	DetourSetup(&CMapLoadHelper__CMapLoadHelper, &CMapLoadHelper::Constructor, bAttach);
	DetourSetup(&v_AddGameLump, &AddGameLump, bAttach);
	if (v_MapEntityLump_Flatten)
		DetourSetup(&v_MapEntityLump_Flatten, &Hk_MapEntityLump_Flatten, bAttach);
	if (v_CM_FreeMap)
		DetourSetup(&v_CM_FreeMap, &Hk_CM_FreeMap, bAttach);
#ifndef DEDICATED
	if (v_World_CreateStaticVBs)
		DetourSetup(&v_World_CreateStaticVBs, &Hk_World_CreateStaticVBs, bAttach);
	if (v_World_DestroyStaticVBs)
		DetourSetup(&v_World_DestroyStaticVBs, &Hk_World_DestroyStaticVBs, bAttach);
#endif // !DEDICATED
}
