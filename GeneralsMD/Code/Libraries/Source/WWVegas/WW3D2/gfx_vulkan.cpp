/*
**	Native Vulkan backend (experimental).
**
**	Implements the Direct3D 8 interfaces the engine talks to (device, textures, surfaces, buffers) directly on Vulkan 1.3, without
**	DXVK or any Direct3D library. Selected with the environment variable GENERALS_GFX=vulkan.
**
**	What it does today: window surface and swapchain, per frame clear and present, GPU textures uploaded on demand from the
**	in-memory copies, a fixed-function emulation shader pair (texture stage combiner, alpha test, pre-transformed and
**	transformed vertices), blend / depth / cull state as pipeline state.
**	What it does not do yet (those draws are skipped): programmable vertex and pixel shaders, stencil, fog, lighting, render
**	targets other than the back buffer, volume and cube textures, screen captures of the back buffer.
**
**	See docs/PORT_NOTES.md for the status and the list of milestones.
*/
#include "WWLib/always.h"
#include "gfx_vulkan.h"

#if defined(VK_NO_PROTOTYPES)

#include <thread>
#include <mutex>
#include <condition_variable>
#include <deque>
#include <vulkan/vulkan.h>
#include "gfx_mem.h"
#include "gfx_vk_shaders.h"
#include <cstdarg>
#include <cstdio>
#include <map>
#include <string>
#include <algorithm>
#include <array>
#include <unordered_map>

using namespace gfxmem;

#if defined(VK_USE_PLATFORM_WAYLAND_KHR)
struct wl_display;
struct wl_surface;
#endif

namespace
{

// ---- log ------------------------------------------------------------------------------------------------------------------

static VkGfx_Settings g_cfg;
static bool g_softDraw = false;		// the draws being issued are particles (see VkGfx_SoftDraws)

void Log(const char* fmt, ...)
{
	static FILE* f = nullptr;
	if (!f)
	{
		// GENERALS_GFX_LOG: another file for this log (two instances of the game started in the same folder would share one)
		const char* path = getenv("GENERALS_GFX_LOG");
		f = fopen((path && *path) ? path : "gfx_vulkan.log", "w");
	}
	if (!f)
		return;
	va_list a;
	va_start(a, fmt);
	vfprintf(f, fmt, a);
	va_end(a);
	fputc('\n', f);
	fflush(f);
}

// ---- function loading -----------------------------------------------------------------------------------------------------

#ifdef VK_USE_PLATFORM_WIN32_KHR
#define VKFN_SURFACE_CREATE(X) X(vkCreateWin32SurfaceKHR)
#else
#if defined(VK_USE_PLATFORM_XLIB_KHR)
#define VKFN_XLIB_SURFACE_CREATE(X) X(vkCreateXlibSurfaceKHR)
#else
#define VKFN_XLIB_SURFACE_CREATE(X)
#endif
#if defined(VK_USE_PLATFORM_WAYLAND_KHR)
#define VKFN_WAYLAND_SURFACE_CREATE(X) X(vkCreateWaylandSurfaceKHR)
#else
#define VKFN_WAYLAND_SURFACE_CREATE(X)
#endif
#define VKFN_SURFACE_CREATE(X) VKFN_XLIB_SURFACE_CREATE(X) VKFN_WAYLAND_SURFACE_CREATE(X)
#endif

#define VKFN_GLOBAL(X) X(vkCreateInstance) X(vkEnumerateInstanceExtensionProperties)
#define VKFN_INSTANCE(X) \
	X(vkDestroyInstance) X(vkEnumeratePhysicalDevices) X(vkGetPhysicalDeviceProperties) X(vkGetPhysicalDeviceFeatures) \
	X(vkGetPhysicalDeviceQueueFamilyProperties) X(vkGetPhysicalDeviceMemoryProperties) X(vkGetPhysicalDeviceFormatProperties) \
	X(vkCreateDevice) X(vkGetDeviceProcAddr) X(vkEnumerateDeviceExtensionProperties) X(vkDestroySurfaceKHR) \
	X(vkGetPhysicalDeviceSurfaceSupportKHR) X(vkGetPhysicalDeviceSurfaceCapabilitiesKHR) X(vkGetPhysicalDeviceSurfaceFormatsKHR) \
	X(vkGetPhysicalDeviceSurfacePresentModesKHR) VKFN_SURFACE_CREATE(X)
#define VKFN_DEVICE(X) \
	X(vkDestroyDevice) X(vkGetDeviceQueue) X(vkCreateSwapchainKHR) X(vkDestroySwapchainKHR) X(vkGetSwapchainImagesKHR) \
	X(vkAcquireNextImageKHR) X(vkQueuePresentKHR) X(vkQueueSubmit) X(vkQueueWaitIdle) X(vkDeviceWaitIdle) X(vkCreateCommandPool) \
	X(vkDestroyCommandPool) X(vkAllocateCommandBuffers) X(vkFreeCommandBuffers) X(vkResetCommandBuffer) X(vkBeginCommandBuffer) \
	X(vkEndCommandBuffer) X(vkCreateFence) X(vkDestroyFence) X(vkWaitForFences) X(vkResetFences) X(vkCreateSemaphore) \
	X(vkDestroySemaphore) X(vkCreateImage) X(vkDestroyImage) X(vkGetImageMemoryRequirements) X(vkAllocateMemory) X(vkFreeMemory) \
	X(vkBindImageMemory) X(vkCreateImageView) X(vkDestroyImageView) X(vkCreateBuffer) X(vkDestroyBuffer) \
	X(vkGetBufferMemoryRequirements) X(vkBindBufferMemory) X(vkMapMemory) X(vkUnmapMemory) X(vkCreateSampler) X(vkDestroySampler) \
	X(vkCreateDescriptorSetLayout) X(vkDestroyDescriptorSetLayout) X(vkCreatePipelineLayout) X(vkDestroyPipelineLayout) \
	X(vkCreateShaderModule) X(vkDestroyShaderModule) X(vkCreateGraphicsPipelines) X(vkDestroyPipeline) X(vkCmdBeginRendering) \
	X(vkCmdEndRendering) X(vkCmdBindPipeline) X(vkCmdSetViewport) X(vkCmdSetScissor) X(vkCmdBindVertexBuffers) \
	X(vkCmdBindIndexBuffer) X(vkCmdDrawIndexed) X(vkCmdDraw) X(vkCmdPipelineBarrier2) X(vkCmdCopyBufferToImage) X(vkCmdCopyImageToBuffer) X(vkCmdBlitImage) X(vkCmdCopyImage) \
	X(vkCmdClearAttachments) X(vkCmdSetStencilReference)

#define VKFN_DECLARE(n) PFN_##n n = nullptr;
VKFN_GLOBAL(VKFN_DECLARE)
VKFN_INSTANCE(VKFN_DECLARE)
VKFN_DEVICE(VKFN_DECLARE)
PFN_vkGetInstanceProcAddr vkGetInstanceProcAddr = nullptr;
PFN_vkCmdPushDescriptorSetKHR vkCmdPushDescriptorSetKHR = nullptr;

// ---- state ----------------------------------------------------------------------------------------------------------------

struct Block
{
	VkDeviceMemory memory = VK_NULL_HANDLE;
	VkDeviceSize size = 0;
	void* mapped = nullptr;
	uint32_t type = 0;
	bool dedicated = false;
	std::vector<std::pair<VkDeviceSize, VkDeviceSize>> freeList;	// offset, size
};

struct Allocation
{
	int block = -1;
	VkDeviceMemory memory = VK_NULL_HANDLE;
	VkDeviceSize offset = 0;
	VkDeviceSize size = 0;
	void* mapped = nullptr;
};

struct GpuTexture
{
	VkImage image = VK_NULL_HANDLE;
	VkImageView view = VK_NULL_HANDLE;
	Allocation alloc;
	VkFormat format = VK_FORMAT_UNDEFINED;
	uint32_t width = 0, height = 0, levels = 0;
	bool isDepth = false;
	bool renderTarget = false, loaded = false;		// render target textures live on the GPU only; loaded once they hold rendered content
	VkImageLayout layout = VK_IMAGE_LAYOUT_UNDEFINED;	// tracked for render targets
};

struct PipeKey
{
	uint32_t fvf = 0, stride = 0, topology = 0;
	uint32_t blendEnable = 0, srcBlend = 0, dstBlend = 0, blendOp = 0;
	uint32_t depthTest = 0, depthWrite = 0, depthFunc = 0;
	uint32_t cull = 0, colorMask = 0, pretransformed = 0;
	uint32_t shadow = 0;		// depth only pass into the shadow map
	uint32_t motion = 0;		// moving objects into the motion image of the temporal anti-aliasing (gfx_vk_motion.inl)
	uint32_t hdr = 0;		// 1 when drawing into the HDR scene image instead of an image of the swapchain format
	uint32_t ps = 0;		// 0 fixed function, 1 updated river water, 2 updated sea water
	uint32_t samples = 0;	// samples per pixel of the target (the multisampled scene image), 0 or 1 = one
	uint32_t a2c = 0;		// alpha to coverage: alpha tested draws into the multisampled scene get smooth edges
	uint32_t rt = 0;		// GENERALS_RT: the fragment shader with ray queries (physically based draws trace their sun rays)
	uint32_t stencilEnable = 0, stencilFunc = 0, stencilFail = 0, stencilZFail = 0, stencilPass = 0, stencilMask = 0, stencilWriteMask = 0;
	bool operator<(const PipeKey& o) const { return memcmp(this, &o, sizeof(*this)) < 0; }
};

struct DrawUbo
{
	float wvp[16];
	float viewport[4];
	float textureFactor[4];
	uint32_t flags[4];
	float alphaRef[4];
	uint32_t stage[8][4];
	float world[16];
	float matDiffuse[4], matAmbient[4], matEmissive[4], sceneAmbient[4];
	uint32_t lightFlags[4];
	uint32_t lightInfo[4];
	float lightDiffuse[4][4], lightAmbient[4][4], lightPosType[4][4], lightDirRange[4][4], lightAtten[4][4];
	float worldView[16];
	float texMatrix[8][16];
	uint32_t texGen[8][4];
	float pointParams[4];
	float pointScale[4];
	float softA[4];
	float softB[4];
	float camPos[4];		// xyz: camera in world space, w: strength of the per pixel highlight (0 = per pixel lighting off)
	float relief[4];		// scorch marks: x strength of the relief lighting (0 = off), y depth of the crater as a part of its radius, zw: size of one texel of the height map
	float reliefSun[4];		// xyz: direction towards the sun, w: ambient part of the light
	// physically based shading of remake assets (stage 0 texture with companion maps, see VkGfx_SetPbrMaps)
	float pbr[4];			// x: 1 = on, y: normal map (0 none, 1 RGB, 2 X in alpha and Y in green), z: 1 = emissive map bound, w: 1 = team mask bound
	float pbrTeam[4];		// rgb: colour of the owning player (sRGB), a: 1 when there is one
	float pbrSunDir[4];		// xyz: direction towards the sun, w: debug view
	float pbrSunCol[4];		// rgb: sun light (linear), a: exposure
	float pbrSky[4];		// rgb: sky light (linear), a: emissive gain
	float pbrGround[4];		// rgb: light bounced off the ground (linear)
	float pbrPrevVP[16];	// world space to the clip space of the previous frame (reads last frame's shadow and occlusion images)
	float pbrPrevRect[4];	// viewport of the 3D scene inside those images: x, y, width, height as fractions of the image
	float pbrComp[4];		// x: 1 = last frame's sun visibility image is bound, y: 1 = last frame's ambient occlusion image is bound, z: shadow strength, w: 1 = write the remake mark
	float pbrEnv[4];		// x: emissive level of the time of day (1 at night), y: snow cover (1 on snow maps), z: 1 = alpha to coverage, w: 1 = alpha blended
	float sceneJitter[4];	// xy: sub-pixel offset of the frame in clip space units (temporal anti-aliasing)
	float pbrShadowVP[16];	// world space to the clip space of the sun's shadow map rendered last
	float pbrShadowParams[4];	// x: size of the shadow map in texels (0 = none bound), y: depth range, z: world size of the map
	// look options of the remake shading (docs/LOOK.md): zero unless GENERALS_LOOK asks for them
	float lookMat[4];		// x: roughness exponent, y: dielectric reflectance gain, z: clear coat weight, w: clear coat roughness
	float lookLight[4];		// x: ambient diffuse gain, y: ground bounce gain, z: sky dome brightness (share of the sun, 0 = map sky), w: 1 = on
	float lookAlb[4];		// x: base colour saturation, y: value contrast, z: team colour gain, w: sun gain
	float lookFill[4][4];	// the map's fill lights 1 and 2: [0], [2] xyz direction towards the light; [1], [3] linear colour (times the fill gain); w: team floor, highlight cap
	float lookNight[4];		// x: soft limit of emissive light (0 = none), y: gain of the faint painted light at night, z: gain of the clear coat's sky reflection, w: gain of the mirrored ground
	float constructClip[4];	// remake buildings under construction: x: 1 = active, y: maxZ (discard above), z: minZ (discard below), w: concrete/primer band thickness
	// third pass of the ray tracing (docs/RAYTRACING.md); only the ray tracing variant of the fragment shader declares these
	float rtPrevVP[16];		// world space to last frame's clip space, the camera alone
	float rtCfg[4];			// x: reflection rays per pixel (0 = off), y: 1 = last frame's picture is bound, z: its texels per unit of size / distance, w: roughest surface that traces
	float rtCfg2[4];		// x: gain of the traced reflection, y: least reflectance of smooth non-metals, z: least mirror weight worth a ray, w: frame number
};
static_assert(sizeof(DrawUbo) == 256 + 64 + 64 + 16 + 16 + 5 * 64 + 64 + 8 * 64 + 8 * 16 + 32 + 32 + 16 + 32 + 6 * 16 + 64 + 4 * 16 + 64 + 16 + 3 * 16 + 4 * 16 + 16 + 16 + 64 + 32, "DrawUbo must match the std140 block in the shaders");

// Companion maps of a physically based texture set, attached to the NullTexture of its base colour (m_pbr).
struct PbrSet { IDirect3DBaseTexture8* map[4] = {}; };		// normal, occlusion/roughness/metallic, emissive, team mask

uint64_t g_uploads = 0, g_uploadBytes = 0, g_uploadFrameMark = 0;

static const VkDeviceSize kRingPerFrame = 64ull * 1024 * 1024;		// ring buffer space of one frame in flight at the start; it grows when a frame needs more (heavy mods)
static const VkDeviceSize kRingMaxPerFrame = 512ull * 1024 * 1024;

struct Backend
{
	HMODULE lib = nullptr;
	VkInstance instance = VK_NULL_HANDLE;
	VkPhysicalDevice phys = VK_NULL_HANDLE;
	VkPhysicalDeviceMemoryProperties memProps{};
	VkPhysicalDeviceProperties props{};
	VkPhysicalDeviceFeatures features{};
	VkDevice device = VK_NULL_HANDLE;
	uint32_t family = 0;
	VkQueue queue = VK_NULL_HANDLE;
	VkSurfaceKHR surface = VK_NULL_HANDLE;
	HWND window = nullptr;
	void* xlibDisplay = nullptr;			// Linux: the X11 Display* and Window of the game window (VkGfx_SetX11Window)
	unsigned long xlibWindow = 0;
	void* waylandDisplay = nullptr;			// Linux: the Wayland wl_display* and wl_surface* of the game window (VkGfx_SetWaylandWindow)
	void* waylandSurface = nullptr;

	VkSwapchainKHR swapchain = VK_NULL_HANDLE;
	VkFormat swapFormat = VK_FORMAT_B8G8R8A8_UNORM;
	VkExtent2D extent{};
	VkExtent2D requestedExtent{ 800, 600 };
	bool offscreen = false;
	std::vector<VkImage> swapImages;
	std::vector<Allocation> swapAllocs;
	std::vector<VkImageView> swapViews;
	std::vector<VkSemaphore> renderDone;
	VkImage depthImage = VK_NULL_HANDLE;
	VkImageView depthView = VK_NULL_HANDLE;
	Allocation depthAlloc;

	VkCommandPool pool = VK_NULL_HANDLE;
	VkCommandBuffer cmd = VK_NULL_HANDLE;
	VkCommandBuffer uploadCmd = VK_NULL_HANDLE;		// texture uploads of the frame, submitted before the frame's own commands
	bool uploadOpen = false;
	VkDeviceSize pendingStaging = 0;
	VkFence frameFence = VK_NULL_HANDLE;
	VkSemaphore imageAvailable = VK_NULL_HANDLE;
	// Two frames are in flight: while the GPU draws one, the CPU records the next. B.cmd, uploadCmd, frameFence and imageAvailable always point into the current slot.
	struct FrameSlot
	{
		VkCommandBuffer cmd = VK_NULL_HANDLE, uploadCmd = VK_NULL_HANDLE;
		VkFence fence = VK_NULL_HANDLE;
		VkSemaphore imageAvailable = VK_NULL_HANDLE;
		bool inFlight = false;
		std::vector<GpuTexture*> defTex;						// freed when this slot's frame has finished
		std::vector<std::pair<VkBuffer, Allocation>> defBuf;
	} slots[2];
	int slot = 0;
	VkDeviceSize ringBase = 0, ringLimit = 0;			// the part of the ring buffer of the current slot
	uint32_t imageIndex = 0;
	bool acquired = false, rendering = false, cmdOpen = false;
	GpuTexture* curTarget = nullptr;				// where the device draws: nullptr = back buffer, else a render target texture
	GpuTexture* passTarget = nullptr;				// target of the open render pass
	bool targetUnsupported = false;					// the device target is a surface we cannot draw to: draws are skipped
	VkExtent2D passExtent{};
	GpuTexture* offDepth = nullptr;					// depth/stencil shared by all off-screen passes
	// HDR scene and post processing (gfx_vk_post.inl)
	GpuTexture* hdr = nullptr; GpuTexture* ldr = nullptr; GpuTexture* bloom[5] = {};
	// Multisample anti-aliasing: the 3D scene is drawn into hdrMs / depthMs and resolved into hdr / the depth buffer whenever a pass on it
	// ends, so everything that reads the scene (post processing, water refraction, soft particles) sees one sample per pixel as before.
	GpuTexture* hdrMs = nullptr; GpuTexture* depthMs = nullptr; uint32_t samples = 1;
	// Temporal anti-aliasing: the scene is drawn with a sub-pixel offset that changes every frame; after tone mapping it is blended with the
	// reprojected result of the frames before (taa[0/1], swapped every frame). ldrF is the tone mapped frame in float before that blend.
	GpuTexture* ldrF = nullptr; GpuTexture* taa[2] = {}; int taaIndex = 0; bool taaValid = false; uint32_t taaFrame = 0;
	float jitter[2] = {};			// this frame's offset in pixels
	GpuTexture* ao[2] = {}; GpuTexture* depthTex = nullptr; VkImageView depthSampleView = VK_NULL_HANDLE;
	float lastViewport[4] = {};
	float lastProj[16] = {}, lastView[16] = {}; bool haveProj = false;
	VkShaderModule postVs = VK_NULL_HANDLE, postFs[32] = {};		// one per PostPass (gfx_vk_post.inl, checked there)
	std::map<uint64_t, VkPipeline> postPipes;
	bool postOn = true;								// false: draw straight to the swapchain
	int stage = 1;									// 0: 3D scene into the HDR image (between VkGfx_BeginScene3D and EndScene3D), 1: straight onto the swapchain
	bool scene3D = false;							// a 3D draw happened in this frame
	bool projCaptured = false;
	bool lightingApplied = false;					// the scene's ambient occlusion and shadows were already multiplied in (first particle draw), or that was tried
	bool lightingDone = false;						// ... and something was actually applied
	bool depthCopyDone = false;						// this frame's depth buffer was copied for the soft particles
	GpuTexture* depthCopy = nullptr;
	bool depthLoaded = false;						// the depth buffer already holds this frame's scene
	bool colorLoaded = false;						// the frame already has content in the swapchain image (resume with load, not clear)
	bool semaphoreUsed = false;						// imageAvailable was already waited on by an earlier submit of this frame
	VkBuffer readBuf = VK_NULL_HANDLE;				// host visible destination of back buffer read backs
	Allocation readAlloc;
	VkDeviceSize readSize = 0;

	VkDescriptorSetLayout dsLayout = VK_NULL_HANDLE;
	VkPipelineLayout pipeLayout = VK_NULL_HANDLE;
	VkShaderModule vs = VK_NULL_HANDLE, fs = VK_NULL_HANDLE, fsWater[2] = {};
	std::map<PipeKey, VkPipeline> pipelines;
	std::map<uint64_t, VkSampler> samplers;

	// per frame data (vertices, indices, uniforms) and default vertex attributes
	VkBuffer ring = VK_NULL_HANDLE;
	Allocation ringAlloc;
	VkDeviceSize ringSize = 0, ringCursor = 0;
	VkDeviceSize ringPerFrame = kRingPerFrame;
	bool ringOverflow = false;						// a draw of the last frame did not fit: the ring grows before the next one
	VkBuffer defaults = VK_NULL_HANDLE;
	Allocation defaultsAlloc;
	VkDeviceSize uboAlign = 256;

	GpuTexture* white = nullptr;			// bound where a stage has no texture

	std::vector<Block> blocks;
	std::vector<GpuTexture*> deferredTextures;
	std::vector<std::pair<VkBuffer, Allocation>> deferredBuffers;		// staging buffers of this frame's uploads (FlushUploadsSync frees them early)
	std::vector<std::pair<VkBuffer, Allocation>> retiredBuffers;		// GPU copies of vertex / index buffers retired during this frame: the frame's
										// command buffer (and the shadow casters it replays) may still use them until its fence

	bool ready = false;
	bool anisotropy = false;
};
void EndPass();

Backend B;
bool g_rtAddr = false;		// GENERALS_RT (gfx_vk_rt.inl): buffers and memory can give their device address

#define VKCHECK(call) do { VkResult _r = (call); if (_r != VK_SUCCESS) Log("Vulkan error %d at %s (%s:%d)", (int)_r, #call, __FILE__, __LINE__); } while (0)

// ---- memory ---------------------------------------------------------------------------------------------------------------

bool FindMemoryType(uint32_t bits, VkMemoryPropertyFlags want, uint32_t& out)
{
	for (uint32_t i = 0; i < B.memProps.memoryTypeCount; ++i)
		if ((bits & (1u << i)) && (B.memProps.memoryTypes[i].propertyFlags & want) == want)
		{
			out = i;
			return true;
		}
	return false;
}

Allocation Allocate(const VkMemoryRequirements& req, VkMemoryPropertyFlags props, bool map)
{
	Allocation a;
	uint32_t type;
	if (!FindMemoryType(req.memoryTypeBits, props, type))
	{
		if (!FindMemoryType(req.memoryTypeBits, props & ~VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, type))
			return a;
	}
	const VkDeviceSize kBlock = 128ull * 1024 * 1024;
	if (req.size <= kBlock / 2)
	{
		for (size_t bi = 0; bi < B.blocks.size(); ++bi)
		{
			Block& bl = B.blocks[bi];
			if (bl.type != type || bl.dedicated || (map && !bl.mapped) || (!map && bl.mapped))
				continue;
			for (size_t fi = 0; fi < bl.freeList.size(); ++fi)
			{
				VkDeviceSize off = (bl.freeList[fi].first + req.alignment - 1) & ~(req.alignment - 1);
				VkDeviceSize pad = off - bl.freeList[fi].first;
				if (bl.freeList[fi].second >= pad + req.size)
				{
					VkDeviceSize rest = bl.freeList[fi].second - pad - req.size;
					VkDeviceSize start = bl.freeList[fi].first;
					bl.freeList.erase(bl.freeList.begin() + fi);
					if (pad) bl.freeList.push_back({ start, pad });
					if (rest) bl.freeList.push_back({ off + req.size, rest });
					a.block = (int)bi; a.memory = bl.memory; a.offset = off; a.size = req.size;
					a.mapped = bl.mapped ? (char*)bl.mapped + off : nullptr;
					return a;
				}
			}
		}
	}
	Block nb;
	nb.type = type;
	nb.dedicated = req.size > kBlock / 2;
	nb.size = nb.dedicated ? req.size : kBlock;
	VkMemoryAllocateInfo mai{ VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
	mai.allocationSize = nb.size;
	mai.memoryTypeIndex = type;
	VkMemoryAllocateFlagsInfo maf{ VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO };
	maf.flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT;
	if (g_rtAddr) mai.pNext = &maf;		// ray tracing: acceleration structures are built from (and live in) buffers addressed by device address
	if (vkAllocateMemory(B.device, &mai, nullptr, &nb.memory) != VK_SUCCESS)
	{
		Log("vkAllocateMemory failed for %llu bytes", (unsigned long long)nb.size);
		return a;
	}
	if (map && vkMapMemory(B.device, nb.memory, 0, VK_WHOLE_SIZE, 0, &nb.mapped) != VK_SUCCESS)
		nb.mapped = nullptr;
	if (!nb.dedicated)
		nb.freeList.push_back({ req.size, nb.size - req.size });
	B.blocks.push_back(nb);
	a.block = (int)B.blocks.size() - 1; a.memory = nb.memory; a.offset = 0; a.size = req.size;
	a.mapped = nb.mapped;
	return a;
}

void Free(Allocation& a)
{
	if (a.block < 0)
		return;
	Block& bl = B.blocks[a.block];
	if (bl.dedicated)
	{
		vkFreeMemory(B.device, bl.memory, nullptr);
		bl.memory = VK_NULL_HANDLE;
	}
	else
	{
		bl.freeList.push_back({ a.offset, a.size });
		std::sort(bl.freeList.begin(), bl.freeList.end());
		std::vector<std::pair<VkDeviceSize, VkDeviceSize>> merged;
		for (auto& r : bl.freeList)
		{
			if (!merged.empty() && merged.back().first + merged.back().second == r.first)
				merged.back().second += r.second;
			else
				merged.push_back(r);
		}
		bl.freeList.swap(merged);
	}
	a = Allocation();
}

bool CreateBuffer(VkDeviceSize size, VkBufferUsageFlags usage, VkMemoryPropertyFlags props, VkBuffer& buf, Allocation& alloc)
{
	VkBufferCreateInfo ci{ VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
	if (g_rtAddr) usage |= VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT | VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
	ci.size = size; ci.usage = usage; ci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
	if (vkCreateBuffer(B.device, &ci, nullptr, &buf) != VK_SUCCESS)
		return false;
	VkMemoryRequirements req;
	vkGetBufferMemoryRequirements(B.device, buf, &req);
	alloc = Allocate(req, props, (props & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) != 0);
	if (alloc.block < 0)
	{
		vkDestroyBuffer(B.device, buf, nullptr);
		buf = VK_NULL_HANDLE;
		return false;
	}
	vkBindBufferMemory(B.device, buf, alloc.memory, alloc.offset);
	return true;
}

// ---- command helpers ------------------------------------------------------------------------------------------------------

void ImageBarrier(VkCommandBuffer cb, VkImage img, VkImageLayout from, VkImageLayout to, VkImageAspectFlags aspect,
	VkPipelineStageFlags2 srcStage, VkAccessFlags2 srcAccess, VkPipelineStageFlags2 dstStage, VkAccessFlags2 dstAccess,
	uint32_t levels = 1)
{
	VkImageMemoryBarrier2 b{ VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2 };
	b.srcStageMask = srcStage; b.srcAccessMask = srcAccess; b.dstStageMask = dstStage; b.dstAccessMask = dstAccess;
	b.oldLayout = from; b.newLayout = to; b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED; b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	b.image = img; b.subresourceRange = { aspect, 0, levels, 0, 1 };
	VkDependencyInfo d{ VK_STRUCTURE_TYPE_DEPENDENCY_INFO };
	d.imageMemoryBarrierCount = 1; d.pImageMemoryBarriers = &b;
	vkCmdPipelineBarrier2(cb, &d);
}

// Everything recorded in a command buffer waits for everything submitted before it: with two frames in flight the images and buffers of the
// frames are shared, and this one barrier covers all the hazards between them.
void GlobalBarrier(VkCommandBuffer cb)
{
	VkMemoryBarrier2 mb{ VK_STRUCTURE_TYPE_MEMORY_BARRIER_2 };
	mb.srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT; mb.srcAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
	mb.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT; mb.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
	VkDependencyInfo d{ VK_STRUCTURE_TYPE_DEPENDENCY_INFO };
	d.memoryBarrierCount = 1; d.pMemoryBarriers = &mb;
	vkCmdPipelineBarrier2(cb, &d);
}

void BeginCommandBuffer()
{
	VkCommandBufferBeginInfo bi{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
	bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
	VKCHECK(vkBeginCommandBuffer(B.cmd, &bi));
	B.cmdOpen = true;
	GlobalBarrier(B.cmd);
}

bool CreatePostTargets();
void DestroyPostTargets();
bool AcquireSwap();
bool RunPostProcess();
bool CreatePostShaders();

// ---- swapchain ------------------------------------------------------------------------------------------------------------

void DestroySwapchain()
{
	if (B.device == VK_NULL_HANDLE)
		return;
	vkDeviceWaitIdle(B.device);
	DestroyPostTargets();
	for (VkSemaphore s : B.renderDone) vkDestroySemaphore(B.device, s, nullptr);
	B.renderDone.clear();
	for (VkImageView v : B.swapViews) vkDestroyImageView(B.device, v, nullptr);
	B.swapViews.clear();
	if (B.offscreen)
	{
		for (VkImage img : B.swapImages) vkDestroyImage(B.device, img, nullptr);
		for (Allocation& a : B.swapAllocs) Free(a);
		B.swapAllocs.clear();
	}
	B.swapImages.clear();
	if (B.depthView) { vkDestroyImageView(B.device, B.depthView, nullptr); B.depthView = VK_NULL_HANDLE; }
	if (B.depthImage) { vkDestroyImage(B.device, B.depthImage, nullptr); B.depthImage = VK_NULL_HANDLE; Free(B.depthAlloc); }
	if (B.swapchain) { vkDestroySwapchainKHR(B.device, B.swapchain, nullptr); B.swapchain = VK_NULL_HANDLE; }
}

bool CreateSwapchain()
{
	VkExtent2D ext{};
	uint32_t n = 0;
	VkPresentModeKHR mode = VK_PRESENT_MODE_IMMEDIATE_KHR;
	if (B.offscreen)
	{
		ext = B.requestedExtent;
		if (ext.width == 0 || ext.height == 0)
		{
			RECT rc{};
			if (B.window && GetClientRect(B.window, &rc) && rc.right > rc.left && rc.bottom > rc.top)
				ext = { (uint32_t)(rc.right - rc.left), (uint32_t)(rc.bottom - rc.top) };
			else
				ext = { 800, 600 };
		}
		B.swapFormat = VK_FORMAT_B8G8R8A8_UNORM;
		B.extent = ext;
		n = 2;
		for (uint32_t i = 0; i < n; ++i)
		{
			VkImageCreateInfo ci{ VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
			ci.imageType = VK_IMAGE_TYPE_2D; ci.format = B.swapFormat; ci.extent = { ext.width, ext.height, 1 };
			ci.mipLevels = 1; ci.arrayLayers = 1; ci.samples = VK_SAMPLE_COUNT_1_BIT; ci.tiling = VK_IMAGE_TILING_OPTIMAL;
			ci.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
			ci.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
			VkImage img = VK_NULL_HANDLE;
			VKCHECK(vkCreateImage(B.device, &ci, nullptr, &img));
			VkMemoryRequirements req;
			vkGetImageMemoryRequirements(B.device, img, &req);
			Allocation alloc = Allocate(req, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, false);
			if (alloc.block < 0) { vkDestroyImage(B.device, img, nullptr); return false; }
			vkBindImageMemory(B.device, img, alloc.memory, alloc.offset);
			VkImageViewCreateInfo vi{ VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };
			vi.image = img; vi.viewType = VK_IMAGE_VIEW_TYPE_2D; vi.format = B.swapFormat;
			vi.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
			VkImageView v = VK_NULL_HANDLE;
			VKCHECK(vkCreateImageView(B.device, &vi, nullptr, &v));
			B.swapImages.push_back(img);
			B.swapAllocs.push_back(alloc);
			B.swapViews.push_back(v);
		}
	}
	else
	{
		VkSurfaceCapabilitiesKHR caps;
		VKCHECK(vkGetPhysicalDeviceSurfaceCapabilitiesKHR(B.phys, B.surface, &caps));
		RECT rc;
		GetClientRect(B.window, &rc);
		ext = caps.currentExtent;
		if (ext.width == 0xFFFFFFFFu)
		{
#if defined(VK_USE_PLATFORM_WAYLAND_KHR)
			if (B.waylandSurface && B.requestedExtent.width && B.requestedExtent.height)
			{
				ext = B.requestedExtent;
			}
			else
#endif
			{
				ext.width = std::max<uint32_t>(caps.minImageExtent.width, std::min<uint32_t>(caps.maxImageExtent.width, (uint32_t)(rc.right - rc.left)));
				ext.height = std::max<uint32_t>(caps.minImageExtent.height, std::min<uint32_t>(caps.maxImageExtent.height, (uint32_t)(rc.bottom - rc.top)));
			}
		}
		if (ext.width == 0 || ext.height == 0)
			return false;		// minimised

		vkGetPhysicalDeviceSurfaceFormatsKHR(B.phys, B.surface, &n, nullptr);
		std::vector<VkSurfaceFormatKHR> formats(n);
		vkGetPhysicalDeviceSurfaceFormatsKHR(B.phys, B.surface, &n, formats.data());
		VkSurfaceFormatKHR chosen = formats.empty() ? VkSurfaceFormatKHR{ VK_FORMAT_B8G8R8A8_UNORM, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR } : formats[0];
		for (auto& f : formats)
			if (f.format == VK_FORMAT_B8G8R8A8_UNORM && f.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR)
				chosen = f;

		vkGetPhysicalDeviceSurfacePresentModesKHR(B.phys, B.surface, &n, nullptr);
		std::vector<VkPresentModeKHR> modes(n);
		vkGetPhysicalDeviceSurfacePresentModesKHR(B.phys, B.surface, &n, modes.data());
		mode = VK_PRESENT_MODE_FIFO_KHR;
		for (auto m : modes) if (m == VK_PRESENT_MODE_MAILBOX_KHR) mode = m;
		for (auto m : modes) if (m == VK_PRESENT_MODE_IMMEDIATE_KHR) mode = m;

		VkSwapchainCreateInfoKHR sc{ VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR };
		sc.surface = B.surface;
		sc.minImageCount = std::max(3u, caps.minImageCount);
		if (caps.maxImageCount && sc.minImageCount > caps.maxImageCount) sc.minImageCount = caps.maxImageCount;
		sc.imageFormat = chosen.format; sc.imageColorSpace = chosen.colorSpace; sc.imageExtent = ext; sc.imageArrayLayers = 1;
		sc.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
		sc.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
		sc.preTransform = caps.currentTransform;
		sc.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
		sc.presentMode = mode; sc.clipped = VK_TRUE;
		if (vkCreateSwapchainKHR(B.device, &sc, nullptr, &B.swapchain) != VK_SUCCESS)
			return false;
		B.swapFormat = chosen.format; B.extent = ext;

		vkGetSwapchainImagesKHR(B.device, B.swapchain, &n, nullptr);
		B.swapImages.resize(n);
		vkGetSwapchainImagesKHR(B.device, B.swapchain, &n, B.swapImages.data());
		for (VkImage img : B.swapImages)
		{
			VkImageViewCreateInfo vi{ VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };
			vi.image = img; vi.viewType = VK_IMAGE_VIEW_TYPE_2D; vi.format = B.swapFormat;
			vi.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
			VkImageView v; VKCHECK(vkCreateImageView(B.device, &vi, nullptr, &v)); B.swapViews.push_back(v);
			VkSemaphoreCreateInfo si{ VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO };
			VkSemaphore s; VKCHECK(vkCreateSemaphore(B.device, &si, nullptr, &s)); B.renderDone.push_back(s);
		}
	}

	VkImageCreateInfo di{ VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
	di.imageType = VK_IMAGE_TYPE_2D; di.format = VK_FORMAT_D32_SFLOAT_S8_UINT; di.extent = { ext.width, ext.height, 1 };
	di.mipLevels = 1; di.arrayLayers = 1; di.samples = VK_SAMPLE_COUNT_1_BIT; di.tiling = VK_IMAGE_TILING_OPTIMAL;
	di.usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT; di.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
	VKCHECK(vkCreateImage(B.device, &di, nullptr, &B.depthImage));
	VkMemoryRequirements req;
	vkGetImageMemoryRequirements(B.device, B.depthImage, &req);
	B.depthAlloc = Allocate(req, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, false);
	vkBindImageMemory(B.device, B.depthImage, B.depthAlloc.memory, B.depthAlloc.offset);
	VkImageViewCreateInfo dv{ VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };
	dv.image = B.depthImage; dv.viewType = VK_IMAGE_VIEW_TYPE_2D; dv.format = VK_FORMAT_D32_SFLOAT_S8_UINT;
	dv.subresourceRange = { VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT, 0, 1, 0, 1 };
	VKCHECK(vkCreateImageView(B.device, &dv, nullptr, &B.depthView));
	if (B.offscreen)
		Log("offscreen targets %ux%u, %u images, format %d", ext.width, ext.height, n, (int)B.swapFormat);
	else
		Log("swapchain %ux%u, %u images, format %d, present mode %d", ext.width, ext.height, n, (int)B.swapFormat, (int)mode);
	if (B.postOn)
		CreatePostTargets();
	return true;
}

// ---- textures -------------------------------------------------------------------------------------------------------------

struct FormatInfo { VkFormat vk; VkComponentMapping swizzle; };

bool MapFormat(D3DFORMAT f, FormatInfo& out)
{
	const VkComponentSwizzle I = VK_COMPONENT_SWIZZLE_IDENTITY, R = VK_COMPONENT_SWIZZLE_R, G = VK_COMPONENT_SWIZZLE_G;
	const VkComponentSwizzle ONE = VK_COMPONENT_SWIZZLE_ONE, ZERO = VK_COMPONENT_SWIZZLE_ZERO;
	switch (f)
	{
	case D3DFMT_A8R8G8B8: out = { VK_FORMAT_B8G8R8A8_UNORM, { I, I, I, I } }; return true;
	case D3DFMT_R8G8B8: out = { VK_FORMAT_B8G8R8A8_UNORM, { I, I, I, ONE } }; return true;		// expanded to 4 bytes on upload
	case D3DFMT_X8R8G8B8: out = { VK_FORMAT_B8G8R8A8_UNORM, { I, I, I, ONE } }; return true;
	case D3DFMT_R5G6B5: out = { VK_FORMAT_R5G6B5_UNORM_PACK16, { I, I, I, ONE } }; return true;
	case D3DFMT_A1R5G5B5: out = { VK_FORMAT_A1R5G5B5_UNORM_PACK16, { I, I, I, I } }; return true;
	case D3DFMT_X1R5G5B5: out = { VK_FORMAT_A1R5G5B5_UNORM_PACK16, { I, I, I, ONE } }; return true;
	case D3DFMT_A4R4G4B4: out = { VK_FORMAT_A4R4G4B4_UNORM_PACK16, { I, I, I, I } }; return true;
	case D3DFMT_L8: out = { VK_FORMAT_R8_UNORM, { R, R, R, ONE } }; return true;
	case D3DFMT_A8: out = { VK_FORMAT_R8_UNORM, { ZERO, ZERO, ZERO, R } }; return true;
	case D3DFMT_A8L8: out = { VK_FORMAT_R8G8_UNORM, { R, R, R, G } }; return true;
	case D3DFMT_DXT1: out = { VK_FORMAT_BC1_RGBA_UNORM_BLOCK, { I, I, I, I } }; return true;
	case D3DFMT_DXT2: case D3DFMT_DXT3: out = { VK_FORMAT_BC2_UNORM_BLOCK, { I, I, I, I } }; return true;
	case D3DFMT_DXT4: case D3DFMT_DXT5: out = { VK_FORMAT_BC3_UNORM_BLOCK, { I, I, I, I } }; return true;
	default: return false;
	}
}

GpuTexture* CreateGpuTexture(uint32_t w, uint32_t h, uint32_t levels, const FormatInfo& fi, bool rt = false)
{
	GpuTexture* t = new GpuTexture();
	t->renderTarget = rt;
	t->format = fi.vk; t->width = w; t->height = h; t->levels = levels;
	VkImageCreateInfo ci{ VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
	ci.imageType = VK_IMAGE_TYPE_2D; ci.format = fi.vk; ci.extent = { w, h, 1 }; ci.mipLevels = levels; ci.arrayLayers = 1;
	ci.samples = VK_SAMPLE_COUNT_1_BIT; ci.tiling = VK_IMAGE_TILING_OPTIMAL;
	ci.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | (rt ? VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT : 0); ci.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
	if (vkCreateImage(B.device, &ci, nullptr, &t->image) != VK_SUCCESS) { delete t; return nullptr; }
	VkMemoryRequirements req;
	vkGetImageMemoryRequirements(B.device, t->image, &req);
	t->alloc = Allocate(req, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, false);
	if (t->alloc.block < 0) { vkDestroyImage(B.device, t->image, nullptr); delete t; return nullptr; }
	vkBindImageMemory(B.device, t->image, t->alloc.memory, t->alloc.offset);
	VkImageViewCreateInfo vi{ VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };
	vi.image = t->image; vi.viewType = VK_IMAGE_VIEW_TYPE_2D; vi.format = fi.vk; vi.components = fi.swizzle;
	vi.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, levels, 0, 1 };
	VKCHECK(vkCreateImageView(B.device, &vi, nullptr, &t->view));
	return t;
}

void FreeDeferredBuffers()
{
	for (auto& d : B.deferredBuffers)
	{
		vkDestroyBuffer(B.device, d.first, nullptr);
		Free(d.second);
	}
	B.deferredBuffers.clear();
	B.pendingStaging = 0;
}

// Submits the recorded uploads on their own and waits for them. Used when too much staging memory piles up before a Present.
void FlushUploadsSync()
{
	if (!B.uploadOpen)
		return;
	vkEndCommandBuffer(B.uploadCmd);
	B.uploadOpen = false;
	VkFenceCreateInfo fci{ VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
	VkFence fence;
	vkCreateFence(B.device, &fci, nullptr, &fence);
	VkSubmitInfo si{ VK_STRUCTURE_TYPE_SUBMIT_INFO };
	si.commandBufferCount = 1; si.pCommandBuffers = &B.uploadCmd;
	vkQueueSubmit(B.queue, 1, &si, fence);
	vkWaitForFences(B.device, 1, &fence, VK_TRUE, UINT64_MAX);
	vkDestroyFence(B.device, fence, nullptr);
	vkResetCommandBuffer(B.uploadCmd, 0);
	FreeDeferredBuffers();
}

void OpenUploadCmd()
{
	if (B.uploadOpen)
		return;
	vkResetCommandBuffer(B.uploadCmd, 0);
	VkCommandBufferBeginInfo bi{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
	bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
	vkBeginCommandBuffer(B.uploadCmd, &bi);
	B.uploadOpen = true;
	GlobalBarrier(B.uploadCmd);
}

// Records the upload of all levels into the frame's upload command buffer. The staging memory stays alive until the frame's fence.
void UploadLevels(GpuTexture* t, const std::vector<const NullSurface*>& levels)
{
	VkDeviceSize total = 0;
	std::vector<VkDeviceSize> offsets;
	auto sizeOf = [](const NullSurface* s) -> size_t { return s->m_format == D3DFMT_R8G8B8 ? s->m_data.size() / 3 * 4 : s->m_data.size(); };
	for (const NullSurface* s : levels) { offsets.push_back(total); total += (sizeOf(s) + 15) & ~15ull; }
	++g_uploads; g_uploadBytes += total;
	if (B.pendingStaging + total > 256ull * 1024 * 1024)
		FlushUploadsSync();
	VkBuffer staging; Allocation sa;
	if (!CreateBuffer(total, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, staging, sa))
	{
		Log("staging buffer of %llu bytes failed", (unsigned long long)total);
		return;
	}
	for (size_t i = 0; i < levels.size(); ++i)
		if (levels[i]->m_format == D3DFMT_R8G8B8)
		{
			uint8_t* d = (uint8_t*)sa.mapped + offsets[i];
			const uint8_t* s = levels[i]->m_data.data();
			for (size_t k = 0, n = levels[i]->m_data.size() / 3; k < n; ++k) { d[4 * k] = s[3 * k]; d[4 * k + 1] = s[3 * k + 1]; d[4 * k + 2] = s[3 * k + 2]; d[4 * k + 3] = 255; }
		}
		else
			memcpy((char*)sa.mapped + offsets[i], levels[i]->m_data.data(), levels[i]->m_data.size());
	B.deferredBuffers.push_back({ staging, sa });
	B.pendingStaging += total;

	if (!B.uploadOpen)
	{
		vkResetCommandBuffer(B.uploadCmd, 0);
		VkCommandBufferBeginInfo bi{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
		bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
		vkBeginCommandBuffer(B.uploadCmd, &bi);
		B.uploadOpen = true;
		GlobalBarrier(B.uploadCmd);
	}
	VkCommandBuffer cb = B.uploadCmd;
	ImageBarrier(cb, t->image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_ASPECT_COLOR_BIT,
		VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_SHADER_READ_BIT, VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT, t->levels);
	std::vector<VkBufferImageCopy> regions;
	for (size_t i = 0; i < levels.size() && i < t->levels; ++i)
	{
		VkBufferImageCopy r{};
		r.bufferOffset = offsets[i];
		r.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, (uint32_t)i, 0, 1 };
		r.imageExtent = { levels[i]->m_width, levels[i]->m_height, 1 };
		regions.push_back(r);
	}
	vkCmdCopyBufferToImage(cb, staging, t->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, (uint32_t)regions.size(), regions.data());
	ImageBarrier(cb, t->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_ASPECT_COLOR_BIT,
		VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_READ_BIT, t->levels);
}

uint64_t HashLevels(const std::vector<NullSurface*>& levels)
{
	uint64_t h = 1469598103934665603ull;
	for (const NullSurface* s : levels)
	{
		const uint64_t* w = (const uint64_t*)s->m_data.data();
		const size_t n = s->m_data.size() / 8;
		for (size_t i = 0; i < n; ++i)
			h = (h ^ w[i]) * 1099511628211ull;
		for (size_t i = n * 8; i < s->m_data.size(); ++i)
			h = (h ^ s->m_data[i]) * 1099511628211ull;
	}
	return h;
}

GpuTexture* EnsureGpuTexture(NullTexture* tex)
{
	if (!tex)
		return B.white;
	GpuTexture* g = (GpuTexture*)tex->m_gpu;
	if (g && (!tex->m_dirty || g->renderTarget))
		return g;
	FormatInfo fi;
	NullSurface* l0 = tex->m_levels[0];
	if (!MapFormat(l0->m_format, fi))
	{
		static int n = 0; if (n++ < 20) Log("texture format %d (%ux%u) not supported, drawn white", (int)l0->m_format, l0->m_width, l0->m_height);
		return B.white;
	}
	if (tex->m_srgb)
	{
		// base colour and emissive maps of physically based texture sets are stored as sRGB and filtered in linear light
		switch (fi.vk)
		{
		case VK_FORMAT_B8G8R8A8_UNORM: fi.vk = VK_FORMAT_B8G8R8A8_SRGB; break;
		case VK_FORMAT_BC1_RGBA_UNORM_BLOCK: fi.vk = VK_FORMAT_BC1_RGBA_SRGB_BLOCK; break;
		case VK_FORMAT_BC2_UNORM_BLOCK: fi.vk = VK_FORMAT_BC2_SRGB_BLOCK; break;
		case VK_FORMAT_BC3_UNORM_BLOCK: fi.vk = VK_FORMAT_BC3_SRGB_BLOCK; break;
		default: break;
		}
	}
	if (l0->m_usage & D3DUSAGE_RENDERTARGET)
	{
		// off-screen render target: an image that is only ever drawn to and sampled, matching the swapchain format
		const VkComponentSwizzle I = VK_COMPONENT_SWIZZLE_IDENTITY;
		fi.vk = B.swapFormat; fi.swizzle = { I, I, I, I };
		g = CreateGpuTexture(l0->m_width, l0->m_height, 1, fi, true);
		if (!g)
			return B.white;
		tex->m_gpu = g; tex->m_dirty = false;
		OpenUploadCmd();
		ImageBarrier(B.uploadCmd, g->image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_ASPECT_COLOR_BIT,
			VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT, 0, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_READ_BIT);
		g->layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
		return g;
	}
	if (g && (g->width != l0->m_width || g->height != l0->m_height || g->levels != tex->m_levels.size() || g->format != fi.vk))
	{
		B.deferredTextures.push_back(g);
		g = nullptr;
		tex->m_gpu = nullptr;
	}
	if (!g)
	{
		g = CreateGpuTexture(l0->m_width, l0->m_height, (uint32_t)tex->m_levels.size(), fi);
		if (!g)
			return B.white;
		tex->m_gpu = g;
		tex->m_hash = 0;		// a new image has to be filled
	}
	const uint64_t hash = HashLevels(tex->m_levels);
	const bool unchanged = tex->m_hash == hash;
	tex->m_dirty = false;
	if (unchanged)
		return g;
	std::vector<const NullSurface*> lv(tex->m_levels.begin(), tex->m_levels.end());
	UploadLevels(g, lv);
	tex->m_hash = hash;
	return g;
}

void DestroyGpuTexture(GpuTexture* g)
{
	if (g->view) vkDestroyImageView(B.device, g->view, nullptr);
	if (g->image) vkDestroyImage(B.device, g->image, nullptr);
	Free(g->alloc);
	delete g;
}

static void LampsForgetTexture(const void* tex);		// gfx_vk_lamps.inl

void OnTextureDestroyed(NullTexture* tex)
{
	LampsForgetTexture(tex);
	GpuTexture* g = (GpuTexture*)tex->m_gpu;
	if (g && g->renderTarget)
	{
		if (B.rendering && B.passTarget == g)
			EndPass();
		if (B.curTarget == g) { B.curTarget = nullptr; B.targetUnsupported = true; }
		if (B.passTarget == g) B.passTarget = nullptr;
	}
	if (tex->m_gpu && B.ready)
		B.deferredTextures.push_back((GpuTexture*)tex->m_gpu);
	tex->m_gpu = nullptr;
	if (PbrSet* set = (PbrSet*)tex->m_pbr)
	{
		tex->m_pbr = nullptr;
		for (IDirect3DBaseTexture8* m : set->map)
			if (m) m->Release();
		delete set;
	}
}

VkSampler GetSampler(DWORD minF, DWORD magF, DWORD mipF, DWORD addrU, DWORD addrV, DWORD maxAniso)
{
	uint64_t key = (uint64_t)minF | ((uint64_t)magF << 4) | ((uint64_t)mipF << 8) | ((uint64_t)addrU << 12) | ((uint64_t)addrV << 16) | ((uint64_t)maxAniso << 20) | ((uint64_t)(g_cfg.anisotropy & 31) << 40);
	auto it = B.samplers.find(key);
	if (it != B.samplers.end())
		return it->second;
	auto filter = [](DWORD f) { return f == 1 ? VK_FILTER_NEAREST : VK_FILTER_LINEAR; };
	auto address = [](DWORD a) {
		switch (a) { case 2: return VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT; case 3: return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
		case 4: return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER; case 5: return VK_SAMPLER_ADDRESS_MODE_MIRROR_CLAMP_TO_EDGE;
		default: return VK_SAMPLER_ADDRESS_MODE_REPEAT; } };
	VkSamplerCreateInfo ci{ VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO };
	ci.minFilter = filter(minF); ci.magFilter = filter(magF);
	ci.mipmapMode = mipF == 2 ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST;
	ci.addressModeU = address(addrU); ci.addressModeV = address(addrV); ci.addressModeW = VK_SAMPLER_ADDRESS_MODE_REPEAT;
	ci.minLod = 0.0f; ci.maxLod = (mipF == 0) ? 0.25f : VK_LOD_CLAMP_NONE;	// no mip filter: base level only
	if (B.anisotropy && (minF == 3 || magF == 3) && maxAniso > 1)
	{
		ci.anisotropyEnable = VK_TRUE;
		ci.maxAnisotropy = std::min<float>((float)maxAniso, B.props.limits.maxSamplerAnisotropy);
	}
	else if (B.anisotropy && g_cfg.anisotropy > 1 && minF >= 2 && magF >= 2 && mipF != 0)
	{
		// mip mapped, linearly filtered textures (terrain, units, buildings): keep them sharp at shallow viewing angles (also with the game's "bilinear" setting)
		ci.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
		ci.anisotropyEnable = VK_TRUE;
		ci.maxAnisotropy = std::min<float>((float)g_cfg.anisotropy, B.props.limits.maxSamplerAnisotropy);
	}
	ci.borderColor = VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK;
	VkSampler s = VK_NULL_HANDLE;
	VKCHECK(vkCreateSampler(B.device, &ci, nullptr, &s));
	B.samplers[key] = s;
	return s;
}

// ---- pipelines ------------------------------------------------------------------------------------------------------------

VkBlendFactor BlendFactor(DWORD d3d)
{
	switch (d3d)
	{
	case 1: return VK_BLEND_FACTOR_ZERO; case 2: return VK_BLEND_FACTOR_ONE; case 3: return VK_BLEND_FACTOR_SRC_COLOR;
	case 4: return VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR; case 5: return VK_BLEND_FACTOR_SRC_ALPHA;
	case 6: return VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA; case 7: return VK_BLEND_FACTOR_DST_ALPHA;
	case 8: return VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA; case 9: return VK_BLEND_FACTOR_DST_COLOR;
	case 10: return VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR; case 11: return VK_BLEND_FACTOR_SRC_ALPHA_SATURATE;
	default: return VK_BLEND_FACTOR_ONE;
	}
}

VkBlendOp BlendOperation(DWORD d3d)
{
	switch (d3d) { case 2: return VK_BLEND_OP_SUBTRACT; case 3: return VK_BLEND_OP_REVERSE_SUBTRACT; case 4: return VK_BLEND_OP_MIN;
		case 5: return VK_BLEND_OP_MAX; default: return VK_BLEND_OP_ADD; }
}

VkFormat TexcoordFormat(DWORD fvf, int set)
{
	switch ((fvf >> (16 + 2 * set)) & 3)
	{
	case 1: return VK_FORMAT_R32G32B32_SFLOAT;
	case 2: return VK_FORMAT_R32G32B32A32_SFLOAT;
	case 3: return VK_FORMAT_R32_SFLOAT;
	default: return VK_FORMAT_R32G32_SFLOAT;
	}
}

UINT TexcoordSize(DWORD fvf, int set)
{
	switch ((fvf >> (16 + 2 * set)) & 3) { case 1: return 12; case 2: return 16; case 3: return 4; default: return 8; }
}

VkDeviceSize RingTake(VkDeviceSize bytes, VkDeviceSize align);
#include "gfx_vk_rt.inl"

VkPipeline GetPipeline(const PipeKey& key)
{
	auto it = B.pipelines.find(key);
	if (it != B.pipelines.end())
		return it->second;

	// vertex layout from the FVF code; attributes the vertices do not carry come from a constant buffer (binding 1, stride 0)
	std::vector<VkVertexInputAttributeDescription> attrs(8);
	for (uint32_t i = 0; i < 8; ++i) attrs[i] = { i, 1, VK_FORMAT_R32G32B32A32_SFLOAT, 0 };
	attrs[1] = { 1, 1, VK_FORMAT_R32G32B32A32_SFLOAT, 16 };		// normal 0,0,1
	attrs[2] = { 2, 1, VK_FORMAT_B8G8R8A8_UNORM, 32 };			// white
	attrs[3] = { 3, 1, VK_FORMAT_B8G8R8A8_UNORM, 48 };			// black
	const DWORD fvf = key.fvf;
	UINT off = 0;
	const DWORD pos = fvf & 0xE;
	if (pos == 0x4) { attrs[0] = { 0, 0, VK_FORMAT_R32G32B32A32_SFLOAT, 0 }; off = 16; }
	else if (pos >= 0x2) { attrs[0] = { 0, 0, VK_FORMAT_R32G32B32_SFLOAT, 0 }; off = 12 + (pos > 0x2 ? ((pos - 4) / 2) * 4 : 0); }
	if (fvf & 0x10) { attrs[1] = { 1, 0, VK_FORMAT_R32G32B32_SFLOAT, off }; off += 12; }
	if (fvf & 0x20) off += 4;
	if (fvf & 0x40) { attrs[2] = { 2, 0, VK_FORMAT_B8G8R8A8_UNORM, off }; off += 4; }
	if (fvf & 0x80) { attrs[3] = { 3, 0, VK_FORMAT_B8G8R8A8_UNORM, off }; off += 4; }
	const int texCount = (int)((fvf >> 8) & 0xF);
	for (int i = 0; i < texCount && i < 4; ++i)
	{
		attrs[4 + i] = { (uint32_t)(4 + i), 0, TexcoordFormat(fvf, i), off };
		off += TexcoordSize(fvf, i);
	}
	VkVertexInputBindingDescription binds[2] = { { 0, key.stride ? key.stride : 16, VK_VERTEX_INPUT_RATE_VERTEX }, { 1, 0, VK_VERTEX_INPUT_RATE_VERTEX } };
	VkPipelineVertexInputStateCreateInfo vin{ VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO };
	vin.vertexBindingDescriptionCount = 2; vin.pVertexBindingDescriptions = binds;
	vin.vertexAttributeDescriptionCount = 8; vin.pVertexAttributeDescriptions = attrs.data();

	VkPipelineInputAssemblyStateCreateInfo ia{ VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO };
	ia.topology = (VkPrimitiveTopology)key.topology;
	VkPipelineViewportStateCreateInfo vp{ VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO };
	vp.viewportCount = 1; vp.scissorCount = 1;
	VkPipelineRasterizationStateCreateInfo rs{ VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO };
	rs.polygonMode = VK_POLYGON_MODE_FILL; rs.lineWidth = 1.0f;
	rs.frontFace = VK_FRONT_FACE_CLOCKWISE;
	rs.cullMode = key.cull == 2 ? VK_CULL_MODE_FRONT_BIT : key.cull == 3 ? VK_CULL_MODE_BACK_BIT : VK_CULL_MODE_NONE;	// D3DCULL_CW culls clockwise faces
	VkPipelineMultisampleStateCreateInfo ms{ VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO };
	ms.rasterizationSamples = (VkSampleCountFlagBits)(key.samples > 1 ? key.samples : 1);
	ms.alphaToCoverageEnable = key.a2c ? VK_TRUE : VK_FALSE;
	VkPipelineDepthStencilStateCreateInfo ds{ VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO };
	ds.depthTestEnable = key.depthTest; ds.depthWriteEnable = key.depthWrite; ds.depthCompareOp = (VkCompareOp)key.depthFunc;
	if (key.stencilEnable)
	{
		auto op = [](uint32_t d) {
			switch (d) { case 2: return VK_STENCIL_OP_ZERO; case 3: return VK_STENCIL_OP_REPLACE; case 4: return VK_STENCIL_OP_INCREMENT_AND_CLAMP;
			case 5: return VK_STENCIL_OP_DECREMENT_AND_CLAMP; case 6: return VK_STENCIL_OP_INVERT; case 7: return VK_STENCIL_OP_INCREMENT_AND_WRAP;
			case 8: return VK_STENCIL_OP_DECREMENT_AND_WRAP; default: return VK_STENCIL_OP_KEEP; } };
		VkStencilOpState so{};
		so.failOp = op(key.stencilFail); so.depthFailOp = op(key.stencilZFail); so.passOp = op(key.stencilPass);
		so.compareOp = (VkCompareOp)(key.stencilFunc ? key.stencilFunc - 1 : VK_COMPARE_OP_ALWAYS);
		so.compareMask = key.stencilMask; so.writeMask = key.stencilWriteMask;
		ds.stencilTestEnable = VK_TRUE; ds.front = so; ds.back = so;
	}
	VkPipelineColorBlendAttachmentState cba{};
	cba.blendEnable = key.blendEnable; cba.srcColorBlendFactor = BlendFactor(key.srcBlend); cba.dstColorBlendFactor = BlendFactor(key.dstBlend);
	cba.colorBlendOp = BlendOperation(key.blendOp); cba.srcAlphaBlendFactor = cba.srcColorBlendFactor; cba.dstAlphaBlendFactor = cba.dstColorBlendFactor;
	cba.alphaBlendOp = cba.colorBlendOp; cba.colorWriteMask = key.colorMask & 0xF;
	VkPipelineColorBlendStateCreateInfo cb{ VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO };
	cb.attachmentCount = 1; cb.pAttachments = &cba;
	VkDynamicState dyn[3] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR, VK_DYNAMIC_STATE_STENCIL_REFERENCE };
	VkPipelineDynamicStateCreateInfo dys{ VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO };
	dys.dynamicStateCount = 3; dys.pDynamicStates = dyn;
	VkPipelineShaderStageCreateInfo stages[2] = { { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO }, { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO } };
	stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT; stages[0].module = B.vs; stages[0].pName = "main";
	stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT; stages[1].module = key.ps ? (key.rt ? g_rt.fsWaterRt[key.ps - 1] : B.fsWater[key.ps - 1]) : (key.rt ? g_rt.fsRt : B.fs); stages[1].pName = "main";
	VkFormat colorFormat = key.hdr ? VK_FORMAT_R16G16B16A16_SFLOAT : B.swapFormat;
	VkPipelineRenderingCreateInfo ri{ VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO };
	ri.colorAttachmentCount = 1; ri.pColorAttachmentFormats = &colorFormat; ri.depthAttachmentFormat = VK_FORMAT_D32_SFLOAT_S8_UINT; ri.stencilAttachmentFormat = VK_FORMAT_D32_SFLOAT_S8_UINT;
	if (key.shadow)
	{
		ri.colorAttachmentCount = 0; ri.pColorAttachmentFormats = nullptr; ri.depthAttachmentFormat = VK_FORMAT_D32_SFLOAT; ri.stencilAttachmentFormat = VK_FORMAT_UNDEFINED;
		cb.attachmentCount = 0; cb.pAttachments = nullptr;
		rs.cullMode = VK_CULL_MODE_NONE; rs.depthBiasEnable = VK_TRUE; rs.depthBiasConstantFactor = 2.0f; rs.depthBiasSlopeFactor = 2.5f;
	}
	if (key.motion)
	{
		ri.depthAttachmentFormat = VK_FORMAT_D32_SFLOAT; ri.stencilAttachmentFormat = VK_FORMAT_UNDEFINED;
		rs.cullMode = VK_CULL_MODE_NONE;
	}
	VkGraphicsPipelineCreateInfo pi{ VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO };
	pi.pNext = &ri; pi.stageCount = 2; pi.pStages = stages; pi.pVertexInputState = &vin; pi.pInputAssemblyState = &ia;
	pi.pViewportState = &vp; pi.pRasterizationState = &rs; pi.pMultisampleState = &ms; pi.pDepthStencilState = &ds;
	pi.pColorBlendState = &cb; pi.pDynamicState = &dys; pi.layout = B.pipeLayout;
	VkPipeline p = VK_NULL_HANDLE;
	VKCHECK(vkCreateGraphicsPipelines(B.device, VK_NULL_HANDLE, 1, &pi, nullptr, &p));
	B.pipelines[key] = p;
	return p;
}

// ---- backend start-up -----------------------------------------------------------------------------------------------------

bool LoadVulkan()
{
	B.lib = LoadLibraryA(VKGFX_LIBRARY_NAME);
	if (!B.lib) { Log("Vulkan loader not found (%s)", VKGFX_LIBRARY_NAME); return false; }
	vkGetInstanceProcAddr = (PFN_vkGetInstanceProcAddr)GetProcAddress(B.lib, "vkGetInstanceProcAddr");
	if (!vkGetInstanceProcAddr) return false;
#define VKFN_LOAD_GLOBAL(n) n = (PFN_##n)vkGetInstanceProcAddr(nullptr, #n);
	VKFN_GLOBAL(VKFN_LOAD_GLOBAL)
	return vkCreateInstance != nullptr;
}

// Validation (development): GENERALS_VALIDATION=1 turns on the Khronos validation layer (VK_LAYER_PATH has to point at it) and writes its warnings and errors to the log.
static VKAPI_ATTR VkBool32 VKAPI_CALL ValidationCallback(VkDebugUtilsMessageSeverityFlagBitsEXT severity, VkDebugUtilsMessageTypeFlagsEXT, const VkDebugUtilsMessengerCallbackDataEXT* d, void*)
{
	static int n = 0;
	if (d->pMessageIdName && strstr(d->pMessageIdName, "ShaderOutputNotConsumed"))
		return VK_FALSE;		// depth-only shadow draws run the same fragment shader: harmless
	if (n++ < 300)
		Log("VALIDATION %s [%s] %.700s", (severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT) ? "ERROR" : "warning", d->pMessageIdName ? d->pMessageIdName : "", d->pMessage ? d->pMessage : "");
	return VK_FALSE;
}

bool CreateInstanceAndDevice(HWND window)
{
	B.window = window;
	const char* offEnv = getenv("GENERALS_OFFSCREEN");
	B.offscreen = offEnv && *offEnv && strcmp(offEnv, "0") != 0;
	const bool validation = getenv("GENERALS_VALIDATION") != nullptr;
	std::vector<const char*> instExt;
	if (!B.offscreen)
	{
#ifdef VK_USE_PLATFORM_WIN32_KHR
	instExt.push_back(VK_KHR_SURFACE_EXTENSION_NAME);
	instExt.push_back(VK_KHR_WIN32_SURFACE_EXTENSION_NAME);
#elif defined(VK_USE_PLATFORM_XLIB_KHR) || defined(VK_USE_PLATFORM_WAYLAND_KHR)
	instExt.push_back(VK_KHR_SURFACE_EXTENSION_NAME);
#if defined(VK_USE_PLATFORM_WAYLAND_KHR)
	if (B.waylandSurface)
		instExt.push_back(VK_KHR_WAYLAND_SURFACE_EXTENSION_NAME);
	else
#endif
#if defined(VK_USE_PLATFORM_XLIB_KHR)
		instExt.push_back(VK_KHR_XLIB_SURFACE_EXTENSION_NAME);
#else
	{
		Log("no window surface implementation in this build; set GENERALS_OFFSCREEN=1");
		return false;
	}
#endif
#else
	Log("window surface is not implemented in this build; set GENERALS_OFFSCREEN=1");
	return false;
#endif
	}
	const uint32_t baseExtCount = (uint32_t)instExt.size();
	instExt.push_back(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
	const char* layers[] = { "VK_LAYER_KHRONOS_validation" };
	VkApplicationInfo app{ VK_STRUCTURE_TYPE_APPLICATION_INFO };
	app.pApplicationName = "Generals Zero Hour"; app.apiVersion = VK_API_VERSION_1_3;
	VkInstanceCreateInfo ici{ VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO };
	ici.pApplicationInfo = &app; ici.enabledExtensionCount = baseExtCount; ici.ppEnabledExtensionNames = baseExtCount ? instExt.data() : nullptr;
	bool validating = false;
	if (validation)
	{
		ici.enabledExtensionCount = (uint32_t)instExt.size(); ici.ppEnabledExtensionNames = instExt.data();
		ici.enabledLayerCount = 1; ici.ppEnabledLayerNames = layers;
		validating = vkCreateInstance(&ici, nullptr, &B.instance) == VK_SUCCESS;
		if (!validating) { Log("validation layer not available (set VK_LAYER_PATH): continuing without it"); ici.enabledExtensionCount = baseExtCount; ici.ppEnabledExtensionNames = baseExtCount ? instExt.data() : nullptr; ici.enabledLayerCount = 0; ici.ppEnabledLayerNames = nullptr; }
	}
	if (!validating && vkCreateInstance(&ici, nullptr, &B.instance) != VK_SUCCESS) { Log("vkCreateInstance failed"); return false; }
#define VKFN_LOAD_INSTANCE(n) n = (PFN_##n)vkGetInstanceProcAddr(B.instance, #n);
	VKFN_INSTANCE(VKFN_LOAD_INSTANCE)
	if (validating)
	{
		auto create = (PFN_vkCreateDebugUtilsMessengerEXT)vkGetInstanceProcAddr(B.instance, "vkCreateDebugUtilsMessengerEXT");
		VkDebugUtilsMessengerCreateInfoEXT mi{ VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT };
		mi.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
		mi.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT;
		mi.pfnUserCallback = ValidationCallback;
		VkDebugUtilsMessengerEXT messenger = VK_NULL_HANDLE;
		if (create && create(B.instance, &mi, nullptr, &messenger) == VK_SUCCESS) Log("Vulkan validation layer active");
	}

#ifdef VK_USE_PLATFORM_WIN32_KHR
	if (!B.offscreen)
	{
		VkWin32SurfaceCreateInfoKHR sci{ VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR };
		sci.hinstance = GetModuleHandle(nullptr); sci.hwnd = window;
		if (vkCreateWin32SurfaceKHR(B.instance, &sci, nullptr, &B.surface) != VK_SUCCESS) { Log("surface creation failed"); return false; }
	}
#elif defined(VK_USE_PLATFORM_XLIB_KHR) || defined(VK_USE_PLATFORM_WAYLAND_KHR)
	if (!B.offscreen)
	{
#if defined(VK_USE_PLATFORM_WAYLAND_KHR)
		if (B.waylandSurface)
		{
			if (!B.waylandDisplay) { Log("wayland display not set (VkGfx_SetWaylandWindow)"); return false; }
			VkWaylandSurfaceCreateInfoKHR sci{ VK_STRUCTURE_TYPE_WAYLAND_SURFACE_CREATE_INFO_KHR };
			sci.display = (struct wl_display*)B.waylandDisplay; sci.surface = (struct wl_surface*)B.waylandSurface;
			if (vkCreateWaylandSurfaceKHR(B.instance, &sci, nullptr, &B.surface) != VK_SUCCESS) { Log("wayland surface creation failed"); return false; }
		}
		else
#endif
#if defined(VK_USE_PLATFORM_XLIB_KHR)
		{
			if (!B.xlibDisplay || !B.xlibWindow) { Log("xlib window not set (VkGfx_SetX11Window)"); return false; }
			VkXlibSurfaceCreateInfoKHR sci{ VK_STRUCTURE_TYPE_XLIB_SURFACE_CREATE_INFO_KHR };
			sci.dpy = (Display*)B.xlibDisplay; sci.window = (Window)B.xlibWindow;
			if (vkCreateXlibSurfaceKHR(B.instance, &sci, nullptr, &B.surface) != VK_SUCCESS) { Log("xlib surface creation failed"); return false; }
		}
#else
		{ Log("no window surface implementation in this build"); return false; }
#endif
	}
#endif

	uint32_t n = 0;
	vkEnumeratePhysicalDevices(B.instance, &n, nullptr);
	std::vector<VkPhysicalDevice> devs(n);
	vkEnumeratePhysicalDevices(B.instance, &n, devs.data());
	int bestScore = -1;
	for (VkPhysicalDevice d : devs)
	{
		VkPhysicalDeviceProperties p; vkGetPhysicalDeviceProperties(d, &p);
		if (p.apiVersion < VK_API_VERSION_1_3) continue;
		uint32_t qn = 0; vkGetPhysicalDeviceQueueFamilyProperties(d, &qn, nullptr);
		std::vector<VkQueueFamilyProperties> qf(qn); vkGetPhysicalDeviceQueueFamilyProperties(d, &qn, qf.data());
		for (uint32_t q = 0; q < qn; ++q)
		{
			VkBool32 present = VK_TRUE;
			if (!B.offscreen)
				vkGetPhysicalDeviceSurfaceSupportKHR(d, q, B.surface, &present);
			if ((qf[q].queueFlags & VK_QUEUE_GRAPHICS_BIT) && present)
			{
				int score = p.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU ? 2 : 1;
				if (score > bestScore) { bestScore = score; B.phys = d; B.family = q; }
				break;
			}
		}
	}
	if (!B.phys) { Log("no Vulkan 1.3 device with graphics%s support", B.offscreen ? "" : " and present"); return false; }
	vkGetPhysicalDeviceProperties(B.phys, &B.props);
	vkGetPhysicalDeviceMemoryProperties(B.phys, &B.memProps);
	vkGetPhysicalDeviceFeatures(B.phys, &B.features);
	B.uboAlign = std::max<VkDeviceSize>(256, B.props.limits.minUniformBufferOffsetAlignment);
	B.anisotropy = B.features.samplerAnisotropy != 0;
	Log("device: %s (Vulkan %u.%u)%s", B.props.deviceName, VK_VERSION_MAJOR(B.props.apiVersion), VK_VERSION_MINOR(B.props.apiVersion), B.offscreen ? " [offscreen]" : "");

	float prio = 1.0f;
	VkDeviceQueueCreateInfo qci{ VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO };
	qci.queueFamilyIndex = B.family; qci.queueCount = 1; qci.pQueuePriorities = &prio;
	VkPhysicalDeviceVulkan13Features f13{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES };
	f13.dynamicRendering = VK_TRUE; f13.synchronization2 = VK_TRUE;
	f13.shaderDemoteToHelperInvocation = VK_TRUE;		// the shaders' discard compiles to demote; a feature every Vulkan 1.3 device has (found by the validation layer)
	VkPhysicalDeviceFeatures2 f2{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2 };
	f2.pNext = &f13; f2.features.samplerAnisotropy = B.features.samplerAnisotropy; f2.features.textureCompressionBC = B.features.textureCompressionBC; f2.features.largePoints = B.features.largePoints;
	f2.features.sampleRateShading = B.features.sampleRateShading;		// interpolateAtCentroid in the physically based path
	std::vector<const char*> devExt;
	if (!B.offscreen)
		devExt.push_back(VK_KHR_SWAPCHAIN_EXTENSION_NAME);
	devExt.push_back(VK_KHR_PUSH_DESCRIPTOR_EXTENSION_NAME);
	RtDeviceSetup(B.phys, devExt, f2, f13);		// GENERALS_RT: acceleration structures and ray queries (gfx_vk_rt.inl); nothing changes without it
	VkDeviceCreateInfo dci{ VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO };
	dci.pNext = &f2; dci.queueCreateInfoCount = 1; dci.pQueueCreateInfos = &qci; dci.enabledExtensionCount = (uint32_t)devExt.size(); dci.ppEnabledExtensionNames = devExt.data();
	if (vkCreateDevice(B.phys, &dci, nullptr, &B.device) != VK_SUCCESS) { Log("vkCreateDevice failed"); return false; }
#define VKFN_LOAD_DEVICE(n) n = (PFN_##n)vkGetDeviceProcAddr(B.device, #n);
	VKFN_DEVICE(VKFN_LOAD_DEVICE)
	vkCmdPushDescriptorSetKHR = (PFN_vkCmdPushDescriptorSetKHR)vkGetDeviceProcAddr(B.device, "vkCmdPushDescriptorSetKHR");
	vkGetDeviceQueue(B.device, B.family, 0, &B.queue);

	VkCommandPoolCreateInfo cpi{ VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO };
	cpi.queueFamilyIndex = B.family; cpi.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
	VKCHECK(vkCreateCommandPool(B.device, &cpi, nullptr, &B.pool));
	VkCommandBufferAllocateInfo cai{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO };
	cai.commandPool = B.pool; cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY; cai.commandBufferCount = 1;
	VkFenceCreateInfo fci{ VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
	VkSemaphoreCreateInfo sei{ VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO };
	for (int i = 0; i < 2; ++i)
	{
		VKCHECK(vkAllocateCommandBuffers(B.device, &cai, &B.slots[i].cmd));
		VKCHECK(vkAllocateCommandBuffers(B.device, &cai, &B.slots[i].uploadCmd));
		VKCHECK(vkCreateFence(B.device, &fci, nullptr, &B.slots[i].fence));
		VKCHECK(vkCreateSemaphore(B.device, &sei, nullptr, &B.slots[i].imageAvailable));
	}
	B.slot = 0;
	B.cmd = B.slots[0].cmd; B.uploadCmd = B.slots[0].uploadCmd; B.frameFence = B.slots[0].fence; B.imageAvailable = B.slots[0].imageAvailable;

	// pipeline layout: one push descriptor set (uniform block + 4 combined image samplers)
	VkDescriptorSetLayoutBinding lb[10] = {};
	lb[0] = { 0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, nullptr };
	for (uint32_t i = 1; i < 9; ++i) lb[i] = { i, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr };
	lb[9] = { 9, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr };		// pixel shader constants of the water shaders
	VkDescriptorSetLayoutCreateInfo dli{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
	dli.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR; dli.bindingCount = 10; dli.pBindings = lb;
	VKCHECK(vkCreateDescriptorSetLayout(B.device, &dli, nullptr, &B.dsLayout));
	VkPipelineLayoutCreateInfo pli{ VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
	pli.setLayoutCount = 1; pli.pSetLayouts = &B.dsLayout;
	// ray tracing: set 1 holds the frame's TLAS, the instance records and the textures of alpha tested casters
	VkDescriptorSetLayout setLayouts[2] = { B.dsLayout, VK_NULL_HANDLE };
	if (g_rt.supported && RtDeviceCreated(g_gfxFixedFragRt, sizeof(g_gfxFixedFragRt)))
	{
		setLayouts[1] = g_rt.setLayout;
		pli.setLayoutCount = 2; pli.pSetLayouts = setLayouts;
	}
	else if (g_rt.mode > 0)
	{
		if (g_rt.supported) Log("rt: set-up failed: ray tracing off");
		g_rt.ready = false;
	}
	VKCHECK(vkCreatePipelineLayout(B.device, &pli, nullptr, &B.pipeLayout));
	VkShaderModuleCreateInfo smi{ VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO };
	smi.codeSize = sizeof(g_gfxFixedVert); smi.pCode = g_gfxFixedVert;
	VKCHECK(vkCreateShaderModule(B.device, &smi, nullptr, &B.vs));
	smi.codeSize = sizeof(g_gfxFixedFrag); smi.pCode = g_gfxFixedFrag;
	VKCHECK(vkCreateShaderModule(B.device, &smi, nullptr, &B.fs));
	smi.codeSize = sizeof(g_gfxWaterRiverFrag); smi.pCode = g_gfxWaterRiverFrag;
	VKCHECK(vkCreateShaderModule(B.device, &smi, nullptr, &B.fsWater[0]));
	smi.codeSize = sizeof(g_gfxWaterTrapezoidFrag); smi.pCode = g_gfxWaterTrapezoidFrag;
	VKCHECK(vkCreateShaderModule(B.device, &smi, nullptr, &B.fsWater[1]));
	if (pli.setLayoutCount == 2)
	{
		// third ray tracing pass: the water shaders with ray queries (the water mirrors the traced scene)
		smi.codeSize = sizeof(g_gfxWaterRiverFragRt); smi.pCode = g_gfxWaterRiverFragRt;
		VKCHECK(vkCreateShaderModule(B.device, &smi, nullptr, &g_rt.fsWaterRt[0]));
		smi.codeSize = sizeof(g_gfxWaterTrapezoidFragRt); smi.pCode = g_gfxWaterTrapezoidFragRt;
		VKCHECK(vkCreateShaderModule(B.device, &smi, nullptr, &g_rt.fsWaterRt[1]));
	}
	CreatePostShaders();

	// per frame ring buffer and the constant default vertex attributes
	B.ringPerFrame = kRingPerFrame;
	B.ringSize = 2 * B.ringPerFrame;
	B.ringBase = 0; B.ringLimit = B.ringPerFrame; B.ringCursor = 0;
	if (!CreateBuffer(B.ringSize, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT,
		VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, B.ring, B.ringAlloc))
		return false;
	if (!CreateBuffer(64, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, B.defaults, B.defaultsAlloc))
		return false;
	float* d = (float*)B.defaultsAlloc.mapped;
	d[0] = 0; d[1] = 0; d[2] = 0; d[3] = 1;
	d[4] = 0; d[5] = 0; d[6] = 1; d[7] = 0;
	((uint32_t*)d)[8] = 0xFFFFFFFFu;
	((uint32_t*)d)[12] = 0;

	// white 1x1 texture for stages without a texture
	FormatInfo fi;
	MapFormat(D3DFMT_A8R8G8B8, fi);
	B.white = CreateGpuTexture(1, 1, 1, fi);
	if (B.white)
	{
		NullSurface px(1, 1, D3DFMT_A8R8G8B8, 0, D3DPOOL_MANAGED, nullptr);
		memset(px.m_data.data(), 0xFF, px.m_data.size());
		std::vector<const NullSurface*> lv{ &px };
		UploadLevels(B.white, lv);
	}

	NullTexture::s_destroyHook = &OnTextureDestroyed;
	return true;
}

// ---- per frame ------------------------------------------------------------------------------------------------------------

// Ends the open render pass. Off-screen targets go back to the sampled layout, the back buffer stays an attachment.
void EndPass()
{
	if (!B.rendering)
		return;
	vkCmdEndRendering(B.cmd);
	B.rendering = false;
	if (B.passTarget)
	{
		ImageBarrier(B.cmd, B.passTarget->image, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_ASPECT_COLOR_BIT,
			VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
			VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_SHADER_READ_BIT | VK_ACCESS_2_TRANSFER_READ_BIT);
		B.passTarget->layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
		B.passTarget->loaded = true;
	}
	else
	{
		B.colorLoaded = true;
		B.depthLoaded = true;
	}
}

bool EnsureOffscreenDepth(uint32_t w, uint32_t h)
{
	if (B.offDepth && B.offDepth->width >= w && B.offDepth->height >= h)
		return true;
	if (B.offDepth)
	{
		w = std::max(w, B.offDepth->width); h = std::max(h, B.offDepth->height);
		B.deferredTextures.push_back(B.offDepth);
		B.offDepth = nullptr;
	}
	GpuTexture* d = new GpuTexture();
	d->width = w; d->height = h;
	VkImageCreateInfo di{ VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
	di.imageType = VK_IMAGE_TYPE_2D; di.format = VK_FORMAT_D32_SFLOAT_S8_UINT; di.extent = { w, h, 1 };
	di.mipLevels = 1; di.arrayLayers = 1; di.samples = VK_SAMPLE_COUNT_1_BIT; di.tiling = VK_IMAGE_TILING_OPTIMAL;
	di.usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT; di.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
	if (vkCreateImage(B.device, &di, nullptr, &d->image) != VK_SUCCESS) { delete d; return false; }
	VkMemoryRequirements req;
	vkGetImageMemoryRequirements(B.device, d->image, &req);
	d->alloc = Allocate(req, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, false);
	if (d->alloc.block < 0) { vkDestroyImage(B.device, d->image, nullptr); delete d; return false; }
	vkBindImageMemory(B.device, d->image, d->alloc.memory, d->alloc.offset);
	VkImageViewCreateInfo dv{ VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };
	dv.image = d->image; dv.viewType = VK_IMAGE_VIEW_TYPE_2D; dv.format = VK_FORMAT_D32_SFLOAT_S8_UINT;
	dv.subresourceRange = { VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT, 0, 1, 0, 1 };
	VKCHECK(vkCreateImageView(B.device, &dv, nullptr, &d->view));
	B.offDepth = d;
	return true;
}

bool EnsureRendering()
{
	if (B.rendering && B.passTarget == B.curTarget)
		return true;
	EndPass();
	if (B.curTarget)
	{
		GpuTexture* rt = B.curTarget;
		if (!EnsureOffscreenDepth(rt->width, rt->height))
			return false;
		ImageBarrier(B.cmd, rt->image, rt->layout, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_ASPECT_COLOR_BIT,
			VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, 0,
			VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT);
		ImageBarrier(B.cmd, B.offDepth->image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL, VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT,
			VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT, VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
			VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT, VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT);
		VkRenderingAttachmentInfo color{ VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO };
		color.imageView = rt->view; color.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
		color.loadOp = rt->loaded ? VK_ATTACHMENT_LOAD_OP_LOAD : VK_ATTACHMENT_LOAD_OP_CLEAR; color.storeOp = VK_ATTACHMENT_STORE_OP_STORE; color.clearValue.color = { { 0.f, 0.f, 0.f, 0.f } };
		VkRenderingAttachmentInfo depth{ VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO };
		depth.imageView = B.offDepth->view; depth.imageLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
		depth.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR; depth.storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE; depth.clearValue.depthStencil = { 1.0f, 0 };
		VkRenderingInfo ri{ VK_STRUCTURE_TYPE_RENDERING_INFO };
		ri.renderArea = { { 0, 0 }, { rt->width, rt->height } }; ri.layerCount = 1; ri.colorAttachmentCount = 1; ri.pColorAttachments = &color;
		ri.pDepthAttachment = &depth; ri.pStencilAttachment = &depth;
		vkCmdBeginRendering(B.cmd, &ri);
		B.rendering = true; B.passTarget = rt; B.passExtent = { rt->width, rt->height };
		return true;
	}
	const bool hdrStage = B.postOn && B.stage == 0 && B.hdr;
	if (!hdrStage && !AcquireSwap())
		return false;
	const VkAttachmentLoadOp loadOp = B.colorLoaded ? VK_ATTACHMENT_LOAD_OP_LOAD : VK_ATTACHMENT_LOAD_OP_CLEAR;
	const VkAttachmentLoadOp depthLoadOp = B.depthLoaded ? VK_ATTACHMENT_LOAD_OP_LOAD : VK_ATTACHMENT_LOAD_OP_CLEAR;
	const VkImageLayout colorOld = B.colorLoaded ? VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL : VK_IMAGE_LAYOUT_UNDEFINED;
	const VkImageLayout depthOld = B.depthLoaded ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL : VK_IMAGE_LAYOUT_UNDEFINED;
	VkImage colorImage = hdrStage ? B.hdr->image : B.swapImages[B.imageIndex];
	VkImageView colorView = hdrStage ? B.hdr->view : B.swapViews[B.imageIndex];
	ImageBarrier(B.cmd, colorImage, colorOld, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_ASPECT_COLOR_BIT,
		VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, B.colorLoaded ? VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT : 0, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT);
	if (hdrStage)
		B.hdr->layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
	ImageBarrier(B.cmd, B.depthImage, depthOld, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL, VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT,
		VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, B.depthLoaded ? VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT : 0,
		VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT, VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT);
	VkRenderingAttachmentInfo color{ VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO };
	color.imageView = colorView; color.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
	color.loadOp = loadOp; color.storeOp = VK_ATTACHMENT_STORE_OP_STORE; color.clearValue.color = { { 0.f, 0.f, 0.f, 1.f } };
	VkRenderingAttachmentInfo depth{ VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO };
	depth.imageView = B.depthView; depth.imageLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
	depth.loadOp = depthLoadOp; depth.storeOp = VK_ATTACHMENT_STORE_OP_STORE; depth.clearValue.depthStencil = { 1.0f, 0 };
	if (hdrStage && B.hdrMs && B.depthMs)
	{
		// multisampled scene: drawn into the multisampled pair, resolved into the images above when the pass ends
		ImageBarrier(B.cmd, B.hdrMs->image, colorOld, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_ASPECT_COLOR_BIT,
			VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, B.colorLoaded ? VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT : 0, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT);
		ImageBarrier(B.cmd, B.depthMs->image, depthOld, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL, VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT,
			VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT, B.depthLoaded ? VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT : 0,
			VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT, VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT);
		color.imageView = B.hdrMs->view; color.resolveMode = VK_RESOLVE_MODE_AVERAGE_BIT;
		color.resolveImageView = colorView; color.resolveImageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
		depth.imageView = B.depthMs->view; depth.resolveMode = VK_RESOLVE_MODE_SAMPLE_ZERO_BIT;
		depth.resolveImageView = B.depthView; depth.resolveImageLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
	}
	VkRenderingInfo ri{ VK_STRUCTURE_TYPE_RENDERING_INFO };
	ri.renderArea = { { 0, 0 }, B.extent }; ri.layerCount = 1; ri.colorAttachmentCount = 1; ri.pColorAttachments = &color; ri.pDepthAttachment = &depth; ri.pStencilAttachment = &depth;
	{ static int n = 0; if (B.colorLoaded && n++ < 20) Log("resume backbuffer pass: hdr %d colorLoaded %d depthLoaded %d stage %d", (int)hdrStage, (int)B.colorLoaded, (int)B.depthLoaded, B.stage); }
	vkCmdBeginRendering(B.cmd, &ri);
	B.rendering = true; B.passTarget = nullptr; B.passExtent = B.extent;
	return true;
}

uint32_t g_cnt[16] = {};
struct CloudCfg
{
	bool clouds = false, shadows = true;
	float base = 350.0f, thickness = 120.0f, coverage = 0.20f, density = 0.85f, speed = 1.0f, shadowStrength = 0.85f;
} g_cloud;

bool g_taaOn = true;		// GENERALS_TAA=0 switches the temporal anti-aliasing off
float g_taaWeight = 0.10f;	// weight of the new frame (GENERALS_TAA_WEIGHT)
int g_msaaWanted = 0;		// GENERALS_MSAA: samples per pixel of the 3D scene (1 = off, 2, 4, 8); 0 = by resolution, see CreatePostTargets

struct PostCfg
{
	float bloomThreshold = 0.92f, bloomKnee = 0.25f, bloomIntensity = 0.16f, saturation = 1.04f, contrast = 1.03f;
	bool fxaa = false;
	float aoStrength = 0.85f, aoRadius = 22.0f;
	float softParticles = 14.0f;		// fade distance in world units, 0 = off
} g_postCfg;

// lights of the frame (explosions and other light pulses of the game) and the colour of the map's lighting, for the screen space light and haze passes
float g_gameTime = -1.0f;		// seconds of game time (VkGfx_SetGameTime), negative = use the wall clock
struct DynLight { float pos[3]; float color[3]; float range; };
struct FxState
{
	std::vector<DynLight> lights;
	bool testAdded = false;
	float ambient[3] = { 0.45f, 0.5f, 0.6f }, diffuse[3] = { 1.0f, 0.95f, 0.85f };
	float mapSun[3] = { 0.0f, 0.0f, 1.0f };		// unclamped direction towards the map's first object light
	float fill[2][8] = {};		// the map's object lights 1 and 2: xyz direction towards the light, [4..6] diffuse colour (VkGfx_SetFillLight)
} g_fx;

// Physically based shading of remake assets. GENERALS_PBR=0 switches it off (the base colour is then drawn by the fixed-function emulation),
// GENERALS_PBR_DEBUG=n shows one input (1 base colour, 2 normal, 3 roughness, 4 metallic, 5 occlusion, 6 team mask, 7 emissive, 8 sun visibility, 9 no normal map),
// GENERALS_PBR_EXPOSURE scales the result.
struct PbrState
{
	bool on = true;
	int debug = 0;
	float emissiveLevel = 0.3f, snow = 0.0f;		// VkGfx_SetEnvironment: time of day and weather of the map
	float exposure = 1.8f, emissiveGain = 4.0f;		// exposure: a sunlit horizontal surface shows its base colour at about full brightness, like the fixed-function lighting of the game does
	unsigned objectColor = 0;				// VkGfx_SetObjectColor
	bool objectSnow = true;					// VkGfx_SetObjectSnow
	bool constructClip = false;				// VkGfx_SetObjectConstructClip
	float constructMaxZ = 0.0f, constructMinZ = -1e9f, constructBand = 0.0f;
	uint32_t drawsThisFrame = 0;
	float prevViewProj[16] = {};				// camera of the previous frame and what its lighting passes left behind
	float prevRect[4] = {};
	bool prevVis = false, prevAo = false;		// the previous frame's images are valid
	bool lastVis = false, lastAo = false;		// what this frame's lighting passes produced so far
	bool logged = false;
} g_pbr;

// The tone of the frame (docs/HDR.md). Stock chain: the scene image holds display referred colours, a short roll-off above 0.9 and
// grading. Scene referred chain: the same image is read as light, L = e^2.2 with sunlit white at 1 and no upper limit; the bloom comes from
// what is above sunlit white, the exposure of the map's time of day and weather is applied, and one filmic shoulder maps it to the screen.
struct ToneState
{
	int requested = 0;				// VkGfx_SetSceneReferred
	int forced = -1;				// GENERALS_TONEMAP
	float knee = 0.75f;				// encoded value from which the shoulder starts (below it the stock look is kept)
	float hue = 0.25f;				// share of the hue preserving shoulder (GENERALS_TONE_HUE)
	// light brighter than sunlit white (fire, beams): the hue preserving share rises to fireHue between brightest encoded channel fireLo and
	// fireHi; each channel runs to white by whiteMax as its own encoded value goes from whiteLo to whiteHi (GENERALS_TONE_FIRE=lo,hi,share,whiteLo,whiteHi,whiteMax)
	float fireLo = 1.1f, fireHi = 1.8f, fireHue = 1.0f, whiteLo = 1.0f, whiteHi = 3.2f, whiteMax = 1.0f;
	float exposureDay = 1.0f, exposureNight = 1.12f, exposureSnow = 0.90f;
	float bloomThreshold = 1.0f, bloomKnee = 0.5f, bloomIntensity = 0.12f;	// linear light: only what is brighter than sunlit white
	// night (the time of day's emissive level; nothing by day): the map's blue night light taken towards a neutral moonlight in the
	// darks (share, GENERALS_NIGHT_GRADE), and the bloom of lamps and lit windows stronger (factor, GENERALS_HDR_BLOOM_NIGHT)
	float nightGrade = 0.10f, nightBloom = 2.0f;
	bool debug = false;
	bool read = false;
	bool On() const { return forced >= 0 ? forced > 0 : requested > 0; }
} g_tone;

static void ToneReadEnv()
{
	if (g_tone.read) return;
	g_tone.read = true;
	if (const char* e = getenv("GENERALS_TONEMAP")) g_tone.forced = atoi(e) > 0 ? 1 : 0;
	if (const char* e = getenv("GENERALS_TONE_HUE")) g_tone.hue = std::min(std::max((float)atof(e), 0.0f), 1.0f);
	if (const char* e = getenv("GENERALS_TONE_FIRE")) sscanf(e, "%f,%f,%f,%f,%f,%f", &g_tone.fireLo, &g_tone.fireHi, &g_tone.fireHue, &g_tone.whiteLo, &g_tone.whiteHi, &g_tone.whiteMax);
	if (const char* e = getenv("GENERALS_TONE_KNEE")) g_tone.knee = std::min(std::max((float)atof(e), 0.3f), 0.95f);
	if (const char* e = getenv("GENERALS_EXPOSURE")) g_tone.exposureDay = (float)atof(e);
	if (const char* e = getenv("GENERALS_EXPOSURE_NIGHT")) g_tone.exposureNight = (float)atof(e);
	if (const char* e = getenv("GENERALS_EXPOSURE_SNOW")) g_tone.exposureSnow = (float)atof(e);
	if (const char* e = getenv("GENERALS_HDR_BLOOM")) g_tone.bloomIntensity = (float)atof(e);
	if (const char* e = getenv("GENERALS_HDR_BLOOM_THRESHOLD")) g_tone.bloomThreshold = (float)atof(e);
	if (const char* e = getenv("GENERALS_NIGHT_GRADE")) g_tone.nightGrade = std::min(std::max((float)atof(e), 0.0f), 1.0f);
	if (const char* e = getenv("GENERALS_HDR_BLOOM_NIGHT")) g_tone.nightBloom = std::max((float)atof(e), 0.0f);
	g_tone.debug = getenv("GENERALS_TONE_DEBUG") != nullptr;
}

// Look options (docs/LOOK.md): how the remake assets respond to light and how the finished frame is graded. GENERALS_LOOK picks a preset
// (D2 = default: coherent map light, integrated team paint, calm material saturation, quiet ground, snow de-lilac and mild water freshness;
// D = legacy crisp + sheen; A = the look as it was before; B crisp; C sheen), GENERALS_LOOK_<KNOB> overrides one knob of it. Everything
// here acts on the scene referred chain and on remake materials only: without a remake pack the frame is the stock frame, bit for bit.
struct LookState
{
	char preset[4] = "D2";		// default since 2026-12-07; GENERALS_LOOK=D for legacy Look D, A for the look as it was
	bool on = false;
	// grading of the finished frame (composite / output pass)
	float toe = 0.0f, vibrance = 0.0f, sharpen = 0.0f, terrainSharpen = -1.0f, saturation = 1.04f, contrast = 1.03f;
	// remake materials (gfx_fixed.frag pbrMain)
	float roughExp = 1.0f, specGain = 1.0f, coat = 0.0f, coatRough = 0.3f;
	float ambient = 1.0f, ground = 1.0f, sky = 0.0f;
	float albSat = 1.0f, albValue = 1.0f, team = 1.0f, sun = 1.0f;
	float fill = 0.0f;		// the map's fill lights (object lights 1 and 2) on remake assets, as the 2003 art gets them
	float ao = 1.0f;		// exponent of the baked ambient occlusion (> 1: deeper crevices and contact darks)
	float specCap = 0.0f;		// soft limit of the sun's highlight on remake materials, in units of the sun on a white surface (0 = none)
	float coatSky = 1.0f;		// gain of the clear coat's sky reflection (in shade it veils the paint: camouflage disappears)
	float groundMirror = 1.0f;	// gain of the sunlit ground that remake materials mirror (sides in shade: a brown veil over the paint)
	float teamLum = 0.0f;		// soft limit of the luminance of team paint (linear albedo, 0 = none): light owner's colours do not clip
	float teamMode = 0.0f;		// 1 = integrated team paint (owner colour * scalar base paint luminance, hue-safe)
	float emissiveCap = 0.0f;	// soft limit of emissive light on remake materials (before the exposure; 0 = none)
	float spill = 1.0f;		// gain of the faint light assets paint around their lamps (below the day threshold of the emissive map), at night
	float teamFloor = 0.0f;	// team paint under the mask taken towards the clean owner's colour (0 = as authored with its wear, 1 = clean)
	float veil = 1.0f;		// cover of the remake effects' smoke and dust clouds (their fire is kept)
	float eventExposure = 1.0f;	// share of the remake effects' exposure dip that is applied (the camera closing for a beam or a big fire)
	// Look D2 coherence and selective refinements
	float mapTint = 0.0f;		// share of the map's tinted lighting on remake sun & ambient (0 = legacy Look D, 0.8 = D2)
	float groundCalm = 0.0f;	// distance-calmed terrain micro-detail at gameplay camera (0 = off, 1 = D2)
	float snowDeLilac = 0.0f;	// snow de-lilac on snow maps and pale lilac haze (0 = off, 1 = D2)
	float waterFresh = 0.0f;	// mild natural water freshness (0 = off, 0.4 = D2)
	bool read = false;
	bool Grade() const { return on && g_tone.On(); }
} g_look;

static void LookReadEnv()
{
	if (g_look.read) return;
	g_look.read = true;
	if (const char* e = getenv("GENERALS_LOOK"))
	{
		if (e[0])
		{
			g_look.preset[0] = (char)toupper((unsigned char)e[0]);
			g_look.preset[1] = e[1] ? (char)toupper((unsigned char)e[1]) : '\0';
			g_look.preset[2] = '\0';
		}
	}
	const bool d2 = g_look.preset[0] == 'D' && g_look.preset[1] == '2';
	const char p = g_look.preset[0];
	const bool crisp = p == 'B' || p == 'D', sheen = p == 'C' || p == 'D';
	if (crisp || sheen) { g_look.eventExposure = 0.35f; g_look.veil = d2 ? 0.60f : 0.70f; }		// every option: the battle is not veiled and dimmed by its own effects
	if (crisp)
	{
		g_look.toe = 0.45f; g_look.vibrance = d2 ? 0.15f : 0.30f; g_look.sharpen = 0.30f;
		g_look.terrainSharpen = d2 ? 0.0f : -1.0f;
		g_look.saturation = d2 ? 1.04f : 1.08f; g_look.contrast = 1.06f;
	}
	if (sheen)
	{
		g_look.roughExp = 1.8f; g_look.specGain = 1.5f; g_look.coat = 0.9f; g_look.coatRough = 0.25f;
		g_look.ambient = 0.45f; g_look.ground = 0.40f; g_look.sky = 0.30f; g_look.ao = 2.0f;
		g_look.albSat = d2 ? 1.05f : 1.35f; g_look.albValue = 1.40f;
		g_look.team = d2 ? 1.05f : 1.35f; g_look.sun = 1.15f; g_look.fill = d2 ? 0.30f : 0.0f;
		g_look.teamFloor = 0.5f; g_look.specCap = 1.2f; g_look.coatSky = 0.5f; g_look.groundMirror = 0.4f;
		g_look.teamLum = d2 ? 0.28f : 0.6f; g_look.teamMode = d2 ? 1.0f : 0.0f;
		g_look.emissiveCap = 1.5f; g_look.spill = 0.2f;
	}
	if (d2)
	{
		g_look.mapTint = 0.80f; g_look.groundCalm = 1.0f; g_look.snowDeLilac = 1.0f; g_look.waterFresh = 0.40f;
	}
	auto f = [](const char* name, float& v) { if (const char* e = getenv(name)) v = (float)atof(e); };
	f("GENERALS_LOOK_TOE", g_look.toe); f("GENERALS_LOOK_VIBRANCE", g_look.vibrance); f("GENERALS_LOOK_SHARPEN", g_look.sharpen);
	f("GENERALS_LOOK_TERRAIN_SHARPEN", g_look.terrainSharpen);
	f("GENERALS_LOOK_SATURATION", g_look.saturation); f("GENERALS_LOOK_CONTRAST", g_look.contrast);
	f("GENERALS_LOOK_ROUGH", g_look.roughExp); f("GENERALS_LOOK_SPEC", g_look.specGain); f("GENERALS_LOOK_COAT", g_look.coat);
	f("GENERALS_LOOK_COAT_ROUGH", g_look.coatRough); f("GENERALS_LOOK_AMBIENT", g_look.ambient); f("GENERALS_LOOK_GROUND", g_look.ground);
	f("GENERALS_LOOK_SKY", g_look.sky); f("GENERALS_LOOK_ALB_SAT", g_look.albSat); f("GENERALS_LOOK_ALB_VALUE", g_look.albValue);
	f("GENERALS_LOOK_TEAM", g_look.team); f("GENERALS_LOOK_SUN", g_look.sun); f("GENERALS_LOOK_FILL", g_look.fill); f("GENERALS_LOOK_EVENT_EXPOSURE", g_look.eventExposure); f("GENERALS_LOOK_AO", g_look.ao); f("GENERALS_LOOK_VEIL", g_look.veil); f("GENERALS_LOOK_TEAM_FLOOR", g_look.teamFloor); f("GENERALS_LOOK_SPEC_CAP", g_look.specCap);
	f("GENERALS_LOOK_COAT_SKY", g_look.coatSky); f("GENERALS_LOOK_GROUND_MIRROR", g_look.groundMirror); f("GENERALS_LOOK_TEAM_LUM", g_look.teamLum); f("GENERALS_LOOK_TEAM_MODE", g_look.teamMode); f("GENERALS_LOOK_EMISSIVE_CAP", g_look.emissiveCap); f("GENERALS_LOOK_SPILL", g_look.spill);
	f("GENERALS_LOOK_MAP_TINT", g_look.mapTint); f("GENERALS_LOOK_GROUND_CALM", g_look.groundCalm);
	f("GENERALS_LOOK_SNOW_DELILAC", g_look.snowDeLilac); f("GENERALS_LOOK_WATER", g_look.waterFresh);
	// on as soon as anything differs from the look as it was
	const LookState ref;
	g_look.on = p != 'A' || g_look.toe != ref.toe || g_look.vibrance != ref.vibrance || g_look.sharpen != ref.sharpen || g_look.terrainSharpen != ref.terrainSharpen || g_look.saturation != ref.saturation
		|| g_look.contrast != ref.contrast || g_look.roughExp != ref.roughExp || g_look.specGain != ref.specGain || g_look.coat != ref.coat
		|| g_look.ambient != ref.ambient || g_look.ground != ref.ground || g_look.sky != ref.sky || g_look.albSat != ref.albSat
		|| g_look.albValue != ref.albValue || g_look.team != ref.team || g_look.sun != ref.sun || g_look.fill != ref.fill || g_look.eventExposure != ref.eventExposure || g_look.ao != ref.ao || g_look.veil != ref.veil || g_look.teamFloor != ref.teamFloor || g_look.specCap != ref.specCap
		|| g_look.coatSky != ref.coatSky || g_look.groundMirror != ref.groundMirror || g_look.teamLum != ref.teamLum || g_look.teamMode != ref.teamMode || g_look.emissiveCap != ref.emissiveCap || g_look.spill != ref.spill
		|| g_look.mapTint != ref.mapTint || g_look.groundCalm != ref.groundCalm || g_look.snowDeLilac != ref.snowDeLilac || g_look.waterFresh != ref.waterFresh;
	Log("look: preset %s%s - grade toe %.2f vibrance %.2f sharpen %.2f (terrain %.2f) saturation %.2f contrast %.2f; materials rough^%.2f spec x%.2f coat %.2f/%.2f, ambient %.2f ground %.2f sky %.2f, base colour sat %.2f value %.2f, team %.2f floor %.2f limit %.2f mode %.0f, sun %.2f, fill %.2f, occlusion ^%.2f, highlight cap %.2f, coat sky %.2f, mirrored ground %.2f, emissive cap %.2f, painted light at night %.2f; coherence mapTint %.2f groundCalm %.2f snowDeLilac %.2f water %.2f; effects' exposure dip x%.2f, smoke cover x%.2f",
		g_look.preset, g_look.on ? "" : " (off: the look as it was)", g_look.toe, g_look.vibrance, g_look.sharpen, g_look.terrainSharpen, g_look.saturation, g_look.contrast, g_look.roughExp, g_look.specGain,
		g_look.coat, g_look.coatRough, g_look.ambient, g_look.ground, g_look.sky, g_look.albSat, g_look.albValue, g_look.team, g_look.teamFloor, g_look.teamLum, g_look.teamMode, g_look.sun, g_look.fill, g_look.ao, g_look.specCap, g_look.coatSky, g_look.groundMirror, g_look.emissiveCap, g_look.spill, g_look.mapTint, g_look.groundCalm, g_look.snowDeLilac, g_look.waterFresh, g_look.eventExposure, g_look.veil);
}

#include "gfx_vk_timing.inl"
#include "gfx_vk_lamps.inl"
#include "gfx_vk_post.inl"
#include "gfx_vk_terrain.inl"
#include "gfx_vk_vfx.inl"

uint32_t g_frame = 0;
int g_frameDrawLog = 0;

std::vector<std::string> g_drawTrace;		// description of every draw of the sampled frame			// drawn, offscreen, pixel shader, vertex shader, stencil, ring full, other

// Screenshot of the finished frame (VkGfx_RequestScreenshot): the swapchain image is copied into a host buffer right before it is presented and written as a BMP.
std::string g_shotPath;
VkGfx_PngWriterFn g_pngWriter = nullptr;
VkBuffer g_shotBuf = VK_NULL_HANDLE;
Allocation g_shotAlloc;
VkDeviceSize g_shotSize = 0;

bool RecordShotCopy()
{
	const VkDeviceSize need = (VkDeviceSize)B.extent.width * B.extent.height * 4;
	if (g_shotSize < need)
	{
		if (g_shotBuf) { vkDestroyBuffer(B.device, g_shotBuf, nullptr); Free(g_shotAlloc); g_shotBuf = VK_NULL_HANDLE; }
		g_shotSize = 0;
		if (!CreateBuffer(need, VK_BUFFER_USAGE_TRANSFER_DST_BIT, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, g_shotBuf, g_shotAlloc))
			return false;
		g_shotSize = need;
	}
	VkImage img = B.swapImages[B.imageIndex];
	ImageBarrier(B.cmd, img, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_ASPECT_COLOR_BIT,
		VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_READ_BIT);
	VkBufferImageCopy bic{};
	bic.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
	bic.imageExtent = { B.extent.width, B.extent.height, 1 };
	vkCmdCopyImageToBuffer(B.cmd, img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, g_shotBuf, 1, &bic);
	ImageBarrier(B.cmd, img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_ASPECT_COLOR_BIT,
		VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_READ_BIT, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);
	return true;
}

static void EnsureParentDirForFile(const std::string& path)
{
	std::string p = path;
	for (char& c : p) if (c == '/') c = '\\';
	size_t slash = p.find_last_of('\\');
	if (slash == std::string::npos) return;
	std::string dir = p.substr(0, slash);
	size_t start = (dir.size() >= 3 && dir[1] == ':' && dir[2] == '\\') ? 3 : 0;
	for (size_t i = start; i < dir.size(); ++i)
	{
		if (dir[i] == '\\')
		{
			dir[i] = '\0';
			CreateDirectoryA(dir.c_str(), nullptr);
			dir[i] = '\\';
		}
	}
	CreateDirectoryA(dir.c_str(), nullptr);
}

static bool EndsWithPng(const std::string& path)
{
	return path.size() >= 4 && _stricmp(path.c_str() + path.size() - 4, ".png") == 0;
}

void WriteShotFile()
{
	const uint32_t w = B.extent.width, h = B.extent.height;
	const bool bgr = B.swapFormat == VK_FORMAT_B8G8R8A8_UNORM || B.swapFormat == VK_FORMAT_B8G8R8A8_SRGB;
	EnsureParentDirForFile(g_shotPath);
	if (g_pngWriter && EndsWithPng(g_shotPath))
	{
		std::vector<uint8_t> rgb((size_t)w * h * 3);
		const uint8_t* src = (const uint8_t*)g_shotAlloc.mapped;
		for (uint32_t y = 0; y < h; ++y)
		{
			const uint8_t* srow = src + (size_t)y * w * 4;
			uint8_t* drow = rgb.data() + (size_t)y * w * 3;
			for (uint32_t x = 0; x < w; ++x)
			{
				drow[x * 3 + 0] = srow[x * 4 + (bgr ? 2 : 0)];
				drow[x * 3 + 1] = srow[x * 4 + 1];
				drow[x * 3 + 2] = srow[x * 4 + (bgr ? 0 : 2)];
			}
		}
		if (g_pngWriter(g_shotPath.c_str(), (int)w, (int)h, rgb.data()))
			Log("screenshot written (PNG): %s", g_shotPath.c_str());
		else
			Log("screenshot write FAILED (PNG): %s", g_shotPath.c_str());
		g_shotPath.clear();
		return;
	}
	FILE* f = fopen(g_shotPath.c_str(), "wb");
	if (f)
	{
		uint8_t head[54] = { 'B', 'M' };
		const uint32_t bytes = w * h * 4, off = 54, hdr = 40;
		const uint32_t total = off + bytes; const int32_t nh = -(int32_t)h; const uint16_t planes = 1, bits = 32;
		memcpy(head + 2, &total, 4); memcpy(head + 10, &off, 4); memcpy(head + 14, &hdr, 4); memcpy(head + 18, &w, 4); memcpy(head + 22, &nh, 4);
		memcpy(head + 26, &planes, 2); memcpy(head + 28, &bits, 2);
		fwrite(head, 1, 54, f);
		std::vector<uint8_t> row(w * 4);
		const uint8_t* src = (const uint8_t*)g_shotAlloc.mapped;
		for (uint32_t y = 0; y < h; ++y)
		{
			memcpy(row.data(), src + (size_t)y * w * 4, w * 4);
			for (uint32_t x = 0; x < w; ++x) { if (!bgr) std::swap(row[x * 4], row[x * 4 + 2]); row[x * 4 + 3] = 255; }
			fwrite(row.data(), 1, row.size(), f);
		}
		fclose(f);
		Log("screenshot written: %s", g_shotPath.c_str());
	}
	g_shotPath.clear();
}

// ---- frame stream (benchmark films, ZH_BENCH_FILM_VIDEO) -------------------------------------------------------------------------
// A frame asked for with VkGfx_StreamFrame() is copied into a host buffer of its frame slot while the frame is recorded; nobody waits for it.
// When the renderer waits for that slot anyway (two frames later, before the slot is used again) the pixels are copied into a CPU buffer and
// a worker thread writes them into the stdin of an encoder process (ffmpeg) as an uncompressed AVI stream (BGRA, top-down). The encoder
// (by default the GPU's H.264 encoder) runs beside the game. Only the copy of the finished image is on the render thread.
struct FrameStream
{
	bool open = false, started = false, requested = false, failed = false;
	std::string path, ffmpeg, encoder;
	int frames = 0, written = 0;
	uint32_t w = 0, h = 0;
	bool swapRB = false;
	VkBuffer buf[2] = {};
	Allocation alloc[2];
	VkDeviceSize size = 0;
	bool pending[2] = {};
	HANDLE pipe = nullptr, process = nullptr;
	std::thread worker;
	std::mutex m;
	std::condition_variable cv;
	std::deque<std::vector<uint8_t>*> queue;
	std::vector<std::vector<uint8_t>*> pool;
	int buffers = 0;
	bool quit = false;
	double copyMs = 0.0, waitMs = 0.0;
} g_stream;

static void StreamWrite(const void* data, size_t bytes)
{
#ifdef _WIN32
	const uint8_t* p = (const uint8_t*)data;
	while (bytes > 0 && !g_stream.failed)
	{
		DWORD done = 0;
		const DWORD part = (DWORD)std::min<size_t>(bytes, 1u << 24);
		if (!WriteFile(g_stream.pipe, p, part, &done, nullptr) || done == 0) { g_stream.failed = true; Log("stream: the encoder stopped reading (%s)", g_stream.path.c_str()); return; }
		p += done; bytes -= done;
	}
#else
	// Linux port: the encoder process is started through the Win32 process API; not wired up here.
	(void)data; (void)bytes;
	g_stream.failed = true;
#endif
}

static void StreamWorker()
{
	for (;;)
	{
		std::vector<uint8_t>* f = nullptr;
		{
			std::unique_lock<std::mutex> lock(g_stream.m);
			g_stream.cv.wait(lock, [] { return g_stream.quit || !g_stream.queue.empty(); });
			if (g_stream.queue.empty()) return;
			f = g_stream.queue.front(); g_stream.queue.pop_front();
		}
		if (g_stream.swapRB)
			for (size_t i = 0; i + 3 < f->size(); i += 4) std::swap((*f)[i], (*f)[i + 2]);
		const uint32_t bytes = (uint32_t)f->size();
		uint8_t head[8] = { '0', '0', 'd', 'b' };
		memcpy(head + 4, &bytes, 4);
		StreamWrite(head, 8);
		StreamWrite(f->data(), f->size());
		{
			std::lock_guard<std::mutex> lock(g_stream.m);
			g_stream.pool.push_back(f);
			++g_stream.written;
		}
		g_stream.cv.notify_all();
	}
}

// the encoder process and the AVI header, at the first frame (the size of the image is known then)
static bool StreamStart()
{
#ifdef _WIN32
	g_stream.w = B.extent.width; g_stream.h = B.extent.height;
	g_stream.swapRB = !(B.swapFormat == VK_FORMAT_B8G8R8A8_UNORM || B.swapFormat == VK_FORMAT_B8G8R8A8_SRGB);
	EnsureParentDirForFile(g_stream.path);
	SECURITY_ATTRIBUTES sa{ sizeof(sa), nullptr, TRUE };
	HANDLE readEnd = nullptr, writeEnd = nullptr;
	if (!CreatePipe(&readEnd, &writeEnd, &sa, 64u << 20)) return false;
	SetHandleInformation(writeEnd, HANDLE_FLAG_INHERIT, 0);
	std::string cmd = "\"" + g_stream.ffmpeg + "\" -hide_banner -loglevel error -y -f avi -i - " + g_stream.encoder + " \"" + g_stream.path + "\"";
	STARTUPINFOA si{ sizeof(si) };
	si.dwFlags = STARTF_USESTDHANDLES; si.hStdInput = readEnd; si.hStdOutput = GetStdHandle(STD_OUTPUT_HANDLE); si.hStdError = GetStdHandle(STD_ERROR_HANDLE);
	PROCESS_INFORMATION pi{};
	std::vector<char> line(cmd.begin(), cmd.end()); line.push_back(0);
	const BOOL ok = CreateProcessA(nullptr, line.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW | BELOW_NORMAL_PRIORITY_CLASS, nullptr, nullptr, &si, &pi);
	CloseHandle(readEnd);
	if (!ok) { CloseHandle(writeEnd); Log("stream: could not start the encoder: %s", cmd.c_str()); return false; }
	CloseHandle(pi.hThread);
	g_stream.pipe = writeEnd; g_stream.process = pi.hProcess;
	Log("stream: %ux%u, %d frames -> %s", g_stream.w, g_stream.h, g_stream.frames, cmd.c_str());

	// RIFF AVI header: one video stream, uncompressed 32 bit DIB, negative height = top-down rows
	const uint32_t W = g_stream.w, H = g_stream.h, N = (uint32_t)std::max(g_stream.frames, 1), frame = W * H * 4;
	std::vector<uint8_t> h;
	auto u32 = [&](uint32_t v) { for (int i = 0; i < 4; ++i) h.push_back((uint8_t)(v >> (8 * i))); };
	auto u16 = [&](uint16_t v) { h.push_back((uint8_t)v); h.push_back((uint8_t)(v >> 8)); };
	auto tag = [&](const char* t) { h.insert(h.end(), t, t + 4); };
	const uint32_t avihLen = 56, strhLen = 56, strfLen = 40;
	const uint32_t strlLen = 4 + 8 + strhLen + 8 + strfLen, hdrlLen = 4 + 8 + avihLen + 8 + strlLen;
	const uint64_t moviLen64 = 4 + (uint64_t)N * (8 + frame);
	const uint32_t moviLen = (uint32_t)std::min<uint64_t>(moviLen64, 0xFFFFFF00u);
	tag("RIFF"); u32((uint32_t)std::min<uint64_t>(4 + 8 + hdrlLen + 8 + moviLen64, 0xFFFFFF00u)); tag("AVI ");
	tag("LIST"); u32(hdrlLen); tag("hdrl");
	tag("avih"); u32(avihLen); u32(1000000 / 30); u32(frame * 30); u32(0); u32(0x10); u32(N); u32(0); u32(1); u32(frame); u32(W); u32(H); u32(0); u32(0); u32(0); u32(0);
	tag("LIST"); u32(strlLen); tag("strl");
	tag("strh"); u32(strhLen); tag("vids"); tag("DIB "); u32(0); u16(0); u16(0); u32(0); u32(1); u32(30); u32(0); u32(N); u32(frame); u32(0xFFFFFFFFu); u32(0);
	u16(0); u16(0); u16((uint16_t)W); u16((uint16_t)H);
	tag("strf"); u32(strfLen); u32(40); u32(W); u32((uint32_t)-(int32_t)H); u16(1); u16(32); u32(0); u32(frame); u32(0); u32(0); u32(0); u32(0);
	tag("LIST"); u32(moviLen); tag("movi");
	StreamWrite(h.data(), h.size());
	g_stream.worker = std::thread(StreamWorker);
	g_stream.started = true;
	return !g_stream.failed;
#else
	// Linux port: the benchmark film stream is Windows-only so far (CreatePipe/CreateProcessA).
	Log("stream: the encoded film stream is not implemented on Linux yet (%s)", g_stream.path.c_str());
	return false;
#endif
}

// in the frame: the finished image of this slot into its host buffer
static void StreamRecord()
{
	if (!g_stream.open || !g_stream.requested || g_stream.failed)
		return;
	g_stream.requested = false;
	if (!g_stream.started && !StreamStart()) { g_stream.failed = true; return; }
	if (B.extent.width != g_stream.w || B.extent.height != g_stream.h) return;		// the stream keeps the size it started with
	const VkDeviceSize need = (VkDeviceSize)g_stream.w * g_stream.h * 4;
	if (g_stream.size < need)
	{
		for (int i = 0; i < 2; ++i)
		{
			if (g_stream.buf[i]) { vkDestroyBuffer(B.device, g_stream.buf[i], nullptr); Free(g_stream.alloc[i]); g_stream.buf[i] = VK_NULL_HANDLE; }
			if (!CreateBuffer(need, VK_BUFFER_USAGE_TRANSFER_DST_BIT, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT, g_stream.buf[i], g_stream.alloc[i])
				&& !CreateBuffer(need, VK_BUFFER_USAGE_TRANSFER_DST_BIT, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, g_stream.buf[i], g_stream.alloc[i]))
			{ g_stream.failed = true; return; }
		}
		g_stream.size = need;
	}
	VkImage img = B.swapImages[B.imageIndex];
	ImageBarrier(B.cmd, img, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_ASPECT_COLOR_BIT,
		VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_READ_BIT);
	VkBufferImageCopy bic{};
	bic.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
	bic.imageExtent = { g_stream.w, g_stream.h, 1 };
	vkCmdCopyImageToBuffer(B.cmd, img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, g_stream.buf[B.slot], 1, &bic);
	ImageBarrier(B.cmd, img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_ASPECT_COLOR_BIT,
		VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_READ_BIT, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);
	g_stream.pending[B.slot] = true;
}

// after the fence of a slot: its image goes to the writer thread (at most 6 frames wait there; beyond that the render thread waits)
static void StreamCollect(int slot)
{
	if (!g_stream.pending[slot])
		return;
	g_stream.pending[slot] = false;
	if (g_stream.failed)
		return;
	LARGE_INTEGER t0, t1, t2, fq; QueryPerformanceCounter(&t0); QueryPerformanceFrequency(&fq);
	std::vector<uint8_t>* f = nullptr;
	{
		std::unique_lock<std::mutex> lock(g_stream.m);
		if (g_stream.pool.empty() && g_stream.buffers >= 6)
			g_stream.cv.wait(lock, [] { return !g_stream.pool.empty() || g_stream.failed; });
		if (!g_stream.pool.empty()) { f = g_stream.pool.back(); g_stream.pool.pop_back(); }
		else { f = new std::vector<uint8_t>(); ++g_stream.buffers; }
	}
	QueryPerformanceCounter(&t1);
	f->resize((size_t)g_stream.size);
	memcpy(f->data(), g_stream.alloc[slot].mapped, (size_t)g_stream.size);
	QueryPerformanceCounter(&t2);
	g_stream.waitMs += (double)(t1.QuadPart - t0.QuadPart) * 1000.0 / (double)fq.QuadPart;
	g_stream.copyMs += (double)(t2.QuadPart - t1.QuadPart) * 1000.0 / (double)fq.QuadPart;
	{
		std::lock_guard<std::mutex> lock(g_stream.m);
		g_stream.queue.push_back(f);
	}
	g_stream.cv.notify_all();
}

static bool StreamOpenImpl(const char* path, int frames)
{
	if (!B.device || !path || !*path || g_stream.open)
		return false;
	g_stream.started = g_stream.requested = g_stream.failed = g_stream.quit = false;
	g_stream.written = 0; g_stream.buffers = 0; g_stream.copyMs = g_stream.waitMs = 0.0;
	g_stream.pending[0] = g_stream.pending[1] = false;
	g_stream.open = true; g_stream.path = path; g_stream.frames = frames;
	const char* ff = getenv("ZH_BENCH_FFMPEG");
	g_stream.ffmpeg = ff ? ff : "ffmpeg.exe";
	const char* enc = getenv("ZH_BENCH_FILM_ENCODER");
	g_stream.encoder = enc ? enc : "-c:v h264_nvenc -preset p5 -rc vbr -cq 16 -b:v 0 -pix_fmt yuv420p";
	return true;
}

static void StreamFrameImpl() { if (g_stream.open) g_stream.requested = true; }

static void StreamCloseImpl()
{
	if (!g_stream.open)
		return;
	if (B.device) vkDeviceWaitIdle(B.device);
	StreamCollect(0); StreamCollect(1);
#ifdef _WIN32
	if (g_stream.started)
	{
		{ std::lock_guard<std::mutex> lock(g_stream.m); g_stream.quit = true; }
		g_stream.cv.notify_all();
		if (g_stream.worker.joinable()) g_stream.worker.join();
		CloseHandle(g_stream.pipe);
		const DWORD r = WaitForSingleObject(g_stream.process, 300000);
		DWORD code = 0; GetExitCodeProcess(g_stream.process, &code);
		CloseHandle(g_stream.process);
		Log("stream: %d frames written to %s (encoder %s, exit %u); render thread: %.1f ms per frame copying, %.1f ms waiting for the writer",
			g_stream.written, g_stream.path.c_str(), r == WAIT_OBJECT_0 ? "done" : "still running", (unsigned)code,
			g_stream.written ? g_stream.copyMs / g_stream.written : 0.0, g_stream.written ? g_stream.waitMs / g_stream.written : 0.0);
	}
#endif
	for (auto* f : g_stream.pool) delete f;
	for (auto* f : g_stream.queue) delete f;
	for (int i = 0; i < 2; ++i) if (g_stream.buf[i]) { vkDestroyBuffer(B.device, g_stream.buf[i], nullptr); Free(g_stream.alloc[i]); }
	g_stream.pool.clear(); g_stream.queue.clear();
	g_stream.open = false; g_stream.started = false;
	for (int i = 0; i < 2; ++i) g_stream.buf[i] = VK_NULL_HANDLE;
	g_stream.size = 0;
}

// ---- GPU copies of static vertex and index buffers -----------------------------------------------------------------------
// Static buffers (models, terrain) are copied to the GPU once and drawn from there. Dynamic ones, and static ones that change every frame,
// still go through the ring buffer. A changed buffer gets a new copy; the old one is freed when the GPU is done with it.
struct GpuBuf { VkBuffer buf = VK_NULL_HANDLE; Allocation alloc; };

void ReleaseGpuBuf(void* p)
{
	GpuBuf* g = (GpuBuf*)p;
	if (!g) return;
	if (B.ready && g->buf) B.retiredBuffers.push_back({ g->buf, g->alloc });		// not deferredBuffers: a mid-frame upload flush would free it under the recorded frame
	RtOnBufferReleased(g);
	delete g;
}

template <class Buf> GpuBuf* CachedGpuBuffer(Buf* b, VkBufferUsageFlags usage)
{
	if (!b || !B.ready || b->m_gpuDynamic || (b->m_usage & GFX_USAGE_DYNAMIC) || b->m_data.empty())
		return nullptr;
	if (b->m_gpu && b->m_gpuVersion == b->m_version)
		return (GpuBuf*)b->m_gpu;
	if (b->m_gpu)
	{
		const bool again = g_frame - b->m_gpuFrame <= 2;		// changed again right after the last copy: this buffer is really dynamic
		ReleaseGpuBuf(b->m_gpu);
		b->m_gpu = nullptr;
		if (again) { b->m_gpuDynamic = true; return nullptr; }
	}
	GpuBuf* g = new GpuBuf();
	const VkDeviceSize size = std::max<size_t>(b->m_data.size(), 16);
	bool ok = CreateBuffer(size, usage, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT | VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, g->buf, g->alloc);
	if (!ok)
		ok = CreateBuffer(size, usage, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, g->buf, g->alloc);
	if (!ok)
	{
		delete g;
		b->m_gpuDynamic = true;
		return nullptr;
	}
	memcpy(g->alloc.mapped, b->m_data.data(), b->m_data.size());
	b->m_gpu = g; b->m_gpuVersion = b->m_version; b->m_gpuFrame = g_frame;
	return g;
}

uint32_t g_drawsLast = 0;
VkDeviceSize g_ringPeak = 0;
float g_scorchRelief = 0.0f;		// VkGfx_ScorchRelief: the draws that follow are scorch marks with a height map in stage 1

// A frame needed more vertex/index/uniform space than the ring buffer holds (mods with very detailed models): draws were dropped.
// Called between two frames; waits for the GPU and makes the ring twice as large (up to kRingMaxPerFrame per frame).
void GrowRing()
{
	vkDeviceWaitIdle(B.device);
	const VkDeviceSize usage = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT;
	const VkMemoryPropertyFlags props = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
	VkBuffer nb = VK_NULL_HANDLE; Allocation na{};
	const VkDeviceSize bigger = B.ringPerFrame * 2;
	if (!CreateBuffer(2 * bigger, (VkBufferUsageFlags)usage, props, nb, na))
	{
		B.ringPerFrame = kRingMaxPerFrame;		// stop trying
		return;
	}
	vkDestroyBuffer(B.device, B.ring, nullptr);
	Free(B.ringAlloc);
	B.ring = nb; B.ringAlloc = na;
	B.ringPerFrame = bigger; B.ringSize = 2 * bigger;
	Log("ring buffer grown to %u MB per frame", (unsigned)(bigger >> 20));
}

void PresentFrame()
{
	if (!B.ready)
		return;
	struct RestoreTarget { GpuTexture* t; ~RestoreTarget() { B.curTarget = t; } } restoreTarget{ B.curTarget };
	B.curTarget = nullptr;
	++g_frame;
	g_ringPeak = std::max<VkDeviceSize>(g_ringPeak, B.ringCursor - B.ringBase);
	g_frameDrawLog = 0;
	if (!g_drawTrace.empty())
	{
		const size_t from = 0;
		Log("last %u of %u draws of frame %u:", (unsigned)(g_drawTrace.size() - from), (unsigned)g_drawTrace.size(), g_frame);
		for (size_t i = from; i < g_drawTrace.size(); ++i)
			Log("  %s", g_drawTrace[i].c_str());
		g_drawTrace.clear();
	}
	{
		static DWORD lastTick = 0;
		const DWORD now = GetTickCount();
		if (now - lastTick > 2000)
		{
			lastTick = now;
			Log("uploads so far: %llu textures, %.1f MB (frame %u)", (unsigned long long)g_uploads, g_uploadBytes / 1048576.0, g_frame);
		}
	}
	if (g_frame % 4000 == 0)
		Log("frame %u: ring %u MB of %u, drawn %u, skipped: offscreen %u, pixel shader %u, vertex shader %u, stencil %u, ring full %u | calls: DrawPrimitive %u DrawIndexed %u UP %u IndexedUP %u | no vb %u no ib %u, no vertices %u, no rendering %u", g_frame, (unsigned)((B.ringCursor - B.ringBase) >> 20), (unsigned)(B.ringPerFrame >> 20), g_cnt[0], g_cnt[1], g_cnt[2], g_cnt[3], g_cnt[4], g_cnt[5], g_cnt[6], g_cnt[7], g_cnt[10], g_cnt[11], g_cnt[8], g_cnt[9], g_cnt[12], g_cnt[13]);
	g_drawsLast = g_cnt[14];
	memset(g_cnt, 0, sizeof(g_cnt));
	const bool ready = (B.postOn && B.stage == 0 && B.hdr) ? RunPostProcess() : EnsureRendering();
	if (!ready)
	{
		// minimised or the swapchain could not be made: just drop the frame's recorded work (uploads still have to happen)
		EndPass();
		FlushUploadsSync();
		B.colorLoaded = false; B.depthLoaded = false; B.semaphoreUsed = false; B.stage = 1; B.scene3D = false;
		vkEndCommandBuffer(B.cmd);
		vkResetCommandBuffer(B.cmd, 0);
		BeginCommandBuffer();
		B.ringCursor = B.ringBase;
		return;
	}
	EndPass();
	const bool shot = !g_shotPath.empty() && RecordShotCopy();
	StreamRecord();		// ZH_BENCH_FILM_VIDEO: read back without waiting (StreamCollect)
	if (!B.offscreen)
	{
		ImageBarrier(B.cmd, B.swapImages[B.imageIndex], VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, VK_IMAGE_ASPECT_COLOR_BIT,
			VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT, 0);
	}
	PassMark("interface, end of frame");		// GENERALS_GPU_TIMING (gfx_vk_timing.inl)
	TerrTimingFrameEnd();		// GENERALS_GPU_TIMING (gfx_vk_terrain.inl)
	VKCHECK(vkEndCommandBuffer(B.cmd));
	B.cmdOpen = false;

	VkPipelineStageFlags wait = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
	const bool hasUploads = B.uploadOpen;
	if (hasUploads)
	{
		VKCHECK(vkEndCommandBuffer(B.uploadCmd));
		B.uploadOpen = false;
	}
	// GENERALS_RT: the frame's acceleration structures are built by a command buffer that runs between the uploads and the frame
	const VkCommandBuffer rtCmd = RtBuild();
	VkCommandBuffer submitted[3];
	uint32_t nSubmit = 0;
	if (hasUploads) submitted[nSubmit++] = B.uploadCmd;
	if (rtCmd) submitted[nSubmit++] = rtCmd;
	submitted[nSubmit++] = B.cmd;
	VkSubmitInfo si{ VK_STRUCTURE_TYPE_SUBMIT_INFO };
	si.waitSemaphoreCount = (!B.offscreen && B.acquired && !B.semaphoreUsed) ? 1 : 0; si.pWaitSemaphores = &B.imageAvailable; si.pWaitDstStageMask = &wait;
	si.commandBufferCount = nSubmit; si.pCommandBuffers = submitted;
	si.signalSemaphoreCount = B.offscreen ? 0 : 1; si.pSignalSemaphores = B.offscreen ? nullptr : &B.renderDone[B.imageIndex];
	VKCHECK(vkQueueSubmit(B.queue, 1, &si, B.frameFence));
	VkResult pr = VK_SUCCESS;
	if (!B.offscreen)
	{
		VkPresentInfoKHR pi{ VK_STRUCTURE_TYPE_PRESENT_INFO_KHR };
		pi.waitSemaphoreCount = 1; pi.pWaitSemaphores = &B.renderDone[B.imageIndex]; pi.swapchainCount = 1; pi.pSwapchains = &B.swapchain; pi.pImageIndices = &B.imageIndex;
		pr = vkQueuePresentKHR(B.queue, &pi);
	}
	B.acquired = false; B.colorLoaded = false; B.depthLoaded = false; B.semaphoreUsed = false; B.stage = 1; B.scene3D = false;

	if (shot)
	{
		// a screenshot is read back right away: wait for this frame (the fence stays signalled and is waited for again below)
		vkWaitForFences(B.device, 1, &B.frameFence, VK_TRUE, UINT64_MAX);
		WriteShotFile();
	}
	B.slots[B.slot].inFlight = true;
	B.slots[B.slot].defTex.swap(B.deferredTextures);			// what was retired during this frame is freed when the frame has finished
	B.slots[B.slot].defBuf.swap(B.deferredBuffers);
	B.slots[B.slot].defBuf.insert(B.slots[B.slot].defBuf.end(), B.retiredBuffers.begin(), B.retiredBuffers.end());
	B.retiredBuffers.clear();

	// next frame: the other slot. Only its own previous frame has to be finished (the GPU may still be busy with the frame just submitted).
	const int next = 1 - B.slot;
	{
		LARGE_INTEGER t0q; QueryPerformanceCounter(&t0q);
		if (B.slots[next].inFlight)
		{
			vkWaitForFences(B.device, 1, &B.slots[next].fence, VK_TRUE, UINT64_MAX);
			vkResetFences(B.device, 1, &B.slots[next].fence);
			B.slots[next].inFlight = false;
			StreamCollect(next);
		}
		// timing: how long the CPU waits for the GPU, against the whole frame
		static LARGE_INTEGER freq = []{ LARGE_INTEGER f; QueryPerformanceFrequency(&f); return f; }();
		static double waitMs = 0.0, totalMs = 0.0; static int frames = 0; static LARGE_INTEGER lastEnd = {};
		LARGE_INTEGER t1q; QueryPerformanceCounter(&t1q);
		waitMs += (double)(t1q.QuadPart - t0q.QuadPart) * 1000.0 / (double)freq.QuadPart;
		if (lastEnd.QuadPart) totalMs += (double)(t1q.QuadPart - lastEnd.QuadPart) * 1000.0 / (double)freq.QuadPart;
		lastEnd = t1q;
		if (++frames == 600)
		{
			Log("timing: %.2f ms per frame, of which the CPU waits %.2f ms for the GPU (%d draws last frame, ring peak %u MB of %u)", totalMs / 599.0, waitMs / 600.0, (int)g_drawsLast, (unsigned)(g_ringPeak >> 20), (unsigned)(B.ringPerFrame >> 20));
			g_ringPeak = 0;
			waitMs = totalMs = 0.0; frames = 0; lastEnd.QuadPart = 0;
		}
	}
	for (auto& d : B.slots[next].defBuf) { vkDestroyBuffer(B.device, d.first, nullptr); Free(d.second); }
	B.slots[next].defBuf.clear();
	for (GpuTexture* g : B.slots[next].defTex) DestroyGpuTexture(g);
	B.slots[next].defTex.clear();
	RtSlotBegin(next);		// GENERALS_RT: that slot's per frame structures go, a new frame of instances begins
	B.pendingStaging = 0;
	B.slot = next;
	B.cmd = B.slots[next].cmd; B.uploadCmd = B.slots[next].uploadCmd; B.frameFence = B.slots[next].fence; B.imageAvailable = B.slots[next].imageAvailable;
	if (B.ringOverflow && B.ringPerFrame < kRingMaxPerFrame)
		GrowRing();
	B.ringOverflow = false;
	B.ringBase = (VkDeviceSize)next * B.ringPerFrame; B.ringLimit = B.ringBase + B.ringPerFrame; B.ringCursor = B.ringBase;
	vkResetCommandBuffer(B.cmd, 0);
	BeginCommandBuffer();
	TerrTimingFrameBegin();
	PassFrameBegin();
	if (pr == VK_ERROR_OUT_OF_DATE_KHR || pr == VK_SUBOPTIMAL_KHR)
		DestroySwapchain();
}

// Copies a rectangle of the current frame's colour image into a CPU surface (4 byte formats only). Ends the pass, runs the work recorded so far and
// waits for it, like a Direct3D 8 read of the render target would; rendering then resumes on top of the existing content.
bool ReadBackBuffer(NullSurface* dst, RECT r)
{
	if (!B.ready || !dst || BytesPerPixel(dst->m_format) != 4)
		return false;
	struct RestoreTarget { GpuTexture* t; ~RestoreTarget() { B.curTarget = t; } } restoreTarget{ B.curTarget };
	B.curTarget = nullptr;
	if (!EnsureRendering())
		return false;
	r.left = std::max<LONG>(r.left, 0); r.top = std::max<LONG>(r.top, 0);
	r.right = std::min<LONG>(r.right, (LONG)std::min<UINT>(B.extent.width, dst->m_width));
	r.bottom = std::min<LONG>(r.bottom, (LONG)std::min<UINT>(B.extent.height, dst->m_height));
	const uint32_t w = (uint32_t)std::max<LONG>(r.right - r.left, 0), h = (uint32_t)std::max<LONG>(r.bottom - r.top, 0);
	if (w == 0 || h == 0)
		return false;
	const VkDeviceSize need = (VkDeviceSize)w * h * 4;
	if (B.readSize < need)
	{
		if (B.readBuf) { vkDestroyBuffer(B.device, B.readBuf, nullptr); Free(B.readAlloc); B.readBuf = VK_NULL_HANDLE; }
		B.readSize = 0;
		if (!CreateBuffer(need, VK_BUFFER_USAGE_TRANSFER_DST_BIT, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, B.readBuf, B.readAlloc))
			return false;
		B.readSize = need;
	}
	const bool fromHdr = B.postOn && B.stage == 0 && B.hdr;
	EndPass();
	VkImage img = fromHdr ? B.ldr->image : B.swapImages[B.imageIndex];
	if (fromHdr)
	{
		// the HDR scene is converted to the swapchain format first
		ImageBarrier(B.cmd, B.hdr->image, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_ASPECT_COLOR_BIT,
			VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_READ_BIT);
		ImageBarrier(B.cmd, B.ldr->image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_ASPECT_COLOR_BIT,
			VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_2_TRANSFER_BIT, 0, VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT);
		VkImageBlit bl{};
		bl.srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }; bl.dstSubresource = bl.srcSubresource;
		bl.srcOffsets[1] = { (int32_t)B.extent.width, (int32_t)B.extent.height, 1 }; bl.dstOffsets[1] = bl.srcOffsets[1];
		vkCmdBlitImage(B.cmd, B.hdr->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, B.ldr->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &bl, VK_FILTER_NEAREST);
		ImageBarrier(B.cmd, B.hdr->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_ASPECT_COLOR_BIT,
			VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_READ_BIT, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);
		ImageBarrier(B.cmd, B.ldr->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_ASPECT_COLOR_BIT,
			VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_READ_BIT);
	}
	else
		ImageBarrier(B.cmd, img, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_ASPECT_COLOR_BIT,
			VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_READ_BIT);
	VkBufferImageCopy bic{};
	bic.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
	bic.imageOffset = { (int32_t)r.left, (int32_t)r.top, 0 }; bic.imageExtent = { w, h, 1 };
	vkCmdCopyImageToBuffer(B.cmd, img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, B.readBuf, 1, &bic);
	if (!fromHdr)
		ImageBarrier(B.cmd, img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_ASPECT_COLOR_BIT,
			VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_READ_BIT, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);
	VKCHECK(vkEndCommandBuffer(B.cmd));
	B.cmdOpen = false;

	VkPipelineStageFlags wait = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
	const bool hasUploads = B.uploadOpen;
	if (hasUploads)
	{
		VKCHECK(vkEndCommandBuffer(B.uploadCmd));
		B.uploadOpen = false;
	}
	const VkCommandBuffer rtCmd = RtBuild();		// GENERALS_RT: what was drawn so far traces against a TLAS of what was drawn so far
	VkCommandBuffer submitted[3];
	uint32_t nSubmit = 0;
	if (hasUploads) submitted[nSubmit++] = B.uploadCmd;
	if (rtCmd) submitted[nSubmit++] = rtCmd;
	submitted[nSubmit++] = B.cmd;
	VkSubmitInfo si{ VK_STRUCTURE_TYPE_SUBMIT_INFO };
	const bool waits = !B.offscreen && B.acquired && !B.semaphoreUsed;
	si.waitSemaphoreCount = waits ? 1 : 0; si.pWaitSemaphores = &B.imageAvailable; si.pWaitDstStageMask = &wait;
	si.commandBufferCount = nSubmit; si.pCommandBuffers = submitted;
	VKCHECK(vkQueueSubmit(B.queue, 1, &si, B.frameFence));
	if (waits) B.semaphoreUsed = true;
	B.colorLoaded = true; B.depthLoaded = true;
	vkWaitForFences(B.device, 1, &B.frameFence, VK_TRUE, UINT64_MAX);
	vkResetFences(B.device, 1, &B.frameFence);
	vkResetCommandBuffer(B.cmd, 0);
	BeginCommandBuffer();
	FreeDeferredBuffers();

	const uint8_t* src = (const uint8_t*)B.readAlloc.mapped;
	for (uint32_t y = 0; y < h; ++y)
		memcpy(dst->m_data.data() + (size_t)(r.top + y - 0) * dst->m_pitch + (size_t)r.left * 4, src + (size_t)y * w * 4, (size_t)w * 4);
	return true;
}

// GPU side copy of the whole back buffer into a render target texture (used by the water shaders to refract the scene).
bool CopyBackBufferToTexture(GpuTexture* g)
{
	static const bool noBlit = getenv("GENERALS_NOBLIT") != nullptr;
	if (noBlit) return true;
	struct RestoreTarget { GpuTexture* t; ~RestoreTarget() { B.curTarget = t; } } restoreTarget{ B.curTarget };
	B.curTarget = nullptr;
	if (!EnsureRendering())
		return false;
	EndPass();
	const bool fromHdr = B.postOn && B.stage == 0 && B.hdr;
	VkImage src = fromHdr ? B.hdr->image : B.swapImages[B.imageIndex];
	ImageBarrier(B.cmd, src, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_ASPECT_COLOR_BIT,
		VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_READ_BIT);
	ImageBarrier(B.cmd, g->image, g->layout, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_ASPECT_COLOR_BIT,
		VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_2_TRANSFER_BIT, 0, VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT);
	if (fromHdr)
	{
		VkImageBlit bl{};
		bl.srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }; bl.dstSubresource = bl.srcSubresource;
		const int32_t cw = (int32_t)std::min(B.extent.width, g->width), ch = (int32_t)std::min(B.extent.height, g->height);
		bl.srcOffsets[1] = { cw, ch, 1 }; bl.dstOffsets[1] = { cw, ch, 1 };
		vkCmdBlitImage(B.cmd, src, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, g->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &bl, VK_FILTER_NEAREST);
	}
	else
	{
		VkImageCopy ic{};
		ic.srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }; ic.dstSubresource = ic.srcSubresource;
		ic.extent = { std::min(B.extent.width, g->width), std::min(B.extent.height, g->height), 1 };
		vkCmdCopyImage(B.cmd, src, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, g->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &ic);
	}
	ImageBarrier(B.cmd, g->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_ASPECT_COLOR_BIT,
		VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_READ_BIT);
	ImageBarrier(B.cmd, src, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_ASPECT_COLOR_BIT,
		VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_READ_BIT, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);
	g->layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL; g->loaded = true;
	return true;
}

// ---- the device -----------------------------------------------------------------------------------------------------------

class VkDevice8 : public NullDevice
{
public:
	VkDevice8(IDirect3D8* d3d, const D3DPRESENT_PARAMETERS& pp, HWND focus, UINT adapter, D3DDEVTYPE type, DWORD behavior)
		: NullDevice(d3d, pp, focus, adapter, type, behavior)
	{
		for (int i = 0; i < 512; ++i) { memset(m_matrix[i], 0, sizeof(m_matrix[i])); m_matrix[i][0] = m_matrix[i][5] = m_matrix[i][10] = m_matrix[i][15] = 1.0f; }
		// Direct3D 8 device defaults. NullDevice zeroes m_renderStates/m_stageStates, but the
		// W3D2 scene path relies on the defaults for the states it never sets (above all
		// D3DRS_ZENABLE: ShaderClass::Apply sets ZWRITEENABLE/ZFUNC/CULLMODE only). These match
		// the local D3D9 shim's initial state (ww3d_d3d9.h) so both Linux paths behave alike.
		m_renderStates[D3DRS_ZENABLE] = D3DZB_TRUE;
		m_renderStates[D3DRS_ZWRITEENABLE] = TRUE;
		m_renderStates[D3DRS_ZFUNC] = D3DCMP_LESSEQUAL;
		m_renderStates[D3DRS_ALPHABLENDENABLE] = FALSE;
		m_renderStates[D3DRS_SRCBLEND] = D3DBLEND_ONE;
		m_renderStates[D3DRS_DESTBLEND] = D3DBLEND_ZERO;
		m_renderStates[D3DRS_CULLMODE] = D3DCULL_CCW;
		m_renderStates[D3DRS_ALPHATESTENABLE] = FALSE;
		m_renderStates[D3DRS_ALPHAREF] = 0;
		m_renderStates[D3DRS_ALPHAFUNC] = D3DCMP_LESSEQUAL;
		m_renderStates[D3DRS_COLORWRITEENABLE] = 0xF;
		m_renderStates[D3DRS_LIGHTING] = TRUE;
		m_renderStates[D3DRS_COLORVERTEX] = TRUE;
		m_renderStates[D3DRS_DIFFUSEMATERIALSOURCE] = D3DMCS_MATERIAL;
		m_renderStates[D3DRS_AMBIENTMATERIALSOURCE] = D3DMCS_MATERIAL;
		m_renderStates[D3DRS_EMISSIVEMATERIALSOURCE] = D3DMCS_MATERIAL;
		m_renderStates[D3DRS_AMBIENT] = 0;
		m_renderStates[D3DRS_TEXTUREFACTOR] = 0xFFFFFFFFu;
		m_material.Diffuse = { 1.0f, 1.0f, 1.0f, 1.0f };
		for (DWORD s = 0; s < 8; ++s)
		{
			m_stageStates[s][D3DTSS_ADDRESSU] = D3DTADDRESS_WRAP;
			m_stageStates[s][D3DTSS_ADDRESSV] = D3DTADDRESS_WRAP;
			m_stageStates[s][D3DTSS_MAGFILTER] = D3DTEXF_LINEAR;
			m_stageStates[s][D3DTSS_MINFILTER] = D3DTEXF_LINEAR;
			m_stageStates[s][D3DTSS_MIPFILTER] = D3DTEXF_LINEAR;
		}
		g_sh.on = g_cfg.softShadows; B.postOn = g_cfg.postProcessing; g_postCfg.fxaa = g_cfg.fxaa;
		if (!g_cfg.bloom) g_postCfg.bloomIntensity = 0.0f;
		if (!g_cfg.ambientOcclusion) g_postCfg.aoStrength = 0.0f;
		{ const char* e = getenv("GENERALS_CLOUDS"); if (e && e[0] == '0') { g_cloud.clouds = false; g_cloud.shadows = false; } }
		{ const char* e = getenv("GENERALS_SOFT"); if (e) g_postCfg.softParticles = (float)atof(e); }
		{ const char* e = getenv("GENERALS_SHADOWS"); if (e && e[0] == '0') g_sh.on = false; }
		{ const char* e = getenv("GENERALS_POST"); if (e) B.postOn = e[0] != '0'; }
		{ const char* e = getenv("GENERALS_MSAA"); if (e) g_msaaWanted = atoi(e); }
		{ const char* e = getenv("GENERALS_TAA"); if (e) g_taaOn = e[0] != '0'; e = getenv("GENERALS_TAA_WEIGHT"); if (e) g_taaWeight = (float)atof(e); }
		{ const char* e = getenv("GENERALS_PBR"); if (e) g_pbr.on = e[0] != '0'; e = getenv("GENERALS_PBR_DEBUG"); if (e) g_pbr.debug = atoi(e); }
		{ const char* e = getenv("GENERALS_PBR_EXPOSURE"); if (e) g_pbr.exposure = (float)atof(e); e = getenv("GENERALS_PBR_EMISSIVE"); if (e) g_pbr.emissiveGain = (float)atof(e); }
		{ const char* e = getenv("GENERALS_BLOOM"); if (e) g_postCfg.bloomIntensity = (float)atof(e); e = getenv("GENERALS_FXAA"); if (e && e[0] == '0') g_postCfg.fxaa = false; e = getenv("GENERALS_AO"); if (e) g_postCfg.aoStrength = (float)atof(e); }
		HWND w = pp.hDeviceWindow ? pp.hDeviceWindow : focus;
		if (pp.BackBufferWidth && pp.BackBufferHeight)
			B.requestedExtent = { pp.BackBufferWidth, pp.BackBufferHeight };
		if (!B.ready)
		{
			if (LoadVulkan() && CreateInstanceAndDevice(w) && CreateSwapchain())
			{
				BeginCommandBuffer();
				B.ready = true;
				g_gpuBufferRelease = ReleaseGpuBuf;
				Log("native Vulkan backend ready");
			}
			else
				Log("native Vulkan backend could not start");
		}
	}

	// ---- transforms and bound objects
	STDMETHOD(SetTransform)(THIS_ D3DTRANSFORMSTATETYPE s, CONST D3DMATRIX* m) override { if ((UINT)s < 512) memcpy(m_matrix[s], m, 64); return D3D_OK; }
	STDMETHOD(GetTransform)(THIS_ D3DTRANSFORMSTATETYPE s, D3DMATRIX* m) override { if ((UINT)s < 512) memcpy(m, m_matrix[s], 64); return D3D_OK; }
	STDMETHOD(SetTexture)(THIS_ DWORD stage, IDirect3DBaseTexture8* tex) override
	{
		if (stage >= 8) return D3D_OK;
		if (tex) tex->AddRef();
		if (m_tex[stage]) m_tex[stage]->Release();
		m_tex[stage] = tex;
		return D3D_OK;
	}
	STDMETHOD(GetTexture)(THIS_ DWORD stage, IDirect3DBaseTexture8** pp) override { *pp = stage < 8 ? m_tex[stage] : nullptr; if (*pp) (*pp)->AddRef(); return D3D_OK; }
	STDMETHOD(SetStreamSource)(THIS_ UINT n, IDirect3DVertexBuffer8* vb, UINT stride) override
	{
		if (n != 0) return D3D_OK;
		if (vb) vb->AddRef();
		if (m_vb) m_vb->Release();
		m_vb = static_cast<NullVertexBuffer*>(vb); m_stride = stride;
		return D3D_OK;
	}
	STDMETHOD(SetIndices)(THIS_ IDirect3DIndexBuffer8* ib, UINT base) override
	{
		if (ib) ib->AddRef();
		if (m_ib) m_ib->Release();
		m_ib = static_cast<NullIndexBuffer*>(ib); m_baseVertex = base;
		return D3D_OK;
	}
	STDMETHOD(SetMaterial)(THIS_ CONST D3DMATERIAL8* m) override { m_material = *m; return D3D_OK; }
	STDMETHOD(GetMaterial)(THIS_ D3DMATERIAL8* m) override { *m = m_material; return D3D_OK; }
	STDMETHOD(SetLight)(THIS_ DWORD i, CONST D3DLIGHT8* l) override { if (i < 8) m_light[i] = *l; return D3D_OK; }
	STDMETHOD(GetLight)(THIS_ DWORD i, D3DLIGHT8* l) override { if (i < 8) *l = m_light[i]; return D3D_OK; }
	STDMETHOD(LightEnable)(THIS_ DWORD i, BOOL enable) override { if (i < 8) m_lightOn[i] = enable != 0; return D3D_OK; }
	STDMETHOD(GetLightEnable)(THIS_ DWORD i, BOOL* enable) override { *enable = i < 8 ? m_lightOn[i] : FALSE; return D3D_OK; }
	STDMETHOD(SetVertexShader)(THIS_ DWORD h) override { m_vertexShader = h; return D3D_OK; }
	STDMETHOD(GetVertexShader)(THIS_ DWORD* h) override { *h = m_vertexShader; return D3D_OK; }
	STDMETHOD(SetPixelShader)(THIS_ DWORD h) override { m_pixelShader = h; return D3D_OK; }
	STDMETHOD(GetPixelShader)(THIS_ DWORD* h) override { *h = m_pixelShader; return D3D_OK; }

	// The updated water shaders (ps_3_0) are the only pixel shaders this backend runs; they are recognised by their bytecode and
	// replaced by the GLSL port in Shaders/gfx_water.frag. The first one the engine creates is the river shader, the second the sea shader.
	int PixelShaderKind(DWORD h) const { auto it = m_psKind.find(h); return it == m_psKind.end() ? 0 : it->second; }
	STDMETHOD(CreatePixelShader)(THIS_ CONST DWORD* fn, DWORD* h) override
	{
		HRESULT hr = NullDevice::CreatePixelShader(fn, h);
		if (fn && *fn == 0xFFFF0300u)
		{
			uint64_t hash = 1469598103934665603ull;
			for (const DWORD* p = fn; *p != 0x0000FFFFu; )
			{
				hash = (hash ^ *p) * 1099511628211ull;
				p += ((*p & 0xFFFF) == 0xFFFE) ? 1 + ((*p >> 16) & 0x7FFF) : 1 + ((*p >> 24) & 0xF);
			}
			static std::map<uint64_t, int> known;
			auto it = known.find(hash);
			if (it == known.end())
				it = known.insert({ hash, (int)known.size() + 1 }).first;
			if (it->second <= 2)
				m_psKind[*h] = it->second;
			Log("ps_3_0 shader %08X recognised as updated water kind %d", (unsigned)*h, it->second);
		}
		return hr;
	}
	STDMETHOD(DeletePixelShader)(THIS_ DWORD h) override { m_psKind.erase(h); return D3D_OK; }
	STDMETHOD(SetPixelShaderConstant)(THIS_ DWORD reg, CONST void* data, DWORD count) override
	{
		if (data && reg < 32) memcpy(m_psConst[reg], data, std::min<size_t>(count, 32 - reg) * 16);
		return D3D_OK;
	}

	void SyncTarget()
	{
		B.curTarget = nullptr; B.targetUnsupported = false;
		if (!B.ready || OnBackBuffer())
			return;
		NullSurface* s = static_cast<NullSurface*>(m_target);
		NullTexture* tex = s ? (NullTexture*)s->m_texture : nullptr;
		if (tex && (s->m_usage & D3DUSAGE_RENDERTARGET))
		{
			GpuTexture* g = EnsureGpuTexture(tex);
			if (g && g->renderTarget) { B.curTarget = g; return; }
		}
		B.targetUnsupported = true;
	}
	STDMETHOD(SetRenderTarget)(THIS_ IDirect3DSurface8* rt, IDirect3DSurface8* z) override
	{
		HRESULT hr = NullDevice::SetRenderTarget(rt, z);
		SyncTarget();
		return hr;
	}

	// reading the back buffer (heat haze, shockwave) needs the GPU contents
	STDMETHOD(CopyRects)(THIS_ IDirect3DSurface8* src, CONST RECT* rects, UINT count, IDirect3DSurface8* dst, CONST POINT* points) override
	{
		if (src == static_cast<IDirect3DSurface8*>(m_back) && B.ready && dst)
		{
			NullSurface* d = static_cast<NullSurface*>(dst);
			NullTexture* dt = d->m_texture ? (NullTexture*)d->m_texture : nullptr;
			if (dt && (d->m_usage & D3DUSAGE_RENDERTARGET))
			{
				GpuTexture* g = EnsureGpuTexture(dt);
				if (g && g->renderTarget && CopyBackBufferToTexture(g))
					return D3D_OK;
			}
		}
		if (src == static_cast<IDirect3DSurface8*>(m_back) || src == m_target)
		{
			NullSurface* s = static_cast<NullSurface*>(src);
			if (s == m_back)
			{
				if (!rects || count == 0)
					ReadBackBuffer(s, RECT{ 0, 0, (LONG)s->m_width, (LONG)s->m_height });
				else
				{
					RECT all = rects[0];
					for (UINT i = 1; i < count; ++i)
					{
						all.left = std::min(all.left, rects[i].left); all.top = std::min(all.top, rects[i].top);
						all.right = std::max(all.right, rects[i].right); all.bottom = std::max(all.bottom, rects[i].bottom);
					}
					ReadBackBuffer(s, all);
				}
			}
		}
		return NullDevice::CopyRects(src, rects, count, dst, points);
	}

	// ---- frame
	STDMETHOD(BeginScene)(THIS) override { return D3D_OK; }
	STDMETHOD(EndScene)(THIS) override { return D3D_OK; }
	STDMETHOD(Present)(THIS_ CONST RECT*, CONST RECT*, HWND, CONST RGNDATA*) override { PresentFrame(); LogFrame(); return D3D_OK; }
	STDMETHOD(Reset)(THIS_ D3DPRESENT_PARAMETERS* pp) override
	{
		NullDevice::Reset(pp);
		if (pp && pp->BackBufferWidth && pp->BackBufferHeight)
			B.requestedExtent = { pp->BackBufferWidth, pp->BackBufferHeight };
		if (B.ready) { DestroySwapchain(); B.acquired = false; }
		return D3D_OK;
	}
	STDMETHOD(Clear)(THIS_ DWORD, CONST D3DRECT*, DWORD flags, D3DCOLOR color, float z, DWORD stencil) override
	{
		if (!B.ready || B.targetUnsupported || !EnsureRendering()) return D3D_OK;
		VkClearAttachment att[3];
		uint32_t n = 0;
		if (flags & 1)
		{
			att[n].aspectMask = VK_IMAGE_ASPECT_COLOR_BIT; att[n].colorAttachment = 0;
			att[n].clearValue.color = { { ((color >> 16) & 255) / 255.f, ((color >> 8) & 255) / 255.f, (color & 255) / 255.f, ((color >> 24) & 255) / 255.f } };
			++n;
		}
		if (flags & 2)
		{
			att[n].aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT; att[n].colorAttachment = 0; att[n].clearValue.depthStencil = { z, 0 };
			++n;
		}
		if (flags & 4)
		{
			att[n].aspectMask = VK_IMAGE_ASPECT_STENCIL_BIT; att[n].colorAttachment = 0; att[n].clearValue.depthStencil = { 0.0f, stencil };
			++n;
		}
		if (n)
		{
			VkClearRect cr{ { { 0, 0 }, B.passExtent }, 0, 1 };
			vkCmdClearAttachments(B.cmd, n, att, 1, &cr);
		}
		return D3D_OK;
	}

	// ---- drawing
	STDMETHOD(DrawPrimitive)(THIS_ D3DPRIMITIVETYPE type, UINT start, UINT count) override
	{
		++g_cnt[6];
		if (!m_vb) { ++g_cnt[8]; return D3D_OK; }
		const UINT verts = VertexCount(type, count);
		m_gVb = CachedGpuBuffer(m_vb, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT); m_gIb = nullptr; m_directStart = start;
		const HRESULT hr = Submit(type, count, m_vb->m_data.data() + (size_t)start * m_stride, verts, nullptr, 0, 0, 0);
		m_gVb = nullptr;
		return hr;
	}
	STDMETHOD(DrawIndexedPrimitive)(THIS_ D3DPRIMITIVETYPE type, UINT minIndex, UINT numVertices, UINT startIndex, UINT count) override
	{
		++g_cnt[7];
		if (!m_vb || !m_ib) { ++g_cnt[9]; return D3D_OK; }
		const bool wide = m_ib->m_format == D3DFMT_INDEX32;
		const UINT indices = IndexCount(type, count);
		const UINT firstVertex = m_baseVertex + minIndex;
		m_gVb = CachedGpuBuffer(m_vb, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT); m_gIb = m_gVb ? CachedGpuBuffer(m_ib, VK_BUFFER_USAGE_INDEX_BUFFER_BIT) : nullptr;
		if (!m_gIb) m_gVb = nullptr;
		m_directStart = startIndex;
		const HRESULT hr = Submit(type, count, m_vb->m_data.data() + (size_t)firstVertex * m_stride, numVertices,
			m_ib->m_data.data() + (size_t)startIndex * (wide ? 4 : 2), indices, wide, (int)minIndex);
		m_gVb = nullptr; m_gIb = nullptr;
		return hr;
	}
	STDMETHOD(DrawPrimitiveUP)(THIS_ D3DPRIMITIVETYPE type, UINT count, CONST void* data, UINT stride) override
	{
		++g_cnt[10];
		m_stride = stride;
		return SubmitUP(type, count, data, VertexCount(type, count), nullptr, 0, 0, stride);
	}
	STDMETHOD(DrawIndexedPrimitiveUP)(THIS_ D3DPRIMITIVETYPE type, UINT minIndex, UINT numVertices, UINT count, CONST void* indices, D3DFORMAT fmt, CONST void* data, UINT stride) override
	{
		++g_cnt[11];
		const bool wide = fmt == D3DFMT_INDEX32;
		return SubmitUP(type, count, (const char*)data + (size_t)minIndex * stride, numVertices, indices, IndexCount(type, count), wide ? 1 : 0, stride, (int)minIndex);
	}

private:
	static UINT VertexCount(D3DPRIMITIVETYPE t, UINT c)
	{
		switch (t) { case D3DPT_POINTLIST: return c; case D3DPT_LINELIST: return c * 2; case D3DPT_LINESTRIP: return c + 1;
			case D3DPT_TRIANGLELIST: return c * 3; default: return c + 2; }
	}
	static UINT IndexCount(D3DPRIMITIVETYPE t, UINT c) { return VertexCount(t, c); }

	bool OnBackBuffer() const { return m_target == static_cast<IDirect3DSurface8*>(m_back); }

	HRESULT SubmitUP(D3DPRIMITIVETYPE type, UINT count, const void* vertices, UINT numVertices, const void* indices, UINT indexCount, int wide, UINT stride, int minIndex = 0)
	{
		m_stride = stride;
		return Submit(type, count, vertices, numVertices, indices, indexCount, wide, minIndex);
	}

	// diagnostics: why draws are skipped, and which vertex formats are drawn (first sightings are written to the log)
	void Note(const char* what, DWORD fvf)
	{
		static std::map<std::pair<std::string, DWORD>, int> seen;
		int& n = seen[std::make_pair(std::string(what), fvf)];
		if (n++ == 0)
		{
			Log("draw %s: vertex shader/FVF 0x%08X, pixel shader 0x%X, stencil %u, zenable %u, lighting %u, texture0 %s", what, fvf, m_pixelShader,
				m_renderStates[D3DRS_STENCILENABLE], m_renderStates[D3DRS_ZENABLE], m_renderStates[D3DRS_LIGHTING], m_tex[0] ? "yes" : "no");
			Log("    cull %u, blend %u (%u,%u), zwrite %u, zfunc %u, alphatest %u, stride %u, viewport %u,%u %ux%u", m_renderStates[D3DRS_CULLMODE],
				m_renderStates[D3DRS_ALPHABLENDENABLE], m_renderStates[D3DRS_SRCBLEND], m_renderStates[D3DRS_DESTBLEND], m_renderStates[D3DRS_ZWRITEENABLE],
				m_renderStates[D3DRS_ZFUNC], m_renderStates[D3DRS_ALPHATESTENABLE], m_stride, m_viewport.X, m_viewport.Y, m_viewport.Width, m_viewport.Height);
			for (int s = 0; s < 2; ++s)
			{
				const DWORD* ts = m_stageStates[s];
				D3DSURFACE_DESC d{};
				if (m_tex[s]) static_cast<NullTexture*>(m_tex[s])->GetLevelDesc(0, &d);
				Log("    stage %d: colorop %u args %u,%u alphaop %u args %u,%u texcoord %u  texture %s %ux%u format %d", s, ts[D3DTSS_COLOROP], ts[D3DTSS_COLORARG1], ts[D3DTSS_COLORARG2],
					ts[D3DTSS_ALPHAOP], ts[D3DTSS_ALPHAARG1], ts[D3DTSS_ALPHAARG2], ts[D3DTSS_TEXCOORDINDEX], m_tex[s] ? "yes" : "no", d.Width, d.Height, (int)d.Format);
			}
			const float* w = m_matrix[256]; const float* v = m_matrix[2]; const float* pj = m_matrix[3];
			Log("    world row3 %.1f %.1f %.1f | view row3 %.1f %.1f %.1f | proj [0][0] %.3f [1][1] %.3f [2][2] %.3f [2][3] %.3f [3][2] %.3f", w[12], w[13], w[14], v[12], v[13], v[14], pj[0], pj[5], pj[10], pj[11], pj[14]);
		}
	}

	HRESULT Submit(D3DPRIMITIVETYPE type, UINT, const void* vertices, UINT numVertices, const void* indices, UINT indexCount, int wide, int minIndex)
	{
		if (g_rtOnly) ++g_rt.nearbyCalls;
		if (!B.ready || numVertices == 0) { ++g_cnt[12]; return D3D_OK; }
		if (B.targetUnsupported) { ++g_cnt[1]; Note("skipped, render target cannot be drawn to", m_vertexShader); return D3D_OK; }
		{ static const int d8 = getenv("GENERALS_SHDBG") ? atoi(getenv("GENERALS_SHDBG")) : 0; if (g_sh.suppress && !B.curTarget && !(d8 & 8) && m_renderStates[D3DRS_ALPHABLENDENABLE]) return D3D_OK; }		// the engine's decal shadows are blended draws; opaque draws in the same window are real models
		const int waterKind = PixelShaderKind(m_pixelShader);
		static const int dbg = getenv("GENERALS_SHDBG") ? atoi(getenv("GENERALS_SHDBG")) : 0;
		if (!(dbg & 1) && m_renderStates[D3DRS_STENCILENABLE] && ShadowsEnabled() && B.stage == 0)
		{
			// shadow volumes (no colour, or position only vertices) and the full screen darkening quad belong to the stencil shadows; models that only have stencil on stay
			const DWORD cm = m_renderStates[D3DRS_COLORWRITEENABLE];
			if ((cm & 0xF) == 0 || (m_vertexShader & 0xE) == 0x2 && !(m_vertexShader & 0x40) && !(m_vertexShader & 0xF00) || (m_vertexShader & 0xE) == 0x4 && numVertices == 4)
				return D3D_OK;
		}		// the engine's stencil shadows are replaced by the shadow map
		static const bool noWater = getenv("GENERALS_NOWATER") != nullptr;
		if (waterKind && noWater) return D3D_OK;
		if (m_pixelShader != 0 && !waterKind) { ++g_cnt[2]; Note("skipped, pixel shader", m_vertexShader); return D3D_OK; }
		if ((m_vertexShader & 0x80000000u) || m_vertexShader == 0) { ++g_cnt[3]; Note("skipped, vertex shader", m_vertexShader); return D3D_OK; }
		++g_cnt[0]; ++g_cnt[14];
		Note("drawn", m_vertexShader);
		const DWORD fvf = m_vertexShader;
		const bool pretransformed = (fvf & 0xE) == 0x4;
		// the full screen shadow quad of the stencil shadows is pre-transformed too but still belongs to the 3D scene

		const bool softWanted = g_softDraw && B.postOn && B.stage == 0 && !B.curTarget && !pretransformed && g_postCfg.softParticles > 0.0f && B.depthCopy
			&& m_renderStates[D3DRS_ALPHABLENDENABLE] && !m_renderStates[D3DRS_ZWRITEENABLE] && m_renderStates[D3DRS_ZENABLE];
		const bool particleDraw = g_softDraw && B.postOn && B.stage == 0 && !B.curTarget && !pretransformed && B.depthTex
			&& m_renderStates[D3DRS_ALPHABLENDENABLE] && !m_renderStates[D3DRS_ZWRITEENABLE] && m_renderStates[D3DRS_ZENABLE];
		static const bool aoDebugView = getenv("GENERALS_AODEBUG") != nullptr;
		if (particleDraw && !B.lightingApplied && !aoDebugView && B.scene3D && B.projCaptured && (B.rendering || B.depthLoaded))
			ApplyLightingMidFrame();
		if (softWanted && !B.depthCopyDone && (B.rendering || B.depthLoaded))
			MakeDepthCopy();
		const bool soft = softWanted && B.depthCopyDone;
		if (particleDraw && g_vfx.interleave && !g_vfx.batches[1].empty() && vertices && (fvf & 0xE) == 0x2)
		{
			// remake effects farther from the camera than this particle draw are drawn before it (docs/REMAKE_EFFECTS.md, "Sorting")
			// distance from the camera in the draw's own view space (W3D draws its particles in camera space, with the view as identity)
			const float* W = m_matrix[256];
			const float* V = m_matrix[2];
			const UINT st = m_stride ? m_stride : 16, step = std::max<UINT>(1, numVertices / 8);
			double sum = 0.0; int n = 0;
			for (UINT k = 0; k < numVertices; k += step, ++n)
			{
				const float* p = (const float*)((const char*)vertices + (size_t)k * st);
				const float wx = p[0] * W[0] + p[1] * W[4] + p[2] * W[8] + W[12];
				const float wy = p[0] * W[1] + p[1] * W[5] + p[2] * W[9] + W[13];
				const float wz = p[0] * W[2] + p[1] * W[6] + p[2] * W[10] + W[14];
				const float x = wx * V[0] + wy * V[4] + wz * V[8] + V[12];
				const float y = wx * V[1] + wy * V[5] + wz * V[9] + V[13];
				const float z = wx * V[2] + wy * V[6] + wz * V[10] + V[14];
				sum += sqrt((double)(x * x + y * y + z * z));
			}
			if (n) VfxDrawPart(1, (float)(sum / n), false);
			{ static unsigned calls = 0; if (++calls % 2000 == 1) Log("effects: sorted against a particle draw %u times (this one at %.0f units)", calls, n ? sum / n : 0.0); }
		}
		if (!EnsureRendering()) { ++g_cnt[13]; return D3D_OK; }
		if (!pretransformed && !B.curTarget)
		{
			// the camera of the scene: taken from the first opaque draw (sky boxes and similar draws use other view matrices)
			if (B.stage == 0 && !B.projCaptured && !g_rtOnly && m_renderStates[D3DRS_ZWRITEENABLE] && !m_renderStates[D3DRS_ALPHABLENDENABLE] && numVertices > 8)
			{
				B.haveProj = true; B.projCaptured = true; memcpy(B.lastProj, m_matrix[3], 64); memcpy(B.lastView, m_matrix[2], 64);
				B.lastViewport[0] = (float)m_viewport.X; B.lastViewport[1] = (float)m_viewport.Y; B.lastViewport[2] = (float)m_viewport.Width; B.lastViewport[3] = (float)m_viewport.Height;
			}
		}
		const UINT stride = m_stride ? m_stride : 16;

		// The engine often passes the vertex range of a whole batch although a draw uses only a part of it (heavy models, forests):
		// copy only the vertices the indices really reach.
		const bool direct = m_gVb && (!indexCount || m_gIb);
		if (!direct && indexCount && indices && numVertices > 64)
		{
			uint32_t lo = ~0u, hi = 0;
			if (wide) { const uint32_t* ix = (const uint32_t*)indices; for (UINT k = 0; k < indexCount; ++k) { lo = std::min(lo, ix[k]); hi = std::max(hi, ix[k]); } }
			else { const uint16_t* ix = (const uint16_t*)indices; for (UINT k = 0; k < indexCount; ++k) { lo = std::min<uint32_t>(lo, ix[k]); hi = std::max<uint32_t>(hi, ix[k]); } }
			if (lo != ~0u && lo >= (uint32_t)minIndex && hi < (uint32_t)minIndex + numVertices && hi - lo + 1 < numVertices)
			{
				vertices = (const char*)vertices + (size_t)(lo - (uint32_t)minIndex) * stride;
				numVertices = hi - lo + 1;
				minIndex = (int)lo;
			}
		}

		// copy this draw's data into the ring buffer
		const VkDeviceSize vbytes = (VkDeviceSize)numVertices * stride;
		const VkDeviceSize ibytes = (VkDeviceSize)indexCount * (wide ? 4 : 2);
		auto take = [&](VkDeviceSize bytes, VkDeviceSize align) -> VkDeviceSize
		{
			VkDeviceSize at = (B.ringCursor + align - 1) & ~(align - 1);
			if (at + bytes > B.ringLimit) return ~0ull;
			B.ringCursor = at + bytes;
			return at;
		};
		VkDeviceSize vOff, iOff, uOff;
		VkBuffer vbuf = B.ring, ibuf = B.ring;
		int32_t vertexOffset = -minIndex;
		if (direct)
		{
			// static buffers are drawn straight from their GPU copy
			vOff = 0; iOff = 0; uOff = take(sizeof(DrawUbo), B.uboAlign);
			vbuf = m_gVb->buf;
			if (indexCount) { ibuf = m_gIb->buf; iOff = (VkDeviceSize)m_directStart * (wide ? 4 : 2); vertexOffset = (int32_t)m_baseVertex; }
			else vOff = (VkDeviceSize)m_directStart * stride;
			if (uOff == ~0ull) { ++g_cnt[5]; B.ringOverflow = true; return D3D_OK; }
		}
		else
		{
			vOff = take(vbytes, 16); iOff = indexCount ? take(ibytes, 4) : 0; uOff = take(sizeof(DrawUbo), B.uboAlign);
			if (vOff == ~0ull || iOff == ~0ull || uOff == ~0ull) { ++g_cnt[5]; B.ringOverflow = true; return D3D_OK; }
			memcpy((char*)B.ringAlloc.mapped + vOff, vertices, (size_t)vbytes);
			if (indexCount)
			{
				// indices are relative to the first copied vertex when the offset is applied through vertexOffset
				memcpy((char*)B.ringAlloc.mapped + iOff, indices, (size_t)ibytes);
			}
		}

		if (g_rtOnly)
		{
			// GENERALS_RT: a draw of an object just outside the view (W3DScene, VkGfx_RtCastersOnly): it goes into this frame's TLAS only,
			// so that it shadows into the view and occludes the screen edges; nothing is rasterised
			const bool opaqueTriangles = !pretransformed && !B.curTarget && B.stage == 0 && !waterKind && m_renderStates[D3DRS_ZWRITEENABLE]
				&& !m_renderStates[D3DRS_ALPHABLENDENABLE] && (m_renderStates[D3DRS_COLORWRITEENABLE] & 0xF) && (type == D3DPT_TRIANGLELIST || type == D3DPT_TRIANGLESTRIP);
			if (opaqueTriangles && RtActive() && ShadowsEnabled())
			{
				const DWORD tci = m_stageStates[0][D3DTSS_TEXCOORDINDEX];
				const bool alphaTest = m_renderStates[D3DRS_ALPHATESTENABLE] != 0 && (tci >> 16) == 0;
				GpuTexture* t0 = (m_tex[0] && (alphaTest || RtHitColours()) && (tci >> 16) == 0) ? EnsureGpuTexture(static_cast<NullTexture*>(m_tex[0])) : nullptr;
				const uint32_t topo = type == D3DPT_TRIANGLELIST ? VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST : VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;
				const bool cclip = g_pbr.constructClip && g_pbr.on && m_tex[0] && static_cast<NullTexture*>(m_tex[0])->m_pbr != nullptr;
				RtRecordDraw(m_matrix[256], alphaTest, m_renderStates[D3DRS_ALPHAFUNC], (m_renderStates[D3DRS_ALPHAREF] & 255) / 255.f, t0, (int)(tci & 3), direct, m_gVb, m_gIb,
					vbuf, ibuf, vOff, iOff, vertexOffset, (uint32_t)numVertices, (uint32_t)indexCount, wide, topo, fvf, stride, minIndex, indexCount ? indices : nullptr, vertices, cclip, g_pbr.constructMaxZ);
				++g_rt.nearbyDraws;
				{ static const bool every = getenv("GENERALS_RT_NEARBY_LOG") != nullptr; if (every && g_rt.nearbyDraws < 4) Log("rt:   outside draw at %.0f %.0f %.0f, %u vertices", m_matrix[256][12], m_matrix[256][13], m_matrix[256][14], (unsigned)numVertices); }
			}
			// the lamps of a remade structure just outside the view light what the camera sees (gfx_vk_lamps.inl)
			if (opaqueTriangles && direct && indexCount && indices && vertices && g_pbr.on && !g_pbr.constructClip && m_tex[0] && (fvf & 0x10) && LampsWanted() && g_lamps.offscreen)
			{
				const PbrSet* ps = (const PbrSet*)static_cast<NullTexture*>(m_tex[0])->m_pbr;
				const DWORD tci = m_stageStates[0][D3DTSS_TEXCOORDINDEX];
				if (ps && ps->map[2] && (tci >> 16) == 0)
					LampsFromDraw(static_cast<NullTexture*>(ps->map[2]), m_vb, m_vb ? m_vb->m_version : 0, (const uint8_t*)vertices, numVertices, indices, indexCount, wide != 0,
						type == D3DPT_TRIANGLESTRIP, minIndex, stride, fvf, tci & 7, m_matrix[256]);
			}
			return D3D_OK;
		}

		DrawUbo u;
		memset(&u, 0, sizeof(u));
		bool reliefOn = false;
		// remake assets: the stage 0 texture carries companion maps and the vertices have normals
		const PbrSet* pbrSet = (g_pbr.on && m_tex[0] && !pretransformed && !waterKind && (fvf & 0x10)) ? (const PbrSet*)static_cast<NullTexture*>(m_tex[0])->m_pbr : nullptr;
		// terrain materials (gfx_vk_terrain.inl): a height map draw is lit like the remake assets, so the same sun, sky and screen space factors are filled in below
		const bool terr = TerrainWanted(fvf, pretransformed, waterKind, m_renderStates[D3DRS_STENCILENABLE] != 0, m_renderStates[D3DRS_ALPHABLENDENABLE] != 0);
		static const PbrSet terrNoMaps;
		if (terr) pbrSet = &terrNoMaps;
		float wv[16], wvp[16];
		Multiply(m_matrix[256], m_matrix[2], wv);
		Multiply(wv, m_matrix[3], wvp);
		{
			static std::map<DWORD, int> sampled;
			if (sampled[fvf]++ == 0 && !pretransformed)
			{
				for (UINT k = 0; k < 3 && k < numVertices; ++k)
				{
					const float* v = (const float*)((const char*)vertices + (size_t)k * stride);
					const float cx = v[0] * wvp[0] + v[1] * wvp[4] + v[2] * wvp[8] + wvp[12];
					const float cy = v[0] * wvp[1] + v[1] * wvp[5] + v[2] * wvp[9] + wvp[13];
					const float cz = v[0] * wvp[2] + v[1] * wvp[6] + v[2] * wvp[10] + wvp[14];
					const float cw = v[0] * wvp[3] + v[1] * wvp[7] + v[2] * wvp[11] + wvp[15];
					DWORD diffuse = 0;
					UINT off = 12 + (fvf & 0x10 ? 12 : 0);
					if (fvf & 0x40) memcpy(&diffuse, (const char*)v + off, 4);
					Log("    vertex %u: pos %.1f %.1f %.1f  clip %.2f %.2f %.2f %.2f  ndc %.3f %.3f %.3f  diffuse %08X  indices %u", k, v[0], v[1], v[2], cx, cy, cz, cw,
						cw != 0 ? cx / cw : 0, cw != 0 ? cy / cw : 0, cw != 0 ? cz / cw : 0, diffuse, indexCount);
				}
			}
		}
		memcpy(u.wvp, wvp, 64);
		u.viewport[0] = 0; u.viewport[1] = 0; u.viewport[2] = (float)B.passExtent.width; u.viewport[3] = (float)B.passExtent.height;
		const DWORD tf = m_renderStates[D3DRS_TEXTUREFACTOR];
		u.textureFactor[0] = ((tf >> 16) & 255) / 255.f; u.textureFactor[1] = ((tf >> 8) & 255) / 255.f; u.textureFactor[2] = (tf & 255) / 255.f; u.textureFactor[3] = ((tf >> 24) & 255) / 255.f;
		{
			auto f = [&](D3DRENDERSTATETYPE s) { float v; DWORD d = m_renderStates[s]; memcpy(&v, &d, 4); return v; };
			u.pointParams[0] = f(D3DRS_POINTSIZE); u.pointParams[1] = f(D3DRS_POINTSIZE_MIN); u.pointParams[2] = m_renderStates[D3DRS_POINTSIZE_MAX] ? f(D3DRS_POINTSIZE_MAX) : 64.0f;
			u.pointParams[3] = m_renderStates[D3DRS_POINTSPRITEENABLE] ? 1.0f : 0.0f;
			u.pointScale[0] = f(D3DRS_POINTSCALE_A); u.pointScale[1] = f(D3DRS_POINTSCALE_B); u.pointScale[2] = f(D3DRS_POINTSCALE_C);
			u.pointScale[3] = m_renderStates[D3DRS_POINTSCALEENABLE] ? 1.0f : 0.0f;
			if (u.pointParams[0] == 0.0f) u.pointParams[0] = 1.0f;
		}
		if (soft)
		{
			u.softA[0] = m_matrix[3][10]; u.softA[1] = m_matrix[3][14]; u.softA[2] = g_postCfg.softParticles;
			u.softA[3] = m_renderStates[D3DRS_SRCBLEND] == 2 ? 2.0f : 1.0f;		// additive style blends fade the colour, the others the alpha
			u.softB[0] = (float)B.extent.width; u.softB[1] = (float)B.extent.height;
		}
		u.flags[0] = pretransformed ? 1 : 0;
		u.flags[2] = m_renderStates[D3DRS_ALPHAFUNC]; u.flags[3] = m_renderStates[D3DRS_ALPHATESTENABLE] ? 1 : 0;
		u.alphaRef[0] = (m_renderStates[D3DRS_ALPHAREF] & 255) / 255.f;
		u.alphaRef[1] = (float)m_viewport.Height;		// point sprite sizes scale with the viewport height
		for (int s = 0; s < 4; ++s)
		{
			const DWORD* t = m_stageStates[s];
			u.stage[2 * s][0] = t[D3DTSS_COLOROP]; u.stage[2 * s][1] = t[D3DTSS_COLORARG1]; u.stage[2 * s][2] = t[D3DTSS_COLORARG2]; u.stage[2 * s][3] = t[D3DTSS_ALPHAOP];
			u.stage[2 * s + 1][0] = t[D3DTSS_ALPHAARG1]; u.stage[2 * s + 1][1] = t[D3DTSS_ALPHAARG2];
			u.stage[2 * s + 1][2] = t[D3DTSS_COLORARG0]; u.stage[2 * s + 1][3] = m_tex[s] ? 1 : 0;
			// untouched stage 0 defaults of Direct3D: modulate texture and diffuse; later stages are disabled
			if (s == 0 && u.stage[0][0] == 0) { u.stage[0][0] = 4; u.stage[0][1] = 2; u.stage[0][2] = 0; u.stage[0][3] = 2; u.stage[1][0] = 2; u.stage[1][1] = 0; }
			if (s > 0 && u.stage[2 * s][0] == 0) u.stage[2 * s][0] = 1;
			if (u.stage[2 * s][3] == 0) u.stage[2 * s][3] = 1;
		}
		memcpy(u.world, m_matrix[256], 64);
		memcpy(u.worldView, wv, 64);
		for (int s = 0; s < 8; ++s)
		{
			const DWORD index = m_stageStates[s][D3DTSS_TEXCOORDINDEX];
			const DWORD flags = m_stageStates[s][D3DTSS_TEXTURETRANSFORMFLAGS];
			memcpy(u.texMatrix[s], m_matrix[D3DTS_TEXTURE0 + s], 64);
			u.texGen[s][0] = (index >> 16) & 3;						// 0 pass through, 1 camera space normal, 2 camera space position, 3 reflection vector
			u.texGen[s][1] = index & 3;
			u.texGen[s][2] = flags & 7;								// D3DTTFF_COUNT1..4, 0 = transform off
			u.texGen[s][3] = (flags & D3DTTFF_PROJECTED) ? 1 : 0;
		}
		{
			// fixed-function lighting needs normals in the vertices
			const bool lighting = m_renderStates[D3DRS_LIGHTING] != 0 && (fvf & 0x10) != 0 && !pretransformed;
			u.lightFlags[0] = lighting ? 1 : 0;
			const bool colorVertex = m_renderStates[D3DRS_COLORVERTEX] != 0;
			const bool hasDiffuse = (fvf & 0x40) != 0, hasSpecular = (fvf & 0x80) != 0;
			auto source = [&](DWORD mcs) -> uint32_t { return (colorVertex && ((mcs == D3DMCS_COLOR1 && hasDiffuse) || (mcs == D3DMCS_COLOR2 && hasSpecular))) ? 1u : 0u; };
			u.lightFlags[1] = source(m_renderStates[D3DRS_DIFFUSEMATERIALSOURCE]);
			u.lightFlags[2] = source(m_renderStates[D3DRS_AMBIENTMATERIALSOURCE]);
			u.lightFlags[3] = source(m_renderStates[D3DRS_EMISSIVEMATERIALSOURCE]);
			auto color4 = [](float* out, const D3DCOLORVALUE& c) { out[0] = c.r; out[1] = c.g; out[2] = c.b; out[3] = c.a; };
			color4(u.matDiffuse, m_material.Diffuse); color4(u.matAmbient, m_material.Ambient); color4(u.matEmissive, m_material.Emissive);
			const DWORD amb = m_renderStates[D3DRS_AMBIENT];
			u.sceneAmbient[0] = ((amb >> 16) & 255) / 255.f; u.sceneAmbient[1] = ((amb >> 8) & 255) / 255.f; u.sceneAmbient[2] = (amb & 255) / 255.f; u.sceneAmbient[3] = 1.f;
			uint32_t n = 0;
			for (int i = 0; i < 8 && n < 4; ++i)
			{
				if (!m_lightOn[i])
					continue;
				const D3DLIGHT8& l = m_light[i];
				color4(u.lightDiffuse[n], l.Diffuse); color4(u.lightAmbient[n], l.Ambient);
				u.lightPosType[n][0] = l.Position.x; u.lightPosType[n][1] = l.Position.y; u.lightPosType[n][2] = l.Position.z; u.lightPosType[n][3] = (float)l.Type;
				u.lightDirRange[n][0] = l.Direction.x; u.lightDirRange[n][1] = l.Direction.y; u.lightDirRange[n][2] = l.Direction.z; u.lightDirRange[n][3] = l.Range;
				u.lightAtten[n][0] = l.Attenuation0; u.lightAtten[n][1] = l.Attenuation1; u.lightAtten[n][2] = l.Attenuation2;
				++n;
			}
			u.lightInfo[0] = n;
		}
		{
			const float* V = m_matrix[2];		// rigid view matrix: the camera is -t * R^T
			for (int j = 0; j < 3; ++j) u.camPos[j] = -(V[12] * V[j * 4] + V[13] * V[j * 4 + 1] + V[14] * V[j * 4 + 2]);
			u.camPos[3] = g_cfg.pixelLighting ? g_cfg.specularStrength : 0.0f;
		}
		reliefOn = g_scorchRelief > 0.0f && m_tex[1] && g_sh.haveSun;
		if (reliefOn)
		{
			D3DSURFACE_DESC hd{};
			static_cast<NullTexture*>(m_tex[1])->GetLevelDesc(0, &hd);
			{ static bool logged = false; if (!logged) { logged = true; Log("scorch relief: height map %ux%u format %d, sun %.2f %.2f %.2f, strength %.2f", hd.Width, hd.Height, (int)hd.Format, g_sh.sun[0], g_sh.sun[1], g_sh.sun[2], g_scorchRelief); } }
			u.relief[0] = g_scorchRelief; u.relief[1] = 0.30f; u.relief[2] = hd.Width ? 1.0f / hd.Width : 0.0f; u.relief[3] = hd.Height ? 1.0f / hd.Height : 0.0f;
			memcpy(u.reliefSun, g_sh.sun, 12); u.reliefSun[3] = 0.45f;
		}
		// the previous frame's sun visibility and ambient occlusion are read while the scene is drawn into the HDR image and before this frame's are multiplied in
		const bool pbrComp = pbrSet && B.postOn && B.stage == 0 && !B.curTarget && B.hdr && !B.lightingApplied;
		if (pbrSet)
		{
			++g_pbr.drawsThisFrame;
			D3DSURFACE_DESC nd{};
			if (pbrSet->map[0]) static_cast<NullTexture*>(pbrSet->map[0])->GetLevelDesc(0, &nd);
			u.pbr[0] = 1.0f;
			u.pbr[1] = !pbrSet->map[0] ? 0.0f : ((nd.Format == D3DFMT_DXT5 || nd.Format == D3DFMT_DXT4) ? 2.0f : 1.0f);
			u.pbr[2] = pbrSet->map[2] ? 1.0f : 0.0f;
			u.pbr[3] = pbrSet->map[3] ? 1.0f : 0.0f;
			if (g_pbr.debug == 9) u.pbr[1] = 0.0f;
			const unsigned oc = g_pbr.objectColor;
			u.pbrTeam[0] = ((oc >> 16) & 255) / 255.f; u.pbrTeam[1] = ((oc >> 8) & 255) / 255.f; u.pbrTeam[2] = (oc & 255) / 255.f; u.pbrTeam[3] = (oc & 0xFFFFFF) ? 1.0f : 0.0f;
			// The map's lighting in linear light (shared with effects, terrain and night relight via SceneLightColours).
			float sun[3] = { g_sh.sun[0], g_sh.sun[1], g_sh.sun[2] };
			Norm3(sun);
			for (int i = 0; i < 3; ++i) u.pbrSunDir[i] = sun[i];
			SceneLightColours(u.pbrSunCol, u.pbrSky, u.pbrGround);
			u.pbrSunDir[3] = (float)g_pbr.debug;
			u.pbrSunCol[3] = g_pbr.exposure;
			u.pbrSky[3] = g_pbr.emissiveGain;
			LookReadEnv();
			if (g_look.on)
			{
				const float night = std::min(std::max((g_pbr.emissiveLevel - 0.35f) / 0.65f, 0.0f), 1.0f);
				// Look D2 map-light coherence on remake objects: at dusk/night, respect a low map sun elevation that the shadow map
				// clamped up to 35 degrees, keep cool dusk/night ambient instead of crushing it, and fade out the midday sky dome.
				if (!terr && g_look.mapTint > 0.0f && night > 0.05f && g_fx.mapSun[2] < sun[2])
				{
					const float duskW = std::min(std::max((night - 0.05f) / 0.30f, 0.0f), 1.0f);
					const float elevK = std::min(std::max(g_fx.mapSun[2] / std::max(sun[2], 0.1f), 0.30f), 1.0f);
					const float s = 1.0f + (elevK - 1.0f) * duskW;
					for (int i = 0; i < 3; ++i) u.pbrSunCol[i] *= s;
				}
				u.lookLight[3] = 1.0f + std::max(g_look.ao - 1.0f, 0.0f); u.lookMat[0] = g_look.roughExp; u.lookMat[1] = g_look.specGain; u.lookMat[2] = g_look.coat; u.lookMat[3] = g_look.coatRough;
				u.lookLight[0] = g_look.mapTint > 0.0f ? (g_look.ambient + (0.75f - g_look.ambient) * night) : g_look.ambient;
				u.lookLight[1] = g_look.ground;
				u.lookLight[2] = g_look.mapTint > 0.0f ? g_look.sky * (1.0f - night) : g_look.sky;
				u.lookAlb[0] = g_look.albSat; u.lookAlb[1] = g_look.albValue; u.lookAlb[2] = g_look.team; u.lookAlb[3] = g_look.sun;
				u.lookFill[0][3] = g_look.teamFloor;
				u.lookFill[1][3] = std::max(g_look.specCap, 0.0f);		// gfx_fixed.frag: highlight cap
				u.lookFill[2][3] = std::max(g_look.teamLum, 0.0f);		// gfx_fixed.frag: team paint luminance limit
				u.lookFill[3][3] = g_look.teamMode;				// gfx_fixed.frag: 1 = integrated team paint & map-tinted sky dome
				u.lookNight[0] = std::max(g_look.emissiveCap, 0.0f); u.lookNight[1] = std::max(g_look.spill, 0.0f); u.lookNight[2] = std::max(g_look.coatSky, 0.0f); u.lookNight[3] = std::max(g_look.groundMirror, 0.001f);
				// fill lights: what one adds to the 2003 art's lighting (ambient + diffuse * N.L, display referred) taken as light, like the sun above
				auto lin = [](float c) { return powf(std::min(std::max(c, 0.0f), 1.0f), 2.2f); };
				for (int k = 0; k < 2; ++k)
					for (int i = 0; i < 3; ++i)
					{
						u.lookFill[2 * k][i] = g_fx.fill[k][i];
						u.lookFill[2 * k + 1][i] = g_look.fill * std::max(lin(g_fx.ambient[i] + g_fx.fill[k][4 + i]) - lin(g_fx.ambient[i]), 0.0f);
					}
			}
			u.pbrEnv[0] = g_pbr.emissiveLevel; u.pbrEnv[1] = g_pbr.objectSnow ? g_pbr.snow : 0.0f;
			if (!terr && g_pbr.constructClip)
			{
				u.constructClip[0] = 1.0f; u.constructClip[1] = g_pbr.constructMaxZ;
				u.constructClip[2] = g_pbr.constructMinZ; u.constructClip[3] = g_pbr.constructBand;
			}
			static const bool ownShadow = !getenv("GENERALS_PBR_SHADOWMAP") || getenv("GENERALS_PBR_SHADOWMAP")[0] != '0';
			if (ownShadow && g_sh.mapValid && g_sh.map && ShadowsEnabled() && !soft && !B.curTarget)
			{
				memcpy(u.pbrShadowVP, g_sh.lightVP, 64);
				u.pbrShadowParams[0] = (float)g_sh.mapSize; u.pbrShadowParams[1] = g_sh.range; u.pbrShadowParams[2] = g_sh.mapWorld;
			}
			if (pbrComp)
			{
				// where this surface point was last frame: the model's own motion included (MotionToPrev), else the camera's alone
				if (!MotionToPrev(vbuf, vOff, vertexOffset, iOff, (uint32_t)indexCount, (uint32_t)numVertices, minIndex, u.world, u.pbrPrevVP))
					memcpy(u.pbrPrevVP, g_pbr.prevViewProj, 64);
				memcpy(u.pbrPrevRect, g_pbr.prevRect, 16);
				u.pbrComp[0] = (g_pbr.prevVis && g_sh.vis) ? 1.0f : 0.0f;
				u.pbrComp[1] = (g_pbr.prevAo && B.ao[0]) ? 1.0f : 0.0f;
				u.pbrComp[2] = g_sh.strength;
			}
			if (!g_pbr.logged)
			{
				g_pbr.logged = true;
				Log("pbr: first draw. sun %.2f %.2f %.2f colour %.3f %.3f %.3f, sky %.3f %.3f %.3f, ground %.3f %.3f %.3f (map ambient %.2f %.2f %.2f, diffuse %.2f %.2f %.2f), normal map mode %d, emissive %d, team mask %d",
					sun[0], sun[1], sun[2], u.pbrSunCol[0], u.pbrSunCol[1], u.pbrSunCol[2], u.pbrSky[0], u.pbrSky[1], u.pbrSky[2], u.pbrGround[0], u.pbrGround[1], u.pbrGround[2],
					g_fx.ambient[0], g_fx.ambient[1], g_fx.ambient[2], g_fx.diffuse[0], g_fx.diffuse[1], g_fx.diffuse[2], (int)u.pbr[1], (int)u.pbr[2], (int)u.pbr[3]);
				Log("pbr: map fill lights: towards %.2f %.2f %.2f diffuse %.2f %.2f %.2f; towards %.2f %.2f %.2f diffuse %.2f %.2f %.2f", g_fx.fill[0][0], g_fx.fill[0][1], g_fx.fill[0][2],
					g_fx.fill[0][4], g_fx.fill[0][5], g_fx.fill[0][6], g_fx.fill[1][0], g_fx.fill[1][1], g_fx.fill[1][2], g_fx.fill[1][4], g_fx.fill[1][5], g_fx.fill[1][6]);
				for (uint32_t i = 0; i < u.lightInfo[0]; ++i)
					Log("pbr: draw light %u type %.0f direction %.2f %.2f %.2f diffuse %.2f %.2f %.2f ambient %.2f %.2f %.2f; scene ambient %.2f %.2f %.2f", i, u.lightPosType[i][3],
						u.lightDirRange[i][0], u.lightDirRange[i][1], u.lightDirRange[i][2], u.lightDiffuse[i][0], u.lightDiffuse[i][1], u.lightDiffuse[i][2],
						u.lightAmbient[i][0], u.lightAmbient[i][1], u.lightAmbient[i][2], u.sceneAmbient[0], u.sceneAmbient[1], u.sceneAmbient[2]);
			}
		}
		// the lamps of the remade models at night (gfx_vk_lamps.inl): found once per draw from its emissive map, placed every frame
		if (pbrSet && !terr && !g_pbr.constructClip && pbrSet->map[2] && direct && indexCount && indices && vertices && pbrComp && m_renderStates[D3DRS_ZWRITEENABLE]
			&& (type == D3DPT_TRIANGLELIST || type == D3DPT_TRIANGLESTRIP) && LampsWanted())
		{
			const DWORD tci = m_stageStates[0][D3DTSS_TEXCOORDINDEX];
			if ((tci >> 16) == 0)
				LampsFromDraw(static_cast<NullTexture*>(pbrSet->map[2]), m_vb, m_vb ? m_vb->m_version : 0, (const uint8_t*)vertices, numVertices, indices, indexCount, wide != 0,
					type == D3DPT_TRIANGLESTRIP, minIndex, stride, fvf, tci & 7, m_matrix[256]);
		}
		// Multisampled scene: alpha tested, opaque draws (fences, foliage, lattice cards) turn their alpha into sample coverage instead of a hard cut
		const bool sceneMs = B.postOn && B.stage == 0 && !B.curTarget && B.hdr && B.hdrMs && B.depthMs;
		const bool a2c = sceneMs && !waterKind && m_renderStates[D3DRS_ALPHATESTENABLE] && !m_renderStates[D3DRS_ALPHABLENDENABLE] && m_renderStates[D3DRS_ZWRITEENABLE]
			&& (m_renderStates[D3DRS_ALPHAFUNC] == 5 || m_renderStates[D3DRS_ALPHAFUNC] == 7) && (m_renderStates[D3DRS_COLORWRITEENABLE] & 0xF);
		u.pbrEnv[2] = a2c ? 1.0f : 0.0f;
		// Remake mark: an opaque remake draw writes alpha 4 into the scene image (gfx_fixed.frag), and the screen space sun shadow leaves those
		// pixels out (gfx_post.frag, PASS_SHADOW): they shadow themselves from the shadow map. Alpha tested parts with alpha to coverage keep
		// their alpha (it is their coverage) and the shadow as before. GENERALS_PBR_SHADOW_MASK=0: off.
		static const bool maskOn = !getenv("GENERALS_PBR_SHADOW_MASK") || getenv("GENERALS_PBR_SHADOW_MASK")[0] != '0';
		u.pbrComp[3] = (maskOn && pbrComp && !a2c && m_renderStates[D3DRS_ZWRITEENABLE] && !m_renderStates[D3DRS_ALPHABLENDENABLE]) ? 1.0f : 0.0f;
		u.pbrEnv[3] = (m_renderStates[D3DRS_ALPHABLENDENABLE] && m_renderStates[D3DRS_SRCBLEND] == 5 && m_renderStates[D3DRS_DESTBLEND] == 6) ? 1.0f : 0.0f;		// see-through part of a remake asset
		if (B.postOn && B.stage == 0 && !B.curTarget && B.hdr && !pretransformed && g_taaOn && B.taa[0] && m_viewport.Width && m_viewport.Height)
		{
			u.sceneJitter[0] = 2.0f * B.jitter[0] / (float)m_viewport.Width; u.sceneJitter[1] = 2.0f * B.jitter[1] / (float)m_viewport.Height;
		}
		if (terr) u.pbr[0] = 0.0f;		// the block itself (used by the shadow map pass) is not a physically based draw
		// GENERALS_RT: physically based draws of the scene trace their own sun rays against this frame's TLAS (gfx_rt.glsl) instead of
		// reading the shadow map; pbrShadowParams.w carries the tangent of the sun's angular radius
		const bool rtPbr = pbrSet && !terr && RtShadows() && g_rt.pbr && B.postOn && B.stage == 0 && !B.curTarget && B.hdr && !pretransformed && !waterKind;
		if (rtPbr) u.pbrShadowParams[3] = std::max(g_rt.sunTan, 1e-5f);
		// GENERALS_RT=3: reflections traced (pbrGround.w >= 16); 4: and the light from around the pixel, one bounce (low four bits: rays)
		// (15 in the low bits: the denoised bounce of the frame before, RtGiPasses)
		const bool giReady = g_rt.giDenoised && g_rt.giValid && g_rt.giFrame + 1 == g_rt.frame;
		if (rtPbr && g_rt.bounce > 0) u.pbrGround[3] = g_rt.giDenoised ? (giReady ? 15.0f : 0.0f) : (float)g_rt.giRays;
		// third pass: reflections traced, reading last frame's picture at what the ray hits (gfx_fixed.frag, rtRadiance in gfx_rt.glsl)
		if (rtPbr && g_rt.reflRays > 0)
		{
			memcpy(u.rtPrevVP, g_pbr.prevViewProj, 64);
			memcpy(u.pbrPrevRect, g_pbr.prevRect, 16);
			u.rtCfg[0] = (float)g_rt.reflRays; u.rtCfg[1] = (g_rt.hist && g_rt.histValid && g_rt.histFrame + 1 == g_rt.frame) ? 1.0f : 0.0f;
			u.rtCfg[2] = g_rt.histPixScale; u.rtCfg[3] = g_rt.reflRough;
			u.rtCfg2[0] = g_rt.reflGain; u.rtCfg2[1] = g_rt.glassF0; u.rtCfg2[2] = g_rt.reflMin; u.rtCfg2[3] = (float)(g_rt.frame & 1023);
		}
		if (rtPbr)
		{
			u.rtCfg2[3] = (float)(g_rt.frame & 1023);
			// what the water's rays shade with (the water draws carry no lighting of their own)
			memcpy(g_rt.viewSun, u.pbrSunCol, 12); g_rt.viewSun[3] = u.lookLight[3] > 0.5f ? u.lookLight[2] : 0.0f;
			memcpy(g_rt.viewSky, u.pbrSky, 12);
			for (int i = 0; i < 3; ++i) g_rt.viewGround[i] = u.pbrGround[i] * ((u.lookLight[3] > 0.5f && u.lookNight[3] > 0.0f) ? u.lookNight[3] : 1.0f);
			g_rt.viewExposure = u.pbrSunCol[3]; g_rt.viewValid = true;
		}
		// third pass: the water traces its mirror image (WATER_RT variants of gfx_water.frag), where remake packs are loaded
		const bool waterRt = waterKind && g_rt.water && RtActive() && g_rt.fsWaterRt[waterKind - 1] && g_rt.viewValid && g_pbr.on && B.postOn && B.stage == 0
			&& !B.curTarget && B.hdr && !pretransformed;
		memcpy((char*)B.ringAlloc.mapped + uOff, &u, sizeof(u));

		PipeKey key;
		memset(&key, 0, sizeof(key));
		key.fvf = fvf; key.stride = stride; key.pretransformed = pretransformed;
		key.samples = sceneMs ? B.samples : 0; key.a2c = a2c ? 1 : 0;
		switch (type)
		{
		case D3DPT_POINTLIST: key.topology = VK_PRIMITIVE_TOPOLOGY_POINT_LIST; break;
		case D3DPT_LINELIST: key.topology = VK_PRIMITIVE_TOPOLOGY_LINE_LIST; break;
		case D3DPT_LINESTRIP: key.topology = VK_PRIMITIVE_TOPOLOGY_LINE_STRIP; break;
		case D3DPT_TRIANGLELIST: key.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST; break;
		case D3DPT_TRIANGLESTRIP: key.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP; break;
		default: key.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN; break;
		}
		key.blendEnable = m_renderStates[D3DRS_ALPHABLENDENABLE] ? 1 : 0;
		key.srcBlend = m_renderStates[D3DRS_SRCBLEND]; key.dstBlend = m_renderStates[D3DRS_DESTBLEND]; key.blendOp = m_renderStates[D3DRS_BLENDOP];
		key.depthTest = m_renderStates[D3DRS_ZENABLE] ? 1 : 0; key.depthWrite = m_renderStates[D3DRS_ZWRITEENABLE] ? 1 : 0;
		key.depthFunc = m_renderStates[D3DRS_ZFUNC] ? m_renderStates[D3DRS_ZFUNC] - 1 : VK_COMPARE_OP_LESS_OR_EQUAL;
		key.stencilEnable = m_renderStates[D3DRS_STENCILENABLE] ? 1 : 0;
		if (key.stencilEnable)
		{
			key.stencilFunc = m_renderStates[D3DRS_STENCILFUNC]; key.stencilFail = m_renderStates[D3DRS_STENCILFAIL];
			key.stencilZFail = m_renderStates[D3DRS_STENCILZFAIL]; key.stencilPass = m_renderStates[D3DRS_STENCILPASS];
			key.stencilMask = m_renderStates[D3DRS_STENCILMASK]; key.stencilWriteMask = m_renderStates[D3DRS_STENCILWRITEMASK];
		}
		key.ps = (uint32_t)waterKind;
		key.rt = (rtPbr || waterRt) ? 1 : 0;
		key.hdr = (B.postOn && B.stage == 0 && !B.curTarget && B.hdr) ? 1 : 0;
		key.cull = m_renderStates[D3DRS_CULLMODE]; key.colorMask = m_renderStates[D3DRS_COLORWRITEENABLE] & 0xF;
		// Remake mark (alpha 4, see pbrComp[3]): with a remake pack every opaque draw into the scene image writes its alpha, so that the mark
		// is set by remake parts and cleared by whatever opaque is drawn over them (the game leaves alpha out of the write mask).
		if (g_tone.requested > 0 && key.hdr && key.depthWrite && !key.blendEnable && (key.colorMask & 0x7) && !waterKind)
			key.colorMask |= 0x8;
		VkPipeline pipe = GetPipeline(key);
		if (!pipe) return D3D_OK;
		if (PassTimingOn() && B.stage == 0 && !B.curTarget && !pretransformed)
		{
			const uint64_t triangles = PassTriangles(key.topology, (uint32_t)indexCount, (uint32_t)numVertices);
			++g_pt.sceneDraws; g_pt.sceneTriangles += triangles;
			if (pbrSet && !terr) { ++g_pt.pbrDraws; g_pt.pbrTriangles += triangles; }
		}
		if (B.stage == 0 && !B.curTarget && !pretransformed && !waterKind && ShadowsEnabled())
		{
			static uint32_t cnt[8]; static int n = 0;
			++cnt[0]; if (!key.depthWrite) ++cnt[1]; if (key.blendEnable) ++cnt[2]; if (key.stencilEnable) ++cnt[3]; if (!key.colorMask) ++cnt[4]; if (key.topology != VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST && key.topology != VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP) ++cnt[5];
			if (++n % 3000 == 0) Log("scene draws %u: no zwrite %u, blend %u, stencil %u, no colour %u, other topology %u", cnt[0], cnt[1], cnt[2], cnt[3], cnt[4], cnt[5]);
		}
		if (!(dbg & 2) && B.stage == 0 && !B.curTarget && !pretransformed && !waterKind && ShadowsEnabled() && key.depthWrite && !key.blendEnable && key.colorMask
			&& (key.topology == VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST || key.topology == VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP))
		{
			GpuTexture* t0 = (m_tex[0] && u.flags[3]) ? EnsureGpuTexture(static_cast<NullTexture*>(m_tex[0])) : nullptr;
			RecordCaster(u, vbuf, ibuf, vertexOffset, vOff, iOff, (uint32_t)numVertices, (uint32_t)indexCount, wide, key.topology, fvf, stride, minIndex, t0, m_matrix[256][14]);
			if (RtActive())
			{
				// GENERALS_RT: the same draw as an instance of this frame's TLAS (gfx_vk_rt.inl); with GENERALS_RT=3 every caster's texture
				// (the base colour of a bounce)
				const DWORD tci = m_stageStates[0][D3DTSS_TEXCOORDINDEX];
				GpuTexture* rtTex = t0;
				if (!rtTex && RtHitColours() && m_tex[0] && (tci >> 16) == 0) rtTex = EnsureGpuTexture(static_cast<NullTexture*>(m_tex[0]));
				RtRecordDraw(m_matrix[256], u.flags[3] != 0 && (tci >> 16) == 0, u.flags[2], u.alphaRef[0], rtTex, (int)(tci & 3), direct, m_gVb, m_gIb, vbuf, ibuf, vOff, iOff, vertexOffset,
					(uint32_t)numVertices, (uint32_t)indexCount, wide, key.topology, fvf, stride, minIndex, indexCount ? indices : nullptr, vertices, u.constructClip[0] > 0.5f, u.constructClip[1]);
			}
		}
		if (g_frame == 50000)
		{
			char line[300];
			_snprintf(line, sizeof(line), "fvf %03X verts %u idx %u tex0 %s | world %.0f %.0f %.0f | zen %u zw %u blend %u cull %u | stencil %u", fvf, (unsigned)numVertices, indexCount,
				m_tex[0] ? "y" : "n", m_matrix[256][12], m_matrix[256][13], m_matrix[256][14], key.depthTest, key.depthWrite, key.blendEnable, key.cull, m_renderStates[D3DRS_STENCILENABLE]);
			g_drawTrace.push_back(line);
		}

		if (terr && TerrainSubmit(u, key, m_viewport, m_renderStates[D3DRS_STENCILREF], vbuf, ibuf, vOff, iOff, (uint32_t)indexCount, (uint32_t)numVertices, wide, vertexOffset))
			return D3D_OK;
		vkCmdBindPipeline(B.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
		VkViewport vp{ 0, 0, (float)B.passExtent.width, (float)B.passExtent.height, 0.0f, 1.0f };
		VkRect2D sc{ { 0, 0 }, B.passExtent };
		if (!pretransformed)
		{
			vp.x = (float)m_viewport.X; vp.y = (float)m_viewport.Y; vp.width = (float)m_viewport.Width; vp.height = (float)m_viewport.Height;
			vp.minDepth = m_viewport.MinZ; vp.maxDepth = m_viewport.MaxZ;
		}
		sc.offset = { (int32_t)m_viewport.X, (int32_t)m_viewport.Y };
		sc.extent = { std::min<uint32_t>(m_viewport.Width, B.passExtent.width - std::min<uint32_t>(m_viewport.X, B.passExtent.width)),
			std::min<uint32_t>(m_viewport.Height, B.passExtent.height - std::min<uint32_t>(m_viewport.Y, B.passExtent.height)) };
		vkCmdSetViewport(B.cmd, 0, 1, &vp);
		vkCmdSetScissor(B.cmd, 0, 1, &sc);
		vkCmdSetStencilReference(B.cmd, VK_STENCIL_FACE_FRONT_AND_BACK, m_renderStates[D3DRS_STENCILREF]);

		VkDescriptorBufferInfo ubo{ B.ring, uOff, sizeof(DrawUbo) };
		VkDescriptorImageInfo imgs[8];
		VkWriteDescriptorSet w[11] = {};
		VkDescriptorImageInfo depthImg{ GetSampler(1, 1, 0, 3, 3, 1), soft ? B.depthCopy->view : B.white->view, soft ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
		if (pbrSet && u.pbrShadowParams[0] > 0.5f)		// physically based draws read the sun's shadow map there
			depthImg = { GetSampler(1, 1, 0, 3, 3, 1), g_sh.map->view, VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL };
		const int stageCount = 7;		// bindings 1..7: the four stages of the fixed-function emulation (seven of the water shaders); 5..7 serve the PBR path
		w[0].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET; w[0].dstBinding = 0; w[0].descriptorCount = 1; w[0].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER; w[0].pBufferInfo = &ubo;
		for (int s = 0; s < stageCount; ++s)
		{
			GpuTexture* g = B.white;
			const DWORD* t = m_stageStates[s];
			VkSampler samp = VK_NULL_HANDLE;
			if (pbrSet && s >= 1)
			{
				// 2 normal, 3 occlusion/roughness/metallic, 4 emissive, 5 team mask (sampled like the base colour), 6 and 7 last frame's sun visibility and occlusion
				if (s <= 4)
				{
					if (pbrSet->map[s - 1]) g = EnsureGpuTexture(static_cast<NullTexture*>(pbrSet->map[s - 1]));
					t = m_stageStates[0];
				}
				else
				{
					if (s == 5 && u.pbrComp[0] > 0.5f) g = g_sh.vis;
					if (s == 6 && u.pbrComp[1] > 0.5f) g = B.ao[0];
					samp = GetSampler(2, 2, 0, 3, 3, 1);
				}
			}
			else if (s < 4 || waterKind)
				g = (m_tex[s] && (waterKind || (s < 4 && u.stage[2 * s][0] != 1) || (s == 1 && reliefOn))) ? EnsureGpuTexture(static_cast<NullTexture*>(m_tex[s])) : B.white;
			if (!g || g == B.passTarget) g = B.white;
			if (!samp)
				samp = GetSampler(t[D3DTSS_MINFILTER], t[D3DTSS_MAGFILTER], t[D3DTSS_MIPFILTER], t[D3DTSS_ADDRESSU] ? t[D3DTSS_ADDRESSU] : 1, t[D3DTSS_ADDRESSV] ? t[D3DTSS_ADDRESSV] : 1, t[D3DTSS_MAXANISOTROPY]);
			imgs[s] = { samp, g->view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
			w[1 + s].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET; w[1 + s].dstBinding = 1 + s; w[1 + s].descriptorCount = 1;
			w[1 + s].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER; w[1 + s].pImageInfo = &imgs[s];
		}
		VkDescriptorBufferInfo psUbo{ B.ring, 0, 512 };
		uint32_t writes = 1 + stageCount;
		w[writes].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET; w[writes].dstBinding = 8; w[writes].descriptorCount = 1;
		w[writes].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER; w[writes].pImageInfo = &depthImg;
		++writes;
		if (waterKind)
		{
			const VkDeviceSize pOff = ((B.ringCursor + B.uboAlign - 1) / B.uboAlign) * B.uboAlign;
			if (pOff + 512 <= B.ringLimit)
			{
				memcpy((char*)B.ringAlloc.mapped + pOff, m_psConst, 512);
				float* c = (float*)((char*)B.ringAlloc.mapped + pOff);
				// Look D2 mild water freshness (cherry-picked from branch vivid): stored in ps.c[6].y (g_refl.y), which the game leaves 0
				// and which stays disjoint from ps.c[0], ps.c[7], and ps.c[24..31] used by WATER_RT below.
				LookReadEnv();
				if (g_look.Grade() && g_look.waterFresh > 0.0f) c[6 * 4 + 1] = std::min(g_look.waterFresh, 2.0f);
				if (waterRt)
				{
					memcpy(c + 4 * 24, g_pbr.prevViewProj, 64);
					memcpy(c + 4 * 28, g_pbr.prevRect, 16);
					c[4 * 29] = g_rt.viewExposure; c[4 * 29 + 1] = (g_rt.hist && g_rt.histValid && g_rt.histFrame + 1 == g_rt.frame) ? 1.0f : 0.0f;
					c[4 * 29 + 2] = g_rt.histPixScale; c[4 * 29 + 3] = g_rt.waterMirror;
					memcpy(c + 4 * 30, g_rt.viewSun, 16);
					memcpy(c + 4 * 31, g_rt.viewSky, 12); c[4 * 31 + 3] = g_rt.waterSlope;
					memcpy(c + 4 * 7, g_rt.viewGround, 12); c[4 * 7 + 3] = 1.0f + g_rt.waterSky;		// a: 1 = trace, plus the sky's part of the mirror
					const float* V = m_matrix[2];		// rigid view matrix: the camera is -t * R^T
					for (int j = 0; j < 3; ++j) c[j] = -(V[12] * V[j * 4] + V[13] * V[j * 4 + 1] + V[14] * V[j * 4 + 2]);
					c[3] = g_rt.waterLift;
					{ static bool logged = false; if (!logged) { logged = true; Log("rt: the water traces its mirror image (kind %d, mirror %.2f, slope %.2f)", waterKind, g_rt.waterMirror, g_rt.waterSlope); } }
				}
				B.ringCursor = pOff + 512;
				psUbo.offset = pOff;
				w[writes].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET; w[writes].dstBinding = 9; w[writes].descriptorCount = 1;
				w[writes].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER; w[writes].pBufferInfo = &psUbo;
				++writes;
			}
			else
				return D3D_OK;
		}
		vkCmdPushDescriptorSetKHR(B.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, B.pipeLayout, 0, writes, w);

		VkBuffer bufs[2] = { vbuf, B.defaults };
		VkDeviceSize offs[2] = { vOff, 0 };
		vkCmdBindVertexBuffers(B.cmd, 0, 2, bufs, offs);
		if (key.rt) RtBindSet(B.cmd);
		if (indexCount)
		{
			vkCmdBindIndexBuffer(B.cmd, ibuf, iOff, wide ? VK_INDEX_TYPE_UINT32 : VK_INDEX_TYPE_UINT16);
			vkCmdDrawIndexed(B.cmd, indexCount, 1, 0, vertexOffset, 0);
		}
		else
			vkCmdDraw(B.cmd, numVertices, 1, 0, 0);
		return D3D_OK;
	}

	float m_matrix[512][16];
	D3DMATERIAL8 m_material{};
	D3DLIGHT8 m_light[8]{};
	bool m_lightOn[8] = {};
	IDirect3DBaseTexture8* m_tex[8] = {};
	NullVertexBuffer* m_vb = nullptr;
	NullIndexBuffer* m_ib = nullptr;
	GpuBuf* m_gVb = nullptr; GpuBuf* m_gIb = nullptr; UINT m_directStart = 0;		// GPU copies of the current buffers for the draw being submitted
	UINT m_stride = 0, m_baseVertex = 0;
	DWORD m_vertexShader = 0, m_pixelShader = 0;
	float m_psConst[32][4] = {};
	std::map<DWORD, int> m_psKind;		// pixel shader handle -> 1 updated river water, 2 updated sea water
};

class VkD3D : public IDirect3D8NullBase
{
public:
	NULLGFX_REFCOUNT
	STDMETHOD_(UINT, GetAdapterCount)(THIS) override { return 1; }
	STDMETHOD(GetAdapterIdentifier)(THIS_ UINT, DWORD, D3DADAPTER_IDENTIFIER8* id) override
	{
		memset(id, 0, sizeof(*id));
		strcpy(id->Driver, "vulkan"); strcpy(id->Description, "Native Vulkan backend");
		return D3D_OK;
	}
	STDMETHOD_(UINT, GetAdapterModeCount)(THIS_ UINT) override { return NullGfx_ModeCount(); }
	STDMETHOD(EnumAdapterModes)(THIS_ UINT, UINT mode, D3DDISPLAYMODE* m) override { return NullGfx_Mode(mode, m); }
	STDMETHOD(GetAdapterDisplayMode)(THIS_ UINT, D3DDISPLAYMODE* m) override { return NullGfx_GetDesktopMode(m); }
	STDMETHOD(GetDeviceCaps)(THIS_ UINT adapter, D3DDEVTYPE, D3DCAPS8* caps) override { return NullGfx_FillCaps(adapter, caps); }
	STDMETHOD(CreateDevice)(THIS_ UINT adapter, D3DDEVTYPE type, HWND focus, DWORD behavior, D3DPRESENT_PARAMETERS* pp, IDirect3DDevice8** out) override
	{
		*out = new VkDevice8(this, *pp, focus, adapter, type, behavior);
		return D3D_OK;
	}
};

} // namespace

void VkGfx_Configure(const VkGfx_Settings& s)
{
	g_cfg = s;
	if (B.ready)
	{
		g_sh.on = s.softShadows;
		g_postCfg.fxaa = s.fxaa;
		g_postCfg.bloomIntensity = s.bloom ? 0.16f : 0.0f;
		g_postCfg.aoStrength = s.ambientOcclusion ? 0.85f : 0.0f;
	}
	g_cloud.clouds = s.clouds; g_cloud.shadows = s.cloudShadows; g_cloud.base = s.cloudBase; g_cloud.thickness = std::max(s.cloudThickness, 10.0f);
	g_cloud.coverage = s.cloudCoverage; g_cloud.density = s.cloudDensity; g_cloud.speed = s.cloudSpeed; g_cloud.shadowStrength = s.cloudShadowStrength;
	if (const char* e = getenv("GENERALS_LIGHTS")) g_cfg.dynamicLights = e[0] != '0';
	if (const char* e = getenv("GENERALS_SHADOWQ")) g_cfg.shadowQuality = atoi(e);
	if (const char* e = getenv("GENERALS_AOHALF")) g_cfg.aoHalfResolution = e[0] != '0';
	if (const char* e = getenv("GENERALS_LIGHTSTRENGTH")) g_cfg.dynamicLightStrength = (float)atof(e);
	if (const char* e = getenv("GENERALS_PIXELLIGHT")) g_cfg.pixelLighting = e[0] != '0';
	if (const char* e = getenv("GENERALS_ANISO")) g_cfg.anisotropy = atoi(e);
}
void VkGfx_SetFillLight(int index, const float toLight[3], const float diffuse[3])
{
	if (index < 1 || index > 2) return;
	float* d = g_fx.fill[index - 1];
	const float len = sqrtf(toLight[0] * toLight[0] + toLight[1] * toLight[1] + toLight[2] * toLight[2]);
	for (int i = 0; i < 3; ++i) { d[i] = len > 1e-5f ? toLight[i] / len : 0.0f; d[4 + i] = diffuse[i]; }
}

void VkGfx_SetSceneLighting(const float ambient[3], const float diffuse[3])
{
	for (int i = 0; i < 3; ++i) { g_fx.ambient[i] = ambient[i]; g_fx.diffuse[i] = diffuse[i]; }
}
void VkGfx_SetGameTime(float seconds) { g_gameTime = seconds; }
void VkGfx_SetSceneReferred(int on)
{
	ToneReadEnv();
	if (g_tone.requested != on) Log("tone: %s chain requested by the game%s", on ? "scene referred" : "stock", g_tone.forced >= 0 ? " (GENERALS_TONEMAP overrides it)" : "");
	g_tone.requested = on;
}
void VkGfx_SetEnvironment(float emissiveLevel, float snow)
{
	static const char* const forcedLevel = getenv("GENERALS_PBR_NIGHT");		// development: 0..1 overrides the emissive level of the time of day
	static const char* const forcedSnow = getenv("GENERALS_PBR_SNOW");		// development: 0..1 overrides the snow cover of the weather
	g_pbr.emissiveLevel = forcedLevel ? (float)atof(forcedLevel) : emissiveLevel;
	g_pbr.snow = forcedSnow ? (float)atof(forcedSnow) : snow;
}
void VkGfx_ScorchRelief(float strength) { g_scorchRelief = strength; }
void VkGfx_ClearDynamicLights() { g_fx.lights.clear(); g_fx.testAdded = false; g_vfx.lights.clear(); }
void VkGfx_RequestScreenshot(const char* path) { if (path) g_shotPath = path; }
bool VkGfx_StreamOpen(const char* path, int frames) { return StreamOpenImpl(path, frames); }
void VkGfx_StreamFrame() { StreamFrameImpl(); }
void VkGfx_StreamClose() { StreamCloseImpl(); }
void VkGfx_SetPngWriter(VkGfx_PngWriterFn fn) { g_pngWriter = fn; }
void VkGfx_AddDynamicLight(const float pos[3], const float color[3], float range)
{
	if (g_fx.lights.size() >= 64 || range <= 0.0f) return;
	DynLight l;
	for (int i = 0; i < 3; ++i) { l.pos[i] = pos[i]; l.color[i] = color[i]; }
	l.range = range;
	g_fx.lights.push_back(l);
}
void VkGfx_SetEffectToggles(bool soft, bool ao, bool bloom, bool fxaa)
{
	g_cfg.softShadows = soft; g_cfg.ambientOcclusion = ao; g_cfg.bloom = bloom; g_cfg.fxaa = fxaa;
	g_sh.on = soft; g_postCfg.fxaa = fxaa; g_postCfg.bloomIntensity = bloom ? 0.16f : 0.0f; g_postCfg.aoStrength = ao ? 0.85f : 0.0f;
}
void VkGfx_SetMoreEffectToggles(bool lights, bool pixel, bool aniso, bool clouds, bool cloudShadows)
{
	g_cfg.dynamicLights = lights; g_cfg.pixelLighting = pixel; g_cfg.anisotropy = aniso ? 16 : 0;
	g_cloud.clouds = clouds; g_cloud.shadows = cloudShadows;
}
void VkGfx_SetAnisotropy(int anisotropy) { g_cfg.anisotropy = std::max(0, std::min(anisotropy, 16)); }
bool VkGfx_CloudShadowsReplaceGameClouds() { return B.ready && B.postOn && g_cloud.shadows; }
void VkGfx_SetObjectColor(unsigned int rgb) { g_pbr.objectColor = rgb; }
void VkGfx_SetObjectSnow(bool snow) { g_pbr.objectSnow = snow; }
void VkGfx_SetObjectConstructClip(bool on, float maxZ, float minZ, float band)
{
	g_pbr.constructClip = on; g_pbr.constructMaxZ = maxZ; g_pbr.constructMinZ = minZ; g_pbr.constructBand = band;
}
void VkGfx_SetPbrMaps(IDirect3DBaseTexture8* baseColour, IDirect3DBaseTexture8* normal, IDirect3DBaseTexture8* occlusionRoughnessMetallic,
	IDirect3DBaseTexture8* emissive, IDirect3DBaseTexture8* teamMask)
{
	if (!B.ready || !baseColour)
		return;
	NullTexture* t = static_cast<NullTexture*>(baseColour);
	PbrSet* set = (PbrSet*)t->m_pbr;
	if (!set)
	{
		set = new PbrSet();
		t->m_pbr = set;
	}
	IDirect3DBaseTexture8* in[4] = { normal, occlusionRoughnessMetallic, emissive, teamMask };
	for (int i = 0; i < 4; ++i)
		if (set->map[i] != in[i])
		{
			if (in[i]) in[i]->AddRef();
			if (set->map[i]) set->map[i]->Release();
			set->map[i] = in[i];
		}
	// colour maps are sampled as sRGB; a copy that was already uploaded in the plain format is replaced at its next use
	IDirect3DBaseTexture8* colour[2] = { baseColour, emissive };
	for (IDirect3DBaseTexture8* c : colour)
		if (NullTexture* nt = static_cast<NullTexture*>(c))
			if (!nt->m_srgb) { nt->m_srgb = true; nt->m_dirty = true; }
}
bool VkGfx_NativeActive() { return B.ready; }
// remake effects (gfx_vk_vfx.inl)
VkGfx_VfxTexture VkGfx_VfxCreateTexture(const void* dds, size_t bytes) { return VfxCreateTexture((const uint8_t*)dds, bytes); }
VkGfx_VfxTexture VkGfx_VfxCreateTextureLegacy(const void* dds, size_t bytes, bool srgb, unsigned maxSize) { return VfxCreateTextureLegacy((const uint8_t*)dds, bytes, srgb, maxSize); }
void VkGfx_VfxSubmit(int layer, const VkGfx_VfxMaterial& material, const VkGfx_VfxVertex* vertices, int vertexCount, const unsigned short* indices, int indexCount)
{
	VfxSubmit(layer, material, vertices, vertexCount, indices, indexCount);
}
void VkGfx_VfxDraw(int layer)
{
	// lights without a single quad still have to reach the scene
	if (layer == 1 && B.ready && B.postOn && B.stage == 0 && !B.curTarget && B.hdr && B.projCaptured && EventLightsWanted() && !B.lightingApplied && B.scene3D && (B.rendering || B.depthLoaded))
		ApplyLightingMidFrame();
	VfxDraw(layer);
}
bool VkGfx_VfxActive() { return B.ready && B.postOn && B.hdr && B.stage == 0 && !B.curTarget; }
void VkGfx_VfxBeginInterleave()
{
	static const bool off = getenv("GENERALS_VFX_SORT") && atoi(getenv("GENERALS_VFX_SORT")) == 0;
	g_vfx.interleave = !off && !g_vfx.batches[1].empty();
	{ static unsigned calls = 0; if (++calls % 600 == 1) Log("effects: sorting with the game's particles %s (%u batches)", g_vfx.interleave ? "on" : "off", (unsigned)g_vfx.batches[1].size()); }
}
int VkGfx_AddEventLight(const VkGfx_EventLight& light)
{
	if (g_vfx.lights.size() >= 32 || light.range <= 0.0f) return -1;
	g_vfx.lights.push_back(light);
	return (int)g_vfx.lights.size() - 1;
}
void VkGfx_GetSunDirection(float towardsSun[3])
{
	float s[3] = { g_sh.sun[0], g_sh.sun[1], g_sh.sun[2] };
	Norm3(s);
	memcpy(towardsSun, s, 12);
}
void VkGfx_SetEventExposure(float scale, const float flash[3], float shoulder)
{
	g_vfx.exposure = std::min(std::max(scale, 0.02f), 4.0f);
	g_vfx.shoulder = std::min(std::max(shoulder, 0.0f), 1.0f);
	for (int i = 0; i < 3; ++i) g_vfx.flash[i] = flash ? std::max(flash[i], 0.0f) : 0.0f;
}
// terrain materials (gfx_vk_terrain.inl)
bool VkGfx_TerrainLoad(const VkGfx_TerrainMap& map) { return TerrainLoad(map); }
void VkGfx_TerrainUnload() { TerrainUnload(); }
void VkGfx_TerrainTimingMark(int which) { if (B.ready && (which == 0 || which == 1)) TerrTimingMark(which); }
bool VkGfx_TerrainActive() { return g_terr.ready; }
void VkGfx_TerrainPass(bool on, const float* classicFlatLight, const float* terrainSun)
{
	g_terr.pass = on;
	if (on && classicFlatLight) memcpy(g_terr.classicLight, classicFlatLight, 12);
	if (on && terrainSun) memcpy(g_terr.mapSun, terrainSun, 12);
}

void VkGfx_SetX11Window(void* display, unsigned long window)
{
	// Linux: the X11 connection and window the surface is made for (PAL_Window owns both).
	B.xlibDisplay = display;
	B.xlibWindow = window;
	B.waylandDisplay = nullptr;
	B.waylandSurface = nullptr;
}

void VkGfx_SetWaylandWindow(void* display, void* surface)
{
	// Linux: the Wayland display and wl_surface the swapchain presents into (PAL_Window owns both).
	B.waylandDisplay = display;
	B.waylandSurface = surface;
	B.xlibDisplay = nullptr;
	B.xlibWindow = 0;
}

bool VkGfx_Requested()
{
	char value[32] = {};
	DWORD n = GetEnvironmentVariableA("GENERALS_GFX", value, sizeof(value));
	if (n > 0 && n < sizeof(value))
		return _stricmp(value, "vulkan") == 0;		// explicit choice from the environment
	if (g_cfg.classic)
		return false;
	// the enhanced renderer needs a Vulkan 1.3 capable driver; without one the classic path is used
	HMODULE lib = LoadLibraryA(VKGFX_LIBRARY_NAME);
	if (!lib)
		return false;
	typedef VkResult (VKAPI_PTR *PFN_ver)(uint32_t*);
	PFN_ver ver = (PFN_ver)GetProcAddress(lib, "vkEnumerateInstanceVersion");
	uint32_t v = 0;
	const bool ok = ver && ver(&v) == VK_SUCCESS && v >= VK_MAKE_API_VERSION(0, 1, 3, 0);
	FreeLibrary(lib);
	return ok;
}

IDirect3D8* WINAPI VkGfx_Direct3DCreate8(UINT)
{
	g_nullGfxAdvertiseShaders = false;
	return new VkD3D();
}

// Scene boundaries, called by the engine around the 3D views (W3DDisplay::draw): everything in between is drawn into the HDR image and goes
// through the post processing chain; the interface drawn afterwards goes straight onto the swapchain and stays sharp.
void VkGfx_BeginScene3D(float sunX, float sunY, float sunZ)
{
	// The sun of the shadow map and of the physically based shading. It follows the map: the direction of the map's first object light, with the
	// elevation kept between 35 and 75 degrees. (Maps light their objects from as low as 15 degrees. The original stencil shadows cap their length,
	// a shadow map cannot, and a sun that low leaves half of a base in shadow.)
	// Options.ini SunAzimuth / SunElevation, or GENERALS_SUN="azimuth,elevation" in degrees, fix the sun instead; GENERALS_SUN=map follows the map
	// whatever the options say; GENERALS_SUN=random picks one direction per launch, 35 to 62 degrees high.
	{
		static int mode = -1;		// 0 follow the map, 1 fixed
		static float fixedAz = 135.0f, fixedEl = 45.0f;
		if (mode < 0)
		{
			mode = 0;
			if (g_cfg.sunAzimuth >= 0.0f) { mode = 1; fixedAz = g_cfg.sunAzimuth; if (g_cfg.sunElevation >= 0.0f) fixedEl = g_cfg.sunElevation; }
			if (const char* e = getenv("GENERALS_SUN"))
			{
				float a = 0, b = 0;
				if (sscanf(e, "%f,%f", &a, &b) == 2) { mode = 1; fixedAz = a; fixedEl = b; }
				else if (_stricmp(e, "map") == 0) mode = 0;
				else if (_stricmp(e, "random") == 0)
				{
					srand((unsigned)GetTickCount() ^ (unsigned)GetCurrentProcessId() * 2654435761u);
					mode = 1; fixedAz = (float)(rand() % 3600) * 0.1f; fixedEl = 35.0f + (float)(rand() % 270) * 0.1f;
				}
			}
		}
		const float rad = 3.14159265f / 180.0f;
		float az = fixedAz * rad, el = fixedEl * rad;
		const float len = sqrtf(sunX * sunX + sunY * sunY + sunZ * sunZ);
		if (len > 1e-4f) { g_fx.mapSun[0] = sunX / len; g_fx.mapSun[1] = sunY / len; g_fx.mapSun[2] = sunZ / len; }
		if (mode == 0 && len > 1e-4f)
		{
			az = atan2f(sunY, sunX);
			el = asinf(std::min(std::max(sunZ / len, -1.0f), 1.0f));
			el = std::min(std::max(el, 35.0f * rad), 75.0f * rad);
		}
		g_sh.sun[0] = cosf(el) * cosf(az); g_sh.sun[1] = cosf(el) * sinf(az); g_sh.sun[2] = sinf(el);
		if (!g_sh.haveSun)
			Log("sun: %s, azimuth %.1f elevation %.1f (map light towards %.3f %.3f %.3f)", mode == 0 ? "follows the map" : "fixed", az / rad, el / rad, sunX, sunY, sunZ);
		g_sh.haveSun = true;
	}
	// what the previous frame left behind for the physically based draws of this one: its camera, sun visibility and ambient occlusion images
	if (B.haveProj && B.extent.width && B.extent.height)
	{
		Multiply(B.lastView, B.lastProj, g_pbr.prevViewProj);
		g_pbr.prevRect[0] = B.lastViewport[0] / (float)B.extent.width; g_pbr.prevRect[1] = B.lastViewport[1] / (float)B.extent.height;
		g_pbr.prevRect[2] = B.lastViewport[2] / (float)B.extent.width; g_pbr.prevRect[3] = B.lastViewport[3] / (float)B.extent.height;
	}
	g_pbr.prevVis = g_pbr.lastVis && B.haveProj; g_pbr.prevAo = g_pbr.lastAo && B.haveProj;
	g_pbr.lastVis = false; g_pbr.lastAo = false; g_pbr.drawsThisFrame = 0;
	{
		// Halton (2, 3) points, 8 of them: the offsets of the frames that the temporal anti-aliasing blends
		static const float kHalton[8][2] = { { 0.5f, 0.3333f }, { 0.25f, 0.6667f }, { 0.75f, 0.1111f }, { 0.125f, 0.4444f }, { 0.625f, 0.7778f }, { 0.375f, 0.2222f }, { 0.875f, 0.5556f }, { 0.0625f, 0.8889f } };
		++B.taaFrame;
		B.jitter[0] = g_taaOn ? kHalton[B.taaFrame & 7][0] - 0.5f : 0.0f; B.jitter[1] = g_taaOn ? kHalton[B.taaFrame & 7][1] - 0.5f : 0.0f;
	}
	MotionFrameEnd();
	LampsFrameEnd();
	g_sh.casters.clear();
	B.projCaptured = false;
	if (!B.ready || !B.postOn || !B.hdr || B.stage == 0) return;
	EndPass();
	B.stage = 0; B.scene3D = true; B.colorLoaded = false; B.depthLoaded = false; B.depthCopyDone = false; B.lightingApplied = false; B.lightingDone = false;
}
bool VkGfx_ShadowMapsActive() { return g_sh.on && B.postOn && B.ready; }
void VkGfx_SuppressSceneDraws(bool s) { g_sh.suppress = s; }
// GENERALS_RT: objects just outside the view go into the frame's TLAS only (W3DScene::Customized_Render)
bool VkGfx_RtNearbyCasters(float towardsSun[3], float* aoReach, float* maxShadowReach)
{
	if (!RtShadows() || !g_rt.nearby || !g_sh.haveSun) return false;
	float s[3] = { g_sh.sun[0], g_sh.sun[1], g_sh.sun[2] };
	Norm3(s);
	towardsSun[0] = s[0]; towardsSun[1] = s[1]; towardsSun[2] = s[2];
	*aoReach = RtAo() ? (g_rt.aoRadius > 0.0f ? g_rt.aoRadius : g_postCfg.aoRadius) : 0.0f;
	*maxShadowReach = g_rt.nearbyReach;
	return true;
}
bool VkGfx_LampsNearby(float* reach) { return LampsOffscreen(reach); }
void VkGfx_RtCastersOnly(bool on, int objects, int candidates)
{
	g_rtOnly = on && (RtActive() || LampsWanted());
	if (!on)
	{
		// totals over 120 passes in the log
		static uint64_t passes = 0, sumObjects = 0, sumCandidates = 0, sumDraws = 0, sumCalls = 0;
		++passes; sumObjects += (uint64_t)objects; sumCandidates += (uint64_t)candidates; sumDraws += g_rt.nearbyDraws; sumCalls += g_rt.nearbyCalls;
		g_rt.nearbyCalls = 0;
		static const bool every = getenv("GENERALS_RT_NEARBY_LOG") != nullptr;
		if (every) Log("rt: frame %u: %d of %d objects outside the view, %u draws", g_rt.frame, objects, candidates, g_rt.nearbyDraws);
		if (passes % 120 == 0)
			Log("rt: objects outside the view, per frame (120 frames): %.1f of %.1f candidates drawn into the TLAS only, %.1f draws (%.1f submitted)",
				sumObjects / 120.0, sumCandidates / 120.0, sumDraws / 120.0, sumCalls / 120.0);
		if (passes % 120 == 0) sumObjects = sumCandidates = sumDraws = sumCalls = 0;
	}
}
int VkGfx_RayTracingMode() { return RtActive() ? g_rt.mode : (g_rt.capable ? 0 : -1); }
void VkGfx_SoftDraws(bool soft) { g_softDraw = soft; }
bool VkGfx_SoftDrawsActive() { return g_softDraw; }
void VkGfx_EndScene3D()
{
	if (!B.ready || !B.postOn || B.stage != 0) return;
	if (!RunPostProcess()) { B.stage = 1; B.scene3D = false; }
}

#else	// no Vulkan headers in this configuration

void VkGfx_Configure(const VkGfx_Settings&) {}
void VkGfx_SetEffectToggles(bool, bool, bool, bool) {}
void VkGfx_SetMoreEffectToggles(bool, bool, bool, bool, bool) {}
void VkGfx_SetAnisotropy(int) {}
bool VkGfx_CloudShadowsReplaceGameClouds() { return false; }
void VkGfx_SetObjectColor(unsigned int) {}
void VkGfx_SetObjectSnow(bool) {}
void VkGfx_SetObjectConstructClip(bool, float, float, float) {}
void VkGfx_SetPbrMaps(IDirect3DBaseTexture8*, IDirect3DBaseTexture8*, IDirect3DBaseTexture8*, IDirect3DBaseTexture8*, IDirect3DBaseTexture8*) {}
bool VkGfx_NativeActive() { return false; }
bool VkGfx_TerrainLoad(const VkGfx_TerrainMap&) { return false; }
void VkGfx_TerrainUnload() {}
void VkGfx_TerrainTimingMark(int) {}
bool VkGfx_TerrainActive() { return false; }
void VkGfx_TerrainPass(bool, const float*, const float*) {}
bool VkGfx_Requested() { return false; }
IDirect3D8* WINAPI VkGfx_Direct3DCreate8(UINT) { return nullptr; }
void VkGfx_BeginScene3D(float, float, float) {}
bool VkGfx_ShadowMapsActive() { return false; }
void VkGfx_SuppressSceneDraws(bool) {}
bool VkGfx_RtNearbyCasters(float*, float*, float*) { return false; }
void VkGfx_RtCastersOnly(bool, int, int) {}
bool VkGfx_LampsNearby(float*) { return false; }
int VkGfx_RayTracingMode() { return -1; }
void VkGfx_SoftDraws(bool) {}
bool VkGfx_SoftDrawsActive() { return false; }
void VkGfx_EndScene3D() {}
void VkGfx_SetSceneLighting(const float*, const float*) {}
void VkGfx_SetFillLight(int, const float*, const float*) {}
void VkGfx_SetGameTime(float) {}
void VkGfx_SetEnvironment(float, float) {}
void VkGfx_SetSceneReferred(int) {}
void VkGfx_ScorchRelief(float) {}
void VkGfx_ClearDynamicLights() {}
void VkGfx_SetX11Window(void*, unsigned long) {}
void VkGfx_SetWaylandWindow(void*, void*) {}
void VkGfx_RequestScreenshot(const char*) {}
bool VkGfx_StreamOpen(const char*, int) { return false; }
void VkGfx_StreamFrame() {}
void VkGfx_StreamClose() {}
void VkGfx_SetPngWriter(VkGfx_PngWriterFn) {}
void VkGfx_AddDynamicLight(const float*, const float*, float) {}
VkGfx_VfxTexture VkGfx_VfxCreateTexture(const void*, size_t) { return 0; }
VkGfx_VfxTexture VkGfx_VfxCreateTextureLegacy(const void*, size_t, bool, unsigned) { return 0; }
void VkGfx_VfxSubmit(int, const VkGfx_VfxMaterial&, const VkGfx_VfxVertex*, int, const unsigned short*, int) {}
void VkGfx_VfxDraw(int) {}
void VkGfx_VfxBeginInterleave() {}
bool VkGfx_VfxActive() { return false; }
int VkGfx_AddEventLight(const VkGfx_EventLight&) { return -1; }
void VkGfx_SetEventExposure(float, const float*, float) {}
void VkGfx_GetSunDirection(float* s) { s[0] = 0.0f; s[1] = 0.0f; s[2] = 1.0f; }

#endif

