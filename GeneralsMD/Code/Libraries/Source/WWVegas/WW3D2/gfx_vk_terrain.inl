// Native Vulkan backend: terrain drawn from physically based materials. Included by gfx_vulkan.cpp after gfx_vk_post.inl
// (same translation unit, same globals). See docs/TERRAIN_MATERIALS.md.
//
// The engine hands over, once per map (VkGfx_TerrainLoad): which terrain classes lie in every height map cell and how they meet
// (cells), the smooth surface normal of the height field (aux), and for every class the files of its material. The materials are
// loaded into two BC7 texture arrays, only the classes the map uses. While the engine draws the height map cells of its first
// terrain pass (VkGfx_TerrainPass), Submit() hands those draws to TerrainSubmit(): same vertices, same depth and blend state, but the
// terrain shader instead of the texture stage emulation.

#include "gfx_vk_terrain_shaders.h"

struct TerrainUbo
{
	float wvp[16], world[16], prevVP[16];
	float viewport[4], camPos[4], sunDir[4], sunCol[4], sky[4], ground[4], prevRect[4], comp[4];
	float mapOrigin[4], mapSize[4], tune0[4], tune1[4], tune2[4], tint[4], tune3[4];
	float look[4];		// Look D2: x snow de-lilac (0 = off), y ground micro-detail calm (0 = off)
};
static_assert(sizeof(TerrainUbo) == 3 * 64 + 16 * 16, "TerrainUbo must match the std140 block in gfx_terrain.vert / .frag");

static const int kTerrainMaxLayers = 64;
struct TerrainLayerUbo { float a[4], b[4], c[4], d[4]; };

struct TerrImage
{
	VkImage image = VK_NULL_HANDLE;
	VkImageView view = VK_NULL_HANDLE;
	Allocation alloc;
	uint32_t width = 0, height = 0, levels = 0, layers = 0;
	VkDeviceSize bytes = 0;
};

struct TerrainState
{
	bool ready = false;				// a map's material set is loaded
	bool pass = false;				// the draws being issued are the height map cells (VkGfx_TerrainPass)
	bool objects = false;
	VkShaderModule vs = VK_NULL_HANDLE, fs = VK_NULL_HANDLE;
	VkDescriptorSetLayout dsl = VK_NULL_HANDLE;
	VkPipelineLayout layout = VK_NULL_HANDLE;
	std::map<PipeKey, VkPipeline> pipes;
	VkSampler sampMaterial = VK_NULL_HANDLE, sampNoise = VK_NULL_HANDLE, sampAux = VK_NULL_HANDLE, sampNearest = VK_NULL_HANDLE;
	TerrImage cells, aux, aux2, albedo, nra, noise;
	float heightScale = 0.625f, wetness = 1.0f, wear = 1.0f, fill = 1.5f;
	VkBuffer layerBuf = VK_NULL_HANDLE;
	Allocation layerAlloc;
	float origin[2] = {}, cellsPerUnit = 0.1f;
	int width = 0, height = 0;
	// tuning (environment, read when a map is loaded)
	float wobble = 0.45f, blendDepth = 0.45f, blendHeight = 2.0f, relief = 1.0f, macro = 0.08f, gain = 1.0f, normalStrength = 1.5f, specular = 0.5f, occlusion = 1.0f, reliefSteps = 8.0f, sharpen = 0.7f, microShadow = 1.0f;
	bool stochastic = true, triplanar = true;
	int debug = 0;
	float classicLight[3] = { 1.0f, 1.0f, 1.0f };	// what the map's terrain lights make of flat ground in the classic path (multiplies the tile)
	float tintStrength = 1.0f;
	float mapSun[3] = { 0.0f, 0.0f, 0.0f };		// direction towards the map's first terrain light
	float mapSunAmount = 0.0f;				// GENERALS_TERRAIN_MAPSUN: 0 = the terrain is lit from the shadow map's sun, 1 = from the map's terrain light
	uint32_t draws = 0;
} g_terr;

static float TerrEnvF(const char* name, float def) { const char* e = getenv(name); return (e && *e) ? (float)atof(e) : def; }

// ---- images ---------------------------------------------------------------------------------------------------------------

static void TerrBarrier(VkCommandBuffer cb, VkImage img, VkImageLayout from, VkImageLayout to, VkPipelineStageFlags2 srcStage, VkAccessFlags2 srcAccess, VkPipelineStageFlags2 dstStage, VkAccessFlags2 dstAccess)
{
	VkImageMemoryBarrier2 b{ VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2 };
	b.srcStageMask = srcStage; b.srcAccessMask = srcAccess; b.dstStageMask = dstStage; b.dstAccessMask = dstAccess;
	b.oldLayout = from; b.newLayout = to; b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED; b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	b.image = img; b.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, VK_REMAINING_MIP_LEVELS, 0, VK_REMAINING_ARRAY_LAYERS };
	VkDependencyInfo d{ VK_STRUCTURE_TYPE_DEPENDENCY_INFO };
	d.imageMemoryBarrierCount = 1; d.pImageMemoryBarriers = &b;
	vkCmdPipelineBarrier2(cb, &d);
}

static void TerrDestroyImage(TerrImage& t)
{
	if (t.view) vkDestroyImageView(B.device, t.view, nullptr);
	if (t.image) vkDestroyImage(B.device, t.image, nullptr);
	Free(t.alloc);
	t = TerrImage();
}

static bool TerrCreateImage(TerrImage& t, uint32_t w, uint32_t h, uint32_t levels, uint32_t layers, VkFormat fmt, bool array)
{
	VkFormatProperties fp{};
	vkGetPhysicalDeviceFormatProperties(B.phys, fmt, &fp);
	if (!(fp.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT))
	{
		Log("terrain: format %d cannot be sampled on this device", (int)fmt);
		return false;
	}
	t.width = w; t.height = h; t.levels = levels; t.layers = layers;
	VkImageCreateInfo ci{ VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
	ci.imageType = VK_IMAGE_TYPE_2D; ci.format = fmt; ci.extent = { w, h, 1 }; ci.mipLevels = levels; ci.arrayLayers = layers;
	ci.samples = VK_SAMPLE_COUNT_1_BIT; ci.tiling = VK_IMAGE_TILING_OPTIMAL;
	ci.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT; ci.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
	if (vkCreateImage(B.device, &ci, nullptr, &t.image) != VK_SUCCESS) { t = TerrImage(); return false; }
	VkMemoryRequirements req;
	vkGetImageMemoryRequirements(B.device, t.image, &req);
	t.alloc = Allocate(req, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, false);
	if (t.alloc.block < 0) { vkDestroyImage(B.device, t.image, nullptr); t = TerrImage(); return false; }
	t.bytes = req.size;
	vkBindImageMemory(B.device, t.image, t.alloc.memory, t.alloc.offset);
	VkImageViewCreateInfo vi{ VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };
	vi.image = t.image; vi.viewType = array ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D; vi.format = fmt;
	vi.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, levels, 0, layers };
	if (vkCreateImageView(B.device, &vi, nullptr, &t.view) != VK_SUCCESS) { TerrDestroyImage(t); return false; }
	OpenUploadCmd();
	TerrBarrier(B.uploadCmd, t.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT, 0, VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT);
	return true;
}

// Copies the levels of one layer into an image that is in the transfer destination layout. The staging memory lives until the frame's fence.
static bool TerrUploadLayer(TerrImage& t, uint32_t layer, const uint8_t* data, const std::vector<VkBufferImageCopy>& regionsIn, VkDeviceSize bytes)
{
	if (B.pendingStaging + bytes > 256ull * 1024 * 1024)
		FlushUploadsSync();
	VkBuffer staging; Allocation sa;
	if (!CreateBuffer(bytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, staging, sa))
	{
		Log("terrain: staging buffer of %llu bytes failed", (unsigned long long)bytes);
		return false;
	}
	memcpy(sa.mapped, data, (size_t)bytes);
	B.deferredBuffers.push_back({ staging, sa });
	B.pendingStaging += bytes;
	OpenUploadCmd();
	std::vector<VkBufferImageCopy> regions = regionsIn;
	for (VkBufferImageCopy& r : regions) r.imageSubresource.baseArrayLayer = layer;
	vkCmdCopyBufferToImage(B.uploadCmd, staging, t.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, (uint32_t)regions.size(), regions.data());
	return true;
}

static void TerrFinishImage(TerrImage& t)
{
	OpenUploadCmd();
	TerrBarrier(B.uploadCmd, t.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
		VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_READ_BIT);
}

static bool TerrCreateSimple(TerrImage& t, uint32_t w, uint32_t h, VkFormat fmt, const uint8_t* rgba)
{
	if (!TerrCreateImage(t, w, h, 1, 1, fmt, false))
		return false;
	VkBufferImageCopy r{};
	r.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
	r.imageExtent = { w, h, 1 };
	std::vector<VkBufferImageCopy> regions{ r };
	if (!TerrUploadLayer(t, 0, rgba, regions, (VkDeviceSize)w * h * 4))
		return false;
	TerrFinishImage(t);
	return true;
}

// ---- DDS files (BC7 with a full mip chain, written by tools/terrain_pack.py) ----------------------------------------------------

struct TerrDds
{
	std::vector<uint8_t> file;
	uint32_t width = 0, height = 0, mips = 0, dxgi = 0;
	size_t dataOffset = 0;
};

static bool TerrReadDds(const char* path, TerrDds& d)
{
	FILE* f = fopen(path, "rb");
	if (!f) { Log("terrain: cannot open %s", path); return false; }
	fseek(f, 0, SEEK_END);
	const long size = ftell(f);
	fseek(f, 0, SEEK_SET);
	if (size < 148) { fclose(f); Log("terrain: %s is not a DDS file", path); return false; }
	d.file.resize((size_t)size);
	const size_t got = fread(d.file.data(), 1, (size_t)size, f);
	fclose(f);
	if (got != (size_t)size) { Log("terrain: short read of %s", path); return false; }
	auto u32 = [&](size_t off) { uint32_t v; memcpy(&v, d.file.data() + off, 4); return v; };
	if (u32(0) != 0x20534444u || u32(4) != 124 || u32(84) != 0x30315844u)		// "DDS ", header size, FourCC "DX10"
	{
		Log("terrain: %s is not a DDS file with a DX10 header", path);
		return false;
	}
	d.height = u32(12); d.width = u32(16); d.mips = std::max(u32(28), 1u); d.dxgi = u32(128);
	d.dataOffset = 148;
	return true;
}

static VkDeviceSize TerrBc7LevelBytes(uint32_t w, uint32_t h) { return (VkDeviceSize)std::max(1u, (w + 3) / 4) * std::max(1u, (h + 3) / 4) * 16; }

// One array layer per file. All files must have the same size; levels above maxSize are left out.
static bool TerrLoadArray(const std::vector<std::string>& files, bool srgb, uint32_t maxSize, TerrImage& out)
{
	const uint32_t wantDxgi = srgb ? 99u : 98u;		// DXGI_FORMAT_BC7_UNORM_SRGB, DXGI_FORMAT_BC7_UNORM
	uint32_t skip = 0;
	for (size_t i = 0; i < files.size(); ++i)
	{
		TerrDds d;
		if (!TerrReadDds(files[i].c_str(), d))
			return false;
		if (d.dxgi != wantDxgi) { Log("terrain: %s has DXGI format %u, expected %u", files[i].c_str(), d.dxgi, wantDxgi); return false; }
		if (i == 0)
		{
			while (skip + 1 < d.mips && (std::max(d.width, d.height) >> skip) > maxSize) ++skip;
			if (!TerrCreateImage(out, std::max(d.width >> skip, 1u), std::max(d.height >> skip, 1u), d.mips - skip, (uint32_t)files.size(),
				srgb ? VK_FORMAT_BC7_SRGB_BLOCK : VK_FORMAT_BC7_UNORM_BLOCK, true))
				return false;
		}
		if ((std::max(d.width >> skip, 1u)) != out.width || (std::max(d.height >> skip, 1u)) != out.height || d.mips - skip != out.levels)
		{
			Log("terrain: %s is %ux%u with %u levels, the array is %ux%u with %u", files[i].c_str(), d.width, d.height, d.mips, out.width << skip, out.height << skip, out.levels + skip);
			return false;
		}
		size_t off = d.dataOffset;
		std::vector<VkBufferImageCopy> regions;
		size_t first = 0;
		VkDeviceSize total = 0;
		for (uint32_t m = 0; m < d.mips; ++m)
		{
			const uint32_t w = std::max(d.width >> m, 1u), h = std::max(d.height >> m, 1u);
			const VkDeviceSize bytes = TerrBc7LevelBytes(w, h);
			if (off + bytes > d.file.size()) { Log("terrain: %s is truncated", files[i].c_str()); return false; }
			if (m >= skip)
			{
				if (m == skip) first = off;
				VkBufferImageCopy r{};
				r.bufferOffset = off - first;
				r.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, m - skip, 0, 1 };
				r.imageExtent = { w, h, 1 };
				regions.push_back(r);
				total += bytes;
			}
			off += (size_t)bytes;
		}
		if (!TerrUploadLayer(out, (uint32_t)i, d.file.data() + first, regions, total))
			return false;
	}
	TerrFinishImage(out);
	return true;
}

// ---- noise --------------------------------------------------------------------------------------------------------------------
// 256 x 256, tiling. r, g: smooth (8 lattice cells across, 3 octaves), b: finer (32 cells, 2 octaves), a: fine (64 cells, 2 octaves).
// Each channel is stretched to the full 0..1 range.

static void TerrMakeNoise(std::vector<uint8_t>& out)
{
	const int N = 256;
	out.resize((size_t)N * N * 4);
	auto hash = [](int x, int y, int seed) -> float
	{
		uint32_t h = (uint32_t)x * 374761393u + (uint32_t)y * 668265263u + (uint32_t)seed * 2246822519u;
		h = (h ^ (h >> 13)) * 1274126177u;
		h ^= h >> 16;
		return (float)(h & 0xFFFFFF) / (float)0xFFFFFF;
	};
	auto value = [&](float x, float y, int period, int seed) -> float
	{
		const int x0 = (int)floorf(x), y0 = (int)floorf(y);
		float fx = x - (float)x0, fy = y - (float)y0;
		fx = fx * fx * fx * (fx * (fx * 6.0f - 15.0f) + 10.0f); fy = fy * fy * fy * (fy * (fy * 6.0f - 15.0f) + 10.0f);
		auto at = [&](int ix, int iy) { return hash(((ix % period) + period) % period, ((iy % period) + period) % period, seed); };
		const float a = at(x0, y0), b = at(x0 + 1, y0), c = at(x0, y0 + 1), d = at(x0 + 1, y0 + 1);
		return (a + (b - a) * fx) + ((c + (d - c) * fx) - (a + (b - a) * fx)) * fy;
	};
	const int basePeriod[4] = { 8, 8, 32, 64 }, octaves[4] = { 3, 3, 2, 2 };
	std::vector<float> ch((size_t)N * N);
	for (int c = 0; c < 4; ++c)
	{
		float lo = 1e9f, hi = -1e9f;
		for (int y = 0; y < N; ++y)
			for (int x = 0; x < N; ++x)
			{
				float v = 0.0f, amp = 1.0f;
				int period = basePeriod[c];
				for (int o = 0; o < octaves[c]; ++o)
				{
					v += amp * value((float)x * (float)period / (float)N, (float)y * (float)period / (float)N, period, 17 + c * 31 + o * 7);
					amp *= 0.5f; period *= 2;
				}
				ch[(size_t)y * N + x] = v;
				lo = std::min(lo, v); hi = std::max(hi, v);
			}
		for (size_t i = 0; i < ch.size(); ++i)
			out[i * 4 + c] = (uint8_t)std::min(255.0f, std::max(0.0f, (ch[i] - lo) / (hi - lo) * 255.0f + 0.5f));
	}
}

// ---- pipeline -----------------------------------------------------------------------------------------------------------------

static bool TerrainCreateObjects()
{
	if (g_terr.objects)
		return true;
	VkShaderModuleCreateInfo smi{ VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO };
	smi.codeSize = sizeof(g_gfxTerrainVert); smi.pCode = g_gfxTerrainVert;
	if (vkCreateShaderModule(B.device, &smi, nullptr, &g_terr.vs) != VK_SUCCESS) return false;
	smi.codeSize = sizeof(g_gfxTerrainFrag); smi.pCode = g_gfxTerrainFrag;
	if (vkCreateShaderModule(B.device, &smi, nullptr, &g_terr.fs) != VK_SUCCESS) return false;

	VkDescriptorSetLayoutBinding lb[10] = {};
	lb[0] = { 0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, nullptr };
	lb[1] = { 1, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr };
	for (uint32_t i = 2; i < 10; ++i) lb[i] = { i, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr };
	VkDescriptorSetLayoutCreateInfo dli{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
	dli.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR; dli.bindingCount = 10; dli.pBindings = lb;
	if (vkCreateDescriptorSetLayout(B.device, &dli, nullptr, &g_terr.dsl) != VK_SUCCESS) return false;
	VkPipelineLayoutCreateInfo pli{ VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
	pli.setLayoutCount = 1; pli.pSetLayouts = &g_terr.dsl;
	if (vkCreatePipelineLayout(B.device, &pli, nullptr, &g_terr.layout) != VK_SUCCESS) return false;

	auto sampler = [](VkFilter filter, VkSamplerMipmapMode mip, VkSamplerAddressMode addr, float aniso) -> VkSampler
	{
		VkSamplerCreateInfo ci{ VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO };
		ci.minFilter = filter; ci.magFilter = filter; ci.mipmapMode = mip;
		ci.addressModeU = addr; ci.addressModeV = addr; ci.addressModeW = addr;
		ci.minLod = 0.0f; ci.maxLod = VK_LOD_CLAMP_NONE;
		if (aniso > 1.0f && B.anisotropy) { ci.anisotropyEnable = VK_TRUE; ci.maxAnisotropy = std::min(aniso, B.props.limits.maxSamplerAnisotropy); }
		VkSampler s = VK_NULL_HANDLE;
		VKCHECK(vkCreateSampler(B.device, &ci, nullptr, &s));
		return s;
	};
	g_terr.sampMaterial = sampler(VK_FILTER_LINEAR, VK_SAMPLER_MIPMAP_MODE_LINEAR, VK_SAMPLER_ADDRESS_MODE_REPEAT, 16.0f);
	g_terr.sampNoise = sampler(VK_FILTER_LINEAR, VK_SAMPLER_MIPMAP_MODE_NEAREST, VK_SAMPLER_ADDRESS_MODE_REPEAT, 1.0f);
	g_terr.sampAux = sampler(VK_FILTER_LINEAR, VK_SAMPLER_MIPMAP_MODE_NEAREST, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, 1.0f);
	g_terr.sampNearest = sampler(VK_FILTER_NEAREST, VK_SAMPLER_MIPMAP_MODE_NEAREST, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, 1.0f);

	std::vector<uint8_t> noise;
	TerrMakeNoise(noise);
	if (!TerrCreateSimple(g_terr.noise, 256, 256, VK_FORMAT_R8G8B8A8_UNORM, noise.data()))
		return false;
	if (!CreateBuffer(sizeof(TerrainLayerUbo) * kTerrainMaxLayers, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, g_terr.layerBuf, g_terr.layerAlloc))
		return false;
	g_terr.objects = true;
	return true;
}

// Same fixed state as GetPipeline() derives from the key (depth, cull, colour mask, target format); only the position is read from the vertices.
static VkPipeline TerrainPipeline(const PipeKey& key)
{
	auto it = g_terr.pipes.find(key);
	if (it != g_terr.pipes.end())
		return it->second;
	VkVertexInputAttributeDescription attr{ 0, 0, VK_FORMAT_R32G32B32_SFLOAT, 0 };
	VkVertexInputBindingDescription bind{ 0, key.stride ? key.stride : 32, VK_VERTEX_INPUT_RATE_VERTEX };
	VkPipelineVertexInputStateCreateInfo vin{ VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO };
	vin.vertexBindingDescriptionCount = 1; vin.pVertexBindingDescriptions = &bind;
	vin.vertexAttributeDescriptionCount = 1; vin.pVertexAttributeDescriptions = &attr;
	VkPipelineInputAssemblyStateCreateInfo ia{ VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO };
	ia.topology = (VkPrimitiveTopology)key.topology;
	VkPipelineViewportStateCreateInfo vp{ VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO };
	vp.viewportCount = 1; vp.scissorCount = 1;
	VkPipelineRasterizationStateCreateInfo rs{ VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO };
	rs.polygonMode = VK_POLYGON_MODE_FILL; rs.lineWidth = 1.0f;
	rs.frontFace = VK_FRONT_FACE_CLOCKWISE;
	rs.cullMode = key.cull == 2 ? VK_CULL_MODE_FRONT_BIT : key.cull == 3 ? VK_CULL_MODE_BACK_BIT : VK_CULL_MODE_NONE;
	VkPipelineMultisampleStateCreateInfo ms{ VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO };
	ms.rasterizationSamples = (VkSampleCountFlagBits)(key.samples > 1 ? key.samples : 1);		// the multisampled scene image (gfx_vulkan.cpp)
	VkPipelineDepthStencilStateCreateInfo ds{ VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO };
	ds.depthTestEnable = key.depthTest; ds.depthWriteEnable = key.depthWrite; ds.depthCompareOp = (VkCompareOp)key.depthFunc;
	VkPipelineColorBlendAttachmentState cba{};
	cba.blendEnable = VK_FALSE; cba.colorWriteMask = key.colorMask & 0xF;
	VkPipelineColorBlendStateCreateInfo cb{ VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO };
	cb.attachmentCount = 1; cb.pAttachments = &cba;
	VkDynamicState dyn[3] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR, VK_DYNAMIC_STATE_STENCIL_REFERENCE };
	VkPipelineDynamicStateCreateInfo dys{ VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO };
	dys.dynamicStateCount = 3; dys.pDynamicStates = dyn;
	VkPipelineShaderStageCreateInfo stages[2] = { { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO }, { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO } };
	stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT; stages[0].module = g_terr.vs; stages[0].pName = "main";
	stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT; stages[1].module = g_terr.fs; stages[1].pName = "main";
	VkFormat colorFormat = key.hdr ? VK_FORMAT_R16G16B16A16_SFLOAT : B.swapFormat;
	VkPipelineRenderingCreateInfo ri{ VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO };
	ri.colorAttachmentCount = 1; ri.pColorAttachmentFormats = &colorFormat; ri.depthAttachmentFormat = VK_FORMAT_D32_SFLOAT_S8_UINT; ri.stencilAttachmentFormat = VK_FORMAT_D32_SFLOAT_S8_UINT;
	VkGraphicsPipelineCreateInfo pi{ VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO };
	pi.pNext = &ri; pi.stageCount = 2; pi.pStages = stages; pi.pVertexInputState = &vin; pi.pInputAssemblyState = &ia;
	pi.pViewportState = &vp; pi.pRasterizationState = &rs; pi.pMultisampleState = &ms; pi.pDepthStencilState = &ds;
	pi.pColorBlendState = &cb; pi.pDynamicState = &dys; pi.layout = g_terr.layout;
	VkPipeline p = VK_NULL_HANDLE;
	VKCHECK(vkCreateGraphicsPipelines(B.device, VK_NULL_HANDLE, 1, &pi, nullptr, &p));
	g_terr.pipes[key] = p;
	return p;
}

// ---- per draw -----------------------------------------------------------------------------------------------------------------

// Is the draw being submitted one of the height map draws the terrain shader takes over?
static bool TerrainWanted(DWORD fvf, bool pretransformed, int waterKind, bool stencil, bool blend)
{
	return g_terr.ready && g_terr.pass && !pretransformed && !waterKind && !stencil && !blend && (fvf & 0xE) == 0x2;
}

// Draws the vertices of a height map draw with the terrain shader. u is the draw's uniform block as Submit() filled it (matrices, camera,
// and the lighting of the physically based path: sun, sky, ground, last frame's screen factors). False: nothing was drawn, the caller goes on.
static bool TerrainSubmit(const DrawUbo& u, const PipeKey& key, const D3DVIEWPORT8& view, DWORD stencilRef, VkBuffer vbuf, VkBuffer ibuf, VkDeviceSize vOff,
	VkDeviceSize iOff, uint32_t indexCount, uint32_t numVertices, int wide, int32_t vertexOffset)
{
	if (key.topology != VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST && key.topology != VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP)
		return false;
	VkPipeline pipe = TerrainPipeline(key);
	if (!pipe)
		return false;
	const VkDeviceSize uOff = RingTake(sizeof(TerrainUbo), B.uboAlign);
	if (uOff == ~0ull)
		return false;
	TerrainUbo t;
	memset(&t, 0, sizeof(t));
	memcpy(t.wvp, u.wvp, 64); memcpy(t.world, u.world, 64); memcpy(t.prevVP, u.pbrPrevVP, 64);
	// temporal anti-aliasing: pass the exact same clip-space jitter to gfx_terrain.vert in t.look[2..3] instead of folding it into t.wvp
	// on the CPU, so gl_Position matches gfx_fixed.vert bit-for-bit and later height map passes (lightmap, shroud) never Z-fight in horizontal bands
	t.look[2] = u.sceneJitter[0];
	t.look[3] = u.sceneJitter[1];
	memcpy(t.viewport, u.viewport, 16); memcpy(t.camPos, u.camPos, 12);
	memcpy(t.sunDir, u.pbrSunDir, 12); t.sunDir[3] = (float)g_terr.debug;
	memcpy(t.sunCol, u.pbrSunCol, 16); memcpy(t.sky, u.pbrSky, 12); memcpy(t.ground, u.pbrGround, 12);
	memcpy(t.prevRect, u.pbrPrevRect, 16); memcpy(t.comp, u.pbrComp, 16);
	t.mapOrigin[0] = g_terr.origin[0]; t.mapOrigin[1] = g_terr.origin[1]; t.mapOrigin[2] = g_terr.cellsPerUnit; t.mapOrigin[3] = g_terr.blendHeight;
	t.mapSize[0] = (float)(g_terr.width - 1); t.mapSize[1] = (float)(g_terr.height - 1); t.mapSize[2] = 1.0f / (float)g_terr.width; t.mapSize[3] = 1.0f / (float)g_terr.height;
	t.tune0[0] = g_terr.wobble; t.tune0[1] = g_terr.blendDepth; t.tune0[2] = g_terr.relief; t.tune0[3] = g_terr.macro;
	t.tune1[0] = g_terr.stochastic ? 1.0f : 0.0f; t.tune1[1] = g_terr.triplanar ? 1.0f : 0.0f; t.tune1[2] = g_terr.gain; t.tune1[3] = g_terr.normalStrength;
	t.tune2[0] = g_terr.specular; t.tune2[1] = g_terr.occlusion; t.tune2[2] = g_terr.reliefSteps; t.tune2[3] = g_terr.sharpen;
	t.tint[3] = g_terr.microShadow;
	t.tune3[0] = g_terr.heightScale; t.tune3[1] = g_terr.wetness; t.tune3[2] = g_terr.wear; t.tune3[3] = g_terr.fill;
	LookReadEnv();
	if (g_look.on)
	{
		const float day = 1.0f - std::min(std::max((g_pbr.emissiveLevel - 0.35f) / 0.65f, 0.0f), 1.0f);
		t.look[0] = std::min(std::max(g_look.snowDeLilac, 0.0f), 2.0f) * day;
		t.look[1] = std::min(std::max(g_look.groundCalm, 0.0f), 2.0f);
	}
	// The materials are graded to the mean colour of the original tiles, and the classic path multiplies those tiles with the map's terrain lights
	// (often far warmer than its object lights, which feed the physically based path). The tint makes flat sunlit ground come out as the classic
	// path shows it, so a map keeps its palette; relief, shadows and occlusion then vary around that.
	// GENERALS_TERRAIN_MAPSUN: the shadow map's sun is never lower than 35 degrees, maps light their terrain from as low as 15. With the map's
	// own direction slopes that face the sun stand out as in the classic path; the cast shadows stay where the shadow map puts them.
	if (g_terr.mapSunAmount > 0.0f && g_terr.mapSun[2] > 0.05f)
	{
		float s[3];
		for (int i = 0; i < 3; ++i) s[i] = t.sunDir[i] + (g_terr.mapSun[i] - t.sunDir[i]) * g_terr.mapSunAmount;
		Norm3(s);
		memcpy(t.sunDir, s, 12);
	}
	for (int i = 0; i < 3; ++i)
	{
		const float flat = (u.pbrSunCol[i] * std::max(t.sunDir[2], 0.0f) + u.pbrSky[i] * 1.10f) * 0.96f * u.pbrSunCol[3];
		const float want = powf(std::min(std::max(g_terr.classicLight[i], 0.02f), 1.0f), 2.2f);
		const float k = flat > 1e-4f ? std::min(want / flat, 4.0f) : 1.0f;
		t.tint[i] = 1.0f + (k - 1.0f) * g_terr.tintStrength;
	}
	{ static int logged = 0; if ((g_terr.draws % 4096) == 1 && logged < 3 && g_terr.classicLight[0] > 0.0f) { ++logged; Log("terrain: classic flat light %.2f %.2f %.2f, tint %.2f %.2f %.2f (sun %.2f %.2f %.2f colour %.2f %.2f %.2f, sky %.2f %.2f %.2f, exposure %.2f)", g_terr.classicLight[0], g_terr.classicLight[1], g_terr.classicLight[2], t.tint[0], t.tint[1], t.tint[2], u.pbrSunDir[0], u.pbrSunDir[1], u.pbrSunDir[2], u.pbrSunCol[0], u.pbrSunCol[1], u.pbrSunCol[2], u.pbrSky[0], u.pbrSky[1], u.pbrSky[2], u.pbrSunCol[3]); } }
	memcpy((char*)B.ringAlloc.mapped + uOff, &t, sizeof(t));
	++g_terr.draws;

	vkCmdBindPipeline(B.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
	VkViewport vp{ (float)view.X, (float)view.Y, (float)view.Width, (float)view.Height, view.MinZ, view.MaxZ };
	VkRect2D sc{};
	sc.offset = { (int32_t)view.X, (int32_t)view.Y };
	sc.extent = { std::min<uint32_t>(view.Width, B.passExtent.width - std::min<uint32_t>(view.X, B.passExtent.width)),
		std::min<uint32_t>(view.Height, B.passExtent.height - std::min<uint32_t>(view.Y, B.passExtent.height)) };
	vkCmdSetViewport(B.cmd, 0, 1, &vp);
	vkCmdSetScissor(B.cmd, 0, 1, &sc);
	vkCmdSetStencilReference(B.cmd, VK_STENCIL_FACE_FRONT_AND_BACK, stencilRef);

	VkDescriptorBufferInfo ubo{ B.ring, uOff, sizeof(TerrainUbo) };
	VkDescriptorBufferInfo layers{ g_terr.layerBuf, 0, sizeof(TerrainLayerUbo) * kTerrainMaxLayers };
	const VkSampler screen = GetSampler(2, 2, 0, 3, 3, 1);
	GpuTexture* vis = (u.pbrComp[0] > 0.5f && g_sh.vis) ? g_sh.vis : B.white;
	GpuTexture* ao = (u.pbrComp[1] > 0.5f && B.ao[0]) ? B.ao[0] : B.white;
	VkDescriptorImageInfo img[8] = {
		{ g_terr.sampNearest, g_terr.cells.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL },
		{ g_terr.sampAux, g_terr.aux.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL },
		{ g_terr.sampMaterial, g_terr.albedo.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL },
		{ g_terr.sampMaterial, g_terr.nra.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL },
		{ g_terr.sampNoise, g_terr.noise.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL },
		{ screen, vis->view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL },
		{ screen, ao->view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL },
		{ g_terr.sampAux, g_terr.aux2.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL } };
	VkWriteDescriptorSet w[10] = {};
	for (uint32_t i = 0; i < 10; ++i)
	{
		w[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET; w[i].dstBinding = i; w[i].descriptorCount = 1;
		w[i].descriptorType = i < 2 ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER : VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
		if (i >= 2) w[i].pImageInfo = &img[i - 2];
	}
	w[0].pBufferInfo = &ubo; w[1].pBufferInfo = &layers;
	vkCmdPushDescriptorSetKHR(B.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, g_terr.layout, 0, 10, w);

	vkCmdBindVertexBuffers(B.cmd, 0, 1, &vbuf, &vOff);
	if (indexCount)
	{
		vkCmdBindIndexBuffer(B.cmd, ibuf, iOff, wide ? VK_INDEX_TYPE_UINT32 : VK_INDEX_TYPE_UINT16);
		vkCmdDrawIndexed(B.cmd, indexCount, 1, 0, vertexOffset, 0);
	}
	else
		vkCmdDraw(B.cmd, numVertices, 1, 0, 0);
	return true;
}

// ---- per map ------------------------------------------------------------------------------------------------------------------

static void TerrainUnload()
{
	if (!g_terr.ready && !g_terr.cells.image && !g_terr.albedo.image)
		return;
	g_terr.ready = false; g_terr.pass = false;
	if (B.device == VK_NULL_HANDLE)
		return;
	FlushUploadsSync();
	vkDeviceWaitIdle(B.device);
	TerrDestroyImage(g_terr.cells); TerrDestroyImage(g_terr.aux); TerrDestroyImage(g_terr.aux2); TerrDestroyImage(g_terr.albedo); TerrDestroyImage(g_terr.nra);
	Log("terrain: material set unloaded");
}

static bool TerrainLoad(const VkGfx_TerrainMap& map)
{
	TerrainUnload();
	if (!B.ready || !B.features.textureCompressionBC || map.layerCount <= 0 || map.layerCount > kTerrainMaxLayers || map.width < 2 || map.height < 2 || !map.cells || !map.aux)
	{
		Log("terrain: material set not loaded (renderer ready %d, BC textures %d, %d layers, map %dx%d)", (int)B.ready, (int)B.features.textureCompressionBC, map.layerCount, map.width, map.height);
		return false;
	}
	LARGE_INTEGER t0, t1, freq;
	QueryPerformanceCounter(&t0); QueryPerformanceFrequency(&freq);
	if (!TerrainCreateObjects())
	{
		Log("terrain: shaders or samplers could not be created");
		return false;
	}
	g_terr.wobble = TerrEnvF("GENERALS_TERRAIN_WOBBLE", 0.45f);
	g_terr.blendDepth = TerrEnvF("GENERALS_TERRAIN_BLEND", 0.45f);
	g_terr.blendHeight = TerrEnvF("GENERALS_TERRAIN_BLEND_HEIGHT", 2.0f);
	g_terr.relief = TerrEnvF("GENERALS_TERRAIN_RELIEF", 1.0f);
	g_terr.reliefSteps = TerrEnvF("GENERALS_TERRAIN_RELIEF_STEPS", 8.0f);
	g_terr.macro = TerrEnvF("GENERALS_TERRAIN_MACRO", 0.08f);
	g_terr.gain = TerrEnvF("GENERALS_TERRAIN_GAIN", 1.0f);
	g_terr.normalStrength = TerrEnvF("GENERALS_TERRAIN_NORMAL", 1.5f);
	g_terr.sharpen = std::min(std::max(TerrEnvF("GENERALS_TERRAIN_SHARPEN", 0.7f), 0.25f), 2.0f);
	g_terr.microShadow = TerrEnvF("GENERALS_TERRAIN_MICROSHADOW", 1.0f);
	g_terr.specular = TerrEnvF("GENERALS_TERRAIN_SPECULAR", 0.5f);
	g_terr.occlusion = TerrEnvF("GENERALS_TERRAIN_AO", 1.0f);
	g_terr.stochastic = TerrEnvF("GENERALS_TERRAIN_STOCHASTIC", 1.0f) > 0.5f;
	g_terr.triplanar = TerrEnvF("GENERALS_TERRAIN_TRIPLANAR", 1.0f) > 0.5f;
	g_terr.debug = (int)TerrEnvF("GENERALS_TERRAIN_DEBUG", 0.0f);
	g_terr.tintStrength = TerrEnvF("GENERALS_TERRAIN_TINT", 1.0f);
	g_terr.mapSunAmount = std::min(std::max(TerrEnvF("GENERALS_TERRAIN_MAPSUN", 0.0f), 0.0f), 1.0f);
	const bool variants = TerrEnvF("GENERALS_TERRAIN_VARIANTS", 1.0f) > 0.5f;
	const float mesoScale = TerrEnvF("GENERALS_TERRAIN_MESO", 1.0f);
	g_terr.wetness = TerrEnvF("GENERALS_TERRAIN_WET", 1.0f);
	g_terr.wear = TerrEnvF("GENERALS_TERRAIN_WEAR", 1.0f);
	g_terr.fill = TerrEnvF("GENERALS_TERRAIN_FILL", 1.5f);
	const bool meso = mesoScale > 0.0f;
	const uint32_t maxSize = (uint32_t)std::max(TerrEnvF("GENERALS_TERRAIN_MAXSIZE", 2048.0f), 64.0f);

	// the files of the layers: every distinct file becomes one array layer
	std::vector<std::string> albedoFiles, nraFiles;
	auto indexOf = [](std::vector<std::string>& list, const char* path) -> float
	{
		if (!path || !*path) return -1.0f;
		for (size_t i = 0; i < list.size(); ++i)
			if (_stricmp(list[i].c_str(), path) == 0) return (float)i;
		list.push_back(path);
		return (float)(list.size() - 1);
	};
	TerrainLayerUbo lu[kTerrainMaxLayers];
	memset(lu, 0, sizeof(lu));
	for (int i = 0; i < map.layerCount; ++i)
	{
		const VkGfx_TerrainLayer& l = map.layers[i];
		lu[i].a[0] = 1.0f / std::max(l.repeatDistance, 1.0f);
		lu[i].a[1] = indexOf(albedoFiles, l.baseColourHeight);
		lu[i].a[2] = indexOf(nraFiles, l.normalRoughnessOcclusion);
		lu[i].a[3] = (float)(l.flags & 7u);
		lu[i].b[0] = -1.0f; lu[i].b[1] = -1.0f;
		if (variants && l.baseColourHeightB && *l.baseColourHeightB && l.normalRoughnessOcclusionB && *l.normalRoughnessOcclusionB)
		{
			lu[i].b[0] = indexOf(albedoFiles, l.baseColourHeightB);
			lu[i].b[1] = indexOf(nraFiles, l.normalRoughnessOcclusionB);
		}
		lu[i].b[2] = l.reliefAmplitude;
		lu[i].c[0] = (meso && l.meso && *l.meso && (l.mesoNormal != 0.0f || l.mesoValue != 0.0f)) ? indexOf(nraFiles, l.meso) : -1.0f;
		lu[i].c[1] = 1.0f / std::max(l.mesoRepeat, 1.0f);
		lu[i].c[2] = l.mesoNormal * mesoScale; lu[i].c[3] = l.mesoValue * mesoScale;
		lu[i].d[0] = l.patch; lu[i].d[1] = l.macro; lu[i].d[2] = l.macroHue; lu[i].d[3] = (float)l.kind;
		if (lu[i].a[1] < 0.0f || lu[i].a[2] < 0.0f) { Log("terrain: layer %d has no files", i); return false; }
	}
	bool ok = TerrLoadArray(albedoFiles, true, maxSize, g_terr.albedo) && TerrLoadArray(nraFiles, false, maxSize, g_terr.nra)
		&& TerrCreateSimple(g_terr.cells, (uint32_t)map.width, (uint32_t)map.height, VK_FORMAT_R8G8B8A8_UINT, map.cells)
		&& TerrCreateSimple(g_terr.aux, (uint32_t)map.width, (uint32_t)map.height, VK_FORMAT_R8G8B8A8_UNORM, map.aux);
	if (ok)
	{
		std::vector<uint8_t> none;
		if (!map.aux2) none.assign((size_t)map.width * map.height * 4, 0);
		ok = TerrCreateSimple(g_terr.aux2, (uint32_t)map.width, (uint32_t)map.height, VK_FORMAT_R8G8B8A8_UNORM, map.aux2 ? map.aux2 : none.data());
	}
	if (!ok)
	{
		Log("terrain: loading the material set failed, the classic terrain is drawn");
		FlushUploadsSync();
		vkDeviceWaitIdle(B.device);
		TerrDestroyImage(g_terr.cells); TerrDestroyImage(g_terr.aux); TerrDestroyImage(g_terr.aux2); TerrDestroyImage(g_terr.albedo); TerrDestroyImage(g_terr.nra);
		return false;
	}
	FlushUploadsSync();
	memcpy(g_terr.layerAlloc.mapped, lu, sizeof(lu));
	g_terr.origin[0] = map.originX; g_terr.origin[1] = map.originY; g_terr.cellsPerUnit = 1.0f / std::max(map.cellSize, 0.01f);
	g_terr.width = map.width; g_terr.height = map.height;
	g_terr.heightScale = map.heightScale;
	g_terr.ready = true;
	QueryPerformanceCounter(&t1);
	const double mb = 1.0 / (1024.0 * 1024.0);
	Log("terrain: material set loaded in %.0f ms: %d classes, map %dx%d cells; base colour + height array %ux%u x %u layers (%.1f MB), normal/roughness/occlusion array x %u layers (%.1f MB), cell and height field textures %.1f MB; memory: %.1f MB of GPU memory for the terrain",
		(double)(t1.QuadPart - t0.QuadPart) * 1000.0 / (double)freq.QuadPart, map.layerCount, map.width - 1, map.height - 1,
		g_terr.albedo.width, g_terr.albedo.height, g_terr.albedo.layers, (double)g_terr.albedo.bytes * mb, g_terr.nra.layers, (double)g_terr.nra.bytes * mb,
		(double)(g_terr.cells.bytes + g_terr.aux.bytes + g_terr.noise.bytes) * mb,
		(double)(g_terr.albedo.bytes + g_terr.nra.bytes + g_terr.cells.bytes + g_terr.aux.bytes + g_terr.noise.bytes) * mb);
	Log("terrain: wobble %.2f cells, blend depth %.2f, relief %.2f, macro %.2f, gain %.2f, stochastic %d, triplanar %d, variations %d, debug %d",
		g_terr.wobble, g_terr.blendDepth, g_terr.relief, g_terr.macro, g_terr.gain, (int)g_terr.stochastic, (int)g_terr.triplanar, (int)variants, g_terr.debug);
	return true;
}

// ---- GPU timing ---------------------------------------------------------------------------------------------------------------
// GENERALS_GPU_TIMING=1: timestamp queries around every frame's command buffer and around the terrain passes (classic or materials).
// The log gets one line per 100 frames: average and shortest GPU time. On a GPU that other programs use too, the shortest is the
// better number: a frame that was interrupted by another program's work is longer than what this renderer needs.

struct TerrTiming
{
	bool tried = false, on = false;
	VkQueryPool pool = VK_NULL_HANDLE;
	PFN_vkCmdWriteTimestamp write = nullptr;
	PFN_vkCmdResetQueryPool reset = nullptr;
	PFN_vkGetQueryPoolResults get = nullptr;
	bool begun[2] = {}, mark[2][2] = {};
	double sumFrame = 0.0, minFrame = 1e9, sumTerrain = 0.0, minTerrain = 1e9;
	int frames = 0;
} g_tt;

// At the start of a frame's command buffer (the slot's previous frame has finished: its results are read first).
static void TerrTimingFrameBegin()
{
	if (!g_tt.tried)
	{
		g_tt.tried = true;
		const char* e = getenv("GENERALS_GPU_TIMING");
		if (e && e[0] != '0')
		{
			PFN_vkCreateQueryPool create = (PFN_vkCreateQueryPool)vkGetDeviceProcAddr(B.device, "vkCreateQueryPool");
			g_tt.write = (PFN_vkCmdWriteTimestamp)vkGetDeviceProcAddr(B.device, "vkCmdWriteTimestamp");
			g_tt.reset = (PFN_vkCmdResetQueryPool)vkGetDeviceProcAddr(B.device, "vkCmdResetQueryPool");
			g_tt.get = (PFN_vkGetQueryPoolResults)vkGetDeviceProcAddr(B.device, "vkGetQueryPoolResults");
			VkQueryPoolCreateInfo qi{ VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO };
			qi.queryType = VK_QUERY_TYPE_TIMESTAMP; qi.queryCount = 8;
			g_tt.on = create && g_tt.write && g_tt.reset && g_tt.get && B.props.limits.timestampPeriod > 0.0f && create(B.device, &qi, nullptr, &g_tt.pool) == VK_SUCCESS;
			Log("gpu timing: %s", g_tt.on ? "on" : "not available");
		}
	}
	if (!g_tt.on)
		return;
	const int s = B.slot;
	if (g_tt.begun[s])
	{
		uint64_t q[4] = {};
		if (g_tt.get(B.device, g_tt.pool, (uint32_t)s * 4, 4, sizeof(q), q, sizeof(uint64_t), VK_QUERY_RESULT_64_BIT) == VK_SUCCESS && q[3] > q[0])
		{
			const double ms = (double)B.props.limits.timestampPeriod * 1e-6;
			const double frame = (double)(q[3] - q[0]) * ms, terrain = q[2] > q[1] ? (double)(q[2] - q[1]) * ms : 0.0;
			g_tt.sumFrame += frame; g_tt.minFrame = std::min(g_tt.minFrame, frame);
			g_tt.sumTerrain += terrain; g_tt.minTerrain = std::min(g_tt.minTerrain, terrain);
			if (++g_tt.frames == 100)
			{
				Log("gpu timing: frame %.3f ms average, %.3f shortest; terrain passes %.3f ms average, %.3f shortest (100 frames, terrain materials %s)",
					g_tt.sumFrame / 100.0, g_tt.minFrame, g_tt.sumTerrain / 100.0, g_tt.minTerrain, g_terr.ready ? "on" : "off");
				g_tt.sumFrame = g_tt.sumTerrain = 0.0; g_tt.minFrame = g_tt.minTerrain = 1e9; g_tt.frames = 0;
			}
		}
	}
	g_tt.reset(B.cmd, g_tt.pool, (uint32_t)s * 4, 4);
	g_tt.write(B.cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, g_tt.pool, (uint32_t)s * 4);
	g_tt.begun[s] = true; g_tt.mark[s][0] = g_tt.mark[s][1] = false;
}

// which: 0 before the terrain passes, 1 after them (the first of each per frame counts)
static void TerrTimingMark(int which, bool force = false)
{
	const int s = B.slot;
	if (!g_tt.on || !g_tt.begun[s] || g_tt.mark[s][which] || !B.cmdOpen || (!force && (B.curTarget || B.stage != 0)))		// the main view only, not the water's mirror image
		return;
	g_tt.write(B.cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, g_tt.pool, (uint32_t)s * 4 + 1 + (uint32_t)which);
	g_tt.mark[s][which] = true;
}

// Right before the frame's command buffer is ended for the present.
static void TerrTimingFrameEnd()
{
	const int s = B.slot;
	if (!g_tt.on || !g_tt.begun[s])
		return;
	TerrTimingMark(0, true); TerrTimingMark(1, true);		// every query of the slot has to be written, or none of its results becomes available
	g_tt.write(B.cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, g_tt.pool, (uint32_t)s * 4 + 3);
}
