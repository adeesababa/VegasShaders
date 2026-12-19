#pragma once
// UNOFFICIAL 2026-12-12 GunFX smoke strand, ported back (owner 12-12: "feels like gunfx just regressed overall since the rework ...
// all the same bugs from before with the trail flipping all over ... the same functionality from before, but built around our new
// deferred architecture ... i do like the new glow"). The heat smoke, the after-fire trail, the muzzle puff, the ejection smoke and
// the room haze move again exactly as GunFX's November volumetric smoke did (src/gunfx/GunFX.cpp at c1af00996, the "Volumetric
// smoke" section, lines 1351-3003, kept as it was apart from the marked changes): chains of points that rise, curl, drift with
// the wind, flow round the gun's real shape and round your body (each point keeps the side it first went to, so it never flips
// back and forth), unzip into two arms when you walk into them, fray into tendrils at sharp bends, are punched through by your
// bullets and spread where stirred. What changed is only the ends: the inputs come from GunFX.h (the muzzle and barrel it already
// tracks in the first-person or third-person model you see, the gun shape it builds, the weather's wind, your position), and the
// output is the new renderer's capsules (GunSmokeHalf / GunVolume, under the deferred renderer) instead of NVR's old
// VolumetricSmoke.fx records. The barrel glow, flash, haze shimmer, blast and sparks stay GunFX.h's own (11-28 rework).
// The November tuning is fixed here (its 217 INI keys are not brought back); the menu's switches (HeatSmoke, AfterFireTrail,
// MuzzlePuff, EjectionSmoke, RoomHaze, SmokeDensity, HeatPerShot, CoolRate) drive it.
#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>

namespace GunFXStrand {
	struct V3 { float x, y, z; };
	inline void DebugLine(const char*, ...) {}	// the November log lines (DebugLog only) are not kept

	struct VolLook { float size, sizeVar, life, lifeVar, speed, speedVar, startSize, grow, opacity, fadeIn, fadeStart, fadeEnd, rise, curl, spread; };
	// The volumetric smoke's chains: heat smoke, after-fire trail, muzzle puff, ejection smoke.
	enum { ChainHeat, ChainTrail, ChainPuff, ChainEject, ChainCount };

	// The November defaults (GunFXKeys.h at c1af00996 = the shipped GunFX.ini.defaults), [Volume] and the four looks.
	struct SettingsT {
		int   volume = 1;
		int   volumeKinds[ChainCount] = { 1, 1, 1, 1 };
		float volumeSize = 0.25f, volumeBurstSize = 1.0f, volumeExpand = 1.6f, volumeThinning = 0.2f, volumeDensity = 4.0f;
		float volumeRise = 1.0f, volumeCurl = 400.0f, volumeDrag = 0.4f, volumeSmooth = 3.0f;
		float volumeDriftRight = 0.0f, volumeDriftAway = 0.0f;
		int   volumeWrapGun = 1, volumeGunShape = 1;
		float volumeGunLength = 30.0f, volumeGunRadius = 3.5f, volumeGunSwirl = 0.6f, volumeBodySwirl = 0.5f, volumeSwirlLife = 1.2f;
		float volumeBarrelSpread = 0.3f;
		float volumeTendrils = 0.6f, volumeTendrilAngle = 20.0f, volumeTendrilSize = 0.35f, volumeTendrilSpeed = 12.0f;
		float volumeBurstDrag = 3.0f, volumePuffForward = 25.0f;
		float volumeEjectOut = 28.0f;   // (2026-12-12) the ejection smoke's push out of the port (no setting; 1.1.7's speed)
		int   volumeBurstPoints = 4;
		float volumeSpacing = 0.04f, volumeNoise = 0.55f, volumeBrightness = 1.0f, volumeShade = 0.5f;
		float volumeTint = 1.0f, volumeDepth = 1.0f;
		float volumeWind = 40.0f, volumeWindPickup = 0.8f, volumeWindOffset = 0.0f;
		int   volumePlayer = 1;
		float volumePlayerRadius = 30.0f, volumePlayerHeight = 140.0f, volumePlayerPush = 40.0f, volumeStir = 1.5f;
		float volumeDiffuse = 0.5f, volumeBurst = 0.5f;
		float volumeHaze = 3.0f, volumeHazeLife = 45.0f, volumeHazeSize = 90.0f;
		float volumeBullet = 2.0f, volumeBulletReach = 8.0f;
		float volumePillows = 1.0f, volumeStreaks = 0.25f;
		int   volumeUnzip = 1;
		float volumeFanSpeed = 30.0f;
		int   volumeDebug = 0, volumeGunInFront = 1;
		// [Wisp] / [Trail] / [Puff] / [Ejection]: the heat and the sources
		float heatPerShot = 0.5f, coolPerSecond = 3.0f, coolDelay = 1.5f, maxHeat = 15.0f, heatStart = 3.0f, heatFull = 12.0f, maxRate = 150.0f;
		float wispStopDelay = 0.5f, sway = 1.0f, swaySpeed = 0.1f;
		float afterDelay = 0.5f, afterMinHeat = 2.0f, afterFullHeat = 10.0f, afterMaxRate = 120.0f, afterSway = 1.0f, afterSwaySpeed = 0.1f;
		float puffInterval = 0.1f, puffBurst = 0.1f, ejectBurst = 0.08f, ejectHotScale = 1.8f;
		// size, sizeVar, life, lifeVar, speed, speedVar, startSize, grow, opacity, fadeIn, fadeStart, fadeEnd, rise, curl, spread
		// (size already x the effect's fScale: Wisp 2, Trail 2, Puff 1.5, Ejection 0.25)
		VolLook volLook[ChainCount] = {
			{ 4.5f * 2.0f,  0.5f, 2.6f, 0.5f, 10.0f, 0.8f, 0.3f, 2.6f, 0.10f, 0.04f, 0.20f, 0.95f, 7.0f, 0.012f, 0.03f },
			{ 5.5f * 2.0f,  0.8f, 3.6f, 0.9f,  6.0f, 0.5f, 0.3f, 3.6f, 0.20f, 0.04f, 0.15f, 0.95f, 4.0f, 0.012f, 0.02f },
			{ 4.0f * 1.5f,  1.2f, 1.0f, 0.4f,  7.0f, 1.5f, 0.7f, 1.6f, 0.03f, 0.03f, 0.12f, 0.95f, 8.0f, 0.15f,  0.7f  },
			{ 2.0f * 0.25f, 0.7f, 1.2f, 0.3f,  5.0f, 2.0f, 0.3f, 1.2f, 0.05f, 0.03f, 0.10f, 0.95f, 6.0f, 0.05f,  1.0f  },
		};
	};
	inline SettingsT Settings;

	// The gun's real shape (GunFX.h's, set each frame): signed distance and outward normal.
	inline bool ShapeOn = false;
	inline float (*ShapeSample)(const float p[3], float n[3]) = nullptr;
	inline float GunSurface(const V3& p, V3* n) {
		float pp[3] = { p.x, p.y, p.z }, nn[3] = { 0.0f, 0.0f, 0.0f };
		const float d = ShapeSample ? ShapeSample(pp, nn) : 1e3f;
		if (n) *n = V3{ nn[0], nn[1], nn[2] };
		return d;
	}

	inline void UpdateAirAndPlayer(float dt);	// (port) below, fed from In

	// ---- Volumetric smoke (prototype) ---------------------------------------------------------------------------------
	// Instead of the game's particles, GunFX's smoke can be kept here as chains of points: the heat smoke and the
	// after-fire trail (the path the barrel left behind), and bursts for the muzzle puff and the ejection smoke. Each point
	// rises, curls, slows down, grows and fades with age; NVR draws every pair of neighbouring points as a soft tube of smoke
	// (VolumetricSmoke.fx), so the smoke is continuous however fast the gun moves. Menu switch Main > GunFX >
	// VolumetricSmoke; settings in [Volume] (which smoke turns volumetric, and how); the look of each comes from its own
	// section ([Wisp], [Trail], [Puff], [Ejection]). The sprite version of a smoke is not spawned while its volumetric
	// version is on. Points are in world space (game-loop positions). Player only.
	// side: which side of you it went to when your body pushed it (-1 left, 1 right, 0 not yet); frayed: it has had its
	// chance to fray into a tendril (once), or is part of one.
	// unzipped: you walked into it and it split into two halves (this one and a twin in a second strand), each keeping its side.
	// gunDir: the direction (across the barrel) it went round the barrel when the gun swept into it (zero: not yet). Kept as
	// a direction, so it stays on that side even when the swing reverses.
	// clear: it has been outside your body since it was made (smoke you walk into, not smoke made within your reach).
	// stir: how stirred up it is now (0 calm .. about 1), by your body, the gun and the whirlpools; spread: how much wider it has
	// become from being stirred (1 = not at all), see Diffuse. kick: the burst it was thrown out with when you or the gun hit it
	// (game units per second; it dies away), see WantBurst.
	struct SmokePoint { V3 pos, vel, gunDir, kick; float born, life, r0, r1, grow, strength, opacity, fadeIn, fadeStart, fadeEnd, seed, tex, side, stir, spread; bool link, frayed, unzipped, clear; };
	inline const int ChainMax = 96;
	inline const char* const ChainNames[ChainCount] = { "heat smoke", "trail", "puff", "ejection" };
	struct SmokeChain {
		SmokePoint* p = nullptr;
		int cap = 0;
		int count = 0;
		float lastEmit = 0.0f;
		bool emitting = false;
		void Clear() { count = 0; lastEmit = 0.0f; emitting = false; }
	};
	template <int Cap>
	struct FixedSmokeChain : SmokeChain {
		SmokePoint storage[Cap] = {};
		FixedSmokeChain() { p = storage; cap = Cap; }
	};
	inline FixedSmokeChain<ChainMax> Chains[ChainCount];
	// Where a chain emits this frame, and how.
	struct SmokeSource {
		bool on;           // emitting
		V3 at;       // from here (world)
		float strength;    // density factor (the heat smoke and trail follow the barrel heat)
		float size;        // size factor: [Volume] fSizeScale (strands) or fBurstSizeScale (bursts; the ejection smoke also grows with the heat)
		V3 push;     // added to each new point's speed (the puff blows forward out of the barrel)
		V3 carry;    // each new point starts with this speed too: the gun's own movement (gas leaving a moving gun)
		V3 bore;     // the source is inside the barrel: new points slide out along this (to the muzzle) over their first 0.1 s
		float maxGap;      // a new point also once the source has moved this far from the last one (0 = by time only)
		float points;      // points over the smoke's life: strands 30, bursts 62 (closer together for short bursts)
		float drag;        // air drag per second
		int cluster;       // points to emit at once now (each puff / ejection burst starts with a cluster of them)
		bool drift;        // drifts toward the right of where you aim and away from you (the heat smoke and trail)
		bool frays;        // frays into tendrils where your body splits it (not the tendrils themselves)
		int zip;           // unzips into two arms as you walk into it: 1 the heat smoke, 2 the trail (their twin strands), 0 not
		bool haze;         // the gun-smoke haze (not hit by bullets: its blobs are too big to show a tunnel)
	};
	// A muzzle puff or ejection burst: emits until the clock passes `until` (at least one frame), from `node` plus
	// `offset` (the node's own axes), following the node while it lasts.
	struct SmokeBurst { float until; bool on; float size; bool fresh; int pending; };	// (port: the source's position comes from GunFX.h each frame)
	inline SmokeBurst VolumeBursts[ChainCount] = {};   // used for ChainPuff and ChainEject
	inline float SmokeClock = 0.0f;
	inline UInt32 SmokeRandom = 12345u;
	inline float Random01() { SmokeRandom = SmokeRandom * 1664525u + 1013904223u; return (SmokeRandom >> 8) * (1.0f / 16777216.0f); }
	// (port) The November records for NVR's VolumetricSmoke.fx, the flash position for it and the haze list are replaced by Build
	// (GunFX.h's capsules and haze blobs).
	inline float VolAfterRate = 0.0f;           // the after-fire trail's rate this frame (for the volumetric trail)

	// The air the smoke drifts in (the weather's wind outdoors, still air indoors) and your body, which pushes smoke aside,
	// drags it along as you move and thins it where it is stirred. Worked out once a frame by UpdateAirAndPlayer.
	inline V3 VolumeWind = {};          // game units per second
	inline bool VolumeIndoors = false;        // in an interior (no wind; smoke gathers under the ceiling)
	// The gun as the smoke sees it: a capsule from the muzzle back along the barrel ([Volume] fGunLength, fGunRadius), and
	// the direction you aim (flat) with its right-hand side, for the heat smoke and trail's drift. Set by the main loop.
	inline bool VolumeGunOn = false;
	inline V3 VolumeGunMuzzle = {}, VolumeGunBack = {}, VolumeAimForward = {}, VolumeAimRight = {};
	// Cheap conservative bounding-sphere reject before evaluating the voxel GunSurface SDF.
	inline bool PointNearGunBounds(const V3& p, float margin) {
		const float gunLen = Settings.volumeGunLength > 64.0f ? Settings.volumeGunLength : 64.0f;
		const float half = 0.5f * gunLen;
		const float cx = VolumeGunMuzzle.x + VolumeGunBack.x * half;
		const float cy = VolumeGunMuzzle.y + VolumeGunBack.y * half;
		const float cz = VolumeGunMuzzle.z + VolumeGunBack.z * half;
		const float dx = p.x - cx, dy = p.y - cy, dz = p.z - cz;
		const float reach = half + (Settings.volumeGunRadius * 4.0f > 36.0f ? Settings.volumeGunRadius * 4.0f : 36.0f) + margin;
		return (dx * dx + dy * dy + dz * dz) <= reach * reach;
	}
	// How far inside the barrel (behind the muzzle node) the heat smoke and trail start, so they flow out of its end.
	inline float VolumeMuzzleDepth = 0.0f;
	// How the gun moves, smoothed over about 0.3 s: firing kicks the gun model back and up and springs it forward several
	// times a second; those kicks cancel out here, so the smoke does not flick from side to side on every shot, while a
	// real swing of the gun or your walking still shows.
	inline V3 VolumeGunVel = {};
	inline float VolumeWindKeep = 1.0f;       // this frame's share of horizontal motion not yet turned into the wind's
	inline bool VolumePlayerOn = false;
	inline V3 VolumePlayerFeet = {}, VolumePlayerVel = {};
	inline float VolumeMoving = 0.0f;         // how much you are moving, 0..1 (eased), for NVR (GunFX_GetMoving)

	// The smoke point's radius now (as UpdateVolumeSmoke draws it).
	inline float PointRadius(const SmokePoint& s, float age) {
		float g = s.grow > 0.01f ? age / s.grow : 1.0f;
		g = g < 0.0f ? 0.0f : g > 1.0f ? 1.0f : g;
		g = 1.0f - (1.0f - g) * (1.0f - g);
		return (s.r0 + (s.r1 - s.r0) * g) * s.spread;
	}

	// The size your body and the gun treat a smoke point as: its radius, at most 6 units. Big, diffuse smoke (a haze blob, a
	// billowed puff) is pushed by its middle instead of being kept a whole radius away, so you and the gun stay inside it.
	inline float ReachRadius(const SmokePoint& s, float age) {
		const float r = PointRadius(s, age);
		return r < 6.0f ? r : 6.0f;
	}


	// (port) UpdateAirAndPlayer: below, fed by Step.

	// ---- Whirlpools behind the gun and your body ---------------------------------------------------------------------
	// A pole moved through air leaves a pair of small whirlpools behind it, spinning opposite ways, that keep stirring for a
	// moment after it has passed. While the gun sweeps across smoke (faster than 40 units per second across the barrel) it
	// sheds such a pair every 0.08 s just behind the barrel's middle ([Volume] fGunSwirl); while you walk through smoke your
	// body sheds upright ones every 0.12 s behind you ([Volume] fBodySwirl, lasting fSwirlLife). Each whirls the smoke around
	// it (a line vortex along the barrel or your body, softened in its core) and fades out; they also carry each other
	// along, so a wake rolls up into eddies by itself. At most 24 at once.
	struct Vortex { V3 pos, axis; float strength, born, life, core, half; };
	inline const int VortexMax = 24;
	inline Vortex Vortices[VortexMax] = {};
	inline int VortexCount = 0;
	inline float LastShed = -10.0f, LastBodyShed = -10.0f;

	// The swirl the whirlpools give a point (game units per second); `skip`: a whirlpool to leave out (its own).
	inline V3 VortexFlow(const V3& p, int skip = -1) {
		V3 v = {};
		for (int i = 0; i < VortexCount; i++) {
			if (i == skip) continue;
			const Vortex& w = Vortices[i];
			float fade = 1.0f - (SmokeClock - w.born) / w.life;
			if (fade <= 0.0f) continue;
			fade = fade * fade * (3.0f - 2.0f * fade);                                // eases out
			const V3 r = { p.x - w.pos.x, p.y - w.pos.y, p.z - w.pos.z };
			const float ra = r.x * w.axis.x + r.y * w.axis.y + r.z * w.axis.z;
			const float half = w.half, endFade = 0.5f * w.core + 4.0f;
			if (fabsf(ra) > half + endFade) continue;                                 // beside its length only
			const V3 rp = { r.x - w.axis.x * ra, r.y - w.axis.y * ra, r.z - w.axis.z * ra };
			const float core = w.core;
			const float d2 = rp.x * rp.x + rp.y * rp.y + rp.z * rp.z;
			if (d2 > 36.0f * core * core) continue;                                   // six core radii around it
			const float ends = fabsf(ra) > half ? 1.0f - (fabsf(ra) - half) / endFade : 1.0f;
			const float k = w.strength * fade * ends / (6.2831853f * (d2 + core * core));
			v.x += (w.axis.y * rp.z - w.axis.z * rp.y) * k;                             // axis x r: around the axis
			v.y += (w.axis.z * rp.x - w.axis.x * rp.z) * k;
			v.z += (w.axis.x * rp.y - w.axis.y * rp.x) * k;
		}
		return v;
	}

	// Sheds pairs behind the gun and your body when they move through smoke; moves every whirlpool with the wind and the
	// others' swirl, and drops faded ones.
	inline bool SmokeNearGun();
	inline bool SmokeNearBody();
	inline void ShedBodyVortices();
	inline void ShedVortices(float dt) {
		static V3 moves[VortexMax];
		for (int i = 0; i < VortexCount; i++) moves[i] = VortexFlow(Vortices[i].pos, i);   // carried by the others
		int keep = 0;
		for (int i = 0; i < VortexCount; i++) {
			Vortex w = Vortices[i];
			if (SmokeClock - w.born >= w.life) continue;
			w.pos.x += (VolumeWind.x + moves[i].x) * dt; w.pos.y += (VolumeWind.y + moves[i].y) * dt; w.pos.z += moves[i].z * dt;
			Vortices[keep++] = w;
		}
		VortexCount = keep;
		ShedBodyVortices();
		if (!VolumeGunOn || !Settings.volumeWrapGun || Settings.volumeGunSwirl <= 0.0f) return;
		const V3& b = VolumeGunBack;
		V3 U = { VolumeWind.x - VolumeGunVel.x, VolumeWind.y - VolumeGunVel.y, -VolumeGunVel.z };   // the air past the gun
		const float ub = U.x * b.x + U.y * b.y + U.z * b.z;
		U = V3{ U.x - b.x * ub, U.y - b.y * ub, U.z - b.z * ub };                                    // across the barrel
		const float u = sqrtf(U.x * U.x + U.y * U.y + U.z * U.z);
		if (u < 40.0f || SmokeClock - LastShed < 0.08f || VortexCount + 2 > VortexMax || !SmokeNearGun()) return;
		LastShed = SmokeClock;
		const V3 uh = { U.x / u, U.y / u, U.z / u };
		V3 side = { b.y * uh.z - b.z * uh.y, b.z * uh.x - b.x * uh.z, b.x * uh.y - b.y * uh.x };      // across both
		const float Rg = Settings.volumeGunRadius, half = 0.5f * Settings.volumeGunLength;
		const V3 behind = { VolumeGunMuzzle.x + b.x * half + uh.x * Rg * 2.0f, VolumeGunMuzzle.y + b.y * half + uh.y * Rg * 2.0f,
			VolumeGunMuzzle.z + b.z * half + uh.z * Rg * 2.0f };
		// Spinning so that between them the air follows the gun (as the wake behind a moving pole does).
		const float strength = Settings.volumeGunSwirl * u * Rg * 2.0f;
		for (int e = -1; e <= 1; e += 2) {
			Vortex& w = Vortices[VortexCount++];
			w.pos = V3{ behind.x + side.x * Rg * 1.2f * e, behind.y + side.y * Rg * 1.2f * e, behind.z + side.z * Rg * 1.2f * e };
			w.axis = b;
			w.strength = -strength * e;
			w.born = SmokeClock;
			w.life = 0.9f;
			w.core = Rg * 1.5f;
			w.half = half;
		}
	}

	// Your body: as you walk through smoke (faster than 40 units per second), a pair of upright whirlpools behind you every
	// 0.12 s, spinning so that between them the air follows you; your wake rolls up into eddies as they carry each other.
	inline void ShedBodyVortices() {
		if (!VolumePlayerOn || Settings.volumeBodySwirl <= 0.0f) return;
		const V3 U = { VolumeWind.x - VolumePlayerVel.x, VolumeWind.y - VolumePlayerVel.y, 0.0f };   // the air past you
		const float u = sqrtf(U.x * U.x + U.y * U.y);
		if (u < 40.0f || SmokeClock - LastBodyShed < 0.12f || VortexCount + 2 > VortexMax || !SmokeNearBody()) return;
		LastBodyShed = SmokeClock;
		const V3 uh = { U.x / u, U.y / u, 0.0f };
		const V3 side = { -uh.y, uh.x, 0.0f };                                                  // up x uh
		const float R = Settings.volumePlayerRadius, H = Settings.volumePlayerHeight;
		const V3 behind = { VolumePlayerFeet.x + uh.x * R * 1.1f, VolumePlayerFeet.y + uh.y * R * 1.1f, VolumePlayerFeet.z + 0.5f * H };
		const float strength = Settings.volumeBodySwirl * u * R;
		for (int e = -1; e <= 1; e += 2) {
			Vortex& w = Vortices[VortexCount++];
			w.pos = V3{ behind.x + side.x * R * 0.8f * e, behind.y + side.y * R * 0.8f * e, behind.z };
			w.axis = V3{ 0.0f, 0.0f, 1.0f };
			w.strength = -strength * e;
			w.born = SmokeClock;
			w.life = Settings.volumeSwirlLife;
			w.core = R * 0.5f;
			w.half = 0.5f * H;
		}
	}

	// Whether a smoke is drawn volumetric now: [Volume] bEnabled, the menu switch and that smoke's own [Volume] switch.
	inline bool VolumeWanted(int chain) { return Settings.volume && Settings.volumeKinds[chain]; }

	inline int HazeShots = 0;                     // shots since the haze was last updated
	// Starts (or extends) the volumetric puff / ejection burst from a node.
	inline void StartVolumeBurst(int chain, float seconds, float size) {
		SmokeBurst& b = VolumeBursts[chain];
		b.on = true;
		b.size = size;
		const float until = SmokeClock + seconds;
		if (until > b.until) b.until = until;
		b.fresh = true;
		b.pending += Settings.volumeBurstPoints;   // every shot / casing adds its own cluster
		if (chain == ChainPuff) HazeShots++;       // and every shot leaves some haze (UpdateHaze)
	}

	inline void EmitSmoke(SmokeChain& c, const SmokeSource& src, const VolLook& v) {
		if (c.cap <= 0) return;
		if (c.count >= c.cap) {                 // full: drop the oldest point
			if (c.cap > 1) memmove(&c.p[0], &c.p[1], sizeof(SmokePoint) * (c.cap - 1));
			c.count = c.cap - 1;
			c.p[0].link = false;
		}
		SmokePoint& s = c.p[c.count];
		const float size = v.size * src.size;
		const float life = v.life + v.lifeVar * (Random01() * 2.0f - 1.0f);
		const float speed = v.speed + v.speedVar * (Random01() * 2.0f - 1.0f);
		// Upwards, within fSpread (radians) of straight up, like the sprite emitters.
		const float tilt = v.spread * sqrtf(Random01()), turn = 6.2831853f * Random01();
		s.pos = src.at;
		s.vel = V3{ speed * sinf(tilt) * cosf(turn) + src.carry.x, speed * sinf(tilt) * sinf(turn) + src.carry.y, speed * cosf(tilt) + src.carry.z };
		// Plus the source's push (the puff's jet out of the barrel): within fSpread of its direction, each point at its own
		// share of its speed, so the jet spreads into an uneven cone instead of one round ball.
		const float pushSpeed = sqrtf(src.push.x * src.push.x + src.push.y * src.push.y + src.push.z * src.push.z);
		if (pushSpeed > 0.01f) {
			const V3 d = { src.push.x / pushSpeed, src.push.y / pushSpeed, src.push.z / pushSpeed };
			V3 u = fabsf(d.z) < 0.9f ? V3{ -d.y, d.x, 0.0f } : V3{ 0.0f, -d.z, d.y };   // across the jet
			const float ul = sqrtf(u.x * u.x + u.y * u.y + u.z * u.z);
			u = V3{ u.x / ul, u.y / ul, u.z / ul };
			const V3 w = { d.y * u.z - d.z * u.y, d.z * u.x - d.x * u.z, d.x * u.y - d.y * u.x };
			const float jt = v.spread * sqrtf(Random01()), jr = 6.2831853f * Random01();
			const float share = pushSpeed * (0.35f + 0.8f * Random01());
			const float c = cosf(jt), sn = sinf(jt) * cosf(jr), sw = sinf(jt) * sinf(jr);
			s.vel.x += share * (c * d.x + sn * u.x + sw * w.x);
			s.vel.y += share * (c * d.y + sn * u.y + sw * w.y);
			s.vel.z += share * (c * d.z + sn * u.z + sw * w.z);
		}
		s.born = SmokeClock;
		s.life = life > 0.2f ? life : 0.2f;
		s.r0 = size * v.startSize;
		s.r1 = size * Settings.volumeExpand * (1.0f + v.sizeVar * (Random01() - 0.5f) * 0.5f);   // [Volume] fExpand: how big it ends up
		s.grow = v.grow;
		s.strength = src.strength;
		s.opacity = v.opacity * Settings.volumeDensity;
		s.fadeIn = v.fadeIn;
		s.fadeStart = v.fadeStart;
		s.fadeEnd = v.fadeEnd;
		s.seed = Random01() * 100.0f;
		// The point's noise coordinate along the smoke: by birth time, so neighbours are close and the detail flows along
		// a strand, plus a little of its own, so a burst's points differ.
		s.tex = SmokeClock * 1.5f + (s.seed - floorf(s.seed)) * 0.5f;
		s.link = c.emitting && c.count > 0;
		s.side = 0.0f;
		s.gunDir = V3{};
		s.frayed = false;
		s.unzipped = false;
		s.clear = false;
		s.stir = 0.0f;
		s.spread = 1.0f;
		s.kick = V3{};
		c.count++;
		c.lastEmit = SmokeClock;
	}

	// ---- Tendrils: thin, short-lived child strands --------------------------------------------------------------------
	// Where a strand bends sharply (a quick change of direction of the gun), the smoke at the bend keeps going a little
	// (momentum) while the strand turns, so a thin filament peels off outward; where your body splits a strand, its torn ends
	// fray the same way. A tendril is 4 points leaving the parent point at spreading speeds (a thin line growing out of it),
	// a share of its thickness ([Volume] fTendrilSize), fainter, about half as long-lived and curling more. Each strand point
	// has one chance ([Volume] fTendrils) and at most 8 tendrils exist at once, so the cost stays tiny. They drift, flow
	// around you and the gun, and are drawn like the rest of the smoke.
	inline const int TendrilMax = 8, TendrilPoints = 4;
	inline FixedSmokeChain<TendrilPoints> Tendrils[TendrilMax];
	inline VolLook TendrilLook[TendrilMax] = {};
	inline bool TendrilDrift[TendrilMax] = {};
	inline void SpawnTendril(const SmokePoint& parent, float parentRadius, V3 dir, const VolLook& look, bool drift) {
		if (Settings.volumeTendrils <= 0.0f) return;
		int slot = -1;
		for (int t = 0; t < TendrilMax && slot < 0; t++) if (!Tendrils[t].count) slot = t;
		if (slot < 0) return;                                 // all busy: skip rather than cut one short
		const float dl = sqrtf(dir.x * dir.x + dir.y * dir.y + dir.z * dir.z);
		if (dl < 0.001f) return;
		dir = V3{ dir.x / dl, dir.y / dl, dir.z / dl };
		SmokeChain& c = Tendrils[slot];
		c.count = 0;
		c.emitting = false;
		c.lastEmit = SmokeClock;
		VolLook& v = TendrilLook[slot];
		v = look;
		v.curl *= 2.0f;
		v.life *= 0.45f;
		v.lifeVar *= 0.45f;
		TendrilDrift[slot] = drift;
		const float speed = Settings.volumeTendrilSpeed;
		const float r0 = parentRadius * Settings.volumeTendrilSize;
		for (int k = 0; k < TendrilPoints; k++) {
			SmokePoint& s = c.p[c.count++];
			s = parent;
			// Each point a little further out (so they do not pile up into a bright dot) and leaving at its own speed and a
			// slightly different angle (so the tendril curls instead of shooting out straight).
			s.pos.x += dir.x * r0 * 0.6f * k; s.pos.y += dir.y * r0 * 0.6f * k; s.pos.z += dir.z * r0 * 0.6f * k;
			const float share = speed * (0.3f + 0.35f * k);
			const float jx = (Random01() - 0.5f) * 0.9f, jy = (Random01() - 0.5f) * 0.9f, jz = (Random01() - 0.3f) * 0.9f;
			s.vel.x = parent.vel.x + (dir.x + jx) * share;
			s.vel.y = parent.vel.y + (dir.y + jy) * share;
			s.vel.z = parent.vel.z + (dir.z + jz) * share;
			s.born = SmokeClock;
			s.life = v.life * (0.8f + 0.4f * Random01());
			if (s.life < 0.3f) s.life = 0.3f;
			s.r0 = r0 * (k ? 0.85f : 1.0f);
			s.r1 = s.r0 * 2.5f;                                // widens as it goes, dissolving
			s.grow = s.life;
			s.opacity = parent.opacity * 0.35f;                 // thin and faint, not a solid line
			s.stir = parent.stir * 0.5f;
			s.spread = 1.0f;
			s.kick = V3{ parent.kick.x * 0.5f, parent.kick.y * 0.5f, parent.kick.z * 0.5f };
			s.fadeIn = 0.15f; s.fadeStart = 0.2f; s.fadeEnd = 0.9f;   // eases in, then fades
			s.seed = Random01() * 100.0f;
			s.tex = parent.tex + 0.3f * k;
			s.side = 0.0f;
			s.gunDir = V3{};
			s.link = k > 0;
			s.frayed = true;                                  // tendrils do not fray again
			s.unzipped = false;
		}
	}

	// Your body as a hard rule, after everything else has moved: no smoke point stays inside it (an upright capsule from
	// your feet to fPlayerHeight, fPlayerRadius wide, plus a little of the smoke's own radius): a point inside moves straight
	// out (the air flowing round you has already carried smoke ahead of you to your sides, so it is not shoved ahead and
	// carried along). A strand whose piece between two points would pass through you is split there, as walking through smoke splits
	// it, so no smoke tube runs through you. Smoke younger than 0.1 s is left alone, and the rule grows in until 0.6 s,
	// easing points out, so it still leaves the barrel and the ejection port cleanly.
	// ---- Unzipping: the heat smoke and trail split around you as you walk into them --------------------------------------
	// Walking along your own trail, it lies straight along your path; pushed aside bit by bit, its points would land on
	// either side of you in turn (a zigzag, chopped up). Instead it unzips like a bow wave: just ahead of you each point splits
	// into two halves of half the opacity, this one and a twin in a second strand. The original goes to one side of you (your
	// gun's, unless the strand is clearly on the other side already), the twins to the other, and each keeps its side, so the
	// trail opens into two arms that pass either side of you and trail behind in a V. The split happens where the air ahead
	// of you starts to part (three times your reach ahead), before the air carries the strand aside, so each half goes its
	// own way round you. [Volume] bUnzip turns it off.
	// Only a trail already hanging in the air (older than this, seconds) unzips. The gun's own fresh smoke, which you run into
	// as you move forward (the muzzle is ahead of you), flows back past the gun's side as one stream instead: split, one arm
	// had to cross the middle of your view and the two arms kept restarting (a flicker).
	inline const float UnzipAge = 1.0f;
	inline FixedSmokeChain<ChainMax> Twins[2];                  // the second arms of the heat smoke and the trail
	inline float ZipSide[2] = { 1.0f, 1.0f };         // the side the original strand goes to in this walk-through
	inline float ZipLast[2] = { -10.0f, -10.0f };     // when a point last unzipped (a new walk-through after 0.5 s)
	inline float TwinParent[2] = { -1.0f, -1.0f };    // birth time of the last twin's original (to link the next twin to it)

	inline void Unzip(SmokeChain& c, int i, int zip, float across, float here, float rightX, float rightY, float rightZ = 0.0f) {
		SmokePoint& s = c.p[i];
		const int z = zip - 1;
		if (SmokeClock - ZipLast[z] > 0.5f) ZipSide[z] = fabsf(across) > 0.3f * here ? (across > 0.0f ? 1.0f : -1.0f) : 1.0f;
		ZipLast[z] = SmokeClock;
		s.unzipped = true;
		s.side = ZipSide[z];
		s.opacity *= 0.5f;
		if (s.stir < 0.5f) s.stir = 0.5f;                  // splitting stirs it up (the twin copies this)
		// The two halves fan out at once, each toward its side ([Volume] fFanSpeed), so the arms open right where it splits
		// instead of lying on top of each other until you reach them.
		const float fan = Settings.volumeFanSpeed * ZipSide[z];
		s.vel.x += rightX * fan;
		s.vel.y += rightY * fan;
		s.vel.z += rightZ * fan;
		SmokeChain& t = Twins[z];
		if (t.count >= t.cap) {                    // full: drop the oldest twin
			if (t.cap > 1) memmove(&t.p[0], &t.p[1], sizeof(SmokePoint) * (t.cap - 1));
			t.count = t.cap - 1;
			t.p[0].link = false;
		}
		SmokePoint& w = t.p[t.count];
		w = s;
		w.side = -ZipSide[z];
		w.vel.x -= rightX * fan * 2.0f;                  // the twin fans out the other way (it copied this one's push)
		w.vel.y -= rightY * fan * 2.0f;
		w.vel.z -= rightZ * fan * 2.0f;
		// Linked to the previous twin when that one's original is this point's neighbour in the strand (and linked to it).
		const bool afterOlder = i > 0 && s.link && c.p[i - 1].born == TwinParent[z];
		const bool afterNewer = i + 1 < c.count && c.p[i + 1].link && c.p[i + 1].born == TwinParent[z];
		w.link = t.count > 0 && (afterOlder || afterNewer);
		t.count++;
		TwinParent[z] = s.born;
	}

	// The side of you a point goes to: the side it is clearly on (`clear`); near your middle, the side it chose before, or
	// else the side its neighbours in the strand chose (so a strand goes round one way together instead of its points
	// scattering left and right, which drew pieces straight across your view), or else the side it leans to.
	inline float ChooseSide(const SmokeChain& c, int i, float across, bool clear) {
		const SmokePoint& s = c.p[i];
		if (clear) return across > 0.0f ? 1.0f : -1.0f;
		if (s.side != 0.0f) return s.side;
		if (i > 0 && s.link && c.p[i - 1].side != 0.0f) return c.p[i - 1].side;
		if (i + 1 < c.count && c.p[i + 1].link && c.p[i + 1].side != 0.0f) return c.p[i + 1].side;
		return across < 0.0f ? -1.0f : 1.0f;
	}

	inline void SpawnTendril(const SmokePoint& parent, float parentRadius, V3 dir, const VolLook& look, bool drift);
	// How much of your body's flow and keep-out rule a point gets while you move. Smoke hugging the gun is carried by the air
	// round the gun, not by your body's bow wave: the gun and your arms are out in front of you, so smoke leaving the muzzle
	// streams back along the gun to your shoulder and face (as smoke from a cigarette in your hand does when you walk). Your
	// body's model is an upright pole 30 units round, and its bow wave reached the muzzle 74 units ahead: it threw the fresh
	// trail sideways at about 60 units per second, a streak angling off the muzzle. Within 4 units of the gun's surface none,
	// full from 16 units; standing still (under 20 units per second, all of it from 80) everything is as before.
	// UpdateChain fills BodyShareOf for the chain it updates; its KeepOutOfBody reads it.
	inline float BodyShareOf[ChainMax];
	inline float BodyShare(const V3& p) {
		if (!ShapeOn || !VolumeGunOn || !VolumePlayerOn) return 1.0f;
	#ifdef GUNFX_REPLAY
		if (getenv("OLD_BODY")) return 1.0f;           // the replay rig's before/after switch
	#endif
		const float speed = sqrtf(VolumePlayerVel.x * VolumePlayerVel.x + VolumePlayerVel.y * VolumePlayerVel.y);
		const float moving = speed < 20.0f ? 0.0f : speed > 80.0f ? 1.0f : (speed - 20.0f) / 60.0f;
		if (moving <= 0.0f) return 1.0f;
		if (!PointNearGunBounds(p, 16.0f)) return 1.0f;
		V3 n;
		const float d = GunSurface(p, &n);
		const float nearGun = d <= 4.0f ? 1.0f : d >= 16.0f ? 0.0f : (16.0f - d) / 12.0f;
		return 1.0f - moving * nearGun;
	}
	inline void KeepOutOfBody(SmokeChain& c, const VolLook* frayLook, bool drift, int zip, float dt) {
		if (!VolumePlayerOn) return;
		const V3& feet = VolumePlayerFeet;
		const float R = Settings.volumePlayerRadius;
		const float bottom = feet.z, top = feet.z + Settings.volumePlayerHeight;
		// Straight out while you stand, sliding aside while you walk: gradually between 20 and 80 units per second (no
		// switch to flip back and forth on), and each point keeps the side of you it first went to.
		const float speed = sqrtf(VolumePlayerVel.x * VolumePlayerVel.x + VolumePlayerVel.y * VolumePlayerVel.y);
		const float flow = speed < 20.0f ? 0.0f : speed > 80.0f ? 1.0f : (speed - 20.0f) / 60.0f;
		const float hx = speed > 1.0f ? VolumePlayerVel.x / speed : 0.0f, hy = speed > 1.0f ? VolumePlayerVel.y / speed : 0.0f;   // heading
		const float rx = hy, ry = -hx;                                                                                          // its right
		// Smoke born inside you (the ejection port sits within your reach) grows into the rule over 0.5 s and, while you stand,
		// eases out over a few frames, so it drifts clear instead of shooting out (walking, the air flowing round you carries
		// it aside).
		const float span = 0.5f;
		const float easeTime = 0.05f * (1.0f - flow);
		const float ease = easeTime > 0.001f ? 1.0f - expf(-dt / easeTime) : 1.0f;
		// But never faster than you move plus 120 units a second. Running, the ease is instant, and smoke the air had not yet
		// carried aside was snapped 4-15 units to your edge in one frame: it popped into view (inside you, the shader's near
		// fade hides it). Now it slides out, and what is held back inside you thins out, stirred into the air you push through.
		const float maxMove = (speed + 120.0f) * dt;
		for (int i = 0; i < c.count; i++) {
			SmokePoint& s = c.p[i];
			const float age = SmokeClock - s.born;
			const float full = R + 0.7f * ReachRadius(s, age);
			// Below the feet or above the head the capsule rounds off.
			const float dz = s.pos.z < bottom ? bottom - s.pos.z : s.pos.z > top ? s.pos.z - top : 0.0f;
			if (dz >= full) { s.clear = true; continue; }
			const float ox = s.pos.x - feet.x, oy = s.pos.y - feet.y;
			const float dist = sqrtf(ox * ox + oy * oy);
			const float hereFull = sqrtf(full * full - dz * dz);
			if (dist >= hereFull) s.clear = true;                           // it has been outside you
			const float share = BodyShareOf[i];                             // (along the gun while you move: less or none)
			// Only smoke made inside your reach grows into the rule; smoke you walk into meets all of it at once.
			if (!s.clear && age <= 0.1f) continue;
			float grown = s.clear ? 1.0f : (age - 0.1f) / span;
			grown = grown > 1.0f ? 1.0f : grown;
			const float reach = full * grown;
			const float ahead = ox * hx + oy * hy;
			const float across = ox * rx + oy * ry;
			// Walking into it: unzip where the air ahead of you starts to part (three times your reach ahead).
			if (zip && Settings.volumeUnzip && age >= UnzipAge && flow > 0.5f && !s.unzipped && ahead > 0.0f && dist < hereFull * 3.0f && share > 0.5f)
				Unzip(c, i, zip, across, hereFull, rx, ry);
			if (dz >= reach) continue;
			const float here = sqrtf(reach * reach - dz * dz);   // the body's radius at this height
			if (dist >= here) continue;
			if (!s.unzipped) s.side = ChooseSide(c, i, across, fabsf(across) > 0.25f * here);
			// Straight out (right on your middle, to its side): the shortest way, so a point only just inside moves only a
			// little. Sliding aside as you walk is the air's job (PoleFlow, before the smoke reaches you); a sideways shove here
			// threw smoke that had just touched you 10 to 20 units in one frame.
			float nx, ny;
			if (dist > 0.01f) { nx = feet.x + ox / dist * here; ny = feet.y + oy / dist * here; }
			else { nx = feet.x + (speed > 1.0f ? rx : 1.0f) * s.side * here; ny = feet.y + (speed > 1.0f ? ry : 0.0f) * s.side * here; }
			float mx = (nx - s.pos.x) * ease * share, my = (ny - s.pos.y) * ease * share;
			const float want = sqrtf(mx * mx + my * my);
			if (want > maxMove && want > 0.0001f) {
				const float keep = maxMove / want;
				mx *= keep;
				my *= keep;
				s.opacity *= expf(-(1.0f - keep) * dt / 0.1f);
			}
			s.pos.x += mx;
			s.pos.y += my;
		}
		// Split the strand where a piece would pass through you (its closest point to your axis, seen from above, within
		// fPlayerRadius at a height you occupy).
		for (int i = 1; i < c.count; i++) {
			if (!c.p[i].link) continue;
			if (c.p[i].unzipped && c.p[i - 1].unzipped && c.p[i].side == c.p[i - 1].side) continue;   // an arm on one side of you
			if (BodyShareOf[i] < 0.5f || BodyShareOf[i - 1] < 0.5f) continue;   // streaming along the gun as you move: not cut by you
			if ((!c.p[i].clear && SmokeClock - c.p[i].born < 0.1f + span) || (!c.p[i - 1].clear && SmokeClock - c.p[i - 1].born < 0.1f + span))
				continue;                                                    // made within your reach, still leaving the gun or the port
			const V3& a = c.p[i - 1].pos;
			const V3& b = c.p[i].pos;
			const float ex = b.x - a.x, ey = b.y - a.y;
			const float len2 = ex * ex + ey * ey;
			float u = len2 > 0.0001f ? ((feet.x - a.x) * ex + (feet.y - a.y) * ey) / len2 : 0.0f;
			u = u < 0.0f ? 0.0f : u > 1.0f ? 1.0f : u;
			const float px = a.x + ex * u - feet.x, py = a.y + ey * u - feet.y, pz = a.z + (b.z - a.z) * u;
			if (px * px + py * py < R * R && pz > bottom - R && pz < top + R) {
				c.p[i].link = false;
				// The torn ends fray into tendrils, away from you.
				if (frayLook) for (int e = i - 1; e <= i; e++) {
					SmokePoint& t = c.p[e];
					if (t.frayed) continue;
					t.frayed = true;
					if (Random01() > Settings.volumeTendrils) continue;
					SpawnTendril(t, PointRadius(t, SmokeClock - t.born), V3{ t.pos.x - feet.x, t.pos.y - feet.y, 0.0f }, *frayLook, drift);
				}
			}
		}
	}

	// The gun as a hard rule, after everything else has moved: no smoke point stays inside the barrel (a capsule from the
	// muzzle back fGunLength, fGunRadius thick plus a little of the smoke's own radius). Moving into the heat smoke or trail
	// (walking forward, or swinging the gun through it), the gun unzips it like your body does: one arm along each side of
	// the barrel, and they keep those sides when they reach you. A point is pushed straight out from the barrel; near its
	// middle it leans toward its own way out (the way it went round before, its side, or over the top), smoothly, so the
	// points of a strand all go the same way instead of scattering at random angles. A strand whose piece would pass through
	// the barrel is split there (unless both ends went the same way), its torn ends fraying. Smoke younger than 0.1 s at the
	// muzzle's tip is left alone, so it still leaves the muzzle cleanly.
	// While the gun is (nearly) still, the rule is gentle: young smoke grows into it over its first half second and is not
	// split, and points ease out over a few frames. Firing kicks the gun model back, up and forward into the smoke it has just
	// made, and smoke rising off a barrel pointed down runs up along it; pushed out at once, those points flicked out at
	// random angles (and frayed into tendrils). Moving the gun (faster than 25 units per second across the barrel or walking
	// forward, fully at 50) makes it firm again, so a swing or a walk never passes through smoke: everything the gun has
	// moved past is pushed out fully, at once while it sweeps across, eased over a few frames while you walk forward (the
	// barrel then slides along its own length, and a one-frame shove snapped fresh smoke sideways).
	inline float SegmentDistance2(const V3& p0, const V3& p1, const V3& q0, const V3& q1) {
		const V3 d1 = { p1.x - p0.x, p1.y - p0.y, p1.z - p0.z }, d2 = { q1.x - q0.x, q1.y - q0.y, q1.z - q0.z };
		const V3 r = { p0.x - q0.x, p0.y - q0.y, p0.z - q0.z };
		const float a = d1.x * d1.x + d1.y * d1.y + d1.z * d1.z, e = d2.x * d2.x + d2.y * d2.y + d2.z * d2.z;
		const float f = d2.x * r.x + d2.y * r.y + d2.z * r.z;
		float sp = 0.0f, tq = 0.0f;
		if (a <= 0.0001f && e <= 0.0001f) { sp = tq = 0.0f; }
		else if (a <= 0.0001f) { tq = f / e; tq = tq < 0.0f ? 0.0f : tq > 1.0f ? 1.0f : tq; }
		else {
			const float c = d1.x * r.x + d1.y * r.y + d1.z * r.z;
			if (e <= 0.0001f) { sp = -c / a; sp = sp < 0.0f ? 0.0f : sp > 1.0f ? 1.0f : sp; }
			else {
				const float bb = d1.x * d2.x + d1.y * d2.y + d1.z * d2.z, den = a * e - bb * bb;
				sp = den > 0.0001f ? (bb * f - c * e) / den : 0.0f;
				sp = sp < 0.0f ? 0.0f : sp > 1.0f ? 1.0f : sp;
				tq = (bb * sp + f) / e;
				if (tq < 0.0f) { tq = 0.0f; sp = -c / a; sp = sp < 0.0f ? 0.0f : sp > 1.0f ? 1.0f : sp; }
				else if (tq > 1.0f) { tq = 1.0f; sp = (bb - c) / a; sp = sp < 0.0f ? 0.0f : sp > 1.0f ? 1.0f : sp; }
			}
		}
		const V3 cp = { p0.x + d1.x * sp - (q0.x + d2.x * tq), p0.y + d1.y * sp - (q0.y + d2.y * tq), p0.z + d1.z * sp - (q0.z + d2.z * tq) };
		return cp.x * cp.x + cp.y * cp.y + cp.z * cp.z;
	}

	// How fast the gun really moves into the smoke (game units per second): across the barrel (swinging it, strafing) or
	// forward along it (walking forward); both smoothed, so firing's kicks back and forth along the barrel do not count.
	// `moving`: 0 while it is (nearly) still, 1 from 50 units per second, gradually from 25; `sweeping`: the same for the
	// movement across the barrel only.
	inline float GunSpeed(float* moving, float* sweeping = nullptr) {
		*moving = 0.0f;
		if (sweeping) *sweeping = 0.0f;
		if (!VolumeGunOn) return 0.0f;
		const V3& b = VolumeGunBack;
		const float gb = VolumeGunVel.x * b.x + VolumeGunVel.y * b.y + VolumeGunVel.z * b.z;
		const V3 gunCross = { VolumeGunVel.x - b.x * gb, VolumeGunVel.y - b.y * gb, VolumeGunVel.z - b.z * gb };
		const float crossSpeed = sqrtf(gunCross.x * gunCross.x + gunCross.y * gunCross.y + gunCross.z * gunCross.z);
		const float forward = VolumePlayerOn ? -(VolumePlayerVel.x * b.x + VolumePlayerVel.y * b.y + VolumePlayerVel.z * b.z) : 0.0f;
		const float speed = crossSpeed > forward ? crossSpeed : forward;
		const float m = (speed - 25.0f) / 25.0f, s = (crossSpeed - 25.0f) / 25.0f;
		*moving = m < 0.0f ? 0.0f : m > 1.0f ? 1.0f : m;
		if (sweeping) *sweeping = s < 0.0f ? 0.0f : s > 1.0f ? 1.0f : s;
		return speed;
	}

	inline bool HasWay(const V3& g);
	inline V3 WayRound(SmokeChain& c, int i, const V3& b, const V3& side, float across);
	inline void KeepOutOfGun(SmokeChain& c, const VolLook* frayLook, bool drift, int zip, float dt) {
		if (!VolumeGunOn || !Settings.volumeWrapGun) return;
		const V3& m = VolumeGunMuzzle;
		const V3& b = VolumeGunBack;
		const float L = Settings.volumeGunLength, Rg = Settings.volumeGunRadius;
		float moving, sweeping;
		const float gunSpeed = GunSpeed(&moving, &sweeping);
		// Points ease out over a few frames unless the barrel sweeps across them (then at once, or it would pass through);
		// walking forward, the barrel slides along its own length over smoke, so easing it out loses nothing.
		const float easeTime = 0.04f * (1.0f - sweeping);
		const float ease = easeTime > 0.001f ? 1.0f - expf(-dt / easeTime) : 1.0f;
		// "Its side" across the barrel: your aim's right, made square to the barrel; over the top: up, square to it.
		const float rb = VolumeAimRight.x * b.x + VolumeAimRight.y * b.y + VolumeAimRight.z * b.z;
		V3 right = { VolumeAimRight.x - b.x * rb, VolumeAimRight.y - b.y * rb, VolumeAimRight.z - b.z * rb };
		const float rl = sqrtf(right.x * right.x + right.y * right.y + right.z * right.z);
		right = rl > 0.01f ? V3{ right.x / rl, right.y / rl, right.z / rl } : V3{ 1.0f, 0.0f, 0.0f };
		V3 up = { -b.x * b.z, -b.y * b.z, 1.0f - b.z * b.z };
		const float ul = sqrtf(up.x * up.x + up.y * up.y + up.z * up.z);
		up = ul > 0.01f ? V3{ up.x / ul, up.y / ul, up.z / ul } : V3{ 0.0f, 0.0f, 1.0f };
		const V3 back = { m.x + b.x * L, m.y + b.y * L, m.z + b.z * L };
		// The sweep: the gun's movement through the air, across the barrel (its direction, and the direction across both).
		V3 sweepDir = { VolumeGunVel.x - VolumeWind.x, VolumeGunVel.y - VolumeWind.y, VolumeGunVel.z };
		const float sb = sweepDir.x * b.x + sweepDir.y * b.y + sweepDir.z * b.z;
		sweepDir = V3{ sweepDir.x - b.x * sb, sweepDir.y - b.y * sb, sweepDir.z - b.z * sb };
		const float sweep = sqrtf(sweepDir.x * sweepDir.x + sweepDir.y * sweepDir.y + sweepDir.z * sweepDir.z);
		if (sweep > 0.01f) sweepDir = V3{ sweepDir.x / sweep, sweepDir.y / sweep, sweepDir.z / sweep };
		const V3 sweepSide = { b.y * sweepDir.z - b.z * sweepDir.y, b.z * sweepDir.x - b.x * sweepDir.z, b.x * sweepDir.y - b.y * sweepDir.x };
		for (int i = 0; i < c.count; i++) {
			SmokePoint& s = c.p[i];
			const float age = SmokeClock - s.born;
			if (ShapeOn) {
				// The gun's real shape: a point closer to its surface than 0.6 of its own radius moves out along the way out
				// there; the same growing in, easing and leaning as with the tube.
				const float r = ReachRadius(s, age);
				const V3 fm = { s.pos.x - m.x, s.pos.y - m.y, s.pos.z - m.z };
				// Just leaving the muzzle, or still inside the barrel's bore (the heat smoke and trail start in it).
				const float fb = fm.x * b.x + fm.y * b.y + fm.z * b.z;
				const V3 fr = { fm.x - b.x * fb, fm.y - b.y * fb, fm.z - b.z * fb };
				const bool inBore = fb > 0.0f && fb < VolumeMuzzleDepth + 0.5f && fr.x * fr.x + fr.y * fr.y + fr.z * fr.z < 2.25f;
				const bool tip = inBore || fm.x * fm.x + fm.y * fm.y + fm.z * fm.z < (2.0f + r) * (2.0f + r);
				if (tip && age <= 0.1f) continue;
				const float keep = 0.6f * r;
				if (!PointNearGunBounds(s.pos, 1.3f * keep + 2.0f)) continue;
				V3 n;
				const float sd = GunSurface(s.pos, &n);
				if (zip && Settings.volumeUnzip && age >= UnzipAge && gunSpeed > 40.0f && !s.unzipped && sd < 1.3f * keep + 1.0f)
					Unzip(c, i, zip, fm.x * right.x + fm.y * right.y + fm.z * right.z, keep + 1.0f, right.x, right.y, right.z);
				if (sd >= keep || (n.x == 0.0f && n.y == 0.0f && n.z == 0.0f)) continue;
				float grown = (age - 0.1f) / 0.4f;
				if (!tip && grown < moving) grown = moving;
				grown = grown < 0.0f ? 0.0f : grown > 1.0f ? 1.0f : grown;
				// Young smoke by a still gun may stay up to 3 units inside it while it grows into the rule.
				const float allowed = keep - (1.0f - grown) * (keep + 3.0f);
				if (sd >= allowed) continue;
				// Deep inside, the way out leans toward the point's own way (the way it went round before, its side, or up),
				// so the points of a strand leave together.
				V3 dir = n;
				if (sd < 0.0f) {
					V3 own = up;
					if (HasWay(s.gunDir)) {
						const float gb2 = s.gunDir.x * b.x + s.gunDir.y * b.y + s.gunDir.z * b.z;
						const V3 g = { s.gunDir.x - b.x * gb2, s.gunDir.y - b.y * gb2, s.gunDir.z - b.z * gb2 };
						const float gl = sqrtf(g.x * g.x + g.y * g.y + g.z * g.z);
						if (gl > 0.05f) own = V3{ g.x / gl, g.y / gl, g.z / gl };
					}
					else if (s.side != 0.0f) own = V3{ right.x * s.side, right.y * s.side, right.z * s.side };
					const float lean = -sd < 2.0f ? -sd * 0.25f : 0.5f;
					dir = V3{ n.x + own.x * lean, n.y + own.y * lean, n.z + own.z * lean };
					const float dl = sqrtf(dir.x * dir.x + dir.y * dir.y + dir.z * dir.z);
					dir = dl > 0.001f ? V3{ dir.x / dl, dir.y / dl, dir.z / dl } : n;
				}
				const float step = (allowed - sd) * ease;
				s.pos.x += dir.x * step; s.pos.y += dir.y * step; s.pos.z += dir.z * step;
				continue;
			}
			const float alongRaw = (s.pos.x - m.x) * b.x + (s.pos.y - m.y) * b.y + (s.pos.z - m.z) * b.z;
			// At the muzzle, or still inside the barrel's bore (the heat smoke and trail start in it).
			const V3 tr = { s.pos.x - m.x - b.x * alongRaw, s.pos.y - m.y - b.y * alongRaw, s.pos.z - m.z - b.z * alongRaw };
			const bool atTip = alongRaw < 0.5f || (alongRaw < 0.5f + VolumeMuzzleDepth && tr.x * tr.x + tr.y * tr.y + tr.z * tr.z < 2.25f);
			if (atTip && age <= 0.1f) continue;
			const float along = alongRaw < 0.0f ? 0.0f : alongRaw > L ? L : alongRaw;
			const V3 axisPoint = { m.x + b.x * along, m.y + b.y * along, m.z + b.z * along };
			V3 o = { s.pos.x - axisPoint.x, s.pos.y - axisPoint.y, s.pos.z - axisPoint.z };
			const float d = sqrtf(o.x * o.x + o.y * o.y + o.z * o.z);
			const float full = Rg + 0.6f * ReachRadius(s, age);
			// Moving into it: the gun unzips the heat smoke and trail (one arm to each side of the barrel).
			if (zip && Settings.volumeUnzip && age >= UnzipAge && gunSpeed > 40.0f && !s.unzipped && d < full * 1.3f) {
				const float across = o.x * right.x + o.y * right.y + o.z * right.z;
				Unzip(c, i, zip, across, full, right.x, right.y, right.z);
			}
			if (d >= full) continue;
			// Young smoke grows into the rule from 0.1 s to 0.5 s old while the gun is still (it is then pushed out bit by bit,
			// each point along its own way out); smoke the moving gun has moved past is pushed out at once, young or not
			// (walking forward, the gun overtakes the smoke it has just made). At the tip, always by age.
			float grown = (age - 0.1f) / 0.4f;
			if (!atTip && grown < moving) grown = moving;
			grown = grown < 0.0f ? 0.0f : grown > 1.0f ? 1.0f : grown;
			const float reach = full * grown;
			if (d >= reach) continue;
			// Out from the barrel, leaning near its middle toward the point's own way out: the way it went round before, its
			// side, or over the top. Gradual (none from 0.35 of the reach out), so there is no sudden switch of direction.
			V3 own = up;
			if (HasWay(s.gunDir)) {
				const float gb2 = s.gunDir.x * b.x + s.gunDir.y * b.y + s.gunDir.z * b.z;
				const V3 g = { s.gunDir.x - b.x * gb2, s.gunDir.y - b.y * gb2, s.gunDir.z - b.z * gb2 };
				const float gl = sqrtf(g.x * g.x + g.y * g.y + g.z * g.z);
				if (gl > 0.05f) own = V3{ g.x / gl, g.y / gl, g.z / gl };
			}
			else if (s.side != 0.0f) own = V3{ right.x * s.side, right.y * s.side, right.z * s.side };
			const float lean = 0.35f * reach - d;
			V3 dir = o;
			if (lean > 0.0f) { dir.x += own.x * lean; dir.y += own.y * lean; dir.z += own.z * lean; }
			const float dl = sqrtf(dir.x * dir.x + dir.y * dir.y + dir.z * dir.z);
			dir = dl > 0.001f ? V3{ dir.x / dl, dir.y / dl, dir.z / dl } : own;
			V3 to = { axisPoint.x + dir.x * reach, axisPoint.y + dir.y * reach, axisPoint.z + dir.z * reach };
			// In front of the barrel as it sweeps across (faster than 20 units per second across it): round it to the side
			// the point is on instead (shoved straight ahead it would ride along with the gun).
			if (sweep > 40.0f && d > 0.01f) {
				const float ahead = (o.x * -sweepDir.x + o.y * -sweepDir.y + o.z * -sweepDir.z) / d;   // 1 right in front
				if (ahead > 0.0f) {
					const float across = (o.x * sweepSide.x + o.y * sweepSide.y + o.z * sweepSide.z) / d;
					const V3 g = WayRound(c, i, b, sweepSide, across);
					const float w = ahead * (sweep < 80.0f ? (sweep - 40.0f) / 40.0f : 1.0f);
					const V3 round = { axisPoint.x + g.x * reach, axisPoint.y + g.y * reach, axisPoint.z + g.z * reach };
					to.x += (round.x - to.x) * w; to.y += (round.y - to.y) * w; to.z += (round.z - to.z) * w;
					// A blend of two places on the barrel's edge can fall just inside it: out to the edge again.
					V3 e = { to.x - axisPoint.x, to.y - axisPoint.y, to.z - axisPoint.z };
					const float el = sqrtf(e.x * e.x + e.y * e.y + e.z * e.z);
					if (el > 0.01f && el < reach) { to.x = axisPoint.x + e.x / el * reach; to.y = axisPoint.y + e.y / el * reach; to.z = axisPoint.z + e.z / el * reach; }
				}
			}
			s.pos.x += (to.x - s.pos.x) * ease; s.pos.y += (to.y - s.pos.y) * ease; s.pos.z += (to.z - s.pos.z) * ease;
		}
		// A piece passing through the barrel is split (unless both ends went the same way, or it is just leaving the muzzle,
		// or it is young smoke by a still gun).
		for (int i = 1; i < c.count; i++) {
			if (!c.p[i].link) continue;
			if (c.p[i].unzipped && c.p[i - 1].unzipped && c.p[i].side == c.p[i - 1].side) continue;
			if (SmokeClock - c.p[i].born < 0.1f || SmokeClock - c.p[i - 1].born < 0.1f) continue;
			if (moving < 1.0f && (SmokeClock - c.p[i].born < 0.5f || SmokeClock - c.p[i - 1].born < 0.5f)) continue;
			{   // both went the same way round
				const V3& g0 = c.p[i - 1].gunDir;
				const V3& g1 = c.p[i].gunDir;
				if (g0.x * g1.x + g0.y * g1.y + g0.z * g1.z > 0.5f) continue;
			}
			if (ShapeOn) {                                                 // the real shape: inside it a quarter, half or three quarters along
				const V3& p0 = c.p[i - 1].pos;
				const V3& p1 = c.p[i].pos;
				const V3 segMid = { 0.5f * (p0.x + p1.x), 0.5f * (p0.y + p1.y), 0.5f * (p0.z + p1.z) };
				const float sdx = p1.x - p0.x, sdy = p1.y - p0.y, sdz = p1.z - p0.z;
				const float segHalf = 0.5f * sqrtf(sdx * sdx + sdy * sdy + sdz * sdz);
				if (!PointNearGunBounds(segMid, segHalf)) continue;
				bool through = false;
				for (int k = 1; k <= 3 && !through; k++) {
					const float w = 0.25f * k;
					V3 nn;
					through = GunSurface(V3{ p0.x + (p1.x - p0.x) * w, p0.y + (p1.y - p0.y) * w, p0.z + (p1.z - p0.z) * w }, &nn) < 0.0f;
				}
				if (!through) continue;
			}
			else if (SegmentDistance2(c.p[i - 1].pos, c.p[i].pos, m, back) >= Rg * Rg) continue;
			c.p[i].link = false;
			if (frayLook) for (int e = i - 1; e <= i; e++) {
				SmokePoint& t = c.p[e];
				if (t.frayed) continue;
				t.frayed = true;
				if (Random01() > Settings.volumeTendrils) continue;
				V3 out;                                                   // away from the gun
				if (ShapeOn) GunSurface(t.pos, &out);
				else {
					float al = (t.pos.x - m.x) * b.x + (t.pos.y - m.y) * b.y + (t.pos.z - m.z) * b.z;
					al = al < 0.0f ? 0.0f : al > L ? L : al;
					out = V3{ t.pos.x - (m.x + b.x * al), t.pos.y - (m.y + b.y * al), t.pos.z - (m.z + b.z * al) };
				}
				SpawnTendril(t, PointRadius(t, SmokeClock - t.born), out, *frayLook, drift);
			}
		}
	}

	// The way round the barrel a point goes (across the barrel, unit length): the direction it chose before, made square to
	// the barrel as it is now; or, the first time, the side of the sweep it is clearly on (across, along `side`); right in
	// front of the barrel, the way its neighbours in the strand went (so the strand goes round together), or else the side it
	// leans to.
	inline bool HasWay(const V3& g) { return g.x != 0.0f || g.y != 0.0f || g.z != 0.0f; }
	inline V3 WayRound(SmokeChain& c, int i, const V3& b, const V3& side, float across) {
		SmokePoint& s = c.p[i];
		if (!HasWay(s.gunDir)) {
			const bool clear = fabsf(across) > 0.3f;
			if (!clear && i > 0 && s.link && HasWay(c.p[i - 1].gunDir)) s.gunDir = c.p[i - 1].gunDir;
			else if (!clear && i + 1 < c.count && c.p[i + 1].link && HasWay(c.p[i + 1].gunDir)) s.gunDir = c.p[i + 1].gunDir;
			else {
				const float sign = across < 0.0f ? -1.0f : 1.0f;
				s.gunDir = V3{ side.x * sign, side.y * sign, side.z * sign };
			}
		}
		const float gb = s.gunDir.x * b.x + s.gunDir.y * b.y + s.gunDir.z * b.z;
		V3 g = { s.gunDir.x - b.x * gb, s.gunDir.y - b.y * gb, s.gunDir.z - b.z * gb };
		const float gl = sqrtf(g.x * g.x + g.y * g.y + g.z * g.z);
		return gl > 0.05f ? V3{ g.x / gl, g.y / gl, g.z / gl } : side;
	}

	// For the log: a rule that moves a smoke point more than 4 units in one frame, and more than half again what the gun or
	// you (pace, units per second) moved that frame, makes a visible jump (less is smoke carried along at the speed of what
	// pushes it); the first 40 of the session are written down (which smoke, how old, how far, by which rule, how fast the gun
	// and you were moving, and the frame's length).
	inline int JumpsLogged = 0;
	inline void NoteJumps(const SmokeChain& c, const V3* before, const char* rule, float pace, float dt) {
		if (JumpsLogged >= 40) return;
		const float carried = 1.5f * pace * dt + 1.0f;
		const float limit = carried > 4.0f ? carried : 4.0f;
		for (int i = 0; i < c.count; i++) {
			const V3& p = c.p[i].pos;
			const float dx = p.x - before[i].x, dy = p.y - before[i].y, dz = p.z - before[i].z;
			const float moved2 = dx * dx + dy * dy + dz * dz;
			if (moved2 <= limit * limit) continue;
			const char* name = "tendril";
			for (int k = 0; k < ChainCount; k++) if (&c == &Chains[k]) name = ChainNames[k];
			if (&c == &Twins[0] || &c == &Twins[1]) name = "twin arm";
			JumpsLogged++;
			DebugLine("volumetric smoke jump: %s point %.2f s old moved %.1f units in one frame by %s (gun moving %.0f units/s, you %.0f; frame %.0f ms)",
				name, SmokeClock - c.p[i].born, sqrtf(moved2), rule,
				sqrtf(VolumeGunVel.x * VolumeGunVel.x + VolumeGunVel.y * VolumeGunVel.y + VolumeGunVel.z * VolumeGunVel.z),
				sqrtf(VolumePlayerVel.x * VolumePlayerVel.x + VolumePlayerVel.y * VolumePlayerVel.y), dt * 1000.0f);
			return;
		}
	}

	// ---- Air flowing round a pole (the gun's barrel, your body) --------------------------------------------------------
	// The air streaming past a solid pole parts in front of it, speeds up past its sides and closes in behind it. For smoke
	// at `o` from the pole's axis (square to it, length d) where the pole reaches out to a, with the air streaming past the
	// pole at U (square to its axis, speed u): how much the air there moves differently from the free stream,
	// (a/d)^2 (U - 2 (U.er) er), so none goes into the pole; plus, in front of it (where that air would stop dead against the
	// pole and ride along with it), a turn round it the way the smoke goes (`way`, unit, square to the axis), so it slides
	// past instead of being pushed ahead. Added to the smoke's movement (not its own speed): it acts at once, starts well
	// before the pole arrives and stops when the pole has passed. Fades out between 3 and 4 times the reach; inside the reach
	// only the sliding round is left (no air into or out of the pole there).
	inline V3 PoleFlow(const V3& o, float d, float a, const V3& U, float u, const V3& way) {
		if (d < 0.01f || d >= 4.0f * a || u < 1.0f) return V3{};
		const V3 er = { o.x / d, o.y / d, o.z / d };
		const float q = d > a ? a * a / (d * d) : 1.0f, ue = U.x * er.x + U.y * er.y + U.z * er.z;
		V3 v = { q * (U.x - 2.0f * ue * er.x), q * (U.y - 2.0f * ue * er.y), q * (U.z - 2.0f * ue * er.z) };
		if (ue < 0.0f) {
			const float across = er.x * way.x + er.y * way.y + er.z * way.z;
			const float turn = u * (-ue / u) * (1.0f - fabsf(across)) * (d > a ? a / d : 1.0f);   // 1 right in front, 0 at the sides
			v.x += way.x * turn; v.y += way.y * turn; v.z += way.z * turn;
		}
		if (d > 3.0f * a) {
			const float f = 1.0f - (d - 3.0f * a) / a;
			const float s = f * f * (3.0f - 2.0f * f);
			v.x *= s; v.y *= s; v.z *= s;
		}
		return v;
	}

	// ---- Stirred smoke spreads out ------------------------------------------------------------------------------------
	// Real smoke that is stirred up (walked into, cut by the gun, caught in a whirlpool) mixes with the air round it: it
	// billows out wider and thinner (the same smoke over more air), its points wander apart so a strand frays into a loose
	// cloud, and its edges break up into wisps. Each point's stir follows how hard the air round it is being moved: the flow
	// round your body and the gun, the whirlpools, being inside your reach, the pushes that keep it out of you and the gun
	// (80 units per second counts as fully stirred; splitting in two stirs it too). It rises quickly and settles over about a
	// second. While stirred a point widens (up to 3 times as wide) and thins faster still, curls and wanders more (UpdateChain),
	// is drawn wispier (counted as older for the edge detail), and when strongly stirred may peel off a tendril along the way
	// it is pushed. [Volume] fDiffuse: how much (0 = none, 1 = normal, higher = more).

	// The keep-out rules' pushes this frame stir the points they moved (`before`: the positions before the rule).
	inline void NotePushes(const SmokeChain& c, const V3* before, float* stirIn, V3* stirDir, float dt) {
		if (dt <= 0.0001f) return;
		for (int i = 0; i < c.count; i++) {
			const V3 m = { (c.p[i].pos.x - before[i].x) / dt, (c.p[i].pos.y - before[i].y) / dt, (c.p[i].pos.z - before[i].z) / dt };
			const float speed = sqrtf(m.x * m.x + m.y * m.y + m.z * m.z);
			if (speed < 1.0f) continue;
			stirIn[i] += speed / 80.0f;
			stirDir[i] = V3{ stirDir[i].x + m.x, stirDir[i].y + m.y, stirDir[i].z + m.z };
		}
	}

	inline void Diffuse(SmokeChain& c, const float* stirIn, const V3* stirDir, float dt, const VolLook* frayLook, bool drift) {
		const float k = Settings.volumeDiffuse;
		const float rise = 1.0f - expf(-dt / 0.08f), settle = expf(-dt / 0.8f);
		for (int i = 0; i < c.count; i++) {
			SmokePoint& s = c.p[i];
			// A burst billows the smoke out as it flies: it swells (up to 3.5 times as wide) into a puff, thinning less than its
			// widening (it still reads as a puff), then settles and thins as the stir dies down.
			const float kick = sqrtf(s.kick.x * s.kick.x + s.kick.y * s.kick.y + s.kick.z * s.kick.z);
			if (kick > 1.0f && s.spread < 3.5f) {
				float b = expf(3.0f * kick / 80.0f * dt);
				if (s.spread * b > 3.5f) b = 3.5f / s.spread;
				s.spread *= b;
				s.opacity /= powf(b, 0.4f);
			}
			if (k <= 0.0f) continue;
			const float in = stirIn[i] < 1.5f ? stirIn[i] : 1.5f;
			s.stir = in > s.stir ? s.stir + (in - s.stir) * rise : s.stir * settle;
			if (s.stir < 0.01f) continue;
			// Wider (up to 3 times as wide), and thinner than the widening alone (it mixes into the air it spreads through, so it
			// fades into a ragged veil rather than swelling into a puff).
			float f = expf(1.2f * k * s.stir * dt);
			if (s.spread * f > 3.0f) f = 3.0f / s.spread;
			if (f > 1.0f) { s.spread *= f; s.opacity /= powf(f, 1.6f); }
			// Strongly stirred: a wisp may peel off, the way it is being pushed.
			if (frayLook && !s.frayed && s.stir > 0.7f && Random01() < Settings.volumeTendrils * s.stir * k * dt * 1.5f) {
				s.frayed = true;
				SpawnTendril(s, PointRadius(s, SmokeClock - s.born), stirDir[i], *frayLook, drift);
			}
		}
	}

	// ---- Bursts: smoke you run or swing through is thrown outward --------------------------------------------------------
	// Running (or swinging the gun) through smoke hits it: the air you shove carries it outward and a little up in a quick
	// puff, and drags what is just behind you along a little (your wake); it billows as it flies (Diffuse) and settles as
	// the burst dies away over about a third of a second (UpdateChain). out: away from you (or the gun's surface) there;
	// wd: the way you or the gun move (unit length); u: how fast; hit: 1 right against it .. 0 at the edge of its
	// reach. Keeps the stronger burst wanted this frame. [Volume] fBurst: how strong (0 = none).
	inline void WantBurst(V3& want, const V3& out, const V3& fwd, float u, float hit) {
		const float k = Settings.volumeBurst * u * (hit > 1.0f ? 1.0f : hit);
		if (k <= 0.0f) return;
		const float facing = out.x * fwd.x + out.y * fwd.y + out.z * fwd.z;      // 1 in front of it, 0 beside it, -1 behind it
		float outward = facing + 0.6f;                                            // in front and beside: out; behind: hardly
		outward = outward < 0.0f ? 0.0f : outward > 1.0f ? 1.0f : outward;
		const float along = 0.3f + 0.3f * (facing < 0.0f ? -facing : 0.0f);       // dragged along, more so behind (the wake)
		const V3 v = { (out.x * 0.85f * outward + fwd.x * along) * k, (out.y * 0.85f * outward + fwd.y * along) * k,
			(out.z * 0.85f * outward + fwd.z * along + 0.25f) * k };
		if (v.x * v.x + v.y * v.y + v.z * v.z > want.x * want.x + want.y * want.y + want.z * want.z) want = v;
	}

	// ---- Bullets: every shot punches through the smoke ------------------------------------------------------------------
	// A bullet flies from the muzzle to where you aim (the camera, handed over by NVR every frame: GunFX_SetView; without it,
	// along the barrel) and shoves the air round its path aside: smoke within reach of the path is thrown outward from it and
	// a little along it (the bullet's wake), so a tunnel opens through the smoke, billows out (Diffuse) and fills in again as
	// the burst dies away (UpdateChain). The smoke of the shot itself is left alone: the next shot cuts through it. The haze's
	// blobs are too big to show a tunnel by moving them: NVR clears a tunnel through the haze itself along each recent
	// bullet's path (GunFX_GetBullets). [Volume] fBullet: how hard (0 = off), fBulletReach: how far from the path (game
	// units; a big puff is reached by half its radius more).
	struct Bullet { V3 from, dir; float at; };
	inline const int BulletMax = 16;
	inline Bullet Bullets[BulletMax] = {};
	inline int BulletNext = 0;
	inline void NoteBullet(const V3& muzzle, bool view, const V3& eye, const V3& fwd) {
		if (Settings.volumeBullet <= 0.0f) return;
		V3 dir = { -VolumeGunBack.x, -VolumeGunBack.y, -VolumeGunBack.z };
		if (view) {                                                // toward the point you aim at, 1500 units ahead
			const V3 aim = { eye.x + fwd.x * 1500.0f - muzzle.x, eye.y + fwd.y * 1500.0f - muzzle.y, eye.z + fwd.z * 1500.0f - muzzle.z };
			const float l = sqrtf(aim.x * aim.x + aim.y * aim.y + aim.z * aim.z);
			if (l > 1.0f) dir = V3{ aim.x / l, aim.y / l, aim.z / l };
		}
		const float dl = sqrtf(dir.x * dir.x + dir.y * dir.y + dir.z * dir.z);
		if (dl < 0.5f) return;
		Bullets[BulletNext] = Bullet{ muzzle, V3{ dir.x / dl, dir.y / dl, dir.z / dl }, SmokeClock };
		BulletNext = (BulletNext + 1) % BulletMax;
	}
	// The burst the bullets fired in the last 0.08 s throw a smoke point out with (kept if stronger than want).
	inline void BulletBurst(V3& want, const SmokePoint& s, float age) {
		if (Settings.volumeBullet <= 0.0f) return;
		for (const Bullet& b : Bullets) {
			const float since = SmokeClock - b.at;
			if (b.at <= 0.0f || since < 0.0f || since > 0.08f || s.born >= b.at) continue;
			const V3 rel = { s.pos.x - b.from.x, s.pos.y - b.from.y, s.pos.z - b.from.z };
			const float along = rel.x * b.dir.x + rel.y * b.dir.y + rel.z * b.dir.z;
			if (along < 0.0f || along > 1500.0f) continue;
			V3 off = { rel.x - b.dir.x * along, rel.y - b.dir.y * along, rel.z - b.dir.z * along };
			const float d = sqrtf(off.x * off.x + off.y * off.y + off.z * off.z);
			const float reach = Settings.volumeBulletReach + 0.5f * PointRadius(s, age);
			if (d >= reach) continue;
			if (d < 0.01f) {                                       // right on the path: out to any side
				off = fabsf(b.dir.z) < 0.9f ? V3{ -b.dir.y, b.dir.x, 0.0f } : V3{ 1.0f, 0.0f, 0.0f };
				const float ol = sqrtf(off.x * off.x + off.y * off.y + off.z * off.z);
				off = V3{ off.x / ol * 0.01f, off.y / ol * 0.01f, off.z / ol * 0.01f };
			}
			const float dd = d > 0.01f ? d : 0.01f;
			float hit = 1.0f - d / reach;
			hit = hit * hit * (3.0f - 2.0f * hit);
			const float k = Settings.volumeBullet * 90.0f * hit;
			const V3 v = { off.x / dd * k + b.dir.x * 0.4f * k, off.y / dd * k + b.dir.y * 0.4f * k, off.z / dd * k + b.dir.z * 0.4f * k };
			if (v.x * v.x + v.y * v.y + v.z * v.z > want.x * want.x + want.y * want.y + want.z * want.z) want = v;
		}
	}

	// Air shoved aside has momentum: smoke the air round you or the gun carried away keeps a share of that motion (and lifts
	// a little), so it flies on outward after you pass instead of stopping dead (low: what the parting air moved it with).
	inline void KeepMomentum(V3& want, const V3& flow) {
		const float k = Settings.volumeBurst * 1.6f;
		if (k <= 0.0f) return;
		const float fl = sqrtf(flow.x * flow.x + flow.y * flow.y + flow.z * flow.z);
		const V3 v = { flow.x * k, flow.y * k, flow.z * k + fl * k * 0.3f };
		if (v.x * v.x + v.y * v.y + v.z * v.z > want.x * want.x + want.y * want.y + want.z * want.z) want = v;
	}

	// Moves and ages one chain; emits a new point while its source is on.
	inline void UpdateChain(SmokeChain& c, const SmokeSource& src, float dt, const VolLook& v) {
		const float rise = v.rise * Settings.volumeRise;
		const float curl = v.curl * Settings.volumeCurl;
		const float keep = expf(-src.drag * dt);
		// How hard the air round each point is being moved this frame (see Diffuse), and which way.
		static float stirIn[ChainMax];
		static V3 stirDir[ChainMax];
		for (int i = 0; i < c.count; i++) {
			SmokePoint& s = c.p[i];
			const float age = SmokeClock - s.born;
			stirIn[i] = 0.0f;
			stirDir[i] = V3{};
			const float bodyShare = BodyShare(s.pos);
			BodyShareOf[i] = bodyShare;
			// Slowly changing sideways push, stronger with age (the strand bends gently low and drifts more higher up), and
			// stronger and up and down too where the smoke is stirred, so its points wander apart (it frays and spreads).
			const float w = s.seed + SmokeClock * 0.6f;
			const float stirred = Settings.volumeDiffuse * s.stir;
			const float push = curl * (0.3f + age) * (1.0f + 3.0f * stirred);
			s.vel.x += (sinf(w + s.pos.z * 0.05f) + 0.5f * sinf(w * 2.3f + s.pos.z * 0.11f)) * push * dt;
			s.vel.y += (cosf(w * 0.8f + s.pos.z * 0.06f) + 0.5f * sinf(w * 1.7f + 1.3f)) * push * dt;
			s.vel.z += rise * dt + (sinf(w * 1.3f + 2.1f) + 0.5f * sinf(w * 2.9f + s.pos.x * 0.07f)) * push * stirred * 0.6f * dt;
			// Drag toward the moving air: horizontally the smoke takes on the wind (still air: it just slows down).
			const float windKeep = keep * VolumeWindKeep;
			s.vel.x = VolumeWind.x + (s.vel.x - VolumeWind.x) * windKeep;
			s.vel.y = VolumeWind.y + (s.vel.y - VolumeWind.y) * windKeep;
			s.vel.z *= keep;
			// Your body (an upright capsule from your feet to the top of your head): smoke inside it is pushed out, and
			// thins where it is stirred, so it never cuts through you. While you move it flows around you, as air does:
			// smoke ahead of you slides aside (rather than being shoved ahead and carried along), smoke behind you is pulled
			// into your wake. Smoke made within your reach is left alone until 0.1 s old (and the push grows in until 0.4 s), so it still leaves
			// the barrel and the port cleanly.
			if (VolumePlayerOn && (s.clear || age > 0.1f)) {
				const float R = Settings.volumePlayerRadius;
				float cz = s.pos.z;
				const float lo = VolumePlayerFeet.z + R, hi = VolumePlayerFeet.z + Settings.volumePlayerHeight - R;
				cz = cz < lo ? lo : cz > hi ? hi : cz;
				const float dx = s.pos.x - VolumePlayerFeet.x, dy = s.pos.y - VolumePlayerFeet.y, dz = s.pos.z - cz;
				const float reach = R + 0.7f * ReachRadius(s, age);
				const float d2 = dx * dx + dy * dy + dz * dz;
				if (d2 < reach * reach) {
					const float d = sqrtf(d2);
					float overlap = (1.0f - d / reach) * bodyShare;
					if (!s.clear && age < 0.4f) overlap *= (age - 0.1f) / 0.3f;
					const V3 out = d > 0.01f ? V3{ dx / d, dy / d, dz / d } : V3{ 1.0f, 0.0f, 0.0f };
					const float shove = Settings.volumePlayerPush * overlap;
					V3 target = { out.x * shove, out.y * shove, out.z * shove };
					// From pushed straight out (standing) to flowing around you (walking), gradually between 20 and 80 units
					// per second, so a shuffle or a still stance does not flip it back and forth.
					const float speed = sqrtf(VolumePlayerVel.x * VolumePlayerVel.x + VolumePlayerVel.y * VolumePlayerVel.y);
					const float flow = speed < 20.0f ? 0.0f : speed > 80.0f ? 1.0f : (speed - 20.0f) / 60.0f;
					if (flow > 0.0f) {
						const float fx = VolumePlayerVel.x / speed, fy = VolumePlayerVel.y / speed;   // your heading
						const float rx = fy, ry = -fx;                                                // its right
						const float ahead = out.x * fx + out.y * fy;
						const float across = out.x * rx + out.y * ry;
						if (!s.unzipped) s.side = ChooseSide(c, i, across, fabsf(across) > 0.25f);   // the side it is on
						const float aside = shove + speed * 0.5f;
						V3 flowing = { rx * s.side * aside, ry * s.side * aside, target.z };
						if (ahead < 0.0f) { flowing.x += fx * speed * 0.5f; flowing.y += fy * speed * 0.5f; }   // the wake
						target.x += (flowing.x - target.x) * flow;
						target.y += (flowing.y - target.y) * flow;
					}
					const float k = 1.0f - expf(-10.0f * overlap * dt);
					s.vel.x += (target.x - s.vel.x) * k;
					s.vel.y += (target.y - s.vel.y) * k;
					s.vel.z += (target.z - s.vel.z) * k;
					s.opacity *= expf(-Settings.volumeStir * overlap * dt);
					stirIn[i] += overlap;                                  // inside your reach: stirred
				}
			}
			// Drift: the heat smoke and trail lean toward the right of where you aim and a little away from you, so they
			// keep out of the middle of your view (and away from your body as you walk); it grows in over the first 0.6 s,
			// so the smoke still leaves the barrel straight. Only adds speed that way, relative to the wind.
			if (src.drift && VolumeGunOn) {
				float grown = age / 0.6f;
				grown = grown < 0.0f ? 0.0f : grown > 1.0f ? 1.0f : grown;
				const float k = 1.0f - expf(-1.5f * grown * dt);
				const float rx = s.vel.x - VolumeWind.x, ry = s.vel.y - VolumeWind.y;
				const float right = rx * VolumeAimRight.x + ry * VolumeAimRight.y;
				if (right < Settings.volumeDriftRight) {
					s.vel.x += VolumeAimRight.x * (Settings.volumeDriftRight - right) * k;
					s.vel.y += VolumeAimRight.y * (Settings.volumeDriftRight - right) * k;
				}
				const float away = rx * VolumeAimForward.x + ry * VolumeAimForward.y;
				if (away < Settings.volumeDriftAway) {
					s.vel.x += VolumeAimForward.x * (Settings.volumeDriftAway - away) * k;
					s.vel.y += VolumeAimForward.y * (Settings.volumeDriftAway - away) * k;
				}
			}
			// The air flowing round the gun and your body as they move (PoleFlow): the smoke near them is carried round them
			// the way air is, starting before they arrive, so it parts in front of them and slides past their sides instead of
			// being shoved aside at the last moment (KeepOutOfGun and KeepOutOfBody stay as the last guard). Smoke younger
			// than 0.1 s is left alone, so it still leaves the muzzle and the port cleanly. Swirls behind them are the
			// whirlpools of ShedVortices.
			V3 around = {};
			V3 burst = {};                                           // the burst the gun or you would throw it out with (WantBurst)
			if (!src.haze) BulletBurst(burst, s, age);                     // and the bullets fired through it
			if (ShapeOn && VolumeGunOn && Settings.volumeWrapGun && age > 0.1f) {
				// The gun's real shape: air meeting its surface stops going into it and turns along it (nearer the surface,
				// more; out to about four times fGunRadius), and in front of a sweep it goes round the way the smoke goes
				// (WayRound), so smoke parts round the barrel, the sights and the magazine before they reach it.
				const float L = Settings.volumeGunRadius > 0.5f ? Settings.volumeGunRadius : 0.5f;
				V3 n = {};
				const float dist = PointNearGunBounds(s.pos, 4.0f * L) ? GunSurface(s.pos, &n) : 1e3f;
				if (dist < 4.0f * L && (n.x != 0.0f || n.y != 0.0f || n.z != 0.0f)) {
					const V3 U = { VolumeWind.x - VolumeGunVel.x, VolumeWind.y - VolumeGunVel.y, -VolumeGunVel.z };   // the air past the gun
					const float u = sqrtf(U.x * U.x + U.y * U.y + U.z * U.z);
					const float un = U.x * n.x + U.y * n.y + U.z * n.z;
					// Sliding along the gun (walking or running with it): the air rubbing past its surface churns the smoke there,
					// so smoke streaming back along the barrel spreads into a thin veil over the gun and peels off it in wisps
					// (Diffuse), instead of staying a thin line hidden behind the barrel. Within 2 x fGunRadius of the surface, from
					// 30 units per second of air along the barrel, full at 150 (a sideways sweep stirs it through `around`).
					{
						const V3& gb = VolumeGunBack;
						const float slide = fabsf(U.x * gb.x + U.y * gb.y + U.z * gb.z);
						const float nearGun = dist < 2.0f * L ? 1.0f - (dist > 0.0f ? dist : 0.0f) / (2.0f * L) : 0.0f;
						const float rub = slide < 30.0f ? 0.0f : slide > 150.0f ? 1.0f : (slide - 30.0f) / 120.0f;
	#ifdef GUNFX_REPLAY
						if (!getenv("OLD_BODY") && !getenv("NO_RUB"))
	#endif
						stirIn[i] += 0.8f * nearGun * rub;
					}
					if (u > 40.0f && dist < 1.5f * L) {                        // a real sweep: the gun hits the smoke
						const float hit = 1.0f - (dist > 0.0f ? dist : 0.0f) / (1.5f * L);
						WantBurst(burst, n, V3{ -U.x / u, -U.y / u, -U.z / u }, u, hit);
					}
					if (u > 15.0f && un < 0.0f) {
						const float close = L / (L + (dist > 0.0f ? dist : 0.0f));
						V3 f = { -un * n.x * close * close, -un * n.y * close * close, -un * n.z * close * close };
						if (u > 40.0f) {
							const V3& b = VolumeGunBack;
							const float ub = U.x * b.x + U.y * b.y + U.z * b.z;
							const V3 Uc = { U.x - b.x * ub, U.y - b.y * ub, U.z - b.z * ub };          // across the barrel
							const float uc = sqrtf(Uc.x * Uc.x + Uc.y * Uc.y + Uc.z * Uc.z);
							if (uc > 1.0f) {
								const V3 S = { (b.y * Uc.z - b.z * Uc.y) / uc, (b.z * Uc.x - b.x * Uc.z) / uc, (b.x * Uc.y - b.y * Uc.x) / uc };
								const float across = n.x * S.x + n.y * S.y + n.z * S.z;
								V3 g = WayRound(c, i, b, S, across);
								const float gn = g.x * n.x + g.y * n.y + g.z * n.z;
								g = V3{ g.x - n.x * gn, g.y - n.y * gn, g.z - n.z * gn };              // along the surface
								const float gl = sqrtf(g.x * g.x + g.y * g.y + g.z * g.z);
								if (gl > 0.05f) {
									const float turn = (-un) * (1.0f - fabsf(across)) * close / gl;
									f.x += g.x * turn; f.y += g.y * turn; f.z += g.z * turn;
								}
							}
						}
						float k = u < 30.0f ? (u - 15.0f) / 15.0f : 1.0f;
						if (dist > 3.0f * L) { const float e = 1.0f - (dist - 3.0f * L) / L; k *= e * e * (3.0f - 2.0f * e); }
						around.x += f.x * k; around.y += f.y * k; around.z += f.z * k;
						if (u > 40.0f) KeepMomentum(burst, V3{ f.x * k, f.y * k, f.z * k });
					}
				}
			}
			else if (VolumeGunOn && Settings.volumeWrapGun && age > 0.1f) {
				// The gun as a tube (until its real shape is ready, or with [Volume] bGunShape 0): across the barrel only (air
				// along it just slides along it), within its length.
				const V3& m = VolumeGunMuzzle;
				const V3& b = VolumeGunBack;
				const float along = (s.pos.x - m.x) * b.x + (s.pos.y - m.y) * b.y + (s.pos.z - m.z) * b.z;
				if (along > 0.0f && along < Settings.volumeGunLength) {
					const V3 o = { s.pos.x - (m.x + b.x * along), s.pos.y - (m.y + b.y * along), s.pos.z - (m.z + b.z * along) };
					const float d = sqrtf(o.x * o.x + o.y * o.y + o.z * o.z);
					const float a = Settings.volumeGunRadius + 0.6f * ReachRadius(s, age);
					V3 U = { VolumeWind.x - VolumeGunVel.x, VolumeWind.y - VolumeGunVel.y, -VolumeGunVel.z };
					const float ub = U.x * b.x + U.y * b.y + U.z * b.z;
					U = V3{ U.x - b.x * ub, U.y - b.y * ub, U.z - b.z * ub };
					const float u = sqrtf(U.x * U.x + U.y * U.y + U.z * U.z);
					if (u > 15.0f && d > 0.01f && d < 4.0f * a) {
						// The way round: across the sweep, to the side the smoke is on (remembered, see WayRound); only for a
						// real sweep (faster than 40), not the gun's small drift.
						V3 way = {};
						const V3 uh = { U.x / u, U.y / u, U.z / u };
						if (u > 40.0f) {
							const V3 S = { b.y * uh.z - b.z * uh.y, b.z * uh.x - b.x * uh.z, b.x * uh.y - b.y * uh.x };
							way = WayRound(c, i, b, S, (o.x * S.x + o.y * S.y + o.z * S.z) / d);
						}
						const float ramp = u < 30.0f ? (u - 15.0f) / 15.0f : 1.0f;   // eases in from 15 to 30 units per second
						const V3 f = PoleFlow(o, d, a, U, u, way);
						around.x += f.x * ramp; around.y += f.y * ramp; around.z += f.z * ramp;
						if (u > 40.0f) KeepMomentum(burst, V3{ f.x * ramp, f.y * ramp, f.z * ramp });
						const float gap = d - a, reachOut = 1.5f * Settings.volumeGunRadius;
						if (u > 40.0f && gap < reachOut)
							WantBurst(burst, V3{ o.x / d, o.y / d, o.z / d }, V3{ -uh.x, -uh.y, -uh.z }, u, 1.0f - (gap > 0.0f ? gap : 0.0f) / reachOut);
					}
				}
			}
			if (VolumePlayerOn && Settings.volumePlayerPush > 0.0f && (s.clear || age > 0.1f)) {
				// Your body: an upright pole (rounding off above your head and below your feet), the air streaming past it
				// as you walk; smoke made within your reach (the ejection port's) takes it in gradually until 0.4 s old.
				const float R = Settings.volumePlayerRadius;
				const float bottom = VolumePlayerFeet.z, top = VolumePlayerFeet.z + Settings.volumePlayerHeight;
				const float a = R + 0.7f * ReachRadius(s, age);
				const float dz = s.pos.z < bottom ? bottom - s.pos.z : s.pos.z > top ? s.pos.z - top : 0.0f;
				const V3 U = { VolumeWind.x - VolumePlayerVel.x, VolumeWind.y - VolumePlayerVel.y, 0.0f };
				const float u = sqrtf(U.x * U.x + U.y * U.y);
				const V3 o = { s.pos.x - VolumePlayerFeet.x, s.pos.y - VolumePlayerFeet.y, 0.0f };
				const float d = sqrtf(o.x * o.x + o.y * o.y);
				if (u > 15.0f && dz < a && d > 0.01f && d < 4.0f * a) {
					const V3 S = { -U.y / u, U.x / u, 0.0f };                       // the right of where you walk
					const float across = (o.x * S.x + o.y * S.y) / d;
					if (!s.unzipped) s.side = ChooseSide(c, i, across, fabsf(across) > 0.25f);
					const V3 way = { S.x * s.side, S.y * s.side, 0.0f };
					float k = u < 30.0f ? (u - 15.0f) / 15.0f : 1.0f;
					k *= (1.0f - dz / a) * bodyShare;
					if (!s.clear && age < 0.4f) k *= (age - 0.1f) / 0.3f;   // made within your reach: takes it in gradually
					V3 f = PoleFlow(o, d, a, U, u, way);
					// Behind you the flow would pull smoke back in to your rear edge, where it piled up (2026-10-07): only the
					// sideways slide is kept there, so the trail drifts off behind you instead of collecting at your back.
					const float ue = (U.x * o.x + U.y * o.y) / d;          // > 0: behind you (downstream)
					const float radial = (f.x * o.x + f.y * o.y) / d;      // < 0: pulled in toward your edge
					if (ue > 0.0f && radial < 0.0f) { f.x -= radial * o.x / d; f.y -= radial * o.y / d; }
					around.x += f.x * k; around.y += f.y * k;
					const float gap = d - a;                                     // running into it: you hit the smoke
					if (u > 40.0f && gap < 1.2f * a)
						WantBurst(burst, V3{ o.x / d, o.y / d, 0.0f }, V3{ -U.x / u, -U.y / u, 0.0f }, u, k * (1.0f - (gap > 0.0f ? gap : 0.0f) / (1.2f * a)));
					if (u > 40.0f) KeepMomentum(burst, V3{ f.x * k, f.y * k, 0.0f });
				}
			}
			{   // the burst: up to what the hit gives it within 0.05 s, dying away over about a third of a second
				const float want2 = burst.x * burst.x + burst.y * burst.y + burst.z * burst.z;
				const float have2 = s.kick.x * s.kick.x + s.kick.y * s.kick.y + s.kick.z * s.kick.z;
				if (want2 > have2) {
					const float k = 1.0f - expf(-dt / 0.05f);
					s.kick.x += (burst.x - s.kick.x) * k; s.kick.y += (burst.y - s.kick.y) * k; s.kick.z += (burst.z - s.kick.z) * k;
				}
				const float fade = expf(-dt / 0.35f);
				s.kick.x *= fade; s.kick.y *= fade; s.kick.z *= fade;
				around.x += s.kick.x; around.y += s.kick.y; around.z += s.kick.z;   // (stirs it too, below)
			}
			const V3 swirl = VortexCount ? VortexFlow(s.pos) : V3{};
			{   // the air moved round it (by your body, the gun and the whirlpools) stirs it
				const V3 m = { around.x + swirl.x, around.y + swirl.y, around.z + swirl.z };
				stirIn[i] += sqrtf(m.x * m.x + m.y * m.y + m.z * m.z) / 80.0f;
				stirDir[i] = V3{ stirDir[i].x + m.x, stirDir[i].y + m.y, stirDir[i].z + m.z };
			}
			s.pos.x += (s.vel.x + swirl.x + around.x) * dt; s.pos.y += (s.vel.y + swirl.y + around.y) * dt; s.pos.z += (s.vel.z + swirl.z + around.z) * dt;
		}
		// Smoothing: each point inside a strand drifts toward the middle of its neighbours, so the sharp kinks a quick or
		// jittery gun movement leaves in the strand even out within a fraction of a second, as turbulence does to real smoke.
		// It grows in over the first 0.4 s, so the smoke still leaves the barrel straight; the newest point stays on the
		// barrel and a strand's ends stay put. [Volume] fSmooth: how quickly (per second; 0 = off).
		if (Settings.volumeSmooth > 0.0f && c.count > 2) {
			static V3 mid[ChainMax];
			for (int i = 1; i + 1 < c.count; i++) {
				const V3& p0 = c.p[i - 1].pos;
				const V3& p2 = c.p[i + 1].pos;
				mid[i] = V3{ (p0.x + p2.x) * 0.5f, (p0.y + p2.y) * 0.5f, (p0.z + p2.z) * 0.5f };
			}
			for (int i = 1; i + 1 < c.count; i++) {
				if (!c.p[i].link || !c.p[i + 1].link) continue;           // only between two neighbours of the same strand
				float grown = (SmokeClock - c.p[i].born) / 0.4f;
				grown = grown < 0.0f ? 0.0f : grown > 1.0f ? 1.0f : grown;
				const float k = 1.0f - expf(-Settings.volumeSmooth * grown * dt);
				SmokePoint& s = c.p[i];
				s.pos.x += (mid[i].x - s.pos.x) * k;
				s.pos.y += (mid[i].y - s.pos.y) * k;
				s.pos.z += (mid[i].z - s.pos.z) * k;
			}
		}
		static V3 before[ChainMax];
		for (int i = 0; i < c.count; i++) before[i] = c.p[i].pos;
		KeepOutOfBody(c, src.frays ? &v : nullptr, src.drift, src.zip, dt);
		NoteJumps(c, before, "your body's rule", sqrtf(VolumePlayerVel.x * VolumePlayerVel.x + VolumePlayerVel.y * VolumePlayerVel.y), dt);
		NotePushes(c, before, stirIn, stirDir, dt);
		for (int i = 0; i < c.count; i++) before[i] = c.p[i].pos;
		KeepOutOfGun(c, src.frays ? &v : nullptr, src.drift, src.zip, dt);
		NoteJumps(c, before, "the gun's rule", sqrtf(VolumeGunVel.x * VolumeGunVel.x + VolumeGunVel.y * VolumeGunVel.y + VolumeGunVel.z * VolumeGunVel.z), dt);
		NotePushes(c, before, stirIn, stirDir, dt);
		Diffuse(c, stirIn, stirDir, dt, src.frays ? &v : nullptr, src.drift);
		while (c.count && SmokeClock - c.p[0].born > c.p[0].life) {   // expired at the old end
			memmove(&c.p[0], &c.p[1], sizeof(SmokePoint) * (c.count - 1));
			c.count--;
			if (c.count) c.p[0].link = false;
		}
		if (src.on) {
			float spacing = (v.life + v.lifeVar) / (src.points > 2.0f ? src.points : 2.0f);
			if (spacing < Settings.volumeSpacing) spacing = Settings.volumeSpacing;
			const bool jumped = c.count && c.emitting && [&]() {
				const V3& q = c.p[c.count - 1].pos;
				const float dx = src.at.x - q.x, dy = src.at.y - q.y, dz = src.at.z - q.z;
				return dx * dx + dy * dy + dz * dz > 200.0f * 200.0f;
			}();
			if (jumped) c.emitting = false;           // a jump (teleport, load): start a new strand
			// A burst's cluster: points leaving the same spot at different speeds and angles, linked one after the other,
			// so they open up into one irregular cloud; otherwise one point every `spacing` seconds.
			int emit = src.cluster;
			if ((!c.emitting || SmokeClock - c.lastEmit >= spacing) && emit < 1) emit = 1;
			// A strand from a fast-moving gun: a point every maxGap units too, so it stays smooth instead of a few long pieces
			// whipping round (the newest point rides on the source; the one before it lies where the gun was).
			if (emit < 1 && src.maxGap > 0.0f && c.emitting && c.count >= 2) {
				const V3& q = c.p[c.count - 2].pos;
				const float dx = src.at.x - q.x, dy = src.at.y - q.y, dz = src.at.z - q.z;
				if (dx * dx + dy * dy + dz * dz > src.maxGap * src.maxGap) emit = 1;
			}
			for (int e = 0; e < emit; e++) { EmitSmoke(c, src, v); c.emitting = true; }
			// Points that have just left a source inside the barrel slide out along it over their first 0.1 s (following the gun),
			// so the strand starts hidden in the barrel and fresh smoke flows out of its end; then they are on their own.
			if (src.bore.x != 0.0f || src.bore.y != 0.0f || src.bore.z != 0.0f)
				for (int i = 0; i < c.count; i++) {
					const float age = SmokeClock - c.p[i].born;
					if (age >= 0.1f) continue;
					const float k = age / 0.1f;
					c.p[i].pos = V3{ src.at.x + src.bore.x * k, src.at.y + src.bore.y * k, src.at.z + src.bore.z * k };
				}
			// Keep the newest point on the source, so the strand stays attached to the barrel between emissions.
			if (c.count) c.p[c.count - 1].pos = src.at;
		}
		c.emitting = src.on;
	}

	// How much of a segment's rounded end is drawn past a joint (0..1). A strand's free end is fully rounded; at a joint the
	// neighbouring segment's body already covers the straight continuation, so only the wedge on the outside of a bend needs
	// filling (more the sharper the bend). A neighbour shorter than the tube's radius covers little, so the end stays round;
	// a segment shorter than its radius lies inside its neighbour, so its end adds nothing.
	// old -> nw is the segment; other is the neighbour's far point (past nw, or before old when atOld).
	inline float EndWeight(const V3& old, const V3& nw, const V3& other, float r, bool atOld = false) {
		const V3 self = { nw.x - old.x, nw.y - old.y, nw.z - old.z };
		const V3 next = atOld ? V3{ old.x - other.x, old.y - other.y, old.z - other.z }
		                            : V3{ other.x - nw.x, other.y - nw.y, other.z - nw.z };
		const float ls = sqrtf(self.x * self.x + self.y * self.y + self.z * self.z);
		const float ln = sqrtf(next.x * next.x + next.y * next.y + next.z * next.z);
		r = r > 0.05f ? r : 0.05f;
		const float cover = ln / r < 1.0f ? ln / r : 1.0f;
		const float inside = ls / r < 1.0f ? ls / r : 1.0f;
		float fill = 0.0f;
		if (ls > 0.001f && ln > 0.001f) fill = 0.5f * (1.0f - (self.x * next.x + self.y * next.y + self.z * next.z) / (ls * ln));
		return 1.0f - cover * (1.0f - fill * inside);
	}

	// Whether any smoke is near your body (within 40 units of its edge, at a height you occupy, give or take 20).
	inline bool SmokeNearBody() {
		const V3& f = VolumePlayerFeet;
		const float reach = Settings.volumePlayerRadius + 40.0f;
		for (int k = 0; k < ChainCount + 2; k++) {
			const SmokeChain& c = k < ChainCount ? Chains[k] : Twins[k - ChainCount];
			for (int i = 0; i < c.count; i++) {
				const V3& p = c.p[i].pos;
				if (p.z < f.z - 20.0f || p.z > f.z + Settings.volumePlayerHeight + 20.0f) continue;
				const float dx = p.x - f.x, dy = p.y - f.y;
				if (dx * dx + dy * dy < reach * reach) return true;
			}
		}
		return false;
	}

	// Whether any smoke is within 15 units of the barrel (whirlpools are only shed into smoke).
	inline bool SmokeNearGun() {
		const V3& m = VolumeGunMuzzle;
		const V3& b = VolumeGunBack;
		const float L = Settings.volumeGunLength;
		for (int k = 0; k < ChainCount + 2; k++) {
			const SmokeChain& c = k < ChainCount ? Chains[k] : Twins[k - ChainCount];
			for (int i = 0; i < c.count; i++) {
				const V3& p = c.p[i].pos;
				float al = (p.x - m.x) * b.x + (p.y - m.y) * b.y + (p.z - m.z) * b.z;
				al = al < 0.0f ? 0.0f : al > L ? L : al;
				const float dx = p.x - (m.x + b.x * al), dy = p.y - (m.y + b.y * al), dz = p.z - (m.z + b.z * al);
				if (dx * dx + dy * dy + dz * dz < 225.0f) return true;
			}
		}
		return false;
	}

	// ---- Gun-smoke haze: a room fills with smoke as you keep firing -------------------------------------------------------
	// Every shot leaves some haze where its puff dies out: a big, thin blob of smoke that grows, rises slowly and lingers.
	// Sustained fire builds up a cloud; indoors it gathers under the ceiling and hangs for fHazeLife seconds, outdoors the
	// wind carries it off and it clears in under half that. A shot thickens the nearest young blob it lands in, up to four
	// shots' worth; once that blob is full the next shot starts a new one, so firing from one spot keeps stacking haze there.
	// At most HazeMax blobs (NVR draws them all in one pass at quarter resolution, GunFX_GetSmokeHaze: a room full costs about
	// 0.2 ms); with that many, a shot thickens the nearest blob up to twice as far. They move like the rest of the smoke (your
	// body and the gun stir and part them). [Volume] fHaze: how much each shot leaves (0 = none), fHazeLife (seconds indoors),
	// fHazeSize (a blob's radius when grown, game units).
	inline const int HazeMax = 40;
	inline FixedSmokeChain<HazeMax> Haze;
	inline void UpdateHaze(float dt) {
		VolLook look = {};
		look.size = Settings.volumeHazeSize / 1.6f;               // EmitSmoke widens by fExpand (1.6 by default) to its full size
		look.sizeVar = 0.5f;
		look.life = Settings.volumeHazeLife * (VolumeIndoors ? 1.0f : 0.4f);
		look.life = look.life > 3.0f ? look.life : 3.0f;
		look.lifeVar = 0.25f * look.life;
		look.speed = 3.0f; look.speedVar = 2.0f; look.spread = 3.1416f;   // a little, any way
		look.startSize = 0.25f;
		look.grow = 0.4f * look.life;
		look.opacity = 0.012f * Settings.volumeHaze;
		look.fadeIn = 3.0f / look.life;                            // builds up over about 3 s as the puff dies out
		look.fadeStart = 0.5f; look.fadeEnd = 1.0f;
		look.rise = 1.5f;
		look.curl = 0.0003f;
		SmokeSource src = {};
		src.strength = 1.0f; src.size = 1.0f; src.points = 1.0f; src.drag = 1.0f; src.haze = true;
		const float density = Settings.volumeDensity > 0.0f ? Settings.volumeDensity : 1.0f;
		while (HazeShots > 0) {
			HazeShots--;
			if (Settings.volumeHaze <= 0.0f || !VolumeGunOn) continue;
			// Where the puff dies out: 20 units ahead of the muzzle, a little higher.
			const V3& b = VolumeGunBack;
			const V3 at = { VolumeGunMuzzle.x - b.x * 20.0f, VolumeGunMuzzle.y - b.y * 20.0f, VolumeGunMuzzle.z - b.z * 20.0f + 5.0f };
			// The nearest blob it lands in that is young enough and not yet full, else a new one if there is room, else (a full
			// room) the nearest blob at all.
			const float add = look.opacity * density, cap = 4.0f * add;
			int best = -1, nearest = -1;
			float bestDist = 1e9f, nearestDist = 1e9f;
			for (int i = 0; i < Haze.count; i++) {
				const SmokePoint& s = Haze.p[i];
				const float age = SmokeClock - s.born;
				const float dx = s.pos.x - at.x, dy = s.pos.y - at.y, dz = s.pos.z - at.z, d = sqrtf(dx * dx + dy * dy + dz * dz);
				if (d < nearestDist) { nearest = i; nearestDist = d; }
				if (age > 0.6f * s.life || s.opacity >= cap * 0.999f) continue;
				if (d < bestDist && d < 0.7f * PointRadius(s, age)) { best = i; bestDist = d; }
			}
			if (best >= 0) {                                       // thicker, up to four shots' worth
				SmokePoint& s = Haze.p[best];
				s.opacity = s.opacity + add < cap ? s.opacity + add : cap;
			}
			else if (Haze.count >= HazeMax && nearest >= 0) {      // a full room: thicker still where you fire
				SmokePoint& s = Haze.p[nearest];
				s.opacity = s.opacity + add < 2.0f * cap ? s.opacity + add : 2.0f * cap;
			}
			else if (Haze.count < HazeMax) {
				src.at = at;
				src.push = V3{ -b.x * 6.0f, -b.y * 6.0f, -b.z * 6.0f };   // drifts on forward a little
				Haze.emitting = false;                                       // lone blobs, not a strand
				EmitSmoke(Haze, src, look);
				Haze.p[Haze.count - 1].link = false;
			}
		}
		if (!Haze.count) return;
		UpdateChain(Haze, src, dt, look);                          // src.on is false: moves them, makes none
		for (int i = 0; i < Haze.count; i++) {
			SmokePoint& s = Haze.p[i];
			s.link = false;
			// Stirring spreads a blob less (it is already wide; it thins instead).
			if (s.spread > 1.6f) s.spread = 1.6f;
			// Indoors it gathers under the ceiling: rising slows from 160 units above your feet and stops at 250.
			if (VolumeIndoors && VolumePlayerOn && s.vel.z > 0.0f) {
				float k = (s.pos.z - VolumePlayerFeet.z - 160.0f) / 90.0f;
				k = k < 0.0f ? 0.0f : k > 1.0f ? 1.0f : k;
				s.vel.z *= 1.0f - k;
			}
		}
		// Gone when their time is up, wherever they are in the list (a thickened blob can outlast older ones).
		int keep = 0;
		for (int i = 0; i < Haze.count; i++)
			if (SmokeClock - Haze.p[i].born <= Haze.p[i].life) Haze.p[keep++] = Haze.p[i];
		Haze.count = keep;
	}


	inline void UpdateVolumeSmoke(float dt, const SmokeSource sources[ChainCount]) {
		SmokeClock += dt;
		UpdateAirAndPlayer(dt);
		ShedVortices(dt);
		for (int k = 0; k < ChainCount; k++) UpdateChain(Chains[k], sources[k], dt, Settings.volLook[k]);
		for (int z = 0; z < 2; z++) {                 // the second arms move like their strands
			if (!Twins[z].count) continue;
			SmokeSource ts = {};
			ts.strength = 1.0f; ts.size = 1.0f; ts.points = 30.0f; ts.drag = Settings.volumeDrag; ts.drift = sources[z].drift; ts.frays = true;
			UpdateChain(Twins[z], ts, dt, Settings.volLook[z]);
		}
		for (int t = 0; t < TendrilMax; t++) {
			if (!Tendrils[t].count) continue;
			SmokeSource ts = {};
			ts.strength = 1.0f; ts.size = 1.0f; ts.points = 30.0f; ts.drag = 1.5f; ts.drift = TendrilDrift[t];
			UpdateChain(Tendrils[t], ts, dt, TendrilLook[t]);
		}
		UpdateHaze(dt);
		// Sharp bends in the heat smoke and trail fray into tendrils (each point once, while young enough to look fresh), while
		// the gun really moves (a swing, a turn, walking): firing in place, its kicks lay the strand in a small zigzag that
		// would otherwise throw tendrils out at random angles. Only bends longer on both sides than the smoke is thick count
		// (a smaller kink does not show in the drawn tube).
		float gunMoving;
		GunSpeed(&gunMoving);
		if (Settings.volumeTendrils > 0.0f && gunMoving > 0.5f) {
			const float cosLimit = cosf(Settings.volumeTendrilAngle * 0.01745329f);
			for (int k = 0; k <= ChainTrail; k++) {
				SmokeChain& c = Chains[k];
				for (int i = 1; i + 1 < c.count; i++) {
					SmokePoint& s = c.p[i];
					if (s.frayed || !s.link || !c.p[i + 1].link) continue;
					const float age = SmokeClock - s.born;
					if (age < 0.15f || age > 0.6f * s.life) continue;
					const V3& p0 = c.p[i - 1].pos;
					const V3& p2 = c.p[i + 1].pos;
					const V3 a = { s.pos.x - p0.x, s.pos.y - p0.y, s.pos.z - p0.z };
					const V3 b = { p2.x - s.pos.x, p2.y - s.pos.y, p2.z - s.pos.z };
					const float la = sqrtf(a.x * a.x + a.y * a.y + a.z * a.z), lb = sqrtf(b.x * b.x + b.y * b.y + b.z * b.z);
					const float thick = PointRadius(s, age) > 0.5f ? PointRadius(s, age) : 0.5f;
					if (la < thick || lb < thick) continue;
					if ((a.x * b.x + a.y * b.y + a.z * b.z) / (la * lb) > cosLimit) continue;
					s.frayed = true;
					if (Random01() > Settings.volumeTendrils) continue;
					// Out of the bend: the old direction minus the new one.
					SpawnTendril(s, PointRadius(s, age), V3{ a.x / la - b.x / lb, a.y / la - b.y / lb, a.z / la - b.z / lb },
						Settings.volLook[k], sources[k].drift);
				}
			}
		}
		// (port) The November records for NVR are built by Build below, from the points as they are now.
	}

	// ---- (port) What GunFX.h hands in each frame -----------------------------------------------------------------------
	struct FrameIn {
		float dt = 0.0f;
		bool  gunOn = false;      // a drawn, allowed gun whose muzzle was found this frame
		V3    muzzle = {};        // the smoke's anchor: the muzzle node + [Muzzle] offset (1, 2, 0) in its own axes, world, model you see
		V3    back = { 0.0f, -1.0f, 0.0f };   // the barrel's rearward direction (unit; GunFX.h's, which is November's BarrelBack)
		bool  indoors = false;
		float windSpeed = 0.0f, windAngle = 0.0f;   // Sky +0xCC (0..1) and +0xD0 (radians), as November read them
		bool  playerOn = false;
		V3    feet = {};          // PlayerCharacter position (+0x30)
		bool  heatOn = false, trailOn = false, puffOn = false, ejectOn = false, hazeOn = false;   // VolumetricSmoke and each smoke's switch
		bool  havePort = false;
		V3    port = {};          // the shell casing node (world)
		V3    portOut = {};       // (2026-12-12) the way the smoke leaves the port (unit; GunFX.h ComputeEjectOutward, 1.1.7's)
		float coolScale = 1.0f;   // [Shaders.GunFX.Main] CoolRate
	};
	inline FrameIn In;
	inline float Heat = 0.0f;                 // November's barrel heat (+0.5 a shot, up to 15; cools 3 a second from 1.5 s after the last shot)
	inline float LastShotAt = -1000.0f;       // SmokeClock of the last shot
	inline float LastPuffAt = -1000.0f;
	inline bool  HaveAim = false;
	inline V3    LastMuzzle = {};
	inline bool  HaveLastMuzzle = false;
	inline V3    LastFeet = {};
	inline bool  HaveLastFeet = false;

	// November's UpdateAirAndPlayer, fed from In (no game reads here).
	inline void UpdateAirAndPlayer(float dt) {
		const bool indoors = In.indoors;
		VolumeIndoors = indoors;
		float speed = 0.0f, raw = 0.0f;
		if (!indoors && Settings.volumeWind > 0.0f) {
			speed = In.windSpeed;
			raw = In.windAngle;
			if (!(speed >= 0.0f && speed <= 4.0f)) speed = 0.0f;   // not a sane value
			if (!(raw > -1000.0f && raw < 1000.0f)) raw = 0.0f;
		}
		// Sky::fWindAngle (+0xD0) is always in radians (fed to NiMatrix3::MakeZRotation). Game particle wind
		// multiplies (0, speed, 0) * Rz(angle) = (-sin a, cos a) * speed; match that convention plus [Volume] fWindDirectionOffset.
		const float radians = raw + Settings.volumeWindOffset * 0.01745329f;
		VolumeWind = V3{ -sinf(radians) * speed * Settings.volumeWind, cosf(radians) * speed * Settings.volumeWind, 0.0f };
		const float fadeIn = speed * 4.0f < 1.0f ? speed * 4.0f : 1.0f;
		VolumeWindKeep = expf(-Settings.volumeWindPickup * fadeIn * dt);
		// Your body: where you stand and how fast you move (smoothed; a jump of over 25 units per frame is a teleport).
		VolumePlayerOn = false;
		if (!In.playerOn || !Settings.volumePlayer) { HaveLastFeet = false; VolumeMoving = 0.0f; return; }
		const V3 feet = In.feet;
		if (HaveLastFeet && dt > 0.0001f) {
			V3 v = { (feet.x - LastFeet.x) / dt, (feet.y - LastFeet.y) / dt, (feet.z - LastFeet.z) / dt };
			if (v.x * v.x + v.y * v.y + v.z * v.z > 1500.0f * 1500.0f) v = V3{};
			const float k = 1.0f - expf(-10.0f * dt);
			VolumePlayerVel.x += (v.x - VolumePlayerVel.x) * k;
			VolumePlayerVel.y += (v.y - VolumePlayerVel.y) * k;
			VolumePlayerVel.z += (v.z - VolumePlayerVel.z) * k;
			const float pace = sqrtf(VolumePlayerVel.x * VolumePlayerVel.x + VolumePlayerVel.y * VolumePlayerVel.y);
			const float target = pace < 20.0f ? 0.0f : pace > 80.0f ? 1.0f : (pace - 20.0f) / 60.0f;
			VolumeMoving += (target - VolumeMoving) * (1.0f - expf((target > VolumeMoving ? -12.0f : -2.0f) * dt));
		}
		LastFeet = feet;
		HaveLastFeet = true;
		VolumePlayerFeet = feet;
		VolumePlayerOn = true;
	}

	// ---- (port) Events from GunFX.h's hooks (the player's own shots and casings) -------------------------------------------
	// A shot: heat, the bullet through the smoke, and the muzzle puff (an automatic at most one every [Puff] fMinInterval, so a
	// burst builds a haze). muzzle: the anchor as in FrameIn; view: the camera (eye, forward) for the bullet's path.
	inline void OnShot(const V3& muzzle, bool automatic, bool view, const V3& eye, const V3& fwd, float heatScale) {
		LastShotAt = SmokeClock;
		const float h = Heat + Settings.heatPerShot * heatScale;
		Heat = h > Settings.maxHeat ? Settings.maxHeat : h;
		NoteBullet(muzzle, view, eye, fwd);
		if (!In.puffOn || !VolumeWanted(ChainPuff)) return;
		if (automatic && SmokeClock - LastPuffAt < Settings.puffInterval) return;
		LastPuffAt = SmokeClock;
		StartVolumeBurst(ChainPuff, Settings.puffBurst, 1.0f);
	}
	// A casing: a hot gun vents more smoke (the burst grows to fHotScale at full barrel heat).
	inline void OnEject() {
		if (!In.ejectOn || !VolumeWanted(ChainEject)) return;
		float hot = Heat / (Settings.heatFull > 0.01f ? Settings.heatFull : 0.01f);
		hot = hot < 0.0f ? 0.0f : hot > 1.0f ? 1.0f : hot;
		StartVolumeBurst(ChainEject, Settings.ejectBurst, 1.0f + (Settings.ejectHotScale - 1.0f) * hot);
	}

	// Everything gone (a load, a cell change, GunFX switched off).
	inline void Reset() {
		for (int k = 0; k < ChainCount; k++) Chains[k].Clear();
		for (int z = 0; z < 2; z++) { Twins[z].Clear(); ZipLast[z] = -10.0f; TwinParent[z] = -1.0f; }
		for (int t = 0; t < TendrilMax; t++) Tendrils[t].Clear();
		Haze.Clear();
		for (int k = 0; k < ChainCount; k++) VolumeBursts[k] = SmokeBurst{};
		for (int b = 0; b < BulletMax; b++) Bullets[b] = Bullet{};
		VortexCount = 0;
		HazeShots = 0;
		Heat = 0.0f;
		LastShotAt = LastPuffAt = -1000.0f;
		HaveLastMuzzle = HaveLastFeet = false;
		VolumeGunVel = VolumePlayerVel = V3{};
		VolumeMoving = 0.0f;
		VolAfterRate = 0.0f;
	}

	// ---- (port) One frame: November's main loop, "Volumetric smoke" block (GunFX.cpp 3144-3297), from In ---------------
	inline void Step() {
		float dt = In.dt;
		if (!(dt > 0.0f)) return;
		const float sinceShot = SmokeClock - LastShotAt;
		// The heat smoke: its rate follows the heat (none below fHeatStart, full at fHeatFull), only while you fire: fStopDelay
		// seconds after the last shot it stops and the after-fire trail takes over.
		const float span = Settings.heatFull - Settings.heatStart > 0.01f ? Settings.heatFull - Settings.heatStart : 0.01f;
		float t = (Heat - Settings.heatStart) / span;
		t = t < 0.0f ? 0.0f : t > 1.0f ? 1.0f : t;
		float rate = Settings.maxRate * t * t * (3.0f - 2.0f * t);
		const bool firing = Settings.wispStopDelay <= 0.0f || sinceShot < Settings.wispStopDelay;
		if (!firing) rate = 0.0f;
		// After-fire trail: from fStartDelay seconds after the last shot, while the barrel is still warm; its rate follows the
		// heat that is left (full at fFullHeat, none below fMinHeat); firing again stops it at once.
		{
			const bool resting = LastShotAt > -999.0f && sinceShot >= Settings.afterDelay;
			const float afterSpan = Settings.afterFullHeat - Settings.afterMinHeat > 0.01f ? Settings.afterFullHeat - Settings.afterMinHeat : 0.01f;
			float a = (Heat - Settings.afterMinHeat) / afterSpan;
			a = a < 0.0f ? 0.0f : a > 1.0f ? 1.0f : a;
			const float afterRate = resting ? Settings.afterMaxRate * a * a * (3.0f - 2.0f * a) : 0.0f;
			VolAfterRate = (In.trailOn && In.gunOn) ? afterRate : 0.0f;
		}
		const bool heatVolume = In.heatOn && VolumeWanted(ChainHeat), trailVolume = In.trailOn && VolumeWanted(ChainTrail);
		if (!In.hazeOn) HazeShots = 0;

		SmokeSource sources[ChainCount] = {};
		VolumeGunOn = false;
		VolumeMuzzleDepth = 0.0f;
		if (In.gunOn) {
			const V3 muzzle = In.muzzle;
			// How the gun moves (a jump of over 25 units in a frame is a teleport or a view change: no speed from it).
			if (HaveLastMuzzle && dt > 0.0001f) {
				V3 v = { (muzzle.x - LastMuzzle.x) / dt, (muzzle.y - LastMuzzle.y) / dt, (muzzle.z - LastMuzzle.z) / dt };
				if (v.x * v.x + v.y * v.y + v.z * v.z > 1500.0f * 1500.0f) v = V3{};
				const float kv = 1.0f - expf(-dt / 0.3f);
				VolumeGunVel.x += (v.x - VolumeGunVel.x) * kv; VolumeGunVel.y += (v.y - VolumeGunVel.y) * kv; VolumeGunVel.z += (v.z - VolumeGunVel.z) * kv;
			}
			LastMuzzle = muzzle;
			HaveLastMuzzle = true;
			VolumeGunMuzzle = muzzle;
			VolumeGunBack = In.back;
			// Where you aim, flat; looking (nearly) straight up or down it has no clear heading, so the last one is kept.
			const float fx = -VolumeGunBack.x, fy = -VolumeGunBack.y, fl = sqrtf(fx * fx + fy * fy);
			if (fl > 0.05f) {
				VolumeAimForward = V3{ fx / fl, fy / fl, 0.0f };
				VolumeAimRight = V3{ fy / fl, -fx / fl, 0.0f };        // 90 degrees clockwise seen from above
				HaveAim = true;
			}
			VolumeGunOn = HaveAim && (Settings.volumeWrapGun || Settings.volumeDriftRight != 0.0f || Settings.volumeDriftAway != 0.0f);
		} else {
			HaveLastMuzzle = false;
		}
		for (int k = 0; k < ChainCount; k++) {
			sources[k].drift = k <= ChainTrail && (Settings.volumeDriftRight != 0.0f || Settings.volumeDriftAway != 0.0f);
			sources[k].frays = true;
			sources[k].zip = k == ChainHeat ? 1 : k == ChainTrail ? 2 : 0;
			sources[k].strength = 1.0f;
			sources[k].size = k <= ChainTrail ? Settings.volumeSize : Settings.volumeBurstSize;
			sources[k].points = k <= ChainTrail ? 30.0f : 62.0f;
			sources[k].drag = k <= ChainTrail ? Settings.volumeDrag : Settings.volumeBurstDrag;
		}
		if ((heatVolume || trailVolume) && In.gunOn) {
			const V3 base = In.muzzle;
			V3 wispAt = base, trailAt = base;
			// From inside the barrel: the heat smoke and trail start a little way back inside it and slide out (UpdateChain),
			// so they flow out of the barrel's end instead of appearing in front of it (the muzzle node often sits a little
			// ahead of the barrel). With the gun's real shape, the end is found by feeling back along the barrel until points
			// 0.8 units off its axis are inside the gun (its wall), then 1.5 units further in; otherwise 1.5 units in.
			V3 boreOut = {};
			float atMuzzle = 1.0f;                                       // how much of the heat smoke still starts at the muzzle
			if (VolumeGunOn) {
				const V3& b = VolumeGunBack;
				float depth = 1.5f;
				if (ShapeOn) {
					V3 up = { -b.x * b.z, -b.y * b.z, 1.0f - b.z * b.z };
					const float ul = sqrtf(up.x * up.x + up.y * up.y + up.z * up.z);
					up = ul > 0.01f ? V3{ up.x / ul, up.y / ul, up.z / ul } : V3{ 1.0f, 0.0f, 0.0f };
					const V3 side = { b.y * up.z - b.z * up.y, b.z * up.x - b.x * up.z, b.x * up.y - b.y * up.x };
					for (float s = 0.0f; s <= 6.0f; s += 0.25f) {
						bool wall = false;
						for (int k = 0; k < 4 && !wall; k++) {
							const float u = k == 0 ? 0.8f : k == 1 ? -0.8f : 0.0f, w = k == 2 ? 0.8f : k == 3 ? -0.8f : 0.0f;
							V3 nn;
							wall = GunSurface(V3{ base.x + b.x * s + up.x * u + side.x * w, base.y + b.y * s + up.y * u + side.y * w,
								base.z + b.z * s + up.z * u + side.z * w }, &nn) < 0.0f;
						}
						if (wall) { depth = s + 1.5f; break; }
					}
				}
				VolumeMuzzleDepth = depth;
				boreOut = V3{ -b.x * depth, -b.y * depth, -b.z * depth };
				wispAt = trailAt = V3{ base.x + b.x * depth, base.y + b.y * depth, base.z + b.z * depth };
			}
			// The heat smoke also rises off the hot barrel: its source wanders slowly a share of the way back along it
			// ([Volume] fBarrelSpread of fGunLength; 0 = the muzzle only).
			if (VolumeGunOn && Settings.volumeBarrelSpread > 0.0f) {
				const float tb = (float)fmod((double)SmokeClock, 3600.0);
				const float wander = 0.5f + 0.5f * (0.6f * sinf(tb * 1.3f) + 0.4f * sinf(tb * 2.9f + 1.0f));
				const float back = Settings.volumeBarrelSpread * Settings.volumeGunLength * wander;
				wispAt.x += VolumeGunBack.x * back; wispAt.y += VolumeGunBack.y * back; wispAt.z += VolumeGunBack.z * back;
				// Off the barrel's top, not from inside it (where the gun's rule would shove it out as soon as the gun
				// moves): lifted to the edge of the gun's shape, gradually over the first 3 units back from the muzzle.
				if (Settings.volumeWrapGun) {
					const V3& b = VolumeGunBack;
					V3 up = { -b.x * b.z, -b.y * b.z, 1.0f - b.z * b.z };
					const float ul = sqrtf(up.x * up.x + up.y * up.y + up.z * up.z);
					if (ul > 0.01f) {
						const VolLook& hv = Settings.volLook[ChainHeat];
						const float r0 = hv.size * Settings.volumeSize * hv.startSize;
						float g = back / 3.0f;
						g = g > 1.0f ? 1.0f : g;
						float lift = Settings.volumeGunRadius + 0.6f * r0;
						if (ShapeOn) {
							// The real barrel's top: from the tube's edge down to the gun's surface (or up, where something
							// stands taller), in steps of 0.2 units.
							const float target = 0.6f * r0 + 0.1f;
							auto clear = [&](float h) {
								V3 nn;
								const float k = h / ul;
								return GunSurface(V3{ wispAt.x + up.x * k, wispAt.y + up.y * k, wispAt.z + up.z * k }, &nn) >= target;
							};
							if (clear(lift)) { while (lift > 0.2f && clear(lift - 0.2f)) lift -= 0.2f; }
							else for (int k = 0; k < 30 && !clear(lift); k++) lift += 0.2f;
						}
						atMuzzle = 1.0f - g * g * (3.0f - 2.0f * g);
						lift *= (1.0f - atMuzzle) / ul;
						wispAt.x += up.x * lift; wispAt.y += up.y * lift; wispAt.z += up.z * lift;
					}
				}
			}
			// The sprite smoke's sway of its source; not while it flows out of the barrel (it would come out through the wall).
			const float swayHeat = boreOut.x != 0.0f || boreOut.y != 0.0f || boreOut.z != 0.0f ? 1.0f - atMuzzle : 1.0f;
			const float swayTrail = boreOut.x != 0.0f || boreOut.y != 0.0f || boreOut.z != 0.0f ? 0.0f : 1.0f;
			const float t1 = (float)fmod((double)SmokeClock, 3600.0) * Settings.swaySpeed * 6.2831853f;
			wispAt.x += swayHeat * Settings.sway * (sinf(t1) + 0.5f * sinf(t1 * 2.3f + 1.0f)) / 1.5f;
			wispAt.y += swayHeat * Settings.sway * (sinf(t1 * 0.8f + 2.0f) + 0.5f * sinf(t1 * 1.9f)) / 1.5f;
			const float t2 = (float)fmod((double)SmokeClock, 3600.0) * Settings.afterSwaySpeed * 6.2831853f;
			trailAt.x += swayTrail * Settings.afterSway * (sinf(t2 * 1.1f + 0.7f) + 0.5f * sinf(t2 * 2.7f)) / 1.5f;
			trailAt.y += swayTrail * Settings.afterSway * (sinf(t2 * 0.9f + 1.3f) + 0.5f * sinf(t2 * 2.1f + 0.4f)) / 1.5f;
			sources[ChainHeat].on = heatVolume && rate > 0.01f;
			sources[ChainHeat].at = wispAt;
			sources[ChainHeat].bore = V3{ boreOut.x * atMuzzle, boreOut.y * atMuzzle, boreOut.z * atMuzzle };
			sources[ChainHeat].strength = Settings.maxRate > 0.01f ? rate / Settings.maxRate : 0.0f;
			sources[ChainTrail].on = trailVolume && VolAfterRate > 0.01f;
			sources[ChainTrail].at = trailAt;
			sources[ChainTrail].bore = boreOut;
			sources[ChainHeat].maxGap = sources[ChainTrail].maxGap = 8.0f;
			sources[ChainTrail].strength = Settings.afterMaxRate > 0.01f ? VolAfterRate / Settings.afterMaxRate : 0.0f;
		}
		// Puff and ejection bursts: from the muzzle / the shell casing node while they last (at least one frame), following it.
		for (int k = ChainPuff; k <= ChainEject; k++) {
			SmokeBurst& b = VolumeBursts[k];
			if (!b.on) continue;
			const bool have = k == ChainPuff ? In.gunOn : In.havePort;
			if (VolumeWanted(k) && have && (b.fresh || SmokeClock < b.until)) {
				sources[k].on = true;
				sources[k].at = k == ChainPuff ? In.muzzle : In.port;
				sources[k].size = Settings.volumeBurstSize * b.size;
				sources[k].cluster = b.pending < ChainMax / 2 ? b.pending : ChainMax / 2;
				b.pending = 0;
				// The gas leaves with the gun's own movement (smoothed, so firing's kicks do not fling it) and then slows
				// in the air, so a gun you walk or run with does not run straight into its own fresh puff.
				if (VolumeGunOn) sources[k].carry = VolumeGunVel;
				if (k == ChainPuff) {   // forward out of the barrel
					const V3 back = VolumeGunBack;
					const float f = Settings.volumePuffForward;
					sources[k].push = V3{ -back.x * f, -back.y * f, -back.z * f };
				}
				else {   // (2026-12-12, owner: the ejection smoke drew over the gun) out of the port, away from the gun, as 1.1.7 sent it
					// (18-24 units a second; a point takes 0.35-1.15 of the push, so 28 averages 21). Without it the burst hung
					// at the casing node, between the camera and the gun, and its depth test rightly drew it over the gun.
					const V3 o = In.portOut;
					const float f = Settings.volumeEjectOut;
					sources[k].push = V3{ o.x * f, o.y * f, o.z * f };
				}
				b.fresh = false;
			}
			else { b.on = false; b.pending = 0; }
		}
		UpdateVolumeSmoke(dt < 0.1f ? dt : 0.1f, sources);   // one step of at most 0.1 s (after a menu or a hitch)
		if (SmokeClock - LastShotAt >= Settings.coolDelay) Heat -= dt * Settings.coolPerSecond * In.coolScale;
		if (Heat < 0.0f) Heat = 0.0f;
	}

	// ---- (port) Output: November's exact Gaussian tube records (VolumetricSmoke.fx.hlsl / c1af00996) ------------------------
	// Each segment carries:
	//   a: end A world pos, radius A
	//   b: end B world pos, radius B
	//   c: density A (opticalDepth / (1.7725 * r)), density B, mid age, packed flags:
	//      fillA(0..15) + 16*fillB(0..15) + 256*(16*pillows(0..15) + streaks(0..15))
	//   d: smoke-frame noise coord at A (texA), at B (texB), age01 at A, age01 at B
	struct Seg { float a[4]; float b[4]; float c[4]; float d[4]; };   // 64B = GunFX::GpuSmokeSeg
	struct Blob { float posRad[4]; float densAgeSeed[4]; };            // 32B = GunFX::GpuHazeBlob
	struct BulletRec { float originSince[4]; float dirStr[4]; };       // 32B = GunFX::GpuBullet
	inline int BuildDropped = 0;
	inline float BuildDroppedMax = 0.0f;

	inline void BuildBullets(BulletRec* out, int maxBullets, int& outCount, float bulletLife = 1.2f) {
		outCount = 0;
		if (!out || maxBullets <= 0 || Settings.volumeBullet <= 0.0f) return;
		for (int i = 0; i < BulletMax && outCount < maxBullets; i++) {
			const Bullet& b = Bullets[i];
			if (b.at <= 0.0f) continue;
			const float since = SmokeClock - b.at;
			if (since < 0.0f || since >= bulletLife) continue;
			BulletRec& r = out[outCount++];
			r.originSince[0] = b.from.x;
			r.originSince[1] = b.from.y;
			r.originSince[2] = b.from.z;
			r.originSince[3] = since;
			r.dirStr[0] = b.dir.x;
			r.dirStr[1] = b.dir.y;
			r.dirStr[2] = b.dir.z;
			r.dirStr[3] = Settings.volumeBullet;
		}
	}

	inline void Build(Seg* out, int maxSegs, int& outCount, Blob* hazeOut, int maxHaze, int& hazeCount) {
		outCount = 0;
		hazeCount = 0;
		BuildDropped = 0;
		BuildDroppedMax = 0.0f;
		static std::vector<Seg> lists[6];
		static std::vector<char> joined[6];
		for (int l = 0; l < 6; l++) { lists[l].clear(); joined[l].clear(); }
		auto chainList = [](int k) { return k == ChainHeat ? 0 : k == ChainTrail ? 1 : k == ChainPuff ? 4 : k == ChainEject ? 5 : k < ChainCount + 2 ? 2 : 3; };
		for (int k = 0; k < ChainCount + 2 + TendrilMax + 1; k++) {
			const SmokeChain& c = k < ChainCount ? static_cast<const SmokeChain&>(Chains[k])
				: k < ChainCount + 2 ? static_cast<const SmokeChain&>(Twins[k - ChainCount])
				: k < ChainCount + 2 + TendrilMax ? static_cast<const SmokeChain&>(Tendrils[k - ChainCount - 2])
				: static_cast<const SmokeChain&>(Haze);
			const bool burst = (k == ChainPuff || k == ChainEject);
			const float pillows = burst ? Settings.volumePillows : 0.0f;
			const float streaks = burst ? 0.0f : Settings.volumeStreaks;
			const float stylePack = 16.0f * floorf(std::clamp(pillows, 0.0f, 1.0f) * 15.0f + 0.5f)
				+ floorf(std::clamp(streaks, 0.0f, 1.0f) * 15.0f + 0.5f);
			float radius[ChainMax], depth[ChainMax], density[ChainMax], age01[ChainMax];
			for (int i = 0; i < c.count; i++) {
				const SmokePoint& s = c.p[i];
				const float age = SmokeClock - s.born;
				const float a = age / s.life;
				float g = s.grow > 0.01f ? age / s.grow : 1.0f;
				g = g < 0.0f ? 0.0f : g > 1.0f ? 1.0f : g;
				g = 1.0f - (1.0f - g) * (1.0f - g);
				float fade = 1.0f;
				if (a < s.fadeIn && s.fadeIn > 0.001f) fade = a / s.fadeIn;
				else if (a > s.fadeStart) fade = 1.0f - (a - s.fadeStart) / (s.fadeEnd - s.fadeStart > 0.001f ? s.fadeEnd - s.fadeStart : 0.001f);
				fade = fade < 0.0f ? 0.0f : fade > 1.0f ? 1.0f : fade;
				fade = fade * fade * (3.0f - 2.0f * fade);
				const float grown = s.r0 + (s.r1 - s.r0) * g;
				const float r = grown * s.spread;
				radius[i] = r;
				const float spread = s.r0 > 0.01f && grown > s.r0 ? powf(s.r0 / grown, Settings.volumeThinning) : 1.0f;
				const float optDepth = s.opacity * s.strength * fade * spread;
				depth[i] = optDepth;
				density[i] = optDepth / (1.7725f * (r > 0.05f ? r : 0.05f));
				const float look = a + 0.5f * (s.spread - 1.0f) + 0.4f * s.stir;
				age01[i] = look < 1.0f ? look : 1.0f;
			}
			if (&c == &Haze) {
				if (!In.hazeOn) continue;
				for (int i = 0; i < c.count && hazeCount < maxHaze; i++) {
					if (!(depth[i] > 0.0f)) continue;
					Blob& o = hazeOut[hazeCount++];
					o.posRad[0] = c.p[i].pos.x; o.posRad[1] = c.p[i].pos.y; o.posRad[2] = c.p[i].pos.z; o.posRad[3] = radius[i];
					o.densAgeSeed[0] = depth[i];
					o.densAgeSeed[1] = age01[i];
					o.densAgeSeed[2] = c.p[i].seed;
					o.densAgeSeed[3] = 0.0f;
				}
				continue;
			}
			const int l = chainList(k);
			bool prevWasJoined = false;
			for (int i = 0; i < c.count; i++) {
				const bool linked = c.p[i].link && i > 0;
				const bool followed = i + 1 < c.count && c.p[i + 1].link;
				if (!linked && followed) { prevWasJoined = false; continue; }
				const int j = linked ? i - 1 : i;
				const bool capA = linked && c.p[j].link && j > 0;
				const float wA = capA ? EndWeight(c.p[j].pos, c.p[i].pos, c.p[j - 1].pos, radius[j], true) : 1.0f;
				const float wB = followed ? EndWeight(c.p[j].pos, c.p[i].pos, c.p[i + 1].pos, radius[i], false) : 1.0f;
				Seg sg = {};
				sg.a[0] = c.p[j].pos.x; sg.a[1] = c.p[j].pos.y; sg.a[2] = c.p[j].pos.z; sg.a[3] = radius[j];
				sg.b[0] = c.p[i].pos.x; sg.b[1] = c.p[i].pos.y; sg.b[2] = c.p[i].pos.z; sg.b[3] = radius[i];
				sg.c[0] = density[j];
				sg.c[1] = density[i];
				sg.c[2] = 0.5f * (age01[j] + age01[i]);
				sg.c[3] = floorf(std::clamp(wA, 0.0f, 1.0f) * 15.0f + 0.5f)
					+ 16.0f * floorf(std::clamp(wB, 0.0f, 1.0f) * 15.0f + 0.5f)
					+ 256.0f * stylePack;
				sg.d[0] = c.p[j].tex;
				sg.d[1] = c.p[i].tex;
				sg.d[2] = age01[j];
				sg.d[3] = age01[i];
				if (!(depth[j] > 1.0e-4f || depth[i] > 1.0e-4f)) { prevWasJoined = false; continue; }
				lists[l].push_back(sg);
				joined[l].push_back((char)(linked && prevWasJoined));
				prevWasJoined = linked;
			}
		}
		static const int share[6] = { 22, 26, 12, 8, 20, 8 };
		int total = 0;
		for (int l = 0; l < 6; l++) total += (int)lists[l].size();
		int quota[6];
		for (int l = 0; l < 6; l++) quota[l] = (int)lists[l].size();
		if (total > maxSegs) {
			int spare = maxSegs;
			for (int l = 0; l < 6; l++) { quota[l] = (std::min)((int)lists[l].size(), share[l] * maxSegs / 96); spare -= quota[l]; }
			for (int l = 0; l < 6 && spare > 0; l++) {
				const int more = (std::min)((int)lists[l].size() - quota[l], spare);
				quota[l] += more; spare -= more;
			}
		}
		for (int l = 0; l < 6; l++) {
			const std::vector<Seg>& src = lists[l];
			const int n = (int)src.size();
			if (!n || quota[l] <= 0) continue;
			if (n <= quota[l]) {
				for (int s = 0; s < n && outCount < maxSegs; s++) out[outCount++] = src[s];
				continue;
			}
			const int m = (n + quota[l] - 1) / quota[l];
			static std::vector<Seg> merged;
			merged.clear();
			for (int e = n - 1; e >= 0;) {
				int s = e;
				while (s - 1 >= 0 && e - (s - 1) < m && joined[l][s]) s--;
				Seg sg = src[s];
				memcpy(sg.b, src[e].b, sizeof(sg.b));
				sg.c[1] = src[e].c[1];
				sg.c[2] = 0.5f * (src[s].d[2] + src[e].d[3]);
				const float flS = floorf(src[s].c[3] + 0.5f);
				const float flE = floorf(src[e].c[3] + 0.5f);
				const float fillA = fmodf(flS, 16.0f);
				const float fillB = fmodf(floorf(flE / 16.0f + 0.001f), 16.0f);
				const float sty   = floorf(flS / 256.0f + 0.001f);
				sg.c[3] = fillA + 16.0f * fillB + 256.0f * sty;
				sg.d[1] = src[e].d[1];
				sg.d[3] = src[e].d[3];
				merged.push_back(sg);
				e = s - 1;
			}
			if ((int)merged.size() > quota[l]) {
				auto weight = [](const Seg& g) {
					const float dx = g.b[0] - g.a[0], dy = g.b[1] - g.a[1], dz = g.b[2] - g.a[2];
					const float r = g.a[3] > g.b[3] ? g.a[3] : g.b[3];
					const float d = (g.c[0] * g.a[3] > g.c[1] * g.b[3]) ? (g.c[0] * g.a[3]) : (g.c[1] * g.b[3]);
					return d * (r + 0.5f * sqrtf(dx * dx + dy * dy + dz * dz));
				};
				std::stable_sort(merged.begin(), merged.end(), [&](const Seg& x, const Seg& y) { return weight(x) > weight(y); });
				for (int i = quota[l]; i < (int)merged.size(); i++) {
					const float w = weight(merged[i]);
					BuildDropped++;
					if (w > BuildDroppedMax) BuildDroppedMax = w;
				}
				merged.resize(quota[l]);
			}
			for (const Seg& g : merged) if (outCount < maxSegs) out[outCount++] = g;
		}
	}
}
