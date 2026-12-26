#pragma once

// Engine-facing hooks of the native Vulkan renderer, implemented in WW3D2/gfx_vulkan.cpp.
// Plain C++ signatures only: gfx_vulkan.h pulls in the Direct3D 8 types, which would clash with
// ww3d_d3d9.h in the game code. gfx_vulkan.h includes this header, so the two declarations stay
// identical.

// Settings from Options.ini, set by the engine before the renderer starts. Environment variables (GENERALS_GFX, GENERALS_POST, GENERALS_SHADOWS, ...) still override them.
struct VkGfx_Settings
{
	bool classic = false;			// GraphicsMode = classic: original rendering through Direct3D 8 / DXVK
	bool postProcessing = true;		// bloom, colour grading, ambient occlusion
	bool bloom = true, ambientOcclusion = true, fxaa = true, softShadows = true;
	float sunAzimuth = -1.0f, sunElevation = -1.0f;		// degrees; negative = random for every launch
	// volumetric clouds (Options.ini keys Clouds, CloudShadows, CloudBase, CloudThickness, CloudCoverage, CloudDensity, CloudSpeed, CloudShadowStrength)
	bool clouds = false;				// visible clouds (off by default: cloud shadows are always on) when the camera is above the cloud layer
	bool cloudShadows = true;		// moving cloud shadows on the ground (replace the game's cloud texture)
	float cloudBase = 350.0f;		// height of the underside of the cloud layer (world units, the ground is mostly between 0 and 100)
	float cloudThickness = 120.0f;
	float cloudCoverage = 0.20f;		// 0 clear sky .. 1 overcast
	float cloudDensity = 0.85f;		// opacity of the clouds
	float cloudSpeed = 1.0f;			// drift speed
	float cloudShadowStrength = 0.85f;
	// Options.ini keys DynamicLights, DynamicLightStrength, AnisotropicFiltering, PixelLighting, SpecularStrength
	int shadowQuality = 1;			// 2 high (4096 shadow map, full filtering), 1 medium (2048 map, the default), 0 low (2048 map, fewer filter taps)
	bool aoHalfResolution = true;	// ambient occlusion at half resolution
	bool dynamicLights = true;		// explosions and other light pulses of the game light their surroundings (screen space)
	float dynamicLightStrength = 1.0f;
	int anisotropy = 16;				// anisotropic texture filtering, 0 or 1 = off
	bool pixelLighting = true;		// per pixel lighting of units and buildings with a soft sun highlight and rim light
	float specularStrength = 0.30f;
	// Options.ini key RayTracing (docs/RAYTRACING.md): off, shadows (ray traced sun shadows), on (and ray traced occlusion), reflections, bounce;
	// -1 = not set: on where the device can trace rays. The environment variable GENERALS_RT overrides it. Read once, when the device is made.
	int rayTracing = -1;
};

void VkGfx_SetEffectToggles(bool softShadows, bool ambientOcclusion, bool bloom, bool fxaa);		// the options menu check boxes, applied live
void VkGfx_SetMoreEffectToggles(bool lights, bool pixelLighting, bool anisotropy, bool clouds, bool cloudShadows);		// options menu, applied live
void VkGfx_SetAnisotropy(int anisotropy);		// anisotropic samples (0 or 1 = off, up to 16), applied live
bool VkGfx_CloudShadowsReplaceGameClouds();		// the game's own cloud texture on the terrain is switched off
void VkGfx_Configure(const VkGfx_Settings& s);		// may also be called while the game runs: the effect settings are applied live
bool VkGfx_NativeActive();				// true when the native renderer is the one in use
void VkGfx_BeginScene3D(float sunX, float sunY, float sunZ);
bool VkGfx_ShadowMapsActive();
void VkGfx_SoftDraws(bool soft);			// following draws are particles: the native renderer fades them where they meet geometry
bool VkGfx_SoftDrawsActive();
void VkGfx_SuppressSceneDraws(bool suppress);		// the engine's own shadow draws to the back buffer are dropped while set
// Ray tracing (GENERALS_RT, docs/RAYTRACING.md). Objects just outside the view also go into the frame's acceleration structure, so that they
// shadow into it: when VkGfx_RtNearbyCasters() is true the scene draws them between VkGfx_RtCastersOnly(true) and (false), and those draws
// are not rasterised. towardsSun: unit direction; aoReach: occlusion ray length (world units); maxShadowReach: how far a shadow is followed.
bool VkGfx_RtNearbyCasters(float towardsSun[3], float* aoReach, float* maxShadowReach);
void VkGfx_RtCastersOnly(bool on, int objects = 0, int candidates = 0);		// the counts (when switching off) go into the log
// Lamps of the remade models at night (docs/REMAKE_ASSETS.md "Lamps at night"): true when structures just outside the view are wanted for
// their lamps (drawn between VkGfx_RtCastersOnly(true) and (false), not rasterised); reach: how far a lamp's light goes.
bool VkGfx_LampsNearby(float* reach);
int VkGfx_RayTracingMode();		// -1 the device cannot trace rays, 0 off, 1 sun shadows, 2 + occlusion, 3 + reflections, 4 + one bounce
void VkGfx_EndScene3D();
void VkGfx_SetSceneLighting(const float ambient[3], const float diffuse[3]);
void VkGfx_SetFillLight(int index, const float toLight[3], const float diffuse[3]);	// the map's object lights after the sun (1, 2): fill light of remake assets with the look options (docs/LOOK.md)
void VkGfx_ScorchRelief(float strength);		// the following draws are scorch marks: stage 1 holds their height map and they are lit as shallow craters (0 = off)
void VkGfx_SetEnvironment(float emissiveLevel, float snow);
// Tone of the frame (docs/HDR.md): 1 = scene referred chain (exposure of the map and a filmic shoulder at the end; the game turns it on
// when a remake pack is loaded), 0 = the stock chain. GENERALS_TONEMAP=0/1 overrides what the game asks for.
void VkGfx_SetSceneReferred(int on);		// remake assets: how strong emissive maps show (1 at night, less by day) and the snow cover of the weather (0 or 1)
void VkGfx_SetGameTime(float seconds);		// game time: the clouds drift with it (the same moment of a game always looks the same)
void VkGfx_ClearDynamicLights();		// the lights of the frame are collected by the scene right before it is drawn
void VkGfx_AddDynamicLight(const float pos[3], const float color[3], float range);
void VkGfx_SetObjectSnow(bool snow);			// the model drawn next takes the snow cover of a snow map (buildings) or not (units)
void VkGfx_SetObjectColor(unsigned int rgb);		// colour of the player who owns the model drawn next (0 = none), applied through the team mask
void VkGfx_SetObjectConstructClip(bool on, float maxZ, float minZ, float band);	// horizontal clip-plane reveal for remake buildings under construction
void VkGfx_GetSunDirection(float towardsSun[3]);		// the sun of the shadow map and of the physically based shading (world space, unit length)
void VkGfx_TerrainTimingMark(int which);	// GENERALS_GPU_TIMING=1: 0 before the terrain passes of a frame, 1 after them (classic terrain too)
bool VkGfx_TerrainActive();
void VkGfx_TerrainPass(bool on, const float* classicFlatLight = nullptr, const float* terrainSun = nullptr);
