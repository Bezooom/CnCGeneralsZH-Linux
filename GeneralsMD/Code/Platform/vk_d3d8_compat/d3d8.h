// Minimal Direct3D 8 API surface for the native Vulkan backend on Linux.
//
// The Vulkan backend (WW3D2/gfx_vulkan.cpp, gfx_null.cpp, gfx_mem.h) implements the
// Direct3D 8 interfaces the game engine talks to and is written against <d3d8.h>.
// On Windows that header comes from the DirectX 8 SDK; this file provides the subset
// the backend and its null scaffolding need, so the same sources compile on Linux.
// Only the names the backend references are declared; add entries when a ported
// source needs them rather than pulling the whole SDK surface in.
#pragma once

#include "gfx_linux_compat.h"
#include <stdint.h>

typedef DWORD D3DCOLOR;
#ifndef CONST
#define CONST const
#endif
#ifndef INT
typedef int INT;
#endif

#ifndef HMONITOR
typedef void *HMONITOR;
#endif
typedef const GUID &REFIID;
typedef const GUID &REFGUID;

typedef D3DCOLOR (*LPD3DENUMTEXTUREFORMATSCALLBACK)();
struct tagPALETTEENTRY { BYTE peRed, peGreen, peBlue, peFlags; };
typedef tagPALETTEENTRY PALETTEENTRY;
struct tagRGNDATAHEADER { DWORD dwSize, iType, nCount, nRgnSize; RECT rcBound; };
struct tagRGNDATA { tagRGNDATAHEADER rdh; char Buffer[1]; };
typedef tagRGNDATA RGNDATA;

// ---- constants -------------------------------------------------------------------------------------

#define D3D_OK ((HRESULT)0L)
#define D3DERR_INVALIDCALL ((HRESULT)0x8876086CL)
#define D3DERR_NOTAVAILABLE ((HRESULT)0x8876086AL)
#define D3D_SDK_VERSION 220

#define D3DPS_VERSION(Major, Minor) (0xFFFF0000u | ((DWORD)(Major) << 8) | (DWORD)(Minor))
#define D3DVS_VERSION(Major, Minor) (0xFFFF0000u | ((DWORD)(Major) << 8) | (DWORD)(Minor))

#define D3DADAPTER_DEFAULT 0

#define D3DCLEAR_TARGET 0x00000001u
#define D3DCLEAR_ZBUFFER 0x00000002u
#define D3DCLEAR_STENCIL 0x00000004u

#define D3DCREATE_FPU_PRESERVE 0x00000002u
#define D3DCREATE_MULTITHREADED 0x00000004u
#define D3DCREATE_PUREDEVICE 0x00000010u
#define D3DCREATE_SOFTWARE_VERTEXPROCESSING 0x00000020u
#define D3DCREATE_HARDWARE_VERTEXPROCESSING 0x00000040u
#define D3DCREATE_MIXED_VERTEXPROCESSING 0x00000080u

#define D3DUSAGE_RENDERTARGET 0x00000001u
#define D3DUSAGE_DEPTHSTENCIL 0x00000002u
#define D3DUSAGE_WRITEONLY 0x00000008u
#define D3DUSAGE_SOFTWAREPROCESSING 0x00000010u
#define D3DUSAGE_POINTS 0x00000040u
#define D3DUSAGE_RTPATCHES 0x00000080u
#define D3DUSAGE_NPATCHES 0x00000100u
#define D3DUSAGE_DYNAMIC 0x00000200u

#define D3DLOCK_READONLY 0x00000010u
#define D3DLOCK_NOSYSLOCK 0x00000800u
#define D3DLOCK_NOOVERWRITE 0x00001000u
#define D3DLOCK_DISCARD 0x00002000u
#define D3DLOCK_NO_DIRTY_UPDATE 0x00004000u

#define D3DWRAP_U 0x00000001u
#define D3DWRAP_V 0x00000002u
#define D3DWRAP_W 0x00000004u

#define D3DTTFF_DISABLE 0
#define D3DTTFF_COUNT1 1
#define D3DTTFF_COUNT2 2
#define D3DTTFF_COUNT3 3
#define D3DTTFF_COUNT4 4
#define D3DTTFF_PROJECTED 256

#define D3DMCS_MATERIAL 0
#define D3DMCS_COLOR1 1
#define D3DMCS_COLOR2 2

#define D3DCOLORWRITEENABLE_RED 0x00000008u
#define D3DCOLORWRITEENABLE_GREEN 0x00000004u
#define D3DCOLORWRITEENABLE_BLUE 0x00000002u
#define D3DCOLORWRITEENABLE_ALPHA 0x00000001u

#define D3DCAPS2_CANRENDERWINDOWED 0x00000001u
#define D3DCAPS2_DYNAMICTEXTURES 0x20000000u

#define D3DCURSORCAPS_COLOR 0x00000001u

#define D3DDEVCAPS_SEPARATETEXTUREMEMORIES 0x00004000u

#define D3DPRESENT_INTERVAL_IMMEDIATE 0x80000000u
#define D3DPRESENT_INTERVAL_ONE 0x00000001u

#define D3DPTEXTURECAPS_PERSPECTIVE 0x00000001u
#define D3DPTEXTURECAPS_ALPHA 0x00000004u
#define D3DPTEXTURECAPS_PROJECTED 0x00000400u
#define D3DPTEXTURECAPS_MIPMAP 0x00004000u

#define D3DFVFCAPS_DONOTSTRIPELEMENTS 0x00080000u

#define D3DFVF_XYZ 0x002u
#define D3DFVF_XYZRHW 0x004u
#define D3DFVF_XYZB4 0x00Cu
#define D3DFVF_NORMAL 0x010u
#define D3DFVF_PSIZE 0x020u
#define D3DFVF_DIFFUSE 0x040u
#define D3DFVF_SPECULAR 0x080u
#define D3DFVF_TEX1 0x100u
#define D3DFVF_TEX2 0x200u
#define D3DFVF_TEX3 0x300u
#define D3DFVF_TEX4 0x400u
#define D3DFVF_TEX5 0x500u
#define D3DFVF_TEX6 0x600u
#define D3DFVF_TEX7 0x700u
#define D3DFVF_TEX8 0x800u
#define D3DFVF_LASTBETA_UBYTE4 0x1000u
#define D3DFVF_POINTVERTEX (D3DFVF_XYZ | D3DFVF_PSIZE)

#define D3DFVF_TEXCOORDSIZE1(i) ((DWORD)3u << (16u + (DWORD)(i) * 2u))
#define D3DFVF_TEXCOORDSIZE2(i) (0u)
#define D3DFVF_TEXCOORDSIZE3(i) ((DWORD)1u << (16u + (DWORD)(i) * 2u))
#define D3DFVF_TEXCOORDSIZE4(i) ((DWORD)2u << (16u + (DWORD)(i) * 2u))

// ---- enums -----------------------------------------------------------------------------------------

enum D3DRESOURCETYPE {
    D3DRTYPE_SURFACE = 1, D3DRTYPE_VOLUME = 2, D3DRTYPE_TEXTURE = 3,
    D3DRTYPE_VOLUMETEXTURE = 4, D3DRTYPE_CUBETEXTURE = 5,
    D3DRTYPE_VERTEXBUFFER = 6, D3DRTYPE_INDEXBUFFER = 7
};

enum D3DPOOL { D3DPOOL_DEFAULT = 0, D3DPOOL_MANAGED = 1, D3DPOOL_SYSTEMMEM = 2, D3DPOOL_SCRATCH = 3 };

enum D3DDEVTYPE { D3DDEVTYPE_HAL = 1, D3DDEVTYPE_REF = 2, D3DDEVTYPE_SW = 3 };

enum D3DMULTISAMPLE_TYPE {
    D3DMULTISAMPLE_NONE = 0, D3DMULTISAMPLE_NONMASKABLE = 1,
    D3DMULTISAMPLE_2_SAMPLES = 2, D3DMULTISAMPLE_3_SAMPLES = 3,
    D3DMULTISAMPLE_4_SAMPLES = 4, D3DMULTISAMPLE_5_SAMPLES = 5,
    D3DMULTISAMPLE_6_SAMPLES = 6, D3DMULTISAMPLE_7_SAMPLES = 7,
    D3DMULTISAMPLE_8_SAMPLES = 8
};

enum D3DFORMAT {
    D3DFMT_UNKNOWN = 0,
    D3DFMT_R8G8B8 = 20, D3DFMT_A8R8G8B8 = 21, D3DFMT_X8R8G8B8 = 22, D3DFMT_R5G6B5 = 23,
    D3DFMT_X1R5G5B5 = 24, D3DFMT_A1R5G5B5 = 25, D3DFMT_A4R4G4B4 = 26, D3DFMT_R3G3B2 = 27,
    D3DFMT_A8 = 28, D3DFMT_A8R3G3B2 = 29, D3DFMT_X4R4G4B4 = 30, D3DFMT_A2B10G10R10 = 31,
    D3DFMT_G16R16 = 34,
    D3DFMT_A8P8 = 40, D3DFMT_P8 = 41,
    D3DFMT_L8 = 50, D3DFMT_A8L8 = 51, D3DFMT_A4L4 = 52,
    D3DFMT_V8U8 = 60, D3DFMT_L6V5U5 = 61, D3DFMT_X8L8V8U8 = 62, D3DFMT_Q8W8V8U8 = 63,
    D3DFMT_V16U16 = 64, D3DFMT_W11V11U10 = 65,
    D3DFMT_UYVY = 0x59565955, D3DFMT_YUY2 = 0x32595559,
    D3DFMT_DXT1 = 0x31545844, D3DFMT_DXT2 = 0x32545844, D3DFMT_DXT3 = 0x33545844,
    D3DFMT_DXT4 = 0x34545844, D3DFMT_DXT5 = 0x35545844,
    D3DFMT_D16_LOCKABLE = 70, D3DFMT_D32 = 71, D3DFMT_D15S1 = 73, D3DFMT_D24S8 = 75,
    D3DFMT_D24X8 = 77, D3DFMT_D24X4S4 = 79, D3DFMT_D16 = 80,
    D3DFMT_VERTEXDATA = 100, D3DFMT_INDEX16 = 101, D3DFMT_INDEX32 = 102
};

enum D3DPRIMITIVETYPE {
    D3DPT_POINTLIST = 1, D3DPT_LINELIST = 2, D3DPT_LINESTRIP = 3,
    D3DPT_TRIANGLELIST = 4, D3DPT_TRIANGLESTRIP = 5, D3DPT_TRIANGLEFAN = 6
};

enum D3DSWAPEFFECT { D3DSWAPEFFECT_DISCARD = 1, D3DSWAPEFFECT_FLIP = 2, D3DSWAPEFFECT_COPY = 3 };

enum D3DBACKBUFFER_TYPE { D3DBACKBUFFER_TYPE_MONO = 0, D3DBACKBUFFER_TYPE_LEFT = 1, D3DBACKBUFFER_TYPE_RIGHT = 2 };

enum D3DCUBEMAP_FACES {
    D3DCUBEMAP_FACE_POSITIVE_X = 0, D3DCUBEMAP_FACE_NEGATIVE_X = 1,
    D3DCUBEMAP_FACE_POSITIVE_Y = 2, D3DCUBEMAP_FACE_NEGATIVE_Y = 3,
    D3DCUBEMAP_FACE_POSITIVE_Z = 4, D3DCUBEMAP_FACE_NEGATIVE_Z = 5
};

enum D3DLIGHTTYPE { D3DLIGHT_POINT = 1, D3DLIGHT_SPOT = 2, D3DLIGHT_DIRECTIONAL = 3 };

enum D3DTRANSFORMSTATETYPE {
    D3DTS_VIEW = 2, D3DTS_PROJECTION = 3,
    D3DTS_TEXTURE0 = 16, D3DTS_TEXTURE1 = 17, D3DTS_TEXTURE2 = 18, D3DTS_TEXTURE3 = 19,
    D3DTS_WORLD = 256
};

enum D3DRENDERSTATETYPE {
    D3DRS_ZENABLE = 7, D3DRS_FILLMODE = 8, D3DRS_SHADEMODE = 9, D3DRS_LINEPATTERN = 10,
    D3DRS_ZWRITEENABLE = 14, D3DRS_ALPHATESTENABLE = 15, D3DRS_LASTPIXEL = 16,
    D3DRS_SRCBLEND = 19, D3DRS_DESTBLEND = 20, D3DRS_CULLMODE = 22, D3DRS_ZFUNC = 23,
    D3DRS_ALPHAREF = 24, D3DRS_ALPHAFUNC = 25, D3DRS_DITHERENABLE = 26,
    D3DRS_ALPHABLENDENABLE = 27, D3DRS_FOGENABLE = 28, D3DRS_SPECULARENABLE = 29,
    D3DRS_ZVISIBLE = 30, D3DRS_FOGCOLOR = 34, D3DRS_FOGTABLEMODE = 35, D3DRS_FOGSTART = 36,
    D3DRS_FOGEND = 37, D3DRS_FOGDENSITY = 38, D3DRS_EDGEANTIALIAS = 40, D3DRS_ZBIAS = 47,
    D3DRS_RANGEFOGENABLE = 48, D3DRS_STENCILENABLE = 52, D3DRS_STENCILFAIL = 53,
    D3DRS_STENCILZFAIL = 54, D3DRS_STENCILPASS = 55, D3DRS_STENCILFUNC = 56,
    D3DRS_STENCILREF = 57, D3DRS_STENCILMASK = 58, D3DRS_STENCILWRITEMASK = 59,
    D3DRS_TEXTUREFACTOR = 60,
    D3DRS_WRAP0 = 128, D3DRS_WRAP1 = 129, D3DRS_WRAP2 = 130, D3DRS_WRAP3 = 131,
    D3DRS_WRAP4 = 132, D3DRS_WRAP5 = 133, D3DRS_WRAP6 = 134, D3DRS_WRAP7 = 135,
    D3DRS_CLIPPING = 136, D3DRS_LIGHTING = 137, D3DRS_AMBIENT = 139, D3DRS_FOGVERTEXMODE = 140,
    D3DRS_COLORVERTEX = 141, D3DRS_LOCALVIEWER = 142, D3DRS_NORMALIZENORMALS = 143,
    D3DRS_DIFFUSEMATERIALSOURCE = 145, D3DRS_SPECULARMATERIALSOURCE = 146,
    D3DRS_AMBIENTMATERIALSOURCE = 147, D3DRS_EMISSIVEMATERIALSOURCE = 148,
    D3DRS_VERTEXBLEND = 151, D3DRS_CLIPPLANEENABLE = 152, D3DRS_SOFTWAREVERTEXPROCESSING = 153,
    D3DRS_POINTSIZE = 154, D3DRS_POINTSIZE_MIN = 155, D3DRS_POINTSPRITEENABLE = 156,
    D3DRS_POINTSCALEENABLE = 157, D3DRS_POINTSCALE_A = 158, D3DRS_POINTSCALE_B = 159,
    D3DRS_POINTSCALE_C = 160, D3DRS_MULTISAMPLEANTIALIAS = 161, D3DRS_MULTISAMPLEMASK = 162,
    D3DRS_PATCHEDGESTYLE = 163, D3DRS_PATCHSEGMENTS = 164, D3DRS_DEBUGMONITORTOKEN = 165,
    D3DRS_POINTSIZE_MAX = 166, D3DRS_INDEXEDVERTEXBLENDENABLE = 167,
    D3DRS_COLORWRITEENABLE = 168, D3DRS_TWEENFACTOR = 170, D3DRS_BLENDOP = 171,
    D3DRS_POSITIONORDER = 172, D3DRS_NORMALORDER = 173
};

enum D3DTEXTURESTAGESTATETYPE {
    D3DTSS_COLOROP = 1, D3DTSS_COLORARG1 = 2, D3DTSS_COLORARG2 = 3,
    D3DTSS_ALPHAOP = 4, D3DTSS_ALPHAARG1 = 5, D3DTSS_ALPHAARG2 = 6,
    D3DTSS_BUMPENVMAT00 = 7, D3DTSS_BUMPENVMAT01 = 8, D3DTSS_BUMPENVMAT10 = 9,
    D3DTSS_BUMPENVMAT11 = 10, D3DTSS_TEXCOORDINDEX = 11,
    D3DTSS_ADDRESSU = 13, D3DTSS_ADDRESSV = 14, D3DTSS_BORDERCOLOR = 15,
    D3DTSS_MAGFILTER = 16, D3DTSS_MINFILTER = 17, D3DTSS_MIPFILTER = 18,
    D3DTSS_MIPMAPLODBIAS = 19, D3DTSS_MAXMIPLEVEL = 20, D3DTSS_MAXANISOTROPY = 21,
    D3DTSS_BUMPENVLSCALE = 22, D3DTSS_BUMPENVLOFFSET = 23,
    D3DTSS_TEXTURETRANSFORMFLAGS = 24, D3DTSS_ADDRESSW = 25,
    D3DTSS_COLORARG0 = 26, D3DTSS_ALPHAARG0 = 27, D3DTSS_RESULTARG = 28
};

// Texture argument selectors and the texture-coordinate-index source bits.
#define D3DTA_SELECTMASK 0x0000000Fu
#define D3DTA_DIFFUSE 0x00000000u
#define D3DTA_CURRENT 0x00000001u
#define D3DTA_TEXTURE 0x00000002u
#define D3DTA_TFACTOR 0x00000003u
#define D3DTA_SPECULAR 0x00000004u
#define D3DTA_TEMP 0x00000005u
#define D3DTA_COMPLEMENT 0x00000010u
#define D3DTA_ALPHAREPLICATE 0x00000020u
#define D3DTSS_TCI_PASSTHRU 0x00000000u
#define D3DTSS_TCI_CAMERASPACENORMAL 0x00010000u
#define D3DTSS_TCI_CAMERASPACEPOSITION 0x00020000u
#define D3DTSS_TCI_CAMERASPACEREFLECTIONVECTOR 0x00030000u

enum D3DTEXTUREOP {
    D3DTOP_DISABLE = 1, D3DTOP_SELECTARG1 = 2, D3DTOP_SELECTARG2 = 3,
    D3DTOP_MODULATE = 4, D3DTOP_MODULATE2X = 5, D3DTOP_MODULATE4X = 6,
    D3DTOP_ADD = 7, D3DTOP_ADDSIGNED = 8, D3DTOP_ADDSIGNED2X = 9,
    D3DTOP_SUBTRACT = 10, D3DTOP_ADDSMOOTH = 11, D3DTOP_BLENDDIFFUSEALPHA = 12,
    D3DTOP_BLENDTEXTUREALPHA = 13, D3DTOP_BLENDFACTORALPHA = 14,
    D3DTOP_BLENDTEXTUREALPHAPM = 15, D3DTOP_BLENDCURRENTALPHA = 16,
    D3DTOP_PREMODULATE = 17, D3DTOP_MODULATEALPHA_ADDCOLOR = 18,
    D3DTOP_MODULATECOLOR_ADDALPHA = 19, D3DTOP_MODULATEINVALPHA_ADDCOLOR = 20,
    D3DTOP_MODULATEINVCOLOR_ADDALPHA = 21, D3DTOP_BUMPENVMAP = 22,
    D3DTOP_BUMPENVMAPLUMINANCE = 23, D3DTOP_DOTPRODUCT3 = 24,
    D3DTOP_MULTIPLYADD = 25, D3DTOP_LERP = 26
};

enum D3DTEXTUREADDRESS {
    D3DTADDRESS_WRAP = 1, D3DTADDRESS_MIRROR = 2, D3DTADDRESS_CLAMP = 3,
    D3DTADDRESS_BORDER = 4, D3DTADDRESS_MIRRORONCE = 5
};

enum D3DTEXTUREFILTERTYPE {
    D3DTEXF_NONE = 0, D3DTEXF_POINT = 1, D3DTEXF_LINEAR = 2, D3DTEXF_ANISOTROPIC = 3,
    D3DTEXF_FLATCUBIC = 4, D3DTEXF_GAUSSIANCUBIC = 5,
    D3DTEXF_PYRAMIDALQUAD = 6, D3DTEXF_GAUSSIANQUAD = 7
};

enum D3DBLEND {
    D3DBLEND_ZERO = 1, D3DBLEND_ONE = 2, D3DBLEND_SRCCOLOR = 3, D3DBLEND_INVSRCCOLOR = 4,
    D3DBLEND_SRCALPHA = 5, D3DBLEND_INVSRCALPHA = 6, D3DBLEND_DESTALPHA = 7,
    D3DBLEND_INVDESTALPHA = 8, D3DBLEND_DESTCOLOR = 9, D3DBLEND_INVDESTCOLOR = 10,
    D3DBLEND_SRCALPHASAT = 11, D3DBLEND_BOTHSRCALPHA = 12, D3DBLEND_BOTHINVSRCALPHA = 13
};

enum D3DBLENDOP { D3DBLENDOP_ADD = 1, D3DBLENDOP_SUBTRACT = 2, D3DBLENDOP_REVSUBTRACT = 3, D3DBLENDOP_MIN = 4, D3DBLENDOP_MAX = 5 };

enum D3DCMPFUNC {
    D3DCMP_NEVER = 1, D3DCMP_LESS = 2, D3DCMP_EQUAL = 3, D3DCMP_LESSEQUAL = 4,
    D3DCMP_GREATER = 5, D3DCMP_NOTEQUAL = 6, D3DCMP_GREATEREQUAL = 7, D3DCMP_ALWAYS = 8
};

enum D3DCULL { D3DCULL_NONE = 1, D3DCULL_CW = 2, D3DCULL_CCW = 3 };
enum D3DFILLMODE { D3DFILL_POINT = 1, D3DFILL_WIREFRAME = 2, D3DFILL_SOLID = 3 };
enum D3DSHADEMODE { D3DSHADE_FLAT = 1, D3DSHADE_GOURAUD = 2, D3DSHADE_PHONG = 3 };
enum D3DFOGMODE { D3DFOG_NONE = 0, D3DFOG_EXP = 1, D3DFOG_EXP2 = 2, D3DFOG_LINEAR = 3 };
enum D3DSTENCILOP {
    D3DSTENCILOP_KEEP = 1, D3DSTENCILOP_ZERO = 2, D3DSTENCILOP_REPLACE = 3,
    D3DSTENCILOP_INCRSAT = 4, D3DSTENCILOP_DECRSAT = 5, D3DSTENCILOP_INVERT = 6,
    D3DSTENCILOP_INCR = 7, D3DSTENCILOP_DECR = 8
};
enum D3DZBUFFERTYPE { D3DZB_FALSE = 0, D3DZB_TRUE = 1, D3DZB_USEW = 2 };
enum D3DSTATEBLOCKTYPE { D3DSBT_ALL = 1, D3DSBT_PIXELSTATE = 2, D3DSBT_VERTEXSTATE = 3 };
enum D3DBASISTYPE { D3DBASIS_BEZIER = 0, D3DBASIS_BSPLINE = 1, D3DBASIS_INTERPOLATE = 2 };
enum D3DDEGREETYPE {
    D3DDEGREE_LINEAR = 1, D3DDEGREE_QUADRATIC = 2, D3DDEGREE_CUBIC = 3,
    D3DDEGREE_QUINTIC = 5
};

// ---- structures ------------------------------------------------------------------------------------

struct D3DCOLORVALUE { float r, g, b, a; };
struct D3DVECTOR { float x, y, z; };

struct D3DMATRIX {
    union {
        float m[4][4];
        struct {
            float _11, _12, _13, _14;
            float _21, _22, _23, _24;
            float _31, _32, _33, _34;
            float _41, _42, _43, _44;
        };
    };
};

struct D3DMATERIAL8 {
    D3DCOLORVALUE Diffuse, Ambient, Specular, Emissive;
    float Power;
};

struct D3DLIGHT8 {
    D3DLIGHTTYPE Type;
    D3DCOLORVALUE Diffuse, Specular, Ambient;
    D3DVECTOR Position, Direction;
    float Range;
    float Falloff;
    float Attenuation0, Attenuation1, Attenuation2;
    float Theta, Phi;
};

struct D3DVIEWPORT8 { DWORD X, Y, Width, Height; float MinZ, MaxZ; };
struct D3DRECT { LONG x1, y1, x2, y2; };

struct D3DLOCKED_RECT { int Pitch; void *pBits; };
struct D3DPLANE { float a, b, c, d; };

struct D3DBOX { UINT Left, Top, Right, Bottom, Front, Back; };
struct D3DLOCKED_BOX { int RowPitch, SlicePitch; void *pBits; };

struct D3DSURFACE_DESC {
    D3DFORMAT Format;
    D3DRESOURCETYPE Type;
    DWORD Usage;
    D3DPOOL Pool;
    UINT Size;
    D3DMULTISAMPLE_TYPE MultiSampleType;
    UINT Width, Height;
};

struct D3DVOLUME_DESC {
    D3DFORMAT Format;
    D3DRESOURCETYPE Type;
    DWORD Usage;
    D3DPOOL Pool;
    UINT Size;
    UINT Width, Height, Depth;
};

struct D3DVERTEXBUFFER_DESC {
    D3DFORMAT Format;
    D3DRESOURCETYPE Type;
    DWORD Usage;
    D3DPOOL Pool;
    UINT Size;
    DWORD FVF;
};

struct D3DINDEXBUFFER_DESC {
    D3DFORMAT Format;
    D3DRESOURCETYPE Type;
    DWORD Usage;
    D3DPOOL Pool;
    UINT Size;
};

struct D3DADAPTER_IDENTIFIER8 {
    char Driver[512];
    char Description[512];
    LARGE_INTEGER DriverVersion;
    DWORD VendorId, DeviceId, SubSysId, Revision;
    GUID DeviceIdentifier;
    DWORD WHQLLevel;
};

struct D3DDISPLAYMODE { UINT Width, Height, RefreshRate; D3DFORMAT Format; };

struct D3DDEVICE_CREATION_PARAMETERS {
    UINT AdapterOrdinal;
    D3DDEVTYPE DeviceType;
    HWND hFocusWindow;
    DWORD BehaviorFlags;
};

struct D3DPRESENT_PARAMETERS {
    UINT BackBufferWidth, BackBufferHeight;
    D3DFORMAT BackBufferFormat;
    UINT BackBufferCount;
    D3DMULTISAMPLE_TYPE MultiSampleType;
    D3DSWAPEFFECT SwapEffect;
    HWND hDeviceWindow;
    BOOL Windowed;
    BOOL EnableAutoDepthStencil;
    D3DFORMAT AutoDepthStencilFormat;
    DWORD Flags;
    UINT FullScreen_RefreshRateInHz;
    UINT FullScreen_PresentationInterval;
};

struct D3DCAPS8 {
    D3DDEVTYPE DeviceType;
    UINT AdapterOrdinal;
    DWORD Caps, Caps2, Caps3;
    DWORD PresentationIntervals;
    DWORD CursorCaps;
    DWORD DevCaps;
    DWORD PrimitiveMiscCaps;
    DWORD RasterCaps;
    DWORD ZCmpCaps;
    DWORD SrcBlendCaps, DestBlendCaps;
    DWORD AlphaCmpCaps;
    DWORD ShadeCaps;
    DWORD TextureCaps;
    DWORD TextureFilterCaps, CubeTextureFilterCaps, VolumeTextureFilterCaps;
    DWORD TextureAddressCaps, VolumeTextureAddressCaps;
    DWORD LineCaps;
    DWORD MaxTextureWidth, MaxTextureHeight, MaxVolumeExtent;
    DWORD MaxTextureRepeat, MaxTextureAspectRatio;
    DWORD MaxAnisotropy;
    float MaxVertexW;
    float GuardBandLeft, GuardBandTop, GuardBandRight, GuardBandBottom;
    float ExtentsAdjust;
    DWORD StencilCaps;
    DWORD FVFCaps;
    DWORD TextureOpCaps;
    DWORD MaxTextureBlendStages, MaxSimultaneousTextures;
    DWORD VertexProcessingCaps;
    DWORD MaxActiveLights;
    DWORD MaxUserClipPlanes;
    DWORD MaxVertexBlendMatrices;
    DWORD MaxVertexBlendMatrixIndex;
    float MaxPointSize;
    DWORD MaxPrimitiveCount;
    DWORD MaxVertexIndex;
    DWORD MaxStreams;
    DWORD MaxStreamStride;
    DWORD VertexShaderVersion;
    DWORD MaxVertexShaderConst;
    DWORD PixelShaderVersion;
    float MaxPixelShaderValue;
};

struct D3DCLIPSTATUS8 { DWORD ClipUnion, ClipIntersection; };
struct D3DGAMMARAMP { WORD red[256]; WORD green[256]; WORD blue[256]; };
struct D3DRASTER_STATUS { BOOL InScanLine; UINT ScanLine; };
struct D3DRECTPATCH_INFO {
    UINT StartVertexOffsetWidth, StartVertexOffsetHeight, Width, Height, Stride;
    D3DBASISTYPE Basis;
    D3DDEGREETYPE Degree;
};
struct D3DTRIPATCH_INFO {
    UINT StartVertexOffset, NumVertices;
    D3DBASISTYPE Basis;
    D3DDEGREETYPE Degree;
};

// ---- interfaces ------------------------------------------------------------------------------------
// The backend derives its own classes from these (gfx_null_stubs.inl) and overrides every method,
// so the declarations follow the SDK signatures the generated stubs use.

#ifndef STDMETHOD
#define STDMETHOD(method) virtual HRESULT method
#define STDMETHOD_(type, method) virtual type method
#define THIS_
#define THIS void
#endif

#ifndef E_NOINTERFACE
#define E_NOINTERFACE ((HRESULT)0x80004002L)
#endif

struct IDirect3D8;
struct IDirect3DDevice8;
struct IDirect3DSurface8;
struct IDirect3DBaseTexture8;
struct IDirect3DTexture8;
struct IDirect3DVolumeTexture8;
struct IDirect3DCubeTexture8;
struct IDirect3DVertexBuffer8;
struct IDirect3DIndexBuffer8;
struct IDirect3DSwapChain8;
struct IDirect3DVolume8;

struct IDirect3D8 {
    virtual HRESULT QueryInterface(REFIID, void **) = 0;
    virtual ULONG AddRef() = 0;
    virtual ULONG Release() = 0;
    STDMETHOD(RegisterSoftwareDevice)(THIS_ void *pInitializeFunction) = 0;
    STDMETHOD_(UINT, GetAdapterCount)(THIS) = 0;
    STDMETHOD(GetAdapterIdentifier)(THIS_ UINT Adapter, DWORD Flags, D3DADAPTER_IDENTIFIER8 *pIdentifier) = 0;
    STDMETHOD_(UINT, GetAdapterModeCount)(THIS_ UINT Adapter) = 0;
    STDMETHOD(EnumAdapterModes)(THIS_ UINT Adapter, UINT Mode, D3DDISPLAYMODE *pMode) = 0;
    STDMETHOD(GetAdapterDisplayMode)(THIS_ UINT Adapter, D3DDISPLAYMODE *pMode) = 0;
    STDMETHOD(CheckDeviceType)(THIS_ UINT Adapter, D3DDEVTYPE CheckType, D3DFORMAT DisplayFormat, D3DFORMAT BackBufferFormat, BOOL Windowed) = 0;
    STDMETHOD(CheckDeviceFormat)(THIS_ UINT Adapter, D3DDEVTYPE DeviceType, D3DFORMAT AdapterFormat, DWORD Usage, D3DRESOURCETYPE RType, D3DFORMAT CheckFormat) = 0;
    STDMETHOD(CheckDeviceMultiSampleType)(THIS_ UINT Adapter, D3DDEVTYPE DeviceType, D3DFORMAT SurfaceFormat, BOOL Windowed, D3DMULTISAMPLE_TYPE MultiSampleType) = 0;
    STDMETHOD(CheckDepthStencilMatch)(THIS_ UINT Adapter, D3DDEVTYPE DeviceType, D3DFORMAT AdapterFormat, D3DFORMAT RenderTargetFormat, D3DFORMAT DepthStencilFormat) = 0;
    STDMETHOD(GetDeviceCaps)(THIS_ UINT Adapter, D3DDEVTYPE DeviceType, D3DCAPS8 *pCaps) = 0;
    STDMETHOD_(HMONITOR, GetAdapterMonitor)(THIS_ UINT Adapter) = 0;
    STDMETHOD(CreateDevice)(THIS_ UINT Adapter, D3DDEVTYPE DeviceType, HWND hFocusWindow, DWORD BehaviorFlags, D3DPRESENT_PARAMETERS *pPresentationParameters, IDirect3DDevice8 **ppReturnedDeviceInterface) = 0;
};

struct IDirect3DBaseTexture8 {
    virtual HRESULT QueryInterface(REFIID, void **) = 0;
    virtual ULONG AddRef() = 0;
    virtual ULONG Release() = 0;
};

struct IDirect3DDevice8 {
    virtual HRESULT QueryInterface(REFIID, void **) = 0;
    virtual ULONG AddRef() = 0;
    virtual ULONG Release() = 0;
    STDMETHOD(TestCooperativeLevel)(THIS) = 0;
    STDMETHOD_(UINT, GetAvailableTextureMem)(THIS) = 0;
    STDMETHOD(ResourceManagerDiscardBytes)(THIS_ DWORD Bytes) = 0;
    STDMETHOD(GetDirect3D)(THIS_ IDirect3D8 **ppD3D8) = 0;
    STDMETHOD(GetDeviceCaps)(THIS_ D3DCAPS8 *pCaps) = 0;
    STDMETHOD(GetDisplayMode)(THIS_ D3DDISPLAYMODE *pMode) = 0;
    STDMETHOD(GetCreationParameters)(THIS_ D3DDEVICE_CREATION_PARAMETERS *pParameters) = 0;
    STDMETHOD(SetCursorProperties)(THIS_ UINT XHotSpot, UINT YHotSpot, IDirect3DSurface8 *pCursorBitmap) = 0;
    STDMETHOD_(void, SetCursorPosition)(THIS_ UINT XScreenSpace, UINT YScreenSpace, DWORD Flags) = 0;
    STDMETHOD_(BOOL, ShowCursor)(THIS_ BOOL bShow) = 0;
    STDMETHOD(CreateAdditionalSwapChain)(THIS_ D3DPRESENT_PARAMETERS *pPresentationParameters, IDirect3DSwapChain8 **pSwapChain) = 0;
    STDMETHOD(Reset)(THIS_ D3DPRESENT_PARAMETERS *pPresentationParameters) = 0;
    STDMETHOD(Present)(THIS_ CONST RECT *pSourceRect, CONST RECT *pDestRect, HWND hDestWindowOverride, CONST RGNDATA *pDirtyRegion) = 0;
    STDMETHOD(GetBackBuffer)(THIS_ UINT BackBuffer, D3DBACKBUFFER_TYPE Type, IDirect3DSurface8 **ppBackBuffer) = 0;
    STDMETHOD(GetRasterStatus)(THIS_ D3DRASTER_STATUS *pRasterStatus) = 0;
    STDMETHOD_(void, SetGammaRamp)(THIS_ DWORD Flags, CONST D3DGAMMARAMP *pRamp) = 0;
    STDMETHOD_(void, GetGammaRamp)(THIS_ D3DGAMMARAMP *pRamp) = 0;
    STDMETHOD(CreateTexture)(THIS_ UINT Width, UINT Height, UINT Levels, DWORD Usage, D3DFORMAT Format, D3DPOOL Pool, IDirect3DTexture8 **ppTexture) = 0;
    STDMETHOD(CreateVolumeTexture)(THIS_ UINT Width, UINT Height, UINT Depth, UINT Levels, DWORD Usage, D3DFORMAT Format, D3DPOOL Pool, IDirect3DVolumeTexture8 **ppVolumeTexture) = 0;
    STDMETHOD(CreateCubeTexture)(THIS_ UINT EdgeLength, UINT Levels, DWORD Usage, D3DFORMAT Format, D3DPOOL Pool, IDirect3DCubeTexture8 **ppCubeTexture) = 0;
    STDMETHOD(CreateVertexBuffer)(THIS_ UINT Length, DWORD Usage, DWORD FVF, D3DPOOL Pool, IDirect3DVertexBuffer8 **ppVertexBuffer) = 0;
    STDMETHOD(CreateIndexBuffer)(THIS_ UINT Length, DWORD Usage, D3DFORMAT Format, D3DPOOL Pool, IDirect3DIndexBuffer8 **ppIndexBuffer) = 0;
    STDMETHOD(CreateRenderTarget)(THIS_ UINT Width, UINT Height, D3DFORMAT Format, D3DMULTISAMPLE_TYPE MultiSample, BOOL Lockable, IDirect3DSurface8 **ppSurface) = 0;
    STDMETHOD(CreateDepthStencilSurface)(THIS_ UINT Width, UINT Height, D3DFORMAT Format, D3DMULTISAMPLE_TYPE MultiSample, IDirect3DSurface8 **ppSurface) = 0;
    STDMETHOD(CreateImageSurface)(THIS_ UINT Width, UINT Height, D3DFORMAT Format, IDirect3DSurface8 **ppSurface) = 0;
    STDMETHOD(CopyRects)(THIS_ IDirect3DSurface8 *pSourceSurface, CONST RECT *pSourceRectsArray, UINT cRects, IDirect3DSurface8 *pDestinationSurface, CONST POINT *pDestPointsArray) = 0;
    STDMETHOD(UpdateTexture)(THIS_ IDirect3DBaseTexture8 *pSourceTexture, IDirect3DBaseTexture8 *pDestinationTexture) = 0;
    STDMETHOD(GetFrontBuffer)(THIS_ IDirect3DSurface8 *pDestSurface) = 0;
    STDMETHOD(SetRenderTarget)(THIS_ IDirect3DSurface8 *pRenderTarget, IDirect3DSurface8 *pNewZStencil) = 0;
    STDMETHOD(GetRenderTarget)(THIS_ IDirect3DSurface8 **ppRenderTarget) = 0;
    STDMETHOD(GetDepthStencilSurface)(THIS_ IDirect3DSurface8 **ppZStencilSurface) = 0;
    STDMETHOD(BeginScene)(THIS) = 0;
    STDMETHOD(EndScene)(THIS) = 0;
    STDMETHOD(Clear)(THIS_ DWORD Count, CONST D3DRECT *pRects, DWORD Flags, D3DCOLOR Color, float Z, DWORD Stencil) = 0;
    STDMETHOD(SetTransform)(THIS_ D3DTRANSFORMSTATETYPE State, CONST D3DMATRIX *pMatrix) = 0;
    STDMETHOD(GetTransform)(THIS_ D3DTRANSFORMSTATETYPE State, D3DMATRIX *pMatrix) = 0;
    STDMETHOD(MultiplyTransform)(THIS_ D3DTRANSFORMSTATETYPE, CONST D3DMATRIX *) = 0;
    STDMETHOD(SetViewport)(THIS_ CONST D3DVIEWPORT8 *pViewport) = 0;
    STDMETHOD(GetViewport)(THIS_ D3DVIEWPORT8 *pViewport) = 0;
    STDMETHOD(SetMaterial)(THIS_ CONST D3DMATERIAL8 *pMaterial) = 0;
    STDMETHOD(GetMaterial)(THIS_ D3DMATERIAL8 *pMaterial) = 0;
    STDMETHOD(SetLight)(THIS_ DWORD Index, CONST D3DLIGHT8 *) = 0;
    STDMETHOD(GetLight)(THIS_ DWORD Index, D3DLIGHT8 *) = 0;
    STDMETHOD(LightEnable)(THIS_ DWORD Index, BOOL Enable) = 0;
    STDMETHOD(GetLightEnable)(THIS_ DWORD Index, BOOL *pEnable) = 0;
    STDMETHOD(SetClipPlane)(THIS_ DWORD Index, CONST float *pPlane) = 0;
    STDMETHOD(GetClipPlane)(THIS_ DWORD Index, float *pPlane) = 0;
    STDMETHOD(SetRenderState)(THIS_ D3DRENDERSTATETYPE State, DWORD Value) = 0;
    STDMETHOD(GetRenderState)(THIS_ D3DRENDERSTATETYPE State, DWORD *pValue) = 0;
    STDMETHOD(BeginStateBlock)(THIS) = 0;
    STDMETHOD(EndStateBlock)(THIS_ DWORD *pToken) = 0;
    STDMETHOD(ApplyStateBlock)(THIS_ DWORD Token) = 0;
    STDMETHOD(CaptureStateBlock)(THIS_ DWORD Token) = 0;
    STDMETHOD(DeleteStateBlock)(THIS_ DWORD Token) = 0;
    STDMETHOD(CreateStateBlock)(THIS_ D3DSTATEBLOCKTYPE Type, DWORD *pToken) = 0;
    STDMETHOD(SetClipStatus)(THIS_ CONST D3DCLIPSTATUS8 *pClipStatus) = 0;
    STDMETHOD(GetClipStatus)(THIS_ D3DCLIPSTATUS8 *pClipStatus) = 0;
    STDMETHOD(GetTexture)(THIS_ DWORD Stage, IDirect3DBaseTexture8 **ppTexture) = 0;
    STDMETHOD(SetTexture)(THIS_ DWORD Stage, IDirect3DBaseTexture8 *pTexture) = 0;
    STDMETHOD(GetTextureStageState)(THIS_ DWORD Stage, D3DTEXTURESTAGESTATETYPE Type, DWORD *pValue) = 0;
    STDMETHOD(SetTextureStageState)(THIS_ DWORD Stage, D3DTEXTURESTAGESTATETYPE Type, DWORD Value) = 0;
    STDMETHOD(ValidateDevice)(THIS_ DWORD *pNumPasses) = 0;
    STDMETHOD(GetInfo)(THIS_ DWORD DevInfoID, void *pDevInfoStruct, DWORD DevInfoStructSize) = 0;
    STDMETHOD(SetPaletteEntries)(THIS_ UINT PaletteNumber, CONST PALETTEENTRY *pEntries) = 0;
    STDMETHOD(GetPaletteEntries)(THIS_ UINT PaletteNumber, PALETTEENTRY *pEntries) = 0;
    STDMETHOD(SetCurrentTexturePalette)(THIS_ UINT PaletteNumber) = 0;
    STDMETHOD(GetCurrentTexturePalette)(THIS_ UINT *PaletteNumber) = 0;
    STDMETHOD(DrawPrimitive)(THIS_ D3DPRIMITIVETYPE PrimitiveType, UINT StartVertex, UINT PrimitiveCount) = 0;
    STDMETHOD(DrawIndexedPrimitive)(THIS_ D3DPRIMITIVETYPE, UINT minIndex, UINT NumVertices, UINT startIndex, UINT primCount) = 0;
    STDMETHOD(DrawPrimitiveUP)(THIS_ D3DPRIMITIVETYPE PrimitiveType, UINT PrimitiveCount, CONST void *pVertexStreamZeroData, UINT VertexStreamZeroStride) = 0;
    STDMETHOD(DrawIndexedPrimitiveUP)(THIS_ D3DPRIMITIVETYPE PrimitiveType, UINT MinVertexIndex, UINT NumVertexIndices, UINT PrimitiveCount, CONST void *pIndexData, D3DFORMAT IndexDataFormat, CONST void *pVertexStreamZeroData, UINT VertexStreamZeroStride) = 0;
    STDMETHOD(ProcessVertices)(THIS_ UINT SrcStartIndex, UINT DestIndex, UINT VertexCount, IDirect3DVertexBuffer8 *pDestBuffer, DWORD Flags) = 0;
    STDMETHOD(CreateVertexShader)(THIS_ CONST DWORD *pDeclaration, CONST DWORD *pFunction, DWORD *pHandle, DWORD Usage) = 0;
    STDMETHOD(SetVertexShader)(THIS_ DWORD Handle) = 0;
    STDMETHOD(GetVertexShader)(THIS_ DWORD *pHandle) = 0;
    STDMETHOD(DeleteVertexShader)(THIS_ DWORD Handle) = 0;
    STDMETHOD(SetVertexShaderConstant)(THIS_ DWORD Register, CONST void *pConstantData, DWORD ConstantCount) = 0;
    STDMETHOD(GetVertexShaderConstant)(THIS_ DWORD Register, void *pConstantData, DWORD ConstantCount) = 0;
    STDMETHOD(GetVertexShaderDeclaration)(THIS_ DWORD Handle, void *pData, DWORD *pSizeOfData) = 0;
    STDMETHOD(GetVertexShaderFunction)(THIS_ DWORD Handle, void *pData, DWORD *pSizeOfData) = 0;
    STDMETHOD(SetStreamSource)(THIS_ UINT StreamNumber, IDirect3DVertexBuffer8 *pStreamData, UINT Stride) = 0;
    STDMETHOD(GetStreamSource)(THIS_ UINT StreamNumber, IDirect3DVertexBuffer8 **ppStreamData, UINT *pStride) = 0;
    STDMETHOD(SetIndices)(THIS_ IDirect3DIndexBuffer8 *pIndexData, UINT BaseVertexIndex) = 0;
    STDMETHOD(GetIndices)(THIS_ IDirect3DIndexBuffer8 **ppIndexData, UINT *pBaseVertexIndex) = 0;
    STDMETHOD(CreatePixelShader)(THIS_ CONST DWORD *pFunction, DWORD *pHandle) = 0;
    STDMETHOD(SetPixelShader)(THIS_ DWORD Handle) = 0;
    STDMETHOD(GetPixelShader)(THIS_ DWORD *pHandle) = 0;
    STDMETHOD(DeletePixelShader)(THIS_ DWORD Handle) = 0;
    STDMETHOD(SetPixelShaderConstant)(THIS_ DWORD Register, CONST void *pConstantData, DWORD ConstantCount) = 0;
    STDMETHOD(GetPixelShaderConstant)(THIS_ DWORD Register, void *pConstantData, DWORD ConstantCount) = 0;
    STDMETHOD(GetPixelShaderFunction)(THIS_ DWORD Handle, void *pData, DWORD *pSizeOfData) = 0;
    STDMETHOD(DrawRectPatch)(THIS_ UINT Handle, CONST float *pNumSegs, CONST D3DRECTPATCH_INFO *pRectPatchInfo) = 0;
    STDMETHOD(DrawTriPatch)(THIS_ UINT Handle, CONST float *pNumSegs, CONST D3DTRIPATCH_INFO *pTriPatchInfo) = 0;
    STDMETHOD(DeletePatch)(THIS_ UINT Handle) = 0;
};

struct IDirect3DSurface8 {
    virtual HRESULT QueryInterface(REFIID, void **) = 0;
    virtual ULONG AddRef() = 0;
    virtual ULONG Release() = 0;
    STDMETHOD(GetDevice)(THIS_ IDirect3DDevice8 **ppDevice) = 0;
    STDMETHOD(SetPrivateData)(THIS_ REFGUID refguid, CONST void *pData, DWORD SizeOfData, DWORD Flags) = 0;
    STDMETHOD(GetPrivateData)(THIS_ REFGUID refguid, void *pData, DWORD *pSizeOfData) = 0;
    STDMETHOD(FreePrivateData)(THIS_ REFGUID refguid) = 0;
    STDMETHOD(GetContainer)(THIS_ REFIID riid, void **ppContainer) = 0;
    STDMETHOD(GetDesc)(THIS_ D3DSURFACE_DESC *pDesc) = 0;
    STDMETHOD(LockRect)(THIS_ D3DLOCKED_RECT *pLockedRect, CONST RECT *pRect, DWORD Flags) = 0;
    STDMETHOD(UnlockRect)(THIS) = 0;
};

struct IDirect3DTexture8 : IDirect3DBaseTexture8 {
    STDMETHOD(GetDevice)(THIS_ IDirect3DDevice8 **ppDevice) = 0;
    STDMETHOD(SetPrivateData)(THIS_ REFGUID refguid, CONST void *pData, DWORD SizeOfData, DWORD Flags) = 0;
    STDMETHOD(GetPrivateData)(THIS_ REFGUID refguid, void *pData, DWORD *pSizeOfData) = 0;
    STDMETHOD(FreePrivateData)(THIS_ REFGUID refguid) = 0;
    STDMETHOD_(DWORD, SetPriority)(THIS_ DWORD PriorityNew) = 0;
    STDMETHOD_(DWORD, GetPriority)(THIS) = 0;
    STDMETHOD_(void, PreLoad)(THIS) = 0;
    STDMETHOD_(D3DRESOURCETYPE, GetType)(THIS) = 0;
    STDMETHOD_(DWORD, SetLOD)(THIS_ DWORD LODNew) = 0;
    STDMETHOD_(DWORD, GetLOD)(THIS) = 0;
    STDMETHOD_(DWORD, GetLevelCount)(THIS) = 0;
    STDMETHOD(GetLevelDesc)(THIS_ UINT Level, D3DSURFACE_DESC *pDesc) = 0;
    STDMETHOD(GetSurfaceLevel)(THIS_ UINT Level, IDirect3DSurface8 **ppSurfaceLevel) = 0;
    STDMETHOD(LockRect)(THIS_ UINT Level, D3DLOCKED_RECT *pLockedRect, CONST RECT *pRect, DWORD Flags) = 0;
    STDMETHOD(UnlockRect)(THIS_ UINT Level) = 0;
    STDMETHOD(AddDirtyRect)(THIS_ CONST RECT *pDirtyRect) = 0;
};

struct IDirect3DVolumeTexture8 : IDirect3DBaseTexture8 {
    STDMETHOD(GetDevice)(THIS_ IDirect3DDevice8 **ppDevice) = 0;
    STDMETHOD(SetPrivateData)(THIS_ REFGUID refguid, CONST void *pData, DWORD SizeOfData, DWORD Flags) = 0;
    STDMETHOD(GetPrivateData)(THIS_ REFGUID refguid, void *pData, DWORD *pSizeOfData) = 0;
    STDMETHOD(FreePrivateData)(THIS_ REFGUID refguid) = 0;
    STDMETHOD_(DWORD, SetPriority)(THIS_ DWORD PriorityNew) = 0;
    STDMETHOD_(DWORD, GetPriority)(THIS) = 0;
    STDMETHOD_(void, PreLoad)(THIS) = 0;
    STDMETHOD_(D3DRESOURCETYPE, GetType)(THIS) = 0;
    STDMETHOD_(DWORD, SetLOD)(THIS_ DWORD LODNew) = 0;
    STDMETHOD_(DWORD, GetLOD)(THIS) = 0;
    STDMETHOD_(DWORD, GetLevelCount)(THIS) = 0;
    STDMETHOD(GetLevelDesc)(THIS_ UINT Level, D3DVOLUME_DESC *pDesc) = 0;
    STDMETHOD(GetVolumeLevel)(THIS_ UINT Level, IDirect3DVolume8 **ppVolumeLevel) = 0;
    STDMETHOD(LockBox)(THIS_ UINT Level, D3DLOCKED_BOX *pLockedVolume, CONST D3DBOX *pBox, DWORD Flags) = 0;
    STDMETHOD(UnlockBox)(THIS_ UINT Level) = 0;
    STDMETHOD(AddDirtyBox)(THIS_ CONST D3DBOX *pDirtyBox) = 0;
};

struct IDirect3DCubeTexture8 : IDirect3DBaseTexture8 {
    STDMETHOD(GetDevice)(THIS_ IDirect3DDevice8 **ppDevice) = 0;
    STDMETHOD(SetPrivateData)(THIS_ REFGUID refguid, CONST void *pData, DWORD SizeOfData, DWORD Flags) = 0;
    STDMETHOD(GetPrivateData)(THIS_ REFGUID refguid, void *pData, DWORD *pSizeOfData) = 0;
    STDMETHOD(FreePrivateData)(THIS_ REFGUID refguid) = 0;
    STDMETHOD_(DWORD, SetPriority)(THIS_ DWORD PriorityNew) = 0;
    STDMETHOD_(DWORD, GetPriority)(THIS) = 0;
    STDMETHOD_(void, PreLoad)(THIS) = 0;
    STDMETHOD_(D3DRESOURCETYPE, GetType)(THIS) = 0;
    STDMETHOD_(DWORD, SetLOD)(THIS_ DWORD LODNew) = 0;
    STDMETHOD_(DWORD, GetLOD)(THIS) = 0;
    STDMETHOD_(DWORD, GetLevelCount)(THIS) = 0;
    STDMETHOD(GetLevelDesc)(THIS_ UINT Level, D3DSURFACE_DESC *pDesc) = 0;
    STDMETHOD(GetCubeMapSurface)(THIS_ D3DCUBEMAP_FACES FaceType, UINT Level, IDirect3DSurface8 **ppCubeMapSurface) = 0;
    STDMETHOD(LockRect)(THIS_ D3DCUBEMAP_FACES FaceType, UINT Level, D3DLOCKED_RECT *pLockedRect, CONST RECT *pRect, DWORD Flags) = 0;
    STDMETHOD(UnlockRect)(THIS_ D3DCUBEMAP_FACES FaceType, UINT Level) = 0;
    STDMETHOD(AddDirtyRect)(THIS_ D3DCUBEMAP_FACES FaceType, CONST RECT *pDirtyRect) = 0;
};

struct IDirect3DVertexBuffer8 {
    virtual HRESULT QueryInterface(REFIID, void **) = 0;
    virtual ULONG AddRef() = 0;
    virtual ULONG Release() = 0;
    STDMETHOD(GetDevice)(THIS_ IDirect3DDevice8 **ppDevice) = 0;
    STDMETHOD(SetPrivateData)(THIS_ REFGUID refguid, CONST void *pData, DWORD SizeOfData, DWORD Flags) = 0;
    STDMETHOD(GetPrivateData)(THIS_ REFGUID refguid, void *pData, DWORD *pSizeOfData) = 0;
    STDMETHOD(FreePrivateData)(THIS_ REFGUID refguid) = 0;
    STDMETHOD_(DWORD, SetPriority)(THIS_ DWORD PriorityNew) = 0;
    STDMETHOD_(DWORD, GetPriority)(THIS) = 0;
    STDMETHOD_(void, PreLoad)(THIS) = 0;
    STDMETHOD_(D3DRESOURCETYPE, GetType)(THIS) = 0;
    STDMETHOD(Lock)(THIS_ UINT OffsetToLock, UINT SizeToLock, BYTE **ppbData, DWORD Flags) = 0;
    STDMETHOD(Unlock)(THIS) = 0;
    STDMETHOD(GetDesc)(THIS_ D3DVERTEXBUFFER_DESC *pDesc) = 0;
};

struct IDirect3DIndexBuffer8 {
    virtual HRESULT QueryInterface(REFIID, void **) = 0;
    virtual ULONG AddRef() = 0;
    virtual ULONG Release() = 0;
    STDMETHOD(GetDevice)(THIS_ IDirect3DDevice8 **ppDevice) = 0;
    STDMETHOD(SetPrivateData)(THIS_ REFGUID refguid, CONST void *pData, DWORD SizeOfData, DWORD Flags) = 0;
    STDMETHOD(GetPrivateData)(THIS_ REFGUID refguid, void *pData, DWORD *pSizeOfData) = 0;
    STDMETHOD(FreePrivateData)(THIS_ REFGUID refguid) = 0;
    STDMETHOD_(DWORD, SetPriority)(THIS_ DWORD PriorityNew) = 0;
    STDMETHOD_(DWORD, GetPriority)(THIS) = 0;
    STDMETHOD_(void, PreLoad)(THIS) = 0;
    STDMETHOD_(D3DRESOURCETYPE, GetType)(THIS) = 0;
    STDMETHOD(Lock)(THIS_ UINT OffsetToLock, UINT SizeToLock, BYTE **ppbData, DWORD Flags) = 0;
    STDMETHOD(Unlock)(THIS) = 0;
    STDMETHOD(GetDesc)(THIS_ D3DINDEXBUFFER_DESC *pDesc) = 0;
};

struct IDirect3DSwapChain8 {
    virtual HRESULT QueryInterface(REFIID, void **) = 0;
    virtual ULONG AddRef() = 0;
    virtual ULONG Release() = 0;
    STDMETHOD(Present)(THIS_ CONST RECT *pSourceRect, CONST RECT *pDestRect, HWND hDestWindowOverride, CONST RGNDATA *pDirtyRegion) = 0;
    STDMETHOD(GetBackBuffer)(THIS_ UINT BackBuffer, D3DBACKBUFFER_TYPE Type, IDirect3DSurface8 **ppBackBuffer) = 0;
};
