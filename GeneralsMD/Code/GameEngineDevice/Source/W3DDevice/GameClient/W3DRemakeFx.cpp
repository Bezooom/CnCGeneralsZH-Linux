/*
**	Remake effects: the runtime that plays effect recipes in place of FX lists.
**
**	A mod pack may hold, under Data\VFX (docs/REMAKE_EFFECTS.md):
**		bindings.json            which FX list is replaced by which recipe (scale, what it stands in for, per layer overrides)
**		<Recipe>.json            the recipe of the effect assets (assets\vfx\VFX_SPEC.md): layers of flipbooks, sprites, decals with
**		                         their curves, a light, a flash
**		tex\<Name>.json, tex\<Name>_lmA.dds ...   the flipbook sets and textures the recipes name
**	When the game plays a bound FX list (FXList.cpp asks through RemakeFxHooks), an instance of the recipe starts at that place. Every
**	frame the instances are advanced by game time and turned into what the native Vulkan renderer draws: world space quads with a
**	material (VkGfx_VfxSubmit), lights (VkGfx_AddEventLight), a flash and an exposure. Without a pack, without the native renderer, or
**	with GENERALS_VFX=0 nothing is bound and every FX list plays as it always did.
**
**	Nothing here feeds back into the game: positions and times come from the FX list call, random numbers from a generator of its own.
**
**	Battle effects (assets\vfx\effects\BattleFX_Kit\ENGINE_REQUESTS.md): a recipe with "orient": "emitter" is played in the frame of the
**	FX list's matrix (a muzzle flash points along the barrel), "align": "axis" layers stretch their card along an axis of that frame, and
**	a recipe with "loop": true bound to a particle system runs as one looping instance for as long as the system lives ("rate" layers
**	emit continuously, "persist" layers hold one particle, wind and gusts move what has "wind_gain", the light loops and flickers).
*/

#include "W3DDevice/GameClient/W3DRemakeFx.h"

#include "Common/file.h"
#include "Common/FileSystem.h"
#include "GameClient/RemakeFx.h"
#include "GameLogic/GameLogic.h"
#include "GameLogic/TerrainLogic.h"
#include "WW3D2/camera.h"
#include "WW3D2/rendobj.h"
#include "WW3D2/mesh.h"
#include "WW3D2/meshmdl.h"
#include "WW3D2/texture.h"
#include "WW3D2/shader.h"
#include "WWMath/matrix3d.h"
#include "WW3D2/gfx_vulkan.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <vector>

namespace
{

const float kPi = 3.14159265f;

void say(const char *fmt, ...)
{
	// goes to the console of the launcher scripts
	va_list a;
	va_start(a, fmt);
	printf("[vfx] ");
	vprintf(fmt, a);
	printf("\n");
	va_end(a);
	fflush(stdout);
}

// ---- a small JSON reader ---------------------------------------------------------------------------------------------------

struct JVal
{
	enum Type { NUL, BOOL, NUM, STR, ARR, OBJ };
	Type type = NUL;
	double num = 0.0;
	bool flag = false;
	std::string str;
	std::vector<JVal> arr;
	std::vector<std::pair<std::string, JVal> > obj;

	const JVal *get(const char *key) const
	{
		if (type != OBJ) return nullptr;
		for (size_t i = 0; i < obj.size(); ++i)
			if (obj[i].first == key) return &obj[i].second;
		return nullptr;
	}
	JVal *getMutable(const char *key)
	{
		for (size_t i = 0; i < obj.size(); ++i)
			if (obj[i].first == key) return &obj[i].second;
		return nullptr;
	}
	double number(const char *key, double def) const
	{
		const JVal *v = get(key);
		if (!v) return def;
		if (v->type == NUM) return v->num;
		if (v->type == BOOL) return v->flag ? 1.0 : 0.0;
		return def;
	}
	bool boolean(const char *key, bool def) const
	{
		const JVal *v = get(key);
		if (!v) return def;
		if (v->type == BOOL) return v->flag;
		if (v->type == NUM) return v->num != 0.0;
		return def;
	}
	std::string string(const char *key, const char *def = "") const
	{
		const JVal *v = get(key);
		return (v && v->type == STR) ? v->str : std::string(def);
	}
	// [a, b] of numbers; a single number gives a == b
	bool range(const char *key, float &a, float &b) const
	{
		const JVal *v = get(key);
		if (!v) return false;
		if (v->type == NUM) { a = b = (float)v->num; return true; }
		if (v->type == ARR && v->arr.size() >= 2 && v->arr[0].type == NUM && v->arr[1].type == NUM) { a = (float)v->arr[0].num; b = (float)v->arr[1].num; return true; }
		return false;
	}
	bool vec3(const char *key, float *out) const
	{
		const JVal *v = get(key);
		if (!v || v->type != ARR || v->arr.size() < 3) return false;
		for (int i = 0; i < 3; ++i) out[i] = (float)v->arr[i].num;
		return true;
	}
};

struct JParser
{
	const char *p, *end;
	bool ok = true;
	void ws() { while (p < end && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')) ++p; }
	bool parse(JVal &v)
	{
		ws();
		if (p >= end) { ok = false; return false; }
		const char c = *p;
		if (c == '{')
		{
			v.type = JVal::OBJ; ++p; ws();
			if (p < end && *p == '}') { ++p; return true; }
			while (ok)
			{
				JVal key;
				ws();
				if (p >= end || *p != '"' || !parse(key)) { ok = false; break; }
				ws();
				if (p >= end || *p != ':') { ok = false; break; }
				++p;
				v.obj.push_back(std::make_pair(key.str, JVal()));
				if (!parse(v.obj.back().second)) break;
				ws();
				if (p < end && *p == ',') { ++p; continue; }
				if (p < end && *p == '}') { ++p; return true; }
				ok = false;
			}
			return false;
		}
		if (c == '[')
		{
			v.type = JVal::ARR; ++p; ws();
			if (p < end && *p == ']') { ++p; return true; }
			while (ok)
			{
				v.arr.push_back(JVal());
				if (!parse(v.arr.back())) break;
				ws();
				if (p < end && *p == ',') { ++p; continue; }
				if (p < end && *p == ']') { ++p; return true; }
				ok = false;
			}
			return false;
		}
		if (c == '"')
		{
			v.type = JVal::STR; ++p;
			while (p < end && *p != '"')
			{
				if (*p == '\\' && p + 1 < end)
				{
					++p;
					switch (*p) { case 'n': v.str += '\n'; break; case 't': v.str += '\t'; break; case 'u': v.str += '?'; p += std::min<ptrdiff_t>(4, end - p - 1); break; default: v.str += *p; break; }
					++p;
				}
				else
					v.str += *p++;
			}
			if (p >= end) { ok = false; return false; }
			++p;
			return true;
		}
		if (!strncmp(p, "true", std::min<ptrdiff_t>(4, end - p))) { v.type = JVal::BOOL; v.flag = true; p += 4; return true; }
		if (!strncmp(p, "false", std::min<ptrdiff_t>(5, end - p))) { v.type = JVal::BOOL; v.flag = false; p += 5; return true; }
		if (!strncmp(p, "null", std::min<ptrdiff_t>(4, end - p))) { v.type = JVal::NUL; p += 4; return true; }
		if (!strncmp(p, "NaN", std::min<ptrdiff_t>(3, end - p))) { v.type = JVal::NUM; v.num = 0.0; p += 3; return true; }
		char *stop = nullptr;
		v.num = strtod(p, &stop);
		if (stop == p || stop > end) { ok = false; return false; }
		v.type = JVal::NUM;
		p = stop;
		return true;
	}
};

bool readFile(const std::string &path, std::vector<char> &out)
{
	out.clear();
	if (!TheFileSystem)
		return false;
	File *f = TheFileSystem->openFile(path.c_str(), File::READ | File::BINARY);
	if (!f)
		return false;
	const Int size = f->size();
	bool ok = size > 0;
	if (ok)
	{
		out.resize((size_t)size + 1);
		ok = f->read(out.data(), size) == size;
		out[(size_t)size] = 0;
		out.resize((size_t)size);
	}
	f->close();
	return ok;
}

bool readJson(const std::string &path, JVal &root)
{
	std::vector<char> text;
	if (!readFile(path, text) || text.empty())
		return false;
	JParser parser;
	parser.p = text.data(); parser.end = text.data() + text.size();
	if (!parser.parse(root) || !parser.ok)
	{
		say("%s: not valid JSON near byte %d", path.c_str(), (int)(parser.p - text.data()));
		return false;
	}
	return true;
}

// ---- curves -----------------------------------------------------------------------------------------------------------------

// A number, a constant vector, or keys [[t, v], ...] / [[t, [r, g, b]], ...]: linear between the keys, held outside them.
struct Curve
{
	int dim = 0;				// 0 = not given
	std::vector<float> t, v;	// v: dim values per key

	bool given() const { return dim > 0; }
	void eval(float x, float *out) const
	{
		const size_t n = t.size();
		if (!dim || !n) return;
		size_t i = 0;
		float f = 0.0f;
		if (x <= t[0] || n == 1) i = 0;
		else if (x >= t[n - 1]) i = n - 1;
		else
		{
			while (i + 2 < n && t[i + 1] <= x) ++i;
			const float d = t[i + 1] - t[i];
			f = d > 1e-9f ? (x - t[i]) / d : 0.0f;
		}
		for (int k = 0; k < dim; ++k)
		{
			const float a = v[i * dim + k];
			const float b = (f > 0.0f) ? v[(i + 1) * dim + k] : a;
			out[k] = a + (b - a) * f;
		}
	}
	float eval1(float x, float def) const
	{
		if (!dim) return def;
		float o[3] = { def, def, def };
		eval(x, o);
		return o[0];
	}
	void eval3(float x, float *out, float def) const
	{
		out[0] = out[1] = out[2] = def;
		if (!dim) return;
		float o[3] = { def, def, def };
		eval(x, o);
		if (dim == 1) out[0] = out[1] = out[2] = o[0];
		else { out[0] = o[0]; out[1] = o[1]; out[2] = o[2]; }
	}
	float lastTime() const { return t.empty() ? 0.0f : t.back(); }
	float maxValue() const { float m = 0.0f; for (size_t i = 0; i < v.size(); ++i) m = std::max(m, v[i]); return m; }
};

Curve parseCurve(const JVal *j)
{
	Curve c;
	if (!j) return c;
	if (j->type == JVal::NUM) { c.dim = 1; c.t.push_back(0.0f); c.v.push_back((float)j->num); return c; }
	if (j->type != JVal::ARR || j->arr.empty()) return c;
	if (j->arr[0].type == JVal::NUM)
	{
		// a constant vector
		c.dim = (int)std::min<size_t>(j->arr.size(), 3);
		c.t.push_back(0.0f);
		for (int k = 0; k < c.dim; ++k) c.v.push_back((float)j->arr[k].num);
		return c;
	}
	for (size_t i = 0; i < j->arr.size(); ++i)
	{
		const JVal &key = j->arr[i];
		if (key.type != JVal::ARR || key.arr.size() < 2) continue;
		const JVal &val = key.arr[1];
		const int dim = val.type == JVal::ARR ? (int)std::min<size_t>(val.arr.size(), 3) : 1;
		if (!c.dim) c.dim = dim;
		if (dim != c.dim) continue;
		c.t.push_back((float)key.arr[0].num);
		if (val.type == JVal::ARR) for (int k = 0; k < dim; ++k) c.v.push_back((float)val.arr[k].num);
		else c.v.push_back((float)val.num);
	}
	if (c.t.empty()) c.dim = 0;
	return c;
}

// ---- recipes ----------------------------------------------------------------------------------------------------------------

enum LayerType { LAYER_FLIPBOOK, LAYER_SPRITE, LAYER_GROUND_SPRITE, LAYER_DECAL, LAYER_DISTORT, LAYER_UNKNOWN };

struct Layer
{
	std::string id, asset;
	LayerType type = LAYER_UNKNOWN;
	int count = 1;
	float t0 = 0.0f, spawnWindow = 0.0f, life = 1.0f;
	float lifeJitter[2] = { 1.0f, 1.0f }, angleJitter = 1.0f;
	bool hasRing = false, hasRingByTime = false;
	float ring[2] = { 0.0f, 0.0f }, ringByTime[2] = { 0.0f, 0.0f };
	float pos[3] = { 0.0f, 0.0f, 0.0f }, zJitter[2] = { 0.0f, 0.0f };
	float speed[2] = { 0.0f, 0.0f }, upSpeed[2] = { 0.0f, 0.0f }, elev[2] = { 0.2f, 1.3f };
	bool sphere = false;
	float drag = 0.0f, gravity = 0.0f, groundClamp = 0.0f;
	Curve size, alpha, emissive, color, intensity, strength;
	bool sizeNorm = true;
	float sizeJitter[2] = { 1.0f, 1.0f };
	bool randomRot = false, randomFlip = false;
	float rotRate = 0.0f;
	int atlasCells = 0;
	float ageOffset[2] = { 0.0f, 0.0f }, rateJitter[2] = { 1.0f, 1.0f }, playRate = 1.0f, playEnd = 0.0f;
	float anchorY = 0.0f, camOffset = 0.0f, soft = -1.0f, sortBias = 0.0f;
	float tint[3] = { 1.0f, 1.0f, 1.0f };
	bool additive = false, lit = false, selfLit = false, castShadow = false, needsGround = false;
	float litGain = 0.3f, angle = 0.4f;
	// battle effects (BattleFX_Kit\ENGINE_REQUESTS.md): a card along an axis of the emitter, directions in a cone about it, a spawn offset,
	// continuous emission, one particle that lives as long as the instance, a looping flipbook, drift with the wind, tint over life
	bool alignAxis = false, hasCone = false, persist = false, loopFrames = false, hasJitter = false;
	bool ground = false;		// a distortion layer laid on the ground (shock front) instead of facing the camera
	float occlusion = 0.0f;		// decal: share of the sky light and the sun's sheen that the mark takes away (soot, char: 2003's multiply)
	float axis[3] = { 1.0f, 0.0f, 0.0f };
	float anchorX = 0.5f, minAxisLen = 0.5f, aspect = 1.0f, coneDeg = 0.0f;
	float jitter[3] = { 0.0f, 0.0f, 0.0f };
	float rate = 0.0f, windGain = 0.0f;
	Curve tintCurve;
	// resolved assets
	int flipbook = -1, texture = -1, decalTex[4] = { -1, -1, -1, -1 };
};

struct Recipe
{
	std::string name;
	bool ok = false;
	float duration = 1.0f;
	unsigned seed = 4;
	std::vector<Layer> layers;
	// the light of the effect
	bool hasLight = false, lightShadow = true;
	float lightPos[3] = { 0.0f, 0.0f, 0.0f };
	Curve lightCurve, lightPosCurve;
	float lightSceneGain = 0.0f, lightSpriteGain = 0.5f, lightSpriteRadius = 22.0f;
	float lightSpriteCap = 0.0f;		// "sprite_cap": soft limit of the light on the effect's particles (VkGfx_EventLight::spriteCap; 0 none)
	Curve flash, exposure;
	float flashColor[3] = { 8.0f, 7.2f, 6.0f };
	float shadowStrength = 0.6f;
	bool hasDecal = false;
	float end = 0.0f;			// when the last particle, light or flash is over
	// battle effects
	bool orient = false;		// "orient": "emitter": positions, velocities and axes in the frame of the FX list's matrix, no random turn
	bool loop = false;			// "loop": true: bound to a particle system, it runs as long as the system lives
	float wind[3] = { 0.0f, 0.0f, 0.0f }, gust = 0.0f;
	int lightEvery = 1;			// "light.every": only every n-th play of a binding gets the light
	float lightLoopPeriod = 0.0f, flickerAmp = 0.0f, flickerHz = 0.0f;
};

struct Binding
{
	std::string fxList, recipeName;
	int recipe = -1;
	float scale = 1.0f, timeScale = 1.0f;
	unsigned replaces = 0;
	std::string system;		// "particle_system": bound by particle system template instead of FX list
	float every = 0.5f;		// a system binding plays its recipe again every so many seconds while the system emits
	std::vector<std::string> keepSystems;		// particle systems of the FX list that keep playing ("keep_systems")
	unsigned plays = 0;		// for "light.every"
};

// a running particle system bound by name: the recipe is played at its emitter
struct Follower
{
	int binding;
	UnsignedInt systemID;
	double next;
	float scale = 1.0f;		// W3DRemakeFx::setSystemScale: this system's recipe at another size (the smoke of a wreck)
};

struct Flipbook
{
	std::string name;
	bool ok = false;
	VkGfx_VfxMaterial material;
	int frames = 1;
	std::vector<float> times;
	bool loop = false;
	float loopPeriod = 0.0f;		// a seamless loop: frame n-1 is followed by frame 0 after one more frame step ("loop_period_s")

	// age of a looping layer ("loop_frames") -> frame, next frame, blend; the last frame blends into the first
	void frameAtLoop(float age, float &a, float &b, float &f) const
	{
		const int n = (int)times.size();
		if (n < 2 || loopPeriod <= times[n - 1]) { frameAt(age, a, b, f); return; }
		const float t = times[0] + fmodf(std::max(age - times[0], 0.0f), loopPeriod - times[0]);
		int i = (int)(std::upper_bound(times.begin(), times.end(), t) - times.begin()) - 1;
		i = std::min(std::max(i, 0), n - 1);
		const float next = i + 1 < n ? times[i + 1] : loopPeriod;
		a = (float)i; b = (float)(i + 1 < n ? std::min(i + 1, frames - 1) : 0);
		f = next > times[i] ? std::min(std::max((t - times[i]) / (next - times[i]), 0.0f), 1.0f) : 0.0f;
	}

	// age in seconds -> frame, next frame, blend
	void frameAt(float age, float &a, float &b, float &f) const
	{
		const int n = (int)times.size();
		if (n < 2) { a = b = 0.0f; f = 0.0f; return; }
		if (loop && loopPeriod > times[n - 1]) { frameAtLoop(age, a, b, f); return; }
		float t = age;
		if (loop && times[n - 1] > times[0]) t = times[0] + fmodf(std::max(age - times[0], 0.0f), times[n - 1] - times[0]);
		t = std::min(std::max(t, times[0]), times[n - 1]);
		int i = (int)(std::upper_bound(times.begin(), times.end(), t) - times.begin()) - 1;
		i = std::min(std::max(i, 0), n - 2);
		const float d = times[i + 1] - times[i];
		a = (float)i; b = (float)std::min(i + 1, frames - 1);
		f = d > 0.0f ? (t - times[i]) / d : 0.0f;
	}
};

struct Texture
{
	std::string key;
	VkGfx_VfxTexture handle = 0;
};

struct Particle
{
	int layer = 0;
	float t0 = 0.0f, life = 1.0f;
	float p0[3], v0[3];
	float sizeMul = 1.0f, rot = 0.0f, rotRate = 0.0f;
	bool flip = false;
	int cell = 0;
	float ageOffset = 0.0f, rate = 1.0f;
	float base[3] = { 0.0f, 0.0f, 0.0f };		// where the instance was when it was born (a looping instance moves with its system)
	float axis[3] = { 1.0f, 0.0f, 0.0f };		// "align": "axis": the card's long side in world space
	bool hasAxis = false, flipV = false;
	float gustPhase = 0.0f;
};

struct Instance
{
	int recipe = 0;
	float origin[3], groundZ = 0.0f;
	bool airborne = false;
	float scale = 1.0f, timeScale = 1.0f;
	double start = 0.0;
	std::vector<Particle> parts;
	int light = -1;			// index of its event light in this frame
	unsigned decalsLaid = 0;	// bit per layer
	bool orient = false, noLight = false;
	float rot[9] = { 1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f };		// the emitter frame: X, Y, Z axes (orient)
	// a looping instance (a recipe with "loop": true bound to a particle system)
	bool looping = false, emitting = true, systemGone = false, dead = false;
	UnsignedInt systemID = 0;
	float fade = 1.0f;					// persist layers and the light: fade in and out over 0.5 s with the system
	double lastUpdate = 0.0;
	std::vector<double> nextEmit;		// per layer, the time (instance time) of its next particle
	unsigned rngState = 1;
};

struct Decal
{
	VkGfx_VfxMaterial material;
	std::vector<VkGfx_VfxVertex> vertices;
	std::vector<unsigned short> indices;
	double born = 0.0;
	float life = 1.0f;
	Curve alpha;
};

// ---- beams (the Particle Cannon; see the section at the end of this namespace)
struct PathPoint
{
	float p[3];			// where the beam met the ground
	double t;			// when
	float w;			// its width scale then
	float s;			// distance along the path
	float tan[2];		// direction of travel
};

struct BeamFx
{
	unsigned id = 0;				// the laser drawable
	bool strike = false;			// orbit to target (else: dish to orbit)
	float hue[3] = { 1.0f, 1.0f, 1.0f };
	double born = 0.0, lastSeen = 0.0, ended = -1.0;
	float start[3] = {}, end[3] = {}, w = 0.0f, widest = 0.0f;
	std::vector<PathPoint> path;
	unsigned seed = 0;
};

struct BeamBinding
{
	std::string object;
	float hue[3] = { 1.0f, 1.0f, 1.0f };
};

enum { BEAM_PACK, BEAM_GLOW, BEAM_GLOWSPRITE, BEAM_FLARE, BEAM_ARCS, BEAM_RING, BEAM_SCAR_ALB, BEAM_SCAR_NRM, BEAM_SCAR_RGH, BEAM_SCAR_EMIS, BEAM_COOL_LUT,
	BEAM_STAMP_ALB, BEAM_STAMP_NRM, BEAM_STAMP_RGH, BEAM_STAMP_EMIS, BEAM_TEX_COUNT };
struct BeamAssets
{
	bool tried = false, ok = false;
	VkGfx_VfxTexture tex[BEAM_TEX_COUNT] = {};
	int plume = -1, fire = -1, fireB = -1, dust = -1;
	bool trenchFire = false;		// the second pass's PC_TrenchFire / _B (48-frame loops, a spot every 8.5 units) instead of PC_Fire
	VkGfx_VfxTexture heat = 0;		// PC_HeatNoise: the heat haze around the columns and over the hot trench (distortion pass)
};

float g_camEye[3] = { 0.0f, 0.0f, 0.0f };		// the camera of the last frame drawn (which looping lights are nearest)

struct Rng
{
	unsigned state;
	explicit Rng(unsigned seed) : state(seed * 747796405u + 2891336453u) { next(); next(); }
	unsigned next()
	{
		// PCG hash step
		state = state * 747796405u + 2891336453u;
		const unsigned word = ((state >> ((state >> 28u) + 4u)) ^ state) * 277803737u;
		return (word >> 22u) ^ word;
	}
	float unit() { return (float)(next() >> 8) * (1.0f / 16777216.0f); }
	float range(float a, float b) { return a + (b - a) * unit(); }
	float range(const float *r) { return range(r[0], r[1]); }
};

struct State
{
	bool hooksSet = false, loadTried = false, enabled = true, trace = false, bench = false;
	std::vector<Binding> bindings;
	std::vector<Recipe> recipes;
	std::vector<Flipbook> flipbooks;
	std::vector<Texture> textures;
	std::vector<Instance> instances;
	std::vector<Decal> decals;
	std::vector<BeamBinding> beamBindings;
	std::vector<Follower> followers;
	std::vector<BeamFx> beams;
	BeamAssets beamAssets;
	std::map<std::string, float> setExposure;		// bindings.json "sets": how a flipbook set is graded against the others
	unsigned played = 0;
	// time
	double now = 0.0;
	UnsignedInt lastFrame = 0;
	DWORD lastFrameTick = 0;
	float exposure = 1.0f, shoulder = 0.0f;
	float lightGain = 0.22f;		// scene light of the recipes against the renderer's exposure (GENERALS_VFX_SCENELIGHT)
	float flashGain = 0.35f;		// the same for the flash that fills the frame (GENERALS_VFX_FLASH)
	bool windGiven = false;			// bindings.json "wind": one wind for every recipe (else each recipe's own)
	// The distortion pass (layer 2 of the renderer): only recipes named in bindings.json "distort" draw their "distort" layers, and the
	// Particle Cannon its heat haze when "ParticleCannon" is named there. GENERALS_VFX_DISTORT=0: none, =all: every recipe's.
	std::vector<std::string> distort;
	int distortMode = 1;			// 0 off, 1 the named ones, 2 all
	float distortGain = 1.0f;		// GENERALS_VFX_DISTORT_GAIN: strength of every distortion
	float wind[3] = { 0.0f, 0.0f, 0.0f }, gust = 0.0f;
} S;

const size_t kMaxInstances = 96;			// one-shot instances (the oldest makes room)
const size_t kMaxLoops = 160;				// looping instances (smoke and fire on bones); more systems wait for a free one
const size_t kMaxLoopParticles = 64;		// per looping instance (BattleFX_Kit: ~14 smoke quads per bone, fire ~18)
const size_t kMaxDecals = 48;

// ---- assets -----------------------------------------------------------------------------------------------------------------

std::string texPath(const std::string &key) { return std::string("Data\\VFX\\tex\\") + key; }

// "shared/fx_glow_soft.png" -> "shared_fx_glow_soft"
std::string assetKey(const std::string &asset)
{
	std::string k = asset;
	const size_t dot = k.rfind('.');
	if (dot != std::string::npos && k.find('/', dot) == std::string::npos && k.find('\\', dot) == std::string::npos) k = k.substr(0, dot);
	for (size_t i = 0; i < k.size(); ++i) if (k[i] == '/' || k[i] == '\\') k[i] = '_';
	return k;
}

int loadTexture(const std::string &key)
{
	for (size_t i = 0; i < S.textures.size(); ++i)
		if (S.textures[i].key == key) return S.textures[i].handle ? (int)i : -1;
	Texture t;
	t.key = key;
	std::vector<char> data;
	if (readFile(texPath(key) + ".dds", data))
		t.handle = VkGfx_VfxCreateTexture(data.data(), data.size());
	if (!t.handle)
		say("texture %s.dds is missing or cannot be used", texPath(key).c_str());
	S.textures.push_back(t);
	return t.handle ? (int)S.textures.size() - 1 : -1;
}

int loadFlipbook(const std::string &name)
{
	for (size_t i = 0; i < S.flipbooks.size(); ++i)
		if (S.flipbooks[i].name == name) return S.flipbooks[i].ok ? (int)i : -1;
	Flipbook fb;
	fb.name = name;
	JVal meta;
	if (readJson(texPath(name) + ".json", meta))
	{
		const JVal *grid = meta.get("grid");
		fb.material.kind = VKGFX_VFX_FLIPBOOK;
		fb.material.gridX = (grid && grid->type == JVal::ARR && grid->arr.size() >= 2) ? (float)grid->arr[0].num : 8.0f;
		fb.material.gridY = (grid && grid->type == JVal::ARR && grid->arr.size() >= 2) ? (float)grid->arr[1].num : fb.material.gridX;
		fb.material.lightScale = (float)meta.number("light_scale", 0.04);
		fb.material.mvScale = (float)meta.number("mv_scale", 0.0);
		if (S.setExposure.count(name)) fb.material.exposure = S.setExposure[name];
		fb.frames = (int)meta.number("frame_count", fb.material.gridX * fb.material.gridY);
		fb.loop = meta.boolean("loop", false);
		fb.loopPeriod = (float)meta.number("loop_period_s", 0.0);
		if (const JVal *times = meta.get("frame_times_s"))
			for (size_t i = 0; i < times->arr.size(); ++i) fb.times.push_back((float)times->arr[i].num);
		if ((int)fb.times.size() != fb.frames)
		{
			// no table: a constant rate
			const float fps = (float)meta.number("fps", 30.0);
			fb.times.clear();
			for (int i = 0; i < fb.frames; ++i) fb.times.push_back((float)i / fps);
		}
			if (fb.loop && fb.loopPeriod <= 0.0f && fb.times.size() >= 2)
				fb.loopPeriod = fb.times.back() + (fb.times.back() - fb.times[fb.times.size() - 2]);
		static const char *const suffix[5] = { "_lmA", "_lmB", "_col", "_mv", "_emisLUT" };
		bool all = true;
		for (int i = 0; i < 5; ++i)
		{
			const int t = loadTexture(name + suffix[i]);
			fb.material.tex[i] = t >= 0 ? S.textures[t].handle : 0;
			all = all && t >= 0;
		}
		// optional: the emissive index in its own BC4 texture (vfx_pack.py writes it; older packs keep it in the alpha of _lmB)
		std::vector<char> probe;
		if (readFile(texPath(name + "_emis") + ".dds", probe))
		{
			const int t = loadTexture(name + "_emis");
			fb.material.tex[5] = t >= 0 ? S.textures[t].handle : 0;
		}
		fb.ok = all && fb.frames >= 1;
	}
	if (!fb.ok)
		say("flipbook set %s is not in the pack (or incomplete)", name.c_str());
	S.flipbooks.push_back(fb);
	return fb.ok ? (int)S.flipbooks.size() - 1 : -1;
}

// ---- loading ----------------------------------------------------------------------------------------------------------------

bool loadBeamAssets();

LayerType layerType(const std::string &s)
{
	if (s == "flipbook") return LAYER_FLIPBOOK;
	if (s == "sprite") return LAYER_SPRITE;
	if (s == "ground_sprite") return LAYER_GROUND_SPRITE;
	if (s == "decal") return LAYER_DECAL;
	if (s == "distort") return LAYER_DISTORT;
	return LAYER_UNKNOWN;
}

void parseLayer(const JVal &j, Layer &L)
{
	L.id = j.string("id");
	L.asset = j.string("asset");
	L.type = layerType(j.string("type"));
	L.count = std::max(1, (int)j.number("count", 1));
	L.t0 = (float)j.number("t0", 0.0);
	L.spawnWindow = (float)j.number("spawn_window", 0.0);
	L.life = (float)j.number("life", 1.0);
	j.range("life_jitter", L.lifeJitter[0], L.lifeJitter[1]);
	L.angleJitter = (float)j.number("angle_jitter", 1.0);
	L.hasRing = j.range("ring", L.ring[0], L.ring[1]);
	L.hasRingByTime = j.range("ring_by_time", L.ringByTime[0], L.ringByTime[1]);
	j.vec3("pos", L.pos);
	j.range("z_jitter", L.zJitter[0], L.zJitter[1]);
	j.range("speed", L.speed[0], L.speed[1]);
	j.range("up_speed", L.upSpeed[0], L.upSpeed[1]);
	j.range("elev", L.elev[0], L.elev[1]);
	L.sphere = j.string("dir") == "sphere";
	L.drag = (float)j.number("drag", 0.0);
	L.gravity = (float)j.number("gravity", 0.0);
	L.groundClamp = (float)j.number("ground_clamp", 0.0);
	L.size = parseCurve(j.get("size"));
	L.sizeNorm = j.boolean("size_norm", true);
	j.range("size_jitter", L.sizeJitter[0], L.sizeJitter[1]);
	L.alpha = parseCurve(j.get("alpha"));
	L.emissive = parseCurve(j.get("emissive"));
	L.color = parseCurve(j.get("color"));
	L.intensity = parseCurve(j.get("intensity"));
	L.strength = parseCurve(j.get("strength"));
	L.randomRot = j.boolean("random_rot", false);
	L.randomFlip = j.boolean("random_flip", false);
	L.rotRate = (float)j.number("rot_rate", 0.0);
	L.atlasCells = (int)j.number("atlas_cells", 0);
	j.range("age_offset", L.ageOffset[0], L.ageOffset[1]);
	j.range("rate_jitter", L.rateJitter[0], L.rateJitter[1]);
	L.playRate = (float)j.number("play_rate", 1.0);
	L.playEnd = (float)j.number("play_end", 0.0);
	L.anchorY = (float)j.number("anchor_y", 0.0);
	L.camOffset = (float)j.number("cam_offset", 0.0);
	L.soft = (float)j.number("soft", -1.0);
	L.sortBias = (float)j.number("sort_bias", 0.0);
	j.vec3("tint", L.tint);
	L.additive = j.string("blend") == "add";
	L.lit = j.boolean("lit", false);
	L.litGain = (float)j.number("lit_gain", 0.3);
	L.selfLit = j.boolean("self_lit", false);
	L.castShadow = j.boolean("cast_shadow", false);
	L.needsGround = j.boolean("needs_ground", L.type == LAYER_GROUND_SPRITE || L.type == LAYER_DECAL);
	L.angle = (float)j.number("angle", 0.4);
	// battle effects
	L.alignAxis = j.string("align") == "axis";
	j.vec3("axis", L.axis);
	{
		const float n = sqrtf(L.axis[0] * L.axis[0] + L.axis[1] * L.axis[1] + L.axis[2] * L.axis[2]);
		if (n > 1e-6f) for (int k = 0; k < 3; ++k) L.axis[k] /= n;
		else { L.axis[0] = 1.0f; L.axis[1] = L.axis[2] = 0.0f; }
	}
	L.anchorX = (float)j.number("anchor_x", 0.5);
	L.minAxisLen = (float)j.number("min_axis_len", 0.5);
	L.aspect = (float)j.number("aspect", 1.0);
	L.hasCone = j.get("cone_deg") != nullptr && j.get("cone_deg")->type == JVal::NUM;
	L.coneDeg = (float)j.number("cone_deg", 0.0);
	L.hasJitter = j.vec3("jitter", L.jitter) && (L.jitter[0] != 0.0f || L.jitter[1] != 0.0f || L.jitter[2] != 0.0f);
	L.rate = std::max((float)j.number("rate", 0.0), 0.0f);
	L.persist = j.boolean("persist", false);
	L.loopFrames = j.boolean("loop_frames", false);
	L.windGain = (float)j.number("wind_gain", 0.0);
	L.tintCurve = parseCurve(j.get("tint_curve"));
	L.ground = j.boolean("ground", false);
	L.occlusion = std::min(std::max((float)j.number("occlusion", 0.0), 0.0f), 1.0f);
}

// overrides of a binding ("layers": { "<layer id>": { "<field>": value } }) are laid over the recipe's layer before it is read
void applyOverrides(JVal &layer, const JVal *overrides)
{
	if (!overrides || overrides->type != JVal::OBJ) return;
	for (size_t i = 0; i < overrides->obj.size(); ++i)
	{
		if (JVal *existing = layer.getMutable(overrides->obj[i].first.c_str())) *existing = overrides->obj[i].second;
		else layer.obj.push_back(overrides->obj[i]);
	}
}

int loadRecipe(const std::string &name, const JVal *layerOverrides)
{
	for (size_t i = 0; i < S.recipes.size(); ++i)
		if (S.recipes[i].name == name) return S.recipes[i].ok ? (int)i : -1;
	Recipe R;
	R.name = name;
	JVal root;
	if (readJson(std::string("Data\\VFX\\") + name + ".json", root))
	{
		R.duration = (float)root.number("duration", 1.0);
		R.seed = (unsigned)root.number("seed", 4);
		R.shadowStrength = (float)root.number("shadow_strength", 0.6);
		R.orient = root.string("orient") == "emitter";
		R.loop = root.boolean("loop", false);
		root.vec3("wind", R.wind);
		R.gust = (float)root.number("gust", 0.0);
		if (JVal *layers = root.getMutable("layers"))
			for (size_t i = 0; i < layers->arr.size(); ++i)
			{
				JVal &jl = layers->arr[i];
				if (jl.type != JVal::OBJ) continue;
				const std::string id = jl.string("id");
				if (layerOverrides)
					applyOverrides(jl, layerOverrides->get(id.c_str()));
				if (jl.boolean("skip", false)) continue;
				Layer L;
				parseLayer(jl, L);
				switch (L.type)
				{
				case LAYER_FLIPBOOK:
					L.flipbook = loadFlipbook(L.asset);
					if (L.flipbook < 0) continue;
					break;
				case LAYER_SPRITE: case LAYER_GROUND_SPRITE:
					L.texture = loadTexture(assetKey(L.asset));
					if (L.texture < 0) continue;
					break;
				case LAYER_DISTORT:
				{
					bool wanted = S.distortMode == 2;
					for (size_t k = 0; k < S.distort.size() && S.distortMode == 1; ++k)
						wanted = wanted || _stricmp(S.distort[k].c_str(), name.c_str()) == 0;
					if (!wanted)
						continue;		// a recipe opts into the distortion pass in bindings.json ("distort")
					L.texture = loadTexture(assetKey(L.asset));
					if (L.texture < 0) continue;
					break;
				}
				case LAYER_DECAL:
				{
					const std::string key = assetKey(L.asset);
					L.decalTex[0] = loadTexture(key + "_alb"); L.decalTex[1] = loadTexture(key + "_nrm"); L.decalTex[2] = loadTexture(key + "_rgh");
					if (L.decalTex[0] < 0 || L.decalTex[1] < 0 || L.decalTex[2] < 0) continue;
					R.hasDecal = true;
					break;
				}
				default:
					continue;		// anything unknown: not drawn
				}
				R.end = std::max(R.end, L.t0 + L.spawnWindow + L.life * L.lifeJitter[1]);
				R.layers.push_back(L);
			}
		if (const JVal *light = root.get("light"))
		{
			R.lightCurve = parseCurve(light->get("curve"));
			R.lightPosCurve = parseCurve(light->get("pos_curve"));
			light->vec3("pos", R.lightPos);
			R.hasLight = R.lightCurve.given() && R.lightCurve.maxValue() > 0.0f;
			// The curve is the power of the review's point light in units of watts_per_unit (Blender: irradiance = power / (4 pi^2 d^2), d in
			// metres, one world unit = 0.3 m), and "sunlit white" in the reviews is a sun of 3 W/m2: what a white surface facing the
			// light shows at one world unit, per unit of the curve, in sunlit whites.
			const float watts = (float)light->number("watts_per_unit", 9000.0);
			R.lightSceneGain = watts / (4.0f * kPi * kPi * 0.09f * 3.0f);
			R.lightSpriteGain = (float)light->number("sprite_gain", 0.5);
			R.lightSpriteRadius = (float)light->number("sprite_radius", 22.0);
			R.lightSpriteCap = std::max((float)light->number("sprite_cap", 0.0), 0.0f);
			R.lightShadow = light->boolean("shadow", true);
			R.lightEvery = std::max((int)light->number("every", 1), 1);
			R.lightLoopPeriod = (float)light->number("loop_period", 0.0);
			float fa = 0.0f, fh = 0.0f;
			if (light->range("flicker", fa, fh)) { R.flickerAmp = fa; R.flickerHz = fh; }
			if (R.hasLight) R.end = std::max(R.end, R.lightCurve.lastTime());
		}
		R.flash = parseCurve(root.get("flash"));
		root.vec3("flash_color", R.flashColor);
		R.exposure = parseCurve(root.get("exposure_curve"));
		if (R.flash.given()) R.end = std::max(R.end, R.flash.lastTime());
		if (R.exposure.given()) R.end = std::max(R.end, R.exposure.lastTime());
		R.ok = !R.layers.empty();
	}
	if (!R.ok)
		say("recipe %s is not in the pack or has no layer that can be drawn", name.c_str());
	else
		say("recipe %s: %d layers, %.1f s%s%s%s%s", name.c_str(), (int)R.layers.size(), R.end, R.hasLight ? ", light" : "", R.hasDecal ? ", decal" : "",
			R.orient ? ", emitter frame" : "", R.loop ? ", looping" : "");
	S.recipes.push_back(R);
	return R.ok ? (int)S.recipes.size() - 1 : -1;
}

void load()
{
	if (S.loadTried)
		return;
	S.loadTried = true;
	const char *e = getenv("GENERALS_VFX");
	S.enabled = !(e && e[0] == '0');
	S.trace = getenv("GENERALS_VFX_TRACE") != nullptr;
	S.bench = getenv("ZH_BENCH_DIR") != nullptr;
	if (const char *g = getenv("GENERALS_VFX_SCENELIGHT")) S.lightGain = (float)atof(g);
	if (const char *g = getenv("GENERALS_VFX_FLASH")) S.flashGain = (float)atof(g);
	if (!S.enabled)
	{
		say("off (GENERALS_VFX=0): every FX list plays its original effect");
		return;
	}
	if (!VkGfx_NativeActive())
		return;
	JVal root;
	if (!readJson("Data\\VFX\\bindings.json", root))
		return;		// no effects pack loaded
	const JVal *list = root.get("bindings");
	if (!list || list->type != JVal::ARR)
		return;
	if (const JVal *d = root.get("distort"))
		for (size_t i = 0; i < d->arr.size(); ++i)
			if (d->arr[i].type == JVal::STR) S.distort.push_back(d->arr[i].str);
	if (const char *e = getenv("GENERALS_VFX_DISTORT")) S.distortMode = (e[0] == '0') ? 0 : (_stricmp(e, "all") == 0 ? 2 : 1);
	if (const char *e = getenv("GENERALS_VFX_DISTORT_GAIN")) S.distortGain = (float)atof(e);
	if (root.vec3("wind", S.wind))
	{
		S.windGiven = true;
		S.gust = (float)root.number("gust", 0.0);
	}
	if (const JVal *sets = root.get("sets"))
		for (size_t i = 0; i < sets->obj.size(); ++i)
			S.setExposure[sets->obj[i].first] = (float)sets->obj[i].second.number("exposure", 1.0);
	if (const JVal *beams = root.get("beams"))
		for (size_t i = 0; i < beams->arr.size(); ++i)
		{
			BeamBinding b;
			b.object = beams->arr[i].string("object");
			beams->arr[i].vec3("hue", b.hue);
			if (!b.object.empty()) S.beamBindings.push_back(b);
		}
	for (size_t i = 0; i < list->arr.size(); ++i)
	{
		const JVal &j = list->arr[i];
		Binding b;
		b.fxList = j.string("fxlist");
		b.system = j.string("particle_system");
		b.every = std::max((float)j.number("every", 0.5), 0.05f);
		if (!b.system.empty())
			b.fxList.clear();
		b.recipeName = j.string("recipe");
		b.scale = (float)j.number("scale", 1.0);
		b.timeScale = (float)j.number("time_scale", 1.0);
		if (j.boolean("suppress", false) && (!b.fxList.empty() || !b.system.empty()))
		{
			// nothing is played in its place: what the list showed is part of another remake effect (the beam of the Particle Cannon)
			b.recipe = -1;
			b.replaces = RemakeFxHooks::REPLACES_PARTICLES | RemakeFxHooks::REPLACES_LIGHT | RemakeFxHooks::REPLACES_SCORCH;
			S.bindings.push_back(b);
			continue;
		}
		if (b.recipeName.empty())
			continue;
		// a binding with layer overrides gets a recipe of its own
		const JVal *overrides = j.get("layers");
		std::string recipeKey = b.recipeName;
		b.recipe = loadRecipe(recipeKey, overrides);
		if (b.recipe < 0)
			continue;
		const Recipe &R = S.recipes[b.recipe];
		b.replaces = RemakeFxHooks::REPLACES_PARTICLES;
		if (R.hasLight) b.replaces |= RemakeFxHooks::REPLACES_LIGHT;
		if (R.hasDecal) b.replaces |= RemakeFxHooks::REPLACES_SCORCH;
		if (const JVal *keepSys = j.get("keep_systems"))
			for (size_t k = 0; k < keepSys->arr.size(); ++k)
				if (keepSys->arr[k].type == JVal::STR) b.keepSystems.push_back(keepSys->arr[k].str);
		if (const JVal *keep = j.get("keep"))
			for (size_t k = 0; k < keep->arr.size(); ++k)
			{
				const std::string &what = keep->arr[k].str;
				if (what == "light") b.replaces &= ~(unsigned)RemakeFxHooks::REPLACES_LIGHT;
				else if (what == "scorch") b.replaces &= ~(unsigned)RemakeFxHooks::REPLACES_SCORCH;
				else if (what == "particles") b.replaces &= ~(unsigned)RemakeFxHooks::REPLACES_PARTICLES;
			}
		S.bindings.push_back(b);
	}
	// "psystems": [{"system": ..., "recipe": ..., "scale": ..., "every": ..., "suppress": true}] (the form of assets\vfx\effects\BattleFX_Kit\
	// bindings_battle.json) is the same as a "bindings" entry with "particle_system". Without "every" a recipe is played again after half
	// its length (looping recipes, which these are meant to be, are not supported yet: docs/REMAKE_EFFECTS.md).
	if (const JVal *ps = root.get("psystems"))
		for (size_t i = 0; i < ps->arr.size(); ++i)
		{
			const JVal &j = ps->arr[i];
			Binding b;
			b.system = j.string("system");
			b.recipeName = j.string("recipe");
			b.scale = (float)j.number("scale", 1.0);
			b.timeScale = (float)j.number("time_scale", 1.0);
			if (b.system.empty())
				continue;
			if (j.boolean("suppress", false) || b.recipeName.empty())
			{
				b.recipe = -1;
				b.replaces = RemakeFxHooks::REPLACES_PARTICLES;
				S.bindings.push_back(b);
				continue;
			}
			b.recipe = loadRecipe(b.recipeName, j.get("layers"));
			if (b.recipe < 0)
				continue;
			// a looping recipe runs as one instance while the system lives; any other is played again after half its length
			b.every = std::max((float)j.number("every", S.recipes[b.recipe].end * 0.5 / std::max(b.timeScale, 0.05f)), 0.05f);
			b.replaces = RemakeFxHooks::REPLACES_PARTICLES;
			S.bindings.push_back(b);
		}
	// GENERALS_VFX_BIND_SYSTEM=<system>=<recipe>[@<every s>[@<scale>]][|...]: system bindings to try a recipe before a pack binds it
	if (const char *extra = getenv("GENERALS_VFX_BIND_SYSTEM"))
	{
		std::string all(extra);
		size_t at = 0;
		while (at < all.size())
		{
			size_t end = all.find('|', at);
			if (end == std::string::npos) end = all.size();
			const std::string item = all.substr(at, end - at);
			at = end + 1;
			const size_t eq = item.find('=');
			if (eq == std::string::npos) continue;
			Binding b;
			b.system = item.substr(0, eq);
			std::string rest = item.substr(eq + 1);
			const size_t a1 = rest.find('@');
			b.recipeName = rest.substr(0, a1);
			if (a1 != std::string::npos)
			{
				b.every = std::max((float)atof(rest.c_str() + a1 + 1), 0.05f);
				const size_t a2 = rest.find('@', a1 + 1);
				if (a2 != std::string::npos) b.scale = (float)atof(rest.c_str() + a2 + 1);
			}
			b.recipe = loadRecipe(b.recipeName, nullptr);
			if (b.recipe < 0) continue;
			b.replaces = RemakeFxHooks::REPLACES_PARTICLES;
			S.bindings.push_back(b);
			say("particle system %s bound to recipe %s (every %.2f s, scale %.2f) by GENERALS_VFX_BIND_SYSTEM", b.system.c_str(), b.recipeName.c_str(), b.every, b.scale);
		}
	}
	if (!S.beamBindings.empty())
		loadBeamAssets();		// now, not when the first beam appears
	say("%d FX lists and %d beam objects bound, %d recipes (%d flipbook sets, %d textures)", (int)S.bindings.size(), (int)S.beamBindings.size(), (int)S.recipes.size(), (int)S.flipbooks.size(), (int)S.textures.size());
}

// ---- instances --------------------------------------------------------------------------------------------------------------

// The emitter frame of an FX list's matrix: its X, Y, Z axes, unit length (a bone's matrix may carry a scale)
bool emitterFrame(const Matrix3D *m, float *rot)
{
	if (!m) return false;
	const Vector3 ax[3] = { m->Get_X_Vector(), m->Get_Y_Vector(), m->Get_Z_Vector() };
	for (int c = 0; c < 3; ++c)
	{
		const float n = sqrtf(ax[c].X * ax[c].X + ax[c].Y * ax[c].Y + ax[c].Z * ax[c].Z);
		if (n < 1e-6f) return false;
		rot[c * 3 + 0] = ax[c].X / n; rot[c * 3 + 1] = ax[c].Y / n; rot[c * 3 + 2] = ax[c].Z / n;
	}
	return true;
}

void toFrame(const float *rot, float *v)
{
	const float x = v[0], y = v[1], z = v[2];
	for (int k = 0; k < 3; ++k) v[k] = rot[k] * x + rot[3 + k] * y + rot[6 + k] * z;
}

// One particle of layer li: the i-th of n of a burst, or (n = 1) one of a continuous layer. The random numbers are drawn in the order of
// the first version of this runtime for every field it had, so the effects made before the battle effects look as they did.
Particle makeParticle(const Instance &I, const Recipe &R, int li, int i, int n, Rng &rng, float turn, bool mirror, float wfrac, float t0)
{
	const Layer &L = R.layers[li];
	const float scale = I.scale;
	Particle p;
	p.layer = li;
	p.t0 = t0;
	p.life = L.life * rng.range(L.lifeJitter);
	const bool around = L.hasRing || L.hasRingByTime || n > 1;
	float ang = ((float)i + rng.unit() * L.angleJitter) / (float)n * 2.0f * kPi + ((around && !I.orient) ? turn : 0.0f);
	if (L.hasCone)		// a spray about the layer's axis (emitter frame), not round a ring
		ang = rng.range(-1.0f, 1.0f) * L.coneDeg * (kPi / 180.0f) + atan2f(L.axis[1], L.axis[0]);
	float rr = L.hasRing ? rng.range(L.ring) : 0.0f;
	if (L.hasRingByTime)
		rr = L.ringByTime[0] + (L.ringByTime[1] - L.ringByTime[0]) * wfrac + rng.range(-8.0f, 8.0f);
	float base[3] = { L.pos[0], L.pos[1], L.pos[2] };
	if (mirror && !around && !I.orient) base[0] = -base[0];
	float local[3] = { base[0] + rr * cosf(ang), base[1] + rr * sinf(ang), base[2] + rng.range(L.zJitter) };
	if (L.hasJitter)
		for (int k = 0; k < 3; ++k) local[k] += rng.range(-1.0f, 1.0f) * L.jitter[k];
	const float sp = rng.range(L.speed), up = rng.range(L.upSpeed);
	float v[3];
	if (L.sphere)
	{
		const float el = rng.range(L.elev);
		v[0] = sp * cosf(ang) * cosf(el); v[1] = sp * sinf(ang) * cosf(el); v[2] = sp * sinf(el);
	}
	else
	{
		v[0] = sp * cosf(ang); v[1] = sp * sinf(ang); v[2] = up;
	}
	if (I.orient) { toFrame(I.rot, local); toFrame(I.rot, v); }
	for (int k = 0; k < 3; ++k) { p.p0[k] = local[k] * scale; p.v0[k] = v[k] * scale; p.base[k] = I.origin[k]; }
	if (L.alignAxis)
	{
		p.hasAxis = true;
		memcpy(p.axis, L.axis, 12);
		if (I.orient) toFrame(I.rot, p.axis);
		else
		{
			const float c = cosf(turn), sn = sinf(turn), x = p.axis[0], y = p.axis[1];
			p.axis[0] = c * x - sn * y; p.axis[1] = sn * x + c * y;
		}
		p.flipV = I.orient && mirror;		// mirrored across the axis, never along it
	}
	p.sizeMul = rng.range(L.sizeJitter) * scale;
	p.rot = L.randomRot ? rng.range(0.0f, 2.0f * kPi) : 0.0f;
	p.rotRate = rng.range(-1.0f, 1.0f) * L.rotRate;
	p.flip = L.randomFlip ? (rng.next() & 1u) != 0 : (mirror && !around && !I.orient && L.type == LAYER_FLIPBOOK);
	p.cell = L.atlasCells > 0 ? (int)(rng.next() % (unsigned)L.atlasCells) : 0;
	p.ageOffset = rng.range(L.ageOffset);
	p.rate = rng.range(L.rateJitter);
	if (L.windGain > 0.0f) p.gustPhase = rng.range(0.0f, 2.0f * kPi);
	return p;
}

// Starts an instance of a recipe. transform: the FX list's matrix (used by "orient": "emitter" recipes). systemID != 0: a looping instance
// that follows that particle system.
Instance *spawn(int recipeIndex, const float *origin, float scale, float timeScale, const Matrix3D *transform = nullptr, bool noLight = false, UnsignedInt systemID = 0)
{
	const Recipe &R = S.recipes[recipeIndex];
	const bool looping = systemID != 0 && R.loop;
	if (!looping)
	{
		size_t shots = 0, first = S.instances.size();
		for (size_t i = 0; i < S.instances.size(); ++i)
			if (!S.instances[i].looping) { ++shots; if (first == S.instances.size()) first = i; }
		if (shots >= kMaxInstances && first < S.instances.size())
			S.instances.erase(S.instances.begin() + first);
	}
	Instance I;
	I.recipe = recipeIndex;
	I.scale = scale; I.timeScale = std::max(timeScale, 0.05f);
	I.start = S.now;
	I.lastUpdate = S.now;
	I.origin[0] = origin[0]; I.origin[1] = origin[1]; I.origin[2] = origin[2];
	I.groundZ = TheTerrainLogic ? TheTerrainLogic->getGroundHeight(origin[0], origin[1]) : origin[2];
	I.airborne = origin[2] - I.groundZ > 14.0f * std::max(scale, 0.5f);
	I.orient = R.orient && emitterFrame(transform, I.rot);
	I.noLight = noLight;
	I.looping = looping;
	I.systemID = systemID;
	// an explosion stands on the ground under it; a muzzle flash stays at its barrel, smoke and fire at their bone
	if (!I.airborne && !I.orient && !looping) I.origin[2] = I.groundZ;

	Rng rng(R.seed * 7919u + (++S.played) * 104729u);
	const float turn = rng.range(0.0f, 2.0f * kPi);		// two explosions side by side are not the same picture
	const bool mirror = (rng.next() & 1u) != 0;
	if (looping) I.nextEmit.assign(R.layers.size(), 0.0);
	for (size_t li = 0; li < R.layers.size(); ++li)
	{
		const Layer &L = R.layers[li];
		if (I.airborne && L.needsGround && !looping)
			continue;
		if (L.type == LAYER_DECAL)
			continue;		// laid when its time comes (updateDecals)
		if (looping && L.rate > 0.0f && !L.persist)
		{
			// emits continuously from t0 on (updateLoops)
			I.nextEmit[li] = L.t0 + rng.unit() / L.rate;
			continue;
		}
		const int n = (looping && L.persist) ? 1 : L.count;
		for (int i = 0; i < n; ++i)
		{
			const float wfrac = rng.unit();
			const float t0 = L.t0 + (L.spawnWindow > 0.0f && !(looping && L.persist) ? wfrac * L.spawnWindow : 0.0f);
			I.parts.push_back(makeParticle(I, R, (int)li, i, n, rng, turn, mirror, wfrac, t0));
		}
	}
	I.rngState = rng.state;
	S.instances.push_back(I);
	if (S.trace)
		say("play %s at (%.0f, %.0f, %.0f) scale %.2f%s%s%s, %d particles, game time %.2f", R.name.c_str(), origin[0], origin[1], origin[2], scale, I.airborne ? " (in the air)" : "",
			I.orient ? " (emitter frame)" : "", looping ? " (looping)" : "", (int)I.parts.size(), S.now);
	return &S.instances.back();
}

void particlePosition(const Instance &I, const Recipe &R, const Particle &p, const Layer &L, float age, float *out)
{
	const float k = L.drag;
	const float d = k > 1e-6f ? (1.0f - expf(-k * age)) / k : age;
	const float *o = L.persist ? I.origin : p.base;		// the one particle of a persist layer stays with its system
	out[0] = o[0] + p.p0[0] + p.v0[0] * d;
	out[1] = o[1] + p.p0[1] + p.v0[1] * d;
	out[2] = o[2] + p.p0[2] + p.v0[2] * d - 0.5f * L.gravity * I.scale * age * age;
	if (L.windGain > 0.0f && !L.persist)
	{
		// the wind (world units per second, not scaled with the effect) and a slow sideways wander
		const float *w = S.windGiven ? S.wind : R.wind;
		const float gust = S.windGiven ? S.gust : R.gust;
		for (int c = 0; c < 3; ++c) out[c] += w[c] * L.windGain * age;
		const float wl = sqrtf(w[0] * w[0] + w[1] * w[1]);
		if (gust > 0.0f && wl > 1e-4f)
		{
			const float t = p.t0 + age;
			const float g = gust * L.windGain * (sinf(0.7f * t + p.gustPhase) - sinf(0.7f * (t - age) + p.gustPhase));
			out[0] += -w[1] / wl * g; out[1] += w[0] / wl * g;
		}
	}
	if (L.groundClamp > 0.0f)
		out[2] = std::max(out[2], I.groundZ + L.groundClamp * I.scale);
}

// ---- decals -----------------------------------------------------------------------------------------------------------------

void layDecal(const Instance &I, const Layer &L)
{
	const float size = L.size.eval1(0.0f, 60.0f) * I.scale;
	if (size <= 1.0f || !TheTerrainLogic)
		return;
	if (S.decals.size() >= kMaxDecals)
		S.decals.erase(S.decals.begin());
	Decal D;
	D.material.kind = VKGFX_VFX_DECAL;
	for (int i = 0; i < 3; ++i) D.material.tex[i] = S.textures[L.decalTex[i]].handle;
	D.born = I.start + L.t0 / I.timeScale;
	D.life = std::max(L.life, 0.05f);
	D.alpha = L.alpha;
	Rng rng((unsigned)(I.origin[0] * 13.0f) ^ (unsigned)(I.origin[1] * 7.0f) ^ S.played);
	const float angle = rng.range(0.0f, 2.0f * kPi);		// the same mark is not laid the same way twice
	const float ax[3] = { cosf(angle), sinf(angle), 0.0f }, ay[3] = { -sinf(angle), cosf(angle), 0.0f };
	const int n = std::min(std::max((int)(size / 7.0f), 4), 96);		// the terrain has a vertex every 10 units
	const float cx = I.origin[0] + L.pos[0] * I.scale, cy = I.origin[1] + L.pos[1] * I.scale;
	for (int y = 0; y <= n; ++y)
		for (int x = 0; x <= n; ++x)
		{
			const float u = (float)x / (float)n, v = (float)y / (float)n;
			const float lx = (u - 0.5f) * size, ly = (0.5f - v) * size;
			VkGfx_VfxVertex vert;
			memset(&vert, 0, sizeof(vert));
			vert.pos[0] = cx + ax[0] * lx + ay[0] * ly;
			vert.pos[1] = cy + ax[1] * lx + ay[1] * ly;
			vert.pos[2] = TheTerrainLogic->getGroundHeight(vert.pos[0], vert.pos[1]) + 0.12f;
			vert.uv[0] = u; vert.uv[1] = v;
			vert.tint[0] = vert.tint[1] = vert.tint[2] = 1.0f; vert.tint[3] = 0.0f;
			vert.params[0] = 1.0f; vert.params[2] = L.occlusion; vert.params[3] = -1.0f;
			memcpy(vert.right, ax, 12); memcpy(vert.up, ay, 12);
			D.vertices.push_back(vert);
		}
	for (int y = 0; y < n; ++y)
		for (int x = 0; x < n; ++x)
		{
			const unsigned short a = (unsigned short)(y * (n + 1) + x), b = a + 1, c = (unsigned short)(a + n + 1), d = c + 1;
			const unsigned short quad[6] = { a, b, d, a, d, c };
			D.indices.insert(D.indices.end(), quad, quad + 6);
		}
	S.decals.push_back(D);
}

// ---- time -------------------------------------------------------------------------------------------------------------------

// Game time in seconds. Between two logic frames the clock runs on (the game draws more often than it thinks), but never past the next one.
void updateClock()
{
	const UnsignedInt frame = TheGameLogic ? TheGameLogic->getFrame() : 0;
	const DWORD tick = GetTickCount();
	if (frame < S.lastFrame || (frame == 0 && S.lastFrame != 0))
	{
		// another game: nothing of the last one is left
		S.instances.clear();
		S.decals.clear();
		S.exposure = 1.0f;
	}
	if (frame != S.lastFrame) { S.lastFrame = frame; S.lastFrameTick = tick; }
	float between = 0.0f;
	if (!S.bench)		// captures show the game at whole logic frames: the same moment in every run
		between = std::min((float)(tick - S.lastFrameTick) * (30.0f / 1000.0f), 1.0f);
	const double t = ((double)frame + between) / 30.0;
	S.now = std::max(t, (frame == S.lastFrame && t >= S.now - 0.2) ? S.now : t);
}

// ---- hooks ------------------------------------------------------------------------------------------------------------------

bool loadBeamAssets();
float noise1(float x, unsigned seed);
Bool hookBeamBound(const char *templateName);
void hookBeam(UnsignedInt drawableID, const char *templateName, const Coord3D *start, const Coord3D *end, Real widthScale);
Bool hookScorchReplaced(const Coord3D *position);

Int hookLookup(const char *fxListName)
{
	load();
	if (!S.enabled || !fxListName)
		return -1;
	for (size_t i = 0; i < S.bindings.size(); ++i)
		if (_stricmp(S.bindings[i].fxList.c_str(), fxListName) == 0)
			return (Int)i;
	return -1;
}

Int hookSystemLookup(const char *systemTemplateName)
{
	load();
	if (!S.enabled || !systemTemplateName || !VkGfx_NativeActive())
		return -1;
	for (size_t i = 0; i < S.bindings.size(); ++i)
		if (!S.bindings[i].system.empty() && _stricmp(S.bindings[i].system.c_str(), systemTemplateName) == 0)
			return (Int)i;
	return -1;
}

void hookSystemCreated(Int binding, UnsignedInt systemID)
{
	if (binding < 0 || (size_t)binding >= S.bindings.size())
		return;
	Follower f;
	f.binding = binding; f.systemID = systemID; f.next = 0.0;		// plays with the first frame the system has a place
	S.followers.push_back(f);
}

size_t loopCount()
{
	size_t n = 0;
	for (size_t i = 0; i < S.instances.size(); ++i) n += S.instances[i].looping ? 1 : 0;
	return n;
}

// Every frame: the bound recipe again at each running system's emitter, every "every" seconds while the system emits (a stopped
// system, e.g. damage smoke of a repaired building, plays nothing; a destroyed one is forgotten). A looping recipe gets one instance
// that follows the system from then on (updateLoops).
void followSystems()
{
	if (S.followers.empty())
		return;
	for (size_t i = 0; i < S.followers.size(); )
	{
		Follower &f = S.followers[i];
		Coord3D p;
		Bool emitting = FALSE;
		if (!RemakeFxSystemState(f.systemID, &p, &emitting))
		{
			S.followers.erase(S.followers.begin() + i);
			continue;
		}
		const Binding &b = S.bindings[f.binding];
		if (emitting && b.recipe >= 0 && S.now >= f.next)
		{
			if (p.x != 0.0f || p.y != 0.0f)		// not updated yet: no place
			{
				const float origin[3] = { p.x, p.y, p.z };
				if (S.recipes[b.recipe].loop)
				{
					if (loopCount() < kMaxLoops)
					{
						spawn(b.recipe, origin, b.scale * f.scale, b.timeScale, nullptr, false, f.systemID);
						S.followers.erase(S.followers.begin() + i);
						continue;
					}
				}
				else
				{
					spawn(b.recipe, origin, b.scale * f.scale, b.timeScale);
					f.next = S.now + b.every;
				}
			}
		}
		++i;
	}
}

// Every frame: looping instances follow their system, emit their continuous layers, forget dead particles, fade their persist layers and
// light in and out with the system; one whose system is gone ends when what it emitted has played out.
void updateLoops()
{
	for (size_t ii = 0; ii < S.instances.size(); ++ii)
	{
		Instance &I = S.instances[ii];
		if (!I.looping || I.dead)
			continue;
		const Recipe &R = S.recipes[I.recipe];
		const float dt = (float)std::max(S.now - I.lastUpdate, 0.0);
		I.lastUpdate = S.now;
		if (!I.systemGone)
		{
			Coord3D p;
			Bool emitting = FALSE;
			if (RemakeFxSystemState(I.systemID, &p, &emitting))
			{
				if (p.x != 0.0f || p.y != 0.0f)
				{
					I.origin[0] = p.x; I.origin[1] = p.y; I.origin[2] = p.z;
					if (TheTerrainLogic) I.groundZ = TheTerrainLogic->getGroundHeight(p.x, p.y);
				}
				I.emitting = emitting != FALSE;
			}
			else
			{
				I.systemGone = true;
				I.emitting = false;
			}
		}
		I.fade = std::min(std::max(I.fade + (I.emitting ? dt : -dt) / 0.5f, 0.0f), 1.0f);
		const float t = (float)(S.now - I.start) * I.timeScale;
		// particles that have played out
		size_t alive = 0;
		for (size_t pi = 0; pi < I.parts.size(); )
		{
			const Particle &q = I.parts[pi];
			if (!R.layers[q.layer].persist && t - q.t0 > q.life) { I.parts[pi] = I.parts.back(); I.parts.pop_back(); continue; }
			alive += R.layers[q.layer].persist ? 0 : 1;
			++pi;
		}
		if (I.systemGone && alive == 0 && I.fade <= 0.0f)
		{
			I.dead = true;
			continue;
		}
		Rng rng(1);
		rng.state = I.rngState;
		for (size_t li = 0; li < R.layers.size() && li < I.nextEmit.size(); ++li)
		{
			const Layer &L = R.layers[li];
			if (L.rate <= 0.0f || L.persist || L.type == LAYER_DECAL)
				continue;
			if (!I.emitting)
			{
				// nothing while the system is stopped or hidden; no burst to catch up when it emits again
				I.nextEmit[li] = std::max(I.nextEmit[li], (double)t);
				continue;
			}
			while (I.nextEmit[li] <= t)
			{
				const float t0 = (float)I.nextEmit[li];
				I.nextEmit[li] += (0.5 + rng.unit()) / L.rate;		// even spacing, +-50 %
				if (I.parts.size() >= kMaxLoopParticles)
					continue;
				I.parts.push_back(makeParticle(I, R, (int)li, 0, 1, rng, 0.0f, false, rng.unit(), t0));
			}
		}
		I.rngState = rng.state;
	}
}

// The lights of looping instances (fires), nearest to the camera of the last frame first: they take what the explosions left of the
// renderer's lights. "loop_period": the curve repeats after its first pass; "flicker": [amplitude, Hz] of a smooth random flicker.
void loopLights()
{
	static std::vector<std::pair<float, size_t> > order;
	order.clear();
	for (size_t i = 0; i < S.instances.size(); ++i)
	{
		const Instance &I = S.instances[i];
		if (!I.looping || I.dead || I.fade <= 0.0f || !S.recipes[I.recipe].hasLight)
			continue;
		const float dx = I.origin[0] - g_camEye[0], dy = I.origin[1] - g_camEye[1], dz = I.origin[2] - g_camEye[2];
		order.push_back(std::make_pair(dx * dx + dy * dy + dz * dz, i));
	}
	std::sort(order.begin(), order.end());
	for (size_t oi = 0; oi < order.size(); ++oi)
	{
		Instance &I = S.instances[order[oi].second];
		const Recipe &R = S.recipes[I.recipe];
		const float t = (float)(S.now - I.start) * I.timeScale;
		float lt = t;
		if (R.lightLoopPeriod > 0.0f && lt > R.lightLoopPeriod) lt = fmodf(lt, R.lightLoopPeriod);
		float c[3];
		R.lightCurve.eval3(lt, c, 0.0f);
		float k = I.fade;
		if (R.flickerAmp > 0.0f && R.flickerHz > 0.0f)
			k *= std::max(1.0f + R.flickerAmp * noise1(fmodf(t, 1000.0f) * R.flickerHz, I.systemID * 2654435761u), 0.0f);
		const float peak = std::max(c[0], std::max(c[1], c[2])) * k;
		if (peak <= 1e-4f)
			continue;
		VkGfx_EventLight light;
		const float s2 = I.scale * I.scale;
		for (int j = 0; j < 3; ++j)
		{
			light.pos[j] = I.origin[j] + R.lightPos[j] * I.scale;
			light.color[j] = c[j] * k * s2;
		}
		light.sceneGain = R.lightSceneGain * S.lightGain;
		light.range = std::min(std::max(sqrtf(peak * s2 * light.sceneGain / 0.02f), 40.0f), 2500.0f);
		light.spriteGain = R.lightSpriteGain / s2;
		light.spriteRadius = R.lightSpriteRadius * I.scale;
		light.spriteCap = R.lightSpriteCap;
		light.shadow = R.lightShadow;
		I.light = VkGfx_AddEventLight(light);
		if (I.light < 0)
			break;		// the renderer's list is full
	}
}

Bool hookKeepsSystem(Int binding, const char *systemTemplateName)
{
	if (binding < 0 || (size_t)binding >= S.bindings.size() || !systemTemplateName)
		return FALSE;
	const Binding &b = S.bindings[binding];
	for (size_t i = 0; i < b.keepSystems.size(); ++i)
		if (_stricmp(b.keepSystems[i].c_str(), systemTemplateName) == 0)
			return TRUE;
	return FALSE;
}

UnsignedInt hookPlay(Int binding, const Coord3D *position, const Matrix3D *transform, Real)
{
	if (binding < 0 || (size_t)binding >= S.bindings.size() || !position || !VkGfx_NativeActive())
		return 0;
	Binding &b = S.bindings[binding];
	if (b.recipe < 0)
		return (S.beamAssets.ok || loadBeamAssets()) ? b.replaces : 0;		// suppressed in favour of the beam effect
	updateClock();
	const float origin[3] = { position->x, position->y, position->z };
	const Recipe &R = S.recipes[b.recipe];
	const bool noLight = R.lightEvery > 1 && (b.plays % (unsigned)R.lightEvery) != 0;		// "light.every": a machine gun lights every n-th shot
	++b.plays;
	spawn(b.recipe, origin, b.scale, b.timeScale, transform, noLight);
	return b.replaces;
}

void ensureHooks()
{
	if (S.hooksSet)
		return;
	S.hooksSet = true;
	RemakeFxHooks &hooks = RemakeFxHooks::instance();
	hooks.lookup = &hookLookup;
	hooks.play = &hookPlay;
	hooks.keepsSystem = &hookKeepsSystem;
	hooks.beamBound = &hookBeamBound;
	hooks.beam = &hookBeam;
	hooks.scorchReplaced = &hookScorchReplaced;
	hooks.systemLookup = &hookSystemLookup;
	hooks.systemCreated = &hookSystemCreated;
}

struct Quad
{
	float depth;
	int material;		// index into the frame's material list
	VkGfx_VfxVertex v[4];
};

// what is drawn see-through this frame: quads to be sorted, their materials, and the camera they are turned to
std::vector<Quad> g_quads;
std::vector<VkGfx_VfxMaterial> g_materials;
struct { float right[3], up[3], fwd[3], eye[3]; } g_cam;

int materialIndex(const VkGfx_VfxMaterial &m)
{
	for (size_t i = 0; i < g_materials.size(); ++i)
		if (g_materials[i].kind == m.kind && memcmp(g_materials[i].tex, m.tex, sizeof(m.tex)) == 0 && g_materials[i].gridX == m.gridX)
			return (int)i;
	g_materials.push_back(m);
	return (int)g_materials.size() - 1;
}

// A sprite that lies on the ground (shock ring, dust ring, ground glow): a grid over the terrain, drawn before everything that stands on it.
void submitGroundSprite(const VkGfx_VfxMaterial &m, const VkGfx_VfxVertex &proto, const float *centre, const float *ax, const float *ay, float size, float lift, int layer = 1)
{
	static std::vector<VkGfx_VfxVertex> verts;
	static std::vector<unsigned short> idx;
	verts.clear(); idx.clear();
	const int n = std::min(std::max((int)(size / 14.0f), 2), 40);
	for (int y = 0; y <= n; ++y)
		for (int x = 0; x <= n; ++x)
		{
			const float u = (float)x / (float)n, v = (float)y / (float)n;
			const float lx = (u - 0.5f) * size, ly = (0.5f - v) * size;
			VkGfx_VfxVertex vert = proto;
			vert.pos[0] = centre[0] + ax[0] * lx + ay[0] * ly;
			vert.pos[1] = centre[1] + ax[1] * lx + ay[1] * ly;
			vert.pos[2] = (TheTerrainLogic ? TheTerrainLogic->getGroundHeight(vert.pos[0], vert.pos[1]) : centre[2]) + lift;
			vert.uv[0] = u; vert.uv[1] = v;
			if (layer == 2) { memcpy(vert.right, g_cam.right, 12); memcpy(vert.up, g_cam.up, 12); }		// distortion: its size on screen per world unit
			else { memcpy(vert.right, ax, 12); memcpy(vert.up, ay, 12); }
			verts.push_back(vert);
		}
	for (int y = 0; y < n; ++y)
		for (int x = 0; x < n; ++x)
		{
			const unsigned short a = (unsigned short)(y * (n + 1) + x), b = a + 1, c = (unsigned short)(a + n + 1), d = c + 1;
			const unsigned short quad[6] = { a, b, d, a, d, c };
			idx.insert(idx.end(), quad, quad + 6);
		}
	VkGfx_VfxSubmit(layer, m, verts.data(), (int)verts.size(), idx.data(), (int)idx.size());
}

// A distortion card standing on the ground (heat haze): horizontal axis the camera's right laid flat, vertical axis world up, its foot at
// base. The noise texture is tiled over it and scrolled upward; the shader fades its edges.
void pushHeatCard(VkGfx_VfxTexture tex, const float *base, float halfW, float height, float strength, float cell, float speed, float offset)
{
	if (!tex || strength <= 0.01f || halfW <= 0.5f || height <= 0.5f) return;
	float hx[3] = { g_cam.right[0], g_cam.right[1], 0.0f };
	const float n = sqrtf(hx[0] * hx[0] + hx[1] * hx[1]);
	if (n < 1e-4f) { hx[0] = 1.0f; hx[1] = 0.0f; } else { hx[0] /= n; hx[1] /= n; }
	const float vz[3] = { 0.0f, 0.0f, 1.0f };
	const float c[3] = { base[0], base[1], base[2] + height * 0.5f };
	VkGfx_VfxVertex q[4];
	memset(q, 0, sizeof(q));
	static const float sx[4] = { -1.0f, 1.0f, 1.0f, -1.0f }, sy[4] = { 1.0f, 1.0f, -1.0f, -1.0f };
	static const float uu[4] = { 0.0f, 1.0f, 1.0f, 0.0f }, vv[4] = { 0.0f, 0.0f, 1.0f, 1.0f };
	for (int i = 0; i < 4; ++i)
	{
		for (int k = 0; k < 3; ++k) q[i].pos[k] = c[k] + hx[k] * sx[i] * halfW + vz[k] * sy[i] * height * 0.5f;
		q[i].uv[0] = uu[i]; q[i].uv[1] = vv[i];
		q[i].frame[0] = 2.0f * halfW / cell; q[i].frame[1] = height / cell; q[i].frame[2] = speed; q[i].frame[3] = offset;
		q[i].tint[3] = strength * S.distortGain;
		q[i].params[0] = 1.0f; q[i].params[1] = 6.0f; q[i].params[3] = -1.0f;
		memcpy(q[i].right, g_cam.right, 12); memcpy(q[i].up, g_cam.up, 12);
	}
	VkGfx_VfxMaterial m;
	m.kind = VKGFX_VFX_DISTORT;
	m.tex[0] = tex; m.clampUv = false;
	VkGfx_VfxSubmit(2, m, q, 4);
}

void fillQuad(Quad &q, const float *centre, const float *ax, const float *ay, float halfW, float halfH)
{
	static const float sx[4] = { -1.0f, 1.0f, 1.0f, -1.0f }, sy[4] = { 1.0f, 1.0f, -1.0f, -1.0f };
	static const float uu[4] = { 0.0f, 1.0f, 1.0f, 0.0f }, vv[4] = { 0.0f, 0.0f, 1.0f, 1.0f };
	for (int i = 0; i < 4; ++i)
	{
		for (int k = 0; k < 3; ++k)
		{
			q.v[i].pos[k] = centre[k] + ax[k] * sx[i] * halfW + ay[k] * sy[i] * halfH;
			q.v[i].right[k] = ax[k]; q.v[i].up[k] = ay[k];
		}
		q.v[i].uv[0] = uu[i]; q.v[i].uv[1] = vv[i];
	}
}


// ---- beams: the Particle Cannon ---------------------------------------------------------------------------------------------
// The strike is not a recipe of layers: it follows two laser drawables of the game (dish to orbit, orbit to target) for as long as
// the game moves them. What is drawn here is a port of the effect's reference player (assets\vfx\effects\ParticleCannon\source\
// pc_play.py, look constants from pc_look.py): the column, the contact point, sparks, vapour, dust, the scar with its cooling melt,
// the fires along it and the lights. Timing, path, widths and radii are the game's: nothing here decides them.

const float kBeamRadius = 13.0f;		// OuterBeamWidth 26
const float kScorchRadius = 31.2f;		// beam radius x ScorchMarkScalar 2.4
const float kDamageRadius = 44.2f;		// beam radius x DamageRadiusScalar 3.4
// The trench decal (decals\PC_Scar.json of the effect's second pass): half width 1.42 scorch radii (the damage radius) at full width, one
// tile of the texture every 177.2 units along the path; the round pool (PC_ScarStamp) is as wide. (First pass: 1.15 / 144.4, pool 1.3.)
const float kScarWidth = 1.42f, kScarTile = 177.216f;

float hash01(unsigned a, unsigned b, unsigned c = 0)
{
	unsigned h = a * 374761393u + b * 668265263u + c * 2246822519u + 0x9E3779B9u;
	h = (h ^ (h >> 13)) * 1274126177u;
	h ^= h >> 16;
	return (float)(h & 0xFFFFFF) * (1.0f / 16777216.0f);
}

float noise1(float x, unsigned seed)
{
	const float i = floorf(x);
	float f = x - i;
	f = f * f * (3.0f - 2.0f * f);
	const float a = hash01((unsigned)(int)i, seed, 7) * 2.0f - 1.0f, b = hash01((unsigned)((int)i + 1), seed, 7) * 2.0f - 1.0f;
	return a + (b - a) * f;
}

float smooth01(float x, float a, float b)
{
	const float t = std::min(std::max((x - a) / (b - a), 0.0f), 1.0f);
	return t * t * (3.0f - 2.0f * t);
}

float flicker(double t) { return 1.0f + 0.07f * sinf(2.0f * kPi * 13.0f * (float)fmod(t, 100.0)) + 0.05f * noise1((float)fmod(t, 1000.0) * 31.0f, 3); }

void pathAt(const BeamFx &b, double t, float *pos, float &w)
{
	const std::vector<PathPoint> &P = b.path;
	if (P.empty()) { pos[0] = b.end[0]; pos[1] = b.end[1]; pos[2] = b.end[2]; w = b.w; return; }
	if (t <= P.front().t) { memcpy(pos, P.front().p, 12); w = P.front().w; return; }
	if (t >= P.back().t)
	{
		// between the last stored point and where the beam is now
		const double span = std::max(b.lastSeen - P.back().t, 1e-4);
		const float f = b.ended >= 0.0 ? 1.0f : (float)std::min((t - P.back().t) / span, 1.0);
		for (int k = 0; k < 3; ++k) pos[k] = P.back().p[k] + (b.end[k] - P.back().p[k]) * f;
		w = P.back().w + (b.w - P.back().w) * f;
		return;
	}
	size_t lo = 0, hi = P.size() - 1;
	while (hi - lo > 1) { const size_t mid = (lo + hi) / 2; if (P[mid].t <= t) lo = mid; else hi = mid; }
	const float f = (float)((t - P[lo].t) / std::max(P[hi].t - P[lo].t, 1e-6));
	for (int k = 0; k < 3; ++k) pos[k] = P[lo].p[k] + (P[hi].p[k] - P[lo].p[k]) * f;
	w = P[lo].w + (P[hi].w - P[lo].w) * f;
}

bool loadBeamAssets()
{
	BeamAssets &A = S.beamAssets;
	if (A.tried) return A.ok;
	A.tried = true;
	static const char *const names[BEAM_TEX_COUNT] = { "PC_BeamPack", "PC_BeamGlow", "PC_Glow", "PC_Flare", "PC_Arcs", "shared_fx_shockring",
		"PC_Scar_alb", "PC_Scar_nrm", "PC_Scar_rgh", "PC_Scar_emis", "PC_CoolLUT", "PC_ScarStamp_alb", "PC_ScarStamp_nrm", "PC_ScarStamp_rgh", "PC_ScarStamp_emis" };
	bool all = true;
	for (int i = 0; i < BEAM_TEX_COUNT; ++i)
	{
		const int t = loadTexture(names[i]);
		A.tex[i] = t >= 0 ? S.textures[t].handle : 0;
		all = all && t >= 0;
	}
	A.plume = loadFlipbook("PC_Plume"); A.dust = loadFlipbook("Dust_Surge");
	{
		// the effect's second pass (2026-11-29 night) replaced PC_Fire by two looping trench fires; older packs have PC_Fire
		std::vector<char> probe;
		if (readFile(texPath("PC_TrenchFire") + ".json", probe))
		{
			A.fire = loadFlipbook("PC_TrenchFire"); A.fireB = loadFlipbook("PC_TrenchFire_B");
			A.trenchFire = A.fire >= 0;
		}
		if (A.fire < 0) A.fire = loadFlipbook("PC_Fire");
		if (A.fireB < 0) A.fireB = A.fire;
	}
	bool heatWanted = S.distortMode == 2;
	for (size_t k = 0; k < S.distort.size() && S.distortMode == 1; ++k)
		heatWanted = heatWanted || _stricmp(S.distort[k].c_str(), "ParticleCannon") == 0;
	if (heatWanted)
	{
		std::vector<char> probe;
		if (readFile(texPath("PC_HeatNoise") + ".dds", probe))
		{
			const int ht = loadTexture("PC_HeatNoise");
			A.heat = ht >= 0 ? S.textures[ht].handle : 0;
		}
	}
	A.ok = all;		// the flipbook sets are optional: without them the column, contact point and scar are still drawn
	if (!A.ok) say("the beam effect's textures are not all in the pack: beams keep their original ribbons");
	return A.ok;
}

const BeamBinding *beamBinding(const char *templateName)
{
	if (!templateName) return nullptr;
	for (size_t i = 0; i < S.beamBindings.size(); ++i)
		if (_stricmp(S.beamBindings[i].object.c_str(), templateName) == 0)
			return &S.beamBindings[i];
	return nullptr;
}

Bool hookBeamBound(const char *templateName)
{
	if (!S.loadTried) load();
	return S.enabled && !S.beamBindings.empty() && beamBinding(templateName) && VkGfx_NativeActive() && loadBeamAssets();
}

void hookBeam(UnsignedInt drawableID, const char *templateName, const Coord3D *start, const Coord3D *end, Real widthScale)
{
	const BeamBinding *binding = beamBinding(templateName);
	if (!binding || !start || !end)
		return;
	updateClock();
	BeamFx *b = nullptr;
	for (size_t i = 0; i < S.beams.size(); ++i)
		if (S.beams[i].id == drawableID && S.beams[i].ended < 0.0) b = &S.beams[i];
	if (!b)
	{
		if (S.beams.size() >= 8)
			S.beams.erase(S.beams.begin());
		S.beams.push_back(BeamFx());
		b = &S.beams.back();
		b->id = drawableID;
		b->born = S.now;
		b->strike = start->z > end->z + 50.0f;
		memcpy(b->hue, binding->hue, 12);
		b->seed = (unsigned)drawableID * 2654435761u + (++S.played);
		if (S.trace)
			say("beam %u (%s, %s) at (%.0f, %.0f, %.0f), game time %.2f", (unsigned)drawableID, templateName, b->strike ? "strike" : "uplink",
				b->strike ? end->x : start->x, b->strike ? end->y : start->y, b->strike ? end->z : start->z, S.now);
	}
	b->start[0] = start->x; b->start[1] = start->y; b->start[2] = start->z;
	b->end[0] = end->x; b->end[1] = end->y; b->end[2] = end->z;
	if (b->strike && TheTerrainLogic)
		b->end[2] = TheTerrainLogic->getGroundHeight(end->x, end->y);
	b->w = std::min(std::max((float)widthScale, 0.0f), 1.0f);
	b->widest = std::max(b->widest, b->w);
	b->lastSeen = S.now;
	if (b->strike)
	{
		// the path the beam burns, for the scar and for everything it leaves behind
		std::vector<PathPoint> &P = b->path;
		const bool first = P.empty();
		const float dx = first ? 0.0f : b->end[0] - P.back().p[0], dy = first ? 0.0f : b->end[1] - P.back().p[1];
		const float dist = sqrtf(dx * dx + dy * dy);
		if (first || dist >= 2.5f || (dist > 0.2f && S.now - P.back().t > 0.5))
		{
			PathPoint p;
			memcpy(p.p, b->end, 12);
			p.t = S.now; p.w = b->w;
			p.s = first ? 0.0f : P.back().s + dist;
			p.tan[0] = first ? 1.0f : dx / std::max(dist, 1e-3f); p.tan[1] = first ? 0.0f : dy / std::max(dist, 1e-3f);
			if (P.size() == 1) { P[0].tan[0] = p.tan[0]; P[0].tan[1] = p.tan[1]; }
			if (P.size() < 600) P.push_back(p);
		}
	}
}

// The heat haze of the Particle Cannon (the reference's "distort": around both columns, and over the trench while it is hot, rising)
void beamsDistort()
{
	const BeamAssets &A = S.beamAssets;
	if (!A.ok || !A.heat)
		return;
	const double t = S.now;
	for (size_t bi = 0; bi < S.beams.size(); ++bi)
	{
		const BeamFx &b = S.beams[bi];
		const bool alive = b.ended < 0.0;
		const unsigned off = b.seed % 97u;
		if (alive && b.w > 0.0f)
		{
			const float *base = b.strike ? b.end : b.start;
			pushHeatCard(A.heat, base, kBeamRadius * b.w * 2.6f, 300.0f, 1.3f * b.w, 40.0f, 0.55f, (float)off * 0.13f);
		}
		if (!b.strike || b.path.empty())
			continue;
		// over the trench: one card every 30 units of path that the beam crossed in the last 5 s (the melt is still hot)
		float lastS = -1e9f;
		int cards = 0;
		for (size_t i = b.path.size(); i-- > 0 && cards < 16; )
		{
			const PathPoint &pp = b.path[i];
			const float age = (float)(t - pp.t);
			if (age > 5.0f) break;
			if (age < 0.4f || fabsf(lastS - pp.s) < 30.0f) continue;
			lastS = pp.s;
			++cards;
			const float k = (1.0f - age / 5.0f) * std::max(pp.w, 0.3f);
			pushHeatCard(A.heat, pp.p, 38.0f, 90.0f, 1.0f * k, 30.0f, 0.55f, (float)(off + i) * 0.21f);
		}
	}
}

Bool hookScorchReplaced(const Coord3D *position)
{
	if (!position) return FALSE;
	for (size_t i = 0; i < S.beams.size(); ++i)
	{
		const BeamFx &b = S.beams[i];
		if (!b.strike || b.ended >= 0.0) continue;
		const float dx = position->x - b.end[0], dy = position->y - b.end[1];
		if (dx * dx + dy * dy < 60.0f * 60.0f) return TRUE;
	}
	return FALSE;
}

// lights, exposure and flash of the beams (beginScene)
void beamsBegin(float *flash, float &exposureWanted)
{
	for (size_t i = 0; i < S.beams.size(); )
	{
		BeamFx &b = S.beams[i];
		if (b.ended < 0.0 && S.now - b.lastSeen > 0.15) { b.ended = b.lastSeen; b.w = 0.0f; }
		if (b.ended >= 0.0 && S.now - b.ended > (b.strike ? 75.0 : 2.0)) { S.beams.erase(S.beams.begin() + i); continue; }
		++i;
		if (b.ended >= 0.0 || b.w <= 0.0f)
		{
			if (b.strike && b.ended >= 0.0)
			{
				// the melt goes on lighting the vapour over it for a while
				const float k = 1.0f - (float)(S.now - b.ended) / 3.0f;
				if (k > 0.0f && !b.path.empty())
				{
					VkGfx_EventLight melt;
					memcpy(melt.pos, b.path.back().p, 12); melt.pos[2] += 2.0f;
					melt.color[0] = 9.0f * k; melt.color[1] = 3.8f * k; melt.color[2] = 1.1f * k;
					melt.sceneGain = 0.0f; melt.range = 200.0f; melt.spriteGain = 1.0f; melt.spriteRadius = 40.0f;
					VkGfx_AddEventLight(melt);
				}
			}
			continue;
		}
		const float c[3] = { 0.40f * b.hue[0], 0.64f * b.hue[1], 1.0f * b.hue[2] };
		// what a white surface facing a light of one unit of the curve shows at one world unit (see loadRecipe): the review's lights are
		// 1.0e6 W (strike, gain 0.40; its fill 2.5 times that) and 1.0e6 W x 0.26 (uplink; fill 2 times)
		const float perWatt = 1.0f / (4.0f * kPi * kPi * 0.09f * 3.0f) * S.lightGain;
		if (b.strike)
		{
			const float dts = (float)(S.now - b.born);
			float L = powf(b.w, 0.8f) * flicker(S.now);
			if (dts < 0.35f) L += 1.6f * 0.45f * (1.0f - dts / 0.35f) * (1.0f - dts / 0.35f);
			VkGfx_EventLight light;
			light.pos[0] = b.end[0]; light.pos[1] = b.end[1]; light.pos[2] = b.end[2] + 14.0f;
			for (int k = 0; k < 3; ++k) light.color[k] = c[k] * L;
			light.sceneGain = 1.0e6f * 0.40f * perWatt;
			light.range = std::min(std::max(sqrtf(L * light.sceneGain / 0.02f), 60.0f), 2500.0f);
			light.spriteGain = 42.0f; light.spriteRadius = 80.0f;		// the reference's value (docs/HDR.md: the scene referred chain has the headroom for it)
			light.spriteCap = 3.0f;		// near the contact point its dust and vapour stay a few times brighter than sunlit dust (docs/HDR.md)
			light.shadow = true;
			VkGfx_AddEventLight(light);
			VkGfx_EventLight fill = light;
			fill.pos[2] = b.end[2] + 85.0f;
			fill.sceneGain *= 2.5f; fill.range = std::min(light.range * 1.6f, 2500.0f);
			fill.spriteGain = 0.0f; fill.shadow = false;
			VkGfx_AddEventLight(fill);
			// the glowing melt lights the vapour above it from below: a small warm light that trails the beam
			float mp[3], mw;
			pathAt(b, S.now - 0.9, mp, mw);
			const float mk = std::min(1.0f, dts / 0.6f);
			VkGfx_EventLight melt;
			melt.pos[0] = mp[0]; melt.pos[1] = mp[1]; melt.pos[2] = mp[2] + 2.0f;
			melt.color[0] = 9.0f * mk; melt.color[1] = 3.8f * mk; melt.color[2] = 1.1f * mk;
			melt.sceneGain = 0.0f; melt.range = 200.0f; melt.spriteGain = 1.0f; melt.spriteRadius = 40.0f;
			VkGfx_AddEventLight(melt);
			exposureWanted = std::min(exposureWanted, 1.0f - 0.5f * b.w);
			if (dts < 0.3f)
			{
				const float f = 0.22f * (1.0f - dts / 0.3f) * (1.0f - dts / 0.3f) * S.flashGain * 2.0f;
				flash[0] += f * 0.55f; flash[1] += f * 0.72f; flash[2] += f * 1.0f;
			}
		}
		else
		{
			const float L = powf(b.w, 0.8f) * flicker(S.now + 3.3);
			VkGfx_EventLight light;
			light.pos[0] = b.start[0]; light.pos[1] = b.start[1]; light.pos[2] = b.start[2] + 8.0f;
			for (int k = 0; k < 3; ++k) light.color[k] = c[k] * L;
			light.sceneGain = 1.0e6f * 0.26f * perWatt * 0.6f;		// the emitter stands in its own light: at the reference's strength the dish next to it is lit far past white
			light.range = std::min(std::max(sqrtf(L * light.sceneGain / 0.02f), 60.0f), 2500.0f);
			light.spriteGain = 9.0f; light.spriteRadius = 60.0f;
			VkGfx_AddEventLight(light);
			VkGfx_EventLight fill = light;
			fill.pos[2] = b.start[2] + 75.0f; fill.sceneGain *= 2.0f; fill.spriteGain = 0.0f;
			VkGfx_AddEventLight(fill);
			exposureWanted = std::min(exposureWanted, 1.0f - 0.2f * b.w);
		}
	}
}

// the scars: a ribbon along each strike path, following the ground, with the time the beam passed in every vertex
void beamsDecals()
{
	const BeamAssets &A = S.beamAssets;
	if (!A.ok || !TheTerrainLogic)
		return;
	static std::vector<VkGfx_VfxVertex> verts;
	static std::vector<unsigned short> idx;
	for (size_t bi = 0; bi < S.beams.size(); ++bi)
	{
		const BeamFx &b = S.beams[bi];
		if (!b.strike || b.path.empty())
			continue;
		// old scars fade out before they are forgotten
		const float fade = b.ended >= 0.0 ? 1.0f - smooth01((float)(S.now - b.ended), 60.0f, 74.0f) : 1.0f;
		verts.clear(); idx.clear();
		const float travelled = b.path.back().s + sqrtf((b.end[0] - b.path.back().p[0]) * (b.end[0] - b.path.back().p[0]) + (b.end[1] - b.path.back().p[1]) * (b.end[1] - b.path.back().p[1]));
		if (travelled < 14.0f)
		{
			// A beam that stays where it was aimed (a player who does not steer it): one round pool instead of a ribbon. It is as hot as
			// the beam left it: its age counts from the moment the beam went out.
			const float size = 2.0f * kScorchRadius * kScarWidth * std::max(b.widest, 0.3f);
			const int n = 10;
			const float left = (float)((b.ended >= 0.0 ? b.ended : S.now) - b.born);
			for (int y = 0; y <= n; ++y)
				for (int x = 0; x <= n; ++x)
				{
					const float u = (float)x / (float)n, v = (float)y / (float)n;
					VkGfx_VfxVertex vert;
					memset(&vert, 0, sizeof(vert));
					vert.pos[0] = b.end[0] + (u - 0.5f) * size; vert.pos[1] = b.end[1] + (0.5f - v) * size;
					vert.pos[2] = TheTerrainLogic->getGroundHeight(vert.pos[0], vert.pos[1]) + 0.15f;
					vert.uv[0] = u; vert.uv[1] = v;
					vert.frame[0] = left; vert.frame[1] = b.widest;
					vert.tint[0] = vert.tint[1] = vert.tint[2] = 1.0f; vert.tint[3] = fade * smooth01((float)(S.now - b.born), 0.0f, 0.4f);
					vert.params[0] = (float)(S.now - b.born) + 0.2f; vert.params[3] = -1.0f;
					vert.right[0] = 1.0f; vert.up[1] = 1.0f;
					verts.push_back(vert);
				}
			for (int y = 0; y < n; ++y)
				for (int x = 0; x < n; ++x)
				{
					const unsigned short a = (unsigned short)(y * (n + 1) + x), c = (unsigned short)(a + n + 1);
					const unsigned short quad[6] = { a, (unsigned short)(a + 1), (unsigned short)(c + 1), a, (unsigned short)(c + 1), c };
					idx.insert(idx.end(), quad, quad + 6);
				}
			VkGfx_VfxMaterial stamp;
			stamp.kind = VKGFX_VFX_SCAR;
			stamp.tex[0] = A.tex[BEAM_STAMP_ALB]; stamp.tex[1] = A.tex[BEAM_STAMP_NRM]; stamp.tex[2] = A.tex[BEAM_STAMP_RGH]; stamp.tex[3] = A.tex[BEAM_STAMP_EMIS]; stamp.tex[4] = A.tex[BEAM_COOL_LUT];
			VkGfx_VfxSubmit(0, stamp, verts.data(), (int)verts.size(), idx.data(), (int)idx.size());
			continue;
		}
		const int across = 6;
		const size_t n = b.path.size() + (b.ended < 0.0 ? 1 : 0);
		for (size_t i = 0; i < n; ++i)
		{
			PathPoint p;
			if (i < b.path.size()) p = b.path[i];
			else
			{
				// the head: where the beam is now
				p = b.path.back();
				const float dx = b.end[0] - p.p[0], dy = b.end[1] - p.p[1];
				const float d = sqrtf(dx * dx + dy * dy);
				if (d < 0.3f) break;
				p.s += d; p.p[0] = b.end[0]; p.p[1] = b.end[1]; p.t = S.now; p.w = b.w;
				p.tan[0] = dx / d; p.tan[1] = dy / d;
			}
			const float lat[2] = { -p.tan[1], p.tan[0] };
			const float half = kScorchRadius * std::max(p.w, 0.14f) * kScarWidth;
			for (int j = 0; j <= across; ++j)
			{
				const float v = (float)j / (float)across;
				const float off = (v - 0.5f) * 2.0f * half;
				VkGfx_VfxVertex vert;
				memset(&vert, 0, sizeof(vert));
				vert.pos[0] = p.p[0] + lat[0] * off; vert.pos[1] = p.p[1] + lat[1] * off;
				vert.pos[2] = TheTerrainLogic->getGroundHeight(vert.pos[0], vert.pos[1]) + 0.15f;
				vert.uv[0] = p.s / kScarTile; vert.uv[1] = v;
				vert.frame[0] = (float)(p.t - b.born); vert.frame[1] = p.w;
				vert.tint[0] = vert.tint[1] = vert.tint[2] = 1.0f; vert.tint[3] = fade;
				vert.params[0] = (float)(S.now - b.born); vert.params[3] = -1.0f;
				vert.right[0] = p.tan[0]; vert.right[1] = p.tan[1];
				vert.up[0] = -lat[0]; vert.up[1] = -lat[1];
				verts.push_back(vert);
			}
		}
		const size_t rows = verts.size() / (across + 1);
		for (size_t i = 0; i + 1 < rows; ++i)
			for (int j = 0; j < across; ++j)
			{
				const unsigned short a = (unsigned short)(i * (across + 1) + j), c = (unsigned short)(a + across + 1);
				const unsigned short quad[6] = { a, (unsigned short)(a + 1), (unsigned short)(c + 1), a, (unsigned short)(c + 1), c };
				idx.insert(idx.end(), quad, quad + 6);
			}
		if (idx.empty())
			continue;
		VkGfx_VfxMaterial m;
		m.kind = VKGFX_VFX_SCAR;
		m.tex[0] = A.tex[BEAM_SCAR_ALB]; m.tex[1] = A.tex[BEAM_SCAR_NRM]; m.tex[2] = A.tex[BEAM_SCAR_RGH]; m.tex[3] = A.tex[BEAM_SCAR_EMIS]; m.tex[4] = A.tex[BEAM_COOL_LUT];
		m.clampUv = false;
		VkGfx_VfxSubmit(0, m, verts.data(), (int)verts.size(), idx.data(), (int)idx.size());
	}
}

void pushSprite(VkGfx_VfxTexture tex, int grid, int cell, const float *pos, float size, const float *colour, float intensity, float soft, float camOffset, float angle = 0.0f, float aspect = 1.0f)
{
	if (intensity <= 1e-4f || size <= 0.01f) return;
	Quad q;
	memset(&q, 0, sizeof(q));
	q.depth = (pos[0] - g_cam.eye[0]) * g_cam.fwd[0] + (pos[1] - g_cam.eye[1]) * g_cam.fwd[1] + (pos[2] - g_cam.eye[2]) * g_cam.fwd[2] - 1.0f;
	const float ca = cosf(angle), sa = sinf(angle);
	float ax[3], ay[3], c[3];
	for (int k = 0; k < 3; ++k)
	{
		ax[k] = g_cam.right[k] * ca + g_cam.up[k] * sa; ay[k] = -g_cam.right[k] * sa + g_cam.up[k] * ca;
		c[k] = pos[k] - g_cam.fwd[k] * camOffset;
	}
	fillQuad(q, c, ax, ay, size * 0.5f * aspect, size * 0.5f);
	VkGfx_VfxMaterial m;
	m.kind = VKGFX_VFX_SPRITE_ADD;
	m.tex[0] = tex; m.gridX = m.gridY = (float)grid;
	for (int i = 0; i < 4; ++i)
	{
		VkGfx_VfxVertex &v = q.v[i];
		v.frame[0] = (float)cell;
		v.tint[0] = colour[0]; v.tint[1] = colour[1]; v.tint[2] = colour[2]; v.tint[3] = 1.0f;
		v.params[0] = intensity; v.params[1] = soft; v.params[3] = -1.0f;
	}
	q.material = materialIndex(m);
	g_quads.push_back(q);
}

void pushGroundAdd(VkGfx_VfxTexture tex, int grid, int cell, const float *pos, float size, const float *colour, float intensity, float angle = 0.0f)
{
	if (intensity <= 1e-4f || size <= 0.01f) return;
	VkGfx_VfxMaterial m;
	m.kind = VKGFX_VFX_SPRITE_ADD;
	m.tex[0] = tex; m.gridX = m.gridY = (float)grid;
	VkGfx_VfxVertex proto;
	memset(&proto, 0, sizeof(proto));
	proto.frame[0] = (float)cell;
	proto.tint[0] = colour[0]; proto.tint[1] = colour[1]; proto.tint[2] = colour[2]; proto.tint[3] = 1.0f;
	proto.params[0] = intensity; proto.params[3] = -1.0f;
	const float ax[3] = { cosf(angle), sinf(angle), 0.0f }, ay[3] = { -sinf(angle), cosf(angle), 0.0f };
	submitGroundSprite(m, proto, pos, ax, ay, size, 0.4f);
}

void pushFlipbook(int flipbook, const float *pos, float size, float alpha, float age, bool loopFrame, float frame, float anchorY, const float *tint, float emissive, bool flip, float soft, float camOffset, float sortBias = 0.0f)
{
	if (flipbook < 0 || alpha <= 0.003f || size <= 0.01f) return;
	const Flipbook &fb = S.flipbooks[flipbook];
	Quad q;
	memset(&q, 0, sizeof(q));
	q.depth = (pos[0] - g_cam.eye[0]) * g_cam.fwd[0] + (pos[1] - g_cam.eye[1]) * g_cam.fwd[1] + (pos[2] - g_cam.eye[2]) * g_cam.fwd[2] - sortBias;
	float fa, fbn, ff;
	if (loopFrame)
	{
		const float f = fmodf(frame, (float)std::max(fb.frames - 1, 1));
		fa = floorf(f); fbn = (float)(((int)fa + 1) % std::max(fb.frames - 1, 1)); ff = f - fa;
	}
	else
		fb.frameAt(age, fa, fbn, ff);
	float c[3];
	for (int k = 0; k < 3; ++k) c[k] = pos[k] - g_cam.fwd[k] * camOffset + g_cam.up[k] * (anchorY * size);
	fillQuad(q, c, g_cam.right, g_cam.up, size * 0.5f, size * 0.5f);
	for (int i = 0; i < 4; ++i)
	{
		VkGfx_VfxVertex &v = q.v[i];
		v.frame[0] = fa; v.frame[1] = fbn; v.frame[2] = ff; v.frame[3] = flip ? 1.0f : 0.0f;
		v.tint[0] = tint[0]; v.tint[1] = tint[1]; v.tint[2] = tint[2]; v.tint[3] = alpha;
		v.params[0] = emissive; v.params[1] = soft; v.params[3] = -1.0f;
	}
	q.material = materialIndex(fb.material);
	g_quads.push_back(q);
}

// the column: a card around the axis, wide enough for the glow; the shader does the rest
void pushColumn(const BeamFx &b, const float *base, float w, float flow, float zLo, float zHi, float gain, bool glowOnly)
{
	const BeamAssets &A = S.beamAssets;
	const float t = (float)fmod(S.now, 600.0);
	const float R = kBeamRadius * w * (1.0f + 0.035f * sinf(2.0f * kPi * 7.0f * t + base[0]) + 0.02f * noise1(t * 17.0f, 7));
	const float card = kBeamRadius * 5.2f * powf(std::max(w, 0.2f), 0.6f);
	// horizontal direction across the view
	float side[3] = { g_cam.fwd[1], -g_cam.fwd[0], 0.0f };
	const float len = sqrtf(side[0] * side[0] + side[1] * side[1]);
	if (len < 1e-4f) return;
	side[0] /= len; side[1] /= len;
	const float half = card * 1.3f;
	Quad q;
	memset(&q, 0, sizeof(q));
	q.depth = (base[0] - g_cam.eye[0]) * g_cam.fwd[0] + (base[1] - g_cam.eye[1]) * g_cam.fwd[1] + (base[2] - g_cam.eye[2]) * g_cam.fwd[2];
	const float bottom = zLo - 6.0f, top = std::min(zHi + 8.0f, base[2] + 510.0f);
	const float corner[4][2] = { { -half, top }, { half, top }, { half, bottom }, { -half, bottom } };
	for (int i = 0; i < 4; ++i)
	{
		VkGfx_VfxVertex &v = q.v[i];
		v.pos[0] = base[0] + side[0] * corner[i][0]; v.pos[1] = base[1] + side[1] * corner[i][0]; v.pos[2] = corner[i][1];
		v.frame[0] = base[0]; v.frame[1] = base[1]; v.frame[2] = base[2]; v.frame[3] = std::max(R, 0.05f);
		v.tint[0] = w; v.tint[1] = flow; v.tint[2] = zLo; v.tint[3] = zHi;
		v.params[0] = gain; v.params[1] = glowOnly ? 1.0f : 0.0f; v.params[2] = card; v.params[3] = t;
		memcpy(v.right, b.hue, 12);
	}
	VkGfx_VfxMaterial m;
	m.kind = VKGFX_VFX_BEAM;
	m.tex[0] = A.tex[BEAM_PACK]; m.tex[1] = A.tex[BEAM_GLOW];
	m.clampUv = false;
	q.material = materialIndex(m);
	g_quads.push_back(q);
}

void beamsDraw()
{
	const BeamAssets &A = S.beamAssets;
	if (!A.ok)
		return;
	const double t = S.now;
	static const float kContact[3] = { 0.55f, 0.75f, 1.0f }, kDisc[3] = { 0.85f, 0.92f, 1.0f }, kRing[3] = { 0.7f, 0.82f, 1.0f }, kArc[3] = { 0.45f, 0.66f, 1.0f };
	for (size_t bi = 0; bi < S.beams.size(); ++bi)
	{
		const BeamFx &b = S.beams[bi];
		const bool alive = b.ended < 0.0;
		const double tEnd = alive ? t : b.ended;
		const float fl = flicker(t);
		const unsigned slot = (unsigned)(t / 0.0667);
		if (!b.strike)
		{
			// dish to orbit: the column flows up; a flare on the emitter
			if (alive && b.w > 0.0f)
			{
				pushColumn(b, b.start, b.w, -1.0f, b.start[2], b.start[2] + 500.0f, 1.0f, false);
				const float colour[3] = { 0.40f * b.hue[0], 0.64f * b.hue[1], 1.0f * b.hue[2] };
				pushSprite(A.tex[BEAM_FLARE], 1, 0, b.start, 46.0f, colour, 26.0f * sqrtf(std::max(b.w, 0.3f)) * fl, 4.0f, 3.0f);
				for (unsigned i = 0; i < 2; ++i)
				{
					if (hash01(slot, i, 81 + b.seed) > 0.5f + 0.5f * b.w) continue;
					const float az = hash01(slot, i, 82) * 2.0f * kPi, z = b.start[2] + 8.0f + 142.0f * powf(hash01(slot, i, 83), 1.3f);
					const float rr = kBeamRadius * b.w * (0.75f + 0.35f * hash01(slot, i, 84));
					const float c[3] = { b.start[0] + cosf(az) * rr, b.start[1] + sinf(az) * rr, z };
					pushSprite(A.tex[BEAM_ARCS], 4, (int)(hash01(slot, i, 85) * 16.0f) & 15, c, 16.0f + 18.0f * hash01(slot, i, 86), kArc, 3.6f * (0.45f + 0.55f * hash01(slot, i, 87)) * (0.5f + 0.5f * b.w), 3.0f, 1.0f,
						(hash01(slot, i, 88) - 0.5f) * 0.7f + (hash01(slot, i, 89) > 0.5f ? kPi : 0.0f));
				}
			}
			else if (!alive && t - b.ended < 1.3)
			{
				const float k = 1.0f - (float)(t - b.ended) / 1.3f;
				pushColumn(b, b.start, 0.35f, -1.0f, b.start[2], b.start[2] + 500.0f, 0.35f * k * k, true);
			}
			continue;
		}

		const float wS = alive ? b.w : 0.0f;
		const float dts = (float)(t - b.born);
		float ign_unused = 0.0f;
		const float *sp = b.end;
		// ---- on the ground: white-hot disc, wash, pressure pulses, arcs crawling outward
		if (alive && (wS > 0.0f || dts < 0.5f))
		{
			float ign = 1.0f;
			if (dts < 0.5f) ign = dts < 0.03f ? 3.5f * dts / 0.03f : dts < 0.12f ? 3.5f + (2.2f - 3.5f) * (dts - 0.03f) / 0.09f : 2.2f + (1.0f - 2.2f) * (dts - 0.12f) / 0.38f;
			const float r = kBeamRadius * std::max(wS, 0.12f);
			pushGroundAdd(A.tex[BEAM_GLOWSPRITE], 1, 0, sp, r * 2.6f * (1.0f + 0.3f * (ign - 1.0f)), kDisc, 46.0f * fl * sqrtf(std::max(wS, 0.25f)));
			pushGroundAdd(A.tex[BEAM_GLOWSPRITE], 1, 0, sp, r * 2.6f * 3.2f, kContact, 0.15f * fl * std::max(wS, 0.2f));
			for (unsigned i = 0; i < 3 && wS > 0.05f; ++i)
			{
				if (hash01(slot, i, 41 + b.seed) > 0.55f + 0.45f * wS) continue;
				const float az = hash01(slot, i, 42) * 2.0f * kPi;
				const float ln = (14.0f + 17.0f * hash01(slot, i, 43)) * (0.4f + 0.6f * wS);
				const float r0 = kBeamRadius * wS * 0.7f;
				const float c[3] = { sp[0] + cosf(az) * (r0 + ln * 0.43f), sp[1] + sinf(az) * (r0 + ln * 0.43f), sp[2] };
				pushGroundAdd(A.tex[BEAM_ARCS], 4, (int)(hash01(slot, i, 44) * 16.0f) & 15, c, ln / 0.86f, kArc, 3.6f * (0.5f + 0.5f * hash01(slot, i, 45)), az - kPi * 0.5f);
			}
		}
		// pressure pulses at the cadence of the game's ground hits (every 0.6 s); each reaches the damage radius
		{
			const int kNow = (int)floorf((float)(tEnd - b.born) / 0.6f);
			for (int k = std::max(0, kNow - 1); k <= kNow; ++k)
			{
				const double tp = b.born + k * 0.6;
				const float ag = (float)(t - tp), dur = k > 0 ? 0.55f : 0.7f;
				if (ag < 0.0f || ag >= dur) continue;
				float pp[3], wp;
				pathAt(b, tp + 0.3, pp, wp);
				wp = std::max(wp, 0.25f);
				pathAt(b, tp, pp, ign_unused);
				const float un = ag / dur;
				pushGroundAdd(A.tex[BEAM_RING], 1, 0, pp, 2.0f * kDamageRadius * wp * (0.25f + 0.95f * powf(un, 0.6f)) * (k == 0 ? 1.6f : 1.0f), kRing, 1.6f * powf(1.0f - un, 1.5f) * (k == 0 ? 2.5f : 1.0f));
			}
		}
		// ---- vapour: a burst of vaporised ground every quarter second, left behind as the beam moves
		static const float kPlumeTint[3] = { 2.6f, 2.5f, 2.4f }, kDustTint[3] = { 1.35f, 1.28f, 1.18f }, kSteamTint[3] = { 3.6f, 3.55f, 3.5f }, kFireTint[3] = { 1.6f, 1.5f, 1.45f };
		if (A.plume >= 0)
		{
			const int k1 = (int)floorf((float)(tEnd - b.born) / 0.25f);
			for (int k = std::max(0, k1 - 8); k <= k1; ++k)
			{
				const double ts = b.born + k * 0.25;
				const float age = (float)(t - ts);
				if (age < 0.0f || age > 1.7f) continue;
				float pp[3], w;
				pathAt(b, ts + 0.1, pp, w);
				if (w < 0.08f && k > 1) continue;
				pathAt(b, ts, pp, ign_unused);
				const float un = age / 1.7f;
				const float size = 106.7f * (0.55f + 0.45f * w) * (0.85f + 0.3f * hash01(k, 53, b.seed)) * (1.0f + 0.35f * un) * (k == 0 ? 1.35f : 1.0f);
				const float pos[3] = { pp[0] + (hash01(k, 51, b.seed) - 0.5f) * 8.0f * w + 2.0f * age, pp[1] + (hash01(k, 52, b.seed) - 0.5f) * 8.0f * w + 1.0f * age, pp[2] + 6.0f * age };
				const float alpha = un < 0.05f ? 0.22f * un / 0.05f : un < 0.16f ? 0.22f + 0.23f * (un - 0.05f) / 0.11f : un < 0.32f ? 0.45f + 0.40f * (un - 0.16f) / 0.16f : un < 0.55f ? 0.85f - 0.15f * (un - 0.32f) / 0.23f : 0.7f * (1.0f - (un - 0.55f) / 0.45f);
				pushFlipbook(A.plume, pos, size, alpha, age * (0.9f + 0.2f * hash01(k, 54, b.seed)), false, 0.0f, 0.37f, kPlumeTint, 0.5f, hash01(k, 55, b.seed) > 0.5f, 10.0f, 3.0f);
			}
		}
		// ---- dust pushed outward by the pressure, and wisps rising from the trench while it is hot
		if (A.dust >= 0)
		{
			const int k1 = (int)floorf((float)(tEnd - b.born) / 0.3f);
			for (int k = std::max(0, k1 - 10); k <= k1; ++k)
				for (int j = 0; j < (k > 0 ? 3 : 9); ++j)
				{
					const double ts = b.born + k * 0.3 + (k == 0 ? 0.0 : hash01(k, j, 61 + b.seed) * 0.3);
					const float age = (float)(t - ts);
					if (age < 0.0f || age > 2.6f || ts > tEnd) continue;
					float pp[3], w;
					pathAt(b, ts + 0.15, pp, w);
					w = std::max(w, 0.12f);
					pathAt(b, ts, pp, ign_unused);
					const float az = hash01(k, j, 62 + b.seed) * 2.0f * kPi, un = age / 2.6f;
					const float spd = 26.0f * (0.7f + 0.6f * hash01(k, j, 63)) * (k == 0 ? 1.7f : 1.0f);
					const float r = kBeamRadius * w * 1.1f + spd * (1.0f - expf(-2.2f * age)) / 2.2f;
					const float pos[3] = { pp[0] + cosf(az) * r, pp[1] + sinf(az) * r, pp[2] + 7.0f };
					const float size = (un < 0.3f ? 22.0f + 24.0f * un / 0.3f : 46.0f + 18.0f * (un - 0.3f) / 0.7f) * (0.6f + 0.4f * w) * (k == 0 ? 1.25f : 1.0f);
					const float alpha = (un < 0.06f ? 0.36f * un / 0.06f : un < 0.5f ? 0.36f - 0.12f * (un - 0.06f) / 0.44f : 0.24f * (1.0f - (un - 0.5f) / 0.5f)) * (0.6f + 0.4f * w);
					pushFlipbook(A.dust, pos, size, alpha, 1.6f + age * 0.9f, false, 0.0f, 0.0f, kDustTint, 0.0f, hash01(k, j, 64) > 0.5f, 8.0f, 5.0f);
				}
			if (b.path.size() >= 2 && t > b.born + 0.5)
			{
				const int k1 = (int)floor(t / 0.11);
				for (int k = k1 - 36; k <= k1; ++k)
				{
					const double ts = k * 0.11;
					const float age = (float)(t - ts);
					if (age < 0.0f || age > 3.8f || ts < b.born + 0.5) continue;
					// a point of the trench that was still hot when the wisp was born
					const double hi = std::min(ts - 0.4, tEnd), lo = std::max(b.born, ts - 13.0);
					if (hi <= lo) continue;
					const double tp = lo + (hi - lo) * powf(hash01((unsigned)k, 111, b.seed), 0.7f);
					const float heat = 1.0f - (float)(ts - tp) / 13.0f;
					float pp[3], w;
					pathAt(b, tp, pp, w);
					if (w < 0.2f) continue;
					const float un = age / 3.8f;
					const float jx = (hash01((unsigned)k, 112, b.seed) - 0.5f) * 16.0f * w, jy = (hash01((unsigned)k, 115, b.seed) - 0.5f) * 16.0f * w;
					const float pos[3] = { pp[0] + jx + 2.6f * age, pp[1] + jy + 1.2f * age, pp[2] + 3.0f + 8.5f * age };
					const float size = (un < 0.3f ? 20.0f + 24.0f * un / 0.3f : 44.0f + 32.0f * (un - 0.3f) / 0.7f) * (0.8f + 0.4f * hash01((unsigned)k, 113, b.seed));
					const float alpha = (un < 0.10f ? 0.50f * un / 0.10f : un < 0.5f ? 0.50f - 0.16f * (un - 0.1f) / 0.4f : 0.34f * (1.0f - (un - 0.5f) / 0.5f)) * (0.35f + 0.65f * heat) * w;
					pushFlipbook(A.dust, pos, size, alpha, 1.2f + age * 0.7f, false, 0.0f, 0.0f, kSteamTint, 0.0f, hash01((unsigned)k, 114, b.seed) > 0.5f, 8.0f, 3.0f);
				}
			}
		}
		// ---- fires along the path, about as long as the ground stays dangerous, then they smoulder
		if (A.fire >= 0 && b.path.size() >= 2)
		{
			const Flipbook &fb = S.flipbooks[A.fire];
			const float spacing = A.trenchFire ? 8.5f : 12.0f;
			const int count = (int)(b.path.back().s / spacing);
			size_t j = 0;
			for (int i = 0; i < count; ++i)
			{
				const float s = ((float)i + 0.2f + 0.6f * hash01(i, 31, b.seed)) * spacing;
				while (j + 1 < b.path.size() && b.path[j].s < s) ++j;
				const PathPoint &p = b.path[j];
				if (p.w < 0.35f) continue;
				const double t0 = p.t + 0.15 + 0.45 * hash01(i, 34, b.seed);
				const float life = 3.4f + 1.2f * hash01(i, 35, b.seed), size = 26.0f + 14.0f * hash01(i, 36, b.seed);
				const float age = (float)(t - t0);
				if (age < 0.0f || age > life + 9.0f) continue;
				const float off = (2.0f + 6.0f * hash01(i, 32, b.seed)) * (hash01(i, 33, b.seed) > 0.5f ? 1.0f : -1.0f) * p.w;
				const float pos[3] = { p.p[0] - p.tan[1] * off, p.p[1] + p.tan[0] * off, p.p[2] };
				const float un = std::min(age / life, 1.0f);
				const float alpha = smooth01(age, 0.0f, 0.5f) * (1.0f - 0.4f * smooth01(un, 0.75f, 1.0f)) * (1.0f - smooth01(age, life, life + 9.0f));
				pushFlipbook((i & 1) ? A.fireB : A.fire, pos, size * (0.8f + 0.2f * smooth01(age, 0.0f, 1.5f)), alpha, 0.0f, true, age * 30.0f + hash01(i, 71, b.seed) * (float)fb.frames, 0.33f, kFireTint,
					7.0f * (1.0f - smooth01(un, 0.55f, 1.0f)), hash01(i, 72, b.seed) > 0.5f, 6.0f, 2.0f);
			}
		}
		// ---- the column, its flare and glow at the contact point, arcs on its surface, sparks
		if (alive && wS > 0.0f)
		{
			pushColumn(b, sp, std::max(wS, dts < 0.5f ? 0.10f : 0.0f), 1.0f, sp[2], sp[2] + 500.0f, 1.0f, false);
			float ign = 1.0f;
			if (dts < 0.5f) ign = dts < 0.03f ? 3.5f * dts / 0.03f : dts < 0.12f ? 3.5f + (2.2f - 3.5f) * (dts - 0.03f) / 0.09f : 2.2f + (1.0f - 2.2f) * (dts - 0.12f) / 0.38f;
			const float r = kBeamRadius * std::max(wS, 0.15f);
			const float colour[3] = { kContact[0] * b.hue[0], kContact[1] * b.hue[1], kContact[2] * b.hue[2] };
			const float p1[3] = { sp[0], sp[1], sp[2] + 3.0f }, p2[3] = { sp[0], sp[1], sp[2] + 6.0f };
			pushSprite(A.tex[BEAM_FLARE], 1, 0, p1, r * 8.5f * (0.7f + 0.5f * ign), colour, 30.0f * fl * powf(std::max(wS, 0.2f), 0.6f) * ign, 6.0f, 4.0f);
			pushSprite(A.tex[BEAM_GLOWSPRITE], 1, 0, p2, r * 6.5f, colour, 0.8f * fl * std::max(wS, 0.15f) * (0.6f + 0.4f * ign), 10.0f, 4.0f);
			for (unsigned i = 0; i < 3 && wS > 0.05f; ++i)
			{
				if (hash01(slot, i, 80 + b.seed) > 0.5f + 0.5f * wS) continue;
				const float az = hash01(slot, i, 81) * 2.0f * kPi, z = sp[2] + 8.0f + 142.0f * powf(hash01(slot, i, 82), 1.3f);
				const float rr = kBeamRadius * wS * (0.75f + 0.35f * hash01(slot, i, 84));
				const float c[3] = { sp[0] + cosf(az) * rr, sp[1] + sinf(az) * rr, z };
				pushSprite(A.tex[BEAM_ARCS], 4, (int)(hash01(slot, i, 85) * 16.0f) & 15, c, 16.0f + 18.0f * hash01(slot, i, 83), kArc, 3.6f * (0.45f + 0.55f * hash01(slot, i, 86)) * (0.5f + 0.5f * wS), 3.0f, 1.0f,
					(hash01(slot, i, 87) - 0.5f) * 0.7f + (hash01(slot, i, 88) > 0.5f ? kPi : 0.0f));
			}
		}
		else if (!alive && t - b.ended < 1.3)
		{
			const float k = 1.0f - (float)(t - b.ended) / 1.3f;
			pushColumn(b, sp, 0.35f, 1.0f, sp[2], sp[2] + 500.0f, 0.35f * k * k, true);
		}
		// sparks and molten ejecta: short streaks along their flight
		{
			const double tLo = std::max(b.born, t - 2.0), tHi = tEnd;
			const int k0 = (int)floor((tLo - b.born) * 260.0), k1 = (int)floor((tHi - b.born) * 260.0);
			for (int k = k0; k <= k1; ++k)
			{
				const double ts = b.born + k / 260.0;
				float pp[3], w;
				pathAt(b, ts, pp, w);
				const float since = (float)(ts - b.born);
				const float burst = 1.0f + 2.5f * std::max(0.0f, 1.0f - since / 0.5f);
				if (hash01(k, 11, b.seed) > std::min(1.0f, (0.25f + 0.75f * w) * burst)) continue;
				const bool ejecta = hash01(k, 17, b.seed) < 0.14f;
				float life = 0.45f + 0.8f * powf(hash01(k, 12, b.seed), 1.5f);
				if (ejecta) life *= 1.6f;
				const float age = (float)(t - ts);
				if (age < 0.0f || age > life) continue;
				const float az = hash01(k, 13, b.seed) * 2.0f * kPi, el = 0.35f + 1.10f * hash01(k, 14, b.seed);
				const float spd = (28.0f + 67.0f * powf(hash01(k, 15, b.seed), 1.6f)) * (0.6f + 0.4f * w) * (burst > 1.5f ? 1.5f : 1.0f);
				const float r0 = kBeamRadius * w * 0.5f * hash01(k, 16, b.seed);
				const float v0[3] = { cosf(az) * cosf(el) * spd, sinf(az) * cosf(el) * spd, sinf(el) * spd };
				auto at = [&](float ag, float *out)
				{
					const float e = (1.0f - expf(-0.9f * ag)) / 0.9f;
					out[0] = pp[0] + cosf(az) * r0 + v0[0] * e; out[1] = pp[1] + sinf(az) * r0 + v0[1] * e;
					out[2] = pp[2] + 1.0f + v0[2] * e - 0.5f * 75.0f * ag * ag * 0.8f;
					if (out[2] < pp[2] + 0.3f) out[2] = pp[2] + 0.3f + fabsf(out[2] - pp[2] - 0.3f) * 0.25f;		// one soft bounce
				};
				float pa[3], pb[3];
				at(age, pa); at(std::max(age - 0.06f, 0.0f), pb);
				// a streak from where it was to where it is, as wide as a spark
				float d[3] = { pa[0] - pb[0], pa[1] - pb[1], pa[2] - pb[2] };
				const float dr = d[0] * g_cam.right[0] + d[1] * g_cam.right[1] + d[2] * g_cam.right[2], du = d[0] * g_cam.up[0] + d[1] * g_cam.up[1] + d[2] * g_cam.up[2];
				const float len = sqrtf(dr * dr + du * du);
				const float u = age / life;
				const float hot[3] = { 36.0f, 30.0f, 20.0f }, cool[3] = { 9.0f, 2.2f, 0.25f };
				const float mixc = u < 0.3f ? 0.0f : (u < 0.65f ? 0.55f : 1.0f);
				const float colour[3] = { hot[0] + (cool[0] - hot[0]) * mixc, hot[1] + (cool[1] - hot[1]) * mixc, hot[2] + (cool[2] - hot[2]) * mixc };
				const float mid[3] = { (pa[0] + pb[0]) * 0.5f, (pa[1] + pb[1]) * 0.5f, (pa[2] + pb[2]) * 0.5f };
				const float width = ejecta ? 1.5f : 0.7f;
				pushSprite(A.tex[BEAM_GLOWSPRITE], 1, 0, mid, width, colour, 0.5f * powf(1.0f - u, 0.6f), 1.0f, 0.5f, atan2f(du, dr) - kPi * 0.5f);
				// (the quad is turned along the flight; its length is set below)
				Quad &q = g_quads.back();
				const float stretch = (len + width) / width;
				float c[3] = { 0.0f, 0.0f, 0.0f };
				for (int i = 0; i < 4; ++i) for (int kk = 0; kk < 3; ++kk) c[kk] += q.v[i].pos[kk] * 0.25f;
				for (int i = 0; i < 4; ++i)
				{
					// along the quad's up axis
					float along = 0.0f;
					for (int kk = 0; kk < 3; ++kk) along += (q.v[i].pos[kk] - c[kk]) * q.v[i].up[kk];
					for (int kk = 0; kk < 3; ++kk) q.v[i].pos[kk] += q.v[i].up[kk] * along * (stretch - 1.0f);
				}
			}
		}
	}
}

// ---- ground cards of remade structures ------------------------------------------------------------------------------------------
// The ruins and holes of remade GLA buildings (assets\remake\GLAHoleRubble) carry alpha blended ground cards (soot, debris spray, ash)
// a little above the model's origin, as the 2003 scorch planes. Flat, they float or sink on sloped ground. Each card triangle is cut
// into small triangles laid on the terrain (getGroundHeight, as the effect decals) and drawn with the decal shader from the model's own
// texture set (Art\Textures\<set>_alb / _nrm / _orm, at most 2048 wide); the card meshes are hidden while that is drawn.

struct GroundCards
{
	RenderObjClass *robj = nullptr;			// one reference held
	bool scanned = false, hidden = false, laid = false;
	Matrix3D at;							// the object's transform the triangles were laid for
	std::vector<RenderObjClass *> cards;	// the card meshes of every level (references held)
	struct Batch { int set = -1; std::vector<VkGfx_VfxVertex> vertices; std::vector<unsigned short> indices; };
	std::vector<Batch> batches;
	float lowest = 0.0f, highest = 0.0f;		// terrain against the flat cards: deepest point below, highest above (for the log)
};
struct GroundSet { std::string name; VkGfx_VfxMaterial material; bool ok = false; };
std::vector<GroundCards> G;
std::vector<GroundSet> GSets;
const float kGroundLift = 0.12f;		// above the terrain, as the effect decals
const float kGroundStep = 5.0f;			// longest edge of a laid triangle (the terrain has a vertex every 10 units)

int groundSet(const std::string &name)
{
	for (size_t i = 0; i < GSets.size(); ++i)
		if (GSets[i].name == name) return GSets[i].ok ? (int)i : -1;
	GroundSet gs;
	gs.name = name;
	gs.material.kind = VKGFX_VFX_DECAL;
	gs.material.modelSet = true;
	const char *suffix[3] = { "_alb", "_nrm", "_orm" };
	gs.ok = true;
	for (int i = 0; i < 3 && gs.ok; ++i)
	{
		std::vector<char> data;
		const std::string path = std::string("Art\\Textures\\") + name + suffix[i] + ".dds";
		gs.material.tex[i] = readFile(path, data) ? VkGfx_VfxCreateTextureLegacy(data.data(), data.size(), i == 0, 2048) : 0;
		if (!gs.material.tex[i])
		{
			say("ground cards: %s is missing or cannot be used; the cards of that set stay as they are", path.c_str());
			gs.ok = false;
		}
	}
	GSets.push_back(gs);
	return gs.ok ? (int)GSets.size() - 1 : -1;
}

// A blended mesh of a physically based set (remake_asset.py gives those a sort level), single textured "<set>_alb", every vertex facing
// up, flat to 1.5 units and within 3 units of the object's foot: a ground card. Returns its set ("" if it is none). Judged in the
// object's own frame (toObject: world to object), so that the ash card of a wreck lying tilted on a slope is still found.
std::string groundCardSet(RenderObjClass *model, const Matrix3D &toObject)
{
	if (!model || model->Class_ID() != RenderObjClass::CLASSID_MESH)
		return std::string();
	MeshModelClass *mdl = ((MeshClass *)model)->Peek_Model();
	if (!mdl || mdl->Get_Sort_Level() <= 0 || mdl->Get_Vertex_Count() < 3 || mdl->Get_Polygon_Count() < 1)
		return std::string();
	if (mdl->Get_Single_Shader(0).Get_Dst_Blend_Func() == ShaderClass::DSTBLEND_ZERO)
		return std::string();
	TextureClass *tex = mdl->Peek_Single_Texture(0, 0);
	if (!tex)
		return std::string();
	std::string name(tex->Get_Texture_Name().Peek_Buffer());
	const size_t dot = name.rfind('.');
	if (dot != std::string::npos) name = name.substr(0, dot);
	if (name.size() < 5 || _stricmp(name.c_str() + name.size() - 4, "_alb") != 0)
		return std::string();
	Matrix3D tm;
	Matrix3D::Multiply(toObject, model->Get_Transform(), &tm);
	const Vector3 *v = mdl->Get_Vertex_Array();
	const Vector3 *n = mdl->Get_Vertex_Normal_Array();
	float lo = 1e30f, hi = -1e30f;
	for (int i = 0; i < mdl->Get_Vertex_Count(); ++i)
	{
		Vector3 p;
		Matrix3D::Transform_Vector(tm, v[i], &p);
		lo = std::min(lo, p.Z); hi = std::max(hi, p.Z);
		if (n)
		{
			Vector3 r = tm.Rotate_Vector(n[i]);
			const float len = r.Length();
			if (len < 1e-6f || r.Z / len < 0.8f)
				return std::string();
		}
	}
	if (hi - lo > 1.5f || lo > 3.0f || hi < -3.0f)
		return std::string();
	return name.substr(0, name.size() - 4);
}

// Cuts each triangle of a card into triangles of at most kGroundStep on a side and lays their corners on the terrain.
void layGroundCard(GroundCards &gc, int set, RenderObjClass *model)
{
	MeshModelClass *mdl = ((MeshClass *)model)->Peek_Model();
	const Vector2 *uv = mdl->Get_UV_Array(0, 0);
	if (!uv || !TheTerrainLogic)
		return;
	const Matrix3D &tm = model->Get_Transform();
	const Vector3 *v = mdl->Get_Vertex_Array();
	const TriIndex *tri = mdl->Get_Polygon_Array();
	for (int t = 0; t < (int)mdl->Get_Polygon_Count(); ++t)
	{
		const int idx[3] = { (int)tri[t].I, (int)tri[t].J, (int)tri[t].K };
		Vector3 p[3];
		for (int k = 0; k < 3; ++k) Matrix3D::Transform_Vector(tm, v[idx[k]], &p[k]);
		// the card's axes on the ground: right = increasing u, up = the top of the image (decreasing v), as the decal shader reads its normal
		const Vector3 e1 = p[1] - p[0], e2 = p[2] - p[0];
		const float du1 = uv[idx[1]].X - uv[idx[0]].X, dv1 = uv[idx[1]].Y - uv[idx[0]].Y;
		const float du2 = uv[idx[2]].X - uv[idx[0]].X, dv2 = uv[idx[2]].Y - uv[idx[0]].Y;
		const float det = du1 * dv2 - du2 * dv1;
		float right[3] = { 1.0f, 0.0f, 0.0f }, up[3] = { 0.0f, 1.0f, 0.0f };
		if (fabsf(det) > 1e-12f)
		{
			const Vector3 dpdu = (e1 * dv2 - e2 * dv1) / det, dpdv = (e2 * du1 - e1 * du2) / det;
			const float lu = sqrtf(dpdu.X * dpdu.X + dpdu.Y * dpdu.Y), lv = sqrtf(dpdv.X * dpdv.X + dpdv.Y * dpdv.Y);
			if (lu > 1e-6f) { right[0] = dpdu.X / lu; right[1] = dpdu.Y / lu; }
			if (lv > 1e-6f) { up[0] = -dpdv.X / lv; up[1] = -dpdv.Y / lv; }
		}
		const float edge = std::max(std::max((p[1] - p[0]).Length(), (p[2] - p[1]).Length()), (p[0] - p[2]).Length());
		const int cuts = std::min(std::max((int)ceilf(edge / kGroundStep), 1), 32);
		const size_t count = (size_t)(cuts + 1) * (cuts + 2) / 2;
		if (gc.batches.empty() || gc.batches.back().set != set || gc.batches.back().vertices.size() + count > 65535)
		{
			gc.batches.push_back(GroundCards::Batch());
			gc.batches.back().set = set;
		}
		GroundCards::Batch &b = gc.batches.back();
		const size_t first = b.vertices.size();
		// barycentric grid: row i (0..cuts) holds cuts - i + 1 vertices
		for (int i = 0; i <= cuts; ++i)
			for (int j = 0; j <= cuts - i; ++j)
			{
				const float b1 = (float)i / (float)cuts, b2 = (float)j / (float)cuts, b0 = 1.0f - b1 - b2;
				VkGfx_VfxVertex vert;
				memset(&vert, 0, sizeof(vert));
				vert.pos[0] = p[0].X * b0 + p[1].X * b1 + p[2].X * b2;
				vert.pos[1] = p[0].Y * b0 + p[1].Y * b1 + p[2].Y * b2;
				vert.pos[2] = TheTerrainLogic->getGroundHeight(vert.pos[0], vert.pos[1]) + kGroundLift;
				const float flat = p[0].Z * b0 + p[1].Z * b1 + p[2].Z * b2;
				gc.lowest = std::min(gc.lowest, vert.pos[2] - kGroundLift - flat);
				gc.highest = std::max(gc.highest, vert.pos[2] - kGroundLift - flat);
				vert.uv[0] = uv[idx[0]].X * b0 + uv[idx[1]].X * b1 + uv[idx[2]].X * b2;
				vert.uv[1] = uv[idx[0]].Y * b0 + uv[idx[1]].Y * b1 + uv[idx[2]].Y * b2;
				vert.tint[0] = vert.tint[1] = vert.tint[2] = 1.0f; vert.tint[3] = 1.0f;
				vert.params[0] = 1.0f; vert.params[3] = -1.0f;
				memcpy(vert.right, right, 12); memcpy(vert.up, up, 12);
				b.vertices.push_back(vert);
			}
		auto at = [&](int i, int j) { return (unsigned short)(first + (size_t)(i * (cuts + 1) - i * (i - 1) / 2 + j)); };
		for (int i = 0; i < cuts; ++i)
			for (int j = 0; j < cuts - i; ++j)
			{
				const unsigned short a = at(i, j), c = at(i, j + 1), d = at(i + 1, j);
				b.indices.push_back(a); b.indices.push_back(d); b.indices.push_back(c);
				if (j + 1 < cuts - i)
				{
					const unsigned short e = at(i + 1, j + 1);
					b.indices.push_back(c); b.indices.push_back(d); b.indices.push_back(e);
				}
			}
	}
}

void releaseGroundCards(GroundCards &gc)
{
	for (size_t i = 0; i < gc.cards.size(); ++i)
	{
		if (gc.hidden) gc.cards[i]->Set_Hidden(false);
		gc.cards[i]->Release_Ref();
	}
	gc.cards.clear();
	if (gc.robj) gc.robj->Release_Ref();
	gc.robj = nullptr;
}

// Finds the cards of an adopted object (once its transforms are valid) and lays them again when the object moved (lay false: only
// finds them, so that they are hidden; a wreck in the air or sinking has nothing laid).
void scanGroundCards(GroundCards &gc, bool lay)
{
	RenderObjClass *robj = gc.robj;
	const Matrix3D now = robj->Get_Transform();
	if (gc.scanned && (!lay || (gc.laid && now == gc.at)))
		return;
	gc.at = now;
	gc.laid = lay;
	gc.batches.clear();
	gc.lowest = gc.highest = 0.0f;
	const bool first = !gc.scanned;
	gc.scanned = true;
	Matrix3D toObject;
	now.Get_Inverse(toObject);
	for (int i = 0; i < robj->Get_Num_Sub_Objects(); ++i)
	{
		RenderObjClass *model = robj->Get_Sub_Object(i);
		if (!model)
			continue;
		const std::string set = groundCardSet(model, toObject);
		const int s = set.empty() ? -1 : groundSet(set);
		if (s >= 0)
		{
			const char *name = model->Get_Name();
			if (lay && !strchr(name ? name : "", '~'))
				layGroundCard(gc, s, model);		// the full detail card; its lower levels are only hidden
			if (first)
			{
				model->Add_Ref();
				gc.cards.push_back(model);
			}
		}
		model->Release_Ref();
	}
	if (first && !gc.cards.empty())
		say("ground cards: %s at (%.0f, %.0f), %d card meshes laid on the terrain (the flat cards were %.2f above to %.2f below it)",
			robj->Get_Name(), now.Get_Translation().X, now.Get_Translation().Y, (int)gc.cards.size(), -gc.lowest, gc.highest);
}

void drawGroundCards()
{
	for (size_t i = 0; i < G.size();)
	{
		GroundCards &gc = G[i];
		// gone from the scene (the drawable changed its model or died): forget it
		if (!gc.robj || gc.robj->Peek_Scene() == nullptr || gc.robj->Num_Refs() <= 1)
		{
			releaseGroundCards(gc);
			G.erase(G.begin() + i);
			continue;
		}
		++i;
		// a wreck thrown into the air or sinking into the ground at the end of its life: its ash lies on the ground only while it does
		bool grounded = true;
		if (TheTerrainLogic)
		{
			const Vector3 o = gc.robj->Get_Transform().Get_Translation();
			const float above = o.Z - TheTerrainLogic->getGroundHeight(o.X, o.Y);
			grounded = above > -1.5f && above < 4.0f;
		}
		// Under construction (clip-plane reveal): hide adopted ground cards (dust skirts, yard pads) until ~10% built
		if (grounded && gc.robj->Get_Construct_Clip() && gc.robj->Get_Construct_MinZ() > -1e8f)
			grounded = false;
		scanGroundCards(gc, grounded);
		if (gc.cards.empty())
			continue;
		if (!grounded)
		{
			if (!gc.hidden)
			{
				for (size_t k = 0; k < gc.cards.size(); ++k) gc.cards[k]->Set_Hidden(true);
				gc.hidden = true;
			}
			continue;
		}
		if (!gc.hidden)
		{
			for (size_t k = 0; k < gc.cards.size(); ++k) gc.cards[k]->Set_Hidden(true);
			gc.hidden = true;
		}
		if (!gc.robj->Is_Really_Visible())
			continue;
		for (size_t k = 0; k < gc.batches.size(); ++k)
		{
			const GroundCards::Batch &b = gc.batches[k];
			if (!b.indices.empty())
				VkGfx_VfxSubmit(0, GSets[b.set].material, b.vertices.data(), (int)b.vertices.size(), b.indices.data(), (int)b.indices.size());
		}
	}
}

} // namespace

// ---- per frame --------------------------------------------------------------------------------------------------------------

void W3DRemakeFx::setSystemScale(UnsignedInt systemID, Real scale)
{
	for (size_t i = 0; i < S.followers.size(); ++i)
		if (S.followers[i].systemID == systemID)
			S.followers[i].scale = std::max((float)scale, 0.01f);
}

Bool W3DRemakeFx::isActive()
{
	ensureHooks();
	load();
	return S.enabled && !S.recipes.empty() && VkGfx_NativeActive();
}

Bool W3DRemakeFx::play(const char *recipeName, const Coord3D &position, Real scale)
{
	ensureHooks();
	load();
	if (!S.enabled || !recipeName || !VkGfx_NativeActive())
		return FALSE;
	const int r = loadRecipe(recipeName, nullptr);
	if (r < 0)
		return FALSE;
	updateClock();
	const float origin[3] = { position.x, position.y, position.z };
	spawn(r, origin, scale, 1.0f);
	return TRUE;
}

void W3DRemakeFx::beginScene()
{
	ensureHooks();
	if (!S.loadTried && VkGfx_NativeActive() && TheGameLogic && TheGameLogic->isInGame())
		load();		// with the first frame of a game, so that the first explosion does not wait for its textures
	updateClock();
	followSystems();
	updateLoops();
	if (S.instances.empty() && S.decals.empty() && S.beams.empty() && S.exposure == 1.0f && S.shoulder == 0.0f)
		return;

	float flash[3] = { 0.0f, 0.0f, 0.0f };
	float exposureWanted = 1.0f;
	beamsBegin(flash, exposureWanted);
	for (size_t ii = 0; ii < S.instances.size(); )
	{
		Instance &I = S.instances[ii];
		const Recipe &R = S.recipes[I.recipe];
		const float t = (float)(S.now - I.start) * I.timeScale;
		if (I.looping ? I.dead : t > R.end + 0.05f)
		{
			S.instances.erase(S.instances.begin() + ii);
			continue;
		}
		I.light = -1;
		if (I.looping)
		{
			++ii;
			continue;		// their lights after those of the explosions (below)
		}
		// decals are laid when their time comes and then belong to the ground
		for (size_t li = 0; li < R.layers.size(); ++li)
		{
			const Layer &L = R.layers[li];
			if (L.type != LAYER_DECAL || I.airborne)
				continue;
			const unsigned bit = 1u << (li & 31);
			if (t >= L.t0 && !(I.decalsLaid & bit))
			{
				I.decalsLaid |= bit;
				layDecal(I, L);
			}
		}
		if (R.hasLight && !I.noLight)
		{
			float c[3];
			R.lightCurve.eval3(t, c, 0.0f);
			const float peak = std::max(c[0], std::max(c[1], c[2]));
			if (peak > 1e-4f)
			{
				VkGfx_EventLight light;
				float lp[3] = { R.lightPos[0], R.lightPos[1], R.lightPos[2] };
				if (R.lightPosCurve.given()) R.lightPosCurve.eval3(t, lp, 0.0f);
				const float s2 = I.scale * I.scale;
				for (int k = 0; k < 3; ++k)
				{
					light.pos[k] = I.origin[k] + lp[k] * I.scale;
					light.color[k] = c[k] * s2;
				}
				light.sceneGain = R.lightSceneGain * S.lightGain;
				// as far as it adds a fiftieth of sunlight
				light.range = std::min(std::max(sqrtf(peak * s2 * light.sceneGain / 0.02f), 40.0f), 2500.0f);
				light.spriteGain = R.lightSpriteGain / s2;		// on particles the falloff radius carries the scale
				light.spriteRadius = R.lightSpriteRadius * I.scale;
				light.spriteCap = R.lightSpriteCap;		// lit sprites and clouds near a very strong light keep their shading
				light.shadow = R.lightShadow;
				I.light = VkGfx_AddEventLight(light);
			}
		}
		if (R.flash.given() && R.flash.maxValue() >= 0.25f)
		{
			// Only superweapon-scale flashes (e.g. Nuke, peak 1.0) add a full-screen additive veil; small vehicle/medium explosions
			// (peak ~0.02) otherwise inject ~0.05 linear light across the entire viewport, washing black corners milky grey (+17 day / +34 night).
			const float f = R.flash.eval1(t, 0.0f);
			for (int k = 0; k < 3; ++k) flash[k] += f * R.flashColor[k] * S.flashGain;
		}
		if (R.exposure.given())
			exposureWanted = std::min(exposureWanted, R.exposure.eval1(t, 1.0f));
		++ii;
	}
	loopLights();
	// the camera follows what the effects ask for with a short lag (no jump when an effect ends early)
	const float step = S.bench ? 1.0f / 30.0f : 1.0f / 60.0f;
	S.exposure += (exposureWanted - S.exposure) * std::min(step / 0.12f, 1.0f);
	if (fabsf(S.exposure - 1.0f) < 0.002f && exposureWanted == 1.0f) S.exposure = 1.0f;
	// only while something far brighter than sunlit ground is on screen (fire, flash, beam), not for the minutes of smoke after it
	bool bright = false;
	for (size_t i = 0; i < S.instances.size(); ++i)
	{
		if (S.instances[i].looping)
			continue;		// a burning wreck does not keep the shoulder on for minutes
		const Recipe &R = S.recipes[S.instances[i].recipe];
		const float t = (float)(S.now - S.instances[i].start) * S.instances[i].timeScale;
		bright = bright || t < std::max(R.hasLight ? R.lightCurve.lastTime() : 0.0f, 0.8f) + 0.3f;
	}
	for (size_t i = 0; i < S.beams.size(); ++i) bright = bright || S.beams[i].ended < 0.0 || S.now - S.beams[i].ended < 1.5;
	S.shoulder += ((bright ? 1.0f : 0.0f) - S.shoulder) * std::min(step / 0.25f, 1.0f);
	if (!bright && S.shoulder < 0.004f) S.shoulder = 0.0f;
	VkGfx_SetEventExposure(S.exposure, flash, S.shoulder);
}

void W3DRemakeFx::adoptGroundCards(RenderObjClass *robj)
{
	static const bool off = getenv("GENERALS_GROUND_CARDS") && atoi(getenv("GENERALS_GROUND_CARDS")) == 0;
	if (!robj || off)
		return;
	for (size_t i = 0; i < G.size(); ++i)
		if (G[i].robj == robj) return;
	GroundCards gc;
	gc.robj = robj;
	robj->Add_Ref();
	G.push_back(gc);
}

void W3DRemakeFx::drawDecals(const CameraClass &)
{
	if ((S.decals.empty() && S.beams.empty() && G.empty()) || !VkGfx_VfxActive())
		return;
	drawGroundCards();
	beamsDecals();
	for (size_t i = 0; i < S.decals.size(); ++i)
	{
		Decal &D = S.decals[i];
		const float age = (float)(S.now - D.born);
		if (age < 0.0f)
			continue;
		const float alpha = D.alpha.eval1(std::min(age / D.life, 1.0f), 1.0f);
		if (alpha <= 0.002f)
			continue;
		for (size_t k = 0; k < D.vertices.size(); ++k) D.vertices[k].tint[3] = alpha;
		VkGfx_VfxSubmit(0, D.material, D.vertices.data(), (int)D.vertices.size(), D.indices.data(), (int)D.indices.size());
	}
	VkGfx_VfxDraw(0);
}

// Submits the quads of the running effects for the see-through layer. The scene calls this before it draws the game's own particles and
// VkGfx_VfxDraw(1) after them, so that the renderer can sort the two together (VkGfx_VfxBeginInterleave).
void W3DRemakeFx::drawEffects(const CameraClass &camera)
{
	if (!VkGfx_VfxActive())
		return;
	submitEffects(camera);
	VkGfx_VfxDraw(1);
}

void W3DRemakeFx::finishEffects()
{
	if (VkGfx_VfxActive())
		VkGfx_VfxDraw(1);
}

void W3DRemakeFx::submitEffects(const CameraClass &camera)
{
	if (!VkGfx_VfxActive())
		return;
	if (S.instances.empty() && S.beams.empty())
		return;
	const Matrix3D &cm = camera.Get_Transform();
	const Vector3 cx = cm.Get_X_Vector(), cy = cm.Get_Y_Vector(), cz = cm.Get_Z_Vector(), cp = cm.Get_Translation();
	const float right[3] = { cx.X, cx.Y, cx.Z }, up[3] = { cy.X, cy.Y, cy.Z }, fwd[3] = { -cz.X, -cz.Y, -cz.Z }, eye[3] = { cp.X, cp.Y, cp.Z };
	float sun[3] = { 0.0f, 0.0f, 1.0f };
	VkGfx_GetSunDirection(sun);

	std::vector<Quad> &quads = g_quads;
	std::vector<VkGfx_VfxMaterial> &materials = g_materials;
	quads.clear(); materials.clear();
	memcpy(g_cam.right, right, 12); memcpy(g_cam.up, up, 12); memcpy(g_cam.fwd, fwd, 12); memcpy(g_cam.eye, eye, 12);
	memcpy(g_camEye, eye, 12);

	for (size_t ii = 0; ii < S.instances.size(); ++ii)
	{
		const Instance &I = S.instances[ii];
		const Recipe &R = S.recipes[I.recipe];
		const float t = (float)(S.now - I.start) * I.timeScale;
		for (size_t pi = 0; pi < I.parts.size(); ++pi)
		{
			const Particle &p = I.parts[pi];
			const Layer &L = R.layers[p.layer];
			const float age = t - p.t0;
			if (age < 0.0f || (age > p.life && !(L.persist && I.looping)))
				continue;
			const float u = std::min(age / std::max(p.life, 1e-3f), 1.0f);		// a persist layer holds its curves' last values
			float pos[3];
			particlePosition(I, R, p, L, age, pos);
			const float size = L.size.eval1(L.sizeNorm ? u : age, 1.0f) * p.sizeMul;
			const float alpha = L.alpha.eval1(u, 1.0f) * (L.persist && I.looping ? I.fade : 1.0f);
			if (size <= 0.01f)
				continue;
			Quad q;
			memset(&q, 0, sizeof(q));
			q.depth = (pos[0] - eye[0]) * fwd[0] + (pos[1] - eye[1]) * fwd[1] + (pos[2] - eye[2]) * fwd[2] - L.sortBias * I.scale;
			const float camOffset = L.camOffset * I.scale;
			float soft = (L.soft >= 0.0f ? L.soft : (L.type == LAYER_FLIPBOOK ? 8.0f : 4.0f)) * I.scale;
			if (L.type == LAYER_FLIPBOOK)
			{
				const Flipbook &fb = S.flipbooks[L.flipbook];
				float fbAge = (age * p.rate + p.ageOffset) * L.playRate;
				if (L.playEnd > 0.0f) fbAge = std::min(fbAge, L.playEnd);
				float fa, fbn, ff;
				if (L.loopFrames) fb.frameAtLoop(fbAge, fa, fbn, ff);
				else fb.frameAt(fbAge, fa, fbn, ff);
				float c[3];
				if (p.hasAxis)
				{
					// the card's long side along the axis as the camera sees it, foreshortened but never below min_axis_len of its length;
					// the emitter sits at anchor_x of the card (BattleFX_Kit\ENGINE_REQUESTS.md item 2)
					const float d = p.axis[0] * fwd[0] + p.axis[1] * fwd[1] + p.axis[2] * fwd[2];
					float r[3] = { p.axis[0] - d * fwd[0], p.axis[1] - d * fwd[1], p.axis[2] - d * fwd[2] };
					const float plen = sqrtf(r[0] * r[0] + r[1] * r[1] + r[2] * r[2]);
					if (plen > 1e-4f) for (int k = 0; k < 3; ++k) r[k] /= plen;
					else memcpy(r, right, 12);
					float uu[3] = { r[1] * fwd[2] - r[2] * fwd[1], r[2] * fwd[0] - r[0] * fwd[2], r[0] * fwd[1] - r[1] * fwd[0] };
					const float ul = std::max(sqrtf(uu[0] * uu[0] + uu[1] * uu[1] + uu[2] * uu[2]), 1e-6f);
					for (int k = 0; k < 3; ++k) uu[k] = (p.flipV ? -uu[k] : uu[k]) / ul;
					const float hs = size * 0.5f, hx = hs * L.aspect * std::max(plen, L.minAxisLen);
					for (int k = 0; k < 3; ++k) c[k] = pos[k] - fwd[k] * camOffset + r[k] * ((0.5f - L.anchorX) * 2.0f * hx) + uu[k] * (L.anchorY * size);
					fillQuad(q, c, r, uu, hx, hs);
				}
				else
				{
					for (int k = 0; k < 3; ++k) c[k] = pos[k] - fwd[k] * camOffset + up[k] * (L.anchorY * size);
					fillQuad(q, c, right, up, size * 0.5f, size * 0.5f);
				}
				const float emissive = L.emissive.eval1(u, 1.0f);
				float tint[3] = { L.tint[0], L.tint[1], L.tint[2] };
				if (L.tintCurve.given()) L.tintCurve.eval3(u, tint, 1.0f);		// the oily plume greys as it dilutes
				for (int i = 0; i < 4; ++i)
				{
					VkGfx_VfxVertex &v = q.v[i];
					v.frame[0] = fa; v.frame[1] = fbn; v.frame[2] = ff; v.frame[3] = p.flip ? 1.0f : 0.0f;
					v.tint[0] = tint[0]; v.tint[1] = tint[1]; v.tint[2] = tint[2]; v.tint[3] = alpha;
					v.params[0] = emissive; v.params[1] = soft; v.params[2] = 0.0f; v.params[3] = L.selfLit ? (float)I.light : -1.0f;
				}
				q.material = materialIndex(fb.material);
				quads.push_back(q);

				if (L.castShadow && (!I.airborne || I.looping) && alpha > 0.02f)
				{
					// its shadow: the quad seen from the sun, laid on the ground under it. Drawn before every cloud (it darkens the ground only).
					Quad sh = q;
					sh.depth = 1e9f;
					VkGfx_VfxMaterial sm = fb.material;
					sm.kind = VKGFX_VFX_CLOUD_SHADOW;
					sh.material = materialIndex(sm);
					if (sun[2] > 0.08f)
					{
						for (int i = 0; i < 4; ++i)
						{
							const float along = (sh.v[i].pos[2] - (I.groundZ + 0.4f)) / sun[2];
							for (int k = 0; k < 3; ++k) sh.v[i].pos[k] -= sun[k] * along;
							sh.v[i].params[0] = R.shadowStrength;
						}
						quads.push_back(sh);
					}
				}
			}
			else if (L.type == LAYER_DISTORT)
			{
				// the distortion pass (layer 2): RG of the sprite push the scene, A masks; strength in world units
				const float strength = L.strength.eval1(u, 0.0f) * I.scale * S.distortGain;
				if (strength <= 0.01f || L.texture < 0)
					continue;
				VkGfx_VfxMaterial m;
				m.kind = VKGFX_VFX_DISTORT;
				m.tex[0] = S.textures[L.texture].handle;
				VkGfx_VfxVertex proto;
				memset(&proto, 0, sizeof(proto));
				proto.tint[3] = strength;
				proto.params[1] = L.ground ? 0.0f : soft;
				proto.params[3] = -1.0f;
				if (L.ground)
				{
					const float ax[3] = { 1.0f, 0.0f, 0.0f }, ay[3] = { 0.0f, 1.0f, 0.0f };
					submitGroundSprite(m, proto, pos, ax, ay, size, std::max(L.pos[2] * I.scale, 0.5f), 2);
				}
				else
				{
					float c[3];
					for (int k = 0; k < 3; ++k) c[k] = pos[k] - fwd[k] * camOffset + up[k] * (L.anchorY * size);
					fillQuad(q, c, right, up, size * 0.5f, size * 0.5f);
					for (int i = 0; i < 4; ++i)
					{
						VkGfx_VfxVertex &v = q.v[i];
						const float uv[2] = { v.uv[0], v.uv[1] };
						const float pp[3] = { v.pos[0], v.pos[1], v.pos[2] };
						v = proto;
						memcpy(v.pos, pp, 12); v.uv[0] = uv[0]; v.uv[1] = uv[1];
						memcpy(v.right, right, 12); memcpy(v.up, up, 12);
					}
					VkGfx_VfxSubmit(2, m, q.v, 4);
				}
			}
			else if (L.type == LAYER_SPRITE || L.type == LAYER_GROUND_SPRITE)
			{
				const bool ground = L.type == LAYER_GROUND_SPRITE;
				const float ang = p.rot + p.rotRate * age;
				const float ca = cosf(ang), sa = sinf(ang);
				float ax[3], ay[3], c[3];
				if (ground)
				{
					ax[0] = ca; ax[1] = sa; ax[2] = 0.0f; ay[0] = -sa; ay[1] = ca; ay[2] = 0.0f;
					c[0] = pos[0]; c[1] = pos[1]; c[2] = pos[2];
					soft = 0.0f;
				}
				else
				{
					for (int k = 0; k < 3; ++k)
					{
						ax[k] = right[k] * ca + up[k] * sa; ay[k] = -right[k] * sa + up[k] * ca;
						// anchor_y as for flipbooks: the card's centre lifted along the screen's up by that share of its size (a card centred on
						// ground zero otherwise has its lower half under the terrain)
						c[k] = pos[k] - fwd[k] * camOffset + up[k] * (L.anchorY * size);
					}
				}
				fillQuad(q, c, ax, ay, size * 0.5f, size * 0.5f);
				float col[3];
				L.color.eval3(u, col, 1.0f);
				VkGfx_VfxMaterial m;
				m.kind = L.additive ? VKGFX_VFX_SPRITE_ADD : VKGFX_VFX_SPRITE;
				m.tex[0] = S.textures[L.texture].handle;
				const float g = L.atlasCells > 1 ? floorf(sqrtf((float)L.atlasCells) + 0.5f) : 1.0f;
				m.gridX = m.gridY = g;
				const float intensity = L.additive ? L.intensity.eval1(u, 1.0f) : 1.0f;
				for (int i = 0; i < 4; ++i)
				{
					VkGfx_VfxVertex &v = q.v[i];
					v.frame[0] = (float)p.cell;
					v.tint[0] = col[0]; v.tint[1] = col[1]; v.tint[2] = col[2]; v.tint[3] = alpha;
					v.params[0] = intensity; v.params[1] = soft; v.params[2] = (L.lit && !L.additive) ? L.litGain : 0.0f; v.params[3] = -1.0f;
				}
				if (ground)
					submitGroundSprite(m, q.v[0], c, ax, ay, size, std::max(L.pos[2] * I.scale, 0.3f));
				else
				{
					q.material = materialIndex(m);
					quads.push_back(q);
				}
			}
		}
	}
	beamsDraw();
	beamsDistort();
	if (quads.empty())
	{
		VkGfx_VfxBeginInterleave();
		return;
	}
	// far to near; the cloud shadows (depth 1e9) first
	std::stable_sort(quads.begin(), quads.end(), [](const Quad &a, const Quad &b) { return a.depth > b.depth; });
	static std::vector<VkGfx_VfxVertex> run;
	size_t i = 0;
	while (i < quads.size())
	{
		const int material = quads[i].material;
		run.clear();
		while (i < quads.size() && quads[i].material == material)
		{
			run.insert(run.end(), quads[i].v, quads[i].v + 4);
			++i;
		}
		VkGfx_VfxSubmit(1, materials[material], run.data(), (int)run.size());
	}
	VkGfx_VfxBeginInterleave();
}
