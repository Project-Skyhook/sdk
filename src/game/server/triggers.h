#pragma once

class CBaseEntity;
class CTriggerHurt;

inline bool (*CTriggerHurt__HurtEntity)(CTriggerHurt* trigger, CBaseEntity* target, float damage);

class VTriggerHurt : public IDetour
{
	virtual void GetAdr(void) const
	{
		LogFunAdr("CTriggerHurt::HurtEntity", CTriggerHurt__HurtEntity);
	}
	virtual void GetFun(void) const
	{
		Module_FindPattern(g_GameDll, "40 55 56 57 48 8D 6C 24 ?? 48 81 EC ?? ?? ?? ?? 48 8B 01 48 8B FA 0F 29 B4 24 ?? ?? ?? ?? 48 8B F1 0F 28 F2 FF 90 C8 08 00 00").GetPtr(CTriggerHurt__HurtEntity);
	}
	virtual void GetVar(void) const { }
	virtual void GetCon(void) const { }
	virtual void Detour(const bool bAttach) const;
};
