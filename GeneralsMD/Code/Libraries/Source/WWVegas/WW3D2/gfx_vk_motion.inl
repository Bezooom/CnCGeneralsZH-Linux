// Native Vulkan backend: where the moving objects of this frame were on screen in the previous frame. Included by gfx_vk_post.inl after
// gfx_vk_shadow.inl.
//
// The temporal anti-aliasing blends every pixel with the result of the frames before, looked up where the pixel's surface point was in
// the previous frame. From the depth buffer and the two cameras alone that place is only right for things that stand still: a tank that
// drives was blended with the image of a neighbouring part of itself and went soft for as long as it moved.
//
// The opaque draws of the scene are remembered for the shadow map (RecordCaster). Those that come from a static vertex buffer (models)
// are matched with the same draw of the previous frame; where the world matrix changed, the object moved. These draws, and only these,
// are drawn once more into a small image: per pixel the offset to the previous screen position and the distance from the camera. The
// temporal pass takes the offset where the distance says that the moving object is what the pixel shows. Nothing is drawn while nothing
// moves. Vertices that are transformed on the CPU (skinned infantry) have no world matrix to compare and stay as before.


struct MotionState
{
	GpuTexture* image = nullptr;		// rg: previous minus current position in texture coordinates, b: distance from the camera, a: 1 where a moving object was drawn
	GpuTexture* depth = nullptr;
	std::unordered_map<uint64_t, std::array<float, 16>> prev;		// world matrices of the previous frame's draws, by buffer range and order
	std::unordered_map<uint64_t, uint32_t> seen;						// how often a buffer range was drawn so far (instances of one model)
	std::unordered_map<uint64_t, uint32_t> pbrSeen;						// the same for the physically based draws of this frame (MotionToPrev)
	int logged = 0;
} g_motion;

bool CreateMotionTargets()
{
	if (!g_taaOn)
		return false;
	g_motion.image = NewTarget(B.extent.width, B.extent.height, VK_FORMAT_R16G16B16A16_SFLOAT, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT);
	g_motion.depth = NewTarget(B.extent.width, B.extent.height, VK_FORMAT_D32_SFLOAT, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT, VK_IMAGE_ASPECT_DEPTH_BIT);
	if (g_motion.depth) g_motion.depth->isDepth = true;
	if (!g_motion.image || !g_motion.depth)
	{
		Log("motion image could not be created: moving objects are blended as if they stood still");
		if (g_motion.image) { DestroyGpuTexture(g_motion.image); g_motion.image = nullptr; }
		if (g_motion.depth) { DestroyGpuTexture(g_motion.depth); g_motion.depth = nullptr; }
		return false;
	}
	return true;
}

void DestroyMotionTargets()
{
	if (g_motion.image) { DestroyGpuTexture(g_motion.image); g_motion.image = nullptr; }
	if (g_motion.depth) { DestroyGpuTexture(g_motion.depth); g_motion.depth = nullptr; }
	g_motion.prev.clear();
}

static uint64_t MotionKey(const ShadowCaster& c)
{
	uint64_t h = 1469598103934665603ull;
	auto mix = [&h](uint64_t v) { h ^= v; h *= 1099511628211ull; };
	mix((uint64_t)(uintptr_t)c.vbuf); mix((uint64_t)c.vOff); mix((uint64_t)(uint32_t)c.vertexOffset); mix((uint64_t)c.iOff);
	mix((uint64_t)c.indexCount); mix((uint64_t)c.numVertices); mix((uint64_t)(uint32_t)c.minIndex);
	return h;
}

// inverse of a row-major matrix whose last column is 0 0 0 1 (rotation, scale, translation)
static bool AffineInverse(const float* m, float* out)
{
	const float a = m[0], b = m[1], c = m[2], d = m[4], e = m[5], f = m[6], g = m[8], h = m[9], i = m[10];
	const float det = a * (e * i - f * h) - b * (d * i - f * g) + c * (d * h - e * g);
	if (fabsf(det) < 1e-12f)
		return false;
	const float r = 1.0f / det;
	memset(out, 0, 64);
	out[0] = (e * i - f * h) * r; out[1] = (c * h - b * i) * r; out[2] = (b * f - c * e) * r;
	out[4] = (f * g - d * i) * r; out[5] = (a * i - c * g) * r; out[6] = (c * d - a * f) * r;
	out[8] = (d * h - e * g) * r; out[9] = (b * g - a * h) * r; out[10] = (a * e - b * d) * r;
	for (int j = 0; j < 3; ++j)
		out[12 + j] = -(m[12] * out[j] + m[13] * out[4 + j] + m[14] * out[8 + j]);
	out[15] = 1.0f;
	return true;
}

// A physically based draw divides out last frame's screen space sun visibility and ambient occlusion where its surface point was then
// (gfx_fixed.frag, pbrMain). For a model that moved since the last frame that place follows the model, as in the motion image: with the
// camera alone, a driving vehicle read the images of the ground and of its own shadow beside it, and its leading edges and wheels came out
// bright and mirror-like in every film (ZH_BENCH_FILM), while stills (nothing moves between their frames) were right. Gives the matrix
// from this frame's world space to last frame's clip space for a draw of a static vertex buffer that moved (false: use the camera's).
bool MotionToPrev(VkBuffer vbuf, VkDeviceSize vOff, int32_t vertexOffset, VkDeviceSize iOff, uint32_t ni, uint32_t nv, int minIndex, const float* world, float* toPrev)
{
	if (vbuf == B.ring || g_motion.prev.empty() || !B.haveProj)
		return false;
	ShadowCaster c;
	c.vbuf = vbuf; c.vOff = vOff; c.vertexOffset = vertexOffset; c.iOff = iOff; c.indexCount = ni; c.numVertices = nv; c.minIndex = minIndex;
	const uint64_t key = MotionKey(c);
	const uint32_t nth = g_motion.pbrSeen[key]++;
	auto it = g_motion.prev.find(key + 0x9E3779B97F4A7C15ull * nth);
	if (it == g_motion.prev.end())
		return false;
	const float* was = it->second.data();
	float change = 0.0f;
	for (int k = 0; k < 16; ++k) change = std::max(change, fabsf(was[k] - world[k]));
	if (change < 1e-4f)
		return false;
	const float dx = was[12] - world[12], dy = was[13] - world[13], dz = was[14] - world[14];
	if (dx * dx + dy * dy + dz * dz > 40.0f * 40.0f)
		return false;
	float inv[16], local[16];
	if (!AffineInverse(world, inv))
		return false;
	Multiply(inv, was, local);
	Multiply(local, g_pbr.prevViewProj, toPrev);
	return true;
}

// Draws the moving objects into the motion image. Returns it, or null when nothing moved (or there is nothing to compare with).
GpuTexture* MotionStage()
{
	static const bool off = getenv("GENERALS_MOTION") && getenv("GENERALS_MOTION")[0] == '0';		// development: 0 = as before, moving objects blended as if they stood still
	if (off || !g_taaOn || !g_motion.image || !g_motion.depth || g_sh.casters.empty() || g_motion.prev.empty() || !B.haveProj || B.lastViewport[2] < 1.0f || B.lastViewport[3] < 1.0f)
		return nullptr;
	struct Moving { const ShadowCaster* c; float toPrev[16]; };
	std::vector<Moving> moving;
	g_motion.seen.clear();
	for (const ShadowCaster& c : g_sh.casters)
	{
		if (c.vbuf == B.ring)
			continue;
		const uint64_t key = MotionKey(c);
		const uint32_t nth = g_motion.seen[key]++;
		auto it = g_motion.prev.find(key + 0x9E3779B97F4A7C15ull * nth);
		if (it == g_motion.prev.end())
			continue;
		const float* was = it->second.data();
		float change = 0.0f;
		for (int k = 0; k < 16; ++k) change = std::max(change, fabsf(was[k] - c.u.world[k]));
		if (change < 1e-4f)
			continue;
		// a jump (another object took this place in the draw order, or a unit was put somewhere else): no history worth following
		const float dx = was[12] - c.u.world[12], dy = was[13] - c.u.world[13], dz = was[14] - c.u.world[14];
		if (dx * dx + dy * dy + dz * dz > 40.0f * 40.0f)
			continue;
		Moving m;
		m.c = &c;
		float inv[16], local[16];
		if (!AffineInverse(c.u.world, inv))
			continue;
		Multiply(inv, was, local);							// this frame's world space -> model space -> last frame's world space
		Multiply(local, g_pbr.prevViewProj, m.toPrev);		// -> last frame's clip space
		moving.push_back(m);
	}
	if (moving.empty())
		return nullptr;
	if (g_motion.logged < 3) { ++g_motion.logged; Log("motion: %u of %u opaque draws moved since the last frame", (unsigned)moving.size(), (unsigned)g_sh.casters.size()); }

	GpuTexture* t = g_motion.image;
	ImageBarrier(B.cmd, t->image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_ASPECT_COLOR_BIT,
		VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, 0, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);
	ImageBarrier(B.cmd, g_motion.depth->image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL, VK_IMAGE_ASPECT_DEPTH_BIT,
		VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT, 0,
		VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT, VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT);
	VkRenderingAttachmentInfo color{ VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO };
	color.imageView = t->view; color.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
	color.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR; color.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
	VkRenderingAttachmentInfo depth{ VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO };
	depth.imageView = g_motion.depth->view; depth.imageLayout = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL;
	depth.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR; depth.storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE; depth.clearValue.depthStencil = { 1.0f, 0 };
	VkRenderingInfo ri{ VK_STRUCTURE_TYPE_RENDERING_INFO };
	ri.renderArea = { { 0, 0 }, { t->width, t->height } }; ri.layerCount = 1; ri.colorAttachmentCount = 1; ri.pColorAttachments = &color; ri.pDepthAttachment = &depth;
	vkCmdBeginRendering(B.cmd, &ri);
	// the viewport of the 3D scene (the view above the control bar)
	VkViewport vp{ B.lastViewport[0], B.lastViewport[1], B.lastViewport[2], B.lastViewport[3], 0.0f, 1.0f };
	VkRect2D sc{};
	sc.offset = { (int32_t)B.lastViewport[0], (int32_t)B.lastViewport[1] };
	sc.extent = { std::min<uint32_t>((uint32_t)B.lastViewport[2], t->width - std::min<uint32_t>((uint32_t)B.lastViewport[0], t->width)),
		std::min<uint32_t>((uint32_t)B.lastViewport[3], t->height - std::min<uint32_t>((uint32_t)B.lastViewport[1], t->height)) };
	vkCmdSetViewport(B.cmd, 0, 1, &vp);
	vkCmdSetScissor(B.cmd, 0, 1, &sc);
	vkCmdSetStencilReference(B.cmd, VK_STENCIL_FACE_FRONT_AND_BACK, 0);

	VkPipeline last = VK_NULL_HANDLE;
	const VkSampler samp = GetSampler(2, 2, 0, 1, 1, 1);
	for (const Moving& m : moving)
	{
		const ShadowCaster& c = *m.c;
		PipeKey key;
		memset(&key, 0, sizeof(key));
		key.fvf = c.fvf; key.stride = c.stride; key.topology = c.topology; key.motion = 1; key.hdr = 1; key.depthTest = 1; key.depthWrite = 1; key.depthFunc = VK_COMPARE_OP_LESS_OR_EQUAL;
		key.colorMask = 0xF; key.cull = 1;
		VkPipeline pipe = GetPipeline(key);
		if (!pipe) continue;
		DrawUbo u;
		memcpy(&u, &c.u, sizeof(u));
		u.lightFlags[0] = 0;
		u.flags[3] = 0;							// no alpha test: the texture is not bound
		u.pbr[0] = 2.0f;							// the vertex stage hands the world position on, the fragment stage writes the motion
		u.pbrEnv[2] = 0.0f; u.pbrEnv[3] = 0.0f;
		u.sceneJitter[0] = u.sceneJitter[1] = 0.0f;
		u.pbrShadowParams[0] = 0.0f;
		memcpy(u.pbrPrevVP, m.toPrev, 64);
		memcpy(u.pbrPrevRect, g_pbr.prevRect, 16);
		const VkDeviceSize uOff = RingTake(sizeof(DrawUbo), B.uboAlign);
		if (uOff == ~0ull) break;
		memcpy((char*)B.ringAlloc.mapped + uOff, &u, sizeof(u));
		if (pipe != last) { vkCmdBindPipeline(B.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe); last = pipe; }
		VkDescriptorBufferInfo ubo{ B.ring, uOff, sizeof(DrawUbo) };
		VkDescriptorImageInfo imgs[8];
		VkWriteDescriptorSet w[9] = {};
		w[0].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET; w[0].dstBinding = 0; w[0].descriptorCount = 1; w[0].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER; w[0].pBufferInfo = &ubo;
		for (int s = 0; s < 8; ++s)
		{
			imgs[s] = { samp, B.white->view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
			w[1 + s].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET; w[1 + s].dstBinding = 1 + s; w[1 + s].descriptorCount = 1;
			w[1 + s].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER; w[1 + s].pImageInfo = &imgs[s];
		}
		vkCmdPushDescriptorSetKHR(B.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, B.pipeLayout, 0, 9, w);
		VkBuffer bufs[2] = { c.vbuf, B.defaults };
		VkDeviceSize offs[2] = { c.vOff, 0 };
		vkCmdBindVertexBuffers(B.cmd, 0, 2, bufs, offs);
		if (c.indexCount)
		{
			vkCmdBindIndexBuffer(B.cmd, c.ibuf, c.iOff, c.wide ? VK_INDEX_TYPE_UINT32 : VK_INDEX_TYPE_UINT16);
			vkCmdDrawIndexed(B.cmd, c.indexCount, 1, 0, c.vertexOffset, 0);
		}
		else
			vkCmdDraw(B.cmd, c.numVertices, 1, 0, 0);
		++g_pt.motionDraws; g_pt.motionTriangles += PassTriangles(c.topology, c.indexCount, c.numVertices);
	}
	vkCmdEndRendering(B.cmd);
	t->layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
	ToSampled(t);
	return t;
}

// At the end of a frame: the world matrices of its draws become what the next frame compares with (the motion image of the temporal
// anti-aliasing, and the physically based draws' look at last frame's shadow and occlusion, MotionToPrev, with or without it).
void MotionFrameEnd()
{
	g_motion.prev.clear();
	g_motion.pbrSeen.clear();
	g_motion.seen.clear();
	for (const ShadowCaster& c : g_sh.casters)
	{
		if (c.vbuf == B.ring)
			continue;
		const uint64_t key = MotionKey(c);
		const uint32_t nth = g_motion.seen[key]++;
		memcpy(g_motion.prev[key + 0x9E3779B97F4A7C15ull * nth].data(), c.u.world, 64);
	}
}
