// Native Vulkan backend: the ray traced parts of the lighting passes (GENERALS_RT, docs/RAYTRACING.md). Included at the end of gfx_vk_post.inl,
// after the shadow map code (gfx_vk_shadow.inl), which these replace when ray tracing is on:
//   - the light pulses' shadows (PASS_LIGHTS, PASS_EVENTLIGHTS): rays towards the light instead of a depth map from a lamp above it
//   - the sun's depth map of the remake effects' lit particles: traced per texel instead of rasterised from the frame's casters
// With both, the raster shadow maps are not rendered at all while ray tracing is on.

// a general 4x4 inverse (the light matrices are scaled orthographic or perspective, not rigid)
static bool RtInvert4(const float* m, float* out)
{
	float inv[16];
	inv[0] = m[5] * m[10] * m[15] - m[5] * m[11] * m[14] - m[9] * m[6] * m[15] + m[9] * m[7] * m[14] + m[13] * m[6] * m[11] - m[13] * m[7] * m[10];
	inv[4] = -m[4] * m[10] * m[15] + m[4] * m[11] * m[14] + m[8] * m[6] * m[15] - m[8] * m[7] * m[14] - m[12] * m[6] * m[11] + m[12] * m[7] * m[10];
	inv[8] = m[4] * m[9] * m[15] - m[4] * m[11] * m[13] - m[8] * m[5] * m[15] + m[8] * m[7] * m[13] + m[12] * m[5] * m[11] - m[12] * m[7] * m[9];
	inv[12] = -m[4] * m[9] * m[14] + m[4] * m[10] * m[13] + m[8] * m[5] * m[14] - m[8] * m[6] * m[13] - m[12] * m[5] * m[10] + m[12] * m[6] * m[9];
	inv[1] = -m[1] * m[10] * m[15] + m[1] * m[11] * m[14] + m[9] * m[2] * m[15] - m[9] * m[3] * m[14] - m[13] * m[2] * m[11] + m[13] * m[3] * m[10];
	inv[5] = m[0] * m[10] * m[15] - m[0] * m[11] * m[14] - m[8] * m[2] * m[15] + m[8] * m[3] * m[14] + m[12] * m[2] * m[11] - m[12] * m[3] * m[10];
	inv[9] = -m[0] * m[9] * m[15] + m[0] * m[11] * m[13] + m[8] * m[1] * m[15] - m[8] * m[3] * m[13] - m[12] * m[1] * m[11] + m[12] * m[3] * m[9];
	inv[13] = m[0] * m[9] * m[14] - m[0] * m[10] * m[13] - m[8] * m[1] * m[14] + m[8] * m[2] * m[13] + m[12] * m[1] * m[10] - m[12] * m[2] * m[9];
	inv[2] = m[1] * m[6] * m[15] - m[1] * m[7] * m[14] - m[5] * m[2] * m[15] + m[5] * m[3] * m[14] + m[13] * m[2] * m[7] - m[13] * m[3] * m[6];
	inv[6] = -m[0] * m[6] * m[15] + m[0] * m[7] * m[14] + m[4] * m[2] * m[15] - m[4] * m[3] * m[14] - m[12] * m[2] * m[7] + m[12] * m[3] * m[6];
	inv[10] = m[0] * m[5] * m[15] - m[0] * m[7] * m[13] - m[4] * m[1] * m[15] + m[4] * m[3] * m[13] + m[12] * m[1] * m[7] - m[12] * m[3] * m[5];
	inv[14] = -m[0] * m[5] * m[14] + m[0] * m[6] * m[13] + m[4] * m[1] * m[14] - m[4] * m[2] * m[13] - m[12] * m[1] * m[6] + m[12] * m[2] * m[5];
	inv[3] = -m[1] * m[6] * m[11] + m[1] * m[7] * m[10] + m[5] * m[2] * m[11] - m[5] * m[3] * m[10] - m[9] * m[2] * m[7] + m[9] * m[3] * m[6];
	inv[7] = m[0] * m[6] * m[11] - m[0] * m[7] * m[10] - m[4] * m[2] * m[11] + m[4] * m[3] * m[10] + m[8] * m[2] * m[7] - m[8] * m[3] * m[6];
	inv[11] = -m[0] * m[5] * m[11] + m[0] * m[7] * m[9] + m[4] * m[1] * m[11] - m[4] * m[3] * m[9] - m[8] * m[1] * m[7] + m[8] * m[3] * m[5];
	inv[15] = m[0] * m[5] * m[10] - m[0] * m[6] * m[9] - m[4] * m[1] * m[10] + m[4] * m[2] * m[9] + m[8] * m[1] * m[6] - m[8] * m[2] * m[5];
	const float det = m[0] * inv[0] + m[1] * inv[4] + m[2] * inv[8] + m[3] * inv[12];
	if (fabsf(det) < 1e-30f) return false;
	for (int i = 0; i < 16; ++i) out[i] = inv[i] / det;
	return true;
}

// The light pulse passes with traced shadows (gfx_post.frag, rtLightShadow): shadowParams x how many of the strongest lights cast shadows (0 = none),
// y radius of the light's sphere, z rays per pixel, w frame number.
static void RtLightShadowParams(PostUbo& c, bool on)
{
	c.shadowParams[0] = on ? (float)std::max(g_rt.lightShadowCount, 1) : 0.0f;
	c.shadowParams[1] = g_rt.lightRadius;
	c.shadowParams[2] = (float)g_rt.lightRays;
	c.shadowParams[3] = (float)(g_rt.frame & 1023);
}

// The sun's depth map that the remake effects' lit particles read (gfx_vfx.frag, sunShadow), traced: the light's box is fitted around the
// view exactly as for the raster map (BuildLightMatrix), one ray per texel from its near side along the light (PASS_RTSUNMAP). The particles
// only need a soft shadow (they filter it over several world units), so the map is smaller than the raster one: GENERALS_RT_FXMAP texels
// (1024; 0 = keep the raster map for them). The result goes into g_rt.fx*, read by VfxDrawPart.
static bool RtTraceSunMap(const float* invView)
{
	g_rt.fxValid = false;
	const uint32_t size = (uint32_t)g_rt.fxMapSize;
	if (!size || !RtShadows()) return false;
	if (!g_rt.fxMap || g_rt.fxMap->width != size)
	{
		if (g_rt.fxMap) B.deferredTextures.push_back(g_rt.fxMap);
		g_rt.fxMap = NewTarget(size, size, VK_FORMAT_R32_SFLOAT, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT);
		if (!g_rt.fxMap) return false;
	}
	float vp[16], range = 1.0f, mapWorld = 1.0f;
	const uint32_t keep = g_sh.mapSize;
	g_sh.mapSize = size;		// the light box snaps to this map's texel grid
	const bool ok = BuildLightMatrix(B.lastProj, invView, g_sh.groundZ, vp, range, mapWorld);
	g_sh.mapSize = keep;
	float inv[16];
	if (!ok || !RtInvert4(vp, inv)) return false;
	PostUbo a;
	memset(&a, 0, sizeof(a));
	memcpy(a.invView, inv, 64);
	a.texel[0] = 1.0f / size; a.texel[1] = 1.0f / size; a.texel[2] = (float)size; a.texel[3] = (float)size;
	GpuTexture* in[4] = { nullptr, nullptr, nullptr, nullptr };
	const VkExtent2D ext = { size, size };
	PostDraw(PASS_RTSUNMAP, false, in, a, g_rt.fxMap->image, g_rt.fxMap->view, g_rt.fxMap->format, ext, VK_IMAGE_LAYOUT_UNDEFINED, false);
	g_rt.fxMap->layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL; ToSampled(g_rt.fxMap);
	memcpy(g_rt.fxVP, vp, 64);
	g_rt.fxRange = range; g_rt.fxWorld = mapWorld; g_rt.fxValid = true;
	return true;
}

static bool RtFxMapValid() { return g_rt.fxValid && g_rt.fxMap && RtShadows(); }

static void SceneLightColours(float* sunCol, float* sky, float* ground);		// gfx_vk_vfx.inl: the sun, sky and ground light of the remake shading

// GENERALS_RT=4: one bounce of light at the occlusion's (half) resolution: traced (PASS_RTGI, a cosine ray and a sun ray per sample,
// GENERALS_RT_GI_RAYS, at least 2), a depth aware blur across and down (PASS_RTGIBLUR, GENERALS_RT_GI_BLUR full resolution pixels per tap),
// then a temporal accumulation with variance clipping (PASS_RTGIACCUM, GENERALS_RT_GI_ACCUM). The remake models read the result one frame
// later (binding 3 of set 1, RtSlotBegin), reprojected like last frame's shadow and occlusion. Called by RunAoPasses with its uniform block.
static void RtGiPasses(const PostUbo& aoUbo, const PostUbo& base)
{
	if (!RtBounce() || !g_rt.giDenoised || !B.ao[0] || !B.depthTex) return;
	const uint32_t w = B.ao[0]->width, h = B.ao[0]->height;
	bool fresh = false;
	auto ensure = [&](GpuTexture*& t) -> bool
	{
		if (t && t->width == w && t->height == h) return true;
		if (t) B.deferredTextures.push_back(t);
		t = NewTarget(w, h, VK_FORMAT_R16G16B16A16_SFLOAT, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT);
		fresh = true;
		return t != nullptr;
	};
	if (!ensure(g_rt.giTmp[0]) || !ensure(g_rt.giTmp[1]) || !ensure(g_rt.giHist[0]) || !ensure(g_rt.giHist[1])) { g_rt.giValid = false; return; }
	if (fresh) g_rt.giValid = false;
	const VkExtent2D ext = { w, h };
	PostUbo a = aoUbo;
	float sunCol[3], sky[3], ground[3];
	SceneLightColours(sunCol, sky, ground);
	float s[3] = { g_sh.sun[0], g_sh.sun[1], g_sh.sun[2] };
	Norm3(s);
	for (int i = 0; i < 3; ++i) { a.cloudA[i] = sunCol[i]; a.cloudB[i] = sky[i] * 1.10f; a.cloudC[i] = ground[i]; a.sunDir[i] = s[i]; }
	a.sunDir[3] = 0.0f;
	a.shadowParams[2] = (float)std::max(g_rt.giRays, 2); a.shadowParams[3] = (float)(g_rt.frame & 1023);
	a.p1[3] = g_rt.giRange;
	// third pass: the rays read last frame's picture where their hit was on screen (PASS_RTGI)
	const bool histOn = g_rt.hist && g_rt.histValid && g_rt.histFrame + 1 == g_rt.frame;
	memcpy(a.lightVP, g_pbr.prevViewProj, 64);
	memcpy(a.lightPos[0], g_pbr.prevRect, 16);
	a.lightCfg[0] = std::max(g_pbr.exposure, 1e-3f); a.lightCfg[1] = histOn ? 1.0f : 0.0f; a.lightCfg[2] = g_rt.histPixScale; a.lightCfg[3] = g_rt.bounceGain;
	GpuTexture* inD[4] = { B.depthTex, nullptr, nullptr, nullptr };
	PostDraw(PASS_RTGI, false, inD, a, g_rt.giTmp[0]->image, g_rt.giTmp[0]->view, g_rt.giTmp[0]->format, ext, VK_IMAGE_LAYOUT_UNDEFINED, false);
	g_rt.giTmp[0]->layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL; ToSampled(g_rt.giTmp[0]);
	if (g_rt.giBlur > 0.0f)
	{
		a.p2[0] = g_rt.giBlur / (float)B.extent.width; a.p2[1] = 0.0f;
		GpuTexture* inH[4] = { g_rt.giTmp[0], B.depthTex, nullptr, nullptr };
		PostDraw(PASS_RTGIBLUR, false, inH, a, g_rt.giTmp[1]->image, g_rt.giTmp[1]->view, g_rt.giTmp[1]->format, ext, VK_IMAGE_LAYOUT_UNDEFINED, false);
		g_rt.giTmp[1]->layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL; ToSampled(g_rt.giTmp[1]);
		a.p2[0] = 0.0f; a.p2[1] = g_rt.giBlur / (float)B.extent.height;
		GpuTexture* inV[4] = { g_rt.giTmp[1], B.depthTex, nullptr, nullptr };
		PostDraw(PASS_RTGIBLUR, false, inV, a, g_rt.giTmp[0]->image, g_rt.giTmp[0]->view, g_rt.giTmp[0]->format, ext, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, false);
		g_rt.giTmp[0]->layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL; ToSampled(g_rt.giTmp[0]);
	}
	// temporal accumulation into the other history image (as RtAccumulate, rgb)
	const int n = 1 - g_rt.giCur;
	GpuTexture* hist = g_rt.giHist[g_rt.giCur];
	const bool valid = g_rt.giValid && g_rt.giFrame + 1 == g_rt.frame && hist->layout == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
	float iv[16];
	RigidInverse(B.lastView, iv);
	PostUbo c = base;
	const float fw = (float)B.extent.width, fh = (float)B.extent.height;
	c.texel[0] = 1.0f / fw; c.texel[1] = 1.0f / fh; c.texel[2] = fw; c.texel[3] = fh;
	c.proj[0] = B.lastProj[0]; c.proj[1] = B.lastProj[5]; c.proj[2] = B.lastProj[10]; c.proj[3] = B.lastProj[14];
	c.p2[3] = B.lastProj[11] < 0.0f ? -1.0f : 1.0f; memcpy(c.viewRect, B.lastViewport, 16);
	memcpy(c.invView, iv, 64);
	memcpy(c.lightVP, g_pbr.prevViewProj, 64);
	memcpy(c.sunDir, g_pbr.prevRect, 16);
	c.p0[0] = g_rt.giAccum; c.p0[1] = valid ? 1.0f : 0.0f; c.p0[2] = g_rt.giClip; c.p0[3] = 0.0f;
	GpuTexture* inA[4] = { B.depthTex, g_rt.giTmp[0], valid ? hist : nullptr, nullptr };
	PostDraw(PASS_RTGIACCUM, false, inA, c, g_rt.giHist[n]->image, g_rt.giHist[n]->view, g_rt.giHist[n]->format, ext, VK_IMAGE_LAYOUT_UNDEFINED, false);
	g_rt.giHist[n]->layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL; ToSampled(g_rt.giHist[n]);
	g_rt.giCur = n; g_rt.giFrame = g_rt.frame; g_rt.giValid = true;
}

// ---- third pass: last frame's picture for the rays ----------------------------------------------------------------------------
// Reflection and bounce rays need the light leaving what they hit. The finished scene image of a frame has exactly that for everything
// the camera saw: every light, shadow, texture, team colour, lamp and effect. RtSceneHistory keeps it for the next frame's rays
// (rtSceneHist, set 1 binding 4): PASS_RTSCENE writes the scene image (colour as displayed) and the distance along the view (alpha, so
// a ray can tell whether its hit point is what the camera saw there) at half resolution, or full (high, ultra); every further level is
// a blur of the one before (a blit), so a wide cone reads a coarse level instead of needing many rays.
// Called by RunPostProcess once the scene image holds everything (effects included) and the depth buffer is readable.
static const uint32_t kRtHistLevels = 6;

static void RtHistBarrier(VkImage img, uint32_t level, uint32_t count, VkImageLayout from, VkImageLayout to, VkPipelineStageFlags2 srcStage, VkAccessFlags2 srcAccess,
	VkPipelineStageFlags2 dstStage, VkAccessFlags2 dstAccess)
{
	VkImageMemoryBarrier2 b{ VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2 };
	b.srcStageMask = srcStage; b.srcAccessMask = srcAccess; b.dstStageMask = dstStage; b.dstAccessMask = dstAccess;
	b.oldLayout = from; b.newLayout = to; b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED; b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	b.image = img; b.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, level, count, 0, 1 };
	VkDependencyInfo d{ VK_STRUCTURE_TYPE_DEPENDENCY_INFO };
	d.imageMemoryBarrierCount = 1; d.pImageMemoryBarriers = &b;
	vkCmdPipelineBarrier2(B.cmd, &d);
}

static void RtSceneHistory(const PostUbo& base)
{
	if (!RtActive() || !(g_rt.reflRays > 0 || g_rt.bounce > 0 || g_rt.water) || !B.hdr || !B.depthTex) return;
	const uint32_t w = g_rt.histFull ? B.extent.width : (B.extent.width + 1) / 2, h = g_rt.histFull ? B.extent.height : (B.extent.height + 1) / 2;
	if (!g_rt.hist || g_rt.hist->width != w || g_rt.hist->height != h)
	{
		if (g_rt.hist)
		{
			// the frames in flight may still read it: the image goes with the deferred textures, its level 0 view with it
			GpuTexture* v0 = new GpuTexture();
			v0->view = g_rt.histView0;
			B.deferredTextures.push_back(v0);
			B.deferredTextures.push_back(g_rt.hist);
			g_rt.hist = nullptr; g_rt.histView0 = VK_NULL_HANDLE;
		}
		g_rt.histValid = false;
		GpuTexture* t = new GpuTexture();
		t->format = VK_FORMAT_R16G16B16A16_SFLOAT; t->width = w; t->height = h; t->levels = kRtHistLevels; t->renderTarget = true;
		VkImageCreateInfo ci{ VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
		ci.imageType = VK_IMAGE_TYPE_2D; ci.format = t->format; ci.extent = { w, h, 1 }; ci.mipLevels = kRtHistLevels; ci.arrayLayers = 1;
		ci.samples = VK_SAMPLE_COUNT_1_BIT; ci.tiling = VK_IMAGE_TILING_OPTIMAL; ci.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
		ci.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
		if (vkCreateImage(B.device, &ci, nullptr, &t->image) != VK_SUCCESS) { delete t; return; }
		VkMemoryRequirements req;
		vkGetImageMemoryRequirements(B.device, t->image, &req);
		t->alloc = Allocate(req, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, false);
		if (t->alloc.block < 0) { vkDestroyImage(B.device, t->image, nullptr); delete t; return; }
		vkBindImageMemory(B.device, t->image, t->alloc.memory, t->alloc.offset);
		VkImageViewCreateInfo vi{ VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };
		vi.image = t->image; vi.viewType = VK_IMAGE_VIEW_TYPE_2D; vi.format = t->format; vi.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, kRtHistLevels, 0, 1 };
		if (vkCreateImageView(B.device, &vi, nullptr, &t->view) != VK_SUCCESS) { DestroyGpuTexture(t); return; }
		vi.subresourceRange.levelCount = 1;
		if (vkCreateImageView(B.device, &vi, nullptr, &g_rt.histView0) != VK_SUCCESS) { DestroyGpuTexture(t); g_rt.histView0 = VK_NULL_HANDLE; return; }
		g_rt.hist = t;
	}
	GpuTexture* H = g_rt.hist;
	float iv[16];
	RigidInverse(B.lastView, iv);
	PostUbo a = base;
	const float fw = (float)B.extent.width, fh = (float)B.extent.height;
	a.texel[0] = 1.0f / fw; a.texel[1] = 1.0f / fh; a.texel[2] = fw; a.texel[3] = fh;
	a.proj[0] = B.lastProj[0]; a.proj[1] = B.lastProj[5]; a.proj[2] = B.lastProj[10]; a.proj[3] = B.lastProj[14];
	a.p2[3] = B.lastProj[11] < 0.0f ? -1.0f : 1.0f; memcpy(a.viewRect, B.lastViewport, 16);
	memcpy(a.invView, iv, 64);
	GpuTexture* in[4] = { B.hdr, B.depthTex, nullptr, nullptr };
	const VkExtent2D ext = { w, h };
	// level 0 (PostDraw takes it to the attachment layout; what it held is not needed)
	PostDraw(PASS_RTSCENE, 0, in, a, H->image, g_rt.histView0, H->format, ext, VK_IMAGE_LAYOUT_UNDEFINED, false);
	RtHistBarrier(H->image, 0, 1, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
		VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_READ_BIT);
	RtHistBarrier(H->image, 1, kRtHistLevels - 1, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_2_TRANSFER_BIT,
		0, VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT);
	int32_t lw = (int32_t)w, lh = (int32_t)h;
	for (uint32_t i = 1; i < kRtHistLevels; ++i)
	{
		const int32_t nw = std::max(lw / 2, 1), nh = std::max(lh / 2, 1);
		VkImageBlit bl{};
		bl.srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, i - 1, 0, 1 }; bl.dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, i, 0, 1 };
		bl.srcOffsets[1] = { lw, lh, 1 }; bl.dstOffsets[1] = { nw, nh, 1 };
		vkCmdBlitImage(B.cmd, H->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, H->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &bl, VK_FILTER_LINEAR);
		RtHistBarrier(H->image, i, 1, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
			VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_READ_BIT);
		lw = nw; lh = nh;
	}
	RtHistBarrier(H->image, 0, kRtHistLevels, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_READ_BIT,
		VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_READ_BIT);
	H->layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
	g_rt.histFrame = g_rt.frame; g_rt.histValid = true;
	// texels of the picture per unit of (size / distance along the view): projection [1][1] * half the scene's height in texels
	g_rt.histPixScale = fabsf(B.lastProj[5]) * 0.5f * B.lastViewport[3] * ((float)h / fh);
}

// what the shaders' RtView needs beyond the sun and sky colours: 1 when last frame's picture can be read by this frame's rays
static inline bool RtHistReady() { return g_rt.hist && g_rt.histValid && g_rt.histFrame + 1 == g_rt.frame; }
