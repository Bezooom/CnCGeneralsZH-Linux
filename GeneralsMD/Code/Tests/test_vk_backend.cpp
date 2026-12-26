/*
 * Native Vulkan backend (ported from asafb2k/zero-hour-remake) - Linux offscreen smoke test.
 *
 * Drives the backend entirely through its Direct3D 8 interface (VkGfx_Direct3DCreate8 ->
 * IDirect3D8 -> IDirect3DDevice8), in the offscreen mode the backend already has
 * (GENERALS_OFFSCREEN=1): create the Vulkan 1.3 device, clear the target to a known colour,
 * draw one pre-transformed triangle through DrawPrimitiveUP, capture the frame with
 * VkGfx_RequestScreenshot and check the written BMP has the expected pixels.
 */

#include "win.h"
#include "test_harness.h"
#include "gfx_vulkan.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cstdint>
#include <vector>

namespace
{

struct Shot
{
	int width = 0, height = 0;
	std::vector<uint8_t> bgra;		// top-down rows, 4 bytes per pixel
};

bool LoadBmp(const char *path, Shot &out)
{
	FILE *f = fopen(path, "rb");
	if (!f)
		return false;
	unsigned char header[54];
	if (fread(header, 1, sizeof(header), f) != sizeof(header) || header[0] != 'B' || header[1] != 'M')
	{
		fclose(f);
		return false;
	}
	int32_t width = 0, height = 0;
	memcpy(&width, header + 18, 4);
	memcpy(&height, header + 22, 4);
	if (width <= 0 || height == 0)
	{
		fclose(f);
		return false;
	}
	if (height < 0)
		height = -height;		// negative height: top-down rows
	out.width = width;
	out.height = height;
	out.bgra.resize((size_t)width * (size_t)height * 4);
	const bool full = fread(out.bgra.data(), 1, out.bgra.size(), f) == out.bgra.size();
	fclose(f);
	return full;
}

inline uint8_t PixelR(const Shot &s, int x, int y) { return s.bgra[((size_t)y * s.width + x) * 4 + 2]; }
inline uint8_t PixelG(const Shot &s, int x, int y) { return s.bgra[((size_t)y * s.width + x) * 4 + 1]; }
inline uint8_t PixelB(const Shot &s, int x, int y) { return s.bgra[((size_t)y * s.width + x) * 4 + 0]; }

struct PreTransformedVertex
{
	float x, y, z, rhw;
	D3DCOLOR diffuse;
};

} // namespace

TEST(vk_backend_offscreen_clear_and_triangle)
{
	// The backend reads its switches from the environment when the device is created.
	setenv("GENERALS_OFFSCREEN", "1", 1);
	setenv("GENERALS_GFX", "vulkan", 1);
	setenv("GENERALS_GFX_LOG", "test_vk_backend.log", 1);
	setenv("GENERALS_RT", "0", 1);			// raster path for this smoke test
	setenv("GENERALS_POST", "0", 1);		// draw straight to the offscreen target
	setenv("GENERALS_SHADOWS", "0", 1);

	CHECK(VkGfx_Requested());

	IDirect3D8 *d3d = VkGfx_Direct3DCreate8(D3D_SDK_VERSION);
	CHECK(d3d != nullptr);
	if (!d3d)
		return;

	CHECK_EQ(d3d->GetAdapterCount(), 1u);
	D3DCAPS8 caps;
	memset(&caps, 0, sizeof(caps));
	CHECK_EQ(d3d->GetDeviceCaps(0, D3DDEVTYPE_HAL, &caps), D3D_OK);
	CHECK_EQ(caps.MaxTextureWidth, 4096u);
	// VkGfx_Direct3DCreate8 clears g_nullGfxAdvertiseShaders: the caps report no
	// programmable shaders, so the engine keeps to its fixed-function paths.
	CHECK_EQ(caps.VertexShaderVersion, (DWORD)D3DVS_VERSION(0, 0));
	CHECK_EQ(caps.PixelShaderVersion, (DWORD)D3DPS_VERSION(0, 0));

	D3DPRESENT_PARAMETERS pp;
	memset(&pp, 0, sizeof(pp));
	pp.BackBufferWidth = 256;
	pp.BackBufferHeight = 192;
	pp.BackBufferFormat = D3DFMT_X8R8G8B8;
	pp.AutoDepthStencilFormat = D3DFMT_D24S8;
	pp.Windowed = TRUE;

	IDirect3DDevice8 *dev = nullptr;
	CHECK_EQ(d3d->CreateDevice(0, D3DDEVTYPE_HAL, nullptr, D3DCREATE_HARDWARE_VERTEXPROCESSING, &pp, &dev), D3D_OK);
	CHECK(dev != nullptr);
	if (!dev)
	{
		d3d->Release();
		return;
	}
	CHECK(VkGfx_NativeActive());

	dev->BeginScene();
	dev->Clear(0, nullptr, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER, 0xFF1060C0u, 1.0f, 0);
	dev->SetVertexShader(D3DFVF_XYZRHW | D3DFVF_DIFFUSE);
	dev->SetRenderState(D3DRS_ZENABLE, D3DZB_FALSE);
	dev->SetRenderState(D3DRS_ZWRITEENABLE, FALSE);
	dev->SetRenderState(D3DRS_LIGHTING, FALSE);
	dev->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
	dev->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);

	const PreTransformedVertex tri[3] = {
		{ 128.0f, 24.0f, 0.5f, 1.0f, 0xFFFF0000u },
		{ 24.0f, 168.0f, 0.5f, 1.0f, 0xFFFF0000u },
		{ 232.0f, 168.0f, 0.5f, 1.0f, 0xFFFF0000u },
	};
	dev->DrawPrimitiveUP(D3DPT_TRIANGLELIST, 1, tri, sizeof(PreTransformedVertex));
	dev->EndScene();

	const char *shotPath = "test_vk_backend_shot.bmp";
	remove(shotPath);
	VkGfx_RequestScreenshot(shotPath);
	dev->Present(nullptr, nullptr, nullptr, nullptr);

	Shot shot;
	CHECK(LoadBmp(shotPath, shot));
	if (shot.width && shot.height)
	{
		CHECK_EQ(shot.width, 256);
		CHECK_EQ(shot.height, 192);

		// Background corner: the clear colour FF1060C0 (R 0x10, G 0x60, B 0xC0).
		const int bx = 4, by = 4;
		CHECK(PixelR(shot, bx, by) >= 8 && PixelR(shot, bx, by) <= 32);
		CHECK(PixelG(shot, bx, by) >= 72 && PixelG(shot, bx, by) <= 120);
		CHECK(PixelB(shot, bx, by) >= 168 && PixelB(shot, bx, by) <= 216);

		// Centre of the red triangle: R high, G and B low.
		const int cx = 128, cy = 112;
		CHECK(PixelR(shot, cx, cy) >= 200);
		CHECK(PixelG(shot, cx, cy) <= 64);
		CHECK(PixelB(shot, cx, cy) <= 64);

		// Outside the triangle but inside the frame stays the clear colour.
		const int ox = 240, oy = 180;
		CHECK(PixelR(shot, ox, oy) <= 32);
		CHECK(PixelB(shot, ox, oy) >= 168);
	}

	dev->Release();
	d3d->Release();
}
