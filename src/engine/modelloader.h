#pragma once
#include "engine/gl_model_private.h"
#include "public/bspfile.h"

//-----------------------------------------------------------------------------
// Purpose: 
//-----------------------------------------------------------------------------
class IModelLoader
{
public:
	enum REFERENCETYPE
	{
		// The name is allocated, but nothing else is in memory or being referenced
		FMODELLOADER_NOTLOADEDORREFERENCED = 0,
		// The model has been loaded into memory
		FMODELLOADER_LOADED = (1 << 0),

		// The model is being referenced by the server code
		FMODELLOADER_SERVER = (1 << 1),
		// The model is being referenced by the client code
		FMODELLOADER_CLIENT = (1 << 2),
		// The model is being referenced in the client .dll
		FMODELLOADER_CLIENTDLL = (1 << 3),
		// The model is being referenced by static props
		FMODELLOADER_STATICPROP = (1 << 4),
		// The model is a detail prop
		FMODELLOADER_DETAILPROP = (1 << 5),
		// The model is the simple version of the world geometry
		FMODELLOADER_SIMPLEWORLD = (1 << 6),
		// The model is dynamically loaded
		FMODELLOADER_DYNSERVER = (1 << 7),
		FMODELLOADER_DYNCLIENT = (1 << 8),
		FMODELLOADER_COMBINED = (1 << 9),
		FMODELLOADER_DYNAMIC = FMODELLOADER_DYNSERVER | FMODELLOADER_DYNCLIENT | FMODELLOADER_COMBINED,

		FMODELLOADER_REFERENCEMASK = (FMODELLOADER_SERVER | FMODELLOADER_CLIENT | FMODELLOADER_CLIENTDLL | FMODELLOADER_STATICPROP | FMODELLOADER_DETAILPROP | FMODELLOADER_DYNAMIC | FMODELLOADER_SIMPLEWORLD),

		// The model was touched by the preload method
		FMODELLOADER_TOUCHED_BY_PRELOAD = (1 << 15),
		// The model was loaded by the preload method, a postload fixup is required
		FMODELLOADER_LOADED_BY_PRELOAD = (1 << 16),
		// The model touched its materials as part of its load
		FMODELLOADER_TOUCHED_MATERIALS = (1 << 17),
	};
};

class CModelLoader
{
public:
	static void LoadModel(CModelLoader* loader, model_t* model);
	static uint64_t UnloadModel(CModelLoader* loader, model_t* model);
	static uint64_t Map_LoadModelGuts(CModelLoader* loader, model_t* model);
};

class CMapLoadHelper
{
public:
	static void Constructor(CMapLoadHelper* helper, int lumpToLoad);

public:
	int m_nLumpSize;
	int m_nLumpOffset;
	int m_nLumpVersion;
	byte* m_pRawData;
	byte* m_pData;
	byte* m_pUncompressedData;
	int m_nUncompressedLumpSize;
	bool m_bUncompressedDataExternal;
	bool m_bExternal;
	bool m_bUnk;
	int m_nLumpID;
	char m_szLumpFilename[MAX_OSPATH];
};

inline void*(*CModelLoader__FindModel)(CModelLoader* loader, const char* pszModelName);
inline void(*CModelLoader__LoadModel)(CModelLoader* loader, model_t* model);
inline uint64_t(*CModelLoader__UnloadModel)(CModelLoader* loader, model_t* model);
inline void*(*CModelLoader__Studio_LoadModel)(CModelLoader* loader);
inline uint64_t(*CModelLoader__Map_LoadModelGuts)(CModelLoader* loader, model_t* model);
inline bool(*CModelLoader__Map_IsValid)(CModelLoader* loader, const char* pszMapName);
inline void(*CMapLoadHelper__CMapLoadHelper)(CMapLoadHelper * helper, int lumpToLoad);

inline void(*v_AddGameLump)(void);
inline void(*v_Map_LoadModel)(void);

struct CMapEntityPartition_t
{
	int32_t size;
	int32_t pad;
	char* rawData;
};

struct CMapEntityLump_t
{
	CMapEntityPartition_t partitions[16]; // +0x000..+0x0FF
	uint32_t numPartitions;               // +0x100
	uint32_t pad104;                      // +0x104
	char* flattenedBuf;                   // +0x108
	int64_t capacity;                     // +0x110
	int64_t growSizeOrFlags;              // +0x118 (< 0 means external buffer)
	int64_t flattenedLen;                 // +0x120 (includes trailing NUL)
	uint8_t isFlattened;                  // +0x128
};

inline void(*v_MapEntityLump_Flatten)(CMapEntityLump_t* lump);
inline void(*v_CM_FreeMap)(uint8_t bForce);

#ifndef DEDICATED
inline void*(*v_GetSpriteInfo)(const char* pName, bool bIsAVI, bool bIsBIK, int& nWidth, int& nHeight, int& nFrameCount, void* a7);
inline void*(*v_BuildSpriteLoadName)(const char* pName, char* pOut, int outLen, bool& bIsAVI, bool& bIsBIK);
inline uint64_t(*v_World_CreateStaticVBs)(void);
inline void(*v_World_DestroyStaticVBs)(void);
inline uint32_t* g_pWorldVBsDirty = nullptr;
inline worldbrushdata_t** g_pWorldBrushDataPtr = nullptr;
#endif // !DEDICATED

inline CModelLoader* g_pModelLoader;
inline FileHandle_t* s_MapFileHandle;
inline BSPHeader_t* s_MapHeader;
inline char* s_szMapPathName; /*size = 260*/

///////////////////////////////////////////////////////////////////////////////
class VModelLoader : public IDetour
{
	virtual void GetAdr(void) const
	{
		LogFunAdr("CModelLoader::FindModel", CModelLoader__FindModel);
		LogFunAdr("CModelLoader::LoadModel", CModelLoader__LoadModel);
		LogFunAdr("CModelLoader::UnloadModel", CModelLoader__UnloadModel);
		LogFunAdr("CModelLoader::Map_LoadModelGuts", CModelLoader__Map_LoadModelGuts);
		LogFunAdr("CModelLoader::Map_IsValid", CModelLoader__Map_IsValid);
		LogFunAdr("CModelLoader::Studio_LoadModel", CModelLoader__Studio_LoadModel);

		LogFunAdr("CMapLoadHelper::CMapLoadHelper", CMapLoadHelper__CMapLoadHelper);

		LogFunAdr("AddGameLump", v_AddGameLump);
		LogFunAdr("Map_LoadModel", v_Map_LoadModel);
		LogFunAdr("MapEntityLump_Flatten", v_MapEntityLump_Flatten);
		LogFunAdr("CM_FreeMap", v_CM_FreeMap);

#ifndef DEDICATED
		LogFunAdr("GetSpriteInfo", v_GetSpriteInfo);
		LogFunAdr("BuildSpriteLoadName", v_BuildSpriteLoadName);
		LogFunAdr("World_CreateStaticVBs", v_World_CreateStaticVBs);
		LogFunAdr("World_DestroyStaticVBs", v_World_DestroyStaticVBs);
#endif // !DEDICATED

		LogVarAdr("g_pModelLoader", g_pModelLoader);
		LogVarAdr("s_MapFileHandle", s_MapFileHandle);
		LogVarAdr("s_MapHeader", s_MapHeader);
		LogVarAdr("s_szMapPathName", s_szMapPathName);
	}
	virtual void GetFun(void) const
	{
		Module_FindPattern(g_GameDll, "40 55 41 57 48 83 EC 48 80 3A 2A").GetPtr(CModelLoader__FindModel);
		Module_FindPattern(g_GameDll, "40 53 57 41 57 48 81 EC ?? ?? ?? ?? 48 8B 05 ?? ?? ?? ??").GetPtr(CModelLoader__LoadModel);
		Module_FindPattern(g_GameDll, "48 89 5C 24 ?? 48 89 6C 24 ?? 57 48 81 EC ?? ?? ?? ?? 48 8B F9 33 ED").GetPtr(CModelLoader__UnloadModel);
		Module_FindPattern(g_GameDll, "48 89 5C 24 ?? 55 56 57 41 54 41 57 48 81 EC ?? ?? ?? ??").GetPtr(CModelLoader__Studio_LoadModel);
		Module_FindPattern(g_GameDll, "48 89 54 24 ?? 48 89 4C 24 ?? 55 53 56 57 41 54 41 55 41 57").GetPtr(CModelLoader__Map_LoadModelGuts); // BSP.
		Module_FindPattern(g_GameDll, "40 53 48 81 EC ?? ?? ?? ?? 48 8B DA 48 85 D2 0F 84 ?? ?? ?? ?? 80 3A ?? 0F 84 ?? ?? ?? ?? 4C 8B CA").GetPtr(CModelLoader__Map_IsValid);

#ifndef DEDICATED
		Module_FindPattern(g_GameDll, "48 89 5C 24 ?? 48 89 6C 24 ?? 48 89 74 24 ?? 57 41 54 41 55 41 56 41 57 48 83 EC 30 4C 8B BC 24 ?? ?? ?? ??").GetPtr(v_GetSpriteInfo);
		Module_FindPattern(g_GameDll, "48 89 5C 24 ?? 48 89 6C 24 ?? 48 89 74 24 ?? 48 89 7C 24 ?? 41 56 48 81 EC ?? ?? ?? ?? 4D 8B F1 48 8B F2").GetPtr(v_BuildSpriteLoadName);
		CMemory worldCreateVb = Module_FindPattern(g_GameDll, "48 8B C4 53 48 83 EC 60 48 89 70 18 48 89 78 20 4C 89 60 F0 4C 89 68 E8");
		if (worldCreateVb)
		{
			worldCreateVb.GetPtr(v_World_CreateStaticVBs);
			worldCreateVb.Offset(0x2A).FollowNearCallSelf().GetPtr(v_World_DestroyStaticVBs);
			g_pWorldVBsDirty = worldCreateVb.Offset(0x20).ResolveRelativeAddress(0x2, 0xA).RCast<uint32_t*>();
			g_pWorldBrushDataPtr = worldCreateVb.Offset(0x50).ResolveRelativeAddress(0x3, 0x7).RCast<worldbrushdata_t**>();
		}
#endif // !DEDICATED
		
		Module_FindPattern(g_GameDll, "48 89 5C 24 ?? 48 89 7C 24 ?? 41 56 48 81 EC 60").GetPtr(CMapLoadHelper__CMapLoadHelper);
		Module_FindPattern(g_GameDll, "40 ?? 57 48 83 EC 48 33 ?? 48 8D").GetPtr(v_AddGameLump);
		Module_FindPattern(g_GameDll, "48 83 EC 28 8B 05 ?? ?? ?? ?? FF C8").GetPtr(v_Map_LoadModel);
		Module_FindPattern(g_GameDll, "40 57 48 83 EC 30 80 B9 28 01 00 00 00 48 8B F9 0F 85 7F 01").GetPtr(v_MapEntityLump_Flatten);
		Module_FindPattern(g_GameDll, "48 83 EC 28 84 C9 75 0D 83 3D ?? ?? ?? ?? 00 0F 8F ?? ?? ?? ?? 8B 0D").GetPtr(v_CM_FreeMap);
	}
	virtual void GetVar(void) const
	{
		g_pModelLoader = Module_FindPattern(g_GameDll, 
			"48 89 4C 24 ?? 53 55 56 41 54 41 55 41 56 41 57 48 81 EC ?? ?? ?? ??").FindPatternSelf("48 ?? 0D", CMemory::Direction::DOWN).ResolveRelativeAddressSelf(3, 7).RCast<CModelLoader*>();

		s_MapFileHandle = CMemory(v_Map_LoadModel).FindPattern("48 8B").ResolveRelativeAddressSelf(0x3, 0x7).RCast<FileHandle_t*>();
		s_MapHeader = CMemory(v_Map_LoadModel).FindPattern("48 8D").ResolveRelativeAddressSelf(0x3, 0x7).RCast<BSPHeader_t*>();
		s_szMapPathName = CMemory(CMapLoadHelper__CMapLoadHelper).FindPattern("4C 8D").ResolveRelativeAddressSelf(0x3, 0x7).RCast<char*>();
	}
	virtual void GetCon(void) const { }
	virtual void Detour(const bool bAttach) const;
};
///////////////////////////////////////////////////////////////////////////////
