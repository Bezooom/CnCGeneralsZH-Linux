// Implementation of the bridge declared in vk_bridge.h: translates WW3D2's Direct3D 9 shim calls
// onto the native Vulkan backend's Direct3D 8 interfaces (gfx_vulkan.h, gfx_mem.h).
//
// This is the only translation unit that sees both sides; it includes only the backend's Direct3D 8
// header (Platform/vk_d3d8_compat/d3d8.h) and never ww3d_d3d9.h.

#include "vk_bridge.h"

#include "WWLib/always.h"
#include "gfx_vulkan.h"

#include <cstring>

namespace
{

IDirect3D8 *g_d3d = nullptr;

IDirect3D8 *D3D()
{
	if (!g_d3d)
		g_d3d = VkGfx_Direct3DCreate8(D3D_SDK_VERSION);
	return g_d3d;
}

inline IDirect3DDevice8 *Dev(void *p) { return static_cast<IDirect3DDevice8 *>(p); }
inline IDirect3DTexture8 *Tex(void *p) { return static_cast<IDirect3DTexture8 *>(p); }
inline IDirect3DBaseTexture8 *BaseTex(void *p) { return static_cast<IDirect3DBaseTexture8 *>(static_cast<IDirect3DTexture8 *>(p)); }
inline IDirect3DSurface8 *Surf(void *p) { return static_cast<IDirect3DSurface8 *>(p); }
inline IDirect3DVertexBuffer8 *VBuf(void *p) { return static_cast<IDirect3DVertexBuffer8 *>(p); }
inline IDirect3DIndexBuffer8 *IBuf(void *p) { return static_cast<IDirect3DIndexBuffer8 *>(p); }

inline bool Ok(HRESULT hr) { return hr == D3D_OK; }

D3DPRESENT_PARAMETERS ToD3D8(const vkb::PresentParameters &p)
{
	D3DPRESENT_PARAMETERS pp;
	memset(&pp, 0, sizeof(pp));
	pp.BackBufferWidth = p.backBufferWidth;
	pp.BackBufferHeight = p.backBufferHeight;
	pp.BackBufferFormat = static_cast<D3DFORMAT>(p.backBufferFormat);
	pp.BackBufferCount = p.backBufferCount;
	pp.MultiSampleType = static_cast<D3DMULTISAMPLE_TYPE>(p.multiSampleType);
	pp.SwapEffect = static_cast<D3DSWAPEFFECT>(p.swapEffect);
	pp.hDeviceWindow = static_cast<HWND>(p.deviceWindow);
	pp.Windowed = p.windowed ? TRUE : FALSE;
	pp.EnableAutoDepthStencil = p.enableAutoDepthStencil ? TRUE : FALSE;
	pp.AutoDepthStencilFormat = static_cast<D3DFORMAT>(p.autoDepthStencilFormat);
	pp.Flags = p.flags;
	pp.FullScreen_RefreshRateInHz = p.fullScreenRefreshRate;
	pp.FullScreen_PresentationInterval = p.presentationInterval;
	return pp;
}

RECT ToRect(const vkb::Rect &r)
{
	RECT out;
	out.left = r.left;
	out.top = r.top;
	out.right = r.right;
	out.bottom = r.bottom;
	return out;
}

} // namespace

namespace vkb
{

bool Requested() { return VkGfx_Requested(); }
void SetX11Window(void *display, unsigned long window) { VkGfx_SetX11Window(display, window); }
void SetWaylandWindow(void *display, void *surface) { VkGfx_SetWaylandWindow(display, surface); }

int CreateDevice(const PresentParameters &p, uint32_t adapter, uint32_t deviceType,
                 uint32_t behaviorFlags, void **outDevice)
{
	if (outDevice)
		*outDevice = nullptr;
	IDirect3D8 *d3d = D3D();
	if (!d3d)
		return 0;
	D3DPRESENT_PARAMETERS pp = ToD3D8(p);
	IDirect3DDevice8 *device = nullptr;
	const HRESULT hr = d3d->CreateDevice(adapter, static_cast<D3DDEVTYPE>(deviceType),
		static_cast<HWND>(p.deviceWindow), behaviorFlags, &pp, &device);
	if (!Ok(hr) || !device)
		return 0;
	if (!VkGfx_NativeActive())
	{
		device->Release();
		return 0;
	}
	if (outDevice)
		*outDevice = device;
	return 1;
}

void ReleaseDevice(void *device)
{
	if (device)
		Dev(device)->Release();
}

// ---- adapter queries ---------------------------------------------------------------------------------

uint32_t AdapterCount()
{
	IDirect3D8 *d3d = D3D();
	return d3d ? d3d->GetAdapterCount() : 0;
}

void AdapterIdentifier(uint32_t adapter, AdapterInfo *out)
{
	if (!out)
		return;
	memset(out, 0, sizeof(*out));
	IDirect3D8 *d3d = D3D();
	if (!d3d)
		return;
	D3DADAPTER_IDENTIFIER8 id;
	memset(&id, 0, sizeof(id));
	if (!Ok(d3d->GetAdapterIdentifier(adapter, 0, &id)))
		return;
	memcpy(out->driver, id.Driver, sizeof(out->driver) - 1);
	memcpy(out->description, id.Description, sizeof(out->description) - 1);
	out->vendorId = id.VendorId;
	out->deviceId = id.DeviceId;
	out->subsysId = id.SubSysId;
	out->revision = id.Revision;
}

void DeviceCaps(uint32_t adapter, Caps *out)
{
	if (!out)
		return;
	memset(out, 0, sizeof(*out));
	IDirect3D8 *d3d = D3D();
	if (!d3d)
		return;
	D3DCAPS8 c;
	memset(&c, 0, sizeof(c));
	if (!Ok(d3d->GetDeviceCaps(adapter, D3DDEVTYPE_HAL, &c)))
		return;
	out->deviceType = c.DeviceType;
	out->adapterOrdinal = c.AdapterOrdinal;
	out->caps = c.Caps; out->caps2 = c.Caps2; out->caps3 = c.Caps3;
	out->presentationIntervals = c.PresentationIntervals;
	out->cursorCaps = c.CursorCaps;
	out->devCaps = c.DevCaps;
	out->primitiveMiscCaps = c.PrimitiveMiscCaps;
	out->rasterCaps = c.RasterCaps;
	out->zCmpCaps = c.ZCmpCaps;
	out->srcBlendCaps = c.SrcBlendCaps; out->destBlendCaps = c.DestBlendCaps;
	out->alphaCmpCaps = c.AlphaCmpCaps;
	out->shadeCaps = c.ShadeCaps;
	out->textureCaps = c.TextureCaps;
	out->textureFilterCaps = c.TextureFilterCaps;
	out->cubeTextureFilterCaps = c.CubeTextureFilterCaps;
	out->volumeTextureFilterCaps = c.VolumeTextureFilterCaps;
	out->textureAddressCaps = c.TextureAddressCaps;
	out->volumeTextureAddressCaps = c.VolumeTextureAddressCaps;
	out->lineCaps = c.LineCaps;
	out->maxTextureWidth = c.MaxTextureWidth; out->maxTextureHeight = c.MaxTextureHeight;
	out->maxVolumeExtent = c.MaxVolumeExtent;
	out->maxTextureRepeat = c.MaxTextureRepeat; out->maxTextureAspectRatio = c.MaxTextureAspectRatio;
	out->maxAnisotropy = c.MaxAnisotropy;
	out->maxVertexW = c.MaxVertexW;
	out->guardBandLeft = c.GuardBandLeft; out->guardBandTop = c.GuardBandTop;
	out->guardBandRight = c.GuardBandRight; out->guardBandBottom = c.GuardBandBottom;
	out->extentsAdjust = c.ExtentsAdjust;
	out->stencilCaps = c.StencilCaps;
	out->fvfCaps = c.FVFCaps;
	out->textureOpCaps = c.TextureOpCaps;
	out->maxTextureBlendStages = c.MaxTextureBlendStages; out->maxSimultaneousTextures = c.MaxSimultaneousTextures;
	out->vertexProcessingCaps = c.VertexProcessingCaps;
	out->maxActiveLights = c.MaxActiveLights;
	out->maxUserClipPlanes = c.MaxUserClipPlanes;
	out->maxVertexBlendMatrices = c.MaxVertexBlendMatrices;
	out->maxPointSize = c.MaxPointSize;
	out->maxPrimitiveCount = c.MaxPrimitiveCount; out->maxVertexIndex = c.MaxVertexIndex;
	out->maxStreams = c.MaxStreams; out->maxStreamStride = c.MaxStreamStride;
	out->vertexShaderVersion = c.VertexShaderVersion; out->maxVertexShaderConst = c.MaxVertexShaderConst;
	out->pixelShaderVersion = c.PixelShaderVersion; out->pixelShader1xMaxValue = c.MaxPixelShaderValue;
	out->numSimultaneousRTs = 1;
}

uint32_t ModeCount(uint32_t adapter)
{
	IDirect3D8 *d3d = D3D();
	return d3d ? d3d->GetAdapterModeCount(adapter) : 0;
}

void EnumMode(uint32_t adapter, uint32_t index, uint32_t *width, uint32_t *height,
              uint32_t *refreshRate, uint32_t *format)
{
	if (width) *width = 0;
	if (height) *height = 0;
	if (refreshRate) *refreshRate = 0;
	if (format) *format = 0;
	IDirect3D8 *d3d = D3D();
	if (!d3d)
		return;
	D3DDISPLAYMODE m;
	memset(&m, 0, sizeof(m));
	if (!Ok(d3d->EnumAdapterModes(adapter, index, &m)))
		return;
	if (width) *width = m.Width;
	if (height) *height = m.Height;
	if (refreshRate) *refreshRate = m.RefreshRate;
	if (format) *format = m.Format;
}

void DisplayMode(uint32_t adapter, uint32_t *width, uint32_t *height,
                 uint32_t *refreshRate, uint32_t *format)
{
	if (width) *width = 0;
	if (height) *height = 0;
	if (refreshRate) *refreshRate = 0;
	if (format) *format = 0;
	IDirect3D8 *d3d = D3D();
	if (!d3d)
		return;
	D3DDISPLAYMODE m;
	memset(&m, 0, sizeof(m));
	if (!Ok(d3d->GetAdapterDisplayMode(adapter, &m)))
		return;
	if (width) *width = m.Width;
	if (height) *height = m.Height;
	if (refreshRate) *refreshRate = m.RefreshRate;
	if (format) *format = m.Format;
}

int CheckDeviceType(uint32_t adapter, uint32_t deviceType, uint32_t displayFormat,
                    uint32_t backBufferFormat, int windowed)
{
	IDirect3D8 *d3d = D3D();
	if (!d3d)
		return 0;
	return Ok(d3d->CheckDeviceType(adapter, static_cast<D3DDEVTYPE>(deviceType),
		static_cast<D3DFORMAT>(displayFormat), static_cast<D3DFORMAT>(backBufferFormat),
		windowed ? TRUE : FALSE)) ? 1 : 0;
}

int CheckDeviceFormat(uint32_t adapter, uint32_t deviceType, uint32_t adapterFormat,
                      uint32_t usage, uint32_t resourceType, uint32_t checkFormat)
{
	IDirect3D8 *d3d = D3D();
	if (!d3d)
		return 0;
	return Ok(d3d->CheckDeviceFormat(adapter, static_cast<D3DDEVTYPE>(deviceType),
		static_cast<D3DFORMAT>(adapterFormat), usage, static_cast<D3DRESOURCETYPE>(resourceType),
		static_cast<D3DFORMAT>(checkFormat))) ? 1 : 0;
}

int CheckDeviceMultiSampleType(uint32_t adapter, uint32_t deviceType, uint32_t surfaceFormat,
                               int windowed, uint32_t multiSampleType, uint32_t *qualityLevels)
{
	IDirect3D8 *d3d = D3D();
	if (qualityLevels)
		*qualityLevels = 1;
	if (!d3d)
		return 0;
	return Ok(d3d->CheckDeviceMultiSampleType(adapter, static_cast<D3DDEVTYPE>(deviceType),
		static_cast<D3DFORMAT>(surfaceFormat), windowed ? TRUE : FALSE,
		static_cast<D3DMULTISAMPLE_TYPE>(multiSampleType))) ? 1 : 0;
}

int CheckDepthStencilMatch(uint32_t adapter, uint32_t deviceType, uint32_t adapterFormat,
                           uint32_t renderTargetFormat, uint32_t depthStencilFormat)
{
	IDirect3D8 *d3d = D3D();
	if (!d3d)
		return 0;
	return Ok(d3d->CheckDepthStencilMatch(adapter, static_cast<D3DDEVTYPE>(deviceType),
		static_cast<D3DFORMAT>(adapterFormat), static_cast<D3DFORMAT>(renderTargetFormat),
		static_cast<D3DFORMAT>(depthStencilFormat))) ? 1 : 0;
}

// ---- device state ------------------------------------------------------------------------------------

void SetTransform(void *device, uint32_t state, const float *matrix16)
{
	if (!device || !matrix16)
		return;
	D3DMATRIX m;
	memcpy(m.m, matrix16, 64);
	Dev(device)->SetTransform(static_cast<D3DTRANSFORMSTATETYPE>(state), &m);
}

void GetTransform(void *device, uint32_t state, float *out16)
{
	if (!device || !out16)
		return;
	D3DMATRIX m;
	memset(&m, 0, sizeof(m));
	Dev(device)->GetTransform(static_cast<D3DTRANSFORMSTATETYPE>(state), &m);
	memcpy(out16, m.m, 64);
}

void SetRenderState(void *device, uint32_t state, uint32_t value)
{
	if (device)
		Dev(device)->SetRenderState(static_cast<D3DRENDERSTATETYPE>(state), value);
}

uint32_t GetRenderState(void *device, uint32_t state)
{
	DWORD value = 0;
	if (device)
		Dev(device)->GetRenderState(static_cast<D3DRENDERSTATETYPE>(state), &value);
	return value;
}

void SetTextureStageState(void *device, uint32_t stage, uint32_t type, uint32_t value)
{
	if (device)
		Dev(device)->SetTextureStageState(stage, static_cast<D3DTEXTURESTAGESTATETYPE>(type), value);
}

void SetTexture(void *device, uint32_t stage, void *texture)
{
	if (device)
		Dev(device)->SetTexture(stage, texture ? BaseTex(texture) : nullptr);
}

void SetFVF(void *device, uint32_t fvf)
{
	if (device)
		Dev(device)->SetVertexShader(fvf);
}

void SetStreamSource(void *device, uint32_t stream, void *vertexBuffer, uint32_t stride)
{
	if (device)
		Dev(device)->SetStreamSource(stream, vertexBuffer ? VBuf(vertexBuffer) : nullptr, stride);
}

void SetIndices(void *device, void *indexBuffer, uint32_t baseVertexIndex)
{
	if (device)
		Dev(device)->SetIndices(indexBuffer ? IBuf(indexBuffer) : nullptr, baseVertexIndex);
}

void DrawPrimitive(void *device, uint32_t type, uint32_t startVertex, uint32_t primitiveCount)
{
	if (device)
		Dev(device)->DrawPrimitive(static_cast<D3DPRIMITIVETYPE>(type), startVertex, primitiveCount);
}

void DrawIndexedPrimitive(void *device, uint32_t type, uint32_t minVertexIndex,
                          uint32_t numVertices, uint32_t startIndex, uint32_t primitiveCount)
{
	if (device)
		Dev(device)->DrawIndexedPrimitive(static_cast<D3DPRIMITIVETYPE>(type), minVertexIndex,
			numVertices, startIndex, primitiveCount);
}

void DrawPrimitiveUP(void *device, uint32_t type, uint32_t primitiveCount,
                     const void *vertices, uint32_t stride)
{
	if (device)
		Dev(device)->DrawPrimitiveUP(static_cast<D3DPRIMITIVETYPE>(type), primitiveCount, vertices, stride);
}

void SetMaterial(void *device, const Material &material)
{
	if (!device)
		return;
	D3DMATERIAL8 m;
	memset(&m, 0, sizeof(m));
	memcpy(&m.Diffuse, material.diffuse, 16);
	memcpy(&m.Ambient, material.ambient, 16);
	memcpy(&m.Specular, material.specular, 16);
	memcpy(&m.Emissive, material.emissive, 16);
	m.Power = material.power;
	Dev(device)->SetMaterial(&m);
}

void SetLight(void *device, uint32_t index, const Light &light)
{
	if (!device)
		return;
	D3DLIGHT8 l;
	memset(&l, 0, sizeof(l));
	l.Type = static_cast<D3DLIGHTTYPE>(light.type);
	memcpy(&l.Diffuse, light.diffuse, 16);
	memcpy(&l.Specular, light.specular, 16);
	memcpy(&l.Ambient, light.ambient, 16);
	l.Position.x = light.position[0]; l.Position.y = light.position[1]; l.Position.z = light.position[2];
	l.Direction.x = light.direction[0]; l.Direction.y = light.direction[1]; l.Direction.z = light.direction[2];
	l.Range = light.range; l.Falloff = light.falloff;
	l.Attenuation0 = light.attenuation0; l.Attenuation1 = light.attenuation1; l.Attenuation2 = light.attenuation2;
	l.Theta = light.theta; l.Phi = light.phi;
	Dev(device)->SetLight(index, &l);
}

void LightEnable(void *device, uint32_t index, int enabled)
{
	if (device)
		Dev(device)->LightEnable(index, enabled ? TRUE : FALSE);
}

void SetViewport(void *device, uint32_t x, uint32_t y, uint32_t width, uint32_t height,
                 float minZ, float maxZ)
{
	if (!device)
		return;
	D3DVIEWPORT8 vp;
	vp.X = x; vp.Y = y; vp.Width = width; vp.Height = height; vp.MinZ = minZ; vp.MaxZ = maxZ;
	Dev(device)->SetViewport(&vp);
}

void SetClipPlane(void *device, uint32_t index, const float *plane)
{
	if (device && plane)
		Dev(device)->SetClipPlane(index, plane);
}

void Clear(void *device, uint32_t flags, uint32_t color, float z, uint32_t stencil)
{
	if (device)
		Dev(device)->Clear(0, nullptr, flags, color, z, stencil);
}

void SetPixelShaderConstant(void *device, uint32_t reg, const float *data, uint32_t count)
{
	if (device)
		Dev(device)->SetPixelShaderConstant(reg, data, count);
}

void SetVertexShaderConstant(void *device, uint32_t reg, const float *data, uint32_t count)
{
	if (device)
		Dev(device)->SetVertexShaderConstant(reg, data, count);
}

void SetPixelShaderHandle(void *device, uint32_t handle)
{
	if (device)
		Dev(device)->SetPixelShader(handle);
}

void SetVertexShaderHandle(void *device, uint32_t handle)
{
	if (device)
		Dev(device)->SetVertexShader(handle);
}

// ---- targets and frame -------------------------------------------------------------------------------

void SetRenderTarget(void *device, void *surface)
{
	if (device)
		Dev(device)->SetRenderTarget(surface ? Surf(surface) : nullptr, nullptr);
}

void *GetRenderTarget(void *device)
{
	IDirect3DSurface8 *surface = nullptr;
	if (device)
		Dev(device)->GetRenderTarget(&surface);
	return surface;
}

void *GetDepthStencilSurface(void *device)
{
	IDirect3DSurface8 *surface = nullptr;
	if (device)
		Dev(device)->GetDepthStencilSurface(&surface);
	return surface;
}

void *GetBackBuffer(void *device)
{
	IDirect3DSurface8 *surface = nullptr;
	if (device)
		Dev(device)->GetBackBuffer(0, D3DBACKBUFFER_TYPE_MONO, &surface);
	return surface;
}

void BeginScene(void *device)
{
	if (device)
		Dev(device)->BeginScene();
}

void EndScene(void *device)
{
	if (device)
		Dev(device)->EndScene();
}

void Present(void *device)
{
	if (!device)
		return;
	// Automation hook (mirrors the remote engine's screenshot path): GENERALS_VK_SHOT names a
	// BMP/PNG path and GENERALS_VK_SHOT_FRAME the present call (1-based, default 240) whose frame
	// is written there by the backend before it presents.
	static const char *shotPath = getenv("GENERALS_VK_SHOT");
	static const char *shotFrameEnv = getenv("GENERALS_VK_SHOT_FRAME");
	static const int shotFrame = shotFrameEnv ? atoi(shotFrameEnv) : 240;
	static int presents = 0;
	++presents;
	if (shotPath && *shotPath && shotFrame > 0 && presents == shotFrame)
	{
		VkGfx_RequestScreenshot(shotPath);
		fprintf(stderr, "vkb: screenshot requested at present %d -> %s\n", presents, shotPath);
	}
	Dev(device)->Present(nullptr, nullptr, nullptr, nullptr);
}

void Reset(void *device, const PresentParameters &pp)
{
	if (!device)
		return;
	D3DPRESENT_PARAMETERS p = ToD3D8(pp);
	Dev(device)->Reset(&p);
}

// ---- resource creation -------------------------------------------------------------------------------

int CreateTexture(void *device, uint32_t width, uint32_t height, uint32_t levels,
                  uint32_t usage, uint32_t format, uint32_t pool, void **outTexture)
{
	if (outTexture)
		*outTexture = nullptr;
	if (!device)
		return 0;
	IDirect3DTexture8 *texture = nullptr;
	const HRESULT hr = Dev(device)->CreateTexture(width, height, levels, usage,
		static_cast<D3DFORMAT>(format), static_cast<D3DPOOL>(pool), &texture);
	if (!Ok(hr) || !texture)
		return 0;
	if (outTexture)
		*outTexture = texture;
	else
		texture->Release();
	return 1;
}

int CreateVertexBuffer(void *device, uint32_t size, uint32_t usage, uint32_t fvf,
                       uint32_t pool, void **outBuffer)
{
	if (outBuffer)
		*outBuffer = nullptr;
	if (!device)
		return 0;
	IDirect3DVertexBuffer8 *buffer = nullptr;
	const HRESULT hr = Dev(device)->CreateVertexBuffer(size, usage, fvf, static_cast<D3DPOOL>(pool), &buffer);
	if (!Ok(hr) || !buffer)
		return 0;
	if (outBuffer)
		*outBuffer = buffer;
	else
		buffer->Release();
	return 1;
}

int CreateIndexBuffer(void *device, uint32_t size, uint32_t usage, uint32_t format,
                      uint32_t pool, void **outBuffer)
{
	if (outBuffer)
		*outBuffer = nullptr;
	if (!device)
		return 0;
	IDirect3DIndexBuffer8 *buffer = nullptr;
	const HRESULT hr = Dev(device)->CreateIndexBuffer(size, usage, static_cast<D3DFORMAT>(format),
		static_cast<D3DPOOL>(pool), &buffer);
	if (!Ok(hr) || !buffer)
		return 0;
	if (outBuffer)
		*outBuffer = buffer;
	else
		buffer->Release();
	return 1;
}

int CreateRenderTarget(void *device, uint32_t width, uint32_t height, uint32_t format,
                       uint32_t multiSampleType, int lockable, void **outSurface)
{
	if (outSurface)
		*outSurface = nullptr;
	if (!device)
		return 0;
	IDirect3DSurface8 *surface = nullptr;
	const HRESULT hr = Dev(device)->CreateRenderTarget(width, height, static_cast<D3DFORMAT>(format),
		static_cast<D3DMULTISAMPLE_TYPE>(multiSampleType), lockable ? TRUE : FALSE, &surface);
	if (!Ok(hr) || !surface)
		return 0;
	if (outSurface)
		*outSurface = surface;
	else
		surface->Release();
	return 1;
}

int CreateDepthStencilSurface(void *device, uint32_t width, uint32_t height, uint32_t format,
                              uint32_t multiSampleType, void **outSurface)
{
	if (outSurface)
		*outSurface = nullptr;
	if (!device)
		return 0;
	IDirect3DSurface8 *surface = nullptr;
	const HRESULT hr = Dev(device)->CreateDepthStencilSurface(width, height, static_cast<D3DFORMAT>(format),
		static_cast<D3DMULTISAMPLE_TYPE>(multiSampleType), &surface);
	if (!Ok(hr) || !surface)
		return 0;
	if (outSurface)
		*outSurface = surface;
	else
		surface->Release();
	return 1;
}

int CreateOffscreenPlainSurface(void *device, uint32_t width, uint32_t height, uint32_t format,
                                uint32_t pool, void **outSurface)
{
	if (outSurface)
		*outSurface = nullptr;
	if (!device)
		return 0;
	IDirect3DSurface8 *surface = nullptr;
	const HRESULT hr = Dev(device)->CreateImageSurface(width, height, static_cast<D3DFORMAT>(format), &surface);
	(void)pool;		// CreateImageSurface has no pool argument; its surfaces are system memory
	if (!Ok(hr) || !surface)
		return 0;
	if (outSurface)
		*outSurface = surface;
	else
		surface->Release();
	return 1;
}

// ---- texture -----------------------------------------------------------------------------------------

void TextureRelease(void *texture)
{
	if (texture)
		Tex(texture)->Release();
}

uint32_t TextureLevelCount(void *texture)
{
	return texture ? Tex(texture)->GetLevelCount() : 0;
}

int TextureLevelDesc(void *texture, uint32_t level, uint32_t *width, uint32_t *height,
                     uint32_t *format)
{
	if (width) *width = 0;
	if (height) *height = 0;
	if (format) *format = 0;
	if (!texture)
		return 0;
	D3DSURFACE_DESC desc;
	memset(&desc, 0, sizeof(desc));
	if (!Ok(Tex(texture)->GetLevelDesc(level, &desc)))
		return 0;
	if (width) *width = desc.Width;
	if (height) *height = desc.Height;
	if (format) *format = desc.Format;
	return 1;
}

int TextureLockRect(void *texture, uint32_t level, const Rect *rect, uint32_t flags,
                    int *pitch, void **bits)
{
	if (pitch) *pitch = 0;
	if (bits) *bits = nullptr;
	if (!texture)
		return 0;
	D3DLOCKED_RECT locked;
	memset(&locked, 0, sizeof(locked));
	RECT r;
	HRESULT hr;
	if (rect)
	{
		r = ToRect(*rect);
		hr = Tex(texture)->LockRect(level, &locked, &r, flags);
	}
	else
	{
		hr = Tex(texture)->LockRect(level, &locked, nullptr, flags);
	}
	if (!Ok(hr))
		return 0;
	if (pitch) *pitch = locked.Pitch;
	if (bits) *bits = locked.pBits;
	return 1;
}

void TextureUnlockRect(void *texture, uint32_t level)
{
	if (texture)
		Tex(texture)->UnlockRect(level);
}

int TextureGetSurfaceLevel(void *texture, uint32_t level, void **outSurface)
{
	if (outSurface)
		*outSurface = nullptr;
	if (!texture)
		return 0;
	IDirect3DSurface8 *surface = nullptr;
	const HRESULT hr = Tex(texture)->GetSurfaceLevel(level, &surface);
	if (!Ok(hr) || !surface)
		return 0;
	if (outSurface)
		*outSurface = surface;
	else
		surface->Release();
	return 1;
}

int UpdateTexture(void *device, void *source, void *destination)
{
	if (!device || !source || !destination)
		return 0;
	return Ok(Dev(device)->UpdateTexture(BaseTex(source), BaseTex(destination))) ? 1 : 0;
}

// ---- surface -----------------------------------------------------------------------------------------

void SurfaceRelease(void *surface)
{
	if (surface)
		Surf(surface)->Release();
}

int SurfaceDesc(void *surface, uint32_t *width, uint32_t *height, uint32_t *format,
                uint32_t *pool)
{
	if (width) *width = 0;
	if (height) *height = 0;
	if (format) *format = 0;
	if (pool) *pool = 0;
	if (!surface)
		return 0;
	D3DSURFACE_DESC desc;
	memset(&desc, 0, sizeof(desc));
	if (!Ok(Surf(surface)->GetDesc(&desc)))
		return 0;
	if (width) *width = desc.Width;
	if (height) *height = desc.Height;
	if (format) *format = desc.Format;
	if (pool) *pool = desc.Pool;
	return 1;
}

int SurfaceLockRect(void *surface, const Rect *rect, uint32_t flags, int *pitch, void **bits)
{
	if (pitch) *pitch = 0;
	if (bits) *bits = nullptr;
	if (!surface)
		return 0;
	D3DLOCKED_RECT locked;
	memset(&locked, 0, sizeof(locked));
	RECT r;
	const RECT *pr = nullptr;
	if (rect)
	{
		r = ToRect(*rect);
		pr = &r;
	}
	const HRESULT hr = Surf(surface)->LockRect(&locked, pr, flags);
	if (!Ok(hr))
		return 0;
	if (pitch) *pitch = locked.Pitch;
	if (bits) *bits = locked.pBits;
	return 1;
}

void SurfaceUnlockRect(void *surface)
{
	if (surface)
		Surf(surface)->UnlockRect();
}

int CopySurfaceRects(void *device, void *source, const Rect *sourceRect, void *destination,
                     const int32_t *destinationPoint, int copyWholeSource)
{
	(void)copyWholeSource;
	if (!device || !source || !destination)
		return 0;
	RECT r;
	const RECT *pr = nullptr;
	UINT count = 0;
	if (sourceRect)
	{
		r = ToRect(*sourceRect);
		pr = &r;
		count = 1;
	}
	POINT pt;
	const POINT *pp = nullptr;
	if (destinationPoint)
	{
		pt.x = destinationPoint[0];
		pt.y = destinationPoint[1];
		pp = &pt;
	}
	return Ok(Dev(device)->CopyRects(Surf(source), pr, count, Surf(destination), pp)) ? 1 : 0;
}

// ---- vertex and index buffers ------------------------------------------------------------------------

void VertexBufferRelease(void *buffer)
{
	if (buffer)
		VBuf(buffer)->Release();
}

int VertexBufferLock(void *buffer, uint32_t offset, uint32_t size, uint32_t flags, void **data)
{
	if (data)
		*data = nullptr;
	if (!buffer)
		return 0;
	BYTE *bytes = nullptr;
	const HRESULT hr = VBuf(buffer)->Lock(offset, size, &bytes, flags);
	if (!Ok(hr))
		return 0;
	if (data)
		*data = bytes;
	return 1;
}

void VertexBufferUnlock(void *buffer)
{
	if (buffer)
		VBuf(buffer)->Unlock();
}

void IndexBufferRelease(void *buffer)
{
	if (buffer)
		IBuf(buffer)->Release();
}

int IndexBufferLock(void *buffer, uint32_t offset, uint32_t size, uint32_t flags, void **data)
{
	if (data)
		*data = nullptr;
	if (!buffer)
		return 0;
	BYTE *bytes = nullptr;
	const HRESULT hr = IBuf(buffer)->Lock(offset, size, &bytes, flags);
	if (!Ok(hr))
		return 0;
	if (data)
		*data = bytes;
	return 1;
}

void IndexBufferUnlock(void *buffer)
{
	if (buffer)
		IBuf(buffer)->Unlock();
}

// ---- interop with the engine's other paths -----------------------------------------------------------

void SetPbrMaps(void *baseColour, void *normal, void *orm, void *emissive, void *teamMask)
{
	VkGfx_SetPbrMaps(BaseTex(baseColour), BaseTex(normal), BaseTex(orm), BaseTex(emissive), BaseTex(teamMask));
}

bool NativeActive() { return VkGfx_NativeActive(); }
void RequestScreenshot(const char *path) { VkGfx_RequestScreenshot(path); }
void AddDynamicLight(const float pos[3], const float color[3], float range)
{
	VkGfx_AddDynamicLight(pos, color, range);
}

} // namespace vkb
