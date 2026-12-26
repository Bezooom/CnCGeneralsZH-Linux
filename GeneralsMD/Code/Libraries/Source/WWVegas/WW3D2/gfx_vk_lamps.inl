// Native Vulkan backend: the lamps of the remade models at night. Included by gfx_vulkan.cpp after gfx_vk_vfx.inl.
//
// A remake asset is lit at night by its emissive map alone (docs/REMAKE_ASSETS.md): floodlights, lamps and lit windows glow, but they
// threw no light: a base at night was a flat blue scene with small bright dots in it. Here every physically based draw with an emissive
// map is turned, once, into a few lights: the texels of its emissive map that glow are found on the mesh (a few samples on every
// triangle, by its texel area), gathered into clusters by place and facing, and each cluster becomes a light at its centre that
// shines into the half space it faces (a window lights the yard in front of it, not its own wall). The lights follow the draw's world
// matrix, so turrets, doors and moving vehicles carry theirs. At night (the time of day's emissive level) they are handed to the
// screen space light pass of the effects (EventLightsPass): warm pools on the ground and on the walls around the lamps. With ray
// tracing the strongest few cast traced shadows. Nothing of this acts by day or without a remake pack.
//
// GENERALS_LAMPS=x      gain of the lamps (default 15: what an emissive map holds is far below a real lamp's brightness; 0 = off)
// GENERALS_LAMPS_CAP=x  the strongest lamp: what a white surface facing it shows at distance 1 (default 150)
// GENERALS_LAMPS_MAX=n  lights taken per frame, strongest on screen first (default and at most kMaxLamps = 64)
// GENERALS_LAMPS_BOOST=x  extra gain of clusters whose texels are saturated in the emissive map (a lamp's lens or bulb: the map
//                       cannot hold how much brighter than a lit window a lamp is), default 8
// GENERALS_LAMPS_SHADOWS=n  lamps that may trace their shadows (ray tracing only, default 64 = all; strongest first)
// GENERALS_LAMPS_RAYS=n  traced lamp shadow rays per pixel at most (8), GENERALS_LAMPS_RAY_MIN=x  least light of a lamp on a pixel that is
//                       worth a ray (0.02 of sunlit white): walls block the light of every lamp that matters there, not only of 4
// GENERALS_LAMPS_WARM=x  share of the lamps' colour taken towards warm lamp light (about 3000 K; default 0.5; windows and lenses keep
//                       some of their own colour)
// GENERALS_LAMPS_WINDOW=x  extra gain of what is not a lamp (lit windows, open doors: the light spilling out of a room), default 2
// GENERALS_LAMPS_SUM=x  soft limit of the summed light of the lamps on a surface, in sunlit white (default 0.95; 0 = none): six
//                       floodlights over one small yard no longer add up to a flat saturated glare
// GENERALS_LAMPS_REACH=x  longest reach of a lamp (240 units); lamps outside the view light it up to this far: the scene also draws the
//                       structures just outside the view for their lamps (W3DScene, VkGfx_LampsNearby; GENERALS_LAMPS_OFFSCREEN=0 off)
// GENERALS_LAMPS_LOG=1  every lamp set found, in the renderer's log
//
// Night relight (gfx_post.frag PASS_EVENTLIGHTS, docs/HDR.md "Night"): GENERALS_NIGHT_RELIGHT=x share (1; 0 = off), GENERALS_NIGHT_MOON=x
// gain of the moon (1.25), GENERALS_NIGHT_SKY=x gain of the sky light (0.45), GENERALS_NIGHT_DESAT=x how much of the night light's colour
// goes (0.25), GENERALS_NIGHT_MOON_TINT=r,g,b / GENERALS_NIGHT_SKY_TINT=r,g,b the colours they are taken towards (their luminance does not
// matter), GENERALS_NIGHT_MOON_DEG=x angular radius of the moon for traced moon shadows on remade models (0.35)

static const int kMaxLamps = 64;

struct LampLocal { float pos[3], n[3], col[3], dirness, glow; };
struct LampSet { std::vector<LampLocal> lamps; const void* emissive = nullptr; uint32_t frame = 0; };
struct LampDecoded { uint32_t w = 0, h = 0; std::vector<uint8_t> rgb; };		// one level of an emissive map (sRGB bytes)
struct LampWorld { float pos[3], dir[3], col[3], dirness, power, range, lampness; };

struct LampState
{
	bool read = false;
	float gain = 15.0f, boost = 8.0f, cap = 150.0f;
	int maxLights = 64, shadows = 64, rays = 8;
	float rayMin = 0.02f, warm = 0.5f, window = 2.0f, sum = 0.95f, reach = 240.0f;
	bool offscreen = true;
	float relight = 1.0f, moon = 1.25f, sky = 0.45f, desat = 0.25f, moonDeg = 0.35f;
	float moonTint[3] = { 0.65f, 0.84f, 1.22f }, skyTint[3] = { 0.48f, 0.68f, 1.30f };		// the colours the moon and the sky light are taken towards
	bool log = false;
	std::unordered_map<uint64_t, LampSet> sets;
	std::unordered_map<const void*, LampDecoded> decoded;
	std::vector<LampWorld> frame;		// lamps of this frame, in world space
	int builtThisFrame = 0;
	uint64_t setsBuilt = 0, lampsBuilt = 0;
	float lin[256] = {};
} g_lamps;

static void LampsReadEnv()
{
	if (g_lamps.read) return;
	g_lamps.read = true;
	if (const char* e = getenv("GENERALS_LAMPS")) g_lamps.gain = std::max((float)atof(e), 0.0f);
	if (const char* e = getenv("GENERALS_LAMPS_MAX")) g_lamps.maxLights = std::min(std::max(atoi(e), 0), kMaxLamps);
	if (const char* e = getenv("GENERALS_LAMPS_BOOST")) g_lamps.boost = std::max((float)atof(e), 0.0f);
	if (const char* e = getenv("GENERALS_LAMPS_CAP")) g_lamps.cap = std::max((float)atof(e), 1.0f);
	if (const char* e = getenv("GENERALS_LAMPS_SHADOWS")) g_lamps.shadows = std::min(std::max(atoi(e), 0), kMaxLamps);
	if (const char* e = getenv("GENERALS_LAMPS_RAYS")) g_lamps.rays = std::min(std::max(atoi(e), 0), 64);
	if (const char* e = getenv("GENERALS_LAMPS_RAY_MIN")) g_lamps.rayMin = std::max((float)atof(e), 0.0f);
	if (const char* e = getenv("GENERALS_LAMPS_WARM")) g_lamps.warm = std::min(std::max((float)atof(e), 0.0f), 1.0f);
	if (const char* e = getenv("GENERALS_LAMPS_WINDOW")) g_lamps.window = std::max((float)atof(e), 0.0f);
	if (const char* e = getenv("GENERALS_LAMPS_SUM")) g_lamps.sum = std::max((float)atof(e), 0.0f);
	if (const char* e = getenv("GENERALS_LAMPS_REACH")) g_lamps.reach = std::min(std::max((float)atof(e), 12.0f), 1000.0f);
	if (const char* e = getenv("GENERALS_LAMPS_OFFSCREEN")) g_lamps.offscreen = atoi(e) != 0;
	if (const char* e = getenv("GENERALS_NIGHT_RELIGHT")) g_lamps.relight = std::min(std::max((float)atof(e), 0.0f), 1.0f);
	if (const char* e = getenv("GENERALS_NIGHT_MOON")) g_lamps.moon = std::max((float)atof(e), 0.0f);
	if (const char* e = getenv("GENERALS_NIGHT_SKY")) g_lamps.sky = std::max((float)atof(e), 0.0f);
	if (const char* e = getenv("GENERALS_NIGHT_DESAT")) g_lamps.desat = std::min(std::max((float)atof(e), 0.0f), 1.0f);
	if (const char* e = getenv("GENERALS_NIGHT_MOON_DEG")) g_lamps.moonDeg = std::min(std::max((float)atof(e), 0.01f), 5.0f);
	if (const char* e = getenv("GENERALS_NIGHT_MOON_TINT")) sscanf(e, "%f,%f,%f", &g_lamps.moonTint[0], &g_lamps.moonTint[1], &g_lamps.moonTint[2]);
	if (const char* e = getenv("GENERALS_NIGHT_SKY_TINT")) sscanf(e, "%f,%f,%f", &g_lamps.skyTint[0], &g_lamps.skyTint[1], &g_lamps.skyTint[2]);
	g_lamps.log = getenv("GENERALS_LAMPS_LOG") != nullptr;
	for (int i = 0; i < 256; ++i) { const float c = i / 255.0f; g_lamps.lin[i] = c <= 0.04045f ? c / 12.92f : powf((c + 0.055f) / 1.055f, 2.4f); }
	Log("lamps: gain %.2f, boost %.2f, windows %.2f, warm %.2f, at most %d per frame, %d may trace shadows (%d rays per pixel above %.3f), summed light limit %.2f, reach %.0f%s",
		g_lamps.gain, g_lamps.boost, g_lamps.window, g_lamps.warm, g_lamps.maxLights, g_lamps.shadows, g_lamps.rays, g_lamps.rayMin, g_lamps.sum, g_lamps.reach,
		g_lamps.offscreen ? " (also from outside the view)" : "");
	Log("night: relight %.2f, moon %.2f, sky %.2f, colour taken out %.2f, moon radius %.2f deg", g_lamps.relight, g_lamps.moon, g_lamps.sky, g_lamps.desat, g_lamps.moonDeg);
}

// how much night it is: 0 by day (emissive level 0.3), 1 at night (1.0); evening (0.6) about 0.4
static float LampsNight() { return std::min(std::max((g_pbr.emissiveLevel - 0.35f) / 0.65f, 0.0f), 1.0f); }

static bool LampsWanted() { LampsReadEnv(); return g_lamps.gain > 0.0f && g_lamps.maxLights > 0 && LampsNight() > 0.0f && g_tone.On(); }
// the night relight of the event light pass (only at night, only with a remake pack)
static bool NightRelightWanted() { LampsReadEnv(); return g_lamps.relight > 0.0f && LampsNight() > 0.0f && g_tone.On(); }
// lamps of the structures just outside the view are wanted too (W3DScene draws them for that); reach: how far a lamp lights
static bool LampsOffscreen(float* reach) { if (!LampsWanted() || !g_lamps.offscreen) return false; *reach = g_lamps.reach; return true; }

// A texture is going away: forget what was read from it, and the sets made with it.
static void LampsForgetTexture(const void* tex)
{
	if (g_lamps.decoded.erase(tex))
		for (auto it = g_lamps.sets.begin(); it != g_lamps.sets.end();)
			it = it->second.emissive == tex ? g_lamps.sets.erase(it) : std::next(it);
}

// One level of the emissive map, decoded (BC1 / DXT1, as build_pack writes it; plain 32 bit colour also read). The level taken is
// the largest no wider than 256 texels: a lit window of a 4096 set is still a few texels there.
static const LampDecoded* LampsDecode(NullTexture* t)
{
	auto it = g_lamps.decoded.find(t);
	if (it != g_lamps.decoded.end()) return it->second.w ? &it->second : nullptr;
	LampDecoded& d = g_lamps.decoded[t];
	const UINT levels = t->GetLevelCount();
	UINT lv = 0;
	D3DSURFACE_DESC desc{};
	for (; lv < levels; ++lv)
	{
		t->GetLevelDesc(lv, &desc);
		if (desc.Width <= 256 && desc.Height <= 256) break;
	}
	if (lv >= levels || desc.Width < 4 || desc.Height < 4) return nullptr;
	const std::vector<BYTE>& src = t->m_levels[lv]->m_data;
	const uint32_t w = desc.Width, h = desc.Height;
	if (desc.Format == D3DFMT_DXT1)
	{
		const uint32_t bw = (w + 3) / 4, bh = (h + 3) / 4;
		if (src.size() < (size_t)bw * bh * 8) return nullptr;
		d.rgb.assign((size_t)w * h * 3, 0);
		for (uint32_t by = 0; by < bh; ++by)
			for (uint32_t bx = 0; bx < bw; ++bx)
			{
				const uint8_t* b = &src[((size_t)by * bw + bx) * 8];
				const uint16_t c0 = (uint16_t)(b[0] | (b[1] << 8)), c1 = (uint16_t)(b[2] | (b[3] << 8));
				int pal[4][3];
				auto expand = [](uint16_t c, int* o) { o[0] = ((c >> 11) & 31) * 255 / 31; o[1] = ((c >> 5) & 63) * 255 / 63; o[2] = (c & 31) * 255 / 31; };
				expand(c0, pal[0]); expand(c1, pal[1]);
				for (int k = 0; k < 3; ++k)
				{
					if (c0 > c1) { pal[2][k] = (2 * pal[0][k] + pal[1][k]) / 3; pal[3][k] = (pal[0][k] + 2 * pal[1][k]) / 3; }
					else { pal[2][k] = (pal[0][k] + pal[1][k]) / 2; pal[3][k] = 0; }
				}
				const uint32_t bits = (uint32_t)b[4] | ((uint32_t)b[5] << 8) | ((uint32_t)b[6] << 16) | ((uint32_t)b[7] << 24);
				for (int py = 0; py < 4; ++py)
					for (int px = 0; px < 4; ++px)
					{
						const uint32_t x = bx * 4 + px, y = by * 4 + py;
						if (x >= w || y >= h) continue;
						const int idx = (bits >> (2 * (py * 4 + px))) & 3;
						uint8_t* o = &d.rgb[((size_t)y * w + x) * 3];
						o[0] = (uint8_t)pal[idx][0]; o[1] = (uint8_t)pal[idx][1]; o[2] = (uint8_t)pal[idx][2];
					}
			}
	}
	else if (desc.Format == D3DFMT_A8R8G8B8 || desc.Format == D3DFMT_X8R8G8B8)
	{
		if (src.size() < (size_t)w * h * 4) return nullptr;
		d.rgb.resize((size_t)w * h * 3);
		for (size_t i = 0; i < (size_t)w * h; ++i) { d.rgb[i * 3] = src[i * 4 + 2]; d.rgb[i * 3 + 1] = src[i * 4 + 1]; d.rgb[i * 3 + 2] = src[i * 4]; }
	}
	else
		return nullptr;
	d.w = w; d.h = h;
	return &d;
}

// The lamps of one draw, in the space of its vertices. vertices / indices as Submit has them (index i is the vertex at
// vertices + (i - minIndex) * stride).
static void LampsBuild(LampSet& set, const LampDecoded& em, const uint8_t* vertices, UINT numVertices, const void* indices, UINT indexCount, bool wide,
	bool strip, int minIndex, UINT stride, UINT uvOffset, bool hasNormal)
{
	struct Cell { double p = 0, pos[3] = {}, n[3] = {}, col[3] = {}, glow = 0; int dirClass = 0; };
	std::unordered_map<uint64_t, Cell> cells;
	auto vtx = [&](uint32_t i, const float*& p, const float*& uv, const float*& nn) -> bool
	{
		const int64_t k = (int64_t)i - minIndex;
		if (k < 0 || k >= (int64_t)numVertices) return false;
		const uint8_t* v = vertices + (size_t)k * stride;
		p = (const float*)v; uv = (const float*)(v + uvOffset); nn = hasNormal ? (const float*)(v + 12) : nullptr;
		return true;
	};
	auto index = [&](UINT k) -> uint32_t { return wide ? ((const uint32_t*)indices)[k] : ((const uint16_t*)indices)[k]; };
	const UINT tris = strip ? (indexCount >= 3 ? indexCount - 2 : 0) : indexCount / 3;
	const float W = (float)em.w, H = (float)em.h;
	for (UINT t = 0; t < tris; ++t)
	{
		uint32_t i0, i1, i2;
		if (strip) { i0 = index(t); i1 = index(t + 1); i2 = index(t + 2); if (t & 1) std::swap(i1, i2); if (i0 == i1 || i1 == i2 || i0 == i2) continue; }
		else { i0 = index(t * 3); i1 = index(t * 3 + 1); i2 = index(t * 3 + 2); }
		const float *p0, *p1, *p2, *u0, *u1, *u2, *n0, *n1, *n2;
		if (!vtx(i0, p0, u0, n0) || !vtx(i1, p1, u1, n1) || !vtx(i2, p2, u2, n2)) continue;
		const float e1[3] = { p1[0] - p0[0], p1[1] - p0[1], p1[2] - p0[2] }, e2[3] = { p2[0] - p0[0], p2[1] - p0[1], p2[2] - p0[2] };
		float fn[3] = { e1[1] * e2[2] - e1[2] * e2[1], e1[2] * e2[0] - e1[0] * e2[2], e1[0] * e2[1] - e1[1] * e2[0] };
		const float len = sqrtf(fn[0] * fn[0] + fn[1] * fn[1] + fn[2] * fn[2]);
		if (len < 1e-8f) continue;
		const float area = 0.5f * len;
		for (int k = 0; k < 3; ++k) fn[k] /= len;
		if (n0 && n1 && n2)
		{
			const float vn[3] = { n0[0] + n1[0] + n2[0], n0[1] + n1[1] + n2[1], n0[2] + n1[2] + n2[2] };
			if (vn[0] * fn[0] + vn[1] * fn[1] + vn[2] * fn[2] < 0.0f) for (int k = 0; k < 3; ++k) fn[k] = -fn[k];
		}
		// samples by the texel area of the triangle in this level of the map
		const float tu1 = (u1[0] - u0[0]) * W, tv1 = (u1[1] - u0[1]) * H, tu2 = (u2[0] - u0[0]) * W, tv2 = (u2[1] - u0[1]) * H;
		const float texArea = 0.5f * fabsf(tu1 * tv2 - tu2 * tv1);
		const int m = std::min(std::max((int)ceilf(sqrtf(texArea * 0.5f)), 1), 24);
		const float sampleArea = area / (float)(m * m);
		int ax = 0;
		for (int k = 1; k < 3; ++k) if (fabsf(fn[k]) > fabsf(fn[ax])) ax = k;
		const int dirClass = ax * 2 + (fn[ax] < 0.0f ? 1 : 0);
		for (int a = 0; a < m; ++a)
			for (int b = 0; b + a < m; ++b)
				for (int up = 0; up < 2; ++up)
				{
					if (up && a + b >= m - 1) continue;
					const float ba = up ? (a + 2.0f / 3.0f) / m : (a + 1.0f / 3.0f) / m, bb = up ? (b + 2.0f / 3.0f) / m : (b + 1.0f / 3.0f) / m;
					float su = u0[0] + (u1[0] - u0[0]) * ba + (u2[0] - u0[0]) * bb, sv = u0[1] + (u1[1] - u0[1]) * ba + (u2[1] - u0[1]) * bb;
					su -= floorf(su); sv -= floorf(sv);
					const uint32_t x = std::min((uint32_t)(su * W), em.w - 1), y = std::min((uint32_t)(sv * H), em.h - 1);
					const uint8_t* c = &em.rgb[((size_t)y * em.w + x) * 3];
					const float lr = g_lamps.lin[c[0]], lg = g_lamps.lin[c[1]], lb = g_lamps.lin[c[2]];
					const float glow = std::max(lr, std::max(lg, lb));
					// what glows by night: lamps and lit windows; the faint light assets paint around their lamps (on the ground, on walls)
					// counts for half, the darkest not at all
					// (painted on what faces up - a yard, a floor - it is the light of lamps that are lamps themselves here, so none of it)
					float wgt = glow >= 0.30f ? 1.0f : 0.5f * std::min(std::max((glow - 0.05f) / 0.25f, 0.0f), 1.0f)
						* (1.0f - std::min(std::max((fn[2] - 0.6f) / 0.25f, 0.0f), 1.0f));
					if (wgt <= 0.0f) continue;
					wgt *= sampleArea;
					const float pos[3] = { p0[0] + e1[0] * ba + e2[0] * bb, p0[1] + e1[1] * ba + e2[1] * bb, p0[2] + e1[2] * ba + e2[2] * bb };
					const float pw = (0.2126f * lr + 0.7152f * lg + 0.0722f * lb) * wgt;
					if (pw <= 0.0f) continue;
					const int64_t cx = (int64_t)floorf(pos[0] / 6.0f), cy = (int64_t)floorf(pos[1] / 6.0f), cz = (int64_t)floorf(pos[2] / 6.0f);
					const uint64_t key = ((uint64_t)(cx & 0xFFFFF) << 40) ^ ((uint64_t)(cy & 0xFFFFF) << 20) ^ (uint64_t)(cz & 0xFFFFF) ^ ((uint64_t)dirClass << 61);
					Cell& cell = cells[key];
					cell.dirClass = dirClass;
					cell.p += pw; cell.glow += pw * glow;
					for (int k = 0; k < 3; ++k) { cell.pos[k] += pw * pos[k]; cell.n[k] += pw * fn[k]; }
					cell.col[0] += lr * wgt; cell.col[1] += lg * wgt; cell.col[2] += lb * wgt;
				}
	}
	if (cells.empty()) return;
	// cells into clusters: the strongest first; a cell joins a cluster of the same facing within 10 units
	std::vector<Cell*> order;
	for (auto& kv : cells) order.push_back(&kv.second);
	std::sort(order.begin(), order.end(), [](const Cell* a, const Cell* b) { return a->p > b->p; });
	std::vector<Cell> clusters;
	for (Cell* c : order)
	{
		const double cp[3] = { c->pos[0] / c->p, c->pos[1] / c->p, c->pos[2] / c->p };
		Cell* into = nullptr;
		for (Cell& k : clusters)
		{
			if (k.dirClass != c->dirClass) continue;
			const double dx = k.pos[0] / k.p - cp[0], dy = k.pos[1] / k.p - cp[1], dz = k.pos[2] / k.p - cp[2];
			if (dx * dx + dy * dy + dz * dz < 100.0) { into = &k; break; }
		}
		if (!into)
		{
			if (clusters.size() >= 64) continue;
			clusters.push_back(Cell());
			into = &clusters.back();
			into->dirClass = c->dirClass;
		}
		into->p += c->p; into->glow += c->glow;
		for (int k = 0; k < 3; ++k) { into->pos[k] += c->pos[k]; into->n[k] += c->n[k]; into->col[k] += c->col[k]; }
	}
	// Two sided lamps: a lens or a lit pane modelled as a card with both faces (or as two quads back to back) is found twice, facing
	// both ways. Of such a pair the one that faces down is kept for a lamp that faces up or down (a floodlight shines down, the face
	// towards the sky lights nothing), else the one that faces away from the middle of the mesh (a window's outside); its twin goes.
	double mid[3] = { 0, 0, 0 }, midW = 0;
	for (const Cell& k : clusters) { for (int a = 0; a < 3; ++a) mid[a] += k.pos[a]; midW += k.p; }
	for (int a = 0; a < 3; ++a) mid[a] = midW > 0 ? mid[a] / midW : 0.0;
	for (size_t i = 0; i < clusters.size(); ++i)
		for (size_t j = i + 1; j < clusters.size(); ++j)
		{
			Cell& a = clusters[i]; Cell& b = clusters[j];
			if (a.p <= 0 || b.p <= 0) continue;
			const double na = sqrt(a.n[0] * a.n[0] + a.n[1] * a.n[1] + a.n[2] * a.n[2]), nb = sqrt(b.n[0] * b.n[0] + b.n[1] * b.n[1] + b.n[2] * b.n[2]);
			if (na < 1e-9 || nb < 1e-9) continue;
			const double dn = (a.n[0] * b.n[0] + a.n[1] * b.n[1] + a.n[2] * b.n[2]) / (na * nb);
			double d2 = 0;
			for (int k = 0; k < 3; ++k) { const double dd = a.pos[k] / a.p - b.pos[k] / b.p; d2 += dd * dd; }
			if (dn > -0.8 || d2 > 9.0) continue;
			bool keepA;
			// tilted floodlights (40-60 deg) also have two faces: whenever one faces noticeably more downward than the other, keep it
			if (fabs(a.n[2] / na - b.n[2] / nb) > 0.4) keepA = a.n[2] / na < b.n[2] / nb;
			else
			{
				double oa = 0, ob = 0;
				for (int k = 0; k < 3; ++k) { oa += a.n[k] / na * (a.pos[k] / a.p - mid[k]); ob += b.n[k] / nb * (b.pos[k] / b.p - mid[k]); }
				keepA = oa >= ob;
			}
			(keepA ? b : a).p = 0;
		}
	clusters.erase(std::remove_if(clusters.begin(), clusters.end(), [](const Cell& c) { return c.p <= 0; }), clusters.end());
	if (clusters.empty()) return;
	std::sort(clusters.begin(), clusters.end(), [](const Cell& a, const Cell& b) { return a.p > b.p; });
	const double top = clusters.front().p;
	for (const Cell& c : clusters)
	{
		if (set.lamps.size() >= 12 || c.p < top * 0.03) break;
		LampLocal l;
		const double nl = sqrt(c.n[0] * c.n[0] + c.n[1] * c.n[1] + c.n[2] * c.n[2]);
		for (int k = 0; k < 3; ++k)
		{
			l.n[k] = nl > 1e-9 ? (float)(c.n[k] / nl) : 0.0f;
			// the light sits a little in front of what glows, so that the surface it lies on is behind it
			l.pos[k] = (float)(c.pos[k] / c.p) + l.n[k] * 0.6f;
			l.col[k] = (float)(c.col[k] / 3.14159265);		// Lambertian emitter: what a white surface facing it shows at distance 1
		}
		l.dirness = (float)std::min(nl / c.p, 1.0);
		l.glow = (float)(c.glow / c.p);
		// a flat roof skylight facing straight up into the sky illuminates no ground or walls; do not spend a lamp slot on it
		if (l.dirness > 0.85f && l.n[2] > 0.85f) continue;
		set.lamps.push_back(l);
	}
}

// Submit's hook for a physically based draw of the scene: finds (once) and places (every frame) the lamps of this draw.
static void LampsFromDraw(NullTexture* emissive, const void* vbKey, uint32_t vbVersion, const uint8_t* vertices, UINT numVertices, const void* indices, UINT indexCount,
	bool wide, bool strip, int minIndex, UINT stride, DWORD fvf, UINT texSet, const float* world)
{
	if ((fvf & 0xE) != 0x2 || !(fvf & 0x10) || texSet >= ((fvf >> 8) & 15)) return;
	UINT uvOffset = 12 + 12 + ((fvf & 0x20) ? 4 : 0) + ((fvf & 0x40) ? 4 : 0) + ((fvf & 0x80) ? 4 : 0);
	for (UINT s = 0; s < texSet; ++s)
	{
		const UINT fmt = (fvf >> (16 + 2 * s)) & 3;		// D3DFVF_TEXCOORDSIZEn: 0 two floats, 1 three, 2 four, 3 one
		uvOffset += fmt == 0 ? 8 : fmt == 1 ? 12 : fmt == 2 ? 16 : 4;
	}
	if (uvOffset + 8 > stride) return;
	uint64_t h = 1469598103934665603ull;
	auto mix = [&h](uint64_t v) { h ^= v; h *= 1099511628211ull; };
	mix((uint64_t)(uintptr_t)vbKey); mix(vbVersion); mix((uint64_t)(uintptr_t)vertices); mix(numVertices); mix((uint64_t)(uintptr_t)indices); mix(indexCount);
	mix((uint64_t)(uintptr_t)emissive); mix(stride); mix(fvf); mix((uint64_t)minIndex);
	auto it = g_lamps.sets.find(h);
	if (it == g_lamps.sets.end())
	{
		if (g_lamps.builtThisFrame >= 24) return;		// a base appearing at once is read over a few frames
		++g_lamps.builtThisFrame;
		LampSet& set = g_lamps.sets[h];
		set.emissive = emissive;
		if (const LampDecoded* em = LampsDecode(emissive))
			LampsBuild(set, *em, vertices, numVertices, indices, indexCount, wide, strip, minIndex, stride, uvOffset, true);
		++g_lamps.setsBuilt; g_lamps.lampsBuilt += set.lamps.size();
		if (g_lamps.log && !set.lamps.empty())
		{
			Log("lamps: draw of %u vertices, %u indices: %u lamps", numVertices, indexCount, (unsigned)set.lamps.size());
			for (const LampLocal& l : set.lamps)
				Log("lamps:   at %.1f %.1f %.1f facing %.2f %.2f %.2f (%.2f), colour %.2f %.2f %.2f, glow %.2f", l.pos[0], l.pos[1], l.pos[2], l.n[0], l.n[1], l.n[2], l.dirness,
					l.col[0], l.col[1], l.col[2], l.glow);
		}
		it = g_lamps.sets.find(h);
	}
	const float night = LampsNight();
	for (const LampLocal& l : it->second.lamps)
	{
		if (g_lamps.frame.size() >= 1024) return;
		LampWorld w;
		const float* p = l.pos;
		for (int k = 0; k < 3; ++k)
		{
			w.pos[k] = p[0] * world[k] + p[1] * world[4 + k] + p[2] * world[8 + k] + world[12 + k];
			w.dir[k] = l.n[0] * world[k] + l.n[1] * world[4 + k] + l.n[2] * world[8 + k];
		}
		const float dl = sqrtf(w.dir[0] * w.dir[0] + w.dir[1] * w.dir[1] + w.dir[2] * w.dir[2]);
		for (int k = 0; k < 3; ++k) w.dir[k] = dl > 1e-6f ? w.dir[k] / dl : 0.0f;
		// a cluster whose texels are saturated in the map is a lamp, not a window: its light is far brighter than the map can say
		const float lampness = std::min(std::max((l.glow - 0.55f) / 0.35f, 0.0f), 1.0f);
		// lamps are switched on at dusk: at the evening's level (night 0.4) they shine at 0.8 of their night strength
		// what is not a lamp (a lit window, an open door) is light spilling out of a room: GENERALS_LAMPS_WINDOW more of it
		const float g = g_lamps.gain * std::min(1.0f, 2.0f * night) * (1.0f + (g_lamps.boost - 1.0f) * lampness) * (1.0f + (g_lamps.window - 1.0f) * (1.0f - lampness))
			* g_pbr.emissiveGain * g_pbr.exposure;
		// lamp light is warm (sodium, halogen, incandescent rooms: about 3000 K); the map's colour is kept in part
		static const float warmTint[3] = { 1.0f / 0.8253f, 0.80f / 0.8253f, 0.56f / 0.8253f };
		const float lc = 0.2126f * l.col[0] + 0.7152f * l.col[1] + 0.0722f * l.col[2];
		for (int k = 0; k < 3; ++k) w.col[k] = (l.col[k] + (lc * warmTint[k] - l.col[k]) * g_lamps.warm) * g;
		w.dirness = l.dirness;
		w.lampness = lampness;
		w.power = 0.2126f * w.col[0] + 0.7152f * w.col[1] + 0.0722f * w.col[2];
		if (w.power > g_lamps.cap) { for (int k = 0; k < 3; ++k) w.col[k] *= g_lamps.cap / w.power; w.power = g_lamps.cap; }
		// where its light falls below what a faint moonlit surface shows
		w.range = std::min(std::max(sqrtf(w.power / 0.0025f), 12.0f), g_lamps.reach);
		if (w.power > 1e-4f) g_lamps.frame.push_back(w);
	}
}

// The lamps of this frame that light what the camera sees (their light's sphere touches the view: a lamp outside it still lights the
// ground inside), ranked by how much light they put into the view (at most GENERALS_LAMPS_MAX). On-screen lamps and lamps closer to
// the view centre / camera outrank distant off-screen lamps, with a smooth falloff across the frustum boundary so pans do not pop.
static int LampsSelect(const float* viewProj, std::vector<const LampWorld*>& out)
{
	out.clear();
	// the 6 planes of the view (left, right, bottom, top, near, far), from the row-major view-projection (clip = p * M)
	const float* m = viewProj;
	float planes[6][4];
	const int sign[6] = { 1, -1, 1, -1, 0, -1 }, axis[6] = { 0, 0, 1, 1, 2, 2 };
	for (int i = 0; i < 6; ++i)
	{
		for (int k = 0; k < 4; ++k)
			planes[i][k] = i == 4 ? m[k * 4 + 2] : m[k * 4 + 3] + sign[i] * m[k * 4 + axis[i]];
		const float n = sqrtf(planes[i][0] * planes[i][0] + planes[i][1] * planes[i][1] + planes[i][2] * planes[i][2]);
		for (int k = 0; k < 4; ++k) planes[i][k] = n > 1e-12f ? planes[i][k] / n : 0.0f;
	}
	std::vector<std::pair<float, const LampWorld*> > scored;
	for (const LampWorld& l : g_lamps.frame)
	{
		float outside = 0.0f;
		for (int i = 0; i < 6; ++i)
			outside = std::max(outside, -(planes[i][0] * l.pos[0] + planes[i][1] * l.pos[1] + planes[i][2] * l.pos[2] + planes[i][3]));
		if (outside >= l.range) continue;
		const float f = 1.0f - outside / l.range;
		// peak illuminance this lamp can deliver inside the view: drops as 1 / (outside^2 + 400) outside the frustum so distant
		// off-screen lamps never evict on-screen ones, while a floodlight just outside the edge still enters smoothly
		const float cx = l.pos[0] * m[0] + l.pos[1] * m[4] + l.pos[2] * m[8] + m[12];
		const float cy = l.pos[0] * m[1] + l.pos[1] * m[5] + l.pos[2] * m[9] + m[13];
		const float cw = l.pos[0] * m[3] + l.pos[1] * m[7] + l.pos[2] * m[11] + m[15];
		const float wSafe = std::max(cw, 20.0f);
		const float nx = cx / wSafe, ny = cy / wSafe;
		const float r2 = std::min(nx * nx + ny * ny, 8.0f);
		const float viewWeight = 1.0f / ((1.0f + 0.15f * r2) * (1.0f + 0.001f * wSafe));
		const float score = (l.power * f * f / (outside * outside + 400.0f)) * viewWeight * (1.0f + 0.5f * l.lampness);
		scored.push_back(std::make_pair(score, &l));
	}
	std::sort(scored.begin(), scored.end(), [](const std::pair<float, const LampWorld*>& a, const std::pair<float, const LampWorld*>& b) { return a.first > b.first; });
	for (size_t i = 0; i < scored.size() && (int)out.size() < g_lamps.maxLights; ++i) out.push_back(scored[i].second);
	return (int)out.size();
}

static void LampsFrameEnd()
{
	static uint32_t frames = 0;
	if (g_lamps.read && (++frames % 600) == 1 && (!g_lamps.frame.empty() || g_lamps.setsBuilt))
		Log("lamps: %u placed this frame, %llu draws read so far with %llu lamps", (unsigned)g_lamps.frame.size(), (unsigned long long)g_lamps.setsBuilt, (unsigned long long)g_lamps.lampsBuilt);
	g_lamps.frame.clear();
	g_lamps.builtThisFrame = 0;
}
