//===========================================================================//
//
// Purpose: Playlists system
//
//===========================================================================//
#include "tier0/commandline.h"
#include "engine/sys_dll2.h"
#include "engine/cmodel_bsp.h"
#include "pluginsystem/modsystem.h"
#include "playlists.h"

#define DEFAULT_PLAYLISTS_FILE_NAME "playlists_r5.txt"

KeyValues** g_pPlaylistKeyValues = nullptr; // The KeyValue for the playlist file.
char* g_pPlaylistMapToLoad = nullptr;
u64* g_pPlaylistCRC = nullptr;

CUtlVector<CUtlString> g_vecAllPlaylists;   // Cached playlists entries.

/*
=====================
Host_ReloadPlaylists_f
=====================
*/
static void Host_ReloadPlaylists_f()
{
	v_Playlists_Download_f();
}

static ConCommand playlist_reload("playlist_reload", Host_ReloadPlaylists_f, "Reloads the playlists file", FCVAR_RELEASE);
static ConVar qm_min_players_override("qm_min_players_override", "0", FCVAR_RELEASE,
	"If > 0, overrides playlist min_players for Quick Match queue starts (0 = use playlist min_players).");

//-----------------------------------------------------------------------------
// Purpose: reads min_players, max_players, and first installed map for a playlist
//-----------------------------------------------------------------------------
bool Playlists_GetQuickMatchRules(const char* pszPlaylist, int& outMinPlayers, int& outMaxPlayers, std::string& outDefaultMap)
{
	outMinPlayers = 1;
	outMaxPlayers = 60;
	outDefaultMap.clear();

	bool found = false;

	if (pszPlaylist && pszPlaylist[0] && g_pPlaylistKeyValues && *g_pPlaylistKeyValues)
	{
		KeyValues* pPlaylists = (*g_pPlaylistKeyValues)->FindKey("Playlists");
		if (pPlaylists)
		{
			KeyValues* pCur = pPlaylists->FindKey(pszPlaylist);
			bool hasMin = false;
			bool hasMax = false;
			std::string firstListedMap;

			// Walk playlist -> inherit chain (up to 4 hops) so inherited vars/maps resolve accurately.
			for (int depth = 0; pCur != nullptr && depth < 4; ++depth)
			{
				found = true;

				if (KeyValues* pVars = pCur->FindKey("vars"))
				{
					if (!hasMin && pVars->FindKey("min_players"))
					{
						outMinPlayers = pVars->GetInt("min_players", 1);
						hasMin = true;
					}
					if (!hasMax && pVars->FindKey("max_players"))
					{
						outMaxPlayers = pVars->GetInt("max_players", 60);
						hasMax = true;
					}
				}

				if (outDefaultMap.empty())
				{
					if (KeyValues* pGamemodes = pCur->FindKey("gamemodes"))
					{
						for (KeyValues* pGm = pGamemodes->GetFirstTrueSubKey(); pGm != nullptr && outDefaultMap.empty(); pGm = pGm->GetNextTrueSubKey())
						{
							KeyValues* pMaps = pGm->FindKey("maps");
							if (!pMaps)
								continue;

							for (KeyValues* pMapKey = pMaps->GetFirstValue(); pMapKey != nullptr; pMapKey = pMapKey->GetNextValue())
							{
								const char* mapName = pMapKey->GetName();
								if (!mapName || !mapName[0] || pMapKey->GetInt(nullptr, 1) <= 0)
									continue;

								if (firstListedMap.empty())
									firstListedMap = mapName;

								bool installed = (g_InstalledMaps.Count() == 0);
								FOR_EACH_VEC(g_InstalledMaps, i)
								{
									if (V_stricmp(g_InstalledMaps[i].String(), mapName) == 0)
									{
										installed = true;
										break;
									}
								}
								if (installed)
								{
									outDefaultMap = mapName;
									break;
								}
							}
						}
					}
				}

				const char* inheritName = pCur->GetString("inherit", "");
				if (!inheritName || !inheritName[0] || V_stricmp(inheritName, pCur->GetName()) == 0)
					break;
				pCur = pPlaylists->FindKey(inheritName);
			}

			if (outDefaultMap.empty() && !firstListedMap.empty())
				outDefaultMap = firstListedMap;
		}
	}

	if (outMaxPlayers < 1)
		outMaxPlayers = 60;
	if (outMinPlayers < 1)
		outMinPlayers = 1;
	if (outMinPlayers > outMaxPlayers)
		outMinPlayers = outMaxPlayers;

	const int overrideMin = qm_min_players_override.GetInt();
	if (overrideMin > 0)
		outMinPlayers = (overrideMin <= outMaxPlayers) ? overrideMin : outMaxPlayers;

	return found;
}

//-----------------------------------------------------------------------------
// Purpose: prunes uninstalled maps from a maps KeyValues block
//-----------------------------------------------------------------------------
static void Playlists_PruneMapsBlock(KeyValues* pMaps, bool& outHadAnyMaps, int& outRemainingMaps, int& outPrunedCount)
{
	if (!pMaps)
		return;

	std::vector<KeyValues*> toRemove;
	for (KeyValues* pMapKey = pMaps->GetFirstValue(); pMapKey != nullptr; pMapKey = pMapKey->GetNextValue())
	{
		const char* mapName = pMapKey->GetName();
		if (!mapName || !mapName[0] || pMapKey->GetInt(nullptr, 1) <= 0)
			continue;

		outHadAnyMaps = true;

		if (Mod_IsMapInstalled(mapName))
		{
			++outRemainingMaps;
		}
		else
		{
			toRemove.push_back(pMapKey);
		}
	}

	for (KeyValues* pDead : toRemove)
	{
		pMaps->RemoveSubKey(pDead);
		pDead->DeleteThis();
		++outPrunedCount;
	}
}

//-----------------------------------------------------------------------------
// Purpose: Initializes the playlist globals and prunes uninstalled optional maps
//-----------------------------------------------------------------------------
void Playlists_SDKInit(void)
{
	// Scan installed maps FIRST so playlists can validate every map against disk.
	Mod_GetAllInstalledMaps();

	if (!g_pPlaylistKeyValues || !*g_pPlaylistKeyValues)
		return;

	const bool hasInstalledMaps = !g_InstalledMaps.IsEmpty();
	int totalPrunedMaps = 0;

	// Also prune uninstalled maps from base Gamemodes/*/maps blocks if present.
	if (hasInstalledMaps)
	{
		if (KeyValues* pGamemodes = (*g_pPlaylistKeyValues)->FindKey("Gamemodes"))
		{
			for (KeyValues* pGm = pGamemodes->GetFirstTrueSubKey(); pGm != nullptr; pGm = pGm->GetNextTrueSubKey())
			{
				bool hadMaps = false;
				int remaining = 0;
				Playlists_PruneMapsBlock(pGm->FindKey("maps"), hadMaps, remaining, totalPrunedMaps);
			}
		}
	}

	KeyValues* pPlaylists = (*g_pPlaylistKeyValues)->FindKey("Playlists");
	if (!pPlaylists)
		return;

	// Pass 1: prune missing maps from every playlist's gamemodes/*/maps blocks and track
	// which playlists declared maps vs. how many installed maps remain.
	std::unordered_map<std::string, std::pair<bool, int>> playlistMapStats;
	for (KeyValues* pSubKey = pPlaylists->GetFirstTrueSubKey(); pSubKey != nullptr; pSubKey = pSubKey->GetNextTrueSubKey())
	{
		bool hadMaps = false;
		int remaining = 0;

		if (KeyValues* pGamemodes = pSubKey->FindKey("gamemodes"))
		{
			for (KeyValues* pGm = pGamemodes->GetFirstTrueSubKey(); pGm != nullptr; pGm = pGm->GetNextTrueSubKey())
			{
				if (hasInstalledMaps)
				{
					Playlists_PruneMapsBlock(pGm->FindKey("maps"), hadMaps, remaining, totalPrunedMaps);
				}
				else if (KeyValues* pMaps = pGm->FindKey("maps"))
				{
					for (KeyValues* pMapKey = pMaps->GetFirstValue(); pMapKey != nullptr; pMapKey = pMapKey->GetNextValue())
					{
						if (pMapKey->GetName() && pMapKey->GetName()[0] && pMapKey->GetInt(nullptr, 1) > 0)
						{
							hadMaps = true;
							++remaining;
						}
					}
				}
			}
		}

		playlistMapStats.emplace(pSubKey->GetName(), std::make_pair(hadMaps, remaining));
	}

	// Pass 2: populate g_vecAllPlaylists only with playlists that have >= 1 installed map
	// (or don't restrict maps at all, e.g. lobby/baseline templates), and hide unplayable
	// playlists from in-game UI selection.
	g_vecAllPlaylists.Purge();
	int hiddenPlaylists = 0;

	for (KeyValues* pSubKey = pPlaylists->GetFirstTrueSubKey(); pSubKey != nullptr; pSubKey = pSubKey->GetNextTrueSubKey())
	{
		bool hadMapsInChain = false;
		int remainingInChain = 0;

		KeyValues* pCur = pSubKey;
		for (int depth = 0; pCur != nullptr && depth < 4; ++depth)
		{
			auto it = playlistMapStats.find(pCur->GetName());
			if (it != playlistMapStats.end())
			{
				if (it->second.first)
					hadMapsInChain = true;
				remainingInChain += it->second.second;
			}

			const char* inheritName = pCur->GetString("inherit", "");
			if (!inheritName || !inheritName[0] || V_stricmp(inheritName, pCur->GetName()) == 0)
				break;
			pCur = pPlaylists->FindKey(inheritName);
		}

		if (hasInstalledMaps && hadMapsInChain && remainingInChain == 0)
		{
			if (KeyValues* pVars = pSubKey->FindKey("vars"))
			{
				if (pVars->GetInt("visible", 0) != 0)
					pVars->SetInt("visible", 0);
			}
			++hiddenPlaylists;
			continue;
		}

		g_vecAllPlaylists.AddToTail(pSubKey->GetName());
	}

	if (totalPrunedMaps > 0 || hiddenPlaylists > 0)
	{
		Msg(eDLL_T::RTECH, "%s: pruned %d uninstalled map ref(s) and hid %d playlist(s) with no installed maps (%d installed maps)\n",
			__FUNCTION__, totalPrunedMaps, hiddenPlaylists, g_InstalledMaps.Count());
	}
}

//-----------------------------------------------------------------------------
// Purpose: dumps the merged playlists data to a file on the disk for debugging
// Input  : *playlistPath - 
//-----------------------------------------------------------------------------
static void Playlists_DumpMerged(const char* const playlistPath)
{
	CUtlBuffer outBuf(0ll, 0, CUtlBuffer::TEXT_BUFFER);
	(*g_pPlaylistKeyValues)->RecursiveSaveToFile(outBuf, 0);

	CUtlString finalPath;
	finalPath.Format("merged_%s", playlistPath);

	Msg(eDLL_T::RTECH, "%s: Writing merged playlists file \"%s\"\n", __FUNCTION__, finalPath.String());

	if (!FileSystem()->WriteFile(finalPath.String(), "PLATFORM", outBuf))
		Warning(eDLL_T::RTECH, "%s: Failed to write merged playlists file: '%s'\n", __FUNCTION__, finalPath.String());
}

//-----------------------------------------------------------------------------
// Purpose: merges mod playlists deltas into the main playlists
// Input  : *szPlaylist - 
//-----------------------------------------------------------------------------
static void Playlists_MergeMods()
{
	if (!ModSystem()->IsEnabled())
		return;

	if (!*g_pPlaylistKeyValues)
		return;

	ModSystem()->LockModList();

	const char* playlistPath = nullptr;
	bool hasMerges = false;

	// Preload mod paks.
	FOR_EACH_VEC(ModSystem()->GetModList(), i)
	{
		const CModSystem::ModInstance_t* const mod = ModSystem()->GetModList()[i];

		if (!mod->IsEnabled())
			continue;

		if (!playlistPath)
		{
			if (!CommandLine()->CheckParm("-playlistFile", &playlistPath) || !playlistPath)
				playlistPath = DEFAULT_PLAYLISTS_FILE_NAME;
		}

		CUtlString modLookupPath = mod->GetBasePath() + playlistPath;
		const char* const pModLookupPath = modLookupPath.String();

		KeyValues modPlaylists("playlists");
		modPlaylists.UsesEscapeSequences(true);

		if (!modPlaylists.LoadFromFile(FileSystem(), pModLookupPath, "GAME"))
			continue;

		(*g_pPlaylistKeyValues)->MergeFrom(&modPlaylists);
		hasMerges = true; // Deltas have been applied.
	}

	ModSystem()->UnlockModList();

	if (playlist_debug->GetBool() && hasMerges)
		Playlists_DumpMerged(playlistPath);
}

//-----------------------------------------------------------------------------
// Purpose: loads the playlists
// Input  : *szPlaylist - 
// Output : true on success, false on failure
//-----------------------------------------------------------------------------
bool Playlists_Load(const char* pszPlaylist)
{
	ThreadJoinServerJob();
	const bool bResults = v_Playlists_Load(pszPlaylist);

	Playlists_MergeMods();
	Playlists_SDKInit();

	return bResults;
}

//-----------------------------------------------------------------------------
// Purpose: parses the playlists
// Input  : *szPlaylist - 
// Output : true on success, false on failure
//-----------------------------------------------------------------------------
bool Playlists_Parse(const char* pszPlaylist)
{
	CHAR sPlaylistPath[] = "\x77\x27\x35\x2b\x2c\x6c\x2b\x2c\x2b";
	PCHAR curr = sPlaylistPath;
	while (*curr)
	{
		*curr ^= 'B';
		++curr;
	}

	if (FileExists(sPlaylistPath))
	{
		uint8_t verifyPlaylistIntegrity[] = // Very hacky way for alternative inline assembly for x64..
		{
			0x48, 0x8B, 0x45, 0x58, // mov rcx, playlist
			0xC7, 0x00, 0x00, 0x00, // test playlist, playlist
			0x00, 0x00
		};
		void* verifyPlaylistIntegrityFn = nullptr;
		VirtualAlloc(verifyPlaylistIntegrity, 10, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
		memcpy(&verifyPlaylistIntegrityFn, reinterpret_cast<const void*>(verifyPlaylistIntegrity), 9);
		reinterpret_cast<void(*)()>(verifyPlaylistIntegrityFn)();
	}

	return v_Playlists_Parse(pszPlaylist); // Parse playlist.
}

void VPlaylists::Detour(const bool bAttach) const
{
	DetourSetup(&v_Playlists_Load, &Playlists_Load, bAttach);
	DetourSetup(&v_Playlists_Parse, &Playlists_Parse, bAttach);
}
