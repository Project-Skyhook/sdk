#pragma once
#include "tier0/frametask.h"
#include "tier1/NetAdr.h"
#include "networksystem/pylon.h"
#include "engine/client/client.h"
#include "engine/networkstringtable.h"
#include "inetmsghandler.h"
#ifndef CLIENT_DLL
#include "vengineserver_impl.h"
#endif // !CLIENT_DLL
#include "../shared/oob_types.h"

#define MAX_SERVER_CONNECT_CHALLENGES (1<<14)

enum class server_state_t
{
	ss_dead = 0,	// Dead
	ss_loading,		// Spawning
	ss_active,		// Running
	ss_paused,		// Running, but paused
};

struct ServerChallenge_s
{
	netadr_t address;
	NucleusID_t nucleusId;
	u32 challenge;
	float lastRequestTime;
};

class CServer : public IConnectionlessPacketHandler
{
public:
	inline int GetTick(void) const { return m_nTickCount; }
	inline bool CanApplyOverlays(void) const { return m_bApplyOverlays; }

#ifndef CLIENT_DLL // Only the connectionless packet handler is implemented on the client engine.
	int GetNumHumanPlayers(void) const;
	int GetNumFakeClients(void) const;
	int GetNumClients(void) const;

	inline const char* GetMapName(void) const { return m_szMapname; }
	inline const char* GetMapGroupName(void) const { return m_szMapGroupName; }

	inline int GetNumClasses(void) const { return m_nServerClasses; }
	inline int GetClassBits(void) const { return m_nServerClassBits; }

	inline int GetSpawnCount(void) const { return m_nSpawnCount; }
	inline int GetMaxClients(void) const { return m_nMaxClients; }
	inline int GetMaxPlayers(void) const { return m_nMaxPlayers; }

	inline int64_t GetMaxTeams(void) const { return m_iMaxTeams; }
	inline CClient* GetClient(const int nIndex) { Assert(nIndex >= NULL && nIndex < MAX_PLAYERS); return &m_Clients[nIndex]; }
	inline CClientExtended* GetClientExtended(const int nIndex) { Assert(nIndex >= NULL && nIndex < MAX_PLAYERS); return &sm_ClientsExtended[nIndex]; }

	CClient* GetClientByAdr(const netadr_t& netAdr);
	inline int GetSocket() const { return m_Socket; }

	inline float GetTime(void) const { return m_nTickCount * m_flTickInterval; }
	inline float GetCPUUsage(void) const { return m_fCPUPercent; }

	inline bool IsActive(void) const { return m_State >= server_state_t::ss_active; }
	inline bool IsLoading(void) const { return m_State == server_state_t::ss_loading; }

	inline bool IsDedicated() const { return m_bIsDedicated; }
	inline void SetDedicated(bool bDedicated) { m_bIsDedicated = bDedicated; }

	void RejectConnection(const int iSocket, const netadr_t* const pNetAdr, const char* const pFmt, ...) const;
	static CClient* ConnectClient(CServer* pServer, user_creds_s* pChallenge);

	void BroadcastMessage(CNetMessage* const msg, const bool onlyActive, const bool reliable);
	static void RunFrame(CServer* pServer);

	static bool SpawnServer(CServer* pServer, const char* pszMapName, const char* pszMapGroupName);

	bool ProcessConnect(const netadr_t& from, bf_read& msg);

	int GetOrCreateChallenge(const netpacket_t* const packet, const NucleusID_t nucleusId);
	bool ProcessChallenge(netpacket_t* const packet, bf_read& msg);

	bool ProcessDataBlockAck(const netadr_t& from, bf_read& msg);

	bool ProcessConnectionlessPacketGuts(netpacket_t* const packet);
	static bool _ProcessConnectionlessPacket(CServer* const thisptr, netpacket_t* const packet);
#endif // !CLIENT_DLL

private:
	server_state_t                m_State;                       // some actions are only valid during load
	int                           m_Socket;                      // network socket 
	int                           m_nTickCount;                  // current server tick
	bool                          m_bResetMaxTeams;              // reset max players on the server
	char                          m_szMapname[MAX_MAP_NAME];     // map name and path without extension
	char                          m_szMapGroupName[64];          // map group name
	char                          m_szPassword[32];              // server password
	uint32_t                      m_WorldmapCRC;                 // for detecting that client has a hacked local copy of map, the client will be dropped if this occurs.
	uint32_t                      m_ClientDllCRC;                // the dll that this server is expecting clients to be using.
	CNetworkStringTableContainer* m_StringTables;                // network string table container
	CNetworkStringTable*          m_pInstanceBaselineTable;      // instancebaseline
	CNetworkStringTable*          m_pLightStyleTable;            // lightstyles
	CNetworkStringTable*          m_pUserInfoTable;              // userinfo
	CNetworkStringTable*          m_pServerQueryTable;           // server_query_inf
	bool                          m_bApplyOverlays;              // add and run overlays
	bool                          m_bUpdateFrame;                // perform snapshot update
	bool                          m_bUseReputation;              // use of player reputation on the server
	bool                          m_bSimulating;                 // are we simulating or not
	bf_write                      m_Signon;                      // signon bitbuf
	CUtlMemory<byte>              m_SignonBuffer;                // signon memory
	int                           m_nServerClasses;              // number of unique server classes
	int                           m_nServerClassBits;            // log2 of serverclasses
	char                          m_szHostInfo[128];             // see '[r5apex_ds.exe + 0x237740]' for more details. fmt: '[IPv6]:PORT:TIMEi64u'
	char                          m_nGap0[520];
	int                           m_nSpawnCount;
	int                           m_nMaxClients;
	int                           m_nMaxPlayers;
	char                          gap_3C0[4];
	int64_t                       m_iMaxTeams;
	float                         m_flTickInterval;              // Time for 1 tick in seconds
	float                         m_flTimescale;                 // The game time scale (multiplied in conjunction with host_timescale)
	char                          gap_3D8[40];
	CClient                       m_Clients[MAX_PLAYERS];
	CClientSnapshot*              m_ClientSnapshots;
	bool                          m_bIsDedicated;
	CUtlVector<ServerChallenge_s> m_ConnectionChallenges;
	float                         m_fCPUPercent;
	float                         m_fStartTime;
	float                         m_fLastCPUCheckTime;
	bool                          m_bTeams[MAX_TEAMS];           // Something with teams, unclear what this does; see '[r5apex_ds.exe + 0x30CE40]'

	// Maps directly to m_Clients, contains extended client data which we
	// cannot add to the CClient class as it would otherwise mismatch the
	// structure in the engine.
	static CClientExtended sm_ClientsExtended[MAX_PLAYERS];
};
static_assert(sizeof(CServer) == 0x25264C0);

extern CServer* g_pServer;

extern ConVar sv_showconnecting;
extern ConVar sv_globalBanlist;
extern ConVar sv_banlistRefreshRate;
extern ConVar sv_tickrate;
extern ConVar sv_match_join_locked;
#ifdef DEDICATED
extern ConVar sv_opt_demand_commit_snapshots;
extern uint32_t** g_ppFrameSnapshotManager;
void* SV_DemandCommitAlloc(size_t sizeBytes);
void SV_FreeSnapshotBuffer(void* ptr);
void SV_DemandCommitZeroRange(void* ptr, size_t sizeBytes);
#endif // DEDICATED

/* ==== CSERVER ========================================================================================================================================================= */
inline void(*CServer__RunFrame)(CServer* pServer);
inline CClient*(*CServer__ConnectClient)(CServer* pServer, user_creds_s* pCreds);
inline void (*CServer__BroadcastMessage)(CServer* pServer, CNetMessage* const msg, const bool onlyActive, const bool reliable);
inline bool(*CServer__SpawnServer)(CServer* pServer, const char* pszMapName, const char* pszMapGroupName);
inline bool (*CServer__ProcessConnectionlessPacket)(CServer* pServer, netpacket_t* msg);
#ifndef CLIENT_DLL
inline int32_t(*v_SV_ComputeEntityPropDelta)(
	uint32_t* outDelta,
	int32_t newEntIdx,
	int32_t oldEntIdx,
	const void* newSnap,
	const void* oldSnap,
	int32_t newClientSlot,
	int32_t oldClientSlot,
	uint64_t a8,
	uint64_t a9,
	const uint8_t* filterTableBase) = nullptr;
inline void(*v_Http_PollRequests)(void) = nullptr;
inline uint64_t(*v_SV_EmitImportantSound)(
	uint64_t soundNameHash,
	void* pTargetEnt,
	float seekTime,
	float duration,
	void* pRecipientFilter) = nullptr;
inline void(*v_UTIL_Remove)(void* pServerNetworkable) = nullptr;
inline const uint8_t* g_pSoundDigestBase = nullptr;
#endif // !CLIENT_DLL
#ifdef DEDICATED
inline uint64_t(*v_SnapshotPool_Alloc)(uint64_t* pool, int32_t numSnapshots, int32_t maxProps, int32_t maxPropDwords) = nullptr;
inline void(*v_SnapshotPool_Free)(uint64_t* pool) = nullptr;
inline void(*v_CServer_SendClientMessages)(CServer* pServer, bool bSendSnapshots) = nullptr;
inline void(*v_SnapshotEntry_Clear)(uint64_t* pSnapshotDesc) = nullptr;
inline void** g_ppServerGameEnts = nullptr;
#endif // DEDICATED

///////////////////////////////////////////////////////////////////////////////
class VServer : public IDetour
{
	virtual void GetAdr(void) const
	{
#ifndef CLIENT_DLL
		LogFunAdr("CServer::RunFrame", CServer__RunFrame);
		LogFunAdr("CServer::ConnectClient", CServer__ConnectClient);
		LogFunAdr("CServer::BroadcastMessage", CServer__BroadcastMessage);
		LogFunAdr("CServer::SpawnServer", CServer__SpawnServer);
		LogFunAdr("CServer::ProcessConnectionlessPacket", CServer__ProcessConnectionlessPacket);
		LogFunAdr("SV_ComputeEntityPropDelta", v_SV_ComputeEntityPropDelta);
		LogFunAdr("Http_PollRequests", v_Http_PollRequests);
		LogFunAdr("SV_EmitImportantSound", v_SV_EmitImportantSound);
		LogFunAdr("UTIL_Remove", v_UTIL_Remove);
		LogVarAdr("g_pSoundDigestBase", g_pSoundDigestBase);
#ifdef DEDICATED
		LogFunAdr("CSnapshotPool::Alloc", v_SnapshotPool_Alloc);
		LogFunAdr("CSnapshotPool::Free", v_SnapshotPool_Free);
		LogFunAdr("CServer::SendClientMessages", v_CServer_SendClientMessages);
		LogFunAdr("CSnapshotEntry::Clear", v_SnapshotEntry_Clear);
		LogVarAdr("g_ppFrameSnapshotManager", g_ppFrameSnapshotManager);
		LogVarAdr("g_ppServerGameEnts", g_ppServerGameEnts);
#endif // DEDICATED
		LogVarAdr("g_Server", g_pServer);
#endif // !CLIENT_DLL
	}
	virtual void GetFun(void) const
	{
#ifndef CLIENT_DLL
		Module_FindPattern(g_GameDll, "40 55 57 41 55 41 57 48 8D AC 24 ?? ?? ?? ??").GetPtr(CServer__ConnectClient);

		Module_FindPattern(g_GameDll, "E8 ?? ?? ?? ?? E8 ?? ?? ?? ?? 48 8B 0D ?? ?? ?? ?? 88 05 ?? ?? ?? ??").FollowNearCallSelf().GetPtr(CServer__RunFrame);
		Module_FindPattern(g_GameDll, "4C 8B DC 45 88 43 18 56").GetPtr(CServer__BroadcastMessage);
		Module_FindPattern(g_GameDll, "48 8B C4 53 55 56 57 41 54 41 55 41 57").GetPtr(CServer__SpawnServer);
		Module_FindPattern(g_GameDll, "48 89 54 24 ? 48 89 4C 24 ? 55 53 56 57 41 54 41 55 41 56 41 57 48 8D AC 24 ? ? ? ? 48 81 EC ? ? ? ? 0F 10 52").GetPtr(CServer__ProcessConnectionlessPacket);
		Module_FindPattern(g_GameDll, "48 8B C4 48 89 58 08 48 89 68 10 48 89 70 18 57 41 54 41 55 41 56 41 57 48 83 EC 50 C7 40 C8 EE FF EE FF").GetPtr(v_SV_ComputeEntityPropDelta);
		Module_FindPattern(g_GameDll, "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20 FF 15 ?? ?? ?? ?? 3B 05 ?? ?? ?? ?? 75 23 65 48 8B 04 25 58 00 00 00 BA 0C 00 00 00").GetPtr(v_Http_PollRequests);
		Module_FindPattern(g_GameDll, "4C 8B DC 49 89 53 10 55 57 41 55 49 8D 6B D8 48 81 EC 10 01 00 00 48 8B 05").GetPtr(v_SV_EmitImportantSound);
		Module_FindPattern(g_GameDll, "48 85 C9 0F 84 4A 01 00 00 57 48 83 EC 20 4C 8B 49 08 48 8B F9").GetPtr(v_UTIL_Remove);
#ifdef DEDICATED
		Module_FindPattern(g_GameDll, "40 53 55 57 41 55 48 83 EC 28 4D 63 E9 48 8B D9 49 63 E8 85 D2 0F 8E").GetPtr(v_SnapshotPool_Alloc);
		Module_FindPattern(g_GameDll, "48 89 5C 24 18 55 48 83 EC 20 33 ED 48 8B D9 39 29 0F 8E").GetPtr(v_SnapshotPool_Free);
		Module_FindPattern(g_GameDll, "40 55 56 41 55 41 56 41 57 B8 B0 10 00 00 E8 ?? ?? ?? ?? 48 2B E0 0F 29 B4 24 90 10 00 00").GetPtr(v_CServer_SendClientMessages);
		Module_FindPattern(g_GameDll, "40 53 48 83 EC 20 33 D2 48 8B 41 08 48 8B D9 C7 00 FF FF FF FF 48 8B 41 08 C7 40 04 FF FF FF FF").GetPtr(v_SnapshotEntry_Clear);
#endif // DEDICATED
#endif // !CLIENT_DLL
	}
	virtual void GetVar(void) const
	{
#ifndef CLIENT_DLL
		g_pServer = Module_FindPattern(g_GameDll, "48 89 5C 24 ?? 57 48 83 EC 20 48 0F BF D1").FindPatternSelf("48 8D 3D").ResolveRelativeAddressSelf(0x3, 0x7).RCast<CServer*>();
		g_pSoundDigestBase = Module_FindPattern(g_GameDll, "49 8B C2 4C 8D 0D ?? ?? ?? ?? 25 FF 1F 00 00 41 8B 84 81 10 A3 24 00").OffsetSelf(0x3).ResolveRelativeAddressSelf(0x3, 0x7).RCast<const uint8_t*>();
#ifdef DEDICATED
		g_ppFrameSnapshotManager = Module_FindPattern(g_GameDll, "48 8B 0D ?? ?? ?? ?? 48 89 7D 90 45 85 ED").ResolveRelativeAddressSelf(0x3, 0x7).RCast<uint32_t**>();
		g_ppServerGameEnts = Module_FindPattern(g_GameDll, "40 84 ED 74 49 48 8B 0D").OffsetSelf(0x5).ResolveRelativeAddressSelf(0x3, 0x7).RCast<void**>();
#endif // DEDICATED
#endif // !CLIENT_DLL
	}
	virtual void GetCon(void) const { }
	virtual void Detour(const bool bAttach) const;
};
///////////////////////////////////////////////////////////////////////////////
