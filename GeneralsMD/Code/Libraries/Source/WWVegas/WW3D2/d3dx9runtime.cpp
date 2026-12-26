/*
**	Command & Conquer Generals Zero Hour(tm)
**	Copyright 2025 Electronic Arts Inc.
**
**	This program is free software: you can redistribute it and/or modify
**	it under the terms of the GNU General Public License as published by
**	the Free Software Foundation, either version 3 of the License, or
**	(at your option) any later version.
**
**	This program is distributed in the hope that it will be useful,
**	but WITHOUT ANY WARRANTY; without even the implied warranty of
**	MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
**	GNU General Public License for more details.
**
**	You should have received a copy of the GNU General Public License
**	along with this program.  If not, see <http://www.gnu.org/licenses/>.
*/

#include "d3dx9runtime.h"
#include "d3dx9math.h"

#include <stdio.h>
#ifdef PLATFORM_LINUX
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>
#endif

D3DXAssembleShaderFunction			D3DXAssembleShader = NULL;
D3DXCompileShaderFunction			D3DXCompileShader = NULL;
D3DXDisassembleShaderFunction		D3DXDisassembleShader = NULL;
D3DXCreateTextureFunction			D3DXCreateTexture = NULL;
D3DXCreateCubeTextureFunction		D3DXCreateCubeTexture = NULL;
D3DXCreateVolumeTextureFunction		D3DXCreateVolumeTexture = NULL;
D3DXCreateTextureFromFileExFunction	D3DXCreateTextureFromFileExA = NULL;
D3DXFilterTextureFunction			D3DXFilterTexture = NULL;
D3DXLoadSurfaceFromSurfaceFunction	D3DXLoadSurfaceFromSurface = NULL;
D3DXGetFVFVertexSizeFunction		D3DXGetFVFVertexSize = NULL;
#ifndef PLATFORM_LINUX
D3DXMatrixInverseFunction	D3DXMatrixInverse = NULL;
D3DXMatrixBinaryFunction	D3DXMatrixMultiply = NULL;
D3DXMatrixUnaryFunction		D3DXMatrixTranspose = NULL;
D3DXMatrixTripleFunction	D3DXMatrixScaling = NULL;
D3DXMatrixTripleFunction	D3DXMatrixTranslation = NULL;
D3DXMatrixAngleFunction		D3DXMatrixRotationZ = NULL;
D3DXVec4TransformFunction	D3DXVec4Transform = NULL;
D3DXVec3TransformFunction	D3DXVec3Transform = NULL;
#endif
#ifndef PLATFORM_LINUX

// The last D3DX9 release, and the one d3d8to9 binds, so a machine that runs this fork
// today already has it.  There is no fallback to an earlier d3dx9_NN.dll on purpose:
// the earlier ones differ in behaviour, and a renderer that silently landed on one
// would be the hardest kind of bug to see.
static const char D3DX9_MODULE_NAME[] = "d3dx9_43.dll";

static HMODULE D3DX9Module = NULL;
static bool BindAttempted = false;
static bool BindSucceeded = false;

static void release_module(void);

struct ErrorName
{
	HRESULT Result;
	const char * Name;
};

// Every code the renderer's own paths return.  D3DERR values are D3D_OK plus the
// Direct3D facility, so they cannot be written as plain integers here.
static const ErrorName ERROR_NAMES[] =
{
	{ D3D_OK,							"D3D_OK" },
	{ D3DERR_DEVICELOST,				"D3DERR_DEVICELOST" },
	{ D3DERR_DEVICENOTRESET,			"D3DERR_DEVICENOTRESET" },
	{ D3DERR_DRIVERINTERNALERROR,		"D3DERR_DRIVERINTERNALERROR" },
	{ D3DERR_INVALIDCALL,				"D3DERR_INVALIDCALL" },
	{ D3DERR_INVALIDDEVICE,				"D3DERR_INVALIDDEVICE" },
	{ D3DERR_MOREDATA,					"D3DERR_MOREDATA" },
	{ D3DERR_NOTAVAILABLE,				"D3DERR_NOTAVAILABLE" },
	{ D3DERR_NOTFOUND,					"D3DERR_NOTFOUND" },
	{ D3DERR_OUTOFVIDEOMEMORY,			"D3DERR_OUTOFVIDEOMEMORY" },
	{ D3DERR_TOOMANYOPERATIONS,			"D3DERR_TOOMANYOPERATIONS" },
	{ D3DERR_UNSUPPORTEDALPHAARG,		"D3DERR_UNSUPPORTEDALPHAARG" },
	{ D3DERR_UNSUPPORTEDALPHAOPERATION,	"D3DERR_UNSUPPORTEDALPHAOPERATION" },
	{ D3DERR_UNSUPPORTEDCOLORARG,		"D3DERR_UNSUPPORTEDCOLORARG" },
	{ D3DERR_UNSUPPORTEDCOLOROPERATION,	"D3DERR_UNSUPPORTEDCOLOROPERATION" },
	{ D3DERR_UNSUPPORTEDFACTORVALUE,	"D3DERR_UNSUPPORTEDFACTORVALUE" },
	{ D3DERR_UNSUPPORTEDTEXTUREFILTER,	"D3DERR_UNSUPPORTEDTEXTUREFILTER" },
	{ D3DERR_WRONGTEXTUREFORMAT,		"D3DERR_WRONGTEXTUREFORMAT" },
	{ E_FAIL,							"E_FAIL" },
	{ E_INVALIDARG,						"E_INVALIDARG" },
	{ E_OUTOFMEMORY,					"E_OUTOFMEMORY" }
};
static const int ERROR_NAME_COUNT = sizeof(ERROR_NAMES) / sizeof(ERROR_NAMES[0]);
static const int ERROR_TEXT_SIZE = 32;

static char UnknownErrorText[ERROR_TEXT_SIZE] = "";

bool Bind_D3DX9_Runtime(void)
{
	if (BindAttempted) {
		return BindSucceeded;
	}
	BindAttempted = true;

	D3DX9Module = LoadLibraryA(D3DX9_MODULE_NAME);
	if (D3DX9Module == NULL) {
		return false;
	}

	D3DXAssembleShader = (D3DXAssembleShaderFunction)
		GetProcAddress(D3DX9Module, "D3DXAssembleShader");
	D3DXCompileShader = (D3DXCompileShaderFunction)
		GetProcAddress(D3DX9Module, "D3DXCompileShader");
	D3DXDisassembleShader = (D3DXDisassembleShaderFunction)
		GetProcAddress(D3DX9Module, "D3DXDisassembleShader");
	D3DXCreateTexture = (D3DXCreateTextureFunction)
		GetProcAddress(D3DX9Module, "D3DXCreateTexture");
	D3DXCreateCubeTexture = (D3DXCreateCubeTextureFunction)
		GetProcAddress(D3DX9Module, "D3DXCreateCubeTexture");
	D3DXCreateVolumeTexture = (D3DXCreateVolumeTextureFunction)
		GetProcAddress(D3DX9Module, "D3DXCreateVolumeTexture");
	D3DXCreateTextureFromFileExA = (D3DXCreateTextureFromFileExFunction)
		GetProcAddress(D3DX9Module, "D3DXCreateTextureFromFileExA");
	D3DXFilterTexture = (D3DXFilterTextureFunction)
		GetProcAddress(D3DX9Module, "D3DXFilterTexture");
	D3DXLoadSurfaceFromSurface = (D3DXLoadSurfaceFromSurfaceFunction)
		GetProcAddress(D3DX9Module, "D3DXLoadSurfaceFromSurface");
	D3DXGetFVFVertexSize = (D3DXGetFVFVertexSizeFunction)
		GetProcAddress(D3DX9Module, "D3DXGetFVFVertexSize");

	D3DXMatrixInverse = (D3DXMatrixInverseFunction)
		GetProcAddress(D3DX9Module, "D3DXMatrixInverse");
	D3DXMatrixMultiply = (D3DXMatrixBinaryFunction)
		GetProcAddress(D3DX9Module, "D3DXMatrixMultiply");
	D3DXMatrixTranspose = (D3DXMatrixUnaryFunction)
		GetProcAddress(D3DX9Module, "D3DXMatrixTranspose");
	D3DXMatrixScaling = (D3DXMatrixTripleFunction)
		GetProcAddress(D3DX9Module, "D3DXMatrixScaling");
	D3DXMatrixTranslation = (D3DXMatrixTripleFunction)
		GetProcAddress(D3DX9Module, "D3DXMatrixTranslation");
	D3DXMatrixRotationZ = (D3DXMatrixAngleFunction)
		GetProcAddress(D3DX9Module, "D3DXMatrixRotationZ");
	D3DXVec4Transform = (D3DXVec4TransformFunction)
		GetProcAddress(D3DX9Module, "D3DXVec4Transform");
	D3DXVec3Transform = (D3DXVec3TransformFunction)
		GetProcAddress(D3DX9Module, "D3DXVec3Transform");

	if (D3DXAssembleShader != NULL
		&& D3DXCompileShader != NULL
		&& D3DXDisassembleShader != NULL
		&& D3DXCreateTexture != NULL
		&& D3DXCreateCubeTexture != NULL
		&& D3DXCreateVolumeTexture != NULL
		&& D3DXCreateTextureFromFileExA != NULL
		&& D3DXFilterTexture != NULL
		&& D3DXLoadSurfaceFromSurface != NULL
		&& D3DXGetFVFVertexSize != NULL
		&& D3DXMatrixInverse != NULL
		&& D3DXMatrixMultiply != NULL
		&& D3DXMatrixTranspose != NULL
		&& D3DXMatrixScaling != NULL
		&& D3DXMatrixTranslation != NULL
		&& D3DXMatrixRotationZ != NULL
		&& D3DXVec4Transform != NULL
		&& D3DXVec3Transform != NULL) {
		atexit(release_module);
		BindSucceeded = true;
		return true;
	}

	release_module();
	return false;
}

static void release_module(void)
{
	D3DXAssembleShader = NULL;
	D3DXCompileShader = NULL;
	D3DXDisassembleShader = NULL;
	D3DXCreateTexture = NULL;
	D3DXCreateCubeTexture = NULL;
	D3DXCreateVolumeTexture = NULL;
	D3DXCreateTextureFromFileExA = NULL;
	D3DXFilterTexture = NULL;
	D3DXLoadSurfaceFromSurface = NULL;
	D3DXGetFVFVertexSize = NULL;

	D3DXMatrixInverse = NULL;
	D3DXMatrixMultiply = NULL;
	D3DXMatrixTranspose = NULL;
	D3DXMatrixScaling = NULL;
	D3DXMatrixTranslation = NULL;
	D3DXMatrixRotationZ = NULL;
	D3DXVec4Transform = NULL;
	D3DXVec3Transform = NULL;

	if (D3DX9Module != NULL) {
		FreeLibrary(D3DX9Module);
		D3DX9Module = NULL;
	}
}

void Unbind_D3DX9_Runtime(void)
{
	release_module();
	BindAttempted = false;
	BindSucceeded = false;
}

const char * Get_D3D_Error_String(HRESULT result)
{
	for (int index = 0; index < ERROR_NAME_COUNT; ++index) {
		if (ERROR_NAMES[index].Result == result) {
			return ERROR_NAMES[index].Name;
		}
	}
	_snprintf(UnknownErrorText, ERROR_TEXT_SIZE, "0x%08lx", (unsigned long)result);
	UnknownErrorText[ERROR_TEXT_SIZE - 1] = '\0';
	return UnknownErrorText;
}

#else // PLATFORM_LINUX
static HRESULT WINAPI Linux_D3DXCreateTexture(LPDIRECT3DDEVICE9 device,
	UINT width, UINT height, UINT mip_levels, DWORD usage, D3DFORMAT format, D3DPOOL pool,
	LPDIRECT3DTEXTURE9 * texture)
{
	if (device) {
		return device->CreateTexture(width, height, mip_levels, usage, format, pool, texture, NULL);
	}
	static IDirect3DTexture9 s_tex;
	if (texture) *texture = &s_tex;
	return 0;
}

static HRESULT WINAPI Linux_D3DXCreateTextureFromFileExA(LPDIRECT3DDEVICE9 device,
	LPCSTR file_name, UINT width, UINT height, UINT mip_levels, DWORD usage, D3DFORMAT format,
	D3DPOOL pool, DWORD filter, DWORD mip_filter, D3DCOLOR colour_key, D3DXIMAGE_INFO * info,
	PALETTEENTRY * palette, LPDIRECT3DTEXTURE9 * texture)
{
	if (device) {
		return device->CreateTexture(width, height, mip_levels, usage, format, pool, texture, NULL);
	}
	static IDirect3DTexture9 s_tex;
	if (texture) *texture = &s_tex;
	return 0;
}

// ---- surface format conversion and filtering ----------------------------------------------
// Adapted from the zero-hour-remake backend's D3DX8Compat/D3DX8Surface.cpp (GPL-3.0-or-later):
// D3DXFilterTexture builds the mip chains of the terrain atlas and the tree textures, and
// without it levels 1..n stay empty and the terrain samples black past mip 0.
namespace
{

struct D3DX9Px { float a, r, g, b; };

bool D3DX9IsDXT(D3DFORMAT f)
{
	return f == D3DFMT_DXT1 || f == D3DFMT_DXT2 || f == D3DFMT_DXT3 || f == D3DFMT_DXT4 || f == D3DFMT_DXT5;
}

bool D3DX9BytesPerPixel(D3DFORMAT f, UINT & bpp)
{
	switch (f) {
		case D3DFMT_A8R8G8B8: case D3DFMT_X8R8G8B8: bpp = 4; return true;
		case D3DFMT_R5G6B5: case D3DFMT_A1R5G5B5: case D3DFMT_X1R5G5B5: case D3DFMT_A4R4G4B4:
		case D3DFMT_A8L8: bpp = 2; return true;
		case D3DFMT_R8G8B8: bpp = 3; return true;
		case D3DFMT_L8: case D3DFMT_A8: bpp = 1; return true;
		default: return false;
	}
}

float D3DX9Norm(unsigned v, unsigned bits) { return float(v) / float((1u << bits) - 1); }

unsigned D3DX9Quant(float v, unsigned bits)
{
	v = std::min(1.0f, std::max(0.0f, v));
	return unsigned(v * float((1u << bits) - 1) + 0.5f);
}

D3DX9Px D3DX9DecodePx(D3DFORMAT f, const BYTE * p)
{
	switch (f) {
		case D3DFMT_A8R8G8B8: case D3DFMT_X8R8G8B8: {
			DWORD v; memcpy(&v, p, 4);
			return { f == D3DFMT_X8R8G8B8 ? 1.0f : D3DX9Norm(v >> 24, 8), D3DX9Norm((v >> 16) & 255, 8), D3DX9Norm((v >> 8) & 255, 8), D3DX9Norm(v & 255, 8) };
		}
		case D3DFMT_R8G8B8: return { 1.0f, D3DX9Norm(p[2], 8), D3DX9Norm(p[1], 8), D3DX9Norm(p[0], 8) };
		case D3DFMT_R5G6B5: { WORD v; memcpy(&v, p, 2); return { 1.0f, D3DX9Norm(v >> 11, 5), D3DX9Norm((v >> 5) & 63, 6), D3DX9Norm(v & 31, 5) }; }
		case D3DFMT_A1R5G5B5: case D3DFMT_X1R5G5B5: {
			WORD v; memcpy(&v, p, 2);
			return { f == D3DFMT_X1R5G5B5 ? 1.0f : float(v >> 15), D3DX9Norm((v >> 10) & 31, 5), D3DX9Norm((v >> 5) & 31, 5), D3DX9Norm(v & 31, 5) };
		}
		case D3DFMT_A4R4G4B4: { WORD v; memcpy(&v, p, 2); return { D3DX9Norm(v >> 12, 4), D3DX9Norm((v >> 8) & 15, 4), D3DX9Norm((v >> 4) & 15, 4), D3DX9Norm(v & 15, 4) }; }
		case D3DFMT_A8L8: { WORD v; memcpy(&v, p, 2); const float l = D3DX9Norm(v & 255, 8); return { D3DX9Norm(v >> 8, 8), l, l, l }; }
		case D3DFMT_L8: { const float l = D3DX9Norm(*p, 8); return { 1.0f, l, l, l }; }
		case D3DFMT_A8: return { D3DX9Norm(*p, 8), 0, 0, 0 };
		default: return { 1, 0, 0, 0 };
	}
}

void D3DX9EncodePx(D3DFORMAT f, BYTE * p, const D3DX9Px & c)
{
	switch (f) {
		case D3DFMT_A8R8G8B8: case D3DFMT_X8R8G8B8: {
			const DWORD v = ((f == D3DFMT_X8R8G8B8 ? 255u : D3DX9Quant(c.a, 8)) << 24) | (D3DX9Quant(c.r, 8) << 16) | (D3DX9Quant(c.g, 8) << 8) | D3DX9Quant(c.b, 8);
			memcpy(p, &v, 4); break;
		}
		case D3DFMT_R8G8B8: p[2] = BYTE(D3DX9Quant(c.r, 8)); p[1] = BYTE(D3DX9Quant(c.g, 8)); p[0] = BYTE(D3DX9Quant(c.b, 8)); break;
		case D3DFMT_R5G6B5: { const WORD v = WORD((D3DX9Quant(c.r, 5) << 11) | (D3DX9Quant(c.g, 6) << 5) | D3DX9Quant(c.b, 5)); memcpy(p, &v, 2); break; }
		case D3DFMT_A1R5G5B5: case D3DFMT_X1R5G5B5: {
			const WORD v = WORD(((f == D3DFMT_X1R5G5B5 ? 1u : D3DX9Quant(c.a, 1)) << 15) | (D3DX9Quant(c.r, 5) << 10) | (D3DX9Quant(c.g, 5) << 5) | D3DX9Quant(c.b, 5));
			memcpy(p, &v, 2); break;
		}
		case D3DFMT_A4R4G4B4: { const WORD v = WORD((D3DX9Quant(c.a, 4) << 12) | (D3DX9Quant(c.r, 4) << 8) | (D3DX9Quant(c.g, 4) << 4) | D3DX9Quant(c.b, 4)); memcpy(p, &v, 2); break; }
		case D3DFMT_A8L8: { const WORD v = WORD((D3DX9Quant(c.a, 8) << 8) | D3DX9Quant((c.r + c.g + c.b) / 3.0f, 8)); memcpy(p, &v, 2); break; }
		case D3DFMT_L8: *p = BYTE(D3DX9Quant((c.r + c.g + c.b) / 3.0f, 8)); break;
		case D3DFMT_A8: *p = BYTE(D3DX9Quant(c.a, 8)); break;
		default: break;
	}
}

D3DX9Px D3DX9From565(unsigned c) { return { 1.0f, D3DX9Norm(c >> 11, 5), D3DX9Norm((c >> 5) & 63, 6), D3DX9Norm(c & 31, 5) }; }

void D3DX9DecodeColorBlock(const BYTE * b, D3DX9Px out[16], bool dxt1)
{
	WORD c0, c1; memcpy(&c0, b, 2); memcpy(&c1, b + 2, 2);
	DWORD bits; memcpy(&bits, b + 4, 4);
	D3DX9Px pal[4] = { D3DX9From565(c0), D3DX9From565(c1), {}, {} };
	if (c0 > c1 || !dxt1) {
		const D3DX9Px & a = pal[0], & b1 = pal[1];
		pal[2] = { 1, (2 * a.r + b1.r) / 3, (2 * a.g + b1.g) / 3, (2 * a.b + b1.b) / 3 };
		pal[3] = { 1, (a.r + 2 * b1.r) / 3, (a.g + 2 * b1.g) / 3, (a.b + 2 * b1.b) / 3 };
	} else {
		pal[2] = { 1, (pal[0].r + pal[1].r) * 0.5f, (pal[0].g + pal[1].g) * 0.5f, (pal[0].b + pal[1].b) * 0.5f };
		pal[3] = { 0, 0, 0, 0 };
	}
	for (int i = 0; i < 16; ++i) out[i] = pal[(bits >> (2 * i)) & 3];
}

void D3DX9DecodeBlock(D3DFORMAT f, const BYTE * b, D3DX9Px out[16])
{
	if (f == D3DFMT_DXT1) { D3DX9DecodeColorBlock(b, out, true); return; }
	D3DX9DecodeColorBlock(b + 8, out, false);
	if (f == D3DFMT_DXT2 || f == D3DFMT_DXT3) {
		for (int i = 0; i < 16; ++i) {
			const unsigned v = (b[i / 2] >> ((i & 1) * 4)) & 15;
			out[i].a = D3DX9Norm(v, 4);
		}
	} else {
		float a[8]; a[0] = b[0] / 255.0f; a[1] = b[1] / 255.0f;
		if (b[0] > b[1]) for (int k = 1; k < 7; ++k) a[1 + k] = ((7 - k) * a[0] + k * a[1]) / 7.0f;
		else { for (int k = 1; k < 5; ++k) a[1 + k] = ((5 - k) * a[0] + k * a[1]) / 5.0f; a[6] = 0; a[7] = 1; }
		uint64_t bits = 0; memcpy(&bits, b + 2, 6);
		for (int i = 0; i < 16; ++i) out[i].a = a[(bits >> (3 * i)) & 7];
	}
}

void D3DX9EncodeColorBlock(const D3DX9Px in[16], BYTE * b, bool dxt1)
{
	bool hasAlpha = false;
	float lo[3] = { 1, 1, 1 }, hi[3] = { 0, 0, 0 };
	for (int i = 0; i < 16; ++i) {
		if (dxt1 && in[i].a < 0.5f) { hasAlpha = true; continue; }
		const float v[3] = { in[i].r, in[i].g, in[i].b };
		for (int c = 0; c < 3; ++c) { lo[c] = std::min(lo[c], v[c]); hi[c] = std::max(hi[c], v[c]); }
	}
	if (lo[0] > hi[0]) { lo[0] = lo[1] = lo[2] = hi[0] = hi[1] = hi[2] = 0; }
	for (int c = 0; c < 3; ++c) { const float d = (hi[c] - lo[c]) * (1.0f / 16); lo[c] += d; hi[c] -= d; }
	auto pack = [](const float * v) { return unsigned((D3DX9Quant(v[0], 5) << 11) | (D3DX9Quant(v[1], 6) << 5) | D3DX9Quant(v[2], 5)); };
	unsigned c0 = pack(hi), c1 = pack(lo);
	bool fourColor = true;
	if (hasAlpha) {
		if (c0 > c1) { unsigned t = c0; c0 = c1; c1 = t; }
		fourColor = false;
	} else if (c0 < c1) {
		unsigned t = c0; c0 = c1; c1 = t;
	}
	const D3DX9Px p0 = D3DX9From565(c0), p1 = D3DX9From565(c1);
	D3DX9Px pal[4] = { p0, p1, {}, {} };
	if (fourColor) {
		pal[2] = { 1, (2 * p0.r + p1.r) / 3, (2 * p0.g + p1.g) / 3, (2 * p0.b + p1.b) / 3 };
		pal[3] = { 1, (p0.r + 2 * p1.r) / 3, (p0.g + 2 * p1.g) / 3, (p0.b + 2 * p1.b) / 3 };
	} else {
		pal[2] = { 1, (p0.r + p1.r) / 2, (p0.g + p1.g) / 2, (p0.b + p1.b) / 2 };
	}
	DWORD idx = 0;
	for (int i = 0; i < 16; ++i) {
		int best = 0;
		if (!fourColor && in[i].a < 0.5f) best = 3;
		else {
			float bd = 1e9f;
			for (int k = 0; k < (fourColor ? 4 : 3); ++k) {
				const float dr = in[i].r - pal[k].r, dg = in[i].g - pal[k].g, db = in[i].b - pal[k].b;
				const float d = dr * dr + dg * dg + db * db;
				if (d < bd) { bd = d; best = k; }
			}
		}
		idx |= DWORD(best) << (2 * i);
	}
	const WORD w0 = WORD(c0), w1 = WORD(c1);
	memcpy(b, &w0, 2); memcpy(b + 2, &w1, 2); memcpy(b + 4, &idx, 4);
}

void D3DX9EncodeBlock(D3DFORMAT f, const D3DX9Px in[16], BYTE * b)
{
	if (f == D3DFMT_DXT1) { D3DX9EncodeColorBlock(in, b, true); return; }
	if (f == D3DFMT_DXT2 || f == D3DFMT_DXT3) {
		for (int i = 0; i < 8; ++i) b[i] = BYTE(D3DX9Quant(in[2 * i].a, 4) | (D3DX9Quant(in[2 * i + 1].a, 4) << 4));
	} else {
		float lo = 1, hi = 0;
		for (int i = 0; i < 16; ++i) { lo = std::min(lo, in[i].a); hi = std::max(hi, in[i].a); }
		const unsigned a0 = D3DX9Quant(hi, 8), a1 = D3DX9Quant(lo, 8);
		b[0] = BYTE(a0); b[1] = BYTE(a1);
		float pal[8]; pal[0] = a0 / 255.0f; pal[1] = a1 / 255.0f;
		if (a0 > a1) for (int k = 1; k < 7; ++k) pal[1 + k] = ((7 - k) * pal[0] + k * pal[1]) / 7.0f;
		else for (int k = 2; k < 8; ++k) pal[k] = pal[0];
		uint64_t bits = 0;
		for (int i = 0; i < 16; ++i) {
			int best = 0; float bd = 1e9f;
			for (int k = 0; k < 8; ++k) { const float d = std::fabs(in[i].a - pal[k]); if (d < bd) { bd = d; best = k; } }
			bits |= uint64_t(best) << (3 * i);
		}
		memcpy(b + 2, &bits, 6);
	}
	D3DX9EncodeColorBlock(in, b + 8, false);
}

struct D3DX9Image { int w = 0, h = 0; std::vector<D3DX9Px> px; };

bool D3DX9ReadSurface(IDirect3DSurface9 * s, const D3DSURFACE_DESC & d, const RECT & r, D3DX9Image & out)
{
	D3DLOCKED_RECT lr;
	if (FAILED(s->LockRect(&lr, nullptr, D3DLOCK_READONLY))) return false;
	out.w = r.right - r.left; out.h = r.bottom - r.top;
	if (out.w <= 0 || out.h <= 0) { s->UnlockRect(); return false; }
	out.px.resize(size_t(out.w) * out.h);
	const BYTE * base = (const BYTE *)lr.pBits;
	if (D3DX9IsDXT(d.Format)) {
		const int bsz = d.Format == D3DFMT_DXT1 ? 8 : 16;
		for (int y = 0; y < out.h; ++y)
			for (int x = 0; x < out.w; ++x) {
				const int sx = r.left + x, sy = r.top + y;
				D3DX9Px blk[16];
				D3DX9DecodeBlock(d.Format, base + (sy / 4) * lr.Pitch + (sx / 4) * bsz, blk);
				out.px[size_t(y) * out.w + x] = blk[(sy & 3) * 4 + (sx & 3)];
			}
	} else {
		UINT bpp = 0; D3DX9BytesPerPixel(d.Format, bpp);
		for (int y = 0; y < out.h; ++y)
			for (int x = 0; x < out.w; ++x)
				out.px[size_t(y) * out.w + x] = D3DX9DecodePx(d.Format, base + (r.top + y) * lr.Pitch + (r.left + x) * bpp);
	}
	s->UnlockRect();
	return true;
}

bool D3DX9WriteSurface(IDirect3DSurface9 * s, const D3DSURFACE_DESC & d, const RECT & r, const D3DX9Image & in)
{
	D3DLOCKED_RECT lr;
	if (FAILED(s->LockRect(&lr, nullptr, 0))) return false;
	BYTE * base = (BYTE *)lr.pBits;
	if (D3DX9IsDXT(d.Format)) {
		const int bsz = d.Format == D3DFMT_DXT1 ? 8 : 16;
		for (int by = r.top / 4; by < (r.bottom + 3) / 4; ++by)
			for (int bx = r.left / 4; bx < (r.right + 3) / 4; ++bx) {
				D3DX9Px blk[16];
				for (int j = 0; j < 4; ++j)
					for (int i = 0; i < 4; ++i) {
						const int x = std::min(std::max<int>(bx * 4 + i - r.left, 0), in.w - 1);
						const int y = std::min(std::max<int>(by * 4 + j - r.top, 0), in.h - 1);
						blk[j * 4 + i] = in.px[size_t(y) * in.w + x];
					}
				D3DX9EncodeBlock(d.Format, blk, base + by * lr.Pitch + bx * bsz);
			}
	} else {
		UINT bpp = 0; D3DX9BytesPerPixel(d.Format, bpp);
		for (int y = 0; y < in.h; ++y)
			for (int x = 0; x < in.w; ++x)
				D3DX9EncodePx(d.Format, base + (r.top + y) * lr.Pitch + (r.left + x) * bpp, in.px[size_t(y) * in.w + x]);
	}
	s->UnlockRect();
	return true;
}

D3DX9Image D3DX9Resample(const D3DX9Image & src, int dw, int dh)
{
	if (src.w == dw && src.h == dh) return src;
	D3DX9Image out; out.w = dw; out.h = dh; out.px.resize(size_t(dw) * dh);
	for (int y = 0; y < dh; ++y)
		for (int x = 0; x < dw; ++x) {
			D3DX9Px acc = { 0, 0, 0, 0 };
			if (dw <= src.w && dh <= src.h) {
				const int x0 = x * src.w / dw, x1 = std::max(x0 + 1, (x + 1) * src.w / dw);
				const int y0 = y * src.h / dh, y1 = std::max(y0 + 1, (y + 1) * src.h / dh);
				int n = 0;
				for (int yy = y0; yy < y1; ++yy)
					for (int xx = x0; xx < x1; ++xx) {
						const D3DX9Px & p = src.px[size_t(yy) * src.w + xx];
						acc.a += p.a; acc.r += p.r; acc.g += p.g; acc.b += p.b; ++n;
					}
				const float inv = 1.0f / n; acc = { acc.a * inv, acc.r * inv, acc.g * inv, acc.b * inv };
			} else {
				const float fx = (x + 0.5f) * src.w / dw - 0.5f, fy = (y + 0.5f) * src.h / dh - 0.5f;
				const int x0 = (int)std::floor(fx), y0 = (int)std::floor(fy);
				const float tx = fx - x0, ty = fy - y0;
				auto at = [&](int xx, int yy) -> const D3DX9Px & {
					return src.px[size_t(std::min(std::max(yy, 0), src.h - 1)) * src.w + std::min(std::max(xx, 0), src.w - 1)];
				};
				const D3DX9Px & p00 = at(x0, y0), & p10 = at(x0 + 1, y0), & p01 = at(x0, y0 + 1), & p11 = at(x0 + 1, y0 + 1);
				auto lerp = [&](float a, float b, float c, float d) { return (a * (1 - tx) + b * tx) * (1 - ty) + (c * (1 - tx) + d * tx) * ty; };
				acc = { lerp(p00.a, p10.a, p01.a, p11.a), lerp(p00.r, p10.r, p01.r, p11.r), lerp(p00.g, p10.g, p01.g, p11.g), lerp(p00.b, p10.b, p01.b, p11.b) };
			}
			out.px[size_t(y) * dw + x] = acc;
		}
	return out;
}

bool D3DX9Supported(D3DFORMAT f) { UINT b; return D3DX9IsDXT(f) || D3DX9BytesPerPixel(f, b); }

} // namespace

static HRESULT WINAPI Linux_D3DXLoadSurfaceFromSurface(LPDIRECT3DSURFACE9 pDestSurface,
	const PALETTEENTRY * pDestPalette, const RECT * pDestRect,
	LPDIRECT3DSURFACE9 pSrcSurface, const PALETTEENTRY * pSrcPalette,
	const RECT * pSrcRect, DWORD Filter, D3DCOLOR ColorKey);

static HRESULT WINAPI Linux_D3DXFilterTexture(LPDIRECT3DBASETEXTURE9 pBaseTexture,
	const PALETTEENTRY * pPalette, DWORD SrcLevel, DWORD MipFilter)
{
	(void)pPalette;
	(void)MipFilter;
	if (!pBaseTexture)
		return D3DERR_INVALIDCALL;
	IDirect3DTexture9 * tex = (IDirect3DTexture9 *)pBaseTexture;
	const DWORD levels = tex->GetLevelCount();
	for (DWORD l = SrcLevel; l + 1 < levels; ++l) {
		IDirect3DSurface9 * s = nullptr;
		IDirect3DSurface9 * d = nullptr;
		if (FAILED(tex->GetSurfaceLevel(l, &s)))
			return D3DERR_INVALIDCALL;
		if (FAILED(tex->GetSurfaceLevel(l + 1, &d))) {
			s->Release();
			return D3DERR_INVALIDCALL;
		}
		const HRESULT hr = Linux_D3DXLoadSurfaceFromSurface(d, nullptr, nullptr, s, nullptr, nullptr, D3DX_FILTER_BOX, 0);
		s->Release();
		d->Release();
		if (FAILED(hr))
			return hr;
	}
	return D3D_OK;
}

static HRESULT WINAPI Linux_D3DXLoadSurfaceFromSurface(LPDIRECT3DSURFACE9 pDestSurface,
	const PALETTEENTRY * pDestPalette, const RECT * pDestRect,
	LPDIRECT3DSURFACE9 pSrcSurface, const PALETTEENTRY * pSrcPalette,
	const RECT * pSrcRect, DWORD Filter, D3DCOLOR ColorKey)
{
	(void)pDestPalette;
	(void)pSrcPalette;
	(void)Filter;
	(void)ColorKey;
	if (!pDestSurface || !pSrcSurface)
		return D3DERR_INVALIDCALL;
	D3DSURFACE_DESC sd, dd;
	pSrcSurface->GetDesc(&sd);
	pDestSurface->GetDesc(&dd);
	if (!D3DX9Supported(sd.Format) || !D3DX9Supported(dd.Format))
		return D3D_Copy_Surface_Rects(pDestSurface, pDestRect, pSrcSurface, pSrcRect);

	const RECT sr = pSrcRect ? *pSrcRect : RECT{ 0, 0, (LONG)sd.Width, (LONG)sd.Height };
	const RECT dr = pDestRect ? *pDestRect : RECT{ 0, 0, (LONG)dd.Width, (LONG)dd.Height };

	// Same compressed format and size: copy the blocks untouched.
	if (sd.Format == dd.Format && D3DX9IsDXT(sd.Format) && !pSrcRect && !pDestRect && sd.Width == dd.Width && sd.Height == dd.Height) {
		D3DLOCKED_RECT sl, dl;
		if (FAILED(pSrcSurface->LockRect(&sl, nullptr, D3DLOCK_READONLY)))
			return D3DERR_INVALIDCALL;
		if (FAILED(pDestSurface->LockRect(&dl, nullptr, 0))) {
			pSrcSurface->UnlockRect();
			return D3DERR_INVALIDCALL;
		}
		const UINT bsz = sd.Format == D3DFMT_DXT1 ? 8 : 16;
		const UINT rows = (sd.Height + 3) / 4, rowBytes = ((sd.Width + 3) / 4) * bsz;
		for (UINT y = 0; y < rows; ++y)
			memcpy((BYTE *)dl.pBits + y * dl.Pitch, (const BYTE *)sl.pBits + y * sl.Pitch, rowBytes);
		pDestSurface->UnlockRect();
		pSrcSurface->UnlockRect();
		return D3D_OK;
	}

	D3DX9Image img;
	if (!D3DX9ReadSurface(pSrcSurface, sd, sr, img))
		return D3DERR_INVALIDCALL;
	const D3DX9Image scaled = D3DX9Resample(img, dr.right - dr.left, dr.bottom - dr.top);
	return D3DX9WriteSurface(pDestSurface, dd, dr, scaled) ? D3D_OK : D3DERR_INVALIDCALL;
}
static HRESULT WINAPI Linux_D3DXAssembleShader(LPCSTR source, UINT source_length,
	const D3DXMACRO * defines, LPD3DXINCLUDE include, DWORD flags,
	LPD3DXBUFFER * shader, LPD3DXBUFFER * errors)
{
	static uint32_t s_dummyCode[16] = { 0xFFFF0101, 0x0000FFFF };
	struct DummyBuffer : public ID3DXBuffer {
		DummyBuffer() {
			pBuffer = s_dummyCode;
			Size = sizeof(s_dummyCode);
		}
	};
	static DummyBuffer s_buf;
	if (shader) *shader = &s_buf;
	if (errors) *errors = NULL;
	return 0;
}

static HRESULT WINAPI Linux_D3DXCompileShader(LPCSTR src, UINT len,
	const D3DXMACRO * defines, LPD3DXINCLUDE include, LPCSTR fn, LPCSTR profile,
	DWORD flags, LPD3DXBUFFER * shader, LPD3DXBUFFER * errors, void ** table)
{
	if (shader) {
		static uint32_t s_code[2] = { 0, 0 };
		struct DummyBuffer : public ID3DXBuffer {
			DummyBuffer() { pBuffer = s_code; Size = sizeof(s_code); }
		};
		static DummyBuffer s_buf;
		*shader = &s_buf;
	}
	return 0;
}

static HRESULT WINAPI Linux_D3DXDisassembleShader(const DWORD * shader, BOOL comments,
	LPCSTR comments_str, LPD3DXBUFFER * disassembly)
{
	if (disassembly) {
		static char s_disasm[] = "ps_1_1\n";
		struct DummyBuffer : public ID3DXBuffer {
			DummyBuffer() { pBuffer = s_disasm; Size = sizeof(s_disasm); }
		};
		static DummyBuffer s_buf;
		*disassembly = &s_buf;
	}
	return 0;
}

bool Bind_D3DX9_Runtime(void) {
	D3DXAssembleShader = Linux_D3DXAssembleShader;
	D3DXCompileShader = Linux_D3DXCompileShader;
	D3DXDisassembleShader = Linux_D3DXDisassembleShader;
	D3DXCreateTexture = Linux_D3DXCreateTexture;
	D3DXCreateTextureFromFileExA = Linux_D3DXCreateTextureFromFileExA;
	D3DXFilterTexture = Linux_D3DXFilterTexture;
	D3DXLoadSurfaceFromSurface = Linux_D3DXLoadSurfaceFromSurface;
	return true;
}
void Unbind_D3DX9_Runtime(void) {}
const char * Get_D3D_Error_String(HRESULT) { return "D3D_OK"; }
#endif // PLATFORM_LINUX

UINT Get_FVF_Vertex_Size(DWORD fvf)
{
#ifndef PLATFORM_LINUX
	if (!Bind_D3DX9_Runtime()) {
		return 0;
	}
	return D3DXGetFVFVertexSize(fvf);
#else
    UINT size = 0;
    DWORD pos = fvf & D3DFVF_POSITION_MASK;
    if (pos == D3DFVF_XYZ) size += 3 * sizeof(float);
    else if (pos == D3DFVF_XYZRHW) size += 4 * sizeof(float);
    else if (pos == D3DFVF_XYZB1) size += 4 * sizeof(float);
    else if (pos == D3DFVF_XYZB2) size += 5 * sizeof(float);
    else if (pos == D3DFVF_XYZB3) size += 6 * sizeof(float);
    else if (pos == D3DFVF_XYZB4) size += 7 * sizeof(float);
    else if (pos == D3DFVF_XYZB5) size += 8 * sizeof(float);

    if (fvf & D3DFVF_NORMAL) size += 3 * sizeof(float);
    if (fvf & 0x020) size += 1 * sizeof(float);
    if (fvf & D3DFVF_DIFFUSE) size += sizeof(DWORD);
    if (fvf & D3DFVF_SPECULAR) size += sizeof(DWORD);

    UINT numTex = (fvf & D3DFVF_TEXCOUNT_MASK) >> D3DFVF_TEXCOUNT_SHIFT;
    for (UINT i = 0; i < numTex; ++i) {
        DWORD coordSize = (fvf >> (16 + i * 2)) & 3;
        if (coordSize == 0) size += 2 * sizeof(float);
        else if (coordSize == 1) size += 3 * sizeof(float);
        else if (coordSize == 2) size += 4 * sizeof(float);
        else if (coordSize == 3) size += 1 * sizeof(float);
    }
    return size;
#endif
}
