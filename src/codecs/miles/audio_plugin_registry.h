#pragma once
#include "pluginsdk/iengine_audio.h"
#include "pluginsystem/plugin_lifecycle.h"
#include <array>
#include <map>
namespace R5RAudio
{
// This is shared verbatim by the SDK and lifecycle tests. Callback code modules
// and owners remain leased through the final invocation. Disabled owners retain
// outstanding PCM rather than releasing memory still consumed by native audio.
class OwnedSubscriptions
{
public:
	struct Lease
	{
		Pcm view;
		std::shared_ptr<const void> storage;
	};
	struct Entry
	{
		Subscription id = 0;
		Callbacks callback;
		std::array<std::shared_ptr<R5RPluginLifecycle::Registration>, 5> registrations;
		std::recursive_mutex calls;
		std::atomic<bool> enabled{true}, closing{false};
		std::map<uint64_t, Lease> pcm;
		uint64_t Owner() const
		{
			return registrations[0]->owner->id;
		}
		bool Live() const
		{
			return enabled && !closing && registrations[0]->Live();
		}
	};
	using Ptr = std::shared_ptr<Entry>;
	template <class Register> Subscription Add(const Callbacks& cb, Register registration)
	{
		if (cb.size != sizeof(Callbacks) || !cb.accept || !cb.request || !cb.frame || !cb.reset || !cb.controller)
			return 0;
		auto e = std::make_shared<Entry>();
		e->callback = cb;
		const void* functions[] = {reinterpret_cast<const void*>(cb.accept), reinterpret_cast<const void*>(cb.request),
			reinterpret_cast<const void*>(cb.frame), reinterpret_cast<const void*>(cb.reset),
			reinterpret_cast<const void*>(cb.controller)};
		for (size_t i = 0; i < 5; ++i)
		{
			e->registrations[i] = registration(functions[i]);
			if (!e->registrations[i])
				return 0;
			if (i && e->registrations[i]->owner != e->registrations[0]->owner)
				return 0;
		}
		e->id = e->registrations[0]->id;
		std::lock_guard<std::mutex> lock(mutex);
		entries[e->id] = e;
		return e->id;
	}
	Ptr Find(Subscription id, bool release = false)
	{
		std::lock_guard<std::mutex> lock(mutex);
		const auto i = entries.find(id);
		if (i == entries.end())
			return {};
		const auto& e = i->second;
		const auto state = e->registrations[0]->owner->state.load();
		if (R5RPluginLifecycle::currentOwner != e->Owner() || state == R5RPluginLifecycle::State::Retired ||
			state == R5RPluginLifecycle::State::Rejected)
			return {};
		if (!release &&
			(e->closing || !e->enabled ||
				(state != R5RPluginLifecycle::State::Active && state != R5RPluginLifecycle::State::Loading)))
			return {};
		return e;
	}
	std::vector<Ptr> Snapshot()
	{
		std::lock_guard<std::mutex> lock(mutex);
		std::vector<Ptr> out;
		for (auto& item : entries)
			out.push_back(item.second);
		return out;
	}
	template <class Function> bool Call(const Ptr& e, size_t index, Function function)
	{
		std::lock_guard<std::recursive_mutex> lock(e->calls);
		R5RPluginLifecycle::Invocation invocation(e->registrations[index]);
		if (!e->Live() || !invocation.acquired)
			return false;
		R5RPluginLifecycle::Scope scope(e->Owner());
		function(e->callback);
		return true;
	}
	bool Accept(const Ptr& e, const char* name)
	{
		bool accepted = false;
		Call(e, 0, [&](const Callbacks& cb) { accepted = cb.accept(cb.user, name); });
		return accepted;
	}
	bool Close(Subscription id)
	{
		auto e = Find(id, true);
		if (!e)
			return false;
		std::lock_guard<std::recursive_mutex> lock(e->calls);
		if (e->closing)
			return false;
		e->closing = true;
		e->enabled = false;
		for (auto& reg : e->registrations)
			reg->removed = true;
		// Close runs in the caller's owned OnUnload/callback scope. It waits for
		// another thread's invocation; recursive self-unsubscribe is safe.
		e->callback.reset(e->callback.user, Reset::Unsubscribe);
		if (!e->pcm.empty())
			return false; // PCM is retained, never freed early.
		{
			std::lock_guard<std::mutex> guard(mutex);
			entries.erase(id);
		}
		return true;
	}
	void DisableOwner(uint64_t owner)
	{
		// Never wait while the lifecycle callback mutex is held. Cancellation
		// precedes its own WaitForIdle and the plugin's scoped OnUnload.
		for (auto& e : Snapshot())
			if (e->Owner() == owner)
				e->enabled = false;
	}
	bool Store(const Ptr& e, Pcm& view, std::shared_ptr<const void> storage)
	{
		std::lock_guard<std::recursive_mutex> lock(e->calls);
		if (e->closing || !e->enabled || e->pcm.size() >= 512 || !storage)
			return false;
		view.lease = nextLease.fetch_add(1);
		e->pcm.emplace(view.lease, Lease{view, std::move(storage)});
		return true;
	}
	bool Release(Subscription id, uint64_t lease)
	{
		auto e = Find(id, true);
		if (!e)
			return false;
		std::lock_guard<std::recursive_mutex> lock(e->calls);
		return e->pcm.erase(lease) != 0;
	}

private:
	std::mutex mutex;
	std::map<Subscription, Ptr> entries;
	std::atomic<uint64_t> nextLease{1};
};
} // namespace R5RAudio
