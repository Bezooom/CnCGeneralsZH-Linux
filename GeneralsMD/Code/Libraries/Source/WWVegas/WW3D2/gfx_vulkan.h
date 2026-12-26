#pragma once

// Native Vulkan backend (experimental): see gfx_vulkan.cpp. Selected by setting the environment variable GENERALS_GFX=vulkan.

#include "gfx_d3d8_map.h"
#include "vk_engine_hooks.h"		// engine-facing hooks, plain C++ types only

bool VkGfx_Requested();
// Linux: the X11 display connection and window the swapchain presents into (PAL_Window owns both).
// Call before the device is created; not needed with GENERALS_OFFSCREEN=1.
void VkGfx_SetX11Window(void* display, unsigned long window);
void VkGfx_SetWaylandWindow(void* display, void* surface);
IDirect3D8* WINAPI VkGfx_Direct3DCreate8(UINT sdkVersion);
// Benchmark films as video (ZH_BENCH_FILM_VIDEO): frames asked for with VkGfx_StreamFrame() are read back without waiting and piped as an
// uncompressed AVI into an encoder process (ZH_BENCH_FFMPEG, default ffmpeg.exe on the PATH; ZH_BENCH_FILM_ENCODER, default h264_nvenc).
bool VkGfx_StreamOpen(const char* path, int frames);
void VkGfx_StreamFrame();		// the next presented frame goes into the stream
void VkGfx_StreamClose();		// waits for the frames in flight and for the encoder
void VkGfx_RequestScreenshot(const char* path);		// the next presented frame is saved as a BMP (or PNG when path ends with .png and a PNG writer is registered)
typedef bool (*VkGfx_PngWriterFn)(const char* path, int width, int height, const unsigned char* rgb);
void VkGfx_SetPngWriter(VkGfx_PngWriterFn fn);
// Remake assets (docs/REMAKE_ASSETS.md). The companion maps of a physically based texture set are attached to its base colour texture; any of
// them may be null. Draws whose stage 0 texture has companions are shaded with the metallic-roughness model instead of the fixed-function emulation.
void VkGfx_SetPbrMaps(IDirect3DBaseTexture8* baseColour, IDirect3DBaseTexture8* normal, IDirect3DBaseTexture8* occlusionRoughnessMetallic,
	IDirect3DBaseTexture8* emissive, IDirect3DBaseTexture8* teamMask);

// Remake effects (docs/REMAKE_EFFECTS.md). The effect runtime (W3DRemakeFx.cpp) hands over, every frame, the quads and meshes of the running
// effects in world space and the lights they throw; the renderer draws them with its effect shader (gfx_vfx.vert / .frag) at two points of
// the frame: layer 0 (decals) with the opaque scene, layer 1 (everything see-through) after the scene's own particles. Layer 2 holds
// distortion quads (VKGFX_VFX_DISTORT: heat haze, shock fronts): drawn last, they bend the scene drawn so far (a copy of it).
typedef int VkGfx_VfxTexture;		// 0 = none
// A DDS file with a DX10 header in memory: BC7, BC5, BC4, RGBA8 or RGBA16F, with or without mip levels. Returns 0 when it cannot be used.
VkGfx_VfxTexture VkGfx_VfxCreateTexture(const void* dds, size_t bytes);
// a DDS with the legacy header (DXT1, DXT5: the texture sets of remake models); levels wider than maxSize (0: none) are left out
VkGfx_VfxTexture VkGfx_VfxCreateTextureLegacy(const void* dds, size_t bytes, bool srgb, unsigned maxSize);
enum { VKGFX_VFX_FLIPBOOK = 0, VKGFX_VFX_SPRITE = 1, VKGFX_VFX_SPRITE_ADD = 2, VKGFX_VFX_CLOUD_SHADOW = 3, VKGFX_VFX_DECAL = 4, VKGFX_VFX_BEAM = 5, VKGFX_VFX_SCAR = 6, VKGFX_VFX_DISTORT = 7 };
struct VkGfx_VfxMaterial
{
	int kind = VKGFX_VFX_SPRITE;
	VkGfx_VfxTexture tex[6] = {};		// flipbook: light maps A, light maps B, colour, motion vectors, emissive ramp, emissive index (optional, BC4;
									// without it the alpha of light maps B). Sprite: colour. Decal: base colour, normal, roughness, emissive
	float gridX = 1.0f, gridY = 1.0f;	// cells of the atlas
	float mvScale = 0.0f, lightScale = 1.0f;
	float exposure = 1.0f;				// lit colour of the set against the other sets (black smoke is graded darker than dust)
	bool clampUv = true;
	bool modelSet = false;				// decal: textures of a remake model set (normal X in alpha, Y in green; occlusion, roughness, metal)
};
struct VkGfx_VfxVertex
{
	float pos[3];
	float uv[2];
	float frame[4];		// flipbook: frame, next frame, blend, 1 = mirrored
	float tint[4];		// rgb (linear), alpha
	float params[4];	// emissive gain or additive intensity, soft distance, light gain of a lit sprite, index of the event light that does not light it (-1)
	float right[3];		// axes of the quad in world space
	float up[3];
};
// indices null: the vertices are quads (4 each: top left, top right, bottom right, bottom left). Draws of layer 1 are drawn in the order they are
// submitted: the caller sorts back to front.
void VkGfx_VfxSubmit(int layer, const VkGfx_VfxMaterial& material, const VkGfx_VfxVertex* vertices, int vertexCount, const unsigned short* indices = nullptr, int indexCount = 0);
void VkGfx_VfxDraw(int layer);		// called by the scene; draws what was submitted for that layer and forgets it
// Layer 1 was submitted before the game draws its own particles: from now on every blended particle draw first draws the remake batches that lie
// farther from the camera (the two kinds of particles sort together); VkGfx_VfxDraw(1) afterwards draws what is left. GENERALS_VFX_SORT=0: off.
void VkGfx_VfxBeginInterleave();
bool VkGfx_VfxActive();				// the native renderer is drawing the 3D scene into its HDR image (effects can be drawn)
// A light thrown by an effect, in the units of the effect recipes: colour is the value of the recipe's curve. On the scene it falls off with the
// square of the distance (sceneGain: what a white surface facing it shows at distance 1, per unit of colour); on particles as
// colour * spriteGain / (1 + (distance / spriteRadius)^2). Returns its index for VkGfx_VfxVertex::params[3], or -1.
struct VkGfx_EventLight
{
	float pos[3] = {};
	float color[3] = {};
	float sceneGain = 600.0f, range = 400.0f;
	float spriteGain = 0.5f, spriteRadius = 22.0f;
	float spriteCap = 0.0f;			// soft limit of its light on effect particles, in sunlit irradiance (0: none, GENERALS_VFX_LIGHT_CAP)
	bool shadow = false;
};
int VkGfx_AddEventLight(const VkGfx_EventLight& light);
// Exposure of the whole scene (1 = unchanged; a very bright event closes the camera) and a flash added to it (linear, where sunlit white is 1).
// shoulder (0..1): highlights are compressed with a long shoulder while bright effects are on screen.
void VkGfx_SetEventExposure(float scale, const float flash[3], float shoulder = 0.0f);

// Terrain materials (docs/TERRAIN_MATERIALS.md). Once per map the engine hands over which terrain classes lie in every height map cell and the
// files of their materials; the height map draws issued between VkGfx_TerrainPass(true) and (false) are then drawn from those materials.
struct VkGfx_TerrainLayer
{
	const char* baseColourHeight = nullptr;				// BC7 sRGB DDS: base colour, height in alpha
	const char* normalRoughnessOcclusion = nullptr;		// BC7 DDS: normal X, normal Y (OpenGL, +Y up), roughness, ambient occlusion
	const char* baseColourHeightB = nullptr;			// second variation of the same material, or null
	const char* normalRoughnessOcclusionB = nullptr;
	float repeatDistance = 80.0f;						// world units one tile covers
	float reliefAmplitude = 0.0f;						// world units between the lowest and the highest point of the height map
	unsigned flags = 1;									// 1 may be laid stochastically, 2 regular pattern (axis aligned, unshifted), 4 cliff
	// what the material shows from the game camera (tools/terrain_pack_looks.csv)
	const char* meso = nullptr;							// BC7 DDS of the size of the normal maps: normal X, Y, value, mask (tools/terrain_meso.py), or null
	float mesoRepeat = 240.0f;							// world units one tile of the meso map covers
	float mesoNormal = 0.0f, mesoValue = 0.0f;			// strength of its relief and of its light / dark pattern
	float patch = 0.0f;									// 0 = the meso map lies everywhere, 1 = only in patches
	float macro = 1.0f, macroHue = 1.0f;				// large scale variation of brightness and of hue, relative to the default
	int kind = 0;										// 0 other, 1 sand, 2 grass, 3 snow, 4 rock, 5 dirt and gravel, 6 man made
};
struct VkGfx_TerrainMap
{
	int width = 0, height = 0;				// vertices of the height map
	float originX = 0.0f, originY = 0.0f;	// world position of vertex (0,0)
	float cellSize = 10.0f;					// world units per cell
	const unsigned char* cells = nullptr;	// width*height*4, per cell: layer of the base, blend and extra blend class; corner masks (low 4 bits: blend, high 4 bits: extra blend; bit i = corner i: (x,y) (x+1,y) (x+1,y+1) (x,y+1))
	const unsigned char* aux = nullptr;		// width*height*4, per vertex: surface normal x and y as (n*127+128), border wobble 0..255, open sky over the height field 0..255
	const unsigned char* aux2 = nullptr;	// width*height*4, per vertex: level of the water over or next to it in height map steps (0 = none), wear of a road nearby 0..255, 255 inside a water area, 1 unused; may be null
	float heightScale = 0.625f;				// world units per height map step
	int layerCount = 0;
	const VkGfx_TerrainLayer* layers = nullptr;
};
bool VkGfx_TerrainLoad(const VkGfx_TerrainMap& map);	// false: nothing was loaded, the classic terrain is drawn
void VkGfx_TerrainUnload();
