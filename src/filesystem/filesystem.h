#ifndef FILESYSTEM_H
#define FILESYSTEM_H

#include "filesystem/ifilesystem.h"
#include "filesystem/ifile.h"
#include "filesystem/basefilesystem.h"

class CFileSystem_Stdio : public CBaseFileSystem
{
protected:
	// implementation of CBaseFileSystem virtual functions
	virtual FILE* FS_fopen(const char* filename, const char* options, unsigned flags, int64* size) = 0;
	virtual void FS_setbufsize(FILE* fp, unsigned nBytes) = 0;
	virtual void FS_fclose(FILE* fp) = 0;
	virtual void FS_fseek(FILE* fp, int64 pos, int seekType) = 0;
	virtual long FS_ftell(FILE* fp) = 0;
	virtual int FS_feof(FILE* fp) = 0;
	virtual size_t FS_fread(void* dest, size_t destSize, size_t size, FILE* fp) = 0;
	virtual size_t FS_fwrite(const void* src, size_t size, FILE* fp) = 0;
	virtual bool FS_setmode(FILE* fp, FileMode_t mode) = 0;
	virtual size_t FS_vfprintf(FILE* fp, const char* fmt, va_list list) = 0;
	virtual int FS_ferror(FILE* fp) = 0;
	virtual int FS_fflush(FILE* fp) = 0;
	virtual char* FS_fgets(char* dest, unsigned int destSize) = 0;
	virtual int FS_stat(const char* path, struct _stat* buf, bool* pbLoadedFromSteamCache = NULL) = 0;
	virtual int FS_chmod(const char* path, int pmode) = 0;
	virtual HANDLE FS_FindFirstFile(const char* findname, WIN32_FIND_DATA* dat) = 0;
	virtual bool FS_FindNextFile(HANDLE handle, WIN32_FIND_DATA* dat) = 0;
	virtual bool FS_FindClose(HANDLE handle) = 0;
	virtual int FS_GetSectorSize(FILE*) = 0;
};

extern CFileSystem_Stdio** g_pFullFileSystem; // Ptr to g_pFileSystem_Stdio.
extern CFileSystem_Stdio*  g_pFileSystem_Stdio;

//-----------------------------------------------------------------------------
// Singleton FileSystem
//-----------------------------------------------------------------------------
extern CFileSystem_Stdio* FileSystem();

inline bool(*CBaseFileSystem__ReadFile)(IBaseFileSystem*, const char*, const char*, CUtlBuffer&, ssize_t, ptrdiff_t, FSAllocFunc_t);
extern bool FileSystem_ReadFile(IBaseFileSystem*, const char*, const char*, CUtlBuffer&, ssize_t, ptrdiff_t, FSAllocFunc_t);
inline bool (*v_CZipPackFile_Prepare)(void* thisp, int64_t fileLen, int64_t fileOfs) = nullptr;
inline int64_t (*v_VPK_ReadFile)(void* pPack, void* pVpkCache, uint8_t* pHandle, uint64_t bytesToRead, void* pOutBufOrCtx, void* (*pAllocCb)(void*)) = nullptr;

///////////////////////////////////////////////////////////////////////////////
class VFileSystem_Stdio : public IDetour
{
	virtual void GetAdr(void) const
	{
		LogFunAdr("CZipPackFile::Prepare", v_CZipPackFile_Prepare);
		LogFunAdr("VPK_ReadFile", v_VPK_ReadFile);
		LogVarAdr("g_pFullFileSystem", g_pFullFileSystem);
		LogVarAdr("g_pFileSystem_Stdio", g_pFileSystem_Stdio);
		LogFunAdr("CBaseFileSystem::ReadFile", CBaseFileSystem__ReadFile);
	}
	virtual void GetFun(void) const
	{
		Module_FindPattern(g_GameDll, "40 55 41 54 48 8D AC 24 D8 FD FF FF 48 81 EC 28 03 00 00 4C 8B E1 48 83").GetPtr(v_CZipPackFile_Prepare);
		Module_FindPattern(g_GameDll, "48 89 5C 24 08 4C 89 44 24 18 48 89 54 24 10 55 56 57 41 54 41 55 41 56 41 57 48 83 EC 60 48 8B B4 24 C0 00 00 00 33 C0").GetPtr(v_VPK_ReadFile);
	}
	virtual void GetVar(void) const
	{
		g_pFullFileSystem = Module_FindPattern(g_GameDll, "48 8B 0D ?? ?? ?? ?? 45 33 C0 48 83 C1 08 48 8B 01").ResolveRelativeAddressSelf(0x3, 0x7).RCast<CFileSystem_Stdio**>();

		const CMemory constructor = Module_FindPattern(g_GameDll, "48 8D 05 ?? ?? ?? ?? 48 89 05 ?? ?? ?? ?? 48 8D 0D ?? ?? ?? ?? 48 8D 05 ?? ?? ?? ?? 48 89 05 ?? ?? ?? ?? E9 ?? ?? ?? ??");
		g_pFileSystem_Stdio = constructor.Offset(0x7).ResolveRelativeAddress(0x3, 0x7).RCast<CFileSystem_Stdio*>();
		// Read the secondary vtable from its constructor's LEA, rather than
		// dereferencing an object that may not have been constructed yet.
		// IBaseFileSystem slot 14 is ReadFile (the native pdef loader uses 0x70).
		void** const baseVtable = constructor.Offset(0x15).ResolveRelativeAddress(0x3, 0x7).RCast<void**>();
		CBaseFileSystem__ReadFile = reinterpret_cast<decltype(CBaseFileSystem__ReadFile)>(baseVtable[14]);
	}
	virtual void GetCon(void) const { }
	virtual void Detour(const bool bAttach) const;
};
///////////////////////////////////////////////////////////////////////////////

#endif // !FILESYSTEM_H
