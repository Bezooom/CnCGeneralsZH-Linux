// Narrow bridge between WW3D2's Direct3D 9 shim (ww3d_d3d9.h) and the native Vulkan backend
// (gfx_vulkan.cpp, ported from asafb2k/zero-hour-remake).
//
// The engine and ww3d_d3d9.h speak Direct3D 9; the backend implements the Direct3D 8 interfaces
// the engine's DX8Wrapper was originally written for. The two D3D header sets define conflicting
// types of the same names, so they cannot share a translation unit: this header carries the
// bridge calls in plain C++ types and opaque void* handles (backend interface pointers), and
// vk_bridge.cpp is the only file that includes both the backend header and these declarations.
//
// All handles are backend COM-style pointers (IDirect3DTexture8*, IDirect3DSurface8*, ...).
// Functions returning a handle return an AddRef'd reference the caller owns and releases through
// the matching Release call.
#pragma once

#include <stdint.h>

namespace vkb
{

enum : uint32_t
{
	DeviceTypeHal = 1, DeviceTypeRef = 2, DeviceTypeSw = 3,

	ClearTarget = 0x1, ClearZBuffer = 0x2, ClearStencil = 0x4,

	PrimitivePointList = 1, PrimitiveLineList = 2, PrimitiveLineStrip = 3,
	PrimitiveTriangleList = 4, PrimitiveTriangleStrip = 5, PrimitiveTriangleFan = 6
};

struct PresentParameters
{
	uint32_t backBufferWidth = 0, backBufferHeight = 0;
	uint32_t backBufferFormat = 0;
	uint32_t backBufferCount = 0;
	uint32_t multiSampleType = 0, multiSampleQuality = 0;
	uint32_t swapEffect = 0;
	void *deviceWindow = nullptr;
	int windowed = 0, enableAutoDepthStencil = 0;
	uint32_t autoDepthStencilFormat = 0;
	uint32_t flags = 0;
	uint32_t fullScreenRefreshRate = 0, presentationInterval = 0;
};

struct Caps
{
	uint32_t deviceType = 0, adapterOrdinal = 0;
	uint32_t caps = 0, caps2 = 0, caps3 = 0;
	uint32_t presentationIntervals = 0;
	uint32_t cursorCaps = 0;
	uint32_t devCaps = 0;
	uint32_t primitiveMiscCaps = 0;
	uint32_t rasterCaps = 0;
	uint32_t zCmpCaps = 0;
	uint32_t srcBlendCaps = 0, destBlendCaps = 0;
	uint32_t alphaCmpCaps = 0;
	uint32_t shadeCaps = 0;
	uint32_t textureCaps = 0;
	uint32_t textureFilterCaps = 0, cubeTextureFilterCaps = 0, volumeTextureFilterCaps = 0;
	uint32_t textureAddressCaps = 0, volumeTextureAddressCaps = 0;
	uint32_t lineCaps = 0;
	uint32_t maxTextureWidth = 0, maxTextureHeight = 0, maxVolumeExtent = 0;
	uint32_t maxTextureRepeat = 0, maxTextureAspectRatio = 0, maxAnisotropy = 0;
	float maxVertexW = 0.0f;
	float guardBandLeft = 0.0f, guardBandTop = 0.0f, guardBandRight = 0.0f, guardBandBottom = 0.0f;
	float extentsAdjust = 0.0f;
	uint32_t stencilCaps = 0;
	uint32_t fvfCaps = 0;
	uint32_t textureOpCaps = 0;
	uint32_t maxTextureBlendStages = 0, maxSimultaneousTextures = 0;
	uint32_t vertexProcessingCaps = 0;
	uint32_t maxActiveLights = 0;
	uint32_t maxUserClipPlanes = 0;
	uint32_t maxVertexBlendMatrices = 0;
	uint32_t maxVertexBlendMatrixIndex = 0;
	float maxPointSize = 0.0f;
	uint32_t maxPrimitiveCount = 0, maxVertexIndex = 0;
	uint32_t maxStreams = 0, maxStreamStride = 0;
	uint32_t vertexShaderVersion = 0, maxVertexShaderConst = 0;
	uint32_t pixelShaderVersion = 0;
	float pixelShader1xMaxValue = 0.0f;
	uint32_t devCaps2 = 0;
	uint32_t numSimultaneousRTs = 0;
	uint32_t stretchRectFilterCaps = 0;
	uint32_t vs20Caps = 0, ps20Caps = 0;
	uint32_t maxVShaderInstructionsExecuted = 0, maxPShaderInstructionsExecuted = 0;
	uint32_t maxVertexShader30InstructionSlots = 0, maxPixelShader30InstructionSlots = 0;
};

struct AdapterInfo
{
	char driver[512] = {};
	char description[512] = {};
	uint32_t vendorId = 0, deviceId = 0, subsysId = 0, revision = 0;
};

struct Light
{
	uint32_t type = 0;
	float diffuse[4] = {}, specular[4] = {}, ambient[4] = {};
	float position[3] = {}, direction[3] = {};
	float range = 0.0f, falloff = 0.0f, attenuation0 = 0.0f, attenuation1 = 0.0f, attenuation2 = 0.0f;
	float theta = 0.0f, phi = 0.0f;
};

struct Material
{
	float diffuse[4] = {}, ambient[4] = {}, specular[4] = {}, emissive[4] = {};
	float power = 0.0f;
};

struct Rect
{
	int32_t left = 0, top = 0, right = 0, bottom = 0;
};

// ---- availability and device lifetime --------------------------------------------------------------
bool Requested();
void SetX11Window(void *display, unsigned long window);
void SetWaylandWindow(void *display, void *surface);
// 1 when a device was created and the backend is active; 0 otherwise (*outDevice stays null).
int CreateDevice(const PresentParameters &pp, uint32_t adapter, uint32_t deviceType,
                 uint32_t behaviorFlags, void **outDevice);
void ReleaseDevice(void *device);

// ---- adapter queries (single backend adapter) ------------------------------------------------------
uint32_t AdapterCount();
void AdapterIdentifier(uint32_t adapter, AdapterInfo *out);
void DeviceCaps(uint32_t adapter, Caps *out);
uint32_t ModeCount(uint32_t adapter);
void EnumMode(uint32_t adapter, uint32_t index, uint32_t *width, uint32_t *height,
              uint32_t *refreshRate, uint32_t *format);
void DisplayMode(uint32_t adapter, uint32_t *width, uint32_t *height,
                 uint32_t *refreshRate, uint32_t *format);
int CheckDeviceType(uint32_t adapter, uint32_t deviceType, uint32_t displayFormat,
                    uint32_t backBufferFormat, int windowed);
int CheckDeviceFormat(uint32_t adapter, uint32_t deviceType, uint32_t adapterFormat,
                      uint32_t usage, uint32_t resourceType, uint32_t checkFormat);
int CheckDeviceMultiSampleType(uint32_t adapter, uint32_t deviceType, uint32_t surfaceFormat,
                               int windowed, uint32_t multiSampleType, uint32_t *qualityLevels);
int CheckDepthStencilMatch(uint32_t adapter, uint32_t deviceType, uint32_t adapterFormat,
                           uint32_t renderTargetFormat, uint32_t depthStencilFormat);

// ---- device state ----------------------------------------------------------------------------------
void SetTransform(void *device, uint32_t state, const float *matrix16);
void GetTransform(void *device, uint32_t state, float *out16);
void SetRenderState(void *device, uint32_t state, uint32_t value);
uint32_t GetRenderState(void *device, uint32_t state);
void SetTextureStageState(void *device, uint32_t stage, uint32_t type, uint32_t value);
void SetTexture(void *device, uint32_t stage, void *texture);
void SetFVF(void *device, uint32_t fvf);
void SetStreamSource(void *device, uint32_t stream, void *vertexBuffer, uint32_t stride);
void SetIndices(void *device, void *indexBuffer, uint32_t baseVertexIndex);
void DrawPrimitive(void *device, uint32_t type, uint32_t startVertex, uint32_t primitiveCount);
void DrawIndexedPrimitive(void *device, uint32_t type, uint32_t minVertexIndex,
                          uint32_t numVertices, uint32_t startIndex, uint32_t primitiveCount);
void DrawPrimitiveUP(void *device, uint32_t type, uint32_t primitiveCount,
                     const void *vertices, uint32_t stride);
void SetMaterial(void *device, const Material &material);
void SetLight(void *device, uint32_t index, const Light &light);
void LightEnable(void *device, uint32_t index, int enabled);
void SetViewport(void *device, uint32_t x, uint32_t y, uint32_t width, uint32_t height,
                 float minZ, float maxZ);
void SetClipPlane(void *device, uint32_t index, const float *plane);
void Clear(void *device, uint32_t flags, uint32_t color, float z, uint32_t stencil);
void SetPixelShaderConstant(void *device, uint32_t reg, const float *data, uint32_t count);
void SetVertexShaderConstant(void *device, uint32_t reg, const float *data, uint32_t count);
// Pointer forms of the two calls that carry shader handles in D3D9 (the backend keeps its own
// D3D8 state: vertex FVF in SetFVF, no programmable shader unless a handle is given).
void SetPixelShaderHandle(void *device, uint32_t handle);
void SetVertexShaderHandle(void *device, uint32_t handle);

// ---- targets and frame ----------------------------------------------------------------------------
void SetRenderTarget(void *device, void *surface);          // null = back buffer
void *GetRenderTarget(void *device);                        // *AddRef'd surface, SurfaceRelease
void *GetDepthStencilSurface(void *device);                 // AddRef'd surface
void *GetBackBuffer(void *device);                          // AddRef'd surface
void BeginScene(void *device);
void EndScene(void *device);
void Present(void *device);
void Reset(void *device, const PresentParameters &pp);

// ---- resource creation (out handles are refcount 1) ------------------------------------------------
int CreateTexture(void *device, uint32_t width, uint32_t height, uint32_t levels,
                  uint32_t usage, uint32_t format, uint32_t pool, void **outTexture);
int CreateVertexBuffer(void *device, uint32_t size, uint32_t usage, uint32_t fvf,
                       uint32_t pool, void **outBuffer);
int CreateIndexBuffer(void *device, uint32_t size, uint32_t usage, uint32_t format,
                      uint32_t pool, void **outBuffer);
int CreateRenderTarget(void *device, uint32_t width, uint32_t height, uint32_t format,
                       uint32_t multiSampleType, int lockable, void **outSurface);
int CreateDepthStencilSurface(void *device, uint32_t width, uint32_t height, uint32_t format,
                              uint32_t multiSampleType, void **outSurface);
int CreateOffscreenPlainSurface(void *device, uint32_t width, uint32_t height, uint32_t format,
                                uint32_t pool, void **outSurface);

// ---- texture ---------------------------------------------------------------------------------------
void TextureRelease(void *texture);
uint32_t TextureLevelCount(void *texture);
int TextureLevelDesc(void *texture, uint32_t level, uint32_t *width, uint32_t *height,
                     uint32_t *format);
int TextureLockRect(void *texture, uint32_t level, const Rect *rect, uint32_t flags,
                    int *pitch, void **bits);
void TextureUnlockRect(void *texture, uint32_t level);
int TextureGetSurfaceLevel(void *texture, uint32_t level, void **outSurface);
int UpdateTexture(void *device, void *source, void *destination);

// ---- surface ---------------------------------------------------------------------------------------
void SurfaceRelease(void *surface);
int SurfaceDesc(void *surface, uint32_t *width, uint32_t *height, uint32_t *format,
                uint32_t *pool);
int SurfaceLockRect(void *surface, const Rect *rect, uint32_t flags, int *pitch, void **bits);
void SurfaceUnlockRect(void *surface);
int CopySurfaceRects(void *device, void *source, const Rect *sourceRect, void *destination,
                     const int32_t *destinationPoint, int copyWholeSource);

// ---- vertex and index buffers ----------------------------------------------------------------------
void VertexBufferRelease(void *buffer);
int VertexBufferLock(void *buffer, uint32_t offset, uint32_t size, uint32_t flags, void **data);
void VertexBufferUnlock(void *buffer);
void IndexBufferRelease(void *buffer);
int IndexBufferLock(void *buffer, uint32_t offset, uint32_t size, uint32_t flags, void **data);
void IndexBufferUnlock(void *buffer);

// ---- interop with the engine's other paths ---------------------------------------------------------
// Companion maps of a physically based texture set (base colour texture first, then normal,
// occlusion/roughness/metallic, emissive and team mask); null leaves a map unattached.
void SetPbrMaps(void *baseColour, void *normal, void *orm, void *emissive, void *teamMask);
bool NativeActive();                          // backend running for the process (VkGfx_NativeActive)
void RequestScreenshot(const char *path);     // next presented frame written to path (bmp or png)
void AddDynamicLight(const float pos[3], const float color[3], float range);

} // namespace vkb
