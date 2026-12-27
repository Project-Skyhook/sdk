//=============================================================================//
//
// Purpose: RUI layout variants, token aliases and layer hides for Arenas
//
//=============================================================================//
#include "core/stdafx.h"
#include "tier0/threadtools_iface.h"
#include "rtech/rui/rui.h"
#include "rtech/rui/rtk.h"
#include "rtech/pak/pakstate.h"
#include "rtech/pak/paktools.h"
#include <vscript/languages/squirrel_re/include/squirrel.h>
#include <vscript/languages/squirrel_re/include/sqvm.h>
#include <vscript/languages/squirrel_re/include/sqarray.h>
#include <vscript/languages/squirrel_re/include/sqstring.h>
#include <vscript/languages/squirrel_re/include/sqtable.h>
#include <vscript/languages/squirrel_re/vsquirrel.h>
#include "cl_arenas.h"

#include <algorithm>
#include <atomic>
#include <memory>
#include <mutex>
#include <string>
#include <vector>
static void*(*v_Rui_ResolveScriptHud)(SQVM* vm, const void* object, const void* classTag);
static const void* s_ruiScriptHudClassTag = nullptr;
static void(*v_Rui_SetOwnedString)(RuiScriptInstance_s* instance, const char** arg, const char* value);

struct RuiLocalizationAlias
{
	std::string ruiName;
	std::string token;
	std::string replacement;
};

using RuiLocalizationAliases = std::vector<RuiLocalizationAlias>;
static std::mutex s_ruiLocalizationAliasMutex;
static std::shared_ptr<const RuiLocalizationAliases> s_ruiLocalizationAliases;
static std::atomic<bool> s_hasRuiLocalizationAliases{false};
static decltype(RuiFuncs_s::Localize) s_nativeRuiLocalize;

struct RuiLayerHide
{
	std::string ruiName;
	u16 transformIndex;
	u16 expectedTransformCount;
};
using RuiLayerHides = std::vector<RuiLayerHide>;
static std::mutex s_ruiLayerHideMutex;
static std::shared_ptr<const RuiLayerHides> s_ruiLayerHides;
static std::atomic<bool> s_hasRuiLayerHides{false};

struct RuiPanelSlot
{
	u32 handle = UINT32_MAX;
	u32 state = 0;
	RuiHeader_s* header = nullptr;
};
static_assert(sizeof(RuiPanelSlot) == 0x10);
static_assert(sizeof(RuiArgCluster_s) == 0x12);

struct RuiPanelVariant
{
	RuiPanelSlot* slot;
	RuiPanelSlot original;
	u32 replacement;
};

static std::mutex s_ruiPanelVariantMutex;
static std::vector<RuiPanelVariant> s_ruiPanelVariants;
static std::atomic<bool> s_hasRuiPanelVariants{false};

static RuiPanelSlot* Rui_GetPanelSlot(SQVM* vm, void*& panel)
{
	HSQOBJECT object;
	if (!ThreadInMainThread() || !v_Rui_ResolveScriptHud || !s_ruiScriptHudClassTag ||
		SQ_FAILED(sq_getstackobj(vm, 2, &object)))
		return nullptr;

	void* nativeHud = v_Rui_ResolveScriptHud(vm, &object, s_ruiScriptHudClassTag);
	if (!nativeHud)
		return nullptr;

	// Hud_GetRui uses the ScriptHud wrapper's panel and these two VGUI class predicates.
	panel = *reinterpret_cast<void**>(static_cast<byte*>(nativeHud) + 0x28);
	if (!panel)
		return nullptr;

	using PanelPredicate = bool (*)(void*);
	const auto methods = *reinterpret_cast<PanelPredicate**>(panel);
	if (!methods[203](panel))
		return nullptr;

	const ptrdiff_t offset = methods[194](panel) ? 0x6D0 : 0x280;
	return reinterpret_cast<RuiPanelSlot*>(static_cast<byte*>(panel) + offset);
}

static RuiScriptInstance_s* Rui_GetLiveSlot(const u32 handle)
{
	constexpr u32 slotMask = 0xFFF;
	const u32 index = handle & slotMask;
	if (!s_ruiTracker || handle == UINT32_MAX || index >= MAX_RUI_SCRIPT_INSTANCES)
		return nullptr;

	RuiScriptInstance_s& slot = s_ruiTracker->scriptInstances[index];
	u32 storedHandle;
	memcpy(&storedHandle, slot.unk, sizeof(storedHandle));
	return slot.instance && storedHandle == handle && slot.state <= 1 ? &slot : nullptr;
}

static void* Rui_FindPanelAsset(const char* name, u32 assetType)
{
	if (!g_pakGlobals)
		return nullptr;

	std::string path(name);
	constexpr size_t extensionLength = sizeof(".rpak") - 1;
	if (path.size() < extensionLength || V_stricmp(path.c_str() + path.size() - extensionLength, ".rpak"))
		path += ".rpak";
	std::replace(path.begin(), path.end(), '/', '\\');
	const PakGuid_t guid = Pak_StringToGuid(path.c_str());
	if (!guid)
		return nullptr;

	// The native RUI loader reports a fatal engine error for missing assets. Read the
	// same loaded GUID table and verify the asset binding before interpreting its header.
	u32 index = static_cast<u32>(guid) & PAK_MAX_LOADED_ASSETS_MASK;
	for (u32 checked = 0; checked < PAK_MAX_LOADED_ASSETS; ++checked)
	{
		const PakAssetShort_s& entry = g_pakGlobals->loadedAssets[index];
		if (!entry.guid)
			return nullptr;
		if (entry.guid == guid)
		{
			if (!entry.head || entry.trackerIndex >= PAK_MAX_TRACKED_ASSETS)
				return nullptr;

			const PakAssetTracker_s& tracker = g_pakGlobals->trackedAssets[entry.trackerIndex];
			if (tracker.assetTypeHashIdx >= PAK_MAX_TRACKED_TYPES ||
				g_pakGlobals->assetBindings[tracker.assetTypeHashIdx].extension != assetType)
				return nullptr;

			return entry.head;
		}
		index = (index + 1) & PAK_MAX_LOADED_ASSETS_MASK;
	}
	return nullptr;
}

static std::string_view Rui_FindPrefab(const std::string& path)
{
	const auto* header = static_cast<const rtk::Header*>(Rui_FindPanelAsset(path.c_str(), rtk::Magic));
	if (!header || !header->text || !header->size || header->size > 1024 * 1024)
		return {};

	std::string_view text(header->text, header->size);
	if (text.back() == '\0')
		text.remove_suffix(1);
	return text.find('\0') == text.npos ? text : std::string_view{};
}

// Copy plain data only. Bound both depth and total work for cyclic/shared VM tables.
static bool Rui_ReadPrefabModel(const SQObject& obj, rtk::Model& out, unsigned depth, unsigned& remaining)
{
	if (depth >= 16 || !remaining) return false;
	--remaining;
	switch (sq_type(obj))
	{
	case OT_TABLE:
	{
		const auto* table = _table(obj);
		if (table->_numofnodes > 8192) return false;
		SQ_FOR_EACH_TABLE(table, i)
		{
			const auto& node = table->_nodes[i];
			if (!sq_isstring(node.key)) continue;
			if (_string(node.key)->_len > 256 ||
				!Rui_ReadPrefabModel(node.val, out.fields[_stringval(node.key)], depth + 1, remaining))
				return false;
		}
		break;
	}
	case OT_ARRAY:
	{
		auto* array = _array(obj);
		if (array->Size() > 1024) return false;
		out.array = true;
		out.items.resize(array->Size());
		for (SQInteger i = 0; i < array->Size(); ++i)
			if (!Rui_ReadPrefabModel(array->_values[i], out.items[i], depth + 1, remaining))
				return false;
		break;
	}
	case OT_STRING:
		if (_string(obj)->_len > 4096) return false;
		out.value = _stringval(obj);
		break;
	case OT_BOOL: out.value = _integer(obj) ? "true" : "false"; break;
	case OT_INTEGER: out.value = std::to_string(_integer(obj)); break;
	case OT_FLOAT: out.value = std::to_string(_float(obj)); break;
	case OT_NULL: break;
	default: return false;
	}
	return true;
}

int Rui_LayoutPrefabFromScript(SQVM* vm)
{
	const SQChar* path = nullptr;
	SQInteger width, height;
	rtk::Document document;
	rtk::Model model;
	HSQOBJECT data;
	unsigned remaining = 4096;
	const bool bind = sq_gettop(vm) >= 5;
	if (ThreadInMainThread() && SQ_SUCCEEDED(sq_getstring(vm, 2, &path)) && path &&
		SQ_SUCCEEDED(sq_getinteger(vm, 3, &width)) && SQ_SUCCEEDED(sq_getinteger(vm, 4, &height)) &&
		width > 0 && height > 0 && width <= 16384 && height <= 16384 &&
		(!bind || (SQ_SUCCEEDED(sq_getstackobj(vm, 5, &data)) && (sq_type(data) == OT_TABLE || sq_type(data) == OT_ARRAY) &&
			Rui_ReadPrefabModel(data, model, 0, remaining))))
		document.Load(path, Rui_FindPrefab, {0, 0, float(width), float(height)}, bind ? &model : nullptr);

	sq_newtable(vm);
	for (const auto& entry : document.panels)
	{
		sq_pushstring(vm, entry.first.c_str(), -1);
		sq_newtable(vm);
		for (const auto& field : entry.second.fields)
		{
			sq_pushstring(vm, field.first.c_str(), -1);
			sq_pushstring(vm, field.second.c_str(), -1);
			if (SQ_FAILED(sq_newslot(vm, -3)))
				return SQ_ERROR;
		}
		if (bind)
		{
			sq_pushstring(vm, "layoutChildren", -1);
			sq_newarray(vm, 0);
			for (const auto& child : entry.second.children)
			{
				sq_pushstring(vm, child.c_str(), -1);
				if (SQ_FAILED(sq_arrayappend(vm, -2))) return SQ_ERROR;
			}
			if (SQ_FAILED(sq_newslot(vm, -3))) return SQ_ERROR;
		}
		const auto dimension = [vm](const char* key, float value)
		{
			sq_pushstring(vm, key, -1);
			sq_pushfloat(vm, value);
			return SQ_SUCCEEDED(sq_newslot(vm, -3));
		};
		const auto& rect = entry.second.rect;
		if (!dimension("layoutX", rect.x) || !dimension("layoutY", rect.y) ||
			!dimension("layoutWidth", rect.width) || !dimension("layoutHeight", rect.height) ||
			SQ_FAILED(sq_newslot(vm, -3)))
			return SQ_ERROR;
	}
	return 1;
}

static const RuiArg_s* Rui_FindPanelVariantArg(const RuiHeader_s* header, const char* name)
{
	if (!header->argClusters || !header->args)
		return nullptr;

	for (u16 i = 0; i < header->argClusterCount; ++i)
	{
		const RuiArgCluster_s& cluster = header->argClusters[i];
		const u32 count = cluster.argCount;
		if (!count || (count & (count - 1)) || cluster.argIndex + count > header->argCount)
			continue;

		u32 hash = 0;
		for (const unsigned char* c = reinterpret_cast<const unsigned char*>(name); *c; ++c)
			hash = (*c + static_cast<u8>(cluster.byte1) * hash + static_cast<u8>(cluster.byte2)) ^ (hash >> 20);

		const RuiArg_s& argument = header->args[cluster.argIndex + (hash & (count - 1))];
		if (static_cast<u16>(argument.shortHash) == static_cast<u16>(hash >> 4) && argument.valueOffset >= 0)
			return &argument;
	}
	return nullptr;
}

static bool Rui_CopyPanelVariantArg(RuiScriptInstance_s* original, RuiScriptInstance_s* replacement, const char* name)
{
	const RuiArg_s* const from = Rui_FindPanelVariantArg(original->instance->header, name);
	const RuiArg_s* const to = Rui_FindPanelVariantArg(replacement->instance->header, name);
	if (!from || !to || from->type != to->type)
		return false;

	const auto fieldType = from->type;
	const bool ownedString = fieldType == RuiArgumentType_e::TYPE_STRING || fieldType == RuiArgumentType_e::TYPE_ASSET ||
		fieldType == RuiArgumentType_e::TYPE_IMAGE || fieldType == RuiArgumentType_e::TYPE_FONT_FACE;
	size_t size = sizeof(const char*);
	if (!ownedString)
	{
		switch (fieldType)
		{
		case RuiArgumentType_e::TYPE_BOOL: size = sizeof(bool); break;
		case RuiArgumentType_e::TYPE_INT:
		case RuiArgumentType_e::TYPE_FLOAT:
		case RuiArgumentType_e::TYPE_GAMETIME:
		case RuiArgumentType_e::TYPE_WALLTIME:
		case RuiArgumentType_e::TYPE_FONT_HASH: size = sizeof(u32); break;
		case RuiArgumentType_e::TYPE_FLOAT2: size = 2 * sizeof(float); break;
		case RuiArgumentType_e::TYPE_FLOAT3: size = 3 * sizeof(float); break;
		case RuiArgumentType_e::TYPE_COLOR_ALPHA: size = 4 * sizeof(float); break;
		default: return false;
		}
	}

	if (static_cast<size_t>(from->valueOffset) + size > original->instance->header->ruiDataStructSize ||
		static_cast<size_t>(to->valueOffset) + size > replacement->instance->header->ruiDataStructSize)
		return false;

	const byte* const source = original->instance->data + from->valueOffset;
	byte* const destination = replacement->instance->data + to->valueOffset;
	if (ownedString)
	{
		const char* value;
		memcpy(&value, source, sizeof(value));
		v_Rui_SetOwnedString(replacement, reinterpret_cast<const char**>(destination), value ? value : "");
	}
	else
		memcpy(destination, source, size);
	return true;
}

static bool Rui_SetPanelVariant(SQVM* vm)
{
	void* panel = nullptr;
	RuiPanelSlot* const slot = Rui_GetPanelSlot(vm, panel);
	const char* assetName = nullptr;
	HSQOBJECT args;
	if (!slot || !v_Rui_LoadAssetForVGuiPanel || !v_Rui_Destroy || !v_Rui_SetOwnedString ||
		SQ_FAILED(sq_getstring(vm, 3, &assetName)) || !assetName || !*assetName ||
		SQ_FAILED(sq_getstackobj(vm, 4, &args)) || sq_type(args) != OT_ARRAY || _array(args)->Size() > 64)
		return false;

	{
		const std::lock_guard<std::mutex> lock(s_ruiPanelVariantMutex);
		if (std::any_of(s_ruiPanelVariants.begin(), s_ruiPanelVariants.end(), [slot](const RuiPanelVariant& variant)
			{ return variant.slot == slot; }))
			return false;
	}

	RuiPanelSlot replacement;
	replacement.header = static_cast<RuiHeader_s*>(Rui_FindPanelAsset(assetName, 'u' | ('i' << 8)));
	if (!replacement.header || !v_Rui_LoadAssetForVGuiPanel(slot, panel))
		return false;
	const RuiPanelSlot originalSlot = *slot;

	// Create and initialize the candidate before replacing the live descriptor. Stock .res setup
	// likewise initializes the new instance's scalar fields before the renderer draws it.
	if (!v_Rui_LoadAssetForVGuiPanel(&replacement, panel))
		return false;

	RuiScriptInstance_s* const original = Rui_GetLiveSlot(originalSlot.handle);
	RuiScriptInstance_s* const candidate = Rui_GetLiveSlot(replacement.handle);
	bool copied = original && candidate && original->instance->header == originalSlot.header &&
		candidate->instance->header == replacement.header && candidate->state == 0;
	for (SQInteger i = 0; copied && i < _array(args)->Size(); ++i)
	{
		SQObjectPtr name;
		copied = _array(args)->Get(i, name) && sq_type(name) == OT_STRING &&
			Rui_CopyPanelVariantArg(original, candidate, _stringval(name));
	}
	if (copied)
	{
		const std::lock_guard<std::mutex> lock(s_ruiPanelVariantMutex);
		if (slot->handle == originalSlot.handle && slot->header == originalSlot.header &&
			Rui_GetLiveSlot(originalSlot.handle) && Rui_GetLiveSlot(replacement.handle))
		{
			s_ruiPanelVariants.push_back({slot, originalSlot, replacement.handle});
			*slot = replacement;
			s_hasRuiPanelVariants.store(true, std::memory_order_release);
			return true;
		}
	}
	if (Rui_GetLiveSlot(replacement.handle))
		v_Rui_Destroy(replacement.handle);
	return false;
}

static bool Rui_ResetPanelVariant(SQVM* vm)
{
	void* panel = nullptr;
	RuiPanelSlot* const slot = Rui_GetPanelSlot(vm, panel);
	if (!slot)
		return false;

	u32 replacement;
	{
		const std::lock_guard<std::mutex> lock(s_ruiPanelVariantMutex);
		const auto variant = std::find_if(s_ruiPanelVariants.begin(), s_ruiPanelVariants.end(), [slot](const RuiPanelVariant& entry)
			{ return entry.slot == slot; });
		if (variant == s_ruiPanelVariants.end())
			return true;
		if (slot->handle != variant->replacement)
			return false;

		replacement = variant->replacement;
		RuiPanelSlot original = variant->original;
		if (!Rui_GetLiveSlot(original.handle))
		{
			// Permit the stock control to recreate its original layout if an external owner
			// already destroyed the saved instance.
			original.handle = UINT32_MAX;
			original.state = 0;
		}
		*slot = original;
		s_ruiPanelVariants.erase(variant);
		s_hasRuiPanelVariants.store(!s_ruiPanelVariants.empty(), std::memory_order_release);
	}
	if (Rui_GetLiveSlot(replacement))
		v_Rui_Destroy(replacement);
	return true;
}

int Rui_SetPanelVariantFromScript(SQVM* vm)
{
	sq_pushbool(vm, Rui_SetPanelVariant(vm));
	return 1;
}

int Rui_ResetPanelVariantFromScript(SQVM* vm)
{
	sq_pushbool(vm, Rui_ResetPanelVariant(vm));
	return 1;
}

int Rui_GetPanelLayoutNameFromScript(SQVM* vm)
{
	void* panel = nullptr;
	const RuiPanelSlot* const slot = Rui_GetPanelSlot(vm, panel);
	const char* const name = slot && slot->header ? slot->header->name : nullptr;
	sq_pushstring(vm, name ? name : "", -1);
	return 1;
}

static void Rui_DestroyPanelVariant(const u32 handle)
{
	if (!s_hasRuiPanelVariants.load(std::memory_order_acquire))
		return v_Rui_Destroy(handle);

	u32 original = UINT32_MAX;
	{
		const std::lock_guard<std::mutex> lock(s_ruiPanelVariantMutex);
		const auto variant = std::find_if(s_ruiPanelVariants.begin(), s_ruiPanelVariants.end(), [handle](const RuiPanelVariant& entry)
			{ return entry.replacement == handle; });
		if (variant != s_ruiPanelVariants.end())
		{
			// A panel destructor or resource reload owns the replacement. It cannot also see the
			// saved stock instance, and the panel pointer is no longer needed to destroy that instance.
			original = variant->original.handle;
			s_ruiPanelVariants.erase(variant);
			s_hasRuiPanelVariants.store(!s_ruiPanelVariants.empty(), std::memory_order_release);
		}
	}
	v_Rui_Destroy(handle);
	if (Rui_GetLiveSlot(original))
		v_Rui_Destroy(original);
}

void Rui_SetLocalizationAlias(const char* ruiName, const char* token, const char* replacement)
{
	const std::lock_guard<std::mutex> lock(s_ruiLocalizationAliasMutex);
	const auto current = std::atomic_load(&s_ruiLocalizationAliases);
	auto updated = current ? std::make_shared<RuiLocalizationAliases>(*current) : std::make_shared<RuiLocalizationAliases>();

	const auto existing = std::find_if(updated->begin(), updated->end(), [ruiName, token](const RuiLocalizationAlias& alias)
	{
		return alias.ruiName == ruiName && alias.token == token;
	});

	if (existing == updated->end())
		updated->push_back({ruiName, token, replacement});
	else
		existing->replacement = replacement;

	std::atomic_store(&s_ruiLocalizationAliases, std::shared_ptr<const RuiLocalizationAliases>(std::move(updated)));
	s_hasRuiLocalizationAliases.store(true, std::memory_order_release);
}

void Rui_ClearLocalizationAliases()
{
	const std::lock_guard<std::mutex> lock(s_ruiLocalizationAliasMutex);
	s_hasRuiLocalizationAliases.store(false, std::memory_order_release);
	std::atomic_store(&s_ruiLocalizationAliases, std::shared_ptr<const RuiLocalizationAliases>{});
}

bool Rui_SetLayerHidden(const char* ruiName, const int transformIndex, const int expectedTransformCount, const bool hidden)
{
	if (!ruiName || !*ruiName || strlen(ruiName) > 127 || expectedTransformCount < 1 ||
		expectedTransformCount > 4096 || transformIndex < 0 || transformIndex >= expectedTransformCount)
		return false;
	const std::lock_guard<std::mutex> lock(s_ruiLayerHideMutex);
	const auto current = std::atomic_load(&s_ruiLayerHides);
	auto updated = current ? std::make_shared<RuiLayerHides>(*current) : std::make_shared<RuiLayerHides>();
	const auto existing = std::find_if(updated->begin(), updated->end(), [=](const RuiLayerHide& entry)
	{
		return entry.ruiName == ruiName && entry.transformIndex == transformIndex && entry.expectedTransformCount == expectedTransformCount;
	});
	if (hidden && existing == updated->end())
	{
		if (updated->size() >= 128)
			return false;
		updated->push_back({ruiName, static_cast<u16>(transformIndex), static_cast<u16>(expectedTransformCount)});
	}
	else if (!hidden && existing != updated->end())
		updated->erase(existing);
	const bool hasEntries = !updated->empty();
	std::atomic_store(&s_ruiLayerHides, std::shared_ptr<const RuiLayerHides>(std::move(updated)));
	s_hasRuiLayerHides.store(hasEntries, std::memory_order_release);
	return true;
}

void Rui_ClearLayerHides()
{
	const std::lock_guard<std::mutex> lock(s_ruiLayerHideMutex);
	s_hasRuiLayerHides.store(false, std::memory_order_release);
	std::atomic_store(&s_ruiLayerHides, std::shared_ptr<const RuiLayerHides>{});
}

void Rui_AfterDraw(RuiInstance_s* instance)
{
	if (!s_hasRuiLayerHides.load(std::memory_order_acquire) || !instance || !instance->header ||
		!instance->header->name || !instance->str_v1)
		return;
	const auto entries = std::atomic_load(&s_ruiLayerHides);
	if (!entries)
		return;
	// This runs immediately after this owner's native draw, before another
	// callback can reuse its transform scratch. Target GetTransformSize returns
	// context+3E90; resolved quads are+CB0 beyond that and count at context+8.
	static_assert(offsetof(RuiInstance_s, str_v1) == 0x18);
	static_assert(offsetof(RuiHeader_s, unk_4A) == 0x4A);
	auto* context = static_cast<byte*>(instance->str_v1);
	for (const RuiLayerHide& entry : *entries)
	{
		if (entry.ruiName != instance->header->name || instance->header->unk_4A != entry.expectedTransformCount)
			continue;
		u32 count;
		memcpy(&count, context + 8, sizeof(count));
		if (count != entry.expectedTransformCount || entry.transformIndex >= count)
			continue;
		// Degenerate only the selected transform. Preserve the original native
		// callback, arguments, timing, all other layers and topology ownership.
		const __m128 emptyAxes = _mm_setzero_ps();
		memcpy(context + 0x4B40 + static_cast<size_t>(entry.transformIndex) * 0x20, &emptyAxes, sizeof(emptyAxes));
	}
}

static const char* Rui_Localize(RuiInstance_s* rui, const char* key, __int64 a3, __int64 a4, __int64 a5, __int64 a6, __int64 a7)
{
	if (s_hasRuiLocalizationAliases.load(std::memory_order_acquire) && key && key[0] == '#' && rui && rui->header && rui->header->name)
	{
		// Script shutdown may clear the registry while RUI jobs are rendering.
		const auto aliases = std::atomic_load(&s_ruiLocalizationAliases);
		if (aliases)
		{
			for (const RuiLocalizationAlias& alias : *aliases)
			{
				if (alias.ruiName == rui->header->name && alias.token == key)
					return s_nativeRuiLocalize(rui, alias.replacement.c_str(), a3, a4, a5, a6, a7);
			}
		}
	}

	return s_nativeRuiLocalize(rui, key, a3, a4, a5, a6, a7);
}

//-----------------------------------------------------------------------------

void Arenas_DiscoverRui()
{
    if (s_ruiApi) s_nativeRuiLocalize = s_ruiApi->Localize;
    const CMemory hudGetRui = Module_FindPattern(g_GameDll, "48 89 5C 24 10 56 48 83 EC 30 48 8B 41 58 4C 8D 05 ?? ?? ?? ?? 48 8D 54 24 20 48 8B D9 0F 10 40 10 0F 11 44 24 20 E8");
    if (hudGetRui)
    {
    	CMemory(hudGetRui).Offset(14).ResolveRelativeAddressSelf(3, 7).GetPtr(s_ruiScriptHudClassTag);
    	CMemory(hudGetRui).Offset(38).FollowNearCallSelf().GetPtr(v_Rui_ResolveScriptHud);
    }
    const CMemory applyRuiSettings = Module_FindPattern(g_GameDll, "40 55 53 56 57 41 56 48 8B EC 48 83 EC 70 48 8B F1 49 8B D8 8B 09 48 8B FA 83 F9 FF 74 0B E8");
    if (applyRuiSettings && *CMemory(applyRuiSettings).Offset(0x2A8).RCast<const byte*>() == 0xE8)
    	CMemory(applyRuiSettings).Offset(0x2A8).FollowNearCallSelf().GetPtr(v_Rui_SetOwnedString);
}

bool Arenas_AttachRuiHooks()
{
    return s_ruiTracker && v_Rui_LoadAssetForVGuiPanel && v_Rui_ResolveScriptHud &&
        s_ruiScriptHudClassTag && v_Rui_SetOwnedString &&
        Arenas_QueueHook(&v_Rui_Destroy, Rui_DestroyPanelVariant) &&
        Arenas_QueueHook(&s_nativeRuiLocalize, Rui_Localize);
}
