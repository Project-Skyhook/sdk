//=============================================================================//
// 
// Purpose: Expose native code to VScript API
// 
//-----------------------------------------------------------------------------
// 
// Read the documentation in 'game/shared/vscript_shared.cpp' before modifying
// existing code or adding new code!
// 
// To create server script bindings:
// - use the DEFINE_SERVER_SCRIPTFUNC_NAMED() macro.
// - prefix your function with "ServerScript_" i.e.: "ServerScript_GetVersion".
// 
//=============================================================================//

#include "core/stdafx.h"
#include "common/callback.h"
#include "engine/server/server.h"
#include "engine/host_state.h"
#include "engine/debugoverlay.h"
#include "pluginsystem/pluginsystem.h"
#include "vscript/vscript.h"
#include "vscript/languages/squirrel_re/include/sqvm.h"

#include "game/shared/vscript_gamedll_defs.h"

#include "game/shared/vscript_shared.h"
#include "game/shared/vscript_debug_overlay_shared.h"

#include "liveapi/liveapi.h"
#include "vscript_server.h"
#include "game/shared/arenas/weapon_spread.h"
#include "game/shared/arenas/akimbo/akimbo.h"
#include "player.h"
#include "util_server.h"
#include "detour_impl.h"
#include "bots/bot_manager.h"
#include "networksystem/statsclient.h"
#include "networksystem/hostmigration.h"

/*
=====================
SQVM_ServerScript_f

  Executes input on the
  VM in SERVER context.
=====================
*/
static void SQVM_ServerScript_f(const CCommand& args)
{
    if (args.ArgC() >= 2)
    {
        Script_Execute(args.ArgS(), SQCONTEXT::SERVER);
    }
}
static ConCommand script("script", SQVM_ServerScript_f, "Run input code as SERVER script on the VM", FCVAR_DEVELOPMENTONLY | FCVAR_GAMEDLL | FCVAR_CHEAT | FCVAR_SERVER_FRAME_THREAD);

//-----------------------------------------------------------------------------
// Purpose: server NDebugOverlay proxies
//-----------------------------------------------------------------------------
static SQRESULT ServerScript_DebugDrawSolidBox(HSQUIRRELVM v)
{
    return SharedScript_DebugDrawSolidBox(v);
}
static SQRESULT ServerScript_DebugDrawSweptBox(HSQUIRRELVM v)
{
    return SharedScript_DebugDrawSweptBox(v);
}
static SQRESULT ServerScript_DebugDrawTriangle(HSQUIRRELVM v)
{
    return SharedScript_DebugDrawTriangle(v);
}
static SQRESULT ServerScript_DebugDrawSolidSphere(HSQUIRRELVM v)
{
    return SharedScript_DebugDrawSolidSphere(v);
}
static SQRESULT ServerScript_DebugDrawCapsule(HSQUIRRELVM v)
{
    return SharedScript_DebugDrawCapsule(v);
}

//-----------------------------------------------------------------------------
// Purpose: calculates the duration for the debug text overlay
//-----------------------------------------------------------------------------
static float ServerScript_DebugScreenText_DetermineDuration(HSQUIRRELVM v)
{
    const float serverFPS = script_server_fps->GetFloat();
    // Make sure the overlay exists as long as the entire server
    // script frame, as it must last until the next call from the
    // server is initiated. Otherwise the following happens:
    // 
    // - 1 / script_server_fps < NDEBUG_PERSIST_TILL_NEXT_SERVER =
    //                           text will flicker as they decay
    //                           before the next frame is fired.
    // - 1 / script_server_fps > NDEBUG_PERSIST_TILL_NEXT_SERVER =
    //                           text will overlap with previous
    //                           as the prev hasn't decayed yet.
    return 1.0f / serverFPS;
}

//-----------------------------------------------------------------------------
// Purpose: internal handler for adding debug texts on screen through scripts
//-----------------------------------------------------------------------------
static void ServerScript_Internal_DebugScreenTextWithColor(HSQUIRRELVM v, const float posX, const float posY, const Color color, const char* const text)
{
    const float duration = ServerScript_DebugScreenText_DetermineDuration(v);
    g_pDebugOverlay->AddScreenTextOverlay(posX, posY, duration, color.r(), color.g(), color.b(), color.a(), text);
}

//-----------------------------------------------------------------------------
// Purpose: adds a debug text on the screen at given position
//-----------------------------------------------------------------------------
static SQRESULT ServerScript_DebugScreenText(HSQUIRRELVM v)
{
    if (g_pDebugOverlay)
    {
        SQFloat posX;
        SQFloat posY;
        const SQChar* text = nullptr;

        sq_getfloat(v, 2, &posX);
        sq_getfloat(v, 3, &posY);
        sq_getstring(v, 4, &text);

        const Color color(255, 255, 255, 255);
        ServerScript_Internal_DebugScreenTextWithColor(v, posX, posY, color, text);
    }

    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

//-----------------------------------------------------------------------------
// Purpose: adds a debug text on the screen at given position with color
//-----------------------------------------------------------------------------
static SQRESULT ServerScript_DebugScreenTextWithColor(HSQUIRRELVM v)
{
    if (g_pDebugOverlay)
    {
        SQFloat posX;
        SQFloat posY;
        const SQChar* text = nullptr;
        const SQVector3D* colorVec = nullptr;

        sq_getfloat(v, 2, &posX);
        sq_getfloat(v, 3, &posY);
        sq_getstring(v, 4, &text);
        sq_getvector(v, 5, &colorVec);

        const Color color = Script_VectorToColor(colorVec, 1.0f);
        ServerScript_Internal_DebugScreenTextWithColor(v, posX, posY, color, text);
    }

    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

//-----------------------------------------------------------------------------
// Purpose: sets whether the server could auto reload at this time (e.g. if
// server admin has host_autoReloadRate AND host_autoReloadRespectGameState
// set, and its time to auto reload, but the match hasn't finished yet, wait
// until this is set to proceed the reload of the server
//-----------------------------------------------------------------------------
static SQRESULT ServerScript_SetAutoReloadState(HSQUIRRELVM v)
{
    SQBool state = false;
    sq_getbool(v, 2, &state);

    g_hostReloadState = state;
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

//-----------------------------------------------------------------------------
// Purpose: kicks a player by given name
//-----------------------------------------------------------------------------
static SQRESULT ServerScript_KickPlayerByName(HSQUIRRELVM v)
{
    const SQChar* playerName = nullptr;
    const SQChar* reason = nullptr;

    sq_getstring(v, 2, &playerName);
    sq_getstring(v, 3, &reason);

    if (!VALID_CHARSTAR(playerName))
    {
        v_SQVM_ScriptError("Empty or null player name");
        SCRIPT_CHECK_AND_RETURN(v, SQ_ERROR);
    }

    // Discard empty strings, this will use the default message instead.
    if (!VALID_CHARSTAR(reason))
        reason = nullptr;

    g_BanSystem.KickPlayerByName(playerName, reason);
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

//-----------------------------------------------------------------------------
// Purpose: kicks a player by given handle or id
//-----------------------------------------------------------------------------
static SQRESULT ServerScript_KickPlayerById(HSQUIRRELVM v)
{
    const SQChar* playerHandle = nullptr;
    const SQChar* reason = nullptr;

    sq_getstring(v, 2, &playerHandle);
    sq_getstring(v, 3, &reason);

    if (!VALID_CHARSTAR(playerHandle))
    {
        v_SQVM_ScriptError("Empty or null player handle");
        SCRIPT_CHECK_AND_RETURN(v, SQ_ERROR);
    }

    // Discard empty strings, this will use the default message instead.
    if (!VALID_CHARSTAR(reason))
        reason = nullptr;

    g_BanSystem.KickPlayerById(playerHandle, reason);
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

//-----------------------------------------------------------------------------
// Purpose: bans a player by given name
//-----------------------------------------------------------------------------
static SQRESULT ServerScript_BanPlayerByName(HSQUIRRELVM v)
{
    const SQChar* playerName = nullptr;
    const SQChar* reason = nullptr;

    sq_getstring(v, 2, &playerName);
    sq_getstring(v, 3, &reason);

    if (!VALID_CHARSTAR(playerName))
    {
        v_SQVM_ScriptError("Empty or null player name");
        SCRIPT_CHECK_AND_RETURN(v, SQ_ERROR);
    }

    // Discard empty strings, this will use the default message instead.
    if (!VALID_CHARSTAR(reason))
        reason = nullptr;

    g_BanSystem.BanPlayerByName(playerName, reason);
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

//-----------------------------------------------------------------------------
// Purpose: bans a player by given handle or id
//-----------------------------------------------------------------------------
static SQRESULT ServerScript_BanPlayerById(HSQUIRRELVM v)
{
    const SQChar* playerHandle = nullptr;
    const SQChar* reason = nullptr;

    sq_getstring(v, 2, &playerHandle);
    sq_getstring(v, 3, &reason);

    if (!VALID_CHARSTAR(playerHandle))
    {
        v_SQVM_ScriptError("Empty or null player handle");
        SCRIPT_CHECK_AND_RETURN(v, SQ_ERROR);
    }

    // Discard empty strings, this will use the default message instead.
    if (!VALID_CHARSTAR(reason))
        reason = nullptr;

    g_BanSystem.BanPlayerById(playerHandle, reason);
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

//-----------------------------------------------------------------------------
// Purpose: unbans a player by given nucleus id or ip address
//-----------------------------------------------------------------------------
static SQRESULT ServerScript_UnbanPlayer(HSQUIRRELVM v)
{
    const SQChar* szCriteria = nullptr;
    sq_getstring(v, 2, &szCriteria);

    if (!VALID_CHARSTAR(szCriteria))
    {
        v_SQVM_ScriptError("Empty or null player criteria");
        SCRIPT_CHECK_AND_RETURN(v, SQ_ERROR);
    }

    g_BanSystem.UnbanPlayer(szCriteria);
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static SQRESULT ServerScript_BroadcastServerTextMessage(HSQUIRRELVM v)
{
    const SQChar* pszPrefix = nullptr;
    const SQChar* pszMessage = nullptr;
    SQBool bAdminMsg = false;

    sq_getstring(v, 2, &pszPrefix);
    sq_getstring(v, 3, &pszMessage);
    sq_getbool(v, 4, &bAdminMsg);

    if (!VALID_CHARSTAR(pszPrefix))
    {
        v_SQVM_ScriptError("Null prefix string");
        SCRIPT_CHECK_AND_RETURN(v, SQ_ERROR);
    }

    if (!VALID_CHARSTAR(pszMessage))
    {
        v_SQVM_ScriptError("Null message string");
        SCRIPT_CHECK_AND_RETURN(v, SQ_ERROR);
    }

    SVC_SystemSayText message(pszPrefix, pszMessage, bAdminMsg);

    g_pServer->BroadcastMessage(&message, true, false);
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static SQRESULT ServerScript_SendServerTextMessage(HSQUIRRELVM v)
{
    CPlayer* pPlayer = nullptr;
    const SQChar* pszPrefix = nullptr;
    const SQChar* pszMessage = nullptr;
    SQBool bAdminMsg = false;

    if (!v_sq_getentity(v, reinterpret_cast<SQEntity*>(&pPlayer)))
        return SQ_ERROR;

    sq_getstring(v, 2, &pszPrefix);
    sq_getstring(v, 3, &pszMessage);
    sq_getbool(v, 4, &bAdminMsg);

    if (!VALID_CHARSTAR(pszPrefix))
    {
        v_SQVM_ScriptError("Null prefix string");
        SCRIPT_CHECK_AND_RETURN(v, SQ_ERROR);
    }

    if (!VALID_CHARSTAR(pszMessage))
    {
        v_SQVM_ScriptError("Null message string");
        SCRIPT_CHECK_AND_RETURN(v, SQ_ERROR);
    }
    
    CClient* const pClient = g_pServer->GetClient(pPlayer->GetEdict() - 1);
    
    if (!pClient)
        return SQ_ERROR;

    SVC_SystemSayText message(pszPrefix, pszMessage, bAdminMsg);
    
    sq_pushbool(v, pClient->SendNetMsgEx(&message, false, false, false));
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

//-----------------------------------------------------------------------------
// Purpose: gets the number of real players on this server
//-----------------------------------------------------------------------------
static SQRESULT ServerScript_GetNumHumanPlayers(HSQUIRRELVM v)
{
    sq_pushinteger(v, g_pServer->GetNumHumanPlayers());
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

//-----------------------------------------------------------------------------
// Purpose: gets the number of fake players on this server
//-----------------------------------------------------------------------------
static SQRESULT ServerScript_GetNumFakeClients(HSQUIRRELVM v)
{
    sq_pushinteger(v, g_pServer->GetNumFakeClients());
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

//-----------------------------------------------------------------------------
// Purpose: gets our current session id
//-----------------------------------------------------------------------------
static SQRESULT ServerScript_GetSessionID(HSQUIRRELVM v)
{
    sq_pushstring(v, g_LogSessionUUID.c_str(), (SQInteger)g_LogSessionUUID.length());
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

//-----------------------------------------------------------------------------
// Purpose: set remaining flight time in the player's replicated glide meter
//-----------------------------------------------------------------------------
static SQRESULT ServerScript_SetGlideMeter(HSQUIRRELVM v)
{
    CPlayer* player = nullptr;
    if (!v_sq_getentity(v, (SQEntity*)&player))
        return SQ_ERROR;

    SQFloat seconds;
    if (SQ_FAILED(sq_getfloat(v, 2, &seconds)) || !IsFinite(seconds) || seconds < 0.0f)
    {
        v_SQVM_ScriptError("Glide time must be a finite, non-negative number");
        return SQ_ERROR;
    }

    player->SetGlideMeter(seconds);
    SCRIPT_CHECK_AND_RETURN(v, 0);
}

//-----------------------------------------------------------------------------
// Purpose: scale a player's model and collision bounds from the server
//-----------------------------------------------------------------------------
static SQRESULT ServerScript_SetHullScale(HSQUIRRELVM v)
{
    CPlayer* player = nullptr;
    if (!v_sq_getentity(v, (SQEntity*)&player))
        return SQ_ERROR;

    SQFloat scale = 0.0f;
    sq_getfloat(v, 2, &scale);
    sq_pushbool(v, player->SetHullScale(scale));
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static SQRESULT ServerScript_GetHullScale(HSQUIRRELVM v)
{
    CPlayer* player = nullptr;
    if (!v_sq_getentity(v, (SQEntity*)&player))
        return SQ_ERROR;

    sq_pushfloat(v, player->GetHullScale());
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

//-----------------------------------------------------------------------------
// Purpose: sets a class var on the server and each client
//-----------------------------------------------------------------------------
static SQRESULT ServerScript_ScriptSetClassVar(HSQUIRRELVM v)
{
    CPlayer* player = nullptr;

    if (!v_sq_getentity(v, (SQEntity*)&player))
        return SQ_ERROR;

    const SQChar* key = nullptr;
    sq_getstring(v, 2, &key);

    if (!VALID_CHARSTAR(key))
    {
        v_SQVM_ScriptError("Empty or null class key");
        SCRIPT_CHECK_AND_RETURN(v, SQ_ERROR);
    }

    const SQChar* val = nullptr;
    sq_getstring(v, 3, &val);

    if (!VALID_CHARSTAR(val))
    {
        v_SQVM_ScriptError("Empty or null class value");
        SCRIPT_CHECK_AND_RETURN(v, SQ_ERROR);
    }

    CClient* const client = g_pServer->GetClient(player->GetEdict() - 1);
    SVC_SetClassVar msg(key, val);

    const bool success = client->SendNetMsgEx(&msg, false, true, false);

    if (success)
    {
        const char* pArgs[3] = {
            "_setClassVarServer",
            key,
            val
        };

        const CCommand cmd((int)V_ARRAYSIZE(pArgs), pArgs, cmd_source_t::kCommandSrcCode);
        const int oldIdx = *g_nCommandClientIndex;

        *g_nCommandClientIndex = client->GetUserID();
        v__setClassVarServer_f(cmd);

        *g_nCommandClientIndex = oldIdx;
    }

    sq_pushbool(v, success);
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

//-----------------------------------------------------------------------------
// Purpose: checks if the provided hull type is valid
//-----------------------------------------------------------------------------
static bool Internal_ServerScript_ValidateHull(const SQInteger hull)
{
    if (hull < 0 || hull >= Hull_e::NUM_HULLS)
    {
        v_SQVM_ScriptError("Hull type with value %d does not index the maximum number of hulls(%d)", hull, Hull_e::NUM_HULLS);
        return false;
    }

    return true;
}

//-----------------------------------------------------------------------------
// Purpose: checks if the provided half-extents is valid
//-----------------------------------------------------------------------------
static bool Internal_ServerScript_NavMesh_GetExtents(HSQUIRRELVM v, const SQInteger stackIdx, rdVec3D* const out)
{
    const SQVector3D* extents = nullptr;
    sq_getvector(v, stackIdx, &extents);

    const SQFloat maxMagnitudeSqr = 9000000.0f;
    const SQFloat magnitudeSqr = extents->Dot();

    if (magnitudeSqr > maxMagnitudeSqr)
    {
        v_SQVM_ScriptError("Extents magnitude (%f) is too big. Max magnitude is %f", sqrtf(magnitudeSqr), sqrtf(maxMagnitudeSqr));
        return false;
    }

    if (extents->x <= 0.f || extents->y <= 0.f || extents->z <= 0.f)
    {
        v_SQVM_ScriptError("Extents elements (%f, %f, %f) must all be greater than zero", extents->x, extents->y, extents->z);
        return false;
    }

    out->init(extents->x, extents->y, extents->z);
    return true;
}

//-----------------------------------------------------------------------------
// Purpose: finds the nearest poly to given point, with an optional bounds filter.
//-----------------------------------------------------------------------------
static bool Internal_ServerScript_NavMesh_FindNearestPos(HSQUIRRELVM v, const bool useBounds)
{
    SQInteger hullIdx;
    sq_getinteger(v, useBounds ? 4 : 3, &hullIdx);

    if (!Internal_ServerScript_ValidateHull(hullIdx))
        return false;

    const Hull_e hullType = Hull_e(hullIdx);

    const NavMeshType_e navType = NAI_Hull::NavMeshType(hullType);
    const dtNavMesh* const nav = Detour_GetNavMeshByType(navType);

    if (!nav)
    {
        v_SQVM_ScriptError("NavMesh \"%s\" for hull \"%s\" hasn't been loaded!",
            NavMesh_GetNameForType(navType), g_aiHullNames[hullType]);

        return false;
    }

    rdVec3D halfExtents;

    if (useBounds)
    {
        if (!Internal_ServerScript_NavMesh_GetExtents(v, 3, &halfExtents))
            return false;
    }
    else
    {
        const Vector3D& maxs = NAI_Hull::Maxs(hullType);
        halfExtents.init(maxs.x, maxs.y, maxs.z);
    }

    const SQVector3D* point = nullptr;
    sq_getvector(v, 2, &point);

    const rdVec3D searchPoint(point->x, point->y, point->z);

    dtNavMeshQuery query;
    query.attachNavMeshUnsafe(nav);

    dtQueryFilter filter;
    filter.setIncludeFlags(DT_POLYFLAGS_ALL);
    filter.setExcludeFlags(DT_POLYFLAGS_DISABLED);

    dtPolyRef nearestRef;
    rdVec3D nearestPt;

    const dtStatus status = query.findNearestPoly(&searchPoint, &halfExtents, &filter, &nearestRef, &nearestPt);

    if (dtStatusFailed(status) || !nearestRef)
    {
        v->PushNull();
        return true;
    }

    const SQVector3D result(nearestPt.x, nearestPt.y, nearestPt.z);
    sq_pushvector(v, &result);

    return true;
}

//-----------------------------------------------------------------------------
// Purpose: finds the nearest polygon to provided point
//-----------------------------------------------------------------------------
static SQRESULT ServerScript_NavMesh_GetNearestPos(HSQUIRRELVM v)
{
    const bool ret = Internal_ServerScript_NavMesh_FindNearestPos(v, false);

    if (!ret)
        SCRIPT_CHECK_AND_RETURN(v, SQ_ERROR);

    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

//-----------------------------------------------------------------------------
// Purpose: finds the nearest polygon to provided point within extents
//-----------------------------------------------------------------------------
static SQRESULT ServerScript_NavMesh_GetNearestPosInBounds(HSQUIRRELVM v)
{
    const bool ret = Internal_ServerScript_NavMesh_FindNearestPos(v, true);

    if (!ret)
        SCRIPT_CHECK_AND_RETURN(v, SQ_ERROR);

    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

//-----------------------------------------------------------------------------
// Purpose: saves a recorded animation on the disk to be used by bakery
//-----------------------------------------------------------------------------
static SQRESULT ServerScript_SaveRecordedAnimation(HSQUIRRELVM v)
{
    if (!developer->GetBool())
    {
        v_SQVM_ScriptError("SaveRecordedAnimation() is dev only!");
        SCRIPT_CHECK_AND_RETURN(v, SQ_ERROR);
    }

    AnimRecordingAssetHeader_s* const animRecording = v_ServerScript_GetRecordedAnimationFromCurrentStack(v);

    if (!animRecording)
    {
        v_SQVM_ScriptError("Parameter must be a recorded animation");
        SCRIPT_CHECK_AND_RETURN(v, SQ_ERROR);
    }

    if (animRecording->numRecordedFrames == 0)
    {
        v_SQVM_ScriptError("Recorded animation has 0 frames");
        SCRIPT_CHECK_AND_RETURN(v, SQ_ERROR);
    }

    const SQChar* fileName = nullptr;
    sq_getstring(v, 3, &fileName);

    char fileNameBuf[MAX_OSPATH];
    const int fmtResult = snprintf(fileNameBuf, sizeof(fileNameBuf), "anim_recording/%s.anir", fileName);

    if (fmtResult < 0)
    {
        v_SQVM_ScriptError("Failed to format recorded animation file name; provided name \"%s\" is invalid", fileName);
        SCRIPT_CHECK_AND_RETURN(v, SQ_ERROR);
    }

    FileSystem()->CreateDirHierarchy("anim_recording/", "MOD");
    FileHandle_t animRecordingFile = FileSystem()->Open(fileNameBuf, "wb", "MOD");

    if (animRecordingFile == FILESYSTEM_INVALID_HANDLE)
    {
        v_SQVM_ScriptError("Failed to open recorded animation file \"%s\" for write", fileNameBuf);
        SCRIPT_CHECK_AND_RETURN(v, SQ_ERROR);
    }

    AnimRecordingFileHeader_s fileHdr;

    fileHdr.magic = ANIR_FILE_MAGIC;
    fileHdr.fileVersion = ANIR_FILE_VERSION;
    fileHdr.assetVersion = ANIR_ASSET_VERSION;

    fileHdr.startPos = animRecording->startPos;
    fileHdr.startAngles = animRecording->startAngles;

    fileHdr.stringBufSize = 0;

    fileHdr.numElements = 0;
    fileHdr.numSequences = 0;

    fileHdr.numRecordedFrames = animRecording->numRecordedFrames;
    fileHdr.numRecordedOverlays = animRecording->numRecordedOverlays;

    fileHdr.animRecordingId = animRecording->animRecordingId;
    FileSystem()->Write(&fileHdr, sizeof(AnimRecordingFileHeader_s), animRecordingFile);

    // This information can only be retrieved by counting the number
    // of valid pose parameter names.
    int numElems = 0;
    int stringBufLen = 0;

    // Write out the pose parameters.
    for (int i = 0; i < ANIR_MAX_ELEMENTS; i++)
    {
        const char* const poseParamName = animRecording->poseParamNames[i];

        if (poseParamName)
            numElems++;
        else
            break;

        const ssize_t strLen = (ssize_t)strlen(poseParamName) + 1; // Include the null too.
        FileSystem()->Write(poseParamName, strLen, animRecordingFile);

        stringBufLen += (int)strLen;
    }

    // Write out the pose values.
    for (int i = 0; i < numElems; i++)
    {
        const Vector2D* poseParamValue = &animRecording->poseParamValues[i];
        FileSystem()->Write(poseParamValue, sizeof(Vector2D), animRecordingFile);
    }

    int numSeqs = 0;

    // Write out the animation sequence names.
    for (int i = 0; i < ANIR_MAX_SEQUENCES; i++)
    {
        const char* const animSequenceName = animRecording->animSequences[i];

        if (animSequenceName)
            numSeqs++;
        else
            break;

        const ssize_t strLen = (ssize_t)strlen(animSequenceName) + 1; // Include the null too.
        FileSystem()->Write(animSequenceName, strLen, animRecordingFile);

        stringBufLen += (int)strLen;
    }

    // Write out the recorded frames.
    for (int i = 0; i < animRecording->numRecordedFrames; i++)
    {
        assert(animRecording->recordedFrames);

        const AnimRecordingFrame_s* const frame = &animRecording->recordedFrames[i];
        FileSystem()->Write(frame, sizeof(AnimRecordingFrame_s), animRecordingFile);
    }

    // Write out the recorded overlays.
    for (int i = 0; i < animRecording->numRecordedOverlays; i++)
    {
        assert(animRecording->recordedOverlays);

        const AnimRecordingOverlay_s* const overlay = &animRecording->recordedOverlays[i];
        FileSystem()->Write(overlay, sizeof(AnimRecordingOverlay_s), animRecordingFile);
    }

    // Update the data in the header if we ended up writing
    // elements and sequences.
    if (numElems > 0 || numSeqs > 0)
    {
        FileSystem()->Seek(animRecordingFile, offsetof(AnimRecordingFileHeader_s, stringBufSize), FILESYSTEM_SEEK_HEAD);

        FileSystem()->Write(&stringBufLen, sizeof(int), animRecordingFile);
        FileSystem()->Write(&numElems, sizeof(int), animRecordingFile);
        FileSystem()->Write(&numSeqs, sizeof(int), animRecordingFile);
    }

    FileSystem()->Close(animRecordingFile);

    Msg(eDLL_T::SERVER, "Recorded animation saved to \"%s\"\n", fileNameBuf);
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

//-----------------------------------------------------------------------------
// Purpose: Skyhook Bot Squirrel bridge natives
//-----------------------------------------------------------------------------
static SQRESULT ServerScript_SkyhookBot_IsEnabled(HSQUIRRELVM v)
{
    sq_pushbool(v, bot_ai_enable.GetBool());
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static SQRESULT ServerScript_SkyhookBot_GetDifficulty(HSQUIRRELVM v)
{
    sq_pushfloat(v, bot_difficulty.GetFloat());
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static SQRESULT ServerScript_SkyhookBot_GetGoal(HSQUIRRELVM v)
{
    SQInteger entIndex = 0;
    sq_getinteger(v, 2, &entIndex);

    CPlayer* pPlayer = UTIL_PlayerByIndex(static_cast<int>(entIndex));
    sq_pushinteger(v, pPlayer ? g_BotManager.GetBotGoal(pPlayer) : 0);
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static SQRESULT ServerScript_SkyhookBot_SetOrder(HSQUIRRELVM v)
{
    SQInteger entIndex = 0;
    SQInteger goalType = 0;
    const SQVector3D* targetPos = nullptr;
    SQFloat duration = 1.0f;
    SQInteger extraButtons = 0;

    sq_getinteger(v, 2, &entIndex);
    sq_getinteger(v, 3, &goalType);
    sq_getvector(v, 4, &targetPos);
    sq_getfloat(v, 5, &duration);
    sq_getinteger(v, 6, &extraButtons);

    CPlayer* pPlayer = UTIL_PlayerByIndex(static_cast<int>(entIndex));
    if (pPlayer && targetPos)
    {
        g_BotManager.SetScriptOrder(pPlayer, static_cast<SkyhookBots::BotGoalType_e>(goalType),
            Vector3D(targetPos->x, targetPos->y, targetPos->z), duration, static_cast<int>(extraButtons));
    }
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static SQRESULT ServerScript_SkyhookBot_ClearOrder(HSQUIRRELVM v)
{
    SQInteger entIndex = 0;
    sq_getinteger(v, 2, &entIndex);

    CPlayer* pPlayer = UTIL_PlayerByIndex(static_cast<int>(entIndex));
    if (pPlayer)
        g_BotManager.ClearScriptOrder(pPlayer);
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static SQRESULT ServerScript_SkyhookBot_NotifyDamaged(HSQUIRRELVM v)
{
    SQInteger botIndex = 0;
    SQInteger attackerIndex = 0;
    SQFloat damage = 0.0f;

    sq_getinteger(v, 2, &botIndex);
    sq_getinteger(v, 3, &attackerIndex);
    sq_getfloat(v, 4, &damage);

    CPlayer* pBot = UTIL_PlayerByIndex(static_cast<int>(botIndex));
    CPlayer* pAttacker = UTIL_PlayerByIndex(static_cast<int>(attackerIndex));
    if (pBot && pAttacker)
        g_BotManager.NotifyDamaged(pBot, pAttacker, damage);
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static SQRESULT ServerScript_SkyhookBot_PressButton(HSQUIRRELVM v)
{
    SQInteger entIndex = 0;
    SQInteger buttonMask = 0;
    SQFloat duration = 0.15f;

    sq_getinteger(v, 2, &entIndex);
    sq_getinteger(v, 3, &buttonMask);
    sq_getfloat(v, 4, &duration);

    CPlayer* pPlayer = UTIL_PlayerByIndex(static_cast<int>(entIndex));
    if (pPlayer)
        g_BotManager.PressButton(pPlayer, static_cast<int>(buttonMask), duration);
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static SQRESULT ServerScript_SkyhookBot_SelectWeaponSlot(HSQUIRRELVM v)
{
    SQInteger entIndex = 0;
    SQInteger slot = 0;

    sq_getinteger(v, 2, &entIndex);
    sq_getinteger(v, 3, &slot);

    CPlayer* pPlayer = UTIL_PlayerByIndex(static_cast<int>(entIndex));
    if (pPlayer)
        g_BotManager.SelectWeaponSlot(pPlayer, static_cast<WeaponInventorySlot_t>(slot));
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static SQRESULT ServerScript_SkyhookBot_SetRingState(HSQUIRRELVM v)
{
    const SQVector3D* center = nullptr;
    SQFloat curRadius = 0.0f;
    const SQVector3D* nextCenter = nullptr;
    SQFloat nextRadius = 0.0f;
    SQBool closing = false;

    sq_getvector(v, 2, &center);
    sq_getfloat(v, 3, &curRadius);
    sq_getvector(v, 4, &nextCenter);
    sq_getfloat(v, 5, &nextRadius);
    sq_getbool(v, 6, &closing);

    if (center && nextCenter)
    {
        g_BotManager.SetRingState(
            Vector3D(center->x, center->y, center->z), curRadius,
            Vector3D(nextCenter->x, nextCenter->y, nextCenter->z), nextRadius,
            closing != 0);
    }
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static SQRESULT ServerScript_SkyhookBot_SpawnBots(HSQUIRRELVM v)
{
    SQInteger count = 1;
    SQInteger team = 0;
    sq_getinteger(v, 2, &count);
    sq_getinteger(v, 3, &team);

    const int spawned = g_BotManager.SpawnBots(static_cast<int>(count), static_cast<int>(team), false);
    sq_pushinteger(v, spawned);
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static SQRESULT ServerScript_SkyhookBot_KickAllBots(HSQUIRRELVM v)
{
    g_BotManager.KickAllBots();
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static SQRESULT ServerScript_SkyhookBot_SetInfiniteAmmo(HSQUIRRELVM v)
{
    SQBool enabled = false;
    sq_getbool(v, 2, &enabled);
    g_BotManager.SetInfiniteAmmo(enabled != 0);
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static SQRESULT ServerScript_SkyhookBot_SetArenaBounds(HSQUIRRELVM v)
{
    SQBool enabled = false;
    const SQVector3D* center = nullptr;
    SQFloat radius = 0.0f;

    sq_getbool(v, 2, &enabled);
    sq_getvector(v, 3, &center);
    sq_getfloat(v, 4, &radius);

    if (center)
        g_BotManager.SetArenaBounds(enabled != 0, Vector3D(center->x, center->y, center->z), radius);
    else
        g_BotManager.SetArenaBounds(false, Vector3D(0.0f, 0.0f, 0.0f), 0.0f);
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static SQRESULT ServerScript_SkyhookBot_GetTargetEntIndex(HSQUIRRELVM v)
{
    SQInteger entIndex = 0;
    sq_getinteger(v, 2, &entIndex);

    CPlayer* pPlayer = UTIL_PlayerByIndex(static_cast<int>(entIndex));
    sq_pushinteger(v, pPlayer ? g_BotManager.GetTargetEntIndex(pPlayer) : -1);
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static SQRESULT ServerScript_SkyhookBot_HasTargetLOS(HSQUIRRELVM v)
{
    SQInteger entIndex = 0;
    sq_getinteger(v, 2, &entIndex);

    CPlayer* pPlayer = UTIL_PlayerByIndex(static_cast<int>(entIndex));
    sq_pushbool(v, pPlayer ? g_BotManager.HasTargetLOS(pPlayer) : false);
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static SQRESULT ServerScript_SkyhookBot_AddExclusionZone(HSQUIRRELVM v)
{
    const SQVector3D* center = nullptr;
    SQFloat radius = 512.0f;
    SQFloat duration = 12.0f;

    sq_getvector(v, 2, &center);
    sq_getfloat(v, 3, &radius);
    sq_getfloat(v, 4, &duration);

    if (center)
        g_BotManager.AddPathExclusionZone(Vector3D(center->x, center->y, center->z), radius, duration);
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static SQRESULT ServerScript_SkyhookBot_RemoveExclusionZone(HSQUIRRELVM v)
{
    const SQVector3D* center = nullptr;
    SQFloat radius = 512.0f;

    sq_getvector(v, 2, &center);
    sq_getfloat(v, 3, &radius);

    if (center)
        g_BotManager.RemovePathExclusionZone(Vector3D(center->x, center->y, center->z), radius);
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static SQRESULT ServerScript_SkyhookBot_DidLastPathFail(HSQUIRRELVM v)
{
    SQInteger entIndex = 0;
    sq_getinteger(v, 2, &entIndex);
    CPlayer* pPlayer = UTIL_PlayerByIndex(static_cast<int>(entIndex));
    sq_pushbool(v, pPlayer ? g_BotManager.DidLastPathFail(pPlayer) : false);
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static SQRESULT ServerScript_SkyhookBot_IsInCover(HSQUIRRELVM v)
{
    SQInteger entIndex = 0;
    sq_getinteger(v, 2, &entIndex);
    CPlayer* pPlayer = UTIL_PlayerByIndex(static_cast<int>(entIndex));
    sq_pushbool(v, pPlayer ? g_BotManager.IsInCover(pPlayer) : false);
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static SQRESULT ServerScript_SkyhookBot_GetCoverPoint(HSQUIRRELVM v)
{
    SQInteger entIndex = 0;
    const SQVector3D* threatPos = nullptr;
    sq_getinteger(v, 2, &entIndex);
    sq_getvector(v, 3, &threatPos);

    CPlayer* pPlayer = UTIL_PlayerByIndex(static_cast<int>(entIndex));
    Vector3D coverPt{};
    if (pPlayer && threatPos && g_BotManager.FindCoverPointForScript(pPlayer, Vector3D(threatPos->x, threatPos->y, threatPos->z), coverPt))
    {
        const SQVector3D res(coverPt.x, coverPt.y, coverPt.z);
        sq_pushvector(v, &res);
    }
    else
    {
        v->PushNull();
    }
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static SQRESULT ServerScript_SkyhookBot_SetDebugLabel(HSQUIRRELVM v)
{
    SQInteger entIndex = 0;
    const SQChar* label = "";
    sq_getinteger(v, 2, &entIndex);
    sq_getstring(v, 3, &label);
    CPlayer* pPlayer = UTIL_PlayerByIndex(static_cast<int>(entIndex));
    if (pPlayer)
        g_BotManager.SetDebugLabel(pPlayer, label ? label : "");
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static SQRESULT ServerScript_SkyhookBot_SetSquadRole(HSQUIRRELVM v)
{
    SQInteger entIndex = 0;
    SQInteger roleIndex = 0;
    sq_getinteger(v, 2, &entIndex);
    sq_getinteger(v, 3, &roleIndex);
    CPlayer* pPlayer = UTIL_PlayerByIndex(static_cast<int>(entIndex));
    if (pPlayer)
        g_BotManager.SetSquadRole(pPlayer, static_cast<int>(roleIndex));
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static SQRESULT ServerScript_SkyhookBot_SetMeleeOnly(HSQUIRRELVM v)
{
    SQInteger entIndex = 0;
    SQBool meleeOnly = SQFalse;
    sq_getinteger(v, 2, &entIndex);
    sq_getbool(v, 3, &meleeOnly);
    CPlayer* pPlayer = UTIL_PlayerByIndex(static_cast<int>(entIndex));
    if (pPlayer)
        g_BotManager.SetMeleeOnly(pPlayer, meleeOnly != 0);
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static SQRESULT ServerScript_SkyhookBot_IsRLTraining(HSQUIRRELVM v)
{
    sq_pushbool(v, g_BotRLBridge.IsTrainingActive() ? SQTrue : SQFalse);
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static SQRESULT ServerScript_SkyhookBot_RLNotifyDamageDealt(HSQUIRRELVM v)
{
    SQInteger attackerEntIndex = 0;
    SQFloat damage = 0.0f;
    SQBool crackedShield = SQFalse;
    SQBool knocked = SQFalse;
    SQBool killed = SQFalse;
    sq_getinteger(v, 2, &attackerEntIndex);
    sq_getfloat(v, 3, &damage);
    sq_getbool(v, 4, &crackedShield);
    sq_getbool(v, 5, &knocked);
    sq_getbool(v, 6, &killed);
    g_BotRLBridge.OnBotDealtDamage(static_cast<int>(attackerEntIndex), static_cast<float>(damage),
        crackedShield != 0, knocked != 0, killed != 0);
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static SQRESULT ServerScript_SkyhookBot_RLNotifyDeath(HSQUIRRELVM v)
{
    SQInteger victimEntIndex = 0;
    SQInteger placement = 0;
    SQInteger totalSquads = 0;
    sq_getinteger(v, 2, &victimEntIndex);
    sq_getinteger(v, 3, &placement);
    sq_getinteger(v, 4, &totalSquads);
    const float curTime = gpGlobals ? gpGlobals->curTime : 0.0f;
    g_BotRLBridge.OnBotDied(static_cast<int>(victimEntIndex), static_cast<int>(placement), static_cast<int>(totalSquads), curTime);
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static SQRESULT ServerScript_SkyhookBot_RLNotifyMatchEnd(HSQUIRRELVM v)
{
    SQInteger winningTeam = 0;
    sq_getinteger(v, 2, &winningTeam);
    const float curTime = gpGlobals ? gpGlobals->curTime : 0.0f;
    if (winningTeam > 0 && g_pServer)
    {
        const int maxClients = g_pServer->GetMaxClients();
        for (int i = 0; i < maxClients; ++i)
        {
            CClient* pCl = g_pServer->GetClient(i);
            if (!pCl || !pCl->IsActive() || !pCl->IsFakeClient())
                continue;
            CPlayer* pPl = UTIL_PlayerByIndex(pCl->GetHandle());
            if (pPl && pPl->GetTeamNum() == static_cast<int>(winningTeam))
                g_BotRLBridge.OnBotMatchWin(pPl->GetEdict(), curTime);
        }
    }
    g_BotRLBridge.OnMatchEnded(curTime);
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static SQRESULT ServerScript_SkyhookBot_RLSyncContext(HSQUIRRELVM v)
{
    SQInteger entIndex = 0;
    SQFloat ammoFrac = 0.0f;
    SQFloat gearQuality = 0.0f;
    SQBool hasMeds = SQFalse;
    SQBool hasOrdnance = SQFalse;
    SQBool tacticalReady = SQFalse;
    SQBool ultimateReady = SQFalse;
    SQBool allyDowned = SQFalse;
    SQBool hasThirdParty = SQFalse;
    const SQVector3D* thirdPartyPos = nullptr;
    sq_getinteger(v, 2, &entIndex);
    sq_getfloat(v, 3, &ammoFrac);
    sq_getfloat(v, 4, &gearQuality);
    sq_getbool(v, 5, &hasMeds);
    sq_getbool(v, 6, &hasOrdnance);
    sq_getbool(v, 7, &tacticalReady);
    sq_getbool(v, 8, &ultimateReady);
    sq_getbool(v, 9, &allyDowned);
    sq_getbool(v, 10, &hasThirdParty);
    sq_getvector(v, 11, &thirdPartyPos);
    const Vector3D tp = thirdPartyPos ? Vector3D(thirdPartyPos->x, thirdPartyPos->y, thirdPartyPos->z) : Vector3D(0.0f, 0.0f, 0.0f);
    const float curTime = gpGlobals ? gpGlobals->curTime : 0.0f;
    g_BotRLBridge.SyncScriptContext(static_cast<int>(entIndex), static_cast<float>(ammoFrac), static_cast<float>(gearQuality),
        hasMeds != 0, hasOrdnance != 0, tacticalReady != 0, ultimateReady != 0, allyDowned != 0, hasThirdParty != 0, tp, curTime);
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static SQRESULT ServerScript_SkyhookBot_RLNotifyLoot(HSQUIRRELVM v)
{
    SQInteger entIndex = 0;
    SQFloat bonus = 0.0f;
    sq_getinteger(v, 2, &entIndex);
    sq_getfloat(v, 3, &bonus);
    g_BotRLBridge.OnBotLootEvent(static_cast<int>(entIndex), static_cast<float>(bonus));
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static SQRESULT ServerScript_SkyhookBot_RLSyncWorldTactics(HSQUIRRELVM v)
{
    SQInteger entIndex = 0;
    SQBool allyDowned = SQFalse;
    const SQVector3D* downedPos = nullptr;
    SQBool downedSafe = SQFalse;
    SQFloat bleedFrac = 0.0f;
    SQBool isReviving = SQFalse;
    SQInteger mobType = 0;
    const SQVector3D* mobEntry = nullptr;
    const SQVector3D* mobExit = nullptr;
    SQFloat mobGain = 0.0f;

    sq_getinteger(v, 2, &entIndex);
    sq_getbool(v, 3, &allyDowned);
    sq_getvector(v, 4, &downedPos);
    sq_getbool(v, 5, &downedSafe);
    sq_getfloat(v, 6, &bleedFrac);
    sq_getbool(v, 7, &isReviving);
    sq_getinteger(v, 8, &mobType);
    sq_getvector(v, 9, &mobEntry);
    sq_getvector(v, 10, &mobExit);
    sq_getfloat(v, 11, &mobGain);

    const Vector3D dPos = downedPos ? Vector3D(downedPos->x, downedPos->y, downedPos->z) : Vector3D(0.0f, 0.0f, 0.0f);
    const Vector3D mIn  = mobEntry  ? Vector3D(mobEntry->x,  mobEntry->y,  mobEntry->z)  : Vector3D(0.0f, 0.0f, 0.0f);
    const Vector3D mOut = mobExit   ? Vector3D(mobExit->x,   mobExit->y,   mobExit->z)   : Vector3D(0.0f, 0.0f, 0.0f);
    const float curTime = gpGlobals ? gpGlobals->curTime : 0.0f;

    g_BotRLBridge.SyncWorldTacticsContext(static_cast<int>(entIndex),
        allyDowned != 0, dPos, downedSafe != 0, static_cast<float>(bleedFrac), isReviving != 0,
        static_cast<int>(mobType), mIn, mOut, static_cast<float>(mobGain), curTime);
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static SQRESULT ServerScript_SkyhookBot_RLNotifyEvent(HSQUIRRELVM v)
{
    SQInteger entIndex = 0;
    SQFloat rewardDelta = 0.0f;
    sq_getinteger(v, 2, &entIndex);
    sq_getfloat(v, 3, &rewardDelta);
    g_BotRLBridge.OnBotTacticalEvent(static_cast<int>(entIndex), static_cast<float>(rewardDelta));
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

//-----------------------------------------------------------------------------
// Purpose: Cloudflare D1 Stats, Persistence & Steam Party Server natives
//-----------------------------------------------------------------------------
static uint64_t SkyhookServer_GetClientSteamID(SQInteger entIndex)
{
    if (g_pServer && entIndex >= 1 && entIndex <= g_pServer->GetMaxClients())
    {
        CClient* pClient = g_pServer->GetClient(static_cast<int>(entIndex) - 1);
        if (pClient && pClient->IsConnected() && !pClient->IsFakeClient())
            return pClient->GetNucleusID();
    }
    return 0;
}

static SQRESULT ServerScript_SkyhookStats_GetPlayerSteamID(HSQUIRRELVM v)
{
    SQInteger entIndex = 0;
    sq_getinteger(v, 2, &entIndex);

    const uint64_t sid = SkyhookServer_GetClientSteamID(entIndex);
    const std::string out = sid != 0 ? std::to_string(sid) : std::string();
    sq_pushstring(v, out.c_str(), static_cast<SQInteger>(out.size()));
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static SQRESULT ServerScript_SkyhookStats_SubmitMatchJson(HSQUIRRELVM v)
{
    const SQChar* jsonBody = nullptr;
    sq_getstring(v, 2, &jsonBody);
    if (VALID_CHARSTAR(jsonBody))
    {
        g_StatsClient.SubmitMatchReportJsonAsync(jsonBody);
    }
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static SQRESULT ServerScript_SkyhookStats_RecordLastMatchJson(HSQUIRRELVM v)
{
    const SQChar* jsonBody = nullptr;
    sq_getstring(v, 2, &jsonBody);
    if (VALID_CHARSTAR(jsonBody))
    {
        g_StatsClient.SetLastMatchSummaryFromJson(jsonBody);
    }
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static SQRESULT ServerScript_SkyhookStats_HasLastMatch(HSQUIRRELVM v)
{
    SQInteger entIndex = 0;
    sq_getinteger(v, 2, &entIndex);
    const uint64_t sid = SkyhookServer_GetClientSteamID(entIndex);
    LastMatchSummary_t s;
    sq_pushbool(v, sid != 0 && g_StatsClient.GetLastMatchSummary(sid, s) && s.hasSummary);
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static SQRESULT ServerScript_SkyhookStats_IsLastMatchUnseen(HSQUIRRELVM v)
{
    SQInteger entIndex = 0;
    sq_getinteger(v, 2, &entIndex);
    const uint64_t sid = SkyhookServer_GetClientSteamID(entIndex);
    LastMatchSummary_t s;
    sq_pushbool(v, sid != 0 && g_StatsClient.GetLastMatchSummary(sid, s) && s.hasSummary && s.unseen);
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static SQRESULT ServerScript_SkyhookStats_MarkLastMatchViewed(HSQUIRRELVM v)
{
    SQInteger entIndex = 0;
    sq_getinteger(v, 2, &entIndex);
    const uint64_t sid = SkyhookServer_GetClientSteamID(entIndex);
    if (sid != 0)
        g_StatsClient.MarkLastMatchViewed(sid);
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static SQRESULT ServerScript_SkyhookStats_GetLastMatchInt(HSQUIRRELVM v)
{
    SQInteger entIndex = 0;
    const SQChar* field = "";
    sq_getinteger(v, 2, &entIndex);
    sq_getstring(v, 3, &field);

    int val = 0;
    const uint64_t sid = SkyhookServer_GetClientSteamID(entIndex);
    LastMatchSummary_t s;
    if (sid != 0 && VALID_CHARSTAR(field) && g_StatsClient.GetLastMatchSummary(sid, s))
    {
        if (V_stricmp(field, "timestamp") == 0) val = static_cast<int>(s.timestamp);
        else if (V_stricmp(field, "placement") == 0) val = s.placement;
        else if (V_stricmp(field, "totalSquads") == 0) val = s.totalSquads;
        else if (V_stricmp(field, "totalPlayers") == 0) val = s.totalPlayers;
        else if (V_stricmp(field, "won") == 0) val = s.won ? 1 : 0;
        else if (V_stricmp(field, "kills") == 0) val = s.kills;
        else if (V_stricmp(field, "deaths") == 0) val = s.deaths;
        else if (V_stricmp(field, "assists") == 0) val = s.assists;
        else if (V_stricmp(field, "knockdowns") == 0) val = s.knockdowns;
        else if (V_stricmp(field, "damage") == 0) val = s.damage;
        else if (V_stricmp(field, "revives") == 0) val = s.revives;
        else if (V_stricmp(field, "respawns") == 0) val = s.respawns;
        else if (V_stricmp(field, "survivalSec") == 0) val = s.survivalSec;
        else if (V_stricmp(field, "xpEarned") == 0) val = s.xpEarned;
        else if (V_stricmp(field, "previousXP") == 0) val = s.previousXP;
        else if (V_stricmp(field, "newXP") == 0) val = s.newXP;
        else if (V_stricmp(field, "isRanked") == 0) val = s.isRanked ? 1 : 0;
        else if (V_stricmp(field, "rankedScorePrev") == 0) val = s.rankedScorePrev;
        else if (V_stricmp(field, "rankedScoreNew") == 0) val = s.rankedScoreNew;
        else if (V_stricmp(field, "squadCount") == 0) val = static_cast<int>(s.squad.size());
        else if (V_strnicmp(field, "xp_match_", 9) == 0)
        {
            const int idx = atoi(field + 9);
            if (idx >= 0 && idx < 20) val = s.xpMatch[idx];
        }
        else if (V_strnicmp(field, "xp_count_", 9) == 0)
        {
            const int idx = atoi(field + 9);
            if (idx >= 0 && idx < 20) val = s.xpCount[idx];
        }
        else if (V_strnicmp(field, "squad_", 6) == 0)
        {
            const int idx = field[6] - '0';
            if (idx >= 0 && static_cast<size_t>(idx) < s.squad.size() && field[7] == '_')
            {
                const char* sub = field + 8;
                const auto& m = s.squad[static_cast<size_t>(idx)];
                if (V_stricmp(sub, "kills") == 0) val = m.kills;
                else if (V_stricmp(sub, "damage") == 0) val = m.damage;
                else if (V_stricmp(sub, "survival") == 0) val = m.survivalSec;
                else if (V_stricmp(sub, "revives") == 0) val = m.revives;
                else if (V_stricmp(sub, "respawns") == 0) val = m.respawns;
            }
        }
    }

    sq_pushinteger(v, val);
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static SQRESULT ServerScript_SkyhookStats_GetLastMatchString(HSQUIRRELVM v)
{
    SQInteger entIndex = 0;
    const SQChar* field = "";
    sq_getinteger(v, 2, &entIndex);
    sq_getstring(v, 3, &field);

    std::string val;
    const uint64_t sid = SkyhookServer_GetClientSteamID(entIndex);
    LastMatchSummary_t s;
    if (sid != 0 && VALID_CHARSTAR(field) && g_StatsClient.GetLastMatchSummary(sid, s))
    {
        if (V_stricmp(field, "characterGuid") == 0) val = s.characterGuid;
        else if (V_stricmp(field, "legendRef") == 0) val = s.legendRef;
        else if (V_stricmp(field, "map") == 0) val = s.map;
        else if (V_stricmp(field, "playlist") == 0) val = s.playlist;
        else if (V_stricmp(field, "matchId") == 0) val = s.matchId;
        else if (V_strnicmp(field, "squad_", 6) == 0)
        {
            const int idx = field[6] - '0';
            if (idx >= 0 && static_cast<size_t>(idx) < s.squad.size() && field[7] == '_')
            {
                const char* sub = field + 8;
                const auto& m = s.squad[static_cast<size_t>(idx)];
                if (V_stricmp(sub, "name") == 0) val = m.name;
                else if (V_stricmp(sub, "character") == 0) val = m.characterGuid;
                else if (V_stricmp(sub, "uid") == 0) val = m.platformUid;
            }
        }
    }

    sq_pushstring(v, val.c_str(), static_cast<SQInteger>(val.size()));
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static SQRESULT ServerScript_SkyhookStats_GetPlayerInt(HSQUIRRELVM v)
{
    SQInteger entIndex = 0;
    const SQChar* statName = "";
    sq_getinteger(v, 2, &entIndex);
    sq_getstring(v, 3, &statName);

    int val = 0;
    const uint64_t sid = SkyhookServer_GetClientSteamID(entIndex);
    if (sid != 0 && VALID_CHARSTAR(statName))
    {
        PlayerStatsProfile_t prof;
        if (g_StatsClient.GetCachedProfile(sid, prof))
        {
            if (V_stricmp(statName, "level") == 0) val = prof.level;
            else if (V_stricmp(statName, "xp") == 0) val = prof.xp;
            else if (V_stricmp(statName, "kills") == 0) val = prof.kills;
            else if (V_stricmp(statName, "deaths") == 0) val = prof.deaths;
            else if (V_stricmp(statName, "assists") == 0) val = prof.assists;
            else if (V_stricmp(statName, "knockdowns") == 0) val = prof.knockdowns;
            else if (V_stricmp(statName, "damage") == 0) val = prof.damage;
            else if (V_stricmp(statName, "wins") == 0) val = prof.wins;
            else if (V_stricmp(statName, "top3") == 0) val = prof.top3;
            else if (V_stricmp(statName, "matches") == 0) val = prof.matches;
            else if (V_stricmp(statName, "headshots") == 0) val = prof.headshots;
            else if (V_stricmp(statName, "revives") == 0) val = prof.revives;
            else if (V_stricmp(statName, "respawns") == 0) val = prof.respawns;
            else if (V_stricmp(statName, "playtimeSec") == 0) val = prof.playtimeSec;
            else if (V_stricmp(statName, "ranked_rp") == 0) val = prof.rankedRP;
            else if (V_stricmp(statName, "ranked_rp_peak") == 0) val = prof.rankedRPPeak;
            else if (V_stricmp(statName, "ranked_matches") == 0) val = prof.rankedMatches;
            else if (V_stricmp(statName, "ranked_wins") == 0) val = prof.rankedWins;
            else if (V_stricmp(statName, "ranked_top5") == 0) val = prof.rankedTop5;
            else if (V_stricmp(statName, "ranked_kills") == 0) val = prof.rankedKills;
            else if (V_stricmp(statName, "ranked_deaths") == 0) val = prof.rankedDeaths;
            else if (V_stricmp(statName, "ranked_assists") == 0) val = prof.rankedAssists;
            else if (V_stricmp(statName, "ranked_damage") == 0) val = prof.rankedDamage;
            else if (V_stricmp(statName, "ranked_ladder_pos") == 0) val = prof.rankedLadderPos;
        }
    }

    sq_pushinteger(v, val);
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static SQRESULT ServerScript_SkyhookStats_GetPlayerLegendInt(HSQUIRRELVM v)
{
    SQInteger entIndex = 0;
    const SQChar* legendRef = "";
    const SQChar* statName = "";
    sq_getinteger(v, 2, &entIndex);
    sq_getstring(v, 3, &legendRef);
    sq_getstring(v, 4, &statName);

    int val = 0;
    const uint64_t sid = SkyhookServer_GetClientSteamID(entIndex);
    if (sid != 0 && VALID_CHARSTAR(legendRef) && VALID_CHARSTAR(statName))
    {
        PlayerStatsProfile_t prof;
        if (g_StatsClient.GetCachedProfile(sid, prof))
        {
            for (const auto& le : prof.legends)
            {
                if (V_stricmp(le.legend.c_str(), legendRef) == 0)
                {
                    if (V_stricmp(statName, "kills") == 0) val = le.kills;
                    else if (V_stricmp(statName, "deaths") == 0) val = le.deaths;
                    else if (V_stricmp(statName, "assists") == 0) val = le.assists;
                    else if (V_stricmp(statName, "knockdowns") == 0) val = le.knockdowns;
                    else if (V_stricmp(statName, "damage") == 0) val = le.damage;
                    else if (V_stricmp(statName, "wins") == 0) val = le.wins;
                    else if (V_stricmp(statName, "matches") == 0) val = le.matches;
                    else if (V_stricmp(statName, "revives") == 0) val = le.revives;
                    else if (V_stricmp(statName, "playtimeSec") == 0) val = le.playtimeSec;
                    break;
                }
            }
        }
    }

    sq_pushinteger(v, val);
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static SQRESULT ServerScript_SkyhookStats_GetPlayerWeaponInt(HSQUIRRELVM v)
{
    SQInteger entIndex = 0;
    const SQChar* weaponRef = "";
    const SQChar* statName = "";
    sq_getinteger(v, 2, &entIndex);
    sq_getstring(v, 3, &weaponRef);
    sq_getstring(v, 4, &statName);

    int val = 0;
    const uint64_t sid = SkyhookServer_GetClientSteamID(entIndex);
    if (sid != 0 && VALID_CHARSTAR(weaponRef) && VALID_CHARSTAR(statName))
    {
        PlayerStatsProfile_t prof;
        if (g_StatsClient.GetCachedProfile(sid, prof))
        {
            for (const auto& we : prof.weapons)
            {
                if (V_stricmp(we.weapon.c_str(), weaponRef) == 0)
                {
                    if (V_stricmp(statName, "kills") == 0) val = we.kills;
                    else if (V_stricmp(statName, "damage") == 0) val = we.damage;
                    else if (V_stricmp(statName, "headshots") == 0) val = we.headshots;
                    break;
                }
            }
        }
    }

    sq_pushinteger(v, val);
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static SQRESULT ServerScript_SkyhookStats_GetPlayerLoadoutSlot(HSQUIRRELVM v)
{
    SQInteger entIndex = 0;
    const SQChar* slotKey = "";
    sq_getinteger(v, 2, &entIndex);
    sq_getstring(v, 3, &slotKey);

    std::string out;
    const uint64_t sid = SkyhookServer_GetClientSteamID(entIndex);
    if (sid != 0 && VALID_CHARSTAR(slotKey))
        out = g_StatsClient.GetPlayerLoadoutSlot(sid, slotKey);

    sq_pushstring(v, out.c_str(), static_cast<SQInteger>(out.size()));
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static SQRESULT ServerScript_SkyhookStats_SetPlayerLoadoutSlot(HSQUIRRELVM v)
{
    SQInteger entIndex = 0;
    const SQChar* slotKey = "";
    const SQChar* itemGuid = "";
    sq_getinteger(v, 2, &entIndex);
    sq_getstring(v, 3, &slotKey);
    sq_getstring(v, 4, &itemGuid);

    const uint64_t sid = SkyhookServer_GetClientSteamID(entIndex);
    if (sid != 0 && VALID_CHARSTAR(slotKey) && VALID_CHARSTAR(itemGuid))
        g_StatsClient.SetPlayerLoadoutSlotAsync(sid, slotKey, itemGuid);

    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static SQRESULT ServerScript_SkyhookStats_SetPlayerLoadoutBatch(HSQUIRRELVM v)
{
    SQInteger entIndex = 0;
    const SQChar* patchJson = "";
    sq_getinteger(v, 2, &entIndex);
    sq_getstring(v, 3, &patchJson);

    const uint64_t sid = SkyhookServer_GetClientSteamID(entIndex);
    if (sid != 0 && VALID_CHARSTAR(patchJson))
        g_StatsClient.SetPlayerLoadoutSlotsBatchJsonAsync(sid, patchJson);

    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static SQRESULT ServerScript_SkyhookStats_FetchPlayerProfile(HSQUIRRELVM v)
{
    SQInteger entIndex = 0;
    sq_getinteger(v, 2, &entIndex);

    const uint64_t sid = SkyhookServer_GetClientSteamID(entIndex);
    if (sid != 0)
        g_StatsClient.FetchPlayerProfileAsync(sid);

    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static SQRESULT ServerScript_SkyhookStats_GetPlayerLoadout(HSQUIRRELVM v)
{
    SQInteger entIndex = 0;
    sq_getinteger(v, 2, &entIndex);

    std::string out;
    if (g_pServer && entIndex >= 1 && entIndex <= g_pServer->GetMaxClients())
    {
        CClient* pClient = g_pServer->GetClient(static_cast<int>(entIndex) - 1);
        if (pClient && pClient->IsConnected() && !pClient->IsFakeClient())
        {
            PlayerStatsProfile_t prof;
            if (g_StatsClient.GetCachedProfile(pClient->GetNucleusID(), prof))
                out = prof.loadoutJson;
        }
    }

    sq_pushstring(v, out.c_str(), static_cast<SQInteger>(out.size()));
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static SQRESULT ServerScript_SkyhookStats_SavePlayerLoadout(HSQUIRRELVM v)
{
    SQInteger entIndex = 0;
    const SQChar* loadoutJson = "";
    sq_getinteger(v, 2, &entIndex);
    sq_getstring(v, 3, &loadoutJson);

    if (g_pServer && entIndex >= 1 && entIndex <= g_pServer->GetMaxClients() && VALID_CHARSTAR(loadoutJson))
    {
        CClient* pClient = g_pServer->GetClient(static_cast<int>(entIndex) - 1);
        if (pClient && pClient->IsConnected() && !pClient->IsFakeClient())
        {
            g_StatsClient.SavePlayerLoadoutAsync(pClient->GetNucleusID(), loadoutJson);
        }
    }

    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static SQRESULT ServerScript_SteamParty_GetPlayerPartyID(HSQUIRRELVM v)
{
    SQInteger entIndex = 0;
    sq_getinteger(v, 2, &entIndex);

    const char* partyId = "";
    if (g_pServer && entIndex >= 1 && entIndex <= g_pServer->GetMaxClients())
    {
        CClient* pClient = g_pServer->GetClient(static_cast<int>(entIndex) - 1);
        if (pClient && pClient->IsConnected() && !pClient->IsFakeClient())
        {
            partyId = pClient->GetUserInfoString("cl_party_id", "");
        }
    }

    sq_pushstring(v, partyId ? partyId : "", -1);
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static SQRESULT ServerScript_SkyhookMigration_IsEnabled(HSQUIRRELVM v)
{
    sq_pushbool(v, g_HostMigration.IsEnabled());
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static SQRESULT ServerScript_SkyhookMigration_IsRestoring(HSQUIRRELVM v)
{
    sq_pushbool(v, g_HostMigration.IsRestoringAsNewHost() && g_HostMigration.HasRestoreCheckpoint());
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static SQRESULT ServerScript_SkyhookMigration_GetCheckpointJson(HSQUIRRELVM v)
{
    const std::string json = g_HostMigration.GetRestoreCheckpointJson();
    sq_pushstring(v, json.c_str(), static_cast<SQInteger>(json.size()));
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static SQRESULT ServerScript_SkyhookMigration_BroadcastCheckpoint(HSQUIRRELVM v)
{
    const SQChar* json = nullptr;
    sq_getstring(v, 2, &json);
    if (VALID_CHARSTAR(json))
    {
        g_HostMigration.BroadcastCheckpointJson(json);
    }
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static SQRESULT ServerScript_SkyhookMigration_SendSessionMeta(HSQUIRRELVM v)
{
    SQInteger entIndex = 0;
    sq_getinteger(v, 2, &entIndex);
    if (g_pServer && entIndex >= 1 && entIndex <= g_pServer->GetMaxClients())
    {
        CClient* pClient = g_pServer->GetClient(static_cast<int>(entIndex) - 1);
        if (pClient && pClient->IsConnected() && !pClient->IsFakeClient())
        {
            const uint64_t sid = pClient->GetNucleusID();
            if (sid != 0)
                g_HostMigration.SendSessionMetaToPeer(sid);
        }
    }
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static SQRESULT ServerScript_SkyhookMigration_NotifyRestoreComplete(HSQUIRRELVM v)
{
    g_HostMigration.NotifyRestoreComplete();
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static SQRESULT ServerScript_SkyhookMigration_ClearCheckpoint(HSQUIRRELVM v)
{
    g_HostMigration.ClearRestoreCheckpoint();
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static SQRESULT ServerScript_SkyhookMigration_GetSequence(HSQUIRRELVM v)
{
    sq_pushinteger(v, static_cast<SQInteger>(g_HostMigration.GetMigrationSequence()));
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static SQRESULT ServerScript_SkyhookServer_SetMatchJoinLocked(HSQUIRRELVM v)
{
    SQBool locked = SQFalse;
    sq_getbool(v, 2, &locked);
    sv_match_join_locked.SetValue(locked ? 1 : 0);
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

//---------------------------------------------------------------------------------
// Purpose: registers script functions in SERVER context
// Input  : *s - 
//---------------------------------------------------------------------------------
void Script_RegisterServerFunctions(CSquirrelVM* s)
{
    Script_RegisterCommonAbstractions(s);
    Script_RegisterCoreServerFunctions(s);
    Script_RegisterAdminServerFunctions(s);

    Script_RegisterLiveAPIFunctions(s);

    WeaponSpread_ClearBindings(WeaponSpreadRole::Server);
    ArenasAkimbo_RegisterServerFunctions(s);

    // NOTE: plugin functions must always come after SDK functions!
    for (auto& callback : !PluginSystem()->GetRegisterServerScriptFuncsCallbacks())
    {
        // Register script functions inside plugins.
        callback.Function()(s);
    }
}

void Script_RegisterServerEnums(CSquirrelVM* const s)
{
    Script_RegisterLiveAPIEnums(s);
}

//---------------------------------------------------------------------------------
// Purpose: core server script functions
// Input  : *s - 
//---------------------------------------------------------------------------------
void Script_RegisterCoreServerFunctions(CSquirrelVM* s)
{
    DEFINE_SERVER_SCRIPTFUNC_NAMED(s, DebugDrawSolidBox, "Draw a debug overlay solid box", "void", "vector origin, vector mins, vector maxs, vector color, float alpha, bool drawThroughWorld, float duration", false);
    DEFINE_SERVER_SCRIPTFUNC_NAMED(s, DebugDrawSweptBox, "Draw a debug overlay swept box", "void", "vector start, vector end, vector mins, vector maxs, vector angles, vector color, float alpha, bool drawThroughWorld, float duration", false);
    DEFINE_SERVER_SCRIPTFUNC_NAMED(s, DebugDrawTriangle, "Draw a debug overlay triangle", "void", "vector p1, vector p2, vector p3, vector color, float alpha, bool drawThroughWorld, float duration", false);
    DEFINE_SERVER_SCRIPTFUNC_NAMED(s, DebugDrawSolidSphere, "Draw a debug overlay solid sphere", "void", "vector origin, float radius, int theta, int phi, vector color, float alpha, bool drawThroughWorld, float duration", false);
    DEFINE_SERVER_SCRIPTFUNC_NAMED(s, DebugDrawCapsule, "Draw a debug overlay capsule", "void", "vector start, vector end, float radius, vector color, float alpha, bool drawThroughWorld, float duration", false);

    DEFINE_SERVER_SCRIPTFUNC_NAMED(s, SetAutoReloadState, "Set whether we can auto-reload the server", "void", "bool canAutoReload", false);
    DEFINE_SERVER_SCRIPTFUNC_NAMED(s, GetSessionID, "Gets our current session ID", "string", "", false);

    DEFINE_SERVER_SCRIPTFUNC_NAMED(s, NavMesh_GetNearestPos, "Finds the nearest position to the provided point on the hull's NavMesh using the hull's bounds as extents", "vector ornull", "vector searchPoint, int hullType", false);
    DEFINE_SERVER_SCRIPTFUNC_NAMED(s, NavMesh_GetNearestPosInBounds, "Finds the nearest position to the provided point on the hull's NavMesh using provided bounds as extents", "vector ornull", "vector searchPoint, vector halfExtents, int hullType", false);

    DEFINE_SERVER_SCRIPTFUNC_NAMED(s, SaveRecordedAnimation, "Saves an anim_recording asset to be used by bakery. (dev only)", "void", "var recordedAnim, string fileName", false);

    // Skyhook Bots native API
    DEFINE_SERVER_SCRIPTFUNC_NAMED(s, SkyhookBot_IsEnabled, "Returns whether the Skyhook C++ bot AI system is enabled", "bool", "", false);
    DEFINE_SERVER_SCRIPTFUNC_NAMED(s, SkyhookBot_GetDifficulty, "Returns current bot_difficulty (0.0 - 1.0)", "float", "", false);
    DEFINE_SERVER_SCRIPTFUNC_NAMED(s, SkyhookBot_GetGoal, "Returns active BotGoalType_e for a bot player entIndex", "int", "int entIndex", false);
    DEFINE_SERVER_SCRIPTFUNC_NAMED(s, SkyhookBot_SetOrder, "Pushes a script-driven Utility AI goal order for a bot", "void", "int entIndex, int goalType, vector targetPos, float duration, int extraButtons", false);
    DEFINE_SERVER_SCRIPTFUNC_NAMED(s, SkyhookBot_ClearOrder, "Clears any active script goal order for a bot", "void", "int entIndex", false);
    DEFINE_SERVER_SCRIPTFUNC_NAMED(s, SkyhookBot_NotifyDamaged, "Alerts a bot immediately when damaged by an attacker", "void", "int botEntIndex, int attackerEntIndex, float damage", false);
    DEFINE_SERVER_SCRIPTFUNC_NAMED(s, SkyhookBot_PressButton, "Holds a CUserCmd button bitmask for a bot for duration seconds", "void", "int entIndex, int buttonMask, float duration", false);
    DEFINE_SERVER_SCRIPTFUNC_NAMED(s, SkyhookBot_SelectWeaponSlot, "Requests a bot to switch to a primary weapon slot", "void", "int entIndex, int slot", false);
    DEFINE_SERVER_SCRIPTFUNC_NAMED(s, SkyhookBot_SetRingState, "Updates current and next Survival deathfield ring state for all bots", "void", "vector center, float currentRadius, vector nextCenter, float nextRadius, bool closing", false);
    DEFINE_SERVER_SCRIPTFUNC_NAMED(s, SkyhookBot_SpawnBots, "Spawns N Skyhook AI bots (team=0 for auto-balance)", "int", "int count, int team", false);
    DEFINE_SERVER_SCRIPTFUNC_NAMED(s, SkyhookBot_KickAllBots, "Kicks all AI bots from the server", "void", "", false);
    DEFINE_SERVER_SCRIPTFUNC_NAMED(s, SkyhookBot_SetInfiniteAmmo, "Informs bots whether survival_infinite_ammo is active in the current mode", "void", "bool enabled", false);
    DEFINE_SERVER_SCRIPTFUNC_NAMED(s, SkyhookBot_SetArenaBounds, "Sets an active TDM/Arena bubble boundary for bots to stay inside", "void", "bool enabled, vector center, float radius", false);
    DEFINE_SERVER_SCRIPTFUNC_NAMED(s, SkyhookBot_GetTargetEntIndex, "Returns the current combat target entity index for a bot (-1 if none)", "int", "int entIndex", false);
    DEFINE_SERVER_SCRIPTFUNC_NAMED(s, SkyhookBot_HasTargetLOS, "Returns whether a bot currently has direct line-of-sight to its target", "bool", "int entIndex", false);
    DEFINE_SERVER_SCRIPTFUNC_NAMED(s, SkyhookBot_AddExclusionZone, "Registers a temporary bombardment/hazard path exclusion zone for bots", "void", "vector center, float radius, float duration", false);
    DEFINE_SERVER_SCRIPTFUNC_NAMED(s, SkyhookBot_RemoveExclusionZone, "Removes a bombardment/hazard path exclusion zone for bots", "void", "vector center, float radius", false);
    DEFINE_SERVER_SCRIPTFUNC_NAMED(s, SkyhookBot_DidLastPathFail, "Returns true if this bot's last NavMesh path failed or it hit repeated terrain stucks", "bool", "int entIndex", false);
    DEFINE_SERVER_SCRIPTFUNC_NAMED(s, SkyhookBot_IsInCover, "Returns true if this bot is currently tucked behind tactical cover", "bool", "int entIndex", false);
    DEFINE_SERVER_SCRIPTFUNC_NAMED(s, SkyhookBot_GetCoverPoint, "Finds a grounded 3D cover position that breaks LOS from threatPos", "vector ornull", "int entIndex, vector threatPos", false);
    DEFINE_SERVER_SCRIPTFUNC_NAMED(s, SkyhookBot_SetDebugLabel, "Sets the live script task label shown in the bot's 3D debug overlay", "void", "int entIndex, string label", false);
    DEFINE_SERVER_SCRIPTFUNC_NAMED(s, SkyhookBot_SetSquadRole, "Assigns squad formation role (0=point, 1=left flank, 2=right flank)", "void", "int entIndex, int roleIndex", false);
    DEFINE_SERVER_SCRIPTFUNC_NAMED(s, SkyhookBot_SetMeleeOnly, "Enables aggressive melee-only rush mode (Shadow Royale shadows / Gun Game knife tier)", "void", "int entIndex, bool meleeOnly", false);
    DEFINE_SERVER_SCRIPTFUNC_NAMED(s, SkyhookBot_IsRLTraining, "Returns true when Survival RL training mode (bot_rl_train 1) is active", "bool", "", false);
    DEFINE_SERVER_SCRIPTFUNC_NAMED(s, SkyhookBot_RLNotifyDamageDealt, "Feeds combat damage/crack/knock/kill rewards to the Survival RL bridge", "void", "int attackerEntIndex, float damage, bool crackedShield, bool knocked, bool killed", false);
    DEFINE_SERVER_SCRIPTFUNC_NAMED(s, SkyhookBot_RLNotifyDeath, "Feeds terminal death & placement rewards to the Survival RL bridge", "void", "int victimEntIndex, int placement, int totalSquads", false);
    DEFINE_SERVER_SCRIPTFUNC_NAMED(s, SkyhookBot_RLNotifyMatchEnd, "Feeds Champion win rewards and flushes terminal RL episodes on Survival match end", "void", "int winningTeam", false);
    DEFINE_SERVER_SCRIPTFUNC_NAMED(s, SkyhookBot_RLSyncContext, "Syncs ammo, attachment/gear quality, meds, ordnance, ability readiness, and third-party firefight hotspot to RL", "void", "int entIndex, float ammoFrac, float gearQuality, bool hasMeds, bool hasOrdnance, bool tacticalReady, bool ultimateReady, bool allyDowned, bool hasThirdParty, vector thirdPartyPos", false);
    DEFINE_SERVER_SCRIPTFUNC_NAMED(s, SkyhookBot_RLNotifyLoot, "Feeds Survival loot/attachment/bin upgrade reward to the RL bridge", "void", "int entIndex, float rewardBonus", false);
    DEFINE_SERVER_SCRIPTFUNC_NAMED(s, SkyhookBot_RLSyncWorldTactics, "Syncs combat revive safety/urgency and nearby zipline/zip-tower/jumppad/portal mobility features to RL", "void", "int entIndex, bool allyDowned, vector downedAllyPos, bool downedAllySafe, float downedAllyBleedFrac, bool isReviving, int mobilityType, vector mobilityEntryPos, vector mobilityExitPos, float mobilityGoalGain", false);
    DEFINE_SERVER_SCRIPTFUNC_NAMED(s, SkyhookBot_RLNotifyEvent, "Feeds tactical RL reward events (revive complete/interrupted, zipline/zip-tower/jumppad/portal usage)", "void", "int entIndex, float rewardDelta", false);

    // Skyhook Cloudflare D1 Stats, Persistence & Steam Party Squad Grouping
    DEFINE_SERVER_SCRIPTFUNC_NAMED(s, SkyhookStats_GetPlayerSteamID, "Gets the 17-digit SteamID64 for player entIndex from CClient::GetNucleusID()", "string", "int entIndex", false);
    DEFINE_SERVER_SCRIPTFUNC_NAMED(s, SkyhookStats_SubmitMatchJson, "Submits an end-of-match JSON stats report to the Skyhook Cloudflare D1 Worker", "void", "string jsonBody", false);
    DEFINE_SERVER_SCRIPTFUNC_NAMED(s, SkyhookStats_RecordLastMatchJson, "Records a player's last-match summary JSON into local memory & disk for PostGameMenu", "void", "string jsonBody", false);
    DEFINE_SERVER_SCRIPTFUNC_NAMED(s, SkyhookStats_HasLastMatch, "Returns whether a saved last-match summary exists for player entIndex", "bool", "int entIndex", false);
    DEFINE_SERVER_SCRIPTFUNC_NAMED(s, SkyhookStats_IsLastMatchUnseen, "Returns whether the saved last-match summary has not been viewed yet", "bool", "int entIndex", false);
    DEFINE_SERVER_SCRIPTFUNC_NAMED(s, SkyhookStats_MarkLastMatchViewed, "Marks the saved last-match summary as viewed for player entIndex", "void", "int entIndex", false);
    DEFINE_SERVER_SCRIPTFUNC_NAMED(s, SkyhookStats_GetLastMatchInt, "Gets an integer field from the saved last-match summary for player entIndex", "int", "int entIndex, string field", false);
    DEFINE_SERVER_SCRIPTFUNC_NAMED(s, SkyhookStats_GetLastMatchString, "Gets a string field from the saved last-match summary for player entIndex", "string", "int entIndex, string field", false);
    DEFINE_SERVER_SCRIPTFUNC_NAMED(s, SkyhookStats_GetPlayerInt, "Gets a cached D1 career stat integer ('level','xp','kills','deaths','wins','damage','matches','top3','headshots','revives','respawns') for player entIndex", "int", "int entIndex, string statName", false);
    DEFINE_SERVER_SCRIPTFUNC_NAMED(s, SkyhookStats_GetPlayerLegendInt, "Gets a cached D1 per-legend career stat integer for player entIndex", "int", "int entIndex, string legendRef, string statName", false);
    DEFINE_SERVER_SCRIPTFUNC_NAMED(s, SkyhookStats_GetPlayerWeaponInt, "Gets a cached D1 per-weapon career stat integer ('kills','damage','headshots') for player entIndex", "int", "int entIndex, string weaponRef, string statName", false);
    DEFINE_SERVER_SCRIPTFUNC_NAMED(s, SkyhookStats_GetPlayerLoadoutSlot, "Gets the persisted D1/local item GUID for a single loadout slot key", "string", "int entIndex, string slotKey", false);
    DEFINE_SERVER_SCRIPTFUNC_NAMED(s, SkyhookStats_SetPlayerLoadoutSlot, "Persists a single loadout slot (slotKey -> itemGuid) to local disk and Cloudflare D1", "void", "int entIndex, string slotKey, string itemGuid", false);
    DEFINE_SERVER_SCRIPTFUNC_NAMED(s, SkyhookStats_SetPlayerLoadoutBatch, "Atomically persists a JSON object of key -> value slots/prefs/records to local disk and Cloudflare D1 in one request", "void", "int entIndex, string patchJson", false);
    DEFINE_SERVER_SCRIPTFUNC_NAMED(s, SkyhookStats_FetchPlayerProfile, "Asynchronously fetches a connected player's Cloudflare D1 profile, stats, and loadouts", "void", "int entIndex", false);
    DEFINE_SERVER_SCRIPTFUNC_NAMED(s, SkyhookStats_GetPlayerLoadout, "Gets the cached D1 loadout JSON for player entIndex", "string", "int entIndex", false);
    DEFINE_SERVER_SCRIPTFUNC_NAMED(s, SkyhookStats_SavePlayerLoadout, "Persists a player's loadout JSON to D1 and local cache", "void", "int entIndex, string loadoutJson", false);
    DEFINE_SERVER_SCRIPTFUNC_NAMED(s, SteamParty_GetPlayerPartyID, "Gets the Steam pre-game Party ID (cl_party_id) sent by connecting player entIndex so squadmates are placed on the same team", "string", "int entIndex", false);

    // Skyhook Zero-Reload Live Host Migration
    DEFINE_SERVER_SCRIPTFUNC_NAMED(s, SkyhookMigration_IsEnabled, "Returns whether live host migration is enabled", "bool", "", false);
    DEFINE_SERVER_SCRIPTFUNC_NAMED(s, SkyhookMigration_IsRestoring, "Returns true when this server was hot-booted by host migration and has a match checkpoint to restore", "bool", "", false);
    DEFINE_SERVER_SCRIPTFUNC_NAMED(s, SkyhookMigration_GetCheckpointJson, "Gets the latest match-state checkpoint JSON from the previous host", "string", "", false);
    DEFINE_SERVER_SCRIPTFUNC_NAMED(s, SkyhookMigration_BroadcastCheckpoint, "Compresses and reliably broadcasts a match-state checkpoint JSON to all remote clients over Steam SDR", "void", "string json", false);
    DEFINE_SERVER_SCRIPTFUNC_NAMED(s, SkyhookMigration_SendSessionMeta, "Sends Steam Match Lobby & migration metadata to connecting player entIndex", "void", "int entIndex", false);
    DEFINE_SERVER_SCRIPTFUNC_NAMED(s, SkyhookMigration_NotifyRestoreComplete, "Notifies C++ that match & host player restoration completed so the migration overlay can clear", "void", "", false);
    DEFINE_SERVER_SCRIPTFUNC_NAMED(s, SkyhookMigration_ClearCheckpoint, "Clears the pending host migration restore flag/checkpoint", "void", "", false);
    DEFINE_SERVER_SCRIPTFUNC_NAMED(s, SkyhookServer_SetMatchJoinLocked, "Locks or unlocks incoming remote client joins (used to lock Survival/BR matches after start)", "void", "bool locked", false);
    DEFINE_SERVER_SCRIPTFUNC_NAMED(s, SkyhookMigration_GetSequence, "Gets the current host migration generation counter", "int", "", false);
}

//---------------------------------------------------------------------------------
// Purpose: admin server script functions
// Input  : *s - 
//---------------------------------------------------------------------------------
void Script_RegisterAdminServerFunctions(CSquirrelVM* s)
{
    DEFINE_SERVER_SCRIPTFUNC_NAMED(s, GetNumHumanPlayers, "Gets the number of human players on the server", "int", "", false);
    DEFINE_SERVER_SCRIPTFUNC_NAMED(s, GetNumFakeClients, "Gets the number of bot players on the server", "int", "", false);

    DEFINE_SERVER_SCRIPTFUNC_NAMED(s, KickPlayerByName, "Kicks a player from the server by name", "void", "string name, string reason", false);
    DEFINE_SERVER_SCRIPTFUNC_NAMED(s, KickPlayerById, "Kicks a player from the server by handle or nucleus id", "void", "string id, string reason", false);

    DEFINE_SERVER_SCRIPTFUNC_NAMED(s, BanPlayerByName, "Bans a player from the server by name", "void", "string name, string reason", false);
    DEFINE_SERVER_SCRIPTFUNC_NAMED(s, BanPlayerById, "Bans a player from the server by handle or nucleus id", "void", "string id, string reason", false);

    DEFINE_SERVER_SCRIPTFUNC_NAMED(s, UnbanPlayer, "Unbans a player from the server by nucleus id or ip address", "void", "string handle", false);

    DEFINE_SERVER_SCRIPTFUNC_NAMED(s, BroadcastServerTextMessage, "Broadcasts a chatmessage to all clients", "void", "string prefix, string message, bool adminMsg", false);
}

//---------------------------------------------------------------------------------
// Purpose: script code class function registration
//---------------------------------------------------------------------------------
static void Script_RegisterServerEntityClassFuncs()
{
    v_Script_RegisterServerEntityClassFuncs();
    static bool initialized = false;

    if (initialized)
        return;

    initialized = true;
}
//---------------------------------------------------------------------------------
static void Script_RegisterServerPlayerClassFuncs()
{
    v_Script_RegisterServerPlayerClassFuncs();
    static bool initialized = false;

    if (initialized)
        return;

    initialized = true;

    g_serverScriptPlayerStruct->AddFunction("SetGlideMeter",
        "ScriptSetGlideMeter",
        "Set the remaining glide or jetpack time in seconds.",
        "void",
        "float seconds",
        false,
        ServerScript_SetGlideMeter);

    g_serverScriptPlayerStruct->AddFunction("SetHullScale",
        "ScriptSetHullScale",
        "Set absolute model, hitbox, eye and hull scale (0.1 to 4.0). Use 1.0 to clear the override. Returns false if invalid or uninitialized.",
        "bool",
        "float scale",
        false,
        ServerScript_SetHullScale);

    g_serverScriptPlayerStruct->AddFunction("GetHullScale",
        "ScriptGetHullScale",
        "Return the current player collision hull scale.",
        "float",
        "",
        false,
        ServerScript_GetHullScale);

    g_serverScriptPlayerStruct->AddFunction("SetClassVar",
        "ScriptSetClassVar",
        "Change a variable in the player's class settings",
        "bool",
        "string key, string value",
        false,
        ServerScript_ScriptSetClassVar);

    g_serverScriptPlayerStruct->AddFunction("SendServerTextMessage",
        "ScriptSendServerTextMessage",
        "Sends a chat message to a player",
        "bool",
        "string prefix, string message, bool adminMsg",
        false,
        ServerScript_SendServerTextMessage);
}
//---------------------------------------------------------------------------------
static void Script_RegisterServerAIClassFuncs()
{
    v_Script_RegisterServerAIClassFuncs();
    static bool initialized = false;

    if (initialized)
        return;

    initialized = true;
}
//---------------------------------------------------------------------------------
static void Script_RegisterServerWeaponClassFuncs()
{
    v_Script_RegisterServerWeaponClassFuncs();
    static bool initialized = false;

    if (initialized)
        return;

    initialized = true;
    WeaponSpread_RegisterServerFunctions(g_serverScriptWeaponStruct);
    PluginSystem()->WeaponClassReady(g_serverScriptWeaponStruct, true);
}
//---------------------------------------------------------------------------------
static void Script_RegisterServerProjectileClassFuncs()
{
    v_Script_RegisterServerProjectileClassFuncs();
    static bool initialized = false;

    if (initialized)
        return;

    initialized = true;
}
//---------------------------------------------------------------------------------
static void Script_RegisterServerTitanSoulClassFuncs()
{
    v_Script_RegisterServerTitanSoulClassFuncs();
    static bool initialized = false;

    if (initialized)
        return;

    initialized = true;
}
//---------------------------------------------------------------------------------
static void Script_RegisterServerPlayerDecoyClassFuncs()
{
    v_Script_RegisterServerPlayerDecoyClassFuncs();
    static bool initialized = false;

    if (initialized)
        return;

    initialized = true;
}
//---------------------------------------------------------------------------------
static void Script_RegisterServerSpawnpointClassFuncs()
{
    v_Script_RegisterServerSpawnpointClassFuncs();
    static bool initialized = false;

    if (initialized)
        return;

    initialized = true;
}
//---------------------------------------------------------------------------------
static void Script_RegisterServerFirstPersonProxyClassFuncs()
{
    v_Script_RegisterServerFirstPersonProxyClassFuncs();
    static bool initialized = false;

    if (initialized)
        return;

    initialized = true;
}

void VScriptServer::Detour(const bool bAttach) const
{
    DetourSetup(&v_ServerScript_DebugScreenText, &ServerScript_DebugScreenText, bAttach);
    DetourSetup(&v_ServerScript_DebugScreenTextWithColor, &ServerScript_DebugScreenTextWithColor, bAttach);

    DetourSetup(&v_Script_RegisterServerEntityClassFuncs, &Script_RegisterServerEntityClassFuncs, bAttach);
    DetourSetup(&v_Script_RegisterServerPlayerClassFuncs, &Script_RegisterServerPlayerClassFuncs, bAttach);
    DetourSetup(&v_Script_RegisterServerAIClassFuncs, &Script_RegisterServerAIClassFuncs, bAttach);
    DetourSetup(&v_Script_RegisterServerWeaponClassFuncs, &Script_RegisterServerWeaponClassFuncs, bAttach);
    DetourSetup(&v_Script_RegisterServerProjectileClassFuncs, &Script_RegisterServerProjectileClassFuncs, bAttach);
    DetourSetup(&v_Script_RegisterServerTitanSoulClassFuncs, &Script_RegisterServerTitanSoulClassFuncs, bAttach);
    DetourSetup(&v_Script_RegisterServerPlayerDecoyClassFuncs, &Script_RegisterServerPlayerDecoyClassFuncs, bAttach);
    DetourSetup(&v_Script_RegisterServerSpawnpointClassFuncs, &Script_RegisterServerSpawnpointClassFuncs, bAttach);
    DetourSetup(&v_Script_RegisterServerFirstPersonProxyClassFuncs, &Script_RegisterServerFirstPersonProxyClassFuncs, bAttach);
}
