// Native Vulkan backend: GPU time per pass and what was drawn. Included by gfx_vulkan.cpp before gfx_vk_post.inl.
//
// GENERALS_GPU_TIMING=1 (the switch of the terrain timing in gfx_vk_terrain.inl, which stays as it is): a timestamp is written where a
// pass ends, and every 200 frames the log gets one line with the shortest and the average time of every pass, and one with the draw
// calls and triangles per frame. On a GPU that other programs use too the shortest time is the one to read: a pass that was interrupted
// by another program's work takes longer than this renderer needs. Frame rates measured on such a machine say nothing.

struct PassTiming
{
	enum { kMarks = 20, kLabels = 24 };
	bool tried = false, on = false;
	VkQueryPool pool = VK_NULL_HANDLE;
	PFN_vkCmdWriteTimestamp write = nullptr;
	PFN_vkCmdResetQueryPool reset = nullptr;
	PFN_vkGetQueryPoolResults get = nullptr;
	int count[2] = { 0, 0 };						// timestamps written in the frame of each slot
	const char* names[2][kMarks] = {};			// what ended at each of them
	const char* label[kLabels] = {};
	double sum[kLabels] = {}, shortest[kLabels] = {};
	int samples[kLabels] = {};
	int labels = 0, frames = 0;
	// per frame counters, summed over the frames of a report
	uint64_t sceneDraws = 0, sceneTriangles = 0, pbrDraws = 0, pbrTriangles = 0, shadowDraws = 0, shadowTriangles = 0, motionDraws = 0, motionTriangles = 0;
} g_pt;

static inline bool PassTimingOn() { return g_pt.on; }

// The pass called `name` ends here (the time since the previous mark of the frame is its time).
static void PassMark(const char* name)
{
	const int s = B.slot;
	if (!g_pt.on || !B.cmdOpen || g_pt.count[s] <= 0 || g_pt.count[s] >= PassTiming::kMarks)
		return;
	g_pt.write(B.cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, g_pt.pool, (uint32_t)(s * PassTiming::kMarks + g_pt.count[s]));
	g_pt.names[s][g_pt.count[s]] = name;
	++g_pt.count[s];
}

// At the start of a frame's command buffer: the results of the frame that used this slot before are read, then the frame starts.
static void PassFrameBegin()
{
	if (!g_pt.tried)
	{
		g_pt.tried = true;
		const char* e = getenv("GENERALS_GPU_TIMING");
		if (e && e[0] != '0')
		{
			PFN_vkCreateQueryPool create = (PFN_vkCreateQueryPool)vkGetDeviceProcAddr(B.device, "vkCreateQueryPool");
			g_pt.write = (PFN_vkCmdWriteTimestamp)vkGetDeviceProcAddr(B.device, "vkCmdWriteTimestamp");
			g_pt.reset = (PFN_vkCmdResetQueryPool)vkGetDeviceProcAddr(B.device, "vkCmdResetQueryPool");
			g_pt.get = (PFN_vkGetQueryPoolResults)vkGetDeviceProcAddr(B.device, "vkGetQueryPoolResults");
			VkQueryPoolCreateInfo qi{ VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO };
			qi.queryType = VK_QUERY_TYPE_TIMESTAMP; qi.queryCount = 2 * PassTiming::kMarks;
			g_pt.on = create && g_pt.write && g_pt.reset && g_pt.get && B.props.limits.timestampPeriod > 0.0f && create(B.device, &qi, nullptr, &g_pt.pool) == VK_SUCCESS;
		}
	}
	if (!g_pt.on)
		return;
	const int s = B.slot;
	if (g_pt.count[s] > 1)
	{
		uint64_t q[PassTiming::kMarks] = {};
		if (g_pt.get(B.device, g_pt.pool, (uint32_t)(s * PassTiming::kMarks), (uint32_t)g_pt.count[s], sizeof(q), q, sizeof(uint64_t), VK_QUERY_RESULT_64_BIT) == VK_SUCCESS)
		{
			const double ms = (double)B.props.limits.timestampPeriod * 1e-6;
			for (int i = 1; i < g_pt.count[s]; ++i)
			{
				if (q[i] < q[i - 1])
					continue;
				int l = 0;
				while (l < g_pt.labels && g_pt.label[l] != g_pt.names[s][i]) ++l;
				if (l == g_pt.labels)
				{
					if (g_pt.labels >= PassTiming::kLabels) continue;
					g_pt.label[g_pt.labels++] = g_pt.names[s][i];
					g_pt.sum[l] = 0.0; g_pt.shortest[l] = 1e9; g_pt.samples[l] = 0;
				}
				const double t = (double)(q[i] - q[i - 1]) * ms;
				g_pt.sum[l] += t; g_pt.shortest[l] = std::min(g_pt.shortest[l], t); ++g_pt.samples[l];
			}
			if (++g_pt.frames >= 200)
			{
				char line[1024];
				int at = 0;
				double total = 0.0, totalAverage = 0.0;
				for (int l = 0; l < g_pt.labels; ++l)
				{
					if (!g_pt.samples[l]) continue;
					const double average = g_pt.sum[l] / (double)g_pt.samples[l] * (double)g_pt.samples[l] / (double)g_pt.frames;
					at += _snprintf(line + at, sizeof(line) - at - 1, "%s%s %.2f (%.2f)", at ? ", " : "", g_pt.label[l], g_pt.shortest[l], average);
					total += g_pt.shortest[l]; totalAverage += average;
					g_pt.sum[l] = 0.0; g_pt.shortest[l] = 1e9; g_pt.samples[l] = 0;
				}
				line[std::min<int>(at, (int)sizeof(line) - 1)] = 0;
				const double f = 1.0 / (double)g_pt.frames;
				Log("gpu passes at %ux%u, ms, shortest (average) of %d frames: %s; sum %.2f (%.2f)", B.extent.width, B.extent.height, g_pt.frames, line, total, totalAverage);
				Log("drawn per frame: scene %.0f draws %.0f triangles (of these remake assets %.0f draws %.0f triangles), shadow map %.0f draws %.0f triangles, motion %.0f draws %.0f triangles",
					(double)g_pt.sceneDraws * f, (double)g_pt.sceneTriangles * f, (double)g_pt.pbrDraws * f, (double)g_pt.pbrTriangles * f,
					(double)g_pt.shadowDraws * f, (double)g_pt.shadowTriangles * f, (double)g_pt.motionDraws * f, (double)g_pt.motionTriangles * f);
				g_pt.frames = 0;
				g_pt.sceneDraws = g_pt.sceneTriangles = g_pt.pbrDraws = g_pt.pbrTriangles = g_pt.shadowDraws = g_pt.shadowTriangles = g_pt.motionDraws = g_pt.motionTriangles = 0;
			}
		}
	}
	g_pt.reset(B.cmd, g_pt.pool, (uint32_t)(s * PassTiming::kMarks), PassTiming::kMarks);
	g_pt.write(B.cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, g_pt.pool, (uint32_t)(s * PassTiming::kMarks));
	g_pt.names[s][0] = "start";
	g_pt.count[s] = 1;
}

// triangles of a draw, for the counters
static inline uint64_t PassTriangles(uint32_t topology, uint32_t indexCount, uint32_t numVertices)
{
	const uint32_t n = indexCount ? indexCount : numVertices;
	return topology == VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST ? n / 3 : (topology == VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP || topology == VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN) ? (n > 2 ? n - 2 : 0) : 0;
}
