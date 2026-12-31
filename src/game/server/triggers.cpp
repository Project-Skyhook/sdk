#include "core/stdafx.h"
#include "baseentity.h"
#include "triggers.h"

static bool TriggerHurt_HurtEntity(CTriggerHurt* trigger, CBaseEntity* target, float damage)
{
	if (damage > 0.0f && target->GetMoveType() == MOVETYPE_NOCLIP && target->IsPlayer())
		return false;

	return CTriggerHurt__HurtEntity(trigger, target, damage);
}

void VTriggerHurt::Detour(const bool bAttach) const
{
	if (CTriggerHurt__HurtEntity)
		DetourSetup(&CTriggerHurt__HurtEntity, &TriggerHurt_HurtEntity, bAttach);
}
