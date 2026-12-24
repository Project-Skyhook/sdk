// Generic client audio adapter. Included once after existing source-cache APIs.
// Weapon names, graph data, selectors and native sample management belong to mods.
#include "pluginsystem/pluginsystem.h"
#include "audio_plugin_registry.h"
#include <chrono>
namespace
{
static R5RAudio::OwnedSubscriptions s_audioPlugins;
static ConCommand* s_audioStopAllCommand{};
static FnCommandCallback_t s_audioStopAllNew{};
static FnCommandCallbackV1_t s_audioStopAllOld{};
static ICommandCallback* s_audioStopAllInterface{};
static bool s_audioStopAllWasNew{}, s_audioStopAllWasInterface{};

void AudioPluginStopAllCommand(const CCommand& command)
{
	// Native miles_stop_all cannot see the SDK mixer or mod-owned samples.
	AudioScript_ResetState();
	RPakWav_StopAllPackedVoices();
	if (s_audioStopAllWasNew)
	{
		if (s_audioStopAllNew)
			s_audioStopAllNew(command);
	}
	else if (s_audioStopAllWasInterface)
	{
		if (s_audioStopAllInterface)
			s_audioStopAllInterface->CommandCallback(command);
	}
	else if (s_audioStopAllOld)
		s_audioStopAllOld();
}

// Preserve the existing command's callback kind so SDK shutdown can restore it.
void AudioPluginInstallStopAllCommand()
{
	if (s_audioStopAllCommand || !g_pCVar)
		return;
	auto* command = g_pCVar->FindCommand("miles_stop_all");
	if (!command)
		return;
	s_audioStopAllWasNew = command->m_bUsingNewCommandCallback;
	s_audioStopAllWasInterface = command->m_bUsingCommandCallbackInterface;
	if (s_audioStopAllWasNew)
		s_audioStopAllNew = command->m_fnCommandCallback;
	else if (s_audioStopAllWasInterface)
		s_audioStopAllInterface = command->m_pCommandCallback;
	else
		s_audioStopAllOld = command->m_fnCommandCallbackV1;
	command->m_bUsingNewCommandCallback = true;
	command->m_bUsingCommandCallbackInterface = false;
	command->m_fnCommandCallback = &AudioPluginStopAllCommand;
	s_audioStopAllCommand = command;
}

// Restore only our callback; a later command owner keeps its replacement.
void AudioPluginRestoreStopAllCommand()
{
	auto* command = s_audioStopAllCommand;
	if (command && command->m_bUsingNewCommandCallback && command->m_fnCommandCallback == &AudioPluginStopAllCommand)
	{
		if (s_audioStopAllWasNew)
			command->m_fnCommandCallback = s_audioStopAllNew;
		else if (s_audioStopAllWasInterface)
			command->m_pCommandCallback = s_audioStopAllInterface;
		else
			command->m_fnCommandCallbackV1 = s_audioStopAllOld;
		command->m_bUsingNewCommandCallback = s_audioStopAllWasNew;
		command->m_bUsingCommandCallbackInterface = s_audioStopAllWasInterface;
	}
	s_audioStopAllCommand = nullptr;
}
static std::mutex s_audioDriverMutex;
static std::unordered_set<void*> s_audioDeadDrivers, s_audioBorrowedDrivers;
struct AudioPluginPending
{
	std::string name;
	R5RAudio::OwnedSubscriptions::Ptr subscriber;
};
static thread_local AudioPluginPending s_audioPluginPending;
void RPakWav_SubmitPackedEvent(const char* eventName, uint16_t operation);
// Use a monotonic clock for plugin fades, independently of map time resets.
double AudioPluginNow()
{
	using Clock = std::chrono::steady_clock;
	static const auto start = Clock::now();
	return std::chrono::duration<double>(Clock::now() - start).count();
}
// Fields read by the native Miles emitter lookup; unknown bytes remain opaque.
struct AudioPluginEmitterRecord
{
	unsigned char gap0[4];
	uint16_t next;
	unsigned char gap6[6];
	uint32_t emitter;
	float position[3];
	unsigned char gap1C[32];
	float codeValue;
	unsigned char gap40[2];
	uint8_t enmity;
	unsigned char gap43;
	uint8_t occlusion;
	unsigned char gap45[3];
};
static_assert(sizeof(AudioPluginEmitterRecord) == 72);
static_assert(offsetof(AudioPluginEmitterRecord, next) == 4);
static_assert(offsetof(AudioPluginEmitterRecord, emitter) == 12);
static_assert(offsetof(AudioPluginEmitterRecord, position) == 16);
static_assert(offsetof(AudioPluginEmitterRecord, codeValue) == 60);
static_assert(offsetof(AudioPluginEmitterRecord, enmity) == 66);
static_assert(offsetof(AudioPluginEmitterRecord, occlusion) == 68);

// Snapshot a queued request, or refresh a plugin voice's emitter/listener data.
bool AudioPluginContext(R5RAudio::Context& out, bool queued)
{
	if (!g_milesGlobals || out.size != sizeof(out))
		return false;
	const CMemory globals(g_milesGlobals);
	constexpr size_t queuedVolumeOffset = 0x80;
	constexpr size_t queuedEmitterOffset = 0x60;
	constexpr size_t queuedEnmityOffset = 0x48;
	constexpr size_t emitterBucketsOffset = 0x2935C;
	constexpr size_t emitterRecordsOffset = 0xADC;
	constexpr unsigned emitterRecordCount = 2305;
	constexpr uint32_t emitterBucketMask = 0x7FF;
	if (queued)
	{
		out.positionKind = g_milesGlobals->queuedSoundPositionType;
		out.flags = 0;
		out.emitter = UINT32_MAX;
		const auto p = g_milesGlobals->queuedSoundPosition;
		out.position[0] = p.x;
		out.position[1] = p.y;
		out.position[2] = p.z;
		out.volume = globals.Offset(queuedVolumeOffset).GetValue<float>();
		if (!std::isfinite(out.volume) || out.volume < 0 || out.volume > 8)
			out.volume = 1;
		if (out.positionKind == 3)
			out.emitter = globals.Offset(queuedEmitterOffset).GetValue<uint32_t>();
		else if (out.positionKind == 1 || out.positionKind == 4)
		{
			out.flags |= R5RAudio::Spatial;
			out.enmity = globals.Offset(queuedEnmityOffset).GetValue<uint8_t>() & 1;
		}
	}
	if (out.positionKind == 3 && out.emitter != UINT32_MAX)
	{
		uint32_t h = out.emitter;
		h = ((h >> 16) ^ h) * 0x45d9f3bU;
		h = ((h >> 16) ^ h) * 0x45d9f3bU;
		h = (h >> 16) ^ h;
		uint16_t index =
			globals.Offset(emitterBucketsOffset + (h & emitterBucketMask) * sizeof(uint16_t)).GetValue<uint16_t>();
		bool found = false;
		for (unsigned limit = 0; index && index < emitterRecordCount && limit < emitterRecordCount; ++limit)
		{
			const auto* record = globals.Offset(emitterRecordsOffset + size_t(index) * sizeof(AudioPluginEmitterRecord))
									 .RCast<const AudioPluginEmitterRecord*>();
			if (record->emitter == out.emitter)
			{
				memcpy(out.position, record->position, sizeof(out.position));
				out.codeValue = record->codeValue;
				out.enmity = record->enmity & 1;
				out.occlusion = record->occlusion;
				out.flags |= R5RAudio::Spatial | R5RAudio::SourceRecord;
				found = true;
				break;
			}
			index = record->next;
		}
		if (!found && g_pClientEntityList)
		{
			const int entity = static_cast<int16_t>(out.emitter);
			if (entity >= -(MAX_EDICTS - 2) && entity < NUM_ENT_ENTRIES)
			{
				const auto* e = g_pClientEntityList->GetClientEntity(entity);
				if (e)
				{
					const auto p = e->GetAbsOrigin();
					if (RPakWav_IsFiniteVector(p))
					{
						out.position[0] = p.x;
						out.position[1] = p.y;
						out.position[2] = p.z;
						out.flags |= R5RAudio::Spatial;
					}
				}
			}
		}
	}
	if (g_vecRenderOrigin)
	{
		const auto p = MainViewOrigin();
		out.listener[0] = p.x;
		out.listener[1] = p.y;
		out.listener[2] = p.z;
	}
	out.generation = AudioScript_GetGeneration();
	return true;
}
class EngineAudioBridgeImpl final : public R5RAudio::IEngineAudioBridge
{
public:
	uint32_t Capabilities() const override
	{
		return R5RAudio::OwnedPcm | R5RAudio::MissingQueuedRequests | R5RAudio::EmitterContext |
			   R5RAudio::NativeSampleDriver;
	}
	R5RAudio::Subscription Subscribe(const R5RAudio::Callbacks& cb) override
	{
		return s_audioPlugins.Add(cb, [](const void* fn) { return PluginSystem()->RegisterOwnedCallback(fn); });
	}
	bool Unsubscribe(R5RAudio::Subscription id) override
	{
		return s_audioPlugins.Close(id);
	}
	bool GetProvider(R5RAudio::Subscription id, uint64_t catalog, R5RAudio::Provider& out) override
	{
		if (!s_audioPlugins.Find(id) || !rpakwav_enable.GetBool())
			return false;
		RPakWavPakReadScope read;
		if (!read)
			return false;
		RPakWavEventRef event;
		PakLoadedInfo_s* provider = nullptr;
		if (!RPakWav_FindRegisteredEvent(catalog, event, provider) || !provider)
			return false;
		out = {static_cast<uint32_t>(provider->handle), AudioScript_GetGeneration()};
		return true;
	}
	bool AcquirePcm(R5RAudio::Subscription id, uint64_t catalog, uint32_t index, uint64_t guid,
		const R5RAudio::Provider& expected, R5RAudio::Pcm& out) override
	{
		auto subscriber = s_audioPlugins.Find(id);
		if (!subscriber || out.size != sizeof(out) || !rpakwav_enable.GetBool() ||
			expected.generation != AudioScript_GetGeneration())
			return false;
		std::shared_ptr<const RPakWavCachedWave_t> wave;
		R5RAudio::Provider stamp;
		{
			RPakWavPakReadScope read;
			if (!read)
				return false;
			RPakWavEventRef event;
			PakLoadedInfo_s* provider = nullptr;
			if (!RPakWav_FindRegisteredEvent(catalog, event, provider) || !provider ||
				expected.handle != static_cast<uint32_t>(provider->handle) ||
				!RPakWav_ReadSpecificEventSourceWave(event.get(), index, guid, wave, nullptr))
				return false;
			stamp = {static_cast<uint32_t>(provider->handle), AudioScript_GetGeneration()};
		}
		if (stamp.generation != expected.generation || !wave || wave->pcmBytes.empty() ||
			wave->pcmBytes.size() > UINT32_MAX)
			return false;
		R5RAudio::Pcm view;
		view.bytes = static_cast<uint32_t>(wave->pcmBytes.size());
		view.rate = wave->format.nSamplesPerSec;
		view.format = wave->format.wFormatTag;
		view.channels = wave->format.nChannels;
		view.bits = wave->format.wBitsPerSample;
		view.data = wave->pcmBytes.data();
		view.provider = stamp;
		if (!s_audioPlugins.Store(subscriber, view, wave))
			return false;
		out = view;
		return true;
	}
	bool ReleasePcm(R5RAudio::Subscription id, uint64_t lease) override
	{
		return s_audioPlugins.Release(id, lease);
	}
	void* NativeDriver(R5RAudio::Subscription id) override
	{
		if (!s_audioPlugins.Find(id) || !rpakwav_enable.GetBool() || !g_milesGlobals || !g_milesGlobals->driver)
			return nullptr;
		std::lock_guard<std::mutex> lock(s_audioDriverMutex);
		void* driver = g_milesGlobals->driver;
		if (s_audioDeadDrivers.count(driver))
			return nullptr;
		s_audioBorrowedDrivers.insert(driver);
		return driver;
	}
	bool RefreshContext(R5RAudio::Subscription id, R5RAudio::Context& context) override
	{
		return s_audioPlugins.Find(id) && AudioPluginContext(context, false);
	}
	float SfxVolume(R5RAudio::Subscription id) override
	{
		return s_audioPlugins.Find(id) ? RPakWav_GetMenuConVarFloat("sound_volume_sfx", 1) * RPakWav_FocusGain() : 0;
	}
};
static EngineAudioBridgeImpl s_engineAudioBridge;
bool AudioPluginRemember(const char* name)
{
	s_audioPluginPending = {};
	if (!name)
		return false;
	size_t n = 0;
	while (n < 1024 && name[n])
		++n;
	if (!n || n == 1024)
		return false;
	s_audioPluginPending.name.assign(name, n);
	if (!rpakwav_enable.GetBool() || !g_milesGlobals || g_milesGlobals->queuedEventHash != 2)
		return false;
	for (const auto& subscriber : s_audioPlugins.Snapshot())
		if (s_audioPlugins.Accept(subscriber, name))
		{
			s_audioPluginPending = {name, subscriber};
			return true;
		}
	return false;
}
// Resolve a sound that arrived as a hash. Anything remembered by an earlier name
// lookup belongs to another sound, so it is always dropped here.
void AudioPluginRememberHash(uint64_t eventHash)
{
	s_audioPluginPending = {};
	if (!rpakwav_enable.GetBool() || !g_milesGlobals || g_milesGlobals->queuedEventHash != 2)
		return;
	const std::string name = RPakWav_FindEventNameByEngineHash(eventHash);
	if (!name.empty())
		AudioPluginRemember(name.c_str());
	else if (miles_warnings.GetBool())
	{
		static std::mutex mutex;
		static std::unordered_set<uint64_t> reported;
		std::lock_guard<std::mutex> lock(mutex);
		if (reported.size() < 256 && reported.insert(eventHash).second)
			Warning(eDLL_T::AUDIO, "Sound 0x%016llX was sent by the server but is in no loaded bank or pak\n", eventHash);
	}
}
// The engine passes only 'operation'. At the two inlined lookups its caller still
// holds the event hash in the register of the second argument.
uint64_t AudioPluginSubmit(uint16_t operation, uint64_t inlinedHash, uintptr_t caller)
{
	if (caller == g_milesPositionHashSubmit.GetPtr() || caller == g_milesPlayerHashSubmit.GetPtr())
		AudioPluginRememberHash(inlinedHash);
	auto pending = std::move(s_audioPluginPending);
	s_audioPluginPending = {};
	if (pending.subscriber && rpakwav_enable.GetBool() && g_milesGlobals && g_milesGlobals->queuedEventHash == 2)
	{
		R5RAudio::Request request;
		request.operation = operation;
		request.name = pending.name.c_str();
		if (AudioPluginContext(request.context, true))
			s_audioPlugins.Call(
				pending.subscriber, 1, [&](const R5RAudio::Callbacks& cb) { cb.request(cb.user, &request); });
	}
	else if (!pending.name.empty())
		RPakWav_SubmitPackedEvent(pending.name.c_str(), operation);
	return v_CSOM_SubmitEvent(operation); // Preserve native result/reset, never fake an event handle.
}
int AudioPluginController(Miles::Queue* queue, const char* name, float value)
{
	if (name && std::isfinite(value))
		for (const auto& e : s_audioPlugins.Snapshot())
			s_audioPlugins.Call(e, 4, [&](const R5RAudio::Callbacks& cb) { cb.controller(cb.user, name, value); });
	return v_MilesQueueControllerValue(queue, name, value);
}
void AudioPluginFrame()
{
	if (!rpakwav_enable.GetBool())
		return;
	const double now = AudioPluginNow();
	for (const auto& e : s_audioPlugins.Snapshot())
		s_audioPlugins.Call(e, 2, [&](const R5RAudio::Callbacks& cb) { cb.frame(cb.user, now); });
}
void AudioPluginReset()
{
	s_audioPluginPending = {};
	for (const auto& e : s_audioPlugins.Snapshot())
		s_audioPlugins.Call(e, 3, [&](const R5RAudio::Callbacks& cb) { cb.reset(cb.user, R5RAudio::Reset::Engine); });
}
void* AudioPluginDriverCreate(void* parameters)
{
	void* driver = v_MilesDriverCreate(parameters);
	if (driver)
	{
		std::lock_guard<std::mutex> lock(s_audioDriverMutex);
		s_audioDeadDrivers.erase(driver);
	}
	return driver;
}
void AudioPluginDriverDestroy(void* driver)
{
	bool borrowed = false;
	{
		std::lock_guard<std::mutex> lock(s_audioDriverMutex);
		borrowed = s_audioBorrowedDrivers.erase(driver) != 0;
		s_audioDeadDrivers.insert(driver);
	}
	// Driver destruction also destroys all native samples. Drain/reset mod
	// samples BEFORE that call, even if the globals pointer was already cleared.
	if (borrowed || (g_milesGlobals && g_milesGlobals->driver == driver))
		AudioScript_ResetState();
	v_MilesDriverDestroy(driver);
}
} // namespace
R5RAudio::IEngineAudioBridge* EngineAudioBridge()
{
	return &s_engineAudioBridge;
}
void AudioPluginBridge_RemoveOwner(uint64_t owner)
{
	s_audioPlugins.DisableOwner(owner);
}
