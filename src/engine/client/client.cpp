//===============================================================================//
//
// Purpose: 
//
// $NoKeywords: $
//
//===============================================================================//
// client.cpp: implementation of the CClient class.
//
///////////////////////////////////////////////////////////////////////////////////
#include "core/stdafx.h"
#include "mathlib/bitvec.h"
#include "tier1/cvar.h"
#include "tier1/strtools.h"
#ifdef DEDICATED
#include "tier0/tslist.h"
#endif // DEDICATED
#include "engine/server/server.h"
#include "engine/client/client.h"
#ifndef CLIENT_DLL
#include "tier2/cryptutils.h"
#include "steamsdk/steamplatform.h"
#include "networksystem/hostmanager.h"
#include "networksystem/statsclient.h"
#include "tier0/frametask.h"
#include "game/server/recipientfilter.h"
#include "game/server/util_server.h"
#include "tier1/fmtstr.h"
#endif
#include "game/server/gameinterface.h"
#include "pluginsystem/modsystem.h"

// Absolute max string cmd length, any character past this will be NULLED.
#define STRINGCMD_MAX_LEN 512

//---------------------------------------------------------------------------------
// Purpose: throw away any residual garbage in the channel
//---------------------------------------------------------------------------------
void CClient::Clear(void)
{
#ifndef CLIENT_DLL
	if (m_nNucleusID != 0 && !IsFakeClient())
	{
#ifdef DEDICATED
		constexpr bool kIsDedicated = true;
#else
		constexpr bool kIsDedicated = false;
#endif
		SteamPlatform::EndAuthSession(m_nNucleusID, kIsDedicated);
	}
	GetClientExtended()->Reset(); // Reset extended data.
#endif // !CLIENT_DLL
	CClient__Clear(this);

	// CClient::Clear() doesn't null this for some reason so we have to do it here,
	// else when fake clients (bots) get created, they will reuse the last nucleus
	// id that was assigned to this CClient instance. This happens because CClient
	// instances are persistent as they originate from a static array within a
	// static object of type CServer.
	m_nNucleusID = 0;
}

//---------------------------------------------------------------------------------
// Purpose: throw away any residual garbage in the channel
// Input  : *pClient - 
//---------------------------------------------------------------------------------
void CClient::VClear(CClient* pClient)
{
	pClient->Clear();
}

#ifndef CLIENT_DLL
//---------------------------------------------------------------------------------
// Purpose: gets the extended client data
// Output  : CClientExtended* - 
//---------------------------------------------------------------------------------
CClientExtended* CClient::GetClientExtended(void) const 
{
	return m_pServer->GetClientExtended(m_nUserID);
}
#endif // !CLIENT_DLL

static ConVar sv_quota_stringCmdsPerSecond("sv_quota_stringCmdsPerSecond", "32", FCVAR_RELEASE, "How many string commands per second clients are allowed to submit, 0 to disallow all string commands", true, 0.f, false, 0.f);
//---------------------------------------------------------------------------------
// Purpose: check whether this client is authorized to join this server
// Input  : *playerName  - 
//			*reasonBuf   - 
//			reasonBufLen - 
// Output : true if authorized, false otherwise
//---------------------------------------------------------------------------------
bool CClient::Authenticate(const char* const playerName, char* const reasonBuf, const size_t reasonBufLen)
{
#ifndef CLIENT_DLL
	// don't bother checking Steam auth on bots or local clients
	if (IsFakeClient() || GetNetChan()->GetRemoteAddress().IsLoopback())
		return true;

#define ERROR_AND_RETURN(fmt, ...) \
		do {\
			V_snprintf(reasonBuf, reasonBufLen, fmt, ##__VA_ARGS__); \
			return false; \
		} while(0)

	KeyValues* const cl_onlineAuthTokenKv = this->m_ConVars->FindKey("cl_onlineAuthToken");
	KeyValues* const cl_onlineAuthTokenSignature1Kv = this->m_ConVars->FindKey("cl_onlineAuthTokenSignature1");
	KeyValues* const cl_onlineAuthTokenSignature2Kv = this->m_ConVars->FindKey("cl_onlineAuthTokenSignature2");

	if (!cl_onlineAuthTokenKv)
		ERROR_AND_RETURN("Missing token");

	const char* const onlineAuthToken = cl_onlineAuthTokenKv->GetString();

	if (!*onlineAuthToken)
		ERROR_AND_RETURN("Empty token");

	const char* const onlineAuthTokenSignature1 = cl_onlineAuthTokenSignature1Kv ? cl_onlineAuthTokenSignature1Kv->GetString() : "";
	const char* const onlineAuthTokenSignature2 = cl_onlineAuthTokenSignature2Kv ? cl_onlineAuthTokenSignature2Kv->GetString() : "";

	// Native Steam session ticket authentication ("STEAM:<base64_ticket>").
	// Validated directly via Steamworks BeginAuthSession (no master server required).
	if (V_strncmp(onlineAuthToken, "STEAM:", 6) != 0)
		ERROR_AND_RETURN("Missing Steam authentication ticket");

	string b64Ticket;
	b64Ticket.reserve(768);
	b64Ticket.append(onlineAuthToken + 6);
	if (onlineAuthTokenSignature1 && onlineAuthTokenSignature1[0])
		b64Ticket.append(onlineAuthTokenSignature1);
	if (onlineAuthTokenSignature2 && onlineAuthTokenSignature2[0])
		b64Ticket.append(onlineAuthTokenSignature2);

	const string decodedTicket = Base64Decode(b64Ticket);
	if (decodedTicket.empty())
		ERROR_AND_RETURN("Malformed Steam auth ticket");

#ifdef DEDICATED
	constexpr bool kIsDedicated = true;
#else
	constexpr bool kIsDedicated = false;
#endif
	std::string steamAuthErr;
	const uint64_t clientSteamId = static_cast<uint64_t>(this->m_nOobNucleusID);
	if (!SteamPlatform::BeginAuthSession(
		reinterpret_cast<const uint8_t*>(decodedTicket.data()),
		static_cast<int>(decodedTicket.size()),
		clientSteamId,
		kIsDedicated,
		steamAuthErr))
	{
		ERROR_AND_RETURN("%s", steamAuthErr.c_str());
	}

	Msg(eDLL_T::SERVER, "Steam authenticated client '%s' (%llu)\n",
		playerName ? playerName : "<unnamed>",
		static_cast<unsigned long long>(clientSteamId));

#undef ERROR_AND_RETURN
#endif // !CLIENT_DLL

	return true;
}

//---------------------------------------------------------------------------------
// Purpose: connect new client
// Input  : *szName - 
//			*pNetChan - 
//			bFakePlayer - 
//			*conVars - 
//			*szMessage -
//			nMessageSize - 
// Output : true if connection was successful, false otherwise
//---------------------------------------------------------------------------------
bool CClient::Connect(const char* szName, CNetChan* pNetChan, bool bFakePlayer,
	NET_SetConVar::Vec_t* conVars, char* szMessage, int nMessageSize)
{
#ifndef CLIENT_DLL
	GetClientExtended()->Reset(); // Reset extended data.
#endif

	if (!CClient__Connect(this, szName, pNetChan, bFakePlayer, conVars, szMessage, nMessageSize))
		return false;

#ifndef CLIENT_DLL

#define REJECT_CONNECTION(fmt, ...) V_snprintf(szMessage, nMessageSize, fmt, ##__VA_ARGS__);

	if (!bFakePlayer)
	{
		// Client userinfo carries a fingerprint of enabled required mod IDs,
		// versions, and script contents for the server sign-on check. Check it before
		// authenticating, so a rejected client never leaves a Steam session open.
		KeyValues* fingerprint = m_ConVars ? m_ConVars->FindKey(MOD_MANIFEST_FINGERPRINT_CVAR_NAME) : nullptr;
		if (!ModSystem()->CheckClientCompatibility(fingerprint ? fingerprint->GetString() : "", szMessage, nMessageSize))
			return false;
	}

	if (sv_onlineAuthEnable.GetBool())
	{
		char authFailReason[512];
		if (!Authenticate(szName, authFailReason, sizeof(authFailReason)))
		{
			REJECT_CONNECTION("Failed to verify authentication token! [%s]", authFailReason);

			const bool bEnableLogging = sv_showconnecting.GetBool();
			if (bEnableLogging)
			{
				const char* const netAdr = pNetChan ? pNetChan->GetAddress() : "<unknown>";

				Warning(eDLL_T::SERVER, "Client '%s' ('%llu') failed online authentication! [%s]\n",
					netAdr, m_nOobNucleusID, authFailReason);
			}

			return false;
		}
	}

#undef REJECT_CONNECTION
#endif // !CLIENT_DLL

	return true;
}

//---------------------------------------------------------------------------------
// Purpose: connect new client
// Input  : *pClient - 
//			*szName - 
//			*pNetChan - 
//			bFakePlayer - 
//			*a5 - 
//			*szMessage -
//			nMessageSize - 
// Output : true if connection was successful, false otherwise
//---------------------------------------------------------------------------------
bool CClient::VConnect(CClient* pClient, const char* szName, CNetChan* pNetChan, bool bFakePlayer,
	NET_SetConVar::Vec_t* conVars, char* szMessage, int nMessageSize)
{
	return pClient->Connect(szName, pNetChan, bFakePlayer, conVars, szMessage, nMessageSize);
}

//---------------------------------------------------------------------------------
// Purpose: registers net messages
// Input  : *pClient - 
//			*pChan - 
// Output : true if setup was successful, false otherwise
//---------------------------------------------------------------------------------
bool CClient::VConnectionStart(CClient* pClient, CNetChan* pChan)
{
	pClient->RegisterNetMsgs(pChan);
	return CClient__ConnectionStart(pClient, pChan);
}

//---------------------------------------------------------------------------------
// Purpose: disconnect client
// Input  : nRepLvl - 
//			*szReason - 
//			... - 
//---------------------------------------------------------------------------------
void CClient::Disconnect(const Reputation_t nRepLvl, const char* szReason, ...)
{
	if (m_nSignonState != SIGNONSTATE::SIGNONSTATE_NONE)
	{
		char szBuf[1024];
		{/////////////////////////////
			va_list vArgs;
			va_start(vArgs, szReason);

			const int ret = V_vsnprintf(szBuf, sizeof(szBuf), szReason, vArgs);

			if (ret < 0)
				szBuf[0] = '\0';

			va_end(vArgs);
		}/////////////////////////////
		CClient__Disconnect(this, nRepLvl, szBuf);
	}
}

//---------------------------------------------------------------------------------
// Purpose: activate player
// Input  : *pClient - 
//---------------------------------------------------------------------------------
void CClient::VActivatePlayer(CClient* pClient)
{
	// Set the client instance to 'ready' before calling ActivatePlayer.
	pClient->SetPersistenceState(PERSISTENCE::PERSISTENCE_READY);
	CClient__ActivatePlayer(pClient);

#ifndef CLIENT_DLL
	const CNetChan* pNetChan = pClient->GetNetChan();

	if (pNetChan && sv_showconnecting.GetBool())
	{
		Msg(eDLL_T::SERVER, "Activated player #%d; channel %s(%s) ('%llu')\n",
			pClient->GetUserID(), pNetChan->GetName(), pNetChan->GetAddress(), pClient->GetNucleusID());
	}

	// Async global ban check + D1 career stats / loadout pre-fetch for human players
	const uint64_t steamId = pClient->GetNucleusID();
	if (!pClient->IsFakeClient() && steamId >= 76561197960265728ULL)
	{
		const int userId = pClient->GetUserID();
		g_StatsClient.FetchPlayerProfileAsync(steamId, [steamId, userId](const PlayerStatsProfile_t& prof)
		{
			if (!prof.banned)
				return;

			g_TaskQueue.Dispatch([steamId, userId, reason = prof.banReason]()
			{
				if (!g_pServer)
					return;
				for (int i = 0; i < g_pServer->GetMaxClients(); ++i)
				{
					CClient* pTarget = g_pServer->GetClient(i);
					if (pTarget && pTarget->IsConnected() && !pTarget->IsFakeClient() &&
						pTarget->GetUserID() == userId && pTarget->GetNucleusID() == steamId)
					{
						pTarget->Disconnect(Reputation_t::REP_MARK_BAD, "Globally banned: %s",
							reason.empty() ? "Account banned" : reason.c_str());
						break;
					}
				}
			}, 0);
		});
	}
#endif // !CLIENT_DLL
}

//---------------------------------------------------------------------------------
// Purpose: registers net messages
// Input  : *chan
//---------------------------------------------------------------------------------
void CClient::RegisterNetMsgs(CNetChan* chan)
{
}

static uint8_t** s_ppReplayRecorder = nullptr;

//---------------------------------------------------------------------------------
// Purpose: send a net message with replay.
//			set 'CNetMessage::m_nGroup' to 'NoReplay' to disable replay.
// Input  : *pMsg - 
//			bLocal - 
//			bForceReliable - 
//			bVoice - 
//---------------------------------------------------------------------------------
bool CClient::SendNetMsgEx(CNetMessage* pMsg, bool bLocal, bool bForceReliable, bool bVoice)
{
	if (!CanReplayMessage(pMsg))
	{
		// Don't copy the message into the replay buffer.
		pMsg->m_nGroup = NetMessageGroup::NoReplay;
	}
	else if (pMsg && pMsg->m_nGroup != NetMessageGroup::NoReplay && s_ppReplayRecorder)
	{
		// Guard against OOB client slot or unallocated/null replay bitbuffer (e.g. >playlist max_players
		// or mid-teardown in killcam-enabled modes like custom_tdm), which crashes at SendNetMsgEx+0x169.
		uint8_t* const pReplay = *s_ppReplayRecorder;
		if (pReplay && *pReplay)
		{
			const int32_t maxReplaySlots = *reinterpret_cast<const int32_t*>(pReplay + 0x04);
			uint8_t* const pSlots = *reinterpret_cast<uint8_t* const*>(pReplay + 0x28);
			const int32_t slot = GetUserID();
			bool bReplaySlotValid = (pSlots != nullptr && slot >= 0 && slot < maxReplaySlots);
			if (bReplaySlotValid)
			{
				const uint8_t* const pSlotBase = pSlots + static_cast<size_t>(slot) * 0x58u;
				if (!*reinterpret_cast<void* const*>(pSlotBase + 0x20u) ||
					!*reinterpret_cast<void* const*>(pSlotBase + 0x38u) ||
					!*reinterpret_cast<void* const*>(pSlotBase + 0x50u))
				{
					bReplaySlotValid = false;
				}
			}
			if (!bReplaySlotValid)
			{
				pMsg->m_nGroup = NetMessageGroup::NoReplay;
			}
		}
	}

	return CClient__SendNetMsgEx(this, pMsg, bLocal, bForceReliable, bVoice);
}

#ifdef DEDICATED
static void Hk_SnapshotDelta_Free(uint8_t* pDelta)
{
	if (!pDelta)
		return;

	void** const pBufs = reinterpret_cast<void**>(pDelta + 0x1C080);
	for (int i = 0; i < 4; ++i)
	{
		if (pBufs[i])
		{
			SV_FreeSnapshotBuffer(pBufs[i]);
			pBufs[i] = nullptr;
		}
	}
	*reinterpret_cast<uint32_t*>(pDelta) = 0;
}
#endif // DEDICATED

//---------------------------------------------------------------------------------
// Purpose: send a snapshot
// Input  : *pClient - 
//			*pFrame - 
//			nTick - 
//			nTickAck - 
//---------------------------------------------------------------------------------
void* CClient::VSendSnapshot(CClient* pClient, CClientFrame* pFrame, int nTick, int nTickAck)
{
#ifdef DEDICATED
	// Pre-allocate SnapshotDelta_s backing buffers (+0x1C080..+0x1C098, 24 MB/client in huge MP)
	// using on-demand OS page commit so real human players (and stressbots) only commit the
	// ~1-3 MB they actually touch while keeping 100% 1:1 capacity and layout.
	if (sv_opt_demand_commit_snapshots.GetBool() && pClient && g_ppFrameSnapshotManager && *g_ppFrameSnapshotManager)
	{
		CServer* const pServer = pClient->GetServer();
		const int32_t slot = static_cast<int32_t>(pClient->GetUserID());
		if (pServer && slot >= 0 && slot < MAX_PLAYERS)
		{
			uint8_t* const pClientSnapshotsBase = *reinterpret_cast<uint8_t**>(
				reinterpret_cast<uint8_t*>(pServer) + 0x2526400u);
			if (pClientSnapshotsBase)
			{
				uint8_t* const pSlotEntry = pClientSnapshotsBase + static_cast<size_t>(slot) * 0xC0008u;
				uint8_t* const pDelta = *reinterpret_cast<uint8_t**>(pSlotEntry + 0xC0000u);
				if (pDelta)
				{
					const uint32_t* const fsm = *g_ppFrameSnapshotManager;
					const uint32_t maxDwords = fsm[4];
					const uint32_t maxProps = fsm[3] + 0x4000u;

					uint32_t* const pDeltaHdr = reinterpret_cast<uint32_t*>(pDelta);
					if (pDeltaHdr[0] != maxProps || pDeltaHdr[1] != maxDwords)
					{
						Hk_SnapshotDelta_Free(pDelta);
						pDeltaHdr[0] = maxProps;
						pDeltaHdr[1] = maxDwords;

						const size_t propsBytes = static_cast<size_t>(maxProps) * 2u;
						const size_t dwordsBytes = static_cast<size_t>(maxDwords) * 4u;
						constexpr size_t kThreshold = 256u * 1024u;

						auto allocDeltaBuf = [&](size_t bytes, size_t align) -> void*
						{
							void* p = (bytes >= kThreshold) ? SV_DemandCommitAlloc(bytes) : nullptr;
							if (!p)
								p = AlignedMemAlloc()->Alloc(bytes, align);
							return p;
						};

						void** const pBufs = reinterpret_cast<void**>(pDelta + 0x1C080);
						pBufs[0] = allocDeltaBuf(propsBytes, 2);
						pBufs[1] = allocDeltaBuf(dwordsBytes, 4);
						pBufs[2] = allocDeltaBuf(dwordsBytes, 4);
						pBufs[3] = allocDeltaBuf(propsBytes, 2);
					}
				}
			}
		}
	}
#endif // DEDICATED
	return CClient__SendSnapshot(pClient, pFrame, nTick, nTickAck);
}

//---------------------------------------------------------------------------------
// Purpose: internal hook to 'CClient::SendNetMsgEx'
// Input  : *pClient - 
//			*pMsg - 
//			bLocal - 
//			bForceReliable - 
//			bVoice - 
//---------------------------------------------------------------------------------
bool CClient::VSendNetMsgEx(CClient* pClient, CNetMessage* pMsg, bool bLocal, bool bForceReliable, bool bVoice)
{
	return pClient->SendNetMsgEx(pMsg, bLocal, bForceReliable, bVoice);
}

//---------------------------------------------------------------------------------
// Purpose: write data into data blocks to send to the client
// Input  : &buf
//---------------------------------------------------------------------------------
void CClient::WriteDataBlock(CClient* pClient, bf_write& buf)
{
#ifndef CLIENT_DLL
	if (net_data_block_enabled->GetBool())
	{
		buf.WriteUBitLong(net_NOP, NETMSG_TYPE_BITS);

		const int remainingBits = buf.GetNumBitsWritten() % 8;

		if (remainingBits && (8 - remainingBits) > 0)
		{
			// fill the last bits in the last byte with NOP
			buf.WriteUBitLong(net_NOP, 8 - remainingBits);
		}

		const bool isMultiplayer = gpGlobals->gameMode < GameMode_t::PVE_MODE;
		pClient->m_DataBlockSender.WriteDataBlock(buf.GetData(), buf.GetNumBytesWritten(), isMultiplayer, buf.GetDebugName());
	}
	else
	{
		pClient->m_NetChannel->SendData(buf, true);
	}
#endif // !CLIENT_DLL
}

//---------------------------------------------------------------------------------
// Purpose: some versions of the binary have an optimization that shifts the 'this'
// pointer of the CClient structure by 8 bytes to avoid having to cache the vftable
// pointer if it never get used. Here we shift it back so it aligns again.
//---------------------------------------------------------------------------------
CClient* AdjustShiftedThisPointer(CClient* shiftedPointer)
{
	/* Original function called method "CClient::ExecuteStringCommand" with an optimization
	 * that shifted the 'this' pointer with 8 bytes.
	 * Since this has been inlined with "CClient::ProcessStringCmd" as of S2, the shifting
	 * happens directly to anything calling this function. */
	char* pShifted = reinterpret_cast<char*>(shiftedPointer) - 8;
	return reinterpret_cast<CClient*>(pShifted);
}

//---------------------------------------------------------------------------------
// Purpose: process string commands (kicking anyone attempting to DOS)
// Input  : *pClient - (ADJ)
//			*pMsg - 
// Output : false if cmd should be passed to CServerGameClients
//---------------------------------------------------------------------------------
bool CClient::VProcessStringCmd(CClient* pClient, NET_StringCmd* pMsg)
{
#ifndef CLIENT_DLL
	CClient* const pClient_Adj = AdjustShiftedThisPointer(pClient);

	// Jettison the cmd if the client isn't active.
	if (!pClient_Adj->IsActive())
		return true;

	CClientExtended* const pSlot = pClient_Adj->GetClientExtended();

	const double flStartTime = Plat_FloatTime();
	const int nCmdQuotaLimit = sv_quota_stringCmdsPerSecond.GetInt();

	if (!nCmdQuotaLimit)
		return true;

	const char* pCmd = pMsg->cmd;
	// Just skip if the cmd pointer is null, we still check if the
	// client sent too many commands and take appropriate actions.
	// The internal function discards the command if it's null.
	if (pCmd)
	{
		// There is an issue in CUtlBuffer::ParseToken() that causes it to read
		// past its buffer; mostly seems to happen on 32bit, but a carefully
		// crafted string should work on 64bit too). The fix is to just null 
		// everything past the maximum allowed length. The second 'theoretical'
		// fix would be to properly fix CUtlBuffer::ParseToken() by computing
		// the UTF8 character size each iteration and check if it still doesn't
		// exceed bounds.
		memset(&pMsg->buffer[STRINGCMD_MAX_LEN],
			'\0', sizeof(pMsg->buffer) - (STRINGCMD_MAX_LEN));

		if (!V_IsValidUTF8(pCmd))
		{
			Warning(eDLL_T::SERVER, "Removing client '%s' from slot #%i ('%llu' sent invalid string command!)\n",
				pClient_Adj->GetNetChan()->GetAddress(), pClient_Adj->GetUserID(), pClient_Adj->GetNucleusID());

			pClient_Adj->Disconnect(Reputation_t::REP_MARK_BAD, "#DISCONNECT_INVALID_STRINGCMD");
			return true;
		}
	}

	if (flStartTime - pSlot->m_flStringCommandQuotaTimeStart >= 1.0)
	{
		pSlot->m_flStringCommandQuotaTimeStart = flStartTime;
		pSlot->m_nStringCommandQuotaCount = 0;
	}
	++pSlot->m_nStringCommandQuotaCount;

	if (pSlot->m_nStringCommandQuotaCount > nCmdQuotaLimit)
	{
		Warning(eDLL_T::SERVER, "Removing client '%s' from slot #%i ('%llu' exceeded string command quota!)\n",
			pClient_Adj->GetNetChan()->GetAddress(), pClient_Adj->GetUserID(), pClient_Adj->GetNucleusID());

		pClient_Adj->Disconnect(Reputation_t::REP_MARK_BAD, "#DISCONNECT_STRINGCMD_OVERFLOW");
		return true;
	}
#endif // !CLIENT_DLL

	return CClient__ProcessStringCmd(pClient, pMsg);
}

//---------------------------------------------------------------------------------
// Purpose: process set convar
// Input  : *pClient - (ADJ)
//			*pMsg - 
// Output : 
//---------------------------------------------------------------------------------
bool CClient::VProcessSetConVar(CClient* pClient, NET_SetConVar* pMsg)
{
#ifndef CLIENT_DLL
	CClient* const pAdj = AdjustShiftedThisPointer(pClient);
	CClientExtended* const pSlot = pAdj->GetClientExtended();

	// This loop never exceeds 255 iterations, NET_SetConVar::ReadFromBuffer(...)
	// reads and inserts up to 255 entries in the vector (reads a byte for size).
	FOR_EACH_VEC(pMsg->m_ConVars, i)
	{
		const NET_SetConVar::Cvar_s& entry = pMsg->m_ConVars[i];
		const char* const name = entry.name;
		const char* const value = entry.value;

		// Discard any ConVar change request if it contains funky characters.
		bool bFunky = false;
		for (const char* s = name; *s != '\0'; ++s)
		{
			if (!V_isalnum(*s) && *s != '_')
			{
				bFunky = true;
				break;
			}
		}
		if (bFunky)
		{
			DevWarning(eDLL_T::SERVER, "Ignoring ConVar change request for variable '%s' from client '%s'; invalid characters in the variable name\n",
				name, pAdj->GetClientName());
			continue;
		}

		// The initial set of ConVars must contain all client ConVars that are
		// flagged UserInfo. This is a simple fix to exploits that send bogus
		// data later, and catches bugs, such as new UserInfo ConVars appearing
		// later, which shouldn't happen.
		if (pSlot->m_bInitialConVarsSet && !pAdj->m_ConVars->FindKey(name))
		{
			DevWarning(eDLL_T::SERVER, "UserInfo update from \"%s\" ignored: %s = %s\n",
				pAdj->GetClientName(), name, value);
			continue;
		}

		// Add ConVar to list and set string.
		pAdj->m_ConVars->SetString(name, value);
		DevMsg(eDLL_T::SERVER, "UserInfo update from \"%s\": %s = %s\n", pAdj->GetClientName(), name, value);
	}

	pSlot->m_bInitialConVarsSet = true;
	pAdj->m_bConVarsChanged = true;
#endif // !CLIENT_DLL

	return true;
}

#ifndef CLIENT_DLL
//---------------------------------------------------------------------------------
// Purpose: When the client is muted and they speak send a text chat message to alert them they are banned
// Input  : *pClient
//---------------------------------------------------------------------------------
static void InformClientAboutCommsBanTriggeredByVoice(CClient* const pClient)
{
	CClientExtended* const pClientExtended = pClient->GetClientExtended();

	if (!pClientExtended->HasBeenPromptedFromVoiceAboutBan())
	{
		CPlayer* const pPlayer = UTIL_PlayerByIndex(pClient->GetHandle());

		if (!pPlayer || !pPlayer->IsConnected())
			return;	

		CSingleUserRecipientFilter filter(pPlayer);
		v_UserMessageBegin(&filter, "SayText", 2);

		MessageWriteByte(pPlayer->GetEdict());
		MessageWriteString(pClient->GetClientExtended()->GetCommsMuteDisplayMessage());
		MessageWriteBool(true);

		MessageEnd();

		pClientExtended->SetHasBeenPromptedFromVoiceAboutBan(true);
	}
}

//---------------------------------------------------------------------------------
// Purpose: This builds and stores the message we send to a client when they are comms banned
// Input  : *pszReason -
//				 *pszExpiryTimestamp - 
// Output : 
//---------------------------------------------------------------------------------
void CClientExtended::BuildCommsBanDisplayMessage(const char* pszReasonStr, const char* pszExpiryTimestamp)
{
    CFmtStr fmt;
    const bool isTempBan = VALID_CHARSTAR(pszExpiryTimestamp);

    //The default bansystem reason for when there is no reason from the MS is this
    //TODO: Localize this string into what it should be, for now we just give a descriptive default
    if (pszReasonStr)
    {
        if (V_strcmp("#DISCONNECT_BANNED", pszReasonStr) == 0)
        {
            pszReasonStr = "Communication Banned";
        }
    }

    fmt.Format("You have an active %s communications ban.\nReason: %s",
        isTempBan ? "temporary" : "permanent",
        pszReasonStr ? pszReasonStr : "None"
    );

    if (isTempBan)
    {
        fmt.AppendFormat("\nExpiry: %s", pszExpiryTimestamp);
    }

    m_MuteDisplayPrompt = fmt;
}
#endif

//---------------------------------------------------------------------------------
// Purpose: process voice data
// Input  : *pClient - (ADJ)
//			*pMsg - 
// Output : 
//---------------------------------------------------------------------------------
bool CClient::VProcessVoiceData(CClient* pClient, CLC_VoiceData* pMsg)
{
#ifndef CLIENT_DLL
	char voiceDataBuffer[4096];
	const int bitsRead = pMsg->m_DataIn.ReadBitsClamped(voiceDataBuffer, pMsg->m_nLength);

	if (pMsg->m_DataIn.IsOverflowed())
		return false;

	CClient* const pAdj = AdjustShiftedThisPointer(pClient);
	
	//Is our client communication banned
	if (pAdj->GetClientExtended()->IsClientCommsBanned())
	{
		//Should we apply the communication ban based on what the host has decided
		if (SV_ShouldApplyVoiceChatGlobalMutes())
		{
			InformClientAboutCommsBanTriggeredByVoice(pAdj);
			return true;
		}
	}

	SV_BroadcastVoiceData(pAdj, Bits2Bytes(bitsRead), voiceDataBuffer);
#endif // !CLIENT_DLL

	return true;
}

//---------------------------------------------------------------------------------
// Purpose: process durango voice data
// Input  : *pClient - (ADJ)
//			*pMsg - 
// Output : 
//---------------------------------------------------------------------------------
bool CClient::VProcessDurangoVoiceData(CClient* pClient, CLC_DurangoVoiceData* pMsg)
{
#ifndef CLIENT_DLL
	char voiceDataBuffer[4096];
	const int bitsRead = pMsg->m_DataIn.ReadBitsClamped(voiceDataBuffer, pMsg->m_nLength);

	if (pMsg->m_DataIn.IsOverflowed())
		return false;

	CClient* const pAdj = AdjustShiftedThisPointer(pClient);

	//Is our client communication banned
	if (pAdj->GetClientExtended()->IsClientCommsBanned())
	{
		//Should we apply the communication ban based on what the host has decided
		if (SV_ShouldApplyVoiceChatGlobalMutes())
		{
			InformClientAboutCommsBanTriggeredByVoice(pAdj);
			return true;
		}
	}

	SV_BroadcastDurangoVoiceData(pAdj, Bits2Bytes(bitsRead), voiceDataBuffer,
		pMsg->m_xid, pMsg->m_unknown, pMsg->m_useVoiceStream, pMsg->m_skipXidCheck);
#endif // !CLIENT_DLL

	return true;
}

//---------------------------------------------------------------------------------
// Purpose: set UserCmd time buffer
// Input  : numUserCmdProcessTicksMax - 
//			tickInterval - 
//---------------------------------------------------------------------------------
void CClientExtended::InitializeMovementTimeForUserCmdProcessing(const int numUserCmdProcessTicksMax, const float tickInterval)
{
	// Grant the client some time buffer to execute user commands
	m_flMovementTimeForUserCmdProcessingRemaining += tickInterval;

	// but never accumulate more than N ticks
	if (m_flMovementTimeForUserCmdProcessingRemaining > numUserCmdProcessTicksMax * tickInterval)
		m_flMovementTimeForUserCmdProcessingRemaining = numUserCmdProcessTicksMax * tickInterval;
}

//---------------------------------------------------------------------------------
// Purpose: consume UserCmd time buffer
// Input  : flTimeNeeded -
// Output : max time allowed for processing
//---------------------------------------------------------------------------------
float CClientExtended::ConsumeMovementTimeForUserCmdProcessing(const float flTimeNeeded)
{
	if (m_flMovementTimeForUserCmdProcessingRemaining <= 0.0f)
		return 0.0f;
	else if (flTimeNeeded > m_flMovementTimeForUserCmdProcessingRemaining + FLT_EPSILON)
	{
		const float flResult = m_flMovementTimeForUserCmdProcessingRemaining;
		m_flMovementTimeForUserCmdProcessingRemaining = 0.0f;

		return flResult;
	}
	else
	{
		m_flMovementTimeForUserCmdProcessingRemaining -= flTimeNeeded;

		if (m_flMovementTimeForUserCmdProcessingRemaining < 0.0f)
			m_flMovementTimeForUserCmdProcessingRemaining = 0.0f;

		return flTimeNeeded;
	}
}

void VClient::Detour(const bool bAttach) const
{
#ifndef CLIENT_DLL
	if (bAttach && CClient__SendNetMsgEx && !s_ppReplayRecorder)
	{
		// CClient::SendNetMsgEx + 0x2A: 48 8B 05 <disp32> (mov rax, [g_pReplayRecorder])
		const uint8_t* const fn = reinterpret_cast<const uint8_t*>(CClient__SendNetMsgEx);
		if (fn[0x2A] == 0x48 && fn[0x2B] == 0x8B && fn[0x2C] == 0x05)
		{
			const int32_t disp = *reinterpret_cast<const int32_t*>(fn + 0x2D);
			s_ppReplayRecorder = reinterpret_cast<uint8_t**>(const_cast<uint8_t*>(fn + 0x31 + disp));
		}
	}
	DetourSetup(&CClient__Clear, &CClient::VClear, bAttach);
	DetourSetup(&CClient__Connect, &CClient::VConnect, bAttach);
	DetourSetup(&CClient__ConnectionStart, &CClient::VConnectionStart, bAttach);
	DetourSetup(&CClient__ActivatePlayer, &CClient::VActivatePlayer, bAttach);
	DetourSetup(&CClient__SendNetMsgEx, &CClient::VSendNetMsgEx, bAttach);
#ifdef DEDICATED
	if (v_SnapshotDelta_Free)
		DetourSetup(&v_SnapshotDelta_Free, &Hk_SnapshotDelta_Free, bAttach);
	DetourSetup(&CClient__SendSnapshot, &CClient::VSendSnapshot, bAttach);
#endif // DEDICATED
	DetourSetup(&CClient__WriteDataBlock, &CClient::WriteDataBlock, bAttach);

	DetourSetup(&CClient__ProcessStringCmd, &CClient::VProcessStringCmd, bAttach);
	DetourSetup(&CClient__ProcessSetConVar, &CClient::VProcessSetConVar, bAttach);
	DetourSetup(&CClient__ProcessVoiceData, &CClient::VProcessVoiceData, bAttach);
	DetourSetup(&CClient__ProcessDurangoVoiceData, &CClient::VProcessDurangoVoiceData, bAttach);
#endif // !CLIENT_DLL
}
