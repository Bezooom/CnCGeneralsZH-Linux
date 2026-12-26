// Native Vulkan backend: ray queries against the frame's TLAS (GENERALS_RT, gfx_vk_rt.inl, docs/RAYTRACING.md).
// Included by the ray tracing variants of gfx_fixed.frag (GFX_RT) and gfx_post.frag (PASS_RTSHADOW, PASS_RTAO); the compile script
// puts "#version 460" and the extensions (ray query, buffer reference, int64, non-uniform indexing) in front of them.

struct RtRec
{
	uint64_t vb;		// vertex data (same base as the BLAS)
	uint64_t ib;		// index data, 4 byte aligned; 0 when not indexed
	uint stride;
	uint uvOff;
	uint flags;			// 1: 32 bit indices, 2: indexed, 4: alpha tested; bits 8-11: alpha function (D3DCMP)
	uint tex;
	float alphaRef;
	uint base;
	uint ibElem;
	float clipMaxZ;
};

layout(set = 1, binding = 0) uniform accelerationStructureEXT rtScene;
layout(std430, set = 1, binding = 1) readonly buffer RtRecs { RtRec rtRec[]; };
layout(set = 1, binding = 2) uniform sampler2D rtTex[];
layout(set = 1, binding = 3) uniform sampler2D rtGi;		// the bounce: last frame's filtered result (PASS_RTGI ... PASS_RTGIACCUM)
layout(set = 1, binding = 4) uniform sampler2D rtSceneHist;	// third pass: last frame's lit scene (rgb as displayed, a: distance along the view), with blur levels

layout(buffer_reference, std430, buffer_reference_align = 4) readonly buffer RtU32 { uint v[]; };
layout(buffer_reference, std430, buffer_reference_align = 4) readonly buffer RtF32 { float v[]; };

uint rtIndex(RtRec r, uint k)
{
	if ((r.flags & 2u) == 0u) return k;
	RtU32 ib = RtU32(r.ib);
	if ((r.flags & 1u) != 0u) return ib.v[k];
	uint e = k + r.ibElem;
	uint w = ib.v[e >> 1];
	return (e & 1u) != 0u ? (w >> 16) : (w & 0xFFFFu);
}

// candidate hit test: construction clip plane (remake buildings under construction) and alpha test (fences, nets, foliage cards)
bool rtAlphaPass(uint inst, uint prim, vec2 bc, float hitZ)
{
	RtRec r = rtRec[inst];
	if ((r.flags & 0x40000u) != 0u && hitZ > r.clipMaxZ) return false;
	if ((r.flags & 4u) == 0u) return true;
	uint i0 = rtIndex(r, prim * 3u) + r.base, i1 = rtIndex(r, prim * 3u + 1u) + r.base, i2 = rtIndex(r, prim * 3u + 2u) + r.base;
	RtF32 vb = RtF32(r.vb);
	uint s = r.stride >> 2, o = r.uvOff >> 2;
	vec2 t0 = vec2(vb.v[i0 * s + o], vb.v[i0 * s + o + 1u]);
	vec2 t1 = vec2(vb.v[i1 * s + o], vb.v[i1 * s + o + 1u]);
	vec2 t2 = vec2(vb.v[i2 * s + o], vb.v[i2 * s + o + 1u]);
	vec2 uv = t0 * (1.0 - bc.x - bc.y) + t1 * bc.x + t2 * bc.y;
	float a = textureLod(rtTex[nonuniformEXT(r.tex)], uv, 0.0).a;
	uint f = (r.flags >> 8) & 15u;
	float ref = r.alphaRef;
	if (f == 1u) return false;
	if (f == 2u) return a < ref;
	if (f == 3u) return a == ref;
	if (f == 4u) return a <= ref;
	if (f == 5u) return a > ref;
	if (f == 6u) return a != ref;
	if (f == 7u) return a >= ref;
	return true;
}

// 1 when nothing lies between o + d * tmin and o + d * tmax
float rtVisible(vec3 o, vec3 d, float tmin, float tmax)
{
	rayQueryEXT q;
	rayQueryInitializeEXT(q, rtScene, gl_RayFlagsTerminateOnFirstHitEXT, 0xFF, o, tmin, d, tmax);
	while (rayQueryProceedEXT(q))
	{
		if (rayQueryGetIntersectionTypeEXT(q, false) == gl_RayQueryCandidateIntersectionTriangleEXT
			&& rtAlphaPass(uint(rayQueryGetIntersectionInstanceIdEXT(q, false)), uint(rayQueryGetIntersectionPrimitiveIndexEXT(q, false)), rayQueryGetIntersectionBarycentricsEXT(q, false), o.z + d.z * rayQueryGetIntersectionTEXT(q, false)))
			rayQueryConfirmIntersectionEXT(q);
	}
	return rayQueryGetIntersectionTypeEXT(q, true) == gl_RayQueryCommittedIntersectionNoneEXT ? 1.0 : 0.0;
}

// distance to the nearest surface along d, tmax when there is none
float rtHitDistance(vec3 o, vec3 d, float tmin, float tmax)
{
	rayQueryEXT q;
	rayQueryInitializeEXT(q, rtScene, gl_RayFlagsNoneEXT, 0xFF, o, tmin, d, tmax);
	while (rayQueryProceedEXT(q))
	{
		if (rayQueryGetIntersectionTypeEXT(q, false) == gl_RayQueryCandidateIntersectionTriangleEXT
			&& rtAlphaPass(uint(rayQueryGetIntersectionInstanceIdEXT(q, false)), uint(rayQueryGetIntersectionPrimitiveIndexEXT(q, false)), rayQueryGetIntersectionBarycentricsEXT(q, false), o.z + d.z * rayQueryGetIntersectionTEXT(q, false)))
			rayQueryConfirmIntersectionEXT(q);
	}
	return rayQueryGetIntersectionTypeEXT(q, true) == gl_RayQueryCommittedIntersectionTriangleEXT ? rayQueryGetIntersectionTEXT(q, true) : tmax;
}

// The nearest hit along d with what a bounce needs: distance (tmax when none), world space normal facing the ray, base colour (linear)
bool rtHitSurfaceLod(vec3 o, vec3 d, float tmin, float tmax, float lod, out float t, out vec3 nrm, out vec3 albedo)
{
	rayQueryEXT q;
	rayQueryInitializeEXT(q, rtScene, gl_RayFlagsNoneEXT, 0xFF, o, tmin, d, tmax);
	while (rayQueryProceedEXT(q))
	{
		if (rayQueryGetIntersectionTypeEXT(q, false) == gl_RayQueryCandidateIntersectionTriangleEXT
			&& rtAlphaPass(uint(rayQueryGetIntersectionInstanceIdEXT(q, false)), uint(rayQueryGetIntersectionPrimitiveIndexEXT(q, false)), rayQueryGetIntersectionBarycentricsEXT(q, false), o.z + d.z * rayQueryGetIntersectionTEXT(q, false)))
			rayQueryConfirmIntersectionEXT(q);
	}
	t = tmax; nrm = -d; albedo = vec3(0.35);
	if (rayQueryGetIntersectionTypeEXT(q, true) != gl_RayQueryCommittedIntersectionTriangleEXT) return false;
	t = rayQueryGetIntersectionTEXT(q, true);
	uint inst = uint(rayQueryGetIntersectionInstanceIdEXT(q, true));
	uint prim = uint(rayQueryGetIntersectionPrimitiveIndexEXT(q, true));
	vec2 bc = rayQueryGetIntersectionBarycentricsEXT(q, true);
	RtRec r = rtRec[inst];
	uint i0 = rtIndex(r, prim * 3u) + r.base, i1 = rtIndex(r, prim * 3u + 1u) + r.base, i2 = rtIndex(r, prim * 3u + 2u) + r.base;
	RtF32 vb = RtF32(r.vb);
	uint s = r.stride >> 2;
	vec3 p0 = vec3(vb.v[i0 * s], vb.v[i0 * s + 1u], vb.v[i0 * s + 2u]);
	vec3 p1 = vec3(vb.v[i1 * s], vb.v[i1 * s + 1u], vb.v[i1 * s + 2u]);
	vec3 p2 = vec3(vb.v[i2 * s], vb.v[i2 * s + 1u], vb.v[i2 * s + 2u]);
	mat4x3 o2w = rayQueryGetIntersectionObjectToWorldEXT(q, true);
	vec3 n = normalize(mat3(o2w) * cross(p1 - p0, p2 - p0));
	nrm = dot(n, d) > 0.0 ? -n : n;
	if ((r.flags & 0x10000u) != 0u)
	{
		uint o = r.uvOff >> 2;
		vec2 t0 = vec2(vb.v[i0 * s + o], vb.v[i0 * s + o + 1u]);
		vec2 t1 = vec2(vb.v[i1 * s + o], vb.v[i1 * s + o + 1u]);
		vec2 t2 = vec2(vb.v[i2 * s + o], vb.v[i2 * s + o + 1u]);
		vec2 uv = t0 * (1.0 - bc.x - bc.y) + t1 * bc.x + t2 * bc.y;
		vec3 c = textureLod(rtTex[nonuniformEXT(r.tex)], uv, lod).rgb;		// a coarse level: the average colour around the hit
		albedo = (r.flags & 0x20000u) != 0u ? c : pow(c, vec3(2.2));
	}
	return true;
}

bool rtHitSurface(vec3 o, vec3 d, float tmin, float tmax, out float t, out vec3 nrm, out vec3 albedo)
{
	return rtHitSurfaceLod(o, d, tmin, tmax, 4.0, t, nrm, albedo);
}

uvec3 rtPcg3(uvec3 v)
{
	v = v * 1664525u + 1013904223u;
	v.x += v.y * v.z; v.y += v.z * v.x; v.z += v.x * v.y;
	v ^= v >> 16u;
	v.x += v.y * v.z; v.y += v.z * v.x; v.z += v.x * v.y;
	return v;
}
vec2 rtRand2(uvec3 seed) { uvec3 h = rtPcg3(seed); return vec2(h.xy) * (1.0 / 4294967296.0); }

void rtBasis(vec3 n, out vec3 t, out vec3 b)
{
	float s = n.z >= 0.0 ? 1.0 : -1.0;
	float a = -1.0 / (s + n.z);
	float c = n.x * n.y * a;
	t = vec3(1.0 + s * n.x * n.x * a, s * c, -s * n.x);
	b = vec3(c, s + n.y * n.y * a, -n.y);
}

// a direction inside the cone of the sun's disk (tanR: tangent of its angular radius), uniform over the disk
vec3 rtSunDir(vec3 l, float tanR, vec2 xi)
{
	vec3 t, b;
	rtBasis(l, t, b);
	float r = tanR * sqrt(xi.x), phi = 6.2831853 * xi.y;
	return normalize(l + (t * cos(phi) + b * sin(phi)) * r);
}

// cosine weighted direction over the hemisphere of n
vec3 rtCosineDir(vec3 n, vec2 xi)
{
	vec3 t, b;
	rtBasis(n, t, b);
	float r = sqrt(xi.x), phi = 6.2831853 * xi.y;
	return normalize(t * (r * cos(phi)) + b * (r * sin(phi)) + n * sqrt(max(1.0 - xi.x, 0.0)));
}

// ---- third pass (docs/RAYTRACING.md): what a ray sees ---------------------------------------------------------------------------
// A reflection or bounce ray needs the light leaving the surface it hits. Where that surface was on screen in the frame before, the
// finished picture of that frame has it (rtSceneHist: every light, shadow, texture, team colour, lamp and effect, already filtered; its
// levels are blurs, so a wide cone reads a coarse level instead of needing many rays). Elsewhere the hit is shaded here from its base
// colour, the sun (one more ray) and the sky. A ray that hits nothing sees the sky.
struct RtView
{
	mat4 prevVP;		// world space to last frame's clip space (the camera alone)
	vec4 prevRect;		// viewport of the 3D scene inside last frame's images
	vec3 sunDir;		// towards the sun (or moon)
	vec3 sunCol;		// its light, linear, in the units of the remake shading
	vec3 sky;			// sky light
	vec3 ground;		// light off the ground
	float exposure;		// of the remake shading (the picture holds pow(light * exposure, 1 / 2.2))
	float histOn;		// 1: rtSceneHist holds last frame
	float pixScale;		// texels of rtSceneHist per unit of (size / distance along the view)
	float skyShare;		// look option "sky dome": brightness of the sky as a share of the sun (0 = the map's ambient colour)
};

float rtSkyHash(vec2 p)
{
	vec3 q = fract(vec3(p.xyx) * 0.1031);
	q += dot(q, q.yzx + 33.33);
	return fract((q.x + q.y) * q.z);
}

float rtSkyNoise(vec2 p)
{
	vec2 i = floor(p), f = fract(p);
	f = f * f * f * (f * (f * 6.0 - 15.0) + 10.0);
	return mix(mix(rtSkyHash(i), rtSkyHash(i + vec2(1.0, 0.0)), f.x), mix(rtSkyHash(i + vec2(0.0, 1.0)), rtSkyHash(i + vec2(1.0, 1.0)), f.x), f.y);
}

// cloud cover 0..1: four octaves, each turned against the one before and the whole field warped, so that the square cells of the noise
// never show (a flat mirror such as water shows the sky undistorted)
float rtSkyClouds(vec2 p)
{
	const mat2 turn = mat2(0.8, 0.6, -0.6, 0.8);
	p = turn * p + vec2(3.7, 1.9);
	p += (vec2(rtSkyNoise(p * 0.8 + 11.0), rtSkyNoise(p * 0.8 + 37.0)) - 0.5) * 1.1;
	float n = 0.0, a = 0.5;
	for (int i = 0; i < 4; ++i)
	{
		n += a * rtSkyNoise(p);
		p = turn * p * 2.07 + 5.3;
		a *= 0.5;
	}
	return n / 0.9375;
}

// The sky a ray sees that leaves the scene: zenith to horizon as the remake shading's environment has it, the glow round the sun, and
// fair weather clouds (fixed in the sky, so a mirror shows something that slides over it when the camera moves); below the horizon the
// sunlit ground. rough: how wide the cone is (a rough surface sees no cloud edges).
vec3 rtSky(vec3 d, RtView V, float rough)
{
	float sunL = dot(V.sunCol, vec3(0.3, 0.5, 0.2));
	vec3 zenith = V.sky * vec3(0.72, 0.90, 1.22);
	vec3 horizon = V.sky * 1.55 + V.sunCol * 0.10;
	if (V.skyShare > 0.0)
	{
		zenith = sunL * V.skyShare * vec3(0.38, 0.58, 1.00);
		horizon = sunL * V.skyShare * vec3(1.05, 1.08, 1.12) + V.sunCol * 0.10;
	}
	vec3 col = mix(horizon, zenith, pow(max(d.z, 0.0), mix(0.45, 1.0, rough)));
	col += V.sunCol * (0.30 * pow(max(dot(d, V.sunDir), 0.0), mix(40.0, 4.0, rough)));
	if (d.z > 0.03 && rough < 0.6)
	{
		vec2 p = d.xy / (d.z + 0.15) * 1.4;
		float n = rtSkyClouds(p);
		float c = smoothstep(0.50, 0.72, n) * smoothstep(0.03, 0.30, d.z) * (1.0 - rough / 0.6);
		col = mix(col, horizon * 1.7, c * 0.85);
	}
	float blur = mix(0.04, 0.75, rough);
	return mix(V.ground, col, smoothstep(-blur, blur, d.z));
}

// last frame's picture at the world point hp, as light (false: the point was not on screen then, or something stood in front of it)
bool rtSceneAt(vec3 hp, float coneRadius, RtView V, out vec3 light)
{
	light = vec3(0.0);
	if (V.histOn < 0.5) return false;
	vec4 pc = V.prevVP * vec4(hp, 1.0);
	if (pc.w <= 1.0) return false;
	vec2 q = vec2(pc.x / pc.w * 0.5 + 0.5, 0.5 - pc.y / pc.w * 0.5);
	if (q.x < 0.004 || q.x > 0.996 || q.y < 0.004 || q.y > 0.996) return false;
	vec2 huv = q * V.prevRect.zw + V.prevRect.xy;
	vec2 size = vec2(textureSize(rtSceneHist, 0));
	float zs = textureLod(rtSceneHist, (floor(huv * size) + 0.5) / size, 0.0).a;
	if (abs(zs - pc.w) > 0.025 * pc.w + 0.6) return false;
	float lod = clamp(log2(max(coneRadius * V.pixScale / pc.w, 1.0)), 0.0, 5.0);
	vec3 c = max(textureLod(rtSceneHist, huv, lod).rgb, vec3(0.0));
	light = pow(c, vec3(2.2)) / max(V.exposure, 1e-3);
	return true;
}

// The light a ray from o along d brings back. coneTan: tangent of the half angle of the cone the ray stands for (0 = a mirror).
// t: distance to the hit (tmax = the sky).
vec3 rtRadiance(vec3 o, vec3 d, float tmin, float tmax, float coneTan, RtView V, out float t)
{
	vec3 hn, alb;
	float rough = clamp(coneTan * 2.5, 0.0, 1.0);
	if (!rtHitSurfaceLod(o, d, tmin, tmax, mix(1.5, 5.0, rough), t, hn, alb))
		return rtSky(d, V, rough);
	vec3 hp = o + d * t;
	vec3 light;
	if (rtSceneAt(hp, coneTan * t, V, light)) return light;
	float ndl = max(dot(hn, V.sunDir), 0.0);
	float sv = ndl > 0.0 ? rtVisible(hp + hn * 0.05, V.sunDir, 0.02, 3000.0) : 0.0;
	return alb * (V.sunCol * (ndl * sv) + V.sky * (1.10 * (0.35 + 0.35 * hn.z)));
}
