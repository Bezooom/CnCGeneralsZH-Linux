#version 450
// Native Vulkan backend: remake effects (gfx_vk_vfx.inl, docs/REMAKE_EFFECTS.md). Quads and meshes arrive in world space, already
// turned to the camera (or laid on the ground) by the effect runtime; the vertex stage only projects them.

layout(location = 0) in vec3 inPos;
layout(location = 1) in vec2 inUv;
layout(location = 2) in vec4 inFrame;    // flipbook: frame, next frame, blend, 1 = mirrored. Mesh kinds: free parameters
layout(location = 3) in vec4 inTint;     // rgb tint (linear), a alpha
layout(location = 4) in vec4 inParams;   // x emissive gain / additive intensity, y soft distance (world units, 0 = hard), z light gain of lit sprites (0 = self lit), w index of the event light that does not light this quad (-1 = none)
layout(location = 5) in vec3 inRight;    // world space axes of the quad (the six light maps are stored along them)
layout(location = 6) in vec3 inUp;

layout(std140, set = 0, binding = 0) uniform Vfx
{
	mat4 viewProj;       // D3D row-major matrix, read as is (see gfx_fixed.vert)
	mat4 shadowVP;       // world space to the clip space of the sun's shadow map
	mat4 prevVP;         // world space to the clip space of the previous frame (decals read last frame's shadow and occlusion images)
	vec4 viewport;       // xy: half a pixel in clip space units, zw: sub-pixel offset of the frame (temporal anti-aliasing)
	vec4 camPos;         // xyz: camera, w: time in seconds
	vec4 depthParams;    // projection [2][2], [3][2], size of the depth image in pixels
	vec4 mat0;           // kind, grid columns, grid rows, motion vector scale
	vec4 mat1;           // light scale of the six maps, decal: 1 = emissive map bound, exposure of lit particles, share of the sky and ground light on particles
	vec4 sunDir;         // xyz: towards the sun, w: size of the shadow map in texels (0 = none)
	vec4 sunCol;         // rgb: sun, "what a white surface facing it shows" (linear), a: depth range of the shadow map
	vec4 skyCol;         // rgb: sky light on a level white surface, a: world size of the shadow map
	vec4 gndCol;         // rgb: light from the ground, a: gain of emissive
	vec4 prevRect;       // viewport of the 3D scene inside last frame's screen images
	vec4 comp;           // x: last frame's sun visibility bound, y: last frame's occlusion bound, z: shadow strength, w: debug view
	vec4 camFwd;         // xyz: the direction the camera looks in
	vec4 lightCfg;       // x: number of event lights
	vec4 lightPos[8];    // xyz, w: radius of the falloff on particles
	vec4 lightCol[8];    // rgb: colour times gain on particles
} U;

layout(location = 0) out vec2 vUv;
layout(location = 1) out vec4 vFrame;
layout(location = 2) out vec4 vTint;
layout(location = 3) out vec4 vParams;
layout(location = 4) out vec3 vRight;
layout(location = 5) out vec3 vUp;
layout(location = 6) out vec3 vWorld;

void main()
{
	vec4 p = U.viewProj * vec4(inPos, 1.0);
	p.y = -p.y;
	p.xy += U.viewport.xy * p.w;
	p.xy += U.viewport.zw * p.w;
	gl_Position = p;
	vUv = inUv;
	vFrame = inFrame;
	vTint = inTint;
	vParams = inParams;
	vRight = inRight;
	vUp = inUp;
	vWorld = inPos;
	if (int(U.mat0.x + 0.5) == 7)
	{
		// distortion: how many pixels one world unit (along the camera's up axis, inUp) spans here
		vec4 a = U.viewProj * vec4(inPos, 1.0), b = U.viewProj * vec4(inPos + inUp, 1.0);
		float ndc = abs(b.y / max(b.w, 1e-3) - a.y / max(a.w, 1e-3));
		vRight = vec3(0.5 * ndc / max(U.viewport.y, 1e-6), 0.0, 0.0);
	}
}
