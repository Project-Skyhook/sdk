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
	Rect rect{};

	const std::string& Get(const std::string& key) const
	{
		static const std::string empty;
		const auto it = fields.find(key);
		return it == fields.end() ? empty : it->second;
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
		sscanf(Get("size").c_str(), "<%f ,%f", &w, &h);
		sscanf(Get("width").c_str(), "%f", &w);
		sscanf(Get("Label.pixelHeight").c_str(), "%f", &h);
		sscanf(Get("height").c_str(), "%f", &h);
		sscanf(Get("offsets").c_str(), "<%f ,%f ,%f ,%f", &left, &right, &top, &bottom);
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
		// Parents precede descendants in path order, including the unnamed root.
		for (auto& entry : panels)
		{
			const auto& key = entry.first;
			const auto split = key.rfind('/');
			const auto parent = panels.find(split == std::string::npos ? "" : key.substr(0, split));
			if (parent == panels.end())
			{
				panels.clear();
				return false;
			}
			entry.second.Layout(key.empty() ? bounds : parent->second.rect);
			const Rect& r = entry.second.rect;
			for (float value : { r.x, r.y, r.width, r.height })
				if (!std::isfinite(value) || std::abs(value) > 65536)
				{
					panels.clear();
					return false;
				}
		}
		return true;
	}

private:
	size_t budget = 0;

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
				const std::string target = Trim(tail.substr(arrow + 2));
				if (target.compare(0, 6, "@this.") && target.compare(0, 6, "@this:")) continue;
				panel.fields["bind." + owner.prefix + target.substr(6)] = Trim(tail.substr(0, arrow));
			}
			else if (word == "override")
			{
				if (!tail.compare(0, 6, "@this:") && tail.find(' ') != tail.npos)
					panel.fields[tail.substr(6, tail.find(' ') - 6)] = Value(Trim(tail.substr(tail.find(' '))));
			}
			else if (const auto colon = s.find(':'); colon != s.npos)
				panel.fields[owner.prefix + Trim(s.substr(0, colon))] = Value(Trim(s.substr(colon + 1)));
		}
		return root && stack.empty() && !compound && !append && !comment;
	}
};
}
