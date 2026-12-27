#pragma once

#include <cstdint>
#include <cmath>
#include <cstdio>
#include <map>
#include <string>
#include <string_view>
#include <vector>

// RTK v2 client prefabs. The dependency count belongs to the RPak uses table.
namespace rtk
{
constexpr uint32_t Magic = 'r' | ('t' << 8) | ('k' << 16);
struct Header
{
	const char* name;
	const char* source;
	const uint64_t* dependencies;
	uint32_t size;
	uint32_t flags;
	uint64_t extra;
	const char* text;
};
static_assert(sizeof(Header) == 48);

struct Rect
{
	float x, y, width, height;
};

struct Panel
{
	std::map<std::string, std::string> fields;
	std::vector<std::string> children;
	Rect rect{};
	float contentWidth = 0, contentHeight = 0, spacing = 0;

	const std::string& Get(const std::string& key) const
	{
		static const std::string empty;
		const auto it = fields.find(key);
		return it == fields.end() ? empty : it->second;
	}

	const char* Container() const
	{
		if (Get("VerticalContainer") == "true") return "VerticalContainer.";
		if (Get("HorizontalContainer") == "true") return "HorizontalContainer.";
		return nullptr;
	}

	bool InFlow() const
	{
		return Get("visible") != "false" && Get("ContainerElement.ignoreLayout") != "true";
	}

	void Layout(const Rect& parent)
	{
		const auto& anchor = Get("anchor");
		auto has = [&](const char* word) { return anchor.find(word) != std::string::npos; };
		const float ax = anchor.empty() || has("LEFT") ? 0 : has("RIGHT") ? 1 : 0.5f;
		const float ay = anchor.empty() || has("TOP") ? 0 : has("BOTTOM") ? 1 : 0.5f;
		float px = ax, py = ay, x = 0, y = 0, w = 0, h = 0;
		float left = 0, right = 0, top = 0, bottom = 0;
		sscanf(Get("pivot").c_str(), "<%f ,%f", &px, &py);
		sscanf(Get("position").c_str(), "<%f ,%f", &x, &y);
		sscanf(Get("positionX").c_str(), "%f", &x);
		sscanf(Get("positionY").c_str(), "%f", &y);
		sscanf(Get("Label.pixelHeight").c_str(), "%f", &h);
		sscanf(Get("size").c_str(), "<%f ,%f", &w, &h);
		sscanf(Get("width").c_str(), "%f", &w);
		sscanf(Get("height").c_str(), "%f", &h);
		if (const char* container = Container())
		{
			const std::string prefix(container);
			if (contentWidth > 0 && Get(prefix + "fitContentWidth") == "true") w = contentWidth;
			if (contentHeight > 0 && Get(prefix + "fitContentHeight") == "true") h = contentHeight;
		}
		sscanf(Get("offsets").c_str(), "<%f ,%f ,%f ,%f", &left, &right, &top, &bottom);
		sscanf(Get("offsetsLR").c_str(), "<%f ,%f", &left, &right);
		sscanf(Get("offsetsTB").c_str(), "<%f ,%f", &top, &bottom);
		const bool stretchX = has("STRETCH_WIDTH");
		const bool stretchY = has("STRETCH_HEIGHT") || has("STRETCH_WIDTH_HEIGHT");
		rect = { parent.x + (stretchX ? left : parent.width * ax + x - px * w),
			parent.y + (stretchY ? top : parent.height * ay + y - py * h),
			stretchX ? parent.width - left - right : w, stretchY ? parent.height - top - bottom : h };
	}
};

// Expand only declarative data. Script behaviors belong to the hosting UI VM.
// Nothing in the resulting tree points back into a package or a VM.
class Document
{
public:
	using Lookup = std::string_view (*)(const std::string&);
	std::map<std::string, Panel> panels;

	bool Load(const std::string& path, Lookup lookup, Rect bounds)
	{
		panels.clear();
		budget = 1024 * 1024;
		if (!Expand(path, "", lookup, 0))
		{
			panels.clear();
			return false;
		}
		// Measure from the leaves up. A stretched axis has no intrinsic size.
		for (auto it = panels.rbegin(); it != panels.rend(); ++it)
		{
			Panel& panel = it->second;
			if (panel.Container())
				Flow(panel, true);
			panel.Layout({});
		}

		// Arrange from the root down, keeping declaration order within a stack.
		panels.at("").Layout(bounds);
		for (auto& entry : panels)
		{
			Panel& panel = entry.second;
			const Rect& r = panel.rect;
			for (float value : { r.x, r.y, r.width, r.height, panel.spacing, panel.contentWidth, panel.contentHeight })
				if (!std::isfinite(value) || std::abs(value) > 65536)
				{
					panels.clear();
					return false;
				}
			for (const auto& child : panel.children)
				panels.at(child).Layout(r);
			if (panel.Container())
				Flow(panel, false);
		}
		return true;
	}

private:
	size_t budget = 0;

	void Flow(Panel& panel, bool measure)
	{
		const std::string prefix = panel.Container();
		const bool vertical = prefix == "VerticalContainer.";
		const auto& alignment = panel.Get(prefix + "alignment");
		const auto has = [&](const char* word) { return alignment.find(word) != std::string::npos; };
		const float ax = has("RIGHT") ? 1 : has("LEFT") || alignment.empty() ? 0 : 0.5f;
		const float ay = has("BOTTOM") ? 1 : has("TOP") || alignment.empty() ? 0 : 0.5f;
		if (measure)
			sscanf(panel.Get(prefix + "spacing").c_str(), "%f", &panel.spacing);
		float pos = 0;
		bool first = true;
		for (const auto& path : panel.children)
		{
			Panel& child = panels.at(path);
			if (!child.InFlow()) continue;
			Rect& r = child.rect;
			if (!first) pos += panel.spacing;
			first = false;
			if (!measure)
			{
				const Rect& box = panel.rect;
				r.x = box.x + (box.width - (vertical ? r.width : panel.contentWidth)) * ax + (vertical ? 0 : pos);
				r.y = box.y + (box.height - (vertical ? panel.contentHeight : r.height)) * ay + (vertical ? pos : 0);
			}
			const float size = vertical ? r.height : r.width;
			if (size > 0) pos += size;
			if (measure)
			{
				float& cross = vertical ? panel.contentWidth : panel.contentHeight;
				const float extent = vertical ? r.width : r.height;
				if (extent > cross) cross = extent;
				(vertical ? panel.contentHeight : panel.contentWidth) = pos;
			}
		}
	}

	static std::string Trim(std::string_view s)
	{
		const auto first = s.find_first_not_of(" \t\r");
		return first == s.npos ? "" : std::string(s.substr(first, s.find_last_not_of(" \t\r") - first + 1));
	}

	static std::string Value(const std::string& s)
	{
		const size_t first = s.compare(0, 2, "$\"") == 0 ? 1 : 0;
		return s.size() >= first + 2 && s[first] == '"' && s.back() == '"' ?
			s.substr(first + 1, s.size() - first - 2) : s;
	}

	static std::string Child(const std::string& parent, const std::string& name)
	{
		return parent.empty() ? name : parent + "/" + name;
	}

	// A prefab can expose a property on a descendant as a variable on the instance.
	void SetProperty(const std::string& path, std::string target, const std::string& prefix, const std::string& value)
	{
		if (target.compare(0, 5, "@var(") == 0 && target.back() == ')')
			target = panels.at(path).Get("var." + Trim(target.substr(5, target.size() - 6)));
		if (target.compare(0, 5, "@this") || target.size() <= 6) return;
		const auto split = target.find_first_of(":.", 5);
		if (split == target.npos || split + 1 == target.size()) return;
		if (split > 5 && target[5] != '/') return;
		const auto node = panels.find(split == 5 ? path : Child(path, target.substr(6, split - 6)));
		if (node != panels.end())
			node->second.fields[prefix + target.substr(split + 1)] = value;
	}

	bool Expand(const std::string& asset, const std::string& base, Lookup lookup, unsigned depth)
	{
		if (depth >= 16 || asset.compare(0, 7, "ui_rtk/") || asset.size() > 256)
			return false;
		auto source = lookup(asset);
		if (source.empty() || source.size() > budget)
			return false;
		budget -= source.size();
		if (source.substr(0, 3) == "\xef\xbb\xbf")
			source.remove_prefix(3);

		// A declaration without a block is valid. Compound behavior properties
		// (animation tracks, transitions) are data, never child declarations.
		struct Scope { std::string path, prefix; };
		std::vector<Scope> stack;
		Scope pending;
		bool root = false, block = false, append = false, comment = false;
		int compound = 0;
		unsigned anonymous = 0;
		while (!source.empty())
		{
			const auto end = source.find('\n');
			auto line = source.substr(0, end);
			source.remove_prefix(end == source.npos ? source.size() : end + 1);
			const bool skipping = compound != 0;
			bool quoted = false;
			std::string clean;
			for (size_t i = 0; i < line.size(); ++i)
			{
				const auto pair = line.substr(i, 2);
				if (comment)
				{
					if (pair == "*/")
					{
						comment = false;
						++i;
					}
					continue;
				}
				const char c = line[i];
				if (!quoted && pair == "//") break;
				if (!quoted && pair == "/*")
				{
					comment = true;
					++i;
					continue;
				}
				if (c == '"') quoted = !quoted;
				if (!quoted)
				{
					if (c == '[' || (c == '{' && (compound || !Trim(clean).empty()))) ++compound;
					if (c == ']' || (c == '}' && compound)) --compound;
					if (compound < 0) return false;
				}
				clean += c;
				if (quoted && c == '\\' && i + 1 < line.size())
					clean += line[++i];
			}
			if (quoted) return false;
			if (skipping || compound) continue;
			const std::string s = Trim(clean);
			if (s.empty()) continue;
			if (s == "{")
			{
				if (append)
				{
					append = false;
					compound = 1;
					continue;
				}
				if (!block || stack.size() >= 64) return false;
				stack.push_back(pending);
				block = false;
				continue;
			}
			block = false;
			if (s == "}")
			{
				if (stack.empty()) return false;
				stack.pop_back();
				continue;
			}
			const auto space = s.find_first_of(" \t");
			const std::string word = s.substr(0, space);
			const std::string tail = space == s.npos ? "" : Trim(s.substr(space));
			const Scope owner = stack.empty() ? Scope{base, ""} : stack.back();
			if (word == "panel" || word == "instance")
			{
				std::string name = tail;
				if (word == "instance")
				{
					const auto quote = tail.find('"', 2);
					if (tail.compare(0, 2, "$\"") || quote == tail.npos) return false;
					name = Trim(tail.substr(quote + 1));
				}
				if (name.empty()) name = "#" + std::to_string(anonymous++);
				if (name.find('/') != name.npos || (stack.empty() && root)) return false;
				const std::string path = root ? Child(owner.path, name) : base;
				if (panels.size() >= 1024 || path.size() > 1024) return false;
				if (root && !panels.count(path))
					panels.at(owner.path).children.push_back(path);
				root = true;
				if (word == "instance" && !Expand(tail.substr(2, tail.find('"', 2) - 2), path, lookup, depth + 1))
					return false;
				panels[path].fields["name"] = name;
				pending = {path, ""};
				block = true;
				continue;
			}
			if (stack.empty()) return false;
			Panel& panel = panels.at(owner.path);
			append = word == "append";
			if (word == "context")
			{
				std::string target = tail;
				if (!tail.compare(0, 5, "@var(") && tail.back() == ')')
					target = panel.Get("var." + Trim(tail.substr(5, tail.size() - 6)));
				const auto colon = target.find(':');
				const std::string object = target.substr(0, colon);
				if (object != "@this" && object != "@root" && object.compare(0, 6, "@this/") && object.compare(0, 6, "@root/"))
					return false;
				pending.path = object.size() == 5 ? owner.path : Child(owner.path, object.substr(6));
				pending.prefix = colon == target.npos ? "" : target.substr(colon + 1) + ".";
				if (!panels.count(pending.path)) return false;
				block = true;
			}
			else if (word == "behavior")
			{
				pending = {owner.path, tail + "."};
				panel.fields[tail] = "true";
				block = true;
			}
			else if (word == "var")
			{
				const auto split = tail.find_first_of(" \t");
				if (split != tail.npos)
					panel.fields["var." + tail.substr(0, split)] = Trim(tail.substr(split));
			}
			else if (word == "bind")
			{
				const auto arrow = tail.find("->");
				if (arrow == tail.npos || arrow != tail.rfind("->")) continue;
				SetProperty(owner.path, Trim(tail.substr(arrow + 2)), "bind." + owner.prefix, Trim(tail.substr(0, arrow)));
			}
			else if (word == "override")
			{
				const auto split = tail.find_first_of(" \t");
				if (split != tail.npos)
					SetProperty(owner.path, tail.substr(0, split), owner.prefix, Value(Trim(tail.substr(split))));
			}
			else if (const auto colon = s.find(':'); colon != s.npos)
				panel.fields[owner.prefix + Trim(s.substr(0, colon))] = Value(Trim(s.substr(colon + 1)));
		}
		return root && stack.empty() && !compound && !append && !comment;
	}
};
}
