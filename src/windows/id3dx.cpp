#include "core/stdafx.h"
#ifndef DEDICATED // This file should not be compiled for DEDICATED!
//------------------------------
#define STB_IMAGE_IMPLEMENTATION
#include <dxgi1_5.h>
#include "tier0/threadtools.h"
#include "tier0/commandline.h"
#include "tier1/cvar.h"
#include "windows/id3dx.h"
#include "windows/input.h"
#include "geforce/reflex.h"
#include "gameui/IConsole.h"
#include "gameui/IBrowser.h"
#include "gameui/IParticleOverlay.h"
#include "gameui/IStreamOverlay.h"
#include "gameui/IRUIDebugger.h"
#include "gameui/imgui_system.h"
#include "engine/framelimit.h"
#include "engine/sys_mainwind.h"
#include "inputsystem/inputsystem.h"
#include "materialsystem/cmaterialsystem.h"
#include "public/bitmap/stb_image.h"
#include "public/rendersystem/schema/texture.g.h"
#include "networksystem/hostmigration.h"

/**********************************************************************************
-----------------------------------------------------------------------------------
File   : id3dx.cpp
Date   : 15:06:2021
Author : Kawe Mazidjatari
Purpose: Microsoft DirectX 11 'IDXGISwapChain::Present' hook implementation
-----------------------------------------------------------------------------------
History:
- 15:06:2021 | 14:56 : Created by Kawe Mazidjatari
- 17:06:2021 | 13:12 : Destroy / release objects with 'GetResizeBuffers' callback

**********************************************************************************/

///////////////////////////////////////////////////////////////////////////////////
typedef BOOL(WINAPI* IPostMessageA)(HWND hWnd, UINT Msg, WPARAM wParam, LPARAM lParam);
typedef BOOL(WINAPI* IPostMessageW)(HWND hWnd, UINT Msg, WPARAM wParam, LPARAM lParam);

///////////////////////////////////////////////////////////////////////////////////
static IDXGIResizeBuffers       s_fnResizeBuffers    = NULL;
static IDXGISwapChainPresent    s_fnSwapChainPresent = NULL;

typedef void(*R_CreateSwapChain_t)(HWND hwnd, void* pDisplayDesc);
typedef HRESULT(__stdcall* IDXGIFactoryCreateSwapChain_t)(IDXGIFactory* pFactory, IUnknown* pDevice, DXGI_SWAP_CHAIN_DESC* pDesc, IDXGISwapChain** ppSwapChain);
typedef uint64_t(*DownsampleBind_t)(uint64_t rcx, uint64_t rdx, uint64_t r8, uint64_t* r9);

static R_CreateSwapChain_t          v_R_CreateSwapChain      = nullptr;
static DownsampleBind_t             v_Downsample_Bind        = nullptr;
static IDXGIFactory**               g_ppDXGIFactory          = nullptr;
static ID3D11ShaderResourceView**   g_ppPsSrvSlot0           = nullptr;
static IDXGIFactoryCreateSwapChain_t s_fnDXGICreateSwapChain = nullptr;
static IDXGIResizeBuffers           s_fnEarlyResizeBuffers   = nullptr;
static bool                         s_bFlipModelActive       = false;
static bool                         s_bAllowTearingActive    = false;
static bool                         s_bIsExclusiveFullscreen = false;

// Under DXGI_SWAP_EFFECT_FLIP_DISCARD, the swapchain backbuffer must use R8G8B8A8_UNORM (0x1C).
// D3D11 allows an _SRGB RTV on a flip backbuffer, but forbids an _SRGB SRV (E_INVALIDARG),
// which leaves the engine's backbuffer SRV (g_14d3f7f40) null and turns RUI frosted-glass
// backdrop-blur panels solid black. Mirror the backbuffer into a TYPELESS texture with a true
// R8G8B8A8_UNORM_SRGB SRV right when Downsample::CShader binds the backbuffer SRV.
static ID3D11Texture2D*             s_pFlipCopyTex           = nullptr;
static ID3D11ShaderResourceView*    s_pFlipCopySRV           = nullptr;
static UINT                         s_uFlipCopyWidth         = 0;
static UINT                         s_uFlipCopyHeight        = 0;

static void ReleaseFlipBackBufferSrgbCopy()
{
	if (s_pFlipCopySRV)
	{
		s_pFlipCopySRV->Release();
		s_pFlipCopySRV = nullptr;
	}
	if (s_pFlipCopyTex)
	{
		s_pFlipCopyTex->Release();
		s_pFlipCopyTex = nullptr;
	}
	s_uFlipCopyWidth = 0;
	s_uFlipCopyHeight = 0;
}

static ID3D11ShaderResourceView* CaptureFlipBackBufferSrgbSRV()
{
	if (!g_ppSwapChain || !*g_ppSwapChain || !g_ppGameDevice || !*g_ppGameDevice || !g_ppImmediateContext || !*g_ppImmediateContext)
		return nullptr;

	ID3D11Texture2D* pBackBuffer = nullptr;
	if (FAILED((*g_ppSwapChain)->GetBuffer(0, __uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&pBackBuffer))) || !pBackBuffer)
		return nullptr;

	D3D11_TEXTURE2D_DESC bbDesc{};
	pBackBuffer->GetDesc(&bbDesc);

	if (!s_pFlipCopyTex || !s_pFlipCopySRV ||
		bbDesc.Width != s_uFlipCopyWidth || bbDesc.Height != s_uFlipCopyHeight)
	{
		ReleaseFlipBackBufferSrgbCopy();

		D3D11_TEXTURE2D_DESC texDesc{};
		texDesc.Width = bbDesc.Width;
		texDesc.Height = bbDesc.Height;
		texDesc.MipLevels = 1;
		texDesc.ArraySize = 1;
		texDesc.Format = DXGI_FORMAT_R8G8B8A8_TYPELESS;
		texDesc.SampleDesc = bbDesc.SampleDesc;
		texDesc.Usage = D3D11_USAGE_DEFAULT;
		texDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE;

		if (SUCCEEDED((*g_ppGameDevice)->CreateTexture2D(&texDesc, nullptr, &s_pFlipCopyTex)) && s_pFlipCopyTex)
		{
			D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc{};
			srvDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
			srvDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
			srvDesc.Texture2D.MostDetailedMip = 0;
			srvDesc.Texture2D.MipLevels = 1;

			if (SUCCEEDED((*g_ppGameDevice)->CreateShaderResourceView(s_pFlipCopyTex, &srvDesc, &s_pFlipCopySRV)) && s_pFlipCopySRV)
			{
				s_uFlipCopyWidth = bbDesc.Width;
				s_uFlipCopyHeight = bbDesc.Height;
			}
			else
			{
				ReleaseFlipBackBufferSrgbCopy();
			}
		}
	}

	if (s_pFlipCopyTex && s_pFlipCopySRV)
		(*g_ppImmediateContext)->CopyResource(s_pFlipCopyTex, pBackBuffer);

	pBackBuffer->Release();
	return s_pFlipCopySRV;
}

static uint64_t Hk_Downsample_Bind(uint64_t rcx, uint64_t rdx, uint64_t r8, uint64_t* r9)
{
	const uint64_t ret = v_Downsample_Bind(rcx, rdx, r8, r9);
	if (s_bFlipModelActive && r9 && (r9[1] & 1) != 0 && g_ppPsSrvSlot0 && *g_ppPsSrvSlot0 == nullptr)
	{
		if (ID3D11ShaderResourceView* pSrv = CaptureFlipBackBufferSrgbSRV())
			*g_ppPsSrvSlot0 = pSrv;
	}
	return ret;
}

static ConVar cl_opt_dxgi_flip_model("cl_opt_dxgi_flip_model", "1", FCVAR_RELEASE,
	"Upgrade SwapChain to DXGI_SWAP_EFFECT_FLIP_DISCARD + ALLOW_TEARING for lower latency and higher FPS in windowed/borderless mode.");

static inline void NormalizeFlipResizeArgs(UINT& nBufferCount, DXGI_FORMAT& dxFormat, UINT& nSwapChainFlags)
{
	if (!s_bFlipModelActive)
		return;

	if (dxFormat == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB)
		dxFormat = DXGI_FORMAT_R8G8B8A8_UNORM;
	if (nBufferCount == 1)
		nBufferCount = 2;
	if (s_bAllowTearingActive)
		nSwapChainFlags |= DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING;
}

static inline void RefreshFullscreenState(IDXGISwapChain* pSwapChain)
{
	if (!pSwapChain)
		return;

	BOOL bFS = FALSE;
	IDXGIOutput* pOut = nullptr;
	if (SUCCEEDED(pSwapChain->GetFullscreenState(&bFS, &pOut)))
	{
		s_bIsExclusiveFullscreen = (bFS != FALSE);
		if (pOut)
			pOut->Release();
	}
}

static HRESULT __stdcall EarlyResizeBuffers(IDXGISwapChain* pSwapChain, UINT nBufferCount, UINT nWidth, UINT nHeight, DXGI_FORMAT dxFormat, UINT nSwapChainFlags)
{
	ReleaseFlipBackBufferSrgbCopy();
	NormalizeFlipResizeArgs(nBufferCount, dxFormat, nSwapChainFlags);
	const HRESULT hr = s_fnEarlyResizeBuffers(pSwapChain, nBufferCount, nWidth, nHeight, dxFormat, nSwapChainFlags);
	RefreshFullscreenState(pSwapChain);
	return hr;
}

static HRESULT __stdcall Hk_DXGI_CreateSwapChain(IDXGIFactory* pFactory, IUnknown* pDevice, DXGI_SWAP_CHAIN_DESC* pDesc, IDXGISwapChain** ppSwapChain)
{
	s_bFlipModelActive = false;
	s_bAllowTearingActive = false;
	s_bIsExclusiveFullscreen = false;

	if (pDesc && pDesc->SampleDesc.Count <= 1)
	{
		BOOL allowTearing = FALSE;
		IDXGIFactory5* pFactory5 = nullptr;
		if (pFactory && SUCCEEDED(pFactory->QueryInterface(__uuidof(IDXGIFactory5), reinterpret_cast<void**>(&pFactory5))) && pFactory5)
		{
			if (FAILED(pFactory5->CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING, &allowTearing, sizeof(allowTearing))))
				allowTearing = FALSE;
			pFactory5->Release();
		}

		DXGI_SWAP_CHAIN_DESC flipDesc = *pDesc;
		if (flipDesc.BufferDesc.Format == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB)
			flipDesc.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
		if (flipDesc.BufferCount < 2)
			flipDesc.BufferCount = 2;
		flipDesc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
		if (allowTearing)
			flipDesc.Flags |= DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING;

		const HRESULT hrFlip = s_fnDXGICreateSwapChain(pFactory, pDevice, &flipDesc, ppSwapChain);
		if (SUCCEEDED(hrFlip) && ppSwapChain && *ppSwapChain)
		{
			s_bFlipModelActive = true;
			s_bAllowTearingActive = (allowTearing != FALSE);

			// Also intercept ResizeBuffers during R_CreateSwapChain's exclusive-fullscreen init
			// before DirectX_Init() installs the permanent ResizeBuffers hook.
			if (!s_fnEarlyResizeBuffers)
			{
				DWORD_PTR* pVtbl = *reinterpret_cast<DWORD_PTR**>(*ppSwapChain);
				s_fnEarlyResizeBuffers = reinterpret_cast<IDXGIResizeBuffers>(
					pVtbl[static_cast<int>(DXGISwapChainVTbl::ResizeBuffers)]);
				DetourTransactionBegin();
				DetourUpdateThread(GetCurrentThread());
				DetourAttach(&(LPVOID&)s_fnEarlyResizeBuffers, (PBYTE)EarlyResizeBuffers);
				if (DetourTransactionCommit() != NO_ERROR)
					s_fnEarlyResizeBuffers = nullptr;
			}

			Msg(eDLL_T::MS, "DXGI Flip Model enabled: FLIP_DISCARD (buffers=%u, tearing=%s)\n",
				flipDesc.BufferCount, s_bAllowTearingActive ? "ON" : "OFF");
			return hrFlip;
		}
	}

	return s_fnDXGICreateSwapChain(pFactory, pDevice, pDesc, ppSwapChain);
}

static void Hk_R_CreateSwapChain(HWND hwnd, void* pDisplayDesc)
{
	const bool wantFlip = cl_opt_dxgi_flip_model.GetBool() &&
		!CommandLine()->CheckParm("-noflipmodel") &&
		g_ppDXGIFactory && *g_ppDXGIFactory;

	if (!wantFlip)
	{
		v_R_CreateSwapChain(hwnd, pDisplayDesc);
		return;
	}

	DWORD_PTR* pFactoryVtbl = *reinterpret_cast<DWORD_PTR**>(*g_ppDXGIFactory);
	s_fnDXGICreateSwapChain = reinterpret_cast<IDXGIFactoryCreateSwapChain_t>(pFactoryVtbl[10]);

	DetourTransactionBegin();
	DetourUpdateThread(GetCurrentThread());
	DetourAttach(&(LPVOID&)s_fnDXGICreateSwapChain, (PBYTE)Hk_DXGI_CreateSwapChain);
	const bool attached = (DetourTransactionCommit() == NO_ERROR);

	v_R_CreateSwapChain(hwnd, pDisplayDesc);

	if (s_fnEarlyResizeBuffers)
	{
		DetourTransactionBegin();
		DetourUpdateThread(GetCurrentThread());
		DetourDetach(&(LPVOID&)s_fnEarlyResizeBuffers, (PBYTE)EarlyResizeBuffers);
		DetourTransactionCommit();
		s_fnEarlyResizeBuffers = nullptr;
	}

	if (attached && s_fnDXGICreateSwapChain)
	{
		DetourTransactionBegin();
		DetourUpdateThread(GetCurrentThread());
		DetourDetach(&(LPVOID&)s_fnDXGICreateSwapChain, (PBYTE)Hk_DXGI_CreateSwapChain);
		DetourTransactionCommit();
		s_fnDXGICreateSwapChain = nullptr;
	}

	if (g_ppSwapChain && *g_ppSwapChain)
		RefreshFullscreenState(*g_ppSwapChain);
}

///////////////////////////////////////////////////////////////////////////////////
static CFrameLimit s_FrameLimiter;

// 2-slot GPU-local backbuffer capture used to hold the last live 3D in-game frame
// on screen while zero-reload host migration reconnects / hot-boots (eliminating
// the black screen when V_RenderView stops rendering the world). Accessed solely
// on the D3D11 render thread.
static ID3D11Texture2D* s_pMigrationFrozenTex[2] = { nullptr, nullptr };
static D3D11_TEXTURE2D_DESC s_MigrationFrozenDesc{};
static int s_nMigrationCaptureCount = 0;
static int s_nMigrationWriteSlot = 0;
static int s_nMigrationDisplaySlot = -1;
static bool s_bWasMigratingRT = false;
static ULONGLONG s_uLastMigrationCaptureMs = 0;

void HostMigration_ReleaseFrozenFrames()
{
	for (int i = 0; i < 2; ++i)
	{
		if (s_pMigrationFrozenTex[i])
		{
			s_pMigrationFrozenTex[i]->Release();
			s_pMigrationFrozenTex[i] = nullptr;
		}
	}
	s_MigrationFrozenDesc = {};
	s_nMigrationCaptureCount = 0;
	s_nMigrationWriteSlot = 0;
	s_nMigrationDisplaySlot = -1;
	s_bWasMigratingRT = false;
}

void HostMigration_RenderThreadFrozenFrame()
{
	if (!g_ppSwapChain || !*g_ppSwapChain || !g_ppGameDevice || !*g_ppGameDevice || !g_ppImmediateContext || !*g_ppImmediateContext)
		return;

	const bool migrating = g_HostMigration.IsMigrating();
	const bool canCapture = g_HostMigration.IsClientInActiveMatchForCapture();

	if (migrating)
	{
		if (!s_bWasMigratingRT)
		{
			s_bWasMigratingRT = true;
			// Prefer the previous ring-buffer slot (150-300ms older) when we have >=2
			// captures so a disconnect-frame black clear right as the socket closed can
			// never overwrite our frozen 3D frame.
			if (s_nMigrationCaptureCount >= 2)
				s_nMigrationDisplaySlot = s_nMigrationWriteSlot;
			else if (s_nMigrationCaptureCount == 1)
				s_nMigrationDisplaySlot = 1 - s_nMigrationWriteSlot;
			else
				s_nMigrationDisplaySlot = -1;
		}

		if (s_nMigrationDisplaySlot >= 0 && s_nMigrationDisplaySlot < 2 && s_pMigrationFrozenTex[s_nMigrationDisplaySlot])
		{
			ID3D11Texture2D* pBackBuffer = nullptr;
			if (SUCCEEDED((*g_ppSwapChain)->GetBuffer(0, __uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&pBackBuffer))) && pBackBuffer)
			{
				D3D11_TEXTURE2D_DESC bbDesc{};
				pBackBuffer->GetDesc(&bbDesc);
				if (bbDesc.Width == s_MigrationFrozenDesc.Width &&
					bbDesc.Height == s_MigrationFrozenDesc.Height &&
					bbDesc.Format == s_MigrationFrozenDesc.Format &&
					bbDesc.SampleDesc.Count == s_MigrationFrozenDesc.SampleDesc.Count)
				{
					(*g_ppImmediateContext)->CopyResource(pBackBuffer, s_pMigrationFrozenTex[s_nMigrationDisplaySlot]);
				}
				pBackBuffer->Release();
			}
		}
		return;
	}

	s_bWasMigratingRT = false;
	s_nMigrationDisplaySlot = -1;

	if (!canCapture)
	{
		// Free VRAM when not in a live match (lobby / main menu).
		if (s_pMigrationFrozenTex[0] || s_pMigrationFrozenTex[1])
			HostMigration_ReleaseFrozenFrames();
		return;
	}

	const ULONGLONG nowMs = GetTickCount64();
	if (s_nMigrationCaptureCount > 0 && (nowMs - s_uLastMigrationCaptureMs) < 350)
		return;

	ID3D11Texture2D* pBackBuffer = nullptr;
	if (FAILED((*g_ppSwapChain)->GetBuffer(0, __uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&pBackBuffer))) || !pBackBuffer)
		return;

	D3D11_TEXTURE2D_DESC bbDesc{};
	pBackBuffer->GetDesc(&bbDesc);

	const bool needRecreate =
		!s_pMigrationFrozenTex[0] || !s_pMigrationFrozenTex[1] ||
		bbDesc.Width != s_MigrationFrozenDesc.Width ||
		bbDesc.Height != s_MigrationFrozenDesc.Height ||
		bbDesc.Format != s_MigrationFrozenDesc.Format ||
		bbDesc.SampleDesc.Count != s_MigrationFrozenDesc.SampleDesc.Count;

	if (needRecreate)
	{
		HostMigration_ReleaseFrozenFrames();

		D3D11_TEXTURE2D_DESC copyDesc = bbDesc;
		copyDesc.Usage = D3D11_USAGE_DEFAULT;
		copyDesc.BindFlags = 0;
		copyDesc.CPUAccessFlags = 0;
		copyDesc.MiscFlags = 0;

		bool ok = true;
		for (int i = 0; i < 2; ++i)
		{
			if (FAILED((*g_ppGameDevice)->CreateTexture2D(&copyDesc, nullptr, &s_pMigrationFrozenTex[i])) || !s_pMigrationFrozenTex[i])
			{
				ok = false;
				break;
			}
		}

		if (ok)
		{
			s_MigrationFrozenDesc = bbDesc;
		}
		else
		{
			HostMigration_ReleaseFrozenFrames();
			pBackBuffer->Release();
			return;
		}
	}

	(*g_ppImmediateContext)->CopyResource(s_pMigrationFrozenTex[s_nMigrationWriteSlot], pBackBuffer);
	pBackBuffer->Release();

	s_nMigrationWriteSlot = 1 - s_nMigrationWriteSlot;
	if (s_nMigrationCaptureCount < 2)
		s_nMigrationCaptureCount++;
	s_uLastMigrationCaptureMs = nowMs;
}

//#################################################################################
// WINDOW PROCEDURE
//#################################################################################

LRESULT CALLBACK DXGIMsgProc(HWND hWnd, UINT uMsg, WPARAM wParam, LPARAM lParam)
{
	return DefWindowProc(hWnd, uMsg, wParam, lParam);
}

//#################################################################################
// IDXGI
//#################################################################################

static ConVar fps_max_rt("fps_max_rt", "0", FCVAR_RELEASE | FCVAR_MATERIAL_SYSTEM_THREAD, "Frame rate limiter within the render thread. -1 indicates the use of desktop refresh. 0 is disabled.", true, -1.f, true, 1000.f);
static ConVar fps_max_rt_tolerance("fps_max_rt_tolerance", "0.25", FCVAR_RELEASE | FCVAR_MATERIAL_SYSTEM_THREAD, "Maximum amount of frame time before frame limiter restarts.", true, 0.f, false, 0.f);
static ConVar fps_max_rt_sleep_threshold("fps_max_rt_sleep_threshold", "0.016666667", FCVAR_RELEASE | FCVAR_MATERIAL_SYSTEM_THREAD, "Frame limiter starts to sleep when frame time exceeds this threshold.", true, 0.f, false, 0.f);

HRESULT __stdcall Present(IDXGISwapChain* pSwapChain, UINT nSyncInterval, UINT nFlags)
{
	if (nFlags & DXGI_PRESENT_TEST)
		return s_fnSwapChainPresent(pSwapChain, nSyncInterval, nFlags);

	float targetFps = fps_max_rt.GetFloat();

	if (targetFps > 0.0f)
	{
		const float globalFps = fps_max->GetFloat();

		// Make sure the global fps limiter is 'unlimited'
		// before we let the rt frame limiter cap it to
		// the desktop's refresh rate; not adhering to
		// this will result in a major performance drop.
		if (globalFps == 0.0f && targetFps == -1)
			targetFps = g_pGame->GetTVRefreshRate();

		if (targetFps > 0.0f)
		{
			const float sleepThreshold = fps_max_rt_sleep_threshold.GetFloat();
			const float maxTolerance = fps_max_rt_tolerance.GetFloat();

			s_FrameLimiter.Run(targetFps, sleepThreshold, maxTolerance);
		}
	}

	///////////////////////////////////////////////////////////////////////////////
	// NOTE: -1 since we need to sync this with its corresponding frame, g_FrameNum
	// gets incremented in CMaterialSystem::SwapBuffers, which is after the markers
	// for simulation start/end and render submit start. The render thread (here)
	// continues after to finish the frame.
	const NvU64 frameID = (NvU64)MaterialSystem()->GetCurrentFrameCount() - 1;
	GeForce_SetLatencyMarker(D3D11Device(), RENDERSUBMIT_END, frameID);

	GeForce_SetLatencyMarker(D3D11Device(), PRESENT_START, frameID);
	UINT presentFlags = nFlags;
	if (s_bFlipModelActive && s_bAllowTearingActive && nSyncInterval == 0 && !s_bIsExclusiveFullscreen)
		presentFlags |= DXGI_PRESENT_ALLOW_TEARING;

	// DXGI_SWAP_EFFECT_FLIP_DISCARD unbinds all OM render targets inside Present() (unlike legacy
	// BitBlt DISCARD). Snapshot the bound RTVs/DSV before Present and re-bind them right after so
	// the engine's D3D11 state cache stays valid on 2D-only frames (main menu & load screens).
	ID3D11RenderTargetView* savedRTVs[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT] = {};
	ID3D11DepthStencilView* savedDSV = nullptr;
	ID3D11DeviceContext* pCtx = (s_bFlipModelActive && g_ppImmediateContext) ? *g_ppImmediateContext : nullptr;
	if (pCtx)
		pCtx->OMGetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, savedRTVs, &savedDSV);

	HRESULT result = s_fnSwapChainPresent(pSwapChain, nSyncInterval, presentFlags);
	if (result == DXGI_ERROR_INVALID_CALL && (presentFlags & DXGI_PRESENT_ALLOW_TEARING))
	{
		RefreshFullscreenState(pSwapChain);
		result = s_fnSwapChainPresent(pSwapChain, nSyncInterval, nFlags);
	}

	if (pCtx)
	{
		pCtx->OMSetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, savedRTVs, savedDSV);
		for (UINT i = 0; i < D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT; ++i)
		{
			if (savedRTVs[i])
				savedRTVs[i]->Release();
		}
		if (savedDSV)
			savedDSV->Release();
	}
	GeForce_SetLatencyMarker(D3D11Device(), PRESENT_END, frameID);

	return result;
}

HRESULT __stdcall ResizeBuffers(IDXGISwapChain* pSwapChain, UINT nBufferCount, UINT nWidth, UINT nHeight, DXGI_FORMAT dxFormat, UINT nSwapChainFlags)
{
	///////////////////////////////////////////////////////////////////////////////
	ReleaseFlipBackBufferSrgbCopy();
	HostMigration_ReleaseFrozenFrames();
	g_pGame->SetWindowSize(nWidth, nHeight);
	NormalizeFlipResizeArgs(nBufferCount, dxFormat, nSwapChainFlags);
	const HRESULT hr = s_fnResizeBuffers(pSwapChain, nBufferCount, nWidth, nHeight, dxFormat, nSwapChainFlags);
	RefreshFullscreenState(pSwapChain);
	return hr;
}

//#################################################################################
// INTERNALS
//#################################################################################

#pragma warning( push )
// Disable stack warning, tells us to move more data to the heap instead. Not really possible with 'initialData' here. Since its parallel processed.
// Also disable 6378, complains that there is no control path where it would use 'nullptr', if that happens 'Error' will be called though.
#pragma warning( disable : 6262 6387)
void(*v_CreateTextureResource)(TextureAsset_s*, INT_PTR);
constexpr uint32_t ALIGNMENT_SIZE = 15; // Creates 2D texture and shader resource from textureHeader and imageData.
void CreateTextureResource(TextureAsset_s* textureHeader, INT_PTR imageData)
{
	if (textureHeader->depth && !textureHeader->height) // Return never gets hit. Maybe its some debug check?
		return;

	i64 initialData[4096]{};
	textureHeader->textureMipLevels = textureHeader->permanentMipLevels;

	const int totalStreamedMips = textureHeader->optStreamedMipLevels + textureHeader->streamedMipLevels;
	int mipLevel = textureHeader->permanentMipLevels + totalStreamedMips;
	if (mipLevel != totalStreamedMips)
	{
		do
		{
			--mipLevel;
			if (textureHeader->arraySize)
			{
				int mipWidth = 0;
				if (textureHeader->width >> mipLevel > 1)
					mipWidth = (textureHeader->width >> mipLevel) - 1;

				int mipHeight = 0;
				if (textureHeader->height >> mipLevel > 1)
					mipHeight = (textureHeader->height >> mipLevel) - 1;

				const TextureBytesPerPixel_s& perPixel = s_pBytesPerPixel[textureHeader->imageFormat];

				const u8 x = perPixel.x;
				const u8 y = perPixel.y;

				const u32 bppWidth = (y + mipWidth) >> (y >> 1);
				const u32 bppHeight = (y + mipHeight) >> (y >> 1);
				const u32 sliceWidth = x * (y >> (y >> 1));

				const u32 rowPitch = sliceWidth * bppWidth;
				const u32 slicePitch = x * bppWidth * bppHeight;

				u32 subResourceEntry = mipLevel;
				for (int i = 0; i < textureHeader->arraySize; i++)
				{
					const u32 offsetCurrentResourceData = subResourceEntry << 4u;

					*(s64*)((u8*)initialData + offsetCurrentResourceData) = imageData;
					*(u32*)((u8*)&initialData[1] + offsetCurrentResourceData) = rowPitch;
					*(u32*)((u8*)&initialData[1] + offsetCurrentResourceData + 4) = slicePitch;

					imageData += (slicePitch + ALIGNMENT_SIZE) & ~ALIGNMENT_SIZE;
					subResourceEntry += textureHeader->permanentMipLevels;
				}
			}
		} while (mipLevel != totalStreamedMips);
	}

	const DXGI_FORMAT dxgiFormat = g_TxtrAssetToDxgiFormat[textureHeader->imageFormat]; // Get dxgi format

	D3D11_TEXTURE2D_DESC textureDesc{};
	textureDesc.Width = textureHeader->width >> mipLevel;
	textureDesc.Height = textureHeader->height >> mipLevel;
	textureDesc.MipLevels = textureHeader->permanentMipLevels;
	textureDesc.ArraySize = textureHeader->arraySize;
	textureDesc.Format = dxgiFormat;
	textureDesc.SampleDesc.Count = 1;
	textureDesc.SampleDesc.Quality = 0;
	textureDesc.Usage = textureHeader->usageFlags != 2 ? D3D11_USAGE_IMMUTABLE : D3D11_USAGE_DEFAULT;
	textureDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
	textureDesc.MiscFlags = 2 * (textureHeader->layerCount & 2);

	const u32 offsetStartResourceData = mipLevel << 4u;
	const D3D11_SUBRESOURCE_DATA* subResData = (D3D11_SUBRESOURCE_DATA*)((uint8_t*)initialData + offsetStartResourceData);

	const HRESULT createTextureRes = D3D11Device()->CreateTexture2D(&textureDesc, subResData, &textureHeader->pInputTexture);
	if (createTextureRes < S_OK)
		Error(eDLL_T::RTECH, EXIT_FAILURE, "Couldn't create texture \"%s\" (%llX): error code = %08x\n",
			textureHeader->debugName, textureHeader->assetGuid, createTextureRes);

	D3D11_SHADER_RESOURCE_VIEW_DESC shaderResource{};
	shaderResource.Format = dxgiFormat;
	shaderResource.Texture2D.MipLevels = textureHeader->textureMipLevels;

	const u8 arraySize = textureHeader->arraySize;

	if (arraySize > 1) // Do we have a texture array?
	{
		const bool isCubeMap = (textureHeader->layerCount & 2);

		if (!isCubeMap)
		{
			shaderResource.ViewDimension = D3D_SRV_DIMENSION_TEXTURE2DARRAY;
			shaderResource.Texture2DArray.FirstArraySlice = 0;
			shaderResource.Texture2DArray.ArraySize = arraySize;
		}
		else
		{
			// Cube textures have 6 faces to form the cube; one texture per
			// cube face. If we have more, we have a cube map array.
			if (arraySize == 6)
				shaderResource.ViewDimension = D3D_SRV_DIMENSION_TEXTURECUBE;
			else
			{
				// Must have a multiple of 6 textures per cube in the array,
				// else we have one or more cubes with missing faces.
				Assert(arraySize % 6 == 0);

				shaderResource.ViewDimension = D3D_SRV_DIMENSION_TEXTURECUBEARRAY;
				shaderResource.Texture2DArray.FirstArraySlice = 0;
				shaderResource.Texture2DArray.ArraySize = arraySize / 6;
			}
		}
	}
	else
	{
		shaderResource.ViewDimension = D3D_SRV_DIMENSION_TEXTURE2D;
	}

	const HRESULT createShaderResourceRes = D3D11Device()->CreateShaderResourceView(textureHeader->pInputTexture, &shaderResource, &textureHeader->pShaderResourceView);
	if (createShaderResourceRes < S_OK)
		Error(eDLL_T::RTECH, EXIT_FAILURE, "Couldn't create shader resource view for texture \"%s\" (%llX): error code = %08x\n", 
			textureHeader->debugName, textureHeader->assetGuid, createShaderResourceRes);
}
#pragma warning( pop )

bool LoadTextureBuffer(unsigned char* buffer, int len, ID3D11ShaderResourceView** out_srv, int* out_width, int* out_height)
{
	// Load PNG buffer to a raw RGBA buffer
	int nImageWidth = 0;
	int nImageHeight = 0;
	unsigned char* pImageData = stbi_load_from_memory(buffer, len, &nImageWidth, &nImageHeight, NULL, 4);

	if (!pImageData)
	{
		assert(pImageData);
		return false;
	}

	///////////////////////////////////////////////////////////////////////////////
	ID3D11Texture2D* pTexture = nullptr;
	D3D11_TEXTURE2D_DESC            desc;
	D3D11_SUBRESOURCE_DATA          subResource;
	D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc;

	///////////////////////////////////////////////////////////////////////////////
	ZeroMemory(&desc, sizeof(desc));
	desc.Width = nImageWidth;
	desc.Height = nImageHeight;
	desc.MipLevels = 1;
	desc.ArraySize = 1;
	desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
	desc.SampleDesc.Count = 1;
	desc.Usage = D3D11_USAGE_DEFAULT;
	desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
	desc.CPUAccessFlags = 0;

	///////////////////////////////////////////////////////////////////////////////
	subResource.pSysMem = pImageData;
	subResource.SysMemPitch = desc.Width * 4;
	subResource.SysMemSlicePitch = 0;
	D3D11Device()->CreateTexture2D(&desc, &subResource, &pTexture);

	// Create texture view
	ZeroMemory(&srvDesc, sizeof(srvDesc));
	srvDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
	srvDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
	srvDesc.Texture2D.MipLevels = desc.MipLevels;
	srvDesc.Texture2D.MostDetailedMip = 0;

	if (pTexture)
	{
		D3D11Device()->CreateShaderResourceView(pTexture, &srvDesc, out_srv);
		pTexture->Release();
	}

	*out_width = nImageWidth;
	*out_height = nImageHeight;
	stbi_image_free(pImageData);

	return true;
}

void ResetInput()
{
	// Enables the input system when no imgui surface is drawn.
	g_pInputSystem->EnableInput(!ImguiSystem()->IsSurfaceActive());
}

bool PanelsVisible()
{
	if (ImguiSystem()->IsSurfaceActive())
	{
		return true;
	}
	return false;
}

//#################################################################################
// ENTRYPOINT
//#################################################################################

void DirectX_Init()
{
	// Begin the detour transaction
	DetourTransactionBegin();
	DetourUpdateThread(GetCurrentThread());

	// Hook SwapChain
	DWORD_PTR* pSwapChainVtable = *reinterpret_cast<DWORD_PTR**>(g_ppSwapChain[0]);

	int pIDX = static_cast<int>(DXGISwapChainVTbl::Present);
	s_fnSwapChainPresent = reinterpret_cast<IDXGISwapChainPresent>(pSwapChainVtable[pIDX]);

	int rIDX = static_cast<int>(DXGISwapChainVTbl::ResizeBuffers);
	s_fnResizeBuffers = reinterpret_cast<IDXGIResizeBuffers>(pSwapChainVtable[rIDX]);

	DetourAttach(&(LPVOID&)s_fnSwapChainPresent, (PBYTE)Present);
	DetourAttach(&(LPVOID&)s_fnResizeBuffers, (PBYTE)ResizeBuffers);

	// Commit the transaction
	HRESULT hr = DetourTransactionCommit();
	if (hr != NO_ERROR)
	{
		// Failed to hook into the process, terminate
		Assert(0);
		Error(eDLL_T::COMMON, 0xBAD0C0DE, "Failed to detour process: error code = %08x\n", hr);
	}

	if (ImguiSystem()->IsEnabled())
	{
		if (ImguiSystem()->Init())
		{
			ImguiSystem()->AddSurface(&g_Console);
			ImguiSystem()->AddSurface(&g_Browser);
			ImguiSystem()->AddSurface(&g_particleOverlay);
			ImguiSystem()->AddSurface(&g_streamOverlay);
			ImguiSystem()->AddSurface(&g_ruiDebugger);
		}
		else
		{
			Error(eDLL_T::COMMON, 0, "ImguiSystem()->Init() failed!\n");

			// Remove any log that was stored in the buffer for rendering
			// as the console will not render past this stage due to init
			// failure. Logging happens before the imgui surface system
			// is initialized, as the initialization needs to happen after
			// directx is initialized, but on initialization success, we
			// do want the logs prior to this stage to be displayed.
			g_Console.ClearLog();
		}
	}
}

void DirectX_Shutdown()
{
	// Begin the detour transaction
	DetourTransactionBegin();
	DetourUpdateThread(GetCurrentThread());

	// Unhook SwapChain
	DetourDetach(&(LPVOID&)s_fnSwapChainPresent, (PBYTE)Present);
	DetourDetach(&(LPVOID&)s_fnResizeBuffers, (PBYTE)ResizeBuffers);

	// Commit the transaction
	DetourTransactionCommit();

	ReleaseFlipBackBufferSrgbCopy();

	if (ImguiSystem()->IsInitialized())
	{
		ImguiSystem()->Shutdown();
	}
}

void VDXGI::GetAdr(void) const
{
	///////////////////////////////////////////////////////////////////////////////
	LogFunAdr("IDXGISwapChain::Present", s_fnSwapChainPresent);
	LogFunAdr("CreateTextureResource", v_CreateTextureResource);
	LogFunAdr("R_CreateSwapChain", v_R_CreateSwapChain);
	LogFunAdr("Downsample::CShader::Bind", v_Downsample_Bind);
	LogVarAdr("g_pDXGIFactory", g_ppDXGIFactory);
	LogVarAdr("g_ppPsSrvSlot0", g_ppPsSrvSlot0);
	LogVarAdr("g_pSwapChain", g_ppSwapChain);
	LogVarAdr("g_pGameDevice", g_ppGameDevice);
	LogVarAdr("g_pImmediateContext", g_ppImmediateContext);
}

void VDXGI::GetFun(void) const
{
	Module_FindPattern(g_GameDll, "E8 ?? ?? ?? ?? 4C 8B C7 48 8B D5 48 8B CB 48 83 C4 60").FollowNearCallSelf().GetPtr(v_CreateTextureResource);
	Module_FindPattern(g_GameDll, "48 89 5C 24 10 48 89 74 24 18 55 57 41 56 48 8D 6C 24 B9 48 81 EC B0 00 00 00").GetPtr(v_R_CreateSwapChain);
	if (CMemory dsAnchor = Module_FindPattern(g_GameDll, "48 8B 47 08 84 C3 74 1F 48 8B 0D"))
	{
		dsAnchor.Offset(-0xF9).GetPtr(v_Downsample_Bind);
		g_ppPsSrvSlot0 = dsAnchor.Offset(0xF).ResolveRelativeAddressSelf(0x3, 0x7).RCast<ID3D11ShaderResourceView**>();
	}
}

void VDXGI::GetVar(void) const
{
	CMemory base = Module_FindPattern(g_GameDll, "4C 8B DC 49 89 4B 08 48 83 EC 58");

	// Grab device pointers..
	g_ppGameDevice = base.FindPattern("48 8D 05").ResolveRelativeAddressSelf(0x3, 0x7).RCast<ID3D11Device**>();
	g_ppImmediateContext = base.FindPattern("48 89 0D", CMemory::Direction::DOWN, 512, 3).ResolveRelativeAddressSelf(0x3, 0x7).RCast<ID3D11DeviceContext**>();

	// Grab swap chain..
	base = Module_FindPattern(g_GameDll, "48 83 EC 28 48 8B 0D ?? ?? ?? ?? 45 33 C0 33 D2");
	g_ppSwapChain = base.FindPattern("48 8B 0D").ResolveRelativeAddressSelf(0x3, 0x7).RCast<IDXGISwapChain**>();

	if (v_R_CreateSwapChain)
		g_ppDXGIFactory = CMemory(v_R_CreateSwapChain).FindPattern("48 8B 0D ?? ?? ?? ?? 45 8D 46 03").ResolveRelativeAddressSelf(0x3, 0x7).RCast<IDXGIFactory**>();
}

void VDXGI::Detour(const bool bAttach) const
{
	DetourSetup(&v_CreateTextureResource, &CreateTextureResource, bAttach);
	if (v_R_CreateSwapChain)
		DetourSetup(&v_R_CreateSwapChain, &Hk_R_CreateSwapChain, bAttach);
	if (v_Downsample_Bind)
		DetourSetup(&v_Downsample_Bind, &Hk_Downsample_Bind, bAttach);
}

#endif // !DEDICATED
