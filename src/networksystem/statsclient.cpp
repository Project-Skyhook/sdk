#include "core/stdafx.h"
#include "tier1/cvar.h"
#include "tier2/curlutils.h"
#include "tier2/jsonutils.h"
#include "networksystem/statsclient.h"

#include <algorithm>
#include <ctime>
#include <fstream>
#include <filesystem>
#include <thread>

ConVar skyhook_stats_url("skyhook_stats_url", "https://skyhook-stats.xnxmbx.workers.dev",
	FCVAR_RELEASE | FCVAR_ACCESSIBLE_FROM_THREADS,
	"Base URL of the Project Skyhook Cloudflare Worker D1 stats/persistence/bans API");

ConVar skyhook_stats_enabled("skyhook_stats_enabled", "1",
	FCVAR_RELEASE | FCVAR_ACCESSIBLE_FROM_THREADS,
	"Enable syncing career stats, loadouts, and leaderboards with the Skyhook D1 Worker");

ConVar sv_stats_api_key("sv_stats_api_key", "",
	FCVAR_PROTECTED | FCVAR_ACCESSIBLE_FROM_THREADS,
	"Trusted server API key (or admin secret) used to submit end-of-match stats & loadouts to the Skyhook D1 Worker");

ConVar sv_stats_ban_check("sv_stats_ban_check", "1",
	FCVAR_RELEASE | FCVAR_ACCESSIBLE_FROM_THREADS,
	"Check connecting clients against the Skyhook D1 global ban list");

CStatsClient g_StatsClient;

static size_t StatsCurlWriteCb(void* contents, size_t size, size_t nmemb, void* userp)
{
	const size_t total = size * nmemb;
	auto* out = static_cast<std::string*>(userp);
	out->append(static_cast<const char*>(contents), total);
	return total;
}

bool CStatsClient::IsEnabled() const
{
	return skyhook_stats_enabled.GetBool() && !GetBaseUrl().empty();
}

std::string CStatsClient::GetBaseUrl() const
{
	std::string url = skyhook_stats_url.GetString();
	while (!url.empty() && url.back() == '/')
		url.pop_back();
	return url;
}

std::string CStatsClient::GetServerApiKey() const
{
	return sv_stats_api_key.GetString();
}

bool CStatsClient::HttpRequest(const char* method, const std::string& path, const std::string& body,
	const std::string& bearerToken, std::string& outResponse, long& outStatus, std::string& outError) const
{
	outResponse.clear();
	outStatus = 0;
	outError.clear();

	const std::string base = GetBaseUrl();
	if (base.empty())
	{
		outError = "skyhook_stats_url is empty";
		return false;
	}

	const std::string fullUrl = base + path;

	CURL* curl = curl_easy_init();
	if (!curl)
	{
		outError = "curl_easy_init failed";
		return false;
	}

	curl_slist* headers = nullptr;
	headers = curl_slist_append(headers, "Accept: application/json");
	if (!body.empty() || std::strcmp(method, "POST") == 0 || std::strcmp(method, "PUT") == 0)
	{
		headers = curl_slist_append(headers, "Content-Type: application/json");
	}
	if (!bearerToken.empty())
	{
		const std::string authHeader = "Authorization: Bearer " + bearerToken;
		headers = curl_slist_append(headers, authHeader.c_str());
	}

	curl_easy_setopt(curl, CURLOPT_URL, fullUrl.c_str());
	curl_easy_setopt(curl, CURLOPT_CUSTOMREQUEST, method);
	curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
	curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, StatsCurlWriteCb);
	curl_easy_setopt(curl, CURLOPT_WRITEDATA, &outResponse);
	curl_easy_setopt(curl, CURLOPT_TIMEOUT, 8L);
	curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 5L);
	curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
	curl_easy_setopt(curl, CURLOPT_USERAGENT, "ProjectSkyhook-SDK/1.0");
	curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, ssl_verify_peer.GetBool() ? 1L : 0L);

	if (!body.empty())
	{
		curl_easy_setopt(curl, CURLOPT_POSTFIELDS, body.c_str());
		curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE, static_cast<long>(body.size()));
	}

	const CURLcode res = curl_easy_perform(curl);
	if (res != CURLE_OK)
	{
		outError = curl_easy_strerror(res);
		curl_slist_free_all(headers);
		curl_easy_cleanup(curl);
		return false;
	}

	curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &outStatus);
	curl_slist_free_all(headers);
	curl_easy_cleanup(curl);
	return true;
}

static int JsonGetIntOr(const rapidjson::Value& obj, const char* key, int defVal = 0)
{
	auto it = obj.FindMember(key);
	if (it == obj.MemberEnd())
		return defVal;
	if (it->value.IsInt())
		return it->value.GetInt();
	if (it->value.IsInt64())
		return static_cast<int>(it->value.GetInt64());
	if (it->value.IsUint64())
		return static_cast<int>(it->value.GetUint64());
	return defVal;
}

static int64_t JsonGetInt64Or(const rapidjson::Value& obj, const char* key, int64_t defVal = 0)
{
	auto it = obj.FindMember(key);
	if (it == obj.MemberEnd())
		return defVal;
	if (it->value.IsInt64())
		return it->value.GetInt64();
	if (it->value.IsUint64())
		return static_cast<int64_t>(it->value.GetUint64());
	if (it->value.IsInt())
		return it->value.GetInt();
	return defVal;
}

static bool JsonGetBoolOr(const rapidjson::Value& obj, const char* key, bool defVal = false)
{
	auto it = obj.FindMember(key);
	if (it == obj.MemberEnd())
		return defVal;
	if (it->value.IsBool())
		return it->value.GetBool();
	if (it->value.IsInt())
		return it->value.GetInt() != 0;
	return defVal;
}

static std::string JsonGetStrOr(const rapidjson::Value& obj, const char* key, const char* defVal = "")
{
	auto it = obj.FindMember(key);
	if (it != obj.MemberEnd() && it->value.IsString())
		return std::string(it->value.GetString(), it->value.GetStringLength());
	return defVal ? std::string(defVal) : std::string();
}

static int StatsLevelFromXp(int xp)
{
	if (xp <= 0)
		return 1;
	return (std::max)(1, (std::min)(500, (xp / 18000) + 1));
}

void CStatsClient::FetchPlayerProfileAsync(uint64_t steamId, std::function<void(const PlayerStatsProfile_t&)> onDone)
{
	if (!IsEnabled() || steamId == 0)
		return;

	std::thread([this, steamId, onDone = std::move(onDone)]()
	{
		PlayerStatsProfile_t prof;
		prof.steamId = steamId;
		prof.loadoutJson = LoadLocalLoadout(steamId);

		std::string resp, err;
		long status = 0;
		const std::string path = "/v1/player/" + std::to_string(steamId);

		if (HttpRequest("GET", path, "", "", resp, status, err) && status == 200)
		{
			rapidjson::Document doc;
			doc.Parse(resp.c_str(), resp.size());
			if (!doc.HasParseError() && doc.IsObject())
			{
				prof.loaded = true;
				prof.found = doc.HasMember("found") && doc["found"].IsBool() && doc["found"].GetBool();

				if (doc.HasMember("ban") && doc["ban"].IsObject())
				{
					const auto& b = doc["ban"];
					prof.banned = b.HasMember("banned") && b["banned"].IsBool() && b["banned"].GetBool();
					prof.banReason = JsonGetStrOr(b, "reason", "Banned");
				}

				if (prof.found && doc.HasMember("player") && doc["player"].IsObject())
				{
					const auto& p = doc["player"];
					prof.personaName = JsonGetStrOr(p, "persona_name");
					prof.level = (std::max)(1, JsonGetIntOr(p, "level", 1));
					prof.xp = JsonGetIntOr(p, "xp", 0);
					prof.kills = JsonGetIntOr(p, "kills", 0);
					prof.deaths = JsonGetIntOr(p, "deaths", 0);
					prof.assists = JsonGetIntOr(p, "assists", 0);
					prof.knockdowns = JsonGetIntOr(p, "knockdowns", 0);
					prof.damage = JsonGetIntOr(p, "damage", 0);
					prof.wins = JsonGetIntOr(p, "wins", 0);
					prof.top3 = JsonGetIntOr(p, "top3", 0);
					prof.matches = JsonGetIntOr(p, "matches", 0);
					prof.headshots = JsonGetIntOr(p, "headshots", 0);
					prof.revives = JsonGetIntOr(p, "revives", 0);
					prof.respawns = JsonGetIntOr(p, "respawns", 0);
					prof.playtimeSec = JsonGetIntOr(p, "playtime_sec", 0);
					prof.rankedRP = JsonGetIntOr(p, "ranked_rp", 0);
					prof.rankedRPPeak = (std::max)(prof.rankedRP, JsonGetIntOr(p, "ranked_rp_peak", 0));
					prof.rankedMatches = JsonGetIntOr(p, "ranked_matches", 0);
					prof.rankedWins = JsonGetIntOr(p, "ranked_wins", 0);
					prof.rankedTop5 = JsonGetIntOr(p, "ranked_top5", 0);
					prof.rankedKills = JsonGetIntOr(p, "ranked_kills", 0);
					prof.rankedDeaths = JsonGetIntOr(p, "ranked_deaths", 0);
					prof.rankedAssists = JsonGetIntOr(p, "ranked_assists", 0);
					prof.rankedDamage = JsonGetIntOr(p, "ranked_damage", 0);
					prof.rankedLadderPos = JsonGetIntOr(p, "ranked_ladder_pos", 0);

					const std::string cloudLoadout = JsonGetStrOr(p, "loadout_json");
					if (!cloudLoadout.empty() && cloudLoadout != "{}")
					{
						prof.loadoutJson = cloudLoadout;
						SaveLocalLoadout(steamId, cloudLoadout);
					}
				}

				if (doc.HasMember("legends") && doc["legends"].IsArray())
				{
					for (const auto& lv : doc["legends"].GetArray())
					{
						if (!lv.IsObject()) continue;
						LegendStatsEntry_t le;
						le.legend = JsonGetStrOr(lv, "legend");
						le.kills = JsonGetIntOr(lv, "kills");
						le.deaths = JsonGetIntOr(lv, "deaths");
						le.assists = JsonGetIntOr(lv, "assists");
						le.knockdowns = JsonGetIntOr(lv, "knockdowns");
						le.damage = JsonGetIntOr(lv, "damage");
						le.wins = JsonGetIntOr(lv, "wins");
						le.matches = JsonGetIntOr(lv, "matches");
						le.revives = JsonGetIntOr(lv, "revives");
						le.playtimeSec = JsonGetIntOr(lv, "playtime_sec");
						prof.legends.push_back(std::move(le));
					}
				}

				if (doc.HasMember("weapons") && doc["weapons"].IsArray())
				{
					for (const auto& wv : doc["weapons"].GetArray())
					{
						if (!wv.IsObject()) continue;
						WeaponStatsEntry_t we;
						we.weapon = JsonGetStrOr(wv, "weapon");
						we.kills = JsonGetIntOr(wv, "kills");
						we.damage = JsonGetIntOr(wv, "damage");
						we.headshots = JsonGetIntOr(wv, "headshots");
						if (!we.weapon.empty())
							prof.weapons.push_back(std::move(we));
					}
				}
			}
		}

		if (prof.found)
		{
			SaveLocalProfile(prof);
		}
		else
		{
			// Offline or not yet in D1 — preserve local cached profile if available
			PlayerStatsProfile_t localProf;
			if (LoadLocalProfile(steamId, localProf))
			{
				localProf.banned = prof.banned;
				localProf.banReason = prof.banReason;
				if (!prof.loadoutJson.empty())
					localProf.loadoutJson = prof.loadoutJson;
				localProf.loaded = true;
				prof = std::move(localProf);
			}
		}

		{
			std::lock_guard<std::mutex> lock(m_Mutex);
			m_Profiles[steamId] = prof;
		}

		if (onDone)
			onDone(prof);
	}).detach();
}

void CStatsClient::CheckPlayerBanAsync(uint64_t steamId, std::function<void(bool banned, const std::string& reason)> onDone)
{
	if (!IsEnabled() || !sv_stats_ban_check.GetBool() || steamId == 0)
	{
		if (onDone) onDone(false, "");
		return;
	}

	std::thread([this, steamId, onDone = std::move(onDone)]()
	{
		bool banned = false;
		std::string reason;
		std::string resp, err;
		long status = 0;

		if (HttpRequest("GET", "/v1/bans/check/" + std::to_string(steamId), "", "", resp, status, err) && status == 200)
		{
			rapidjson::Document doc;
			doc.Parse(resp.c_str(), resp.size());
			if (!doc.HasParseError() && doc.IsObject())
			{
				banned = doc.HasMember("banned") && doc["banned"].IsBool() && doc["banned"].GetBool();
				reason = JsonGetStrOr(doc, "reason", "Banned");
			}
		}

		if (onDone)
			onDone(banned, reason);
	}).detach();
}

void CStatsClient::FetchLeaderboardAsync(const std::string& metric, const std::string& legend, int limit,
	std::function<void(const std::vector<LeaderboardEntry_t>&)> onDone)
{
	if (!IsEnabled())
		return;

	const std::string m = metric.empty() ? std::string("kills") : metric;
	const int lim = std::clamp(limit, 1, 100);

	std::thread([this, m, legend, lim, onDone = std::move(onDone)]()
	{
		std::string path = "/v1/leaderboard?metric=" + m + "&limit=" + std::to_string(lim);
		if (!legend.empty())
			path += "&legend=" + legend;

		std::vector<LeaderboardEntry_t> entries;
		std::string resp, err;
		long status = 0;

		if (HttpRequest("GET", path, "", "", resp, status, err) && status == 200)
		{
			rapidjson::Document doc;
			doc.Parse(resp.c_str(), resp.size());
			if (!doc.HasParseError() && doc.IsObject() && doc.HasMember("entries") && doc["entries"].IsArray())
			{
				for (const auto& item : doc["entries"].GetArray())
				{
					if (!item.IsObject()) continue;
					LeaderboardEntry_t e;
					const std::string sidStr = JsonGetStrOr(item, "steam_id");
					e.steamId = sidStr.empty() ? 0 : std::strtoull(sidStr.c_str(), nullptr, 10);
					e.personaName = JsonGetStrOr(item, "persona_name", sidStr.c_str());
					e.level = (std::max)(1, JsonGetIntOr(item, "level", 1));
					e.xp = JsonGetIntOr(item, "xp");
					e.kills = JsonGetIntOr(item, "kills");
					e.deaths = JsonGetIntOr(item, "deaths");
					e.wins = JsonGetIntOr(item, "wins");
					e.damage = JsonGetIntOr(item, "damage");
					e.matches = JsonGetIntOr(item, "matches");
					e.legend = JsonGetStrOr(item, "legend");
					entries.push_back(std::move(e));
				}
			}
		}

		{
			std::lock_guard<std::mutex> lock(m_Mutex);
			m_Leaderboard = entries;
			m_LeaderboardMetric = m;
		}

		if (onDone)
			onDone(entries);
	}).detach();
}

void CStatsClient::SubmitMatchReportAsync(const MatchReport_t& report, std::function<void(bool ok, const std::string& msg)> onDone)
{
	if (!IsEnabled() || report.players.empty())
	{
		if (onDone) onDone(false, "disabled or empty report");
		return;
	}

	rapidjson::Document doc;
	doc.SetObject();
	auto& alloc = doc.GetAllocator();

	doc.AddMember("map", rapidjson::Value(report.map.c_str(), alloc), alloc);
	doc.AddMember("playlist", rapidjson::Value(report.playlist.c_str(), alloc), alloc);
	doc.AddMember("duration_sec", report.durationSec, alloc);
	doc.AddMember("winner_team", report.winnerTeam, alloc);

	rapidjson::Value arr(rapidjson::kArrayType);
	for (const auto& p : report.players)
	{
		if (p.steamId == 0)
			continue;
		rapidjson::Value obj(rapidjson::kObjectType);
		const std::string sid = std::to_string(p.steamId);
		obj.AddMember("steam_id", rapidjson::Value(sid.c_str(), alloc), alloc);
		obj.AddMember("persona_name", rapidjson::Value(p.personaName.c_str(), alloc), alloc);
		obj.AddMember("legend", rapidjson::Value(p.legend.c_str(), alloc), alloc);
		obj.AddMember("team", p.team, alloc);
		obj.AddMember("placement", p.placement, alloc);
		obj.AddMember("kills", p.kills, alloc);
		obj.AddMember("deaths", p.deaths, alloc);
		obj.AddMember("assists", p.assists, alloc);
		obj.AddMember("knockdowns", p.knockdowns, alloc);
		obj.AddMember("damage", p.damage, alloc);
		obj.AddMember("headshots", p.headshots, alloc);
		obj.AddMember("revives", p.revives, alloc);
		obj.AddMember("respawns", p.respawns, alloc);
		obj.AddMember("survival_sec", p.survivalSec, alloc);
		obj.AddMember("won", p.won, alloc);
		arr.PushBack(obj, alloc);
	}
	doc.AddMember("players", arr, alloc);

	rapidjson::StringBuffer sb;
	JSON_DocumentToBufferDeserialize(doc, sb);
	SubmitMatchReportJsonAsync(std::string(sb.GetString(), sb.GetSize()), std::move(onDone));
}

void CStatsClient::ApplyOptimisticMatchReportJson(const std::string& jsonBody)
{
	rapidjson::Document doc;
	doc.Parse(jsonBody.c_str(), jsonBody.size());
	if (doc.HasParseError() || !doc.IsObject() || !doc.HasMember("players") || !doc["players"].IsArray())
		return;

	for (const auto& p : doc["players"].GetArray())
	{
		if (!p.IsObject())
			continue;

		const std::string sidStr = JsonGetStrOr(p, "steam_id");
		if (sidStr.size() != 17)
			continue;

		const uint64_t steamId = std::strtoull(sidStr.c_str(), nullptr, 10);
		if (steamId == 0)
			continue;

		PlayerStatsProfile_t prof;
		{
			std::lock_guard<std::mutex> lock(m_Mutex);
			auto it = m_Profiles.find(steamId);
			if (it != m_Profiles.end())
				prof = it->second;
			else
				LoadLocalProfile(steamId, prof);
		}

		prof.steamId = steamId;
		prof.loaded = true;
		prof.found = true;
		const std::string name = JsonGetStrOr(p, "persona_name");
		if (!name.empty())
			prof.personaName = name;

		const int kills = (std::max)(0, (std::min)(200, JsonGetIntOr(p, "kills")));
		const int deaths = (std::max)(0, (std::min)(200, JsonGetIntOr(p, "deaths")));
		const int assists = (std::max)(0, (std::min)(150, JsonGetIntOr(p, "assists")));
		const int knockdowns = (std::max)(0, (std::min)(200, JsonGetIntOr(p, "knockdowns")));
		const int damage = (std::max)(0, (std::min)(50000, JsonGetIntOr(p, "damage")));
		const int headshots = (std::max)(0, (std::min)(400, JsonGetIntOr(p, "headshots")));
		const int revives = (std::max)(0, (std::min)(40, JsonGetIntOr(p, "revives")));
		const int respawns = (std::max)(0, (std::min)(15, JsonGetIntOr(p, "respawns")));
		const int survivalSec = (std::max)(0, (std::min)(5400, JsonGetIntOr(p, "survival_sec")));
		const int placement = JsonGetIntOr(p, "placement");
		const bool won = JsonGetBoolOr(p, "won") || placement == 1;
		const bool top3 = placement > 0 && placement <= 3;

		int xpGain = JsonGetIntOr(p, "xp_earned", -1);
		if (xpGain < 0)
		{
			xpGain = (std::min)(25000,
				survivalSec * 3 + kills * 50 + (damage / 4) + revives * 25 + respawns * 200 + (won ? 900 : 0) + (top3 ? 300 : 0));
		}

		prof.xp += xpGain;
		prof.level = StatsLevelFromXp(prof.xp);
		prof.kills += kills;
		prof.deaths += deaths;
		prof.assists += assists;
		prof.knockdowns += knockdowns;
		prof.damage += damage;
		prof.wins += won ? 1 : 0;
		prof.top3 += top3 ? 1 : 0;
		prof.matches += 1;
		prof.headshots += headshots;
		prof.revives += revives;
		prof.respawns += respawns;
		prof.playtimeSec += survivalSec;

		// Optimistically update Ranked RP & competitive stats immediately on ranked match end
		const std::string matchPlaylist = JsonGetStrOr(doc, "playlist");
		std::string plLow = matchPlaylist;
		for (char& ch : plLow) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
		if (plLow.find("rank") != std::string::npos)
		{
			int tierFloor = 0, entryCost = 0;
			if (prof.rankedRP >= 10000)     { tierFloor = 10000; entryCost = 60; }
			else if (prof.rankedRP >= 7200) { tierFloor = 7200;  entryCost = 48; }
			else if (prof.rankedRP >= 4800) { tierFloor = 4800;  entryCost = 36; }
			else if (prof.rankedRP >= 2800) { tierFloor = 2800;  entryCost = 24; }
			else if (prof.rankedRP >= 1200) { tierFloor = 1200;  entryCost = 12; }

			const int pRank = placement > 0 ? placement : 20;
			int placePts = 0;
			if (pRank == 1) placePts = 100;
			else if (pRank == 2) placePts = 60;
			else if (pRank <= 4) placePts = 40;
			else if (pRank <= 6) placePts = 30;
			else if (pRank <= 8) placePts = 20;
			else if (pRank <= 10) placePts = 10;

			int kaMult = 10;
			if (pRank == 1) kaMult = 25;
			else if (pRank <= 3) kaMult = 20;
			else if (pRank <= 5) kaMult = 15;
			else if (pRank <= 10) kaMult = 12;

			const int kaCount = (std::min)(5, kills + assists);
			const int rawNewRP = prof.rankedRP + placePts + kaCount * kaMult - entryCost;
			prof.rankedRP = (std::max)(tierFloor, (std::min)(1000000, rawNewRP));
			prof.rankedRPPeak = (std::max)(prof.rankedRPPeak, prof.rankedRP);
			prof.rankedMatches += 1;
			prof.rankedWins += won ? 1 : 0;
			prof.rankedTop5 += (placement > 0 && placement <= 5) ? 1 : 0;
			prof.rankedKills += kills;
			prof.rankedDeaths += deaths;
			prof.rankedAssists += assists;
			prof.rankedDamage += damage;
		}

		const std::string legend = JsonGetStrOr(p, "legend");
		if (!legend.empty())
		{
			bool foundLegend = false;
			for (auto& le : prof.legends)
			{
				if (le.legend == legend)
				{
					le.kills += kills;
					le.deaths += deaths;
					le.assists += assists;
					le.knockdowns += knockdowns;
					le.damage += damage;
					le.wins += won ? 1 : 0;
					le.matches += 1;
					le.revives += revives;
					le.playtimeSec += survivalSec;
					foundLegend = true;
					break;
				}
			}
			if (!foundLegend)
			{
				LegendStatsEntry_t le;
				le.legend = legend;
				le.kills = kills;
				le.deaths = deaths;
				le.assists = assists;
				le.knockdowns = knockdowns;
				le.damage = damage;
				le.wins = won ? 1 : 0;
				le.matches = 1;
				le.revives = revives;
				le.playtimeSec = survivalSec;
				prof.legends.push_back(std::move(le));
			}
		}

		if (p.HasMember("weapons") && p["weapons"].IsArray())
		{
			for (const auto& wv : p["weapons"].GetArray())
			{
				if (!wv.IsObject()) continue;
				const std::string wname = JsonGetStrOr(wv, "weapon");
				if (wname.empty()) continue;
				const int wk = (std::max)(0, (std::min)(200, JsonGetIntOr(wv, "kills")));
				const int wd = (std::max)(0, (std::min)(50000, JsonGetIntOr(wv, "damage")));
				const int wh = (std::max)(0, (std::min)(400, JsonGetIntOr(wv, "headshots")));
				bool foundW = false;
				for (auto& we : prof.weapons)
				{
					if (we.weapon == wname)
					{
						we.kills += wk;
						we.damage += wd;
						we.headshots += wh;
						foundW = true;
						break;
					}
				}
				if (!foundW)
				{
					WeaponStatsEntry_t we;
					we.weapon = wname;
					we.kills = wk;
					we.damage = wd;
					we.headshots = wh;
					prof.weapons.push_back(std::move(we));
				}
			}
		}

		SaveLocalProfile(prof);
		{
			std::lock_guard<std::mutex> lock(m_Mutex);
			m_Profiles[steamId] = prof;
		}
	}
}

void CStatsClient::SubmitMatchReportJsonAsync(const std::string& jsonBody, std::function<void(bool ok, const std::string& msg)> onDone)
{
	if (jsonBody.empty())
	{
		if (onDone) onDone(false, "empty payload");
		return;
	}

	// Update local in-memory & disk profile immediately so mp_lobby reflects stats right away
	ApplyOptimisticMatchReportJson(jsonBody);

	if (!IsEnabled())
	{
		if (onDone) onDone(true, "saved locally (cloud sync disabled)");
		return;
	}

	// Optional server API key (dedicated servers use sv_stats_api_key; listen hosts submit without Bearer token)
	const std::string apiKey = GetServerApiKey();

	// Collect SteamIDs to refresh authoritative D1 profiles after upload
	std::vector<uint64_t> playerIds;
	{
		rapidjson::Document doc;
		doc.Parse(jsonBody.c_str(), jsonBody.size());
		if (!doc.HasParseError() && doc.IsObject() && doc.HasMember("players") && doc["players"].IsArray())
		{
			for (const auto& p : doc["players"].GetArray())
			{
				if (!p.IsObject()) continue;
				const std::string sidStr = JsonGetStrOr(p, "steam_id");
				if (sidStr.size() == 17)
				{
					const uint64_t sid = std::strtoull(sidStr.c_str(), nullptr, 10);
					if (sid != 0) playerIds.push_back(sid);
				}
			}
		}
	}

	std::thread([this, jsonBody, apiKey, playerIds = std::move(playerIds), onDone = std::move(onDone)]()
	{
		std::string resp, err;
		long status = 0;
		const bool ok = HttpRequest("POST", "/v1/matches/submit", jsonBody, apiKey, resp, status, err) && (status == 200);
		if (!ok)
		{
			Warning(eDLL_T::SERVER, "[SkyhookStats] Failed to submit match report (HTTP %ld): %s %s\n",
				status, err.c_str(), resp.c_str());
		}
		else
		{
			Msg(eDLL_T::SERVER, "[SkyhookStats] Match report synced to D1: %s\n", resp.c_str());
			for (uint64_t sid : playerIds)
				FetchPlayerProfileAsync(sid);
		}
		if (onDone)
			onDone(ok, ok ? resp : (err.empty() ? resp : err));
	}).detach();
}

void CStatsClient::SavePlayerLoadoutAsync(uint64_t steamId, const std::string& loadoutJson, std::function<void(bool ok)> onDone)
{
	if (steamId == 0 || loadoutJson.empty())
	{
		if (onDone) onDone(false);
		return;
	}

	SaveLocalLoadout(steamId, loadoutJson);

	{
		std::lock_guard<std::mutex> lock(m_Mutex);
		m_Profiles[steamId].steamId = steamId;
		m_Profiles[steamId].loadoutJson = loadoutJson;
	}

	if (!IsEnabled())
	{
		if (onDone) onDone(true); // saved locally
		return;
	}

	const std::string apiKey = GetServerApiKey();
	std::thread([this, steamId, loadoutJson, apiKey, onDone = std::move(onDone)]()
	{
		std::string resp, err;
		long status = 0;
		const bool ok = HttpRequest("PUT", "/v1/player/" + std::to_string(steamId) + "/loadout",
			loadoutJson, apiKey, resp, status, err) && (status == 200);
		if (onDone)
			onDone(ok);
	}).detach();
}

bool CStatsClient::GetCachedProfile(uint64_t steamId, PlayerStatsProfile_t& outProfile) const
{
	if (steamId == 0)
		return false;

	std::lock_guard<std::mutex> lock(m_Mutex);
	auto it = m_Profiles.find(steamId);
	if (it != m_Profiles.end())
	{
		outProfile = it->second;
		return true;
	}

	PlayerStatsProfile_t localProf;
	if (LoadLocalProfile(steamId, localProf))
	{
		m_Profiles[steamId] = localProf;
		outProfile = std::move(localProf);
		return true;
	}
	return false;
}

std::vector<LeaderboardEntry_t> CStatsClient::GetCachedLeaderboard() const
{
	std::lock_guard<std::mutex> lock(m_Mutex);
	return m_Leaderboard;
}

std::string CStatsClient::GetCachedLeaderboardMetric() const
{
	std::lock_guard<std::mutex> lock(m_Mutex);
	return m_LeaderboardMetric;
}

static std::filesystem::path GetLocalProfilePath(uint64_t steamId)
{
	return std::filesystem::path("platform") / "cfg" / "user" / ("stats_" + std::to_string(steamId) + ".json");
}

static std::filesystem::path GetLocalLastMatchPath(uint64_t steamId)
{
	return std::filesystem::path("platform") / "cfg" / "user" / ("last_match_" + std::to_string(steamId) + ".json");
}

static std::filesystem::path GetLocalLoadoutPath(uint64_t steamId)
{
	return std::filesystem::path("platform") / "cfg" / "user" / ("profile_" + std::to_string(steamId) + ".json");
}

bool CStatsClient::SaveLocalProfile(const PlayerStatsProfile_t& prof) const
{
	if (prof.steamId == 0)
		return false;
	try
	{
		rapidjson::Document doc;
		doc.SetObject();
		auto& alloc = doc.GetAllocator();

		const std::string sidStr = std::to_string(prof.steamId);
		doc.AddMember("steam_id", rapidjson::Value(sidStr.c_str(), alloc), alloc);
		doc.AddMember("persona_name", rapidjson::Value(prof.personaName.c_str(), alloc), alloc);
		doc.AddMember("level", prof.level, alloc);
		doc.AddMember("xp", prof.xp, alloc);
		doc.AddMember("kills", prof.kills, alloc);
		doc.AddMember("deaths", prof.deaths, alloc);
		doc.AddMember("assists", prof.assists, alloc);
		doc.AddMember("knockdowns", prof.knockdowns, alloc);
		doc.AddMember("damage", prof.damage, alloc);
		doc.AddMember("wins", prof.wins, alloc);
		doc.AddMember("top3", prof.top3, alloc);
		doc.AddMember("matches", prof.matches, alloc);
		doc.AddMember("headshots", prof.headshots, alloc);
		doc.AddMember("revives", prof.revives, alloc);
		doc.AddMember("respawns", prof.respawns, alloc);
		doc.AddMember("playtime_sec", prof.playtimeSec, alloc);
		doc.AddMember("ranked_rp", prof.rankedRP, alloc);
		doc.AddMember("ranked_rp_peak", prof.rankedRPPeak, alloc);
		doc.AddMember("ranked_matches", prof.rankedMatches, alloc);
		doc.AddMember("ranked_wins", prof.rankedWins, alloc);
		doc.AddMember("ranked_top5", prof.rankedTop5, alloc);
		doc.AddMember("ranked_kills", prof.rankedKills, alloc);
		doc.AddMember("ranked_deaths", prof.rankedDeaths, alloc);
		doc.AddMember("ranked_assists", prof.rankedAssists, alloc);
		doc.AddMember("ranked_damage", prof.rankedDamage, alloc);
		doc.AddMember("ranked_ladder_pos", prof.rankedLadderPos, alloc);

		rapidjson::Value legArr(rapidjson::kArrayType);
		for (const auto& le : prof.legends)
		{
			rapidjson::Value lo(rapidjson::kObjectType);
			lo.AddMember("legend", rapidjson::Value(le.legend.c_str(), alloc), alloc);
			lo.AddMember("kills", le.kills, alloc);
			lo.AddMember("deaths", le.deaths, alloc);
			lo.AddMember("assists", le.assists, alloc);
			lo.AddMember("knockdowns", le.knockdowns, alloc);
			lo.AddMember("damage", le.damage, alloc);
			lo.AddMember("wins", le.wins, alloc);
			lo.AddMember("matches", le.matches, alloc);
			lo.AddMember("revives", le.revives, alloc);
			lo.AddMember("playtime_sec", le.playtimeSec, alloc);
			legArr.PushBack(lo, alloc);
		}
		doc.AddMember("legends", legArr, alloc);

		rapidjson::Value wepArr(rapidjson::kArrayType);
		for (const auto& we : prof.weapons)
		{
			rapidjson::Value wo(rapidjson::kObjectType);
			wo.AddMember("weapon", rapidjson::Value(we.weapon.c_str(), alloc), alloc);
			wo.AddMember("kills", we.kills, alloc);
			wo.AddMember("damage", we.damage, alloc);
			wo.AddMember("headshots", we.headshots, alloc);
			wepArr.PushBack(wo, alloc);
		}
		doc.AddMember("weapons", wepArr, alloc);

		rapidjson::StringBuffer sb;
		JSON_DocumentToBufferDeserialize(doc, sb);

		const auto path = GetLocalProfilePath(prof.steamId);
		std::filesystem::create_directories(path.parent_path());
		std::ofstream ofs(path, std::ios::binary | std::ios::trunc);
		if (!ofs.is_open())
			return false;
		ofs.write(sb.GetString(), static_cast<std::streamsize>(sb.GetSize()));
		return true;
	}
	catch (...)
	{
		return false;
	}
}

bool CStatsClient::LoadLocalProfile(uint64_t steamId, PlayerStatsProfile_t& outProf) const
{
	if (steamId == 0)
		return false;
	try
	{
		const auto path = GetLocalProfilePath(steamId);
		std::ifstream ifs(path, std::ios::binary);
		if (!ifs.is_open())
			return false;
		const std::string raw((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
		rapidjson::Document doc;
		doc.Parse(raw.c_str(), raw.size());
		if (doc.HasParseError() || !doc.IsObject())
			return false;

		outProf = PlayerStatsProfile_t{};
		outProf.steamId = steamId;
		outProf.loaded = true;
		outProf.found = true;
		outProf.personaName = JsonGetStrOr(doc, "persona_name");
		outProf.xp = JsonGetIntOr(doc, "xp");
		outProf.level = (std::max)(1, JsonGetIntOr(doc, "level", StatsLevelFromXp(outProf.xp)));
		outProf.kills = JsonGetIntOr(doc, "kills");
		outProf.deaths = JsonGetIntOr(doc, "deaths");
		outProf.assists = JsonGetIntOr(doc, "assists");
		outProf.knockdowns = JsonGetIntOr(doc, "knockdowns");
		outProf.damage = JsonGetIntOr(doc, "damage");
		outProf.wins = JsonGetIntOr(doc, "wins");
		outProf.top3 = JsonGetIntOr(doc, "top3");
		outProf.matches = JsonGetIntOr(doc, "matches");
		outProf.headshots = JsonGetIntOr(doc, "headshots");
		outProf.revives = JsonGetIntOr(doc, "revives");
		outProf.respawns = JsonGetIntOr(doc, "respawns");
		outProf.playtimeSec = JsonGetIntOr(doc, "playtime_sec");
		outProf.rankedRP = JsonGetIntOr(doc, "ranked_rp");
		outProf.rankedRPPeak = (std::max)(outProf.rankedRP, JsonGetIntOr(doc, "ranked_rp_peak"));
		outProf.rankedMatches = JsonGetIntOr(doc, "ranked_matches");
		outProf.rankedWins = JsonGetIntOr(doc, "ranked_wins");
		outProf.rankedTop5 = JsonGetIntOr(doc, "ranked_top5");
		outProf.rankedKills = JsonGetIntOr(doc, "ranked_kills");
		outProf.rankedDeaths = JsonGetIntOr(doc, "ranked_deaths");
		outProf.rankedAssists = JsonGetIntOr(doc, "ranked_assists");
		outProf.rankedDamage = JsonGetIntOr(doc, "ranked_damage");
		outProf.rankedLadderPos = JsonGetIntOr(doc, "ranked_ladder_pos");
		outProf.loadoutJson = LoadLocalLoadout(steamId);

		if (doc.HasMember("legends") && doc["legends"].IsArray())
		{
			for (const auto& lv : doc["legends"].GetArray())
			{
				if (!lv.IsObject()) continue;
				LegendStatsEntry_t le;
				le.legend = JsonGetStrOr(lv, "legend");
				le.kills = JsonGetIntOr(lv, "kills");
				le.deaths = JsonGetIntOr(lv, "deaths");
				le.assists = JsonGetIntOr(lv, "assists");
				le.knockdowns = JsonGetIntOr(lv, "knockdowns");
				le.damage = JsonGetIntOr(lv, "damage");
				le.wins = JsonGetIntOr(lv, "wins");
				le.matches = JsonGetIntOr(lv, "matches");
				le.revives = JsonGetIntOr(lv, "revives");
				le.playtimeSec = JsonGetIntOr(lv, "playtime_sec");
				outProf.legends.push_back(std::move(le));
			}
		}

		if (doc.HasMember("weapons") && doc["weapons"].IsArray())
		{
			for (const auto& wv : doc["weapons"].GetArray())
			{
				if (!wv.IsObject()) continue;
				WeaponStatsEntry_t we;
				we.weapon = JsonGetStrOr(wv, "weapon");
				we.kills = JsonGetIntOr(wv, "kills");
				we.damage = JsonGetIntOr(wv, "damage");
				we.headshots = JsonGetIntOr(wv, "headshots");
				if (!we.weapon.empty())
					outProf.weapons.push_back(std::move(we));
			}
		}
		return true;
	}
	catch (...)
	{
		return false;
	}
}

void CStatsClient::SetLastMatchSummaryFromJson(const std::string& jsonBody)
{
	if (jsonBody.empty())
		return;

	rapidjson::Document doc;
	doc.Parse(jsonBody.c_str(), jsonBody.size());
	if (doc.HasParseError() || !doc.IsObject())
		return;

	LastMatchSummary_t s;
	s.hasSummary = true;
	s.unseen = JsonGetBoolOr(doc, "unseen", true);

	const std::string sidStr = JsonGetStrOr(doc, "steam_id");
	if (sidStr.size() == 17)
		s.steamId = std::strtoull(sidStr.c_str(), nullptr, 10);
	if (s.steamId == 0)
		return;

	s.timestamp = JsonGetInt64Or(doc, "timestamp", static_cast<int64_t>(std::time(nullptr)));

	// On a listen host, the server already wrote the richer summary into g_StatsClient;
	// ignore the duplicate client RPC summary if a server summary was recorded within 5s.
	if (JsonGetStrOr(doc, "source") == "client")
	{
		std::lock_guard<std::mutex> lock(m_Mutex);
		auto it = m_LastMatches.find(s.steamId);
		if (it != m_LastMatches.end() && it->second.hasSummary && !it->second.matchId.empty() &&
			std::llabs(s.timestamp - it->second.timestamp) <= 5)
		{
			return;
		}
	}
	s.matchId = JsonGetStrOr(doc, "match_id");
	s.map = JsonGetStrOr(doc, "map");
	s.playlist = JsonGetStrOr(doc, "playlist");
	s.characterGuid = JsonGetStrOr(doc, "character_guid");
	s.legendRef = JsonGetStrOr(doc, "legend");
	s.placement = (std::max)(1, JsonGetIntOr(doc, "placement", 1));
	s.totalSquads = (std::max)(1, JsonGetIntOr(doc, "total_squads", 2));
	s.totalPlayers = (std::max)(1, JsonGetIntOr(doc, "total_players", s.totalSquads));
	s.won = JsonGetBoolOr(doc, "won", s.placement == 1);
	s.kills = JsonGetIntOr(doc, "kills");
	s.deaths = JsonGetIntOr(doc, "deaths");
	s.assists = JsonGetIntOr(doc, "assists");
	s.knockdowns = JsonGetIntOr(doc, "knockdowns");
	s.damage = JsonGetIntOr(doc, "damage");
	s.revives = JsonGetIntOr(doc, "revives");
	s.respawns = JsonGetIntOr(doc, "respawns");
	s.survivalSec = (std::max)(1, JsonGetIntOr(doc, "survival_sec", 1));
	s.xpEarned = JsonGetIntOr(doc, "xp_earned");
	s.previousXP = JsonGetIntOr(doc, "previous_xp");
	s.newXP = JsonGetIntOr(doc, "new_xp", s.previousXP + s.xpEarned);
	s.isRanked = JsonGetBoolOr(doc, "is_ranked", false);
	s.rankedScorePrev = JsonGetIntOr(doc, "ranked_score_prev", 0);
	s.rankedScoreNew = JsonGetIntOr(doc, "ranked_score_new", s.rankedScorePrev);

	if (doc.HasMember("xp_match") && doc["xp_match"].IsArray())
	{
		const auto arr = doc["xp_match"].GetArray();
		for (rapidjson::SizeType i = 0; i < arr.Size() && i < 20; ++i)
			s.xpMatch[i] = arr[i].IsInt() ? arr[i].GetInt() : 0;
	}
	if (doc.HasMember("xp_count") && doc["xp_count"].IsArray())
	{
		const auto arr = doc["xp_count"].GetArray();
		for (rapidjson::SizeType i = 0; i < arr.Size() && i < 20; ++i)
			s.xpCount[i] = arr[i].IsInt() ? arr[i].GetInt() : 0;
	}
	if (doc.HasMember("squad") && doc["squad"].IsArray())
	{
		for (const auto& sm : doc["squad"].GetArray())
		{
			if (!sm.IsObject() || s.squad.size() >= 3)
				continue;
			LastMatchSquadMember_t m;
			m.name = JsonGetStrOr(sm, "name");
			m.characterGuid = JsonGetStrOr(sm, "character_guid");
			m.platformUid = JsonGetStrOr(sm, "platform_uid");
			m.kills = JsonGetIntOr(sm, "kills");
			m.damage = JsonGetIntOr(sm, "damage");
			m.survivalSec = JsonGetIntOr(sm, "survival_sec");
			m.revives = JsonGetIntOr(sm, "revives");
			m.respawns = JsonGetIntOr(sm, "respawns");
			s.squad.push_back(std::move(m));
		}
	}

	SetLastMatchSummary(s);
}

void CStatsClient::SetLastMatchSummary(const LastMatchSummary_t& summary)
{
	if (summary.steamId == 0 || !summary.hasSummary)
		return;

	SaveLocalLastMatch(summary);
	std::lock_guard<std::mutex> lock(m_Mutex);
	m_LastMatches[summary.steamId] = summary;
}

bool CStatsClient::GetLastMatchSummary(uint64_t steamId, LastMatchSummary_t& outSummary) const
{
	if (steamId == 0)
		return false;

	std::lock_guard<std::mutex> lock(m_Mutex);
	auto it = m_LastMatches.find(steamId);
	if (it != m_LastMatches.end() && it->second.hasSummary)
	{
		outSummary = it->second;
		return true;
	}

	LastMatchSummary_t diskSummary;
	if (LoadLocalLastMatch(steamId, diskSummary))
	{
		// When cold-loading a previous session's summary from disk, keep it viewable via [TAB]
		// without auto-opening PostGameMenu on initial game boot.
		diskSummary.unseen = false;
		m_LastMatches[steamId] = diskSummary;
		outSummary = std::move(diskSummary);
		return true;
	}
	return false;
}

void CStatsClient::MarkLastMatchViewed(uint64_t steamId)
{
	if (steamId == 0)
		return;

	LastMatchSummary_t copy;
	bool shouldSave = false;
	{
		std::lock_guard<std::mutex> lock(m_Mutex);
		auto it = m_LastMatches.find(steamId);
		if (it != m_LastMatches.end())
		{
			it->second.unseen = false;
			copy = it->second;
			shouldSave = true;
		}
	}
	if (shouldSave)
		SaveLocalLastMatch(copy);
}

bool CStatsClient::SaveLocalLastMatch(const LastMatchSummary_t& s) const
{
	if (s.steamId == 0 || !s.hasSummary)
		return false;
	try
	{
		rapidjson::Document doc;
		doc.SetObject();
		auto& alloc = doc.GetAllocator();

		const std::string sidStr = std::to_string(s.steamId);
		doc.AddMember("steam_id", rapidjson::Value(sidStr.c_str(), alloc), alloc);
		doc.AddMember("unseen", s.unseen, alloc);
		doc.AddMember("timestamp", s.timestamp, alloc);
		doc.AddMember("match_id", rapidjson::Value(s.matchId.c_str(), alloc), alloc);
		doc.AddMember("map", rapidjson::Value(s.map.c_str(), alloc), alloc);
		doc.AddMember("playlist", rapidjson::Value(s.playlist.c_str(), alloc), alloc);
		doc.AddMember("character_guid", rapidjson::Value(s.characterGuid.c_str(), alloc), alloc);
		doc.AddMember("legend", rapidjson::Value(s.legendRef.c_str(), alloc), alloc);
		doc.AddMember("placement", s.placement, alloc);
		doc.AddMember("total_squads", s.totalSquads, alloc);
		doc.AddMember("total_players", s.totalPlayers, alloc);
		doc.AddMember("won", s.won, alloc);
		doc.AddMember("kills", s.kills, alloc);
		doc.AddMember("deaths", s.deaths, alloc);
		doc.AddMember("assists", s.assists, alloc);
		doc.AddMember("knockdowns", s.knockdowns, alloc);
		doc.AddMember("damage", s.damage, alloc);
		doc.AddMember("revives", s.revives, alloc);
		doc.AddMember("respawns", s.respawns, alloc);
		doc.AddMember("survival_sec", s.survivalSec, alloc);
		doc.AddMember("xp_earned", s.xpEarned, alloc);
		doc.AddMember("previous_xp", s.previousXP, alloc);
		doc.AddMember("new_xp", s.newXP, alloc);
		doc.AddMember("is_ranked", s.isRanked, alloc);
		doc.AddMember("ranked_score_prev", s.rankedScorePrev, alloc);
		doc.AddMember("ranked_score_new", s.rankedScoreNew, alloc);

		rapidjson::Value xpMatchArr(rapidjson::kArrayType);
		rapidjson::Value xpCountArr(rapidjson::kArrayType);
		for (int i = 0; i < 20; ++i)
		{
			xpMatchArr.PushBack(s.xpMatch[i], alloc);
			xpCountArr.PushBack(s.xpCount[i], alloc);
		}
		doc.AddMember("xp_match", xpMatchArr, alloc);
		doc.AddMember("xp_count", xpCountArr, alloc);

		rapidjson::Value squadArr(rapidjson::kArrayType);
		for (const auto& m : s.squad)
		{
			rapidjson::Value mo(rapidjson::kObjectType);
			mo.AddMember("name", rapidjson::Value(m.name.c_str(), alloc), alloc);
			mo.AddMember("character_guid", rapidjson::Value(m.characterGuid.c_str(), alloc), alloc);
			mo.AddMember("platform_uid", rapidjson::Value(m.platformUid.c_str(), alloc), alloc);
			mo.AddMember("kills", m.kills, alloc);
			mo.AddMember("damage", m.damage, alloc);
			mo.AddMember("survival_sec", m.survivalSec, alloc);
			mo.AddMember("revives", m.revives, alloc);
			mo.AddMember("respawns", m.respawns, alloc);
			squadArr.PushBack(mo, alloc);
		}
		doc.AddMember("squad", squadArr, alloc);

		rapidjson::StringBuffer sb;
		JSON_DocumentToBufferDeserialize(doc, sb);

		const auto path = GetLocalLastMatchPath(s.steamId);
		std::filesystem::create_directories(path.parent_path());
		std::ofstream ofs(path, std::ios::binary | std::ios::trunc);
		if (!ofs.is_open())
			return false;
		ofs.write(sb.GetString(), static_cast<std::streamsize>(sb.GetSize()));
		return true;
	}
	catch (...)
	{
		return false;
	}
}

bool CStatsClient::LoadLocalLastMatch(uint64_t steamId, LastMatchSummary_t& outSummary) const
{
	if (steamId == 0)
		return false;
	try
	{
		const auto path = GetLocalLastMatchPath(steamId);
		std::ifstream ifs(path, std::ios::binary);
		if (!ifs.is_open())
			return false;
		const std::string raw((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
		rapidjson::Document doc;
		doc.Parse(raw.c_str(), raw.size());
		if (doc.HasParseError() || !doc.IsObject())
			return false;

		outSummary = LastMatchSummary_t{};
		outSummary.hasSummary = true;
		outSummary.steamId = steamId;
		outSummary.unseen = false;
		outSummary.timestamp = JsonGetInt64Or(doc, "timestamp", static_cast<int64_t>(std::time(nullptr)));
		outSummary.matchId = JsonGetStrOr(doc, "match_id");
		outSummary.map = JsonGetStrOr(doc, "map");
		outSummary.playlist = JsonGetStrOr(doc, "playlist");
		outSummary.characterGuid = JsonGetStrOr(doc, "character_guid");
		outSummary.legendRef = JsonGetStrOr(doc, "legend");
		outSummary.placement = (std::max)(1, JsonGetIntOr(doc, "placement", 1));
		outSummary.totalSquads = (std::max)(1, JsonGetIntOr(doc, "total_squads", 2));
		outSummary.totalPlayers = (std::max)(1, JsonGetIntOr(doc, "total_players", outSummary.totalSquads));
		outSummary.won = JsonGetBoolOr(doc, "won", outSummary.placement == 1);
		outSummary.kills = JsonGetIntOr(doc, "kills");
		outSummary.deaths = JsonGetIntOr(doc, "deaths");
		outSummary.assists = JsonGetIntOr(doc, "assists");
		outSummary.knockdowns = JsonGetIntOr(doc, "knockdowns");
		outSummary.damage = JsonGetIntOr(doc, "damage");
		outSummary.revives = JsonGetIntOr(doc, "revives");
		outSummary.respawns = JsonGetIntOr(doc, "respawns");
		outSummary.survivalSec = (std::max)(1, JsonGetIntOr(doc, "survival_sec", 1));
		outSummary.xpEarned = JsonGetIntOr(doc, "xp_earned");
		outSummary.previousXP = JsonGetIntOr(doc, "previous_xp");
		outSummary.newXP = JsonGetIntOr(doc, "new_xp", outSummary.previousXP + outSummary.xpEarned);
		outSummary.isRanked = JsonGetBoolOr(doc, "is_ranked", false);
		outSummary.rankedScorePrev = JsonGetIntOr(doc, "ranked_score_prev", 0);
		outSummary.rankedScoreNew = JsonGetIntOr(doc, "ranked_score_new", outSummary.rankedScorePrev);

		if (doc.HasMember("xp_match") && doc["xp_match"].IsArray())
		{
			const auto arr = doc["xp_match"].GetArray();
			for (rapidjson::SizeType i = 0; i < arr.Size() && i < 20; ++i)
				outSummary.xpMatch[i] = arr[i].IsInt() ? arr[i].GetInt() : 0;
		}
		if (doc.HasMember("xp_count") && doc["xp_count"].IsArray())
		{
			const auto arr = doc["xp_count"].GetArray();
			for (rapidjson::SizeType i = 0; i < arr.Size() && i < 20; ++i)
				outSummary.xpCount[i] = arr[i].IsInt() ? arr[i].GetInt() : 0;
		}
		if (doc.HasMember("squad") && doc["squad"].IsArray())
		{
			for (const auto& sm : doc["squad"].GetArray())
			{
				if (!sm.IsObject() || outSummary.squad.size() >= 3)
					continue;
				LastMatchSquadMember_t m;
				m.name = JsonGetStrOr(sm, "name");
				m.characterGuid = JsonGetStrOr(sm, "character_guid");
				m.platformUid = JsonGetStrOr(sm, "platform_uid");
				m.kills = JsonGetIntOr(sm, "kills");
				m.damage = JsonGetIntOr(sm, "damage");
				m.survivalSec = JsonGetIntOr(sm, "survival_sec");
				m.revives = JsonGetIntOr(sm, "revives");
				m.respawns = JsonGetIntOr(sm, "respawns");
				outSummary.squad.push_back(std::move(m));
			}
		}
		return true;
	}
	catch (...)
	{
		return false;
	}
}

bool CStatsClient::SaveLocalLoadout(uint64_t steamId, const std::string& loadoutJson)
{
	try
	{
		const auto path = GetLocalLoadoutPath(steamId);
		std::filesystem::create_directories(path.parent_path());
		std::ofstream ofs(path, std::ios::binary | std::ios::trunc);
		if (!ofs.is_open())
			return false;
		ofs.write(loadoutJson.data(), static_cast<std::streamsize>(loadoutJson.size()));
		return true;
	}
	catch (...)
	{
		return false;
	}
}

std::string CStatsClient::LoadLocalLoadout(uint64_t steamId) const
{
	try
	{
		const auto path = GetLocalLoadoutPath(steamId);
		std::ifstream ifs(path, std::ios::binary);
		if (!ifs.is_open())
			return {};
		return std::string((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
	}
	catch (...)
	{
		return {};
	}
}

std::string CStatsClient::GetPlayerLoadoutSlot(uint64_t steamId, const std::string& slotKey) const
{
	if (steamId == 0 || slotKey.empty())
		return {};

	std::string rawJson;
	{
		std::lock_guard<std::mutex> lock(m_Mutex);
		auto it = m_Profiles.find(steamId);
		if (it != m_Profiles.end() && !it->second.loadoutJson.empty())
			rawJson = it->second.loadoutJson;
	}
	if (rawJson.empty())
		rawJson = LoadLocalLoadout(steamId);
	if (rawJson.empty())
		return {};

	rapidjson::Document doc;
	doc.Parse(rawJson.c_str(), rawJson.size());
	if (doc.HasParseError() || !doc.IsObject())
		return {};

	auto it = doc.FindMember(slotKey.c_str());
	if (it != doc.MemberEnd() && it->value.IsString())
		return std::string(it->value.GetString(), it->value.GetStringLength());
	return {};
}

void CStatsClient::SetPlayerLoadoutSlotAsync(uint64_t steamId, const std::string& slotKey, const std::string& itemGuid)
{
	if (steamId == 0 || slotKey.empty() || itemGuid.empty())
		return;

	std::string updatedFullJson;
	{
		std::lock_guard<std::mutex> lock(m_Mutex);
		auto& prof = m_Profiles[steamId];
		prof.steamId = steamId;
		if (prof.loadoutJson.empty())
			prof.loadoutJson = LoadLocalLoadout(steamId);

		rapidjson::Document doc;
		if (!prof.loadoutJson.empty())
			doc.Parse(prof.loadoutJson.c_str(), prof.loadoutJson.size());
		if (doc.HasParseError() || !doc.IsObject())
			doc.SetObject();

		auto& alloc = doc.GetAllocator();
		auto it = doc.FindMember(slotKey.c_str());
		if (it != doc.MemberEnd())
			it->value.SetString(itemGuid.c_str(), static_cast<rapidjson::SizeType>(itemGuid.size()), alloc);
		else
			doc.AddMember(
				rapidjson::Value(slotKey.c_str(), static_cast<rapidjson::SizeType>(slotKey.size()), alloc),
				rapidjson::Value(itemGuid.c_str(), static_cast<rapidjson::SizeType>(itemGuid.size()), alloc),
				alloc);

		rapidjson::StringBuffer sb;
		JSON_DocumentToBufferDeserialize(doc, sb);
		updatedFullJson.assign(sb.GetString(), sb.GetSize());
		prof.loadoutJson = updatedFullJson;
	}

	SaveLocalLoadout(steamId, updatedFullJson);

	if (!IsEnabled())
		return;

	// Send just the changed slot patch — Worker merges into existing D1 loadout_json atomically
	rapidjson::Document patchDoc;
	patchDoc.SetObject();
	auto& alloc = patchDoc.GetAllocator();
	patchDoc.AddMember(
		rapidjson::Value(slotKey.c_str(), static_cast<rapidjson::SizeType>(slotKey.size()), alloc),
		rapidjson::Value(itemGuid.c_str(), static_cast<rapidjson::SizeType>(itemGuid.size()), alloc),
		alloc);
	rapidjson::StringBuffer patchSb;
	JSON_DocumentToBufferDeserialize(patchDoc, patchSb);
	const std::string patchJson(patchSb.GetString(), patchSb.GetSize());

	const std::string apiKey = GetServerApiKey();
	std::thread([this, steamId, patchJson, apiKey]()
	{
		std::string resp, err;
		long status = 0;
		const bool ok = HttpRequest("PUT", "/v1/player/" + std::to_string(steamId) + "/loadout",
			patchJson, apiKey, resp, status, err) && (status == 200);
		if (!ok)
		{
			Warning(eDLL_T::SERVER, "[SkyhookStats] Failed to sync loadout slot to D1 (HTTP %ld): %s %s\n",
				status, err.c_str(), resp.c_str());
		}
	}).detach();
}

void CStatsClient::SetPlayerLoadoutSlotsBatchJsonAsync(uint64_t steamId, const std::string& patchJson)
{
	if (steamId == 0 || patchJson.empty())
		return;

	rapidjson::Document patchDoc;
	patchDoc.Parse(patchJson.c_str(), patchJson.size());
	if (patchDoc.HasParseError() || !patchDoc.IsObject() || patchDoc.MemberCount() == 0)
		return;

	std::string updatedFullJson;
	std::string cleanPatchJson;
	{
		std::lock_guard<std::mutex> lock(m_Mutex);
		auto& prof = m_Profiles[steamId];
		prof.steamId = steamId;
		if (prof.loadoutJson.empty())
			prof.loadoutJson = LoadLocalLoadout(steamId);

		rapidjson::Document doc;
		if (!prof.loadoutJson.empty())
			doc.Parse(prof.loadoutJson.c_str(), prof.loadoutJson.size());
		if (doc.HasParseError() || !doc.IsObject())
			doc.SetObject();

		auto& alloc = doc.GetAllocator();
		rapidjson::Document outPatch;
		outPatch.SetObject();
		auto& pAlloc = outPatch.GetAllocator();

		for (auto it = patchDoc.MemberBegin(); it != patchDoc.MemberEnd(); ++it)
		{
			if (!it->name.IsString() || !it->value.IsString())
				continue;
			const char* k = it->name.GetString();
			const rapidjson::SizeType kLen = it->name.GetStringLength();
			const char* v = it->value.GetString();
			const rapidjson::SizeType vLen = it->value.GetStringLength();
			if (kLen == 0 || vLen == 0)
				continue;

			auto existing = doc.FindMember(k);
			if (existing != doc.MemberEnd())
				existing->value.SetString(v, vLen, alloc);
			else
				doc.AddMember(rapidjson::Value(k, kLen, alloc), rapidjson::Value(v, vLen, alloc), alloc);

			outPatch.AddMember(rapidjson::Value(k, kLen, pAlloc), rapidjson::Value(v, vLen, pAlloc), pAlloc);
		}

		if (outPatch.MemberCount() == 0)
			return;

		rapidjson::StringBuffer sb;
		JSON_DocumentToBufferDeserialize(doc, sb);
		updatedFullJson.assign(sb.GetString(), sb.GetSize());
		prof.loadoutJson = updatedFullJson;

		rapidjson::StringBuffer psb;
		JSON_DocumentToBufferDeserialize(outPatch, psb);
		cleanPatchJson.assign(psb.GetString(), psb.GetSize());
	}

	SaveLocalLoadout(steamId, updatedFullJson);

	if (!IsEnabled())
		return;

	const std::string apiKey = GetServerApiKey();
	std::thread([this, steamId, cleanPatchJson, apiKey]()
	{
		std::string resp, err;
		long status = 0;
		const bool ok = HttpRequest("PUT", "/v1/player/" + std::to_string(steamId) + "/loadout",
			cleanPatchJson, apiKey, resp, status, err) && (status == 200);
		if (!ok)
		{
			Warning(eDLL_T::SERVER, "[SkyhookStats] Failed to sync loadout batch to D1 (HTTP %ld): %s %s\n",
				status, err.c_str(), resp.c_str());
		}
	}).detach();
}
