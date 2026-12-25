#pragma once

#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

struct LegendStatsEntry_t
{
	std::string legend;
	int kills = 0;
	int deaths = 0;
	int assists = 0;
	int knockdowns = 0;
	int damage = 0;
	int wins = 0;
	int matches = 0;
	int revives = 0;
	int playtimeSec = 0;
};

struct WeaponStatsEntry_t
{
	std::string weapon;
	int kills = 0;
	int damage = 0;
	int headshots = 0;
};

struct PlayerStatsProfile_t
{
	uint64_t steamId = 0;
	bool loaded = false;
	bool found = false;
	std::string personaName;
	int level = 1;
	int xp = 0;
	int kills = 0;
	int deaths = 0;
	int assists = 0;
	int knockdowns = 0;
	int damage = 0;
	int wins = 0;
	int top3 = 0;
	int matches = 0;
	int headshots = 0;
	int revives = 0;
	int respawns = 0;
	int playtimeSec = 0;
	int rankedRP = 0;
	int rankedRPPeak = 0;
	int rankedMatches = 0;
	int rankedWins = 0;
	int rankedTop5 = 0;
	int rankedKills = 0;
	int rankedDeaths = 0;
	int rankedAssists = 0;
	int rankedDamage = 0;
	int rankedLadderPos = 0;
	std::string loadoutJson;
	bool banned = false;
	std::string banReason;
	std::vector<LegendStatsEntry_t> legends;
	std::vector<WeaponStatsEntry_t> weapons;
};

struct LeaderboardEntry_t
{
	uint64_t steamId = 0;
	std::string personaName;
	int level = 1;
	int xp = 0;
	int kills = 0;
	int deaths = 0;
	int wins = 0;
	int damage = 0;
	int matches = 0;
	std::string legend;
};

struct MatchPlayerStatsReport_t
{
	uint64_t steamId = 0;
	std::string personaName;
	std::string legend;
	int team = -1;
	int placement = 0;
	int kills = 0;
	int deaths = 0;
	int assists = 0;
	int knockdowns = 0;
	int damage = 0;
	int headshots = 0;
	int revives = 0;
	int respawns = 0;
	int survivalSec = 0;
	bool won = false;
};

struct MatchReport_t
{
	std::string map;
	std::string playlist;
	int durationSec = 0;
	int winnerTeam = -1;
	std::vector<MatchPlayerStatsReport_t> players;
};

struct LastMatchSquadMember_t
{
	std::string name;
	std::string characterGuid;
	std::string platformUid;
	int kills = 0;
	int damage = 0;
	int survivalSec = 0;
	int revives = 0;
	int respawns = 0;
};

struct LastMatchSummary_t
{
	bool hasSummary = false;
	bool unseen = false;
	uint64_t steamId = 0;
	int64_t timestamp = 0;
	std::string matchId;
	std::string map;
	std::string playlist;
	std::string characterGuid;
	std::string legendRef;
	int placement = 1;
	int totalSquads = 2;
	int totalPlayers = 2;
	bool won = false;
	int kills = 0;
	int deaths = 0;
	int assists = 0;
	int knockdowns = 0;
	int damage = 0;
	int revives = 0;
	int respawns = 0;
	int survivalSec = 0;
	int xpEarned = 0;
	int previousXP = 0;
	int newXP = 0;
	bool isRanked = false;
	int rankedScorePrev = 0;
	int rankedScoreNew = 0;
	int xpMatch[20] = {};
	int xpCount[20] = {};
	std::vector<LastMatchSquadMember_t> squad;
};

class CStatsClient
{
public:
	bool IsEnabled() const;
	std::string GetBaseUrl() const;
	std::string GetServerApiKey() const;

	// Async fetches (run on detached worker threads; callbacks invoked on worker thread — dispatch to g_TaskQueue if touching engine/UI).
	void FetchPlayerProfileAsync(uint64_t steamId, std::function<void(const PlayerStatsProfile_t&)> onDone = {});
	void CheckPlayerBanAsync(uint64_t steamId, std::function<void(bool banned, const std::string& reason)> onDone);
	void FetchLeaderboardAsync(const std::string& metric = "kills", const std::string& legend = "", int limit = 25,
		std::function<void(const std::vector<LeaderboardEntry_t>&)> onDone = {});

	void SubmitMatchReportAsync(const MatchReport_t& report, std::function<void(bool ok, const std::string& msg)> onDone = {});
	void SubmitMatchReportJsonAsync(const std::string& jsonBody, std::function<void(bool ok, const std::string& msg)> onDone = {});
	void SavePlayerLoadoutAsync(uint64_t steamId, const std::string& loadoutJson, std::function<void(bool ok)> onDone = {});

	bool GetCachedProfile(uint64_t steamId, PlayerStatsProfile_t& outProfile) const;
	std::vector<LeaderboardEntry_t> GetCachedLeaderboard() const;
	std::string GetCachedLeaderboardMetric() const;

	// Last-match summary (drives native Apex PostGameMenu across mp_lobby reloads)
	void SetLastMatchSummaryFromJson(const std::string& jsonBody);
	void SetLastMatchSummary(const LastMatchSummary_t& summary);
	bool GetLastMatchSummary(uint64_t steamId, LastMatchSummary_t& outSummary) const;
	void MarkLastMatchViewed(uint64_t steamId);

	// Local fallback persistence (platform/cfg/user/stats_<steamId>.json & last_match_<steamId>.json)
	bool SaveLocalProfile(const PlayerStatsProfile_t& profile) const;
	bool LoadLocalProfile(uint64_t steamId, PlayerStatsProfile_t& outProfile) const;
	bool SaveLocalLastMatch(const LastMatchSummary_t& summary) const;
	bool LoadLocalLastMatch(uint64_t steamId, LastMatchSummary_t& outSummary) const;

	// Local fallback loadout persistence (platform/cfg/user/profile_<steamId>.json)
	bool SaveLocalLoadout(uint64_t steamId, const std::string& loadoutJson);
	std::string LoadLocalLoadout(uint64_t steamId) const;
	std::string GetPlayerLoadoutSlot(uint64_t steamId, const std::string& slotKey) const;
	void SetPlayerLoadoutSlotAsync(uint64_t steamId, const std::string& slotKey, const std::string& itemGuid);
	void SetPlayerLoadoutSlotsBatchJsonAsync(uint64_t steamId, const std::string& patchJson);

private:
	void ApplyOptimisticMatchReportJson(const std::string& jsonBody);
	bool HttpRequest(const char* method, const std::string& path, const std::string& body,
		const std::string& bearerToken, std::string& outResponse, long& outStatus, std::string& outError) const;

	mutable std::mutex m_Mutex;
	mutable std::unordered_map<uint64_t, PlayerStatsProfile_t> m_Profiles;
	mutable std::unordered_map<uint64_t, LastMatchSummary_t> m_LastMatches;
	std::vector<LeaderboardEntry_t> m_Leaderboard;
	std::string m_LeaderboardMetric = "kills";
};

extern CStatsClient g_StatsClient;
