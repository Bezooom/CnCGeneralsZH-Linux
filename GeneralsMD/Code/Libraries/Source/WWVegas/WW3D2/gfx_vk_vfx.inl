// Native Vulkan backend: remake effects. Included by gfx_vulkan.cpp after gfx_vk_terrain.inl (same translation unit, same globals).
// See docs/REMAKE_EFFECTS.md.
//
// The effect runtime of the game (W3DRemakeFx.cpp) plays effect recipes and hands over, every frame, world space quads and meshes with a
// material each (VkGfx_VfxSubmit), the lights the effects throw (VkGfx_AddEventLight) and the exposure of the frame. They are drawn by one
// shader pair (gfx_vfx.vert / .frag) into the multisampled HDR scene:
//   layer 0  decals, with the opaque scene, before its shadows and occlusion are multiplied in (they compensate like the terrain does)
//   layer 1  flipbooks, sprites, cloud shadows: after the lighting pass and after the scene's own particles, in the order submitted
//   layer 2  distortion (heat haze, shock fronts): last; each quad reads a copy of the scene drawn so far at a bent position
// The event lights light the opaque scene in the lighting pass (EventLightsPass) and the particles in their own shader.

#include "gfx_vk_vfx_shaders.h"

struct VfxUbo
{
	float viewProj[16], shadowVP[16], prevVP[16];
	float viewport[4], camPos[4], depthParams[4], mat0[4], mat1[4], sunDir[4], sunCol[4], skyCol[4], gndCol[4], prevRect[4], comp[4], camFwd[4], lightCfg[4];
	float lightPos[8][4], lightCol[8][4];
};
static_assert(sizeof(VfxUbo) == 3 * 64 + 13 * 16 + 16 * 16, "VfxUbo must match the std140 block in gfx_vfx.vert / .frag");

struct VfxBatch
{
	VkGfx_VfxMaterial m;
	uint32_t firstVertex = 0, vertexCount = 0, firstIndex = 0, indexCount = 0;
	float dist = 0.0f;			// mean distance of its vertices from the camera (layer 1: sorting against the game's own particles)
	bool drawn = false;
};

struct VfxState
{
	bool objects = false, failed = false;
	VkShaderModule vs = VK_NULL_HANDLE, fs = VK_NULL_HANDLE;
	VkDescriptorSetLayout dsl = VK_NULL_HANDLE;
	VkPipelineLayout layout = VK_NULL_HANDLE;
	std::map<uint32_t, VkPipeline> pipes;
	VkSampler sampAtlas = VK_NULL_HANDLE, sampClamp = VK_NULL_HANDLE, sampRepeat = VK_NULL_HANDLE, sampLut = VK_NULL_HANDLE;
	VkBuffer quadIndices = VK_NULL_HANDLE;
	Allocation quadAlloc;
	std::vector<TerrImage> textures;		// VkGfx_VfxTexture = index + 1
	std::vector<VfxBatch> batches[3];
	std::vector<VkGfx_VfxVertex> vertices[3];
	std::vector<uint16_t> indices[3];
	GpuTexture* grab = nullptr;				// layer 2: the scene drawn so far, copied before the distortion quads bend it
	std::vector<VkGfx_EventLight> lights;	// event lights of the frame (also in g_fx.lights for the scene)
	float exposure = 1.0f, flash[3] = { 0.0f, 0.0f, 0.0f }, shoulder = 0.0f;
	// emissive of the effect assets against this renderer's scale. It was 0.62 (the review pipeline's exposure) while the frame clipped
	// at sunlit white; the scene referred chain (docs/HDR.md) has the headroom for the assets' own values.
	float emissiveGain = 1.0f, lightGain = 1.0f;
	float spriteCap = -1.0f;		// GENERALS_VFX_LIGHT_CAP: one soft limit for every event light on particles (-1: each light's own)
	// Lit particles against the rest of the scene. The effect assets are graded in a review pipeline that shows a sunlit white surface at
	// about 0.6 of full scale (exposure 0.62 and a filmic curve); this renderer shows it at 1. And the maps of this game light with a
	// strong ambient part: a cloud takes light from all sides, so all of it would leave smoke flat and pale.
	float particleExposure = 0.62f, particleAmbient = 0.45f;
	int debug = 0;
	uint64_t quadsDrawn = 0, drawsDrawn = 0, frames = 0;
	bool lightsApplied = false;				// this frame's event lights were applied to the scene in the lighting pass
	// Sorting against the game's own particles (VkGfx_VfxBeginInterleave): layer 1 is submitted before the game draws its particles, back to
	// front; every blended particle draw of the game first draws the remake batches that lie farther from the camera than itself.
	bool interleave = false;
	bool uploaded[3] = { false, false, false };
	VkDeviceSize vOff[3] = { 0, 0, 0 }, iOff[3] = { 0, 0, 0 };
} g_vfx;

static void VfxDestroyTargets()
{
	// called after vkDeviceWaitIdle (DestroyPostTargets)
	if (g_vfx.grab) { DestroyGpuTexture(g_vfx.grab); g_vfx.grab = nullptr; }
}

// Layer 2: a copy of the scene drawn so far (the multisampled scene is resolved into B.hdr when its pass ends), for the distortion quads to read.
static bool VfxGrabScene()
{
	EndPass();
	if (!B.hdr || B.hdr->layout != VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL || !B.colorLoaded)
		return false;
	if (!g_vfx.grab)
	{
		g_vfx.grab = NewTarget(B.extent.width, B.extent.height, VK_FORMAT_R16G16B16A16_SFLOAT, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT);
		if (!g_vfx.grab) return false;
		Log("effects: distortion pass on (%ux%u scene copy)", B.extent.width, B.extent.height);
	}
	ImageBarrier(B.cmd, B.hdr->image, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_ASPECT_COLOR_BIT,
		VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_READ_BIT);
	ImageBarrier(B.cmd, g_vfx.grab->image, g_vfx.grab->layout, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_ASPECT_COLOR_BIT,
		VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_2_TRANSFER_BIT, 0, VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT);
	VkImageCopy ic{};
	ic.srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }; ic.dstSubresource = ic.srcSubresource;
	ic.extent = { B.extent.width, B.extent.height, 1 };
	vkCmdCopyImage(B.cmd, B.hdr->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, g_vfx.grab->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &ic);
	ImageBarrier(B.cmd, g_vfx.grab->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_ASPECT_COLOR_BIT,
		VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_READ_BIT);
	ImageBarrier(B.cmd, B.hdr->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_ASPECT_COLOR_BIT,
		VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_READ_BIT, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT);
	g_vfx.grab->layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
	return true;
}

static const uint32_t kVfxMaxQuads = 16384;

// ---- textures ---------------------------------------------------------------------------------------------------------------

// The mip chain of a DDS (pixels: the first level, avail: the bytes from there to the end of the file); the levels before "skip" are
// left out (a smaller copy of a big texture).
static VkGfx_VfxTexture VfxCreateTextureLevels(const uint8_t* pixels, size_t avail, uint32_t width, uint32_t height, uint32_t mips, uint32_t skip,
	VkFormat fmt, uint32_t blockBytes, uint32_t pixelBytes)
{
	if (blockBytes && !B.features.textureCompressionBC)
		return 0;
	auto levelBytes = [&](uint32_t w, uint32_t h) {
		return blockBytes ? (VkDeviceSize)std::max(1u, (w + 3) / 4) * std::max(1u, (h + 3) / 4) * blockBytes : (VkDeviceSize)w * h * pixelBytes;
	};
	skip = std::min(skip, mips - 1);
	VkDeviceSize start = 0;
	for (uint32_t m = 0; m < skip; ++m) start += levelBytes(std::max(width >> m, 1u), std::max(height >> m, 1u));
	width = std::max(width >> skip, 1u); height = std::max(height >> skip, 1u); mips -= skip;
	std::vector<VkBufferImageCopy> regions;
	VkDeviceSize off = 0;
	for (uint32_t m = 0; m < mips; ++m)
	{
		const uint32_t w = std::max(width >> m, 1u), h = std::max(height >> m, 1u);
		const VkDeviceSize bytes = levelBytes(w, h);
		if (start + off + bytes > avail) { Log("effects: DDS %ux%u is truncated at level %u", width, height, m); return 0; }
		VkBufferImageCopy r{};
		r.bufferOffset = off;
		r.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, m, 0, 1 };
		r.imageExtent = { w, h, 1 };
		regions.push_back(r);
		off += bytes;
	}
	TerrImage t;
	if (!TerrCreateImage(t, width, height, mips, 1, fmt, false))
		return 0;
	if (!TerrUploadLayer(t, 0, pixels + start, regions, off))
	{
		TerrFinishImage(t);
		return 0;
	}
	TerrFinishImage(t);
	g_vfx.textures.push_back(t);
	return (VkGfx_VfxTexture)g_vfx.textures.size();
}

static VkGfx_VfxTexture VfxCreateTexture(const uint8_t* d, size_t n)
{
	if (!B.ready || !d || n < 148)
		return 0;
	auto u32 = [&](size_t off) { uint32_t v; memcpy(&v, d + off, 4); return v; };
	if (u32(0) != 0x20534444u || u32(4) != 124 || u32(84) != 0x30315844u)
	{
		Log("effects: texture is not a DDS file with a DX10 header");
		return 0;
	}
	const uint32_t height = u32(12), width = u32(16), mips = std::max(u32(28), 1u), dxgi = u32(128);
	VkFormat fmt = VK_FORMAT_UNDEFINED;
	uint32_t blockBytes = 0, pixelBytes = 0;
	switch (dxgi)
	{
	case 98: fmt = VK_FORMAT_BC7_UNORM_BLOCK; blockBytes = 16; break;
	case 99: fmt = VK_FORMAT_BC7_SRGB_BLOCK; blockBytes = 16; break;
	case 83: fmt = VK_FORMAT_BC5_UNORM_BLOCK; blockBytes = 16; break;
	case 80: fmt = VK_FORMAT_BC4_UNORM_BLOCK; blockBytes = 8; break;
	case 71: fmt = VK_FORMAT_BC1_RGBA_UNORM_BLOCK; blockBytes = 8; break;
	case 72: fmt = VK_FORMAT_BC1_RGBA_SRGB_BLOCK; blockBytes = 8; break;
	case 28: fmt = VK_FORMAT_R8G8B8A8_UNORM; pixelBytes = 4; break;
	case 29: fmt = VK_FORMAT_R8G8B8A8_SRGB; pixelBytes = 4; break;
	case 87: fmt = VK_FORMAT_B8G8R8A8_UNORM; pixelBytes = 4; break;
	case 91: fmt = VK_FORMAT_B8G8R8A8_SRGB; pixelBytes = 4; break;
	case 10: fmt = VK_FORMAT_R16G16B16A16_SFLOAT; pixelBytes = 8; break;
	default: Log("effects: DDS with DXGI format %u is not supported", dxgi); return 0;
	}
	return VfxCreateTextureLevels(d + 148, n - 148, width, height, mips, 0, fmt, blockBytes, pixelBytes);
}

// A DDS with the legacy header (DXT1 / DXT5: the texture sets of remake models), sampled as sRGB or linear; levels wider than maxSize
// are left out.
static VkGfx_VfxTexture VfxCreateTextureLegacy(const uint8_t* d, size_t n, bool srgb, uint32_t maxSize)
{
	if (!B.ready || !d || n < 128)
		return 0;
	auto u32 = [&](size_t off) { uint32_t v; memcpy(&v, d + off, 4); return v; };
	if (u32(0) != 0x20534444u || u32(4) != 124)
		return 0;
	const uint32_t height = u32(12), width = u32(16), mips = std::max(u32(28), 1u), fourcc = u32(84);
	VkFormat fmt = VK_FORMAT_UNDEFINED;
	uint32_t blockBytes = 0;
	if (fourcc == 0x31545844u) { fmt = srgb ? VK_FORMAT_BC1_RGBA_SRGB_BLOCK : VK_FORMAT_BC1_RGBA_UNORM_BLOCK; blockBytes = 8; }		// DXT1
	else if (fourcc == 0x35545844u) { fmt = srgb ? VK_FORMAT_BC3_SRGB_BLOCK : VK_FORMAT_BC3_UNORM_BLOCK; blockBytes = 16; }		// DXT5
	else { Log("effects: legacy DDS with format %08x is not supported", fourcc); return 0; }
	uint32_t skip = 0;
	while (maxSize && skip + 1 < mips && (std::max(width, height) >> skip) > maxSize) ++skip;
	return VfxCreateTextureLevels(d + 128, n - 128, width, height, mips, skip, fmt, blockBytes, 0);
}

static VkImageView VfxView(VkGfx_VfxTexture t)
{
	return (t > 0 && (size_t)t <= g_vfx.textures.size()) ? g_vfx.textures[(size_t)t - 1].view : B.white->view;
}

// ---- pipeline -----------------------------------------------------------------------------------------------------------------

static bool VfxCreateObjects()
{
	if (g_vfx.objects) return true;
	if (g_vfx.failed) return false;
	g_vfx.failed = true;
	VkShaderModuleCreateInfo smi{ VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO };
	smi.codeSize = sizeof(g_gfxVfxVert); smi.pCode = g_gfxVfxVert;
	if (vkCreateShaderModule(B.device, &smi, nullptr, &g_vfx.vs) != VK_SUCCESS) return false;
	smi.codeSize = sizeof(g_gfxVfxFrag); smi.pCode = g_gfxVfxFrag;
	if (vkCreateShaderModule(B.device, &smi, nullptr, &g_vfx.fs) != VK_SUCCESS) return false;

	VkDescriptorSetLayoutBinding lb[11] = {};
	lb[0] = { 0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, nullptr };
	for (uint32_t i = 1; i < 11; ++i) lb[i] = { i, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr };
	VkDescriptorSetLayoutCreateInfo dli{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
	dli.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR; dli.bindingCount = 11; dli.pBindings = lb;
	if (vkCreateDescriptorSetLayout(B.device, &dli, nullptr, &g_vfx.dsl) != VK_SUCCESS) return false;
	VkPipelineLayoutCreateInfo pli{ VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
	pli.setLayoutCount = 1; pli.pSetLayouts = &g_vfx.dsl;
	if (vkCreatePipelineLayout(B.device, &pli, nullptr, &g_vfx.layout) != VK_SUCCESS) return false;

	auto sampler = [](VkSamplerMipmapMode mip, VkSamplerAddressMode addr, float maxLod, float aniso) -> VkSampler
	{
		VkSamplerCreateInfo ci{ VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO };
		ci.minFilter = VK_FILTER_LINEAR; ci.magFilter = VK_FILTER_LINEAR; ci.mipmapMode = mip;
		ci.addressModeU = addr; ci.addressModeV = addr; ci.addressModeW = addr;
		ci.minLod = 0.0f; ci.maxLod = maxLod;
		if (aniso > 1.0f && B.anisotropy) { ci.anisotropyEnable = VK_TRUE; ci.maxAnisotropy = std::min(aniso, B.props.limits.maxSamplerAnisotropy); }
		VkSampler s = VK_NULL_HANDLE;
		VKCHECK(vkCreateSampler(B.device, &ci, nullptr, &s));
		return s;
	};
	// atlases: the cells have an empty border, but only so wide: the small mip levels would mix neighbouring frames
	g_vfx.sampAtlas = sampler(VK_SAMPLER_MIPMAP_MODE_LINEAR, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, 4.0f, 1.0f);
	g_vfx.sampClamp = sampler(VK_SAMPLER_MIPMAP_MODE_LINEAR, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, VK_LOD_CLAMP_NONE, 8.0f);
	g_vfx.sampRepeat = sampler(VK_SAMPLER_MIPMAP_MODE_LINEAR, VK_SAMPLER_ADDRESS_MODE_REPEAT, VK_LOD_CLAMP_NONE, 8.0f);
	g_vfx.sampLut = sampler(VK_SAMPLER_MIPMAP_MODE_NEAREST, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, 0.25f, 1.0f);

	std::vector<uint16_t> idx((size_t)kVfxMaxQuads * 6);
	for (uint32_t q = 0; q < kVfxMaxQuads; ++q)
	{
		const uint16_t v = (uint16_t)(q * 4);
		uint16_t* o = &idx[(size_t)q * 6];
		o[0] = v; o[1] = v + 1; o[2] = v + 2; o[3] = v; o[4] = v + 2; o[5] = v + 3;
	}
	if (!CreateBuffer(idx.size() * 2, VK_BUFFER_USAGE_INDEX_BUFFER_BIT, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, g_vfx.quadIndices, g_vfx.quadAlloc))
		return false;
	memcpy(g_vfx.quadAlloc.mapped, idx.data(), idx.size() * 2);

	if (const char* e = getenv("GENERALS_VFX_EMISSIVE")) g_vfx.emissiveGain = (float)atof(e);
	if (const char* e = getenv("GENERALS_VFX_LIGHT")) g_vfx.lightGain = (float)atof(e);
	if (const char* e = getenv("GENERALS_VFX_LIGHT_CAP")) g_vfx.spriteCap = (float)atof(e);
	if (const char* e = getenv("GENERALS_VFX_DEBUG")) g_vfx.debug = atoi(e);
	if (const char* e = getenv("GENERALS_VFX_PARTICLE_EXPOSURE")) g_vfx.particleExposure = (float)atof(e);
	if (const char* e = getenv("GENERALS_VFX_PARTICLE_AMBIENT")) g_vfx.particleAmbient = (float)atof(e);
	g_vfx.failed = false;
	g_vfx.objects = true;
	Log("effects: shaders and samplers ready (emissive gain %.2f, event light gain %.2f)", g_vfx.emissiveGain, g_vfx.lightGain);
	return true;
}

// blend: 0 premultiplied over (additive when the shader writes alpha 0), 1 multiply. depth: 0 none, 1 test, 2 test with a bias towards the camera (decals)
static VkPipeline VfxPipeline(int blend, int depth, uint32_t samples)
{
	const uint32_t key = (uint32_t)blend | ((uint32_t)depth << 4) | (samples << 8);
	auto it = g_vfx.pipes.find(key);
	if (it != g_vfx.pipes.end())
		return it->second;
	const VkVertexInputAttributeDescription attrs[7] = {
		{ 0, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(VkGfx_VfxVertex, pos) }, { 1, 0, VK_FORMAT_R32G32_SFLOAT, offsetof(VkGfx_VfxVertex, uv) },
		{ 2, 0, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(VkGfx_VfxVertex, frame) }, { 3, 0, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(VkGfx_VfxVertex, tint) },
		{ 4, 0, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(VkGfx_VfxVertex, params) }, { 5, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(VkGfx_VfxVertex, right) },
		{ 6, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(VkGfx_VfxVertex, up) } };
	VkVertexInputBindingDescription bind{ 0, sizeof(VkGfx_VfxVertex), VK_VERTEX_INPUT_RATE_VERTEX };
	VkPipelineVertexInputStateCreateInfo vin{ VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO };
	vin.vertexBindingDescriptionCount = 1; vin.pVertexBindingDescriptions = &bind;
	vin.vertexAttributeDescriptionCount = 7; vin.pVertexAttributeDescriptions = attrs;
	VkPipelineInputAssemblyStateCreateInfo ia{ VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO };
	ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
	VkPipelineViewportStateCreateInfo vp{ VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO };
	vp.viewportCount = 1; vp.scissorCount = 1;
	VkPipelineRasterizationStateCreateInfo rs{ VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO };
	rs.polygonMode = VK_POLYGON_MODE_FILL; rs.lineWidth = 1.0f; rs.cullMode = VK_CULL_MODE_NONE; rs.frontFace = VK_FRONT_FACE_CLOCKWISE;
	if (depth == 2) { rs.depthBiasEnable = VK_TRUE; rs.depthBiasConstantFactor = -4.0f; rs.depthBiasSlopeFactor = -2.0f; }
	VkPipelineMultisampleStateCreateInfo ms{ VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO };
	ms.rasterizationSamples = (VkSampleCountFlagBits)(samples > 1 ? samples : 1);
	VkPipelineDepthStencilStateCreateInfo ds{ VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO };
	ds.depthTestEnable = depth ? VK_TRUE : VK_FALSE; ds.depthWriteEnable = VK_FALSE; ds.depthCompareOp = VK_COMPARE_OP_LESS_OR_EQUAL;
	VkPipelineColorBlendAttachmentState cba{};
	cba.blendEnable = VK_TRUE; cba.colorBlendOp = VK_BLEND_OP_ADD; cba.alphaBlendOp = VK_BLEND_OP_ADD;
	cba.srcAlphaBlendFactor = VK_BLEND_FACTOR_ZERO; cba.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
	if (blend == 1) { cba.srcColorBlendFactor = VK_BLEND_FACTOR_ZERO; cba.dstColorBlendFactor = VK_BLEND_FACTOR_SRC_COLOR; }
	else { cba.srcColorBlendFactor = VK_BLEND_FACTOR_ONE; cba.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA; }
	cba.colorWriteMask = 0x7;
	VkPipelineColorBlendStateCreateInfo cb{ VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO };
	cb.attachmentCount = 1; cb.pAttachments = &cba;
	VkDynamicState dyn[3] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR, VK_DYNAMIC_STATE_STENCIL_REFERENCE };
	VkPipelineDynamicStateCreateInfo dys{ VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO };
	dys.dynamicStateCount = 3; dys.pDynamicStates = dyn;
	VkPipelineShaderStageCreateInfo stages[2] = { { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO }, { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO } };
	stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT; stages[0].module = g_vfx.vs; stages[0].pName = "main";
	stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT; stages[1].module = g_vfx.fs; stages[1].pName = "main";
	VkFormat colorFormat = VK_FORMAT_R16G16B16A16_SFLOAT;
	VkPipelineRenderingCreateInfo ri{ VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO };
	ri.colorAttachmentCount = 1; ri.pColorAttachmentFormats = &colorFormat; ri.depthAttachmentFormat = VK_FORMAT_D32_SFLOAT_S8_UINT; ri.stencilAttachmentFormat = VK_FORMAT_D32_SFLOAT_S8_UINT;
	VkGraphicsPipelineCreateInfo pi{ VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO };
	pi.pNext = &ri; pi.stageCount = 2; pi.pStages = stages; pi.pVertexInputState = &vin; pi.pInputAssemblyState = &ia;
	pi.pViewportState = &vp; pi.pRasterizationState = &rs; pi.pMultisampleState = &ms; pi.pDepthStencilState = &ds;
	pi.pColorBlendState = &cb; pi.pDynamicState = &dys; pi.layout = g_vfx.layout;
	VkPipeline p = VK_NULL_HANDLE;
	VKCHECK(vkCreateGraphicsPipelines(B.device, VK_NULL_HANDLE, 1, &pi, nullptr, &p));
	g_vfx.pipes[key] = p;
	return p;
}

// ---- the light of the map, as the physically based draws use it -----------------------------------------------------------------
// The game lights a surface that faces the sun with ambient + diffuse and one that faces away with ambient alone (display values): the sun
// is the difference of the two, the sky is the ambient part pulled towards blue, the ground returns a part of both. All linear, before the
// exposure. (Submit() derives the same three colours for remake assets and the terrain.)
static void SceneLightColours(float* sunCol, float* sky, float* ground)
{
	float sun[3] = { g_sh.sun[0], g_sh.sun[1], g_sh.sun[2] };
	Norm3(sun);
	auto lin = [](float c) { return powf(std::min(std::max(c, 0.0f), 1.0f), 2.2f); };
	auto lum = [](const float* c) { return 0.3f * c[0] + 0.5f * c[1] + 0.2f * c[2]; };
	float ambL[3], difL[3], raw[3];
	for (int i = 0; i < 3; ++i)
	{
		ambL[i] = lin(g_fx.ambient[i]); difL[i] = lin(g_fx.diffuse[i]);
		raw[i] = std::max(lin(g_fx.ambient[i] + g_fx.diffuse[i]) - ambL[i], 0.0f);
	}
	const float sunLum = lum(raw), difLum = std::max(lum(difL), 1e-4f), ambLum = std::max(lum(ambL), 1e-4f);
	LookReadEnv();
	if (g_look.on && g_look.mapTint > 0.0f)
	{
		// Look D2 map-light coherence: drive sun chromaticity from the map's actual object lighting (including overhead fill lights
		// that tint snow and night maps) and ambient/sky from the map's ambient colour (no fixed blue pull), keeping bright daytime sun strength.
		const float night = std::min(std::max((g_pbr.emissiveLevel - 0.35f) / 0.65f, 0.0f), 1.0f);
		const float mt = std::min(std::max(g_look.mapTint + (1.0f - g_look.mapTint) * night, 0.0f), 1.0f);
		float flat[3];
		const float msZ = std::max(g_fx.mapSun[2], 0.0f);
		for (int i = 0; i < 3; ++i)
		{
			float v = g_fx.ambient[i] + g_fx.diffuse[i] * msZ;
			for (int k = 0; k < 2; ++k)
			{
				const float fx = g_fx.fill[k][0], fy = g_fx.fill[k][1], fz = g_fx.fill[k][2];
				const float flen = sqrtf(fx * fx + fy * fy + fz * fz);
				const float fup = flen > 1e-4f ? std::max(fz / flen, 0.0f) : 0.0f;
				v += g_fx.fill[k][4 + i] * fup;
			}
			flat[i] = lin(std::max(v, 0.02f));
		}
		// On snow maps where Look D2 removes the lilac cast from the snow terrain, apply the same gentle lilac
		// neutralization to the object sun & ambient so buildings share the snow's clean cool-white winter daylight.
		const float snowDl = std::min(std::max(g_look.snowDeLilac, 0.0f), 1.5f) * std::min(std::max(g_pbr.snow, 0.0f), 1.0f) * (1.0f - night);
		if (snowDl > 0.0f)
		{
			auto deLilacLight = [snowDl](float* c) {
				const float rbMin = std::min(c[0], c[2]);
				if (rbMin > c[1]) c[1] += (rbMin - c[1]) * std::min(0.65f * snowDl, 1.0f);
			};
			deLilacLight(flat);
			deLilacLight(ambL);
		}
		const float flatLum = std::max(lum(flat), 1e-4f);
		const float ambLum2 = std::max(lum(ambL), 1e-4f);
		for (int i = 0; i < 3; ++i)
		{
			const float fHue = flat[i] / flatLum;
			const float aHue = ambL[i] / ambLum2;
			sunCol[i] = sunLum > 1e-4f ? sunLum * (1.0f + (fHue - 1.0f) * mt) : 0.0f;
			sky[i] = ambLum * (1.0f + (aHue - 1.0f) * mt);
			ground[i] = (0.30f * sunLum * std::max(sun[2], 0.15f) + 0.55f * ambLum) * (1.0f + (aHue - 1.0f) * mt);
		}
		return;
	}
	const float skyTint[3] = { 0.80f, 1.0f, 1.30f };
	for (int i = 0; i < 3; ++i)
	{
		const float hue = ambL[i] / ambLum;
		sunCol[i] = sunLum > 1e-4f ? sunLum * (0.6f * raw[i] / sunLum + 0.4f * difL[i] / difLum) : 0.0f;
		sky[i] = ambLum * (0.55f * hue + 0.45f * skyTint[i]);
		ground[i] = (0.30f * sunLum * std::max(sun[2], 0.15f) + 0.55f * ambLum) * (0.75f * hue + 0.25f);
	}
}

// ---- drawing ------------------------------------------------------------------------------------------------------------------

static void VfxClear(int layer)
{
	g_vfx.batches[layer].clear(); g_vfx.vertices[layer].clear(); g_vfx.indices[layer].clear();
	g_vfx.uploaded[layer] = false;
	if (layer == 1) g_vfx.interleave = false;
}

static void VfxSubmit(int layer, const VkGfx_VfxMaterial& m, const VkGfx_VfxVertex* v, int nv, const unsigned short* idx, int ni)
{
	if (layer < 0 || layer > 2 || !v || nv <= 0)
		return;
	if (!idx && (nv / 4) > (int)kVfxMaxQuads) nv = (int)kVfxMaxQuads * 4;
	if (nv > 65535) return;
	VfxBatch b;
	b.m = m;
	b.firstVertex = (uint32_t)g_vfx.vertices[layer].size(); b.vertexCount = (uint32_t)nv;
	if (layer == 1 && B.projCaptured)
	{
		float iv[16];
		RigidInverse(B.lastView, iv);
		double sum = 0.0;
		for (int k = 0; k < nv; ++k)
		{
			const float dx = v[k].pos[0] - iv[12], dy = v[k].pos[1] - iv[13], dz = v[k].pos[2] - iv[14];
			sum += sqrt((double)(dx * dx + dy * dy + dz * dz));
		}
		b.dist = (float)(sum / nv);
	}
	g_vfx.vertices[layer].insert(g_vfx.vertices[layer].end(), v, v + nv);
	if (idx && ni > 0)
	{
		b.firstIndex = (uint32_t)g_vfx.indices[layer].size(); b.indexCount = (uint32_t)ni;
		g_vfx.indices[layer].insert(g_vfx.indices[layer].end(), idx, idx + ni);
	}
	// consecutive quads of the same material become one draw
	if (!idx && !g_vfx.batches[layer].empty())
	{
		VfxBatch& last = g_vfx.batches[layer].back();
		if (!last.indexCount && last.firstVertex + last.vertexCount == b.firstVertex && last.vertexCount + b.vertexCount <= kVfxMaxQuads * 4
			&& last.m.kind == m.kind && memcmp(last.m.tex, m.tex, sizeof(m.tex)) == 0 && last.m.gridX == m.gridX && last.m.gridY == m.gridY
			&& last.m.mvScale == m.mvScale && last.m.lightScale == m.lightScale && last.m.clampUv == m.clampUv && last.m.exposure == m.exposure)
		{
			last.dist = (last.dist * (float)last.vertexCount + b.dist * (float)b.vertexCount) / (float)(last.vertexCount + b.vertexCount);
			last.vertexCount += b.vertexCount;
			return;
		}
	}
	g_vfx.batches[layer].push_back(b);
}

// Draws the batches of a layer that are not drawn yet and lie at least `farther` from the camera; `final` forgets the layer afterwards.
static void VfxDrawPart(int layer, float farther, bool final);
static void VfxDraw(int layer)
{
	VfxDrawPart(layer, -1.0f, true);
	if (layer == 1) VfxDrawPart(2, -1.0f, true);		// the distortion bends everything see-through as well
}

static void VfxDrawPart(int layer, float farther, bool final)
{
	if (layer < 0 || layer > 2)
		return;
	std::vector<VfxBatch>& list = g_vfx.batches[layer];
	struct Forget { int layer; bool on; ~Forget() { if (on) VfxClear(layer); } } forget{ layer, final };
	if (list.empty())
		return;
	{
		bool any = false;
		for (const VfxBatch& b : list) if (!b.drawn && b.dist >= farther) { any = true; break; }
		if (!any) return;
	}
	if (!B.ready || !B.postOn || B.stage != 0 || B.curTarget || !B.hdr || !B.haveProj || !B.projCaptured || !VfxCreateObjects())
		return;
	if (layer >= 1)
	{
		// the opaque scene gets its shadows, its occlusion and the event lights before anything see-through is drawn over it
		if (!B.lightingApplied && B.scene3D && (B.rendering || B.depthLoaded))
			ApplyLightingMidFrame();
		if (!B.depthCopyDone && (B.rendering || B.depthLoaded))
			MakeDepthCopy();
		if (PassTimingOn() && layer == 1) { EndPass(); PassMark("scene, see-through and particles"); }
	}
	if (layer == 2 && !VfxGrabScene())
		return;
	if (!EnsureRendering())
		return;

	// vertices and indices of the layer go into the frame's ring buffer once
	const std::vector<VkGfx_VfxVertex>& verts = g_vfx.vertices[layer];
	const std::vector<uint16_t>& inds = g_vfx.indices[layer];
	if (!g_vfx.uploaded[layer])
	{
		g_vfx.vOff[layer] = RingTake(verts.size() * sizeof(VkGfx_VfxVertex), 16);
		g_vfx.iOff[layer] = inds.empty() ? 0 : RingTake(inds.size() * 2, 4);
		if (g_vfx.vOff[layer] == ~0ull || g_vfx.iOff[layer] == ~0ull) { B.ringOverflow = true; VfxClear(layer); return; }
		memcpy((char*)B.ringAlloc.mapped + g_vfx.vOff[layer], verts.data(), verts.size() * sizeof(VkGfx_VfxVertex));
		if (!inds.empty()) memcpy((char*)B.ringAlloc.mapped + g_vfx.iOff[layer], inds.data(), inds.size() * 2);
		g_vfx.uploaded[layer] = true;
	}
	const VkDeviceSize vOff = g_vfx.vOff[layer], iOff = g_vfx.iOff[layer];

	VfxUbo u;
	memset(&u, 0, sizeof(u));
	Multiply(B.lastView, B.lastProj, u.viewProj);
	const float vw = std::max(B.lastViewport[2], 1.0f), vh = std::max(B.lastViewport[3], 1.0f);
	u.viewport[0] = 1.0f / vw; u.viewport[1] = 1.0f / vh;
	if (g_taaOn && B.taa[0]) { u.viewport[2] = 2.0f * B.jitter[0] / vw; u.viewport[3] = 2.0f * B.jitter[1] / vh; }
	{
		float iv[16];
		RigidInverse(B.lastView, iv);
		u.camPos[0] = iv[12]; u.camPos[1] = iv[13]; u.camPos[2] = iv[14];
		u.camFwd[0] = -iv[8]; u.camFwd[1] = -iv[9]; u.camFwd[2] = -iv[10];		// the camera looks down its -z axis
		u.camPos[3] = g_gameTime >= 0.0f ? g_gameTime : (float)(GetTickCount() % 3600000) * 0.001f;
	}
	u.depthParams[0] = B.lastProj[10]; u.depthParams[1] = B.lastProj[14]; u.depthParams[2] = (float)B.extent.width; u.depthParams[3] = (float)B.extent.height;
	float sunCol[3], sky[3], ground[3];
	SceneLightColours(sunCol, sky, ground);
	for (int i = 0; i < 3; ++i)
	{
		u.sunDir[i] = g_sh.sun[i];
		u.sunCol[i] = sunCol[i] * g_pbr.exposure; u.skyCol[i] = sky[i] * g_pbr.exposure; u.gndCol[i] = ground[i] * g_pbr.exposure;
	}
	u.gndCol[3] = g_vfx.emissiveGain;
	// GENERALS_RT: without the raster shadow map the particles read the sun's depth map traced for them (gfx_vk_rt_post.inl, RtTraceSunMap)
	const bool rtMap = layer == 1 && RtFxMapValid() && ShadowsEnabled() && B.lightingApplied;
	const bool shadowMap = !rtMap && layer == 1 && g_sh.mapValid && g_sh.map && ShadowsEnabled() && B.lightingApplied;
	if (shadowMap)
	{
		memcpy(u.shadowVP, g_sh.lightVP, 64);
		u.sunDir[3] = (float)g_sh.mapSize; u.sunCol[3] = g_sh.range; u.skyCol[3] = g_sh.mapWorld;
	}
	else if (rtMap)
	{
		memcpy(u.shadowVP, g_rt.fxVP, 64);
		u.sunDir[3] = (float)g_rt.fxMap->width; u.sunCol[3] = g_rt.fxRange; u.skyCol[3] = g_rt.fxWorld;
	}
	const bool comp = layer == 0 && !B.lightingApplied;
	if (comp)
	{
		memcpy(u.prevVP, g_pbr.prevViewProj, 64);
		memcpy(u.prevRect, g_pbr.prevRect, 16);
		u.comp[0] = (g_pbr.prevVis && g_sh.vis) ? 1.0f : 0.0f;
		u.comp[1] = (g_pbr.prevAo && B.ao[0]) ? 1.0f : 0.0f;
		u.comp[2] = g_sh.strength;
	}
	u.comp[3] = (float)g_vfx.debug;
	const int nLights = (int)std::min<size_t>(g_vfx.lights.size(), 8);
	u.lightCfg[0] = (float)nLights;
	LookReadEnv();
	u.lightCfg[1] = g_look.Grade() && g_look.veil != 1.0f ? std::max(g_look.veil, 0.01f) : 0.0f;		// look options: smoke and dust cover (docs/LOOK.md)
	for (int i = 0; i < nLights; ++i)
	{
		const VkGfx_EventLight& l = g_vfx.lights[i];
		u.lightPos[i][0] = l.pos[0]; u.lightPos[i][1] = l.pos[1]; u.lightPos[i][2] = l.pos[2]; u.lightPos[i][3] = l.spriteRadius;
		for (int c = 0; c < 3; ++c) u.lightCol[i][c] = l.color[c] * l.spriteGain * g_vfx.lightGain;
		u.lightCol[i][3] = g_vfx.spriteCap >= 0.0f ? g_vfx.spriteCap : l.spriteCap;		// gfx_vfx.frag: lightOnParticle
	}

	VkViewport vp{ B.lastViewport[0], B.lastViewport[1], vw, vh, 0.0f, 1.0f };
	VkRect2D sc{};
	sc.offset = { (int32_t)B.lastViewport[0], (int32_t)B.lastViewport[1] };
	sc.extent = { std::min<uint32_t>((uint32_t)vw, B.passExtent.width - std::min<uint32_t>((uint32_t)B.lastViewport[0], B.passExtent.width)),
		std::min<uint32_t>((uint32_t)vh, B.passExtent.height - std::min<uint32_t>((uint32_t)B.lastViewport[1], B.passExtent.height)) };
	vkCmdSetViewport(B.cmd, 0, 1, &vp);
	vkCmdSetScissor(B.cmd, 0, 1, &sc);
	vkCmdSetStencilReference(B.cmd, VK_STENCIL_FACE_FRONT_AND_BACK, 0);

	const uint32_t samples = (B.hdrMs && B.depthMs) ? B.samples : 1;
	const VkSampler nearest = GetSampler(1, 1, 0, 3, 3, 1), screen = GetSampler(2, 2, 0, 3, 3, 1);
	const bool depthCopy = layer >= 1 && B.depthCopyDone && B.depthCopy;
	GpuTexture* vis = (u.comp[0] > 0.5f) ? g_sh.vis : B.white;
	GpuTexture* ao = (u.comp[1] > 0.5f) ? B.ao[0] : B.white;
	VkPipeline lastPipe = VK_NULL_HANDLE;
	for (VfxBatch& b : list)
	{
		if (b.drawn || b.dist < farther) continue;
		b.drawn = true;
		const int kind = b.m.kind;
		const bool onGround = kind == VKGFX_VFX_DECAL || kind == VKGFX_VFX_SCAR;
		if (kind == VKGFX_VFX_DISTORT && layer != 2) continue;
		const VkPipeline pipe = VfxPipeline(kind == VKGFX_VFX_CLOUD_SHADOW ? 1 : 0, (kind == VKGFX_VFX_CLOUD_SHADOW || kind == VKGFX_VFX_BEAM) ? 0 : (onGround ? 2 : 1), samples);
		if (!pipe) continue;
		const VkDeviceSize uOff = RingTake(sizeof(VfxUbo), B.uboAlign);
		if (uOff == ~0ull) { B.ringOverflow = true; break; }
		u.mat0[0] = (float)kind; u.mat0[1] = std::max(b.m.gridX, 1.0f); u.mat0[2] = std::max(b.m.gridY, 1.0f); u.mat0[3] = kind == VKGFX_VFX_DECAL ? (b.m.modelSet ? 1.0f : 0.0f) : b.m.mvScale;
		u.mat1[0] = b.m.lightScale; u.mat1[1] = ((kind == VKGFX_VFX_DECAL && b.m.tex[3]) || (kind == VKGFX_VFX_FLIPBOOK && b.m.tex[5])) ? 1.0f : 0.0f;
		u.mat1[2] = g_vfx.particleExposure * b.m.exposure; u.mat1[3] = g_vfx.particleAmbient;
		memcpy((char*)B.ringAlloc.mapped + uOff, &u, sizeof(u));
		if (pipe != lastPipe) { vkCmdBindPipeline(B.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe); lastPipe = pipe; }

		const bool atlas = b.m.gridX > 1.5f || b.m.gridY > 1.5f;
		const VkSampler matSamp = atlas ? g_vfx.sampAtlas : (b.m.clampUv ? g_vfx.sampClamp : g_vfx.sampRepeat);
		VkDescriptorBufferInfo ubo{ B.ring, uOff, sizeof(VfxUbo) };
		VkDescriptorImageInfo img[10];
		for (int i = 0; i < 5; ++i)
			img[i] = { ((kind == VKGFX_VFX_FLIPBOOK || kind == VKGFX_VFX_SCAR) && i == 4) ? g_vfx.sampLut : matSamp, VfxView(b.m.tex[i]), VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
		img[5] = { nearest, depthCopy ? B.depthCopy->view : B.white->view, depthCopy ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
		img[6] = { nearest, shadowMap ? g_sh.map->view : B.white->view, shadowMap ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
		if (rtMap) img[6] = { nearest, g_rt.fxMap->view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
		img[7] = { screen, (layer == 2 && g_vfx.grab) ? g_vfx.grab->view : vis->view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };		// distortion: the scene copy
		img[8] = { screen, ao->view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
		img[9] = { matSamp, VfxView(b.m.tex[5]), VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };		// flipbook: emissive index (BC4)
		VkWriteDescriptorSet w[11] = {};
		for (uint32_t i = 0; i < 11; ++i)
		{
			w[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET; w[i].dstBinding = i; w[i].descriptorCount = 1;
			w[i].descriptorType = i == 0 ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER : VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
			if (i > 0) w[i].pImageInfo = &img[i - 1];
		}
		w[0].pBufferInfo = &ubo;
		vkCmdPushDescriptorSetKHR(B.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, g_vfx.layout, 0, 11, w);

		const VkDeviceSize vb = vOff + (VkDeviceSize)b.firstVertex * sizeof(VkGfx_VfxVertex);
		vkCmdBindVertexBuffers(B.cmd, 0, 1, &B.ring, &vb);
		if (b.indexCount)
		{
			vkCmdBindIndexBuffer(B.cmd, B.ring, iOff + (VkDeviceSize)b.firstIndex * 2, VK_INDEX_TYPE_UINT16);
			vkCmdDrawIndexed(B.cmd, b.indexCount, 1, 0, 0, 0);
		}
		else
		{
			vkCmdBindIndexBuffer(B.cmd, g_vfx.quadIndices, 0, VK_INDEX_TYPE_UINT16);
			vkCmdDrawIndexed(B.cmd, (b.vertexCount / 4) * 6, 1, 0, 0, 0);
			g_vfx.quadsDrawn += b.vertexCount / 4;
		}
		++g_vfx.drawsDrawn;
	}
	if (layer == 2 && final && PassTimingOn()) { EndPass(); PassMark("distortion"); }
	if (layer == 1 && final)
	{
		if (PassTimingOn()) { EndPass(); PassMark("remake effects"); }
		if (++g_vfx.frames % 600 == 1)
			Log("effects: %.1f quads in %.1f draws per frame with effects (last 600), %u textures, %d event lights now", (double)g_vfx.quadsDrawn / 600.0, (double)g_vfx.drawsDrawn / 600.0, (unsigned)g_vfx.textures.size(), (int)g_vfx.lights.size());
		if (g_vfx.frames % 600 == 1) { g_vfx.quadsDrawn = 0; g_vfx.drawsDrawn = 0; }
	}
}

// ---- event lights on the scene, exposure --------------------------------------------------------------------------------------

static bool EffectLightsWanted() { return !g_vfx.lights.empty() && g_cfg.dynamicLights && g_vfx.lightGain > 0.0f; }
// the effects' lights, or the lamps of the remade models at night (gfx_vk_lamps.inl)
static bool EventLightsWanted() { return EffectLightsWanted() || (!g_lamps.frame.empty() && LampsWanted()) || NightRelightWanted(); }

// Night relight (gfx_post.frag PASS_EVENTLIGHTS): the night maps light everything in one strong, saturated blue with a weak moon. The
// surfaces are lit again: the moon keeps its strength (and its shadows) but loses most of its colour towards a faintly cool white, the
// sky's light is halved and loses its colour too. Per channel ratios "now / as the map has it" of the moon (sunCol) and the sky.
static void NightUbo(PostUbo& c, const float* sunCol, const float* sky)
{
	if (!NightRelightWanted()) return;
	const float night = LampsNight();
	auto ratio = [](const float* col, const float* tint, float desat, float gain, float* out)
	{
		const float l = 0.2126f * col[0] + 0.7152f * col[1] + 0.0722f * col[2];
		const float tl = std::max(0.2126f * tint[0] + 0.7152f * tint[1] + 0.0722f * tint[2], 1e-4f);
		for (int k = 0; k < 3; ++k)
		{
			const float want = (col[k] + (l * tint[k] / tl - col[k]) * desat) * gain;
			out[k] = col[k] > 1e-5f ? std::min(std::max(want / col[k], 0.0f), 4.0f) : 1.0f;
		}
	};
	// a moonlight cooler than white, the night sky bluer than that (GENERALS_NIGHT_MOON_TINT, _SKY_TINT)
	ratio(sunCol, g_lamps.moonTint, g_lamps.desat, g_lamps.moon, c.nightB);
	ratio(sky, g_lamps.skyTint, g_lamps.desat, g_lamps.sky, c.nightC);
	c.nightA[0] = g_lamps.relight * night;
	c.nightA[1] = tanf(g_lamps.moonDeg * 3.14159265f / 180.0f);
	{ static int n = 0; if (n++ < 2) Log("night: relight %.2f; moon x %.2f %.2f %.2f, sky x %.2f %.2f %.2f (map moon %.3f %.3f %.3f, sky %.3f %.3f %.3f)", c.nightA[0],
		c.nightB[0], c.nightB[1], c.nightB[2], c.nightC[0], c.nightC[1], c.nightC[2], sunCol[0], sunCol[1], sunCol[2], sky[0], sky[1], sky[2]); }
}

// Called by ApplyLightingMidFrame while the scene depth is readable, after shadows and occlusion were multiplied into the opaque scene.
static void EventLightsPass(const PostUbo& base, GpuTexture* shadowVis)
{
	g_vfx.lightsApplied = false;
	if (!EventLightsWanted() || !B.depthTex || !B.haveProj || !B.hdr)
		return;
	// the strongest first: it is the one that casts shadows, and only kMaxScreenLights are taken
	std::vector<const VkGfx_EventLight*> order;
	if (EffectLightsWanted())
		for (const VkGfx_EventLight& l : g_vfx.lights) order.push_back(&l);
	auto power = [](const VkGfx_EventLight* l) { return std::max(l->color[0], std::max(l->color[1], l->color[2])) * l->sceneGain; };
	std::stable_sort(order.begin(), order.end(), [&](const VkGfx_EventLight* x, const VkGfx_EventLight* y) { return power(x) > power(y); });
	PostUbo c = base;
	memset(c.nightA, 0, sizeof(c.nightA)); memset(c.nightB, 0, sizeof(c.nightB)); memset(c.nightC, 0, sizeof(c.nightC));
	float iv[16];
	RigidInverse(B.lastView, iv);
	FillCloudUbo(c, iv);
	int n = 0;
	for (const VkGfx_EventLight* l : order)
	{
		if (n >= kMaxScreenLights) break;
		c.lightPos[n][0] = l->pos[0]; c.lightPos[n][1] = l->pos[1]; c.lightPos[n][2] = l->pos[2]; c.lightPos[n][3] = std::max(l->range, 1.0f);
		for (int k = 0; k < 3; ++k) c.lightCol[n][k] = l->color[k] * l->sceneGain;
		c.lightCol[n][3] = 0.0f;
		++n;
	}
	c.lightCfg[0] = (float)n; c.lightCfg[1] = g_vfx.lightGain * g_cfg.dynamicLightStrength;
	GpuTexture* lightMap = nullptr;
	// GENERALS_RT: the strongest light's shadow is traced towards the light itself (exact also for lights near the ground, no lamp above it)
	const bool rtLights = g_sh.on && RtShadows() && g_rt.lightShadows;
	if (rtLights)
	{
		// third pass: the strongest few that cast shadows trace them (was: the strongest alone)
		bool sh = false;
		for (int i = 0; i < n && i < std::max(g_rt.lightShadowCount, 1); ++i)
			if (order[i]->shadow) { c.lightCol[i][3] = 1.0f; sh = true; }
		RtLightShadowParams(c, sh);
	}
	else if (!order.empty() && order[0]->shadow && g_sh.on)
	{
		// The shadow map looks straight down from a lamp over the light and covers 1.9 times the lamp's height around it. A light near
		// the ground gets a lamp high enough to cover the ground it lights (its shadows come out shorter than they should); a light
		// that is high itself (the nuclear fireball) is its own lamp, and its shadows are exact.
		const float wanted = std::min(std::max(0.16f * order[0]->range, 40.0f), 400.0f);
		const float above = std::max(order[0]->pos[2] - g_sh.groundZ, 0.0f);
		const float lamp = std::max(wanted - above, 1.0f);
		lightMap = RenderLightShadow(c, lamp, (lamp + above) * 2.2f + 80.0f);
		if (lightMap) c.lightCol[0][3] = 1.0f;
	}
	// the lamps of the remade models at night: those that light what the camera sees, strongest first; with ray tracing the first
	// GENERALS_LAMPS_SHADOWS of them trace their shadows
	if (LampsWanted() && !g_lamps.frame.empty())
	{
		float vp[16];
		Multiply(B.lastView, B.lastProj, vp);
		std::vector<const LampWorld*> lamps;
		const int nl = LampsSelect(vp, lamps);
		for (int i = 0; i < nl; ++i)
		{
			const LampWorld* l = lamps[i];
			for (int k = 0; k < 3; ++k) { c.lampPos[i][k] = l->pos[k]; c.lampCol[i][k] = l->col[k]; c.lampDir[i][k] = l->dir[k]; }
			c.lampPos[i][3] = l->range; c.lampCol[i][3] = l->dirness;
		}
		c.lampCfg[0] = (float)nl; c.lampCfg[1] = 1.0f; c.lampCfg[2] = rtLights ? (float)std::min(g_lamps.shadows, nl) : 0.0f;
		c.nightA[2] = rtLights ? (float)g_lamps.rays : 0.0f; c.nightA[3] = g_lamps.rayMin; c.nightB[3] = g_lamps.sum;
		{ static int n = 0; if (n++ < 3 || (n % 600) == 0) Log("lamps: %d of %u lit on the scene (%d may trace shadows, %d rays per pixel)", nl, (unsigned)g_lamps.frame.size(), (int)c.lampCfg[2], (int)c.nightA[2]); }
	}
	if (rtLights && !(c.shadowParams[0] > 0.5f)) c.shadowParams[3] = (float)(g_rt.frame & 1023);
	float sunCol[3], sky[3], ground[3];
	SceneLightColours(sunCol, sky, ground);
	for (int k = 0; k < 3; ++k) { c.cloudA[k] = sunCol[k] * g_pbr.exposure; c.cloudB[k] = sky[k] * 1.10f * g_pbr.exposure; }
	c.p0[3] = g_sh.strength; c.p1[3] = shadowVis ? 1.0f : 0.0f;
	NightUbo(c, sunCol, sky);
	// with lamps or the night relight: a copy of the scene so far, so that what glows by itself (lamps, windows, a lit yard) is not
	// brightened again by the lamps' light as if it were a lit surface, and the remade models are known by their mark (gfx_post.frag)
	GpuTexture* sceneCopy = ((c.lampCfg[0] > 0.0f || c.nightA[0] > 0.0f) && VfxGrabScene()) ? g_vfx.grab : nullptr;
	c.lampCfg[3] = sceneCopy ? 1.0f : 0.0f;
	GpuTexture* in[4] = { B.depthTex, lightMap, shadowVis, sceneCopy };
	if (B.hdrMs && B.depthMs)
		PostDraw(rtLights ? PASS_RTEVENTLIGHTS : PASS_EVENTLIGHTS, 4, in, c, B.hdrMs->image, B.hdrMs->view, B.hdrMs->format, B.extent, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, true, B.samples, B.hdr);
	else
		PostDraw(rtLights ? PASS_RTEVENTLIGHTS : PASS_EVENTLIGHTS, 4, in, c, B.hdr->image, B.hdr->view, B.hdr->format, B.extent, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, true);
	B.hdr->layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
	g_vfx.lightsApplied = true;
}

// Tone of the frame for the composite pass (gfx_post.frag, PASS_COMPOSITE: cloudC; docs/HDR.md). The exposure follows the map: by day
// 1 (sunlit white at 1), at night a little more (the 2003 night maps are lit dim for the display), on snow a little less (snow is the
// brightest ground there is). The emissive level of the time of day says how much night it is (0.3 by day, 1 at night).
static void ToneUbo(PostUbo& c)
{
	ToneReadEnv();
	const bool on = g_tone.On();
	{ static int last = -1; if (last != (int)on) { Log("tone: %s chain (knee %.2f, exposure day %.2f night %.2f snow %.2f)", on ? "scene referred" : "stock", g_tone.knee, g_tone.exposureDay, g_tone.exposureNight, g_tone.exposureSnow); last = (int)on; } }
	if (!on) { c.cloudC[0] = 0.0f; return; }
	const float night = std::min(std::max((g_pbr.emissiveLevel - 0.35f) / 0.65f, 0.0f), 1.0f);
	float exposure = g_tone.exposureDay + (g_tone.exposureNight - g_tone.exposureDay) * night;
	exposure *= 1.0f + (g_tone.exposureSnow - 1.0f) * std::min(std::max(g_pbr.snow, 0.0f), 1.0f);
	c.cloudB[1] = g_tone.hue;
	c.lightCfg[0] = g_tone.fireLo; c.lightCfg[1] = std::max(g_tone.fireHi, g_tone.fireLo + 0.01f); c.lightCfg[2] = g_tone.fireHue; c.lightCfg[3] = g_tone.whiteMax;
	c.cloudB[2] = g_tone.whiteLo; c.cloudB[3] = std::max(g_tone.whiteHi, g_tone.whiteLo + 0.01f);
	c.cloudC[0] = 1.0f; c.cloudC[1] = exposure; c.cloudC[2] = g_tone.knee; c.cloudC[3] = g_tone.debug ? 1.0f : 0.0f;
	c.p0[2] = g_postCfg.bloomIntensity > 0.0f ? g_tone.bloomIntensity * (g_postCfg.bloomIntensity / 0.16f) : 0.0f;
	// night: lamps and lit windows bloom more, and the blue cast of the night light leaves the darks (gfx_post.frag, PASS_COMPOSITE)
	c.p0[2] *= 1.0f + (g_tone.nightBloom - 1.0f) * night;
	c.lightPos[0][0] = g_tone.nightGrade * night; c.lightPos[0][1] = 0.0f; c.lightPos[0][2] = 0.0f; c.lightPos[0][3] = 0.0f;
}

// Look options of the frame (docs/LOOK.md): toe, vibrance, snow de-lilac, saturation and contrast for the composite pass;
// sharpening (optionally masked between remake models and terrain) for the output pass.
// Only with the scene referred chain: the stock chain (no remake pack) stays exactly as it was.
static void LookUbo(PostUbo& c, bool output)
{
	LookReadEnv();
	c.look[0] = c.look[1] = c.look[2] = c.look[3] = 0.0f;
	if (!g_look.Grade()) return;
	c.look[3] = 1.0f;
	if (output) { c.look[1] = g_look.terrainSharpen; c.look[2] = g_look.sharpen; return; }
	const float day = 1.0f - std::min(std::max((g_pbr.emissiveLevel - 0.35f) / 0.65f, 0.0f), 1.0f);
	c.look[0] = g_look.toe; c.look[1] = g_look.vibrance; c.look[2] = std::max(g_look.snowDeLilac, 0.0f) * day;
	c.p1[0] = g_look.saturation; c.p1[1] = g_look.contrast;
}

// exposure and flash of the frame for the composite pass (gfx_post.frag, PASS_COMPOSITE: cloudA)
static void EventExposure(PostUbo& c)
{
	c.cloudA[0] = g_vfx.exposure - 1.0f;
	LookReadEnv();
	if (g_look.Grade()) c.cloudA[0] *= g_look.eventExposure;		// look options: less of the effects' exposure dip (docs/LOOK.md)
	c.cloudA[1] = g_vfx.flash[0]; c.cloudA[2] = g_vfx.flash[1]; c.cloudA[3] = g_vfx.flash[2];
	c.cloudB[0] = g_vfx.shoulder;
}

// GENERALS_RT: the shadow map is rendered for the remake effects only when they are loaded (gfx_vk_shadow.inl, ShadowStage)
static bool VfxWantsShadowMap() { return !g_vfx.textures.empty(); }
