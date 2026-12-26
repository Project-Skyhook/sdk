#include "core/stdafx.h"
#include "tier1/cvar.h"
#include "vscript/vscript.h"
#include "vscript/languages/squirrel_re/include/sqvm.h"
#include "game/shared/vscript_gamedll_defs.h"
#include "game/shared/vscript_shared.h"
#include "vscript_client.h"
#include "chain_heal.h"

// The client VM owns input and prediction
// Inventory consumption and healing remain on the server through the usual offhand weapon
static ChainHealQueue s_chainHeal;

static void ChainHealModeChanged(IConVar*, const char*, float, ChangeUserData_t)
{
    s_chainHeal = {};
}

static ConVar hud_setting_chainHeal("hud_setting_chainHeal", "1",
    FCVAR_RELEASE | FCVAR_ARCHIVE_PLAYERPROFILE | FCVAR_USERINFO,
    "Chain Healing: 0 off, 1 single, 2 auto.", true, 0.f, true, 2.f, ChainHealModeChanged);

static ChainHealQueue::Item ReadHealItem(HSQUIRRELVM v)
{
    SQInteger type, health, shields, count, missingHealth, missingShields;
    sq_getinteger(v, 2, &type);
    sq_getinteger(v, 3, &health);
    sq_getinteger(v, 4, &shields);
    sq_getinteger(v, 5, &count);
    sq_getinteger(v, 6, &missingHealth);
    sq_getinteger(v, 7, &missingShields);
    return { int(type), int(health), int(shields), int(count), int(missingHealth), int(missingShields) };
}

static SQRESULT ClientScript_ChainHeal_Begin(HSQUIRRELVM v)
{
    SQFloat now, delay;
    sq_getfloat(v, 8, &now);
    sq_getfloat(v, 9, &delay);
    s_chainHeal.Begin(ReadHealItem(v), static_cast<ChainHealQueue::Mode>(hud_setting_chainHeal.GetInt()), now, delay);
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static SQRESULT ClientScript_ChainHeal_Queue(HSQUIRRELVM v)
{
    SQFloat now;
    sq_getfloat(v, 8, &now);
    s_chainHeal.Queue(ReadHealItem(v), now);
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static SQRESULT ClientScript_ChainHeal_GetQueued(HSQUIRRELVM v)
{
    sq_pushinteger(v, s_chainHeal.Queued());
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static SQRESULT ClientScript_ChainHeal_Clear(HSQUIRRELVM v)
{
    sq_pushbool(v, s_chainHeal.Clear());
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

static SQRESULT ClientScript_ChainHeal_Finish(HSQUIRRELVM v)
{
    SQBool completed = false;
    sq_getbool(v, 2, &completed);
    sq_pushinteger(v, s_chainHeal.Finish(completed));
    SCRIPT_CHECK_AND_RETURN(v, SQ_OK);
}

// The engine predicts weapon cycle before the script notification runs
// Consume that press here so clearing a queue doesnt holster the active kit
static FnCommandCallback_t s_weaponCycle;

static void ChainHeal_WeaponCycle(const CCommand& args)
{
    if (!s_chainHeal.Clear())
        s_weaponCycle(args);
}

void ChainHeal_RegisterClientFunctions(CSquirrelVM* s)
{
    ConCommand* cycle = g_pCVar->FindCommand("+weaponCycle");
    if (!s_weaponCycle && cycle && cycle->m_bUsingNewCommandCallback && cycle->m_fnCommandCallback)
    {
        s_weaponCycle = cycle->m_fnCommandCallback;
        cycle->m_fnCommandCallback = ChainHeal_WeaponCycle;
    }

    s_chainHeal = {};
    DEFINE_CLIENT_SCRIPTFUNC_NAMED(s, ChainHeal_Begin, "Start a predicted consumable use.", "void", "int type, int health, int shields, int count, int missingHealth, int missingShields, float now, float delay", false);
    DEFINE_CLIENT_SCRIPTFUNC_NAMED(s, ChainHeal_Queue, "Request one useful follow-up heal.", "void", "int type, int health, int shields, int count, int missingHealth, int missingShields, float now", false);
    DEFINE_CLIENT_SCRIPTFUNC_NAMED(s, ChainHeal_GetQueued, "Get the queued item type or -1.", "int", "", false);
    DEFINE_CLIENT_SCRIPTFUNC_NAMED(s, ChainHeal_Clear, "Clear the follow-up without stopping the active heal.", "bool", "", false);
    DEFINE_CLIENT_SCRIPTFUNC_NAMED(s, ChainHeal_Finish, "Consume the queue once on success, or discard it on interruption.", "int", "bool completed", false);
}
