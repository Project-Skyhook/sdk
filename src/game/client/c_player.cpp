#include "input.h"
#include "edict.h"
#include "r1/c_weapon_x.h"
#include "c_player.h"
#include "cliententitylist.h"

static PlayerHullLayout s_hullLayout;

void V_Player::GetVar(void) const
{
    if (C_GameMovement__SetDuckedEyeOffset)
        s_hullLayout.Resolve(PlayerHullLayout::FindClassSettingsRefresh(), CMemory(C_GameMovement__SetDuckedEyeOffset).Offset(11));
}

float C_Player::GetHullScale() const
{
    return s_hullLayout.Scale(m_pClassSettings, m_StandHullMax);
}

class C_FirstPersonProxy : public C_BaseAnimating
{
public:
    static void CalcTraversalView(C_FirstPersonProxy* proxy, Vector3D* origin, QAngle* angles)
    {
        static_assert(offsetof(C_FirstPersonProxy, m_hOwnerEntity) == 0x43C);
        const EHANDLE& owner = proxy->m_hOwnerEntity;
        const auto* player = owner.GetEntryIndex() >= 1 && owner.GetEntryIndex() <= MAX_PLAYERS
            ? static_cast<const C_Player*>(g_clientEntityList->LookupEntity(owner)) : nullptr;
        const float scale = player ? player->GetHullScale() : 1.0f;
        if (scale == 1.0f)
        {
            C_FirstPersonProxy__CalcTraversalView(proxy, origin, angles);
            return;
        }

        // The proxy blends from the input eye to a full size camera bone and caches that delta for blend out.
        // Keep both ends in animation units
        Vector3D eye = *origin;
        eye.z += player->m_viewOffset.z * (1.0f / scale - 1.0f);
        Vector3D camera = eye;
        C_FirstPersonProxy__CalcTraversalView(proxy, &camera, angles);

        // Scale the animation displacement without moving the players feet
        // On large hulls the camera bone can clear the ledge before the hull
        // Keep that extra lift within the headroom above the scaled eye
        Vector3D offset = (camera - eye) * scale;
        const float headroom = fmaxf(0.0f, player->m_StandHullMax.z - player->m_viewOffset.z);
        offset.z = fminf(offset.z, headroom);
        *origin += offset;
    }
};

// Only the prefix through the owner handle is needed here.
class C_BaseViewModel : public C_BaseAnimating
{
    char pad[0x16D8 - sizeof(C_BaseAnimating)];
    EHANDLE m_viewModelOwner;

public:
    static void OnNewModel(C_BaseViewModel* viewModel)
    {
        static_assert(offsetof(C_BaseViewModel, m_viewModelOwner) == 0x16D8);
        static_assert(offsetof(C_BaseAnimating, m_flModelScale) == 0xF0C);
        C_BaseViewModel__OnNewModel(viewModel);

        // Equipping a weapon copies the owners world scale
        // The first person arms and ADS offsets still use the original model units
        const EHANDLE& owner = viewModel->m_viewModelOwner;
        if (viewModel->m_flModelScale == 1.0f || owner.GetEntryIndex() < 1 || owner.GetEntryIndex() > MAX_PLAYERS)
            return;

        const auto* player = static_cast<const C_Player*>(g_clientEntityList->LookupEntity(owner));
        if (player && player->GetHullScale() != 1.0f && viewModel->m_flModelScale == player->m_flModelScale)
            viewModel->m_flModelScale = 1.0f;
    }
};

// A class mod can change without a delta for the networked hull vectors
// Carry their scale through the local rebuild so prediction stays in sync
void C_Player::RefreshClassSettings(C_Player* player)
{
    const float scale = player->GetHullScale();
    C_Player__RefreshClassSettings(player);
    if (scale != 1.0f)
    {
        player->m_StandHullMin *= scale;
        player->m_StandHullMax *= scale;
        player->m_DuckHullMin *= scale;
        player->m_DuckHullMax *= scale;
        player->m_viewOffset.z *= scale;
    }
}

void C_Player::SetDuckedEyeOffset(PlayerMovementContext<C_Player>* movement, float fraction)
{
    static_assert(offsetof(C_Player, m_pClassSettings) == 0x2240);
    C_GameMovement__SetDuckedEyeOffset(movement, fraction);
    C_Player* const player = movement->player;
    s_hullLayout.AdjustEyeHeight(player->m_pClassSettings, player->m_StandHullMax, fraction, player->m_viewOffset.z);
}

bool C_Player::CheckMeleeWeapon()
{
    const C_EntInfo* pInfo = g_clientEntityList->GetEntInfoPtr(m_latestMeleeWeapon);
    const C_WeaponX* pWeapon = (C_WeaponX*)pInfo->m_pEntity;

    return (pInfo->m_SerialNumber == m_latestMeleeWeapon.GetSerialNumber())
        && (pWeapon != NULL)
        && *(float*)&pWeapon->m_modVars[600] > (float)(m_currentFramePlayer__timeBase - m_melee.attackLastHitNonWorldEntity);
}

static void ApplyPerOpticScalars(C_Player* const player, JoyAngle_t* const joyAngle)
{
    if (!GamePad_UseAdvancedAdsScalarsPerScope())
        return;

    const bool isZooming = player->IsZooming();

    if (!isZooming)
        return;

    const C_WeaponX* const activeWeapon = C_BaseCombatCharacter__GetActiveWeapon(player);

    if (!activeWeapon)
        return;

    const bool fullADS = activeWeapon->m_modVars[3100];

    if (!fullADS)
        return;

    const float interpAmount = activeWeapon->HasTargetZoomFOV()
        ? activeWeapon->GetZoomFOVInterpAmount(g_ClientGlobalVariables->exactCurTime)
        : 1.0f - activeWeapon->GetZoomFOVInterpAmount(g_ClientGlobalVariables->exactCurTime);

    const float baseScalar1 = GamePad_GetAdvancedAdsScalarForOptic((WeaponScopeZoomLevel_e)activeWeapon->m_modVars[0xA0C]);
    const float baseScalar2 = GamePad_GetAdvancedAdsScalarForOptic((WeaponScopeZoomLevel_e)activeWeapon->m_modVars[0xA10]);

    const float adsScalar = ((baseScalar2 - baseScalar1) * interpAmount) + baseScalar1;

    joyAngle->rotation.x *= adsScalar;
    joyAngle->rotation.y *= adsScalar;
}

void C_Player::CurveLook(C_Player* player, CInput::UserInput_t* input, float a3, float a4, float a5, int a6, float inputSampleFrametime, bool runAimAssist, JoyAngle_t* joyAngle)
{
    C_Player__CurveLook(player, input, a3, a4, a5, a6, inputSampleFrametime, runAimAssist, joyAngle);
    ApplyPerOpticScalars(player, joyAngle);

    return;
}

void V_Player::Detour(const bool bAttach) const
{
    if (C_FirstPersonProxy__CalcTraversalView)
        DetourSetup(&C_FirstPersonProxy__CalcTraversalView, &C_FirstPersonProxy::CalcTraversalView, bAttach);
    if (C_BaseViewModel__OnNewModel)
        DetourSetup(&C_BaseViewModel__OnNewModel, &C_BaseViewModel::OnNewModel, bAttach);
    if (C_Player__RefreshClassSettings)
        DetourSetup(&C_Player__RefreshClassSettings, &C_Player::RefreshClassSettings, bAttach);
    if (C_GameMovement__SetDuckedEyeOffset)
        DetourSetup(&C_GameMovement__SetDuckedEyeOffset, &C_Player::SetDuckedEyeOffset, bAttach);
    DetourSetup(&C_Player__CurveLook, C_Player::CurveLook, bAttach);
}
