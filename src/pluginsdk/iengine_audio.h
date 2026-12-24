#pragma once
// Versioned POD-only DLL boundary. No STL ownership crosses CRT/module boundaries.
#include <cstdint>
#define ENGINE_AUDIO_BRIDGE_VERSION "IEngineAudioBridge001"
namespace R5RAudio
{
using Subscription = uint64_t;
enum Capability : uint32_t
{
	OwnedPcm = 1,
	MissingQueuedRequests = 2,
	EmitterContext = 4,
	NativeSampleDriver = 8
};
struct Provider
{
	uint32_t handle = UINT32_MAX, generation = 0;
};
enum ContextFlags : uint32_t
{
	Spatial = 1,
	SourceRecord = 2
};
struct Context
{
	uint32_t size = sizeof(Context), flags = 0, positionKind = 0, emitter = UINT32_MAX;
	float position[3]{}, listener[3]{}, volume = 1, codeValue = 0;
	uint8_t enmity = 0, occlusion = 0, padding[2]{};
	uint32_t generation = 0;
};
struct Request
{
	uint32_t size = sizeof(Request), operation = 0;
	const char* name = nullptr;
	Context context;
};
struct Pcm
{
	uint32_t size = sizeof(Pcm), bytes = 0, rate = 0;
	uint16_t format = 0, channels = 0, bits = 0, padding = 0;
	const void* data = nullptr;
	uint64_t lease = 0;
	Provider provider;
};
enum class Reset : uint32_t
{
	Engine,
	Unsubscribe
};
struct Callbacks
{
	uint32_t size = sizeof(Callbacks);
	void* user = nullptr;
	bool (*accept)(void*, const char*) = nullptr;
	void (*request)(void*, const Request*) = nullptr;
	void (*frame)(void*, double) = nullptr;
	void (*reset)(void*, Reset) = nullptr;
	void (*controller)(void*, const char*, float) = nullptr;
};
static_assert(sizeof(Provider) == 8 && sizeof(Context) == 56 && sizeof(Request) == 72 && sizeof(Pcm) == 48 &&
				  sizeof(Callbacks) == 56,
	"Audio bridge001 requires the declared Win64 POD layout");
// Source and driver operations require the subscription's current SDK owner
// scope: OnLoad/OnUnload or a guarded bridge/plugin callback. No worker-thread
// caller can borrow another plugin's token. Release is also legal during its
// scoped OnUnload, after new callbacks have been disabled and drained.
class IEngineAudioBridge
{
public:
	virtual uint32_t Capabilities() const = 0;
	virtual Subscription Subscribe(const Callbacks&) = 0;
	virtual bool Unsubscribe(Subscription) = 0;
	virtual bool GetProvider(Subscription, uint64_t catalog, Provider&) = 0;
	virtual bool AcquirePcm(Subscription, uint64_t catalog, uint32_t index, uint64_t guid, const Provider&, Pcm&) = 0;
	virtual bool ReleasePcm(Subscription, uint64_t lease) = 0;
	virtual void* NativeDriver(Subscription) = 0;
	virtual bool RefreshContext(Subscription, Context&) = 0;
	virtual float SfxVolume(Subscription) = 0;
};
} // namespace R5RAudio
#ifndef PLUGINSDK
R5RAudio::IEngineAudioBridge* EngineAudioBridge();
void AudioPluginBridge_RemoveOwner(uint64_t owner);
#endif
