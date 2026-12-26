#version 450
// Native Vulkan backend: post processing of the 3D scene. One source file, built once per pass with -DPASS_x.
//   BLOOM_DOWN0  bright pass and first down sample of the HDR scene
//   BLOOM_DOWN   down sample of a bloom level
//   BLOOM_UP     up sample, added onto the next larger level
//   COMPOSITE    scene + bloom, exposure, tone curve and colour grading (stock: soft highlight roll-off; scene referred: filmic shoulder)
//   FXAA         edge anti-aliasing of the finished image
//   APPLY        multiplies ambient occlusion and shadows into the scene (blend mode: scene * output)
//   LIGHTS       light pulses of the game (explosions, impacts) lighting the scene around them, in screen space; the strongest one casts shadows
//   TAA          temporal anti-aliasing: the finished scene is blended with the reprojected result of the frames before

layout(std140, set = 0, binding = 0) uniform Post
{
	vec4 texel;         // 1 / width, 1 / height, width, height of the source image of the pass
	vec4 p0;            // bloom threshold, bloom knee, bloom intensity, unused
	vec4 p1;            // saturation, contrast, ambient occlusion strength, shadow strength
	vec4 p2;            // fxaa on, 3D scene present, time, unused
	vec4 proj;          // projection: [0][0], [1][1], [2][2], [3][2]
	mat4 invView;       // camera space to world space
	mat4 lightVP;       // world space to shadow map clip space
	vec4 sunDir;        // world space direction towards the sun
	vec4 shadowParams;  // shadow map size, light size, bias, unused
	vec4 viewRect;      // viewport of the 3D scene in pixels
	vec4 cloudA;        // cloud base height, thickness, coverage, density
	vec4 cloudB;        // time in seconds, speed, shadow strength, shadows on
	vec4 cloudC;        // visible clouds on, fade range above the base, camera height
	vec4 lightCfg;      // number of lights, strength, shadow bias, unused
	vec4 lightPos[12];  // xyz world position, w range
	vec4 lightCol[12];
	vec4 look;          // look options (docs/LOOK.md), scene referred chain only: x toe, y vibrance, z sharpening after the temporal pass, w 1 = on
	vec4 lampCfg;       // lamps of the remade models at night (gfx_vk_lamps.inl): x number, y gain, z the first ones with traced shadows, w 1 = t3 holds the scene
	vec4 lampPos[64];   // xyz world position, w range
	vec4 lampCol[64];   // rgb what a white surface facing it shows at distance 1, w how much it shines only into the half space it faces
	vec4 lampDir[64];   // xyz the way it faces
	vec4 nightA;        // night relight (event light pass): x share (0 = off), y tangent of the moon's angular radius (traced moon rays), z lamp shadow rays per pixel, w least lamp light worth a ray
	vec4 nightB;        // rgb: the moon's light now / as the map has it (per channel), w: soft limit of the summed lamp light (0 = none)
	vec4 nightC;        // rgb: the sky's light now / as the map has it, w unused
} u;

layout(set = 0, binding = 1) uniform sampler2D t0;
layout(set = 0, binding = 2) uniform sampler2D t1;
layout(set = 0, binding = 3) uniform sampler2D t2;
layout(set = 0, binding = 4) uniform sampler2D t3;

layout(location = 0) in vec2 uv;
layout(location = 0) out vec4 outColor;

// GENERALS_RT variants of the light passes: the same code, but the strongest light's shadow is traced towards the light instead of read
// from the depth map of a lamp above it
#if defined(PASS_RTLIGHTS)
#define PASS_LIGHTS
#define RT_LIGHT_RAYS
#elif defined(PASS_RTEVENTLIGHTS)
#define PASS_EVENTLIGHTS
#define RT_LIGHT_RAYS
#endif

#if defined(PASS_RTSHADOW) || defined(PASS_RTAO) || defined(RT_LIGHT_RAYS) || defined(PASS_RTSUNMAP) || defined(PASS_RTGI)
#include "gfx_rt.glsl"
#endif

float luma(vec3 c) { return dot(c, vec3(0.299, 0.587, 0.114)); }

// white noise from an integer hash (PCG): no lattice, so nothing survives the blur as a pattern
uvec2 pcg2d(uvec2 v)
{
	v = v * 1664525u + 1013904223u;
	v.x += v.y * 1664525u; v.y += v.x * 1664525u;
	v ^= v >> 16u;
	v.x += v.y * 1664525u; v.y += v.x * 1664525u;
	v ^= v >> 16u;
	return v;
}
float hashNoise(vec2 p) { return float(pcg2d(uvec2(p)).x) * (1.0 / 4294967296.0); }

// one level of triangular noise before the 8 bit output: smooth gradients (shadows, occlusion on large flat ground) otherwise step in visible bands
vec3 dither(vec3 c)
{
	float n = hashNoise(gl_FragCoord.xy) + hashNoise(gl_FragCoord.xy + vec2(173.0, 91.0)) - 1.0;
	return c + vec3(n) * (1.0 / 255.0);
}

#if defined(PASS_AO) || defined(PASS_AOBLUR) || defined(PASS_SHADOW) || defined(PASS_CLOUDS) || defined(PASS_LIGHTS) || defined(PASS_EVENTLIGHTS) || defined(PASS_TAA) || defined(PASS_RTSHADOW) || defined(PASS_RTAO) || defined(PASS_RTACCUM) || defined(PASS_RTGI) || defined(PASS_RTGIBLUR) || defined(PASS_RTGIACCUM) || defined(PASS_RTSCENE)

// view space depth of a depth buffer value; the sign of the projection's [2][3] element is in p2.w
float viewZ(float d) { return u.proj.w / (u.p2.w * d - u.proj.z); }

// depth at the pixel that contains uv p. texelFetch with a small bias instead of a nearest sampler: with the half resolution ambient occlusion the sample
// points lie exactly on pixel borders, and rounding noise decided between the pixel above and below (whole rows came out wrong: horizontal stripes)
float depthAt(sampler2D s, vec2 p) { return texelFetch(s, clamp(ivec2(floor(p * u.texel.zw + 0.25)), ivec2(0), ivec2(u.texel.zw) - 1), 0).r; }

vec3 viewPos(vec2 p)
{
	float z = viewZ(depthAt(t0, p));
	vec2 pix = p * u.texel.zw;
	vec2 ndc = vec2((pix.x - u.viewRect.x) / u.viewRect.z * 2.0 - 1.0, 1.0 - (pix.y - u.viewRect.y) / u.viewRect.w * 2.0);
	return vec3(ndc.x * u.p2.w * z / u.proj.x, ndc.y * u.p2.w * z / u.proj.y, z);
}

// world space normal of the surface at uv, from the depth of the neighbours (the side with the smaller step, so edges do not bend it)
#if defined(PASS_RTSHADOW) || defined(PASS_RTAO) || defined(PASS_RTGI)
vec3 rtViewNormal(vec2 p, vec3 P)
{
	vec2 px = u.texel.xy;
	vec3 Pr = viewPos(p + vec2(px.x, 0.0)), Pl = viewPos(p - vec2(px.x, 0.0));
	vec3 Pu = viewPos(p - vec2(0.0, px.y)), Pd = viewPos(p + vec2(0.0, px.y));
	vec3 dx = abs(Pr.z - P.z) < abs(P.z - Pl.z) ? Pr - P : P - Pl;
	vec3 dy = abs(Pu.z - P.z) < abs(P.z - Pd.z) ? Pu - P : P - Pd;
	vec3 n = normalize(cross(dx, dy));
	if (dot(n, -P) < 0.0) n = -n;
	return normalize((u.invView * vec4(n, 0.0)).xyz);
}
#endif

#endif

#if defined(PASS_SHADOW) || defined(PASS_CLOUDS) || defined(PASS_RTSHADOW)

// ---- procedural clouds: value noise, four octaves, a height profile inside the layer, drifting with the wind
float hash3(vec3 p)
{
	p = fract(p * 0.3183099 + 0.1);
	p *= 17.0;
	return fract(p.x * p.y * p.z * (p.x + p.y + p.z));
}

float noise3(vec3 x)
{
	vec3 i = floor(x), f = fract(x);
	f = f * f * (3.0 - 2.0 * f);
	return mix(mix(mix(hash3(i + vec3(0, 0, 0)), hash3(i + vec3(1, 0, 0)), f.x), mix(hash3(i + vec3(0, 1, 0)), hash3(i + vec3(1, 1, 0)), f.x), f.y),
	           mix(mix(hash3(i + vec3(0, 0, 1)), hash3(i + vec3(1, 0, 1)), f.x), mix(hash3(i + vec3(0, 1, 1)), hash3(i + vec3(1, 1, 1)), f.x), f.y), f.z);
}

float cloudDensity(vec3 p, bool detail)
{
	float h = (p.z - u.cloudA.x) / u.cloudA.y;
	if (h < 0.0 || h > 1.0) return 0.0;
	float profile = smoothstep(0.0, 0.18, h) * smoothstep(1.0, 0.55, h);
	vec3 q = p / 420.0 + vec3(0.37, 0.21, 0.0) * u.cloudB.x * u.cloudB.y * 0.05;
	float n = noise3(q) * 0.55 + noise3(q * 2.07 + 11.0) * 0.28;
	if (detail) n += noise3(q * 4.3 + 23.0) * 0.12 + noise3(q * 8.9 + 5.0) * 0.05;
	else n += 0.085;
	float z = (n - 0.5) / 0.12;						// roughly normally distributed
	float z0 = (0.5 - u.cloudA.z) * 3.0;			// coverage 0.5 puts the threshold at the median
	return smoothstep(z0, z0 + 0.9, z) * profile * u.cloudA.w;
}

#endif

#if defined(PASS_CLOUDS)

float hg(float c, float g) { float g2 = g * g; return (1.0 - g2) / (4.0 * 3.14159 * pow(1.0 + g2 - 2.0 * g * c, 1.5)); }

void main()
{
	vec2 pix = uv * u.texel.zw;
	vec2 ndc = vec2((pix.x - u.viewRect.x) / u.viewRect.z * 2.0 - 1.0, 1.0 - (pix.y - u.viewRect.y) / u.viewRect.w * 2.0);
	if (abs(ndc.x) > 1.0 || abs(ndc.y) > 1.0 || u.cloudC.x < 0.5) { outColor = vec4(0.0); return; }
	vec3 dv = vec3(ndc.x / u.proj.x, ndc.y / u.proj.y, -u.p2.w);
	vec3 dirW = normalize((u.invView * vec4(dv, 0.0)).xyz);
	vec3 cam = (u.invView * vec4(0.0, 0.0, 0.0, 1.0)).xyz;
	float base = u.cloudA.x, top = u.cloudA.x + u.cloudA.y;
	if (cam.z < base || dirW.z > -0.02) { outColor = vec4(0.0); return; }

	float tEnter = max((top - cam.z) / dirW.z, 0.0);
	float tExit = (base - cam.z) / dirW.z;
	float d = texture(t0, uv).r;
	if (d < 0.99999)
	{
		float zv = abs(viewZ(d));
		tExit = min(tExit, zv * length(dv));
	}
	if (tExit <= tEnter) { outColor = vec4(0.0); return; }
	float span = tExit - tEnter;
	const int N = 20;
	float dt = span / float(N);
	float jitter = fract(52.9829189 * fract(dot(gl_FragCoord.xy, vec2(0.06711056, 0.00583715))));
	vec3 sun = normalize(u.sunDir.xyz);
	float phase = hg(dot(dirW, sun), 0.55) * 0.6 + 0.4 * hg(dot(dirW, sun), -0.2) + 0.05;
	vec3 sunCol = vec3(1.0, 0.94, 0.82) * 2.6;
	vec3 skyAmb = vec3(0.50, 0.62, 0.82) * 0.55;
	float T = 1.0;
	vec3 col = vec3(0.0);
	for (int i = 0; i < N; ++i)
	{
		vec3 p = cam + dirW * (tEnter + (float(i) + jitter) * dt);
		float dens = cloudDensity(p, true);
		if (dens > 0.004)
		{
			float sigma = dens * 0.035;
			// light reaching this sample through the cloud towards the sun
			float lightD = 0.0;
			for (int k = 1; k <= 3; ++k) lightD += cloudDensity(p + sun * (float(k) * 50.0), false);
			float lightT = exp(-lightD * 50.0 * 0.035);
			float h = clamp((p.z - base) / u.cloudA.y, 0.0, 1.0);
			vec3 amb = skyAmb * mix(0.55, 1.0, h);
			vec3 s = sunCol * lightT * phase + amb;
			float a = 1.0 - exp(-sigma * dt);
			col += T * s * a;
			T *= 1.0 - a;
			if (T < 0.02) break;
		}
	}
	// the clouds only appear when the camera comes up to them
	float fade = smoothstep(0.0, u.cloudC.y, cam.z - base);
	col = min(col, vec3(6.0));
	if (any(isnan(col)) || isnan(T)) { outColor = vec4(0.0); return; }
	outColor = vec4(col * fade, (1.0 - T) * fade);
}

#elif defined(PASS_TAA)

// t0: this frame's scene (display referred, drawn with a sub-pixel offset that changes every frame), t1: the accumulated result of the frames
// before, t2: scene depth. lightVP: world space to the clip space of the previous frame, sunDir.xyzw: viewport of the 3D scene inside the
// history image as fractions, p0.x: weight of the new frame, p0.y: 1 when the history is valid. t3: motion image of the objects that moved
// since the previous frame (p0.z: 1 when there is one): rg the way to the previous position, b distance from the camera, a 1 where drawn.

// Catmull-Rom filtering of the history in 9 bilinear taps: plain bilinear reads blur a little more with every frame the image moves
vec3 historySharp(vec2 p)
{
	vec2 size = u.texel.zw;
	vec2 pos = p * size;
	vec2 tc = floor(pos - 0.5) + 0.5;
	vec2 f = pos - tc;
	vec2 w0 = f * (-0.5 + f * (1.0 - 0.5 * f));
	vec2 w1 = 1.0 + f * f * (-2.5 + 1.5 * f);
	vec2 w2 = f * (0.5 + f * (2.0 - 1.5 * f));
	vec2 w3 = f * f * (-0.5 + 0.5 * f);
	vec2 w12 = w1 + w2;
	vec2 t0c = (tc - 1.0) / size, t3c = (tc + 2.0) / size, t12 = (tc + w2 / w12) / size;
	vec3 r = vec3(0.0);
	r += texture(t1, vec2(t0c.x, t0c.y)).rgb * (w0.x * w0.y);
	r += texture(t1, vec2(t12.x, t0c.y)).rgb * (w12.x * w0.y);
	r += texture(t1, vec2(t3c.x, t0c.y)).rgb * (w3.x * w0.y);
	r += texture(t1, vec2(t0c.x, t12.y)).rgb * (w0.x * w12.y);
	r += texture(t1, vec2(t12.x, t12.y)).rgb * (w12.x * w12.y);
	r += texture(t1, vec2(t3c.x, t12.y)).rgb * (w3.x * w12.y);
	r += texture(t1, vec2(t0c.x, t3c.y)).rgb * (w0.x * w3.y);
	r += texture(t1, vec2(t12.x, t3c.y)).rgb * (w12.x * w3.y);
	r += texture(t1, vec2(t3c.x, t3c.y)).rgb * (w3.x * w3.y);
	return max(r, vec3(0.0));
}

void main()
{
	vec3 cur = texture(t0, uv).rgb;
	vec2 pix = uv * u.texel.zw;
	bool inView = pix.x >= u.viewRect.x && pix.y >= u.viewRect.y && pix.x < u.viewRect.x + u.viewRect.z && pix.y < u.viewRect.y + u.viewRect.w;
	if (u.p0.y < 0.5 || !inView) { outColor = vec4(cur, 1.0); return; }

	// what the neighbourhood of this pixel looks like in the new frame, and the nearest depth in it (so that a thin part in front keeps
	// its own history instead of the background's)
	vec2 px = u.texel.xy;
	vec3 m1 = vec3(0.0), m2 = vec3(0.0), mn = vec3(1e9), mx = vec3(-1e9);
	float dNear = 1.0;
	vec2 oNear = vec2(0.0);
	for (int y = -1; y <= 1; ++y)
		for (int x = -1; x <= 1; ++x)
		{
			vec2 o = vec2(float(x), float(y)) * px;
			vec3 c = texture(t0, uv + o).rgb;
			m1 += c; m2 += c * c; mn = min(mn, c); mx = max(mx, c);
			float d = texture(t2, uv + o).r;
			if (d < dNear) { dNear = d; oNear = o; }
		}
	vec3 mu = m1 / 9.0, sigma = sqrt(max(m2 / 9.0 - mu * mu, vec3(0.0)));

	// where this surface point was on screen in the previous frame (the world is taken as static: units move a few pixels per frame at
	// most, and the clamp below limits what a wrong guess can do)
	vec2 prevUv = uv;
	if (dNear < 0.99999)
	{
		float z = viewZ(dNear);
		vec2 ndc = vec2((pix.x - u.viewRect.x) / u.viewRect.z * 2.0 - 1.0, 1.0 - (pix.y - u.viewRect.y) / u.viewRect.w * 2.0);
		vec3 P = vec3(ndc.x * u.p2.w * z / u.proj.x, ndc.y * u.p2.w * z / u.proj.y, z);
		vec4 pc = u.lightVP * vec4((u.invView * vec4(P, 1.0)).xyz, 1.0);
		if (pc.w <= 0.0) { outColor = vec4(cur, 1.0); return; }
		vec2 q = vec2(pc.x / pc.w * 0.5 + 0.5, 0.5 - pc.y / pc.w * 0.5);
		if (q.x <= 0.0 || q.x >= 1.0 || q.y <= 0.0 || q.y >= 1.0) { outColor = vec4(cur, 1.0); return; }
		prevUv = q * u.sunDir.zw + u.sunDir.xy;
	}
	// a moving object: its own way since the previous frame, where the motion image shows the same surface as the scene (same distance)
	bool movingObject = false;
	if (u.p0.z > 0.5 && dNear < 0.99999)
	{
		vec4 mv = texture(t3, uv + oNear);
		if (mv.a > 0.5 && abs(mv.b - abs(viewZ(dNear))) < 0.03 * mv.b + 1.0)
		{
			prevUv = uv + mv.rg;
			movingObject = true;
		}
		if (u.p0.w > 0.5)
		{
			// development (GENERALS_TAA_DEBUG=1): green where the way of a moving object is used, red where it was drawn but lies behind
			// something else, in the strength of the way (20 pixels = full)
			float len = clamp(length(mv.rg * u.texel.zw) / 20.0, 0.1, 1.0);
			bool used = mv.a > 0.5 && abs(mv.b - abs(viewZ(dNear))) < 0.03 * mv.b + 1.0;
			outColor = vec4(mv.a > 0.5 ? (used ? vec3(0.0, len, 0.0) : vec3(len, 0.0, 0.0)) : cur * 0.5, 1.0);
			return;
		}
	}
	vec3 hist = historySharp(prevUv);
	// the history may only say what the new frame's neighbourhood could also say: no trails behind what moved or was uncovered
	float speed = length((prevUv - uv) * u.texel.zw);
	// On static thin remake geometry (fences, lattices, specular roof seams), a slightly wider variance box and small cut deadzone
	// stops sub-pixel TAA jitter from fighting itself frame-to-frame, while keeping full anti-ghosting on moving cameras/units
	// and staying bit-identical in stock mode (u.p1.x == 0).
	bool calmStatic = (u.p1.x > 0.5) && !movingObject && speed < 0.25;
	float kSig = calmStatic ? 1.85 : 1.25;
	vec3 lo = max(mn, mu - kSig * sigma), hi = min(mx, mu + kSig * sigma);
	vec3 clamped = clamp(hist, lo, hi);
	float w = u.p0.x;
	// Every frame that the image moves by a fraction of a pixel the history is read between its pixels and loses a little sharpness.
	// What moves fast therefore takes more of the new frame (which is multisampled: its edges are smooth without the history), and a
	// moving object more still: crawl is not seen on it, lost detail is.
	w = mix(w, max(w, 0.22), smoothstep(1.0, 4.0, speed));
	if (movingObject) w = max(w, 0.30);
	// where the history had to be cut back a lot it is wrong (something moved): trust the new frame more there
	float cut = length(clamped - hist);
	float cutStart = calmStatic ? 0.06 : 0.0;
	w = mix(w, 0.35, clamp(max(cut - cutStart, 0.0) * 6.0, 0.0, 1.0));
	vec3 res = mix(clamped, cur, w);
	if (any(isnan(res))) res = cur;
	outColor = vec4(res, 1.0);
}

#elif defined(PASS_APPLY)

void main()
{
	float ao = u.p1.z > 0.0 ? texture(t0, uv).r : 1.0;
	float vis = u.sunDir.w > 0.0 ? texture(t1, uv).r : 1.0;
	outColor = vec4(vec3(ao * vis), 1.0);
}

#elif defined(PASS_LIGHTS) || defined(PASS_EVENTLIGHTS)

// shadow of the strongest light: a perspective depth map seen from a virtual lamp above it (lightVP); shadowParams: map size, depth constants A and B (depth = A + B / distance)
float lightShadow(vec3 Pw)
{
	if (u.shadowParams.x < 1.0) return 1.0;
	vec4 lc = u.lightVP * vec4(Pw, 1.0);
	if (lc.w <= 1.0) return 1.0;
	vec3 n = lc.xyz / lc.w;
	vec2 suv = vec2(n.x * 0.5 + 0.5, 0.5 - n.y * 0.5);
	if (suv.x < 0.0 || suv.x > 1.0 || suv.y < 0.0 || suv.y > 1.0) return 1.0;
	float zd = lc.w;
	float bias = 1.5 + 0.03 * zd;
	float ang = 6.2831853 * fract(52.9829189 * fract(dot(gl_FragCoord.xy, vec2(0.06711056, 0.00583715))));
	mat2 rot = mat2(cos(ang), sin(ang), -sin(ang), cos(ang));
	const vec2 disk[8] = vec2[](vec2(0.1, 0.2), vec2(-0.5, 0.15), vec2(0.4, -0.35), vec2(-0.15, -0.6), vec2(0.7, 0.3), vec2(-0.75, -0.2), vec2(0.25, 0.75), vec2(-0.4, 0.65));
	float lit = 0.0;
	for (int i = 0; i < 8; ++i)
	{
		float d = texture(t1, suv + rot * disk[i] * (2.5 / u.shadowParams.x)).r;
		float zs = u.shadowParams.z / (d - u.shadowParams.y);
		lit += (zd - zs < bias) ? 1.0 : 0.0;
	}
	return lit / 8.0;
}

#ifdef RT_LIGHT_RAYS
// GENERALS_RT: the shadow of light i, traced. Rays from the surface towards points of a small sphere around the light (the flash is not a
// point); they stop a few units short of it, so that the wreck or the crater the light sits in does not hide it. shadowParams: x 1 = the light
// casts shadows, y radius of the light's sphere (world units), z rays per pixel, w frame number (noise)
float rtLightShadow(vec3 Pw, vec3 nw, int i)
{
	if (u.shadowParams.x < 0.5) return 1.0;
	vec3 o = Pw + nw * (0.05 + 0.0008 * length(viewPos(uv)));
	vec3 lp = u.lightPos[i].xyz;
	vec3 d = lp - o;
	float L = length(d);
	if (L < 1e-3) return 1.0;
	d /= L;
	float tmax = L - u.shadowParams.y - 4.0;
	if (tmax < 0.1) return 1.0;
	int nr = int(u.shadowParams.z + 0.5);
	float lit = 0.0;
	for (int k = 0; k < 8; ++k)
	{
		if (k >= nr) break;
		vec2 xi = rtRand2(uvec3(uvec2(gl_FragCoord.xy), uint(u.shadowParams.w) * 8u + uint(k) + uint(i) * 131u));
		lit += rtVisible(o, rtSunDir(d, u.shadowParams.y / L, xi), 0.02, tmax);
	}
	return lit / float(max(nr, 1));
}

// the shadow of lamp i (gfx_vk_lamps.inl), traced: one ray towards a point of a small disk round the lamp, stopping just short of it
// (the lamp sits in its own housing); the temporal pass averages the penumbra
float rtLampShadow(vec3 Pw, vec3 nw, int i)
{
	vec3 o = Pw + nw * (0.05 + 0.0008 * length(viewPos(uv)));
	vec3 d = u.lampPos[i].xyz - o;
	float L = length(d);
	if (L < 2.2) return 1.0;
	d /= L;
	vec2 xi = rtRand2(uvec3(uvec2(gl_FragCoord.xy), uint(u.shadowParams.w) * 8u + 5u + uint(i) * 977u));
	return rtVisible(o, rtSunDir(d, 0.4 / L, xi), 0.02, L - 1.8);
}
#endif

#ifdef PASS_EVENTLIGHTS

// Lights thrown by the remake effects (explosions, beams, the nuclear fireball; docs/REMAKE_EFFECTS.md) on the opaque scene, right after its
// shadows and occlusion were multiplied in. lightPos: xyz, w range. lightCol: what a white surface facing the light shows at distance 1
// (linear, sunlit white = 1), falling off with the square of the distance. The scene image holds lit colours, not surface colours, so the
// light is applied as "how much more light than before": cloudA.rgb is the sun, cloudB.rgb the sky (same units), t2 this frame's sun
// visibility (p1.w: bound, p0.w: shadow strength). Blend: scene * output. The strongest light casts shadows (t1).
void main()
{
	float d = texture(t0, uv).r;
	if (d >= 0.99999) { outColor = vec4(1.0); return; }
	vec2 px = u.texel.xy;
	vec3 P = viewPos(uv);
	vec3 Pr = viewPos(uv + vec2(px.x, 0.0)), Pl = viewPos(uv - vec2(px.x, 0.0));
	vec3 Pu = viewPos(uv - vec2(0.0, px.y)), Pd = viewPos(uv + vec2(0.0, px.y));
	vec3 dx = abs(Pr.z - P.z) < abs(P.z - Pl.z) ? Pr - P : P - Pl;
	vec3 dy = abs(Pu.z - P.z) < abs(P.z - Pd.z) ? Pu - P : P - Pd;
	vec3 n = normalize(cross(dx, dy));
	if (dot(n, -P) < 0.0) n = -n;
	vec3 Pw = (u.invView * vec4(P, 1.0)).xyz;
	vec3 nw = normalize((u.invView * vec4(n, 0.0)).xyz);
	vec3 sum = vec3(0.0);
	int count = int(u.lightCfg.x);
	for (int i = 0; i < 12; ++i)
	{
		if (i >= count) break;
		vec3 L = u.lightPos[i].xyz - Pw;
		float dist = length(L);
		float r = u.lightPos[i].w;
		if (dist >= r) continue;
		float q = dist / r;
		float window = 1.0 - q * q * q * q;
		float att = window * window / (dist * dist + 36.0);
		float ndl = dot(nw, L / max(dist, 1e-3));
		float facing = clamp(ndl * 0.8 + 0.2, 0.0, 1.0);		// rough ground and props: a little light past the terminator
#ifdef RT_LIGHT_RAYS
		// third pass: every light marked by the backend (the strongest few, GENERALS_RT_LIGHT_SHADOWS) traces its shadow, where its light is
		// worth a ray
		float worth = max(u.lightCol[i].r, max(u.lightCol[i].g, u.lightCol[i].b)) * att * facing;
		float vis = (u.lightCol[i].a > 0.5 && worth > 0.003) ? mix(0.25, 1.0, rtLightShadow(Pw, nw, i)) : 1.0;
#else
		float vis = (i == 0 && u.lightCol[i].a > 0.5) ? mix(0.25, 1.0, lightShadow(Pw)) : 1.0;
#endif
		sum += u.lightCol[i].rgb * att * facing * vis;
	}
	sum *= u.lightCfg.y;
	// The lamps of the remade models at night (gfx_vk_lamps.inl): inverse square with a short softening (they are small), and they shine
	// into the half space they face as far as lampCol.w says (a window or a floodlight's lens does not light the wall it sits in).
	// With ray tracing every lamp may trace its shadow (walls block it), at most nightA.z rays per pixel, strongest lamps first, and only
	// where its light is worth it (nightA.w); the rest shine unshadowed.
	int lamps = int(u.lampCfg.x);
	vec3 lampSum = vec3(0.0);
	int rays = 0;
	for (int i = 0; i < 64; ++i)
	{
		if (i >= lamps) break;
		vec3 L = u.lampPos[i].xyz - Pw;
		float dist = length(L);
		float r = u.lampPos[i].w;
		if (dist >= r) continue;
		float q = dist / r;
		float window = 1.0 - q * q * q * q;
		vec3 Ld = L / max(dist, 1e-3);
		float facing = clamp(dot(nw, Ld) * 0.85 + 0.15, 0.0, 1.0);
		float emit = mix(1.0, clamp(dot(u.lampDir[i].xyz, -Ld) * 1.1 - 0.05, 0.0, 1.0), u.lampCol[i].w);
		float w = window * window * facing * emit / (dist * dist + 4.0);
		if (w <= 0.0) continue;
#ifdef RT_LIGHT_RAYS
		if (float(i) < u.lampCfg.z && float(rays) < u.nightA.z && w * u.lampCfg.y * max(u.lampCol[i].r, max(u.lampCol[i].g, u.lampCol[i].b)) > u.nightA.w)
		{
			w *= rtLampShadow(Pw, nw, i);
			++rays;
		}
#endif
		lampSum += u.lampCol[i].rgb * (w * u.lampCfg.y);
	}
	// Many lamps over one small yard add up far beyond what a lit surface shows (a flat orange glare): their sum rolls off softly
	// towards nightB.w, each channel by itself, so a strongly lit spot also drifts towards white instead of a saturated hue.
	if (u.nightB.w > 0.0)
		lampSum = u.nightB.w * (vec3(1.0) - exp(-lampSum / u.nightB.w));
	sum += lampSum;
	// the light this pixel had: sun where it reaches, sky everywhere
	float st = max(u.p0.w, 0.05);
	float sunVis = u.p1.w > 0.5 ? clamp((texture(t2, uv).r - (1.0 - st)) / st, 0.0, 1.0) : 1.0;
	vec3 sunDirW = normalize(u.sunDir.xyz);
	float sunNdl = max(dot(nw, sunDirW), 0.0);
#ifdef RT_LIGHT_RAYS
	// remade models shadow themselves in their own shader (their pixels carry the remake mark, alpha 4, and no shadow in the visibility
	// image): for the night relight their moon shadow is traced here, one ray towards a point of the moon's disk
	if (u.nightA.x > 0.0 && u.lampCfg.w > 0.5 && sunNdl > 0.0 && texture(t3, uv).a > 1.5)
	{
		vec3 o = Pw + nw * (0.04 + 0.0008 * length(P));
		vec2 xi = rtRand2(uvec3(uvec2(gl_FragCoord.xy), uint(u.shadowParams.w) * 8u + 7u));
		sunVis = rtVisible(o, rtSunDir(sunDirW, u.nightA.y, xi), 0.02, 3000.0);
	}
#endif
	vec3 moonPart = u.cloudA.rgb * sunNdl * sunVis;
	vec3 skyPart = u.cloudB.rgb * (0.6 + 0.4 * nw.z) + vec3(0.03);
	vec3 had = moonPart + skyPart;
	// Night relight (nightA.x): the night maps light everything in one strong, saturated blue with a weak moon, so a base at night was a
	// flat blue picture. The same surfaces are lit again with the moon as a cooler-than-white but not saturated light that keeps its full
	// strength (and so its shadows), and less, less blue light from the sky: shaded sides and shadows go darker, lit ground stays.
	vec3 want = mix(had, moonPart * u.nightB.rgb + skyPart * u.nightC.rgb, u.nightA.x);
	vec3 factor = min((want + sum) / had, vec3(80.0));
	if (u.lampCfg.w > 0.5)
	{
		// what this pixel shows beyond what a white surface shows under the light it had glows by itself (a lamp, a window, a lit yard):
		// per channel, because at night had.b is much larger than had.r and a warm painted spill would otherwise be multiplied again by factor.r
		vec3 s = pow(max(texture(t3, uv).rgb, vec3(0.0)), vec3(2.2));
		vec3 own = clamp((s - had * 1.05) / max(s, vec3(1e-5)), vec3(0.0), vec3(1.0));
		factor = mix(factor, vec3(1.0), own);
#ifdef RT_LIGHT_RAYS
		// third pass: a remade model's pixel carries in its mark (4 + share) how much of its light the reflection and bounce rays read
		// from last frame's picture, where the lamps and this relight already are: that part is final and is not lit again
		float rtShare = clamp(texture(t3, uv).a - 4.0, 0.0, 1.0);
		factor = mix(factor, vec3(1.0), rtShare);
#endif
	}
	if (any(isnan(factor))) factor = vec3(1.0);
	outColor = vec4(pow(factor, vec3(1.0 / 2.2)), 1.0);
}

#else

void main()
{
	float d = texture(t0, uv).r;
	if (d >= 0.99999) { outColor = vec4(0.0, 0.0, 0.0, 1.0); return; }		// no depth (sky, water): unchanged
	vec2 px = u.texel.xy;
	vec3 P = viewPos(uv);
	vec3 Pr = viewPos(uv + vec2(px.x, 0.0)), Pl = viewPos(uv - vec2(px.x, 0.0));
	vec3 Pu = viewPos(uv - vec2(0.0, px.y)), Pd = viewPos(uv + vec2(0.0, px.y));
	vec3 dx = abs(Pr.z - P.z) < abs(P.z - Pl.z) ? Pr - P : P - Pl;
	vec3 dy = abs(Pu.z - P.z) < abs(P.z - Pd.z) ? Pu - P : P - Pd;
	vec3 n = normalize(cross(dx, dy));
	if (dot(n, -P) < 0.0) n = -n;
	vec3 Pw = (u.invView * vec4(P, 1.0)).xyz;
	vec3 nw = normalize((u.invView * vec4(n, 0.0)).xyz);
	vec3 sum = vec3(0.0);
	int count = int(u.lightCfg.x);
	for (int i = 0; i < 12; ++i)
	{
		if (i >= count) break;
		vec3 L = u.lightPos[i].xyz - Pw;
		float dist = length(L);
		float r = u.lightPos[i].w;
		if (dist >= r) continue;
		float att = 1.0 - dist / r;
		att *= att;
		float ndl = dot(nw, L / max(dist, 1e-3));
		float facing = 0.4 + 0.6 * clamp(ndl * 0.5 + 0.5, 0.0, 1.0);
#ifdef RT_LIGHT_RAYS
		float vis = (i < int(u.shadowParams.x + 0.5) && u.lightPos[i].w >= 20.0) ? rtLightShadow(Pw, nw, i) : 1.0;
#else
		float vis = i == 0 ? lightShadow(Pw) : 1.0;
#endif
		sum += u.lightCol[i].rgb * att * facing * vis;
	}
	sum = min(sum * u.lightCfg.y, vec3(6.0));
	if (any(isnan(sum))) sum = vec3(0.0);
	// blend: scene * alpha + rgb  ->  brightens the surface by its own colour and adds a little of the light's colour on top
	outColor = vec4(sum * 0.12, 1.0 + 1.2 * dot(sum, vec3(0.3, 0.5, 0.2)));
}

#endif

#elif defined(PASS_SHADOW) || defined(PASS_RTSHADOW)

const vec2 kDisk[24] = vec2[](
	vec2(0.1, 0.2), vec2(-0.45, 0.12), vec2(0.38, -0.31), vec2(-0.12, -0.52), vec2(0.62, 0.21), vec2(-0.68, -0.18),
	vec2(0.22, 0.68), vec2(-0.31, 0.61), vec2(0.78, -0.35), vec2(-0.82, 0.31), vec2(0.05, -0.85), vec2(0.45, 0.58),
	vec2(-0.58, -0.62), vec2(0.88, 0.1), vec2(-0.1, 0.92), vec2(0.62, -0.7), vec2(-0.9, -0.1), vec2(0.3, 0.95),
	vec2(-0.5, 0.82), vec2(0.95, 0.38), vec2(-0.25, -0.95), vec2(0.7, 0.72), vec2(-0.95, 0.5), vec2(0.15, -0.5));

float visibility()
{
	float d = texture(t0, uv).r;
	if (d >= 0.99999) return 1.0;
	vec3 P = viewPos(uv);
	vec3 Pw = (u.invView * vec4(P, 1.0)).xyz;

	// cloud shadow: march from the surface towards the sun through the cloud layer
	float cs = 1.0;
	if (u.cloudB.w > 0.5 && u.sunDir.z > 0.1 && Pw.z < u.cloudA.x + u.cloudA.y)
	{
		float t0c = max((u.cloudA.x - Pw.z) / u.sunDir.z, 0.0);
		float t1c = (u.cloudA.x + u.cloudA.y - Pw.z) / u.sunDir.z;
		float dtc = (t1c - t0c) / 6.0;
		float acc = 0.0;
		for (int i = 0; i < 6; ++i) acc += cloudDensity(Pw + u.sunDir.xyz * (t0c + (float(i) + 0.5) * dtc), false);
		cs = mix(1.0, exp(-acc * dtc * 0.022), u.cloudB.z);
		// A cloud takes the sun away and leaves the light of the sky, so its shadow can never be darker than the shadow of an object
		// (which this renderer draws as 1 - strength); the thickest cloud stops at four fifths of that.
		cs = 1.0 - (1.0 - cs) * u.p0.w * 0.8;
	}
	float strength = u.p0.w;
	// Remake models shadow themselves (their shader reads the sun's shadow map and is written divided by last frame's value here): on their
	// pixels this image carries only the cloud shadow. With the object shadow in it, last frame's and this frame's noisy filter results
	// did not cancel on small steep parts (a dotted pattern on infantry).
	if (u.p0.z > 0.5 && texelFetch(t2, clamp(ivec2(uv * u.texel.zw), ivec2(0), ivec2(u.texel.zw) - 1), 0).a > 1.5) return u.p0.z > 1.5 ? 0.2 : cs;		// alpha 4: the remake mark

#ifdef PASS_RTSHADOW
	// GENERALS_RT: rays towards points of the sun's disk against the frame's TLAS. shadowParams: x 1 = objects cast shadows,
	// y tangent of the sun's angular radius, z rays per pixel, w frame number
	if (u.shadowParams.x < 0.5) return cs;
	vec3 nw = rtViewNormal(uv, P);
	vec3 l = normalize(u.sunDir.xyz);
	float dist = length(P);
	vec3 o = Pw + nw * (0.04 + 0.0008 * dist);
	int nr = int(u.shadowParams.z + 0.5);
	float lit = 0.0;
	for (int i = 0; i < 16; ++i)
	{
		if (i >= nr) break;
		vec2 xi = rtRand2(uvec3(uvec2(gl_FragCoord.xy), uint(u.shadowParams.w) * 16u + uint(i)));
		lit += rtVisible(o, rtSunDir(l, u.shadowParams.y, xi), 0.02, 3000.0);
	}
	lit /= float(max(nr, 1));
	return mix(1.0, lit, strength * cs * cs) * cs;
#else
	if (u.shadowParams.x < 1.0) return cs;
	vec4 lc = u.lightVP * vec4(Pw, 1.0);
	vec2 suv = vec2(lc.x * 0.5 + 0.5, 0.5 - lc.y * 0.5);
	if (suv.x < 0.0 || suv.x > 1.0 || suv.y < 0.0 || suv.y > 1.0 || lc.z > 1.0) return cs;

	float size = u.shadowParams.x;
	float range = u.shadowParams.z;
	float mapWorld = u.shadowParams.w;
	float texelWorld = mapWorld / size;
	float zr = lc.z - (texelWorld * 2.2 + 0.12) / range;
	float lightSize = u.shadowParams.y;
	float ang = 6.2831853 * fract(52.9829189 * fract(dot(gl_FragCoord.xy, vec2(0.06711056, 0.00583715))));
	mat2 rot = mat2(cos(ang), sin(ang), -sin(ang), cos(ang));

	// blocker search: how far in front of this point is the geometry that shades it
	float searchWorld = lightSize * range * 0.35;
	float searchUV = clamp(searchWorld / mapWorld, 2.0 / size, 0.03);
	float sum = 0.0; float cnt = 0.0;
	const int nBlock = u.p2.x > 0.5 ? 16 : 8, nFilter = u.p2.x > 0.5 ? 24 : 12;
	for (int i = 0; i < nBlock; ++i)
	{
		vec2 o = rot * kDisk[i] * searchUV;
		float sd = texture(t1, suv + o).r;
		if (sd < zr) { sum += sd; cnt += 1.0; }
	}
	if (cnt < 0.5) return cs;
	float zb = sum / cnt;
	// penumbra: grows with the distance between caster and receiver
	float penWorld = (zr - zb) * range * lightSize;
	float rUV = clamp(penWorld / mapWorld, 1.4 / size, 0.02);
	float lit = 0.0;
	for (int i = 0; i < nFilter; ++i)
	{
		vec2 o = rot * kDisk[i] * rUV;
		lit += (texture(t1, suv + o).r < zr) ? 0.0 : 1.0;
	}
	return mix(1.0, lit / float(nFilter), strength * cs * cs) * cs;		// object shadows fade out where a cloud already blocks the sun
#endif
}

void main()
{
	float v = visibility();
	float d = texture(t0, uv).r;
	if (d < 0.99999 && u.lightCfg.x > 0.5)
	{
		// light pulses wash out the sun's shadows around them
		vec3 Pw = (u.invView * vec4(viewPos(uv), 1.0)).xyz;
		float wash = 0.0;
		for (int i = 0; i < 12; ++i)
		{
			if (i >= int(u.lightCfg.x)) break;
			float dist = length(u.lightPos[i].xyz - Pw);
			float att = clamp(1.0 - dist / u.lightPos[i].w, 0.0, 1.0);
			wash += att * att * dot(u.lightCol[i].rgb, vec3(0.3, 0.5, 0.2)) * u.lightCfg.y;
		}
		v = mix(v, 1.0, clamp(wash * 1.4, 0.0, 0.92));
	}
	outColor = vec4(v, 0.0, 0.0, 1.0);
}

#elif defined(PASS_AO)

void main()
{
	float d = texture(t0, uv).r;
	if (d >= 0.99999) { outColor = vec4(1.0); return; }
	vec2 px = u.texel.xy;
	vec3 P = viewPos(uv);
	vec3 Pr = viewPos(uv + vec2(px.x, 0.0)), Pl = viewPos(uv - vec2(px.x, 0.0));
	vec3 Pu = viewPos(uv - vec2(0.0, px.y)), Pd = viewPos(uv + vec2(0.0, px.y));
	vec3 dx = abs(Pr.z - P.z) < abs(P.z - Pl.z) ? Pr - P : P - Pl;
	vec3 dy = abs(Pu.z - P.z) < abs(P.z - Pd.z) ? Pu - P : P - Pd;
	vec3 n = normalize(cross(dx, dy));
	if (dot(n, -P) < 0.0) n = -n;

	float radius = u.p1.w;
	float dist = abs(P.z);
	float rpx = clamp(radius * abs(u.proj.x) * 0.5 * u.texel.z / dist, 3.0, 110.0);
	float ang = 6.2831853 * hashNoise(gl_FragCoord.xy);		// not interleaved gradient noise: after the blur its regular structure left faint horizontal stripes on flat ground
	float occ = 0.0;
	const int N = 20;
	for (int i = 0; i < N; ++i)
	{
		float t = (float(i) + 0.5) / float(N);
		float a = ang + float(i) * 2.399963;
		vec2 o = vec2(cos(a), sin(a)) * rpx * (0.15 + 0.85 * t) * px;
		vec3 S = viewPos(uv + o);
		vec3 v = S - P;
		float len = length(v);
		float ndv = dot(n, v) / max(len, 1e-4);
		float fall = 1.0 - clamp(len / radius, 0.0, 1.0);
		occ += max(ndv - 0.10, 0.0) * fall;
	}
	occ = occ / float(N) * 2.4;
	outColor = vec4(1.0 - clamp(occ * u.p1.z, 0.0, 0.85), 0.0, 0.0, 1.0);
}

#elif defined(PASS_RTAO)

// GENERALS_RT=2: ambient occlusion from short rays over the cosine weighted hemisphere of each pixel against the frame's TLAS.
// p1: z strength, w radius (world units); shadowParams: x gain, z rays per pixel, w frame number. Written like PASS_AO (1 = open).
void main()
{
	float d = texture(t0, uv).r;
	if (d >= 0.99999) { outColor = vec4(1.0); return; }
	vec3 P = viewPos(uv);
	vec3 nw = rtViewNormal(uv, P);
	vec3 Pw = (u.invView * vec4(P, 1.0)).xyz;
	float R = max(u.p1.w, 1.0);
	float dist = length(P);
	vec3 o = Pw + nw * (0.03 + 0.0006 * dist);
	int nr = int(u.shadowParams.z + 0.5);
	float occ = 0.0;
	for (int i = 0; i < 32; ++i)
	{
		if (i >= nr) break;
		vec2 xi = rtRand2(uvec3(uvec2(gl_FragCoord.xy), uint(u.shadowParams.w) * 32u + uint(i)));
		xi.y = (float(i) + xi.y) / float(max(nr, 1));
		float t = rtHitDistance(o, rtCosineDir(nw, xi), 0.02, R);
		float f = 1.0 - t / R;
		occ += f * f;		// near surfaces count most: the open ground a wall stands on does not grey the whole wall
	}
	occ /= float(max(nr, 1));
	outColor = vec4(1.0 - clamp(occ * u.p1.z * u.shadowParams.x, 0.0, 0.85), 0.0, 0.0, 1.0);
}

#elif defined(PASS_RTACCUM)

// GENERALS_RT: temporal accumulation of a ray traced signal (gfx_vk_post.inl, RtAccumulate). t0 scene depth, t1 this frame's signal,
// t2 the accumulated signal of the frames before. lightVP: world -> clip space of the previous frame, sunDir: viewport of the scene in the
// previous images, p0.x weight of the new frame, p0.y 1 = history valid.
void main()
{
	float cur = texture(t1, uv).r;
	float d = depthAt(t0, uv);
	if (u.p0.y < 0.5 || d >= 0.99999) { outColor = vec4(cur, 0.0, 0.0, 1.0); return; }
	vec3 P = viewPos(uv);
	vec4 pc = u.lightVP * vec4((u.invView * vec4(P, 1.0)).xyz, 1.0);
	if (pc.w <= 0.0) { outColor = vec4(cur, 0.0, 0.0, 1.0); return; }
	vec2 q = vec2(pc.x / pc.w * 0.5 + 0.5, 0.5 - pc.y / pc.w * 0.5);
	if (q.x <= 0.0 || q.x >= 1.0 || q.y <= 0.0 || q.y >= 1.0) { outColor = vec4(cur, 0.0, 0.0, 1.0); return; }
	vec2 huv = q * u.sunDir.zw + u.sunDir.xy;
	// the history may not leave what the new frame's neighbourhood shows (a moving shadow does not drag its old place along)
	vec2 px = 1.0 / vec2(textureSize(t1, 0));
	float mn = cur, mx = cur, s1 = 0.0, s2 = 0.0;
	for (int y = -1; y <= 1; ++y)
		for (int x = -1; x <= 1; ++x)
		{
			float c = texture(t1, uv + vec2(float(x), float(y)) * px).r;
			mn = min(mn, c); mx = max(mx, c); s1 += c; s2 += c * c;
		}
	// p0.z > 0: variance clipping (the box shrinks to mean +- p0.z standard deviations of the neighbourhood, inside min..max), and where
	// the history had to be pulled in by more than the noise, the new frame weighs more (p0.w: how fast); a moving unit's contact
	// occlusion does not leave a fading smudge behind it
	float lo = mn - 0.03, hi = mx + 0.03;
	if (u.p0.z > 0.0)
	{
		float mu = s1 / 9.0, sigma = sqrt(max(s2 / 9.0 - mu * mu, 0.0));
		lo = max(lo, mu - u.p0.z * sigma - 0.02); hi = min(hi, mu + u.p0.z * sigma + 0.02);
	}
	float hRaw = texture(t2, huv).r;
	float h = clamp(hRaw, lo, hi);
	float w = u.p0.x;
	if (u.p0.w > 0.0) w = mix(w, 0.50, clamp(max(abs(hRaw - h) - 0.06, 0.0) * u.p0.w, 0.0, 1.0));
	outColor = vec4(mix(h, cur, w), 0.0, 0.0, 1.0);
}

#elif defined(PASS_RTGI)

// GENERALS_RT=4: one bounce of light, traced at the occlusion's (half) resolution and then filtered (PASS_RTGIBLUR, PASS_RTGIACCUM); the
// remake models read the result of the frame before instead of tracing a noisy ray per pixel themselves. Per pixel: cosine distributed rays
// over the hemisphere of the depth-derived normal; a hit gives the base colour of the surface hit times the sun it gets (a second ray) and
// a share of the sky, a miss the sky or the ground. Written: the average light arriving (the units of the analytic "irradiance" of the remake
// shading, where a uniform sky gives the sky colour). cloudA.rgb sun, cloudB.rgb sky, cloudC.rgb ground; sunDir towards the sun;
// shadowParams z rays, w frame; p1.w ray length.
// Third pass: where the surface a ray hits was on screen last frame, the light it sends back is read from that frame's picture
// (rtSceneAt: team colour, bright walls, lamps and fire included, so the bounce carries their colour); lightVP last frame's world -> clip,
// lightPos[0] its viewport in the picture, lightCfg x exposure, y 1 = the picture is bound, z its texels per unit of size / distance,
// w gain of the light that came off a surface.
void main()
{
	float d = texture(t0, uv).r;
	if (d >= 0.99999) { outColor = vec4(0.0); return; }
	vec3 P = viewPos(uv);
	vec3 nw = rtViewNormal(uv, P);
	vec3 Pw = (u.invView * vec4(P, 1.0)).xyz;
	vec3 l = normalize(u.sunDir.xyz);
	vec3 o = Pw + nw * (0.03 + 0.0006 * length(P));
	int nr = int(u.shadowParams.z + 0.5);
	RtView V;
	V.prevVP = u.lightVP; V.prevRect = u.lightPos[0];
	V.sunDir = l; V.sunCol = u.cloudA.rgb; V.sky = u.cloudB.rgb; V.ground = u.cloudC.rgb;
	V.exposure = u.lightCfg.x; V.histOn = u.lightCfg.y; V.pixScale = u.lightCfg.z; V.skyShare = 0.0;
	vec3 sum = vec3(0.0);
	for (int i = 0; i < 8; ++i)
	{
		if (i >= nr) break;
		vec2 xi = rtRand2(uvec3(uvec2(gl_FragCoord.xy), uint(u.shadowParams.w) * 8u + uint(i) + 5u));
		xi.y = (float(i) + xi.y) / float(max(nr, 1));
		vec3 dir = rtCosineDir(nw, xi);
		float t; vec3 hn, alb;
		if (rtHitSurface(o, dir, 0.02, u.p1.w, t, hn, alb))
		{
			vec3 hp = o + dir * t;
			vec3 light;
			// a wide cone: the picture is read well blurred (a quarter of the distance across), which also keeps the bounce quiet
			if (rtSceneAt(hp, 0.25 * t + 1.0, V, light))
				sum += min(light, vec3(4.0)) * u.lightCfg.w;
			else
			{
				float ndl = max(dot(hn, l), 0.0);
				float sv = ndl > 0.0 ? rtVisible(hp + hn * 0.05, l, 0.02, 3000.0) : 0.0;
				sum += alb * (u.cloudA.rgb * ndl * sv + u.cloudB.rgb * (0.35 + 0.35 * hn.z)) * u.lightCfg.w;
			}
		}
		else
			sum += dir.z > 0.0 ? u.cloudB.rgb : u.cloudC.rgb;
	}
	outColor = vec4(sum / float(max(nr, 1)), 1.0);
}

#elif defined(PASS_RTGIBLUR)

// depth aware blur of the traced bounce (rgb) along p2.xy (uv per tap), depth in t1; like PASS_AOBLUR, wider
void main()
{
	float zc = abs(viewZ(depthAt(t1, uv)));
	vec3 sum = texture(t0, uv).rgb;
	float wsum = 1.0;
	for (int k = -6; k <= 6; ++k)
	{
		if (k == 0) continue;
		vec2 p = uv + u.p2.xy * float(k);
		float z = abs(viewZ(depthAt(t1, p)));
		float w = (1.0 - abs(float(k)) / 7.0) * exp(-abs(z - zc) / max(zc, 1.0) * 120.0);
		sum += texture(t0, p).rgb * w;
		wsum += w;
	}
	outColor = vec4(sum / wsum, 1.0);
}

#elif defined(PASS_RTGIACCUM)

// temporal accumulation of the traced bounce (rgb), as PASS_RTACCUM: t0 depth, t1 this frame (blurred), t2 history; lightVP last frame's
// world -> clip, sunDir its viewport in the images, p0.x weight of the new frame, p0.y history valid, p0.z variance clipping
void main()
{
	vec3 cur = texture(t1, uv).rgb;
	float d = depthAt(t0, uv);
	if (u.p0.y < 0.5 || d >= 0.99999) { outColor = vec4(cur, 1.0); return; }
	vec3 P = viewPos(uv);
	vec4 pc = u.lightVP * vec4((u.invView * vec4(P, 1.0)).xyz, 1.0);
	if (pc.w <= 0.0) { outColor = vec4(cur, 1.0); return; }
	vec2 q = vec2(pc.x / pc.w * 0.5 + 0.5, 0.5 - pc.y / pc.w * 0.5);
	if (q.x <= 0.0 || q.x >= 1.0 || q.y <= 0.0 || q.y >= 1.0) { outColor = vec4(cur, 1.0); return; }
	vec2 huv = q * u.sunDir.zw + u.sunDir.xy;
	vec2 px = 1.0 / vec2(textureSize(t1, 0));
	vec3 s1 = vec3(0.0), s2 = vec3(0.0);
	for (int y = -1; y <= 1; ++y)
		for (int x = -1; x <= 1; ++x)
		{
			vec3 c = texture(t1, uv + vec2(float(x), float(y)) * px).rgb;
			s1 += c; s2 += c * c;
		}
	vec3 mu = s1 / 9.0, sigma = sqrt(max(s2 / 9.0 - mu * mu, vec3(0.0)));
	vec3 h = clamp(texture(t2, huv).rgb, mu - u.p0.z * sigma - 0.01, mu + u.p0.z * sigma + 0.01);
	outColor = vec4(mix(h, cur, u.p0.x), 1.0);
}

#elif defined(PASS_RTSCENE)

// Third pass of the ray tracing: the finished scene image of this frame, kept for the next frame's reflection and bounce rays
// (gfx_vk_rt_post.inl, RtSceneHistory; rtSceneHist in gfx_rt.glsl). t0 the scene (as displayed), t1 its depth. Written: the colour (the
// average of the texels under this one at half resolution; no NaN, no white-hot outliers, which would sparkle in a mirror) and in alpha the
// distance along the view, by which a ray tells whether its hit point is what the camera saw there (the sky: very far).
void main()
{
	vec3 c = texture(t0, uv).rgb;
	if (any(isnan(c)) || any(isinf(c))) c = vec3(0.0);
	float d = depthAt(t1, uv);
	outColor = vec4(clamp(c, vec3(0.0), vec3(6.0)), d >= 0.99999 ? 1.0e6 : abs(viewZ(d)));
}

#elif defined(PASS_RTSUNMAP)

// GENERALS_RT: the sun's depth map that the remake effects' lit particles read (gfx_vfx.frag, sunShadow), traced instead of rasterised from
// the frame's casters: one ray per texel along the light, from the near side of the light's box. invView: the light's clip space -> world
// (orthographic). Written like the raster map: the light space depth (0..1) of the first surface, 1 = none.
void main()
{
	vec2 c = vec2(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0);
	vec3 p0 = (u.invView * vec4(c, 0.0, 1.0)).xyz;
	vec3 p1 = (u.invView * vec4(c, 1.0, 1.0)).xyz;
	vec3 d = p1 - p0;
	float len = max(length(d), 1e-3);
	float t = rtHitDistance(p0, d / len, 0.0, len);
	outColor = vec4(t / len, 0.0, 0.0, 1.0);
}

#elif defined(PASS_AOBLUR)

// depth aware blur along the direction in p2.xy (in uv units per tap), depth buffer in t1
void main()
{
	float zc = abs(viewZ(depthAt(t1, uv)));
	float sum = texture(t0, uv).r, wsum = 1.0;
	for (int k = -4; k <= 4; ++k)
	{
		if (k == 0) continue;
		vec2 p = uv + u.p2.xy * float(k);
		float z = abs(viewZ(depthAt(t1, p)));
		float w = (1.0 - abs(float(k)) / 5.0) * exp(-abs(z - zc) / max(zc, 1.0) * 120.0);
		sum += texture(t0, p).r * w;
		wsum += w;
	}
	outColor = vec4(sum / wsum, 0.0, 0.0, 1.0);
}

#elif defined(PASS_BLOOM_DOWN0) || defined(PASS_BLOOM_DOWN)

vec3 prefilter(vec3 c)
{
#ifdef PASS_BLOOM_DOWN0
	// p0.w = 1: scene referred chain (docs/HDR.md). The scene image holds light encoded as pow(L, 1/2.2) without an upper limit; the bloom
	// works on L itself, so only what is brighter than sunlit white (threshold above 1) glows, and it is added to L before the tone curve.
	if (u.p0.w > 0.5) c = pow(max(c, vec3(0.0)), vec3(2.2));
	float br = max(c.r, max(c.g, c.b));
	float knee = max(u.p0.y, 1e-4);
	float soft = clamp(br - u.p0.x + knee, 0.0, 2.0 * knee);
	soft = soft * soft / (4.0 * knee);
	float contrib = max(soft, br - u.p0.x) / max(br, 1e-4);
	vec3 ex = c * contrib;
	if (u.p0.w > 0.5)
	{
		// Soft-compress extreme HDR fireflies (e.g. explosion cores at 50-445x sunlit white) into a bounded ceiling before downsampling so
		// explosions keep a crisp, intense local glow without flooding the lower bloom mips or washing out surrounding shadows.
		const float bloomCap = 4.0;
		float eb = max(ex.r, max(ex.g, ex.b));
		ex *= bloomCap / (bloomCap + eb);
	}
	return ex;
#else
	return c;
#endif
}

vec3 tap(vec2 p) { vec3 c = texture(t0, p).rgb; if (any(isnan(c)) || any(isinf(c))) c = vec3(0.0); return prefilter(min(c, vec3(16.0))); }		// 16 encoded = 445 times sunlit white

void main()
{
	vec2 d = u.texel.xy;
	vec3 a = tap(uv + d * vec2(-2.0, -2.0));
	vec3 b = tap(uv + d * vec2( 0.0, -2.0));
	vec3 c = tap(uv + d * vec2( 2.0, -2.0));
	vec3 dd = tap(uv + d * vec2(-2.0,  0.0));
	vec3 e = tap(uv);
	vec3 f = tap(uv + d * vec2( 2.0,  0.0));
	vec3 g = tap(uv + d * vec2(-2.0,  2.0));
	vec3 h = tap(uv + d * vec2( 0.0,  2.0));
	vec3 i = tap(uv + d * vec2( 2.0,  2.0));
	vec3 j = tap(uv + d * vec2(-1.0, -1.0));
	vec3 k = tap(uv + d * vec2( 1.0, -1.0));
	vec3 l = tap(uv + d * vec2(-1.0,  1.0));
	vec3 m = tap(uv + d * vec2( 1.0,  1.0));
	vec3 col = e * 0.125 + (a + c + g + i) * 0.03125 + (b + dd + f + h) * 0.0625 + (j + k + l + m) * 0.125;
	outColor = vec4(col, 1.0);
}

#elif defined(PASS_BLOOM_UP)

void main()
{
	vec2 d = u.texel.xy;
	vec3 a = texture(t0, uv + d * vec2(-1.0, -1.0)).rgb;
	vec3 b = texture(t0, uv + d * vec2( 0.0, -1.0)).rgb;
	vec3 c = texture(t0, uv + d * vec2( 1.0, -1.0)).rgb;
	vec3 dd = texture(t0, uv + d * vec2(-1.0,  0.0)).rgb;
	vec3 e = texture(t0, uv).rgb;
	vec3 f = texture(t0, uv + d * vec2( 1.0,  0.0)).rgb;
	vec3 g = texture(t0, uv + d * vec2(-1.0,  1.0)).rgb;
	vec3 h = texture(t0, uv + d * vec2( 0.0,  1.0)).rgb;
	vec3 i = texture(t0, uv + d * vec2( 1.0,  1.0)).rgb;
	vec3 col = (e * 4.0 + (b + dd + f + h) * 2.0 + (a + c + g + i)) * (1.0 / 16.0);
	outColor = vec4(col * 0.9, 1.0);
}

#elif defined(PASS_COMPOSITE)

vec3 rolloff(vec3 x)
{
	// identity up to 0.9, then a smooth shoulder: values that additive effects push above 1 compress instead of clipping
	vec3 over = max(x - 0.9, vec3(0.0));
	vec3 comp = 0.9 + 0.1 * tanh(over / 0.1);
	return mix(x, comp, step(vec3(0.9), x));
}

// Scene referred chain (cloudC.x = 1, docs/HDR.md): the tone curve of the frame, on light encoded as e = pow(L, 1/2.2). Below the knee
// (cloudC.z) nothing changes, so dark and middle tones look as they always did; above it a long shoulder takes everything up to many
// times sunlit white into the rest of the range: a fireball, the Particle Cannon's core or a lamp at night keeps its gradation and most
// of its colour instead of clipping. Per channel, so the brightest cores drift towards white the way film does.
vec3 filmicShoulder(vec3 e, float k)
{
	float w = 1.0 - k;
	vec3 over = max(e - k, vec3(0.0));
	vec3 comp = k + over / (1.0 + over / w);
	return mix(e, comp, step(vec3(k), e));
}

// Look D2 snow de-lilac (cherry-picked from branch vivid): removes only the pale lilac cast on snow maps and bright haze
// in Oklab (hue ~312 deg, low chroma C < 0.13, bright L > 0.45). Saturated purple team paint (C > 0.14), sand, grass, and all
// other hues are untouched.
vec3 deLilacPale(vec3 c, float strength)
{
	vec3 lin = pow(clamp(c, 0.0, 1.0), vec3(2.2));
	float l = pow(max(0.4122214708 * lin.r + 0.5363325363 * lin.g + 0.0514459929 * lin.b, 0.0), 1.0 / 3.0);
	float m = pow(max(0.2119034982 * lin.r + 0.6806995451 * lin.g + 0.1073969566 * lin.b, 0.0), 1.0 / 3.0);
	float s = pow(max(0.0883024619 * lin.r + 0.2817188376 * lin.g + 0.6299787005 * lin.b, 0.0), 1.0 / 3.0);
	float L = 0.2104542553 * l + 0.7936177850 * m - 0.0040720468 * s;
	float a = 1.9779984951 * l - 2.4285922050 * m + 0.4505937099 * s;
	float b = 0.0259040371 * l + 0.7827717662 * m - 0.8086757660 * s;
	float C = length(vec2(a, b));
	float h = degrees(atan(b, a));
	float d = abs(mod(h - 312.0 + 540.0, 360.0) - 180.0) / 28.0;
	float violet = exp(-d * d);
	float pale = (1.0 - smoothstep(0.07, 0.14, C)) * smoothstep(0.008, 0.035, C);
	float bright = smoothstep(0.42, 0.72, L) * (1.0 - smoothstep(0.95, 1.0, L));
	float w = clamp(strength, 0.0, 1.5) * violet * pale * bright;
	if (w <= 1e-4) return c;
	float hr = radians(h - 10.0 * w);
	C *= max(1.0 - 0.40 * w, 0.2);
	vec2 ab = C * vec2(cos(hr), sin(hr));
	float l2 = L + 0.3963377774 * ab.x + 0.2158037573 * ab.y;
	float m2 = L - 0.1055613458 * ab.x - 0.0638541728 * ab.y;
	float s2 = L - 0.0894841775 * ab.x - 1.2914855480 * ab.y;
	l2 = l2 * l2 * l2; m2 = m2 * m2 * m2; s2 = s2 * s2 * s2;
	vec3 rgb = vec3(
		 4.0767416621 * l2 - 3.3077115913 * m2 + 0.2309699292 * s2,
		-1.2684380046 * l2 + 2.6097574011 * m2 - 0.3413193965 * s2,
		-0.0041960863 * l2 - 0.7034186147 * m2 + 1.7076147010 * s2);
	return pow(clamp(rgb, 0.0, 1.0), vec3(1.0 / 2.2));
}

void main()
{
	vec3 c = texture(t0, uv).rgb;
	if (any(isnan(c)) || any(isinf(c))) c = vec3(0.0);
	if (u.p2.z > 0.5 && u.p2.y > 0.5 && u.p1.z > 0.0) { outColor = vec4(vec3(0.85 + (texture(t2, uv).r - 1.0) * 14.0), 1.0); return; }		// debug view of the ambient occlusion
	if (u.p2.y > 0.5 && u.cloudC.x > 0.5)
	{
		if (u.p1.z > 0.0)
			c *= texture(t2, uv).r;
		if (u.sunDir.w > 0.0)
			c *= texture(t3, uv).r;
		// linear light; the bloom is linear light too (see prefilter). Exposure: the map's (cloudC.y) times the remake effects' (cloudA.x,
		// the camera closing for a very bright event); then the effects' flash (cloudA.yzw, linear). One tone curve for everything.
		vec3 L = pow(max(c, vec3(0.0)), vec3(2.2)) + texture(t1, uv).rgb * u.p0.z;
		L = L * (u.cloudC.y * (1.0 + u.cloudA.x)) + u.cloudA.yzw;
		// night (lightPos[0].x, 0 by day): the night maps light everything in one flat blue; in the darks that cast is taken towards a
		// neutral, faintly cool moonlight, so the warm lamp pools and the lit windows carry the colour of the scene
		if (u.lightPos[0].x > 0.0)
		{
			float ln = dot(L, vec3(0.2126, 0.7152, 0.0722));
			float dark = 1.0 - smoothstep(0.03, 0.40, ln);
			L = mix(L, ln * vec3(0.92, 0.98, 1.10), u.lightPos[0].x * dark);
		}
		if (u.cloudC.w > 0.5) { float lv = log2(max(luma(L), 1e-6)); outColor = vec4(clamp(vec3((lv + 6.0) / 9.0), 0.0, 1.0) * mix(vec3(1.0), vec3(1.0, 0.2, 0.2), step(0.0, lv)), 1.0); return; }		// GENERALS_TONE_DEBUG: log luminance, red above sunlit white
		// The shoulder per channel (film: what is far over range drifts towards white) blended with one on the brightest channel that
		// scales the others along (keeps the hue); GENERALS_TONE_HUE is the share of the second up to about sunlit white. Light brighter
		// than anything the sun lights (fire, beams, lamps: brightest channel from lightCfg.x to lightCfg.y) moves to the hue preserving
		// curve (share lightCfg.z), so a fireball shades from deep orange through yellow instead of all its channels meeting near white;
		// Then each channel runs to white once its own light is far over range (cloudB.z to cloudB.w, weight lightCfg.w), as each dye layer
		// of a film saturates by itself: a fire shades from deep orange (only red over range) through yellow (green too) to a white core,
		// a blue beam stays blue-white, and nothing at or below sunlit white (every channel <= 1) changes.
		vec3 e = pow(L, vec3(1.0 / 2.2));
		float m = max(e.r, max(e.g, e.b));
		float M = filmicShoulder(vec3(m), u.cloudC.z).r;
		vec3 huePreserved = m > 1e-5 ? e * (M / m) : e;
		float hueShare = mix(u.cloudB.y, u.lightCfg.z, smoothstep(u.lightCfg.x, u.lightCfg.y, m));
		c = mix(filmicShoulder(e, u.cloudC.z), huePreserved, hueShare);
		c = mix(c, vec3(M), smoothstep(vec3(u.cloudB.z), vec3(u.cloudB.w), e) * u.lightCfg.w);
		if (u.look.w > 0.5)
		{
			// look options: a toe that takes the darks down towards black below the middle (lifted shadows read as haze and a matte
			// film), on the luminance so the hue stays; then vibrance: more colour where there is little (grey paint, concrete), hardly any
			// more where there is much already (the orange sand)
			const float pivot = 0.50;
			float l0 = luma(c);
			if (u.look.x > 0.0 && l0 < pivot && l0 > 1e-5)
				{ float x = l0 / pivot; c *= pow(x, u.look.x * (1.0 - x) * (1.0 - x)); }		// slope 1 at the pivot: no kink in gradients
			if (u.look.y != 0.0)
			{
				float l1 = luma(c);
				float sat = (max(c.r, max(c.g, c.b)) - min(c.r, min(c.g, c.b))) / max(max(c.r, max(c.g, c.b)), 1e-4);
				c = mix(vec3(l1), c, 1.0 + u.look.y * (1.0 - sat));
			}
		}
		float l = luma(c);
		c = mix(vec3(l), c, u.p1.x);
		c = (c - 0.5) * u.p1.y + 0.5;
		if (u.look.w > 0.5 && u.look.z > 0.0)
			c = deLilacPale(c, u.look.z);
	}
	else if (u.p2.y > 0.5)
	{
		// The stock chain, exactly as before the scene referred chain existed: used when no remake pack is loaded (docs/HDR.md).
		if (u.p1.z > 0.0)
			c *= texture(t2, uv).r;
		if (u.sunDir.w > 0.0)
			c *= texture(t3, uv).r;
		vec3 bloom = texture(t1, uv).rgb;
		c += bloom * u.p0.z;
		// Remake effects: the camera closes for a very bright event (cloudA.x: exposure - 1) and a flash fills the frame
		// (cloudA.yzw: linear, sunlit white = 1). Linear light, so the image is decoded for it. cloudA.x is the exposure minus one.
		if (u.cloudA.x != 0.0 || u.cloudA.y + u.cloudA.z + u.cloudA.w > 0.0)
			c = pow(pow(max(c, vec3(0.0)), vec3(2.2)) * (1.0 + u.cloudA.x) + u.cloudA.yzw, vec3(1.0 / 2.2));
		// While such an effect is on screen the highlights get a long shoulder (cloudB.x: 0..1): a fireball or a beam many times brighter
		// than sunlit ground keeps its gradation and its colour towards the core instead of ending in a flat white disc. Without effects
		// the curve is the one below alone, as before.
		if (u.cloudB.x > 0.0)
		{
			vec3 over = max(c - 0.85, vec3(0.0));
			vec3 film = min(c, vec3(0.85)) + 0.15 * (1.0 - exp(-over / 0.50));
			c = mix(c, film, u.cloudB.x);
		}
		c = rolloff(c);
		// colour grading: a little more saturation and contrast around the mid grey
		float l = luma(c);
		c = mix(vec3(l), c, u.p1.x);
		c = (c - 0.5) * u.p1.y + 0.5;
	}
	outColor = vec4(clamp(u.p0.w > 0.5 ? c : dither(c), 0.0, 1.0), 1.0);		// p0.w: a float image follows (temporal anti-aliasing), the last pass dithers
}

#elif defined(PASS_FXAA)

void main()
{
	if (u.look.w > 0.5 && u.look.z > 0.0)
	{
		// look option: contrast adaptive sharpening of the finished scene after the temporal pass (after AMD's FidelityFX CAS).
		// When u.look.y >= 0 (Look D2), t1 holds B.hdr whose alpha marks opaque remake models (4.0, or 4.0 + rtShare in [4.0, 4.99]
		// when RT pass 3 is active) vs terrain (<= 1.0), so smoothstep(1.2, 2.5, alpha) sharpens remake models cleanly while keeping
		// terrain calm and preserving exact rtShare = clamp(alpha - 4.0, 0.0, 1.0) for PASS_RTEVENTLIGHTS.
		float sharpAmt = u.look.z;
		if (u.look.y >= 0.0)
		{
			float isModel = smoothstep(1.2, 2.5, texture(t1, uv).a);
			sharpAmt = mix(u.look.y, u.look.z, isModel);
		}
		if (sharpAmt > 0.001)
		{
			vec2 px = u.texel.xy;
			vec3 e = texture(t0, uv).rgb;
			vec3 b = texture(t0, uv + vec2(0.0, -px.y)).rgb, d = texture(t0, uv + vec2(-px.x, 0.0)).rgb;
			vec3 f = texture(t0, uv + vec2(px.x, 0.0)).rgb, h = texture(t0, uv + vec2(0.0, px.y)).rgb;
			vec3 a = texture(t0, uv - px).rgb, cc = texture(t0, uv + vec2(px.x, -px.y)).rgb;
			vec3 g = texture(t0, uv + vec2(-px.x, px.y)).rgb, i = texture(t0, uv + px).rgb;
			vec3 mn = min(min(min(d, e), min(f, b)), h), mx = max(max(max(d, e), max(f, b)), h);
			mn += min(mn, min(min(a, cc), min(g, i))); mx += max(mx, max(max(a, cc), max(g, i)));
			vec3 amp = sqrt(clamp(min(mn, 2.0 - mx) / max(mx, vec3(1e-4)), 0.0, 1.0));
			vec3 w = amp * (-1.0 / 5.0);		// CAS at its strongest; the knob blends between the pixel and that
			vec3 c = clamp(mix(e, (e + (b + d + f + h) * w) / (1.0 + 4.0 * w), clamp(sharpAmt, 0.0, 2.0)), 0.0, 1.0);
			outColor = vec4(clamp(dither(c), 0.0, 1.0), 1.0);
			return;
		}
	}
	if (u.p2.x < 0.5) { vec3 c = texture(t0, uv).rgb; outColor = vec4(u.p0.w > 0.5 ? clamp(dither(c), 0.0, 1.0) : c, 1.0); return; }		// FXAA off: the composite pass already dithered (unless p0.w)
	vec2 px = u.texel.xy;
	vec3 rgbNW = texture(t0, uv + vec2(-1.0, -1.0) * px).rgb;
	vec3 rgbNE = texture(t0, uv + vec2( 1.0, -1.0) * px).rgb;
	vec3 rgbSW = texture(t0, uv + vec2(-1.0,  1.0) * px).rgb;
	vec3 rgbSE = texture(t0, uv + vec2( 1.0,  1.0) * px).rgb;
	vec3 rgbM  = texture(t0, uv).rgb;
	float lNW = luma(rgbNW), lNE = luma(rgbNE), lSW = luma(rgbSW), lSE = luma(rgbSE), lM = luma(rgbM);
	float lMin = min(lM, min(min(lNW, lNE), min(lSW, lSE)));
	float lMax = max(lM, max(max(lNW, lNE), max(lSW, lSE)));
	vec2 dir;
	dir.x = -((lNW + lNE) - (lSW + lSE));
	dir.y =  ((lNW + lSW) - (lNE + lSE));
	float dirReduce = max((lNW + lNE + lSW + lSE) * 0.25 * (1.0 / 8.0), 1.0 / 128.0);
	float rcpDirMin = 1.0 / (min(abs(dir.x), abs(dir.y)) + dirReduce);
	dir = clamp(dir * rcpDirMin, vec2(-8.0), vec2(8.0)) * px;
	vec3 rgbA = 0.5 * (texture(t0, uv + dir * (1.0 / 3.0 - 0.5)).rgb + texture(t0, uv + dir * (2.0 / 3.0 - 0.5)).rgb);
	vec3 rgbB = rgbA * 0.5 + 0.25 * (texture(t0, uv + dir * -0.5).rgb + texture(t0, uv + dir * 0.5).rgb);
	float lB = luma(rgbB);
	outColor = vec4(clamp(dither((lB < lMin || lB > lMax) ? rgbA : rgbB), 0.0, 1.0), 1.0);
}

#endif
