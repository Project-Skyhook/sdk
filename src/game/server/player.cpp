//======== Copyright (c) Valve Corporation, All rights reserved. ============//
//
// Purpose: 
//
//===========================================================================//
#include "core/stdafx.h"
#include "common/protocol.h"
#include "game/shared/shareddefs.h"
#include "game/shared/usercmd.h"
#include "game/server/movehelper_server.h"
#include "gameinterface.h"
#include "player.h"

#include "engine/server/server.h"
#include "rtech/playlists/playlists.h"
#include "util_server.h"

// NOTE[ AMOS ]: default tick interval (0.05) * default cvar value (10) = total time buffer of 0.5, which is the default of cvar 'sv_maxunlag'.
static ConVar sv_maxUserCmdProcessTicks("sv_maxUserCmdProcessTicks", "10", FCVAR_NONE, "Maximum number of client-issued UserCmd ticks that can be replayed in packet loss conditions, 0 to allow no restrictions.");

static PlayerHullLayout s_hullLayout;
static float* s_pSimulationFrameTime;
static bool* s_pSimulatingPlayer;

void VPlayer::GetVar(void) const
{
	const CMemory simulation = CMemory(CPlayer__PhysicsSimulate).FindPattern("F3 0F 11 35 ?? ?? ?? ?? C6 05 ?? ?? ?? ?? 01", CMemory::Direction::DOWN, 0x80);
	if (simulation)
	{
		s_pSimulationFrameTime = simulation.ResolveRelativeAddress(4, 8).RCast<float*>();
		s_pSimulatingPlayer = simulation.Offset(8).ResolveRelativeAddress(2, 7).RCast<bool*>();
	}

	if (CGameMovement__SetDuckedEyeOffset)
		s_hullLayout.Resolve(CMemory(CPlayer__RefreshClassSettings), CMemory(CGameMovement__SetDuckedEyeOffset).Offset(17));
}

void CPlayer::SetDuckedEyeOffset(PlayerMovementContext<CPlayer>* movement, float fraction)
{
	static_assert(offsetof(CPlayer, m_pClassSettings) == 0x5F08);
	CGameMovement__SetDuckedEyeOffset(movement, fraction);
	CPlayer* const player = movement->player;
	s_hullLayout.AdjustEyeHeight(player->m_pClassSettings, player->m_StandHullMax, fraction, player->m_vecViewOffset.z);
}

// Applying a class mod (jump pad double jump) rebuilds the model and collision bounds
// Reapply only an explicit server override after the rebuild
static void Player_RefreshClassSettings(CPlayer* player)
{
	CPlayer__RefreshClassSettings(player);
	const int edict = player->GetEdict();
	if (edict < 1 || edict > MAX_PLAYERS)
		return;

	const float scale = g_pServer->GetClientExtended(edict - 1)->GetPlayerHullScale();
	if (scale != 1.0f)
		player->SetHullScale(scale);
}

float CPlayer::GetHullScale() const
{
	return s_hullLayout.Scale(m_pClassSettings, m_StandHullMax);
}

void CPlayer::SetGlideMeter(float seconds)
{
	static_assert(offsetof(CPlayer, m_glideMeter) == 0x6960);
	if (m_glideMeter == seconds)
		return;

	const int edict = GetEdict();
	if (edict >= 1 && edict <= MAX_PLAYERS)
		_InterlockedOr16((SHORT*)gpGlobals->m_pEdicts + edict + 32, 0x200u);
	m_glideMeter = seconds;
}

bool CPlayer::SetHullScale(float scale)
{
	const int edict = GetEdict();
	if (edict < 1 || edict > MAX_PLAYERS || !CCollisionProperty__SetCollisionBounds ||
		!IsFinite(scale) || scale < 0.1f || scale > 4.0f || !s_hullLayout.Ready(m_pClassSettings))
		return false;

	const PlayerHullLayout& pose = s_hullLayout;
	const Vector3D standMin = pose.Read(m_pClassSettings, pose.stand, pose.mins) * scale;
	const Vector3D standMax = pose.Read(m_pClassSettings, pose.stand, pose.maxs) * scale;
	const Vector3D duckMin = pose.Read(m_pClassSettings, pose.duck, pose.mins) * scale;
	const Vector3D duckMax = pose.Read(m_pClassSettings, pose.duck, pose.maxs) * scale;
	if (standMax.x <= 0 || standMax.z <= standMin.z || duckMax.z <= duckMin.z)
		return false;

	g_pServer->GetClientExtended(edict - 1)->SetPlayerHullScale(scale);
	const float previous = GetHullScale();
	if (previous == scale && m_flModelScale == scale)
		return true;

	// Keep the active stance (including a transition) and scale both cached
	// poses from class defaults so repeated calls never compound
	const float ratio = scale / previous;
	CCollisionProperty* const prop = CollisionProp();
	const bool standing = prop->OBBMins() == m_StandHullMin && prop->OBBMaxs() == m_StandHullMax;
	const bool crouching = prop->OBBMins() == m_DuckHullMin && prop->OBBMaxs() == m_DuckHullMax;
	const Vector3D mins = standing ? standMin : crouching ? duckMin : prop->OBBMins() * ratio;
	const Vector3D maxs = standing ? standMax : crouching ? duckMax : prop->OBBMaxs() * ratio;
	m_StandHullMin = standMin;
	m_StandHullMax = standMax;
	m_DuckHullMin = duckMin;
	m_DuckHullMax = duckMax;
	m_currentFramePlayer.m_flHullHeight = maxs.z - mins.z;
	m_vecViewOffset.z *= ratio;
	m_flModelScale = scale;

	// Invalidate the current ticks bone transforms for subsequent shot traces
	constexpr int EFL_DIRTY_BONE_CACHE = 1 << 28;
	m_iEFlags |= EFL_DIRTY_BONE_CACHE;

	// Use the engine SetSize path to update spatial queries immediately
	CCollisionProperty__SetCollisionBounds(prop, mins, maxs);
	_InterlockedOr16((SHORT*)gpGlobals->m_pEdicts + edict + 32, 0x200u);
	return true;
}

//------------------------------------------------------------------------------
// Purpose: executes a null command for this player
//------------------------------------------------------------------------------
void CPlayer::RunNullCommand(void)
{
	CUserCmd cmd;

	float flOldFrameTime = gpGlobals->frameTime;
	float flOldCurTime = gpGlobals->curTime;

	cmd.frametime = flOldFrameTime;
	cmd.command_time = flOldCurTime;

	pl.fixangle = FIXANGLE_NONE;
	EyeAngles(&cmd.viewangles);

	SetTimeBase(gpGlobals->curTime);
	MoveHelperServer()->SetHost(this);

	PlayerRunCommand(&cmd, MoveHelperServer());
	SetLastUserCommand(&cmd);

	gpGlobals->frameTime = flOldFrameTime;
	gpGlobals->curTime = flOldCurTime;

	MoveHelperServer()->SetHost(NULL);
}

//------------------------------------------------------------------------------
// Purpose: gets the eye angles of this player
// Input  : *pAngles - 
// Output : QAngle*
//------------------------------------------------------------------------------
QAngle* CPlayer::EyeAngles(QAngle* pAngles)
{
	return CPlayer__EyeAngles(this, pAngles);
}

//------------------------------------------------------------------------------
// Purpose: sets the time base for this player
// Input  : flTimeBase - 
//------------------------------------------------------------------------------
void CPlayer::SetTimeBase(float flTimeBase)
{
	const int nTicks = Max(TIME_TO_TICKS(flTimeBase), 0);
	SetLastUCmdSimulationTicks(nTicks);

	const float fRemainderTime = Max(flTimeBase - TICKS_TO_TIME(nTicks), 0.0f);
	SetLastUCmdSimulationRemainderTime(fRemainderTime);
}

//------------------------------------------------------------------------------
// Purpose: gets the time base for this player
//------------------------------------------------------------------------------
float CPlayer::GetTimeBase() const
{
	return TICKS_TO_TIME(m_lastUCmdSimulationTicks) + m_lastUCmdSimulationRemainderTime;
}

//------------------------------------------------------------------------------
// Purpose: sets the last user cmd simulation ticks
// Input  : nTicks -
//------------------------------------------------------------------------------
void CPlayer::SetLastUCmdSimulationTicks(int nTicks)
{
	if (m_lastUCmdSimulationTicks != nTicks)
	{
		const edict_t nEdict = NetworkProp()->GetEdict();

		if (nEdict != FL_EDICT_INVALID)
		{
			_InterlockedOr16((SHORT*)gpGlobals->m_pEdicts + nEdict + 32, 0x200u);
		}

		m_lastUCmdSimulationTicks = nTicks;
	}
}

//------------------------------------------------------------------------------
// Purpose: sets the last user cmd simulation remainder time
// Input  : nRemainderTime - 
//------------------------------------------------------------------------------
void CPlayer::SetLastUCmdSimulationRemainderTime(float fRemainderTime)
{
	if (m_lastUCmdSimulationRemainderTime != fRemainderTime)
	{
		const edict_t nEdict = NetworkProp()->GetEdict();

		if (nEdict != FL_EDICT_INVALID)
		{
			_InterlockedOr16((SHORT*)gpGlobals->m_pEdicts + nEdict + 32, 0x200u);
		}

		m_lastUCmdSimulationRemainderTime = fRemainderTime;
	}
}

//------------------------------------------------------------------------------
// Purpose: sets the total extra client cmd time attempted
// Input  : flAttemptedTime - 
//------------------------------------------------------------------------------
void CPlayer::SetTotalExtraClientCmdTimeAttempted(float flAttemptedTime)
{
	if (m_totalExtraClientCmdTimeAttempted != flAttemptedTime)
	{
		const edict_t nEdict = NetworkProp()->GetEdict();

		if (nEdict != FL_EDICT_INVALID)
		{
			_InterlockedOr16((SHORT*)gpGlobals->m_pEdicts + nEdict + 32, 0x200u);
		}

		m_totalExtraClientCmdTimeAttempted = flAttemptedTime;
	}
}

//------------------------------------------------------------------------------
// Purpose: processes user cmd's for this player
// Input  : *cmds - 
//			numCmds - 
//			totalCmds - 
//			droppedPackets - 
//			paused - 
//------------------------------------------------------------------------------
void CPlayer::ProcessUserCmds(CUserCmd* cmds, int numCmds, int totalCmds,
	int droppedPackets, bool paused)
{
	if (totalCmds <= 0)
		return;

	CUserCmd* lastCmd = &m_Commands[MAX_QUEUED_COMMANDS_PROCESS];
	const float maxUnlag = sv_maxunlag->GetFloat();
	const float timeBase = GetTimeBase();

	for (int i = totalCmds - 1; i >= 0; i--)
	{
		CUserCmd* cmd = &cmds[i];
		const int commandNumber = cmd->command_number;

		if (commandNumber <= m_latestCommandQueued)
			continue;

		m_latestCommandQueued = commandNumber;
		const int lastCommandNumber = lastCmd->command_number;

		if (lastCommandNumber == MAX_QUEUED_COMMANDS_PROCESS)
			return;

		// The UserCmd command_time is un-clamped in the internal lag compensation code,
		// meaning they can decide when exactly a grenade is going to explode by winding
		// back or forth command_time. Clamp it here in the range of +- sv_maxunlag to
		// nerf the exploit.
		cmd->command_time = Clamp(cmd->command_time, Max(timeBase - maxUnlag, 0.0f), timeBase + maxUnlag);

		CUserCmd* queuedCmd = &m_Commands[lastCommandNumber];
		*queuedCmd = *cmd;

		if (++lastCmd->command_number > player_userCmdsQueueWarning->GetInt())
		{
			const float curTime = float(Plat_FloatTime());

			if ((curTime - m_lastCommandCountWarnTime) > 0.5f)
				m_lastCommandCountWarnTime = curTime;
		}
	}

	lastCmd->tick_count += droppedPackets;
	m_bGamePaused = paused;
}

//------------------------------------------------------------------------------
// Purpose: runs user command for this player
// Input  : *pUserCmd - 
//			*pMover - 
//------------------------------------------------------------------------------
void CPlayer::PlayerRunCommand(CUserCmd* pUserCmd, IMoveHelper* pMover)
{
	// Bot commands run outside PhysicsSimulate. Match its scope so SetVelocity
	// during movement cannot run a second move and clear m_pCurrentCommand.
	if (s_pSimulatingPlayer && !*s_pSimulatingPlayer)
	{
		const float previousFrameTime = *s_pSimulationFrameTime;
		*s_pSimulationFrameTime = gpGlobals->frameTime;
		*s_pSimulatingPlayer = true;
		CPlayer__PlayerRunCommand(this, pUserCmd, pMover);
		*s_pSimulatingPlayer = false;
		*s_pSimulationFrameTime = previousFrameTime;
	}
	else
		CPlayer__PlayerRunCommand(this, pUserCmd, pMover);
}

//------------------------------------------------------------------------------
// Purpose: stores off a user command
// Input  : *pUserCmd - 
//------------------------------------------------------------------------------
void CPlayer::SetLastUserCommand(CUserCmd* pUserCmd)
{
	m_LastCmd = *pUserCmd;
}

static ConVar player_applyViewPunch("player_applyViewPunch", "0", FCVAR_RELEASE, "Whether to apply view punch from damage.");
static ConVar player_applyViewPunchDuringAim("player_applyViewPunchDuringAim", "0", FCVAR_RELEASE, "Whether to apply view punch from damage while aiming.");

//------------------------------------------------------------------------------
// Purpose: applies view punch to player view angles when taking damage
// Input  : *player (this) - 
//			inputInfo - 
//------------------------------------------------------------------------------
void Player_ApplyViewPunch(CPlayer* thisptr, const CTakeDamageInfo* inputInfo)
{
	if (!player_applyViewPunch.GetBool())
		return;

	if (thisptr->IsZooming() && !player_applyViewPunchDuringAim.GetBool())
		return;

	CPlayer__ApplyViewPunch(thisptr, inputInfo);
}

//------------------------------------------------------------------------------
// Purpose: run physics simulation for player
// Input  : *player (this) - 
//			numPerIteration - 
//			adjustTimeBase - 
//------------------------------------------------------------------------------
bool Player_PhysicsSimulate(CPlayer* player, int numPerIteration, bool adjustTimeBase)
{
	CClientExtended* const cle = g_pServer->GetClientExtended(player->GetEdict() - 1);
	const int numUserCmdProcessTicksMax = sv_maxUserCmdProcessTicks.GetInt();

	if (numUserCmdProcessTicksMax && gpGlobals->gameMode != GameMode_t::SP_MODE) // don't apply this filter in SP games
		cle->InitializeMovementTimeForUserCmdProcessing(numUserCmdProcessTicksMax, TICK_INTERVAL);
	else // Otherwise we don't care to track time
		cle->SetRemainingMovementTimeForUserCmdProcessing(FLT_MAX);

	return CPlayer__PhysicsSimulate(player, numPerIteration, adjustTimeBase);
}

/*
=====================
CC_CreateFakePlayer_f

  Creates a fake player
  on the server
=====================
*/
static void CC_CreateFakePlayer_f(const CCommand& args)
{
	if (!g_pServer->IsActive())
		return;

	if (args.ArgC() < 3)
	{
		Msg(eDLL_T::SERVER, "usage 'sv_addbot': name(string) teamid(int)\n");
		return;
	}

	const int numPlayers = g_pServer->GetNumClients();

	// Already at max, don't create.
	if (numPlayers >= g_ServerGlobalVariables->maxClients)
		return;

	const char* const playerName = args.Arg(1);
	const int teamNum = atoi(args.Arg(2));

	// The following code must either run inside the server frame thread, or
	// after it has finished. Lock here and help with other jobs until the
	// server has finished running the frame.
	ThreadJoinServerJob();

	// note(amos): if you call CServer::CreateFakeClient() directly, you also
	// need to lock the string tables with LockNetworkStringTables. The 
	// CVEngineServer method automatically locks and unlocks the string tables.
	const edict_t nHandle = g_pEngineServer->CreateFakeClient(playerName, teamNum);
	g_pServerGameClients->ClientFullyConnect(nHandle, false);
}

/*
=====================
Bot_GetPlaylistInt

  Gets a variable of the
  current playlist, or of
  the ones it inherits
=====================
*/
static int Bot_GetPlaylistInt(const char* const varName, const int defaultValue)
{
	KeyValues* const playlists = (g_pPlaylistKeyValues && *g_pPlaylistKeyValues) ? (*g_pPlaylistKeyValues)->FindKey("Playlists") : nullptr;
	const char* playlistName = v_Playlists_GetCurrent();

	// The depth is limited in case the file has playlists that inherit each other.
	for (int i = 0; playlists && playlistName && i < 16; i++)
	{
		KeyValues* const playlist = playlists->FindKey(playlistName);

		if (!playlist)
			break;

		KeyValues* const vars = playlist->FindKey("vars");

		if (vars && vars->FindKey(varName))
			return vars->GetInt(varName, defaultValue);

		playlistName = playlist->GetString("inherit", nullptr);
	}

	return defaultValue;
}

/*
=====================
Bot_ChooseTeam

  Finds the team with the
  least amount of players
=====================
*/
static int Bot_ChooseTeam()
{
	static constexpr int FIRST_PLAYER_TEAM = 2;
	const int numTeams = clamp(Bot_GetPlaylistInt("max_teams", 2), 1, MAX_PLAYERS);

	int bestTeam = FIRST_PLAYER_TEAM;
	int bestCount = INT_MAX;

	for (int team = FIRST_PLAYER_TEAM; team < FIRST_PLAYER_TEAM + numTeams; team++)
	{
		int count = 0;

		for (int i = 0; i < g_ServerGlobalVariables->maxClients; i++)
		{
			const CClient* const client = g_pServer->GetClient(i);

			if (!client->IsConnected())
				continue;

			// The team in the client is only the one it has asked for.
			const CPlayer* const player = UTIL_PlayerByIndex(client->GetHandle());
			const int64_t playerTeam = player ? player->GetTeamNum() : client->GetTeamNum();

			if (playerTeam == team)
				count++;
		}

		if (count < bestCount)
		{
			bestTeam = team;
			bestCount = count;
		}
	}

	return bestTeam;
}

/*
=====================
CC_BotAdd_f

  Creates one or more bots,
  spread over the teams
=====================
*/
static void CC_BotAdd_f(const CCommand& args)
{
	if (!g_pServer->IsActive())
		return;

	const int numBots = args.ArgC() > 1 ? atoi(args.Arg(1)) : 1;

	ThreadJoinServerJob();

	for (int i = 0; i < numBots && g_pServer->GetNumClients() < g_ServerGlobalVariables->maxClients; i++)
	{
		char botName[32];
		V_snprintf(botName, sizeof(botName), "Bot %d", g_pServer->GetNumFakeClients() + 1);

		const edict_t nHandle = g_pEngineServer->CreateFakeClient(botName, Bot_ChooseTeam());
		g_pServerGameClients->ClientFullyConnect(nHandle, false);
	}
}

/*
=====================
CC_KickAllBots_f

  Removes all bots
  from the server
=====================
*/
static void CC_KickAllBots_f(const CCommand& args)
{
	if (!g_pServer->IsActive())
		return;

	ThreadJoinServerJob();

	for (int i = 0; i < g_ServerGlobalVariables->maxClients; i++)
	{
		CClient* const client = g_pServer->GetClient(i);

		if (client->IsConnected() && client->IsFakeClient())
			client->Disconnect(Reputation_t::REP_NONE, "Kicked from server");
	}
}

static ConCommand sv_addbot("sv_addbot", CC_CreateFakePlayer_f, "Creates a bot on the server", FCVAR_RELEASE);
static ConCommand bot_add("bot_add", CC_BotAdd_f, "Creates bots on the server, spread over the teams", FCVAR_RELEASE, nullptr, "count");
static ConCommand kick_all_bots("kick_all_bots", CC_KickAllBots_f, "Removes all bots from the server", FCVAR_RELEASE);

void VPlayer::Detour(const bool bAttach) const
{
	if (CPlayer__RefreshClassSettings)
		DetourSetup(&CPlayer__RefreshClassSettings, &Player_RefreshClassSettings, bAttach);
	if (CGameMovement__SetDuckedEyeOffset)
		DetourSetup(&CGameMovement__SetDuckedEyeOffset, &CPlayer::SetDuckedEyeOffset, bAttach);
	DetourSetup(&CPlayer__PhysicsSimulate, &Player_PhysicsSimulate, bAttach);
	DetourSetup(&CPlayer__ApplyViewPunch, &Player_ApplyViewPunch, bAttach);
}
