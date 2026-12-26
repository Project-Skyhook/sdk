/*-----------------------------------------------------------------------------
 * _opcodes.cpp
 *-----------------------------------------------------------------------------*/

#include "core/stdafx.h"
#include "common/opcodes.h"
#include "tier0/commandline.h"
//#include "common/netmessages.h"
//#include "engine/cmodel_bsp.h"
//#include "engine/host.h"
//#include "engine/host_cmd.h"
//#include "engine/gl_screen.h"
//#include "engine/gl_matsysiface.h"
//#include "engine/matsys_interface.h"
//#include "engine/modelloader.h"
#include "engine/server/sv_main.h"
//#include "engine/client/cl_main.h"
//#include "engine/client/client.h"
//#include "engine/client/clientstate.h"
//#include "engine/client/cdll_engine_int.h"
//#include "engine/sys_getmodes.h"
//#include "engine/sys_dll.h"
#ifndef CLIENT_DLL
#include "game/server/ai_networkmanager.h"
#include "game/server/detour_impl.h"
#endif // !CLIENT_DLL
//#include "rtech/rui/rui.h"
//#include "materialsystem/cmaterialsystem.h"
//#include "studiorender/studiorendercontext.h"
#include "vscript/languages/squirrel_re/include/sqvm.h"
//#include "ebisusdk/EbisuSDK.h"
#ifndef DEDICATED
#include "codecs/miles/radshal_wasapi.h"
#endif // !DEDICATED

#ifdef DEDICATED
 //-------------------------------------------------------------------------
 // Purpose: change runtime behavior
 //-------------------------------------------------------------------------
void Dedicated_Init()
{
	*s_bIsDedicated = true;
//	//-------------------------------------------------------------------------
//	// CGAME
//	//-------------------------------------------------------------------------
//	{
//		p_CVideoMode_Common__CreateGameWindow.Offset(0x2C).Patch({ 0xE9, 0x9A, 0x00, 0x00, 0x00 });       // PUS --> XOR | Prevent ShowWindow and CreateGameWindow from being initialized (STGS RPak data type is registered here).
//		p_CVideoMode_Common__CreateWindowClass.Offset(0x0).Patch({ 0xB8, 0x01, 0x00, 0x00, 0x00, 0xC3 }); // FUN --> RET | Prevent CreateWindowClass from being initialized (returned true to satisfy condition that checks window handle).
//	}
//
//	//-------------------------------------------------------------------------
//	// CHLCLIENT
//	//-------------------------------------------------------------------------
//	{
//		p_CHLClient_LevelShutdown.Patch({ 0xB8, 0x00, 0x00, 0x00, 0x00, 0xC3 }); // FUN --> RET | Return early in 'CHLClient::LevelShutdown()' during DLL shutdown.
//		p_CHLClient_HudProcessInput.Patch({ 0xC3 });                             // FUN --> RET | Return early in 'CHLClient::HudProcessInput()' to prevent infinite loop.
//
//		Module_FindPattern(g_GameDll, "41 85 C8 0F 84").Offset(0x40).Patch({ 0xEB, 0x23 }); // MOV --> JMP | Skip virtual call during settings layout parsing (S0/S1/S2/S3).
//	}
//
//	//-------------------------------------------------------------------------
//	// CCLIENTSTATE
//	//-------------------------------------------------------------------------
//	{
//		/*MOV EAX, 0*/
//		p_CClientState__RunFrame.Patch({ 0xB8, 0x00, 0x00, 0x00, 0x00, 0xC3 });   // FUN --> RET | Always return false for pending client snapshots (inline CClientState call in '_Host_RunFrame()')
//		p_CClientState__Disconnect.Patch({ 0xB8, 0x00, 0x00, 0x00, 0x00, 0xC3 }); // FUN --> RET | Always return false for keeping client persistent data after disconnect (CLIENT ONLY).
//	}
//
//	//-------------------------------------------------------------------------
//	// CSOURCEAPPSYSTEMGROUP
//	//-------------------------------------------------------------------------
//	{
//		p_CSourceAppSystemGroup__Create.Offset(0x248).Patch({ 0x90, 0x90, 0x90 }); // CAL --> NOP | inputSystem->Connect().
//		p_CSourceAppSystemGroup__Create.Offset(0x267).Patch({ 0x90, 0x90, 0x90 }); // CAL --> NOP | materials->Connect().
//		//p_CSourceAppSystemGroup__Create.Offset(0x286).Patch({ 0x90, 0x90, 0x90 }); // CAL --> NOP | mdlCache->Connect().
//		p_CSourceAppSystemGroup__Create.Offset(0x2A5).Patch({ 0x90, 0x90, 0x90 }); // CAL --> NOP | studioRender->Connect().
//		p_CSourceAppSystemGroup__Create.Offset(0x2C4).Patch({ 0x90, 0x90, 0x90 }); // CAL --> NOP | avi->Connect().
//		p_CSourceAppSystemGroup__Create.Offset(0x2E3).Patch({ 0x90, 0x90, 0x90 }); // CAL --> NOP | engineAPI->Connect().
//		//p_CSourceAppSystemGroup__Create.Offset(0x302).Patch({ 0x90, 0x90, 0x90 }); // CAL --> NOP | dataCache->Connect().
//		p_CSourceAppSystemGroup__Create.Offset(0x321).Patch({ 0x90, 0x90, 0x90 }); // CAL --> NOP | matSystemSurface->Connect().
//		p_CSourceAppSystemGroup__Create.Offset(0x340).Patch({ 0x90, 0x90, 0x90 }); // CAL --> NOP | vgui->Connect().
//		p_CSourceAppSystemGroup__Create.Offset(0x35D).Patch({ 0x90, 0x90, 0x90 }); // CAL --> NOP | inputSystem->Init().
//		p_CSourceAppSystemGroup__Create.Offset(0x384).Patch({ 0x90, 0x90, 0x90 }); // CAL --> NOP | studioRender->Init().
//		p_CSourceAppSystemGroup__Create.Offset(0x391).Patch({ 0x90, 0x90, 0x90 }); // CAL --> NOP | avi->Init().
//		p_CSourceAppSystemGroup__Create.Offset(0x39E).Patch({ 0x90, 0x90, 0x90 }); // CAL --> NOP | bik->Init().
//		p_CSourceAppSystemGroup__Create.Offset(0x3AB).Patch({ 0x90, 0x90, 0x90 }); // CAL --> NOP | engineAPI->Init().
//		p_CSourceAppSystemGroup__Create.Offset(0x3F6).Patch({ 0x90, 0x90, 0x90 }); // CAL --> NOP | vgui->Init().
//		p_CSourceAppSystemGroup__Create.Offset(0x3E9).Patch({ 0x90, 0x90, 0x90 }); // CAL --> NOP | matEmbeddedPanel->Init().
//		p_CSourceAppSystemGroup__Create.Offset(0x3F9).Patch({ 0x90, 0x90, 0x90, 0x90, 0x90 }); // CAL --> NOP | EAC_ClientInterface_Init().
//	}
//
//	//-------------------------------------------------------------------------
//	// CMATERIALSYSTEM
//	//-------------------------------------------------------------------------
//	{
//		//gCMaterialSystem__MatsysMode_Init.Offset(0x22).Patch({ 0xEB, 0x66 });        // JE  --> JMP | Matsys mode init (CMaterialSystem). // TODO: Needed?
//		p_CMaterialSystem__Init.Offset(0x406).Patch({ 0xE9, 0x55, 0x05, 0x00, 0x00 }); // MOV --> JMP | Jump over material KeyValue definitions and 'CMatRenderContextBase::sm_RenderData([x])'.
//		p_InitMaterialSystem.Patch({ 0xC3 });                                          // FUN --> RET | Return early to prevent 'InitDebugMaterials' from being executed. // RESEARCH NEEDED.
//	}
//
//	//-------------------------------------------------------------------------
//	// CSHADERSYSTEM
//	//-------------------------------------------------------------------------
//	{
//		CShaderSystem__Init.Patch({ 0xC3 });                                         // FUN --> RET | Return early in 'CShaderSystem::Init()' to prevent initialization.
//	}
//
//	//-------------------------------------------------------------------------
//	// CSTUDIORENDERCONTEXT
//	//-------------------------------------------------------------------------
//	{
//		// Note: The registers here seems to contains pointers to material data and 'CMaterial' class methods when the shader system is initialized.
//		CStudioRenderContext__LoadModel.Offset(0x17D).Patch({ 0x90, 0x90, 0x90, 0x90 });             // MOV --> NOP | RAX + RCX are both nullptr.
//		CStudioRenderContext__LoadModel.Offset(0x181).Patch({ 0x90, 0x90, 0x90 });                   // MOV --> NOP | RCX is nullptr when trying to dereference.
//		CStudioRenderContext__LoadModel.Offset(0x184).Patch({ 0x90, 0x90, 0x90, 0x90, 0x90, 0x90 }); // CAL --> NOP | RAX is nullptr during virtual call resulting in exception 'C0000005'.
//		CStudioRenderContext__LoadMaterials.Offset(0x28).Patch({ 0xE9, 0x80, 0x04, 0x00, 0x00 });    // FUN --> RET | 'CStudioRenderContext::LoadMaterials' is called virtually by the 'RMDL' streaming job.
//	}
//
//	//-------------------------------------------------------------------------
//	// CMODELLOADER
//	//-------------------------------------------------------------------------
//	{
//		p_CModelLoader__LoadModel.Offset(0x462).Patch({ 0x90, 0x90, 0x90, 0x90, 0x90 });               // CAL --> NOP | Prevent call to 'CStudioRenderContext::LoadMaterials'.
//		p_CModelLoader__UnloadModel.Offset(0x129).Patch({ 0x90, 0x90, 0x90 });                         // MOV --> NOP | Virtual call to 'CShaderSystem' class method fails as RCX is nullptr.
//		p_CModelLoader__UnloadModel.Offset(0x12C).Patch({ 0x90, 0x90, 0x90 });                         // CAL --> NOP | Virtual call to 'CTexture' class member in RAX + 0x78 fails. Previous instruction could not dereference.
//		p_CModelLoader__Studio_LoadModel.Offset(0x325).Patch({ 0x90, 0x90, 0x90, 0x90, 0x90, 0x90 });  // CAL --> NOP | Virtual call to 'CMaterialSystem::FindMaterialEx' fails as RAX is nullptr.
//		p_CModelLoader__Studio_LoadModel.Offset(0x33D).Patch({ 0x90, 0x90, 0x90, 0x90, 0x90, 0x90 });  // CAL --> NOP | Virtual call to 'CMaterialGlue' class method fails as RAX is nullptr.
//		p_CModelLoader__Studio_LoadModel.Offset(0x359).Patch({ 0x90, 0x90, 0x90, 0x90, 0x90, 0x90 });  // CAL --> NOP | Virtual call to 'CMaterialGlue' class method fails as RAX is nullptr.
//		p_CModelLoader__Studio_LoadModel.Offset(0x374).Patch({ 0x90, 0x90, 0x90, 0x90, 0x90, 0x90 });  // CAL --> NOP | Virtual call to 'CMaterialGlue' class method fails as RAX is nullptr.
//		p_CModelLoader__Studio_LoadModel.Offset(0x38D).Patch({ 0x90, 0x90, 0x90, 0x90, 0x90, 0x90 });  // CAL --> NOP | Virtual call to 'ReturnZero' fails as RAX is nullptr.
//		p_CModelLoader__Studio_LoadModel.Offset(0x3A4).Patch({ 0x90, 0x90, 0x90, 0x90, 0x90, 0x90 });  // CAL --> NOP | Virtual call to 'CMaterialGlue' class method fails as RAX is nullptr.
//
//		p_CModelLoader__Map_LoadModelGuts.Offset(0x41).Patch({ 0xE9, 0x4F, 0x04, 0x00, 0x00 });        // JNE --> NOP | SKYLIGHTS.
//		p_CModelLoader__Map_LoadModelGuts.Offset(0x974).Patch({ 0x90, 0x90 });                         // JE  --> NOP | VERTNORMALS.
//		p_CModelLoader__Map_LoadModelGuts.Offset(0xA55).Patch({ 0x90, 0x90, 0x90, 0x90, 0x90 });       // CAL --> NOP | MATERIALSORTS.
//		p_CModelLoader__Map_LoadModelGuts.Offset(0xA62).Patch({ 0x90, 0x90, 0x90, 0x90, 0x90 });       // CAL --> NOP | MESHBOUNDS.
//		p_CModelLoader__Map_LoadModelGuts.Offset(0xA83).Patch({ 0x90, 0x90, 0x90, 0x90, 0x90 });       // CAL --> NOP | MESHVERTS.
//		p_CModelLoader__Map_LoadModelGuts.Offset(0xAC0).Patch({ 0x90, 0x90 });                         // JE  --> NOP | INDICES.
//		p_CModelLoader__Map_LoadModelGuts.Offset(0xBF2).Patch({ 0x90, 0x90 });                         // JE  --> NOP | WORLDLIGHTS.
//		p_CModelLoader__Map_LoadModelGuts.Offset(0xDA9).Patch({ 0x90, 0x90 });                         // JE  --> NOP | TWEAKLIGHTS.
//		p_CModelLoader__Map_LoadModelGuts.Offset(0xEEB).Patch({ 0xE9, 0x3D, 0x01, 0x00, 0x00 });       // JLE --> JMP | Exception 0x57 in while trying to dereference [R15 + R14 *8 + 0x10].
//		p_CModelLoader__Map_LoadModelGuts.Offset(0x61B).Patch({ 0xE9, 0xE2, 0x02, 0x00, 0x00 });       // JZ  --> JMP | Prevent call to 'CMod_LoadTextures()'.
//		p_CModelLoader__Map_LoadModelGuts.Offset(0x1045).Patch({ 0x90, 0x90, 0x90, 0x90, 0x90 });      // CAL --> NOP | Prevent call to 'Mod_LoadCubemapSamples()'.
//
//		p_BuildSpriteLoadName.Patch({ 0xC3 });                                                         // FUN --> RET | Return early in 'BuildSpriteLoadName()'.
//		p_GetSpriteInfo.Patch({ 0xC3 });                                                               // FUN --> RET | Return early in 'GetSpriteInfo()'.
//	}
//
//	//-------------------------------------------------------------------------
//	// CGAMESERVER
//	//-------------------------------------------------------------------------
//	{
//		p_CGameServer__SpawnServer.Offset(0x43).Patch({ 0x90, 0x90, 0x90, 0x90, 0x90 }); // CAL --> NOP | Prevent call to unknown material/shader code.
//		p_CGameServer__SpawnServer.Offset(0x48).Patch({ 0x90, 0x90, 0x90, 0x90, 0x90 }); // CAL --> NOP | TODO: Research 'CIVDebugOverlay'.
//	}
//
//	//-------------------------------------------------------------------------
//	// CVGUI
//	//-------------------------------------------------------------------------
//	{
//		/*MOV EAX, 0*/
//		CVGui__RunFrame.Patch({ 0xB8, 0x00, 0x00, 0x00, 0x00, 0xC3 });                   // FUN --> RET | 'CVGui::RunFrame()' gets called on DLL shutdown.
//	}
//	//-------------------------------------------------------------------------
//	// CRUI
//	//-------------------------------------------------------------------------
//	{
//		/*MOV EAX, 0*/
//		p_Rui_LoadAsset.Patch({ 0xB8, 0x00, 0x00, 0x00, 0x00, 0xC3 });                    // FUN --> RET | Return early in RuiLoadAsset() to prevent error while attempting to load RUI assets after applying player settings.
//	}
//
//	//-------------------------------------------------------------------------
//	// CENGINEVGUI
//	//-------------------------------------------------------------------------
//	{
//		CEngineVGui__Shutdown.Patch({ 0xB8, 0x00, 0x00, 0x00, 0x00, 0xC3 });                                  // FUN --> RET | Cannot shutdown CEngineVGui if its never initialized.
//		CEngineVGui__ActivateGameUI.FindPatternSelf("74 08", CMemory::Direction::DOWN).Patch({ 0x90, 0x90 }); // JZ  --> NOP | Remove condition to return early when engine attempts to activate UI on the server.
//	}
//
//	//-------------------------------------------------------------------------
//	// CENGINEVGUI
//	//-------------------------------------------------------------------------
//	{
//		CInputSystem__RunFrameIME.Patch({ 0xB8, 0x00, 0x00, 0x00, 0x00, 0xC3 });       // FUN --> RET | Return early in 'CInputSystem::RunFrameIME()'.
//	}
//
//	//-------------------------------------------------------------------------
//	// MM_HEARTBEAT
//	//-------------------------------------------------------------------------
//	{
//		MM_Heartbeat__ToString.Patch({ 0xC3 }); // SUB  --> RET | Return early in ListenServer HeartBeat.
//	}
//
//	//-------------------------------------------------------------------------
//	// RUNTIME: SYS_INITGAME
//	//-------------------------------------------------------------------------
//	{
//		Sys_InitGame.Offset(0x70).Patch({ 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90 }); // STZNZ --> NOP | Prevent 'bDedicated' from being set to false.
//	}
//
//	//-------------------------------------------------------------------------
//	// RUNTIME: HOST_INIT
//	//-------------------------------------------------------------------------
//	{
//		p_Host_Init.Offset(0xC2).Patch({ 0xEB, 0x34 });                    // CAL --> NOP | Disable 'vpk/client_common.bsp' loading.
//		p_Host_Init.Offset(0x182).Patch({ 0x90, 0x90, 0x90, 0x90, 0x90 }); // CAL --> JMP | Disable UI material asset initialization.
//		p_Host_Init.Offset(0x859).Patch({ 0xE9, 0x19, 0x04, 0x00, 0x00 }); // LEA --> RET | Disable 'client.dll' library initialization.
//		p_Host_Init.Offset(0xC77).Patch({ 0xE8, 0x44, 0xCF, 0xFF, 0xFF }); // CAL --> CAL | Disable user config loading and call entitlements.rson initialization instead.
//
//		gHost_Init_1.Offset(0x564).Patch({ 0xEB });                         // JNZ --> JMP | Skip chat room and discord presence thread creation [!TODO: set global boolean instead].
//		gHost_Init_1.Offset(0x609).Patch({ 0xEB, 0x2B });                   // JE  --> JMP | Skip client.dll 'Init_PostVideo()' validation code.
//		gHost_Init_1.Offset(0x621).Patch({ 0xEB, 0x0C });                   // JNE --> JMP | Skip client.dll 'Init_PostVideo()' validation code.
//		gHost_Init_1.Offset(0x658).Patch({ 0xE9, 0x8C, 0x00, 0x00, 0x00 }); // JE  --> JMP | Skip NULL call as client is never initialized.
//		gHost_Init_1.Offset(0x6E9).Patch({ 0xE9, 0xB0, 0x00, 0x00, 0x00 }); // JNE --> JMP | Skip shader preloading as cvar can't be checked due to client being NULL.
//
//		gHost_Init_2.Offset(0x26F).Patch({ 0xE9, 0x4D, 0x05, 0x00, 0x00 }); // JNE --> JMP | client.dll systems initialization.
//	}
//
//	//-------------------------------------------------------------------------
//	// RUNTIME: HOST_SHUTDOWN
//	//-------------------------------------------------------------------------
//	{
//#if defined (GAMEDLL_S0) || defined (GAMEDLL_S1)
//		Host_Shutdown.Offset(0x1F0).FindPatternSelf("7E", CMemory::Direction::DOWN).Patch({ 0xE9, 0x01, 0x08, 0x00, 0x00 }); // JNE --> JMP | Jump over inline 'Host_ShutdownClient()' ('Host_ShutdownServer' in now inline with 'Host_Shutdown()')
//#elif defined (GAMEDLL_S2) || defined (GAMEDLL_S3)
//		Host_Shutdown.Offset(0x1F0).FindPatternSelf("7E", CMemory::Direction::DOWN).Patch({ 0xE9, 0xF9, 0x04, 0x00, 0x00 }); // JNE --> JMP | Jump over inline 'Host_ShutdownClient()' ('Host_ShutdownServer' in now inline with 'Host_Shutdown()')
//#endif // 0x700
//	}
//
//	//-------------------------------------------------------------------------
//	// RUNTIME: HOST_NEWGAME
//	//-------------------------------------------------------------------------
//	{
//		p_Host_NewGame.Offset(0x50).Patch({ 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90 }); // CAL --> NOP | Invalid CHLClient virtual call 'g_pHLClient->nullsub()'.
//		p_Host_NewGame.Offset(0x4E0).Patch({ 0x90, 0x90, 0x90, 0x90, 0x90 });                        // CAL --> NOP | Matsys 'JT_HelpWithAnything()'.
//	}
//
//	//-------------------------------------------------------------------------
//	// RUNTIME: HOST_CHANGELEVEL
//	//-------------------------------------------------------------------------
//	{
//		p_Host_ChangeLevel.Offset(0x5D).Patch({ 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90 }); // CAL --> NOP | Invalid CHLClient virtual call 'g_pHLClient->nullsub()'.
//	}
//
//	//-------------------------------------------------------------------------
//	// RUNTIME: _HOST_RUNFRAME
//	//-------------------------------------------------------------------------
//	{
//		p_Host_RunFrame.Offset(0xB85).Patch({ 0xEB, 0x6F });    // CMP --> JMP | Jump over inline '_Host_RunFrame_Client()'
//		p_Host_RunFrame_Render.Patch({ 0xC3 });                 // FUN --> RET | Extraneous function for Dedicated.
//		p_VCR_EnterPausedState.Patch({ 0xC3 });                 // FUN --> RET | Extraneous function for Dedicated.
//	}
//
//	//-------------------------------------------------------------------------
//	// RUNTIME: HOST_DISCONNECT
//	//-------------------------------------------------------------------------
//	{
//#if defined (GAMEDLL_S2) || defined (GAMEDLL_S3)
//		Host_Disconnect.Offset(0x4A).FindPatternSelf("FF 90 80", CMemory::Direction::DOWN, 300).Patch({ 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, }); // CAL --> RET | This seems to call 'CEngineVGui::GetGameUIInputContext()'.
//#endif
//	}
//
//	//-------------------------------------------------------------------------
//	// RUNTIME: RTECH_GAME
//	//-------------------------------------------------------------------------
//	{
//#if defined (GAMEDLL_S2) || defined (GAMEDLL_S3)
//		p_CPakFile_LoadPak.Offset(0x890).FindPatternSelf("75", CMemory::Direction::DOWN, 200).Patch({ 0xEB });   // JNZ --> JMP | Disable error handling for missing streaming files on the server. The server does not need streamed data from the starpak files.
//#endif
//	}
//
//	//-------------------------------------------------------------------------
//	// RUNTIME: EBISUSDK
//	//-------------------------------------------------------------------------
//	{
//		p_EbisuSDK_SetState.Offset(0x0).FindPatternSelf("0F 84", CMemory::Direction::DOWN).Patch({ 0x0F, 0x85 }); // JE  --> JNZ | Prevent EbisuSDK from initializing on the engine and server.
//	}
//
//	//-------------------------------------------------------------------------
//	// RUNTIME: FAIRFIGHT
//	//-------------------------------------------------------------------------
//	{
//		FairFight_Init.Offset(0x0).FindPatternSelf("0F 87", CMemory::Direction::DOWN, 200).Patch({ 0x0F, 0x85 }); // JA  --> JNZ | Prevent 'FairFight' anti-cheat from initializing on the server by comparing RAX against 0x0 instead. Init will crash since the plugins aren't shipped.
//	}
//
//	//-------------------------------------------------------------------------
//	// RUNTIME: PROP_STATIC
//	//-------------------------------------------------------------------------
//	{
//		// Note: At [14028F3B0 + 0x5C7] RSP seems to contain a block of pointers to data for the static prop rmdl in question. [RSP + 0x70] is a pointer to (what seems to be) shader/material data. The pointer will be NULL without a shader system.
//		p_BuildPropStaticFrustumCullMap.Offset(0x5E0).Patch({ 0x90, 0x90, 0x90, 0x90, 0x90 });       // MOV --> NOP | RSP + 0x70 is a nullptr which gets moved to R13, R13 gets used here resulting in exception 'C0000005'.
//		p_BuildPropStaticFrustumCullMap.Offset(0x5EB).Patch({ 0x90, 0x90, 0x90, 0x90, 0x90, 0x90 }); // CAL --> NOP | RAX is nullptr during virtual call resulting in exception 'C0000005'.
//	}
//
//	//-------------------------------------------------------------------------
//	// RUNTIME: GL_SCREEN
//	//-------------------------------------------------------------------------
//	{
//		SCR_BeginLoadingPlaque.Patch({ 0xC3 });                                            // FUN --> RET | Return early to prevent execution of 'SCR_BeginLoadingPlaque()'.
//	}
//
//	//-------------------------------------------------------------------------
//	// RUNTIME: CL_CLEARSTATE
//	//-------------------------------------------------------------------------
//#if defined (GAMEDLL_S2) || defined (GAMEDLL_S3)
//	{
//		p_CL_ClearState.Offset(0x0).Patch({ 0xC3 });                                       // FUN --> RET | Invalid 'CL_ClearState()' call from Host_Shutdown causing segfault.
//	}
//#endif
//	//-------------------------------------------------------------------------
//	// RUNTIME: GAME_CFG
//	//-------------------------------------------------------------------------
//	p_UpdateMaterialSystemConfig.Offset(0x0).Patch({ 0xB8, 0x00, 0x00, 0x00, 0x00, 0xC3 });// FUN --> RET | Return early to prevent the server from updating material system configurations.
//	p_UpdateCurrentVideoConfig.Offset(0x0).Patch({ 0xB8, 0x01, 0x00, 0x00, 0x00, 0xC3 });  // FUN --> RET | Return early to prevent the server from writing a videoconfig.txt file to the disk (overwriting the existing one).
//	p_HandleConfigFile.Offset(0x0).Patch({ 0xB8, 0x01, 0x00, 0x00, 0x00, 0xC3 });          // FUN --> RET | Return early to prevent the server from writing various input and ConVar config files to the disk (overwriting the existing one).
//	p_ResetPreviousGameState.Offset(0x0).Patch({ 0xC3 });                                  // FUN --> RET | Return early to prevent the server from writing a previousgamestate.txt file to the disk (overwriting the existing one).
//	p_LoadPlayerConfig.Offset(0x0).Patch({ 0xC3 });                                        // FUN --> RET | Return early to prevent the server from executing 'config_default_pc.cfg' (execPlayerConfig) and (only for >S3) running 'chat_wheel' code.
//
//	//-------------------------------------------------------------------------
//	// RUNTIME: COMMUNITIES
//	//-------------------------------------------------------------------------
//	{
//		//GetEngineClientThread.Offset(0x0).Patch({ 0xB8, 0x00, 0x00, 0x00, 0x00, 0xC3 });       // FUN --> RET | Return nullptr for mp_gamemode thread assignment during registration callback.
//	}
//
//	//-------------------------------------------------------------------------
//	// RUNTIME: MATCHMAKING
//	//-------------------------------------------------------------------------
//	{
//		MatchMaking_Frame.Patch({ 0xB8, 0x00, 0x00, 0x00, 0x00, 0xC3 });                   // FUN --> RET | Return early for 'MatchMaking_Frame()'.
//	}
//
//	{
//		CWin32Surface_initStaticData.Patch({ 0xC3 });                                      // FUN --> RET | Prevent 'CWin32Surface::initStaticData()' from being ran in CInit.
//#if !defined (GAMEDLL_S0) || !defined (GAMEDLL_S1)
//		KeyboardLayout_Init.Patch({ 0xC3 });                                               // FUN --> RET | Prevent keyboard layout initialization for IME in CInit.
//#endif
//	}
}
#endif // DEDICATED

#ifndef DEDICATED
namespace
{
// The allocator and its frame remapper read the same table. Change it before
// allocation so all three GPU buffers, SRVs and mapped capacities agree.
// Raising only a live capacity would permit out-of-bounds GPU writes.
void RUI_ExpandNativeStyleCapacity()
{
	if (CommandLine()->CheckParm("-rui_stock_style_capacity"))
	{
		Msg(eDLL_T::ENGINE, "RUI: retaining stock style capacity (startup opt-out)\n");
		return;
	}

	constexpr uintptr_t countTableRva = 0x130AA90;
	constexpr uintptr_t resourceStateRva = 0x271FC880;
	constexpr size_t resourceStateSize = 0x730;
	constexpr uint32_t expandedCapacity = 1536;
	static_assert(expandedCapacity < UINT16_MAX, "Native RUI style indices are 16-bit");
	static constexpr uint32_t originalCounts[] =
	{
		1024, 512, 256, 64, 4096, 512, 512, 2048, 64, 128, 32, 256, 128
	};

	// Exact supported S3 contract: allocator, all three table consumers, and the
	// getter defining the resource-state address/stride. Unknown builds retain
	// their budgets; table values alone are insufficient to accept these RVAs.
	static constexpr uint8_t allocatorSignature[] =
	{
		0x40, 0x55, 0x53, 0x56, 0x57, 0x41, 0x54, 0x41, 0x55, 0x41, 0x56, 0x41, 0x57,
		0x48, 0x8D, 0x6C, 0x24, 0xE1, 0x48, 0x81, 0xEC, 0x88, 0x00, 0x00, 0x00,
		0x48, 0x8D, 0x0D, 0x80, 0x6E, 0xB0, 0x23
	};
	static constexpr uint8_t allocationSignature[] =
	{
		0x43, 0x8B, 0x94, 0x37, 0x90, 0xAA, 0x30, 0x01, 0x41, 0xB9, 0x02, 0x00,
		0x00, 0x00, 0x45, 0x33, 0xC0, 0x66, 0x44, 0x89, 0x64, 0x24, 0x20, 0xB9,
		0xA0, 0x00, 0x00, 0x00, 0xE8, 0xAF, 0x7C, 0xFE, 0xFF
	};
	static constexpr uint8_t initialCapacitySignature[] =
	{
		0x41, 0x8B, 0x84, 0x3F, 0x90, 0xAA, 0x30, 0x01, 0x49, 0x83, 0xC7, 0x04,
		0x89, 0x46, 0x74, 0x44, 0x89, 0x76, 0x70, 0x44, 0x89, 0x76, 0x54
	};
	static constexpr uint8_t remapCapacitySignature[] =
	{
		0x8B, 0x8C, 0xB7, 0x90, 0xAA, 0x30, 0x01, 0x44, 0x89, 0x73, 0x70,
		0x4C, 0x8B, 0x74, 0x24, 0x50, 0x89, 0x4B, 0x74
	};
	static constexpr uint8_t contextGetterSignature[] =
	{
		0x0F, 0xB7, 0xC1, 0x48, 0x8D, 0x0D, 0x3E, 0x39, 0xDF, 0x26,
		0x48, 0x69, 0xC0, 0x88, 0x00, 0x00, 0x00, 0x48, 0x03, 0xC1, 0xC3
	};
	const uintptr_t base = g_GameDll.GetModuleBase();
	if (!base || g_GameDll.GetModuleSize() < resourceStateRva + resourceStateSize ||
		memcmp(reinterpret_cast<const void*>(base + 0x4084E0), allocatorSignature, sizeof(allocatorSignature)) ||
		memcmp(reinterpret_cast<const void*>(base + 0x408970), allocationSignature, sizeof(allocationSignature)) ||
		memcmp(reinterpret_cast<const void*>(base + 0x4089EA), initialCapacitySignature, sizeof(initialCapacitySignature)) ||
		memcmp(reinterpret_cast<const void*>(base + 0x4091F5), remapCapacitySignature, sizeof(remapCapacitySignature)) ||
		memcmp(reinterpret_cast<const void*>(base + 0x408FC0), contextGetterSignature, sizeof(contextGetterSignature)) ||
		memcmp(reinterpret_cast<const void*>(base + countTableRva), originalCounts, sizeof(originalCounts)))
	{
		Warning(eDLL_T::ENGINE, "RUI: style capacity expansion skipped; unsupported native allocation contract\n");
		return;
	}

	const uint8_t* const resourceState = reinterpret_cast<const uint8_t*>(base + resourceStateRva);
	for (size_t i = 0; i < resourceStateSize; ++i)
	{
		if (resourceState[i])
		{
			Warning(eDLL_T::ENGINE, "RUI: style capacity expansion skipped; render resources already initialized\n");
			return;
		}
	}

	uint32_t* const counts = reinterpret_cast<uint32_t*>(base + countTableRva);
	DWORD oldProtection;
	if (!VirtualProtect(counts, sizeof(*counts), PAGE_READWRITE, &oldProtection))
	{
		Warning(eDLL_T::ENGINE, "RUI: unable to prepare startup style capacity (error %lu)\n", GetLastError());
		return;
	}
	counts[0] = expandedCapacity;
	DWORD ignored;
	if (!VirtualProtect(counts, sizeof(*counts), oldProtection, &ignored))
	{
		Warning(eDLL_T::ENGINE, "RUI: unable to restore style table page protection (error %lu)\n", GetLastError());
	}
}
} // namespace
#endif // !DEDICATED

//-----------------------------------------------------------------------------
// Purpose: Install a thread-safe per-call iteration cap (256 iterations) on
//          Respawn's swept-convex GJK collision function (sub_1402DF300 in
//          r5apex_ds.exe / r5apex.exe). The original engine implementation has
//          no loop bound across its 2/3/4-simplex while(true) loops, allowing
//          floating-point simplex cycling on degenerate/nearly-coplanar hulls
//          to lock the server main thread at 100% CPU forever.
//-----------------------------------------------------------------------------
static void InstallGJKLoopGuardPatch()
{
	CMemory fn = Module_FindPattern(g_GameDll,
		"48 89 5C 24 20 55 56 57 41 54 41 55 41 56 41 57 48 8D AC 24 10 F0 FF FF B8 F0 10 00 00");
	if (!fn)
		return;

	uint8_t* base = fn.RCast<uint8_t*>();

	static const uint8_t kExpectEntry[5]    = { 0x48, 0x89, 0x5C, 0x24, 0x20 };
	static const uint8_t kExpectLoop2[6]    = { 0x0F, 0x28, 0xC5, 0x0F, 0x59, 0xC5 };
	static const uint8_t kExpectLoop3[8]    = { 0x41, 0x0F, 0x28, 0xC2, 0x41, 0x0F, 0x28, 0xD2 };
	static const uint8_t kExpectLoop4[6]    = { 0x0F, 0x28, 0xC7, 0x0F, 0x59, 0xC7 };
	static const uint8_t kExpectEpilogue[8] = { 0x4C, 0x8D, 0x9C, 0x24, 0xF0, 0x10, 0x00, 0x00 };

	if (memcmp(base + 0x000,  kExpectEntry,    sizeof(kExpectEntry))    != 0 ||
		memcmp(base + 0x1C0,  kExpectLoop2,    sizeof(kExpectLoop2))    != 0 ||
		memcmp(base + 0x442,  kExpectLoop3,    sizeof(kExpectLoop3))    != 0 ||
		memcmp(base + 0x93A,  kExpectLoop4,    sizeof(kExpectLoop4))    != 0 ||
		memcmp(base + 0x15D5, kExpectEpilogue, sizeof(kExpectEpilogue)) != 0)
	{
		return;
	}

	// Allocate an 8 KB RWX cave within +/-1.5 GB of the target function for 5-byte rel32 jumps.
	// Layout: [0x0000..0x0FFF] uint32_t iterCounts[1024], [0x1000..0x1007] uint64_t abortCount, [0x1100..] stubs
	uint8_t* cave = nullptr;
	const uintptr_t anchor = reinterpret_cast<uintptr_t>(base) & ~uintptr_t(0xFFFF);
	for (uintptr_t delta = 0x10000; delta < 0x60000000ULL && !cave; delta += 0x10000)
	{
		if (anchor > delta + 0x100000ULL)
		{
			cave = static_cast<uint8_t*>(VirtualAlloc(
				reinterpret_cast<void*>(anchor - delta), 0x2000,
				MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
			if (cave) break;
		}
		cave = static_cast<uint8_t*>(VirtualAlloc(
			reinterpret_cast<void*>(anchor + delta), 0x2000,
			MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
	}
	if (!cave)
		return;

	memset(cave, 0, 0x2000);
	uint8_t* const pIterTable  = cave + 0x0000;
	uint8_t* const pAbortCount = cave + 0x1000;
	uint8_t* const pEpilogue   = base + 0x15D5;
	uint8_t* cur               = cave + 0x1100;

	auto emitBytes = [&](const void* src, size_t n) {
		memcpy(cur, src, n);
		cur += n;
	};
	auto emitRel32 = [&](uint8_t* target) {
		const int64_t diff = reinterpret_cast<int64_t>(target) - reinterpret_cast<int64_t>(cur + 4);
		const int32_t rel = static_cast<int32_t>(diff);
		memcpy(cur, &rel, 4);
		cur += 4;
	};
	auto patchJump = [&](uint8_t* site, size_t siteLen, uint8_t* target) {
		DWORD oldProt = 0;
		VirtualProtect(site, siteLen, PAGE_EXECUTE_READWRITE, &oldProt);
		site[0] = 0xE9;
		const int64_t diff = reinterpret_cast<int64_t>(target) - reinterpret_cast<int64_t>(site + 5);
		const int32_t rel = static_cast<int32_t>(diff);
		memcpy(site + 1, &rel, 4);
		for (size_t i = 5; i < siteLen; ++i)
			site[i] = 0x90;
		VirtualProtect(site, siteLen, oldProt, &oldProt);
	};

	// Shared abort stub: lock inc qword ptr [pAbortCount]; jmp pEpilogue
	uint8_t* const abortStub = cur;
	{
		static const uint8_t kLockInc[] = { 0xF0, 0x48, 0xFF, 0x05 };
		emitBytes(kLockInc, sizeof(kLockInc));
		emitRel32(pAbortCount);
		*cur++ = 0xE9;
		emitRel32(pEpilogue);
	}

	// Entry stub: reset per-thread iteration counter to 0 (clobbers only volatile eax & r10)
	uint8_t* const entryStub = cur;
	{
		emitBytes(kExpectEntry, sizeof(kExpectEntry));
		static const uint8_t kGetSlot[] = {
			0x65, 0x8B, 0x04, 0x25, 0x48, 0x00, 0x00, 0x00, // mov eax, dword ptr gs:[48h]
			0xC1, 0xE8, 0x02,                               // shr eax, 2
			0x25, 0xFF, 0x03, 0x00, 0x00,                   // and eax, 3FFh
			0x4C, 0x8D, 0x15                                // lea r10, [rip + disp32]
		};
		emitBytes(kGetSlot, sizeof(kGetSlot));
		emitRel32(pIterTable);
		static const uint8_t kZeroSlot[] = { 0x41, 0xC7, 0x04, 0x82, 0x00, 0x00, 0x00, 0x00 }; // mov dword ptr [r10+rax*4], 0
		emitBytes(kZeroSlot, sizeof(kZeroSlot));
		*cur++ = 0xE9;
		emitRel32(base + 0x005);
	}

	// Helper to emit a register-preserving loop guard (max 256 iterations per GJK call)
	auto emitLoopGuard = [&](const uint8_t* origBytes, size_t origLen, uint8_t* resumeAddr) -> uint8_t* {
		uint8_t* const stub = cur;
		static const uint8_t kProlog[] = {
			0x50,                                           // push rax
			0x51,                                           // push rcx
			0x65, 0x8B, 0x04, 0x25, 0x48, 0x00, 0x00, 0x00, // mov eax, dword ptr gs:[48h]
			0xC1, 0xE8, 0x02,                               // shr eax, 2
			0x25, 0xFF, 0x03, 0x00, 0x00,                   // and eax, 3FFh
			0x48, 0x8D, 0x0D                                // lea rcx, [rip + disp32]
		};
		emitBytes(kProlog, sizeof(kProlog));
		emitRel32(pIterTable);
		static const uint8_t kIncCmpPop[] = {
			0xFF, 0x04, 0x81,                               // inc dword ptr [rcx+rax*4]
			0x81, 0x3C, 0x81, 0x00, 0x01, 0x00, 0x00,       // cmp dword ptr [rcx+rax*4], 256
			0x59,                                           // pop rcx (preserves EFLAGS)
			0x58,                                           // pop rax (preserves EFLAGS)
			0x0F, 0x87                                      // ja abortStub
		};
		emitBytes(kIncCmpPop, sizeof(kIncCmpPop));
		emitRel32(abortStub);
		emitBytes(origBytes, origLen);
		*cur++ = 0xE9;
		emitRel32(resumeAddr);
		return stub;
	};

	uint8_t* const loop2Stub = emitLoopGuard(kExpectLoop2, sizeof(kExpectLoop2), base + 0x1C0 + sizeof(kExpectLoop2));
	uint8_t* const loop3Stub = emitLoopGuard(kExpectLoop3, sizeof(kExpectLoop3), base + 0x442 + sizeof(kExpectLoop3));
	uint8_t* const loop4Stub = emitLoopGuard(kExpectLoop4, sizeof(kExpectLoop4), base + 0x93A + sizeof(kExpectLoop4));

	FlushInstructionCache(GetCurrentProcess(), cave, 0x2000);

	patchJump(base + 0x000, sizeof(kExpectEntry), entryStub);
	patchJump(base + 0x1C0, sizeof(kExpectLoop2), loop2Stub);
	patchJump(base + 0x442, sizeof(kExpectLoop3), loop3Stub);
	patchJump(base + 0x93A, sizeof(kExpectLoop4), loop4Stub);

	FlushInstructionCache(GetCurrentProcess(), base, 0x1600);
}

void RuntimePtc_Init() /* .TEXT */
{
#ifndef DEDICATED
	RUI_ExpandNativeStyleCapacity();
	p_WASAPI_GetAudioDevice.Offset(0x410).FindPatternSelf("FF 15 ?? ?? 01 00", CMemory::Direction::DOWN, 100).Patch({ 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0xEB }); // CAL --> NOP | Disable debugger check when miles searches for audio device to allow attaching the debugger to the game upon launch.
#endif
#ifndef CLIENT_DLL
	// Unlock CClient::UpdateUserSettings hardcoded 100 Hz (0x64) snapshot update rate cap
	// to 128 Hz (0x80) so 120 Hz servers send full-rate snapshots instead of clamping at 100 Hz.
	if (CMemory updateRateCap = Module_FindPattern(g_GameDll, "8B 50 6C B8 64 00 00 00 85 D2 7E 0D 3B CA"))
	{
		updateRateCap.Offset(0x4).Patch({ 0x80, 0x00, 0x00, 0x00 });
	}
#endif // !CLIENT_DLL
	InstallGJKLoopGuardPatch();
	CMemory(v_SQVM_CompileError).Offset(0x0).FindPatternSelf("41 B0 01", CMemory::Direction::DOWN, 400).Patch({ 0x41, 0xB0, 0x00 });        // MOV --> MOV | Set script error level to 0 (not severe): 'mov r8b, 0'.
}
