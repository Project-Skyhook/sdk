//====== Copyright 1996-2005, Valve Corporation, All rights reserved. =======//
//
// Purpose: 
//
// $NoKeywords: $
//===========================================================================//

#include "core/stdafx.h"
#include "game/client/c_baseentity.h"

const HSCRIPT C_BaseEntity::GetScriptInstance()
{
    return v_C_BaseEntity__GetScriptInstance(this);
}

//-----------------------------------------------------------------------------
// Purpose: Prevent vanilla S3 buffer overflow when >8 ScriptAnimWindows activate
//          concurrently on an entity (e.g., ported post-S3 maps/models like
//          mp_rr_canyonlands_mu2_tt). The active pointer array at [ent+0x11D8]
//          holds 8 entries immediately before the count at [ent+0x1218].
//-----------------------------------------------------------------------------
int64_t C_BaseAnimating_StartScriptAnimWindow(void* pEntity, int pendingIndex)
{
    if (pEntity)
    {
        uint8_t* base = reinterpret_cast<uint8_t*>(pEntity);
        const int32_t activeCount = *reinterpret_cast<const int32_t*>(base + 0x1218);
        if (activeCount < 0 || activeCount >= 8)
        {
            const int32_t pendingCount = *reinterpret_cast<const int32_t*>(base + 0x12A0);
            if (pendingIndex >= 0 && pendingIndex < pendingCount && pendingIndex < 16)
            {
                uint32_t* pPendingEntry = *reinterpret_cast<uint32_t**>(base + 0x1220 + static_cast<size_t>(pendingIndex) * 8);
                if (pPendingEntry)
                    *pPendingEntry = 2; // mark discarded; caller frees via engine operator_delete
            }
            return pendingCount;
        }
    }

    return v_C_BaseAnimating__StartScriptAnimWindow(pEntity, pendingIndex);
}