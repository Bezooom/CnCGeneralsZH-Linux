// Native Vulkan backend: hardware ray tracing (GENERALS_RT, docs/RAYTRACING.md). Included by gfx_vulkan.cpp after GetPipeline.
//
// Hybrid with the raster pipeline. Every opaque draw of the 3D scene that the sun's shadow map would replay (the "casters") also becomes an
// instance of a top level acceleration structure (TLAS) built for this frame:
//   - draws from a static vertex buffer (the GPU copy of a W3D mesh): a bottom level structure (BLAS) per (buffer, range), built once and
//     kept while the buffer lives; the instance carries the draw's world matrix, so rigid parts that the game moves (turrets, wheels, rotors,
//     doors) need no rebuild.
//   - draws whose vertices come through the frame's ring buffer (CPU skinned infantry, the height map, anything the game rewrites): a BLAS
//     built for this frame only (fast build) from the ring data.
// The builds go into a command buffer of their own that is submitted in front of the frame's command buffer, so the TLAS describes exactly
// what this frame draws, and the frame's own shaders (the physically based pixels, the screen space passes) can trace against it.
// Alpha tested casters (fences, nets, foliage cards) are non-opaque instances: a candidate hit reads the texture coordinates of the
// triangle and the alpha of the draw's texture and applies the draw's alpha test.
//
// GENERALS_RT=0 (default): nothing of this exists, the device is created as before. 1: ray traced sun shadows. 2: and ray traced ambient
// occlusion. 3: and traced reflections on remake models. 4: and one bounce of sun light on them (experimental). More switches in
// docs/RAYTRACING.md.

#define VKFN_RT(X) X(vkCreateAccelerationStructureKHR) X(vkDestroyAccelerationStructureKHR) X(vkGetAccelerationStructureBuildSizesKHR) \
	X(vkCmdBuildAccelerationStructuresKHR) X(vkGetAccelerationStructureDeviceAddressKHR) X(vkGetBufferDeviceAddress) X(vkCreateDescriptorPool) \
	X(vkAllocateDescriptorSets) X(vkUpdateDescriptorSets) X(vkCmdBindDescriptorSets) X(vkCreateQueryPool) X(vkCmdWriteTimestamp) X(vkCmdResetQueryPool) \
	X(vkGetQueryPoolResults) X(vkCmdPipelineBarrier) X(vkCmdWriteAccelerationStructuresPropertiesKHR) X(vkCmdCopyAccelerationStructureKHR)
VKFN_RT(VKFN_DECLARE)

struct RtBlas
{
	VkAccelerationStructureKHR as = VK_NULL_HANDLE;
	VkBuffer buf = VK_NULL_HANDLE; Allocation alloc;
	VkBuffer ibuf = VK_NULL_HANDLE; Allocation ialloc;		// own triangle list (strips and fans of the game converted)
	VkDeviceAddress addr = 0;
	VkDeviceSize bytes = 0;
	uint32_t tris = 0, lastFrame = 0;
	const void* gvb = nullptr; const void* gib = nullptr;	// GPU copies of the game's buffers it was made from
	// what an alpha tested candidate hit needs (see RtRec)
	VkDeviceAddress vbAddr = 0, ibAddr = 0; uint32_t indexFlags = 0;
	bool retired = false;		// in the graveyard (no longer looked up; destroyed once no frame in flight can use it)
	bool queried = false;		// its compacted size was asked for (RtBuild), the answer comes when its frame has finished
};

// A structure being compacted: the copy into the smaller structure is recorded with the next builds (RtBuild)
struct RtCompaction { RtBlas* b; VkAccelerationStructureKHR as; VkBuffer buf; Allocation alloc; VkDeviceSize bytes; };

struct RtKey
{
	const void* vb; const void* ib;
	uint64_t vOff, iOff;
	uint32_t indexCount, numVertices, topology, stride, wide;
	int32_t vertexOffset, minIndex;
	bool operator==(const RtKey& o) const { return memcmp(this, &o, sizeof(*this)) == 0; }
};
struct RtKeyHash { size_t operator()(const RtKey& k) const { const uint8_t* p = (const uint8_t*)&k; uint64_t h = 1469598103934665603ull; for (size_t i = 0; i < sizeof(k); ++i) h = (h ^ p[i]) * 1099511628211ull; return (size_t)h; } };

// one per TLAS instance, read by the shaders (gfx_rt.glsl, RtRec) for alpha tested candidates; std430, 48 bytes
struct RtRec
{
	uint64_t vb, ib;		// vertex data (the same base the BLAS was built from), index data (4 byte aligned; 0 = not indexed)
	uint32_t stride, uvOff;
	uint32_t flags;			// 1: 32 bit indices, 2: indexed, 4: alpha tested with a texture; bits 8-11: alpha function (D3DCMP)
	uint32_t tex;			// index into the texture array of the frame
	float alphaRef;
	uint32_t base;			// added to every index
	uint32_t ibElem;		// 16 bit indices: index of the first one inside the 4 byte aligned address
	float clipMaxZ;			// construction clip plane (when flags & 0x40000u: ignore hits above this world Z)
};
static_assert(sizeof(RtRec) == 48, "RtRec must match gfx_rt.glsl");

struct RtBuildItem
{
	VkAccelerationStructureGeometryKHR geom;
	VkAccelerationStructureBuildRangeInfoKHR range;
	VkAccelerationStructureKHR dst;
	VkDeviceSize scratch;
	bool fast;				// per frame structure: fast build
};

static const uint32_t kRtMaxInstances = 16384;
static const uint32_t kRtMaxTextures = 2048;

struct RtSlot
{
	VkCommandBuffer cmd = VK_NULL_HANDLE;
	bool recorded = false;						// cmd holds builds that go out with the next submit
	VkAccelerationStructureKHR tlas = VK_NULL_HANDLE; VkBuffer tlasBuf = VK_NULL_HANDLE; Allocation tlasAlloc;
	VkBuffer inst = VK_NULL_HANDLE; Allocation instAlloc; VkDeviceAddress instAddr = 0;
	VkBuffer rec = VK_NULL_HANDLE; Allocation recAlloc;
	VkBuffer scratch = VK_NULL_HANDLE; Allocation scratchAlloc; VkDeviceSize scratchSize = 0; VkDeviceAddress scratchAddr = 0;
	VkBuffer tlasScratch = VK_NULL_HANDLE; Allocation tlasScratchAlloc; VkDeviceAddress tlasScratchAddr = 0;
	VkBuffer dyn = VK_NULL_HANDLE; Allocation dynAlloc; VkDeviceSize dynSize = 0, dynCursor = 0, dynWanted = 0; VkDeviceAddress dynAddr = 0;
	std::vector<VkAccelerationStructureKHR> dynAs;		// this slot's per frame structures, destroyed when the slot comes round again
	std::vector<RtBlas*> queried;		// structures whose compacted size this slot's builds asked for (query pool range of the slot)
	VkDescriptorSet set = VK_NULL_HANDLE;
	uint32_t texCount = 0;
	std::unordered_map<GpuTexture*, uint32_t> texIndex;
};

struct RtState
{
	int mode = 0;					// GENERALS_RT: 0 off, 1 sun shadows, 2 + ambient occlusion, 3 + reflections on remake models, 4 + one bounce of sun light on them
	bool read = false;
	bool supported = false;			// the device has acceleration structures and ray queries (and they were enabled)
	bool ready = false;				// everything below was created
	bool capable = false;			// the device could trace rays (probed even when ray tracing is off, for the options menu)
	bool fromOptions = true;		// the mode came from Options.ini (not from GENERALS_RT)
	float sunTan = 0.0047f;			// tangent of the sun's angular radius (GENERALS_RT_SUN_DEG, default 0.27 degrees, the real sun)
	int shadowRays = 2, aoRays = 2, giRays = 1;
	float aoRadius = 0.0f;			// 0: the radius of the screen space occlusion
	float aoGain = 1.6f;
	float blur = 0.5f;				// pixels per tap of the depth aware blur of the visibility image (0 = off)
	float visAccum = 0.2f, aoAccum = 0.1f;	// weight of the new frame in the temporal accumulation (GENERALS_RT_ACCUM=vis,ao; 1 = off)
	int keepMap = -1;				// GENERALS_RT_SHADOWMAP: -1 = only when the remake effects use it, 0 never, 1 always
	bool pbr = true;				// GENERALS_RT_PBR=0: remake models keep their own shadow map lookup
	bool alpha = true;				// GENERALS_RT_ALPHA=0: alpha tested casters are solid (to see what the test does)
	VkDescriptorSetLayout setLayout = VK_NULL_HANDLE;
	VkDescriptorPool pool = VK_NULL_HANDLE;
	VkShaderModule fsRt = VK_NULL_HANDLE;		// gfx_fixed.frag with ray queries (GFX_RT)
	VkShaderModule fsWaterRt[2] = {};			// gfx_water.frag with ray queries (WATER_RT): river, area water
	// the light of the scene as the last remake draw had it (sun, sky, ground, exposure, sky dome share): what the water's rays shade with
	float viewSun[4] = {}, viewSky[4] = {}, viewGround[4] = {}; float viewExposure = 1.0f; bool viewValid = false;
	float waterMirror = 0.55f;		// share of the mirror image beyond Fresnel, for what stands in or beside the water; GENERALS_RT_WATER_MIRROR
	float waterSky = 0.22f;			// the part of that for the open sky; GENERALS_RT_WATER_SKY
	float waterSlope = 0.30f;		// share of the wave slope that tilts the mirror; GENERALS_RT_WATER_SLOPE
	float waterLift = 0.25f;		// the ray starts this far above the surface; GENERALS_RT_WATER_LIFT
	VkPhysicalDeviceAccelerationStructurePropertiesKHR asProps{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_PROPERTIES_KHR };
	RtSlot slots[2];
	std::unordered_map<RtKey, RtBlas*, RtKeyHash> cache;
	std::unordered_map<uint64_t, RtBlas*> dynCache;		// ring buffer draws by content (see RtRecordDraw)
	std::unordered_map<uint64_t, uint32_t> seen;		// content hash -> frame it was last drawn in
	std::vector<std::pair<uint32_t, RtBlas*>> graveyard;		// frame after which a structure may go
	uint64_t cacheBytes = 0, cacheTris = 0;
	uint32_t frame = 0;
	// this frame
	std::vector<VkAccelerationStructureInstanceKHR> instances;
	std::vector<RtRec> recs;
	std::vector<RtBuildItem> builds;
	uint32_t dynDraws = 0, dynTris = 0, staticDraws = 0, newStatic = 0, skipped = 0, alphaDraws = 0, reusedDraws = 0;
	// timing (GENERALS_GPU_TIMING): two timestamps around the builds of each slot
	VkQueryPool query = VK_NULL_HANDLE; bool timing = false; bool queried[2] = {};
	double buildShortest = 1e9, buildSum = 0.0; int buildFrames = 0;
	GpuTexture* visTmp = nullptr;	// blur of the visibility image
	// light pulses (explosions, the remake effects' event lights): their strongest light's shadow is traced (gfx_vk_rt_post.inl)
	float lightRadius = 2.0f;		// GENERALS_RT_LIGHT_RADIUS: radius of the light's sphere (world units), softens its shadows
	int lightRays = 2;				// GENERALS_RT_LIGHT_RAYS
	// temporal accumulation (PASS_RTACCUM): variance clipping (standard deviations, 0 = min/max box only) and reactive weight of the history
	// (GENERALS_RT_CLIP=visClip,visReact,aoClip,aoReact). Generous variance clip + deadzoned reaction stop static geometry from oscillating
	// through the remake models' aoCur/aoPrev cancellation while still letting moving units clear their contact occlusion cleanly.
	float visClip = 0.0f, visReact = 0.0f, aoClip = 1.85f, aoReact = 1.5f;
	// GENERALS_RT=4: the bounce traced at the occlusion's resolution and filtered (RtGiPasses), read by the remake models one frame later.
	// GENERALS_RT_GI_DIRECT=1: the first pass's noisy ray per pixel in their own shader instead. _GI_ACCUM weight, _GI_RANGE ray length.
	bool giDenoised = true;
	float giAccum = 0.1f, giClip = 2.0f, giRange = 120.0f, giBlur = 1.5f;
	GpuTexture* giTmp[2] = {}; GpuTexture* giHist[2] = {};
	int giCur = 0; bool giValid = false; uint32_t giFrame = 0;
	bool lightShadows = true;		// GENERALS_RT_LIGHTS=0: the light pulses keep their raster shadow map (for comparisons)
	// the sun's depth map for the remake effects' particles, traced (RtTraceSunMap); GENERALS_RT_FXMAP texels, 0 = the raster map is kept for them
	int fxMapSize = 1024;
	GpuTexture* fxMap = nullptr;
	float fxVP[16] = {}, fxRange = 1.0f, fxWorld = 1.0f;
	bool fxValid = false;
	// objects just outside the view, drawn into the TLAS only (VkGfx_RtNearbyCasters, W3DScene): GENERALS_RT_NEARBY=0 off; the farthest a
	// shadow is followed from its caster towards the view (world units, GENERALS_RT_NEARBY_REACH)
	bool nearby = true;
	float nearbyReach = 600.0f;
	uint32_t nearbyDraws = 0, nearbyCalls = 0;
	// ---- third pass (docs/RAYTRACING.md): the quality ladder and what it switches ----
	int tier = 2;					// 0 off, 1 shadows, 2 on (the default mix), 3 high, 4 ultra (Options.ini RayTracing, GENERALS_RT)
	int reflRays = 0;				// reflection rays per pixel of a smooth remake surface (0 = no traced reflections); GENERALS_RT_REFL
	bool histFull = false;			// last frame's picture kept at full resolution (high, ultra) instead of half; GENERALS_RT_REFL_FULL
	float reflRough = 0.62f;		// roughest surface that traces its reflection (it fades out over the last quarter); GENERALS_RT_REFL_ROUGH
	float reflGain = 1.0f;			// GENERALS_RT_REFL_GAIN
	float glassF0 = 0.10f;			// least reflectance of smooth non-metals (coated window glass, glaze, solar cells); GENERALS_RT_GLASS
	float reflMin = 0.03f;			// least share of mirrored light a pixel must return to be worth a ray (on 0.03, high 0.015, ultra 0); GENERALS_RT_REFL_MIN
	int bounce = 0;					// one bounce of light, half resolution, filtered: 0 off, 1 on; GENERALS_RT_BOUNCE
	float bounceGain = 1.0f;		// GENERALS_RT_BOUNCE_GAIN: strength of the light that came off a surface (not of the sky's). 1: the rays read last frame's picture, which already holds last frame's bounce, so further bounces come by themselves; more than 1 counted them twice and ran away in closed yards (orange courtyards at night)
	bool water = false;				// the water mirrors the traced scene where remake packs are loaded; GENERALS_RT_WATER
	int lightShadowCount = 1;		// how many of the strongest effect lights trace their shadow; GENERALS_RT_LIGHT_SHADOWS
	// last frame's lit scene with blur levels (rtSceneHist of gfx_rt.glsl), made at the end of every frame (RtSceneHistory)
	GpuTexture* hist = nullptr; VkImageView histView0 = VK_NULL_HANDLE;
	uint32_t histFrame = 0; bool histValid = false; float histPixScale = 0.0f;
} g_rt;
static bool g_rtOnly = false;
static const uint32_t kRtCompactPerSlot = 256;		// compacted size queries per frame

// GPU memory of the ray tracing (GENERALS_RT_BUDGET_MB): the structures are compacted after their build (typically to about half), the
// ones not drawn for a while go first when the budget is reached, and when the structures of what is in view do not fit (or an
// allocation fails) the renderer falls back to the raster shadow map and screen space occlusion for the rest of the session.
struct RtMemory
{
	bool compact = true;			// GENERALS_RT_COMPACT=0: off
	VkQueryPool pool = VK_NULL_HANDLE;
	std::vector<RtBlas*> toQuery;	// built, compacted size not yet asked for
	std::vector<RtCompaction> pending;
	uint64_t savedBytes = 0;		// what compaction gave back so far
	uint32_t compacted = 0;
	VkDeviceSize budget = 0;		// bytes for everything below
	VkDeviceSize fixedBytes = 0;	// TLAS, scratch, instance and record buffers, per frame arenas of both slots
	VkDeviceSize retiredBytes = 0;	// in the graveyard (still allocated)
	VkDeviceSize heap = 0;			// the largest device local heap
	bool fallback = false;			// memory ran short: ray tracing is off for the rest of the session
	uint32_t fallbackFrame = 0;
	bool released = false;			// after a fallback: the fixed buffers were freed
	uint32_t allocFailures = 0, evicted = 0;
} g_rtMem;		// VkGfx_RtCastersOnly: the draws go into the TLAS only

static void RtReadEnv()
{
	if (g_rt.read) return;
	g_rt.read = true;
	// Options.ini RayTracing (VkGfx_Settings::rayTracing; not set = on, mode 2, where the device can trace rays); GENERALS_RT overrides it
	g_rt.tier = g_cfg.rayTracing < 0 ? 2 : std::min(g_cfg.rayTracing, 4);
	g_rt.fromOptions = !getenv("GENERALS_RT");
	if (const char* e = getenv("GENERALS_RT")) g_rt.tier = std::min(std::max(0, atoi(e)), 4);
	// The ladder (third pass): shadows = traced sun shadows; on = and occlusion, reflections (one ray per pixel reading last frame's picture
	// at half resolution), the bounce, traced water, shadows of the four strongest effect lights; high = two reflection rays, the picture
	// at full resolution, more bounce rays; ultra = four reflection rays, more shadow / occlusion / bounce rays. mode keeps its old
	// meaning for the code of the first passes (1 shadows, 2 and occlusion).
	g_rt.mode = std::min(g_rt.tier, 2);
	if (g_rt.tier >= 2)
	{
		g_rt.reflRays = g_rt.tier == 2 ? 1 : (g_rt.tier == 3 ? 2 : 4);
		g_rt.histFull = g_rt.tier >= 3;
		g_rt.bounce = 1; g_rt.water = true; g_rt.lightShadowCount = 4;
		g_rt.giRays = g_rt.tier == 2 ? 4 : (g_rt.tier == 3 ? 4 : 8);
		g_rt.aoRays = 4;
		if (g_rt.tier >= 4) { g_rt.shadowRays = 4; g_rt.aoRays = 4; g_rt.lightRays = 4; }
		g_rt.reflMin = g_rt.tier == 2 ? 0.03f : (g_rt.tier == 3 ? 0.015f : 0.0f);
	}
	if (const char* e = getenv("GENERALS_RT_REFL")) g_rt.reflRays = std::min(std::max(atoi(e), 0), 8);
	if (const char* e = getenv("GENERALS_RT_REFL_FULL")) g_rt.histFull = e[0] != '0';
	if (const char* e = getenv("GENERALS_RT_REFL_ROUGH")) g_rt.reflRough = std::min(std::max((float)atof(e), 0.05f), 1.0f);
	if (const char* e = getenv("GENERALS_RT_REFL_GAIN")) g_rt.reflGain = std::max((float)atof(e), 0.0f);
	if (const char* e = getenv("GENERALS_RT_REFL_MIN")) g_rt.reflMin = std::max((float)atof(e), 0.0f);
	if (const char* e = getenv("GENERALS_RT_GLASS")) g_rt.glassF0 = std::min(std::max((float)atof(e), 0.0f), 1.0f);
	if (const char* e = getenv("GENERALS_RT_BOUNCE")) g_rt.bounce = e[0] != '0' ? 1 : 0;
	if (const char* e = getenv("GENERALS_RT_BOUNCE_GAIN")) g_rt.bounceGain = std::max((float)atof(e), 0.0f);
	if (const char* e = getenv("GENERALS_RT_WATER")) g_rt.water = e[0] != '0';
	if (const char* e = getenv("GENERALS_RT_WATER_MIRROR")) g_rt.waterMirror = std::min(std::max((float)atof(e), 0.0f), 1.0f);
	if (const char* e = getenv("GENERALS_RT_WATER_SLOPE")) g_rt.waterSlope = std::min(std::max((float)atof(e), 0.0f), 2.0f);
	if (const char* e = getenv("GENERALS_RT_WATER_SKY")) g_rt.waterSky = std::min(std::max((float)atof(e), 0.0f), 1.0f);
	if (const char* e = getenv("GENERALS_RT_WATER_LIFT")) g_rt.waterLift = (float)atof(e);
	if (const char* e = getenv("GENERALS_RT_LIGHT_SHADOWS")) g_rt.lightShadowCount = std::min(std::max(atoi(e), 0), 12);
	if (g_rt.tier < 1) { g_rt.reflRays = 0; g_rt.bounce = 0; g_rt.water = false; }
	if (const char* e = getenv("GENERALS_RT_SUN_DEG")) g_rt.sunTan = tanf(std::max(0.0f, (float)atof(e)) * 3.14159265f / 180.0f);
	if (const char* e = getenv("GENERALS_RT_SHADOW_RAYS")) g_rt.shadowRays = std::min(std::max(atoi(e), 1), 16);
	if (const char* e = getenv("GENERALS_RT_AO_RAYS")) g_rt.aoRays = std::min(std::max(atoi(e), 1), 32);
	if (const char* e = getenv("GENERALS_RT_GI_RAYS")) g_rt.giRays = std::min(std::max(atoi(e), 1), 8);
	if (const char* e = getenv("GENERALS_RT_AO_RADIUS")) g_rt.aoRadius = (float)atof(e);
	if (const char* e = getenv("GENERALS_RT_AO_GAIN")) g_rt.aoGain = (float)atof(e);
	if (const char* e = getenv("GENERALS_RT_BLUR")) g_rt.blur = (float)atof(e);
	if (const char* e = getenv("GENERALS_RT_ACCUM")) sscanf(e, "%f,%f", &g_rt.visAccum, &g_rt.aoAccum);
	if (const char* e = getenv("GENERALS_RT_SHADOWMAP")) g_rt.keepMap = atoi(e);
	if (const char* e = getenv("GENERALS_RT_PBR")) g_rt.pbr = e[0] != '0';
	if (const char* e = getenv("GENERALS_RT_ALPHA")) g_rt.alpha = e[0] != '0';
	if (const char* e = getenv("GENERALS_RT_LIGHT_RADIUS")) g_rt.lightRadius = std::max(0.0f, (float)atof(e));
	if (const char* e = getenv("GENERALS_RT_LIGHTS")) g_rt.lightShadows = e[0] != '0';
	if (const char* e = getenv("GENERALS_RT_GI_DIRECT")) g_rt.giDenoised = e[0] == '0';
	if (const char* e = getenv("GENERALS_RT_GI_ACCUM")) g_rt.giAccum = std::min(std::max((float)atof(e), 0.01f), 1.0f);
	if (const char* e = getenv("GENERALS_RT_GI_RANGE")) g_rt.giRange = std::max(1.0f, (float)atof(e));
	if (const char* e = getenv("GENERALS_RT_GI_BLUR")) g_rt.giBlur = std::max(0.0f, (float)atof(e));
	if (const char* e = getenv("GENERALS_RT_CLIP")) sscanf(e, "%f,%f,%f,%f", &g_rt.visClip, &g_rt.visReact, &g_rt.aoClip, &g_rt.aoReact);
	if (const char* e = getenv("GENERALS_RT_NEARBY")) g_rt.nearby = e[0] != '0';
	if (const char* e = getenv("GENERALS_RT_COMPACT")) g_rtMem.compact = e[0] != '0';
	if (const char* e = getenv("GENERALS_RT_BUDGET_MB")) g_rtMem.budget = (VkDeviceSize)std::max(0, atoi(e)) << 20;
	if (const char* e = getenv("GENERALS_RT_NEARBY_REACH")) g_rt.nearbyReach = std::max(0.0f, (float)atof(e));
	if (const char* e = getenv("GENERALS_RT_LIGHT_RAYS")) g_rt.lightRays = std::min(std::max(atoi(e), 1), 8);
	if (const char* e = getenv("GENERALS_RT_FXMAP")) g_rt.fxMapSize = std::min(std::max(atoi(e), 0), 4096);
}

static inline bool RtReady() { return g_rt.ready && B.ready; }
static inline bool RtActive() { return g_rt.ready && B.ready && !g_rtMem.fallback; }
static inline bool RtShadows() { return RtActive() && g_rt.mode >= 1; }
static inline bool RtAo() { return RtActive() && g_rt.mode >= 2; }
static inline bool RtReflections() { return RtActive() && g_rt.reflRays > 0; }
static inline bool RtBounce() { return RtActive() && g_rt.bounce > 0; }
// rays that need the colour of what they hit (every caster's texture goes into the frame's texture array then)
static inline bool RtHitColours() { return g_rt.reflRays > 0 || g_rt.bounce > 0 || g_rt.water; }

// ---- device ---------------------------------------------------------------------------------------------------------------

// Called while the device is set up: adds the extensions and features ray tracing needs when GENERALS_RT asks for it and the device has them.
// The feature structures are static: they must live until vkCreateDevice.
static void RtDeviceSetup(VkPhysicalDevice phys, std::vector<const char*>& ext, VkPhysicalDeviceFeatures2& f2, VkPhysicalDeviceVulkan13Features& f13)
{
	RtReadEnv();
	// probed even with ray tracing off (the options menu offers it only where it works); the device is changed only when it is on
	uint32_t n = 0;
	vkEnumerateDeviceExtensionProperties(phys, nullptr, &n, nullptr);
	std::vector<VkExtensionProperties> props(n);
	vkEnumerateDeviceExtensionProperties(phys, nullptr, &n, props.data());
	auto has = [&](const char* name) { for (auto& p : props) if (!strcmp(p.extensionName, name)) return true; return false; };
	if (!has(VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME) || !has(VK_KHR_RAY_QUERY_EXTENSION_NAME) || !has(VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME))
	{
		if (g_rt.mode > 0) Log("rt: ray tracing %s (mode %d), but the device has no acceleration structures / ray queries: the raster path is used", g_rt.fromOptions ? "on by default or in Options.ini" : "asked for by GENERALS_RT", g_rt.mode);
		return;
	}
	PFN_vkGetPhysicalDeviceFeatures2 getF2 = (PFN_vkGetPhysicalDeviceFeatures2)vkGetInstanceProcAddr(B.instance, "vkGetPhysicalDeviceFeatures2");
	static VkPhysicalDeviceVulkan12Features f12{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES };
	static VkPhysicalDeviceAccelerationStructureFeaturesKHR fas{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR };
	static VkPhysicalDeviceRayQueryFeaturesKHR frq{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR };
	{
		VkPhysicalDeviceVulkan12Features q12{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES };
		VkPhysicalDeviceAccelerationStructureFeaturesKHR qas{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR };
		VkPhysicalDeviceRayQueryFeaturesKHR qrq{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR };
		VkPhysicalDeviceFeatures2 q2{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2 };
		q2.pNext = &q12; q12.pNext = &qas; qas.pNext = &qrq;
		if (getF2) getF2(phys, &q2);
		if (!getF2 || !qas.accelerationStructure || !qrq.rayQuery || !q12.bufferDeviceAddress || !q12.runtimeDescriptorArray || !q12.descriptorBindingPartiallyBound
			|| !q12.descriptorBindingSampledImageUpdateAfterBind || !q12.shaderSampledImageArrayNonUniformIndexing || !q2.features.shaderInt64)
		{
			if (g_rt.mode > 0) Log("rt: a needed feature is missing (as %d, ray query %d, address %d, descriptor indexing %d/%d/%d/%d, int64 %d): ray tracing off", qas.accelerationStructure, qrq.rayQuery,
				q12.bufferDeviceAddress, q12.runtimeDescriptorArray, q12.descriptorBindingPartiallyBound, q12.descriptorBindingSampledImageUpdateAfterBind, q12.shaderSampledImageArrayNonUniformIndexing, q2.features.shaderInt64);
			return;
		}
	}
	g_rt.capable = true;
	if (g_rt.mode <= 0)
	{
		Log("rt: ray tracing off (%s); the device could trace rays", g_rt.fromOptions ? "Options.ini RayTracing" : "GENERALS_RT");
		return;
	}
	f12.bufferDeviceAddress = VK_TRUE; f12.runtimeDescriptorArray = VK_TRUE; f12.descriptorBindingPartiallyBound = VK_TRUE;
	f12.descriptorBindingSampledImageUpdateAfterBind = VK_TRUE; f12.shaderSampledImageArrayNonUniformIndexing = VK_TRUE; f12.descriptorIndexing = VK_TRUE;
	fas.accelerationStructure = VK_TRUE;
	frq.rayQuery = VK_TRUE;
	f2.features.shaderInt64 = VK_TRUE;
	f13.pNext = &f12; f12.pNext = &fas; fas.pNext = &frq; frq.pNext = nullptr;
	ext.push_back(VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME);
	ext.push_back(VK_KHR_RAY_QUERY_EXTENSION_NAME);
	ext.push_back(VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME);
	PFN_vkGetPhysicalDeviceProperties2 getP2 = (PFN_vkGetPhysicalDeviceProperties2)vkGetInstanceProcAddr(B.instance, "vkGetPhysicalDeviceProperties2");
	VkPhysicalDeviceProperties2 p2{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2 };
	p2.pNext = &g_rt.asProps;
	if (getP2) getP2(phys, &p2);
	g_rt.supported = true;
	g_rtAddr = true;		// from here on every buffer and memory block can give its device address (Allocate, CreateBuffer)
}

static VkDeviceAddress RtAddress(VkBuffer b)
{
	VkBufferDeviceAddressInfo ai{ VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO };
	ai.buffer = b;
	return vkGetBufferDeviceAddress(B.device, &ai);
}

static bool RtBuffer(VkDeviceSize size, VkBufferUsageFlags usage, bool host, VkBuffer& buf, Allocation& alloc, VkDeviceAddress* addr = nullptr)
{
	usage |= VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
	bool ok = host ? (CreateBuffer(size, usage, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT | VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, buf, alloc)
		|| CreateBuffer(size, usage, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, buf, alloc))
		: CreateBuffer(size, usage, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, buf, alloc);
	if (!ok) { buf = VK_NULL_HANDLE; return false; }
	if (addr) *addr = RtAddress(buf);
	return true;
}

static void RtFreeBuffer(VkBuffer& b, Allocation& a)
{
	if (b) { vkDestroyBuffer(B.device, b, nullptr); Free(a); b = VK_NULL_HANDLE; }
}

// After the device exists: functions, the descriptor set layout of set 1 (used by the pipeline layout) and the per slot objects.
static bool RtDeviceCreated(const unsigned int* fsRtCode, size_t fsRtBytes)
{
	if (!g_rt.supported) return false;
#define VKFN_LOAD_RT(n) n = (PFN_##n)vkGetDeviceProcAddr(B.device, #n);
	VKFN_RT(VKFN_LOAD_RT)
	if (!vkCreateAccelerationStructureKHR || !vkCmdBuildAccelerationStructuresKHR || !vkGetBufferDeviceAddress) { Log("rt: functions missing"); return false; }

	VkDescriptorSetLayoutBinding lb[5] = {};
	lb[0] = { 0, VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr };
	lb[1] = { 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr };
	lb[2] = { 2, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, kRtMaxTextures, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr };
	lb[3] = { 3, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr };		// GENERALS_RT=4: last frame's filtered bounce
	lb[4] = { 4, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr };		// third pass: last frame's lit scene (rtSceneHist)
	const VkDescriptorBindingFlags late = VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT | VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT;
	VkDescriptorBindingFlags bf[5] = { 0, 0, late, late, late };
	VkDescriptorSetLayoutBindingFlagsCreateInfo bfi{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO };
	bfi.bindingCount = 5; bfi.pBindingFlags = bf;
	VkDescriptorSetLayoutCreateInfo dli{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
	dli.pNext = &bfi; dli.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_UPDATE_AFTER_BIND_POOL_BIT; dli.bindingCount = 5; dli.pBindings = lb;
	if (vkCreateDescriptorSetLayout(B.device, &dli, nullptr, &g_rt.setLayout) != VK_SUCCESS) { Log("rt: descriptor set layout failed"); return false; }
	VkDescriptorPoolSize ps[3] = { { VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR, 2 }, { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 2 }, { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 2 * kRtMaxTextures + 4 } };
	VkDescriptorPoolCreateInfo pci{ VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO };
	pci.flags = VK_DESCRIPTOR_POOL_CREATE_UPDATE_AFTER_BIND_BIT; pci.maxSets = 2; pci.poolSizeCount = 3; pci.pPoolSizes = ps;
	if (vkCreateDescriptorPool(B.device, &pci, nullptr, &g_rt.pool) != VK_SUCCESS) { Log("rt: descriptor pool failed"); return false; }

	VkShaderModuleCreateInfo smi{ VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO };
	smi.codeSize = fsRtBytes; smi.pCode = fsRtCode;
	if (vkCreateShaderModule(B.device, &smi, nullptr, &g_rt.fsRt) != VK_SUCCESS) { Log("rt: shader module failed"); return false; }

	// the TLAS of each slot holds up to kRtMaxInstances instances
	VkAccelerationStructureGeometryKHR tg{ VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR };
	tg.geometryType = VK_GEOMETRY_TYPE_INSTANCES_KHR;
	tg.geometry.instances.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_INSTANCES_DATA_KHR;
	VkAccelerationStructureBuildGeometryInfoKHR tb{ VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR };
	tb.type = VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR; tb.flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR;
	tb.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR; tb.geometryCount = 1; tb.pGeometries = &tg;
	VkAccelerationStructureBuildSizesInfoKHR tsz{ VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR };
	const uint32_t maxInst = kRtMaxInstances;
	vkGetAccelerationStructureBuildSizesKHR(B.device, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &tb, &maxInst, &tsz);

	VkCommandBufferAllocateInfo cai{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO };
	cai.commandPool = B.pool; cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY; cai.commandBufferCount = 1;
	for (int s = 0; s < 2; ++s)
	{
		RtSlot& S = g_rt.slots[s];
		if (vkAllocateCommandBuffers(B.device, &cai, &S.cmd) != VK_SUCCESS) return false;
		if (!RtBuffer(tsz.accelerationStructureSize, VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR, false, S.tlasBuf, S.tlasAlloc)) return false;
		VkAccelerationStructureCreateInfoKHR aci{ VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR };
		aci.buffer = S.tlasBuf; aci.size = tsz.accelerationStructureSize; aci.type = VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR;
		if (vkCreateAccelerationStructureKHR(B.device, &aci, nullptr, &S.tlas) != VK_SUCCESS) return false;
		if (!RtBuffer(tsz.buildScratchSize + 256, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, false, S.tlasScratch, S.tlasScratchAlloc, &S.tlasScratchAddr)) return false;
		if (!RtBuffer((VkDeviceSize)kRtMaxInstances * sizeof(VkAccelerationStructureInstanceKHR), VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR, true, S.inst, S.instAlloc, &S.instAddr)) return false;
		if (!RtBuffer((VkDeviceSize)kRtMaxInstances * sizeof(RtRec), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, true, S.rec, S.recAlloc)) return false;
		S.scratchSize = 64ull << 20;
		if (!RtBuffer(S.scratchSize, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, false, S.scratch, S.scratchAlloc, &S.scratchAddr)) return false;
		S.dynSize = 32ull << 20;
		if (!RtBuffer(S.dynSize, VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR, false, S.dyn, S.dynAlloc, &S.dynAddr)) return false;
		g_rtMem.fixedBytes += tsz.accelerationStructureSize + tsz.buildScratchSize + 256 + (VkDeviceSize)kRtMaxInstances * (sizeof(VkAccelerationStructureInstanceKHR) + sizeof(RtRec))
			+ S.scratchSize + S.dynSize;
		VkDescriptorSetVariableDescriptorCountAllocateInfo* none = nullptr; (void)none;
		VkDescriptorSetAllocateInfo dai{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO };
		dai.descriptorPool = g_rt.pool; dai.descriptorSetCount = 1; dai.pSetLayouts = &g_rt.setLayout;
		if (vkAllocateDescriptorSets(B.device, &dai, &S.set) != VK_SUCCESS) return false;
		VkWriteDescriptorSetAccelerationStructureKHR wa{ VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_ACCELERATION_STRUCTURE_KHR };
		wa.accelerationStructureCount = 1; wa.pAccelerationStructures = &S.tlas;
		VkDescriptorBufferInfo bi{ S.rec, 0, VK_WHOLE_SIZE };
		VkWriteDescriptorSet w[2] = { { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET }, { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET } };
		w[0].pNext = &wa; w[0].dstSet = S.set; w[0].dstBinding = 0; w[0].descriptorCount = 1; w[0].descriptorType = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR;
		w[1].dstSet = S.set; w[1].dstBinding = 1; w[1].descriptorCount = 1; w[1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER; w[1].pBufferInfo = &bi;
		vkUpdateDescriptorSets(B.device, 2, w, 0, nullptr);
	}
	{
		const char* e = getenv("GENERALS_GPU_TIMING");
		if (e && e[0] != '0' && vkCreateQueryPool)
		{
			VkQueryPoolCreateInfo qi{ VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO };
			qi.queryType = VK_QUERY_TYPE_TIMESTAMP; qi.queryCount = 4;
			g_rt.timing = vkCreateQueryPool(B.device, &qi, nullptr, &g_rt.query) == VK_SUCCESS;
		}
	}
	// compacted size queries (two ranges, one per slot) and the memory budget
	if (g_rtMem.compact && vkCmdWriteAccelerationStructuresPropertiesKHR && vkCmdCopyAccelerationStructureKHR)
	{
		VkQueryPoolCreateInfo qi{ VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO };
		qi.queryType = VK_QUERY_TYPE_ACCELERATION_STRUCTURE_COMPACTED_SIZE_KHR; qi.queryCount = 2 * kRtCompactPerSlot;
		if (vkCreateQueryPool(B.device, &qi, nullptr, &g_rtMem.pool) != VK_SUCCESS) { g_rtMem.pool = VK_NULL_HANDLE; g_rtMem.compact = false; }
	}
	else g_rtMem.compact = false;
	{
		PFN_vkGetPhysicalDeviceMemoryProperties getMp = (PFN_vkGetPhysicalDeviceMemoryProperties)vkGetInstanceProcAddr(B.instance, "vkGetPhysicalDeviceMemoryProperties");
		VkPhysicalDeviceMemoryProperties mp{};
		if (getMp) getMp(B.phys, &mp);
		for (uint32_t i = 0; i < mp.memoryHeapCount; ++i)
			if (mp.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) g_rtMem.heap = std::max(g_rtMem.heap, mp.memoryHeaps[i].size);
		if (!g_rtMem.budget) g_rtMem.budget = std::min<VkDeviceSize>(1024ull << 20, g_rtMem.heap ? g_rtMem.heap / 8 : (512ull << 20));
	}
	g_rt.ready = true;
	Log("rt: memory: budget %.0f MB (device local heap %.0f MB), fixed buffers %.0f MB, compaction %s", g_rtMem.budget / 1048576.0, g_rtMem.heap / 1048576.0,
		g_rtMem.fixedBytes / 1048576.0, g_rtMem.compact ? "on" : "off");
	Log("rt: ladder: %s; reflections %d ray(s) per pixel (last frame's picture at %s resolution), bounce %s (%d rays), traced water %s, %d effect light shadows",
		g_rt.tier >= 4 ? "ultra" : g_rt.tier == 3 ? "high" : g_rt.tier == 2 ? "on" : "shadows", g_rt.reflRays, g_rt.histFull ? "full" : "half", g_rt.bounce ? "on" : "off", g_rt.giRays,
		g_rt.water ? "on" : "off", g_rt.lightShadowCount);
	Log("rt: ray tracing on (mode %d from %s): TLAS %u instances (%.1f MB), sun radius %.3f degrees, %d shadow rays, %d occlusion rays, %s",
		g_rt.mode, g_rt.fromOptions ? "Options.ini RayTracing (default on)" : "GENERALS_RT", kRtMaxInstances, tsz.accelerationStructureSize / 1048576.0, atanf(g_rt.sunTan) * 180.0f / 3.14159265f, g_rt.shadowRays, g_rt.aoRays,
		g_rt.pbr ? "remake models trace their own sun rays" : "remake models keep their shadow map lookup");
	return true;
}

// ---- recording ------------------------------------------------------------------------------------------------------------

static uint32_t RtUvOffset(DWORD fvf, int set)
{
	UINT off = 0;
	const DWORD pos = fvf & 0xE;
	if (pos == 0x4) off = 16;
	else if (pos >= 0x2) off = 12 + (pos > 0x2 ? ((pos - 4) / 2) * 4 : 0);
	if (fvf & 0x10) off += 12;
	if (fvf & 0x20) off += 4;
	if (fvf & 0x40) off += 4;
	if (fvf & 0x80) off += 4;
	for (int i = 0; i < set; ++i) off += TexcoordSize(fvf, i);
	return off;
}

// Triangle list of a draw (uint32): index k of the list -> vertex. idx may be null (not indexed). sub is taken from every index.
// Returns the number of triangles; with out == null only counts.
static uint32_t RtList(uint32_t* out, const void* idx, uint32_t count, bool wide, uint32_t topology, int32_t sub)
{
	auto at = [&](uint32_t k) -> uint32_t { return (idx ? (wide ? ((const uint32_t*)idx)[k] : (uint32_t)((const uint16_t*)idx)[k]) : k) - (uint32_t)sub; };
	uint32_t t = 0;
	if (topology == VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST)
	{
		const uint32_t n = count / 3;
		if (out) for (uint32_t i = 0; i < n * 3; ++i) out[i] = at(i);
		return n;
	}
	if (count < 3) return 0;
	for (uint32_t i = 0; i + 2 < count; ++i)
	{
		uint32_t a, b, c;
		if (topology == VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP) { a = at(i); b = at(i + 1); c = at(i + 2); if (i & 1) std::swap(a, b); }
		else { a = at(0); b = at(i + 1); c = at(i + 2); }
		if (a == b || b == c || a == c) continue;		// strips stitched with degenerate triangles
		if (out) { out[3 * t] = a; out[3 * t + 1] = b; out[3 * t + 2] = c; }
		++t;
	}
	return t;
}

static uint32_t RtTexture(GpuTexture* t)
{
	RtSlot& S = g_rt.slots[B.slot];
	auto it = S.texIndex.find(t);
	if (it != S.texIndex.end()) return it->second;
	if (S.texCount >= kRtMaxTextures) return ~0u;
	const uint32_t i = S.texCount++;
	S.texIndex[t] = i;
	VkDescriptorImageInfo ii{ GetSampler(2, 2, 2, 1, 1, 1), t->view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
	VkWriteDescriptorSet w{ VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET };
	w.dstSet = S.set; w.dstBinding = 2; w.dstArrayElement = i; w.descriptorCount = 1; w.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER; w.pImageInfo = &ii;
	vkUpdateDescriptorSets(B.device, 1, &w, 0, nullptr);
	return i;
}

static VkDeviceSize RtAlign(VkDeviceSize v, VkDeviceSize a) { return (v + a - 1) & ~(a - 1); }

// structures kept across frames: fast to trace, and compacted after their build
static VkBuildAccelerationStructureFlagsKHR RtStaticBuildFlags()
{
	return VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR | (g_rtMem.compact ? VK_BUILD_ACCELERATION_STRUCTURE_ALLOW_COMPACTION_BIT_KHR : 0);
}

static VkAccelerationStructureBuildSizesInfoKHR RtSizes(const VkAccelerationStructureGeometryKHR& g, uint32_t tris, bool fast)
{
	VkAccelerationStructureBuildGeometryInfoKHR bi{ VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR };
	bi.type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
	bi.flags = fast ? VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_BUILD_BIT_KHR : RtStaticBuildFlags();
	bi.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR; bi.geometryCount = 1; bi.pGeometries = &g;
	VkAccelerationStructureBuildSizesInfoKHR sz{ VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR };
	vkGetAccelerationStructureBuildSizesKHR(B.device, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &bi, &tris, &sz);
	return sz;
}

// The world matrix of the game (row vectors, D3D) as the 3x4 matrix of an instance (column vectors).
static void RtTransform(const float* W, VkTransformMatrixKHR& t)
{
	for (int r = 0; r < 3; ++r) { t.matrix[r][0] = W[r]; t.matrix[r][1] = W[4 + r]; t.matrix[r][2] = W[8 + r]; t.matrix[r][3] = W[12 + r]; }
}

// A structure of its own (kept across frames) for geometry g; its build goes into this frame's build command buffer.
static bool RtMakeBlas(RtBlas* b, const VkAccelerationStructureGeometryKHR& g, uint32_t tris)
{
	const VkAccelerationStructureBuildSizesInfoKHR sz = RtSizes(g, tris, false);
	if (!RtBuffer(sz.accelerationStructureSize, VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR, false, b->buf, b->alloc)) { ++g_rtMem.allocFailures; return false; }
	VkAccelerationStructureCreateInfoKHR aci{ VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR };
	aci.buffer = b->buf; aci.size = sz.accelerationStructureSize; aci.type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
	if (vkCreateAccelerationStructureKHR(B.device, &aci, nullptr, &b->as) != VK_SUCCESS) { b->as = VK_NULL_HANDLE; return false; }
	VkAccelerationStructureDeviceAddressInfoKHR ai{ VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR };
	ai.accelerationStructure = b->as;
	b->addr = vkGetAccelerationStructureDeviceAddressKHR(B.device, &ai);
	b->bytes = sz.accelerationStructureSize; b->tris = tris;
	RtBuildItem bi{};
	bi.geom = g; bi.range = { tris, 0, 0, 0 }; bi.dst = b->as; bi.scratch = sz.buildScratchSize; bi.fast = false;
	g_rt.builds.push_back(bi);
	g_rt.cacheBytes += b->bytes; g_rt.cacheTris += tris; ++g_rt.newStatic;
	if (g_rtMem.compact) g_rtMem.toQuery.push_back(b);
	return true;
}

// 64 bit hash of the positions (first 12 bytes of every vertex) and of the triangle list of a ring buffer draw
static uint64_t RtHash(const uint8_t* v, uint32_t n, uint32_t stride, const void* idx, uint32_t ni, bool wide, uint32_t topology)
{
	uint64_t h = 0x9E3779B97F4A7C15ull ^ ((uint64_t)n << 32) ^ ni ^ ((uint64_t)topology << 56);
	auto mix = [&](uint64_t x) { h ^= x * 0xFF51AFD7ED558CCDull; h = (h << 29 | h >> 35) * 0xC4CEB9FE1A85EC53ull; };
	for (uint32_t i = 0; i < n; ++i, v += stride) { uint64_t a; uint32_t b; memcpy(&a, v, 8); memcpy(&b, v + 8, 4); mix(a); mix(b); }
	if (idx)
	{
		const uint8_t* p = (const uint8_t*)idx;
		const size_t bytes = (size_t)ni * (wide ? 4 : 2);
		size_t i = 0;
		for (; i + 8 <= bytes; i += 8) { uint64_t a; memcpy(&a, p + i, 8); mix(a); }
		for (; i < bytes; ++i) mix(p[i]);
	}
	return h;
}

// One opaque draw of the 3D scene (called next to RecordCaster). direct: the draw reads the GPU copies gvb / gib of the game's static buffers
// (vbuf / ibuf are those copies), else vbuf is the ring buffer. cpuIndices: the draw's indices in memory (null when not indexed).
static void RtRecordDraw(const float* world, bool alphaTest, uint32_t alphaFunc, float alphaRef, GpuTexture* tex0, int texSet,
	bool direct, const void* gvb, const void* gib, VkBuffer vbuf, VkBuffer ibuf, VkDeviceSize vOff, VkDeviceSize iOff, int32_t vertexOffset,
	uint32_t numVertices, uint32_t indexCount, int wide, uint32_t topology, uint32_t fvf, uint32_t stride, int minIndex, const void* cpuIndices,
	const void* cpuVertices, bool constructClip = false, float constructMaxZ = 0.0f)
{
	if (!RtActive() || numVertices < 3 || (fvf & 0xE) < 0x2 || (fvf & 0xE) == 0x4) return;
	if (g_rt.instances.size() >= kRtMaxInstances) { ++g_rt.skipped; return; }
	if (world[12] != world[12]) return;		// NaN
	RtBlas* blas = nullptr;
	VkDeviceAddress recVb = 0, recIb = 0; uint32_t recFlags = 0;
	RtBlas dynTmp;		// per frame structure: only its address is used below
	if (direct)
	{
		RtKey k;
		memset(&k, 0, sizeof(k));
		k.vb = gvb; k.ib = indexCount ? gib : nullptr; k.vOff = vOff; k.iOff = indexCount ? iOff : 0; k.indexCount = indexCount; k.numVertices = numVertices;
		k.topology = topology; k.stride = stride; k.wide = (uint32_t)wide; k.vertexOffset = indexCount ? vertexOffset : 0; k.minIndex = indexCount ? minIndex : 0;
		auto it = g_rt.cache.find(k);
		if (it != g_rt.cache.end())
			blas = it->second;
		else
		{
			// a new mesh: its BLAS is built in this frame's build command buffer, before the TLAS that uses it
			RtBlas* b = new RtBlas();
			b->gvb = gvb; b->gib = k.ib;
			const VkDeviceAddress vbA = RtAddress(vbuf);
			VkAccelerationStructureGeometryKHR g{ VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR };
			g.geometryType = VK_GEOMETRY_TYPE_TRIANGLES_KHR;
			auto& tr = g.geometry.triangles;
			tr.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR;
			tr.vertexFormat = VK_FORMAT_R32G32B32_SFLOAT; tr.vertexStride = stride;
			uint32_t tris = 0;
			if (indexCount)
			{
				tr.vertexData.deviceAddress = vbA + (VkDeviceSize)vertexOffset * stride;
				tr.maxVertex = (uint32_t)minIndex + numVertices - 1;
				if (topology == VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST)
				{
					tris = indexCount / 3;
					tr.indexType = wide ? VK_INDEX_TYPE_UINT32 : VK_INDEX_TYPE_UINT16;
					tr.indexData.deviceAddress = RtAddress(ibuf) + iOff;
					b->ibAddr = tr.indexData.deviceAddress; b->indexFlags = 2u | (wide ? 1u : 0u);
				}
				else
				{
					tris = RtList(nullptr, cpuIndices, indexCount, wide != 0, topology, 0);
					VkDeviceAddress a = 0;
					if (tris && RtBuffer((VkDeviceSize)tris * 12, VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, true, b->ibuf, b->ialloc, &a))
						RtList((uint32_t*)b->ialloc.mapped, cpuIndices, indexCount, wide != 0, topology, 0);
					else tris = 0;
					tr.indexType = VK_INDEX_TYPE_UINT32; tr.indexData.deviceAddress = a;
					b->ibAddr = a; b->indexFlags = 3u;
				}
			}
			else
			{
				tr.vertexData.deviceAddress = vbA + vOff;
				tr.maxVertex = numVertices - 1;
				if (topology == VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST) { tris = numVertices / 3; tr.indexType = VK_INDEX_TYPE_NONE_KHR; b->indexFlags = 0; }
				else
				{
					tris = RtList(nullptr, nullptr, numVertices, false, topology, 0);
					VkDeviceAddress a = 0;
					if (tris && RtBuffer((VkDeviceSize)tris * 12, VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, true, b->ibuf, b->ialloc, &a))
						RtList((uint32_t*)b->ialloc.mapped, nullptr, numVertices, false, topology, 0);
					else tris = 0;
					tr.indexType = VK_INDEX_TYPE_UINT32; tr.indexData.deviceAddress = a;
					b->ibAddr = a; b->indexFlags = 3u;
				}
			}
			b->vbAddr = tr.vertexData.deviceAddress;
			b->tris = tris;
			if (tris) RtMakeBlas(b, g, tris);
			g_rt.cache[k] = b;
			blas = b;
		}
		if (!blas || !blas->as) return;
		blas->lastFrame = g_rt.frame;
		recVb = blas->vbAddr; recFlags = blas->indexFlags;
		recIb = blas->ibAddr;
		++g_rt.staticDraws;
	}
	else
	{
		// ring buffer draw: a structure for this frame only. The indices are written once more into the ring as a triangle list of 32 bit
		// indices relative to the first copied vertex (the ring copy starts at minIndex).
		RtSlot& S = g_rt.slots[B.slot];
		const VkDeviceAddress ringA = RtAddress(vbuf);
		VkAccelerationStructureGeometryKHR g{ VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR };
		g.geometryType = VK_GEOMETRY_TYPE_TRIANGLES_KHR;
		auto& tr = g.geometry.triangles;
		tr.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR;
		tr.vertexFormat = VK_FORMAT_R32G32B32_SFLOAT; tr.vertexStride = stride; tr.maxVertex = numVertices - 1;
		tr.vertexData.deviceAddress = ringA + vOff;
		uint32_t tris = 0;
		if (!indexCount && topology == VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST) { tris = numVertices / 3; tr.indexType = VK_INDEX_TYPE_NONE_KHR; recFlags = 0; }
		else
		{
			const uint32_t n = indexCount ? indexCount : numVertices;
			tris = RtList(nullptr, indexCount ? cpuIndices : nullptr, n, wide != 0, topology, indexCount ? minIndex : 0);
			const VkDeviceSize off = tris ? RingTake((VkDeviceSize)tris * 12, 16) : ~0ull;
			if (off == ~0ull) { ++g_rt.skipped; return; }
			RtList((uint32_t*)((char*)B.ringAlloc.mapped + off), indexCount ? cpuIndices : nullptr, n, wide != 0, topology, indexCount ? minIndex : 0);
			tr.indexType = VK_INDEX_TYPE_UINT32; tr.indexData.deviceAddress = ringA + off;
			recIb = ringA + off; recFlags = 3u;
		}
		if (!tris) return;
		recVb = tr.vertexData.deviceAddress;
		// Ring draws whose content does not change (the height map tiles, which the game writes again every frame; units standing still
		// that are skinned on the CPU) get a structure of their own once the same content came twice in a row. Animated ones are built
		// for the frame.
		{
			// hashed from the game's own copies in system memory: the ring buffer is write combined, reading it back costs 100 ms a frame
			const uint64_t h = RtHash((const uint8_t*)cpuVertices, numVertices, stride, indexCount ? cpuIndices : nullptr, indexCount, wide != 0, topology) ^ ((uint64_t)(uint32_t)minIndex * 0x9E3779B97F4A7C15ull);
			auto it = g_rt.dynCache.find(h);
			if (it != g_rt.dynCache.end())
			{
				it->second->lastFrame = g_rt.frame;
				blas = it->second;
				++g_rt.reusedDraws;
			}
			else
			{
				auto seen = g_rt.seen.find(h);
				if (seen != g_rt.seen.end() && seen->second + 1 == g_rt.frame)
				{
					RtBlas* b = new RtBlas();
					if (RtMakeBlas(b, g, tris)) { b->lastFrame = g_rt.frame; g_rt.dynCache[h] = b; blas = b; ++g_rt.reusedDraws; }
					else delete b;
				}
				g_rt.seen[h] = g_rt.frame;
			}
		}
		if (blas) ++g_rt.dynDraws;
		else
		{
		const VkAccelerationStructureBuildSizesInfoKHR sz = RtSizes(g, tris, true);
		const VkDeviceSize at = RtAlign(S.dynCursor, 256);
		if (at + sz.accelerationStructureSize > S.dynSize)
		{
			S.dynWanted = std::max(S.dynWanted, (at + sz.accelerationStructureSize) * 2);		// bigger next time this slot comes round
			++g_rt.skipped;
			return;
		}
		VkAccelerationStructureCreateInfoKHR aci{ VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR };
		aci.buffer = S.dyn; aci.offset = at; aci.size = sz.accelerationStructureSize; aci.type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
		VkAccelerationStructureKHR as = VK_NULL_HANDLE;
		if (vkCreateAccelerationStructureKHR(B.device, &aci, nullptr, &as) != VK_SUCCESS) { ++g_rt.skipped; return; }
		S.dynCursor = at + sz.accelerationStructureSize;
		S.dynAs.push_back(as);
		RtBuildItem bi{};
		bi.geom = g; bi.range = { tris, 0, 0, 0 }; bi.dst = as; bi.scratch = sz.buildScratchSize; bi.fast = true;
		g_rt.builds.push_back(bi);
		VkAccelerationStructureDeviceAddressInfoKHR ai{ VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR };
		ai.accelerationStructure = as;
		dynTmp.addr = vkGetAccelerationStructureDeviceAddressKHR(B.device, &ai);
		blas = &dynTmp;
		++g_rt.dynDraws; g_rt.dynTris += tris;
		{
			static int listed = 0;
			if (g_rt.frame == 400 && listed < 80) { ++listed; Log("rt: per frame draw: fvf %03X stride %u vertices %u indices %u triangles %u topology %u alpha %d world %.0f %.0f %.0f", fvf, stride, numVertices, indexCount, tris, topology, (int)alphaTest, world[12], world[13], world[14]); }
		}
		}
	}

	VkAccelerationStructureInstanceKHR in{};
	RtTransform(world, in.transform);
	in.instanceCustomIndex = 0; in.mask = 0xFF; in.instanceShaderBindingTableRecordOffset = 0;
	RtRec r{};
	r.vb = recVb; r.stride = stride;
	r.flags = recFlags;
	if (recFlags & 2u)
	{
		if (recFlags & 1u) r.ib = recIb;
		else { r.ib = recIb & ~3ull; r.ibElem = (uint32_t)((recIb & 3ull) / 2); }
	}
	const bool texUsable = tex0 && !tex0->renderTarget && tex0->view && (int)((fvf >> 8) & 0xF) > texSet;
	const bool texOk = g_rt.alpha && alphaTest && texUsable;
	uint32_t ti = (texOk || (RtHitColours() && texUsable)) ? RtTexture(tex0) : ~0u;
	if (ti != ~0u)
	{
		// the base colour at a hit (GENERALS_RT=3, one bounce of sun light): texture, its coordinates, sRGB or not
		const VkFormat f = tex0->format;
		const bool srgb = f == VK_FORMAT_B8G8R8A8_SRGB || f == VK_FORMAT_BC1_RGBA_SRGB_BLOCK || f == VK_FORMAT_BC2_SRGB_BLOCK || f == VK_FORMAT_BC3_SRGB_BLOCK || f == VK_FORMAT_R8G8B8A8_SRGB;
		r.flags |= 0x10000u | (srgb ? 0x20000u : 0u);
		r.tex = ti; r.uvOff = RtUvOffset(fvf, texSet);
	}
	if (texOk && ti != ~0u && alphaFunc != 8)		// D3DCMP_ALWAYS: nothing is cut
	{
		r.flags |= 4u | ((alphaFunc & 15u) << 8);
		r.tex = ti; r.alphaRef = alphaRef; r.uvOff = RtUvOffset(fvf, texSet);
		in.flags = VK_GEOMETRY_INSTANCE_TRIANGLE_FACING_CULL_DISABLE_BIT_KHR | VK_GEOMETRY_INSTANCE_FORCE_NO_OPAQUE_BIT_KHR;
		++g_rt.alphaDraws;
		static int listed = 0;
		if (g_rt.frame == 400 && listed < 40) { ++listed; Log("rt: alpha tested caster: fvf %03X %s, %u vertices %u indices, texture %ux%u, function %u reference %.2f, world %.0f %.0f %.0f", fvf, direct ? "static" : "ring", numVertices, indexCount, tex0->width, tex0->height, alphaFunc, alphaRef, world[12], world[13], world[14]); }
	}
	else
		in.flags = VK_GEOMETRY_INSTANCE_TRIANGLE_FACING_CULL_DISABLE_BIT_KHR | VK_GEOMETRY_INSTANCE_FORCE_OPAQUE_BIT_KHR;
	if (constructClip)
	{
		r.flags |= 0x40000u;
		r.clipMaxZ = constructMaxZ;
		in.flags = VK_GEOMETRY_INSTANCE_TRIANGLE_FACING_CULL_DISABLE_BIT_KHR | VK_GEOMETRY_INSTANCE_FORCE_NO_OPAQUE_BIT_KHR;
	}
	in.accelerationStructureReference = blas->addr;
	g_rt.instances.push_back(in);
	g_rt.recs.push_back(r);
}

// A structure is no longer looked up; it is destroyed once no frame in flight can use it (RtSlotBegin).
static void RtRetire(RtBlas* b)
{
	if (b->retired) return;
	b->retired = true;
	g_rtMem.retiredBytes += b->bytes;
	if (!b->queried)
	{
		auto it = std::find(g_rtMem.toQuery.begin(), g_rtMem.toQuery.end(), b);
		if (it != g_rtMem.toQuery.end()) g_rtMem.toQuery.erase(it);
	}
	g_rt.graveyard.push_back({ g_rt.frame + 4, b });
}

// A GPU copy of a game buffer goes away: its structures are not looked up again and are destroyed once no frame in flight can use them.
static void RtOnBufferReleased(const void* g)
{
	if (!g_rt.ready || g_rt.cache.empty()) return;
	for (auto it = g_rt.cache.begin(); it != g_rt.cache.end(); )
	{
		if (it->second->gvb == g || it->second->gib == g)
		{
			RtRetire(it->second);
			it = g_rt.cache.erase(it);
		}
		else ++it;
	}
}

static void RtDestroyBlas(RtBlas* b)
{
	if (b->as) vkDestroyAccelerationStructureKHR(B.device, b->as, nullptr);
	g_rt.cacheBytes -= b->bytes; g_rt.cacheTris -= b->tris;
	if (b->retired) g_rtMem.retiredBytes -= b->bytes;
	RtFreeBuffer(b->buf, b->alloc);
	RtFreeBuffer(b->ibuf, b->ialloc);
	delete b;
}

static void RtBarrier(VkCommandBuffer cb, VkPipelineStageFlags src, VkAccessFlags srcA, VkPipelineStageFlags dst, VkAccessFlags dstA)
{
	VkMemoryBarrier mb{ VK_STRUCTURE_TYPE_MEMORY_BARRIER };
	mb.srcAccessMask = srcA; mb.dstAccessMask = dstA;
	vkCmdPipelineBarrier(cb, src, dst, 0, 1, &mb, 0, nullptr, 0, nullptr);
}

// Memory ran short (or the budget cannot hold what is in view): everything goes back to the raster path for the rest of the session.
static void RtFallBack(const char* why)
{
	if (g_rtMem.fallback) return;
	g_rtMem.fallback = true; g_rtMem.fallbackFrame = g_rt.frame;
	Log("rt: %s: ray tracing OFF for the rest of the session, the raster shadow map and screen space occlusion take over (structures %.0f MB, fixed %.0f MB, budget %.0f MB, %u allocation failures)",
		why, (g_rt.cacheBytes - g_rtMem.retiredBytes) / 1048576.0, g_rtMem.fixedBytes / 1048576.0, g_rtMem.budget / 1048576.0, g_rtMem.allocFailures);
	for (auto& kv : g_rt.cache) RtRetire(kv.second);
	g_rt.cache.clear();
	for (auto& kv : g_rt.dynCache) RtRetire(kv.second);
	g_rt.dynCache.clear();
	for (RtCompaction& c : g_rtMem.pending) { vkDestroyAccelerationStructureKHR(B.device, c.as, nullptr); RtFreeBuffer(c.buf, c.alloc); }
	g_rtMem.pending.clear();
	g_rtMem.toQuery.clear();
	g_rtOnly = false;
}

// Over the budget: the structures not drawn in the last frames go first, the longest unused first, down to 85 % of the budget. When
// what is in view does not fit even then, ray tracing falls back to the raster path.
static void RtKeepBudget()
{
	const VkDeviceSize live = g_rt.cacheBytes - g_rtMem.retiredBytes + g_rtMem.fixedBytes;
	if (live <= g_rtMem.budget) return;
	std::vector<std::pair<uint32_t, RtBlas*>> lru;
	for (auto& kv : g_rt.cache) if (kv.second->lastFrame + 2 < g_rt.frame) lru.push_back({ kv.second->lastFrame, kv.second });
	for (auto& kv : g_rt.dynCache) if (kv.second->lastFrame + 2 < g_rt.frame) lru.push_back({ kv.second->lastFrame, kv.second });
	std::sort(lru.begin(), lru.end(), [](const std::pair<uint32_t, RtBlas*>& a, const std::pair<uint32_t, RtBlas*>& b) { return a.first < b.first; });
	const VkDeviceSize target = g_rtMem.budget / 100 * 85;
	VkDeviceSize now = live;
	std::vector<RtBlas*> victims;
	for (auto& e : lru)
	{
		if (now <= target) break;
		victims.push_back(e.second);
		now -= std::min(now, e.second->bytes);
	}
	std::sort(victims.begin(), victims.end());
	for (auto it = g_rt.cache.begin(); it != g_rt.cache.end(); )
		if (std::binary_search(victims.begin(), victims.end(), it->second)) { RtRetire(it->second); it = g_rt.cache.erase(it); } else ++it;
	for (auto it = g_rt.dynCache.begin(); it != g_rt.dynCache.end(); )
		if (std::binary_search(victims.begin(), victims.end(), it->second)) { RtRetire(it->second); it = g_rt.dynCache.erase(it); } else ++it;
	g_rtMem.evicted += (uint32_t)victims.size();
	if (now > g_rtMem.budget)
		RtFallBack("the structures of what is in view do not fit the memory budget");
}

// Records the builds of this frame (new static structures, the per frame structures, then the TLAS over every instance so far) into the
// slot's build command buffer. Called right before the frame's command buffer is submitted (PresentFrame, and a mid frame read back);
// returns the command buffer to submit in front of it, or null.
static VkCommandBuffer RtBuild()
{
	if (!RtActive()) return VK_NULL_HANDLE;
	RtSlot& S = g_rt.slots[B.slot];
	vkResetCommandBuffer(S.cmd, 0);
	VkCommandBufferBeginInfo bi{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
	bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
	vkBeginCommandBuffer(S.cmd, &bi);
	RtBarrier(S.cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT);
	if (g_rt.timing)
	{
		vkCmdResetQueryPool(S.cmd, g_rt.query, (uint32_t)B.slot * 2, 2);
		vkCmdWriteTimestamp(S.cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, g_rt.query, (uint32_t)B.slot * 2);
	}
	// structures whose compacted size came back (RtSlotBegin): copied into their smaller structure; the old one goes to the graveyard (this
	// frame's instances may still point at it)
	if (!g_rtMem.pending.empty())
	{
		for (RtCompaction& c : g_rtMem.pending)
		{
			if (c.b->retired) { vkDestroyAccelerationStructureKHR(B.device, c.as, nullptr); RtFreeBuffer(c.buf, c.alloc); continue; }
			VkCopyAccelerationStructureInfoKHR ci{ VK_STRUCTURE_TYPE_COPY_ACCELERATION_STRUCTURE_INFO_KHR };
			ci.src = c.b->as; ci.dst = c.as; ci.mode = VK_COPY_ACCELERATION_STRUCTURE_MODE_COMPACT_KHR;
			vkCmdCopyAccelerationStructureKHR(S.cmd, &ci);
			RtBlas* old = new RtBlas();
			old->as = c.b->as; old->buf = c.b->buf; old->alloc = c.b->alloc; old->bytes = c.b->bytes;
			c.b->as = c.as; c.b->buf = c.buf; c.b->alloc = c.alloc; c.b->bytes = c.bytes;
			VkAccelerationStructureDeviceAddressInfoKHR ai{ VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR };
			ai.accelerationStructure = c.as;
			c.b->addr = vkGetAccelerationStructureDeviceAddressKHR(B.device, &ai);
			g_rt.cacheBytes += c.bytes;		// the old one's bytes leave when it is destroyed
			g_rtMem.savedBytes += old->bytes - c.bytes; ++g_rtMem.compacted;
			RtRetire(old);
		}
		g_rtMem.pending.clear();
		RtBarrier(S.cmd, VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR, VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR,
			VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR, VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR | VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR);
	}
	// bottom level builds, in batches that fit the scratch buffer
	{
		const VkDeviceSize align = std::max<VkDeviceSize>(g_rt.asProps.minAccelerationStructureScratchOffsetAlignment, 256);
		VkDeviceSize need = 0;
		for (const RtBuildItem& it : g_rt.builds) need = std::max(need, RtAlign(it.scratch, align));
		if (need > S.scratchSize)
		{
			// nothing in flight uses this slot's scratch buffer (its last frame has finished, an earlier build of this frame was waited for)
			RtFreeBuffer(S.scratch, S.scratchAlloc);
			g_rtMem.fixedBytes -= S.scratchSize;
			S.scratchSize = RtAlign(need, 1u << 20);
			g_rtMem.fixedBytes += S.scratchSize;
			if (!RtBuffer(S.scratchSize, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, false, S.scratch, S.scratchAlloc, &S.scratchAddr)) { S.scratchSize = 0; g_rt.builds.clear(); }
		}
		std::vector<VkAccelerationStructureBuildGeometryInfoKHR> infos;
		std::vector<const VkAccelerationStructureBuildRangeInfoKHR*> ranges;
		infos.reserve(g_rt.builds.size()); ranges.reserve(g_rt.builds.size());
		VkDeviceSize off = 0;
		auto flush = [&]()
		{
			if (infos.empty()) return;
			vkCmdBuildAccelerationStructuresKHR(S.cmd, (uint32_t)infos.size(), infos.data(), ranges.data());
			RtBarrier(S.cmd, VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR, VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR,
				VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR, VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR | VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR);
			infos.clear(); ranges.clear(); off = 0;
		};
		for (RtBuildItem& it : g_rt.builds)
		{
			const VkDeviceSize s = RtAlign(it.scratch, align);
			if (off + s > S.scratchSize) flush();
			VkAccelerationStructureBuildGeometryInfoKHR b{ VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR };
			b.type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
			b.flags = it.fast ? VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_BUILD_BIT_KHR : RtStaticBuildFlags();
			b.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR; b.dstAccelerationStructure = it.dst; b.geometryCount = 1; b.pGeometries = &it.geom;
			b.scratchData.deviceAddress = RtAlign(S.scratchAddr, align) + off;
			off += s;
			infos.push_back(b); ranges.push_back(&it.range);
		}
		flush();
	}
	// the compacted size of structures built so far (one range of queries per slot; a mid frame build leaves it to the final one)
	if (g_rtMem.pool && S.queried.empty() && !g_rtMem.toQuery.empty())
	{
		const uint32_t n = std::min<uint32_t>((uint32_t)g_rtMem.toQuery.size(), kRtCompactPerSlot);
		std::vector<VkAccelerationStructureKHR> as(n);
		for (uint32_t i = 0; i < n; ++i) { as[i] = g_rtMem.toQuery[i]->as; g_rtMem.toQuery[i]->queried = true; S.queried.push_back(g_rtMem.toQuery[i]); }
		g_rtMem.toQuery.erase(g_rtMem.toQuery.begin(), g_rtMem.toQuery.begin() + n);
		vkCmdResetQueryPool(S.cmd, g_rtMem.pool, (uint32_t)B.slot * kRtCompactPerSlot, n);
		vkCmdWriteAccelerationStructuresPropertiesKHR(S.cmd, n, as.data(), VK_QUERY_TYPE_ACCELERATION_STRUCTURE_COMPACTED_SIZE_KHR, g_rtMem.pool, (uint32_t)B.slot * kRtCompactPerSlot);
	}
	// the TLAS over every instance recorded so far in this frame
	const uint32_t n = (uint32_t)g_rt.instances.size();
	if (n) memcpy(S.instAlloc.mapped, g_rt.instances.data(), (size_t)n * sizeof(VkAccelerationStructureInstanceKHR));
	if (n) memcpy(S.recAlloc.mapped, g_rt.recs.data(), (size_t)n * sizeof(RtRec));
	VkAccelerationStructureGeometryKHR tg{ VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR };
	tg.geometryType = VK_GEOMETRY_TYPE_INSTANCES_KHR;
	tg.geometry.instances.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_INSTANCES_DATA_KHR;
	tg.geometry.instances.arrayOfPointers = VK_FALSE; tg.geometry.instances.data.deviceAddress = S.instAddr;
	VkAccelerationStructureBuildGeometryInfoKHR tb{ VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR };
	tb.type = VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR; tb.flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR;
	tb.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR; tb.dstAccelerationStructure = S.tlas; tb.geometryCount = 1; tb.pGeometries = &tg;
	tb.scratchData.deviceAddress = RtAlign(S.tlasScratchAddr, 256);
	VkAccelerationStructureBuildRangeInfoKHR tr{ n, 0, 0, 0 };
	const VkAccelerationStructureBuildRangeInfoKHR* trp = &tr;
	vkCmdBuildAccelerationStructuresKHR(S.cmd, 1, &tb, &trp);
	RtBarrier(S.cmd, VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR, VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR,
		VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR | VK_ACCESS_MEMORY_READ_BIT);
	if (g_rt.timing)
	{
		vkCmdWriteTimestamp(S.cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, g_rt.query, (uint32_t)B.slot * 2 + 1);
		g_rt.queried[B.slot] = true;
	}
	vkEndCommandBuffer(S.cmd);
	{
		static uint32_t logged = 0;
		if (g_rt.frame - logged >= 300 || logged == 0 || g_rt.frame == 60)
		{
			logged = std::max(g_rt.frame, 1u);
			Log("rt: frame %u: %u instances (%u of them objects outside the view; %u static draws, %u ring draws (%u of them from the content cache, the rest built for the frame: %u triangles), %u alpha tested, %u skipped), %u new structures; cache %u + %u structures, %.1f M triangles, %.1f MB",
				g_rt.frame, n, g_rt.nearbyDraws, g_rt.staticDraws, g_rt.dynDraws, g_rt.reusedDraws, g_rt.dynTris, g_rt.alphaDraws, g_rt.skipped, g_rt.newStatic, (unsigned)g_rt.cache.size(), (unsigned)g_rt.dynCache.size(), g_rt.cacheTris / 1e6, g_rt.cacheBytes / 1048576.0);
			Log("rt: memory: structures %.1f MB (%u compacted, %.1f MB saved, %u evicted), fixed buffers %.1f MB, budget %.0f MB", (g_rt.cacheBytes - g_rtMem.retiredBytes) / 1048576.0,
				g_rtMem.compacted, g_rtMem.savedBytes / 1048576.0, g_rtMem.evicted, g_rtMem.fixedBytes / 1048576.0, g_rtMem.budget / 1048576.0);
		}
	}
	g_rt.builds.clear();
	return S.cmd;
}

// The frame of slot `slot` has finished on the GPU: its per frame structures go, the timing is read, and a new frame begins in it.
static void RtSlotBegin(int slot)
{
	g_rt.fxValid = false;		// the particles' traced sun map is made again by the next frame's shadow stage
	g_rtOnly = false;
	if (!RtReady()) return;
	RtSlot& S = g_rt.slots[slot];
	if (g_rt.timing && g_rt.queried[slot])
	{
		uint64_t q[2] = {};
		if (vkGetQueryPoolResults(B.device, g_rt.query, (uint32_t)slot * 2, 2, sizeof(q), q, sizeof(uint64_t), VK_QUERY_RESULT_64_BIT) == VK_SUCCESS && q[1] >= q[0])
		{
			const double ms = (double)(q[1] - q[0]) * B.props.limits.timestampPeriod * 1e-6;
			g_rt.buildShortest = std::min(g_rt.buildShortest, ms); g_rt.buildSum += ms;
			if (++g_rt.buildFrames >= 200)
			{
				Log("rt: acceleration structure builds, ms, shortest (average) of 200 frames: %.3f (%.3f)", g_rt.buildShortest, g_rt.buildSum / g_rt.buildFrames);
				g_rt.buildShortest = 1e9; g_rt.buildSum = 0.0; g_rt.buildFrames = 0;
			}
		}
		g_rt.queried[slot] = false;
	}
	// the compacted sizes this slot's builds asked for: a smaller structure is made for each, the copy goes with the next builds
	if (!S.queried.empty())
	{
		std::vector<uint64_t> sizes(S.queried.size(), 0);
		const VkResult r = vkGetQueryPoolResults(B.device, g_rtMem.pool, (uint32_t)slot * kRtCompactPerSlot, (uint32_t)sizes.size(), sizes.size() * sizeof(uint64_t), sizes.data(),
			sizeof(uint64_t), VK_QUERY_RESULT_64_BIT);
		for (size_t i = 0; i < S.queried.size(); ++i)
		{
			RtBlas* b = S.queried[i];
			b->queried = false;
			if (r != VK_SUCCESS || b->retired || g_rtMem.fallback || !sizes[i] || sizes[i] >= b->bytes / 16 * 15) continue;
			RtCompaction c{};
			c.b = b; c.bytes = sizes[i];
			if (!RtBuffer(c.bytes, VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR, false, c.buf, c.alloc)) { ++g_rtMem.allocFailures; continue; }
			VkAccelerationStructureCreateInfoKHR aci{ VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR };
			aci.buffer = c.buf; aci.size = c.bytes; aci.type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
			if (vkCreateAccelerationStructureKHR(B.device, &aci, nullptr, &c.as) != VK_SUCCESS) { RtFreeBuffer(c.buf, c.alloc); continue; }
			g_rtMem.pending.push_back(c);
		}
		S.queried.clear();
	}
	for (VkAccelerationStructureKHR a : S.dynAs) vkDestroyAccelerationStructureKHR(B.device, a, nullptr);
	S.dynAs.clear();
	S.dynCursor = 0;
	if (g_rtMem.fallback)
	{
		// after a fallback only the graveyard is emptied; then the large fixed buffers go too
		++g_rt.frame;
		g_rt.instances.clear(); g_rt.recs.clear(); g_rt.builds.clear();
		for (size_t i = 0; i < g_rt.graveyard.size(); )
		{
			if (g_rt.frame > g_rt.graveyard[i].first) { RtDestroyBlas(g_rt.graveyard[i].second); g_rt.graveyard[i] = g_rt.graveyard.back(); g_rt.graveyard.pop_back(); }
			else ++i;
		}
		if (!g_rtMem.released && g_rt.graveyard.empty() && g_rt.frame > g_rtMem.fallbackFrame + 6)
		{
			for (RtSlot& T : g_rt.slots) { RtFreeBuffer(T.scratch, T.scratchAlloc); RtFreeBuffer(T.dyn, T.dynAlloc); RtFreeBuffer(T.tlasScratch, T.tlasScratchAlloc); T.scratchSize = T.dynSize = 0; }
			g_rtMem.released = true;
			Log("rt: after the fallback: structures and scratch buffers released (%.1f MB of structures left)", g_rt.cacheBytes / 1048576.0);
		}
		return;
	}
	if (S.dynWanted > S.dynSize)
	{
		RtFreeBuffer(S.dyn, S.dynAlloc);
		g_rtMem.fixedBytes -= S.dynSize;
		S.dynSize = RtAlign(S.dynWanted, 1u << 20);
		if (!RtBuffer(S.dynSize, VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR, false, S.dyn, S.dynAlloc, &S.dynAddr)) { S.dynSize = 0; ++g_rtMem.allocFailures; }
		g_rtMem.fixedBytes += S.dynSize;
		Log("rt: per frame structures of slot %d grown to %.0f MB", slot, S.dynSize / 1048576.0);
	}
	S.dynWanted = 0;
	S.texIndex.clear(); S.texCount = 0;
	// GENERALS_RT=4: the next frame's remake models read the bounce this frame filtered (binding 3 of the slot's set; the slot's last frame has
	// finished, so its set may be written)
	if (g_rt.giValid && g_rt.giHist[g_rt.giCur])
	{
		VkDescriptorImageInfo ii{ GetSampler(2, 2, 0, 3, 3, 1), g_rt.giHist[g_rt.giCur]->view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
		VkWriteDescriptorSet w{ VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET };
		w.dstSet = S.set; w.dstBinding = 3; w.descriptorCount = 1; w.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER; w.pImageInfo = &ii;
		vkUpdateDescriptorSets(B.device, 1, &w, 0, nullptr);
	}
	// third pass: last frame's lit scene with its blur levels (binding 4), read by reflection and bounce rays
	if (g_rt.hist && g_rt.histValid)
	{
		VkDescriptorImageInfo ii{ GetSampler(2, 2, 2, 3, 3, 1), g_rt.hist->view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
		VkWriteDescriptorSet w{ VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET };
		w.dstSet = S.set; w.dstBinding = 4; w.descriptorCount = 1; w.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER; w.pImageInfo = &ii;
		vkUpdateDescriptorSets(B.device, 1, &w, 0, nullptr);
	}
	++g_rt.frame;
	g_rt.instances.clear(); g_rt.recs.clear(); g_rt.builds.clear();
	g_rt.nearbyDraws = g_rt.dynDraws = g_rt.dynTris = g_rt.staticDraws = g_rt.newStatic = g_rt.skipped = g_rt.alphaDraws = g_rt.reusedDraws = 0;
	// structures whose buffers went away, once no frame in flight can still use them; and meshes not drawn for a long time
	for (size_t i = 0; i < g_rt.graveyard.size(); )
	{
		if (g_rt.frame > g_rt.graveyard[i].first) { RtDestroyBlas(g_rt.graveyard[i].second); g_rt.graveyard[i] = g_rt.graveyard.back(); g_rt.graveyard.pop_back(); }
		else ++i;
	}
	if ((g_rt.frame & 15) == 0)
	{
		for (auto it = g_rt.dynCache.begin(); it != g_rt.dynCache.end(); )
		{
			if (g_rt.frame - it->second->lastFrame > 30) { RtRetire(it->second); it = g_rt.dynCache.erase(it); }
			else ++it;
		}
		for (auto it = g_rt.seen.begin(); it != g_rt.seen.end(); )
		{
			if (g_rt.frame - it->second > 2) it = g_rt.seen.erase(it); else ++it;
		}
	}
	if ((g_rt.frame & 7) == 0)
		RtKeepBudget();
	if (g_rtMem.allocFailures && !g_rtMem.fallback)
		RtFallBack("a ray tracing allocation failed (GPU memory ran short)");
	if ((g_rt.frame & 255) == 0)
		for (auto it = g_rt.cache.begin(); it != g_rt.cache.end(); )
		{
			if (g_rt.frame - it->second->lastFrame > 1800) { RtRetire(it->second); it = g_rt.cache.erase(it); }
			else ++it;
		}
}

// Binds the slot's ray tracing set (set 1) for the draws and passes that trace.
static void RtBindSet(VkCommandBuffer cb)
{
	vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, B.pipeLayout, 1, 1, &g_rt.slots[B.slot].set, 0, nullptr);
}
