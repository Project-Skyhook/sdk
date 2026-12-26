//=============================================================================//
//
// Purpose: Shared binary protocol, observation/action schema (v2), and pure-C++
//          Actor-Critic MLP policy format for Full-Spectrum Skyhook Survival RL:
//          - Movement, traversal, slide-jumping, doors & building steering
//          - Looting, armor/weapon/attachment upgrades & bin interaction
//          - Ordnance (frag/arc/thermite) & Legend Tactical/Ultimate usage
//          - Fight selection, cover-peeking, healing & third-party pushes
//          - Ring rotation, squad regrouping/reviving & Champion winning
//
//=============================================================================//
#ifndef SKYHOOK_BOT_RL_PROTOCOL_H
#define SKYHOOK_BOT_RL_PROTOCOL_H
#pragma once

#include <cstdint>
#include <cmath>
#include <cstring>
#include <cstdio>
#if defined(_M_X64) || defined(__x86_64__) || defined(__SSE2__)
#include <emmintrin.h>
#endif

namespace SkyhookRL
{
	constexpr uint32_t kPolicyMagic      = 0x4C524B53u; // "SKRL"
	constexpr uint32_t kPolicyVersion    = 3u;          // v3: 96 obs, 160 hidden, 11 modes (+Revive, +World Mobility), 9 micro
	constexpr uint32_t kPacketMagic      = 0x50524B53u; // "SKRP"
	constexpr uint16_t kDefaultPort      = 27950u;

	constexpr int kObsDim                = 96;
	constexpr int kHiddenDim             = 160;
	constexpr int kNumModes              = 11;
	constexpr int kNumMicro              = 9;
	constexpr int kMaxBotsPerPacket      = 64;

	enum BotMobilityType_e : uint8_t
	{
		MOBILITY_NONE      = 0,
		MOBILITY_ZIPLINE   = 1, // Horizontal / angled map or Pathfinder zipline
		MOBILITY_ZIP_TOWER = 2, // Vertical redeploy balloon / jump tower
		MOBILITY_JUMPPAD   = 3, // Octane jump pad, map pad, or World's Edge geyser
		MOBILITY_PORTAL    = 4, // Warp gate, Phase Runner, or Wraith phase tunnel
	};

	enum BotRLMode_e : uint8_t
	{
		RL_MODE_PUSH         = 0,  // Aggressive combat close/swing (cracked enemies)
		RL_MODE_COVER_PEEK   = 1,  // Play 3D cover-peek rhythm
		RL_MODE_STRAFE_DUEL  = 2,  // Hold optimal range & strafe/beam
		RL_MODE_RETREAT_HEAL = 3,  // Break LOS behind cover & heal/shield
		RL_MODE_LOOT         = 4,  // Loot weapons, armor, attachments, ammo, bins
		RL_MODE_RING_ROTATE  = 5,  // Rotate early & safely inside next ring
		RL_MODE_ROAM_HUNT    = 6,  // Sweep unvisited POIs across safe zone
		RL_MODE_THIRD_PARTY  = 7,  // Push active nearby firefight between other squads
		RL_MODE_REGROUP      = 8,  // Follow squad leader / regroup with squad
		RL_MODE_REVIVE       = 9,  // Tactical / combat revive of downed squadmate
		RL_MODE_USE_MOBILITY = 10, // Use Zipline, Zip Tower, Jump Pad, Geyser, or Portal
	};

	inline const char* RLModeName(int mode)
	{
		switch (mode)
		{
		case RL_MODE_PUSH:         return "RL:PUSH";
		case RL_MODE_COVER_PEEK:   return "RL:PEEK";
		case RL_MODE_STRAFE_DUEL:  return "RL:DUEL";
		case RL_MODE_RETREAT_HEAL: return "RL:HEAL";
		case RL_MODE_LOOT:         return "RL:LOOT";
		case RL_MODE_RING_ROTATE:  return "RL:RING";
		case RL_MODE_ROAM_HUNT:    return "RL:HUNT";
		case RL_MODE_THIRD_PARTY:  return "RL:3RDP";
		case RL_MODE_REGROUP:      return "RL:TEAM";
		case RL_MODE_REVIVE:       return "RL:REVV";
		case RL_MODE_USE_MOBILITY: return "RL:MOBL";
		default:                   return "RL:NONE";
		}
	}

	// Deterministic context action mask computed identically on server inference,
	// PPO trainer sampling/backprop, and RL Studio visualization.
	// Prevents wasted probability mass & gradients on impossible no-op modes
	// (e.g. choosing MOBL with no zipline/pad nearby, or REVV with no downed ally).
	inline void ComputeModeMask(const float rawObs[kObsDim], bool outMask[kNumModes])
	{
		const bool hasTarget  = (rawObs[18] > 0.5f) || (rawObs[95] > 0.5f);
		const bool hurt       = (rawObs[0] < 0.92f) || (rawObs[2] > 0.10f && rawObs[1] < 0.88f);
		const bool hasMeds    = (rawObs[9] > 0.5f);
		const bool has3P      = (rawObs[33] > 0.5f);
		const bool ringActive = (rawObs[37] > 0.5f);
		const bool outsideCur = ringActive && (rawObs[38] > -0.05f);
		const bool outsideNxt = ringActive && (rawObs[39] > -0.08f);
		const bool hasAlly    = (rawObs[49] > 0.25f);
		const bool allyDowned = (rawObs[51] > 0.5f);
		const bool hasMob     = (rawObs[76] > 0.5f) && (rawObs[81] > 0.22f);

		outMask[RL_MODE_PUSH]         = hasTarget;
		outMask[RL_MODE_COVER_PEEK]   = hasTarget;
		outMask[RL_MODE_STRAFE_DUEL]  = hasTarget;
		outMask[RL_MODE_RETREAT_HEAL] = hurt && (hasMeds || hasTarget);
		// In lootless DM/TDM modes (no BR ring + already combat-ready), mask out LOOT so bots stay focused on fights!
		outMask[RL_MODE_LOOT]         = ringActive || (rawObs[83] < 0.5f);
		outMask[RL_MODE_RING_ROTATE]  = outsideCur || outsideNxt;
		outMask[RL_MODE_ROAM_HUNT]    = true;
		outMask[RL_MODE_THIRD_PARTY]  = has3P;
		outMask[RL_MODE_REGROUP]      = hasAlly;
		outMask[RL_MODE_REVIVE]       = allyDowned;
		outMask[RL_MODE_USE_MOBILITY] = hasMob;
	}

	// Micro action indices:
	// [0] strafeBias   [-1..+1] : Combat strafe OR traversal lateral obstacle/door steer offset
	// [1] pushPull     [-1..+1] : Combat spacing OR traversal sprint/caution drive
	// [2] crouchSlide  [ 0.. 1] : Combat crouch-weave OR sprint->slide-jump movement tech
	// [3] jump         [ 0.. 1] : Combat jump-peek OR obstacle vault/mantle jump
	// [4] ads          [ 0.. 1] : ADS precision vs hipfire speed
	// [5] doorInteract [ 0.. 1] : Open closed door (IN_USE) / kick blocked door (IN_MELEE)
	// [6] ordnance     [ 0.. 1] : Throw Frag / Arc Star / Thermite at threat/cover
	// [7] tactical     [ 0.. 1] : Trigger Legend Tactical ability (OFFHAND1)
	// [8] ultimate     [ 0.. 1] : Trigger Legend Ultimate ability (OFFHAND4)

	enum PacketType_e : uint8_t
	{
		PKT_OBS_BATCH      = 1,
		PKT_ACT_BATCH      = 2,
		PKT_RELOAD_POLICY  = 3,
		PKT_EPISODE_END    = 4,
		PKT_WORLD_SNAPSHOT = 5, // 4 Hz live radar snapshot (bots, ring, map, alive squads) for GUI
	};

#pragma pack(push, 1)
	struct BotObsEntry_t
	{
		uint16_t edict;
		uint8_t  team;
		uint8_t  flags;          // bit 0: done, bit 1: truncated, bit 2: isOpponentLeague
		uint32_t stepId;
		float    reward;
		float    obs[kObsDim];
	};

	struct ObsBatchHeader_t
	{
		uint32_t magic;
		uint8_t  type;
		uint8_t  serverId;
		uint16_t count;
		uint32_t matchId;
		uint32_t tick;
	};

	struct BotActEntry_t
	{
		uint16_t edict;
		uint8_t  mode;           // BotRLMode_e [0..8]
		uint8_t  reserved;
		float    micro[kNumMicro];
	};

	struct ActBatchHeader_t
	{
		uint32_t magic;
		uint8_t  type;
		uint8_t  serverId;
		uint16_t count;
		uint32_t tick;
	};

	struct BotRadarDot_t
	{
		uint16_t edict;
		uint8_t  team;
		uint8_t  mode;        // BotRLMode_e
		uint8_t  hp;          // 0..100
		uint8_t  shield;      // 0..125
		uint8_t  flags;       // b0:LOS, b1:downed, b2:zip, b3:skydive, b4:reviving, b5:opponentLeague
		uint8_t  weaponCount;
		float    x;
		float    y;
		float    z;
		float    yaw;
	};

	struct WorldSnapshotHeader_t
	{
		uint32_t magic;
		uint8_t  type;        // PKT_WORLD_SNAPSHOT
		uint8_t  serverId;
		uint16_t botCount;
		uint32_t matchId;
		uint32_t tick;
		float    matchTime;
		float    ringX;
		float    ringY;
		float    ringRadius;
		float    nextRingX;
		float    nextRingY;
		float    nextRingRadius;
		uint8_t  ringClosing;
		uint8_t  teamsAlive;
		uint8_t  aliveBots;
		uint8_t  reserved;
		char     mapName[32];
	};

	struct PolicyFileHeader_t
	{
		uint32_t magic;
		uint32_t version;
		uint32_t obsDim;
		uint32_t hiddenDim;
		uint32_t numModes;
		uint32_t numMicro;
		uint64_t totalSteps;
		uint32_t totalUpdates;
		float    meanEpisodeReward;
		float    meanKillsPerMatch;
	};
#pragma pack(pop)

	struct PolicyWeights_t
	{
		PolicyFileHeader_t header{};

		float obsMean[kObsDim]{};
		float obsInvStd[kObsDim]{};

		float w1[kHiddenDim * kObsDim]{};
		float b1[kHiddenDim]{};
		float w2[kHiddenDim * kHiddenDim]{};
		float b2[kHiddenDim]{};

		float wMode[kNumModes * kHiddenDim]{};
		float bMode[kNumModes]{};

		float wMicro[kNumMicro * kHiddenDim]{};
		float bMicro[kNumMicro]{};
		float microLogStd[kNumMicro]{};

		float wVal[kHiddenDim]{};
		float bVal = 0.0f;

		bool valid = false;

		void InitIdentityNorm()
		{
			for (int i = 0; i < kObsDim; ++i)
			{
				obsMean[i] = 0.0f;
				obsInvStd[i] = 1.0f;
			}
			for (int i = 0; i < kNumMicro; ++i)
				microLogStd[i] = -0.35f;
		}

		bool SaveToFile(const char* path) const
		{
			FILE* fp = std::fopen(path, "wb");
			if (!fp)
				return false;

			PolicyFileHeader_t h = header;
			h.magic     = kPolicyMagic;
			h.version   = kPolicyVersion;
			h.obsDim    = kObsDim;
			h.hiddenDim = kHiddenDim;
			h.numModes  = kNumModes;
			h.numMicro  = kNumMicro;

			bool ok = true;
			ok = ok && (std::fwrite(&h, sizeof(h), 1, fp) == 1);
			ok = ok && (std::fwrite(obsMean, sizeof(obsMean), 1, fp) == 1);
			ok = ok && (std::fwrite(obsInvStd, sizeof(obsInvStd), 1, fp) == 1);
			ok = ok && (std::fwrite(w1, sizeof(w1), 1, fp) == 1);
			ok = ok && (std::fwrite(b1, sizeof(b1), 1, fp) == 1);
			ok = ok && (std::fwrite(w2, sizeof(w2), 1, fp) == 1);
			ok = ok && (std::fwrite(b2, sizeof(b2), 1, fp) == 1);
			ok = ok && (std::fwrite(wMode, sizeof(wMode), 1, fp) == 1);
			ok = ok && (std::fwrite(bMode, sizeof(bMode), 1, fp) == 1);
			ok = ok && (std::fwrite(wMicro, sizeof(wMicro), 1, fp) == 1);
			ok = ok && (std::fwrite(bMicro, sizeof(bMicro), 1, fp) == 1);
			ok = ok && (std::fwrite(microLogStd, sizeof(microLogStd), 1, fp) == 1);
			ok = ok && (std::fwrite(wVal, sizeof(wVal), 1, fp) == 1);
			ok = ok && (std::fwrite(&bVal, sizeof(bVal), 1, fp) == 1);
			std::fclose(fp);
			return ok;
		}

		bool LoadFromFile(const char* path)
		{
			FILE* fp = std::fopen(path, "rb");
			if (!fp)
				return false;

			PolicyFileHeader_t h{};
			if (std::fread(&h, sizeof(h), 1, fp) != 1 ||
				h.magic != kPolicyMagic ||
				h.version != kPolicyVersion ||
				h.obsDim != kObsDim ||
				h.hiddenDim != kHiddenDim ||
				h.numModes != kNumModes ||
				h.numMicro != kNumMicro)
			{
				std::fclose(fp);
				return false;
			}

			bool ok = true;
			ok = ok && (std::fread(obsMean, sizeof(obsMean), 1, fp) == 1);
			ok = ok && (std::fread(obsInvStd, sizeof(obsInvStd), 1, fp) == 1);
			ok = ok && (std::fread(w1, sizeof(w1), 1, fp) == 1);
			ok = ok && (std::fread(b1, sizeof(b1), 1, fp) == 1);
			ok = ok && (std::fread(w2, sizeof(w2), 1, fp) == 1);
			ok = ok && (std::fread(b2, sizeof(b2), 1, fp) == 1);
			ok = ok && (std::fread(wMode, sizeof(wMode), 1, fp) == 1);
			ok = ok && (std::fread(bMode, sizeof(bMode), 1, fp) == 1);
			ok = ok && (std::fread(wMicro, sizeof(wMicro), 1, fp) == 1);
			ok = ok && (std::fread(bMicro, sizeof(bMicro), 1, fp) == 1);
			ok = ok && (std::fread(microLogStd, sizeof(microLogStd), 1, fp) == 1);
			ok = ok && (std::fread(wVal, sizeof(wVal), 1, fp) == 1);
			ok = ok && (std::fread(&bVal, sizeof(bVal), 1, fp) == 1);
			std::fclose(fp);

			if (ok)
			{
				header = h;
				valid = true;
			}
			return ok;
		}

		static inline float FastTanh(float x)
		{
			if (x >= 4.97f) return 1.0f;
			if (x <= -4.97f) return -1.0f;
			// Padé [7/6] rational approximation — max error < 1e-6 across [-4.97, 4.97]
			const float x2 = x * x;
			const float num = x * (135135.0f + x2 * (17325.0f + x2 * (378.0f + x2)));
			const float den = 135135.0f + x2 * (62370.0f + x2 * (3150.0f + x2 * 28.0f));
			return num / den;
		}

		static inline float DotProduct16N(const float* a, const float* b, int count, float bias)
		{
#if defined(_M_X64) || defined(__x86_64__) || defined(__SSE2__)
			__m128 acc0 = _mm_setzero_ps();
			__m128 acc1 = _mm_setzero_ps();
			__m128 acc2 = _mm_setzero_ps();
			__m128 acc3 = _mm_setzero_ps();
			int i = 0;
			for (; i + 16 <= count; i += 16)
			{
				acc0 = _mm_add_ps(acc0, _mm_mul_ps(_mm_loadu_ps(a + i),      _mm_loadu_ps(b + i)));
				acc1 = _mm_add_ps(acc1, _mm_mul_ps(_mm_loadu_ps(a + i + 4),  _mm_loadu_ps(b + i + 4)));
				acc2 = _mm_add_ps(acc2, _mm_mul_ps(_mm_loadu_ps(a + i + 8),  _mm_loadu_ps(b + i + 8)));
				acc3 = _mm_add_ps(acc3, _mm_mul_ps(_mm_loadu_ps(a + i + 12), _mm_loadu_ps(b + i + 12)));
			}
			__m128 sum = _mm_add_ps(_mm_add_ps(acc0, acc1), _mm_add_ps(acc2, acc3));
			__m128 shuf = _mm_shuffle_ps(sum, sum, _MM_SHUFFLE(2, 3, 0, 1));
			sum = _mm_add_ps(sum, shuf);
			shuf = _mm_movehl_ps(shuf, sum);
			sum = _mm_add_ss(sum, shuf);
			float acc = bias + _mm_cvtss_f32(sum);
			for (; i < count; ++i)
				acc += a[i] * b[i];
			return acc;
#else
			float acc = bias;
			for (int i = 0; i < count; ++i)
				acc += a[i] * b[i];
			return acc;
#endif
		}

		void Forward(const float rawObs[kObsDim],
			float outModeLogits[kNumModes],
			float outMicroMean[kNumMicro],
			float* outValue = nullptr,
			float* outH1 = nullptr,
			float* outH2 = nullptr,
			float* outNormObs = nullptr) const
		{
			float norm[kObsDim];
			for (int i = 0; i < kObsDim; ++i)
			{
				float x = (rawObs[i] - obsMean[i]) * obsInvStd[i];
				if (x > 5.0f) x = 5.0f;
				else if (x < -5.0f) x = -5.0f;
				else if (!(x == x)) x = 0.0f;
				norm[i] = x;
				if (outNormObs) outNormObs[i] = x;
			}

			float h1[kHiddenDim];
			for (int o = 0; o < kHiddenDim; ++o)
			{
				const float acc = DotProduct16N(&w1[o * kObsDim], norm, kObsDim, b1[o]);
				const float t = FastTanh(acc);
				h1[o] = t;
				if (outH1) outH1[o] = t;
			}

			float h2[kHiddenDim];
			for (int o = 0; o < kHiddenDim; ++o)
			{
				const float acc = DotProduct16N(&w2[o * kHiddenDim], h1, kHiddenDim, b2[o]);
				const float t = FastTanh(acc);
				h2[o] = t;
				if (outH2) outH2[o] = t;
			}

			for (int m = 0; m < kNumModes; ++m)
			{
				outModeLogits[m] = DotProduct16N(&wMode[m * kHiddenDim], h2, kHiddenDim, bMode[m]);
			}

			for (int k = 0; k < kNumMicro; ++k)
			{
				outMicroMean[k] = FastTanh(DotProduct16N(&wMicro[k * kHiddenDim], h2, kHiddenDim, bMicro[k]));
			}

			if (outValue)
			{
				*outValue = DotProduct16N(wVal, h2, kHiddenDim, bVal);
			}
		}

		BotActEntry_t InferAction(uint16_t edict, const float rawObs[kObsDim], float temperature, uint32_t& rngState) const
		{
			float logits[kNumModes];
			float microMean[kNumMicro];
			Forward(rawObs, logits, microMean);

			bool mask[kNumModes];
			ComputeModeMask(rawObs, mask);

			BotActEntry_t act{};
			act.edict = edict;

			auto nextRand01 = [&rngState]() -> float {
				rngState = rngState * 1664525u + 1013904223u;
				return static_cast<float>((rngState >> 8) & 0x00FFFFFFu) / 16777216.0f;
			};

			if (temperature <= 0.05f)
			{
				int bestM = RL_MODE_ROAM_HUNT;
				float bestL = -1e30f;
				for (int m = 0; m < kNumModes; ++m)
				{
					if (!mask[m]) continue;
					if (logits[m] > bestL) { bestL = logits[m]; bestM = m; }
				}
				act.mode = static_cast<uint8_t>(bestM);
			}
			else
			{
				const float invT = 1.0f / temperature;
				float maxL = -1e30f;
				for (int m = 0; m < kNumModes; ++m)
					if (mask[m] && logits[m] > maxL) maxL = logits[m];

				float probs[kNumModes];
				float sumP = 0.0f;
				uint8_t lastValid = RL_MODE_ROAM_HUNT;
				for (int m = 0; m < kNumModes; ++m)
				{
					if (mask[m])
					{
						probs[m] = expf((logits[m] - maxL) * invT);
						sumP += probs[m];
						lastValid = static_cast<uint8_t>(m);
					}
					else
					{
						probs[m] = 0.0f;
					}
				}
				const float r = nextRand01() * sumP;
				float cdf = 0.0f;
				uint8_t chosen = lastValid;
				for (int m = 0; m < kNumModes; ++m)
				{
					if (!mask[m]) continue;
					cdf += probs[m];
					if (r <= cdf)
					{
						chosen = static_cast<uint8_t>(m);
						break;
					}
				}
				act.mode = chosen;
			}

			act.micro[0] = microMean[0];
			act.micro[1] = microMean[1];
			for (int k = 2; k < kNumMicro; ++k)
				act.micro[k] = 0.5f * (microMean[k] + 1.0f);

			return act;
		}
	};
}

#endif // SKYHOOK_BOT_RL_PROTOCOL_H
