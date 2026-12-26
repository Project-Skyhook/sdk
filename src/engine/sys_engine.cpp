#include "core/stdafx.h"
#include "tier1/cvar.h"
#include "sys_engine.h"
#include <algorithm>
#ifdef DEDICATED
#include "tier0/jobthread.h"
#include "engine/server/server.h"
#include "host.h"
#else
#include "common/global.h"
#endif // DEDICATED

///////////////////////////////////////////////////////////////////////////////
CEngine* g_pEngine = nullptr;
IEngine::QuitState_t* gsm_Quitting = nullptr;

#ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
#define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x00000002
#endif

static HANDLE GetHighResFrameTimer()
{
	static HANDLE s_hTimer = nullptr;
	static bool s_bInit = false;
	if (!s_bInit)
	{
		s_bInit = true;
		s_hTimer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
		if (!s_hTimer)
			s_hTimer = CreateWaitableTimerW(nullptr, TRUE, nullptr);
	}
	return s_hTimer;
}

#ifdef DEDICATED
static ConVar server_fps_clampToTicks("server_fps_clampToTicks", "1", FCVAR_RELEASE, "Clamp the server FPS to TIME_TO_TICKS( 1.0f ); minimizes oversampling to reduce CPU usage.", "bool");
static ConVar server_fps_precise_sleep("server_fps_precise_sleep", "1", FCVAR_RELEASE, "Use high-resolution waitable timer pacing on dedicated servers to eliminate CEngine::Frame busy-spin and 1ms sleep churn.", "bool");

extern ConVar bot_rl_fastforward;

static inline void ClampServerFPSToTicks()
{
	const int tickRate = HOST_TIME_TO_TICKS(1.0f);

	if (fps_max->GetInt() == tickRate)
		return;

	// Clamp the framerate of the server to its simulation tick rate.
	// This saves a significant amount of CPU time in CEngine::Frame,
	// as the engine uses this to decided when to run a new frame.
	fps_max->SetValue(tickRate);
}
#else
static uint8_t* s_pFpsCap300JumpByte = nullptr;

static void ApplyClientFpsUncapPatch(bool enableUncap)
{
	if (!s_pFpsCap300JumpByte)
		return;

	// In CEngine::Frame (0x14029725e):
	//   72 0A = jb +0x0A (when fps_max <= 0, falls through to movss xmm0, 300.0f)
	//   EB 0A = jmp +0x0A (when fps_max <= 0, jumps to jbe skip-limiter -> truly unlimited up to 10000 FPS)
	const uint8_t desired = enableUncap ? 0xEBu : 0x72u;
	if (*s_pFpsCap300JumpByte == desired)
		return;

	DWORD oldProtect = 0;
	if (VirtualProtect(s_pFpsCap300JumpByte, 1, PAGE_EXECUTE_READWRITE, &oldProtect))
	{
		*s_pFpsCap300JumpByte = desired;
		FlushInstructionCache(GetCurrentProcess(), s_pFpsCap300JumpByte, 1);
		VirtualProtect(s_pFpsCap300JumpByte, 1, oldProtect, &oldProtect);
	}
}

static void ClientFpsUncap_Changed_f(IConVar* var, const char* pOldValue, float flOldValue, ChangeUserData_t pUserData)
{
	const ConVar* const pCvar = g_pCVar ? g_pCVar->FindVar(var->GetName()) : nullptr;
	if (pCvar)
		ApplyClientFpsUncapPatch(pCvar->GetBool());
}

static ConVar cl_fps_uncap("cl_fps_uncap", "1", FCVAR_RELEASE | FCVAR_ARCHIVE,
	"Remove the engine's hardcoded 300 FPS cap when fps_max is 0 (unlimited) or set above 300.",
	ClientFpsUncap_Changed_f);

static ConVar cl_opt_precise_fps_sleep("cl_opt_precise_fps_sleep", "1", FCVAR_RELEASE,
	"Use a high-resolution waitable timer before CEngine::Frame when fps_max > 0 to eliminate 100% core busy-spin while keeping exact frame pacing.");
#endif // DEDICATED

bool CEngine::_Frame(CEngine* thisp)
{
#ifdef DEDICATED
	if (server_fps_clampToTicks.GetBool())
		ClampServerFPSToTicks();

	static LARGE_INTEGER s_qpcFreq = []() { LARGE_INTEGER f{}; QueryPerformanceFrequency(&f); return f; }();
	static LONGLONG s_lastActiveTickQpc = 0;

	const bool canPreciseSleep =
		server_fps_precise_sleep.GetBool() &&
		s_qpcFreq.QuadPart > 0 &&
		s_lastActiveTickQpc != 0 &&
		fps_max && fps_max->GetFloat() > 0.0f &&
		bot_rl_fastforward.GetInt() <= 1 &&
		g_pServer && g_pServer->IsActive() && !g_pServer->IsLoading();

	if (canPreciseSleep)
	{
		const double clampedFps = std::clamp(static_cast<double>(fps_max->GetFloat()), 1.0, 300.0);
		const double targetIntervalSec = 1.0 / clampedFps;
		const LONGLONG targetIntervalQpc = static_cast<LONGLONG>(targetIntervalSec * static_cast<double>(s_qpcFreq.QuadPart));
		const LONGLONG deadlineQpc = s_lastActiveTickQpc + targetIntervalQpc;

		LARGE_INTEGER now{};
		QueryPerformanceCounter(&now);
		double remainingSec = static_cast<double>(deadlineQpc - now.QuadPart) / static_cast<double>(s_qpcFreq.QuadPart);

		// Only pace within sensible bounds; never stall map loads or recover-from-hitch ticks
		if (remainingSec > 0.00035 && remainingSec < 0.25)
		{
			// Help finish any queued job-thread work before sleeping
			if (JT_HelpWithAnything)
				JT_HelpWithAnything(false);

			QueryPerformanceCounter(&now);
			remainingSec = static_cast<double>(deadlineQpc - now.QuadPart) / static_cast<double>(s_qpcFreq.QuadPart);

			// Wake ~120 microseconds before exact tick boundary so CEngine::Frame hits the deadline cleanly
			constexpr double kLeadTimeSec = 0.00012;
			if (remainingSec > kLeadTimeSec + 0.0001)
			{
				HANDLE hTimer = GetHighResFrameTimer();
				if (hTimer)
				{
					LARGE_INTEGER dueTime{};
					// Negative value = relative interval in 100-nanosecond units
					dueTime.QuadPart = -static_cast<LONGLONG>((remainingSec - kLeadTimeSec) * 10000000.0);
					if (dueTime.QuadPart < 0 && SetWaitableTimer(hTimer, &dueTime, 0, nullptr, nullptr, FALSE))
					{
						WaitForSingleObject(hTimer, 250);
					}
				}
			}
		}
	}

	LARGE_INTEGER beforeFrame{};
	QueryPerformanceCounter(&beforeFrame);

	const bool ranFrame = CEngine__Frame(thisp);

	if (ranFrame)
	{
		s_lastActiveTickQpc = beforeFrame.QuadPart;
	}
	else if (!g_pServer || !g_pServer->IsActive() || g_pServer->IsLoading())
	{
		s_lastActiveTickQpc = 0;
	}

	return ranFrame;
#else
	static LARGE_INTEGER s_qpcFreq = []() { LARGE_INTEGER f{}; QueryPerformanceFrequency(&f); return f; }();
	static LONGLONG s_lastClientFrameQpc = 0;

	const float fpsCap = fps_max ? fps_max->GetFloat() : 0.0f;
	const bool isCapped = (fpsCap > 0.0f) || !cl_fps_uncap.GetBool();
	if (cl_opt_precise_fps_sleep.GetBool() && isCapped && s_qpcFreq.QuadPart > 0 && s_lastClientFrameQpc != 0)
	{
		const double effectiveFps = (fpsCap > 0.0f) ? std::clamp(static_cast<double>(fpsCap), 10.0, 1000.0) : 300.0;
		const LONGLONG targetIntervalQpc = static_cast<LONGLONG>((1.0 / effectiveFps) * static_cast<double>(s_qpcFreq.QuadPart));
		const LONGLONG deadlineQpc = s_lastClientFrameQpc + targetIntervalQpc;

		LARGE_INTEGER now{};
		QueryPerformanceCounter(&now);
		const double remainingSec = static_cast<double>(deadlineQpc - now.QuadPart) / static_cast<double>(s_qpcFreq.QuadPart);

		// Hybrid sleep: yield OS slice until 0.45ms before frame deadline, then let CEngine::Frame
		// finish the final fraction of a millisecond for exact frame-time pacing without burning 100% CPU.
		constexpr double kClientSpinLeadSec = 0.00045;
		if (remainingSec > (kClientSpinLeadSec + 0.00025) && remainingSec < 0.12)
		{
			HANDLE hTimer = GetHighResFrameTimer();
			if (hTimer)
			{
				LARGE_INTEGER dueTime{};
				dueTime.QuadPart = -static_cast<LONGLONG>((remainingSec - kClientSpinLeadSec) * 10000000.0);
				if (dueTime.QuadPart < 0 && SetWaitableTimer(hTimer, &dueTime, 0, nullptr, nullptr, FALSE))
					WaitForSingleObject(hTimer, 100);
			}
		}
	}

	LARGE_INTEGER beforeFrame{};
	QueryPerformanceCounter(&beforeFrame);
	const bool ranFrame = CEngine__Frame(thisp);
	if (ranFrame)
		s_lastClientFrameQpc = beforeFrame.QuadPart;

	return ranFrame;
#endif // DEDICATED
}

void VEngine::Detour(const bool bAttach) const
{
	DetourSetup(&CEngine__Frame, &CEngine::_Frame, bAttach);
#ifndef DEDICATED
	if (bAttach)
	{
		if (!s_pFpsCap300JumpByte)
		{
			CMemory pat = Module_FindPattern(g_GameDll, "44 0F 2F C0 72 0A F3 0F 10 05 ?? ?? ?? ?? EB 0A 41 0F 2F C0 0F 86");
			if (pat)
				s_pFpsCap300JumpByte = pat.Offset(4).RCast<uint8_t*>();
		}
		ApplyClientFpsUncapPatch(cl_fps_uncap.GetBool());
	}
	else
	{
		ApplyClientFpsUncapPatch(false);
	}
#endif // !DEDICATED
}
